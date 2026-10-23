/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestInputDispatch.cpp
 *  模块:   tests（集成测试） / integration（L4 链路① 输入→派发→响应）
 *  职责:   L5 输入层 → L7 控件层的跨层链路集成测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **跨了哪几层**：L5 Input（事件构造 / 队列 / 派发阶段机）+ L7 Widget
 *      （控件作为派发目标与事件处理器宿主）。单元测试只会分别测"事件能不能
 *      构造"与"控件有没有处理器"；本文件测的是**一次点击从事件体走到控件
 *      响应**的完整往返。
 *      **断言重心在"载荷不失真"**：派发是**同步**的，处理器拿到的是调用方
 *      构造的那个事件体 ⇒ 类型、目标、指针坐标、阶段、按键掩码、全局序号
 *      必须逐字段原样到达。任何一处拷贝/改写/提前返回都会被抓到。
 *
 *      **坏路径与正例同形**：同一条派发链，"目标没有处理器"必须返回错误码
 *      而不是崩在空指针上；"阶段越界"必须返回 `XG_INPUT_PHASE_INVALID`
 *      而不是静默按默认阶段跑。
 *
 *      ⚠ **本文件不假设派发会遍历控件树**：L5 的派发链由事件的 `origin`（链根）
 *        与 `target`（链尾）构成，**不查控件树的父子关系** ⇒ "捕获/冒泡阶段
 *        回到链根"是链的语义，不是祖先链的语义。本文件因此显式给事件填
 *        `origin`，并对"两端各自登记处理器"分别断言。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、tests/integration/integrationharness
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（16 篇 §2 L4 集成测试层落地）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cstring>

#include "IntegrationHarness.h"
#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/Event.h"
#include "XGUI/Widget/Widget.h"

using xguiint::EventProbe;
using xguiint::WidgetTree;

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、派发主链：事件体 → 处理器 → 载荷原样到达
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationInput, PointerDownReachesRegisteredHandler) {
    WidgetTree tree;
    CHECK(xguiint::buildTree(&tree));

    EventProbe probe;
    CHECK_EQ(XgEventQueue_RegisterHandler(tree.second, xguiint::onProbeEvent, &probe),
             static_cast<long long>(XG_OK));

    XgEvent ev;
    std::memset(&ev, 0, sizeof(ev));
    CHECK_EQ(XgEvent_Init(&ev, XG_EVENT_POINTER_DOWN, tree.second),
             static_cast<long long>(XG_OK));
    /* 构造时就把序号**记下来**（后面要与处理器收到的序号逐位比对）。 */
    const uint64_t evSerial = XgEvent_AskSerial(&ev);
    CHECK(evSerial > 0u);
    ev.u.pointer.positionX = 12.5f;
    ev.u.pointer.positionY = 7.25f;
    ev.u.pointer.phase = XG_POINTER_PHASE_DOWN;
    ev.u.pointer.button = 1u;

    CHECK_EQ(XgEventQueue_Dispatch(tree.second, &ev), static_cast<long long>(XG_OK));

    /* 响应次数：恰好一次（多一次 ⇒ 同一事件被派发两遍）。 */
    CHECK_EQ(probe.calls, 1);
    /* 事件类型：不得被改写（0x0103 = XG_EVENT_POINTER_DOWN）。 */
    CHECK_EQ(static_cast<long long>(probe.lastType),
             static_cast<long long>(XG_EVENT_POINTER_DOWN));
    /* 目标：仍是当初选定的那个控件。 */
    CHECK(probe.lastTarget == tree.second);
    /* 载荷：坐标 / 阶段 / 按键掩码逐字段原样到达。 */
    CHECK_NEAR(probe.lastX, 12.5, 1e-6);
    CHECK_NEAR(probe.lastY, 7.25, 1e-6);
    CHECK_EQ(static_cast<long long>(probe.lastPhase),
             static_cast<long long>(XG_POINTER_PHASE_DOWN));
    CHECK_EQ(probe.lastButton, 1u);
    /* 全局序号：必须**原样**到达（派发不得改写/重编序号）。
     * ⚠ 原来只断 "> 0"（事件池分配过就恒真）⇒ 这里断**精确值**：处理器收到
     *   的序号必须等于构造时分配的那个。 */
    CHECK(probe.lastSerial == evSerial);
    /* 序号全局单调递增：再构造一个事件 ⇒ 序号必须**严格变大**（可证伪：
     *   序号不再自增、或被复用，这条立刻红）。 */
    XgEvent evNext;
    std::memset(&evNext, 0, sizeof(evNext));
    CHECK_EQ(XgEvent_Init(&evNext, XG_EVENT_POINTER_MOVE, tree.second),
             static_cast<long long>(XG_OK));
    CHECK(XgEvent_AskSerial(&evNext) > evSerial);

    CHECK_EQ(XgEventQueue_UnregisterHandler(tree.second), static_cast<long long>(XG_OK));
}

