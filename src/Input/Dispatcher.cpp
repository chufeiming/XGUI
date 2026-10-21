/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Dispatcher.cpp
 *  模块:   input（L5 输入与事件） / dispatcher（事件队列与三阶段派发）
 *  职责:   事件队列（分桶 + 限额 + 合并）、三阶段派发、处理器注册表与合并统计
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **命中测试不在本层**：命中属 L7（03 篇 §6.1）——本层不感知控件树，也不
 *      反问任何人"我点到你了吗"。事件的 `target` 由**上层**在事件里给出，本层
 *      据此维护悬停/捕获等可观测状态，并把事件按队列派发出去。
 *
 *      **派发链 = [origin, target]**：三阶段派发需要"目标的祖先链"，而祖先关系
 *      属 L7——L5 不能依赖 L7 的任何公共 API（depscan 禁止向上依赖），公共冻结面
 *      也没有"登记父子关系"的入口。故链根取 `ev->origin`（承载输入的窗口/来源），
 *      链尾取派发目标；中间祖先不在本层知识范围内——上层需要完整捕获/冒泡链时，
 *      应按树顺序逐节点调用 `XgEventQueue_DispatchPhase`（公共头为此专设单阶段口）。
 *
 *      **合并策略是显式登记的表**（03 篇 §4.2）：新增事件类型必须登记，默认保守
 *      （不合并）。合并查找走**开放寻址小表**（合并键 → 队列节点），O(1) 命中，
 *      避免"鼠标狂甩"把队列打满（120 Hz 屏每帧 4–8 条移动事件）。
 *
 *      **队列有硬上限且溢出可观测**：超出限额返回 `XG_INPUT_QUEUE_OVERFLOW`，
 *      **事件未入队**（调用方仍持有所有权），并计入 `XgMergeStats::rejectedCount`
 *      ——丢弃不是静默的。
 *
 *      **限额前置**：分配**之前**先查队列限额与池容量；失败响亮失败（既有错误码），
 *      不静默截断。
 *
 *      **禁递归**：派发链用显式数组（容量 XG_DISPATCH_DEPTH_MAX），深度超限返回
 *      `XG_INPUT_PHASE_INVALID`，不截断派发链。
 *
 *      **取出的事件，其侧表仍然有效**：变长数据（IME 提交串/预编辑串）走侧表，
 *      侧表以**事件序号**为索引。`XgEventQueue_Take` 只把**事件本体**（零指针的
 *      POD）交给调用方，侧表**留在层内索引里**——否则调用方拿到的提交事件将**不含
 *      文本**（提交串就此丢失 ⇒ 中文输入直接坏掉）。侧表的回收仍走既有的一条路径：
 *      调用方把取出的事件派发出去时（`XgEventQueue_Dispatch`），派发器照旧回收该
 *      事件的侧表（"派发后侧表失效"）。**取而弃**（取出不派发）的侧表在进程退出
 *      清扫时归还分配器（不泄漏），但会占用侧表池预算（`XgEventPool_AskStats` 的
 *      `sidecarBytes`/`sidecarLive` 可见）⇒ 池满时 `attachSidecar` **响亮报
 *      XG_OOM**，绝不截断文本。
 *
 *      **返回值的所有权**：`XgEventQueue_Post` 成功后**事件内容的所有权转移给队列**
 *      （调用方不得再访问 event）；失败时所有权仍归调用方。本文件不返回裸指针。
 *
 *      **节点池必须在进程退出时归还（消毒器实测教训）**：队列节点由
 *      `XgMem_Alloc` 分配，淘汰时只进**空闲池**，而空闲池此前**没有任何归还
 *      分配器的出口** ⇒ 进程退出时整批丢失（ASan/LSan 实测 6272 字节 / 16 处
 *      分配泄漏）。修法：**一条释放路径**——节点被淘汰（`releaseNode`）、队列
 *      销毁（`teardownStateLocked`）、进程退出（`ExitSweepGuard`）三者共用
 *      `flushPoolLocked`；被淘汰的节点同时**断开桶内链接**（否则空闲池里仍是一串
 *      互相指向的"活链"，消毒器判成间接泄漏）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、core/mem、core/diag、
 *          input/event、input/dispatcher、input/internal/inputcore（同层与向下）
 *  导出:   XgEventQueue_Post/PostToThread/Dispatch/DispatchPhase/
 *          RegisterHandler/UnregisterHandler/AskCount/SetLimits/AskMergeStats/SetTrace/
 *          Take
 *  不变量: 队列长度 <= 限额；每个在队节点恰在一个桶里；合并索引与在队节点一致；
 *          目标节点在 TARGET 阶段恰被访问一次；派发深度 <= XG_DISPATCH_DEPTH_MAX
 *  线程:   队列与注册表由互斥保护；派发与状态推进限 UI 线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *      2026-10-21  rev2  修队列节点泄漏：抽出 flushPoolLocked 统一归还口 +
 *                    节点淘汰时断链 + 新增 teardownStateLocked/teardownInputState
 *                    + 退出期守卫 ExitSweepGuard
 *      2026-10-22  rev3  新增公共出口 XgEventQueue_Take（队列的"消费"出口——此前
 *                    只有投递与同步派发，事件循环取不走队列里的事件）；摘链逻辑
 *                    抽成 unlinkNodeLocked，与层内消费口 pumpQueue 共用同一条路径
 *============================================================================*/
#include "Input/Internal/InputCore.h"

#include <string.h>

#include <limits>

#include "XGUI/Core/Diag.h"

