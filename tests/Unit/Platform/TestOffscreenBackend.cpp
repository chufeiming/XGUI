/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestOffscreenBackend.cpp
 *  模块:   tests（单元测试） / platform（L1 平台抽象） / backend（离屏后端）
 *  职责:   离屏后端的单元测试（能力位诚实性、窗口侧实现、pumpEvents 的 L1→L5 边界）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是"L1 ↔ L5 边界"的证据**：离屏后端产生的**平台原始事件**必须
 *      **沿注入口进入 L5 的事件队列**，而**不是**由平台层自己造 `XgEvent`。
 *      两条用例正反夹逼这条边界：
 *        · **有注入口** ⇒ 原始事件进 L5 队列（计数 +1，类型/目标/尺寸都对得上）；
 *        · **无注入口** ⇒ L5 队列计数**不变**（平台层没有偷偷造事件），且
 *          `pumpEvents` 报告"送达 0 条"（**不**假装已处理）。
 *      **能力位诚实性双向断言**：离屏后端**没有**真实窗口 ⇒ **不得**发布
 *      `XG_PLATFORM_CAP_WINDOW_NATIVE`；但它**能**做多窗口与程序化 resize ⇒
 *      这两位**必须**发布——少报与虚报同样是错的（04 篇 §3.1）。
 *      **公共 API 的后端接线必须可证**：窗口创建后内核里必须**真的有**平台侧
 *      对象（离屏绘制目标），且改尺寸后绘制目标**被重建**（指针变、内容清零）
 *      ——这两条只有"公共 API 真的走了后端"才可能成立。
 *
 *      **负例必须非空转**：每条负例都配同入口、同形状的正例，并断言"状态真的
 *      变了"（错误码不同 / 出参未被写 / 队列计数不变）。
 *      **注入口的两种"不收"必须分开**：**无人注册**（事件留在队列里等它就位）
 *      与**注入口拒绝**（事件丢弃并计数，队列继续前进）——混为一谈时，被拒的
 *      毒事件会**永久堵住队头**，后续事件一条也送不出去。
 *
 *      **平台关闭即注销注入口**：注入口指向 L5 的对象，平台关闭后那些对象可能
 *      已析构 ⇒ 留着旧注入口 = 重新初始化后向已析构对象投递（悬空回调）。
 *      **用例之间互不污染**：L5 的队列与处理器表是进程级的 ⇒ 每个用例开头与
 *      结尾都调 `resetForTesting()`（白盒内部入口，与 L5 自己的夹具同款）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（平台/输入公共头）、platform/internal/{backend,offscreen,surfaceimpl}
 *          （白盒，仅测试可见）、input/internal/inputcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（L1 离屏后端落地：能力位诚实性 + 窗口侧实现 +
 *                      pumpEvents 的 L1→L5 边界）
 *      2026-10-22  rev2  删恒真断言（`XgI_EntryCaps(entry) == entry->ops->caps`
 *                      是同义反复，P-8）；补 P-3/P-4/P-10 的带负例用例
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include "Input/Internal/InputCore.h"
#include "Platform/Internal/Backend.h"
#include "Platform/Internal/Offscreen.h"
#include "Platform/Internal/SurfaceImpl.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/Event.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Surface.h"
#include "XGUI/Platform/Window.h"

namespace {

/* 以默认选项初始化平台（自动选择后端；无 DISPLAY 时落到离屏后端） */
XgStatus startPlatform() {
    XgPlatform_Shutdown();
    XgPlatformOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(opts));
    opts.platformName = nullptr;
    opts.appName = "xgui-offscreen-backend-test";
    return XgPlatform_Initialize(&opts);
}

/* 造一份合法的窗口描述（默认 640x480，标题为空） */
void makeWindowDesc(XgWindowDesc* desc) {
    memset(desc, 0, sizeof(*desc));
    desc->structSize = static_cast<int32_t>(sizeof(XgWindowDesc));
    desc->title = nullptr;
    desc->x = 0;
    desc->y = 0;
    desc->width = 640;
    desc->height = 480;
    desc->flags = 0u;
    desc->parent = XG_HANDLE_NULL;
    desc->surfaceFormat = XG_SURFACE_FORMAT_R8G8B8A8;
}

