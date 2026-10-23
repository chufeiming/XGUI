/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestLoopNest.cpp
 *  模块:   tests（单元测试） / app/loop（事件循环嵌套）
 *  职责:   事件循环可重入的语义：嵌套深度上限、退出作用域、外层退出收敛内层、
 *          共享队列不丢事件
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **白盒测试**：include 了 `App/Internal/AppTypes.h`（层内私有头）⇒ 能经
 *      `XgI_Loop_Post` 往循环里投事件（公共冻结面没有"向循环投递事件"的导出）。
 *
 *      **本文件测的是"裁定出来的语义"**，语义的事实源是 AppTypes.h 盒式头
 *      「事件循环的嵌套契约」：
 *        ① 嵌套深度上限 8 层 ⇒ 超限 `XG_OVERFLOW`（响亮失败，不静默截断）；
 *        ② 退出请求按作用域分层 ⇒ 内层 `Run` 的退出**不波及外层**；
 *        ③ 外层退出会**收敛**内层（内层立即返回，不在外层已死时空转）；
 *        ④ 队列在嵌套层之间**共享** ⇒ 事件**不丢**；每层每轮至多派发一个事件。
 *
 *      **每个用例都配正例**：退出作用域的用例里，"内层退出"与"外层退出"分别
 *      断言 ⇒ 不是"退出了就算过"，而是**退出的影响范围**被钉死。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、app/internal/apptypes、app/loop、
 *          core/status、input/dispatcher、input/event
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（事件循环嵌套语义测试）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "App/Internal/AppTypes.h"

#include "XGUI/App/Loop.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/Event.h"

namespace {

/* ── 探针状态（用例内复位） ─────────────────────────────────────────────── */

int32_t g_handlerCalls = 0;
XgLoop* g_loop = nullptr;

/* 嵌套作用域：内层 Run 的退出请求是否影响了外层。 */
bool g_quitVisibleAfterInnerRun = true;
XgStatus g_nestedRunStatus = XG_OK;
int32_t g_callsBeforeNestedRun = 0;
int32_t g_callsAfterNestedRun = 0;

/* 深度上限探针。 */
bool g_stopRecursion = false;
bool g_overflowSeen = false;
int32_t g_nestDepth = 0;
int32_t g_maxNestDepth = 0;
XgStatus g_deepestStatus = XG_OK;

/* 陈旧位探针。 */
int32_t g_firstNestedDispatched = 0;
int32_t g_secondNestedDispatched = 0;
bool g_nestedDone = false;

void resetProbe(void) {
    g_handlerCalls = 0;
    g_loop = nullptr;
    g_quitVisibleAfterInnerRun = true;
    g_nestedRunStatus = XG_OK;
    g_callsBeforeNestedRun = 0;
    g_callsAfterNestedRun = 0;
    g_stopRecursion = false;
    g_overflowSeen = false;
    g_nestDepth = 0;
    g_maxNestDepth = 0;
    g_deepestStatus = XG_OK;
    g_firstNestedDispatched = 0;
    g_secondNestedDispatched = 0;
    g_nestedDone = false;
}

/// 造一个事件（目标为 L5 处理器登记用的令牌句柄）。
XgEvent makeEvent(XgHandle target) {
    XgEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = XG_EVENT_PROPERTY_CHANGED;
    ev.flags = XG_EVENT_FLAG_SYNTHETIC;
    ev.target = target;
    return ev;
}

/* ── 处理器 ①：内层 Run 退出 ⇒ 外层不受影响 ────────────────────────────── */

/// 外层事件：跑一个**嵌套 Run**，等它退出后检查外层是否被"内层退出"波及。
XgDispatchResult outerHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    g_handlerCalls += 1;
    g_callsBeforeNestedRun = g_handlerCalls;
    g_nestedRunStatus = XgLoop_Run(g_loop);
    g_callsAfterNestedRun = g_handlerCalls;
    /* 内层 Run 已退出（作用域已弹出）⇒ 此时看到的是**外层**作用域的退出状态。 */
    g_quitVisibleAfterInnerRun = XgLoop_QuitRequested(g_loop);
    /* 外层自己退出（最外层作用域 ⇒ 同时置基础作用域 ⇒ 循环结束后仍可查）。 */
    (void)XgLoop_Quit(g_loop);
    return XG_DISPATCH_ACCEPT;
}

