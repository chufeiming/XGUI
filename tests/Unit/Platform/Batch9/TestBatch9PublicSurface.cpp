/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestBatch9PublicSurface.cpp
 *  模块:   tests（单元测试） / platform（L1 平台抽象）/ batch9（批次 9a 真调用）
 *  职责:   批次 9a 两条公共面 API（`XgPlatform_AskTheme` / `XgHiDpi_Bind`）的
 *          **真调用**行为断言（议题四的 `XG_ROLE_TABS_DEFAULT` 宏值由**契约组**
 *          `tests/Unit/TestHeaders.cpp` 钉 ⇒ 本文件不跨层引 Widget 头）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **契约钉子与行为钉子分工**：公共头的 ABI 契约（符号存在 / 签名逐字一致 /
 *      常量值）由 `tests/Unit/TestHeaders.cpp`（**契约组**）钉住；本文件钉
 *      **行为**——"薄转发**真的能用**"且"失败时返回**真实错误码**"。
 *
 *      **失败必须是真错误码，不是伪成功**：本批三条的内部实现**均已存在**
 *      ⇒ 公共面是**薄转发** ⇒ **不落** `XG_NOT_IMPLEMENTED` 桩 ⇒ 因此钉子
 *      **不能**写成"调用必失败"（那会与真实实现直接矛盾、且是假判据）；改为
 *      钉「**失败 ⇒ 精确错误码**」＋「**满足前置条件 ⇒ 必成功**」。
 *
 *      **平台实例是进程级的**：它由 `XgPlatform_Initialize` 建立、被
 *      `XgPlatform_Shutdown` 清除 ⇒ 用例之间**必须**自己复位（`resetPlatform`）
 *      ⇒ 否则"有无后端"这一前置会被别的用例改写 ⇒ 断言将不可复现。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（平台公共头）、core/status、core/handle
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 9a 公共面冻结的**真调用**行为测试：
 *                      无后端 ⇒ `XG_PLATFORM_NO_BACKEND`；空句柄 ⇒ `XG_BAD_PARAM`；
 *                      合法窗口 ＋ 合法 transform ⇒ `XG_OK` 且**读回**同一变换）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Platform/HiDpi.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Surface.h"
#include "XGUI/Platform/Theme.h"
#include "XGUI/Platform/Window.h"

namespace {

/* 复位平台实例（幂等）：用例之间**不共享**平台状态。 */
void resetPlatform() {
    XgPlatform_Shutdown();
}

/* 以默认选项初始化平台（自动选择后端；无 DISPLAY 时落到离屏后端）。 */
XgStatus startPlatform() {
    XgPlatform_Shutdown();
    XgPlatformOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(opts));
    opts.platformName = nullptr;
    opts.appName = "xgui-batch9-public-surface-test";
    return XgPlatform_Initialize(&opts);
}

/* 造一份合法的窗口描述（默认 640x480，标题为空）。 */
void makeWindowDesc(XgWindowDesc* desc) {
    memset(desc, 0, sizeof(*desc));
    desc->structSize = static_cast<int32_t>(sizeof(XgWindowDesc));
    desc->title = nullptr;
    desc->x = 10;
    desc->y = 20;
    desc->width = 640;
    desc->height = 480;
    desc->flags = 0u;
    desc->parent = XG_HANDLE_NULL;
    desc->surfaceFormat = XG_SURFACE_FORMAT_R8G8B8A8;
}

/* 句柄哨兵：用于检验"失败路径不写出参"（逐位比对，不是"值没变就算"）。 */
XgHandle handleSentinel() {
    return XgHandle_Make(0x5A5Au, 0x5Au, 0x5A5A5Au);
}

} // namespace

/* ── 议题一：无后端时的真实错误码（绝不伪成功） ───────────────────────────── */

XG_TEST(PlatformBatch9, AskThemeReportsNoBackendInsteadOfFakeSuccess) {
    /* 前置：**无后端**（显式复位，不依赖别的用例留下的进程级平台状态）。 */
    resetPlatform();

    XgHandle theme = handleSentinel();
    const XgStatus st = XgPlatform_AskTheme(&theme);

    /* ★ **绝不伪成功**：无后端时必须返回**真实的能力缺失码**
     *   `XG_PLATFORM_NO_BACKEND`，**不得**返回 `XG_OK`。 */
    CHECK_EQ(st, static_cast<long long>(XG_PLATFORM_NO_BACKEND));
    CHECK(!XG_SUCCEEDED(st));

    /* 失败不写出参（AGENTS §3.2）：哨兵逐位未被改写。 */
    CHECK_EQ(theme, handleSentinel());
}

