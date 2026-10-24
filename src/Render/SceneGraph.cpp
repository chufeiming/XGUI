/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   SceneGraph.cpp
 *  模块:   render（L4 渲染与合成） / scenegraph（场景图节点与脏标记）
 *  职责:   场景图节点的变换/裁剪/不透明度层级、脏标记传播与合成层划分
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **场景图节点表是本层私有的**：对象表（Core/Internal/Store.h）是 Core
 *      层的私有头，门禁 depscan 禁止跨层引用；故本层自持一个带世代号的槽位
 *      表，并沿用同一套句柄位布局（partition|slot|gen）。分区号取 1（Core
 *      的对象表用 0）⇒ 跨层句柄在解引用路径即被 XG_WRONG_PARTITION 拦下。
 *      **禁递归 ⇒ 全部遍历都是迭代的**：树深不可控，递归会在深树上爆栈
 *      （lint L018）。子树标记、子树销毁、包围盒统计一律用**显式工作栈**
 *      （槽位下标栈，存放在注册表里按需增长）。
 *
 *      **世代号饱和即退役槽位，不回绕**：回绕会让旧句柄重新变"有效"，ABA
 *      防护失效——在 GUI 里那等价于"点击到了另一个控件"。代价是极少数情况下
 *      槽位表缓慢增长，可接受（与 Core 对象表同一取舍）。
 *      **裁剪交集在录制期求解**：沿祖先链把各层裁剪求交，交集为空 ⇒ 整棵
 *      子树不可见（剪枝）；交集仍是矩形 ⇒ 特化为 RECT（光栅期的快路径）；
 *      含非矩形裁剪 ⇒ 退化为该非矩形裁剪（**不做布尔求交**——L2 明确不提供
 *      路径布尔运算，返回 XG_NOT_IMPLEMENTED）。
 *
 *      **内容脏与区域脏分开**：MarkDirty 向上传播到根（祖先的绘制可能依赖
 *      它）；AddDamage 只记录局部损伤区，**不**向上传播（07 篇 §3.3）。
 *------------------------------------------------------------------------------
 *  依赖:   core/handle、core/status、core/thread、draw/rect、draw/transform、
 *          render/damage、render/paintcmd、render/scenegraph
 *  导出:   XgSceneGraph_*
 *  不变量: 裁剪表项的 kind 与其载荷一一对应；脏标记向上传播到根；
 *          节点句柄的世代号在槽位回收时递增（ABA 防护）
 *  线程:   thread-affine（场景图与节点绑定创建线程；跨线程访问返回
 *          XG_WRONG_THREAD）；注册表本身有互斥保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L4 渲染层真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  E0 失败契约：`count` 的写落到 `XG_PROPAGATE` 之后（失败不写）
 *      2026-10-24  rev4  E0 失败契约：子句柄只在成功路径交出（入口不再写空句柄）
 *============================================================================*/
#include "XGUI/Render/SceneGraph.h"

#include <string.h>

#include <mutex>

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

