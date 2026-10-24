/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Tree.cpp
 *  模块:   widget（L7 控件与样式） / tree（树视图：层级节点、展开折叠与可见行区间）
 *  职责:   树控件的节点层级、展开折叠、选中态、可见行区间与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **树是"有状态的层级模型"，不是"画缩进线的容器"**（09 篇 §2.1）：没有
 *      节点、没有展开态的树只能画出一张静态缩进图。故本实现把"节点—父子—
 *      展开—选中"四组语义固化为类型专属的 API（冻结头），并让每条语义都有
 *      可断言的状态落点。
 *      **展开态是节点的属性，不是树的属性**（09 篇 §4.1）：故展开/折叠的形参
 *      是**节点**；而"可见行区间"是**树**的派生量（依赖展开态与滚动位置），
 *      "某行对应哪个节点"是一次**查询**。二者必须分开表达。
 *
 *      **节点句柄是独立句柄空间**（带世代号）：节点句柄只在所属树内有效，
 *      跨树使用返回 `XG_BAD_PARAM`（冻结头类型说明）。故节点用**独立分区**
 *      （0x0000FD）的槽位表管理，槽位回收时世代号递增 ⇒ 移除后的旧句柄一律
 *      判为 `XG_STALE_HANDLE`（ABA 防护）。
 *      **同级排序稳定**：同级节点按 `sortKey` 升序排列，`sortKey` 相等时按
 *      **插入序**稳定排序（冻结头说明）。排序键在插入时确定——节点没有提供
 *      "改排序键"的接口，故顺序一经确定不再变化。
 *
 *      **可见行区间 = 展开态 × 滚动位置**：可见行号是**剔除了折叠子树**的
 *      行序号，不是节点句柄。滚动位置取自宿主滚动容器（`XgScroll_AskOffset`），
 *      视口高取自控件矩形，行高固定 24 逻辑像素。
 *      **节点即控件**：每个节点对应一个 kind = TREE 的子控件（挂在父节点的
 *      控件之下），注册 `XG_ROLE_TREE_ITEM_DEFAULT` 角色并以节点文本作为可
 *      访问名；展开/选中态写在节点控件上（T16 / T12），故屏幕阅读器能逐级
 *      朗读"层级 + 文本 + 是否展开 + 是否选中"。
 *      **遍历禁递归**（01 篇 L018）：可见行收集、子树移除都用**显式栈**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、layout/scroll、render/paintcmd、
 *          render/paintsink、widget/a11y、widget/interaction、widget/style、
 *          widget/widget、widget/internal/interactionstate、
 *          widget/internal/treeimpl
 *  导出:   XgTree_AddNode、XgTree_RemoveNode、XgTree_SetLabel、XgTree_AskLabel、
 *          XgTree_Expand、XgTree_Collapse、XgTree_AskExpanded、
 *          XgTree_SetSelected、XgTree_AskSelected、XgTree_AskVisibleRows、
 *          XgTree_AskNodeAt、XgTree_AskChildCount、XgITree_DefaultPaint、
 *          XgITree_AskNodeWidget、XgITree_AskNodeCount
 *  不变量: 节点父子关系无环（深度 <= XG_WIDGET_TREE_DEPTH_MAX）；节点句柄在
 *          所属树内唯一；折叠节点的子节点不计入可见行区间；同级节点按
 *          (sortKey, 插入序) 稳定有序
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 树控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *      2026-10-24  rev4  失败契约（E0 通则）：`XgITree_AskNodeWidget` 的空句柄哨兵
 *                      写**下沉到成功路径** —— 解析失败与节点不属于本树不再写出参。
 *============================================================================*/
#include "Widget/Internal/Controls/Data/TreeImpl.h"

#include "Widget/Internal/Controls/ResetRegistry.h"
#include <string.h>

#include <cmath>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Layout/Scroll.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/InteractionState.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 树节点句柄的分区号（独立于控件表的 1 与视图的 0x0000FE）。
constexpr uint32_t kTreeNodePartition = 0x0000FDu;

/// 绘制用画刷槽位数（底色/引导线/标记/高亮）。
constexpr int32_t kBrushSlotCount = 4;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 行高（逻辑像素）。样式层的 LINE_HEIGHT 是**倍数**而非像素长度，故不用它。
constexpr float kRowHeight = 24.0f;

/// 视口高兜底值（控件矩形不可得时用）。
constexpr float kFallbackViewportHeight = 480.0f;

/// 单级缩进量（逻辑像素）。
constexpr float kIndentWidth = 16.0f;

/// 展开标记边长（逻辑像素）。
constexpr float kMarkerSize = 8.0f;

/// 引导线宽度（逻辑像素）。
constexpr float kGuideWidth = 1.0f;