XG_TEST(PlatformBatch9, AskThemeSucceedsAndYieldsUsableThemeHandle) {
    /* 前置：有后端（离屏后端恒可用 ⇒ 初始化必成功）。 */
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgHandle theme = XG_HANDLE_NULL;
    const XgStatus st = XgPlatform_AskTheme(&theme);

    /* 满足前置条件 ⇒ **必成功**（薄转发到既有真实实现，不是桩）。 */
    CHECK_EQ(st, static_cast<long long>(XG_OK));
    CHECK(theme != XG_HANDLE_NULL);

    /* ★ "**真能用**"（不是"返回一个空壳句柄"）：取得的句柄能被主题查询消费。 */
    XgPalette palette;
    memset(&palette, 0, sizeof(palette));
    CHECK_EQ(XgPlatformTheme_AskPalette(theme, &palette), static_cast<long long>(XG_OK));

    /* 负例：空出参 ⇒ **参数错误**（与"无后端"是不同的失败原因，不许混用）。 */
    CHECK_EQ(XgPlatform_AskTheme(nullptr), static_cast<long long>(XG_BAD_PARAM));

    resetPlatform();
}

/* ── 议题二：HiDPI 绑定的真实错误码与成功路径 ────────────────────────────── */

XG_TEST(PlatformBatch9, HiDpiBindRejectsInvalidParameters) {
    XgDeviceTransform transform;
    memset(&transform, 0, sizeof(transform));
    transform.scale = 2.0f;

    /* 空窗口 ⇒ 参数错误（**真实错误码**，不是伪成功）。 */
    CHECK_EQ(XgHiDpi_Bind(XG_HANDLE_NULL, &transform),
             static_cast<long long>(XG_BAD_PARAM));
    /* 空窗口 ＋ 空变换 ⇒ 同一码（参数校验在状态之前 ⇒ 与平台无关）。 */
    CHECK_EQ(XgHiDpi_Bind(XG_HANDLE_NULL, nullptr), static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(PlatformBatch9, HiDpiBindSucceedsAndBindingIsReadable) {
    /* 前置：有后端 ＋ 合法窗口。 */
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));
    CHECK(window != XG_HANDLE_NULL);

    XgDeviceTransform transform;
    memset(&transform, 0, sizeof(transform));
    transform.scale = 2.0f;
    transform.originX = 0.0f;
    transform.originY = 0.0f;
    transform.physicalWidth = 1280u;
    transform.physicalHeight = 960u;

    /* 满足前置条件（合法窗口 ＋ 合法 transform）⇒ **必成功**。 */
    CHECK_EQ(XgHiDpi_Bind(window, &transform), static_cast<long long>(XG_OK));

    /* ★ "**真能用**"：绑定后公共查询口能**读回同一份变换**
     *   （若实现只返回 XG_OK 而不落绑定 ⇒ 这里必红）。 */
    XgDeviceTransform readBack;
    memset(&readBack, 0, sizeof(readBack));
    CHECK_EQ(XgHiDpi_AskTransform(window, &readBack), static_cast<long long>(XG_OK));
    CHECK_NEAR(readBack.scale, 2.0f, 1e-6);
    CHECK_EQ(readBack.physicalWidth, 1280u);
    CHECK_EQ(readBack.physicalHeight, 960u);

    float scale = 0.0f;
    CHECK_EQ(XgHiDpi_AskScaleFactor(window, &scale), static_cast<long long>(XG_OK));
    CHECK_NEAR(scale, 2.0f, 1e-6);

    /* 负例：scale <= 0 ⇒ 参数错误，且**既有绑定不被改写**（失败不改状态）。 */
    XgDeviceTransform bad;
    memset(&bad, 0, sizeof(bad));
    bad.scale = 0.0f;
    CHECK_EQ(XgHiDpi_Bind(window, &bad), static_cast<long long>(XG_BAD_PARAM));
    XgDeviceTransform after;
    memset(&after, 0, sizeof(after));
    CHECK_EQ(XgHiDpi_AskTransform(window, &after), static_cast<long long>(XG_OK));
    CHECK_NEAR(after.scale, 2.0f, 1e-6);

    /* 负例：空变换指针 ⇒ 参数错误。 */
    CHECK_EQ(XgHiDpi_Bind(window, nullptr), static_cast<long long>(XG_BAD_PARAM));

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    resetPlatform();
}
