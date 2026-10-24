/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestX11Backend.cpp
 *  模块:   tests（单元测试） / platform（L1 平台抽象） / backend（X11 后端）
 *  职责:   X11 后端的单元测试（探测与回退、能力位诚实性、op 契约、真实窗口与事件通道）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **两条分支都要有断言，且都不是恒真**：X11 后端的可用性取决于**运行环境**
 *      （DISPLAY / libX11 / X 服务端）⇒ 用例先**自己**把环境摆成想要的样子
 *      （`EnvGuard` 存取并复原），再断言对应分支的契约 ⇒ 于是同一份用例在
 *      "有显示"与"无显示"两种环境里**都是绿的，且都真的测了东西**。
 *      ⚠ **无显示环境不得判红**：连不上 `:0` 时走"不可用分支"（断言原因文本
 *      非空且可诊断），**不是**失败——"跑不了 ≠ 判红"。
 *
 *      **回退链没被破坏；能力位诚实性是核心断言**：X11 不可用时，显式指定
 *      "x11" 必须**明确失败并给出原因**（不静默降级），而自动探测必须**回退到
 *      离屏后端**且后端名里带得上结构化原因（04 篇 §4.3）——这两条是"回退必须
 *      可诊断"的兑现点。能力位方面：X11 有真实窗口 ⇒ 必须发布 `WINDOW_NATIVE`；
 *      X11 的表面是服务端侧 drawable、没有 CPU 可见像素 ⇒ **绝不**发布
 *      `SURFACE_NATIVE`（少报与虚报同样是错，04 篇 §3.1）⇒ 这条断言同时是
 *      **阳性对照的靶子**（把能力位虚报 ⇒ 立刻判红）。
 *
 *      **op 契约 = "没做事就不许说成功"；平台层不造 `XgEvent`**：未实现的 op
 *      （主题/光标/剪贴板/像素）必须返回 `XG_UNSUPPORTED` 且**不写出参**；
 *      实现过的 op（窗口/表面/事件泵）必须有可观测的真实语义（真窗口、真几何、
 *      原始事件真的进了 L1→L5 通道）。X11 事件只经 `XgI_PlatformPostRawEvent`
 *      走原始事件通道；**无人注册注入口时不得假装已处理**（`handled` 必须是 0）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（平台公共头）、platform/internal/{backend,surfaceimpl,x11backend}
 *          （白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（W-G 组：X11 后端落地：探测与回退、能力位诚实性、
 *                      op 契约、真实窗口与原始事件通道）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stdlib.h>
#include <string.h>

#include "Platform/Internal/Backend.h"
#include "Platform/Internal/SurfaceImpl.h"
#include "Platform/Internal/X11Backend.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Surface.h"
#include "XGUI/Platform/Window.h"

namespace {

/* 哨兵锚点（**非空**地址；只作哨兵，**绝不解引用**）。
   ⚠ 哨兵必须是**指针类型**的变量：逐字节比对读的是指针对象自身的字节，
   拿 int 当存储就会越界读（-Wstringop-overread）。 */
const int kEntrySentinelAnchor = 0;

/* ── 环境守卫：存取并在析构时复原（用例必须不污染其它用例） ───────────────── */
class EnvGuard {
public:
    explicit EnvGuard(const char* name) : name_(name), had_(false) {
        saved_[0] = '\0';
        const char* value = getenv(name);
        if (value != nullptr) {
            had_ = true;
            const size_t n = strlen(value);
            const size_t copy = (n < sizeof(saved_) - 1u) ? n : sizeof(saved_) - 1u;
            memcpy(saved_, value, copy);
            saved_[copy] = '\0';
        }
    }
    ~EnvGuard() {
        if (had_) {
            setenv(name_, saved_, 1);
        } else {
            unsetenv(name_);
        }
    }
    EnvGuard(const EnvGuard&) = delete;
    EnvGuard& operator=(const EnvGuard&) = delete;

private:
    const char* name_;
    bool        had_;
    char        saved_[128];
};

/* 取环境变量（空串 = 未设置） */
const char* envOrEmpty(const char* name) {
    const char* value = getenv(name);
    return value != nullptr ? value : "";
}

/* 造一份合法的窗口描述 */
void makeWindowDesc(XgWindowDesc* desc, const char* title) {
    memset(desc, 0, sizeof(*desc));
    desc->structSize = static_cast<int32_t>(sizeof(*desc));
    desc->title = title;
    desc->x = 0;
    desc->y = 0;
    desc->width = 640;
    desc->height = 480;
    desc->flags = 0u;
    desc->parent = XG_HANDLE_NULL;
    desc->surfaceFormat = XG_SURFACE_FORMAT_R8G8B8A8;
}

/* 以指定后端名初始化平台（名字为空 = 自动选择） */
XgStatus startPlatform(const char* backendName) {
    XgPlatform_Shutdown();
    XgPlatformOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(opts));
    opts.platformName = backendName;
    opts.appName = "xgui-x11-backend-test";
    return XgPlatform_Initialize(&opts);
}

