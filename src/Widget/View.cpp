/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   View.cpp
 *  模块:   widget（L7 控件与样式） / view（虚拟化视图与行委托）
 *  职责:   虚拟化视图的行窗口计算、节点物化/回收/复用与统计
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **数据项数量与物化节点数量解耦**（09 篇 §8.1）：概念行数可达 10^6，
 *      物化节点数只有"可见窗口 + 余量"。被滚出窗口的行**回收进复用池**
 *      （不销毁）——销毁+重建一个节点的成本（分配、样式编译、a11y 注册、
 *      布局子树）远高于重新绑定。
 *      **可见区间必须与 L6 的滚动位置一致**：本实现向宿主滚动容器问
 *      `XgScroll_AskOffset(parent, XG_SCROLL_AXIS_V, &offset)`，再用
 *      `first = floor(offset / rowHeight)`、
 *      `last = first + ceil(viewportHeight / rowHeight) - 1` 求解窗口。
 *      行高与视口高分别取自 L7 的样式默认值（LINE_HEIGHT）与控件矩形。
 *      三者任一不可得时沿用**回退值**（可由 `XgIView_SetGeometry()` 注入）。
 *
 *      **委托工厂的签名只接受行号**（`XgViewItemFactoryFn`），不接受"待复用
 *      节点"——因此**节点复用由工厂侧完成**（工厂可自行缓存节点），视图侧的
 *      复用池负责两件事：① **不销毁**节点（回收而非销毁）；② 统计复用次数
 *      （工厂返回了视图已见过的节点 ⇒ rebindCount++）。这条边界必须写在
 *      注释里，否则后来者会误以为"池里的节点会自动被用上"。
 *      **窗口同步放在 XgView_AskVisibleRange()**：冻结的 `View.h` 七个导出里
 *      **没有独立的 update/sync 入口**，而窗口必须跟随滚动位置变化——否则
 *      应用滚动后视图永远停在旧窗口。故"问区间"这个唯一会被频繁调用的接口
 *      承担了同步职责（计算 + 物化 + 回收 + 重绑定）。`XgView_AskStats()`
 *      按其头注释保持**纯读**（不触发物化）。该不对称已登记为契约问题。
 *
 *      **热路径零分配**：节点缓冲与复用池在**容量不足时**才扩容（XgMem
 *      走注入分配器），窗口平移本身不分配；双缓冲（nodes/scratch）保证
 *      重建窗口时无需临时数组。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/class、core/mem、core/thread、
 *          draw/rect、layout/scroll、widget/style、widget/widget、
 *          widget/internal/viewimpl（仅允许向下依赖）
 *  导出:   XgView_Create、XgView_SetItemCount、XgView_AskItemCount、
 *          XgView_SetItemFactory、XgView_SetOverscan、
 *          XgView_AskVisibleRange、XgView_AskStats、
 *          XgIView_SetGeometry、XgIView_AskGeometry、XgIView_AskInternalStats、
 *          XgIView_Destroy、XgIView_ResetRegistry
 *  不变量: 物化节点数 <= 可见行数 + 2*overscan；池中节点不持有任何行数据；
 *          回收/绑定不改变节点的结构性属性；可见行区间恒在 [0, 行数-1] 内；
 *          视图句柄的世代号单调递增（复用槽位时继续递增，ABA 防护）
 *  线程:   thread-affine（视图绑定创建线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 虚拟化视图真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *============================================================================*/
#include "Widget/Internal/ViewImpl.h"

#include <string.h>

#include <mutex>

#include "XGUI/Core/Class.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Layout/Scroll.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 视图私有常量 ─────────────────────────────────────────────────────────── */

/// 视图句柄的分区号（L7 控件层私有分区；与 L0 对象表的分区 0 隔离）。
constexpr uint32_t kViewPartition = 0x0000FEu;

/// 默认窗口余量（与 09 篇 §8.1 的默认 2 行一致）。
constexpr int32_t kDefaultOverscan = 2;

/// 默认行高（逻辑像素）——L7 样式层未落地时的回退值。
constexpr float kDefaultRowHeight = 24.0f;

/// 默认视口高（逻辑像素）——L7 布局层未落地时的回退值。
constexpr float kDefaultViewportHeight = 480.0f;

