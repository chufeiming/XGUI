/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestNotify.cpp
 *  模块:   tests（单元测试） / shell/notify（系统通知）
 *  职责:   Shell/Notify.h 2 个导出的正常/错误路径与"送达 vs 未送达"断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：include 了 `Shell/Internal/ShellBackend.h`，因而能
 *      注册一个**假通知后端**，把"内核提交给后端"变成可断言的事实。
 *
 *      **负例为何非空转**：每个负例都配同入口同形状的正例，并断言
 *      ① 正例确实提交给了后端（计数 +1、级别/标题/正文逐字段核对），
 *      ② 负例**没有**提交（计数不变）⇒ "参数被拦下"与"参数被转发"可区分。
 *
 *      **正文长度闸门**：正文可能来自远端数据 ⇒ 超 XG_NOTIFY_MAX_TEXT 必须
 *      报 XG_RANGE 且**不截断**（截断会让告警内容失真）。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、shell/notify、shell/menu、
 *          shell/internal/shellbackend、shell/internal/shellstore
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：系统通知测试）
 *============================================================================*/
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/NoSanitizeEnum.h"
#include "Framework/Runner.h"

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Menu.h"
#include "XGUI/Shell/Notify.h"

namespace {

/* ── 假通知后端（记录内核提交过来的通知） ─────────────────────────────── */
struct FakeNotify {
    int32_t     sendCount;
    XgNotifyLevel lastLevel;
    char        lastTitle[128];
    char        lastBody[1200];
    XgHandle    lastApp;
};

FakeNotify gNotify;

void fakeReset() {
    memset(&gNotify, 0, sizeof(gNotify));
}

XgStatus fakeSend(void* user, XgHandle app, XgNotifyLevel level,
                  const char* title, const char* body) {
    (void)user;
    gNotify.sendCount += 1;
    gNotify.lastApp = app;
    gNotify.lastLevel = level;
    if (title != nullptr) {
        (void)snprintf(gNotify.lastTitle, sizeof(gNotify.lastTitle), "%s", title);
    }
    if (body != nullptr) {
        (void)snprintf(gNotify.lastBody, sizeof(gNotify.lastBody), "%s", body);
    }
    return XG_OK;
}

const XgShellNotifyBackend kFakeBackend = { fakeSend };

/// 复位 L8 进程级状态（用例之间必须隔离）。
void resetShell() {
    XgI_Shell_ResetAll();
    fakeReset();
}

/// 造一个应用实例句柄（L9 尚未实现 ⇒ 句柄是不透明令牌）。
XgApplication makeApp(uint32_t token) {
    return XgHandle_Make(token, 1u, 4u);
}

/// 造一个**越界**的通知级别并调用发送入口（**必须整体 no_sanitize**）。
///
/// ⚠ 越界枚举值按 C++ 标准就是 UB，UBSan 的 enum 检查会报"load of value 9,
///   which is not a valid value for type"——而本用例要验证的恰恰是"越界的级别
///   必须被拒"⇒ 这个 UB 是**被测行为本身**，不是缺陷。故把产生与传递该值的
///   代码整体排除出 UBSan（先例：`tests/Unit/Widget/TestScroll.cpp`）。
XGUI_TEST_NO_SANITIZE_ENUM
XgStatus sendInvalidLevel(XgApplication app) {
    /* 造一个越界的级别值（按位复制，绕开编译期的枚举范围检查） */
    XgNotifyLevel invalid = XG_NOTIFY_INFO;
    const unsigned char raw = 9u;
    memcpy(&invalid, &raw, sizeof(raw));
    return XgNotify_Send(app, invalid, "标题", "正文");
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(ShellNotify, AskSupportedReflectsBackendPresence) {
    resetShell();
    bool supported = true;
    CHECK_EQ(XgNotify_AskSupported(&supported), XG_OK);
    CHECK(!supported);

    XgI_Shell_SetNotifyBackend(&kFakeBackend, nullptr);
    CHECK_EQ(XgNotify_AskSupported(&supported), XG_OK);
    CHECK(supported);
    CHECK_EQ(XgNotify_AskSupported(nullptr), XG_BAD_PARAM);
}

XG_TEST(ShellNotify, SendForwardsEveryFieldToBackend) {
    resetShell();
    XgI_Shell_SetNotifyBackend(&kFakeBackend, nullptr);

    const XgApplication app = makeApp(5u);
    CHECK_EQ(XgNotify_Send(app, XG_NOTIFY_WARNING, "磁盘将满", "剩余 3%"), XG_OK);
    CHECK_EQ(gNotify.sendCount, 1);
    CHECK(gNotify.lastApp == app);
    CHECK_EQ(gNotify.lastLevel, XG_NOTIFY_WARNING);
    CHECK(strcmp(gNotify.lastTitle, "磁盘将满") == 0);
    CHECK(strcmp(gNotify.lastBody, "剩余 3%") == 0);
}

/* ── 错误路径 ─────────────────────────────────────────────────────────── */

XG_TEST(ShellNotify, SendWithoutBackendIsUnsupported) {
    resetShell();
    const XgApplication app = makeApp(6u);
    CHECK_EQ(XgNotify_Send(app, XG_NOTIFY_INFO, "标题", "正文"), XG_UNSUPPORTED);
    CHECK_EQ(gNotify.sendCount, 0);
}

XG_TEST(ShellNotify, SendRejectsNullTitle) {
    resetShell();
    XgI_Shell_SetNotifyBackend(&kFakeBackend, nullptr);

    const XgApplication app = makeApp(7u);
    CHECK_EQ(XgNotify_Send(app, XG_NOTIFY_INFO, nullptr, "正文"), XG_BAD_PARAM);
    CHECK_EQ(XgNotify_Send(app, XG_NOTIFY_INFO, "", "正文"), XG_BAD_PARAM);
    CHECK_EQ(gNotify.sendCount, 0);

    /* 正例：合法标题确实提交了 */
    CHECK_EQ(XgNotify_Send(app, XG_NOTIFY_INFO, "标题", "正文"), XG_OK);
    CHECK_EQ(gNotify.sendCount, 1);
}

XG_TEST(ShellNotify, SendRejectsOverlongBodyWithoutTruncating) {
    resetShell();
    XgI_Shell_SetNotifyBackend(&kFakeBackend, nullptr);

    const XgApplication app = makeApp(8u);
    char body[XG_NOTIFY_MAX_TEXT + 16u];
    memset(body, 'x', sizeof(body) - 1u);
    body[sizeof(body) - 1u] = '\0';

    CHECK_EQ(XgNotify_Send(app, XG_NOTIFY_INFO, "标题", body), XG_RANGE);
    CHECK_EQ(gNotify.sendCount, 0);

    /* 正好等于上限 ⇒ 放行（闸门在边界上不误伤） */
    char exact[XG_NOTIFY_MAX_TEXT + 1u];
    memset(exact, 'y', sizeof(exact) - 1u);
    exact[sizeof(exact) - 1u] = '\0';
    CHECK_EQ(XgNotify_Send(app, XG_NOTIFY_INFO, "标题", exact), XG_OK);
    CHECK_EQ(gNotify.sendCount, 1);
}

XG_TEST(ShellNotify, SendRejectsInvalidLevel) {
    resetShell();
    XgI_Shell_SetNotifyBackend(&kFakeBackend, nullptr);

    const XgApplication app = makeApp(9u);
    /* 越界的级别值 ⇒ 被拒（造值与传递都在 no_sanitize 的辅助函数里） */
    CHECK_EQ(sendInvalidLevel(app), XG_RANGE);
    CHECK_EQ(gNotify.sendCount, 0);

    CHECK_EQ(XgNotify_Send(app, XG_NOTIFY_CRITICAL, "标题", "正文"), XG_OK);
    CHECK_EQ(gNotify.sendCount, 1);
    CHECK_EQ(gNotify.lastLevel, XG_NOTIFY_CRITICAL);
}

XG_TEST(ShellNotify, SendRejectsInvalidApplicationHandle) {
    resetShell();
    XgI_Shell_SetNotifyBackend(&kFakeBackend, nullptr);

    CHECK_EQ(XgNotify_Send(XG_HANDLE_NULL, XG_NOTIFY_INFO, "标题", "正文"), XG_BAD_PARAM);
    CHECK_EQ(gNotify.sendCount, 0);

    /* L8 自有对象（菜单）不是应用实例 */
    XgMenu menu = XG_HANDLE_NULL;
    CHECK_EQ(XgMenu_Create(&menu), XG_OK);
    CHECK_EQ(XgNotify_Send(menu, XG_NOTIFY_INFO, "标题", "正文"), XG_BAD_PARAM);
    CHECK_EQ(gNotify.sendCount, 0);
    CHECK_EQ(XgMenu_Destroy(menu), XG_OK);
}