/* ── L5 侧的事件注入口（**L5 的职责**：把原始事件翻译成 XgEvent 并入队） ── */
int32_t gSinkCalls = 0;
XgRawEvent gLastRaw = {};

XgStatus sinkToL5(const XgRawEvent* raw, void* user) {
    (void)user;
    ++gSinkCalls;
    gLastRaw = *raw;
    XgEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = XG_EVENT_WINDOW_RESIZED;
    ev.target = raw->window;
    ev.origin = raw->window;
    ev.u.window.x = raw->x;
    ev.u.window.y = raw->y;
    ev.u.window.width = raw->width;
    ev.u.window.height = raw->height;
    return XgEventQueue_Post(raw->window, &ev, XG_POST_NO_MERGE);
}

/* L5 侧的事件处理器（目标成为"有效事件目标"的凭据） */
XgDispatchResult ignoreHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    return XG_DISPATCH_CONTINUE;
}

/* 只计数的注入口（**不**投 L5 队列）：验证"平台关闭后旧注入口不得再被调用" */
int32_t gCountOnlySinkCalls = 0;

XgStatus countOnlySink(const XgRawEvent* raw, void* user) {
    (void)raw;
    (void)user;
    ++gCountOnlySinkCalls;
    return XG_OK;
}

/* 拒绝第一条事件的注入口（模拟"接收方恒拒某事件"的毒事件场景） */
int32_t gRejectFirstCalls = 0;

XgStatus rejectFirstSink(const XgRawEvent* raw, void* user) {
    ++gRejectFirstCalls;
    if (gRejectFirstCalls == 1) {
        return XG_RANGE;  /* 拒绝这一条：接收方不收 */
    }
    return sinkToL5(raw, user);
}

/* 复位两侧状态（L5 队列/处理器表 ＋ 平台实例 ＋ 注入口） */
void resetAll() {
    XgI_PlatformSetEventSink(nullptr, nullptr);
    xgui::input::resetForTesting();
    XgPlatform_Shutdown();
    gSinkCalls = 0;
    gCountOnlySinkCalls = 0;
    gRejectFirstCalls = 0;
    memset(&gLastRaw, 0, sizeof(gLastRaw));
}

} // namespace

/* ── 能力位诚实性 ─────────────────────────────────────────────────────────── */