namespace {

using xgui::input::InputState;
using xgui::input::XgEventNode;
using xgui::input::XgEventSidecar;
using xgui::input::XgMergeKey;
using xgui::input::XgMergeSlot;

/// 节点空闲池的保留条数（超出则归还分配器，避免池无限膨胀）。
constexpr size_t kNodeFreeKeep = 64u;

/// 合并索引的初始槽数。
constexpr size_t kMergeTableInit = 64u;

/// 派发深度计数（**每线程**一份；派发可重入，深度必须按线程计）。
thread_local int32_t t_dispatchDepth = 0;

/// 把 32 位值夹到 16 位有符号区间。
int16_t clampToInt16(int32_t v) {
    if (v > 32767) {
        return static_cast<int16_t>(32767);
    }
    if (v < -32768) {
        return static_cast<int16_t>(-32768);
    }
    return static_cast<int16_t>(v);
}

/// 把 32 位值夹到 [-4096, 4096]（滚轮/滚动合并限幅）。
int32_t clampDelta(int32_t v) {
    if (v > xgui::input::kDeltaClamp) {
        return xgui::input::kDeltaClamp;
    }
    if (v < -xgui::input::kDeltaClamp) {
        return -xgui::input::kDeltaClamp;
    }
    return v;
}

/// 合并键的散列（自 mixes，避免"键分布不均 ⇒ 探测退化"）。
uint32_t mergeHash(const XgMergeKey& key) {
    uint32_t h = static_cast<uint32_t>(key.kind) * 2654435761u;
    h ^= key.a * 40503u;
    h ^= key.b * 2246822519u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    return h;
}

/// 事件类型 → 优先级桶（03 篇 §11.2）。
int32_t bucketFor(XgEventType type, XgPostFlags flags) {
    if ((flags & XG_POST_HIGH) != 0) {
        return xgui::input::kPrioCritical;
    }
    if ((flags & XG_POST_LOW) != 0) {
        return xgui::input::kPrioDeferred;
    }
    switch (type) {
        case XG_EVENT_WINDOW_LOST:
        case XG_EVENT_OBJECT_DESTROYED:
        case XG_EVENT_WIDGET_DESTROY:
        case XG_EVENT_WINDOW_CLOSE_REQ:
            return xgui::input::kPrioCritical;
        case XG_EVENT_TIMER:
            return xgui::input::kPrioTimer;
        case XG_EVENT_ASYNC_COMPLETE:
            return xgui::input::kPrioDeferred;
        default:
            return xgui::input::kPrioInput;
    }
}

/// 清空 L5 的进程级状态（**调用方须已持锁**；定义见文件后段）。
void teardownStateLocked(InputState& st);

/// 退出期清扫守卫（进程退出时把堆块归还分配器）。
///
/// **为什么需要**：L5 的队列节点与侧表都是 `XgMem_Alloc` 出来的堆块，进程退出时
/// 若不清扫，消毒器（ASan/LSan）必报泄漏——与 L0 `XgStore_Shutdown`、L7
/// `XgWidgetCore_Shutdown` 同一类问题（队列节点"只放回空闲池、从不归还分配器"
/// ⇒ 退出时整批丢失）。
///
/// **构造点决定析构顺序（安全性关键）**：守卫在**首次节点分配之后**才构造（见
/// `acquireNode`），而 Core 分配器的进程级互斥（`Mem.cpp` 的 `allocMutex()`）在
/// **首次 `XgMem_Alloc`** 时构造 ⇒ 守卫的析构一定**早于**该互斥的析构 ⇒ 清扫时
/// 调用的 `XgMem_Free` 不会用到已析构的互斥。
struct ExitSweepGuard {
    ~ExitSweepGuard() {
        InputState& st = xgui::input::inputState();
        std::lock_guard<std::mutex> lock(st.mutex);
        teardownStateLocked(st);
    }
};

/// 取队列节点（**调用方须已持锁**；池空则分配）。
XgEventNode* acquireNode(InputState& st) {
    XgEventNode* node = nullptr;
    if (!st.poolFree.empty()) {
        node = st.poolFree.back();
        st.poolFree.pop_back();
    } else {
        const int64_t need = static_cast<int64_t>(sizeof(XgEventNode));
        if (st.poolBytes + need > st.poolCapacity) {
            return nullptr;  /* 限额前置：分配之前先查容量 */
        }
        void* raw = nullptr;
        if (XgMem_Alloc(sizeof(XgEventNode), &raw) != XG_OK) {
            return nullptr;
        }
        node = static_cast<XgEventNode*>(raw);
        st.poolBytes += need;
        st.allocCount += 1;
        /* 首次分配**之后**构造退出期清扫守卫（构造点决定析构顺序，见其注释） */
        static ExitSweepGuard guard;
        (void)guard;
    }
    *node = XgEventNode{};
    node->mergeSlot = 0xFFFFFFFFu;
    st.liveEvents += 1;
    return node;
}

/// 把空闲节点池整体归还分配器（**调用方须已持锁**）。
///
/// @param[in,out] st  输入状态。
/// @param[in]     keep 保留条数上限（0 = 全部归还）。
/// @note **唯一的节点归还出口**：节点被淘汰（`releaseNode`）与队列销毁
///       （`teardownStateLocked`）都走这里 ⇒ 不存在"只放回池、从不归还"的路径。
void flushPoolLocked(InputState& st, size_t keep) {
    if (st.poolFree.size() <= keep) {
        return;
    }
    for (XgEventNode* dead : st.poolFree) {
        st.poolBytes -= static_cast<int64_t>(sizeof(XgEventNode));
        st.freeCount += 1;
        XgMem_Free(dead);
    }
    st.poolFree.clear();
}

/// 归还队列节点（**调用方须已持锁**）。
void releaseNode(InputState& st, XgEventNode* node) {
    if (node == nullptr) {
        return;
    }
    if (st.liveEvents > 0) {
        st.liveEvents -= 1;
    }
    /* 断开桶内链接：被淘汰的节点不得再互相指向（否则空闲池里仍是一串"活链"，
     * 消毒器会把它们判成互相可达的间接泄漏）。 */
    node->next = nullptr;
    node->prev = nullptr;
    node->inQueue = false;
    st.poolFree.push_back(node);
    flushPoolLocked(st, kNodeFreeKeep);
}

/// 重建合并索引（**调用方须已持锁**）。
void rebuildMergeIndex(InputState& st, size_t capacity) {
    size_t cap = kMergeTableInit;
    while (cap < capacity) {
        cap *= 2u;
    }
    st.mergeSlots.assign(cap, XgMergeSlot{});
    for (int32_t b = 0; b < xgui::input::kBucketCount; ++b) {
        for (XgEventNode* n = st.bucketHead[b]; n != nullptr; n = n->next) {
            if (n->key.valid) {
                n->mergeSlot = 0xFFFFFFFFu;
            }
        }
    }
    for (int32_t b = 0; b < xgui::input::kBucketCount; ++b) {
        for (XgEventNode* n = st.bucketHead[b]; n != nullptr; n = n->next) {
            if (!n->key.valid) {
                continue;
            }
            const size_t mask = st.mergeSlots.size() - 1u;
            size_t idx = static_cast<size_t>(mergeHash(n->key)) & mask;
            for (size_t probe = 0; probe <= mask; ++probe) {
                XgMergeSlot& slot = st.mergeSlots[idx];
                if (slot.node == nullptr) {
                    slot.key = n->key;
                    slot.node = n;
                    slot.tombstone = false;
                    n->mergeSlot = static_cast<uint32_t>(idx);
                    break;
                }
                idx = (idx + 1u) & mask;
            }
        }
    }
}

/// 插入合并索引（**调用方须已持锁**；表满则重建扩容后重试）。
void insertMergeIndex(InputState& st, XgEventNode* node) {
    if (!node->key.valid) {
        return;
    }
    for (int32_t attempt = 0; attempt < 4; ++attempt) {
        if (st.mergeSlots.empty()) {
            rebuildMergeIndex(st, kMergeTableInit);
        }
        const size_t mask = st.mergeSlots.size() - 1u;
        size_t idx = static_cast<size_t>(mergeHash(node->key)) & mask;
        size_t hole = static_cast<size_t>(-1);
        for (size_t probe = 0; probe <= mask; ++probe) {
            XgMergeSlot& slot = st.mergeSlots[idx];
            if (slot.node == nullptr) {
                if (hole == static_cast<size_t>(-1)) {
                    hole = idx;
                }
                if (!slot.tombstone) {
                    break;  /* 命中空槽 ⇒ 插入位置确定 */
                }
            } else if (slot.key.sameAs(node->key)) {
                slot.node = node;
                node->mergeSlot = static_cast<uint32_t>(idx);
                return;
            }
            idx = (idx + 1u) & mask;
        }
        if (hole != static_cast<size_t>(-1)) {
            XgMergeSlot& slot = st.mergeSlots[hole];
            slot.key = node->key;
            slot.node = node;
            slot.tombstone = false;
            node->mergeSlot = static_cast<uint32_t>(hole);
            return;
        }
        rebuildMergeIndex(st, st.mergeSlots.size() * 2u);
    }
}

/// 移除合并索引条目（**调用方须已持锁**）。
void removeMergeIndex(InputState& st, XgEventNode* node) {
    if (node->mergeSlot == 0xFFFFFFFFu) {
        return;
    }
    if (node->mergeSlot >= st.mergeSlots.size()) {
        node->mergeSlot = 0xFFFFFFFFu;
        return;
    }
    XgMergeSlot& slot = st.mergeSlots[node->mergeSlot];
    if (slot.node == node) {
        slot.node = nullptr;
        slot.tombstone = true;
        slot.key = XgMergeKey{};
    }
    node->mergeSlot = 0xFFFFFFFFu;
}

/// 查同键节点（**调用方须已持锁**）。
XgEventNode* lookupMergeIndex(InputState& st, const XgMergeKey& key) {
    if (st.mergeSlots.empty() || !key.valid) {
        return nullptr;
    }
    const size_t mask = st.mergeSlots.size() - 1u;
    size_t idx = static_cast<size_t>(mergeHash(key)) & mask;
    for (size_t probe = 0; probe <= mask; ++probe) {
        const XgMergeSlot& slot = st.mergeSlots[idx];
        if (slot.node == nullptr && !slot.tombstone) {
            return nullptr;
        }
        if (slot.node != nullptr && slot.key.sameAs(key)) {
            return slot.node;
        }
        idx = (idx + 1u) & mask;
    }
    return nullptr;
}

/// 队尾入桶（**调用方须已持锁**）。
void enqueueLocked(InputState& st, XgEventNode* node, int32_t bucket) {
    node->bucket = static_cast<uint32_t>(bucket);
    node->inQueue = true;
    node->next = nullptr;
    node->prev = st.bucketTail[bucket];
    if (st.bucketTail[bucket] != nullptr) {
        st.bucketTail[bucket]->next = node;
    } else {
        st.bucketHead[bucket] = node;
    }
    st.bucketTail[bucket] = node;
    st.queueCount += 1;
    if (st.queueCount > st.stats.queuePeak) {
        st.stats.queuePeak = st.queueCount;
    }
}

/// 把节点从其优先级桶里摘下（**调用方须已持锁**）。
///
/// @param[in,out] st   输入状态。
/// @param[in]     node 待摘节点（须在队）。
/// @note **摘链 + 出队计数 + 出合并索引必须一次持锁做完**：分两次取锁时，第二次
///       解引用的是第一次拿到的指针，中间若发生重哈希/节点复用即悬空。
/// @note 摘下的节点**不释放**（交还调用方处置）——释放走 `releaseNode`，
///       以保证"节点池只有一条归还路径"。
void unlinkNodeLocked(InputState& st, XgEventNode* node) {
    if (node->prev != nullptr) {
        node->prev->next = node->next;
    } else {
        st.bucketHead[node->bucket] = node->next;
    }
    if (node->next != nullptr) {
        node->next->prev = node->prev;
    } else {
        st.bucketTail[node->bucket] = node->prev;
    }
    node->next = nullptr;
    node->prev = nullptr;
    node->inQueue = false;
    st.queueCount -= 1;
    removeMergeIndex(st, node);
}

/// 清空 L5 的进程级状态：队列节点、节点池与侧表全部归还分配器（**调用方须已持锁**）。
///
/// @note **唯一的清扫实现**：用例间复位（`resetForTesting`）与进程退出守卫
///       （`ExitSweepGuard`）共用它 ⇒ 只有一条遍历，不会出现"两条路径行为不一致"。
/// @note 队列节点逐个走既有的回收路径（`releaseNode`），空闲池与侧表走各自的
///       归还口（`flushPoolLocked` / `flushSidecarPoolLocked`）——**不新造第二份**。
void teardownStateLocked(InputState& st) {
    /* ① 队列：桶内节点逐个回收（releaseNode ⇒ 断开链接并进空闲池） */
    for (int32_t b = 0; b < xgui::input::kBucketCount; ++b) {
        XgEventNode* node = st.bucketHead[b];
        while (node != nullptr) {
            XgEventNode* next = node->next;
            releaseNode(st, node);
            node = next;
        }
        st.bucketHead[b] = nullptr;
        st.bucketTail[b] = nullptr;
    }
    st.queueCount = 0;
    st.mergeSlots.clear();

    /* ② 空闲节点池：整体归还分配器（池字节回落 ⇒ 限额重新可用） */
    flushPoolLocked(st, 0);

    /* ③ 侧表：在用的与空闲的全部归还分配器 */
    for (auto& entry : st.sidecars) {
        XgEventSidecar* sc = entry.second;
        st.sidecarBytes -= static_cast<int64_t>(sizeof(XgEventSidecar)) +
                           static_cast<int64_t>(sc->capacity);
        st.freeCount += 1;
        XgMem_Free(sc);
    }
    st.sidecars.clear();
    xgui::input::flushSidecarPoolLocked(st, 0);
    st.sidecarLive = 0;
}

/// 取目标的处理器登记项（**调用方须已持锁**）。
bool findHandlerLocked(const InputState& st, XgHandle target, xgui::input::HandlerEntry* out) {
    auto it = st.handlers.find(target);
    if (it == st.handlers.end()) {
        return false;
    }
    if (out != nullptr) {
        *out = it->second;
    }
    return true;
}

/// 队列投递的公共实现（**调用方须已持锁**）。
///
/// @param[in]     st      输入状态。
/// @param[in]     target  派发目标。
/// @param[in]     event   事件内容（成功后所有权转移给队列）。
/// @param[in]     flags   投递标志。
/// @param[in]     owner   归属线程。
/// @param[in,out] stats   合并统计。
XgStatus postLocked(InputState& st, XgHandle target, XgEvent* event, XgPostFlags flags,
                    XgThreadId owner) {
    st.stats.postedCount += 1;

    /* 合并策略：策略表 + 投递标志的覆盖 */
    XgMergePolicy policy = xgui::input::mergePolicyFor(event->type);
    if ((flags & XG_POST_NO_MERGE) != 0) {
        policy = XG_MERGE_NONE;
    } else if ((flags & XG_POST_REPLACE) != 0) {
        policy = XG_MERGE_REPLACE;
    }

    if (policy != XG_MERGE_NONE) {
        const XgMergeKey key = xgui::input::mergeKeyFor(*event);
        XgEventNode* node = lookupMergeIndex(st, key);
        if (node != nullptr) {
            const uint64_t oldSerial = node->ev.serial;
            const uint64_t newSerial = event->serial;
            xgui::input::applyMerge(node->ev, *event, policy);
            node->target = target;
            node->owner = owner;
            node->ev.target = target;
            if (policy == XG_MERGE_REPLACE) {
                /* 覆盖：新内容与新序号接管；旧侧表按旧序号回收 */
                xgui::input::releaseSidecarLocked(oldSerial);
            } else {
                /* 合并：保留原序号与原侧表；新事件的侧表无人接管 ⇒ 回收 */
                node->ev.serial = oldSerial;
                xgui::input::releaseSidecarLocked(newSerial);
            }
            st.stats.mergedCount += 1;
            return XG_OK;
        }
    }

    /* 限额前置：队列满 ⇒ 拒绝并计数（不静默丢） */
    if (st.queueCount >= st.queueLimit) {
        st.stats.rejectedCount += 1;
        return XG_INPUT_QUEUE_OVERFLOW;
    }

    XgEventNode* node = acquireNode(st);
    if (node == nullptr) {
        st.stats.rejectedCount += 1;
        return XG_OOM;
    }
    node->ev = *event;
    node->ev.target = target;
    node->target = target;
    node->owner = owner;
    node->key = xgui::input::mergeKeyFor(*event);
    enqueueLocked(st, node, bucketFor(event->type, flags));
    insertMergeIndex(st, node);
    return XG_OK;
}

}  // namespace

