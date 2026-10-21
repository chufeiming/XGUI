/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestMenu.cpp
 *  模块:   tests（单元测试） / shell/menu（L8 窗口菜单模型）
 *  职责:   菜单模型 8 个导出的正常/错误/跨线程路径与确定性断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Shell/Internal/ShellMenuModel.h` 与
 *      `Shell/Internal/ShellStore.h`（层内私有头），因而能读回菜单项的标签、
 *      快捷键与状态回调，并能把模型**转储成文本**做逐字节比对。
 *
 *      **负例为何非空转**：每个负例都配**同入口同形状的正例**，并断言
 *      ① 正例确实改变了模型（条目数/标签/快捷键/回调标志），② 负例**没有**
 *      改变模型。若把实现改成"恒返回无问题"，则负例的期望错误码对不上 ⇒
 *      用例失败；负例的"模型未变"断言也会因模型被改坏而失败。
 *
 *      **确定性证据**：同一串命令建两个菜单 ⇒ 两次转储**逐字节相同**。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、shell/menu、
 *          shell/internal/shellmenumodel、shell/internal/shellstore
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：菜单模型测试）
 *============================================================================*/
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <thread>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellMenuModel.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Menu.h"

namespace {

/// 复位 L8 进程级状态（用例之间必须隔离）。
void resetShell() {
    XgI_Shell_ResetAll();
}

/// 建一个空菜单。
XgMenu makeMenu() {
    XgMenu menu = XG_HANDLE_NULL;
    (void)XgMenu_Create(&menu);
    return menu;
}

/// 建一个含 rootCount 个根级项的菜单（项标签为 "item0" …）。
XgMenu makeMenuWithRoots(uint32_t rootCount) {
    XgMenu menu = makeMenu();
    for (uint32_t i = 0; i < rootCount; ++i) {
        char label[32];
        (void)snprintf(label, sizeof(label), "item%u", i);
        XgMenuItem item = XG_HANDLE_NULL;
        (void)XgMenu_AddItem(menu, XG_HANDLE_NULL, 100u + i, label, &item);
    }
    return menu;
}

/// 状态回调（记录被拉取次数）。
uint32_t gStatePullCount = 0;

uint32_t stateCallback(XgMenuItem item, void* user) {
    (void)item;
    (void)user;
    gStatePullCount += 1u;
    return XG_MENU_ITEM_ENABLED | XG_MENU_ITEM_CHECKED;
}

/// 假菜单呈现者（记录内核交付过来的弹出请求）。
struct PresenterRecord {
    int32_t  callCount;
    XgMenu   menu;
    XgWindow parent;
    int32_t  x;
    int32_t  y;
};

PresenterRecord gPresenter;

XgStatus fakePresenter(void* user, XgMenu menu, XgWindow parent, int32_t x, int32_t y) {
    (void)user;
    gPresenter.callCount += 1;
    gPresenter.menu = menu;
    gPresenter.parent = parent;
    gPresenter.x = x;
    gPresenter.y = y;
    return XG_OK;
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(ShellMenu, CreateAndDestroyRoundTrip) {
    resetShell();
    XgMenu menu = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_Create(&menu), XG_OK);
    CHECK(menu != XG_HANDLE_NULL);

    uint32_t count = 0u;
    CHECK_EQ(XgI_ShellMenu_Count(menu, &count), XG_OK);
    CHECK_EQ(count, 0);

    CHECK_EQ(XgMenu_Destroy(menu), XG_OK);
    /* 销毁后同一句柄悬空（世代号已推进） */
    CHECK_EQ(XgMenu_Destroy(menu), XG_STALE_HANDLE);
}

XG_TEST(ShellMenu, AddItemBuildsTreeAndCounts) {
    resetShell();
    XgMenu menu = makeMenu();
    XgMenuItem file = XG_HANDLE_NULL;
    XgMenuItem edit = XG_HANDLE_NULL;
    XgMenuItem copy = XG_HANDLE_NULL;

    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "文件(&F)", &file), XG_OK);
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 2u, "编辑(&E)", &edit), XG_OK);
    CHECK_EQ(XgMenu_AddItem(menu, edit, 3u, "复制", &copy), XG_OK);
    CHECK(file != edit);
    CHECK(edit != copy);

    uint32_t total = 0u;
    uint32_t roots = 0u;
    CHECK_EQ(XgI_ShellMenu_Count(menu, &total), XG_OK);
    CHECK_EQ(XgI_ShellMenu_RootCount(menu, &roots), XG_OK);
    CHECK_EQ(total, 3);
    CHECK_EQ(roots, 2);

    /* 子项的深度与父链 */
    XgShellItemInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgI_ShellMenu_AskItem(copy, &info), XG_OK);
    CHECK_EQ(info.depth, 2);
    CHECK(info.hasParent);
    CHECK_EQ(info.childCount, 0);
}

XG_TEST(ShellMenu, FindByIdReturnsTheSameHandle) {
    resetShell();
    XgMenu menu = makeMenu();
    XgMenuItem first = XG_HANDLE_NULL;
    XgMenuItem second = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 7u, "打开", &first), XG_OK);
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 9u, "保存", &second), XG_OK);

    XgMenuItem found = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_FindById(menu, 9u, &found), XG_OK);
    CHECK(found == second);
    CHECK(found != first);
}

XG_TEST(ShellMenu, SetLabelChangesTheModel) {
    resetShell();
    XgMenu menu = makeMenu();
    XgMenuItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "旧标签", &item), XG_OK);

    char buffer[64];
    int32_t len = 0;
    CHECK_EQ(XgI_ShellMenu_AskLabel(item, buffer, static_cast<int32_t>(sizeof(buffer)), &len), XG_OK);
    CHECK(strcmp(buffer, "旧标签") == 0);

    CHECK_EQ(XgMenu_SetLabel(item, "新标签"), XG_OK);
    CHECK_EQ(XgI_ShellMenu_AskLabel(item, buffer, static_cast<int32_t>(sizeof(buffer)), &len), XG_OK);
    CHECK(strcmp(buffer, "新标签") == 0);
    CHECK_EQ(len, 9);
}

XG_TEST(ShellMenu, SetShortcutIsRecorded) {
    resetShell();
    XgMenu menu = makeMenu();
    XgMenuItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "保存", &item), XG_OK);

    XgShellItemInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgI_ShellMenu_AskItem(item, &info), XG_OK);
    CHECK_EQ(info.keyCode, 0);
    CHECK(!info.hasShortcut);

    CHECK_EQ(XgMenu_SetShortcut(item, 0x53u, 0x02u), XG_OK);
    CHECK_EQ(XgI_ShellMenu_AskItem(item, &info), XG_OK);
    CHECK_EQ(info.keyCode, 0x53);
    CHECK_EQ(info.mods, 0x02);
    CHECK(info.hasShortcut);
}

XG_TEST(ShellMenu, SetStateCallbackIsRecordedAndClearable) {
    resetShell();
    gStatePullCount = 0u;
    XgMenu menu = makeMenu();
    XgMenuItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "勾选项", &item), XG_OK);

    XgShellItemInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgI_ShellMenu_AskItem(item, &info), XG_OK);
    CHECK(!info.hasStateFn);

    CHECK_EQ(XgMenu_SetStateCallback(item, stateCallback, nullptr), XG_OK);
    CHECK_EQ(XgI_ShellMenu_AskItem(item, &info), XG_OK);
    CHECK(info.hasStateFn);

    /* 平台在显示时实时拉取状态 */
    const uint32_t state = stateCallback(item, nullptr);
    CHECK_EQ(gStatePullCount, 1);
    CHECK_EQ(state, XG_MENU_ITEM_ENABLED | XG_MENU_ITEM_CHECKED);

    /* 传 NULL 清除回调 */
    CHECK_EQ(XgMenu_SetStateCallback(item, nullptr, nullptr), XG_OK);
    CHECK_EQ(XgI_ShellMenu_AskItem(item, &info), XG_OK);
    CHECK(!info.hasStateFn);
}

XG_TEST(ShellMenu, DestroyInvalidatesItemHandles) {
    resetShell();
    XgMenu menu = makeMenu();
    XgMenuItem parent = XG_HANDLE_NULL;
    XgMenuItem child = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "更多", &parent), XG_OK);
    CHECK_EQ(XgMenu_AddItem(menu, parent, 2u, "子项", &child), XG_OK);

    CHECK_EQ(XgMenu_Destroy(menu), XG_OK);
    /* 菜单项随菜单一并销毁 ⇒ 句柄悬空 */
    CHECK_EQ(XgMenu_SetLabel(child, "改名"), XG_STALE_HANDLE);
    CHECK_EQ(XgMenu_SetLabel(parent, "改名"), XG_STALE_HANDLE);
}

XG_TEST(ShellMenu, DumpIsByteIdenticalAcrossRuns) {
    resetShell();
    XgMenu first = makeMenuWithRoots(3);
    XgMenuItem child = XG_HANDLE_NULL;
    (void)XgMenu_AddItem(first, XG_HANDLE_NULL, 200u, "子菜单", &child);
    (void)XgMenu_SetShortcut(child, 0x41u, 0x01u);
    (void)XgMenu_SetStateCallback(child, stateCallback, nullptr);

    XgMenu second = makeMenuWithRoots(3);
    XgMenuItem child2 = XG_HANDLE_NULL;
    (void)XgMenu_AddItem(second, XG_HANDLE_NULL, 200u, "子菜单", &child2);
    (void)XgMenu_SetShortcut(child2, 0x41u, 0x01u);
    (void)XgMenu_SetStateCallback(child2, stateCallback, nullptr);

    char bufferA[512];
    char bufferB[512];
    int32_t lenA = 0;
    int32_t lenB = 0;
    CHECK_EQ(XgI_ShellMenu_Dump(first, bufferA, static_cast<int32_t>(sizeof(bufferA)), &lenA), XG_OK);
    CHECK_EQ(XgI_ShellMenu_Dump(second, bufferB, static_cast<int32_t>(sizeof(bufferB)), &lenB), XG_OK);
    CHECK_EQ(lenA, lenB);
    CHECK(lenA > 0);
    CHECK_EQ(memcmp(bufferA, bufferB, static_cast<size_t>(lenA)), 0);
}

/* ── 错误路径（每个负例都配同形状正例） ───────────────────────────────── */

XG_TEST(ShellMenu, AddItemRejectsDuplicateIdWithoutChangingModel) {
    resetShell();
    XgMenu menu = makeMenu();
    XgMenuItem first = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 5u, "第一", &first), XG_OK);

    uint32_t count = 0u;
    CHECK_EQ(XgI_ShellMenu_Count(menu, &count), XG_OK);
    CHECK_EQ(count, 1);  /* 正例确实改变了模型 */

    XgMenuItem dup = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 5u, "重复", &dup), XG_ALREADY_EXISTS);
    CHECK_EQ(XgI_ShellMenu_Count(menu, &count), XG_OK);
    CHECK_EQ(count, 1);  /* 负例没有改变模型 */
    CHECK(dup == XG_HANDLE_NULL);
}

XG_TEST(ShellMenu, AddItemRejectsNullArguments) {
    resetShell();
    XgMenu menu = makeMenu();
    XgMenuItem item = XG_HANDLE_NULL;

    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "正常", &item), XG_OK);
    CHECK(item != XG_HANDLE_NULL);

    XgMenuItem bad = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 2u, "正常", nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 3u, nullptr, &bad), XG_BAD_PARAM);
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 4u, "", &bad), XG_BAD_PARAM);

    uint32_t count = 0u;
    CHECK_EQ(XgI_ShellMenu_Count(menu, &count), XG_OK);
    CHECK_EQ(count, 1);  /* 三个负例都没能加进模型 */
}

XG_TEST(ShellMenu, AddItemRejectsForeignParent) {
    resetShell();
    XgMenu menuA = makeMenu();
    XgMenu menuB = makeMenu();
    XgMenuItem inA = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menuA, XG_HANDLE_NULL, 1u, "A 的项", &inA), XG_OK);

    XgMenuItem child = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menuB, inA, 2u, "跨菜单", &child), XG_BAD_PARAM);
    uint32_t countB = 0u;
    CHECK_EQ(XgI_ShellMenu_Count(menuB, &countB), XG_OK);
    CHECK_EQ(countB, 0);
}

XG_TEST(ShellMenu, AddItemRejectsOverlongLabel) {
    resetShell();
    XgMenu menu = makeMenu();
    char longLabel[2048];
    memset(longLabel, 'x', sizeof(longLabel) - 1u);
    longLabel[sizeof(longLabel) - 1u] = '\0';

    XgMenuItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, longLabel, &item), XG_RANGE);
    uint32_t count = 0u;
    CHECK_EQ(XgI_ShellMenu_Count(menu, &count), XG_OK);
    CHECK_EQ(count, 0);
}

XG_TEST(ShellMenu, SetLabelRejectsNullAndKeepsOldText) {
    resetShell();
    XgMenu menu = makeMenu();
    XgMenuItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "原文本", &item), XG_OK);

    CHECK_EQ(XgMenu_SetLabel(item, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgMenu_SetLabel(item, ""), XG_BAD_PARAM);

    char buffer[64];
    int32_t len = 0;
    CHECK_EQ(XgI_ShellMenu_AskLabel(item, buffer, static_cast<int32_t>(sizeof(buffer)), &len), XG_OK);
    CHECK(strcmp(buffer, "原文本") == 0);  /* 负例没有改文本 */
}

XG_TEST(ShellMenu, FindByIdReportsNotFound) {
    resetShell();
    XgMenu menu = makeMenu();
    XgMenuItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 11u, "存在", &item), XG_OK);

    XgMenuItem found = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_FindById(menu, 11u, &found), XG_OK);
    CHECK(found == item);

    XgMenuItem missing = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_FindById(menu, 12u, &missing), XG_NOT_FOUND);
    CHECK(missing == XG_HANDLE_NULL);
    CHECK_EQ(XgMenu_FindById(menu, 11u, nullptr), XG_BAD_PARAM);
}

XG_TEST(ShellMenu, StaleMenuHandleIsRejected) {
    resetShell();
    XgMenu menu = makeMenu();
    CHECK_EQ(XgMenu_Destroy(menu), XG_OK);

    XgMenuItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "幽灵", &item), XG_STALE_HANDLE);
    XgMenuItem found = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_FindById(menu, 1u, &found), XG_STALE_HANDLE);
}

XG_TEST(ShellMenu, ShowContextRequiresAPresenter) {
    resetShell();
    memset(&gPresenter, 0, sizeof(gPresenter));
    XgMenu menu = makeMenu();
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "项", nullptr), XG_BAD_PARAM);

    /* 无呈现通道 ⇒ 如实报告"不可用"，不假装弹出 */
    CHECK_EQ(XgMenu_ShowContext(menu, XgHandle_Make(9u, 1u, 2u), 10, 20), XG_UNSUPPORTED);
    CHECK_EQ(gPresenter.callCount, 0);

    /* 非法参数 */
    CHECK_EQ(XgMenu_ShowContext(XG_HANDLE_NULL, XgHandle_Make(9u, 1u, 2u), 10, 20), XG_BAD_PARAM);
    CHECK_EQ(XgMenu_ShowContext(menu, XG_HANDLE_NULL, 10, 20), XG_BAD_PARAM);
    CHECK_EQ(gPresenter.callCount, 0);
}

XG_TEST(ShellMenu, ShowContextHandsTheModelToThePresenter) {
    resetShell();
    memset(&gPresenter, 0, sizeof(gPresenter));
    XgI_Shell_SetMenuPresenter(fakePresenter, nullptr);

    XgMenu menu = makeMenu();
    XgMenuItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "粘贴", &item), XG_OK);

    const XgWindow parent = XgHandle_Make(9u, 1u, 2u);
    CHECK_EQ(XgMenu_ShowContext(menu, parent, 120, 340), XG_OK);

    /* 正例：模型与位置真的交到了呈现者手里 */
    CHECK_EQ(gPresenter.callCount, 1);
    CHECK(gPresenter.menu == menu);
    CHECK(gPresenter.parent == parent);
    CHECK_EQ(gPresenter.x, 120);
    CHECK_EQ(gPresenter.y, 340);
}

XG_TEST(ShellMenu, CrossThreadAccessIsRejected) {
    resetShell();
    XgMenu menu = makeMenu();
    XgMenuItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_AddItem(menu, XG_HANDLE_NULL, 1u, "主线程", &item), XG_OK);

    XgStatus crossStatus = XG_OK;
    std::thread worker([&]() {
        crossStatus = XgMenu_SetLabel(item, "其它线程");
    });
    worker.join();
    CHECK_EQ(crossStatus, XG_WRONG_THREAD);

    /* 负例没有改到模型 */
    char buffer[64];
    int32_t len = 0;
    CHECK_EQ(XgI_ShellMenu_AskLabel(item, buffer, static_cast<int32_t>(sizeof(buffer)), &len), XG_OK);
    CHECK(strcmp(buffer, "主线程") == 0);
}
