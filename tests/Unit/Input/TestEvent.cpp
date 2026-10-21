/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestEvent.cpp
 *  模块:   tests（单元测试） / input（L5 输入与事件）
 *  职责:   事件本体、事件类型文本与分类、侧表旁路存储与事件池统计的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **序号是事件的身份证**：同一串输入两次派发，序号不同但**内容逐位相同**——
 *      确定性断言针对内容与计数，不针对序号（序号按设计单调递增）。
 *
 *      **负例必须"非空转"**：每个负例都配同入口同形状的正例，并断言正例的结果
 *      **确实变了**（判别值/序号/文本/统计），不是"没报错"而已。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/input/event（公共头）、input/internal/inputcore（白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *============================================================================*/
#include "InputFixtures.h"

#include "XGUI/Input/Event.h"

using namespace xgui_input_test;

XG_TEST(InputEvent, InitSetsTypeTargetAndSerial) {
    resetInput();
    XgEvent ev;
    memset(&ev, 0xFF, sizeof(ev));
    const XgStatus st = XgEvent_Init(&ev, XG_EVENT_KEY_DOWN, makeTarget(1));
    CHECK_EQ(st, XG_OK);
    CHECK_EQ(XgEvent_AskType(&ev), XG_EVENT_KEY_DOWN);
    CHECK_EQ(XgEvent_AskTarget(&ev), makeTarget(1));
    CHECK(XgEvent_AskSerial(&ev) != 0u);
    /* 载荷被整体清零（不分配内存） */
    CHECK_EQ(ev.u.key.key, 0u);
    CHECK_EQ(ev.u.key.text[0], 0);
}

XG_TEST(InputEvent, InitRejectsNullAndNoneType) {
    resetInput();
    XgEvent ev;
    memset(&ev, 0, sizeof(ev));
    CHECK_EQ(XgEvent_Init(nullptr, XG_EVENT_KEY_DOWN, XG_HANDLE_NULL), XG_BAD_PARAM);
    CHECK_EQ(XgEvent_Init(&ev, XG_EVENT_NONE, XG_HANDLE_NULL), XG_BAD_PARAM);
    /* 正例：同样的入口，合法类型必须成功且判别值确实变了 */
    CHECK_EQ(XgEvent_Init(&ev, XG_EVENT_KEY_UP, XG_HANDLE_NULL), XG_OK);
    CHECK_EQ(XgEvent_AskType(&ev), XG_EVENT_KEY_UP);
}

XG_TEST(InputEvent, AskTypeAndSerialHandleNull) {
    resetInput();
    CHECK_EQ(XgEvent_AskType(nullptr), XG_EVENT_NONE);
    CHECK_EQ(XgEvent_AskSerial(nullptr), 0u);
    CHECK_EQ(XgEvent_AskTarget(nullptr), XG_HANDLE_NULL);
    /* 正例：非空事件的序号严格递增 */
    XgEvent a;
    XgEvent b;
    CHECK_EQ(XgEvent_Init(&a, XG_EVENT_TIMER, XG_HANDLE_NULL), XG_OK);
    CHECK_EQ(XgEvent_Init(&b, XG_EVENT_TIMER, XG_HANDLE_NULL), XG_OK);
    CHECK(XgEvent_AskSerial(&b) > XgEvent_AskSerial(&a));
}

XG_TEST(InputEvent, SetTargetChangesTarget) {
    resetInput();
    XgEvent ev;
    CHECK_EQ(XgEvent_Init(&ev, XG_EVENT_FOCUS_IN, makeTarget(2)), XG_OK);
    CHECK_EQ(XgEvent_AskTarget(&ev), makeTarget(2));
    CHECK_EQ(XgEvent_SetTarget(&ev, makeTarget(3)), XG_OK);
    CHECK_EQ(XgEvent_AskTarget(&ev), makeTarget(3));
    /* 负例：空指针 */
    CHECK_EQ(XgEvent_SetTarget(nullptr, makeTarget(3)), XG_BAD_PARAM);
}

XG_TEST(InputEvent, AskTextReturnsKeyText) {
    resetInput();
    XgEvent ev;
    CHECK_EQ(XgEvent_Init(&ev, XG_EVENT_KEY_DOWN, XG_HANDLE_NULL), XG_OK);
    ev.u.key.text[0] = 'q';
    ev.u.key.text[1] = '\0';
    const char* text = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgEvent_AskText(&ev, &text, &len), XG_OK);
    CHECK(text != nullptr);
    CHECK_EQ(len, 1);
    CHECK_EQ(text[0], 'q');
    /* 负例：空出参；以及"不携带文本"的事件 */
    CHECK_EQ(XgEvent_AskText(&ev, nullptr, &len), XG_BAD_PARAM);
    XgEvent timer;
    CHECK_EQ(XgEvent_Init(&timer, XG_EVENT_TIMER, XG_HANDLE_NULL), XG_OK);
    CHECK_EQ(XgEvent_AskText(&timer, &text, &len), XG_NOT_FOUND);
}