XG_TEST(IntegrationInput, DispatchToWidgetWithoutHandlerIsRejected) {
    WidgetTree tree;
    CHECK(xguiint::buildTree(&tree));

    /* 目标没有注册处理器 ⇒ 必须返回错误码（不是崩溃、也不是"静默成功"）。 */
    XgEvent ev;
    std::memset(&ev, 0, sizeof(ev));
    CHECK_EQ(XgEvent_Init(&ev, XG_EVENT_POINTER_DOWN, tree.second),
             static_cast<long long>(XG_OK));
    const XgStatus st = XgEventQueue_Dispatch(tree.second, &ev);
    CHECK_NE(st, static_cast<long long>(XG_OK));
    CHECK_EQ(st, static_cast<long long>(XG_BAD_PARAM));
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、派发阶段机：捕获→目标→冒泡的顺序、接受即终止、阶段越界被拒
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationInput, TargetPhaseReachesTheWidgetHandler) {
    WidgetTree tree;
    CHECK(xguiint::buildTree(&tree));

    EventProbe probe;
    CHECK_EQ(XgEventQueue_RegisterHandler(tree.second, xguiint::onProbeEvent, &probe),
             static_cast<long long>(XG_OK));

    /* 目标阶段：处理器必须被调用，且载荷原样到达。 */
    XgEvent evTarget;
    std::memset(&evTarget, 0, sizeof(evTarget));
    CHECK_EQ(XgEvent_Init(&evTarget, XG_EVENT_POINTER_MOVE, tree.second),
             static_cast<long long>(XG_OK));
    evTarget.u.pointer.positionX = 3.5f;
    CHECK_EQ(XgEventQueue_DispatchPhase(tree.second, &evTarget, XG_PHASE_TARGET),
             static_cast<long long>(XG_OK));
    CHECK_EQ(probe.calls, 1);
    CHECK_EQ(static_cast<long long>(probe.lastType),
             static_cast<long long>(XG_EVENT_POINTER_MOVE));
    CHECK_NEAR(probe.lastX, 3.5, 1e-6);
    CHECK(probe.lastTarget == tree.second);

    CHECK_EQ(XgEventQueue_UnregisterHandler(tree.second), static_cast<long long>(XG_OK));
}