XG_TEST(OffscreenBackend, PublishesOnlyCapabilitiesItReallyHas) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    /* 正例：它**确实有**的那一位必须发布（少报同样是错的） */
    CHECK(XgPlatform_HasCap(XG_PLATFORM_CAP_SURFACE_OFFSCREEN));
    /* 多窗口与程序化 resize：离屏后端确实做得到 ⇒ 必须发布 */
    CHECK(XgPlatform_HasCap(XG_PLATFORM_CAP_WINDOW_MULTI));
    CHECK(XgPlatform_HasCap(XG_PLATFORM_CAP_WINDOW_RESIZE));

    /* 负例：**没有真实窗口** ⇒ 绝不得发布 WINDOW_NATIVE（否则宿主会去找 HWND） */
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_WINDOW_NATIVE));
    /* 无垂直同步（降级为立即返回，不阻塞） */
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_SURFACE_VSYNC));
    /* 无合成器 ⇒ 无透明窗口 */
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_WINDOW_TRANSPARENT));
    /* 无系统主题 / 无光标系统 / 无系统剪贴板 / 无笔压设备 */
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_THEME_NATIVE));
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_CURSOR_CUSTOM));
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_CLIPBOARD_HTML));
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_INPUT_PEN));

    /* 出参也必须一致（能力位查询走的是另一条出口） */
    uint32_t caps = 0u;
    CHECK_EQ(XgPlatform_AskCaps(&caps), static_cast<long long>(XG_OK));
    CHECK_EQ(caps & XG_PLATFORM_CAP_WINDOW_NATIVE, 0);
    CHECK(caps & XG_PLATFORM_CAP_SURFACE_OFFSCREEN);

    /* 能力位只有**一个**来源：后端操作表自述的那一份。发布出去的必须与它
       **逐位相等**——否则"改操作表不改对外行为"就是**假来源**（假来源会让
       能力位虚报逃过所有判据：实测变异存活，见交付报告 M1）。
       ⚠ **不要**再写 `XgI_EntryCaps(entry) == entry->ops->caps` 这类断言：
       `XgI_EntryCaps` 的**定义就是** `entry->ops->caps` ⇒ 恒真的同义反复，
       它宣称验证的"能力位只有一个来源"用这条断言**不可能失败**（判据失效）。 */
    const XgBackendEntry* entry = nullptr;
    char reason[192];
    reason[0] = '\0';
    CHECK_EQ(XgI_BackendSelect("offscreen", 0u, &entry, reason,
                               static_cast<int32_t>(sizeof(reason))),
             static_cast<long long>(XG_OK));
    CHECK(entry != nullptr);
    uint64_t fullCaps = 0u;
    CHECK_EQ(XgI_PlatformCaps(&fullCaps), static_cast<long long>(XG_OK));
    CHECK(fullCaps == XgI_EntryCaps(entry));
    CHECK_EQ(fullCaps & static_cast<uint64_t>(XG_PLATFORM_CAP_WINDOW_NATIVE), 0);

    /* 对照：它宣称"多窗口"⇒ 真的能同时存在多个窗口（能力位不是空话） */
    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle first = XG_HANDLE_NULL;
    XgHandle second = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &first), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_Create(&desc, &second), static_cast<long long>(XG_OK));
    CHECK(first != second);
    int32_t live = 0;
    CHECK_EQ(XgWindow_AskCount(&live), static_cast<long long>(XG_OK));
    CHECK_EQ(live, 2);
    CHECK_EQ(XgWindow_Destroy(first), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_Destroy(second), static_cast<long long>(XG_OK));

    resetAll();
}

XG_TEST(OffscreenBackend, NativeWindowHandleIsReportedAsCapabilityGap) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 白盒：后端自己的 op 必须报"能力缺失"，且**不写出参**（绝不返回伪指针） */
    const XgBackendOps* ops = XgI_PlatformOps();
    CHECK(ops != nullptr);
    CHECK(ops != nullptr && ops->windowAskNative != nullptr);
    void* backendObj = nullptr;
    CHECK_EQ(XgI_WindowBackendObj(window, &backendObj), static_cast<long long>(XG_OK));
    CHECK(backendObj != nullptr);

    const void* native = reinterpret_cast<const void*>(0x1234);
    CHECK_EQ(ops->windowAskNative(XgI_PlatformBackend(), backendObj, &native),
             static_cast<long long>(XG_UNSUPPORTED));
    CHECK(native == reinterpret_cast<const void*>(0x1234));

    /* 公共面同款语义：没有原生句柄 ⇒ XG_UNSUPPORTED 且不写出参 */
    const void* publicNative = reinterpret_cast<const void*>(0x1234);
    CHECK_EQ(XgWindow_AskNativeHandle(window, &publicNative),
             static_cast<long long>(XG_UNSUPPORTED));
    CHECK(publicNative == reinterpret_cast<const void*>(0x1234));

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    resetAll();
}

/* ── 窗口侧实现：公共 API 真的走了后端 ──────────────────────────────────── */

