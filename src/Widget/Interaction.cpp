/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Interaction.cpp
 *  模块:   widget（L7 控件与样式） / interaction（交互状态机、状态位与拖放）
 *  职责:   交互状态位旁表、09 篇 §4.2 状态转移表、业务手势注册与拖放目标
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **状态是位集合而不是枚举**：状态之间正交共存（hover|focused|checked），
 *      位掩码一次表达组合。故本层用 `uint32_t` 旁表项承载，而不是状态枚举。
 *      **转移表是实现的，不是文档的**：09 篇 §4.2 的 T1–T18 逐条落成函数，
 *      每条都带"强制规则"守卫——DISABLED 置位时交互转移不生效（T1–T8、
 *      T11、T13–T15），BUSY 置位时 T3/T4 被吞（T17）。把这张表做成**代码**
 *      而不是注释，是因为注释里的状态机不会被执行，而 GUI 的状态机错一位
 *      就是"按钮按下去不亮"这种现场极难定位的故障。
 *
 *      **鼠标点击置焦点但不置 focus-visible**（T6）：这是桌面惯例与 Web 的
 *      分歧点——鼠标点过的输入框不该留着键盘焦点环。故指针按下置 FOCUSED、
 *      **清** FOCUS_VISIBLE；只有键盘导航（T7）才置 FOCUS_VISIBLE。
 *      **状态位是"旁表"而非控件节点的字段**：控件节点归控件内核所有
 *      （`Internal/WidgetCore.h`），本层不改它——否则两套旁表会各写一份
 *      状态，互相看不见。本层按控件句柄存旁表项，惰性创建。
 *
 *      **禁递归**：子树查询用显式栈（01 篇 L018）；深度超限返回
 *      `XG_LAYOUT_DEPTH_LIMIT` 而不是爆栈。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、core/diag、
 *          widget/interaction、widget/widget、widget/internal/interactionstate
 *  导出:   XG_STATE_*、XG_PRESSED_HOLD_MS、XgInteractionStats、
 *          XgGestureBinding、XgDropTarget、XgDropCallbackFn、XgInteraction_*、
 *          XgDropTarget_*
 *  不变量: DISABLED 置位时 HOVERED/ACTIVE/FOCUS_VISIBLE 均未置位；
 *          FOCUS_VISIBLE 置位时 FOCUSED 必置位；INDETERMINATE 与 CHECKED 互斥；
 *          外部只能设置白名单语义位（HOVERED/ACTIVE/PRESSED/FOCUS_VISIBLE 不可外设）
 *  线程:   thread-affine（状态绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）；
 *          注册表由互斥量保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 交互状态机真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *      2026-10-24  rev4  E0 补漏（W-P0）：`AskState` 的入口哨兵写下沉到
 *                       `XG_PROPAGATE` **之后**（写在之前＝写在失败路径上）。
 *      2026-10-24  rev5  「导出」字段订正：`XgState_*` → `XG_STATE_*`
 *                       （公共头 Interaction.h rev3 已订正（大小写笔误）⇒ 本 TU
 *                        的层内字段同步；旧名在全仓**代码**里不存在 ⇒ 层内面
 *                        「虚构符号」判据命中；**只改注释，逻辑逐字节未变**）
 *============================================================================*/
#include "Widget/Internal/InteractionState.h"

#include <string.h>

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 外部可设置的状态位白名单。
///
/// 依据 Interaction.h 的说明：HOVERED/ACTIVE/PRESSED/FOCUS_VISIBLE 由状态机
/// 依据输入与焦点事件推导，**外部不可设置**；可设置的是 CHECKED/SELECTED/
/// EXPANDED/READONLY/BUSY 等语义位。DISABLED 一并列入——它是语义位而非
/// 瞬时视觉位，且"T9 置 DISABLED 时强制清 HOVERED/ACTIVE/FOCUS_VISIBLE"
/// 正是它唯一的入口（公共面没有 SetEnabled）。
constexpr uint32_t kSettableBits = XG_STATE_CHECKED | XG_STATE_INDETERMINATE |
                                   XG_STATE_SELECTED | XG_STATE_EXPANDED |
                                   XG_STATE_BUSY | XG_STATE_READONLY |
                                   XG_STATE_DISABLED;

/// 单个控件的交互状态（旁表项）。
struct InteractionEntry {
    uint32_t         bits = XG_STATE_NONE;          ///< 状态位掩码
    uint32_t         version = 0;                   ///< 状态版本号（每次状态位真改变时 +1）
    uint64_t         pressStampMs = 0;              ///< PRESSED 起始时刻（毫秒）
    XgHandle         dropTarget = XG_HANDLE_NULL;   ///< 绑定的拖放目标
    XgDropCallbackFn dropFn = nullptr;              ///< 落点回调
    void*            dropUser = nullptr;            ///< 落点回调用户数据
};

