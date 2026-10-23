/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestGestureSemantics.cpp
 *  模块:   tests（单元测试） / input（L5 输入与事件） / gesture（手势语义）
 *  职责:   手势识别语义的单元测试（认领状态/三个标志位/六种手势语义/触点数门禁）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **每条判据都必须能判红**：断言针对的是**具体语义**（BEGIN 可观测、标志开
 *      关行为不同、刻度落在容差内、事件序列不跳步不重复），不是"没报错"。
 *
 *      **阳性对照**：标志位用例用"同一串输入、开关不同 ⇒ 结果不同"的结构，
 *      天然自带对照；实现被改坏（状态回落 / 标志分支失效）时对应断言必红。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/input/gesture（公共头）、input/internal/inputcore（白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（L5 手势语义闭合）
 *============================================================================*/
#include "GestureFixtures.h"

using namespace xgui_gesture_test;

namespace {

/// 一次识别场景的观测结果。
struct Outcome {
    uint8_t state = 0xFFu;   ///< 场景结束时的公开状态
    int32_t gestures = 0;    ///< 场景结束前收到的手势事件数
    int32_t pointers = 0;    ///< 场景结束前收到的指针事件数
};

/// 跑一遍"按下 → 移动 → 抬起"的指针场景（可控时间戳与位移）。
Outcome runPointerScenario(int32_t kind, int32_t threshold, float moveX, float moveY,
                           uint64_t moveStamp, uint32_t flags) {
    resetInput();
    EventLog log;
    const XgHandle target = makeTarget(81);
    (void)registerLog(target, &log);
    const XgGestureRecognizerDesc desc =
        gestureDesc(kind, 1u, 0u, threshold, 0, flags);
    uint32_t id = 0u;
    (void)registerGesture(desc, &id);

    XgEvent down = stampedPointer(XG_EVENT_POINTER_DOWN, target, 0.0f, 0.0f, 1000u);
    (void)XgEventQueue_Dispatch(target, &down);
    drainQueue();
    XgEvent move = stampedPointer(XG_EVENT_POINTER_MOVE, target, moveX, moveY, moveStamp);
    (void)XgEventQueue_Dispatch(target, &move);
    drainQueue();
    XgEvent up = stampedPointer(XG_EVENT_POINTER_UP, target, moveX, moveY, moveStamp);
    (void)XgEventQueue_Dispatch(target, &up);
    drainQueue();

    Outcome out;
    out.state = askState(id);
    out.gestures = log.gestures;
    out.pointers = log.pointers;
    return out;
}

/// 两个拖动识别器（一个允许并存、一个不允许）在同一串输入下的认领结果。
struct PairOutcome {
    uint8_t comboState = 0xFFu;
    uint8_t plainState = 0xFFu;
    int32_t gestures = 0;
};

/// 跑一遍"两个拖动识别器"的场景（comboFirst 决定注册顺序）。
PairOutcome runPairScenario(bool comboFirst) {
    resetInput();
    EventLog log;
    const XgHandle target = makeTarget(82);
    (void)registerLog(target, &log);
    const XgGestureRecognizerDesc plain =
        gestureDesc(XG_GESTURE_DRAG, 1u, 0u, 8, 0, XG_GESTURE_FLAG_NONE);
    const XgGestureRecognizerDesc combo =
        gestureDesc(XG_GESTURE_DRAG, 1u, 0u, 8, 0, XG_GESTURE_FLAG_ALLOW_COMBO);
    uint32_t plainId = 0u;
    uint32_t comboId = 0u;
    if (comboFirst) {
        (void)registerGesture(combo, &comboId);
        (void)registerGesture(plain, &plainId);
    } else {
        (void)registerGesture(plain, &plainId);
        (void)registerGesture(combo, &comboId);
    }

    XgEvent down = stampedPointer(XG_EVENT_POINTER_DOWN, target, 0.0f, 0.0f, 1000u);
    (void)XgEventQueue_Dispatch(target, &down);
    drainQueue();
    XgEvent move = stampedPointer(XG_EVENT_POINTER_MOVE, target, 40.0f, 0.0f, 2000u);
    (void)XgEventQueue_Dispatch(target, &move);
    drainQueue();

    PairOutcome out;
    out.comboState = askState(comboId);
    out.plainState = askState(plainId);
    out.gestures = log.gestures;
    return out;
}

}  // namespace

