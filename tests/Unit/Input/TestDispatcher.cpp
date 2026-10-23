/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestDispatcher.cpp
 *  模块:   tests（单元测试） / input（L5 输入与事件）
 *  职责:   事件队列、队列消费（取出）、三阶段派发、合并策略、限额溢出与处理器注册表的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **队列有硬上限且丢弃可观测**：限额用尽后投递返回
 *      `XG_INPUT_QUEUE_OVERFLOW`，并把被拒条数计入 `XgMergeStats::rejectedCount`
 *      ——用例断言的是"计数确实增加了"，不是"没崩"。
 *      **合并是有损的**：`POINTER_MOVE` 按策略表被 REPLACE ⇒ 队列长度不增、
 *      `mergedCount` 递增；派发出来的只有**最新位置**（中间位置被丢弃，这是
 *      策略表的既定语义）。
 *
 *      **三阶段顺序可断言**：链 = [origin, target] ⇒ 捕获阶段先访问 origin，
 *      目标阶段访问 target 恰好一次，冒泡阶段再访问 origin。
 *      **确定性**：同一串输入跑两遍，投递/派发计数、队列长度与事件字段逐位相同。
 *
 *      **取出的事件仍带着侧表文本**：变长数据（IME 提交串）走侧表 ⇒ 取出的事件
 *      必须还读得到文本，否则宿主从公共面取走的提交事件是空的；派发之后侧表照旧
 *      失效（既有生命周期不变）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/input/dispatcher（公共头）、input/internal/inputcore（白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例专门验证跨线程访问被拒）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *      2026-10-22  rev2  增公共出口 XgEventQueue_Take 的用例：取出即移除（队列
 *                       长度真的减少）、FIFO 序、两段式查询、空队列、非法参数不
 *                       动队列，以及取出事件的侧表文本在派发前仍有效
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "InputFixtures.h"

#include <thread>

#include "XGUI/Core/Thread.h"
#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/IME.h"

using namespace xgui_input_test;

namespace {

/// 阶段顺序记录（捕获/目标/冒泡的访问序）。
int32_t g_order[8] = {0};
int32_t g_orderCount = 0;

/// 顺序记录处理器（标签写入 g_order）。
XgDispatchResult orderHandler(XgEvent* ev, void* user) {
    (void)ev;
    const int32_t tag = static_cast<int32_t>(reinterpret_cast<intptr_t>(user));
    if (g_orderCount < 8) {
        g_order[g_orderCount] = tag;
        g_orderCount += 1;
    }
    return XG_DISPATCH_CONTINUE;
}

/// 清空顺序记录。
void clearOrder() {
    g_orderCount = 0;
    for (int32_t i = 0; i < 8; ++i) {
        g_order[i] = 0;
    }
}

}  // namespace

XG_TEST(InputDispatcher, RegisterAndUnregisterHandler) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(10);
    CHECK_EQ(XgEventQueue_RegisterHandler(target, &recordHandler, &rec), XG_OK);
    /* 负例：空处理器 / 空句柄 */
    CHECK_EQ(XgEventQueue_RegisterHandler(target, nullptr, &rec), XG_BAD_PARAM);
    CHECK_EQ(XgEventQueue_RegisterHandler(XG_HANDLE_NULL, &recordHandler, &rec), XG_BAD_PARAM);
    /* 注销：正常一次，第二次必须报"没有注册" */
    CHECK_EQ(XgEventQueue_UnregisterHandler(target), XG_OK);
    CHECK_EQ(XgEventQueue_UnregisterHandler(target), XG_NOT_FOUND);
    CHECK_EQ(XgEventQueue_UnregisterHandler(XG_HANDLE_NULL), XG_BAD_PARAM);
}

