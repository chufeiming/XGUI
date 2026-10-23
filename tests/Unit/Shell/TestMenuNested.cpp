/*==============================================================================
 * XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestMenuNested.cpp
 *  模块:   tests（单元测试） / shell/menu（上下文菜单的嵌套事件循环）
 *  职责:   弹出进入嵌套事件循环、外层不被退出、深度上限、临时对象失效与重新校验、
 *          驱动者注册表的复位、托盘图标的弹出失效
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **白盒测试**：include 了 `Shell/Internal/ShellBackend.h` 与
 *      `Shell/Internal/ShellMenuModel.h`（层内私有头）⇒ 能注册**嵌套事件循环
 *      驱动者**（层内注入面）、注册假托盘后端并复核句柄有效性。
 *
 *      **用的是真的 L9 事件循环**：驱动者内部调用公开的 `XgLoop_Run`
 *      （实现落在 `src/App/Loop.cpp`）⇒ "内层 Run 自带退出作用域 ⇒ 关闭菜单
 *      不波及外层"这条语义由**真实的循环**验证，而不是由假循环模拟。
 *
 *      **每个负例都配正例**：临时对象失效的用例同时断言"弹出前创建的对象仍然
 *      有效"；深度上限的用例同时断言"第 8 层仍然成功"⇒ 判据能判红，也不会把
 *      "全部失效"这种过度实现当成通过。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、shell/internal/shellmenumodel、
 *          shell/internal/shellbackend、shell/internal/shellstore、shell/menu、
 *          shell/tray、app/loop、app/internal/apptypes、core/status、
 *          input/dispatcher、input/event
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（上下文菜单的嵌套事件循环测试）
 *      2026-10-24  rev2  驱动者注册表迁往后端注册表（`XgI_Shell_Set*` 一族）
 *                      ＋ 补"复位后注册表为空"与"托盘图标弹出失效"用例
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "App/Internal/AppTypes.h"

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellMenuModel.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/App/Loop.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/Event.h"
#include "XGUI/Shell/Menu.h"
#include "XGUI/Shell/Tray.h"

namespace {

/* ── 探针状态（用例内复位） ─────────────────────────────────────────────── */

XgLoop* g_loop = nullptr;
XgMenu  g_menu = XG_HANDLE_NULL;
XgWindow g_parent = XG_HANDLE_NULL;
XgHandle g_afterTarget = XG_HANDLE_NULL;

int32_t g_presenterCalls = 0;
int32_t g_driverCalls = 0;
uint32_t g_driverDepth = 0u;
uint32_t g_maxDriverDepth = 0u;

int32_t g_popupCalls = 0;
XgStatus g_popupStatus = XG_OK;
bool g_outerAliveAfterPopup = false;
int32_t g_closeCalls = 0;
int32_t g_afterCalls = 0;

bool g_stopRecursion = false;
XgStatus g_overflowStatus = XG_OK;
uint32_t g_overflowAtDepth = 0u;

XgStatus g_tempMenuStatus = XG_OK;
XgStatus g_tempItemStatus = XG_OK;
XgMenu g_tempMenu = XG_HANDLE_NULL;
XgMenuItem g_tempItem = XG_HANDLE_NULL;

XgMenu g_victimMenu = XG_HANDLE_NULL;
XgMenuItem g_victimItem = XG_HANDLE_NULL;
XgMenuItem g_survivorItem = XG_HANDLE_NULL;

/* 托盘相关探针 */
XgStatus  g_trayCreateStatus = XG_OK;
XgTrayIcon g_popupTray = XG_HANDLE_NULL;
int32_t   g_trayCreateCount = 0;
int32_t   g_trayDestroyCount = 0;

/// 假后端图标令牌（后端私有的"图标句柄"占位）。
int g_fakeTrayToken = 0;

