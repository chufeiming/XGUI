/*==============================================================================
 * XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestMenuScopeBalance.cpp
 *  模块:   tests（单元测试） / shell/menu（弹出流程的跨层作用域配平）
 *  职责:   弹出流程的**跨层作用域代号**在**每一条返回路径**上的压入/弹出配平，
 *          以及公共注入面注册项的**范围判定**（宿主尾部字节被忽略）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **承重判据是"提前返回路径也配平"**：`src/Shell/Menu.cpp` 的弹出路径在
 *      **压入**跨层作用域之后还有一条**提前返回**（层内弹出作用域超限 ⇒ 响亮
 *      失败）⇒ 若配平实现被改回"单出口"，这条路径会**漏掉一次弹出** ⇒ 作用域
 *      栈泄漏 ⇒ 本文件的第一条用例**必须报红**。
 *
 *      **假引擎是承重件，不是装饰**：假引擎**不限深** ⇒ 被拒的是"层内弹出
 *      作用域超限"（提前返回路径）而不是跨层压入本身 ⇒ 判据落在**那条**路径上。
 *      若假引擎限深，被拒的就换成跨层压入 ⇒ 提前返回路径永远走不到 ⇒ 判据落空。
 *
 *      **每个负例都配正例**：既断言"该配平时配平"，也断言"不该压入时没压入"
 *      （真实引擎深度上限那条）⇒ 不会把"一律弹出"这种过度实现当成通过。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、core/internal/scope、
 *          shell/internal/shellbackend、shell/internal/shellmenumodel、
 *          shell/internal/shellstore、core/scope、core/status、core/handle、
 *          shell/backend、shell/menu
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（补弹出流程的判据承重空洞：提前返回路径的配平）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Core/Internal/Scope.h"

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellMenuModel.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Scope.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Backend.h"
#include "XGUI/Shell/Menu.h"

namespace {

/* ── 探针状态（用例内复位） ─────────────────────────────────────────────── */

int32_t  g_scopePushCalls = 0;
int32_t  g_scopePopCalls = 0;
uint32_t g_scopeDepth = 0u;

int32_t  g_presenterCalls = 0;
int32_t  g_driverCalls = 0;
XgStatus g_presenterStatus = XG_OK;
XgStatus g_driverStatus = XG_OK;

int32_t  g_nestLevel = 0;
int32_t  g_nestMaxLevel = 0;
XgStatus g_nestOverflowStatus = XG_OK;

XgMenu   g_outerMenu = XG_HANDLE_NULL;
XgWindow g_parent = XG_HANDLE_NULL;
XgMenu   g_menuCreatedInPopup = XG_HANDLE_NULL;
bool     g_popObserved = false;
bool     g_popSawLayerMenuAlreadyStale = false;

int g_userMarker = 0;

/* ── 假作用域引擎（同族接线位：层内 `XgI_ShellScope_SetFns`） ─────────────── */

/**
 * 压入：**不限深**（限深的是层内弹出作用域，不是跨层引擎）。
 *
 * @note ⚠ **"不限深"是承重设计**：跨层压入若先失败，被拒的就不是"层内弹出
 *       作用域超限"那条**提前返回**路径 ⇒ 本文件的核心判据会落空。
 */
XgStatus fakeScopePush(XgScopeEpoch* out) {
    g_scopePushCalls += 1;
    g_scopeDepth += 1u;
    if (out != nullptr) {
        *out = static_cast<XgScopeEpoch>(g_scopeDepth);
    }
    return XG_OK;
}

/// 弹出：退一层；并记录"弹出**此刻**"层内弹出作用域是否已经拆除。
XgStatus fakeScopePop(void) {
    g_scopePopCalls += 1;
    g_popObserved = true;
    if (g_scopeDepth == 1u && g_menuCreatedInPopup != XG_HANDLE_NULL) {
        /* 最外层作用域的弹出时刻：层内弹出作用域此时**应当已经拆除**
           ⇒ 弹出期创建的菜单**已经失效**（世代号推进 ⇒ 句柄解析失败）。 */
        g_popSawLayerMenuAlreadyStale =
            (XgI_ShellMenu_AskHandleValid(g_menuCreatedInPopup, XG_SHELL_OBJ_MENU) != XG_OK);
    }
    if (g_scopeDepth > 0u) {
        g_scopeDepth -= 1u;
    }
    return XG_OK;
}

/* ── 假呈现者 / 假驱动者 ─────────────────────────────────────────────────── */