XG_TEST(IntegrationInput, CaptureAndBubblePhasesReachTheOriginHandler) {
    WidgetTree tree;
    CHECK(xguiint::buildTree(&tree));

    /* 三阶段机的链由事件的 origin（链根）与 target（链尾）构成 ⇒ 两端都要
     * 各自登记处理器，阶段机的行为才可判。
     * ⚠ 这里用"继续"语义的处理器：接受（ACCEPT）会**终止所有后续阶段**
     *   （公共契约），那会把目标阶段直接掐掉，测不出阶段顺序。 */
    EventProbe originProbe;
    EventProbe targetProbe;
    CHECK_EQ(XgEventQueue_RegisterHandler(tree.root, xguiint::onProbeEventContinue, &originProbe),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgEventQueue_RegisterHandler(tree.second, xguiint::onProbeEventContinue, &targetProbe),
             static_cast<long long>(XG_OK));

    /* 捕获阶段：链根（origin）被访问，链尾不被访问。 */
    XgEvent evCapture;
    std::memset(&evCapture, 0, sizeof(evCapture));
    CHECK_EQ(XgEvent_Init(&evCapture, XG_EVENT_POINTER_MOVE, tree.second),
             static_cast<long long>(XG_OK));
    evCapture.origin = tree.root;
    CHECK_EQ(XgEventQueue_DispatchPhase(tree.second, &evCapture, XG_PHASE_CAPTURE),
             static_cast<long long>(XG_OK));
    CHECK_EQ(originProbe.calls, 1);
    CHECK_EQ(targetProbe.calls, 0);

    /* 目标阶段：只有链尾被访问。 */
    XgEvent evTarget;
    std::memset(&evTarget, 0, sizeof(evTarget));
    CHECK_EQ(XgEvent_Init(&evTarget, XG_EVENT_POINTER_MOVE, tree.second),
             static_cast<long long>(XG_OK));
    evTarget.origin = tree.root;
    CHECK_EQ(XgEventQueue_DispatchPhase(tree.second, &evTarget, XG_PHASE_TARGET),
             static_cast<long long>(XG_OK));
    CHECK_EQ(originProbe.calls, 1);
    CHECK_EQ(targetProbe.calls, 1);

    /* 冒泡阶段：回到链根（自叶至根），链尾不被再次访问。 */
    XgEvent evBubble;
    std::memset(&evBubble, 0, sizeof(evBubble));
    CHECK_EQ(XgEvent_Init(&evBubble, XG_EVENT_POINTER_MOVE, tree.second),
             static_cast<long long>(XG_OK));
    evBubble.origin = tree.root;
    CHECK_EQ(XgEventQueue_DispatchPhase(tree.second, &evBubble, XG_PHASE_BUBBLE),
             static_cast<long long>(XG_OK));
    CHECK_EQ(originProbe.calls, 2);
    CHECK_EQ(targetProbe.calls, 1);

    /* 三阶段全跑（phase == COUNT ⇒ 捕获→目标→冒泡）⇒ 链根被访问 2 次、
     * 链尾 1 次（顺序即语义）。 */
    XgEvent evAll;
    std::memset(&evAll, 0, sizeof(evAll));
    CHECK_EQ(XgEvent_Init(&evAll, XG_EVENT_POINTER_MOVE, tree.second),
             static_cast<long long>(XG_OK));
    evAll.origin = tree.root;
    CHECK_EQ(XgEventQueue_Dispatch(tree.second, &evAll), static_cast<long long>(XG_OK));
    CHECK_EQ(originProbe.calls, 4);
    CHECK_EQ(targetProbe.calls, 2);

    CHECK_EQ(XgEventQueue_UnregisterHandler(tree.root), static_cast<long long>(XG_OK));
    CHECK_EQ(XgEventQueue_UnregisterHandler(tree.second), static_cast<long long>(XG_OK));
}

XG_TEST(IntegrationInput, AcceptedEventTerminatesTheLaterPhases) {
    WidgetTree tree;
    CHECK(xguiint::buildTree(&tree));

    /* "接受"语义：处理器返回 ACCEPT ⇒ **终止所有后续阶段**（公共契约）。 */
    EventProbe originProbe;
    EventProbe targetProbe;
    CHECK_EQ(XgEventQueue_RegisterHandler(tree.root, xguiint::onProbeEvent, &originProbe),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgEventQueue_RegisterHandler(tree.second, xguiint::onProbeEvent, &targetProbe),
             static_cast<long long>(XG_OK));

    XgEvent ev;
    std::memset(&ev, 0, sizeof(ev));
    CHECK_EQ(XgEvent_Init(&ev, XG_EVENT_POINTER_MOVE, tree.second),
             static_cast<long long>(XG_OK));
    ev.origin = tree.root;
    CHECK_EQ(XgEventQueue_Dispatch(tree.second, &ev), static_cast<long long>(XG_OK));

    /* 捕获阶段链根接受了 ⇒ 目标阶段与冒泡阶段都不再发生。 */
    CHECK_EQ(originProbe.calls, 1);
    CHECK_EQ(targetProbe.calls, 0);

    CHECK_EQ(XgEventQueue_UnregisterHandler(tree.root), static_cast<long long>(XG_OK));
    CHECK_EQ(XgEventQueue_UnregisterHandler(tree.second), static_cast<long long>(XG_OK));
}

