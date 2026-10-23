/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestGesture.cpp
 *  模块:   tests（单元测试） / input（L5 输入与事件）
 *  职责:   手势识别器注册/注销/状态查询与认领吞事件的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **认领后吞掉指针事件**：识别器越过阈值即认领，此后同源指针事件**不再送达
 *      目标**（改为产出 GESTURE_* 事件）。用例断言"移动事件没有到达处理器"，而
 *      且识别器的公开状态确实变成了 BEGIN（后续移动才变 UPDATE）——不是"没报错"。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/input/gesture（公共头）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *      2026-10-23  rev2  认领瞬间的公开状态由 UPDATE 更正为 BEGIN（手势语义闭合：
 *                    BEGIN 不得被瞬时覆盖），并补断言"后续移动才出现 UPDATE"
 *============================================================================*/
#include "InputFixtures.h"

#include "XGUI/Input/Gesture.h"

using namespace xgui_input_test;

namespace {

/// 造一个合法的拖动识别器描述。
XgGestureRecognizerDesc makeDragDesc() {
    XgGestureRecognizerDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.structSize = static_cast<int32_t>(sizeof(XgGestureRecognizerDesc));
    desc.kind = XG_GESTURE_DRAG;
    desc.minPointers = 1u;
    desc.maxPointers = 0u;
    desc.threshold = 8;
    desc.priority = 0;
    desc.flags = XG_GESTURE_FLAG_NONE;
    desc.reserved = 0;
    return desc;
}

}  // namespace

XG_TEST(InputGesture, RegisterYieldsUsableId) {
    resetInput();
    XgGestureRecognizerDesc desc = makeDragDesc();
    CHECK_EQ(XgGesture_Register(&desc), XG_OK);
    uint32_t id = 0u;
    CHECK_EQ(XgGesture_AskId(&id), XG_OK);
    CHECK(id != 0u);
    uint8_t state = 0xFFu;
    CHECK_EQ(XgGesture_AskState(id, &state), XG_OK);
    CHECK_EQ(state, XG_GESTURE_STATE_NONE);
    /* 负例：空出参 / 未知 id */
    CHECK_EQ(XgGesture_AskId(nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgGesture_AskState(id, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgGesture_AskState(id + 1000u, &state), XG_NOT_FOUND);
}

XG_TEST(InputGesture, RegisterRejectsInvalidDescriptors) {
    resetInput();
    XgGestureRecognizerDesc desc = makeDragDesc();
    /* 负例：空描述 / 结构体大小不匹配 / 保留字段非零 / 非法种类 / 负阈值 */
    CHECK_EQ(XgGesture_Register(nullptr), XG_BAD_PARAM);
    XgGestureRecognizerDesc bad = desc;
    bad.structSize = 3;
    CHECK_EQ(XgGesture_Register(&bad), XG_BAD_PARAM);
    bad = desc;
    bad.reserved = 7;
    CHECK_EQ(XgGesture_Register(&bad), XG_BAD_PARAM);
    bad = desc;
    bad.kind = XG_GESTURE_NONE;
    CHECK_EQ(XgGesture_Register(&bad), XG_RANGE);
    bad = desc;
    bad.kind = 999;
    CHECK_EQ(XgGesture_Register(&bad), XG_RANGE);
    bad = desc;
    bad.threshold = -1;
    CHECK_EQ(XgGesture_Register(&bad), XG_RANGE);
    /* 正例：同一入口，合法描述确实注册成功并拿到了 id */
    CHECK_EQ(XgGesture_Register(&desc), XG_OK);
    uint32_t id = 0u;
    CHECK_EQ(XgGesture_AskId(&id), XG_OK);
    CHECK(id != 0u);
}

XG_TEST(InputGesture, UnregisterRemovesRecognizer) {
    resetInput();
    XgGestureRecognizerDesc desc = makeDragDesc();
    CHECK_EQ(XgGesture_Register(&desc), XG_OK);
    uint32_t id = 0u;
    CHECK_EQ(XgGesture_AskId(&id), XG_OK);
    CHECK_EQ(XgGesture_Unregister(id), XG_OK);
    uint8_t state = 0u;
    CHECK_EQ(XgGesture_AskState(id, &state), XG_NOT_FOUND);
    /* 负例：注销不存在的 id */
    CHECK_EQ(XgGesture_Unregister(id), XG_NOT_FOUND);
    CHECK_EQ(XgGesture_Unregister(id + 1000u), XG_NOT_FOUND);
}

XG_TEST(InputGesture, DragClaimsAndSwallowsPointerMove) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(60);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    XgGestureRecognizerDesc desc = makeDragDesc();
    CHECK_EQ(XgGesture_Register(&desc), XG_OK);
    uint32_t id = 0u;
    CHECK_EQ(XgGesture_AskId(&id), XG_OK);

    XgEvent down = makePointerEvent(XG_EVENT_POINTER_DOWN, target, 0.0f, 0.0f);
    down.u.pointer.button = XG_POINTER_BUTTON_LEFT;
    CHECK_EQ(XgEventQueue_Dispatch(target, &down), XG_OK);
    CHECK_EQ(rec.calls, 1);

    /* 未越阈值：事件仍送达目标 */
    XgEvent small = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 2.0f, 0.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &small), XG_OK);
    CHECK_EQ(rec.calls, 2);

    /* 越过阈值：识别器认领 ⇒ 该指针事件被吞掉，不再送达目标 */
    XgEvent far = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 40.0f, 0.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &far), XG_OK);
    CHECK_EQ(rec.calls, 2);
    uint8_t state = 0u;
    CHECK_EQ(XgGesture_AskState(id, &state), XG_OK);
    /* 认领瞬间的公开状态是 BEGIN（后续移动才变 UPDATE） */
    CHECK_EQ(state, XG_GESTURE_STATE_BEGIN);

    /* 后续移动 ⇒ UPDATE */
    XgEvent more = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 60.0f, 0.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &more), XG_OK);
    CHECK_EQ(rec.calls, 2);
    CHECK_EQ(XgGesture_AskState(id, &state), XG_OK);
    CHECK_EQ(state, XG_GESTURE_STATE_UPDATE);

    /* 抬起：手势正常结束 */
    XgEvent up = makePointerEvent(XG_EVENT_POINTER_UP, target, 40.0f, 0.0f);
    up.u.pointer.button = XG_POINTER_BUTTON_LEFT;
    CHECK_EQ(XgEventQueue_Dispatch(target, &up), XG_OK);
    CHECK_EQ(XgGesture_AskState(id, &state), XG_OK);
    CHECK_EQ(state, XG_GESTURE_STATE_END);
}