/* ── 投递 ────────────────────────────────────────────────────────────────── */

XgStatus XgEventQueue_Post(XgHandle target, XgEvent* event, XgPostFlags flags) {
    if (event == nullptr || target == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);

    xgui::input::HandlerEntry entry;
    if (!findHandlerLocked(st, target, &entry)) {
        return XG_BAD_PARAM;  /* 目标未登记处理器 ⇒ 无效目标 */
    }
    if (entry.affinity != XgThread_Current()) {
        return XG_WRONG_THREAD;  /* 跨线程投递须走 PostToThread */
    }
    return postLocked(st, target, event, flags, XgThread_Current());
}

XgStatus XgEventQueue_PostToThread(XgThreadId tid, XgEvent* event, XgPostFlags flags) {
    if (event == nullptr || tid == XG_THREAD_INVALID) {
        return XG_BAD_PARAM;
    }
    if (event->target == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!findHandlerLocked(st, event->target, nullptr)) {
        return XG_BAD_PARAM;
    }
    return postLocked(st, event->target, event, flags, tid);
}

/* ── 同步派发 ────────────────────────────────────────────────────────────── */

XgStatus XgEventQueue_Dispatch(XgHandle target, XgEvent* event) {
    return xgui::input::dispatchEvent(target, event, XG_PHASE_COUNT);
}