/// 业务手势绑定项（旁表项）。
struct GestureEntry {
    XgHandle              owner = XG_HANDLE_NULL;  ///< 归属控件
    uint32_t              priority = 0;            ///< 同族内仲裁优先级
    std::vector<XgHandle> scope;                   ///< 生效范围
};

/// 拖放目标项（旁表项）。
struct DropTargetEntry {
    std::vector<std::string> mimes;                ///< 可接受的数据类型
};

/// 交互层注册表（进程级；互斥保护）。
///
/// ⚠ 登记在册的例外：GUI 对象天然属于应用而非会话，故交互状态与控件句柄
///   同寿命（01 篇 §2 的"禁静态全局可变状态"在此有与 Core 对象表同构的
///   刻意例外）。进出路径全部加锁，锁粒度是"一次操作"。
struct InteractionRegistry {
    std::mutex                                          mutex;
    std::unordered_map<XgHandle, InteractionEntry>       states;
    std::unordered_map<uint32_t, GestureEntry>           gestures;
    std::unordered_map<XgHandle, DropTargetEntry>        dropTargets;
    XgHandle                                             hoverOwner = XG_HANDLE_NULL;
    XgHandle                                             activeOwner = XG_HANDLE_NULL;
    XgInteractionStats                                   stats{};
    uint32_t                                             dropTargetSlot = 0;
};

InteractionRegistry gRegistry;

/// 校验控件句柄（存在 + 线程亲和 + 非绘制项）。
///
/// @param[in] w 控件句柄。
/// @return XG_OK 有效；XG_BAD_PARAM 句柄为空或不是控件；XG_STALE_HANDLE 悬空；
///         XG_WRONG_THREAD 不属于当前线程。
XgStatus checkWidget(XgWidget w) {
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    return XgWidget_AskState(w, &state);
}

/// 取（或惰性创建）控件的状态项（**调用方须已持锁**）。
///
/// @param[in] w 控件句柄。
/// @return 状态项指针（永不为空）。
InteractionEntry* entryOf(XgWidget w) {
    auto it = gRegistry.states.find(w);
    if (it != gRegistry.states.end()) {
        return &it->second;
    }
    return &gRegistry.states.emplace(w, InteractionEntry()).first->second;
}

/// 置/清一个状态位并累计转移计数（**调用方须已持锁**）。
///
/// @param[in,out] e   状态项。
/// @param[in]     bit 状态位。
/// @param[in]     on  true = 置位；false = 清位。
/// @note **状态版本号在此自增**（A-048 兄弟模块失效通知的一端）：状态位**真的**
///       变了才 +1——重复置同一位不改变版本 ⇒ 样式层不会无谓失效。此处已在锁内
///       ⇒ 自增是原子的；交互层**只写自己的旁表**，从不回调样式引擎 ⇒ 无锁序环。
void applyBit(InteractionEntry* e, uint32_t bit, bool on) {
    const uint32_t before = e->bits;
    if (on) {
        if ((e->bits & bit) == 0u) {
            e->bits |= bit;
            gRegistry.stats.transitionCount++;
        }
    } else {
        if ((e->bits & bit) != 0u) {
            e->bits &= ~bit;
            gRegistry.stats.transitionCount++;
        }
    }
    if (e->bits != before) {
        e->version++;
    }
}

/// 在指定控件上清一个状态位（**调用方须已持锁**；控件无状态项则无操作）。
///
/// @param[in] w   控件句柄。
/// @param[in] bit 状态位。
void clearBitOn(XgHandle w, uint32_t bit) {
    auto it = gRegistry.states.find(w);
    if (it != gRegistry.states.end()) {
        applyBit(&it->second, bit, false);
    }
}

}  // namespace