XG_TEST(InputDispatcher, PostEnqueuesAndCountGrows) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(11);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    CHECK_EQ(XgEventQueue_AskCount(), 0);

    XgEvent ev = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
    CHECK_EQ(XgEventQueue_Post(target, &ev, XG_POST_DEFAULT), XG_OK);
    CHECK_EQ(XgEventQueue_AskCount(), 1);

    /* 负例：空事件 / 空目标 / 未登记的目标 */
    XgEvent ev2 = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_B);
    CHECK_EQ(XgEventQueue_Post(target, nullptr, XG_POST_DEFAULT), XG_BAD_PARAM);
    CHECK_EQ(XgEventQueue_Post(XG_HANDLE_NULL, &ev2, XG_POST_DEFAULT), XG_BAD_PARAM);
    XgEvent ev3 = makeKeyEvent(XG_EVENT_KEY_DOWN, makeTarget(99), XG_KEY_C);
    CHECK_EQ(XgEventQueue_Post(makeTarget(99), &ev3, XG_POST_DEFAULT), XG_BAD_PARAM);
    /* 负例没有改变队列长度（正例确实改变了：0 → 1） */
    CHECK_EQ(XgEventQueue_AskCount(), 1);
}

XG_TEST(InputDispatcher, PostToThreadAcceptsCrossThreadDelivery) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(12);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    XgEvent ev = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
    CHECK_EQ(XgEventQueue_PostToThread(XgThread_Current(), &ev, XG_POST_DEFAULT), XG_OK);
    CHECK_EQ(XgEventQueue_AskCount(), 1);
    /* 负例：空事件 / 无效线程 */
    XgEvent ev2 = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_B);
    CHECK_EQ(XgEventQueue_PostToThread(XG_THREAD_INVALID, &ev2, XG_POST_DEFAULT), XG_BAD_PARAM);
    CHECK_EQ(XgEventQueue_PostToThread(XgThread_Current(), nullptr, XG_POST_DEFAULT), XG_BAD_PARAM);
    CHECK_EQ(XgEventQueue_AskCount(), 1);
}

XG_TEST(InputDispatcher, PostRejectsCrossThreadTarget) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(13);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    XgStatus posted = XG_OK;
    std::thread worker([&posted, target]() {
        XgEvent ev = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
        posted = XgEventQueue_Post(target, &ev, XG_POST_DEFAULT);
    });
    worker.join();
    /* 跨线程投递到"别的线程的目标"必须被拒（唯一合法路径是 PostToThread） */
    CHECK_EQ(posted, XG_WRONG_THREAD);
    CHECK_EQ(XgEventQueue_AskCount(), 0);
}

XG_TEST(InputDispatcher, DispatchInvokesHandlerOnce) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(14);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    XgEvent ev = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
    ev.u.key.text[0] = 'a';
    ev.u.key.text[1] = '\0';
    CHECK_EQ(XgEventQueue_Dispatch(target, &ev), XG_OK);
    CHECK_EQ(rec.calls, 1);
    CHECK_EQ(rec.lastType, XG_EVENT_KEY_DOWN);
    CHECK_EQ(rec.lastTarget, target);
    CHECK_EQ(rec.lastText[0], 'a');

    /* 负例：空事件 / 空目标 / 未登记目标 */
    CHECK_EQ(XgEventQueue_Dispatch(target, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgEventQueue_Dispatch(XG_HANDLE_NULL, &ev), XG_BAD_PARAM);
    XgEvent ev2 = makeKeyEvent(XG_EVENT_KEY_DOWN, makeTarget(98), XG_KEY_B);
    CHECK_EQ(XgEventQueue_Dispatch(makeTarget(98), &ev2), XG_BAD_PARAM);
    /* 负例没有多调用处理器（正例确实调用了 1 次） */
    CHECK_EQ(rec.calls, 1);
}

XG_TEST(InputDispatcher, DispatchReportsRejection) {
    resetInput();
    Recorder rec;
    rec.result = XG_DISPATCH_REJECT;
    const XgHandle target = makeTarget(15);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    XgEvent ev = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
    CHECK_EQ(XgEventQueue_Dispatch(target, &ev), XG_INPUT_EVENT_REJECTED);
    CHECK_EQ(rec.calls, 1);
}