/* ── 原始事件注入口（**L5 的职责**：把原始事件翻译成 XgEvent 并入队） ────── */
#define X11_TEST_MAX_EVENTS 16

int32_t gSinkCalls = 0;
int32_t gSinkCount = 0;
XgRawEvent gSinkEvents[X11_TEST_MAX_EVENTS];

XgStatus x11Sink(const XgRawEvent* raw, void* user) {
    (void)user;
    ++gSinkCalls;
    if (gSinkCount < X11_TEST_MAX_EVENTS) {
        gSinkEvents[gSinkCount] = *raw;
        ++gSinkCount;
    }
    return XG_OK;
}

void resetSink() {
    gSinkCalls = 0;
    gSinkCount = 0;
    memset(gSinkEvents, 0, sizeof(gSinkEvents));
}

/* 复位两侧状态（注入口 + 平台实例） */
void resetAll() {
    XgI_PlatformSetEventSink(nullptr, nullptr);
    XgPlatform_Shutdown();
    resetSink();
}

/* 把 DISPLAY 摆成"有"（用原值；没有就用 :0 试一次）——WSLg 的 X 服务端在 :0 */
void arrangeDisplayPresent() {
    const char* current = getenv("DISPLAY");
    if (current != nullptr && current[0] != '\0') {
        return;
    }
    setenv("DISPLAY", ":0", 1);
}

} // namespace

/* ── 探测契约：可用则给出真实后端，不可用则给出可诊断原因 ────────────────── */

XG_TEST(X11Backend, ProbeIsSelfConsistentAndDiagnosable) {
    char reason[256];
    reason[0] = '\0';

    const XgStatus explicitSt = XgI_X11Probe(XG_I_X11_PROBE_EXPLICIT, reason,
                                             static_cast<int32_t>(sizeof(reason)));
    CHECK(explicitSt == XG_OK || explicitSt == XG_PLATFORM_NO_DISPLAY ||
          explicitSt == XG_UNSUPPORTED);

    if (explicitSt == XG_OK) {
        /* 可用分支：操作表必须真的在（否则"可用"是空话） */
        const XgBackendOps* ops = XgI_X11Ops();
        CHECK(ops != nullptr);
        CHECK(XgI_X11Compiled());
        if (ops != nullptr) {
            CHECK(ops->name != nullptr && strcmp(ops->name, "x11") == 0);
        }
    } else {
        /* 不可用分支：原因文本**非空且含可诊断信息**（不是一句"不可用"） */
        CHECK(strlen(reason) > 0);
        CHECK(strstr(reason, "DISPLAY") != nullptr || strstr(reason, "libX11") != nullptr ||
              strstr(reason, "symbol") != nullptr || strstr(reason, "headers") != nullptr);
        /* 编译期没编进 X11 ⇒ 操作表必须为空（注册表据此报"不可用"） */
        if (!XgI_X11Compiled()) {
            CHECK(XgI_X11Ops() == nullptr);
            CHECK(strlen(XgI_X11UnavailableNote()) > 0);
        }
    }

    /* 自动探测口径 = 环境可用 **且** 明确同意自动选中（两者都要，缺一不可） */
    EnvGuard guard("XGUI_X11_AUTO");
    const char* flag = envOrEmpty("XGUI_X11_AUTO");
    const bool expectAuto = (explicitSt == XG_OK) && (strcmp(flag, "1") == 0);
    char autoReason[256];
    autoReason[0] = '\0';
    const XgStatus autoSt = XgI_X11Probe(XG_I_X11_PROBE_AUTO, autoReason,
                                         static_cast<int32_t>(sizeof(autoReason)));
    CHECK_EQ(autoSt == XG_OK, expectAuto);
    if (autoSt != XG_OK) {
        CHECK(strlen(autoReason) > 0);  /* 失败必有原因 */
    }
}