namespace xgui {
namespace widget {

uint32_t InteractionStateBits(XgWidget w) {
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    auto it = gRegistry.states.find(w);
    if (it == gRegistry.states.end()) {
        return XG_STATE_NONE;
    }
    return it->second.bits;
}

uint32_t InteractionStateVersion(XgWidget w) {
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    auto it = gRegistry.states.find(w);
    if (it == gRegistry.states.end()) {
        return 0u;
    }
    return it->second.version;
}

uint32_t InteractionStateSnapshot(XgWidget w, uint32_t* versionOut) {
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    auto it = gRegistry.states.find(w);
    if (it == gRegistry.states.end()) {
        if (versionOut != nullptr) {
            *versionOut = 0u;
        }
        return XG_STATE_NONE;
    }
    if (versionOut != nullptr) {
        *versionOut = it->second.version;
    }
    return it->second.bits;
}

/* ── 状态转移（09 篇 §4.2） ─────────────────────────────────────────────── */

XgStatus InteractionPointerEnter(XgWidget w) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    if ((e->bits & XG_STATE_DISABLED) != 0u) {
        return XG_OK;  /* 强制规则：DISABLED 下交互转移不生效 */
    }
    if (gRegistry.hoverOwner != XG_HANDLE_NULL && gRegistry.hoverOwner != w) {
        clearBitOn(gRegistry.hoverOwner, XG_STATE_HOVERED);
    }
    applyBit(e, XG_STATE_HOVERED, true);
    gRegistry.hoverOwner = w;
    return XG_OK;
}

XgStatus InteractionPointerLeave(XgWidget w) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    applyBit(e, XG_STATE_HOVERED, false);
    if (gRegistry.hoverOwner == w) {
        gRegistry.hoverOwner = XG_HANDLE_NULL;
    }
    return XG_OK;
}

XgStatus InteractionPointerDown(XgWidget w, uint64_t nowMs) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    if ((e->bits & XG_STATE_DISABLED) != 0u) {
        return XG_OK;
    }
    if ((e->bits & XG_STATE_BUSY) == 0u) {
        applyBit(e, XG_STATE_ACTIVE, true);
        gRegistry.activeOwner = w;
    }
    /* T6：鼠标点击也置焦点，但**不置** FOCUS_VISIBLE；
     * 反过来，鼠标交互会**清掉**键盘导航留下的 focus-visible
     * （Web/GTK 同款语义：点过的输入框不留键盘焦点环）。 */
    applyBit(e, XG_STATE_FOCUSED, true);
    applyBit(e, XG_STATE_FOCUS_VISIBLE, false);
    e->pressStampMs = nowMs;
    return XG_OK;
}

XgStatus InteractionPointerUp(XgWidget w, bool inside, uint64_t nowMs) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    if ((e->bits & XG_STATE_DISABLED) != 0u) {
        return XG_OK;
    }
    applyBit(e, XG_STATE_ACTIVE, false);
    if (gRegistry.activeOwner == w) {
        gRegistry.activeOwner = XG_HANDLE_NULL;
    }
    if ((e->bits & XG_STATE_BUSY) != 0u) {
        return XG_OK;  /* T17：BUSY 吞掉 T4（不产生 PRESSED） */
    }
    if (inside) {
        applyBit(e, XG_STATE_PRESSED, true);
        e->pressStampMs = nowMs;
    }
    return XG_OK;
}

XgStatus InteractionFocusIn(XgWidget w, bool viaKeyboard) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    if ((e->bits & XG_STATE_DISABLED) != 0u) {
        return XG_OK;
    }
    applyBit(e, XG_STATE_FOCUSED, true);
    applyBit(e, XG_STATE_FOCUS_VISIBLE, viaKeyboard);
    return XG_OK;
}

XgStatus InteractionFocusOut(XgWidget w) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    applyBit(e, XG_STATE_FOCUSED, false);
    applyBit(e, XG_STATE_FOCUS_VISIBLE, false);
    return XG_OK;
}

XgStatus InteractionDragClaim(XgWidget w) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    if ((e->bits & XG_STATE_DISABLED) != 0u) {
        return XG_OK;
    }
    applyBit(e, XG_STATE_DRAGGING, true);
    gRegistry.stats.dragBeginCount++;
    gRegistry.stats.gestureClaimCount++;
    return XG_OK;
}

XgStatus InteractionDragEnd(XgWidget w) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    applyBit(e, XG_STATE_DRAGGING, false);
    return XG_OK;
}

XgStatus InteractionDropHover(XgWidget w) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    if ((e->bits & XG_STATE_DISABLED) != 0u) {
        return XG_OK;
    }
    applyBit(e, XG_STATE_DROP_TARGET, true);
    return XG_OK;
}

XgStatus InteractionDropLeave(XgWidget w) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    applyBit(e, XG_STATE_DROP_TARGET, false);
    return XG_OK;
}

XgStatus InteractionSetChecked(XgWidget w, bool on) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    if (on) {
        applyBit(e, XG_STATE_INDETERMINATE, false);  /* S3：三态互斥 */
    }
    applyBit(e, XG_STATE_CHECKED, on);
    return XG_OK;
}

