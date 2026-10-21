/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestLoop.cpp
 *  模块:   tests（单元测试） / app/loop（事件循环）
 *  职责:   App/Loop.h 7 个导出的正常/错误/跨线程路径与"一次只派发一个"断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：include 了 `App/Internal/AppTypes.h`（层内私有头），
 *      因而能经 `XgI_Loop_Post` 往循环里投事件（公共冻结面没有"向循环投递事件"
 *      的导出，见交付报告的依赖缺口清单）。
 *
 *      **派发是真的**：事件经 L5 的公共三阶段派发（`XgEventQueue_Dispatch`）送到
 *      注册的处理器 ⇒ 用例断言"处理器真的被调用过"，而不是只断言返回值。
 *
 *      **负例为何非空转**：每个负例都配同入口同形状的正例，并断言
 *      ① 正例确实派发了事件（处理器计数增加），② 负例**没有**派发（计数不变）。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、app/loop、app/internal/apptypes、
 *          input/dispatcher、input/event
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   主线程 + 一条刻意在异线程访问的用例（验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：事件循环测试）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include <thread>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "App/Internal/AppTypes.h"

#include "XGUI/App/Loop.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/Event.h"

namespace {

/// 处理器统计（用例内复位）。
int32_t gHandlerCalls = 0;
int32_t gUserCounter = 0;
XgEventType gLastType = XG_EVENT_NONE;

/// 事件处理器：记录调用次数与事件类型。
XgDispatchResult countHandler(XgEvent* ev, void* user) {
    gHandlerCalls += 1;
    gLastType = ev->type;
    if (user != nullptr) {
        *static_cast<int32_t*>(user) += 1;
    }
    return XG_DISPATCH_ACCEPT;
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

}  // namespace

XG_TEST(AppLoop, CreateAndDestroy) {
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    CHECK(loop != nullptr);  /* 正例：循环被真正创建 */
    CHECK(!XgLoop_QuitRequested(loop));
    XgLoop_Destroy(loop);
    XgLoop_Destroy(nullptr);  /* NULL 安全：无操作 */
}

XG_TEST(AppLoop, CreateNullOut) {
    CHECK_EQ(XgLoop_Create(nullptr), XG_BAD_PARAM);
    /* 同入口同形状的正例：合法出参 ⇒ 成功 */
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    CHECK(loop != nullptr);
    XgLoop_Destroy(loop);
}

XG_TEST(AppLoop, QuitIsIdempotent) {
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    CHECK(!XgLoop_QuitRequested(loop));  /* 正例：初始未请求退出 */
    CHECK_EQ(XgLoop_Quit(loop), XG_OK);
    CHECK(XgLoop_QuitRequested(loop));  /* 状态真的变了 */
    CHECK_EQ(XgLoop_Quit(loop), XG_OK);  /* 幂等 */
    CHECK(XgLoop_QuitRequested(loop));
    XgLoop_Destroy(loop);
}

XG_TEST(AppLoop, ProcessOnceIdle) {
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    XgLoopResult result = XG_LOOP_ERROR;
    CHECK_EQ(XgLoop_ProcessOnce(loop, 0, &result), XG_OK);
    CHECK_EQ(result, XG_LOOP_IDLE);  /* 队列空 ⇒ 空闲 */
    CHECK_EQ(XgI_Loop_AskPending(loop), 0u);
    XgLoop_Destroy(loop);
}

XG_TEST(AppLoop, ProcessOnceQuit) {
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    XgLoopResult result = XG_LOOP_ERROR;
    CHECK_EQ(XgLoop_ProcessOnce(loop, 0, &result), XG_OK);
    CHECK_EQ(result, XG_LOOP_IDLE);  /* 正例：先空闲 */
    CHECK_EQ(XgLoop_Quit(loop), XG_OK);
    CHECK_EQ(XgLoop_ProcessOnce(loop, 0, &result), XG_OK);
    CHECK_EQ(result, XG_LOOP_QUIT);  /* 退出请求被检出 */
    XgLoop_Destroy(loop);
}

XG_TEST(AppLoop, ProcessOnceDispatchesOne) {
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    const XgHandle target = XgHandle_Make(7u, 1u, 0u);
    gHandlerCalls = 0;
    gUserCounter = 0;
    gLastType = XG_EVENT_NONE;
    CHECK_EQ(XgEventQueue_RegisterHandler(target, countHandler, &gUserCounter), XG_OK);
    XgEvent ev = makeEvent(target);
    CHECK_EQ(XgI_Loop_Post(loop, &ev), XG_OK);
    CHECK_EQ(XgI_Loop_AskPending(loop), 1u);

    XgLoopResult result = XG_LOOP_IDLE;
    CHECK_EQ(XgLoop_ProcessOnce(loop, 0, &result), XG_OK);
    CHECK_EQ(result, XG_LOOP_EVENT);
    /* 正例：事件真的被派发到处理器（不是只改了返回值） */
    CHECK_EQ(gHandlerCalls, 1);
    CHECK_EQ(gUserCounter, 1);
    CHECK_EQ(gLastType, XG_EVENT_PROPERTY_CHANGED);
    CHECK_EQ(XgI_Loop_AskPending(loop), 0u);

    /* 负例：再跑一轮 ⇒ 无事件可派发（处理器计数不变） */
    CHECK_EQ(XgLoop_ProcessOnce(loop, 0, &result), XG_OK);
    CHECK_EQ(result, XG_LOOP_IDLE);
    CHECK_EQ(gHandlerCalls, 1);
    XgEventQueue_UnregisterHandler(target);
    XgLoop_Destroy(loop);
}

XG_TEST(AppLoop, ProcessEventsDrains) {
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    const XgHandle target = XgHandle_Make(8u, 1u, 0u);
    gHandlerCalls = 0;
    gUserCounter = 0;
    CHECK_EQ(XgEventQueue_RegisterHandler(target, countHandler, &gUserCounter), XG_OK);
    for (int32_t i = 0; i < 3; ++i) {
        XgEvent ev = makeEvent(target);
        CHECK_EQ(XgI_Loop_Post(loop, &ev), XG_OK);
    }
    int32_t processed = 0;
    CHECK_EQ(XgLoop_ProcessEvents(loop, 2, &processed), XG_OK);
    CHECK_EQ(processed, 2);   /* 上限生效 */
    CHECK_EQ(gHandlerCalls, 2);
    CHECK_EQ(XgLoop_ProcessEvents(loop, 0, &processed), XG_OK);
    CHECK_EQ(processed, 1);   /* 不限 ⇒ 把剩下的排空 */
    CHECK_EQ(gHandlerCalls, 3);
    XgEventQueue_UnregisterHandler(target);
    XgLoop_Destroy(loop);
}

XG_TEST(AppLoop, UndeliverableEventIsKept) {
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    /* 目标没有登记处理器 ⇒ 事件保留在队列里（不丢） */
    const XgHandle orphan = XgHandle_Make(9u, 1u, 0u);
    XgEvent ev = makeEvent(orphan);
    CHECK_EQ(XgI_Loop_Post(loop, &ev), XG_OK);
    XgLoopResult result = XG_LOOP_EVENT;
    CHECK_EQ(XgLoop_ProcessOnce(loop, 0, &result), XG_OK);
    CHECK_EQ(result, XG_LOOP_IDLE);       /* 负例：没有派发出去 */
    CHECK_EQ(XgI_Loop_AskPending(loop), 1u);  /* 但事件没丢 */
    XgLoop_Destroy(loop);
}

XG_TEST(AppLoop, PostRejectsNullTarget) {
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    XgEvent ev = makeEvent(XG_HANDLE_NULL);
    CHECK_EQ(XgI_Loop_Post(loop, &ev), XG_BAD_PARAM);  /* 负例：非法目标 */
    /* 同入口同形状的正例：合法目标可投递 */
    XgEvent good = makeEvent(XgHandle_Make(10u, 1u, 0u));
    CHECK_EQ(XgI_Loop_Post(loop, &good), XG_OK);
    CHECK_EQ(XgI_Loop_AskPending(loop), 1u);
    XgLoop_Destroy(loop);
}

XG_TEST(AppLoop, WrongThreadRejected) {
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    XgStatus remote = XG_OK;
    XgStatus remoteQuit = XG_OK;
    std::thread worker([&]() {
        XgLoopResult result = XG_LOOP_ERROR;
        remote = XgLoop_ProcessOnce(loop, 0, &result);
        remoteQuit = XgLoop_Quit(loop);
    });
    worker.join();
    /* 负例：异线程访问 ⇒ XG_WRONG_THREAD */
    CHECK_EQ(remote, XG_WRONG_THREAD);
    CHECK_EQ(remoteQuit, XG_WRONG_THREAD);
    CHECK(!XgLoop_QuitRequested(loop));  /* 负例：状态没被改 */
    /* 正例：归属线程访问正常 */
    XgLoopResult result = XG_LOOP_ERROR;
    CHECK_EQ(XgLoop_ProcessOnce(loop, 0, &result), XG_OK);
    CHECK_EQ(result, XG_LOOP_IDLE);
    CHECK_EQ(XgLoop_Quit(loop), XG_OK);
    CHECK(XgLoop_QuitRequested(loop));
    XgLoop_Destroy(loop);
}

XG_TEST(AppLoop, RunExitsOnQuit) {
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    const XgHandle target = XgHandle_Make(11u, 1u, 0u);
    gHandlerCalls = 0;
    gUserCounter = 0;
    CHECK_EQ(XgEventQueue_RegisterHandler(target, countHandler, &gUserCounter), XG_OK);
    XgEvent ev = makeEvent(target);
    CHECK_EQ(XgI_Loop_Post(loop, &ev), XG_OK);
    /* 先请求退出 ⇒ Run 立即返回（退出是"请求"，不是强杀） */
    CHECK_EQ(XgLoop_Quit(loop), XG_OK);
    CHECK_EQ(XgLoop_Run(loop), XG_OK);
    CHECK(XgLoop_QuitRequested(loop));
    XgEventQueue_UnregisterHandler(target);
    XgLoop_Destroy(loop);
}