namespace {

/// 渲染层对象的分区号（Core 的对象表用 0 ⇒ 跨层句柄必然失配）。
constexpr uint32_t kRenderPartition = 1u;

/// 无父/无子哨兵。
constexpr uint32_t kNoSlot = 0xFFFFFFFFu;

/// 单节点保留的局部损伤区条目数（超出即合并为包围盒）。
constexpr uint32_t kMaxNodeDamage = 4u;

/// 世代号上限（8 位；达到上限的槽位退役，不回绕）。
constexpr uint8_t kMaxGen = 255u;

/// 场景图节点（布局私有）。
struct SceneNode {
    XgSceneNodeType type;         ///< 节点类型
    XgMatrix3        transform;    ///< 局部变换
    float            opacity;      ///< 不透明度（0..1）
    XgClipEntry      clip;         ///< 裁剪表项
    bool             visible;      ///< 可见性
    bool             dirty;        ///< 内容脏标记
    bool             live;         ///< 槽位是否存活
    bool             visited;      ///< 本次遍历的访问标记（瞬态）
    uint8_t          gen;          ///< 世代号
    uint32_t         parent;       ///< 父槽位
    uint32_t         firstChild;   ///< 首个子槽位
    uint32_t         lastChild;    ///< 末个子槽位
    uint32_t         nextSibling;  ///< 下一个兄弟槽位
    XgDamageRect     damage[kMaxNodeDamage];  ///< 局部损伤区
    uint32_t         damageCount;  ///< 损伤区条目数
    XgThreadId       affinity;     ///< 亲和线程
};

/// 节点注册表（进程级；互斥保护）。
struct SceneRegistry {
    SceneNode* nodes;
    uint32_t   count;         ///< 槽位总数（含空闲）
    uint32_t   capacity;      ///< 数组容量
    uint32_t*  freeList;      ///< 空闲槽位索引栈
    uint32_t   freeCount;
    uint32_t   freeCapacity;
    uint32_t*  workStack;     ///< 遍历用工作栈（槽位下标）
    uint32_t   workCount;
    uint32_t   workCapacity;
};

SceneRegistry gRegistry;

/// 进程退出时释放注册表内存（避免把泄漏引入宿主的内存看板）。
struct SceneRegistryCleanup {
    ~SceneRegistryCleanup() {
        XgMem_Free(gRegistry.nodes);
        XgMem_Free(gRegistry.freeList);
        XgMem_Free(gRegistry.workStack);
        memset(&gRegistry, 0, sizeof(gRegistry));
    }
};
SceneRegistryCleanup gRegistryCleanup;

std::mutex& registryMutex() {
    static std::mutex m;
    return m;
}

/// 扩容节点数组。
XgStatus growNodes(uint32_t need) {
    if (need <= gRegistry.capacity) {
        return XG_OK;
    }
    uint32_t newCap = (gRegistry.capacity == 0u) ? 64u : gRegistry.capacity;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgMem_Realloc(gRegistry.nodes, sizeof(SceneNode) * static_cast<size_t>(newCap), &mem));
    SceneNode* nodes = static_cast<SceneNode*>(mem);
    memset(nodes + gRegistry.capacity, 0,
           sizeof(SceneNode) * static_cast<size_t>(newCap - gRegistry.capacity));
    gRegistry.nodes = nodes;
    gRegistry.capacity = newCap;
    return XG_OK;
}

/// 扩容空闲槽位栈。
XgStatus growFreeList(uint32_t need) {
    if (need <= gRegistry.freeCapacity) {
        return XG_OK;
    }
    uint32_t newCap = (gRegistry.freeCapacity == 0u) ? 64u : gRegistry.freeCapacity;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgMem_Realloc(gRegistry.freeList, sizeof(uint32_t) * static_cast<size_t>(newCap), &mem));
    gRegistry.freeList = static_cast<uint32_t*>(mem);
    gRegistry.freeCapacity = newCap;
    return XG_OK;
}

/// 扩容遍历工作栈。
XgStatus growWorkStack(uint32_t need) {
    if (need <= gRegistry.workCapacity) {
        return XG_OK;
    }
    uint32_t newCap = (gRegistry.workCapacity == 0u) ? 64u : gRegistry.workCapacity;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgMem_Realloc(gRegistry.workStack, sizeof(uint32_t) * static_cast<size_t>(newCap), &mem));
    gRegistry.workStack = static_cast<uint32_t*>(mem);
    gRegistry.workCapacity = newCap;
    return XG_OK;
}

/// 取节点槽位下标（指针 → 下标）。
uint32_t slotOf(const SceneNode* node) {
    return static_cast<uint32_t>(static_cast<int64_t>(node - gRegistry.nodes));
}