/// 内层事件：在**内层作用域**里请求退出。
XgDispatchResult innerHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    g_handlerCalls += 1;
    (void)XgLoop_Quit(g_loop);
    return XG_DISPATCH_ACCEPT;
}

/* ── 处理器 ②：外层退出 ⇒ 内层收敛 ─────────────────────────────────────── */

/// 外层事件：先在外层作用域请求退出，再跑嵌套 Run ⇒ 内层必须**立即**收敛。
XgDispatchResult quitThenNestHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    g_handlerCalls += 1;
    (void)XgLoop_Quit(g_loop);
    g_callsBeforeNestedRun = g_handlerCalls;
    g_nestedRunStatus = XgLoop_Run(g_loop);
    g_callsAfterNestedRun = g_handlerCalls;
    return XG_DISPATCH_ACCEPT;
}

/* ── 处理器 ③：递归嵌套（测深度上限） ─────────────────────────────────── */

XgDispatchResult deepNestHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    g_handlerCalls += 1;
    g_nestDepth += 1;
    if (g_nestDepth > g_maxNestDepth) {
        g_maxNestDepth = g_nestDepth;
    }
    if (!g_stopRecursion) {
        XgLoopResult result = XG_LOOP_IDLE;
        const XgStatus st = XgLoop_ProcessOnce(g_loop, 0, &result);
        if (st != XG_OK) {
            g_overflowSeen = true;
            g_deepestStatus = st;
            g_stopRecursion = true;
        }
    }
    g_nestDepth -= 1;
    return XG_DISPATCH_ACCEPT;
}

/* ── 处理器 ④：嵌套派发不丢事件 ───────────────────────────────────────── */

/// 第一个事件：在回调里再跑一次 `ProcessOnce`（嵌套层取走第二个事件）。
///
/// ⚠ **只嵌套一次**（`g_nestedDone` 闸门）：否则每个回调都会再嵌一层 ⇒ 递归
///   直到队列空 ⇒ "嵌套层取走几个"就不可测了（本用例要观察的是"嵌套层取走
///   **一个**、外层继续取剩下的"这个分配关系）。
XgDispatchResult nestDispatchHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    g_handlerCalls += 1;
    if (!g_nestedDone) {
        g_nestedDone = true;
        XgLoopResult nested = XG_LOOP_IDLE;
        (void)XgLoop_ProcessOnce(g_loop, 0, &nested);
    }
    return XG_DISPATCH_ACCEPT;
}

/* ── 处理器 ⑤：陈旧位污染 ─────────────────────────────────────────────── */

/// 外层事件：连跑两个嵌套 Run ⇒ 第二个必须仍能正常派发。
XgDispatchResult doubleNestHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    g_handlerCalls += 1;
    /* 嵌套 Run #1：它会派发"内层退出"事件 ⇒ 该 Run 被退出请求收敛。 */
    g_nestedRunStatus = XgLoop_Run(g_loop);
    const int32_t afterFirst = g_handlerCalls;
    /* 嵌套 Run #2：上一次的退出请求**不得**残留成"陈旧位"卡住它。 */
    g_callsBeforeNestedRun = g_handlerCalls;
    g_nestedRunStatus = XgLoop_Run(g_loop);
    g_callsAfterNestedRun = g_handlerCalls;
    g_secondNestedDispatched = g_callsAfterNestedRun - g_callsBeforeNestedRun;
    g_firstNestedDispatched = afterFirst - 1;
    (void)XgLoop_Quit(g_loop);
    return XG_DISPATCH_ACCEPT;
}

