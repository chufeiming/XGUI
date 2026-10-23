/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestTitleBar.cpp
 *  模块:   tests（单元测试） / shell/titlebar（自绘标题栏）
 *  职责:   Shell/TitleBar.h 3 个导出的正常/错误/跨线程路径与降级断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：include 了 `Shell/Internal/ShellBackend.h`，因而能
 *      注册"平台装饰能力提供者"来驱动自绘标题栏被接受/被拒绝两条分支。
 *
 *      **负例为何非空转**：每个负例都配同入口同形状的正例，并断言
 *      ① 正例确实改变了布局读回结果，② 负例**没有**改变读回结果
 *      （被拒绝的布局必须**没有**落到模型里）。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、shell/titlebar、shell/shell、
 *          shell/internal/shellbackend、shell/internal/shellstore
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：自绘标题栏测试）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include <thread>

#include "Framework/Assert.h"
#include "Framework/NoSanitizeEnum.h"
#include "Framework/Runner.h"

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Status.h"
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

/// 造一个**越界**的按钮标识并调用可见性设置入口（**必须整体 no_sanitize**）。
///
/// ⚠ 理由同 `TestNotify.cpp`：越界枚举值按 C++ 标准就是 UB，而本用例要验证的
///   恰恰是"越界的按钮标识必须被拒"⇒ 这个 UB 是**被测行为本身**，不是缺陷。
XGUI_TEST_NO_SANITIZE_ENUM
XgStatus setInvalidButtonVisible(XgWindow window) {
    /* 造一个越界的按钮标识（按位复制，绕开编译期的枚举范围检查） */
    XgTitleBarButton invalid = XG_TITLEBAR_CLOSE;
    const unsigned char raw = 9u;
    memcpy(&invalid, &raw, sizeof(raw));
    return XgTitleBar_SetButtonVisible(window, invalid, false);
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(ShellTitleBar, SetLayoutThenAskRoundTrip) {
    resetShell();
    gAllowSelfDraw = true;
    XgI_Shell_SetDecorProvider(decorProvider, nullptr);

    const XgWindow window = makeWindow(41u);
    XgTitleBarLayout layout = makeLayout();
    layout.buttonOrder[0] = XG_TITLEBAR_CLOSE;
    layout.buttonOrder[1] = XG_TITLEBAR_MINIMIZE;
    layout.buttonOrder[2] = -1;
    layout.buttonSize = 24;
    CHECK_EQ(XgTitleBar_SetLayout(window, &layout), XG_OK);

    XgTitleBarLayout readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgTitleBar_AskLayout(window, &readback), XG_OK);
    CHECK_EQ(readback.structSize, static_cast<int32_t>(sizeof(XgTitleBarLayout)));
    CHECK_EQ(readback.buttonOrder[0], XG_TITLEBAR_CLOSE);
    CHECK_EQ(readback.buttonOrder[1], XG_TITLEBAR_MINIMIZE);
    CHECK_EQ(readback.buttonOrder[2], -1);
    CHECK_EQ(readback.buttonSize, 24);
    CHECK_EQ(readback.reserved, 0);
}

XG_TEST(ShellTitleBar, SetButtonVisibleChangesTheEffectiveLayout) {
    resetShell();
    gAllowSelfDraw = true;
    XgI_Shell_SetDecorProvider(decorProvider, nullptr);

    const XgWindow window = makeWindow(42u);
    const XgTitleBarLayout layout = makeLayout();
    CHECK_EQ(XgTitleBar_SetLayout(window, &layout), XG_OK);

    XgTitleBarLayout readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgTitleBar_AskLayout(window, &readback), XG_OK);
    CHECK_EQ(readback.buttonOrder[2], XG_TITLEBAR_CLOSE);  /* 初始可见 */

    CHECK_EQ(XgTitleBar_SetButtonVisible(window, XG_TITLEBAR_CLOSE, false), XG_OK);
    CHECK_EQ(XgTitleBar_AskLayout(window, &readback), XG_OK);
    CHECK_EQ(readback.buttonOrder[2], -1);  /* 正例确实改变了读回结果 */
    CHECK_EQ(readback.buttonOrder[0], XG_TITLEBAR_MINIMIZE);

    /* 再显示回来 */
    CHECK_EQ(XgTitleBar_SetButtonVisible(window, XG_TITLEBAR_CLOSE, true), XG_OK);
    CHECK_EQ(XgTitleBar_AskLayout(window, &readback), XG_OK);
    CHECK_EQ(readback.buttonOrder[2], XG_TITLEBAR_CLOSE);
}

/* ── 错误路径 ─────────────────────────────────────────────────────────── */

XG_TEST(ShellTitleBar, SetLayoutRejectsBadStructSize) {
    resetShell();
    gAllowSelfDraw = true;
    XgI_Shell_SetDecorProvider(decorProvider, nullptr);

    const XgWindow window = makeWindow(43u);
    XgTitleBarLayout bad = makeLayout();
    bad.structSize = static_cast<int32_t>(sizeof(XgTitleBarLayout)) + 1;
    CHECK_EQ(XgTitleBar_SetLayout(window, &bad), XG_BAD_PARAM);

    /* 被拒绝的布局没有落进模型 */
    XgTitleBarLayout readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgTitleBar_AskLayout(window, &readback), XG_UNSUPPORTED);
}

