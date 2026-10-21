/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Touch.cpp
 *  模块:   input（L5 输入与事件） / touch（多点触控与笔）
 *  职责:   活跃触点查询、触点上限闸门与超限丢弃计数
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **触点数有上限**：触摸采样由设备驱动，异常设备可上报大量触点。
 *      `XG_TOUCH_MAX_POINTS` 是**限额闸门**——超出部分被**丢弃并计数**，不让数组
 *      越界、也不让分配无界增长。丢弃数记在 `TouchState::dropped` 与
 *      `XgMergeStats::rejectedCount`（可观测，不静默）。
 *
 *      **触点身份跨帧稳定**：触点的增删改由事件推进（按 `XgTouchPoint::id`
 *      匹配），索引只是"本帧内的顺序"，跨帧追踪必须用 id。
 *
 *      **笔与触摸共用载荷**：笔有压感与倾斜，触摸恒为压力 1.0——语义差异由字段
 *      自身表达，不靠事件类型推断。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/thread、input/touch、input/dispatcher、
 *          input/internal/inputcore（同层与向下）
 *  导出:   XgTouch_AskPointCount/AskPoint/SetMaxPoints
 *  不变量: 触点数 <= maxPoints <= XG_TOUCH_MAX_POINTS；同一 id 在存活期内唯一
 *  线程:   状态由互斥保护；查询为只读
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *============================================================================*/
#include "Input/Internal/InputCore.h"

namespace {

using xgui::input::InputState;

}  // namespace

XgStatus XgTouch_AskPointCount(int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    *out = st.touch.count;
    return XG_OK;
}

XgStatus XgTouch_AskPoint(int32_t index, XgTouchPoint* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (index < 0) {
        return XG_RANGE;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (index >= st.touch.count) {
        return XG_RANGE;
    }
    *out = st.touch.points[index];
    return XG_OK;
}

XgStatus XgTouch_SetMaxPoints(int32_t max) {
    if (max > XG_TOUCH_MAX_POINTS) {
        return XG_RANGE;  /* 超过内核硬上限 */
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.touch.maxPoints = (max <= 0) ? XG_TOUCH_MAX_POINTS : max;
    /* 下调上限后，已有的多余触点立即被丢弃并计数（不留越界状态） */
    while (st.touch.count > st.touch.maxPoints) {
        st.touch.count -= 1;
        st.touch.dropped += 1;
        st.stats.rejectedCount += 1;
    }
    return XG_OK;
}