XG_TEST(OffscreenBackend, WindowGetsRealDrawableThatIsRebuiltOnResize) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 公共 API 真的走了后端：内核里确实存在平台侧窗口对象 */
    void* backendObj = nullptr;
    CHECK_EQ(XgI_WindowBackendObj(window, &backendObj), static_cast<long long>(XG_OK));
    CHECK(backendObj != nullptr);

    /* 平台侧窗口对象 = 离屏绘制目标：非空、字节数 = 宽 × 高 × 4、内容清零 */
    const void* pixels = nullptr;
    CHECK_EQ(XgI_OffscreenWindowPixels(backendObj, &pixels), static_cast<long long>(XG_OK));
    CHECK(pixels != nullptr);
    const uint8_t* bytes = static_cast<const uint8_t*>(pixels);
    CHECK_EQ(bytes[0], 0);
    CHECK_EQ(bytes[640u * 480u * 4u - 1u], 0);

    /* 写入一个标记 ⇒ 改尺寸后必须**重建**（指针变、内容清零），
       否则旧内容会与新尺寸错配。 */
    uint8_t* writable = static_cast<uint8_t*>(const_cast<void*>(pixels));
    writable[0] = 0xA5u;

    CHECK_EQ(XgWindow_SetBounds(window, 0, 0, 320, 240), static_cast<long long>(XG_OK));

    const void* resized = nullptr;
    CHECK_EQ(XgI_OffscreenWindowPixels(backendObj, &resized), static_cast<long long>(XG_OK));
    CHECK(resized != nullptr);
    CHECK(resized != pixels);  /* 重建 ⇒ 不是同一个缓冲 */
    const uint8_t* resizedBytes = static_cast<const uint8_t*>(resized);
    CHECK_EQ(resizedBytes[0], 0);  /* 内容已重置 */

    /* 平台侧几何 = 公共面报告的"实际几何" */
    int32_t x = 0;
    int32_t y = 0;
    int32_t w = 0;
    int32_t h = 0;
    CHECK_EQ(XgWindow_AskBounds(window, &x, &y, &w, &h), static_cast<long long>(XG_OK));
    CHECK_EQ(x, 0);
    CHECK_EQ(y, 0);
    CHECK_EQ(w, 320);
    CHECK_EQ(h, 240);

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    resetAll();
}

XG_TEST(OffscreenBackend, ZeroSizedWindowHasNoDrawable) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    desc.width = 0;
    desc.height = 0;
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 零尺寸窗口**没有**绘制目标（不造 1x1 假缓冲） */
    void* backendObj = nullptr;
    CHECK_EQ(XgI_WindowBackendObj(window, &backendObj), static_cast<long long>(XG_OK));
    CHECK(backendObj != nullptr);
    const void* pixels = reinterpret_cast<const void*>(0x1234);
    CHECK_EQ(XgI_OffscreenWindowPixels(backendObj, &pixels), static_cast<long long>(XG_OK));
    CHECK(pixels == nullptr);

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    resetAll();
}

XG_TEST(OffscreenBackend, ShowHideReachesPlatformMappingState) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 未映射 ⇒ 不可见 */
    uint32_t state = 0xFFFFFFFFu;
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, 0);

    /* 显示 ⇒ 平台侧映射状态同步为可见 */
    CHECK_EQ(XgWindow_Show(window, 0u), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, static_cast<long long>(XG_WINDOW_STATE_VISIBLE));

    /* 隐藏 ⇒ 平台侧解除映射（状态真的变了） */
    CHECK_EQ(XgWindow_Hide(window), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, 0);

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    resetAll();
}

/* ── 后端能力缺口：做不到的事必须如实说做不到 ──────────────────────────── */