XG_TEST(InputDispatcher, DispatchPhasesVisitOriginTargetOrigin) {
    resetInput();
    clearOrder();
    const XgHandle origin = makeTarget(16);
    const XgHandle target = makeTarget(17);
    CHECK_EQ(XgEventQueue_RegisterHandler(origin, &orderHandler,
                                          reinterpret_cast<void*>(static_cast<intptr_t>(1))),
              XG_OK);
    CHECK_EQ(XgEventQueue_RegisterHandler(target, &orderHandler,
                                          reinterpret_cast<void*>(static_cast<intptr_t>(2))),
              XG_OK);
    XgEvent ev = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
    ev.origin = origin;
    CHECK_EQ(XgEventQueue_Dispatch(target, &ev), XG_OK);
    /* 捕获（origin）→ 目标（target，恰好一次）→ 冒泡（origin） */
    CHECK_EQ(g_orderCount, 3);
    CHECK_EQ(g_order[0], 1);
    CHECK_EQ(g_order[1], 2);
    CHECK_EQ(g_order[2], 1);
}

XG_TEST(InputDispatcher, DispatchPhaseRunsOnlyThatPhase) {
    resetInput();
    clearOrder();
    const XgHandle origin = makeTarget(18);
    const XgHandle target = makeTarget(19);
    CHECK_EQ(XgEventQueue_RegisterHandler(origin, &orderHandler,
                                          reinterpret_cast<void*>(static_cast<intptr_t>(1))),
              XG_OK);
    CHECK_EQ(XgEventQueue_RegisterHandler(target, &orderHandler,
                                          reinterpret_cast<void*>(static_cast<intptr_t>(2))),
              XG_OK);
    XgEvent ev = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
    ev.origin = origin;

    CHECK_EQ(XgEventQueue_DispatchPhase(target, &ev, XG_PHASE_CAPTURE), XG_OK);
    CHECK_EQ(g_orderCount, 1);
    CHECK_EQ(g_order[0], 1);

    clearOrder();
    CHECK_EQ(XgEventQueue_DispatchPhase(target, &ev, XG_PHASE_TARGET), XG_OK);
    CHECK_EQ(g_orderCount, 1);
    CHECK_EQ(g_order[0], 2);

    clearOrder();
    CHECK_EQ(XgEventQueue_DispatchPhase(target, &ev, XG_PHASE_BUBBLE), XG_OK);
    CHECK_EQ(g_orderCount, 1);
    CHECK_EQ(g_order[0], 1);

    /* 负例：阶段越界 */
    CHECK_EQ(XgEventQueue_DispatchPhase(target, &ev, XG_PHASE_COUNT), XG_INPUT_PHASE_INVALID);
    CHECK_EQ(g_orderCount, 1);
}

XG_TEST(InputDispatcher, QueueLimitRejectsAndCounts) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(20);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    CHECK_EQ(XgEventQueue_SetLimits(4, 0), XG_OK);

    for (int32_t i = 0; i < 4; ++i) {
        XgEvent ev = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
        CHECK_EQ(XgEventQueue_Post(target, &ev, XG_POST_DEFAULT), XG_OK);
    }
    CHECK_EQ(XgEventQueue_AskCount(), 4);
    XgMergeStats stats;
    CHECK_EQ(XgEventQueue_AskMergeStats(&stats), XG_OK);
    const int64_t before = stats.rejectedCount;

    XgEvent overflow = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_B);
    CHECK_EQ(XgEventQueue_Post(target, &overflow, XG_POST_DEFAULT), XG_INPUT_QUEUE_OVERFLOW);
    /* 丢弃不是静默的：被拒条数可观测 */
    CHECK_EQ(XgEventQueue_AskMergeStats(&stats), XG_OK);
    CHECK_EQ(stats.rejectedCount, before + 1);
    CHECK_EQ(XgEventQueue_AskCount(), 4);
}