/// 复用池上限（节点句柄数）。超出后遗忘最旧的句柄——节点的生命周期归工厂，
/// 视图**不销毁**节点（09 篇 §8.1 的"回收而非销毁"）。
constexpr int32_t kMaxPooledNodes = 256;

/// 概念行数上限（2^40）。防止"10^6 行"被误写成天文数字导致下游换算溢出。
constexpr int64_t kMaxItemCount = 1099511627776LL;

/// 视图状态（每个视图一份；由其亲和线程独占访问）。
struct ViewState {
    XgHandle           handle;         ///< 视图句柄（分区 kViewPartition）
    XgWidgetKind       kind;           ///< 控件种类（决定默认绘制与 a11y 角色）
    XgHandle           parent;         ///< 宿主控件（通常是滚动容器）
    XgThreadId         affinity;       ///< 亲和线程
    int64_t            itemCount;      ///< 概念行数
    int32_t            overscan;       ///< 窗口余量（额外物化的行数）
    XgViewItemFactoryFn factory;       ///< 行委托工厂（可空）
    void*              factoryUser;    ///< 工厂的用户数据
    float              rowHeight;      ///< 行高（逻辑像素）
    float              viewportHeight; ///< 视口高（逻辑像素）
    float              scrollOffset;   ///< 垂直滚动偏移（逻辑像素）
    int64_t            first;          ///< 可见窗口首行
    int64_t            last;           ///< 可见窗口末行（含）
    int64_t            matFirst;       ///< 物化窗口首行
    int64_t            matLast;        ///< 物化窗口末行（含）
    XgWidget*          nodes;          ///< 物化节点数组（并行于物化窗口）
    XgWidget*          scratch;        ///< 重建窗口用的备用缓冲
    int32_t            nodeCount;      ///< 当前物化节点数
    int32_t            nodeCapacity;   ///< nodes 容量
    int32_t            scratchCapacity;///< scratch 容量
    XgWidget*          pool;           ///< 复用池（已回收、未绑定到行的节点）
    int32_t            poolCount;      ///< 池中节点数
    int32_t            poolCapacity;   ///< 池容量
    int64_t            factoryCalls;   ///< 累计工厂调用次数（"测量次数"）
    XgViewStats        stats;          ///< 对外统计快照
};

/// 视图注册表（进程级；槽位表受锁保护，视图状态由亲和线程独占）。
struct ViewRegistry {
    std::mutex mutex;      ///< 保护槽位表与空闲表
    ViewState** slots;     ///< 槽位数组（每个槽位一个视图状态指针）
    uint8_t*   gens;       ///< 每槽的世代号（槽位复用时继续递增）
    uint32_t   count;      ///< 槽位总数
    uint32_t   capacity;   ///< 槽位容量
    uint32_t*  freeList;   ///< 空闲槽位索引栈（LIFO）
    uint32_t   freeCount;  ///< 空闲槽位数
    uint32_t   freeCapacity;///< 空闲表容量
};

ViewRegistry& registry() {
    static ViewRegistry reg;
    return reg;
}

/* ── 注册表维护 ───────────────────────────────────────────────────────────── */

XgStatus ensureSlotCapacity(ViewRegistry& reg, uint32_t need) {
    if (need <= reg.capacity) {
        return XG_OK;
    }
    uint32_t newCap = (reg.capacity == 0u) ? 16u : reg.capacity;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* raw = nullptr;
    XgStatus st = XgMem_Realloc(reg.slots, sizeof(ViewState*) * static_cast<size_t>(newCap), &raw);
    if (st != XG_OK) {
        return st;
    }
    ViewState** slots = static_cast<ViewState**>(raw);
    memset(slots + reg.capacity, 0, sizeof(ViewState*) * static_cast<size_t>(newCap - reg.capacity));
    reg.slots = slots;

    raw = nullptr;
    st = XgMem_Realloc(reg.gens, static_cast<size_t>(newCap), &raw);
    if (st != XG_OK) {
        return st;
    }
    uint8_t* gens = static_cast<uint8_t*>(raw);
    memset(gens + reg.capacity, 0, static_cast<size_t>(newCap - reg.capacity));
    reg.gens = gens;

    reg.capacity = newCap;
    return XG_OK;
}