/* ── 数据模型 ─────────────────────────────────────────────────────────── */

/// 一个树节点。
struct TreeNode {
    XgHandle              handle = XG_HANDLE_NULL; ///< 节点句柄
    XgHandle              owner = XG_HANDLE_NULL;  ///< 所属树控件句柄
    XgHandle              parent = XG_HANDLE_NULL;  ///< 父节点句柄（根级为 NULL）
    std::vector<TreeNode*> children;               ///< 子节点（按 (sortKey, 插入序) 排序）
    int32_t               depth = 1;               ///< 深度（根级 = 1）
    int64_t               insertSeq = 0;           ///< 插入序（稳定排序用）
    std::string           label;                   ///< 节点文本
    uint32_t              flags = 0u;              ///< 节点标志位
    int32_t               sortKey = 0;             ///< 同级排序键
    bool                  expanded = false;        ///< 是否展开
    bool                  selected = false;        ///< 是否选中
    XgWidget              widget = XG_HANDLE_NULL; ///< 可访问影子控件（角色 TREE_ITEM）
};

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                        ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr, nullptr, nullptr}; ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                        ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false, false, false};    ///< 颜色是否已记录
};

/// 一棵树的状态（每个树控件一份；由其亲和线程独占访问）。
struct TreeState {
    XgWidget              widget = XG_HANDLE_NULL; ///< 树控件句柄
    std::vector<TreeNode*> roots;                  ///< 根节点（按 (sortKey, 插入序) 排序）
    int64_t                insertCounter = 0;      ///< 插入序计数器
    BrushSet               brushes;                ///< 绘制用画刷
};

/// 树的注册表（进程级；互斥量保护表结构，节点内容由亲和线程独占访问）。
///
/// **树状态按值存放**（不是指针）：`std::unordered_map` 的元素引用在插入/删除
/// 其它元素时**保持有效**，故取出的状态指针在整个调用期间有效；树状态本身
/// 免去手工分配与释放（内核的一切分配走 XgMem/Arena，17 篇 §4）。
/// **节点槽位仍是指针表**：节点要单独回收（子树移除 ⇒ 槽位归还），故节点
/// 走 XgMem 分配 + 显式构造/析构。
struct TreeRegistry {
    ~TreeRegistry();  ///< 进程退出时的兜底清扫（节点是裸指针，必须显式释放）
    std::mutex mutex;                                          ///< 保护 slots/gens/trees
    std::vector<TreeNode*> slots;                              ///< 节点槽位表
    std::vector<uint8_t>   gens;                               ///< 每槽世代号
    std::vector<uint32_t>  freeList;                           ///< 空闲槽位栈
    std::unordered_map<XgHandle, TreeState> trees;             ///< 树控件句柄 → 树状态
};

TreeRegistry& registry() {
    static TreeRegistry reg;
    return reg;
}

/* ── 样式与画刷辅助 ───────────────────────────────────────────────────── */