void resetProbe(void) {
    g_loop = nullptr;
    g_menu = XG_HANDLE_NULL;
    g_parent = XG_HANDLE_NULL;
    g_afterTarget = XG_HANDLE_NULL;

    g_presenterCalls = 0;
    g_driverCalls = 0;
    g_driverDepth = 0u;
    g_maxDriverDepth = 0u;

    g_popupCalls = 0;
    g_popupStatus = XG_OK;
    g_outerAliveAfterPopup = false;
    g_closeCalls = 0;
    g_afterCalls = 0;

    g_stopRecursion = false;
    g_overflowStatus = XG_OK;
    g_overflowAtDepth = 0u;

    g_tempMenuStatus = XG_OK;
    g_tempItemStatus = XG_OK;
    g_tempMenu = XG_HANDLE_NULL;
    g_tempItem = XG_HANDLE_NULL;

    g_victimMenu = XG_HANDLE_NULL;
    g_victimItem = XG_HANDLE_NULL;
    g_survivorItem = XG_HANDLE_NULL;

    g_trayCreateStatus = XG_OK;
    g_popupTray = XG_HANDLE_NULL;
    g_trayCreateCount = 0;
    g_trayDestroyCount = 0;
}

/// 复位 L8 进程级状态。
///
/// @note **驱动者注册表已纳入 `XgI_Shell_ResetAll()` 的复位范围**（后端注册表
///       一族）⇒ 这里**不再**需要显式注销驱动者（那正是本次迁移闭掉的缺口）。
void resetAll(void) {
    XgI_Shell_ResetAll();
    resetProbe();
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

/* ── 呈现者 ─────────────────────────────────────────────────────────────── */

/// 假呈现者：只记录内核交付过来的弹出请求（不驱动任何循环）。
XgStatus fakePresenter(void* user, XgMenu menu, XgWindow parent, int32_t x, int32_t y) {
    (void)user;
    (void)menu;
    (void)parent;
    (void)x;
    (void)y;
    g_presenterCalls += 1;
    return XG_OK;
}

/// 呈现者：在弹出期间创建临时对象（"弹出期间创建的临时对象"的正例来源）。
XgStatus creatingPresenter(void* user, XgMenu menu, XgWindow parent, int32_t x, int32_t y) {
    (void)user;
    (void)menu;
    (void)parent;
    (void)x;
    (void)y;
    g_presenterCalls += 1;
    g_tempMenuStatus = XgMenu_Create(&g_tempMenu);
    g_tempItemStatus = XgMenu_AddItem(g_tempMenu, XG_HANDLE_NULL, 77u, "临时项", &g_tempItem);
    return XG_OK;
}

/* ── 嵌套事件循环驱动者 ─────────────────────────────────────────────────── */

/// 驱动者：**真的**进入一层嵌套事件循环（L9 的 `XgLoop_Run`）。
XgStatus nestedDriver(void* user, XgShellPopupRequest* request) {
    (void)user;
    g_driverCalls += 1;
    g_driverDepth = request->depth;
    if (request->depth > g_maxDriverDepth) {
        g_maxDriverDepth = request->depth;
    }
    return XgLoop_Run(g_loop);
}

/// 驱动者：递归地再弹一层（测弹出嵌套深度上限）。
XgStatus recursiveDriver(void* user, XgShellPopupRequest* request) {
    (void)user;
    g_driverCalls += 1;
    if (request->depth > g_maxDriverDepth) {
        g_maxDriverDepth = request->depth;
    }
    /* 保险丝：**只**在深度上限失效时才会走到这里（否则会无限递归）。
     * 它的作用是"判据被破坏 ⇒ 用例判红"而不是"判据被破坏 ⇒ 进程爆栈"。 */
    if (g_stopRecursion || request->depth > 12u) {
        return XG_OK;
    }
    const XgStatus st = XgMenu_ShowContext(request->menu, request->parent, 0, 0);
    if (st != XG_OK) {
        g_overflowStatus = st;
        g_overflowAtDepth = request->depth;
        g_stopRecursion = true;
    }
    return XG_OK;
}

/// 驱动者：在弹出期间创建临时对象（"弹出期间创建的临时对象"的正例来源）。
XgStatus creatingDriver(void* user, XgShellPopupRequest* request) {
    (void)user;
    (void)request;
    g_driverCalls += 1;
    g_tempMenuStatus = XgMenu_Create(&g_tempMenu);
    g_tempItemStatus = XgMenu_AddItem(g_tempMenu, XG_HANDLE_NULL, 77u, "临时项", &g_tempItem);
    return XG_OK;
}

/// 驱动者：在弹出期间销毁宿主原有的对象（F-17 的"嵌套期状态可能失效"）。
XgStatus destroyingDriver(void* user, XgShellPopupRequest* request) {
    (void)user;
    (void)request;
    g_driverCalls += 1;
    (void)XgMenu_Destroy(g_victimMenu);
    return XG_OK;
}

/* ── 假托盘后端（记录内核转发过来的调用） ─────────────────────────────── */

XgStatus fakeTrayCreate(void* user, XgHandle icon, void** backendIcon) {
    (void)user;
    g_trayCreateCount += 1;
    *backendIcon = &g_fakeTrayToken;
    (void)icon;
    return XG_OK;
}

void fakeTrayDestroy(void* user, void* backendIcon) {
    (void)user;
    (void)backendIcon;
    g_trayDestroyCount += 1;
}

const XgShellTrayBackend kFakeTrayBackend = {
    fakeTrayCreate, fakeTrayDestroy, nullptr, nullptr, nullptr
};

/// 呈现者：在弹出期间创建一个托盘图标（"弹出期间创建的临时对象"的新成员）。
XgStatus trayCreatingPresenter(void* user, XgMenu menu, XgWindow parent, int32_t x, int32_t y) {
    (void)user;
    (void)menu;
    (void)parent;
    (void)x;
    (void)y;
    g_presenterCalls += 1;
    g_trayCreateStatus = XgTray_Create(&g_popupTray);
    return XG_OK;
}

/* ── 事件处理器 ─────────────────────────────────────────────────────────── */

/// 外层事件：弹出上下文菜单（⇒ 内层进入一层嵌套循环）。
XgDispatchResult popupHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    g_popupCalls += 1;
    g_popupStatus = XgMenu_ShowContext(g_menu, g_parent, 12, 34);
    /* 弹出返回后：外层作用域**不得**被"关闭菜单"波及。 */
    g_outerAliveAfterPopup = !XgLoop_QuitRequested(g_loop);
    /* 投一条"弹出之后"的事件：外层循环若还活着，就会继续派发它。 */
    XgEvent evAfter = makeEvent(g_afterTarget);
    (void)XgI_Loop_Post(g_loop, &evAfter);
    return XG_DISPATCH_ACCEPT;
}