/* ── 显式指定 x11 但环境不可用 ⇒ 明确失败 + 原因（绝不静默降级） ─────────── */

XG_TEST(X11Backend, ExplicitSelectionReportsWhyX11IsUnavailable) {
    EnvGuard guard("DISPLAY");
    unsetenv("DISPLAY");  /* 拿掉显示环境：X11 后端**必须**不可用 */

    /* ⚠ **失败不写出参**（E0 通则）：用**非空哨兵**当初值 ⇒ 断言才不是恒真
       （若初值是 nullptr，"没被写"与"被写成 nullptr"分不开）。 */
    const XgBackendEntry* sentinel = reinterpret_cast<const XgBackendEntry*>(&kEntrySentinelAnchor);
    const XgBackendEntry* entry = sentinel;
    char reason[256];
    reason[0] = '\0';
    const XgStatus st = XgI_BackendSelect("x11", 0u, &entry, reason,
                                           static_cast<int32_t>(sizeof(reason)));
    CHECK_EQ(st, static_cast<long long>(XG_PLATFORM_NO_BACKEND));
    /* 出参**逐字节未变**（memcmp 全字节，不是"值没变就算"） */
    CHECK(memcmp(&entry, &sentinel, sizeof(entry)) == 0);
    CHECK(strlen(reason) > 0);
    /* 原因必须**可诊断**：要么是"没编进 X11"，要么是"DISPLAY 没设置" */
    CHECK(strstr(reason, "DISPLAY") != nullptr || strstr(reason, "headers") != nullptr ||
          strstr(reason, "libX11") != nullptr);

    /* 平台初始化同样必须明确失败（不是悄悄换一个后端） */
    CHECK_EQ(startPlatform("x11"), static_cast<long long>(XG_PLATFORM_NO_BACKEND));
    char name[192];
    int32_t len = 0;
    CHECK_EQ(XgPlatform_AskBackendName(name, static_cast<int32_t>(sizeof(name)), &len),
             static_cast<long long>(XG_OK));
    CHECK(strstr(name, "x11") != nullptr);  /* 失败也留下"选中了什么 + 为什么" */
    resetAll();
}

/* ── 回退链没被破坏：X11 不可用时仍回退到离屏后端，且原因可诊断 ───────────── */