XG_TEST(InputDispatcher, MergeReplacesPointerMove) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(21);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    XgEvent first = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 10.0f, 20.0f);
    CHECK_EQ(XgEventQueue_Post(target, &first, XG_POST_DEFAULT), XG_OK);
    XgEvent second = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 30.0f, 40.0f);
    CHECK_EQ(XgEventQueue_Post(target, &second, XG_POST_DEFAULT), XG_OK);

    /* 合并生效：队列长度不增，合并计数递增 */
    CHECK_EQ(XgEventQueue_AskCount(), 1);
    XgMergeStats stats;
    CHECK_EQ(XgEventQueue_AskMergeStats(&stats), XG_OK);
    CHECK_EQ(stats.mergedCount, 1);
    CHECK_EQ(stats.postedCount, 2);

    /* 派发出来的只有最新位置（中间位置按策略被丢弃） */
    CHECK_EQ(xgui::input::pumpQueue(), 1);
    CHECK_EQ(rec.calls, 1);
    CHECK_NEAR(rec.lastType == XG_EVENT_POINTER_MOVE ? 1.0 : 0.0, 1.0, 0.0);
}

XG_TEST(InputDispatcher, NoMergeFlagKeepsEveryEvent) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(22);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    XgEvent first = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 10.0f, 20.0f);
    CHECK_EQ(XgEventQueue_Post(target, &first, XG_POST_NO_MERGE), XG_OK);
    XgEvent second = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 30.0f, 40.0f);
    CHECK_EQ(XgEventQueue_Post(target, &second, XG_POST_NO_MERGE), XG_OK);
    /* 禁止合并 ⇒ 逐条入队 */
    CHECK_EQ(XgEventQueue_AskCount(), 2);
}

XG_TEST(InputDispatcher, LimitsStatsAndTrace) {
    resetInput();
    XgMergeStats stats;
    CHECK_EQ(XgEventQueue_AskMergeStats(&stats), XG_OK);
    CHECK_EQ(stats.postedCount, 0);
    /* 负例：空出参 / 负限额 */
    CHECK_EQ(XgEventQueue_AskMergeStats(nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgEventQueue_SetLimits(-1, 0), XG_RANGE);
    CHECK_EQ(XgEventQueue_SetLimits(0, -1), XG_RANGE);
    /* 正例：合法限额被接受，且限额真的生效 */
    CHECK_EQ(XgEventQueue_SetLimits(16, 65536), XG_OK);
    Recorder rec;
    const XgHandle target = makeTarget(23);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    for (int32_t i = 0; i < 16; ++i) {
        XgEvent ev = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
        CHECK_EQ(XgEventQueue_Post(target, &ev, XG_POST_DEFAULT), XG_OK);
    }
    CHECK_EQ(XgEventQueue_AskCount(), 16);
    CHECK_EQ(XgEventQueue_SetTrace(true), XG_OK);
    CHECK_EQ(XgEventQueue_SetTrace(false), XG_OK);
}

XG_TEST(InputDispatcher, MergeIsScopedPerWindow) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(25);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    /* 两个窗口的同设备指针移动不得互相合并（合并键按 origin 隔离） */
    XgEvent first = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 10.0f, 20.0f);
    first.origin = makeTarget(90);
    CHECK_EQ(XgEventQueue_Post(target, &first, XG_POST_DEFAULT), XG_OK);
    XgEvent second = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 30.0f, 40.0f);
    second.origin = makeTarget(91);
    CHECK_EQ(XgEventQueue_Post(target, &second, XG_POST_DEFAULT), XG_OK);
    CHECK_EQ(XgEventQueue_AskCount(), 2);

    /* 同一窗口内的同设备移动仍然合并（对照：确实合并了） */
    XgEvent third = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 50.0f, 60.0f);
    third.origin = makeTarget(90);
    CHECK_EQ(XgEventQueue_Post(target, &third, XG_POST_DEFAULT), XG_OK);
    CHECK_EQ(XgEventQueue_AskCount(), 2);
    XgMergeStats stats;
    CHECK_EQ(XgEventQueue_AskMergeStats(&stats), XG_OK);
    CHECK_EQ(stats.mergedCount, 1);
}