XG_TEST(ShellTitleBar, SetLayoutRejectsInvalidButtonOrder) {
    resetShell();
    gAllowSelfDraw = true;
    XgI_Shell_SetDecorProvider(decorProvider, nullptr);

    const XgWindow window = makeWindow(44u);
    XgTitleBarLayout bad = makeLayout();
    bad.buttonOrder[1] = 7;  /* 非法按钮标识 */
    CHECK_EQ(XgTitleBar_SetLayout(window, &bad), XG_BAD_PARAM);

    XgTitleBarLayout dup = makeLayout();
    dup.buttonOrder[1] = XG_TITLEBAR_CLOSE;  /* 与第 2 位重复 */
    CHECK_EQ(XgTitleBar_SetLayout(window, &dup), XG_BAD_PARAM);

    XgTitleBarLayout reserved = makeLayout();
    reserved.reserved = 1;
    CHECK_EQ(XgTitleBar_SetLayout(window, &reserved), XG_BAD_PARAM);

    XgTitleBarLayout readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgTitleBar_AskLayout(window, &readback), XG_UNSUPPORTED);
}

XG_TEST(ShellTitleBar, SetLayoutRejectsBadButtonSize) {
    resetShell();
    gAllowSelfDraw = true;
    XgI_Shell_SetDecorProvider(decorProvider, nullptr);

    const XgWindow window = makeWindow(45u);
    XgTitleBarLayout zero = makeLayout();
    zero.buttonSize = 0;
    CHECK_EQ(XgTitleBar_SetLayout(window, &zero), XG_BAD_PARAM);

    XgTitleBarLayout huge = makeLayout();
    huge.buttonSize = 100000;
    CHECK_EQ(XgTitleBar_SetLayout(window, &huge), XG_RANGE);

    XgTitleBarLayout readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgTitleBar_AskLayout(window, &readback), XG_UNSUPPORTED);
}

XG_TEST(ShellTitleBar, SetLayoutRejectsNullArguments) {
    resetShell();
    const XgWindow window = makeWindow(46u);
    const XgTitleBarLayout layout = makeLayout();
    CHECK_EQ(XgTitleBar_SetLayout(XG_HANDLE_NULL, &layout), XG_BAD_PARAM);
    CHECK_EQ(XgTitleBar_SetLayout(window, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTitleBar_AskLayout(window, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTitleBar_AskLayout(XG_HANDLE_NULL, nullptr), XG_BAD_PARAM);
}

XG_TEST(ShellTitleBar, SetButtonVisibleRejectsInvalidButton) {
    resetShell();
    gAllowSelfDraw = true;
    XgI_Shell_SetDecorProvider(decorProvider, nullptr);

    const XgWindow window = makeWindow(47u);
    const XgTitleBarLayout layout = makeLayout();
    CHECK_EQ(XgTitleBar_SetLayout(window, &layout), XG_OK);

    /* 越界的按钮标识 ⇒ 被拒（造值与传递都在 no_sanitize 的辅助函数里） */
    CHECK_EQ(setInvalidButtonVisible(window), XG_BAD_PARAM);
    CHECK_EQ(XgTitleBar_SetButtonVisible(XG_HANDLE_NULL, XG_TITLEBAR_CLOSE, false), XG_BAD_PARAM);

    /* 负例没有改布局 */
    XgTitleBarLayout readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgTitleBar_AskLayout(window, &readback), XG_OK);
    CHECK_EQ(readback.buttonOrder[2], XG_TITLEBAR_CLOSE);
}

XG_TEST(ShellTitleBar, NativeTitleBarHasNoSelfDrawnLayout) {
    resetShell();
    gAllowSelfDraw = false;
    XgI_Shell_SetDecorProvider(decorProvider, nullptr);

    const XgWindow window = makeWindow(48u);
    const XgTitleBarLayout layout = makeLayout();
    CHECK_EQ(XgTitleBar_SetLayout(window, &layout), XG_UNSUPPORTED);

    XgTitleBarLayout readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgTitleBar_AskLayout(window, &readback), XG_UNSUPPORTED);
    /* 原生标题栏下"隐藏按钮"这一自绘设置无效 */
    CHECK_EQ(XgTitleBar_SetButtonVisible(window, XG_TITLEBAR_CLOSE, false), XG_UNSUPPORTED);
}

XG_TEST(ShellTitleBar, CrossThreadAccessIsRejected) {
    resetShell();
    gAllowSelfDraw = true;
    XgI_Shell_SetDecorProvider(decorProvider, nullptr);

    const XgWindow window = makeWindow(49u);
    const XgTitleBarLayout layout = makeLayout();
    CHECK_EQ(XgTitleBar_SetLayout(window, &layout), XG_OK);

    XgStatus crossStatus = XG_OK;
    std::thread worker([&]() {
        crossStatus = XgTitleBar_SetButtonVisible(window, XG_TITLEBAR_CLOSE, false);
    });
    worker.join();
    CHECK_EQ(crossStatus, XG_WRONG_THREAD);

    XgTitleBarLayout readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgTitleBar_AskLayout(window, &readback), XG_OK);
    CHECK_EQ(readback.buttonOrder[2], XG_TITLEBAR_CLOSE);  /* 负例没有改布局 */
}