XG_TEST(X11Backend, FallbackToOffscreenRemainsUsable) {
    EnvGuard guard("DISPLAY");
    unsetenv("DISPLAY");  /* 拿掉显示环境：探测链必须落到离屏后端 */

    const XgBackendEntry* entry = nullptr;
    char reason[256];
    reason[0] = '\0';
    const XgStatus st = XgI_BackendSelect(nullptr, 0u, &entry, reason,
                                           static_cast<int32_t>(sizeof(reason)));
    CHECK_EQ(st, static_cast<long long>(XG_OK));
    CHECK(entry != nullptr);
    if (entry != nullptr) {
        CHECK(strcmp(entry->name, "offscreen") == 0);
    }
    /* 回退原因**非空**且点出了 x11（探测链试过它） */
    CHECK(strlen(reason) > 0);
    CHECK(strstr(reason, "x11") != nullptr);

    /* 平台必须仍然可用（回退链没被破坏） */
    CHECK_EQ(startPlatform(nullptr), static_cast<long long>(XG_OK));
    char name[192];
    int32_t len = 0;
    CHECK_EQ(XgPlatform_AskBackendName(name, static_cast<int32_t>(sizeof(name)), &len),
             static_cast<long long>(XG_OK));
    CHECK(strstr(name, "offscreen") != nullptr);
    CHECK(strstr(name, "reason:") != nullptr);

    /* 离屏后端的能力位仍然是"离屏"的那些（回退没有换语义） */
    CHECK(XgPlatform_HasCap(XG_PLATFORM_CAP_SURFACE_OFFSCREEN));
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_WINDOW_NATIVE));
    resetAll();
}

/* ── 能力位诚实性：只报真有的（**这是阳性对照的靶子**） ──────────────────── */

XG_TEST(X11Backend, CapabilityBitsNeverOverstate) {
    const XgBackendOps* ops = XgI_X11Ops();
    if (!XgI_X11Compiled()) {
        /* 本构建没编进 X11 ⇒ 操作表为空 + 原因非空（注册表据此报不可用） */
        CHECK(ops == nullptr);
        CHECK(strlen(XgI_X11UnavailableNote()) > 0);
        return;
    }
    CHECK(ops != nullptr);
    if (ops == nullptr) {
        return;
    }
    const uint64_t caps = ops->caps;

    /* 正例：有真实窗口 ⇒ **必须**发布（少报同样是错） */
    CHECK((caps & static_cast<uint64_t>(XG_PLATFORM_CAP_WINDOW_NATIVE)) != 0u);
    CHECK((caps & static_cast<uint64_t>(XG_PLATFORM_CAP_WINDOW_MULTI)) != 0u);
    CHECK((caps & static_cast<uint64_t>(XG_PLATFORM_CAP_WINDOW_RESIZE)) != 0u);
    /* 服务端侧离屏 drawable ⇒ 离屏表面能力成立 */
    CHECK((caps & static_cast<uint64_t>(XG_PLATFORM_CAP_SURFACE_OFFSCREEN)) != 0u);

    /* 负例：X11 的表面是服务端侧 drawable，**没有** CPU 可见像素 ⇒ 绝不发布
       `SURFACE_NATIVE`（公共面 `XgSurface_AskNativeHandle` 必须如实报"不暴露"）。 */
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_SURFACE_NATIVE), 0u);
    /* 无原生主题 / 无自定义光标图像 / 无系统剪贴板 / 无 VSync */
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_THEME_NATIVE), 0u);
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_CURSOR_CUSTOM), 0u);
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_CLIPBOARD_HTML), 0u);
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_SURFACE_VSYNC), 0u);
    /* X11 核心设备只有键鼠；无笔/触摸/手势/IME */
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_INPUT_PEN), 0u);
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_INPUT_TOUCH), 0u);
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_INPUT_GESTURE), 0u);
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_INPUT_IME), 0u);
    /* X11 无标准缩放协议（20 篇 §2.2）⇒ 不发布缩放相关位 */
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_SCALE_FRACTIONAL), 0u);
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_SCALE_PER_MONITOR), 0u);
    /* 未接 XRandR ⇒ 不发布热插拔 */
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_DISPLAY_HOTPLUG), 0u);
    /* 透明/无边框依赖合成器与窗口管理器 ⇒ 不发布 */
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_WINDOW_TRANSPARENT), 0u);
    CHECK_EQ(caps & static_cast<uint64_t>(XG_PLATFORM_CAP_WINDOW_NO_DECOR), 0u);
}

/* ── op 契约：没做的事不许说成功（未实现的 op 必须 XG_UNSUPPORTED） ────────── */