XgStatus ensureFreeCapacity(ViewRegistry& reg, uint32_t need) {
    if (need <= reg.freeCapacity) {
        return XG_OK;
    }
    uint32_t newCap = (reg.freeCapacity == 0u) ? 16u : reg.freeCapacity;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* raw = nullptr;
    XgStatus st = XgMem_Realloc(reg.freeList, sizeof(uint32_t) * static_cast<size_t>(newCap), &raw);
    if (st != XG_OK) {
        return st;
    }
    reg.freeList = static_cast<uint32_t*>(raw);
    reg.freeCapacity = newCap;
    return XG_OK;
}

/// 解析视图句柄 → 视图状态（槽位表加锁，状态本身由亲和线程独占）。
XgStatus resolveView(XgView view, ViewState** out) {
    if (view == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    const uint32_t slot = XgHandle_AskSlot(view);
    ViewRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    if (slot >= reg.count) {
        return XG_STALE_HANDLE;
    }
    ViewState* state = reg.slots[slot];
    if (state == nullptr) {
        return XG_STALE_HANDLE;
    }
    if (state->handle != view) {
        /* 世代号或分区不符 ⇒ 悬空句柄（ABA 防护） */
        return XG_STALE_HANDLE;
    }
    *out = state;
    return XG_OK;
}

/// 释放视图状态与其内部缓冲（调用方须持有注册表锁）。
void releaseStateLocked(ViewRegistry& reg, uint32_t slot) {
    ViewState* state = reg.slots[slot];
    if (state == nullptr) {
        return;
    }
    XgMem_Free(state->nodes);
    XgMem_Free(state->scratch);
    XgMem_Free(state->pool);
    XgMem_Free(state);
    reg.slots[slot] = nullptr;
    /* 世代号保留在 reg.gens[slot]：槽位复用时继续递增（ABA 防护）。 */
}

/* ── 视图内部状态维护 ─────────────────────────────────────────────────────── */

XgStatus ensureNodeCapacity(ViewState* state, int32_t need) {
    if (need > state->nodeCapacity) {
        int32_t newCap = (state->nodeCapacity == 0) ? 32 : state->nodeCapacity;
        while (newCap < need) {
            newCap *= 2;
        }
        void* raw = nullptr;
        XgStatus st = XgMem_Realloc(state->nodes,
                                     sizeof(XgWidget) * static_cast<size_t>(newCap), &raw);
        if (st != XG_OK) {
            return st;
        }
        state->nodes = static_cast<XgWidget*>(raw);
        state->nodeCapacity = newCap;
    }
    if (need > state->scratchCapacity) {
        int32_t newCap = (state->scratchCapacity == 0) ? 32 : state->scratchCapacity;
        while (newCap < need) {
            newCap *= 2;
        }
        void* raw = nullptr;
        XgStatus st = XgMem_Realloc(state->scratch,
                                     sizeof(XgWidget) * static_cast<size_t>(newCap), &raw);
        if (st != XG_OK) {
            return st;
        }
        state->scratch = static_cast<XgWidget*>(raw);
        state->scratchCapacity = newCap;
    }
    return XG_OK;
}

/// 回收一个节点进复用池（**不销毁**节点——生命周期归工厂）。
XgStatus pushPool(ViewState* state, XgWidget node) {
    if (node == XG_HANDLE_NULL) {
        return XG_OK;
    }
    if (state->poolCount >= kMaxPooledNodes) {
        /* 池满：遗忘最旧的一个（视图不销毁节点，工厂可自行回收） */
        memmove(&state->pool[0], &state->pool[1],
                sizeof(XgWidget) * static_cast<size_t>(state->poolCount - 1));
        state->poolCount -= 1;
    }
    if (state->poolCount >= state->poolCapacity) {
        int32_t newCap = (state->poolCapacity == 0) ? 16 : state->poolCapacity;
        while (newCap <= state->poolCount && newCap < kMaxPooledNodes) {
            newCap *= 2;
        }
        if (newCap > kMaxPooledNodes) {
            newCap = kMaxPooledNodes;
        }
        void* raw = nullptr;
        XgStatus st = XgMem_Realloc(state->pool,
                                     sizeof(XgWidget) * static_cast<size_t>(newCap), &raw);
        if (st != XG_OK) {
            return st;
        }
        state->pool = static_cast<XgWidget*>(raw);
        state->poolCapacity = newCap;
    }
    state->pool[state->poolCount] = node;
    state->poolCount += 1;
    return XG_OK;
}

/// 视图是否已见过该节点（池中、上一窗口绑定中、或本轮已产出中）——用于判定
/// "复用"而非"新建"。⚠ 必须连**本轮已产出的节点**一起扫：工厂侧若立刻复用
/// 刚产出的节点（典型实现），只看旧窗口会把它误判成"新建"。
bool isKnownNode(const ViewState* state, XgWidget node, int32_t scratchCount) {
    if (node == XG_HANDLE_NULL) {
        return false;
    }
    for (int32_t i = 0; i < state->poolCount; ++i) {
        if (state->pool[i] == node) {
            return true;
        }
    }
    for (int32_t i = 0; i < state->nodeCount; ++i) {
        if (state->nodes[i] == node) {
            return true;
        }
    }
    for (int32_t i = 0; i < scratchCount; ++i) {
        if (state->scratch[i] == node) {
            return true;
        }
    }
    return false;
}

/// 调用委托工厂产出一个行节点（工厂失败时节点留空，不中断整窗同步）。
XgStatus callFactory(ViewState* state, int64_t row, XgWidget* outNode) {
    *outNode = XG_HANDLE_NULL;
    if (state->factory == nullptr) {
        return XG_NOT_IMPLEMENTED;
    }
    state->factoryCalls += 1;
    return state->factory(state->handle, row, outNode, state->factoryUser);
}

/// 同步视口几何：视口高取自宿主控件矩形、行高取自样式默认值、滚动位置取自
/// L6 滚动容器——三者任一不可得时沿用回退值。
///
/// ⚠ **行高不能直接取 LINE_HEIGHT**：样式层当前的 `XG_STYLE_PROP_LINE_HEIGHT`
/// 语义是**倍数**（`XG_STYLE_VALUE_NUMBER`，默认 1.2），不是像素长度；把 1.2
/// 当成"1.2 像素的行高"会让可见窗口瞬间覆盖全部行。故本实现只在 LINE_HEIGHT
/// 是**绝对长度**（`XG_STYLE_VALUE_LENGTH`）时采用它，否则沿用回退值
/// （默认 24 逻辑像素，可经 `XgIView_SetGeometry()` 注入）。样式属性集缺一个
/// 明确的"行高（像素）"属性——已登记为契约问题。
void syncGeometry(ViewState* state) {
    if (state->parent != XG_HANDLE_NULL) {
        XgRectF bounds;
        if (XgWidget_AskBounds(state->parent, &bounds) == XG_OK && bounds.size.height > 0.0f) {
            state->viewportHeight = bounds.size.height;
        }
        float offset = 0.0f;
        if (XgScroll_AskOffset(state->parent, XG_SCROLL_AXIS_V, &offset) == XG_OK
            && offset > 0.0f) {
            /* 宿主是滚动容器 ⇒ 以其滚动位置为准（宿主位置优先于注入值） */
            state->scrollOffset = offset;
        }
        /* 宿主**不是**滚动容器（`XgScroll_AskOffset` 返回 XG_BAD_PARAM）⇒
         * 保留注入缝给出的滚动偏移（`XgIView_SetGeometry`）。
         * ⚠ L6 滚动容器的真实实现在 src/Layout/Scroll.cpp（台账 A-042 的第一步）；
         *   宿主要成为滚动容器，需先 `XgScroll_SetRange/SetOffset` 声明其范围。 */
    }
    XgStyleValue value;
    if (XgStyle_AskDefault(state->kind, XG_STYLE_PROP_LINE_HEIGHT, &value) == XG_OK
        && value.type == XG_STYLE_VALUE_LENGTH && value.length > 0.0f) {
        state->rowHeight = value.length;
    }
}

/// 由滚动位置与视口高求解可见行区间（与 L6 的滚动位置严格一致）。
void computeVisibleRange(const ViewState* state, int64_t* outFirst, int64_t* outLast) {
    if (state->itemCount <= 0) {
        *outFirst = 0;
        *outLast = -1;
        return;
    }
    const float rowHeight = (state->rowHeight > 0.0f) ? state->rowHeight : kDefaultRowHeight;
    const float viewport = (state->viewportHeight > 0.0f) ? state->viewportHeight
                                                          : kDefaultViewportHeight;
    float offset = state->scrollOffset;
    if (offset < 0.0f) {
        offset = 0.0f;
    }
    const float rawFirst = offset / rowHeight;
    int64_t first = 0;
    if (rawFirst >= static_cast<float>(state->itemCount)) {
        first = state->itemCount - 1;
    } else {
        first = static_cast<int64_t>(rawFirst);
    }
    if (first < 0) {
        first = 0;
    }
    int64_t visible = static_cast<int64_t>(viewport / rowHeight) + 1;
    if (visible < 1) {
        visible = 1;
    }
    if (visible > state->itemCount) {
        visible = state->itemCount;
    }
    int64_t last = first + visible - 1;
    if (last > state->itemCount - 1) {
        last = state->itemCount - 1;
    }
    *outFirst = first;
    *outLast = last;
}

void updateStats(ViewState* state) {
    state->stats.itemCount = state->itemCount;
    state->stats.materializedCount = state->nodeCount;
    state->stats.pooledCount = state->poolCount;
    state->stats.visibleFirst = state->first;
    state->stats.visibleLast = state->last;
}

/// 同步物化窗口：可见窗口 ± 余量；离开的行回收进池，新进入的行物化。
XgStatus syncWindow(ViewState* state, bool force) {
    int64_t first = 0;
    int64_t last = -1;
    computeVisibleRange(state, &first, &last);
    state->first = first;
    state->last = last;

    int64_t matFirst = first - state->overscan;
    int64_t matLast = last + state->overscan;
    if (state->itemCount <= 0) {
        matFirst = 0;
        matLast = -1;
    }
    if (matFirst < 0) {
        matFirst = 0;
    }
    if (matLast > state->itemCount - 1) {
        matLast = state->itemCount - 1;
    }
    if (matFirst > matLast) {
        matFirst = 0;
        matLast = -1;
    }

    if (!force && matFirst == state->matFirst && matLast == state->matLast) {
        updateStats(state);
        return XG_OK;
    }

    const int32_t newCount =
        (matLast >= matFirst) ? static_cast<int32_t>(matLast - matFirst + 1) : 0;
    XgStatus st = ensureNodeCapacity(state, newCount);
    if (st != XG_OK) {
        return st;
    }

    /* ① 旧窗口中离开的行 → 回收进复用池（不销毁节点） */
    for (int64_t row = state->matFirst; row <= state->matLast; ++row) {
        if (row >= matFirst && row <= matLast) {
            continue;
        }
        const int64_t idx = row - state->matFirst;
        if (idx < 0 || idx >= state->nodeCount) {
            continue;
        }
        const XgWidget node = state->nodes[static_cast<size_t>(idx)];
        if (node != XG_HANDLE_NULL) {
            if (pushPool(state, node) == XG_OK) {
                state->stats.recycleCount += 1;
            }
        }
    }

    /* ② 构建新窗口：仍在窗口内的行沿用原节点 */
    for (int32_t i = 0; i < newCount; ++i) {
        const int64_t row = matFirst + i;
        const int64_t oldIdx = row - state->matFirst;
        state->scratch[i] = (oldIdx >= 0 && oldIdx < state->nodeCount)
                                ? state->nodes[static_cast<size_t>(oldIdx)]
                                : XG_HANDLE_NULL;
    }

    /* ③ 新进入的行 → 物化（工厂返回已见过的节点 ⇒ 复用计数 +1） */
    for (int32_t i = 0; i < newCount; ++i) {
        if (state->scratch[i] != XG_HANDLE_NULL) {
            continue;
        }
        XgWidget node = XG_HANDLE_NULL;
        (void)callFactory(state, matFirst + i, &node);
        if (node != XG_HANDLE_NULL) {
            if (isKnownNode(state, node, i)) {
                state->stats.rebindCount += 1;
            }
            state->scratch[i] = node;
        }
    }

    /* ④ 交换缓冲（双缓冲 ⇒ 重建窗口无需临时数组，热路径零分配） */
    XgWidget* swap = state->nodes;
    state->nodes = state->scratch;
    state->scratch = swap;
    state->matFirst = matFirst;
    state->matLast = matLast;
    state->nodeCount = newCount;
    updateStats(state);
    return XG_OK;
}

/// 解析 + 亲和校验（公共入口的共同前置）。
XgStatus acquireView(XgView view, ViewState** out) {
    ViewState* state = nullptr;
    XgStatus st = resolveView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    st = XgThread_AssertAffinity(state->affinity);
    if (st != XG_OK) {
        return st;
    }
    *out = state;
    return XG_OK;
}

}  // namespace