XgStatus InteractionSetIndeterminate(XgWidget w, bool on) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    if (on) {
        applyBit(e, XG_STATE_CHECKED, false);  /* S3：三态互斥 */
    }
    applyBit(e, XG_STATE_INDETERMINATE, on);
    return XG_OK;
}

XgStatus InteractionSetSelected(XgWidget w, bool on) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    applyBit(e, XG_STATE_SELECTED, on);
    return XG_OK;
}

XgStatus InteractionSetExpanded(XgWidget w, bool on) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    applyBit(e, XG_STATE_EXPANDED, on);
    return XG_OK;
}

XgStatus InteractionTick(uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    for (auto& kv : gRegistry.states) {
        InteractionEntry& e = kv.second;
        if ((e.bits & XG_STATE_PRESSED) == 0u) {
            continue;
        }
        if (nowMs < e.pressStampMs) {
            continue;
        }
        if ((nowMs - e.pressStampMs) >= static_cast<uint64_t>(XG_PRESSED_HOLD_MS)) {
            applyBit(&e, XG_STATE_PRESSED, false);
        }
    }
    return XG_OK;
}

XgStatus InteractionDeliverDrop(XgWidget w, const char* mimeType, const void* data,
                                int32_t bytes) {
    XG_PROPAGATE(checkWidget(w));
    XgDropCallbackFn fn = nullptr;
    void* user = nullptr;
    {
        std::lock_guard<std::mutex> lock(gRegistry.mutex);
        auto it = gRegistry.states.find(w);
        if (it == gRegistry.states.end() || it->second.dropFn == nullptr) {
            return XG_NOT_FOUND;
        }
        fn = it->second.dropFn;
        user = it->second.dropUser;
    }
    XgStatus st = fn(w, mimeType, data, bytes, user);
    if (st == XG_OK) {
        std::lock_guard<std::mutex> lock(gRegistry.mutex);
        gRegistry.stats.dropAcceptCount++;
    }
    return st;
}

XgStatus InteractionGestureRejected(uint32_t gestureId) {
    if (gestureId == 0u) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    gRegistry.stats.gestureRejectCount++;
    return XG_OK;
}

}  // namespace widget
}  // namespace xgui

/* ───────────────────────────────────────────────────────────────────────────
 * Interaction.h 的公开导出
 * -------------------------------------------------------------------------- */

XgStatus XgInteraction_AskState(XgWidget w, uint32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkWidget(w));
    /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则）：哨兵写必须在
     *   `XG_PROPAGATE` **之后** —— 写在之前就是"写在失败路径上"（句柄无效时
     *   出参已被改写 ⇒ 调用方拿不到半写状态）。
     *   这里是**成功路径**的哨兵：该控件无交互状态条目 ⇒ 状态为 NONE。 */
    *out = XG_STATE_NONE;
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    auto it = gRegistry.states.find(w);
    if (it != gRegistry.states.end()) {
        *out = it->second.bits;
    }
    return XG_OK;
}

XgStatus XgInteraction_SetState(XgWidget w, uint32_t bits, bool on) {
    XG_PROPAGATE(checkWidget(w));
    if ((bits & ~kSettableBits) != 0u) {
        return XG_BAD_PARAM;  /* 含不可外部设置的状态位 */
    }
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    if (on && (bits & XG_STATE_DISABLED) != 0u) {
        /* T9：置 DISABLED 时强制清 HOVERED/ACTIVE/FOCUS_VISIBLE */
        applyBit(e, XG_STATE_HOVERED, false);
        applyBit(e, XG_STATE_ACTIVE, false);
        applyBit(e, XG_STATE_FOCUS_VISIBLE, false);
        if (gRegistry.hoverOwner == w) {
            gRegistry.hoverOwner = XG_HANDLE_NULL;
        }
        if (gRegistry.activeOwner == w) {
            gRegistry.activeOwner = XG_HANDLE_NULL;
        }
    }
    if (on && (bits & XG_STATE_INDETERMINATE) != 0u) {
        applyBit(e, XG_STATE_CHECKED, false);  /* S3 */
    }
    if (on && (bits & XG_STATE_CHECKED) != 0u) {
        applyBit(e, XG_STATE_INDETERMINATE, false);  /* S3 */
    }
    applyBit(e, bits, on);
    return XG_OK;
}