/* ── D1：认领瞬间的公开状态必须是 BEGIN（可被 AskState 观察到） ──────────── */

XG_TEST(GestureSemantics, ClaimExposesBeginState) {
    resetInput();
    EventLog log;
    const XgHandle target = makeTarget(83);
    CHECK_EQ(registerLog(target, &log), XG_OK);
    const XgGestureRecognizerDesc desc =
        gestureDesc(XG_GESTURE_DRAG, 1u, 0u, 8, 0, XG_GESTURE_FLAG_NONE);
    uint32_t id = 0u;
    CHECK_EQ(registerGesture(desc, &id), XG_OK);

    XgEvent down = stampedPointer(XG_EVENT_POINTER_DOWN, target, 0.0f, 0.0f, 1000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &down), XG_OK);
    drainQueue();

    /* 未越阈值：指针事件仍送达目标 */
    XgEvent small = stampedPointer(XG_EVENT_POINTER_MOVE, target, 2.0f, 0.0f, 2000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &small), XG_OK);
    drainQueue();
    CHECK_EQ(log.pointers, 2);

    /* 越阈值 ⇒ 认领：该指针事件被吞（吞事件是契约的一部分） */
    XgEvent far = stampedPointer(XG_EVENT_POINTER_MOVE, target, 40.0f, 0.0f, 3000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &far), XG_OK);
    drainQueue();
    CHECK_EQ(log.pointers, 2);
    CHECK_EQ(log.gestures, 1);
    CHECK_EQ(log.lastGesture, XG_EVENT_GESTURE_BEGIN);

    /* ★ D1：认领瞬间的公开状态是 BEGIN（不是被瞬时覆盖掉的 UPDATE） */
    CHECK_EQ(askState(id), XG_GESTURE_STATE_BEGIN);
    CHECK_EQ(log.lastGestureState, XG_GESTURE_STATE_BEGIN);

    /* UPDATE 只在后续移动时出现 */
    XgEvent more = stampedPointer(XG_EVENT_POINTER_MOVE, target, 60.0f, 0.0f, 4000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &more), XG_OK);
    drainQueue();
    CHECK_EQ(askState(id), XG_GESTURE_STATE_UPDATE);
    CHECK_EQ(log.gestures, 2);
    CHECK_EQ(log.lastGesture, XG_EVENT_GESTURE_UPDATE);
}

/* ── D4：长按认领瞬间的公开状态必须是 BEGIN ─────────────────────────────── */

XG_TEST(GestureSemantics, LongPressClaimsWithBeginState) {
    resetInput();
    EventLog log;
    const XgHandle target = makeTarget(84);
    CHECK_EQ(registerLog(target, &log), XG_OK);
    const XgGestureRecognizerDesc desc =
        gestureDesc(XG_GESTURE_LONG_PRESS, 1u, 0u, 0, 0, XG_GESTURE_FLAG_NONE);
    uint32_t id = 0u;
    CHECK_EQ(registerGesture(desc, &id), XG_OK);

    XgEvent down = stampedPointer(XG_EVENT_POINTER_DOWN, target, 10.0f, 10.0f, 1000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &down), XG_OK);
    drainQueue();

    /* 未到长按时长（默认 500 ms）⇒ 未认领 */
    XgEvent early = stampedPointer(XG_EVENT_POINTER_MOVE, target, 10.0f, 10.0f, 110000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &early), XG_OK);
    drainQueue();
    CHECK_EQ(askState(id), XG_GESTURE_STATE_NONE);
    CHECK_EQ(log.gestures, 0);

    /* 超过长按时长 ⇒ 认领 */
    XgEvent late = stampedPointer(XG_EVENT_POINTER_MOVE, target, 10.0f, 10.0f, 601000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &late), XG_OK);
    drainQueue();
    CHECK_EQ(log.gestures, 1);
    CHECK_EQ(log.lastGesture, XG_EVENT_GESTURE_BEGIN);

    /* ★ D4：认领瞬间的公开状态是 BEGIN（不是 UPDATE） */
    CHECK_EQ(askState(id), XG_GESTURE_STATE_BEGIN);
    CHECK_EQ(log.lastGestureState, XG_GESTURE_STATE_BEGIN);
}