XG_TEST(X11Backend, UnimplementedOpsReportUnsupportedInsteadOfFakingSuccess) {
    const XgBackendOps* ops = XgI_X11Ops();
    if (!XgI_X11Compiled()) {
        CHECK(ops == nullptr);
        return;
    }
    CHECK(ops != nullptr);
    if (ops == nullptr) {
        return;
    }

    /* 主题：X11 没有原生主题 ⇒ 内核内置主题兜底（不得返回 XG_OK 装成功） */
    XgPalette palette;
    memset(&palette, 0, sizeof(palette));
    CHECK_EQ(ops->themePalette(nullptr, &palette), static_cast<long long>(XG_UNSUPPORTED));
    XgThemeFont req;
    memset(&req, 0, sizeof(req));
    req.structSize = static_cast<int32_t>(sizeof(req));
    XgThemeFont fontOut;
    memset(&fontOut, 0, sizeof(fontOut));
    CHECK_EQ(ops->themeFont(nullptr, &req, &fontOut), static_cast<long long>(XG_UNSUPPORTED));
    XgThemeIconInfo icon;
    memset(&icon, 0, sizeof(icon));
    CHECK_EQ(ops->themeIcon(nullptr, 1u, &icon), static_cast<long long>(XG_UNSUPPORTED));
    int32_t metric = 12345;
    CHECK_EQ(ops->themePixelMetric(nullptr, 0u, &metric), static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(metric, 12345);  /* 失败不写出参 */
    CHECK_EQ(ops->themeGeneration(nullptr), 0);  /* 无主题 ⇒ 无代次（不是"第 0 代"） */

    /* 光标：自定义光标图像不在本批范围 ⇒ 如实说做不到 */
    XgCursorDesc cursor;
    memset(&cursor, 0, sizeof(cursor));
    cursor.structSize = static_cast<int32_t>(sizeof(cursor));
    void* cursorObj = reinterpret_cast<void*>(0x1234);
    CHECK_EQ(ops->cursorCreate(nullptr, &cursor, &cursorObj),
             static_cast<long long>(XG_UNSUPPORTED));
    CHECK(cursorObj == reinterpret_cast<void*>(0x1234));  /* 失败不写出参 */
    CHECK_EQ(ops->cursorSet(nullptr, nullptr), static_cast<long long>(XG_UNSUPPORTED));

    /* 剪贴板：系统剪贴板未实现 ⇒ 如实说做不到（绝不假装写入成功） */
    CHECK_EQ(ops->clipboardSet(nullptr, XG_CLIPBOARD_TEXT, "x", 1),
             static_cast<long long>(XG_UNSUPPORTED));
    char buf[8];
    int32_t len = 0;
    CHECK_EQ(ops->clipboardGet(nullptr, XG_CLIPBOARD_TEXT, buf, sizeof(buf), &len),
             static_cast<long long>(XG_UNSUPPORTED));
    uint32_t mask = 0xFFFFFFFFu;
    CHECK_EQ(ops->clipboardFormats(nullptr, &mask), static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(mask, 0xFFFFFFFFu);  /* 失败不写出参 */
    CHECK_EQ(ops->clipboardClear(nullptr), static_cast<long long>(XG_UNSUPPORTED));

    /* 像素：X11 的表面在服务端 ⇒ 没有 CPU 可见像素 ⇒ 如实说做不到 */
    const void* pixels = reinterpret_cast<const void*>(0x1234);
    uint32_t stride = 0xFFFFFFFFu;
    CHECK_EQ(ops->surfacePixels(nullptr, nullptr, &pixels, &stride),
             static_cast<long long>(XG_UNSUPPORTED));
    CHECK(pixels == reinterpret_cast<const void*>(0x1234));  /* 失败不写出参 */
    CHECK_EQ(stride, 0xFFFFFFFFu);

    /* 原生表面句柄：本后端**不**发布 SURFACE_NATIVE ⇒ surfaceNative 必须为空
       （能力位与实际行为必须一致：公共面据此如实报"不暴露原生句柄"） */
    CHECK(ops->surfaceNative(nullptr, nullptr) == nullptr);
}

/* ── 可用分支：真窗口、真几何、真表面（没有 X 服务端时走不可用分支，不判红） ── */

XG_TEST(X11Backend, AvailableBackendDrivesRealWindowsAndSurfaces) {
    EnvGuard displayGuard("DISPLAY");
    arrangeDisplayPresent();

    char reason[256];
    reason[0] = '\0';
    if (XgI_X11Probe(XG_I_X11_PROBE_EXPLICIT, reason,
                     static_cast<int32_t>(sizeof(reason))) != XG_OK) {
        /* 该环境没有可用的 X 服务端 ⇒ 走"不可用分支"：**不判红**，但原因必须
           非空（否则"跑不了"就变成了"静默"）。 */
        CHECK(strlen(reason) > 0);
        return;
    }

    CHECK_EQ(startPlatform("x11"), static_cast<long long>(XG_OK));
    char name[192];
    int32_t len = 0;
    CHECK_EQ(XgPlatform_AskBackendName(name, static_cast<int32_t>(sizeof(name)), &len),
             static_cast<long long>(XG_OK));
    CHECK(strstr(name, "x11") != nullptr);

    /* 能力位（公共面口径）：有真实窗口、无 CPU 像素表面 */
    CHECK(XgPlatform_HasCap(XG_PLATFORM_CAP_WINDOW_NATIVE));
    CHECK(XgPlatform_HasCap(XG_PLATFORM_CAP_WINDOW_MULTI));
    CHECK(XgPlatform_HasCap(XG_PLATFORM_CAP_WINDOW_RESIZE));
    CHECK(XgPlatform_HasCap(XG_PLATFORM_CAP_SURFACE_OFFSCREEN));
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_SURFACE_NATIVE));
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_THEME_NATIVE));

    /* 显示器：X11 有真实屏幕 ⇒ 数量 ≥ 1 且几何非退化 */
    int32_t displays = 0;
    CHECK_EQ(XgPlatform_AskDisplayCount(&displays), static_cast<long long>(XG_OK));
    CHECK(displays >= 1);
    if (displays >= 1) {
        XgDisplayDesc desc;
        memset(&desc, 0, sizeof(desc));
        desc.structSize = static_cast<int32_t>(sizeof(desc));
        CHECK_EQ(XgPlatform_AskDisplay(0, &desc), static_cast<long long>(XG_OK));
        CHECK(desc.boundsWidth > 0);
        CHECK(desc.boundsHeight > 0);
        CHECK(desc.colorDepth > 0);
        CHECK(desc.scaleFactor > 0.0f);
    }

    /* 窗口：真窗口（XID 存在）＋ 标题可取回 ＋ 几何可取回 */
    XgWindowDesc desc;
    makeWindowDesc(&desc, "xgui-x11-backend-test");
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));
    CHECK(window != XG_HANDLE_NULL);

    char title[64];
    int32_t titleLen = 0;
    CHECK_EQ(XgWindow_AskTitle(window, title, static_cast<int32_t>(sizeof(title)), &titleLen),
             static_cast<long long>(XG_OK));
    CHECK(titleLen > 0);
    CHECK(strcmp(title, "xgui-x11-backend-test") == 0);

    int32_t x = 0;
    int32_t y = 0;
    int32_t w = 0;
    int32_t h = 0;
    CHECK_EQ(XgWindow_AskBounds(window, &x, &y, &w, &h), static_cast<long long>(XG_OK));
    CHECK(w > 0);
    CHECK(h > 0);

    /* 原生句柄：X11 有真实窗口后端 ⇒ 必须给得出（非空） */
    const void* native = nullptr;
    CHECK_EQ(XgWindow_AskNativeHandle(window, &native), static_cast<long long>(XG_OK));
    CHECK(native != nullptr);

    /* 显隐：显示后可见位必须真的置上（平台侧映射状态同步） */
    uint32_t state = 0u;
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, 0);
    CHECK_EQ(XgWindow_Show(window, 0u), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, static_cast<long long>(XG_WINDOW_STATE_VISIBLE));
    CHECK_EQ(XgWindow_Hide(window), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, 0);

    /* 改标题：真的改到了服务端（再取回来是新标题） */
    CHECK_EQ(XgWindow_SetTitle(window, "xgui-x11-renamed"), static_cast<long long>(XG_OK));
    char renamed[64];
    int32_t renamedLen = 0;
    CHECK_EQ(XgWindow_AskTitle(window, renamed, static_cast<int32_t>(sizeof(renamed)),
                               &renamedLen),
             static_cast<long long>(XG_OK));
    CHECK(strcmp(renamed, "xgui-x11-renamed") == 0);

    /* 表面：服务端侧 drawable 建得起来，但**没有** CPU 可见像素 */
    XgSurfaceDesc surfaceDesc;
    memset(&surfaceDesc, 0, sizeof(surfaceDesc));
    surfaceDesc.structSize = static_cast<int32_t>(sizeof(surfaceDesc));
    surfaceDesc.width = 64u;
    surfaceDesc.height = 32u;
    surfaceDesc.format = XG_SURFACE_FORMAT_R8G8B8A8;
    surfaceDesc.usage = XG_SURFACE_USAGE_RENDER;
    surfaceDesc.isWindow = 0u;
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&surfaceDesc, &surface), static_cast<long long>(XG_OK));
    const void* pixels = reinterpret_cast<const void*>(0x1234);
    uint32_t stride = 0xFFFFFFFFu;
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, &pixels, &stride),
             static_cast<long long>(XG_PLATFORM_NO_SURFACE));
    CHECK(pixels == reinterpret_cast<const void*>(0x1234));  /* 失败不写出参 */
    const void* surfaceNative = reinterpret_cast<const void*>(0x1234);
    CHECK_EQ(XgSurface_AskNativeHandle(surface, &surfaceNative),
             static_cast<long long>(XG_PLATFORM_NO_SURFACE));
    CHECK(surfaceNative == reinterpret_cast<const void*>(0x1234));
    CHECK_EQ(XgSurface_Present(surface, 0u), static_cast<long long>(XG_OK));
    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));

    /* 销毁：窗口真的没了（窗口枚举归零） */
    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    int32_t live = -1;
    CHECK_EQ(XgWindow_AskCount(&live), static_cast<long long>(XG_OK));
    CHECK_EQ(live, 0);
    resetAll();
}