XG_TEST(IntegrationInput, OutOfRangeDispatchPhaseIsRejected) {
    WidgetTree tree;
    CHECK(xguiint::buildTree(&tree));

    EventProbe probe;
    CHECK_EQ(XgEventQueue_RegisterHandler(tree.second, xguiint::onProbeEvent, &probe),
             static_cast<long long>(XG_OK));

    XgEvent ev;
    std::memset(&ev, 0, sizeof(ev));
    CHECK_EQ(XgEvent_Init(&ev, XG_EVENT_POINTER_MOVE, tree.second),
             static_cast<long long>(XG_OK));
    /* 阶段号越界（XG_PHASE_COUNT 不是合法阶段）⇒ 必须明确报错。 */
    CHECK_EQ(XgEventQueue_DispatchPhase(tree.second, &ev, XG_PHASE_COUNT),
             static_cast<long long>(XG_INPUT_PHASE_INVALID));
    /* 被拒的调用不得顺带触发处理器。 */
    CHECK_EQ(probe.calls, 0);

    CHECK_EQ(XgEventQueue_UnregisterHandler(tree.second), static_cast<long long>(XG_OK));
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、队列路径：投递 → 入队 → 取出（顺序即语义）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationInput, PostedEventsAreQueuedAndTakenInOrder) {
    WidgetTree tree;
    CHECK(xguiint::buildTree(&tree));

    /* ⚠ **投递要求目标已登记处理器**（L5 派发器：目标未登记处理器 ⇒ 无效目标）：
     *   没有处理器的目标投递会被拒（XG_BAD_PARAM）⇒ 先注册再投递。 */
    EventProbe probe;
    CHECK_EQ(XgEventQueue_RegisterHandler(tree.second, xguiint::onProbeEvent, &probe),
             static_cast<long long>(XG_OK));

    XgEvent ev0;
    XgEvent ev1;
    XgEvent ev2;
    std::memset(&ev0, 0, sizeof(ev0));
    std::memset(&ev1, 0, sizeof(ev1));
    std::memset(&ev2, 0, sizeof(ev2));
    CHECK_EQ(XgEvent_Init(&ev0, XG_EVENT_POINTER_MOVE, tree.second),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgEvent_Init(&ev1, XG_EVENT_POINTER_DOWN, tree.second),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgEvent_Init(&ev2, XG_EVENT_POINTER_UP, tree.second),
             static_cast<long long>(XG_OK));
    ev0.u.pointer.positionX = 1.0f;
    ev1.u.pointer.positionX = 2.0f;
    ev2.u.pointer.positionX = 3.0f;

    const int64_t before = XgEventQueue_AskCount();
    CHECK_EQ(XgEventQueue_Post(tree.second, &ev0, XG_POST_NO_MERGE),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgEventQueue_Post(tree.second, &ev1, XG_POST_NO_MERGE),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgEventQueue_Post(tree.second, &ev2, XG_POST_NO_MERGE),
             static_cast<long long>(XG_OK));

    /* 三条都在队列里（逐条投递 ⇒ 没有被合并掉）。 */
    CHECK_EQ(XgEventQueue_AskCount() - before, 3);

    XgEvent taken[4];
    std::memset(taken, 0, sizeof(taken));
    int32_t takenCount = 0;
    CHECK_EQ(XgEventQueue_Take(taken, 4, &takenCount), static_cast<long long>(XG_OK));
    CHECK_EQ(takenCount, 3);
    /* 顺序即语义：FIFO。 */
    CHECK_EQ(static_cast<long long>(taken[0].type),
             static_cast<long long>(XG_EVENT_POINTER_MOVE));
    CHECK_EQ(static_cast<long long>(taken[1].type),
             static_cast<long long>(XG_EVENT_POINTER_DOWN));
    CHECK_EQ(static_cast<long long>(taken[2].type),
             static_cast<long long>(XG_EVENT_POINTER_UP));
    /* 载荷同样不失真。 */
    CHECK_NEAR(taken[2].u.pointer.positionX, 3.0, 1e-6);
    /* 取出后队列回到原水位。 */
    CHECK_EQ(XgEventQueue_AskCount(), before);

    CHECK_EQ(XgEventQueue_UnregisterHandler(tree.second), static_cast<long long>(XG_OK));
}