/// 内层事件：在内层作用域请求退出（结束当前的内层 Run）。
XgDispatchResult innerQuitHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    g_handlerCalls += 1;
    (void)XgLoop_Quit(g_loop);
    return XG_DISPATCH_ACCEPT;
}

}  // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、退出作用域：内层退出不影响外层
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(AppLoopNest, InnerRunQuitDoesNotStopOuterRun) {
    resetProbe();
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    g_loop = loop;
    const XgHandle outerTarget = XgHandle_Make(21u, 1u, 0u);
    const XgHandle innerTarget = XgHandle_Make(22u, 1u, 0u);
    CHECK_EQ(XgEventQueue_RegisterHandler(outerTarget, outerHandler, nullptr), XG_OK);
    CHECK_EQ(XgEventQueue_RegisterHandler(innerTarget, innerHandler, nullptr), XG_OK);

    XgEvent evOuter = makeEvent(outerTarget);
    XgEvent evInner = makeEvent(innerTarget);
    CHECK_EQ(XgI_Loop_Post(loop, &evOuter), XG_OK);
    CHECK_EQ(XgI_Loop_Post(loop, &evInner), XG_OK);

    CHECK_EQ(XgLoop_Run(loop), XG_OK);
    /* 两个事件都被派发了（外层 + 内层各一个）。 */
    CHECK_EQ(g_handlerCalls, 2);
    /* 内层 Run 正常返回（是被退出请求收敛的，不是超时、不是错误）。 */
    CHECK_EQ(g_nestedRunStatus, XG_OK);
    /* 内层 Run 期间派发了 1 个事件（内层事件）。 */
    CHECK_EQ(g_callsAfterNestedRun - g_callsBeforeNestedRun, 1);
    /* 核心断言：内层 Run 的退出请求**没有**波及外层作用域。 */
    CHECK(!g_quitVisibleAfterInnerRun);
    /* 外层自己退出了 ⇒ 退出请求在最外层作用域 ⇒ 循环结束后仍可查。 */
    CHECK(XgLoop_QuitRequested(loop));

    XgEventQueue_UnregisterHandler(outerTarget);
    XgEventQueue_UnregisterHandler(innerTarget);
    XgLoop_Destroy(loop);
}

XG_TEST(AppLoopNest, OuterQuitConvergesTheNestedRun) {
    resetProbe();
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    g_loop = loop;
    const XgHandle target = XgHandle_Make(23u, 1u, 0u);
    CHECK_EQ(XgEventQueue_RegisterHandler(target, quitThenNestHandler, nullptr), XG_OK);

    XgEvent ev = makeEvent(target);
    CHECK_EQ(XgI_Loop_Post(loop, &ev), XG_OK);

    CHECK_EQ(XgLoop_Run(loop), XG_OK);
    /* 核心断言：外层退出后，内层 Run **立即**收敛（没有再派发事件、没有等满
     * 看门狗 30 s）⇒ 内层返回 XG_OK 而不是 XG_TIMEOUT。 */
    CHECK_EQ(g_nestedRunStatus, XG_OK);
    CHECK_EQ(g_callsAfterNestedRun - g_callsBeforeNestedRun, 0);
    CHECK_EQ(g_handlerCalls, 1);
    CHECK(XgLoop_QuitRequested(loop));

    XgEventQueue_UnregisterHandler(target);
    XgLoop_Destroy(loop);
}