/* ── 事件泵：平台原始事件走 L1 → L5 通道（**平台层不造 XgEvent**） ───────── */

XG_TEST(X11Backend, RawEventsTravelThroughTheL1ToL5Channel) {
    EnvGuard displayGuard("DISPLAY");
    arrangeDisplayPresent();

    char reason[256];
    reason[0] = '\0';
    if (XgI_X11Probe(XG_I_X11_PROBE_EXPLICIT, reason,
                     static_cast<int32_t>(sizeof(reason))) != XG_OK) {
        CHECK(strlen(reason) > 0);  /* 无 X 服务端 ⇒ 走不可用分支（不判红） */
        return;
    }

    resetAll();
    CHECK_EQ(startPlatform("x11"), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc, "xgui-x11-events");
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    const XgBackendOps* ops = XgI_PlatformOps();
    CHECK(ops != nullptr);
    CHECK(ops != nullptr && ops->pumpEvents != nullptr);
    void* backend = XgI_PlatformBackend();
    CHECK(backend != nullptr);

    /* 无注入口 ⇒ 平台层**不得**自己造事件（handled 必须是 0，不是"已处理"） */
    int32_t handled = -1;
    CHECK_EQ(ops->pumpEvents(backend, 0, &handled), static_cast<long long>(XG_OK));
    CHECK_EQ(handled, 0);
    CHECK_EQ(gSinkCalls, 0);

    /* 注册注入口（L5 的职责）⇒ 改尺寸后原始事件真的进来了 */
    resetSink();
    CHECK_EQ(XgI_PlatformSetEventSink(&x11Sink, nullptr), static_cast<long long>(XG_OK));
    CHECK(XgI_PlatformHasEventSink());
    CHECK_EQ(XgWindow_SetBounds(window, 10, 20, 400, 300), static_cast<long long>(XG_OK));

    handled = 0;
    CHECK_EQ(ops->pumpEvents(backend, 0, &handled), static_cast<long long>(XG_OK));
    CHECK(gSinkCalls > 0);
    CHECK(handled > 0);

    /* 至少有一条"尺寸变化"原始事件，且目标窗口与尺寸都对得上 */
    int32_t resized = 0;
    int32_t matched = 0;
    for (int32_t i = 0; i < gSinkCount; ++i) {
        if (gSinkEvents[i].kind != XG_RAW_EVENT_WINDOW_RESIZED) {
            continue;
        }
        ++resized;
        CHECK(gSinkEvents[i].window == window);  /* 目标是内核句柄（不是 XID） */
        CHECK(gSinkEvents[i].width > 0);
        CHECK(gSinkEvents[i].height > 0);
        if (gSinkEvents[i].width == 400 && gSinkEvents[i].height == 300) {
            ++matched;
        }
    }
    CHECK(resized > 0);
    /* 改的尺寸必须真的出现在事件里（"报了变化但尺寸对不上"是假事件） */
    CHECK(matched > 0);

    /* 注入口被拒/无人接收 ⇒ 不得假装已处理（注册口注销后 handled 归零） */
    resetSink();
    XgI_PlatformSetEventSink(nullptr, nullptr);
    CHECK(!XgI_PlatformHasEventSink());
    handled = -1;
    CHECK_EQ(ops->pumpEvents(backend, 0, &handled), static_cast<long long>(XG_OK));
    CHECK_EQ(handled, 0);
    CHECK_EQ(gSinkCalls, 0);

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    resetAll();
}