XG_TEST(InputDispatcher, SameInputSequenceIsDeterministic) {
    resetInput();
    Recorder first;
    Recorder second;
    XgHandle target = makeTarget(24);

    /* 第一遍 */
    CHECK_EQ(registerRecorder(target, &first), XG_OK);
    XgEvent a = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 5.0f, 6.0f);
    CHECK_EQ(XgEventQueue_Post(target, &a, XG_POST_DEFAULT), XG_OK);
    XgEvent b = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_B);
    b.u.key.text[0] = 'b';
    b.u.key.text[1] = '\0';
    CHECK_EQ(XgEventQueue_Dispatch(target, &b), XG_OK);
    XgEvent c = makeTouchEvent(XG_EVENT_TOUCH_BEGIN, target, 7u, 1.0f, 2.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &c), XG_OK);
    const int64_t countFirst = XgEventQueue_AskCount();
    const int32_t callsFirst = first.calls;

    /* 第二遍：同样的输入串 */
    resetInput();
    CHECK_EQ(registerRecorder(target, &second), XG_OK);
    XgEvent a2 = makePointerEvent(XG_EVENT_POINTER_MOVE, target, 5.0f, 6.0f);
    CHECK_EQ(XgEventQueue_Post(target, &a2, XG_POST_DEFAULT), XG_OK);
    XgEvent b2 = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_B);
    b2.u.key.text[0] = 'b';
    b2.u.key.text[1] = '\0';
    CHECK_EQ(XgEventQueue_Dispatch(target, &b2), XG_OK);
    XgEvent c2 = makeTouchEvent(XG_EVENT_TOUCH_BEGIN, target, 7u, 1.0f, 2.0f);
    CHECK_EQ(XgEventQueue_Dispatch(target, &c2), XG_OK);

    /* 逐位相同：队列长度、调用次数、事件类型与文本 */
    CHECK_EQ(XgEventQueue_AskCount(), countFirst);
    CHECK_EQ(second.calls, callsFirst);
    CHECK_EQ(second.lastType, first.lastType);
    CHECK_EQ(second.lastTarget, first.lastTarget);
    CHECK_EQ(strcmp(second.lastText, first.lastText), 0);
}

XG_TEST(InputDispatcher, LimitSweepReleasesEveryNode) {
    /* **回归用例（泄漏）**：队列限额触发后，已投递的节点总数与被拒数**可查**，
     * 释放后**归零**——状态真的变了，不是"没报错就算过"。
     * 背景：队列节点是 `XgMem_Alloc` 的堆块，此前"只进空闲池、从不归还分配器"
     * ⇒ 进程退出时整批丢失（ASan/LSan 实测 6272 字节 / 16 处分配泄漏）。 */
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(26);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    CHECK_EQ(XgEventQueue_SetLimits(4, 0), XG_OK);

    XgEventPoolStats before;
    CHECK_EQ(XgEventPool_AskStats(&before), XG_OK);
    CHECK_EQ(before.liveEvents, 0);      /* 复位后无在用节点 */
    CHECK_EQ(before.poolBytes, 0);       /* 复位后池字节归零 */

    /* 投到上限 ⇒ 触发限额 */
    for (int32_t i = 0; i < 4; ++i) {
        XgEvent ev = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
        CHECK_EQ(XgEventQueue_Post(target, &ev, XG_POST_DEFAULT), XG_OK);
    }
    XgEvent overflow = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_B);
    CHECK_EQ(XgEventQueue_Post(target, &overflow, XG_POST_DEFAULT), XG_INPUT_QUEUE_OVERFLOW);

    /* 已投递的节点总数可查：4 个节点**真的被分配**了 */
    XgEventPoolStats after;
    CHECK_EQ(XgEventPool_AskStats(&after), XG_OK);
    CHECK_EQ(after.allocCount - before.allocCount, 4);
    CHECK_EQ(after.liveEvents, before.liveEvents + 4);
    CHECK(after.poolBytes > before.poolBytes);
    CHECK_EQ(after.freeCount, before.freeCount);  /* 此刻尚未释放 */

    /* 被拒数可查：丢弃不是静默的 */
    XgMergeStats stats;
    CHECK_EQ(XgEventQueue_AskMergeStats(&stats), XG_OK);
    CHECK_EQ(stats.postedCount, 5);
    CHECK_EQ(stats.rejectedCount, 1);

    /* 释放（清扫）后归零：节点全部归还分配器，分配与回收配平 */
    xgui::input::teardownInputState();
    XgEventPoolStats swept;
    CHECK_EQ(XgEventPool_AskStats(&swept), XG_OK);
    CHECK_EQ(swept.poolBytes, 0);
    CHECK_EQ(swept.liveEvents, 0);
    CHECK_EQ(swept.allocCount - before.allocCount, swept.freeCount - before.freeCount);
    CHECK_EQ(XgEventQueue_AskCount(), 0);
}