XgStatus XgEventQueue_DispatchPhase(XgHandle target, XgEvent* event, XgDispatchPhase phase) {
    if (phase >= XG_PHASE_COUNT) {
        return XG_INPUT_PHASE_INVALID;
    }
    return xgui::input::dispatchEvent(target, event, phase);
}

/* ── 处理器注册 ──────────────────────────────────────────────────────────── */

XgStatus XgEventQueue_RegisterHandler(XgHandle target, XgEventHandlerFn fn, void* user) {
    if (target == XG_HANDLE_NULL || fn == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgThreadId self = XgThread_Current();
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    auto it = st.handlers.find(target);
    if (it != st.handlers.end() && it->second.affinity != self) {
        return XG_WRONG_THREAD;  /* 不接管别的线程的处理器 */
    }
    xgui::input::HandlerEntry entry;
    entry.fn = fn;
    entry.user = user;
    entry.affinity = self;
    st.handlers[target] = entry;
    return XG_OK;
}

XgStatus XgEventQueue_UnregisterHandler(XgHandle target) {
    if (target == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    auto it = st.handlers.find(target);
    if (it == st.handlers.end()) {
        return XG_NOT_FOUND;
    }
    st.handlers.erase(it);
    /* 目标注销 ⇒ 捕获与悬停一并解除（不留悬垂引用） */
    if (st.pointer.capture == target) {
        st.pointer.capture = XG_HANDLE_NULL;
    }
    if (st.pointer.hovered == target) {
        st.pointer.hovered = XG_HANDLE_NULL;
    }
    for (auto& session : st.imeSessions) {
        if (session.focus == target) {
            session.focus = XG_HANDLE_NULL;
            if (session.state != XG_IME_SUSPENDED) {
                session.state = XG_IME_SUSPENDED;
            }
        }
    }
    return XG_OK;
}

/* ── 队列观测与限额 ──────────────────────────────────────────────────────── */

int64_t XgEventQueue_AskCount(void) {
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.queueCount;
}

XgStatus XgEventQueue_SetLimits(int64_t queueLimit, int64_t poolCapacity) {
    if (queueLimit < 0 || poolCapacity < 0) {
        return XG_RANGE;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.queueLimit = (queueLimit == 0) ? XG_EVENT_QUEUE_LIMIT : queueLimit;
    st.poolCapacity = (poolCapacity == 0) ? xgui::input::kDefaultPoolBytes : poolCapacity;
    return XG_OK;
}

XgStatus XgEventQueue_AskMergeStats(XgMergeStats* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    *out = st.stats;
    return XG_OK;
}

XgStatus XgEventQueue_SetTrace(bool enabled) {
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.trace = enabled;
    return XG_OK;
}

/* ── 队列消费（取出） ──────────────────────────────────────────────────────── */

XgStatus XgEventQueue_Take(XgEvent* out, int32_t max, int32_t* taken) {
    if (out == nullptr && max == 0) {
        /* **两段式查询**：只报当前队列长度，**不动队列**。
         * 取数与查长度分两次调用 ⇒ 调用方可以先问"有多少"再决定数组大小。 */
        InputState& st = xgui::input::inputState();
        std::lock_guard<std::mutex> lock(st.mutex);
        if (taken != nullptr) {
            /* 队列长度是 int64（限额可调高），对外按 int32 报 ⇒ 夹到上限，绝不溢出 */
            const int64_t n = st.queueCount;
            *taken = (n > static_cast<int64_t>(INT32_MAX)) ? INT32_MAX : static_cast<int32_t>(n);
        }
        return XG_OK;
    }
    if (out == nullptr || max <= 0) {
        return XG_BAD_PARAM;
    }

    int32_t count = 0;
    {
        InputState& st = xgui::input::inputState();
        std::lock_guard<std::mutex> lock(st.mutex);
        /* **取出顺序 = 队列的顺序**：先优先级桶（CRITICAL → INPUT → TIMER → DEFERRED，
         * 03 篇 §11.2），桶内 FIFO。与层内消费口 `pumpQueue` 同一口径 ⇒ 两个消费
         * 出口看到的顺序一致，不会出现"内、外顺序不同"的怪现象。 */
        for (int32_t b = 0; b < xgui::input::kBucketCount && count < max; ++b) {
            XgEventNode* node = st.bucketHead[b];
            while (node != nullptr && count < max) {
                XgEventNode* next = node->next;  /* 摘链会清掉 next ⇒ 先留副本 */
                unlinkNodeLocked(st, node);
                out[count] = node->ev;  /* 事件副本归调用方所有（零指针的 POD 拷贝） */
                ++count;
                releaseNode(st, node);  /* 节点归还空闲池（唯一归还路径） */
                node = next;
            }
        }
    }
    if (taken != nullptr) {
        *taken = count;
    }
    return XG_OK;
}

/* ── 层内：派发核心与设备状态推进 ────────────────────────────────────────── */

namespace xgui {
namespace input {

XgMergePolicy mergePolicyFor(XgEventType type) {
    switch (type) {
        case XG_EVENT_POINTER_MOVE:   return XG_MERGE_REPLACE;
        case XG_EVENT_POINTER_WHEEL:  return XG_MERGE_COALESCE;
        case XG_EVENT_KEY_REPEAT:     return XG_MERGE_COALESCE;
        case XG_EVENT_TOUCH_UPDATE:   return XG_MERGE_REPLACE;
        case XG_EVENT_GESTURE_UPDATE: return XG_MERGE_COALESCE;
        case XG_EVENT_IME_PREEDIT:    return XG_MERGE_REPLACE;
        case XG_EVENT_IME_CANDIDATES: return XG_MERGE_REPLACE;
        case XG_EVENT_SCROLL:         return XG_MERGE_COALESCE;
        case XG_EVENT_WINDOW_RESIZED: return XG_MERGE_REPLACE;
        case XG_EVENT_WINDOW_EXPOSED: return XG_MERGE_UNION;
        default:                      return XG_MERGE_NONE;
    }
}

XgMergeKey mergeKeyFor(const XgEvent& ev) {
    XgMergeKey key;
    key.kind = static_cast<uint16_t>(ev.type);
    /* ⚠ **合并键必须按窗口隔离**：本层的队列是**进程级**的（事件可由任意线程投递），
     *   若只用设备号做键，两个窗口的同设备指针移动会被误合并成一条——一条窗口的
     *   移动事件被另一窗口的移动事件顶掉。故把 `origin`（承载输入的窗口）折进
     *   键里：文档的 (deviceId) 语义保留，同时杜绝跨窗口误合并。 */
    const uint32_t origin = static_cast<uint32_t>(ev.origin & 0xFFFFFFFFu);
    const uint32_t originMix = origin * 2654435761u;
    key.a = origin;
    key.b = 0u;
    switch (ev.type) {
        case XG_EVENT_POINTER_MOVE:
            key.a = originMix ^ ev.u.pointer.deviceId;
            break;
        case XG_EVENT_POINTER_WHEEL:
            key.a = originMix ^ ev.u.pointer.deviceId;
            key.b = ev.u.pointer.button;
            break;
        case XG_EVENT_KEY_REPEAT:
            key.a = originMix ^ ev.u.key.deviceId;
            key.b = ev.u.key.key;
            break;
        case XG_EVENT_TOUCH_UPDATE:
            key.b = (ev.u.touch.count > 0u) ? ev.u.touch.points[0].id : 0u;
            break;
        case XG_EVENT_GESTURE_UPDATE:
            key.a = ev.u.gesture.gestureId;
            break;
        default:
            break;
    }
    key.valid = true;
    return key;
}

void applyMerge(XgEvent& dst, const XgEvent& src, XgMergePolicy policy) {
    switch (policy) {
        case XG_MERGE_REPLACE:
            dst = src;
            break;
        case XG_MERGE_COALESCE:
            switch (src.type) {
                case XG_EVENT_POINTER_WHEEL: {
                    const int32_t dx = static_cast<int32_t>(dst.u.pointer.wheelDeltaX) +
                                       static_cast<int32_t>(src.u.pointer.wheelDeltaX);
                    const int32_t dy = static_cast<int32_t>(dst.u.pointer.wheelDeltaY) +
                                       static_cast<int32_t>(src.u.pointer.wheelDeltaY);
                    dst.u.pointer.wheelDeltaX = clampToInt16(clampDelta(dx));
                    dst.u.pointer.wheelDeltaY = clampToInt16(clampDelta(dy));
                    break;
                }
                case XG_EVENT_SCROLL: {
                    const int64_t dx = static_cast<int64_t>(dst.u.scroll.deltaX) +
                                       static_cast<int64_t>(src.u.scroll.deltaX);
                    const int64_t dy = static_cast<int64_t>(dst.u.scroll.deltaY) +
                                       static_cast<int64_t>(src.u.scroll.deltaY);
                    dst.u.scroll.deltaX = static_cast<int32_t>(clampDelta(
                        static_cast<int32_t>(dx > 32767 ? 32767 : (dx < -32768 ? -32768 : dx))));
                    dst.u.scroll.deltaY = static_cast<int32_t>(clampDelta(
                        static_cast<int32_t>(dy > 32767 ? 32767 : (dy < -32768 ? -32768 : dy))));
                    break;
                }
                case XG_EVENT_GESTURE_UPDATE: {
                    /* scale 连乘（千分比）；rotation/translation 累加 */
                    const int64_t scale =
                        (static_cast<int64_t>(dst.u.gesture.scale) *
                         static_cast<int64_t>(src.u.gesture.scale)) / 1000;
                    const int64_t rot = static_cast<int64_t>(dst.u.gesture.rotation) +
                                        static_cast<int64_t>(src.u.gesture.rotation);
                    const int64_t tx = static_cast<int64_t>(dst.u.gesture.translationX) +
                                       static_cast<int64_t>(src.u.gesture.translationX);
                    const int64_t ty = static_cast<int64_t>(dst.u.gesture.translationY) +
                                       static_cast<int64_t>(src.u.gesture.translationY);
                    dst.u.gesture.scale = static_cast<int32_t>(
                        scale > xgui::input::kScaleClamp ? xgui::input::kScaleClamp : scale);
                    dst.u.gesture.rotation = static_cast<int32_t>(rot > 32767 ? 32767 : rot);
                    dst.u.gesture.translationX = static_cast<int32_t>(tx > 32767 ? 32767 : tx);
                    dst.u.gesture.translationY = static_cast<int32_t>(ty > 32767 ? 32767 : ty);
                    dst.u.gesture.state = src.u.gesture.state;
                    break;
                }
                case XG_EVENT_KEY_REPEAT:
                    /* 冻结载荷没有 repeatCount 字段 ⇒ 取最新（契约缺口见交付报告） */
                    dst.u.key = src.u.key;
                    break;
                default:
                    dst = src;
                    break;
            }
            break;
        case XG_MERGE_UNION: {
            /* 脏区并集（窗口暴露） */
            const int32_t x0 = (dst.u.window.x < src.u.window.x) ? dst.u.window.x : src.u.window.x;
            const int32_t y0 = (dst.u.window.y < src.u.window.y) ? dst.u.window.y : src.u.window.y;
            const int32_t x1 = (dst.u.window.x + dst.u.window.width >
                                src.u.window.x + src.u.window.width)
                                   ? dst.u.window.x + dst.u.window.width
                                   : src.u.window.x + src.u.window.width;
            const int32_t y1 = (dst.u.window.y + dst.u.window.height >
                                src.u.window.y + src.u.window.height)
                                   ? dst.u.window.y + dst.u.window.height
                                   : src.u.window.y + src.u.window.height;
            dst.u.window.x = x0;
            dst.u.window.y = y0;
            dst.u.window.width = x1 - x0;
            dst.u.window.height = y1 - y0;
            break;
        }
        case XG_MERGE_NONE:
        default:
            break;
    }
}

bool isRegisteredTarget(XgHandle target) {
    if (target == XG_HANDLE_NULL) {
        return false;
    }
    InputState& st = inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.handlers.find(target) != st.handlers.end();
}

namespace {

/// 访问链上的一个节点（处理器 + 上下文）。
struct ChainNode {
    XgEventHandlerFn fn = nullptr;
    void*            user = nullptr;
};

/// 派发链的容量（链根 origin + 链尾 target）。
constexpr int32_t kChainMax = 2;

}  // namespace

XgStatus dispatchEvent(XgHandle target, XgEvent* ev, XgDispatchPhase phase) {
    if (ev == nullptr || target == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (static_cast<int32_t>(phase) > static_cast<int32_t>(XG_PHASE_COUNT)) {
        return XG_INPUT_PHASE_INVALID;
    }
    if (t_dispatchDepth >= XG_DISPATCH_DEPTH_MAX) {
        return XG_INPUT_PHASE_INVALID;  /* 深度超限：不截断派发链 */
    }

    ChainNode chain[kChainMax];
    int32_t chainLen = 0;
    bool trace = false;
    {
        InputState& st = inputState();
        std::lock_guard<std::mutex> lock(st.mutex);
        xgui::input::HandlerEntry entry;
        if (!findHandlerLocked(st, target, &entry)) {
            return XG_BAD_PARAM;
        }
        if (entry.affinity != XgThread_Current()) {
            return XG_WRONG_THREAD;
        }
        chainLen = 0;
        /* 链根：origin（非零、不等于目标、且已登记处理器） */
        if (ev->origin != XG_HANDLE_NULL && ev->origin != target) {
            xgui::input::HandlerEntry root;
            if (findHandlerLocked(st, ev->origin, &root)) {
                chain[chainLen].fn = root.fn;
                chain[chainLen].user = root.user;
                chainLen += 1;
            }
        }
        /* 链尾：目标 */
        chain[chainLen].fn = entry.fn;
        chain[chainLen].user = entry.user;
        chainLen += 1;
        trace = st.trace;
    }

    t_dispatchDepth += 1;
    bool rejected = false;
    bool terminated = false;  /* ACCEPT/REJECT ⇒ 终止所有后续阶段 */
    bool swallowed = false;   /* 已被手势认领吞掉（不再送达任何节点） */

    /* 阶段 1：捕获（自根至叶） */
    if (!terminated && (phase == XG_PHASE_CAPTURE || phase == XG_PHASE_COUNT)) {
        for (int32_t i = 0; i < chainLen - 1; ++i) {
            const XgDispatchResult r = chain[i].fn(ev, chain[i].user);
            if (trace) {
                XgDiag_Emit(XG_DIAG_TRACE, XG_OK, "dispatch capture", __FILE__, __LINE__);
            }
            if (r == XG_DISPATCH_ACCEPT || r == XG_DISPATCH_REJECT) {
                terminated = true;
                rejected = (r == XG_DISPATCH_REJECT);
                break;
            }
            if (r == XG_DISPATCH_STOP) {
                break;  /* 结束本阶段，进入下一阶段 */
            }
        }
    }

    /* 阶段 2：目标（目标节点恰被访问一次） */
    if (!terminated && (phase == XG_PHASE_TARGET || phase == XG_PHASE_COUNT)) {
        /* 手势认领优先于送达：已认领的手势吞掉该指针事件（见 03 篇 §9.1）。
         * 识别器只在"事件确实要送达目标"时才被喂入——只跑捕获/冒泡阶段
         * 不推进手势状态机。 */
        swallowed = feedGesture(*ev);
        if (!swallowed) {
            const XgDispatchResult r = chain[chainLen - 1].fn(ev, chain[chainLen - 1].user);
            if (trace) {
                XgDiag_Emit(XG_DIAG_TRACE, XG_OK, "dispatch target", __FILE__, __LINE__);
            }
            if (r == XG_DISPATCH_ACCEPT || r == XG_DISPATCH_REJECT) {
                terminated = true;
                rejected = (r == XG_DISPATCH_REJECT);
            }
        }
    }

    /* 阶段 3：冒泡（自叶至根） */
    if (!swallowed && !terminated && (phase == XG_PHASE_BUBBLE || phase == XG_PHASE_COUNT)) {
        for (int32_t i = chainLen - 2; i >= 0; --i) {
            const XgDispatchResult r = chain[i].fn(ev, chain[i].user);
            if (trace) {
                XgDiag_Emit(XG_DIAG_TRACE, XG_OK, "dispatch bubble", __FILE__, __LINE__);
            }
            if (r == XG_DISPATCH_ACCEPT || r == XG_DISPATCH_REJECT) {
                terminated = true;
                rejected = (r == XG_DISPATCH_REJECT);
                break;
            }
            if (r == XG_DISPATCH_STOP) {
                break;
            }
        }
    }

    t_dispatchDepth -= 1;

    noteDeviceEvent(*ev);
    releaseSidecar(ev);
    {
        InputState& st = inputState();
        std::lock_guard<std::mutex> lock(st.mutex);
        st.stats.dispatchedCount += 1;
    }
    if (rejected) {
        return XG_INPUT_EVENT_REJECTED;
    }
    return XG_OK;
}

void noteDeviceEvent(const XgEvent& ev) {
    InputState& st = inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    switch (ev.type) {
        case XG_EVENT_POINTER_DOWN: {
            st.pointer.buttons |= ev.u.pointer.button;
            st.pointer.x = ev.u.pointer.screenX;
            st.pointer.y = ev.u.pointer.screenY;
            /* 自动捕获：按下时的命中目标即捕获目标（拖拽契约，见 Pointer.h） */
            if (ev.target != XG_HANDLE_NULL) {
                st.pointer.capture = ev.target;
            }
            break;
        }
        case XG_EVENT_POINTER_UP: {
            st.pointer.buttons &= ~ev.u.pointer.button;
            if (st.pointer.capture == ev.target) {
                st.pointer.capture = XG_HANDLE_NULL;
            }
            break;
        }
        case XG_EVENT_POINTER_MOVE: {
            st.pointer.x = ev.u.pointer.screenX;
            st.pointer.y = ev.u.pointer.screenY;
            break;
        }
        case XG_EVENT_POINTER_CANCEL: {
            st.pointer.buttons = 0u;
            st.pointer.capture = XG_HANDLE_NULL;
            break;
        }
        case XG_EVENT_POINTER_ENTER: {
            st.pointer.hovered = ev.target;
            break;
        }
        case XG_EVENT_POINTER_LEAVE: {
            if (st.pointer.hovered == ev.target) {
                st.pointer.hovered = XG_HANDLE_NULL;
            }
            break;
        }
        case XG_EVENT_KEY_DOWN: {
            if (ev.u.key.key < xgui::input::kKeySlotCount) {
                st.keyboard.keyStates[ev.u.key.key] = XG_KEY_STATE_DOWN;
            }
            break;
        }
        case XG_EVENT_KEY_REPEAT: {
            if (ev.u.key.key < xgui::input::kKeySlotCount) {
                st.keyboard.keyStates[ev.u.key.key] = XG_KEY_STATE_REPEAT;
            }
            break;
        }
        case XG_EVENT_KEY_UP: {
            if (ev.u.key.key < xgui::input::kKeySlotCount) {
                st.keyboard.keyStates[ev.u.key.key] = XG_KEY_STATE_UP;
            }
            break;
        }
        case XG_EVENT_TOUCH_BEGIN:
        case XG_EVENT_TOUCH_UPDATE: {
            for (uint32_t i = 0u; i < ev.u.touch.count; ++i) {
                const XgTouchPoint& point = ev.u.touch.points[i];
                bool found = false;
                for (int32_t k = 0; k < st.touch.count; ++k) {
                    if (st.touch.points[k].id == point.id) {
                        st.touch.points[k] = point;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    if (st.touch.count < st.touch.maxPoints) {
                        st.touch.points[st.touch.count] = point;
                        st.touch.count += 1;
                    } else {
                        /* 限额闸门：超限的触点被丢弃并计数（可观测） */
                        st.touch.dropped += 1;
                        st.stats.rejectedCount += 1;
                        XgDiag_Emit(XG_DIAG_WARN, XG_INPUT_TOUCH_LIMIT,
                                    "touch point limit exceeded", __FILE__, __LINE__);
                    }
                }
            }
            break;
        }
        case XG_EVENT_TOUCH_END:
        case XG_EVENT_TOUCH_CANCEL: {
            for (uint32_t i = 0u; i < ev.u.touch.count; ++i) {
                const uint32_t id = ev.u.touch.points[i].id;
                for (int32_t k = 0; k < st.touch.count; ++k) {
                    if (st.touch.points[k].id == id) {
                        for (int32_t j = k; j + 1 < st.touch.count; ++j) {
                            st.touch.points[j] = st.touch.points[j + 1];
                        }
                        st.touch.count -= 1;
                        break;
                    }
                }
            }
            break;
        }
        default:
            break;
    }
}

XgStatus postEvent(XgHandle target, XgEvent* ev, XgPostFlags flags) {
    if (ev == nullptr || target == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    InputState& st = inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!findHandlerLocked(st, target, nullptr)) {
        return XG_BAD_PARAM;
    }
    return postLocked(st, target, ev, flags, XgThread_Current());
}

void resetForTesting(void) {
    InputState& st = inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    /* 节点与侧表全部归还分配器（与退出期守卫共用同一条清扫路径） */
    teardownStateLocked(st);
    st.handlers.clear();
    st.pointer = xgui::input::PointerState{};
    st.keyboard = xgui::input::KeyboardState{};
    st.touch = xgui::input::TouchState{};
    st.gestures.clear();
    st.nextGestureId = 1u;
    st.lastGestureId = 0u;
    st.imeSessions.clear();
    st.stats = XgMergeStats{};
    st.queueLimit = XG_EVENT_QUEUE_LIMIT;
    st.poolCapacity = xgui::input::kDefaultPoolBytes;
    st.trace = false;
}

void teardownInputState(void) {
    InputState& st = inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    teardownStateLocked(st);
}

int64_t pumpQueue(void) {    int64_t dispatched = 0;
    const XgThreadId self = XgThread_Current();
    for (;;) {
        XgEventNode* node = nullptr;
        {
            InputState& st = inputState();
            std::lock_guard<std::mutex> lock(st.mutex);
            for (int32_t b = 0; b < xgui::input::kBucketCount && node == nullptr; ++b) {
                for (XgEventNode* it = st.bucketHead[b]; it != nullptr; it = it->next) {
                    if (it->owner == self) {
                        node = it;
                        break;
                    }
                }
            }
            if (node != nullptr) {
                /* 就地摘链（保持其余节点的相对顺序）；与公共出口 `XgEventQueue_Take`
                 * 共用同一条摘链路径 ⇒ 两个消费出口的队列语义完全一致。 */
                unlinkNodeLocked(st, node);
            }
        }
        if (node == nullptr) {
            break;
        }
        XgEvent ev = node->ev;
        const XgHandle target = node->target;
        {
            InputState& st = inputState();
            std::lock_guard<std::mutex> lock(st.mutex);
            releaseNode(st, node);
        }
        if (dispatchEvent(target, &ev, XG_PHASE_COUNT) == XG_OK) {
            dispatched += 1;
        }
    }
    return dispatched;
}

}  // namespace input
}  // namespace xgui
