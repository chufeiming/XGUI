/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Pointer.cpp
 *  模块:   input（L5 输入与事件） / pointer（指针状态与捕获）
 *  职责:   指针按钮掩码、当前位置、指针捕获与悬停对象的查询与设置
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **状态由事件推进，不由调用方填写**：指针状态（按钮掩码、位置、悬停、捕获）
 *      在事件派发后由内核推进——上层只负责把命中结果写进事件的 `target`。
 *      这样"实时状态"与"事件里的快照"来自同一条流水，不会两处打架。
 *
 *      **命中测试不在本层**：本层从不问"我点到你了吗"（命中属 L7）。悬停对象是
 *      由上层送达的 ENTER/LEAVE 事件反映出来的——内核只裁决顺序（先 LEAVE
 *      后 ENTER，见 Dispatcher.h 的说明）与状态归属。
 *
 *      **自动捕获**：按下（POINTER_DOWN）时命中目标即成为捕获目标，抬起
 *      （POINTER_UP）时释放——这是 Pointer.h 明确的拖拽契约："按下时命中目标，
 *      抬起时可能已在目标之外"。
 *      捕获目标必须是已登记的事件目标：否则"捕获"会指向一个收不到事件的对象，
 *      拖拽必然丢事件 ⇒ 响亮失败（XG_BAD_PARAM），不静默接受。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、input/pointer、
 *          input/internal/inputcore（同层与向下）
 *  导出:   XgPointer_AskButtons/AskPosition/SetCapture/AskCapture/AskHovered
 *  不变量: 同一时刻至多一个捕获目标；同一时刻至多一个悬停对象
 *  线程:   状态由互斥保护；查询为只读
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *      2026-10-23  rev2  「说明」段数收敛：4→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *============================================================================*/
#include "Input/Internal/InputCore.h"

namespace {

using xgui::input::InputState;

}  // namespace

XgStatus XgPointer_AskButtons(uint32_t* mask) {
    if (mask == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    *mask = st.pointer.buttons;
    return XG_OK;
}

XgStatus XgPointer_AskPosition(float* outX, float* outY) {
    if (outX == nullptr || outY == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    *outX = st.pointer.x;
    *outY = st.pointer.y;
    return XG_OK;
}

XgStatus XgPointer_SetCapture(XgHandle target) {
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (target == XG_HANDLE_NULL) {
        st.pointer.capture = XG_HANDLE_NULL;  /* 0 = 解除捕获 */
        return XG_OK;
    }
    auto it = st.handlers.find(target);
    if (it == st.handlers.end()) {
        return XG_BAD_PARAM;  /* 未登记处理器的目标收不到事件 ⇒ 捕获无意义 */
    }
    if (it->second.affinity != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    st.pointer.capture = target;
    return XG_OK;
}

XgStatus XgPointer_AskCapture(XgHandle* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    *out = st.pointer.capture;
    return XG_OK;
}

XgStatus XgPointer_AskHovered(XgHandle* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    *out = st.pointer.hovered;
    return XG_OK;
}