/// 两个样式色是否相同。
bool sameColor(const XgStyleColor& a, const XgStyleColor& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

/// 分量钳位到 [0,1]。
float clamp01(float v) {
    if (!(v > 0.0f)) {
        return 0.0f;
    }
    if (v > 1.0f) {
        return 1.0f;
    }
    return v;
}

/// 归一化分量 → 8 位通道（四舍五入）。
uint8_t toChannel(float v) {
    return static_cast<uint8_t>(clamp01(v) * 255.0f + 0.5f);
}

/// 取样式默认色（该种类无此属性时用兜底色）。
XgStyleColor defaultColor(XgWidgetKind kind, XgStylePropId prop, const XgStyleColor& fallback) {
    XgStyleValue value;
    if (XgStyle_AskDefault(kind, prop, &value) == XG_OK && value.type == XG_STYLE_VALUE_COLOR) {
        return value.color;
    }
    return fallback;
}

/// 取（必要时重建）某绘制槽位的实色画刷。
XgStatus brushFor(BrushSet* set, int32_t slot, const XgStyleColor& color, const XgBrush** out) {
    if (set == nullptr || out == nullptr || slot < 0 || slot >= kBrushSlotCount) {
        return XG_BAD_PARAM;
    }
    if (set->arena == nullptr) {
        XgStatus st = XgArena_Create(kPaintArenaCapacity, &set->arena);
        if (st != XG_OK) {
            return st;
        }
    }
    if (set->brush[slot] != nullptr && set->hasColor[slot] && sameColor(set->color[slot], color)) {
        *out = set->brush[slot];
        return XG_OK;
    }
    XgColor solid = XgColor_FromRgba(toChannel(color.r), toChannel(color.g), toChannel(color.b),
                                     toChannel(color.a));
    XgBrush* brush = nullptr;
    XgStatus st = XgBrush_CreateSolid(set->arena, &solid, &brush);
    if (st != XG_OK) {
        return st;
    }
    set->brush[slot] = brush;
    set->color[slot] = color;
    set->hasColor[slot] = true;
    *out = brush;
    return XG_OK;
}

/* ── 节点槽位表维护（调用方须已持注册表锁） ───────────────────────────── */

/// 分配一个节点槽位（世代号递增 ⇒ 旧句柄必失效）。
///
/// @param[in]  reg     注册表（已持锁）。
/// @param[out] outGen  新世代号。
/// @param[out] outSlot 新槽位号。
/// @return XG_OK 成功。
///
/// ⚠ **世代号饱和的退役用循环而非递归**（17 篇 L018：禁递归）。槽位数量有界，
/// 故循环必然终止（饱和槽位被逐个跳过）。
XgStatus allocNodeSlot(TreeRegistry& reg, uint8_t* outGen, uint32_t* outSlot) {
    for (;;) {
        uint32_t slot = 0u;
        if (!reg.freeList.empty()) {
            slot = reg.freeList.back();
            reg.freeList.pop_back();
            if (reg.gens[slot] == 0xFFu) {
                /* 世代号饱和 ⇒ 该槽永久退役（不复用），与 L0 对象表同纪律 */
                reg.gens[slot] = 0u;
                continue;
            }
        } else {
            slot = static_cast<uint32_t>(reg.slots.size());
            reg.slots.push_back(nullptr);
            reg.gens.push_back(0u);
        }
        const uint8_t gen = static_cast<uint8_t>(reg.gens[slot] + 1u);
        reg.gens[slot] = gen;
        *outGen = gen;
        *outSlot = slot;
        return XG_OK;
    }
}

/// 释放一个节点槽位（世代号保留，槽位下次复用时继续递增）。
void freeNodeSlot(TreeRegistry& reg, uint32_t slot) {
    if (slot >= reg.slots.size()) {
        return;
    }
    reg.slots[slot] = nullptr;
    reg.freeList.push_back(slot);
}

/// 解析节点句柄（调用方须已持注册表锁）。
///
/// @param[in]  h   节点句柄。
/// @param[out] out 节点指针（失败时不写）。
/// @return XG_OK 成功；XG_BAD_PARAM 句柄为空；XG_STALE_HANDLE 悬空。
XgStatus resolveNodeLocked(TreeRegistry& reg, XgHandle h, TreeNode** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (h == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_AskPartition(h) != kTreeNodePartition) {
        return XG_STALE_HANDLE;  /* 不是本表的句柄 ⇒ 不可能命中 */
    }
    const uint32_t slot = XgHandle_AskSlot(h);
    if (slot >= reg.slots.size()) {
        return XG_STALE_HANDLE;
    }
    TreeNode* node = reg.slots[slot];
    if (node == nullptr || node->handle != h) {
        return XG_STALE_HANDLE;  /* 世代号不符 ⇒ ABA 防护生效 */
    }
    *out = node;
    return XG_OK;
}

/* ── 树的辅助操作（调用方须已持注册表锁） ─────────────────────────────── */

/// 同级排序比较（sortKey 升序；相等时按插入序稳定排序）。
bool nodeLess(const TreeNode* a, const TreeNode* b) {
    if (a->sortKey != b->sortKey) {
        return a->sortKey < b->sortKey;
    }
    return a->insertSeq < b->insertSeq;
}

/// 在有序兄弟表中按序插入（稳定排序）。
void insertSorted(std::vector<TreeNode*>* list, TreeNode* node) {
    size_t pos = 0u;
    while (pos < list->size() && nodeLess((*list)[pos], node)) {
        ++pos;
    }
    list->insert(list->begin() + static_cast<std::ptrdiff_t>(pos), node);
}

/// 从兄弟表中摘除。
void removeFromList(std::vector<TreeNode*>* list, TreeNode* node) {
    for (size_t i = 0u; i < list->size(); ++i) {
        if ((*list)[i] == node) {
            list->erase(list->begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

/// 收集可见节点（折叠子树跳过；**显式栈**，禁递归）。
void collectVisible(const TreeState* state, std::vector<TreeNode*>* out) {
    out->clear();
    std::vector<TreeNode*> stack;
    for (size_t i = state->roots.size(); i > 0u; --i) {
        stack.push_back(state->roots[i - 1u]);
    }
    while (!stack.empty()) {
        TreeNode* node = stack.back();
        stack.pop_back();
        out->push_back(node);
        if (!node->expanded) {
            continue;
        }
        for (size_t i = node->children.size(); i > 0u; --i) {
            stack.push_back(node->children[i - 1u]);
        }
    }
}

/// 释放一个节点及其整棵子树（**显式栈**，禁递归）。
///
/// @param[in] reg  注册表（已持锁）。
/// @param[in] node 待释放的子树根。
void releaseSubtree(TreeRegistry& reg, TreeNode* node) {
    std::vector<TreeNode*> stack;
    stack.push_back(node);
    while (!stack.empty()) {
        TreeNode* current = stack.back();
        stack.pop_back();
        for (TreeNode* child : current->children) {
            stack.push_back(child);
        }
        if (current->widget != XG_HANDLE_NULL) {
            /* 节点控件随子树一起消失（立即销毁优先，忙碌时退化为延迟销毁） */
            if (XgWidget_DestroyNow(current->widget) != XG_OK) {
                (void)XgWidget_RequestDestroy(current->widget);
            }
            current->widget = XG_HANDLE_NULL;
        }
        freeNodeSlot(reg, XgHandle_AskSlot(current->handle));
        current->~TreeNode();
        XgMem_Free(current);
    }
}

/// 求解可见行窗口（**调用方须已持注册表锁**）。
///
/// @param[in]  tree  树控件句柄。
/// @param[in]  state 树状态。
/// @param[out] outFirst 首行行号（失败时不写）。
/// @param[out] outLast  末行行号（含；失败时不写）。
/// @return XG_OK 成功；XG_RANGE 无可见行。
///
/// ⚠ **不能复用公开的 `XgTree_AskVisibleRows()`**：那会再次取注册表锁，
/// 而注册表锁**不可重入**（默认互斥量）⇒ 自死锁。故此处抽成本函数，
/// 公开入口与默认绘制共用。
XgStatus computeVisibleWindowLocked(XgWidget tree, const TreeState* state, int32_t* outFirst,
                                    int32_t* outLast) {
    std::vector<TreeNode*> visible;
    collectVisible(state, &visible);
    if (visible.empty()) {
        return XG_RANGE;  /* 无可见行 ⇒ 区间非法 */
    }
    const int32_t count = static_cast<int32_t>(visible.size());

    /* 视口高：控件矩形；不可得时用兜底值 */
    float viewport = kFallbackViewportHeight;
    XgRectF bounds;
    if (XgWidget_AskBounds(tree, &bounds) == XG_OK && bounds.size.height > 0.0f) {
        viewport = bounds.size.height;
    }
    /* 滚动位置：宿主滚动容器 */
    float offset = 0.0f;
    XgHandle parent = XG_HANDLE_NULL;
    if (XgWidget_AskParent(tree, &parent) == XG_OK && parent != XG_HANDLE_NULL) {
        float scroll = 0.0f;
        if (XgScroll_AskOffset(parent, XG_SCROLL_AXIS_V, &scroll) == XG_OK && scroll > 0.0f) {
            offset = scroll;
        }
    }
    int32_t first = static_cast<int32_t>(offset / kRowHeight);
    if (first < 0) {
        first = 0;
    }
    if (first >= count) {
        first = count - 1;
    }
    int32_t rows = static_cast<int32_t>(viewport / kRowHeight) + 1;
    if (rows < 1) {
        rows = 1;
    }
    int32_t last = first + rows - 1;
    if (last > count - 1) {
        last = count - 1;
    }
    *outFirst = first;
    *outLast = last;
    return XG_OK;
}

/// 校验树控件句柄（存在 + 线程亲和 + 种类正确）。
XgStatus checkTree(XgWidget w, XgWidgetKind* kind) {
    if (w == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgWidget_AskKind(w, kind);
    if (st == XG_WRONG_PARTITION) {
        return XG_BAD_PARAM;  /* 不是控件句柄（分区不符）⇒ 视作无效句柄 */
    }
    if (st != XG_OK) {
        return st;
    }
    if (*kind != XG_WIDGET_KIND_TREE) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 取（必要时创建）树状态（调用方须已持注册表锁）。
TreeState* acquireTreeStateLocked(TreeRegistry& reg, XgWidget w, bool* created) {
    if (created != nullptr) {
        *created = false;
    }
    auto it = reg.trees.find(w);
    if (it != reg.trees.end()) {
        return &it->second;
    }
    TreeState& state = reg.trees[w];
    state.widget = w;
    if (created != nullptr) {
        *created = true;
    }
    return &state;
}

/// 清理已销毁控件的残留状态（惰性清理；调用方须已持注册表锁）。
void purgeStaleLocked(TreeRegistry& reg) {
    if (reg.trees.size() <= kPurgeThreshold) {
        return;
    }
    for (auto it = reg.trees.begin(); it != reg.trees.end(); ) {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        if (XgWidget_AskState(it->first, &state) == XG_STALE_HANDLE) {
            for (TreeNode* root : it->second.roots) {
                releaseSubtree(reg, root);
            }
            XgArena_Destroy(it->second.brushes.arena);
            it = reg.trees.erase(it);
        } else {
            ++it;
        }
    }
}

/// 注册控件的可访问影子（幂等；应用已显式指定角色时不覆盖）。
void ensureSemantics(XgWidget w) {
    XgStatus st = XgA11y_Register(w, XG_ROLE_TREE_DEFAULT);
    (void)st;
}

/// 为节点创建可访问影子控件（kind = TREE；角色 = TREE_ITEM）。
XgStatus createNodeWidget(XgWidget parent, const std::string& label, XgWidget* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = XG_HANDLE_NULL;
    XgWidget item = XG_HANDLE_NULL;
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_TREE, parent, &item);
    if (st != XG_OK) {
        return st;
    }
    st = XgA11y_Register(item, XG_ROLE_TREE_ITEM_DEFAULT);
    if (st != XG_OK && st != XG_A11Y_ROLE_LOCKED && st != XG_A11Y_MAPPING_MISSING) {
        (void)XgWidget_DestroyNow(item);
        return st;
    }
    st = XgA11y_SetName(item, label.c_str());
    if (st != XG_OK && st != XG_A11Y_NOT_REGISTERED) {
        (void)XgWidget_DestroyNow(item);
        return st;
    }
    *out = item;
    return XG_OK;
}

/// 解析节点并校验其归属（调用方须已持注册表锁）。
///
/// @param[in]  reg  注册表。
/// @param[in]  tree 树控件句柄。
/// @param[in]  h    节点句柄。
/// @param[out] out  节点指针（失败时不写）。
/// @return XG_OK 成功；XG_BAD_PARAM 句柄为空或不属于该树；XG_STALE_HANDLE 悬空。
XgStatus resolveOwnedNodeLocked(TreeRegistry& reg, XgWidget tree, XgHandle h, TreeNode** out) {
    TreeNode* node = nullptr;
    XgStatus st = resolveNodeLocked(reg, h, &node);
    if (st != XG_OK) {
        return st;
    }
    if (node->owner != tree) {
        return XG_BAD_PARAM;  /* 跨树使用（冻结头类型说明） */
    }
    *out = node;
    return XG_OK;
}

/// 逻辑像素矩形 → 设备像素矩形（按缩放折算；边界取整）。
XgRectI toDeviceRect(const XgRectF& local, float scale) {
    const float s = (scale > 0.0f) ? scale : 1.0f;
    const float x0 = std::floor(local.origin.x * s);
    const float y0 = std::floor(local.origin.y * s);
    const float x1 = std::ceil((local.origin.x + local.size.width) * s);
    const float y1 = std::ceil((local.origin.y + local.size.height) * s);
    return XgRectI_Make(static_cast<int32_t>(x0), static_cast<int32_t>(y0),
                         static_cast<int32_t>(x1 - x0), static_cast<int32_t>(y1 - y0));
}

/// 发射一条填充矩形命令（设备空间）。
XgStatus emitFillRect(XgPaintCtx* ctx, const XgRectF& local, const XgBrush* brush) {
    if (ctx == nullptr || ctx->cmdSink == nullptr) {
        return XG_BAD_PARAM;
    }
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = toDeviceRect(local, ctx->scale);
    cmd.payload.fillRect.brush = brush;
    return XgPaintSink_Emit(static_cast<XgPaintSink*>(ctx->cmdSink), &cmd);
}

}  // namespace

extern "C" {

/* ── 冻结的十二个公开导出 ─────────────────────────────────────────────── */

XgStatus XgTree_AddNode(XgTree tree, XgTreeNode parent, const XgTreeNodeOpts* spec,
                         XgTreeNode* out) {
    if (spec == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (spec->structSize != static_cast<int32_t>(sizeof(XgTreeNodeOpts))) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    purgeStaleLocked(reg);
    bool treeCreated = false;
    TreeState* state = acquireTreeStateLocked(reg, tree, &treeCreated);
    if (state == nullptr) {
        return XG_OOM;
    }
    if (treeCreated) {
        ensureSemantics(tree);  /* 树本体取 TREE 角色 */
    }

    TreeNode* parentNode = nullptr;
    if (parent != XG_HANDLE_NULL) {
        st = resolveOwnedNodeLocked(reg, tree, parent, &parentNode);
        if (st != XG_OK) {
            return st;
        }
        if ((parentNode->flags & XG_TREE_NODE_FLAG_LEAF) != 0u) {
            return XG_NOT_FOUND;  /* 叶节点没有子节点槽 */
        }
    }
    const int32_t depth = (parentNode != nullptr) ? (parentNode->depth + 1) : 1;
    if (depth > XG_WIDGET_TREE_DEPTH_MAX) {
        return XG_WIDGET_DEPTH_EXCEEDED;
    }

    uint8_t gen = 0u;
    uint32_t slot = 0u;
    st = allocNodeSlot(reg, &gen, &slot);
    if (st != XG_OK) {
        return st;
    }
    /* 节点内存走 XgMem（内核禁裸 new/delete，17 篇 §4）；对象用 placement new
       构造（TreeNode 含 std::vector ⇒ 非平凡类型，不能 memset）。 */
    void* raw = nullptr;
    st = XgMem_Alloc(sizeof(TreeNode), &raw);
    if (st != XG_OK) {
        return st;
    }
    TreeNode* node = new (raw) TreeNode();
    node->handle = XgHandle_Make(slot, gen, kTreeNodePartition);
    node->owner = tree;
    node->parent = (parentNode != nullptr) ? parentNode->handle : XG_HANDLE_NULL;
    node->depth = depth;
    node->insertSeq = state->insertCounter;
    node->label = (spec->label != nullptr) ? std::string(spec->label) : std::string();
    node->flags = spec->flags;
    node->sortKey = spec->sortKey;
    state->insertCounter += 1;

    const XgWidget parentWidget = (parentNode != nullptr) ? parentNode->widget : tree;
    st = createNodeWidget(parentWidget, node->label, &node->widget);
    if (st != XG_OK) {
        freeNodeSlot(reg, slot);
        node->~TreeNode();
        XgMem_Free(node);
        return st;
    }

    reg.slots[slot] = node;
    if (parentNode != nullptr) {
        insertSorted(&parentNode->children, node);
    } else {
        insertSorted(&state->roots, node);
    }
    *out = node->handle;
    return XG_OK;
}

XgStatus XgTree_RemoveNode(XgTree tree, XgTreeNode node) {
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeNode* target = nullptr;
    st = resolveOwnedNodeLocked(reg, tree, node, &target);
    if (st != XG_OK) {
        return st;
    }
    TreeState* state = acquireTreeStateLocked(reg, tree, nullptr);
    if (state == nullptr) {
        return XG_OOM;
    }
    if (target->parent != XG_HANDLE_NULL) {
        TreeNode* parentNode = nullptr;
        st = resolveNodeLocked(reg, target->parent, &parentNode);
        if (st == XG_OK) {
            removeFromList(&parentNode->children, target);
        }
    } else {
        removeFromList(&state->roots, target);
    }
    releaseSubtree(reg, target);
    (void)XgWidget_QueueRepaint(tree);
    return XG_OK;
}

XgStatus XgTree_SetLabel(XgTree tree, XgTreeNode node, const char* label) {
    if (label == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeNode* target = nullptr;
    st = resolveOwnedNodeLocked(reg, tree, node, &target);
    if (st != XG_OK) {
        return st;
    }
    target->label = std::string(label);
    /* 可访问名跟随节点文本 */
    (void)XgA11y_SetName(target->widget, target->label.c_str());
    (void)XgWidget_QueueRepaint(tree);
    return XG_OK;
}

XgStatus XgTree_AskLabel(XgTree tree, XgTreeNode node, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeNode* target = nullptr;
    st = resolveOwnedNodeLocked(reg, tree, node, &target);
    if (st != XG_OK) {
        return st;
    }
    *out = target->label.c_str();
    if (len != nullptr) {
        *len = static_cast<int32_t>(target->label.size());
    }
    return XG_OK;
}

XgStatus XgTree_Expand(XgTree tree, XgTreeNode node) {
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeNode* target = nullptr;
    st = resolveOwnedNodeLocked(reg, tree, node, &target);
    if (st != XG_OK) {
        return st;
    }
    if ((target->flags & XG_TREE_NODE_FLAG_LEAF) != 0u) {
        return XG_READONLY;  /* 叶节点不可展开 */
    }
    target->expanded = true;
    /* T16：展开态经层内状态机写入节点控件 */
    (void)xgui::widget::InteractionSetExpanded(target->widget, true);
    (void)XgWidget_QueueRepaint(tree);
    return XG_OK;
}

XgStatus XgTree_Collapse(XgTree tree, XgTreeNode node) {
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeNode* target = nullptr;
    st = resolveOwnedNodeLocked(reg, tree, node, &target);
    if (st != XG_OK) {
        return st;
    }
    target->expanded = false;
    (void)xgui::widget::InteractionSetExpanded(target->widget, false);
    (void)XgWidget_QueueRepaint(tree);
    return XG_OK;
}

XgStatus XgTree_AskExpanded(XgTree tree, XgTreeNode node, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeNode* target = nullptr;
    st = resolveOwnedNodeLocked(reg, tree, node, &target);
    if (st != XG_OK) {
        return st;
    }
    *out = target->expanded;
    return XG_OK;
}

XgStatus XgTree_SetSelected(XgTree tree, XgTreeNode node, bool on) {
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeNode* target = nullptr;
    st = resolveOwnedNodeLocked(reg, tree, node, &target);
    if (st != XG_OK) {
        return st;
    }
    if ((target->flags & XG_TREE_NODE_FLAG_SELECTABLE) == 0u) {
        return XG_READONLY;  /* 节点不可选择 */
    }
    if (on) {
        /* 单选语义：先清除同树的其它选中节点 */
        std::vector<TreeNode*> stack;
        TreeState* state = acquireTreeStateLocked(reg, tree, nullptr);
        if (state == nullptr) {
            return XG_OOM;
        }
        for (TreeNode* root : state->roots) {
            stack.push_back(root);
        }
        while (!stack.empty()) {
            TreeNode* current = stack.back();
            stack.pop_back();
            if (current != target && current->selected) {
                current->selected = false;
                (void)xgui::widget::InteractionSetSelected(current->widget, false);
            }
            for (TreeNode* child : current->children) {
                stack.push_back(child);
            }
        }
    }
    target->selected = on;
    /* T12：选中态经层内状态机写入节点控件 */
    (void)xgui::widget::InteractionSetSelected(target->widget, on);
    (void)XgWidget_QueueRepaint(tree);
    return XG_OK;
}

XgStatus XgTree_AskSelected(XgTree tree, XgTreeNode node, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeNode* target = nullptr;
    st = resolveOwnedNodeLocked(reg, tree, node, &target);
    if (st != XG_OK) {
        return st;
    }
    *out = target->selected;
    return XG_OK;
}

XgStatus XgTree_AskVisibleRows(XgTree tree, int32_t* outFirst, int32_t* outLast) {
    if (outFirst == nullptr || outLast == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeState* state = acquireTreeStateLocked(reg, tree, nullptr);
    if (state == nullptr) {
        return XG_OOM;
    }
    return computeVisibleWindowLocked(tree, state, outFirst, outLast);
}

XgStatus XgTree_AskNodeAt(XgTree tree, int32_t visibleRow, XgTreeNode* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeState* state = acquireTreeStateLocked(reg, tree, nullptr);
    if (state == nullptr) {
        return XG_OOM;
    }
    std::vector<TreeNode*> visible;
    collectVisible(state, &visible);
    if (visibleRow < 0 || visibleRow >= static_cast<int32_t>(visible.size())) {
        return XG_RANGE;  /* 行号越界 */
    }
    *out = visible[static_cast<size_t>(visibleRow)]->handle;
    return XG_OK;
}

XgStatus XgTree_AskChildCount(XgTree tree, XgTreeNode node, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeNode* target = nullptr;
    st = resolveOwnedNodeLocked(reg, tree, node, &target);
    if (st != XG_OK) {
        return st;
    }
    *out = static_cast<int32_t>(target->children.size());
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgITree_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.trees.find(w);
    if (it == reg.trees.end()) {
        return XG_OK;  /* 节点控件：只承载无障碍语义，不画任何东西 */
    }
    TreeState* state = &it->second;
    if (ctx->cmdSink == nullptr) {
        return XG_OK;
    }
    XgRectF bounds;
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f
        || bounds.size.height <= 0.0f) {
        return XG_OK;  /* 未完成布局：没有可画的矩形 */
    }

    const XgStyleColor backColor = defaultColor(XG_WIDGET_KIND_TREE,
                                                XG_STYLE_PROP_BACKGROUND_COLOR,
                                                XgStyleColor{0.16f, 0.16f, 0.16f, 1.0f});
    const XgStyleColor guideColor = defaultColor(XG_WIDGET_KIND_TREE, XG_STYLE_PROP_BORDER,
                                                 XgStyleColor{0.4f, 0.4f, 0.4f, 1.0f});
    const XgStyleColor selectColor = defaultColor(XG_WIDGET_KIND_TREE, XG_STYLE_PROP_COLOR,
                                                  XgStyleColor{0.25f, 0.45f, 0.75f, 1.0f});
    const XgBrush* backBrush = nullptr;
    XgStatus st = brushFor(&state->brushes, 0, backColor, &backBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* guideBrush = nullptr;
    st = brushFor(&state->brushes, 1, guideColor, &guideBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* selectBrush = nullptr;
    st = brushFor(&state->brushes, 2, selectColor, &selectBrush);
    if (st != XG_OK) {
        return st;
    }

    XgRectF back;
    back.origin.x = 0.0f;
    back.origin.y = 0.0f;
    back.size.width = bounds.size.width;
    back.size.height = bounds.size.height;
    st = emitFillRect(ctx, back, backBrush);
    if (st != XG_OK) {
        return st;
    }

    std::vector<TreeNode*> visible;
    collectVisible(state, &visible);
    int32_t first = 0;
    int32_t last = static_cast<int32_t>(visible.size()) - 1;
    (void)computeVisibleWindowLocked(w, state, &first, &last);
    for (int32_t row = first; row <= last && row < static_cast<int32_t>(visible.size()); ++row) {
        TreeNode* node = visible[static_cast<size_t>(row)];
        const float y = static_cast<float>(row) * kRowHeight;
        if (node->selected) {
            XgRectF band;
            band.origin.x = 0.0f;
            band.origin.y = y;
            band.size.width = bounds.size.width;
            band.size.height = kRowHeight;
            st = emitFillRect(ctx, band, selectBrush);
            if (st != XG_OK) {
                return st;
            }
        }
        /* 缩进引导线：每个祖先层级一条 */
        for (int32_t level = 1; level < node->depth; ++level) {
            XgRectF guide;
            guide.origin.x = static_cast<float>(level) * kIndentWidth;
            guide.origin.y = y;
            guide.size.width = kGuideWidth;
            guide.size.height = kRowHeight;
            st = emitFillRect(ctx, guide, guideBrush);
            if (st != XG_OK) {
                return st;
            }
        }
        /* 展开标记：有子节点时画一个方块 */
        if (!node->children.empty()) {
            XgRectF marker;
            marker.origin.x = static_cast<float>(node->depth - 1) * kIndentWidth;
            marker.origin.y = y + (kRowHeight - kMarkerSize) * 0.5f;
            marker.size.width = kMarkerSize;
            marker.size.height = kMarkerSize;
            st = emitFillRect(ctx, marker, guideBrush);
            if (st != XG_OK) {
                return st;
            }
        }
    }
    return XG_OK;
}

XgStatus XgITree_AskNodeWidget(XgTree tree, XgTreeNode node, XgWidget* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败路径不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则；内部头
     *   `TreeImpl.h` 的 `@param[out] out 节点控件句柄（失败时不写）`）：
     *   解析失败与节点不属于本树两条出口都不得先写空句柄 ⇒ 哨兵写只在**成功路径**。 */
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeNode* target = nullptr;
    st = resolveOwnedNodeLocked(reg, tree, node, &target);
    if (st != XG_OK) {
        return st;
    }
    *out = target->widget;
    return XG_OK;
}

XgStatus XgITree_AskNodeCount(XgTree tree, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTree(tree, &kind);
    if (st != XG_OK) {
        return st;
    }
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    TreeState* state = acquireTreeStateLocked(reg, tree, nullptr);
    if (state == nullptr) {
        return XG_OOM;
    }
    int32_t total = 0;
    std::vector<TreeNode*> stack;
    for (TreeNode* root : state->roots) {
        stack.push_back(root);
    }
    while (!stack.empty()) {
        TreeNode* current = stack.back();
        stack.pop_back();
        total += 1;
        for (TreeNode* child : current->children) {
            stack.push_back(child);
        }
    }
    *out = total;
    return XG_OK;
}

}  // extern "C"

/* ── 注册表清扫（退出时由 L7 关闭流程调用） ──────────────────────────── */

XgStatus XgITree_ResetRegistry(void) {
    TreeRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    /* 节点槽位是**指针表**（节点走 XgMem 分配）⇒ 状态表清空不会释放它们，
     * 必须逐个析构释放（与树自身的节点释放路径同一套做法）。 */
    for (TreeNode* node : reg.slots) {
        if (node != nullptr) {
            node->~TreeNode();
            XgMem_Free(node);
        }
    }
    /* 树状态按值存放 ⇒ 只须显式销毁其画刷 Arena（裸指针）。 */
    for (auto& kv : reg.trees) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    reg.slots.clear();
    reg.gens.clear();
    reg.freeList.clear();
    reg.trees.clear();
    return XG_OK;
}

/* ── 注册表的兜底清扫（进程退出时） ──────────────────────────────────────
 *
 * ⚠ **不能在这里调用本控件的 ResetRegistry**：那会经 registry() 重新取到
 *   **正在析构**的静态对象 ⇒ 未定义行为。静态析构与清扫必须是同一件事。
 */
TreeRegistry::~TreeRegistry() {
    /* 节点槽位是**指针表**（节点走 XgMem 分配）⇒ 必须逐个析构释放。 */
    for (TreeNode* node : slots) {
        if (node != nullptr) {
            node->~TreeNode();
            XgMem_Free(node);
        }
    }
    slots.clear();
    gens.clear();
    freeList.clear();
    /* 树状态按值存放（其析构自动释放成员）⇒ 只须显式销毁其画刷 Arena
     * （arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : trees) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    trees.clear();
}