extern "C" {

/* ── 冻结的七个公开导出 ───────────────────────────────────────────────────── */

XgStatus XgView_Create(XgWidgetKind kind, XgHandle parent, XgView* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (kind == XG_WIDGET_KIND_NONE || kind >= XG_WIDGET_KIND_KIND_COUNT) {
        return XG_BAD_PARAM;
    }
    if (parent != XG_HANDLE_NULL) {
        XgClass cls = XG_CLASS_INVALID;
        XgStatus st = XgObject_Class(parent, &cls);
        if (st != XG_OK) {
            /* 父句柄悬空（XG_STALE_HANDLE）或跨分区（XG_WRONG_PARTITION） */
            return st;
        }
        XgThreadId tid = XG_THREAD_INVALID;
        st = XgObject_Affinity(parent, &tid);
        if (st != XG_OK) {
            return st;
        }
        if (tid != XG_THREAD_INVALID && tid != XgThread_Current()) {
            return XG_WRONG_THREAD;
        }
    }

    ViewState* state = nullptr;
    XgStatus st = XgMem_Alloc(sizeof(ViewState), reinterpret_cast<void**>(&state));
    if (st != XG_OK) {
        return st;
    }
    memset(state, 0, sizeof(*state));
    state->kind = kind;
    state->parent = parent;
    state->affinity = XgThread_Current();
    state->overscan = kDefaultOverscan;
    state->rowHeight = kDefaultRowHeight;
    state->viewportHeight = kDefaultViewportHeight;
    state->last = -1;
    state->matLast = -1;

    ViewRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        uint32_t slot = 0u;
        if (reg.freeCount > 0u) {
            slot = reg.freeList[reg.freeCount - 1u];
            reg.freeCount -= 1u;
        } else {
            st = ensureSlotCapacity(reg, reg.count + 1u);
            if (st != XG_OK) {
                XgMem_Free(state);
                return st;
            }
            slot = reg.count;
            reg.count += 1u;
            reg.slots[slot] = nullptr;
            reg.gens[slot] = 0u;
        }
        uint8_t gen = static_cast<uint8_t>(reg.gens[slot] + 1u);
        if (gen == 0u) {
            /* 世代号饱和 → 换槽（不复用该槽），与 L0 对象表同纪律 */
            st = ensureSlotCapacity(reg, reg.count + 1u);
            if (st != XG_OK) {
                XgMem_Free(state);
                return st;
            }
            slot = reg.count;
            reg.count += 1u;
            reg.slots[slot] = nullptr;
            reg.gens[slot] = 0u;
            gen = 1u;
        }
        reg.gens[slot] = gen;
        state->handle = XgHandle_Make(slot, gen, kViewPartition);
        reg.slots[slot] = state;
    }
    *out = state->handle;
    return XG_OK;
}