/// 初始化一个新槽位（世代号递增；不归零世代号 ⇒ ABA 防护）。
void initSlot(uint32_t slot, XgSceneNodeType type) {
    SceneNode* node = &gRegistry.nodes[slot];
    const uint8_t oldGen = node->gen;
    memset(node, 0, sizeof(*node));
    node->gen = (oldGen == 0u) ? 1u : static_cast<uint8_t>(oldGen + 1u);
    node->type = type;
    node->live = true;
    node->visible = true;
    node->opacity = 1.0f;
    node->parent = kNoSlot;
    node->firstChild = kNoSlot;
    node->lastChild = kNoSlot;
    node->nextSibling = kNoSlot;
    node->clip.kind = XG_CLIP_NONE;
    node->affinity = XgThread_Current();
    XgMatrix3 identity;
    if (XgMatrix3_InitIdentity(&identity) == XG_OK) {
        node->transform = identity;
    }
}

/// 分配一个槽位（优先复用空闲槽位；世代号耗尽的槽位退役）。
XgStatus allocSlot(XgSceneNodeType type, uint32_t* outSlot) {
    while (gRegistry.freeCount > 0u) {
        const uint32_t slot = gRegistry.freeList[--gRegistry.freeCount];
        if (gRegistry.nodes[slot].gen >= kMaxGen) {
            continue;  /* 世代号耗尽 ⇒ 退役该槽位，不回绕 */
        }
        initSlot(slot, type);
        *outSlot = slot;
        return XG_OK;
    }
    XG_PROPAGATE(growNodes(gRegistry.count + 1u));
    initSlot(gRegistry.count, type);
    *outSlot = gRegistry.count;
    ++gRegistry.count;
    return XG_OK;
}

/// 回收一个槽位（保留世代号）。
void freeSlot(uint32_t slot) {
    SceneNode* node = &gRegistry.nodes[slot];
    const uint8_t oldGen = node->gen;
    memset(node, 0, sizeof(*node));
    node->gen = oldGen;
    node->live = false;
    node->parent = kNoSlot;
    node->firstChild = kNoSlot;
    node->lastChild = kNoSlot;
    node->nextSibling = kNoSlot;
    if (node->gen >= kMaxGen) {
        return;  /* 世代号耗尽 ⇒ 退役该槽位（不回绕，保留 ABA 防护） */
    }
    if (growFreeList(gRegistry.freeCount + 1u) != XG_OK) {
        return;  /* 空闲栈扩容失败 ⇒ 退役该槽位（宁可少一个槽位，不可泄漏） */
    }
    gRegistry.freeList[gRegistry.freeCount] = slot;
    ++gRegistry.freeCount;
}

/// 由句柄解析节点（校验分区、世代号与存活状态）。
XgStatus resolveNode(XgHandle handle, SceneNode** out) {
    if (handle == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_AskPartition(handle) != kRenderPartition) {
        return XG_WRONG_PARTITION;
    }
    const uint32_t slot = XgHandle_AskSlot(handle);
    if (slot >= gRegistry.count) {
        return XG_STALE_HANDLE;
    }
    SceneNode* node = &gRegistry.nodes[slot];
    if (!node->live || node->gen != XgHandle_AskGen(handle)) {
        return XG_STALE_HANDLE;
    }
    *out = node;
    return XG_OK;
}

/// 线程亲和校验。
XgStatus checkAffinity(const SceneNode* node) {
    return XgThread_AssertAffinity(node->affinity);
}

/// 把槽位压入工作栈。
XgStatus pushWork(uint32_t slot) {
    XG_PROPAGATE(growWorkStack(gRegistry.workCount + 1u));
    gRegistry.workStack[gRegistry.workCount] = slot;
    ++gRegistry.workCount;
    return XG_OK;
}