XG_TEST(OffscreenBackend, ReportsMissingSystemThemeCursorClipboardAndDevices) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    const XgBackendOps* ops = XgI_PlatformOps();
    CHECK(ops != nullptr);
    if (ops == nullptr) {
        resetAll();
        return;
    }
    void* backend = XgI_PlatformBackend();
    CHECK(backend != nullptr);

    /* 主题：无系统主题 ⇒ 如实报不支持（内核内置主题兜底） */
    XgPalette palette;
    memset(&palette, 0, sizeof(palette));
    CHECK_EQ(ops->themePalette(backend, &palette), static_cast<long long>(XG_UNSUPPORTED));
    XgThemeFont font;
    memset(&font, 0, sizeof(font));
    XgThemeFont fontOut;
    memset(&fontOut, 0, sizeof(fontOut));
    CHECK_EQ(ops->themeFont(backend, &font, &fontOut), static_cast<long long>(XG_UNSUPPORTED));
    XgThemeIconInfo icon;
    memset(&icon, 0, sizeof(icon));
    CHECK_EQ(ops->themeIcon(backend, 1u, &icon), static_cast<long long>(XG_UNSUPPORTED));
    int32_t metric = 0;
    CHECK_EQ(ops->themePixelMetric(backend, 0u, &metric), static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(ops->themeGeneration(backend), 0);

    /* 光标：无光标系统 ⇒ 如实报不支持 */
    XgCursorDesc cursor;
    memset(&cursor, 0, sizeof(cursor));
    cursor.structSize = static_cast<int32_t>(sizeof(cursor));
    void* cursorObj = nullptr;
    CHECK_EQ(ops->cursorCreate(backend, &cursor, &cursorObj),
             static_cast<long long>(XG_UNSUPPORTED));
    CHECK(cursorObj == nullptr);
    CHECK_EQ(ops->cursorSet(backend, cursorObj), static_cast<long long>(XG_UNSUPPORTED));

    /* 剪贴板：无**系统**剪贴板 ⇒ 如实报不支持（绝不假装写入成功） */
    CHECK_EQ(ops->clipboardSet(backend, XG_CLIPBOARD_TEXT, "x", 1),
             static_cast<long long>(XG_UNSUPPORTED));
    char buf[8];
    int32_t len = 0;
    CHECK_EQ(ops->clipboardGet(backend, XG_CLIPBOARD_TEXT, buf, sizeof(buf), &len),
             static_cast<long long>(XG_UNSUPPORTED));
    uint32_t mask = 0u;
    CHECK_EQ(ops->clipboardFormats(backend, &mask), static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(ops->clipboardClear(backend), static_cast<long long>(XG_UNSUPPORTED));

    /* 设备：无 DISPLAY ⇒ 没有输入设备 */
    CHECK_EQ(ops->deviceCount(backend), 0);
    XgInputDeviceInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(ops->deviceInfo(backend, 0, &info), static_cast<long long>(XG_RANGE));

    /* 对照（正例）：内核内置主题仍然可用 ⇒ "后端不支持"不会让上层拿不到主题 */
    XgHandle theme = XG_HANDLE_NULL;
    CHECK_EQ(XgI_ThemeHandle(&theme), static_cast<long long>(XG_OK));
    XgPalette builtin;
    memset(&builtin, 0, sizeof(builtin));
    CHECK_EQ(XgPlatformTheme_AskPalette(theme, &builtin), static_cast<long long>(XG_OK));
    CHECK_EQ(builtin.colors[XG_PALETTE_ROLE_WINDOW], static_cast<long long>(0xFFF0F0F0u));

    resetAll();
}

/* ── 平台关闭即注销注入口（防悬空回调） ──────────────────────────────────── */

XG_TEST(OffscreenBackend, ShutdownUnregistersEventSink) {
    resetAll();
    CHECK(!XgI_PlatformHasEventSink());

    /* L5 注册注入口（它指向 L5 的对象；平台关闭后那些对象可能已析构） */
    CHECK_EQ(XgI_PlatformSetEventSink(&countOnlySink, nullptr), static_cast<long long>(XG_OK));
    CHECK(XgI_PlatformHasEventSink());

    /* 平台关闭 ⇒ 注入口必须被注销 */
    CHECK_EQ(XgPlatform_Shutdown(), static_cast<long long>(XG_OK));
    CHECK(!XgI_PlatformHasEventSink());

    /* 负例：关闭后再投递原始事件 ⇒ **不得**回调旧注入口（旧实现会回调 ⇒
       悬空回调 ⇒ 崩溃或更糟的静默写坏内存） */
    XgRawEvent raw;
    memset(&raw, 0, sizeof(raw));
    raw.kind = XG_RAW_EVENT_WINDOW_RESIZED;
    CHECK_EQ(XgI_PlatformPostRawEvent(&raw), static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(gCountOnlySinkCalls, 0);
    CHECK_EQ(gSinkCalls, 0);

    resetAll();
}

/* ── 能力位与实际能力必须一致（少报与虚报同样是错） ──────────────────────── */

XG_TEST(OffscreenBackend, DoesNotPublishSurfaceNativeCapability) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    /* 离屏后端**没有原生表面句柄**（像素缓冲不是原生句柄）⇒ 不得发布该位 */
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_SURFACE_NATIVE));
    uint32_t caps = 0u;
    CHECK_EQ(XgPlatform_AskCaps(&caps), static_cast<long long>(XG_OK));
    CHECK_EQ(caps & XG_PLATFORM_CAP_SURFACE_NATIVE, 0);

    /* 负例：公共面取原生句柄必须**失败**（能力位与实际一致），
       且**不写出参**（绝不返回伪指针——伪指针会被上层当真实句柄解引用） */
    XgSurfaceDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.structSize = static_cast<int32_t>(sizeof(desc));
    desc.width = 64u;
    desc.height = 32u;
    desc.format = XG_SURFACE_FORMAT_R8G8B8A8;
    desc.usage = XG_SURFACE_USAGE_RENDER;
    desc.isWindow = 0;
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_OK));

    const void* native = reinterpret_cast<const void*>(0x1234);
    CHECK_EQ(XgSurface_AskNativeHandle(surface, &native),
             static_cast<long long>(XG_PLATFORM_NO_SURFACE));
    CHECK(native == reinterpret_cast<const void*>(0x1234));

    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    resetAll();
}

