/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPointer.cpp
 *  模块:   tests（单元测试） / input（L5 输入与事件）
 *  职责:   指针按钮掩码、位置、捕获与悬停对象的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **状态由事件推进，不由调用方填写**：按钮掩码、位置、悬停、捕获全部来自
 *      派发过的指针事件——这是"实时状态"与"事件快照"同源的保证。
 *
 *      **命中测试不在本层**：悬停对象由上层送达的 ENTER/LEAVE 事件反映，本层
 *      只裁决归属与顺序。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/input/pointer（公共头）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *============================================================================*/
#include "InputFixtures.h"

#include "XGUI/Input/Pointer.h"

using namespace xgui_input_test;

XG_TEST(InputPointer, ButtonsFollowDispatchedEvents) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(40);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    uint32_t mask = 0xFFFFFFFFu;
    CHECK_EQ(XgPointer_AskButtons(&mask), XG_OK);
    CHECK_EQ(mask, XG_POINTER_BUTTON_NONE);

    XgEvent down = makePointerEvent(XG_EVENT_POINTER_DOWN, target, 3.0f, 4.0f);
    down.u.pointer.button = XG_POINTER_BUTTON_LEFT;
    CHECK_EQ(XgEventQueue_Dispatch(target, &down), XG_OK);
    CHECK_EQ(XgPointer_AskButtons(&mask), XG_OK);
    CHECK_EQ(mask, XG_POINTER_BUTTON_LEFT);

    XgEvent up = makePointerEvent(XG_EVENT_POINTER_UP, target, 3.0f, 4.0f);
    up.u.pointer.button = XG_POINTER_BUTTON_LEFT;
    CHECK_EQ(XgEventQueue_Dispatch(target, &up), XG_OK);
    CHECK_EQ(XgPointer_AskButtons(&mask), XG_OK);
    CHECK_EQ(mask, XG_POINTER_BUTTON_NONE);

    /* 负例：空出参 */
    CHECK_EQ(XgPointer_AskButtons(nullptr), XG_BAD_PARAM);
}

XG_TEST(InputPointer, PositionFollowsDispatchedMove) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(41);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    float x = -1.0f;
    float y = -1.0f;
    CHECK_EQ(XgPointer_AskPosition(&x, &y), XG_OK);
    CHECK_NEAR(x, 0.0, 0.0001);
    CHECK_NEAR(y, 0.0, 0.0001);

    XgEvent move = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 12.5f, 24.5f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &move), XG_OK);
    CHECK_EQ(XgPointer_AskPosition(&x, &y), XG_OK);
    CHECK_NEAR(x, 12.5, 0.0001);
    CHECK_NEAR(y, 24.5, 0.0001);

    /* 负例：空出参 */
    CHECK_EQ(XgPointer_AskPosition(nullptr, &y), XG_BAD_PARAM);
    CHECK_EQ(XgPointer_AskPosition(&x, nullptr), XG_BAD_PARAM);
}

XG_TEST(InputPointer, CaptureIsExplicitAndReleasable) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(42);
    const XgHandle other = makeTarget(43);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    XgHandle capture = XG_HANDLE_NULL;
    CHECK_EQ(XgPointer_AskCapture(&capture), XG_OK);
    CHECK_EQ(capture, XG_HANDLE_NULL);

    CHECK_EQ(XgPointer_SetCapture(target), XG_OK);
    CHECK_EQ(XgPointer_AskCapture(&capture), XG_OK);
    CHECK_EQ(capture, target);

    /* 负例：未登记处理器的目标（捕获会指向收不到事件的对象） */
    CHECK_EQ(XgPointer_SetCapture(other), XG_BAD_PARAM);
    /* 负例没有改变捕获目标（正例确实改变了：0 → target） */
    CHECK_EQ(XgPointer_AskCapture(&capture), XG_OK);
    CHECK_EQ(capture, target);

    /* 0 = 解除捕获 */
    CHECK_EQ(XgPointer_SetCapture(XG_HANDLE_NULL), XG_OK);
    CHECK_EQ(XgPointer_AskCapture(&capture), XG_OK);
    CHECK_EQ(capture, XG_HANDLE_NULL);

    CHECK_EQ(XgPointer_AskCapture(nullptr), XG_BAD_PARAM);
}

XG_TEST(InputPointer, PressCapturesAndReleaseFrees) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(44);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    XgEvent down = makePointerEvent(XG_EVENT_POINTER_DOWN, target, 1.0f, 2.0f);
    down.u.pointer.button = XG_POINTER_BUTTON_LEFT;
    CHECK_EQ(XgEventQueue_Dispatch(target, &down), XG_OK);
    XgHandle capture = XG_HANDLE_NULL;
    CHECK_EQ(XgPointer_AskCapture(&capture), XG_OK);
    CHECK_EQ(capture, target);

    XgEvent up = makePointerEvent(XG_EVENT_POINTER_UP, target, 1.0f, 2.0f);
    up.u.pointer.button = XG_POINTER_BUTTON_LEFT;
    CHECK_EQ(XgEventQueue_Dispatch(target, &up), XG_OK);
    CHECK_EQ(XgPointer_AskCapture(&capture), XG_OK);
    CHECK_EQ(capture, XG_HANDLE_NULL);
}

XG_TEST(InputPointer, HoveredFollowsEnterAndLeave) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(45);
    const XgHandle other = makeTarget(46);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    XgHandle hovered = XG_HANDLE_NULL;
    CHECK_EQ(XgPointer_AskHovered(&hovered), XG_OK);
    CHECK_EQ(hovered, XG_HANDLE_NULL);

    XgEvent enter = makePointerEvent(XG_EVENT_POINTER_ENTER, target, 5.0f, 5.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &enter), XG_OK);
    CHECK_EQ(XgPointer_AskHovered(&hovered), XG_OK);
    CHECK_EQ(hovered, target);

    XgEvent leave = makePointerEvent(XG_EVENT_POINTER_LEAVE, other, 5.0f, 5.0f);
    CHECK_EQ(XgEventQueue_Dispatch(other, &leave), XG_OK);
    CHECK_EQ(XgPointer_AskHovered(&hovered), XG_OK);
    CHECK_EQ(hovered, XG_HANDLE_NULL);

    CHECK_EQ(XgPointer_AskHovered(nullptr), XG_BAD_PARAM);
}