/// 呈现者：记录调用次数，并按探针返回失败码。
XgStatus countingPresenter(void* user, XgMenu menu, XgWindow parent, int32_t x, int32_t y) {
    (void)user;
    (void)menu;
    (void)parent;
    (void)x;
    (void)y;
    g_presenterCalls += 1;
    return g_presenterStatus;
}

/// 驱动者：记录调用次数，并按探针返回失败码。
XgStatus countingDriver(void* user, XgMenuPopupRequest* request) {
    (void)user;
    (void)request;
    g_driverCalls += 1;
    return g_driverStatus;
}

/**
 * 呈现者：递归地再弹一层（把弹出嵌套逼到层内上限 ⇒ 逼出**提前返回**路径）。
 *
 * @note **保险丝**：最多再弹 9 层 ⇒ 判据被破坏时也不会无限递归（爆栈）。
 */
XgStatus nestingPresenter(void* user, XgMenu menu, XgWindow parent, int32_t x, int32_t y) {
    (void)user;
    (void)menu;
    (void)parent;
    (void)x;
    (void)y;
    g_nestLevel += 1;
    if (g_nestLevel > g_nestMaxLevel) {
        g_nestMaxLevel = g_nestLevel;
    }
    if (g_nestLevel <= 9) {
        const XgStatus st = XgMenu_ShowContext(g_outerMenu, g_parent, 0, 0);
        if (st != XG_OK) {
            g_nestOverflowStatus = st;
        }
    }
    g_nestLevel -= 1;
    return XG_OK;
}

/// 呈现者：在弹出**期间**创建一个菜单（"弹出期临时对象"的正例来源）。
XgStatus creatingPresenter(void* user, XgMenu menu, XgWindow parent, int32_t x, int32_t y) {
    (void)user;
    (void)menu;
    (void)parent;
    (void)x;
    (void)y;
    g_presenterCalls += 1;
    XgMenu created = XG_HANDLE_NULL;
    if (XgMenu_Create(&created) == XG_OK) {
        g_menuCreatedInPopup = created;
    }
    return XG_OK;
}

/* ── 复位与造料 ──────────────────────────────────────────────────────────── */

/// 复位 L8 进程级状态（含作用域接线位）与真实作用域引擎的线程私有栈。
///
/// @note **真实引擎用 `XgI_Scope_Reset()` 复位**（丢弃栈与登记项、**不**触发
///       销毁回调）⇒ 不会误伤别的用例留在引擎里的登记项。
void resetAll(void) {
    XgI_Shell_ResetAll();
    XgI_ShellScope_SetFns(nullptr, nullptr);
    XgI_Scope_Reset();

    g_scopePushCalls = 0;
    g_scopePopCalls = 0;
    g_scopeDepth = 0u;

    g_presenterCalls = 0;
    g_driverCalls = 0;
    g_presenterStatus = XG_OK;
    g_driverStatus = XG_OK;

    g_nestLevel = 0;
    g_nestMaxLevel = 0;
    g_nestOverflowStatus = XG_OK;

    g_outerMenu = XG_HANDLE_NULL;
    g_parent = XG_HANDLE_NULL;
    g_menuCreatedInPopup = XG_HANDLE_NULL;
    g_popObserved = false;
    g_popSawLayerMenuAlreadyStale = false;

    g_userMarker = 0;
}

/// 造一个菜单 ＋ 一个假父窗口（弹出只需要"菜单存在"＋"父窗口句柄非空"）。
XgMenu makeMenu(XgWindow* parentOut) {
    XgMenu menu = XG_HANDLE_NULL;
    (void)XgMenu_Create(&menu);
    *parentOut = XgHandle_Make(70u, 1u, 2u);
    return menu;
}

