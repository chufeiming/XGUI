/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Scroll.cpp
 *  模块:   layout（L6 布局） / scroll（滚动容器与虚拟化策略）
 *  职责:   滚动容器的轴、范围、偏移、锚点保持与虚拟化估算策略（真实实现）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **L6 布局层的第一块真实实现**（台账 A-042：7 个公共头原本零实现）。
 *      本文件只实现**滚动容器**这一半：它独立、且是 L7 的树/列表/视图
 *      "可见窗口跟随宿主滚动位置"的必要条件——那三者都向宿主问偏移。
 *
 *      **范围变化会把偏移夹回新范围**（Scroll.h 的 @note）：范围收窄时若不
 *      夹，偏移会越界，随后按偏移求出的可见区间就是错的。
 *
 *      **锚点恢复是"按范围增量"的近似**：真正的精确恢复需要布局引擎给出
 *      锚点项的新几何（L6 布局求解器尚未实现）⇒ 当前按"锚点记录时的最大
 *      偏移"与"当前最大偏移"之差调整偏移——这正是"锚点之上的内容变高/变矮"
 *      的常见情形。**近似是写进契约的，不是静默的**（见 RestoreAnchor 的 @note）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、layout/scroll
 *          （仅允许向下依赖）
 *  导出:   XgScroll_SetRange、XgScroll_AskRange、XgScroll_SetOffset、
 *          XgScroll_AskOffset、XgScroll_SetOverscan、XgScroll_SetStrategy、
 *          XgScroll_AskAnchor、XgScroll_RestoreAnchor、XgScroll_Release
 *  不变量: offset ∈ [min, max]；min <= max；overscan >= 0；
 *          anchor.itemIndex >= -1
 *  线程:   thread-affine（每个滚动容器绑定首次设置它的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 滚动容器真实实现：清偿台账 A-042 的第一步）
 *============================================================================*/
#include "Layout/Internal/ScrollState.h"

#include <string.h>

#include "XGUI/Core/Thread.h"
#include "XGUI/Layout/Scroll.h"

using xgui::layout::ScrollRegistry;
using xgui::layout::ScrollState;
using xgui::layout::scrollAxisIndex;
using xgui::layout::scrollClamp;
using xgui::layout::scrollRegistry;
using xgui::layout::withScrollState;

/* ── Scroll.h 的公开导出 ─────────────────────────────────────────────────── */

XgStatus XgScroll_SetRange(XgHandle scroll, XgScrollAxis axis, float min, float max) {
    if (max < min) {
        max = min;  /* max < min 时按 min 处理（Scroll.h 的 @note） */
    }
    return withScrollState(scroll, axis, true,
                           [axis, min, max](ScrollState& state) -> XgStatus {
        xgui::layout::AxisState& ax = state.axis[scrollAxisIndex(axis)];
        ax.min = min;
        ax.max = max;
        /* 范围变化把偏移夹回新范围（不报错） */
        ax.offset = scrollClamp(ax.offset, ax.min, ax.max);
        return XG_OK;
    });
}

XgStatus XgScroll_AskRange(XgHandle scroll, XgScrollAxis axis, float* outMin, float* outMax) {
    if (outMin == nullptr || outMax == nullptr) {
        return XG_BAD_PARAM;
    }
    return withScrollState(scroll, axis, false,
                           [axis, outMin, outMax](ScrollState& state) -> XgStatus {
        const xgui::layout::AxisState& ax = state.axis[scrollAxisIndex(axis)];
        *outMin = ax.min;
        *outMax = ax.max;
        return XG_OK;
    });
}

XgStatus XgScroll_SetOffset(XgHandle scroll, XgScrollAxis axis, float offset) {
    return withScrollState(scroll, axis, true,
                           [axis, offset](ScrollState& state) -> XgStatus {
        xgui::layout::AxisState& ax = state.axis[scrollAxisIndex(axis)];
        ax.offset = scrollClamp(offset, ax.min, ax.max);
        return XG_OK;
    });
}

XgStatus XgScroll_AskOffset(XgHandle scroll, XgScrollAxis axis, float* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    return withScrollState(scroll, axis, false,
                           [axis, out](ScrollState& state) -> XgStatus {
        *out = state.axis[scrollAxisIndex(axis)].offset;
        return XG_OK;
    });
}

XgStatus XgScroll_SetOverscan(XgHandle scroll, int32_t overscan) {
    if (overscan < 0) {
        return XG_BAD_PARAM;
    }
    return withScrollState(scroll, XG_SCROLL_AXIS_V, true,
                           [overscan](ScrollState& state) -> XgStatus {
        state.overscan = overscan;
        return XG_OK;
    });
}

XgStatus XgScroll_SetStrategy(XgHandle scroll, XgScrollStrategy strategy) {
    if (strategy != XG_SCROLL_STRATEGY_FIXED && strategy != XG_SCROLL_STRATEGY_ESTIMATE
        && strategy != XG_SCROLL_STRATEGY_MEASURE) {
        return XG_BAD_PARAM;
    }
    return withScrollState(scroll, XG_SCROLL_AXIS_V, true,
                           [strategy](ScrollState& state) -> XgStatus {
        state.strategy = strategy;
        return XG_OK;
    });
}

XgStatus XgScroll_AskAnchor(XgHandle scroll, XgScrollAnchor* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    return withScrollState(scroll, XG_SCROLL_AXIS_V, false,
                           [out](ScrollState& state) -> XgStatus {
        *out = state.anchor;
        return XG_OK;
    });
}

XgStatus XgScroll_RestoreAnchor(XgHandle scroll, const XgScrollAnchor* anchor) {
    if (anchor == nullptr || anchor->itemIndex < -1) {
        return XG_BAD_PARAM;
    }
    return withScrollState(scroll, XG_SCROLL_AXIS_V, true,
                           [anchor](ScrollState& state) -> XgStatus {
        /* 锚点之上的内容变高/变矮 ⇒ 偏移按**范围增量**同步调整，
         * 使锚点项在视口中的相对位置尽量不变（近似：精确恢复需要布局引擎给出
         * 锚点项的新几何，L6 求解器尚未实现——见文件头的说明）。 */
        const float delta = state.axis[1].max - state.anchorMax;
        state.anchor = *anchor;
        state.anchorMax = state.axis[1].max;
        if (delta != 0.0f) {
            xgui::layout::AxisState& ax = state.axis[1];
            ax.offset = scrollClamp(ax.offset + delta, ax.min, ax.max);
        }
        return XG_OK;
    });
}

XgStatus XgScroll_Release(XgHandle scroll) {
    if (XgHandle_IsNull(scroll)) {
        return XG_OK;  /* 幂等：销毁路径必须能无条件调用 */
    }
    ScrollRegistry& reg = scrollRegistry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    reg.states.erase(scroll);
    return XG_OK;
}
