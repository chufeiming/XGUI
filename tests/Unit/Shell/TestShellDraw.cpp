/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestShellDraw.cpp
 *  模块:   tests（单元测试） / shell/draw（外壳绘制意图）
 *  职责:   标题栏/菜单栏绘制意图的条目数、几何、码点与确定性断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：include 了 `Shell/Internal/ShellDraw.h`（层内私有
 *      头），因而能直接构建外壳绘制意图。
 *
 *      **绘制交接点的断言**：L8 产出的是**语义化意图**（填充矩形 / 文本运行），
 *      文本运行携带**码点串 + 字体描述**（不是字形）⇒ 断言里核对的是码点值
 *      与条目数，而不是像素。上层（L4/L3）据此生成真正的绘制命令。
 *
 *      **确定性证据**：同一串参数两次构建 ⇒ 意图数组与码点数组**逐字节相同**。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、shell/draw（层内）、
 *          shell/menu、shell/titlebar
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：外壳绘制意图测试）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Shell/Internal/ShellDraw.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Menu.h"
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

/// 造一份标题栏构建参数。
XgShellTitleBarArgs makeTitleBarArgs(XgWindow window) {
    XgShellTitleBarArgs args;
    memset(&args, 0, sizeof(args));
    args.window = window;
    args.x = 0;
    args.y = 0;
    args.w = 800;
    args.h = 32;
    args.backgroundColor = 0x20202020u;
    args.buttonColor = 0x40404040u;
    args.titleColor = 0xFFFFFFFFu;
    args.fontId = 7u;
    return args;
}

}  // namespace

/* ── 标题栏意图 ───────────────────────────────────────────────────────── */

XG_TEST(ShellDraw, TitleBarOpsCountBackgroundButtonsAndTitle) {
    resetShell();
    const XgWindow window = makeWindow(61u);
    const XgTitleBarLayout layout = makeLayout();
    CHECK_EQ(XgTitleBar_SetLayout(window, &layout), XG_OK);

    static const uint32_t kTitle[] = { 0x4EF6u, 0x4EF6u, 0x6587u };  /* "件件文" */
    XgShellTitleBarArgs args = makeTitleBarArgs(window);
    args.titleCodePoints = kTitle;
    args.titleCodePointCount = 3u;
    args.titleAdvance = 40;

    XgShellDrawOp ops[16];
    uint32_t points[16];
    uint32_t opCount = 0u;
    uint32_t pointCount = 0u;
    CHECK_EQ(XgI_ShellBuildTitleBarOps(&args, ops, 16u, &opCount, points, 16u, &pointCount),
             XG_OK);
    CHECK_EQ(opCount, 5u);  /* 背景 + 三个按钮 + 标题 */
    CHECK_EQ(pointCount, 3u);

    CHECK_EQ(ops[0].kind, XG_SHELL_DRAW_FILL_RECT);
    CHECK_EQ(ops[0].w, 800);
    CHECK_EQ(ops[0].h, 32);

    /* 按钮组右对齐：800 - 3*30 = 710 */
    CHECK_EQ(ops[1].x, 710);
    CHECK_EQ(ops[1].w, 30);
    CHECK_EQ(ops[2].x, 740);
    CHECK_EQ(ops[3].x, 770);

    /* 文本运行携带码点 + 字体描述（排版交给上层/L3） */
    CHECK_EQ(ops[4].kind, XG_SHELL_DRAW_TEXT_RUN);
    CHECK_EQ(ops[4].fontId, 7u);
    CHECK_EQ(ops[4].codePointCount, 3u);
    CHECK_EQ(ops[4].w, 40);
    CHECK_EQ(points[0], 0x4EF6u);
    CHECK_EQ(points[2], 0x6587u);
}

XG_TEST(ShellDraw, TitleBarOpsSkipHiddenButtons) {
    resetShell();
    const XgWindow window = makeWindow(62u);
    const XgTitleBarLayout layout = makeLayout();
    CHECK_EQ(XgTitleBar_SetLayout(window, &layout), XG_OK);
    CHECK_EQ(XgTitleBar_SetButtonVisible(window, XG_TITLEBAR_CLOSE, false), XG_OK);

    XgShellTitleBarArgs args = makeTitleBarArgs(window);
    XgShellDrawOp ops[16];
    uint32_t points[16];
    uint32_t opCount = 0u;
    uint32_t pointCount = 0u;
    CHECK_EQ(XgI_ShellBuildTitleBarOps(&args, ops, 16u, &opCount, points, 16u, &pointCount),
             XG_OK);
    CHECK_EQ(opCount, 3u);  /* 背景 + 两个可见按钮（无标题） */
    CHECK_EQ(pointCount, 0u);
    CHECK_EQ(ops[1].x, 740);  /* 关闭按钮隐藏后，组左移并少一枚 */
}