/* ── D2：REQUIRES_FAIL 让滑动"位移超阈即判失败" ──────────────────────────── */

XG_TEST(GestureSemantics, RequiresFailChangesSwipeOutcome) {
    /* 同一串输入：100 ms 内移动 300 px（速度 3000 px/s 足够，但位移超过 200 px） */
    const Outcome withFlag =
        runPointerScenario(XG_GESTURE_SWIPE, 200, 300.0f, 0.0f, 101000u,
                           XG_GESTURE_FLAG_REQUIRES_FAIL);
    const Outcome withoutFlag =
        runPointerScenario(XG_GESTURE_SWIPE, 200, 300.0f, 0.0f, 101000u, XG_GESTURE_FLAG_NONE);

    /* ★ D2：带 REQUIRES_FAIL ⇒ 判失败：不再成功、不产手势事件、状态回 NONE */
    CHECK_EQ(withFlag.gestures, 0);
    CHECK_EQ(withFlag.state, XG_GESTURE_STATE_NONE);
    /* 失败时不吞事件（DOWN + MOVE + UP 三条都送达） */
    CHECK_EQ(withFlag.pointers, 3);

    /* 不带该标志 ⇒ 同一串输入可以成功 */
    CHECK(withoutFlag.gestures >= 1);
    CHECK_EQ(withoutFlag.state, XG_GESTURE_STATE_END);

    /* 标志开/关 ⇒ 行为不同（天然阳性对照） */
    CHECK_NE(withFlag.gestures, withoutFlag.gestures);
    CHECK_NE(withFlag.state, withoutFlag.state);
}

/* ── D3：ALLOW_COMBO 允许并存，普通识别器在有认领在手时不再认领 ────────────── */

XG_TEST(GestureSemantics, AllowComboChangesClaiming) {
    /* 场景 A：允许并存的先注册 ⇒ 它认领；普通识别器因"有认领在手"不再认领 */
    const PairOutcome comboFirst = runPairScenario(true);
    CHECK_EQ(comboFirst.comboState, XG_GESTURE_STATE_BEGIN);
    CHECK_EQ(comboFirst.plainState, XG_GESTURE_STATE_NONE);
    CHECK_EQ(comboFirst.gestures, 1);

    /* 场景 B：普通识别器先注册 ⇒ 它认领；允许并存的仍可并存认领 */
    const PairOutcome plainFirst = runPairScenario(false);
    CHECK_EQ(plainFirst.plainState, XG_GESTURE_STATE_BEGIN);
    CHECK_EQ(plainFirst.comboState, XG_GESTURE_STATE_BEGIN);
    CHECK_EQ(plainFirst.gestures, 2);

    /* ★ D3：标志开/关 ⇒ 认领结果不同 */
    CHECK_NE(comboFirst.gestures, plainFirst.gestures);
    CHECK_NE(comboFirst.plainState, plainFirst.plainState);
}

/* ── D6：滑动与拖动在同一串输入下必须不同 ────────────────────────────────── */

XG_TEST(GestureSemantics, SwipeAndDragDifferOnSameInput) {
    /* 慢速长位移（1 s 走 40 px ⇒ 速度 40 px/s，远低于滑动门槛） */
    const Outcome swipe = runPointerScenario(XG_GESTURE_SWIPE, 8, 40.0f, 0.0f, 1001000u,
                                             XG_GESTURE_FLAG_NONE);
    const Outcome drag = runPointerScenario(XG_GESTURE_DRAG, 8, 40.0f, 0.0f, 1001000u,
                                            XG_GESTURE_FLAG_NONE);

    /* ★ D6：滑动不认领（速度不足），拖动认领 */
    CHECK_EQ(swipe.gestures, 0);
    CHECK_EQ(swipe.state, XG_GESTURE_STATE_NONE);
    CHECK(drag.gestures >= 1);
    CHECK_EQ(drag.state, XG_GESTURE_STATE_END);
    CHECK_NE(swipe.gestures, drag.gestures);
    CHECK_NE(swipe.state, drag.state);
}