/// 经**公共面**注册呈现者（宿主怎么用，测试就怎么用）。
XgStatus registerPresenter(XgMenuPresenterFn fn, void* user) {
    XgMenuPresenterDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.structSize = static_cast<uint32_t>(sizeof(desc));
    desc.fn = fn;
    desc.user = user;
    return XgMenu_SetPresenter(&desc);
}

}  // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、承重判据：层内弹出作用域超限那条**提前返回路径**也必须配平
 *
 * ★ 本条是本文件存在的理由：`src/Shell/Menu.cpp` 的弹出路径在**压入**跨层作用
 *   域之后还有一条提前返回（层内弹出作用域超限 ⇒ XG_OVERFLOW）⇒ 配平若被改
 *   成"单出口"，这条路径会**漏掉一次弹出** ⇒ 作用域栈泄漏 ⇒ **本条报红**。
 *
 * ⚠ **为什么用假引擎**：假引擎**不限深** ⇒ 被拒的是"层内弹出作用域超限"那条
 *   提前返回路径；若用真实引擎，被拒的会是**跨层压入**本身 ⇒ 提前返回路径走
 *   不到 ⇒ 判据落空（恒绿）。
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellScopeBalance, TheEarlyReturnOnPopupDepthOverflowStillBalancesTheScope) {
    resetAll();
    XgI_ShellScope_SetFns(&fakeScopePush, &fakeScopePop);

    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);
    CHECK(menu != XG_HANDLE_NULL);
    g_outerMenu = menu;
    g_parent = parent;

    CHECK_EQ(registerPresenter(&nestingPresenter, nullptr), XG_OK);

    /* 最外层弹出本身成功（内层的超限被**内层**吞在作用域里，不外溢）。 */
    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_OK);

    /* 第 8 层仍然进得去（层内弹出作用域上限 8）；第 9 层被**层内**上限拒收。 */
    CHECK_EQ(g_nestMaxLevel, 8);
    CHECK_EQ(g_nestOverflowStatus, XG_OVERFLOW);

    /* ★ 配平：9 次压入 ⇒ 9 次弹出（第 9 次的弹出发生在**提前返回**的那条路上）
       ⇒ "单出口"实现会少一次弹出 ⇒ 本条报红。 */
    CHECK_EQ(g_scopePushCalls, 9);
    CHECK_EQ(g_scopePopCalls, 9);
    /* 净深度归零（没有泄漏）。 */
    CHECK_EQ(g_scopeDepth, 0u);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、失败契约：呈现者失败 ⇒ 跨层作用域**仍然配平**（错误码原样上抛）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellScopeBalance, PresenterFailureStillBalancesTheCrossLayerScope) {
    resetAll();
    XgI_ShellScope_SetFns(&fakeScopePush, &fakeScopePop);

    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);

    g_presenterStatus = XG_BUSY;
    CHECK_EQ(registerPresenter(&countingPresenter, nullptr), XG_OK);

    /* 失败码**原样上抛**（不吞、不改写）。 */
    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_BUSY);
    CHECK_EQ(g_presenterCalls, 1);

    /* ★ 失败路径也配平（压入过就必定弹出 ⇒ 净深度归零）。 */
    CHECK_EQ(g_scopePushCalls, 1);
    CHECK_EQ(g_scopePopCalls, 1);
    CHECK_EQ(g_scopeDepth, 0u);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、失败契约：嵌套循环驱动者失败 ⇒ 跨层作用域**仍然配平**
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellScopeBalance, DriverFailureStillBalancesTheCrossLayerScope) {
    resetAll();
    XgI_ShellScope_SetFns(&fakeScopePush, &fakeScopePop);

    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);

    CHECK_EQ(registerPresenter(&countingPresenter, nullptr), XG_OK);

    XgMenuNestedLoopDesc loop;
    memset(&loop, 0, sizeof(loop));
    loop.structSize = static_cast<uint32_t>(sizeof(loop));
    loop.fn = &countingDriver;
    loop.user = nullptr;
    CHECK_EQ(XgMenu_SetNestedLoopProvider(&loop), XG_OK);
    g_driverStatus = XG_BUSY;

    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_BUSY);
    CHECK_EQ(g_presenterCalls, 1);
    CHECK_EQ(g_driverCalls, 1);

    /* ★ 驱动者失败路径也配平。 */
    CHECK_EQ(g_scopePushCalls, 1);
    CHECK_EQ(g_scopePopCalls, 1);
    CHECK_EQ(g_scopeDepth, 0u);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 四、时序：跨层作用域的弹出发生在**层内弹出作用域拆除之后**
 *
 * ⚠ 判据不是"弹出了一次"（那是恒真），而是"弹出**那一刻**，层内弹出作用域
 *   已经拆除"⇒ 弹出期创建的菜单**已经失效**。
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellScopeBalance, TheCrossLayerScopePopHappensAfterTheLayerPopupTeardown) {
    resetAll();
    XgI_ShellScope_SetFns(&fakeScopePush, &fakeScopePop);

    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);

    CHECK_EQ(registerPresenter(&creatingPresenter, nullptr), XG_OK);
    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_OK);

    /* 正例：弹出期**确实**创建了一个菜单（否则"它已失效"就成了恒真断言）。 */
    CHECK(g_menuCreatedInPopup != XG_HANDLE_NULL);
    /* 正例：跨层作用域**确实**弹出过一次。 */
    CHECK(g_popObserved);
    /* ★ 弹出**那一刻**层内弹出作用域已经拆除 ⇒ 弹出期创建的菜单已失效
       ⇒ 跨层弹出发生在层内拆除**之后**（不是之前、也不是同时）。 */
    CHECK(g_popSawLayerMenuAlreadyStale);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 五、范围判定：更大的 `structSize` 被接受，且宿主的**尾部字节被忽略**
 *
 * ⚠ 公共头承诺："更大 ⇒ 尾部是宿主新增的字段、内核忽略"。
 *   ⇒ 判据分两半：① 内核读到的是**已知前缀**里的回调与上下文（不是尾部）；
 *                 ② 尾部字节**既不被读、也不被改写**（宿主的内存原样）。
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellScopeBalance, ALargerRegistrationStructSizeIsAcceptedAndTheHostTailIsIgnored) {
    resetAll();

    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);

    struct BiggerDesc {
        XgMenuPresenterDesc base;
        uint32_t hostExtra0;
        uint32_t hostExtra1;
    } big;
    memset(&big, 0, sizeof(big));
    big.base.structSize = static_cast<uint32_t>(sizeof(big));
    big.base.fn = &countingPresenter;
    big.base.user = &g_userMarker;
    big.hostExtra0 = 0xDEADBEEFu;
    big.hostExtra1 = 0xFEEDFACEu;

    /* 公共面承诺："更大 ⇒ 尾部是宿主新增的字段、内核忽略" ⇒ 接受。 */
    CHECK_EQ(XgMenu_SetPresenter(&big.base), XG_OK);

    /* ① 内核读到的是**已知前缀**里的回调与上下文（不是尾部的内容）。 */
    XgShellMenuPresenterFn registered = nullptr;
    void* registeredUser = nullptr;
    XgI_Shell_AskMenuPresenter(&registered, &registeredUser);
    CHECK(registered == countingPresenter);
    CHECK(registeredUser == static_cast<void*>(&g_userMarker));

    /* ② 尾部字节被**忽略**（内核不改写宿主的内存）。 */
    CHECK_EQ(big.hostExtra0, 0xDEADBEEFu);
    CHECK_EQ(big.hostExtra1, 0xFEEDFACEu);

    /* 注册真的生效（弹出发生了、呈现者被调用）。 */
    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_OK);
    CHECK_EQ(g_presenterCalls, 1);

    /* 更小 ⇒ 拒收（XG_BAD_PARAM）且**不动**已有注册（不是"半截注册"）。 */
    XgMenuPresenterDesc small;
    memset(&small, 0, sizeof(small));
    small.structSize = static_cast<uint32_t>(sizeof(small) - 1u);
    small.fn = &countingPresenter;
    small.user = nullptr;
    CHECK_EQ(XgMenu_SetPresenter(&small), XG_BAD_PARAM);
    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_OK);
    CHECK_EQ(g_presenterCalls, 2);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 六、真实作用域引擎的深度上限 ⇒ 弹出不开始（如实上抛，不假装弹出）
 *
 * ⚠ 本条**不**绑定假引擎 ⇒ 走**公共面真实引擎**（`XgScope_Push` / `XgScope_Pop`）
 *   ⇒ 它验的是"公共面真的被接线"这件事（若公共面被摘桩 ⇒ 本条报红）。
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellScopeBalance, TheRealScopeDepthLimitRefusesToStartThePopup) {
    resetAll();
    /* 不绑定假引擎 ⇒ 走**公共面真实引擎**。 */
    XgI_ShellScope_SetFns(nullptr, nullptr);

    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);
    CHECK_EQ(registerPresenter(&countingPresenter, nullptr), XG_OK);

    /* 压满 `XG_SCOPE_MAX_DEPTH`（8）⇒ 真实引擎的深度上限被顶到。 */
    XgScopeEpoch epoch = XG_SCOPE_NO_EPOCH;
    for (uint32_t i = 0u; i < XG_SCOPE_MAX_DEPTH; ++i) {
        CHECK_EQ(XgScope_Push(&epoch), XG_OK);
    }

    /* 第 9 次压入（弹出的那一次）⇒ XG_OVERFLOW ⇒ 弹出**不开始**（如实上抛）。 */
    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_OVERFLOW);
    /* 呈现者没被调用（没有"假装弹出"）。 */
    CHECK_EQ(g_presenterCalls, 0);

    /* 作用域栈未被污染：8 次弹回空，再弹一次 ⇒ XG_BAD_PARAM。 */
    for (uint32_t i = 0u; i < XG_SCOPE_MAX_DEPTH; ++i) {
        CHECK_EQ(XgScope_Pop(), XG_OK);
    }
    CHECK_EQ(XgScope_Pop(), XG_BAD_PARAM);

    XgI_Scope_Reset();
}
