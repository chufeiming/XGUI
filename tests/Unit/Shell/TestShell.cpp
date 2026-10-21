/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestShell.cpp
 *  模块:   tests（单元测试） / shell/shell（装饰协商与模态栈）
 *  职责:   Shell/Shell.h 4 个导出的正常/错误/跨线程路径与"请求 ≠ 结果"断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：include 了 `Shell/Internal/ShellBackend.h`（层内
 *      私有头），因而能注册"平台装饰能力提供者"来驱动协商的两条分支。
 *
 *      **"请求 ≠ 结果"是本层的核心契约**：自绘标题栏可能被平台拒绝 ⇒ 降级为
 *      原生装饰。断言方式：拒绝分支下 `XgShell_AskActualDecor` 必须返回
 *      **原生**（而不是请求值，也不是默认值）。
 *
 *      **负例为何非空转**：每个负例都配同入口同形状的正例，并断言
 *      ① 正例确实改变了状态（模态深度/实际装饰），② 负例**没有**改变状态。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、shell/shell、shell/titlebar、
 *          shell/internal/shellbackend、shell/internal/shellstore
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：装饰协商与模态栈测试）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include <thread>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Menu.h"
#include "XGUI/Shell/Shell.h"
#include "XGUI/Shell/TitleBar.h"

namespace {

/// 复位 L8 进程级状态（用例之间必须隔离）。
void resetShell() {
    XgI_Shell_ResetAll();
}

/// 造一个"平台窗口"句柄（L1 的窗口 API 尚为桩 ⇒ 句柄是不透明令牌）。
XgWindow makeWindow(uint32_t token) {
    return XgHandle_Make(token, 1u, 3u);
}

/// 造一份合法的自绘标题栏布局。
XgTitleBarLayout makeLayout() {
    XgTitleBarLayout layout;
    memset(&layout, 0, sizeof(layout));
    layout.structSize = static_cast<int32_t>(sizeof(XgTitleBarLayout));
    layout.buttonOrder[0] = XG_TITLEBAR_MINIMIZE;
    layout.buttonOrder[1] = XG_TITLEBAR_MAXIMIZE;
    layout.buttonOrder[2] = XG_TITLEBAR_CLOSE;
    layout.buttonSize = 30;
    layout.reserved = 0;
    return layout;
}

/// 装饰能力提供者：允许 / 拒绝自绘标题栏。
bool gAllowSelfDraw = true;

bool decorProvider(void* user) {
    (void)user;
    return gAllowSelfDraw;
}

}  // namespace

/* ── 装饰模式：请求 ≠ 结果 ────────────────────────────────────────────── */

XG_TEST(ShellService, AskActualDecorReportsPlatformDefault) {
    resetShell();
    const XgWindow window = makeWindow(11u);
    XgShellDecor decor = XG_SHELL_DECOR_DIALOG;
    CHECK_EQ(XgShell_AskActualDecor(window, &decor), XG_OK);
    CHECK_EQ(decor, XG_SHELL_DECOR_DEFAULT);
}

XG_TEST(ShellService, AskActualReflectsAcceptedSelfDrawnTitleBar) {
    resetShell();
    gAllowSelfDraw = true;
    XgI_Shell_SetDecorProvider(decorProvider, nullptr);

    const XgWindow window = makeWindow(12u);
    const XgTitleBarLayout layout = makeLayout();
    CHECK_EQ(XgTitleBar_SetLayout(window, &layout), XG_OK);

    XgShellDecor decor = XG_SHELL_DECOR_DEFAULT;
    CHECK_EQ(XgShell_AskActualDecor(window, &decor), XG_OK);
    CHECK_EQ(decor, XG_SHELL_DECOR_NONE);  /* 自绘已生效 */
}

XG_TEST(ShellService, AskActualReflectsDegradedToNative) {
    resetShell();
    gAllowSelfDraw = false;
    XgI_Shell_SetDecorProvider(decorProvider, nullptr);

    const XgWindow window = makeWindow(13u);
    const XgTitleBarLayout layout = makeLayout();
    /* 平台拒绝自绘 ⇒ 降级到原生，并如实返回 MILD 级错误码 */
    CHECK_EQ(XgTitleBar_SetLayout(window, &layout), XG_UNSUPPORTED);

    XgShellDecor decor = XG_SHELL_DECOR_NONE;
    CHECK_EQ(XgShell_AskActualDecor(window, &decor), XG_OK);
    CHECK_EQ(decor, XG_SHELL_DECOR_NATIVE);  /* 实际值 ≠ 请求值 */
    CHECK(decor != XG_SHELL_DECOR_NONE);

    /* 降级后没有自绘布局可读 */
    XgTitleBarLayout readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgTitleBar_AskLayout(window, &readback), XG_UNSUPPORTED);
}