/* ── D6：面板平移与拖动的阈值口径必须可区分 ──────────────────────────────── */

XG_TEST(GestureSemantics, PanAndDragUseDifferentMetrics) {
    /* 同一阈值 10 px、同一位移 (8,8)：欧氏 11.3 ≥ 10（拖动认领），主轴 8 < 10（平移不认领） */
    const Outcome drag = runPointerScenario(XG_GESTURE_DRAG, 10, 8.0f, 8.0f, 2000u,
                                            XG_GESTURE_FLAG_NONE);
    const Outcome pan = runPointerScenario(XG_GESTURE_PAN, 10, 8.0f, 8.0f, 2000u,
                                           XG_GESTURE_FLAG_NONE);

    CHECK(drag.gestures >= 1);
    CHECK_EQ(drag.state, XG_GESTURE_STATE_END);
    CHECK_EQ(pan.gestures, 0);
    CHECK_EQ(pan.state, XG_GESTURE_STATE_NONE);
    CHECK_NE(drag.gestures, pan.gestures);
}

/* ── D7：触点数越界 ⇒ 放弃本次手势（不吞事件、状态回 NONE） ──────────────── */

XG_TEST(GestureSemantics, BelowMinPointersGivesUp) {
    resetInput();
    EventLog log;
    const XgHandle target = makeTarget(85);
    CHECK_EQ(registerLog(target, &log), XG_OK);
    const XgGestureRecognizerDesc desc =
        gestureDesc(XG_GESTURE_DRAG, 2u, 0u, 8, 0, XG_GESTURE_FLAG_NONE);
    uint32_t id = 0u;
    CHECK_EQ(registerGesture(desc, &id), XG_OK);

    /* 一个触点 ⇒ 实时触点数 1 < minPointers 2 */
    const XgTouchPoint pts[1] = {touchPoint(1u, 0.0f, 0.0f)};
    XgEvent touch = stampedTouch(XG_EVENT_TOUCH_BEGIN, target, pts, 1u, 1000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &touch), XG_OK);
    drainQueue();
    CHECK_EQ(log.touches, 1);

    XgEvent down = stampedPointer(XG_EVENT_POINTER_DOWN, target, 0.0f, 0.0f, 1100u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &down), XG_OK);
    drainQueue();
    XgEvent move = stampedPointer(XG_EVENT_POINTER_MOVE, target, 60.0f, 0.0f, 1200u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &move), XG_OK);
    drainQueue();

    /* ★ D7：触点数低于下限 ⇒ 放弃：不吞事件、无手势事件、状态回 NONE */
    CHECK_EQ(askState(id), XG_GESTURE_STATE_NONE);
    CHECK_EQ(log.gestures, 0);
    CHECK_EQ(log.pointers, 2);
}

XG_TEST(GestureSemantics, AboveMaxPointersGivesUp) {
    resetInput();
    EventLog log;
    const XgHandle target = makeTarget(86);
    CHECK_EQ(registerLog(target, &log), XG_OK);
    const XgGestureRecognizerDesc desc =
        gestureDesc(XG_GESTURE_DRAG, 1u, 1u, 8, 0, XG_GESTURE_FLAG_NONE);
    uint32_t id = 0u;
    CHECK_EQ(registerGesture(desc, &id), XG_OK);

    /* 两个触点 ⇒ 实时触点数 2 > maxPointers 1 */
    const XgTouchPoint pts[2] = {touchPoint(1u, 0.0f, 0.0f), touchPoint(2u, 100.0f, 0.0f)};
    XgEvent touch = stampedTouch(XG_EVENT_TOUCH_BEGIN, target, pts, 2u, 1000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &touch), XG_OK);
    drainQueue();

    XgEvent down = stampedPointer(XG_EVENT_POINTER_DOWN, target, 0.0f, 0.0f, 1100u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &down), XG_OK);
    drainQueue();
    XgEvent move = stampedPointer(XG_EVENT_POINTER_MOVE, target, 60.0f, 0.0f, 1200u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &move), XG_OK);
    drainQueue();

    /* ★ D7：触点数高于上限 ⇒ 放弃：不吞事件、无手势事件、状态回 NONE */
    CHECK_EQ(askState(id), XG_GESTURE_STATE_NONE);
    CHECK_EQ(log.gestures, 0);
    CHECK_EQ(log.pointers, 2);
}