XgStatus XgInteraction_AskChildState(XgWidget w, uint32_t mask, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkWidget(w));

    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    /* 显式栈遍历控件子树（禁递归）；深度超限返回明确错误而不是爆栈 */
    bool found = false;
    std::vector<std::pair<XgHandle, int32_t>> stack;
    stack.emplace_back(w, 0);
    while (!stack.empty()) {
        const std::pair<XgHandle, int32_t> top = stack.back();
        stack.pop_back();
        const XgHandle cur = top.first;
        const int32_t depth = top.second;
        if (depth > XG_WIDGET_TREE_DEPTH_MAX) {
            return XG_LAYOUT_DEPTH_LIMIT;
        }
        auto it = gRegistry.states.find(cur);
        if (it != gRegistry.states.end() && (it->second.bits & mask) != 0u) {
            found = true;
            break;
        }
        int32_t count = 0;
        if (XgWidget_AskChildren(cur, nullptr, 0, &count) != XG_OK || count <= 0) {
            continue;
        }
        std::vector<XgHandle> kids(static_cast<size_t>(count));
        if (XgWidget_AskChildren(cur, kids.data(), count, &count) != XG_OK) {
            continue;
        }
        for (int32_t i = 0; i < count; ++i) {
            stack.emplace_back(kids[static_cast<size_t>(i)], depth + 1);
        }
    }
    /* 成功路径才写出参（失败路径一律不写 ⇒ 调用方拿不到半写状态）。 */
    *out = found;
    return XG_OK;
}

XgStatus XgInteraction_RegisterGesture(const XgGestureBinding* binding) {
    if (binding == nullptr) {
        return XG_BAD_PARAM;
    }
    if (binding->structSize != static_cast<int32_t>(sizeof(XgGestureBinding))) {
        return XG_BAD_PARAM;
    }
    if (binding->gestureId == 0u) {
        return XG_BAD_PARAM;
    }
    if (binding->scopeCount < 0) {
        return XG_BAD_PARAM;
    }
    if (binding->scopeCount > 0 && binding->scope == nullptr) {
        return XG_BAD_PARAM;
    }
    if (binding->owner != XG_HANDLE_NULL) {
        XG_PROPAGATE(checkWidget(binding->owner));
    }
    for (int32_t i = 0; i < binding->scopeCount; ++i) {
        XG_PROPAGATE(checkWidget(binding->scope[i]));
    }
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    if (gRegistry.gestures.find(binding->gestureId) != gRegistry.gestures.end()) {
        return XG_ALREADY_EXISTS;
    }
    GestureEntry entry;
    entry.owner = binding->owner;
    entry.priority = binding->priority;
    if (binding->scopeCount > 0) {
        entry.scope.assign(binding->scope, binding->scope + binding->scopeCount);
    }
    gRegistry.gestures.emplace(binding->gestureId, entry);
    return XG_OK;
}

XgStatus XgInteraction_UnregisterGesture(uint32_t gestureId) {
    if (gestureId == 0u) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    auto it = gRegistry.gestures.find(gestureId);
    if (it == gRegistry.gestures.end()) {
        return XG_NOT_FOUND;
    }
    gRegistry.gestures.erase(it);
    return XG_OK;
}

XgStatus XgDropTarget_Create(XgDropTarget* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = XG_HANDLE_NULL;
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    const uint32_t slot = gRegistry.dropTargetSlot++;
    const XgHandle handle = XgHandle_Make(slot, static_cast<uint8_t>(1),
                                          xgui::widget::kInternalPartition);
    gRegistry.dropTargets.emplace(handle, DropTargetEntry());
    *out = handle;
    return XG_OK;
}

XgStatus XgDropTarget_AddMime(XgDropTarget target, const char* mimeType) {
    if (mimeType == nullptr || mimeType[0] == '\0') {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    auto it = gRegistry.dropTargets.find(target);
    if (it == gRegistry.dropTargets.end()) {
        return XG_STALE_HANDLE;
    }
    for (const std::string& mime : it->second.mimes) {
        if (mime == mimeType) {
            return XG_ALREADY_EXISTS;
        }
    }
    it->second.mimes.emplace_back(mimeType);
    return XG_OK;
}

XgStatus XgInteraction_SetDropTarget(XgWidget w, XgDropTarget target) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    if (target != XG_HANDLE_NULL &&
        gRegistry.dropTargets.find(target) == gRegistry.dropTargets.end()) {
        return XG_STALE_HANDLE;
    }
    InteractionEntry* e = entryOf(w);
    e->dropTarget = target;
    return XG_OK;
}

XgStatus XgInteraction_SetDropCallback(XgWidget w, XgDropCallbackFn fn, void* user) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    InteractionEntry* e = entryOf(w);
    e->dropFn = fn;
    e->dropUser = user;
    return XG_OK;
}

XgStatus XgInteraction_AskStats(XgInteractionStats* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(gRegistry.mutex);
    *out = gRegistry.stats;
    return XG_OK;
}