XG_TEST(AppLoopNest, QuitOutsideAnyRunIsGlobalAndPersistent) {
    resetProbe();
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    g_loop = loop;

    /* 手工驱动（无 Run）时的退出请求落在基础作用域 ⇒ 全局 ⇒ 不会被吞。 */
    CHECK(!XgLoop_QuitRequested(loop));
    CHECK_EQ(XgLoop_Quit(loop), XG_OK);
    CHECK(XgLoop_QuitRequested(loop));

    XgLoopResult result = XG_LOOP_IDLE;
    CHECK_EQ(XgLoop_ProcessOnce(loop, 0, &result), XG_OK);
    CHECK_EQ(result, XG_LOOP_QUIT);
    /* 基础作用域的退出请求**持久**（与旧的单一全局标志同口径）。 */
    CHECK(XgLoop_QuitRequested(loop));

    XgLoop_Destroy(loop);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、嵌套深度上限
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(AppLoopNest, NestingDeeperThanEightLevelsIsRejected) {
    resetProbe();
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    g_loop = loop;
    const XgHandle target = XgHandle_Make(24u, 1u, 0u);
    CHECK_EQ(XgEventQueue_RegisterHandler(target, deepNestHandler, nullptr), XG_OK);

    /* 投 12 个事件：链式递归每层吃掉一个 ⇒ 必然撞上深度上限。 */
    for (int32_t i = 0; i < 12; ++i) {
        XgEvent ev = makeEvent(target);
        CHECK_EQ(XgI_Loop_Post(loop, &ev), XG_OK);
    }

    XgLoopResult result = XG_LOOP_IDLE;
    CHECK_EQ(XgLoop_ProcessOnce(loop, 0, &result), XG_OK);
    /* 深度上限被触发 ⇒ 响亮失败（XG_OVERFLOW），不是静默截断。 */
    CHECK(g_overflowSeen);
    CHECK_EQ(g_deepestStatus, XG_OVERFLOW);
    /* 恰好能进 8 层（第 9 层被拒）。 */
    CHECK_EQ(g_maxNestDepth, 8);

    XgEventQueue_UnregisterHandler(target);
    XgLoop_Destroy(loop);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 四、陈旧位：内层退出请求不得污染后来的嵌套层
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(AppLoopNest, StaleInnerQuitDoesNotPoisonLaterNestedRuns) {
    resetProbe();
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    g_loop = loop;
    const XgHandle outerTarget = XgHandle_Make(26u, 1u, 0u);
    const XgHandle innerTarget = XgHandle_Make(27u, 1u, 0u);
    CHECK_EQ(XgEventQueue_RegisterHandler(outerTarget, doubleNestHandler, nullptr), XG_OK);
    CHECK_EQ(XgEventQueue_RegisterHandler(innerTarget, innerQuitHandler, nullptr), XG_OK);

    XgEvent evOuter = makeEvent(outerTarget);
    XgEvent evInner = makeEvent(innerTarget);
    XgEvent evInner2 = makeEvent(innerTarget);
    CHECK_EQ(XgI_Loop_Post(loop, &evOuter), XG_OK);
    CHECK_EQ(XgI_Loop_Post(loop, &evInner), XG_OK);
    CHECK_EQ(XgI_Loop_Post(loop, &evInner2), XG_OK);

    CHECK_EQ(XgLoop_Run(loop), XG_OK);
    /* 嵌套 Run #1：派发了"内层退出"事件 ⇒ 被退出请求收敛。 */
    CHECK_EQ(g_firstNestedDispatched, 1);
    /* 嵌套 Run #2：上一次的退出请求**没有**残留 ⇒ 它照常派发了下一个事件。
     * （若作用域退出时不清位，这里会是 0 —— 陈旧位污染。） */
    CHECK_EQ(g_secondNestedDispatched, 1);
    CHECK_EQ(g_handlerCalls, 3);

    XgEventQueue_UnregisterHandler(outerTarget);
    XgEventQueue_UnregisterHandler(innerTarget);
    XgLoop_Destroy(loop);
}
XG_TEST(AppLoopNest, NestedDispatchDoesNotLoseEvents) {
    resetProbe();
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    g_loop = loop;
    const XgHandle target = XgHandle_Make(25u, 1u, 0u);
    CHECK_EQ(XgEventQueue_RegisterHandler(target, nestDispatchHandler, nullptr), XG_OK);

    for (int32_t i = 0; i < 3; ++i) {
        XgEvent ev = makeEvent(target);
        CHECK_EQ(XgI_Loop_Post(loop, &ev), XG_OK);
    }

    /* 外层一轮：派发第 1 个事件 ⇒ 其回调里嵌套跑一次 ProcessOnce ⇒ 取走第 2 个。
     * 队列在嵌套层之间共享 ⇒ 事件只是"换了派发层"，**没有丢**。 */
    XgLoopResult result = XG_LOOP_IDLE;
    CHECK_EQ(XgLoop_ProcessOnce(loop, 0, &result), XG_OK);
    CHECK_EQ(result, XG_LOOP_EVENT);
    CHECK_EQ(g_handlerCalls, 2);          /* 嵌套层吃掉了第 2 个 */
    CHECK_EQ(XgI_Loop_AskPending(loop), 1u);  /* 第 3 个还在队列里 */

    /* 外层继续取走剩下的 ⇒ 三个事件**全部**被派发过（一个都没丢）。 */
    CHECK_EQ(XgLoop_ProcessOnce(loop, 0, &result), XG_OK);
    CHECK_EQ(result, XG_LOOP_EVENT);
    CHECK_EQ(g_handlerCalls, 3);
    CHECK_EQ(XgI_Loop_AskPending(loop), 0u);

    XgEventQueue_UnregisterHandler(target);
    XgLoop_Destroy(loop);
}