/* ── 关闭请求：X11 的 ClientMessage（WM_DELETE_WINDOW）⇒ 原始关闭请求事件 ─── */

XG_TEST(X11Backend, CloseRequestBecomesRawEvent) {
    EnvGuard displayGuard("DISPLAY");
    arrangeDisplayPresent();

    char reason[256];
    reason[0] = '\0';
    if (XgI_X11Probe(XG_I_X11_PROBE_EXPLICIT, reason,
                     static_cast<int32_t>(sizeof(reason))) != XG_OK) {
        CHECK(strlen(reason) > 0);
        return;
    }

    resetAll();
    CHECK_EQ(startPlatform("x11"), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc, "xgui-x11-close");
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    void* backendObj = nullptr;
    CHECK_EQ(XgI_WindowBackendObj(window, &backendObj), static_cast<long long>(XG_OK));
    CHECK(backendObj != nullptr);

    const XgBackendOps* ops = XgI_PlatformOps();
    void* backend = XgI_PlatformBackend();
    CHECK(ops != nullptr && backend != nullptr);

    resetSink();
    CHECK_EQ(XgI_PlatformSetEventSink(&x11Sink, nullptr), static_cast<long long>(XG_OK));

    /* 模拟窗口管理器发来的关闭请求（真实路径：WM → ClientMessage → 原始事件） */
    CHECK_EQ(XgI_X11SimulateCloseRequest(backendObj), static_cast<long long>(XG_OK));

    int32_t handled = 0;
    CHECK_EQ(ops->pumpEvents(backend, 0, &handled), static_cast<long long>(XG_OK));
    CHECK(handled > 0);

    int32_t closeRequests = 0;
    for (int32_t i = 0; i < gSinkCount; ++i) {
        if (gSinkEvents[i].kind == XG_RAW_EVENT_WINDOW_CLOSE_REQ) {
            ++closeRequests;
            CHECK(gSinkEvents[i].window == window);
        }
    }
    CHECK(closeRequests > 0);  /* 关闭请求真的变成了原始事件 */

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    resetAll();
}