XG_TEST(ShellDraw, TitleBarOpsRejectInvalidWindow) {
    resetShell();
    XgShellTitleBarArgs args = makeTitleBarArgs(XG_HANDLE_NULL);
    XgShellDrawOp ops[16];
    uint32_t points[16];
    uint32_t opCount = 0u;
    uint32_t pointCount = 0u;
    CHECK_EQ(XgI_ShellBuildTitleBarOps(&args, ops, 16u, &opCount, points, 16u, &pointCount),
             XG_BAD_PARAM);
    CHECK_EQ(opCount, 0u);
    CHECK_EQ(pointCount, 0u);
}

XG_TEST(ShellDraw, TitleBarOpsReportOverflowInsteadOfTruncating) {
    resetShell();
    const XgWindow window = makeWindow(63u);
    const XgTitleBarLayout layout = makeLayout();
    CHECK_EQ(XgTitleBar_SetLayout(window, &layout), XG_OK);

    XgShellTitleBarArgs args = makeTitleBarArgs(window);
    XgShellDrawOp ops[2];  /* 故意不够 */
    uint32_t points[16];
    uint32_t opCount = 0u;
    uint32_t pointCount = 0u;
    CHECK_EQ(XgI_ShellBuildTitleBarOps(&args, ops, 2u, &opCount, points, 16u, &pointCount),
             XG_OVERFLOW);
    CHECK_EQ(opCount, 0u);  /* 不截断：要么全给，要么不给 */
}

/* ── 菜单栏意图 ───────────────────────────────────────────────────────── */

XG_TEST(ShellDraw, MenuBarOpsCarryCodePointsOfLabels) {
    resetShell();
    XgMenu menu = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_Create(&menu), XG_OK);
    XgMenuItem file = XG_HANDLE_NULL;
    XgMenuItem edit = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "文件", &file), XG_OK);
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 2u, "Edit", &edit), XG_OK);

    XgShellMenuBarArgs args;
    memset(&args, 0, sizeof(args));
    args.menu = menu;
    args.x = 0;
    args.y = 0;
    args.w = 400;
    args.h = 24;
    args.backgroundColor = 0x10101010u;
    args.textColor = 0xFFFFFFFFu;
    args.fontId = 9u;
    const int32_t advances[2] = { 40, 30 };
    args.advances = advances;
    args.advanceCount = 2u;

    XgShellDrawOp ops[16];
    uint32_t points[32];
    uint32_t opCount = 0u;
    uint32_t pointCount = 0u;
    CHECK_EQ(XgI_ShellBuildMenuBarOps(&args, ops, 16u, &opCount, points, 32u, &pointCount), XG_OK);
    CHECK_EQ(opCount, 3u);  /* 背景 + 两个菜单文本 */
    CHECK_EQ(pointCount, 6u);  /* "文件" 2 个码点 + "Edit" 4 个码点 */

    CHECK_EQ(ops[0].kind, XG_SHELL_DRAW_FILL_RECT);
    CHECK_EQ(ops[1].kind, XG_SHELL_DRAW_TEXT_RUN);
    CHECK_EQ(ops[1].x, 0);
    CHECK_EQ(ops[1].w, 40);
    CHECK_EQ(ops[1].codePointCount, 2u);
    CHECK_EQ(points[0], 0x6587u);  /* 文 */
    CHECK_EQ(points[1], 0x4EF6u);  /* 件 */
    CHECK_EQ(ops[2].x, 40);
    CHECK_EQ(ops[2].firstCodePoint, 2u);
    CHECK_EQ(ops[2].codePointCount, 4u);
    CHECK_EQ(points[2], 'E');
}