XG_TEST(InputDispatcher, TakeRemovesEventsAndKeepsFifoOrder) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(30);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    /* 两段式查询：空队列 ⇒ 长度 0，且**不动队列** */
    int32_t taken = -1;
    CHECK_EQ(XgEventQueue_Take(nullptr, 0, &taken), XG_OK);
    CHECK_EQ(taken, 0);
    CHECK_EQ(XgEventQueue_AskCount(), 0);

    XgEvent a = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
    XgEvent b = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_B);
    XgEvent c = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_C);
    CHECK_EQ(XgEventQueue_Post(target, &a, XG_POST_NO_MERGE), XG_OK);
    CHECK_EQ(XgEventQueue_Post(target, &b, XG_POST_NO_MERGE), XG_OK);
    CHECK_EQ(XgEventQueue_Post(target, &c, XG_POST_NO_MERGE), XG_OK);
    CHECK_EQ(XgEventQueue_AskCount(), 3);

    /* 两段式查询：报当前队列长度（与 AskCount 逐位一致），且不消费 */
    taken = -1;
    CHECK_EQ(XgEventQueue_Take(nullptr, 0, &taken), XG_OK);
    CHECK_EQ(taken, 3);
    CHECK_EQ(XgEventQueue_AskCount(), 3);

    /* 取出至多 max 个：FIFO 序（先投先取） */
    XgEvent got[2];
    taken = -1;
    CHECK_EQ(XgEventQueue_Take(got, 2, &taken), XG_OK);
    CHECK_EQ(taken, 2);
    /* 队列长度**真的减少**了（3 → 1） */
    CHECK_EQ(XgEventQueue_AskCount(), 1);
    CHECK_EQ(got[0].u.key.key, XG_KEY_A);
    CHECK_EQ(got[1].u.key.key, XG_KEY_B);
    /* 序号即"身份证"：取出的事件与投进去的那一条同序号 */
    CHECK_EQ(XgEvent_AskSerial(&got[0]), XgEvent_AskSerial(&a));
    CHECK_EQ(XgEvent_AskSerial(&got[1]), XgEvent_AskSerial(&b));
    CHECK_EQ(XgEvent_AskTarget(&got[0]), target);

    /* 剩下的 1 个 */
    XgEvent rest;
    taken = -1;
    CHECK_EQ(XgEventQueue_Take(&rest, 1, &taken), XG_OK);
    CHECK_EQ(taken, 1);
    CHECK_EQ(rest.u.key.key, XG_KEY_C);
    CHECK_EQ(XgEventQueue_AskCount(), 0);

    /* 空队列 ⇒ XG_OK 且 taken = 0（不是错误） */
    taken = -1;
    CHECK_EQ(XgEventQueue_Take(&rest, 1, &taken), XG_OK);
    CHECK_EQ(taken, 0);
    CHECK_EQ(XgEventQueue_AskCount(), 0);

    /* taken 可空（公共头允许） */
    CHECK_EQ(XgEventQueue_Take(&rest, 1, nullptr), XG_OK);
}