/* ── 取消与超时 ───────────────────────────────────────────────────────────── */

XG_TEST(GestureSemantics, PointerCancelCancelsGesture) {
    resetInput();
    EventLog log;
    const XgHandle target = makeTarget(87);
    CHECK_EQ(registerLog(target, &log), XG_OK);
    const XgGestureRecognizerDesc desc =
        gestureDesc(XG_GESTURE_DRAG, 1u, 0u, 8, 0, XG_GESTURE_FLAG_NONE);
    uint32_t id = 0u;
    CHECK_EQ(registerGesture(desc, &id), XG_OK);

    XgEvent down = stampedPointer(XG_EVENT_POINTER_DOWN, target, 0.0f, 0.0f, 1000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &down), XG_OK);
    drainQueue();
    XgEvent move = stampedPointer(XG_EVENT_POINTER_MOVE, target, 40.0f, 0.0f, 2000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &move), XG_OK);
    drainQueue();
    CHECK_EQ(askState(id), XG_GESTURE_STATE_BEGIN);

    XgEvent cancel = stampedPointer(XG_EVENT_POINTER_CANCEL, target, 40.0f, 0.0f, 3000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &cancel), XG_OK);
    drainQueue();

    /* 取消 ⇒ CANCEL（且产 GESTURE_CANCEL，不产 END） */
    CHECK_EQ(askState(id), XG_GESTURE_STATE_CANCEL);
    CHECK_EQ(log.lastGesture, XG_EVENT_GESTURE_CANCEL);
    CHECK_EQ(log.gestures, 2);
}

XG_TEST(GestureSemantics, DurationTimeoutCancelsGesture) {
    resetInput();
    EventLog log;
    const XgHandle target = makeTarget(88);
    CHECK_EQ(registerLog(target, &log), XG_OK);
    const XgGestureRecognizerDesc desc =
        gestureDesc(XG_GESTURE_DRAG, 1u, 0u, 8, 0, XG_GESTURE_FLAG_NONE);
    uint32_t id = 0u;
    CHECK_EQ(registerGesture(desc, &id), XG_OK);

    XgEvent down = stampedPointer(XG_EVENT_POINTER_DOWN, target, 0.0f, 0.0f, 1000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &down), XG_OK);
    drainQueue();
    XgEvent move = stampedPointer(XG_EVENT_POINTER_MOVE, target, 40.0f, 0.0f, 2000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &move), XG_OK);
    drainQueue();
    CHECK_EQ(askState(id), XG_GESTURE_STATE_BEGIN);

    /* 超过单次手势最长时长（10 s）⇒ 强制取消 */
    XgEvent late = stampedPointer(XG_EVENT_POINTER_MOVE, target, 80.0f, 0.0f, 11001000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &late), XG_OK);
    drainQueue();

    CHECK_EQ(askState(id), XG_GESTURE_STATE_CANCEL);
    CHECK_EQ(log.lastGesture, XG_EVENT_GESTURE_CANCEL);
    CHECK_EQ(log.gestures, 2);
}

/* ── D5：缩放/旋转的刻度必须来自触摸两点几何 ──────────────────────────────── */