/* ── 队头毒事件不得堵住队列 ─────────────────────────────────────────────── */

XG_TEST(OffscreenBackend, RejectedEventDoesNotBlockTheQueue) {
    xgui::input::resetForTesting();
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));
    CHECK_EQ(XgEventQueue_RegisterHandler(window, &ignoreHandler, nullptr),
             static_cast<long long>(XG_OK));

    /* 两条平台原始事件（两次改尺寸 ⇒ 两次重建绘制目标 ⇒ 两条事件） */
    CHECK_EQ(XgWindow_SetBounds(window, 0, 0, 800, 600), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_SetBounds(window, 0, 0, 640, 480), static_cast<long long>(XG_OK));

    /* 注入口：拒绝第一条、收下第二条（模拟"接收方恒拒某事件"） */
    CHECK_EQ(XgI_PlatformSetEventSink(&rejectFirstSink, nullptr), static_cast<long long>(XG_OK));

    int32_t handled = 0;
    CHECK_EQ(XgI_PlatformPumpEvents(0, &handled), static_cast<long long>(XG_OK));

    /* 负例：被拒的事件留在队头会**永久堵住队列** ⇒ 后一条仍必须送达 */
    CHECK_EQ(gRejectFirstCalls, 2);
    CHECK_EQ(handled, 1);
    CHECK_EQ(XgEventQueue_AskCount(), 1);

    /* 被拒的事件必须**丢弃并计数**（如实记账，绝不假装已送达） */
    const XgOffscreenBackend* backend =
        static_cast<const XgOffscreenBackend*>(XgI_PlatformBackend());
    CHECK(backend != nullptr);
    CHECK_EQ(backend->rawDropped, 1);

    /* 队列已排空：再泵一次没有新事件（也不重复投递那条被拒的） */
    CHECK_EQ(XgI_PlatformPumpEvents(0, &handled), static_cast<long long>(XG_OK));
    CHECK_EQ(handled, 0);
    CHECK_EQ(gRejectFirstCalls, 2);

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    resetAll();
}

/* ── pumpEvents 边界：事件必须进 L5 队列，而不是平台层自造 ───────────────── */