XG_TEST(ShellDraw, MenuBarOpsRequireAdvancesFromTheCaller) {
    resetShell();
    XgMenu menu = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_Create(&menu), XG_OK);
    XgMenuItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "文件", &item), XG_OK);

    XgShellMenuBarArgs args;
    memset(&args, 0, sizeof(args));
    args.menu = menu;
    args.w = 400;
    args.h = 24;

    XgShellDrawOp ops[16];
    uint32_t points[32];
    uint32_t opCount = 0u;
    uint32_t pointCount = 0u;
    /* 本层没有字体引擎 ⇒ 度量必须由上层给（不猜、不近似） */
    CHECK_EQ(XgI_ShellBuildMenuBarOps(&args, ops, 16u, &opCount, points, 32u, &pointCount),
             XG_BAD_PARAM);

    const int32_t advances[1] = { 40 };
    args.advances = advances;
    args.advanceCount = 1u;
    CHECK_EQ(XgI_ShellBuildMenuBarOps(&args, ops, 16u, &opCount, points, 32u, &pointCount), XG_OK);
    CHECK_EQ(opCount, 2u);
}

XG_TEST(ShellDraw, MenuBarOpsRejectStaleMenu) {
    resetShell();
    XgMenu menu = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_Create(&menu), XG_OK);
    XgMenuItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "文件", &item), XG_OK);
    CHECK_EQ(XgMenu_Destroy(menu), XG_OK);

    XgShellMenuBarArgs args;
    memset(&args, 0, sizeof(args));
    args.menu = menu;
    args.w = 400;
    args.h = 24;
    const int32_t advances[1] = { 40 };
    args.advances = advances;
    args.advanceCount = 1u;

    XgShellDrawOp ops[16];
    uint32_t points[32];
    uint32_t opCount = 0u;
    uint32_t pointCount = 0u;
    CHECK_EQ(XgI_ShellBuildMenuBarOps(&args, ops, 16u, &opCount, points, 32u, &pointCount),
             XG_STALE_HANDLE);
}

/* ── 确定性 ───────────────────────────────────────────────────────────── */

XG_TEST(ShellDraw, DrawOpsAreByteIdenticalAcrossRuns) {
    resetShell();
    const XgWindow window = makeWindow(64u);
    const XgTitleBarLayout layout = makeLayout();
    CHECK_EQ(XgTitleBar_SetLayout(window, &layout), XG_OK);

    XgMenu menu = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_Create(&menu), XG_OK);
    XgMenuItem file = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "文件", &file), XG_OK);

    static const uint32_t kTitle[] = { 0x4EF6u, 0x6587u };
    XgShellTitleBarArgs barArgs = makeTitleBarArgs(window);
    barArgs.titleCodePoints = kTitle;
    barArgs.titleCodePointCount = 2u;
    barArgs.titleAdvance = 30;

    XgShellMenuBarArgs menuArgs;
    memset(&menuArgs, 0, sizeof(menuArgs));
    menuArgs.menu = menu;
    menuArgs.w = 400;
    menuArgs.h = 24;
    menuArgs.fontId = 3u;
    const int32_t advances[1] = { 40 };
    menuArgs.advances = advances;
    menuArgs.advanceCount = 1u;

    XgShellDrawOp opsA[32];
    XgShellDrawOp opsB[32];
    uint32_t pointsA[32];
    uint32_t pointsB[32];
    uint32_t opCountA = 0u;
    uint32_t opCountB = 0u;
    uint32_t pointCountA = 0u;
    uint32_t pointCountB = 0u;

    CHECK_EQ(XgI_ShellBuildTitleBarOps(&barArgs, opsA, 32u, &opCountA, pointsA, 32u,
                                       &pointCountA), XG_OK);
    CHECK_EQ(XgI_ShellBuildTitleBarOps(&barArgs, opsB, 32u, &opCountB, pointsB, 32u,
                                       &pointCountB), XG_OK);
    CHECK_EQ(opCountA, opCountB);
    CHECK_EQ(pointCountA, pointCountB);
    CHECK_EQ(memcmp(opsA, opsB, sizeof(XgShellDrawOp) * opCountA), 0);
    CHECK_EQ(memcmp(pointsA, pointsB, sizeof(uint32_t) * pointCountA), 0);

    CHECK_EQ(XgI_ShellBuildMenuBarOps(&menuArgs, opsA, 32u, &opCountA, pointsA, 32u,
                                      &pointCountA), XG_OK);
    CHECK_EQ(XgI_ShellBuildMenuBarOps(&menuArgs, opsB, 32u, &opCountB, pointsB, 32u,
                                      &pointCountB), XG_OK);
    CHECK_EQ(opCountA, opCountB);
    CHECK_EQ(memcmp(opsA, opsB, sizeof(XgShellDrawOp) * opCountA), 0);
    CHECK_EQ(memcmp(pointsA, pointsB, sizeof(uint32_t) * pointCountA), 0);
}