XG_TEST(GestureSemantics, ScaleReadsTwoPointGeometry) {
    resetInput();
    EventLog log;
    const XgHandle target = makeTarget(89);
    CHECK_EQ(registerLog(target, &log), XG_OK);
    const XgGestureRecognizerDesc desc =
        gestureDesc(XG_GESTURE_SCALE, 2u, 2u, 0, 0, XG_GESTURE_FLAG_NONE);
    uint32_t id = 0u;
    CHECK_EQ(registerGesture(desc, &id), XG_OK);

    /* 基准：两点间距 100 px */
    const XgTouchPoint base[2] = {touchPoint(1u, 0.0f, 0.0f), touchPoint(2u, 100.0f, 0.0f)};
    XgEvent begin = stampedTouch(XG_EVENT_TOUCH_BEGIN, target, base, 2u, 1000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &begin), XG_OK);
    drainQueue();
    /* 只有基准、没有几何变化 ⇒ 未认领 */
    CHECK_EQ(askState(id), XG_GESTURE_STATE_NONE);
    CHECK_EQ(log.gestures, 0);

    /* 两点间距变到 200 px ⇒ 缩放 2.0 ⇒ scale = 2000（千分比） */
    const XgTouchPoint grown[2] = {touchPoint(1u, 0.0f, 0.0f), touchPoint(2u, 200.0f, 0.0f)};
    XgEvent update = stampedTouch(XG_EVENT_TOUCH_UPDATE, target, grown, 2u, 1100u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &update), XG_OK);
    drainQueue();

    CHECK_EQ(log.gestures, 1);
    CHECK_EQ(log.lastGesture, XG_EVENT_GESTURE_BEGIN);
    /* ★ D5：刻度是几何读数（不是恒定的 1000） */
    CHECK_NEAR(log.lastScale, 2000.0, 1.0);
    CHECK_NEAR(log.lastRotation, 0.0, 1.0);
    CHECK_EQ(askState(id), XG_GESTURE_STATE_BEGIN);
}

XG_TEST(GestureSemantics, RotationReadsTwoPointGeometry) {
    resetInput();
    EventLog log;
    const XgHandle target = makeTarget(90);
    CHECK_EQ(registerLog(target, &log), XG_OK);
    const XgGestureRecognizerDesc desc =
        gestureDesc(XG_GESTURE_ROTATE, 2u, 2u, 0, 0, XG_GESTURE_FLAG_NONE);
    uint32_t id = 0u;
    CHECK_EQ(registerGesture(desc, &id), XG_OK);

    /* 基准：两点连线水平（0 度） */
    const XgTouchPoint base[2] = {touchPoint(1u, 0.0f, 0.0f), touchPoint(2u, 100.0f, 0.0f)};
    XgEvent begin = stampedTouch(XG_EVENT_TOUCH_BEGIN, target, base, 2u, 1000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &begin), XG_OK);
    drainQueue();
    CHECK_EQ(askState(id), XG_GESTURE_STATE_NONE);

    /* 旋转 30 度（第二点移到 (86.6025, 50)，间距仍为 100）⇒ rotation = 3000（度 × 100） */
    const XgTouchPoint turned[2] = {touchPoint(1u, 0.0f, 0.0f),
                                    touchPoint(2u, 86.602540f, 50.0f)};
    XgEvent update = stampedTouch(XG_EVENT_TOUCH_UPDATE, target, turned, 2u, 1100u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &update), XG_OK);
    drainQueue();

    CHECK_EQ(log.gestures, 1);
    CHECK_EQ(log.lastGesture, XG_EVENT_GESTURE_BEGIN);
    /* ★ D5：旋转角是几何读数（不是恒定的 0） */
    CHECK_NEAR(log.lastRotation, 3000.0, 5.0);
    CHECK_NEAR(log.lastScale, 1000.0, 1.0);
    CHECK_EQ(askState(id), XG_GESTURE_STATE_BEGIN);
}

/* ── 状态机完整性：BEGIN → UPDATE → END 不跳步、不重复 END ────────────────── */