XG_TEST(OffscreenBackend, PumpEventsDeliversRawEventIntoL5Queue) {
    xgui::input::resetForTesting();
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* L5 侧接线：目标登记处理器（事件目标的有效性凭据）＋ 注册注入口 */
    CHECK_EQ(XgEventQueue_RegisterHandler(window, &ignoreHandler, nullptr),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgI_PlatformSetEventSink(&sinkToL5, nullptr), static_cast<long long>(XG_OK));

    const int64_t before = XgEventQueue_AskCount();
    CHECK_EQ(before, 0);

    /* 改尺寸 ⇒ 离屏后端重建绘制目标并排入一条**平台原始事件** */
    CHECK_EQ(XgWindow_SetBounds(window, 12, 34, 800, 600), static_cast<long long>(XG_OK));

    /* 泵送 ⇒ 原始事件沿注入口进入 L5 队列 */
    int32_t handled = 0;
    CHECK_EQ(XgI_PlatformPumpEvents(0, &handled), static_cast<long long>(XG_OK));
    CHECK_EQ(handled, 1);
    CHECK_EQ(gSinkCalls, 1);

    /* 队列里**真的多了一条**事件（事件进了 L5 队列，不是平台层自造的） */
    CHECK_EQ(XgEventQueue_AskCount(), before + 1);

    /* 注入口收到的确实是平台原始事件：类型、目标窗口、尺寸都对得上 */
    CHECK_EQ(gLastRaw.kind, static_cast<long long>(XG_RAW_EVENT_WINDOW_RESIZED));
    CHECK(gLastRaw.window == window);
    CHECK_EQ(gLastRaw.x, 12);
    CHECK_EQ(gLastRaw.y, 34);
    CHECK_EQ(gLastRaw.width, 800);
    CHECK_EQ(gLastRaw.height, 600);

    /* 取出队列里的事件：类型是 L5 的窗口尺寸变更（翻译发生在 L5 侧） */
    XgEvent got;
    memset(&got, 0, sizeof(got));
    int32_t taken = 0;
    CHECK_EQ(XgEventQueue_Take(&got, 1, &taken), static_cast<long long>(XG_OK));
    CHECK_EQ(taken, 1);
    CHECK_EQ(XgEvent_AskType(&got), static_cast<long long>(XG_EVENT_WINDOW_RESIZED));
    CHECK(XgEvent_AskTarget(&got) == window);
    CHECK_EQ(got.u.window.width, 800);
    CHECK_EQ(got.u.window.height, 600);

    /* 泵送后没有更多事件了（计数不增） */
    CHECK_EQ(XgI_PlatformPumpEvents(0, &handled), static_cast<long long>(XG_OK));
    CHECK_EQ(handled, 0);
    CHECK_EQ(XgEventQueue_AskCount(), before);

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    resetAll();
}

XG_TEST(OffscreenBackend, PlatformLayerDoesNotFabricateEventsWithoutSink) {
    xgui::input::resetForTesting();
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* **没有**注入口：平台层不得自行构造事件（否则就成了"平台层造事件"） */
    CHECK_EQ(XgI_PlatformSetEventSink(nullptr, nullptr), static_cast<long long>(XG_OK));

    const int64_t before = XgEventQueue_AskCount();
    CHECK_EQ(before, 0);

    /* 改尺寸 ⇒ 后端照常重建绘制目标并排入原始事件（**尺寸必须真的变**，
       否则没有绘制目标要重建，也就没有事件可排） */
    CHECK_EQ(XgWindow_SetBounds(window, 0, 0, 800, 600), static_cast<long long>(XG_OK));

    /* 泵送：无人接收 ⇒ 送达 0 条（**不**假装已处理），L5 队列纹丝不动 */
    int32_t handled = 0;
    CHECK_EQ(XgI_PlatformPumpEvents(0, &handled), static_cast<long long>(XG_OK));
    CHECK_EQ(handled, 0);
    CHECK_EQ(gSinkCalls, 0);
    CHECK_EQ(XgEventQueue_AskCount(), before);

    /* 直接投递原始事件也如实报"无人接收"（不是静默丢弃成"已处理"） */
    XgRawEvent raw;
    memset(&raw, 0, sizeof(raw));
    raw.kind = XG_RAW_EVENT_WINDOW_RESIZED;
    raw.window = window;
    CHECK_EQ(XgI_PlatformPostRawEvent(&raw), static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(XgI_PlatformPostRawEvent(nullptr), static_cast<long long>(XG_BAD_PARAM));

    /* 注入口注册后，排队中的原始事件**补送**（不丢事件） */
    CHECK_EQ(XgI_PlatformSetEventSink(&sinkToL5, nullptr), static_cast<long long>(XG_OK));
    CHECK_EQ(XgEventQueue_RegisterHandler(window, &ignoreHandler, nullptr),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgI_PlatformPumpEvents(0, &handled), static_cast<long long>(XG_OK));
    CHECK_EQ(handled, 1);
    CHECK_EQ(XgEventQueue_AskCount(), before + 1);

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    resetAll();
}