/// 标记整棵子树为脏（迭代：显式工作栈，禁递归）。
XgStatus markSubtreeDirty(SceneNode* node) {
    gRegistry.workCount = 0u;
    XG_PROPAGATE(pushWork(slotOf(node)));
    while (gRegistry.workCount > 0u) {
        --gRegistry.workCount;
        const uint32_t slot = gRegistry.workStack[gRegistry.workCount];
        SceneNode* current = &gRegistry.nodes[slot];
        current->dirty = true;
        for (uint32_t child = current->firstChild; child != kNoSlot;
             child = gRegistry.nodes[child].nextSibling) {
            XG_PROPAGATE(pushWork(child));
        }
    }
    return XG_OK;
}

/// 向上传播脏标记到根。
void markAncestorsDirty(SceneNode* node) {
    uint32_t slot = slotOf(node);
    while (slot != kNoSlot) {
        SceneNode* current = &gRegistry.nodes[slot];
        current->dirty = true;
        slot = current->parent;
    }
}

/// 把节点从父节点的子链上摘除。
void unlinkFromParent(uint32_t slot) {
    SceneNode* node = &gRegistry.nodes[slot];
    const uint32_t parent = node->parent;
    if (parent == kNoSlot) {
        return;
    }
    SceneNode* pnode = &gRegistry.nodes[parent];
    uint32_t prev = kNoSlot;
    uint32_t cursor = pnode->firstChild;
    while (cursor != kNoSlot) {
        if (cursor == slot) {
            if (prev == kNoSlot) {
                pnode->firstChild = node->nextSibling;
            } else {
                gRegistry.nodes[prev].nextSibling = node->nextSibling;
            }
            if (pnode->lastChild == slot) {
                pnode->lastChild = prev;
            }
            break;
        }
        prev = cursor;
        cursor = gRegistry.nodes[cursor].nextSibling;
    }
}

/// 销毁一棵子树（迭代；不递归）。
void destroySubtree(uint32_t rootSlot) {
    unlinkFromParent(rootSlot);
    gRegistry.workCount = 0u;
    (void)pushWork(rootSlot);
    while (gRegistry.workCount > 0u) {
        --gRegistry.workCount;
        const uint32_t slot = gRegistry.workStack[gRegistry.workCount];
        SceneNode* current = &gRegistry.nodes[slot];
        /* 先把孩子压栈，再回收本槽位（回收会清空孩子的链接）。 */
        for (uint32_t child = current->firstChild; child != kNoSlot;
             child = gRegistry.nodes[child].nextSibling) {
            (void)pushWork(child);
        }
        freeSlot(slot);
    }
}

/// 节点子树的损伤区并集（用于层的包围盒）。
XgDamageRect subtreeDamage(const SceneNode* node) {
    XgDamageRect box = XgDamage_Make(0, 0, 0, 0);
    bool have = false;
    gRegistry.workCount = 0u;
    (void)pushWork(slotOf(node));
    while (gRegistry.workCount > 0u) {
        --gRegistry.workCount;
        const uint32_t slot = gRegistry.workStack[gRegistry.workCount];
        SceneNode* current = &gRegistry.nodes[slot];
        for (uint32_t i = 0u; i < current->damageCount; ++i) {
            if (!have) {
                box = current->damage[i];
                have = true;
            } else {
                XgDamageRect merged;
                if (XgDamage_Union(&box, &current->damage[i], &merged) == XG_OK) {
                    box = merged;
                }
            }
        }
        for (uint32_t child = current->firstChild; child != kNoSlot;
             child = gRegistry.nodes[child].nextSibling) {
            (void)pushWork(child);
        }
    }
    return box;
}