/// 内层事件：在**内层作用域**里请求退出（= 用户关闭了菜单）。
XgDispatchResult closeHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    g_closeCalls += 1;
    (void)XgLoop_Quit(g_loop);
    return XG_DISPATCH_ACCEPT;
}

/// 外层事件：外层自己退出（证明外层循环在弹出之后仍然活着）。
XgDispatchResult afterHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    g_afterCalls += 1;
    (void)XgLoop_Quit(g_loop);
    return XG_DISPATCH_ACCEPT;
}

}  // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、弹出真的进入嵌套事件循环，且关闭菜单不波及外层
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuNested, PopupRunsInANestedLoopAndTheOuterLoopSurvives) {
    resetAll();
    XgLoop* loop = nullptr;
    CHECK_EQ(XgLoop_Create(&loop), XG_OK);
    g_loop = loop;

    CHECK_EQ(XgMenu_Create(&g_menu), XG_OK);
    XgMenuItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(g_menu, XG_HANDLE_NULL, 1u, "粘贴", &item), XG_OK);
    g_parent = XgHandle_Make(41u, 1u, 2u);

    XgI_Shell_SetMenuPresenter(fakePresenter, nullptr);
    XgI_Shell_SetNestedLoopProvider(nestedDriver, nullptr);

    const XgHandle popupTarget = XgHandle_Make(42u, 1u, 0u);
    const XgHandle closeTarget = XgHandle_Make(43u, 1u, 0u);
    g_afterTarget = XgHandle_Make(44u, 1u, 0u);
    CHECK_EQ(XgEventQueue_RegisterHandler(popupTarget, popupHandler, nullptr), XG_OK);
    CHECK_EQ(XgEventQueue_RegisterHandler(closeTarget, closeHandler, nullptr), XG_OK);
    CHECK_EQ(XgEventQueue_RegisterHandler(g_afterTarget, afterHandler, nullptr), XG_OK);

    XgEvent evPopup = makeEvent(popupTarget);
    XgEvent evClose = makeEvent(closeTarget);
    CHECK_EQ(XgI_Loop_Post(loop, &evPopup), XG_OK);
    CHECK_EQ(XgI_Loop_Post(loop, &evClose), XG_OK);

    CHECK_EQ(XgLoop_Run(loop), XG_OK);

    /* 弹出确实发生了，且呈现者与嵌套循环驱动者都被调用过。 */
    CHECK_EQ(g_popupCalls, 1);
    CHECK_EQ(g_popupStatus, XG_OK);
    CHECK_EQ(g_presenterCalls, 1);
    CHECK_EQ(g_driverCalls, 1);
    CHECK_EQ(g_driverDepth, 1u);

    /* 内层作用域里请求的退出**只**退出内层（用户关闭了菜单）。 */
    CHECK_EQ(g_closeCalls, 1);
    CHECK(g_outerAliveAfterPopup);
    /* 外层循环继续派发 ⇒ 弹出没有把外层循环带走。 */
    CHECK_EQ(g_afterCalls, 1);

    XgEventQueue_UnregisterHandler(popupTarget);
    XgEventQueue_UnregisterHandler(closeTarget);
    XgEventQueue_UnregisterHandler(g_afterTarget);
    XgLoop_Destroy(loop);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、弹出嵌套深度上限：第 9 层响亮失败（XG_OVERFLOW）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuNested, NinthNestedPopupFailsLoudlyWithOverflow) {
    resetAll();
    CHECK_EQ(XgMenu_Create(&g_menu), XG_OK);
    g_parent = XgHandle_Make(45u, 1u, 2u);

    XgI_Shell_SetMenuPresenter(fakePresenter, nullptr);
    XgI_Shell_SetNestedLoopProvider(recursiveDriver, nullptr);

    const XgStatus st = XgMenu_ShowContext(g_menu, g_parent, 0, 0);

    /* 最外层弹出本身成功（失败被**内层**吞在作用域里，不外溢）。 */
    CHECK_EQ(st, XG_OK);
    /* 第 8 层仍然进得去（深度上限 8）。 */
    CHECK_EQ(g_maxDriverDepth, 8u);
    CHECK_EQ(g_driverCalls, 8);
    /* 第 9 层**响亮失败**：XG_OVERFLOW（不是栈溢出、不是静默成功）。 */
    CHECK_EQ(g_overflowStatus, XG_OVERFLOW);
    CHECK_EQ(g_overflowAtDepth, 8u);
    /* 被拒的那一层**没有**呈现（没有假装弹出）。 */
    CHECK_EQ(g_presenterCalls, 8);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、弹出期间创建的临时对象：菜单关闭后全部失效
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuNested, ObjectsCreatedDuringThePopupAreInvalidAfterwards) {
    resetAll();
    CHECK_EQ(XgMenu_Create(&g_menu), XG_OK);
    XgMenuItem survivor = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(g_menu, XG_HANDLE_NULL, 1u, "弹出前建的项", &survivor), XG_OK);
    g_parent = XgHandle_Make(46u, 1u, 2u);

    XgI_Shell_SetMenuPresenter(fakePresenter, nullptr);
    XgI_Shell_SetNestedLoopProvider(creatingDriver, nullptr);

    CHECK_EQ(XgMenu_ShowContext(g_menu, g_parent, 0, 0), XG_OK);

    /* 正例：临时对象在弹出期间**确实被创建成功**了。 */
    CHECK_EQ(g_tempMenuStatus, XG_OK);
    CHECK_EQ(g_tempItemStatus, XG_OK);
    CHECK(g_tempMenu != XG_HANDLE_NULL);
    CHECK(g_tempItem != XG_HANDLE_NULL);

    /* 弹出结束后：世代号校验 ⇒ 句柄悬空（明确错误，不是静默可用）。 */
    CHECK_EQ(XgMenu_SetLabel(g_tempItem, "改名"), XG_STALE_HANDLE);
    XgMenuItem found = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_FindById(g_tempMenu, 77u, &found), XG_STALE_HANDLE);
    CHECK_EQ(XgI_ShellMenu_AskHandleValid(g_tempItem, XG_SHELL_OBJ_MENU_ITEM), XG_STALE_HANDLE);
    CHECK_EQ(XgI_ShellMenu_AskHandleValid(g_tempMenu, XG_SHELL_OBJ_MENU), XG_STALE_HANDLE);

    /* 正例（对照）：弹出**之前**创建的对象不受影响。 */
    CHECK_EQ(XgI_ShellMenu_AskHandleValid(g_menu, XG_SHELL_OBJ_MENU), XG_OK);
    CHECK_EQ(XgI_ShellMenu_AskHandleValid(survivor, XG_SHELL_OBJ_MENU_ITEM), XG_OK);
    CHECK_EQ(XgMenu_SetLabel(survivor, "改名"), XG_OK);
    CHECK_EQ(XgMenu_FindById(g_menu, 1u, &found), XG_OK);
    CHECK(found == survivor);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 四、F-17：嵌套期状态可能失效 ⇒ 嵌套结束后必须重新校验
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuNested, HandlesDestroyedDuringThePopupMustBeRevalidated) {
    resetAll();
    CHECK_EQ(XgMenu_Create(&g_victimMenu), XG_OK);
    CHECK_EQ(XgMenu_AddItem(g_victimMenu, XG_HANDLE_NULL, 5u, "会被关掉的项", &g_victimItem),
             XG_OK);
    CHECK_EQ(XgMenu_Create(&g_menu), XG_OK);
    CHECK_EQ(XgMenu_AddItem(g_menu, XG_HANDLE_NULL, 6u, "活下来的项", &g_survivorItem), XG_OK);
    g_parent = XgHandle_Make(47u, 1u, 2u);

    XgI_Shell_SetMenuPresenter(fakePresenter, nullptr);
    XgI_Shell_SetNestedLoopProvider(destroyingDriver, nullptr);

    CHECK_EQ(XgMenu_ShowContext(g_menu, g_parent, 0, 0), XG_OK);
    CHECK_EQ(g_driverCalls, 1);

    /* 弹出期间被销毁的对象：嵌套结束后使用它 ⇒ 明确错误（XG_STALE_HANDLE）。 */
    CHECK_EQ(XgMenu_SetLabel(g_victimItem, "还想用"), XG_STALE_HANDLE);
    CHECK_EQ(XgI_ShellMenu_AskHandleValid(g_victimItem, XG_SHELL_OBJ_MENU_ITEM), XG_STALE_HANDLE);
    CHECK_EQ(XgI_ShellMenu_AskHandleValid(g_victimMenu, XG_SHELL_OBJ_MENU), XG_STALE_HANDLE);

    /* 正例（对照）：没被销毁的对象仍然有效（重新校验通过）。 */
    CHECK_EQ(XgI_ShellMenu_AskHandleValid(g_survivorItem, XG_SHELL_OBJ_MENU_ITEM), XG_OK);
    CHECK_EQ(XgMenu_SetLabel(g_survivorItem, "改名"), XG_OK);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 五、无呈现通道 ⇒ 如实报告"不可用"，且**不**进入嵌套循环
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuNested, WithoutAPresenterThePopupIsRefusedAndNoLoopIsEntered) {
    resetAll();
    CHECK_EQ(XgMenu_Create(&g_menu), XG_OK);
    g_parent = XgHandle_Make(48u, 1u, 2u);

    XgI_Shell_SetNestedLoopProvider(nestedDriver, nullptr);

    /* 无呈现通道 ⇒ XG_UNSUPPORTED（MILD），不假装弹出。 */
    CHECK_EQ(XgMenu_ShowContext(g_menu, g_parent, 0, 0), XG_UNSUPPORTED);
    /* 失败路径**不得**进入嵌套循环（也不得留下弹出作用域）。 */
    CHECK_EQ(g_driverCalls, 0);
    CHECK_EQ(g_presenterCalls, 0);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 六、呈现者自带嵌套循环时（未注册驱动者）：作用域与失效义务照样成立
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuNested, PresenterOnlyPathStillEnforcesScopeAndInvalidation) {
    resetAll();
    CHECK_EQ(XgMenu_Create(&g_menu), XG_OK);
    g_parent = XgHandle_Make(49u, 1u, 2u);

    /* 只有呈现者（原生菜单自带平台消息循环的场景）。 */
    XgI_Shell_SetMenuPresenter(creatingPresenter, nullptr);

    CHECK_EQ(XgMenu_ShowContext(g_menu, g_parent, 0, 0), XG_OK);
    CHECK_EQ(g_presenterCalls, 1);
    /* 没有驱动者 ⇒ 内核没有自己驱动嵌套循环（由呈现者负责）。 */
    CHECK_EQ(g_driverCalls, 0);
    /* 但弹出作用域照样开：弹出期间创建的临时对象照样失效。 */
    CHECK_EQ(g_tempItemStatus, XG_OK);
    CHECK_EQ(XgMenu_SetLabel(g_tempItem, "改名"), XG_STALE_HANDLE);
    CHECK_EQ(XgI_ShellMenu_AskHandleValid(g_tempMenu, XG_SHELL_OBJ_MENU), XG_STALE_HANDLE);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 七、驱动者注册表在后端注册表一族 ⇒ `XgI_Shell_ResetAll()` 复位它
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuNested, TheDriverRegistryIsClearedByTheShellReset) {
    resetAll();

    /* 注册驱动者 ⇒ 查得到（注册表在后端注册表一族）。 */
    XgI_Shell_SetNestedLoopProvider(nestedDriver, &g_loop);
    XgShellNestedLoopFn provider = nullptr;
    void* providerUser = nullptr;
    XgI_Shell_AskNestedLoopProvider(&provider, &providerUser);
    CHECK(provider == nestedDriver);
    CHECK(providerUser == static_cast<void*>(&g_loop));

    /* 复位 ⇒ 注册表**为空**（迁移前这是缺口：驱动者注册表不在复位范围内）。 */
    XgI_Shell_ResetAll();
    provider = nullptr;
    providerUser = nullptr;
    XgI_Shell_AskNestedLoopProvider(&provider, &providerUser);
    CHECK(provider == nullptr);
    CHECK(providerUser == nullptr);

    /* 正例（对照）：复位后重新注册仍然可用（复位不是"永久注销"）。 */
    XgI_Shell_SetNestedLoopProvider(nestedDriver, nullptr);
    provider = nullptr;
    XgI_Shell_AskNestedLoopProvider(&provider, &providerUser);
    CHECK(provider == nestedDriver);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 八、弹出期间创建的托盘图标：弹出后失效（与菜单项同一条世代号通道）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuNested, TrayCreatedDuringThePopupIsInvalidAfterwards) {
    resetAll();
    CHECK_EQ(XgMenu_Create(&g_menu), XG_OK);
    g_parent = XgHandle_Make(50u, 1u, 2u);

    /* 托盘后端（假实现：只记录调用）。 */
    XgI_Shell_SetTrayBackend(&kFakeTrayBackend, nullptr);

    /* 正例的另一半：弹出**之前**创建的托盘图标（不该被"全部失效"）。 */
    XgTrayIcon survivor = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&survivor), XG_OK);
    CHECK(survivor != XG_HANDLE_NULL);

    XgI_Shell_SetMenuPresenter(trayCreatingPresenter, nullptr);

    CHECK_EQ(XgMenu_ShowContext(g_menu, g_parent, 0, 0), XG_OK);

    /* 正例：弹出期间确实把托盘图标创建出来了。 */
    CHECK_EQ(g_trayCreateStatus, XG_OK);
    CHECK(g_popupTray != XG_HANDLE_NULL);
    CHECK_EQ(g_trayCreateCount, 2);

    /* 反例：弹出结束后使用它 ⇒ XG_STALE_HANDLE（世代号推进，不是静默可用）。 */
    CHECK_EQ(XgI_ShellMenu_AskHandleValid(g_popupTray, XG_SHELL_OBJ_TRAY), XG_STALE_HANDLE);
    CHECK_EQ(XgTray_SetIcon(g_popupTray, "popup.png"), XG_STALE_HANDLE);
    CHECK_EQ(XgTray_SetTooltip(g_popupTray, "弹出期"), XG_STALE_HANDLE);
    CHECK_EQ(XgTray_Destroy(g_popupTray), XG_STALE_HANDLE);

    /* 后端图标也被销毁了（不留系统托盘残影）——且只销毁了弹出期那一个。 */
    CHECK_EQ(g_trayDestroyCount, 1);

    /* 正例（对照）：弹出**之前**创建的托盘图标仍然有效（不是"全部失效"）。 */
    CHECK_EQ(XgI_ShellMenu_AskHandleValid(survivor, XG_SHELL_OBJ_TRAY), XG_OK);
    CHECK_EQ(XgTray_SetTooltip(survivor, "还在"), XG_OK);
    CHECK_EQ(g_trayDestroyCount, 1);
    CHECK_EQ(XgTray_Destroy(survivor), XG_OK);
    CHECK_EQ(g_trayDestroyCount, 2);
}