XG_TEST(GestureSemantics, SequenceBeginsUpdatesEndsOnce) {
    resetInput();
    EventLog log;
    const XgHandle target = makeTarget(91);
    CHECK_EQ(registerLog(target, &log), XG_OK);
    const XgGestureRecognizerDesc desc =
        gestureDesc(XG_GESTURE_DRAG, 1u, 0u, 8, 0, XG_GESTURE_FLAG_NONE);
    uint32_t id = 0u;
    CHECK_EQ(registerGesture(desc, &id), XG_OK);

    XgEvent down = stampedPointer(XG_EVENT_POINTER_DOWN, target, 0.0f, 0.0f, 1000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &down), XG_OK);
    drainQueue();
    XgEvent m1 = stampedPointer(XG_EVENT_POINTER_MOVE, target, 40.0f, 0.0f, 2000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &m1), XG_OK);
    drainQueue();
    XgEvent m2 = stampedPointer(XG_EVENT_POINTER_MOVE, target, 50.0f, 0.0f, 3000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &m2), XG_OK);
    drainQueue();
    XgEvent m3 = stampedPointer(XG_EVENT_POINTER_MOVE, target, 60.0f, 0.0f, 4000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &m3), XG_OK);
    drainQueue();
    XgEvent up = stampedPointer(XG_EVENT_POINTER_UP, target, 60.0f, 0.0f, 5000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &up), XG_OK);
    drainQueue();

    CHECK_EQ(log.count, 4);
    CHECK_EQ(log.types[0], XG_EVENT_GESTURE_BEGIN);
    CHECK_EQ(log.types[1], XG_EVENT_GESTURE_UPDATE);
    CHECK_EQ(log.types[2], XG_EVENT_GESTURE_UPDATE);
    CHECK_EQ(log.types[3], XG_EVENT_GESTURE_END);
    CHECK_EQ(log.states[0], XG_GESTURE_STATE_BEGIN);
    CHECK_EQ(log.states[1], XG_GESTURE_STATE_UPDATE);
    CHECK_EQ(log.states[3], XG_GESTURE_STATE_END);
    CHECK_EQ(askState(id), XG_GESTURE_STATE_END);

    /* 重复的抬起不得再产 END */
    XgEvent up2 = stampedPointer(XG_EVENT_POINTER_UP, target, 60.0f, 0.0f, 6000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &up2), XG_OK);
    drainQueue();
    CHECK_EQ(log.gestures, 4);
    CHECK_EQ(log.types[3], XG_EVENT_GESTURE_END);
}

/* ── 优先级真正生效（desc.priority 大者优先） ─────────────────────────────── */

XG_TEST(GestureSemantics, HigherPriorityWinsClaim) {
    resetInput();
    EventLog log;
    const XgHandle target = makeTarget(92);
    CHECK_EQ(registerLog(target, &log), XG_OK);
    /* 低优先级先注册、高优先级后注册 ⇒ 高优先级应当先认领 */
    const XgGestureRecognizerDesc low =
        gestureDesc(XG_GESTURE_DRAG, 1u, 0u, 8, 1, XG_GESTURE_FLAG_NONE);
    const XgGestureRecognizerDesc high =
        gestureDesc(XG_GESTURE_DRAG, 1u, 0u, 8, 9, XG_GESTURE_FLAG_NONE);
    uint32_t lowId = 0u;
    uint32_t highId = 0u;
    CHECK_EQ(registerGesture(low, &lowId), XG_OK);
    CHECK_EQ(registerGesture(high, &highId), XG_OK);

    XgEvent down = stampedPointer(XG_EVENT_POINTER_DOWN, target, 0.0f, 0.0f, 1000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &down), XG_OK);
    drainQueue();
    XgEvent move = stampedPointer(XG_EVENT_POINTER_MOVE, target, 40.0f, 0.0f, 2000u);
    CHECK_EQ(XgEventQueue_Dispatch(target, &move), XG_OK);
    drainQueue();

    CHECK_EQ(askState(highId), XG_GESTURE_STATE_BEGIN);
    CHECK_EQ(askState(lowId), XG_GESTURE_STATE_NONE);
    CHECK_EQ(log.gestures, 1);
}
