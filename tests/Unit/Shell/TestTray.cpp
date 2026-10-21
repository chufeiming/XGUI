/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestTray.cpp
 *  模块:   tests（单元测试） / shell/tray（系统托盘）
 *  职责:   Shell/Tray.h 6 个导出的正常/错误/跨线程路径与借用引用断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：include 了 `Shell/Internal/ShellBackend.h`，因而能
 *      注册一个**假托盘后端**，把"内核转发给后端"的调用变成可断言的事实
 *      （调用次数、传入的图标引用/提示文本/菜单句柄）。
 *
 *      **负例为何非空转**：每个负例都配同入口同形状的正例，并断言
 *      ① 正例确实触发了后端调用（记录计数 +1、参数正确），② 负例**没有**
 *      触发后端调用（计数不变）⇒ "参数没传下去"与"传下去了"是可区分的。
 *
 *      **借用引用不得悬垂**：托盘挂接菜单期间销毁菜单必须被拒（XG_IN_USE），
 *      先销毁托盘则放行——这是"所有权三态"里 borrowed 的强制点。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、shell/tray、shell/menu、
 *          shell/internal/shellbackend、shell/internal/shellstore
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：系统托盘测试）
 *============================================================================*/
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <thread>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Menu.h"
#include "XGUI/Shell/Tray.h"

namespace {

/* ── 假托盘后端（记录内核转发过来的调用） ─────────────────────────────── */
struct FakeTray {
    int32_t  createCount;
    int32_t  destroyCount;
    int32_t  setIconCount;
    int32_t  setTooltipCount;
    int32_t  setMenuCount;
    char     lastImageRef[128];
    char     lastTooltip[128];
    XgMenu   lastMenu;
    XgHandle lastCreatedIcon;
};

FakeTray gTray;

/// 假后端图标令牌（后端私有的"图标句柄"占位）。
int gFakeIconToken = 0;

void fakeReset() {
    memset(&gTray, 0, sizeof(gTray));
}

XgStatus fakeCreate(void* user, XgHandle icon, void** backendIcon) {
    (void)user;
    gTray.createCount += 1;
    gTray.lastCreatedIcon = icon;
    *backendIcon = &gFakeIconToken;
    return XG_OK;
}

void fakeDestroy(void* user, void* backendIcon) {
    (void)user;
    (void)backendIcon;
    gTray.destroyCount += 1;
}

XgStatus fakeSetIcon(void* user, void* backendIcon, const char* imageRef) {
    (void)user;
    (void)backendIcon;
    gTray.setIconCount += 1;
    if (imageRef != nullptr) {
        (void)snprintf(gTray.lastImageRef, sizeof(gTray.lastImageRef), "%s", imageRef);
    }
    return XG_OK;
}

XgStatus fakeSetTooltip(void* user, void* backendIcon, const char* tooltip) {
    (void)user;
    (void)backendIcon;
    gTray.setTooltipCount += 1;
    if (tooltip != nullptr) {
        (void)snprintf(gTray.lastTooltip, sizeof(gTray.lastTooltip), "%s", tooltip);
    }
    return XG_OK;
}

XgStatus fakeSetMenu(void* user, void* backendIcon, XgMenu menu) {
    (void)user;
    (void)backendIcon;
    gTray.setMenuCount += 1;
    gTray.lastMenu = menu;
    return XG_OK;
}

const XgShellTrayBackend kFakeBackend = {
    fakeCreate, fakeDestroy, fakeSetIcon, fakeSetTooltip, fakeSetMenu
};

/// 复位 L8 进程级状态（用例之间必须隔离）。
void resetShell() {
    XgI_Shell_ResetAll();
    fakeReset();
}

/// 注册假后端。
void installFakeBackend() {
    XgI_Shell_SetTrayBackend(&kFakeBackend, nullptr);
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(ShellTray, AskSupportedReflectsBackendPresence) {
    resetShell();
    bool supported = true;
    CHECK_EQ(XgTray_AskSupported(&supported), XG_OK);
    CHECK(!supported);  /* 无后端 ⇒ 不可用 */

    installFakeBackend();
    CHECK_EQ(XgTray_AskSupported(&supported), XG_OK);
    CHECK(supported);  /* 有后端 ⇒ 可用 */
    CHECK_EQ(XgTray_AskSupported(nullptr), XG_BAD_PARAM);
}

XG_TEST(ShellTray, CreateProducesIconAndCallsBackend) {
    resetShell();
    installFakeBackend();

    XgTrayIcon icon = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&icon), XG_OK);
    CHECK(icon != XG_HANDLE_NULL);
    CHECK_EQ(gTray.createCount, 1);
    CHECK(gTray.lastCreatedIcon == icon);
}

XG_TEST(ShellTray, SetIconForwardsToBackend) {
    resetShell();
    installFakeBackend();
    XgTrayIcon icon = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&icon), XG_OK);

    CHECK_EQ(XgTray_SetIcon(icon, "app.png"), XG_OK);
    CHECK_EQ(gTray.setIconCount, 1);
    CHECK(strcmp(gTray.lastImageRef, "app.png") == 0);
}

XG_TEST(ShellTray, SetTooltipForwardsToBackend) {
    resetShell();
    installFakeBackend();
    XgTrayIcon icon = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&icon), XG_OK);

    CHECK_EQ(XgTray_SetTooltip(icon, "运行中"), XG_OK);
    CHECK_EQ(gTray.setTooltipCount, 1);
    CHECK(strcmp(gTray.lastTooltip, "运行中") == 0);
}