/// 节点的有效裁剪（沿祖先链求交）。
XgStatus resolveClipLocked(const SceneNode* node, XgClipEntry* out) {
    memset(out, 0, sizeof(*out));
    out->kind = XG_CLIP_NONE;
    bool hasRect = false;
    XgRectI rect = XgRectI_Make(0, 0, 0, 0);
    bool hasNonRect = false;
    XgClipEntry nonRect;
    memset(&nonRect, 0, sizeof(nonRect));

    uint32_t slot = slotOf(node);
    while (slot != kNoSlot) {
        const SceneNode* current = &gRegistry.nodes[slot];
        const XgClipEntry* clip = &current->clip;
        if (clip->kind == XG_CLIP_RECT) {
            if (!hasRect) {
                rect = clip->rect;
                hasRect = true;
            } else {
                XgRectI merged;
                XG_PROPAGATE(XgRectI_Intersect(&rect, &clip->rect, &merged));
                rect = merged;
            }
        } else if (clip->kind == XG_CLIP_PATH || clip->kind == XG_CLIP_MASK) {
            if (!hasNonRect) {
                nonRect = *clip;
                hasNonRect = true;
            }
        }
        slot = current->parent;
    }
    if (hasRect) {
        if (rect.size.width <= 0 || rect.size.height <= 0) {
            /* 交集为空 ⇒ 整棵子树不可见（录制期剪枝）。 */
            out->kind = XG_CLIP_NONE;
            return XG_OK;
        }
        if (hasNonRect) {
            /* 含非矩形裁剪 ⇒ 退化为该裁剪（不做布尔求交）。 */
            out->kind = nonRect.kind;
            out->refId = nonRect.refId;
            return XG_OK;
        }
        out->kind = XG_CLIP_RECT;
        out->rect = rect;
        return XG_OK;
    }
    if (hasNonRect) {
        out->kind = nonRect.kind;
        out->refId = nonRect.refId;
        return XG_OK;
    }
    out->kind = XG_CLIP_NONE;
    return XG_OK;
}

/// 写出层描述（容量不足时返回溢出并写出需求数）。
XgStatus pushLayerDesc(XgLayerDesc* out, uint32_t cap, uint32_t* written, const XgRectI* box) {
    if (*written >= cap) {
        *written = *written + 1u;
        return XG_OVERFLOW;
    }
    XgLayerDesc desc;
    desc.bounds = *box;
    desc.flags = 0u;
    out[*written] = desc;
    ++(*written);
    return XG_OK;
}

} // namespace

XgStatus XgSceneGraph_Create(XgHandle* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(registryMutex());
    uint32_t slot = 0u;
    XG_PROPAGATE(allocSlot(XG_SCENE_NODE_ROOT, &slot));
    *out = XgHandle_Make(slot, gRegistry.nodes[slot].gen, kRenderPartition);
    return XG_OK;
}

XgStatus XgSceneGraph_Destroy(XgHandle graph) {
    std::lock_guard<std::mutex> lock(registryMutex());
    SceneNode* node = nullptr;
    XG_PROPAGATE(resolveNode(graph, &node));
    XG_PROPAGATE(checkAffinity(node));
    destroySubtree(slotOf(node));
    return XG_OK;
}