XG_TEST(InputEvent, AskSidecarAndTextCarryImeContent) {
    resetInput();
    XgEvent ev;
    CHECK_EQ(XgEvent_Init(&ev, XG_EVENT_IME_COMMIT, XG_HANDLE_NULL), XG_OK);
    ev.u.ime.flags = XG_IME_FLAG_HAS_TEXT;
    ev.u.ime.textBytes = 5u;
    ev.u.ime.composingBytes = 0u;
    CHECK_EQ(xgui::input::attachSidecar(&ev, "hello", 5u), XG_OK);

    const void* data = nullptr;
    int32_t bytes = 0;
    CHECK_EQ(XgEvent_AskSidecar(&ev, &data, &bytes), XG_OK);
    CHECK(data != nullptr);
    CHECK_EQ(bytes, 5);
    CHECK_EQ(memcmp(data, "hello", 5), 0);

    const char* text = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgEvent_AskText(&ev, &text, &len), XG_OK);
    CHECK_EQ(len, 5);
    CHECK_EQ(memcmp(text, "hello", 5), 0);

    /* 负例：空出参；无侧表的事件 */
    CHECK_EQ(XgEvent_AskSidecar(&ev, nullptr, &bytes), XG_BAD_PARAM);
    XgEvent plain;
    CHECK_EQ(XgEvent_Init(&plain, XG_EVENT_TIMER, XG_HANDLE_NULL), XG_OK);
    CHECK_EQ(XgEvent_AskSidecar(&plain, &data, &bytes), XG_NOT_FOUND);
    CHECK_EQ(XgEvent_AskText(&plain, &text, &len), XG_NOT_FOUND);
}

XG_TEST(InputEvent, EventTypeTextIsStable) {
    resetInput();
    CHECK(strcmp(XgEventType_Text(XG_EVENT_POINTER_MOVE), "POINTER_MOVE") == 0);
    CHECK(strcmp(XgEventType_Text(XG_EVENT_IME_COMMIT), "IME_COMMIT") == 0);
    /* 未登记类型返回哨兵文本（恒非 NULL） */
    const char* unknown = XgEventType_Text(static_cast<XgEventType>(0x7FFE));
    CHECK(unknown != nullptr);
    CHECK(strcmp(unknown, "XG_EVENT_UNKNOWN") == 0);
}

XG_TEST(InputEvent, EventTypeClassification) {
    resetInput();
    CHECK(XgEventType_IsPointer(XG_EVENT_POINTER_MOVE));
    CHECK(!XgEventType_IsPointer(XG_EVENT_KEY_DOWN));
    CHECK(XgEventType_IsKey(XG_EVENT_KEY_DOWN));
    CHECK(!XgEventType_IsKey(XG_EVENT_POINTER_MOVE));
    CHECK(XgEventType_IsTouch(XG_EVENT_TOUCH_BEGIN));
    CHECK(XgEventType_IsTouch(XG_EVENT_PEN_MOVE));
    CHECK(!XgEventType_IsTouch(XG_EVENT_KEY_DOWN));
    CHECK(XgEventType_IsIme(XG_EVENT_IME_PREEDIT));
    CHECK(!XgEventType_IsIme(XG_EVENT_KEY_DOWN));
    CHECK(XgEventType_IsGesture(XG_EVENT_GESTURE_BEGIN));
    CHECK(!XgEventType_IsGesture(XG_EVENT_KEY_DOWN));
}

XG_TEST(InputEvent, PoolStatsReportUsage) {
    resetInput();
    XgEventPoolStats stats;
    CHECK_EQ(XgEventPool_AskStats(&stats), XG_OK);
    CHECK(stats.poolCapacity > 0);
    CHECK_EQ(stats.liveEvents, 0);
    /* 负例：空出参 */
    CHECK_EQ(XgEventPool_AskStats(nullptr), XG_BAD_PARAM);

    /* 正例：挂接侧表后统计确实变了（可观测） */
    XgEvent ev;
    CHECK_EQ(XgEvent_Init(&ev, XG_EVENT_IME_PREEDIT, XG_HANDLE_NULL), XG_OK);
    CHECK_EQ(xgui::input::attachSidecar(&ev, "abc", 3u), XG_OK);
    XgEventPoolStats after;
    CHECK_EQ(XgEventPool_AskStats(&after), XG_OK);
    CHECK(after.sidecarLive > stats.sidecarLive);
    CHECK(after.sidecarBytes > stats.sidecarBytes);
    CHECK(after.allocCount > stats.allocCount);
    xgui::input::releaseSidecar(&ev);
}