XgStatus XgView_SetItemCount(XgView view, int64_t count) {
    ViewState* state = nullptr;
    XgStatus st = acquireView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (count < 0) {
        return XG_BAD_PARAM;
    }
    if (count > kMaxItemCount) {
        return XG_RANGE;
    }
    state->itemCount = count;
    return syncWindow(state, false);
}

XgStatus XgView_AskItemCount(XgView view, int64_t* out) {
    ViewState* state = nullptr;
    XgStatus st = acquireView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = state->itemCount;
    return XG_OK;
}

XgStatus XgView_SetItemFactory(XgView view, XgViewItemFactoryFn fn, void* user) {
    ViewState* state = nullptr;
    XgStatus st = acquireView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    state->factory = fn;
    state->factoryUser = user;
    /* 工厂更替 ⇒ 既有节点回收并重新物化（否则新工厂永远拿不到节点） */
    return syncWindow(state, true);
}

XgStatus XgView_SetOverscan(XgView view, int32_t overscan) {
    ViewState* state = nullptr;
    XgStatus st = acquireView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (overscan < 0) {
        return XG_BAD_PARAM;
    }
    state->overscan = overscan;
    return syncWindow(state, false);
}

XgStatus XgView_AskVisibleRange(XgView view, int64_t* outFirst, int64_t* outLast) {
    ViewState* state = nullptr;
    XgStatus st = acquireView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (outFirst == nullptr || outLast == nullptr) {
        return XG_BAD_PARAM;
    }
    syncGeometry(state);
    st = syncWindow(state, false);
    if (st != XG_OK) {
        return st;
    }
    if (state->itemCount <= 0 || state->first > state->last) {
        /* 无可见行：区间非法（first > last）——按冻结头的契约返回专用错误码 */
        return XG_WIDGET_VIEW_RANGE_INVALID;
    }
    *outFirst = state->first;
    *outLast = state->last;
    return XG_OK;
}

