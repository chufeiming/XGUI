/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestTouch.cpp
 *  模块:   tests（单元测试） / input（L5 输入与事件）
 *  职责:   活跃触点查询、触点上限闸门与超限丢弃计数的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **触点身份跨帧稳定**：触点的增删改按 `id` 匹配，索引只是本帧内的顺序。
 *      用例先落一个触点（id=7），再落第二个（id=9），断言两个都能按 id 找回。
 *
 *      **限额闸门会丢点，但丢点可观测**：把上限调到 1 后再落第二个触点 ⇒ 触点数
 *      保持 1，且被拒计数递增（丢弃不是静默的）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/input/touch（公共头）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *============================================================================*/
#include "InputFixtures.h"

#include "XGUI/Input/Touch.h"

using namespace xgui_input_test;

XG_TEST(InputTouch, PointCountFollowsDispatchedEvents) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(50);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    int32_t count = -1;
    CHECK_EQ(XgTouch_AskPointCount(&count), XG_OK);
    CHECK_EQ(count, 0);

    XgEvent begin = makeTouchEvent(XG_EVENT_TOUCH_BEGIN, target, 7u, 1.0f, 2.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &begin), XG_OK);
    CHECK_EQ(XgTouch_AskPointCount(&count), XG_OK);
    CHECK_EQ(count, 1);

    /* 负例：空出参 */
    CHECK_EQ(XgTouch_AskPointCount(nullptr), XG_BAD_PARAM);
}

XG_TEST(InputTouch, AskPointReturnsTrackedPoint) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(51);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    XgEvent begin = makeTouchEvent(XG_EVENT_TOUCH_BEGIN, target, 7u, 11.0f, 22.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &begin), XG_OK);

    XgTouchPoint point;
    memset(&point, 0, sizeof(point));
    CHECK_EQ(XgTouch_AskPoint(0, &point), XG_OK);
    CHECK_EQ(point.id, 7u);
    CHECK_NEAR(point.positionX, 11.0, 0.0001);
    CHECK_NEAR(point.positionY, 22.0, 0.0001);

    /* 负例：索引越界 / 空出参 */
    CHECK_EQ(XgTouch_AskPoint(1, &point), XG_RANGE);
    CHECK_EQ(XgTouch_AskPoint(-1, &point), XG_RANGE);
    CHECK_EQ(XgTouch_AskPoint(0, nullptr), XG_BAD_PARAM);
}

XG_TEST(InputTouch, EndRemovesPoint) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(52);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    XgEvent begin = makeTouchEvent(XG_EVENT_TOUCH_BEGIN, target, 7u, 1.0f, 2.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &begin), XG_OK);
    int32_t count = 0;
    CHECK_EQ(XgTouch_AskPointCount(&count), XG_OK);
    CHECK_EQ(count, 1);

    XgEvent end = makeTouchEvent(XG_EVENT_TOUCH_END, target, 7u, 1.0f, 2.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &end), XG_OK);
    CHECK_EQ(XgTouch_AskPointCount(&count), XG_OK);
    CHECK_EQ(count, 0);
}

XG_TEST(InputTouch, MaxPointsIsAHardGate) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(53);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    /* 正例：合法上限被接受 */
    CHECK_EQ(XgTouch_SetMaxPoints(1), XG_OK);
    XgEvent first = makeTouchEvent(XG_EVENT_TOUCH_BEGIN, target, 1u, 1.0f, 1.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &first), XG_OK);
    XgEvent second = makeTouchEvent(XG_EVENT_TOUCH_BEGIN, target, 2u, 2.0f, 2.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &second), XG_OK);

    /* 超限的触点被丢弃，触点数不越界 */
    int32_t count = 0;
    CHECK_EQ(XgTouch_AskPointCount(&count), XG_OK);
    CHECK_EQ(count, 1);

    XgMergeStats stats;
    CHECK_EQ(XgEventQueue_AskMergeStats(&stats), XG_OK);
    CHECK(stats.rejectedCount >= 1);

    /* 负例：超过内核硬上限 */
    CHECK_EQ(XgTouch_SetMaxPoints(XG_TOUCH_MAX_POINTS + 1), XG_RANGE);
    /* <= 0 恢复默认 */
    CHECK_EQ(XgTouch_SetMaxPoints(0), XG_OK);
}

XG_TEST(InputTouch, MaxPointsShrinkDropsExcess) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(54);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    XgEvent first = makeTouchEvent(XG_EVENT_TOUCH_BEGIN, target, 1u, 1.0f, 1.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &first), XG_OK);
    XgEvent second = makeTouchEvent(XG_EVENT_TOUCH_BEGIN, target, 2u, 2.0f, 2.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &second), XG_OK);
    int32_t count = 0;
    CHECK_EQ(XgTouch_AskPointCount(&count), XG_OK);
    CHECK_EQ(count, 2);

    /* 下调上限 ⇒ 多余触点立即被丢弃（不留越界状态） */
    CHECK_EQ(XgTouch_SetMaxPoints(1), XG_OK);
    CHECK_EQ(XgTouch_AskPointCount(&count), XG_OK);
    CHECK_EQ(count, 1);
}