XG_TEST(ShellService, AskActualDecorRejectsBadArguments) {
    resetShell();
    const XgWindow window = makeWindow(14u);
    XgShellDecor decor = XG_SHELL_DECOR_DEFAULT;
    CHECK_EQ(XgShell_AskActualDecor(window, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgShell_AskActualDecor(XG_HANDLE_NULL, &decor), XG_BAD_PARAM);
}

/* ── 模态栈 ────────────────────────────────────────────────────────────── */

XG_TEST(ShellService, ModalStackPushPopChangesDepth) {
    resetShell();
    int32_t depth = -1;
    CHECK_EQ(XgShell_QueryModalDepth(&depth), XG_OK);
    CHECK_EQ(depth, 0);

    const XgWindow window = makeWindow(21u);
    CHECK_EQ(XgShell_PushModal(window), XG_OK);
    CHECK_EQ(XgShell_QueryModalDepth(&depth), XG_OK);
    CHECK_EQ(depth, 1);  /* 正例确实改变了状态 */

    CHECK_EQ(XgShell_PopModal(window), XG_OK);
    CHECK_EQ(XgShell_QueryModalDepth(&depth), XG_OK);
    CHECK_EQ(depth, 0);
}

XG_TEST(ShellService, ModalStackRejectsUnbalancedPop) {
    resetShell();
    const XgWindow window = makeWindow(22u);
    CHECK_EQ(XgShell_PopModal(window), XG_NOT_FOUND);

    int32_t depth = -1;
    CHECK_EQ(XgShell_QueryModalDepth(&depth), XG_OK);
    CHECK_EQ(depth, 0);  /* 负例没有改变状态 */
}

XG_TEST(ShellService, ModalStackRejectsOutOfOrderPop) {
    resetShell();
    const XgWindow outer = makeWindow(23u);
    const XgWindow inner = makeWindow(24u);
    CHECK_EQ(XgShell_PushModal(outer), XG_OK);
    CHECK_EQ(XgShell_PushModal(inner), XG_OK);

    int32_t depth = -1;
    CHECK_EQ(XgShell_QueryModalDepth(&depth), XG_OK);
    CHECK_EQ(depth, 2);

    /* 栈不匹配 ⇒ 绝不默默弹出栈顶 */
    CHECK_EQ(XgShell_PopModal(outer), XG_NOT_FOUND);
    CHECK_EQ(XgShell_QueryModalDepth(&depth), XG_OK);
    CHECK_EQ(depth, 2);  /* 负例没有改变状态 */

    CHECK_EQ(XgShell_PopModal(inner), XG_OK);
    CHECK_EQ(XgShell_PopModal(outer), XG_OK);
}

XG_TEST(ShellService, ModalStackOverflowIsReported) {
    resetShell();
    for (uint32_t i = 0; i < 8u; ++i) {
        CHECK_EQ(XgShell_PushModal(makeWindow(100u + i)), XG_OK);
    }
    int32_t depth = -1;
    CHECK_EQ(XgShell_QueryModalDepth(&depth), XG_OK);
    CHECK_EQ(depth, 8);

    CHECK_EQ(XgShell_PushModal(makeWindow(200u)), XG_OVERFLOW);
    CHECK_EQ(XgShell_QueryModalDepth(&depth), XG_OK);
    CHECK_EQ(depth, 8);  /* 溢出不入栈 */
}

XG_TEST(ShellService, ModalStackRejectsBadArguments) {
    resetShell();
    CHECK_EQ(XgShell_QueryModalDepth(nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgShell_PushModal(XG_HANDLE_NULL), XG_BAD_PARAM);
    CHECK_EQ(XgShell_PopModal(XG_HANDLE_NULL), XG_BAD_PARAM);
}

XG_TEST(ShellService, ModalStackIsThreadAffine) {
    resetShell();
    const XgWindow window = makeWindow(31u);
    CHECK_EQ(XgShell_PushModal(window), XG_OK);

    XgStatus queryStatus = XG_OK;
    XgStatus pushStatus = XG_OK;
    int32_t foreignDepth = -1;
    std::thread worker([&]() {
        queryStatus = XgShell_QueryModalDepth(&foreignDepth);
        pushStatus = XgShell_PushModal(makeWindow(32u));
    });
    worker.join();
    CHECK_EQ(queryStatus, XG_WRONG_THREAD);
    CHECK_EQ(pushStatus, XG_WRONG_THREAD);
    CHECK_EQ(foreignDepth, -1);  /* 负例没有写坏出参 */

    int32_t depth = -1;
    CHECK_EQ(XgShell_QueryModalDepth(&depth), XG_OK);
    CHECK_EQ(depth, 1);
}

XG_TEST(ShellService, WindowHandleRejectsForeignObjects) {
    resetShell();
    XgMenu menu = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_Create(&menu), XG_OK);

    /* 菜单不是窗口 ⇒ XG_BAD_PARAM（不是"悬空"，是类型错） */
    XgShellDecor decor = XG_SHELL_DECOR_DEFAULT;
    CHECK_EQ(XgShell_AskActualDecor(menu, &decor), XG_BAD_PARAM);
    CHECK_EQ(XgShell_PushModal(menu), XG_BAD_PARAM);
    CHECK_EQ(XgMenu_Destroy(menu), XG_OK);
}