XgStatus XgView_AskStats(XgView view, XgViewStats* out) {
    ViewState* state = nullptr;
    XgStatus st = acquireView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 纯读：按冻结头的 @note 不在此触发物化 */
    *out = state->stats;
    /* 测量次数 = 委托工厂调用次数（物化一行即调一次工厂 ⇒ 一次测量） */
    out->measureCount = state->factoryCalls;
    return XG_OK;
}

XgStatus XgView_Destroy(XgView view) {
    return XgIView_Destroy(view);
}

XgStatus XgView_Update(XgView view) {
    ViewState* state = nullptr;
    XgStatus st = acquireView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    /* 同步几何（视口高 / 滚动位置 / 行高）后再重算可见窗口 ⇒ 物化节点与新窗口对齐 */
    syncGeometry(state);
    st = syncWindow(state, false);
    if (st != XG_OK) {
        return st;
    }
    (void)XgWidget_QueueRepaint(view);
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIView_SetGeometry(XgView view, const XgIViewGeometry* geometry) {
    ViewState* state = nullptr;
    XgStatus st = acquireView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (geometry == nullptr || geometry->structSize != static_cast<int32_t>(sizeof(XgIViewGeometry))) {
        return XG_BAD_PARAM;
    }
    if (geometry->rowHeight <= 0.0f || geometry->viewportHeight <= 0.0f
        || geometry->scrollOffset < 0.0f) {
        return XG_BAD_PARAM;
    }
    state->rowHeight = geometry->rowHeight;
    state->viewportHeight = geometry->viewportHeight;
    state->scrollOffset = geometry->scrollOffset;
    return XG_OK;
}

XgStatus XgIView_AskGeometry(XgView view, XgIViewGeometry* out) {
    ViewState* state = nullptr;
    XgStatus st = acquireView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->structSize = static_cast<int32_t>(sizeof(XgIViewGeometry));
    out->rowHeight = state->rowHeight;
    out->viewportHeight = state->viewportHeight;
    out->scrollOffset = state->scrollOffset;
    return XG_OK;
}

XgStatus XgIView_AskInternalStats(XgView view, XgIViewInternalStats* out) {
    ViewState* state = nullptr;
    XgStatus st = acquireView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->structSize = static_cast<int32_t>(sizeof(XgIViewInternalStats));
    out->factoryCallCount = state->factoryCalls;
    out->windowFirst = state->matFirst;
    out->windowLast = state->matLast;
    out->nodeCapacity = state->nodeCapacity;
    out->poolCapacity = state->poolCapacity;
    return XG_OK;
}

XgStatus XgIView_Destroy(XgView view) {
    ViewState* state = nullptr;
    XgStatus st = resolveView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    st = XgThread_AssertAffinity(state->affinity);
    if (st != XG_OK) {
        return st;
    }
    ViewRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    const uint32_t slot = XgHandle_AskSlot(view);
    if (slot >= reg.count || reg.slots[slot] == nullptr || reg.slots[slot]->handle != view) {
        return XG_STALE_HANDLE;
    }
    releaseStateLocked(reg, slot);
    st = ensureFreeCapacity(reg, reg.freeCount + 1u);
    if (st == XG_OK) {
        reg.freeList[reg.freeCount] = slot;
        reg.freeCount += 1u;
    }
    return XG_OK;
}

XgStatus XgIView_ResetRegistry(void) {
    ViewRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    for (uint32_t slot = 0u; slot < reg.count; ++slot) {
        releaseStateLocked(reg, slot);
    }
    XgMem_Free(reg.slots);
    XgMem_Free(reg.gens);
    XgMem_Free(reg.freeList);
    reg.slots = nullptr;
    reg.gens = nullptr;
    reg.freeList = nullptr;
    reg.count = 0u;
    reg.capacity = 0u;
    reg.freeCount = 0u;
    reg.freeCapacity = 0u;
    return XG_OK;
}

}  // extern "C"