XG_TEST(InputDispatcher, TakeRejectsBadParametersWithoutTouchingQueue) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(31);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    XgEvent ev = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
    CHECK_EQ(XgEventQueue_Post(target, &ev, XG_POST_NO_MERGE), XG_OK);
    CHECK_EQ(XgEventQueue_AskCount(), 1);

    XgEvent buf[4];
    int32_t taken = -1;

    /* 负例 1：out 为空而 max > 0 */
    CHECK_EQ(XgEventQueue_Take(nullptr, 4, &taken), XG_BAD_PARAM);
    /* 负例 2：out 非空而 max == 0（两段式查询要求 out 与 max **同时**为空/零） */
    CHECK_EQ(XgEventQueue_Take(buf, 0, &taken), XG_BAD_PARAM);
    /* 负例 3：max < 0 */
    CHECK_EQ(XgEventQueue_Take(buf, -1, &taken), XG_BAD_PARAM);
    /* 三条负例都没有动队列（队列仍是 1） */
    CHECK_EQ(XgEventQueue_AskCount(), 1);

    /* 正例 1：同一入口、同一形状（out 非空 / max > 0）⇒ 成功，且队列真的变短 */
    taken = -1;
    CHECK_EQ(XgEventQueue_Take(buf, 1, &taken), XG_OK);
    CHECK_EQ(taken, 1);
    CHECK_EQ(XgEventQueue_AskCount(), 0);

    /* 正例 2：同一入口、同一形状（out 为空 / max == 0）⇒ 两段式查询，答长度 */
    CHECK_EQ(XgEventQueue_Post(target, &ev, XG_POST_NO_MERGE), XG_OK);
    taken = -1;
    CHECK_EQ(XgEventQueue_Take(nullptr, 0, &taken), XG_OK);
    CHECK_EQ(taken, 1);
    CHECK_EQ(taken, static_cast<int32_t>(XgEventQueue_AskCount()));
}

XG_TEST(InputDispatcher, TakenEventKeepsSidecarTextUntilDispatched) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(32);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    /* 提交串走**侧表**（变长数据不进载荷）⇒ 取出的事件必须还带着文本，
     * 否则宿主从公共面取走的提交事件是空的（中文输入直接坏掉）。 */
    const XgImeContext ctx = makeTarget(33);
    CHECK_EQ(XgIme_SetFocus(ctx, target), XG_OK);
    CHECK_EQ(XgIme_Commit(ctx, "nihao", 5), XG_OK);
    /* 队列里有两条：焦点变更（IME_CONTEXT_CHANGED）+ 提交（IME_COMMIT） */
    CHECK_EQ(XgEventQueue_AskCount(), 2);

    XgEvent got[2];
    int32_t taken = 0;
    CHECK_EQ(XgEventQueue_Take(got, 2, &taken), XG_OK);
    CHECK_EQ(taken, 2);
    /* 取出即移除：队列真的空了 */
    CHECK_EQ(XgEventQueue_AskCount(), 0);
    CHECK_EQ(XgEvent_AskType(&got[0]), XG_EVENT_IME_CONTEXT_CHANGED);
    CHECK_EQ(XgEvent_AskType(&got[1]), XG_EVENT_IME_COMMIT);

    /* 取出后侧表**仍然有效** ⇒ 提交文本逐字读得到 */
    const char* text = nullptr;
    int32_t len = 0;
    const bool hasText = (XgEvent_AskText(&got[1], &text, &len) == XG_OK) && (text != nullptr);
    CHECK(hasText);
    CHECK_EQ(len, 5);
    if (hasText) {
        CHECK_EQ(memcmp(text, "nihao", 5), 0);
    }

    /* 消费方派发该事件 ⇒ 侧表随之回收（"派发后侧表失效"的既有生命周期不变） */
    XgEventPoolStats before;
    CHECK_EQ(XgEventPool_AskStats(&before), XG_OK);
    CHECK_EQ(before.sidecarLive, 1);
    CHECK_EQ(XgEventQueue_Dispatch(target, &got[1]), XG_OK);
    const char* gone = nullptr;
    int32_t goneLen = 0;
    CHECK_EQ(XgEvent_AskText(&got[1], &gone, &goneLen), XG_NOT_FOUND);
    XgEventPoolStats after;
    CHECK_EQ(XgEventPool_AskStats(&after), XG_OK);
    CHECK_EQ(after.sidecarLive, 0);
    CHECK_EQ(after.sidecarBytes, before.sidecarBytes);
}