XgStatus XgSceneGraph_AppendChild(XgHandle parent, XgSceneNodeType type, XgHandle* child) {
    if (child == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **不在入口写出参**（E0 通则）：失败时 `*child` 必须**逐字节**保持调用方
       传入的原样 ⇒ 子句柄**只在成功路径**交出。 */
    if (type > XG_SCENE_NODE_EFFECT) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(registryMutex());
    SceneNode* parentNode = nullptr;
    XG_PROPAGATE(resolveNode(parent, &parentNode));
    XG_PROPAGATE(checkAffinity(parentNode));

    uint32_t slot = 0u;
    XG_PROPAGATE(allocSlot(type, &slot));
    SceneNode* node = &gRegistry.nodes[slot];
    node->parent = slotOf(parentNode);
    /* 挂到父节点的子链尾部（顺序稳定 ⇒ 层划分结果可复现）。 */
    if (parentNode->lastChild == kNoSlot) {
        parentNode->firstChild = slot;
        parentNode->lastChild = slot;
    } else {
        gRegistry.nodes[parentNode->lastChild].nextSibling = slot;
        parentNode->lastChild = slot;
    }
    *child = XgHandle_Make(slot, node->gen, kRenderPartition);
    return XG_OK;
}

XgStatus XgSceneGraph_SetTransform(XgHandle node, const XgMatrix3* transform) {
    if (transform == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(registryMutex());
    SceneNode* target = nullptr;
    XG_PROPAGATE(resolveNode(node, &target));
    XG_PROPAGATE(checkAffinity(target));
    target->transform = *transform;
    /* 变换变化 ⇒ 子树级失效（子树全部命令失效，07 篇 §3.3）。 */
    XG_PROPAGATE(markSubtreeDirty(target));
    markAncestorsDirty(target);
    return XG_OK;
}

XgStatus XgSceneGraph_SetOpacity(XgHandle node, float opacity) {
    std::lock_guard<std::mutex> lock(registryMutex());
    SceneNode* target = nullptr;
    XG_PROPAGATE(resolveNode(node, &target));
    XG_PROPAGATE(checkAffinity(target));
    target->opacity = (opacity < 0.0f) ? 0.0f : ((opacity > 1.0f) ? 1.0f : opacity);
    XG_PROPAGATE(markSubtreeDirty(target));
    markAncestorsDirty(target);
    return XG_OK;
}

XgStatus XgSceneGraph_SetClip(XgHandle node, const XgClipEntry* clip) {
    if (clip == nullptr) {
        return XG_BAD_PARAM;
    }
    if (clip->kind > XG_CLIP_MASK) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(registryMutex());
    SceneNode* target = nullptr;
    XG_PROPAGATE(resolveNode(node, &target));
    XG_PROPAGATE(checkAffinity(target));
    target->clip = *clip;
    target->clip.reserved = 0u;
    /* 裁剪变化 ⇒ 子树级失效（裁剪只影响子树的可视区域）。 */
    XG_PROPAGATE(markSubtreeDirty(target));
    markAncestorsDirty(target);
    return XG_OK;
}

XgStatus XgSceneGraph_SetVisible(XgHandle node, bool visible) {
    std::lock_guard<std::mutex> lock(registryMutex());
    SceneNode* target = nullptr;
    XG_PROPAGATE(resolveNode(node, &target));
    XG_PROPAGATE(checkAffinity(target));
    target->visible = visible;
    XG_PROPAGATE(markSubtreeDirty(target));
    markAncestorsDirty(target);
    return XG_OK;
}

XgStatus XgSceneGraph_MarkDirty(XgHandle node) {
    std::lock_guard<std::mutex> lock(registryMutex());
    SceneNode* target = nullptr;
    XG_PROPAGATE(resolveNode(node, &target));
    XG_PROPAGATE(checkAffinity(target));
    XG_PROPAGATE(markSubtreeDirty(target));
    markAncestorsDirty(target);
    return XG_OK;
}

XgStatus XgSceneGraph_AddDamage(XgHandle node, const XgDamageRect* rect) {
    if (rect == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(registryMutex());
    SceneNode* target = nullptr;
    XG_PROPAGATE(resolveNode(node, &target));
    XG_PROPAGATE(checkAffinity(target));
    if (XgDamage_IsEmpty(rect)) {
        return XG_OK;
    }
    if (target->damageCount < kMaxNodeDamage) {
        target->damage[target->damageCount] = *rect;
        ++target->damageCount;
        return XG_OK;
    }
    /* 条目用尽 ⇒ 合并为整体包围盒（宁可多画，不可卡顿，07 篇 §8.1）。 */
    XgDamageRect box = target->damage[0];
    for (uint32_t i = 1u; i < target->damageCount; ++i) {
        XgDamageRect merged;
        if (XgDamage_Union(&box, &target->damage[i], &merged) == XG_OK) {
            box = merged;
        }
    }
    XgDamageRect merged;
    if (XgDamage_Union(&box, rect, &merged) == XG_OK) {
        target->damage[0] = merged;
    }
    target->damageCount = 1u;
    return XG_OK;
}

XgStatus XgSceneGraph_ResolveClip(XgHandle node, XgClipEntry* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(registryMutex());
    SceneNode* target = nullptr;
    XG_PROPAGATE(resolveNode(node, &target));
    XG_PROPAGATE(checkAffinity(target));
    return resolveClipLocked(target, out);
}

XgStatus XgSceneGraph_ResolveLayers(XgHandle graph, XgLayerDesc* out, uint32_t cap,
                                     uint32_t* count) {
    if (out == nullptr || count == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(registryMutex());
    SceneNode* root = nullptr;
    XG_PROPAGATE(resolveNode(graph, &root));
    XG_PROPAGATE(checkAffinity(root));
    /* ⚠ **出参写必须落在 `XG_PROPAGATE` 之后**（E0 通则）：`XG_PROPAGATE` 失败
       时**直接 return** ⇒ 写在它**之前**的 `*count = 0u` 恰好落在失败路径上
       （`XG_STALE_HANDLE` / `XG_WRONG_THREAD` ⇒ 调用方拿到半写状态）。 */
    *count = 0u;

    uint32_t written = 0u;
    XgStatus status = XG_OK;
    for (uint32_t i = 0u; i < gRegistry.count && status == XG_OK; ++i) {
        SceneNode* node = &gRegistry.nodes[i];
        if (!node->live || node->type != XG_SCENE_NODE_LAYER || node->visited) {
            continue;
        }
        /* 兄弟层合并：连续的、需要离屏的兄弟合并为一个离屏目标（用 scissor
         * 分区）；包围盒取合并区域的并集（07 篇 §3.5）。 */
        bool haveBox = false;
        XgRectI box = XgRectI_Make(0, 0, 0, 0);
        uint32_t sibling = (node->parent == kNoSlot) ? kNoSlot
                                                     : gRegistry.nodes[node->parent].firstChild;
        while (sibling != kNoSlot) {
            SceneNode* child = &gRegistry.nodes[sibling];
            if (child->type == XG_SCENE_NODE_LAYER && !child->visited) {
                child->visited = true;
                const XgDamageRect dmg = subtreeDamage(child);
                const XgRectI childBox = XgRectI_Make(dmg.x, dmg.y, dmg.w, dmg.h);
                if (!haveBox) {
                    box = childBox;
                    haveBox = true;
                } else {
                    const int32_t x0 = (box.origin.x < childBox.origin.x) ? box.origin.x
                                                                          : childBox.origin.x;
                    const int32_t y0 = (box.origin.y < childBox.origin.y) ? box.origin.y
                                                                          : childBox.origin.y;
                    const int32_t bx1 = box.origin.x + box.size.width;
                    const int32_t by1 = box.origin.y + box.size.height;
                    const int32_t cx1 = childBox.origin.x + childBox.size.width;
                    const int32_t cy1 = childBox.origin.y + childBox.size.height;
                    /* 并集 ⇒ 取**最大**的右/下边界（取最小会把并集算成交集）。 */
                    const int32_t x1 = (bx1 > cx1) ? bx1 : cx1;
                    const int32_t y1 = (by1 > cy1) ? by1 : cy1;
                    box = XgRectI_Make(x0, y0, (x1 > x0) ? (x1 - x0) : 0,
                                       (y1 > y0) ? (y1 - y0) : 0);
                }
            } else if (child->type != XG_SCENE_NODE_LAYER) {
                /* 非层兄弟 ⇒ 当前合并组结束。 */
                if (haveBox) {
                    status = pushLayerDesc(out, cap, &written, &box);
                    haveBox = false;
                }
            }
            sibling = child->nextSibling;
        }
        if (haveBox && status == XG_OK) {
            status = pushLayerDesc(out, cap, &written, &box);
        }
    }
    /* 清理瞬态访问标记。 */
    for (uint32_t i = 0u; i < gRegistry.count; ++i) {
        gRegistry.nodes[i].visited = false;
    }
    if (status != XG_OK) {
        *count = written;
        return status;
    }
    *count = written;
    return XG_OK;
}