XG_TEST(ShellTray, SetMenuAttachesBorrowedMenu) {
    resetShell();
    installFakeBackend();
    XgTrayIcon icon = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&icon), XG_OK);

    XgMenu menu = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_Create(&menu), XG_OK);
    CHECK_EQ(XgTray_SetMenu(icon, menu), XG_OK);
    CHECK_EQ(gTray.setMenuCount, 1);
    CHECK(gTray.lastMenu == menu);
}

XG_TEST(ShellTray, BorrowedMenuCannotBeDestroyedBeforeTray) {
    resetShell();
    installFakeBackend();
    XgTrayIcon icon = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&icon), XG_OK);

    XgMenu menu = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_Create(&menu), XG_OK);
    CHECK_EQ(XgTray_SetMenu(icon, menu), XG_OK);

    /* 借用引用期间销毁菜单 ⇒ 响亮失败，不留悬垂引用 */
    CHECK_EQ(XgMenu_Destroy(menu), XG_IN_USE);
    CHECK_EQ(XgTray_SetMenu(icon, menu), XG_OK);  /* 菜单仍然有效 */

    /* 先销毁托盘 ⇒ 菜单可销毁 */
    CHECK_EQ(XgTray_Destroy(icon), XG_OK);
    CHECK_EQ(XgMenu_Destroy(menu), XG_OK);
}

XG_TEST(ShellTray, DestroyCallsBackendAndInvalidatesHandle) {
    resetShell();
    installFakeBackend();
    XgTrayIcon icon = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&icon), XG_OK);

    CHECK_EQ(XgTray_Destroy(icon), XG_OK);
    CHECK_EQ(gTray.destroyCount, 1);
    CHECK_EQ(XgTray_SetIcon(icon, "app.png"), XG_STALE_HANDLE);
    CHECK_EQ(XgTray_Destroy(icon), XG_STALE_HANDLE);
}

/* ── 错误路径 ─────────────────────────────────────────────────────────── */

XG_TEST(ShellTray, CreateWithoutBackendIsUnsupported) {
    resetShell();
    XgTrayIcon icon = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&icon), XG_UNSUPPORTED);
    CHECK(icon == XG_HANDLE_NULL);  /* 失败不写出参 */
    CHECK_EQ(gTray.createCount, 0);
}

XG_TEST(ShellTray, SetIconRejectsNullAndOverlongReference) {
    resetShell();
    installFakeBackend();
    XgTrayIcon icon = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&icon), XG_OK);

    CHECK_EQ(XgTray_SetIcon(icon, nullptr), XG_BAD_PARAM);
    CHECK_EQ(gTray.setIconCount, 0);  /* 负例没有触达后端 */

    char longRef[2048];
    memset(longRef, 'a', sizeof(longRef) - 1u);
    longRef[sizeof(longRef) - 1u] = '\0';
    CHECK_EQ(XgTray_SetIcon(icon, longRef), XG_RANGE);
    CHECK_EQ(gTray.setIconCount, 0);

    /* 正例：合法引用确实被转发 */
    CHECK_EQ(XgTray_SetIcon(icon, "ok.png"), XG_OK);
    CHECK_EQ(gTray.setIconCount, 1);
}

XG_TEST(ShellTray, SetTooltipRejectsOverlongText) {
    resetShell();
    installFakeBackend();
    XgTrayIcon icon = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&icon), XG_OK);

    char longText[2048];
    memset(longText, 'b', sizeof(longText) - 1u);
    longText[sizeof(longText) - 1u] = '\0';
    CHECK_EQ(XgTray_SetTooltip(icon, longText), XG_RANGE);
    CHECK_EQ(gTray.setTooltipCount, 0);

    CHECK_EQ(XgTray_SetTooltip(icon, "ok"), XG_OK);
    CHECK_EQ(gTray.setTooltipCount, 1);
}

XG_TEST(ShellTray, SetMenuRejectsInvalidMenu) {
    resetShell();
    installFakeBackend();
    XgTrayIcon icon = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&icon), XG_OK);

    CHECK_EQ(XgTray_SetMenu(icon, XG_HANDLE_NULL), XG_BAD_PARAM);
    CHECK_EQ(gTray.setMenuCount, 0);

    XgMenu menu = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_Create(&menu), XG_OK);
    CHECK_EQ(XgTray_SetMenu(icon, menu), XG_OK);
    CHECK_EQ(gTray.setMenuCount, 1);
}

XG_TEST(ShellTray, StaleIconHandleIsRejected) {
    resetShell();
    installFakeBackend();
    XgTrayIcon icon = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&icon), XG_OK);
    CHECK_EQ(XgTray_Destroy(icon), XG_OK);

    CHECK_EQ(XgTray_SetIcon(icon, "app.png"), XG_STALE_HANDLE);
    CHECK_EQ(XgTray_SetTooltip(icon, "tip"), XG_STALE_HANDLE);
    CHECK_EQ(gTray.setIconCount, 0);
    CHECK_EQ(gTray.setTooltipCount, 0);
}

XG_TEST(ShellTray, CrossThreadAccessIsRejected) {
    resetShell();
    installFakeBackend();
    XgTrayIcon icon = XG_HANDLE_NULL;
    CHECK_EQ(XgTray_Create(&icon), XG_OK);

    XgStatus crossStatus = XG_OK;
    std::thread worker([&]() {
        crossStatus = XgTray_SetTooltip(icon, "其它线程");
    });
    worker.join();
    CHECK_EQ(crossStatus, XG_WRONG_THREAD);
    CHECK_EQ(gTray.setTooltipCount, 0);
}
