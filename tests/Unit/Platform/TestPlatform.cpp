/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPlatform.cpp
 *  模块:   tests（单元测试） / platform（L1 平台抽象）
 *  职责:   L1 平台抽象的单元测试（后端发现/离屏表面/HiDPI/主题/剪贴板/光标）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **离屏路径是"无显示环境"的唯一可测路径**：CI 与容器里没有 X server、
 *      没有 compositor，若平台层不能在**没有 DISPLAY** 的情况下产出可绘制的
 *      表面，像素级快照回归就无从谈起。故本文件的第一条纪律是：把
 *      `DISPLAY` 拿掉，平台仍必须初始化成功、离屏表面仍必须可用。
 *
 *      **断言重心在"明确报告"而不是"能跑"**：表面的尺寸变更必须**重建缓冲**
 *      并**明确回报**新几何（不是静默扩容）；后端发现必须在无匹配时**明确
 *      失败**（不静默降级）。这两条若退化，CI 上只会看到"图像悄悄变了"。
 *
 *      **HiDPI 往返必须零误差**：同一坐标经"逻辑→物理→逻辑"回到原点，误差
 *      严格为 0（容差取 0）。取整后的因子必须是 1/4 的整数倍（04 篇 §6.4）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（平台公共头）、platform/internal/{surfaceimpl,offscreen}
*          （白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例专门验证跨线程访问被拒）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现）
 *      2026-10-24  rev2  后端选择用例改按 E0 口径断言"失败不写出参"（哨兵非空 ⇒ 可分辨）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stdlib.h>
#include <string.h>

#include <thread>

#include "Platform/Internal/Offscreen.h"
#include "Platform/Internal/SurfaceImpl.h"
#include "XGUI/Platform/Clipboard.h"
#include "XGUI/Platform/Cursor.h"
#include "XGUI/Platform/Display.h"
#include "XGUI/Platform/HiDpi.h"
#include "XGUI/Platform/InputDevice.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Surface.h"
#include "XGUI/Platform/Theme.h"

namespace {

/* 剪贴板变更回调的记录（供通知用例断言） */
int32_t gClipboardNotifyCount = 0;
uint32_t gClipboardNotifyMask = 0u;

void onClipboardChanged(uint32_t formats, void* user) {
    (void)user;
    gClipboardNotifyCount += 1;
    gClipboardNotifyMask = formats;
}

/* 复位平台实例（幂等）：用例之间不共享状态 */
void resetPlatform() {
    XgPlatform_Shutdown();
    gClipboardNotifyCount = 0;
    gClipboardNotifyMask = 0u;
}

/* 以默认选项初始化平台（自动选择后端） */
XgStatus startPlatform() {
    resetPlatform();
    XgPlatformOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(opts));
    opts.platformName = nullptr;
    opts.appName = "xgui-test";
    return XgPlatform_Initialize(&opts);
}

/* 创建一个离屏表面描述（默认 64x32 RGBA8） */
void makeSurfaceDesc(XgSurfaceDesc* desc) {
    memset(desc, 0, sizeof(*desc));
    desc->structSize = static_cast<int32_t>(sizeof(*desc));
    desc->width = 64u;
    desc->height = 32u;
    desc->format = XG_SURFACE_FORMAT_R8G8B8A8;
    desc->usage = XG_SURFACE_USAGE_RENDER | XG_SURFACE_USAGE_READBACK;
    desc->isWindow = 0u;
}

/* 后端桩：该表面**没有 CPU 可见像素**（模拟 GPU 后端 / 窗口表面） */
XgStatus surfacePixelsUnsupported(void* backend, void* native, const void** outPixels,
                                  uint32_t* outStride) {
    (void)backend;
    (void)native;
    (void)outPixels;
    (void)outStride;
    return XG_UNSUPPORTED;
}

/* 后端桩：**报成功**却交出**空指针**（"声称成功却没给东西"的病态形状）。
   ⚠ 这一支过去**没有任何测试覆盖** —— 变异实测：把调用侧
   `return XG_PLATFORM_NO_SURFACE;` 改成 `return XG_OK;` ⇒ **零红套件**
   ⇒ 说明"绝不交出空指针"当时**只由实现保证**，没有回归网。 */
XgStatus surfacePixelsNull(void* backend, void* native, const void** outPixels,
                           uint32_t* outStride) {
    (void)backend;
    (void)native;
    if (outPixels != nullptr) {
        *outPixels = nullptr;  /* 病态形状：成功 + 空指针 */
    }
    if (outStride != nullptr) {
        *outStride = 0u;
    }
    return XG_OK;
}

} // namespace

/* ── 后端发现 ───────────────────────────────────────────────────────────── */

XG_TEST(Platform, OffscreenBackendWorksWithoutDisplay) {
#if defined(__unix__) || defined(__APPLE__)
    /* 关键前提：拿掉显示环境，平台仍必须可用 */
    unsetenv("DISPLAY");
    unsetenv("WAYLAND_DISPLAY");
#endif
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    char name[160];
    int32_t len = 0;
    CHECK_EQ(XgPlatform_AskBackendName(name, static_cast<int32_t>(sizeof(name)), &len),
             static_cast<long long>(XG_OK));
    CHECK(len > 0);
    CHECK(strstr(name, "offscreen") != nullptr);
    /* 回退必须可诊断：自动回退到离屏时，后端名里带原因 */
    CHECK(strstr(name, "reason:") != nullptr);

    uint32_t caps = 0u;
    CHECK_EQ(XgPlatform_AskCaps(&caps), static_cast<long long>(XG_OK));
    CHECK(caps != 0u);
    CHECK(XgPlatform_HasCap(XG_PLATFORM_CAP_SURFACE_OFFSCREEN));
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_SURFACE_VSYNC));
    CHECK(!XgPlatform_HasCap(0u));

    int32_t count = 0;
    CHECK_EQ(XgPlatform_AskDisplayCount(&count), static_cast<long long>(XG_OK));
    CHECK_EQ(count, 1);

    XgDisplayDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.structSize = static_cast<int32_t>(sizeof(XgDisplayDesc));
    CHECK_EQ(XgPlatform_AskDisplay(0, &desc), static_cast<long long>(XG_OK));
    CHECK_EQ(desc.boundsWidth, 1920);
    CHECK_EQ(desc.boundsHeight, 1080);
    CHECK_NEAR(desc.scaleFactor, 1.0, 0.0);

    /* 越界下标 */
    CHECK_EQ(XgPlatform_AskDisplay(1, &desc), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgPlatform_Shutdown(), static_cast<long long>(XG_OK));
}

XG_TEST(Platform, UnknownBackendFailsWithDiagnostic) {
    resetPlatform();
    XgPlatformOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(opts));
    opts.platformName = "no-such-backend";
    /* 显式指定的后端不可用 ⇒ 明确失败，不静默降级到别的后端 */
    CHECK_EQ(XgPlatform_Initialize(&opts), static_cast<long long>(XG_PLATFORM_NO_BACKEND));

    char name[160];
    int32_t len = 0;
    CHECK_EQ(XgPlatform_AskBackendName(name, static_cast<int32_t>(sizeof(name)), &len),
             static_cast<long long>(XG_OK));
    CHECK(len > 0);
    CHECK(strstr(name, "no-such-backend") != nullptr);

    /* 失败不得留下"半初始化"的平台 */
    uint32_t caps = 0u;
    CHECK_EQ(XgPlatform_AskCaps(&caps), static_cast<long long>(XG_PLATFORM_NO_BACKEND));
}

/* 哨兵锚点（**非空**地址；只作哨兵，**绝不解引用**）。
   ⚠ 哨兵必须是**指针类型**的变量：逐字节比对读的是指针对象自身的字节，
   拿 int 当存储就会越界读（-Wstringop-overread）。 */
const int kEntrySentinelAnchor = 0;

/* 出参**逐字节**比对（E0 判据：失败时出参必须**逐字节**保持调用方传入的原样）。
   ⚠ 不是"值没变就算"：指针值相等但字节表示不同也算"被写过" ⇒ 必须 memcmp 全字节。 */
bool outParamSameBytes(const void* a, const void* b, size_t bytes) {
    return memcmp(a, b, bytes) == 0;
}

XG_TEST(Platform, BackendSelectionMatchesCapabilityBits) {
    /* ⚠ **失败不写出参**（E0 通则，AGENTS §3.2）：失败时 `*outEntry` 必须保持调用方
       传入的原样 ⇒ 这里用一个**非空哨兵**当初值（若用 nullptr，断言就成了恒真：
       "没被写"与"被写成 nullptr"分不开）。 */
    const XgBackendEntry* sentinel =
        reinterpret_cast<const XgBackendEntry*>(&kEntrySentinelAnchor);
    const XgBackendEntry* entry = sentinel;
    char reason[192];
    reason[0] = '\0';

    /* 能力位不满足 ⇒ 无匹配后端 ⇒ 出参**逐字节未变** */
    CHECK_EQ(XgI_BackendSelect("offscreen", XG_PLATFORM_CAP_INPUT_PEN, &entry, reason,
                                static_cast<int32_t>(sizeof(reason))),
             static_cast<long long>(XG_PLATFORM_NO_BACKEND));
    CHECK(outParamSameBytes(&entry, &sentinel, sizeof(entry)));
    CHECK(strstr(reason, "lacks required capability") != nullptr);

    /* 同形正例：能力位满足 ⇒ 选中 ⇒ **成功路径确实写了出参**（逐字节已变） */
    const XgBackendEntry* const beforeSuccess = entry;
    CHECK_EQ(XgI_BackendSelect("offscreen", XG_PLATFORM_CAP_SURFACE_OFFSCREEN, &entry, reason,
                                static_cast<int32_t>(sizeof(reason))),
             static_cast<long long>(XG_OK));
    CHECK(!outParamSameBytes(&entry, &beforeSuccess, sizeof(entry)));
    CHECK(entry != nullptr);
    CHECK(entry != nullptr && strcmp(entry->name, "offscreen") == 0);

    /* 不存在的后端名 ⇒ 无匹配 ⇒ 出参**逐字节保持**上一次选中的那个（不被清空） */
    const XgBackendEntry* const selected = entry;
    CHECK_EQ(XgI_BackendSelect("no-such-backend", 0u, &entry, reason,
                                static_cast<int32_t>(sizeof(reason))),
             static_cast<long long>(XG_PLATFORM_NO_BACKEND));
    CHECK(outParamSameBytes(&entry, &selected, sizeof(entry)));
}

/* 量具自检：逐字节比对本身必须能分辨"写了 / 没写"（否则上面的"未变"是恒真）。 */
XG_TEST(Platform, OutParamByteCompareDetectsChange) {
    const XgBackendEntry* value =
        reinterpret_cast<const XgBackendEntry*>(&kEntrySentinelAnchor);
    const XgBackendEntry* snap = value;
    CHECK(outParamSameBytes(&value, &snap, sizeof(value)));   /* 没动 ⇒ 报"未变" */
    value = nullptr;                                          /* 改字节 */
    CHECK(!outParamSameBytes(&value, &snap, sizeof(value)));  /* 动了 ⇒ 必须报"变了" */
}

XG_TEST(Platform, ShutdownAllowsReinitialize) {
    resetPlatform();
    XgPlatformOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(opts));
    CHECK_EQ(XgPlatform_Initialize(&opts), static_cast<long long>(XG_OK));
    /* 进程级单例：重复初始化必须被拒 */
    CHECK_EQ(XgPlatform_Initialize(&opts), static_cast<long long>(XG_ALREADY_EXISTS));
    CHECK_EQ(XgPlatform_Shutdown(), static_cast<long long>(XG_OK));
    /* 关闭后必须能重新初始化 */
    CHECK_EQ(XgPlatform_Initialize(&opts), static_cast<long long>(XG_OK));
    CHECK_EQ(XgPlatform_Shutdown(), static_cast<long long>(XG_OK));
    /* 未初始化时关闭是幂等的 */
    CHECK_EQ(XgPlatform_Shutdown(), static_cast<long long>(XG_OK));
}

/* ── 离屏表面 ───────────────────────────────────────────────────────────── */

XG_TEST(Platform, OffscreenSurfaceReportsFormatSizeAndPixelOrder) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc desc;
    makeSurfaceDesc(&desc);
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_OK));
    CHECK(surface != XG_HANDLE_NULL);

    /* 格式必须被明确报告，而不是让调用方假设 */
    uint32_t format = 0u;
    CHECK_EQ(XgSurface_AskFormat(surface, &format), static_cast<long long>(XG_OK));
    CHECK_EQ(format, static_cast<long long>(XG_SURFACE_FORMAT_R8G8B8A8));

    XgSurfaceGeometry geom;
    memset(&geom, 0, sizeof(geom));
    CHECK_EQ(XgI_SurfaceAskGeometry(surface, &geom), static_cast<long long>(XG_OK));
    CHECK_EQ(geom.width, 64);
    CHECK_EQ(geom.height, 32);
    CHECK_EQ(geom.bytesPerPixel, 4);
    CHECK_EQ(geom.stride, 256);
    CHECK_EQ(geom.pixelOrder, static_cast<long long>(XG_PIXEL_ORDER_RGBA));
    CHECK_EQ(geom.rebuildCount, 0);

    /* 公共面**不**交出"原生句柄"（离屏后端**没有原生句柄** ⇒ 能力位与实际一致）：
       公共面问的是"原生句柄"，像素缓冲不是原生句柄 ⇒ 如实报"当前平台不暴露
       原生句柄"，且**不写出参**（绝不返回伪指针）。
       ⚠ 像素另有一条**公共**通路：`XgSurface_AskPixelBuffer`（下面那条用例）。 */
    const void* publicNative = reinterpret_cast<const void*>(0x1234);
    CHECK_EQ(XgSurface_AskNativeHandle(surface, &publicNative),
             static_cast<long long>(XG_PLATFORM_NO_SURFACE));
    CHECK(publicNative == reinterpret_cast<const void*>(0x1234));

    /* 像素缓冲走**公共面**（borrowed 指针：调用方不得释放） */
    const void* native = nullptr;
    uint32_t stride = 0u;
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, &native, &stride), static_cast<long long>(XG_OK));
    CHECK(native != nullptr);
    if (native == nullptr) {
        /* 抗崩溃：取像素失败时**不得**解引用空指针（失败已由上面两行记录）。
           绿色路径下本分支恒不进入 ⇒ 不改变任何断言口径。 */
        CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
        XgPlatform_Shutdown();
        return;
    }
    CHECK_EQ(stride, 64u * 4u);
    uint8_t* pixels = static_cast<uint8_t*>(const_cast<void*>(native));
    pixels[0] = 0x11u;
    pixels[1] = 0x22u;
    pixels[2] = 0x33u;
    pixels[3] = 0x44u;
    CHECK_EQ(pixels[0], 0x11);
    CHECK_EQ(pixels[3], 0x44);

    /* 另一像素序：格式位与像素序必须同时变（不得假设 RGBA） */
    desc.format = XG_SURFACE_FORMAT_B8G8R8A8;
    XgHandle bgra = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &bgra), static_cast<long long>(XG_OK));
    uint32_t bgraFormat = 0u;
    CHECK_EQ(XgSurface_AskFormat(bgra, &bgraFormat), static_cast<long long>(XG_OK));
    CHECK_EQ(bgraFormat, static_cast<long long>(XG_SURFACE_FORMAT_B8G8R8A8));
    CHECK_EQ(XgI_SurfaceAskGeometry(bgra, &geom), static_cast<long long>(XG_OK));
    CHECK_EQ(geom.pixelOrder, static_cast<long long>(XG_PIXEL_ORDER_BGRA));

    CHECK_EQ(XgSurface_Destroy(bgra), static_cast<long long>(XG_OK));
    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

XG_TEST(Platform, SurfaceResizeRebuildsBufferAndReports) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc desc;
    makeSurfaceDesc(&desc);
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_OK));

    /* 改尺寸前的像素缓冲（**公共面**通路；公共面不暴露"原生句柄"） */
    const void* before = nullptr;
    uint32_t beforeStride = 0u;
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, &before, &beforeStride),
             static_cast<long long>(XG_OK));
    CHECK(before != nullptr);

    XgSurfaceGeometry geom;
    memset(&geom, 0, sizeof(geom));
    CHECK_EQ(XgI_SurfaceResize(surface, 128u, 64u, &geom), static_cast<long long>(XG_OK));

    /* 新几何必须被明确报告 */
    CHECK_EQ(geom.width, 128);
    CHECK_EQ(geom.height, 64);
    CHECK_EQ(geom.stride, 512);
    CHECK_EQ(geom.rebuildCount, 1);

    /* 重建而非静默扩容：缓冲是新的，指针必须变 */
    const void* after = nullptr;
    uint32_t afterStride = 0u;
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, &after, &afterStride),
             static_cast<long long>(XG_OK));
    CHECK(after != before);
    if (after == nullptr) {
        /* 抗崩溃：取像素失败时不得解引用空指针（失败已由上面两行记录）。 */
        CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
        XgPlatform_Shutdown();
        return;
    }
    /* 步长必须与几何报告一致（同源 ⇒ 不会分叉） */
    CHECK_EQ(afterStride, static_cast<long long>(geom.stride));

    /* 内容被重置（旧尺寸的像素不得残留在新缓冲里） */
    const uint8_t* pixels = static_cast<const uint8_t*>(after);
    CHECK_EQ(pixels[0], 0);
    CHECK_EQ(pixels[511], 0);

    /* 表面自身也报告新几何 */
    XgSurfaceGeometry again;
    memset(&again, 0, sizeof(again));
    CHECK_EQ(XgI_SurfaceAskGeometry(surface, &again), static_cast<long long>(XG_OK));
    CHECK_EQ(again.width, 128);
    CHECK_EQ(again.rebuildCount, 1);

    /* 非法尺寸被拒，且不改变既有几何 */
    CHECK_EQ(XgI_SurfaceResize(surface, 0u, 64u, &geom), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgI_SurfaceAskGeometry(surface, &again), static_cast<long long>(XG_OK));
    CHECK_EQ(again.width, 128);
    CHECK_EQ(again.rebuildCount, 1);

    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

/* ── CPU 可见像素（批次 3 公共面：离屏渲染/缩略图/黄金快照的唯一合法入口） ── */

XG_TEST(Platform, PixelBufferExposesOffscreenPixelsAndRejectsBadParams) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc desc;
    makeSurfaceDesc(&desc);
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_OK));

    /* 正例：离屏表面**有** CPU 可见像素 ⇒ 非空指针 + 正确步长 */
    const void* pixels = nullptr;
    uint32_t stride = 0u;
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, &pixels, &stride), static_cast<long long>(XG_OK));
    CHECK(pixels != nullptr);
    CHECK_EQ(stride, 64u * 4u);

    /* 步长与几何报告**同源**（两处不会分叉） */
    XgSurfaceGeometry geom;
    memset(&geom, 0, sizeof(geom));
    CHECK_EQ(XgI_SurfaceAskGeometry(surface, &geom), static_cast<long long>(XG_OK));
    CHECK_EQ(stride, static_cast<long long>(geom.stride));

    /* `outStride` **可空**（契约明写） */
    const void* pixels2 = reinterpret_cast<const void*>(0x1234);
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, &pixels2, nullptr), static_cast<long long>(XG_OK));
    CHECK(pixels2 != nullptr);
    CHECK(pixels2 == pixels);  /* 同一次取件必须给出同一个缓冲 */

    /* 负例：出参空 ⇒ XG_BAD_PARAM；句柄空 ⇒ XG_BAD_PARAM（契约明写） */
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, nullptr, &stride),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgSurface_AskPixelBuffer(XG_HANDLE_NULL, &pixels, &stride),
             static_cast<long long>(XG_BAD_PARAM));

    /* 负例：句柄悬空 ⇒ XG_STALE_HANDLE */
    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, &pixels, &stride),
             static_cast<long long>(XG_STALE_HANDLE));

    XgPlatform_Shutdown();
}

XG_TEST(Platform, PixelBufferReportsNoCpuPixelsWhenBackendHasNone) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc desc;
    makeSurfaceDesc(&desc);
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_OK));

    /* 白盒：后端换成"没有 CPU 可见像素"的那一种（GPU 后端 / 窗口表面） */
    const XgBackendOps* realOps = XgI_PlatformOps();
    CHECK(realOps != nullptr);
    XgBackendOps stub = *realOps;
    stub.surfacePixels = &surfacePixelsUnsupported;
    XgI_PlatformSetOpsForTesting(&stub);

    /* 负例：必须如实报"没有 CPU 可见像素"，且**不写出参**（绝不交出指针） */
    const void* pixels = reinterpret_cast<const void*>(0x1234);
    uint32_t stride = 0xFFFFFFFFu;
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, &pixels, &stride),
             static_cast<long long>(XG_PLATFORM_NO_SURFACE));
    CHECK(pixels == reinterpret_cast<const void*>(0x1234));
    CHECK_EQ(stride, 0xFFFFFFFFu);

    /* 负例之二：后端**根本没有**像素出口（op 缺席）⇒ 同样如实报 */
    XgBackendOps noPixels = *realOps;
    noPixels.surfacePixels = nullptr;
    XgI_PlatformSetOpsForTesting(&noPixels);
    const void* pixels2 = reinterpret_cast<const void*>(0x1234);
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, &pixels2, nullptr),
             static_cast<long long>(XG_PLATFORM_NO_SURFACE));
    CHECK(pixels2 == reinterpret_cast<const void*>(0x1234));

    XgI_PlatformSetOpsForTesting(nullptr);
    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

XG_TEST(Platform, PixelBufferRejectsNullPixelsFromBackend) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc desc;
    makeSurfaceDesc(&desc);
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_OK));

    /* 白盒：后端**报成功**却交出**空指针** ⇒ 调用侧必须把它归一成
       "没有 CPU 可见像素"，**且不写出参**（绝不交出空指针给上层解引用）。
       ⚠ 本用例是**补覆盖**：该分支此前**无任何测试覆盖**（变异实测零红）。 */
    const XgBackendOps* realOps = XgI_PlatformOps();
    CHECK(realOps != nullptr);
    XgBackendOps stub = *realOps;
    stub.surfacePixels = &surfacePixelsNull;
    XgI_PlatformSetOpsForTesting(&stub);

    const void* pixels = reinterpret_cast<const void*>(0x1234);
    uint32_t stride = 0xFFFFFFFFu;
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, &pixels, &stride),
             static_cast<long long>(XG_PLATFORM_NO_SURFACE));
    /* 失败**不写出参** ⇒ 两个出参必须**保持原值**（未被写）。 */
    CHECK(pixels == reinterpret_cast<const void*>(0x1234));
    CHECK_EQ(stride, 0xFFFFFFFFu);

    XgI_PlatformSetOpsForTesting(nullptr);
    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

XG_TEST(Platform, SurfaceRejectsUnsupportedRequests) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc desc;
    makeSurfaceDesc(&desc);
    XgHandle surface = XG_HANDLE_NULL;

    /* 16 位色：离屏后端只有 8 位颜色缓冲 */
    desc.format = XG_SURFACE_FORMAT_R16G16B16A16;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_UNSUPPORTED));

    /* 深度缓冲 / MSAA：离屏后端不提供 */
    desc.format = XG_SURFACE_FORMAT_R8G8B8A8 | XG_SURFACE_FORMAT_DEPTH24;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_UNSUPPORTED));

    /* 零尺寸 */
    desc.format = XG_SURFACE_FORMAT_R8G8B8A8;
    desc.width = 0u;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_RANGE));

    /* 窗口表面：离屏后端不提供 */
    desc.width = 64u;
    desc.isWindow = 1u;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_PLATFORM_WINDOW_CREATE_FAIL));
    desc.isWindow = 0u;
    desc.usage = XG_SURFACE_USAGE_WINDOW;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_PLATFORM_WINDOW_CREATE_FAIL));

    /* structSize 不匹配 */
    desc.usage = XG_SURFACE_USAGE_RENDER;
    desc.structSize = 3;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgSurface_Create(nullptr, &surface), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgSurface_Create(&desc, nullptr), static_cast<long long>(XG_BAD_PARAM));

    XgPlatform_Shutdown();
}

XG_TEST(Platform, PresentDegradesVsyncAndNeverBlocks) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc desc;
    makeSurfaceDesc(&desc);
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_OK));

    CHECK_EQ(XgSurface_Present(surface, 0u), static_cast<long long>(XG_OK));
    /* 无 VSync 能力时降级为立即返回（绝不阻塞 UI 线程） */
    CHECK_EQ(XgSurface_Present(surface, XG_SURFACE_PRESENT_VSYNC), static_cast<long long>(XG_OK));
    /* 只呈现指定区域：公共 API 没有矩形参数，无法兑现 */
    CHECK_EQ(XgSurface_Present(surface, XG_SURFACE_PRESENT_RECT),
             static_cast<long long>(XG_UNSUPPORTED));
    /* 未知标志位 */
    CHECK_EQ(XgSurface_Present(surface, 0x8000u), static_cast<long long>(XG_BAD_PARAM));

    bool lost = true;
    CHECK_EQ(XgSurface_AskLost(surface, &lost), static_cast<long long>(XG_OK));
    CHECK(!lost);

    /* 悬空句柄 */
    CHECK_EQ(XgSurface_AskFormat(surface, nullptr), static_cast<long long>(XG_BAD_PARAM));

    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    /* 销毁后句柄立即失效 */
    uint32_t format = 0u;
    CHECK_EQ(XgSurface_AskFormat(surface, &format), static_cast<long long>(XG_STALE_HANDLE));
    XgPlatform_Shutdown();
}

XG_TEST(Platform, SurfaceIsThreadConfined) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc desc;
    makeSurfaceDesc(&desc);
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_OK));

    XgStatus crossStatus = XG_OK;
    std::thread worker([surface, &crossStatus]() {
        uint32_t format = 0u;
        crossStatus = XgSurface_AskFormat(surface, &format);
    });
    worker.join();
    /* 跨线程访问必须被判定为错误，而不是数据竞争 */
    CHECK_EQ(crossStatus, static_cast<long long>(XG_WRONG_THREAD));

    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

/* ── HiDPI ──────────────────────────────────────────────────────────────── */

XG_TEST(Platform, HiDpiRoundScaleFollowsPolicy) {
    float out = 0.0f;
    /* 1/4 步进（默认）：结果必须是 n/4 */
    CHECK_EQ(XgHiDpi_RoundScale(1.375f, XG_HIDI_ROUND_QUARTER, &out),
             static_cast<long long>(XG_OK));
    CHECK_NEAR(out, 1.5, 0.0);
    CHECK_EQ(XgHiDpi_RoundScale(1.3f, XG_HIDI_ROUND_QUARTER, &out), static_cast<long long>(XG_OK));
    CHECK_NEAR(out, 1.25, 0.0);
    CHECK_EQ(XgHiDpi_RoundScale(1.1f, XG_HIDI_ROUND_QUARTER, &out), static_cast<long long>(XG_OK));
    CHECK_NEAR(out, 1.0, 0.0);
    CHECK_EQ(XgHiDpi_RoundScale(1.8f, XG_HIDI_ROUND_QUARTER, &out), static_cast<long long>(XG_OK));
    CHECK_NEAR(out, 1.75, 0.0);

    /* 1/2 步进 */
    CHECK_EQ(XgHiDpi_RoundScale(1.375f, XG_HIDI_ROUND_HALF, &out), static_cast<long long>(XG_OK));
    CHECK_NEAR(out, 1.5, 0.0);
    /* 向上取整到整数 */
    CHECK_EQ(XgHiDpi_RoundScale(1.375f, XG_HIDI_ROUND_INTEGER, &out),
             static_cast<long long>(XG_OK));
    CHECK_NEAR(out, 2.0, 0.0);
    /* 原值 */
    CHECK_EQ(XgHiDpi_RoundScale(1.375f, XG_HIDI_ROUND_NONE, &out), static_cast<long long>(XG_OK));
    CHECK_NEAR(out, 1.375, 0.0);

    /* 非法输入 */
    CHECK_EQ(XgHiDpi_RoundScale(0.0f, XG_HIDI_ROUND_QUARTER, &out),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgHiDpi_RoundScale(-1.0f, XG_HIDI_ROUND_QUARTER, &out),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgHiDpi_RoundScale(1.0f, 99u, &out), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgHiDpi_RoundScale(1.0f, XG_HIDI_ROUND_QUARTER, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(Platform, HiDpiRoundTripIsLossless) {
    /* 合成窗口句柄（白盒：公共面没有"创建窗口变换"的入口，见契约缺口） */
    const XgHandle window = XgHandle_Make(1000u, static_cast<uint8_t>(1), 0u);
    XgDeviceTransform transform;
    memset(&transform, 0, sizeof(transform));
    transform.scale = 1.25f;
    transform.originX = 0.0f;
    transform.originY = 0.0f;
    transform.physicalWidth = 800u;
    transform.physicalHeight = 600u;
    CHECK_EQ(XgI_HiDpiBind(window, &transform), static_cast<long long>(XG_OK));

    float px = 0.0f;
    float py = 0.0f;
    float lx = 0.0f;
    float ly = 0.0f;

    /* 1.25 倍：4 逻辑像素 = 5 物理像素 */
    CHECK_EQ(XgHiDpi_MapToPhysical(window, 4.0f, 8.0f, &px, &py), static_cast<long long>(XG_OK));
    CHECK_NEAR(px, 5.0, 0.0);
    CHECK_NEAR(py, 10.0, 0.0);
    /* 往返必须零误差 */
    CHECK_EQ(XgHiDpi_MapToLogical(window, px, py, &lx, &ly), static_cast<long long>(XG_OK));
    CHECK_NEAR(lx, 4.0, 0.0);
    CHECK_NEAR(ly, 8.0, 0.0);

    /* 1.5 倍 */
    transform.scale = 1.5f;
    CHECK_EQ(XgI_HiDpiBind(window, &transform), static_cast<long long>(XG_OK));
    CHECK_EQ(XgHiDpi_MapToPhysical(window, 2.0f, 6.0f, &px, &py), static_cast<long long>(XG_OK));
    CHECK_NEAR(px, 3.0, 0.0);
    CHECK_NEAR(py, 9.0, 0.0);
    CHECK_EQ(XgHiDpi_MapToLogical(window, px, py, &lx, &ly), static_cast<long long>(XG_OK));
    CHECK_NEAR(lx, 2.0, 0.0);
    CHECK_NEAR(ly, 6.0, 0.0);

    /* 2.0 倍 */
    transform.scale = 2.0f;
    CHECK_EQ(XgI_HiDpiBind(window, &transform), static_cast<long long>(XG_OK));
    CHECK_EQ(XgHiDpi_MapToPhysical(window, 3.0f, 5.0f, &px, &py), static_cast<long long>(XG_OK));
    CHECK_NEAR(px, 6.0, 0.0);
    CHECK_NEAR(py, 10.0, 0.0);
    CHECK_EQ(XgHiDpi_MapToLogical(window, px, py, &lx, &ly), static_cast<long long>(XG_OK));
    CHECK_NEAR(lx, 3.0, 0.0);
    CHECK_NEAR(ly, 5.0, 0.0);

    /* 缩放因子查询与变换快照 */
    float scale = 0.0f;
    CHECK_EQ(XgHiDpi_AskScaleFactor(window, &scale), static_cast<long long>(XG_OK));
    CHECK_NEAR(scale, 2.0, 0.0);
    XgDeviceTransform snapshot;
    memset(&snapshot, 0, sizeof(snapshot));
    CHECK_EQ(XgHiDpi_AskTransform(window, &snapshot), static_cast<long long>(XG_OK));
    CHECK_NEAR(snapshot.scale, 2.0, 0.0);
    CHECK_EQ(snapshot.physicalWidth, 800);

    /* 未绑定的窗口：明确失败（不是静默按 1.0 处理） */
    const XgHandle unbound = XgHandle_Make(1001u, static_cast<uint8_t>(1), 0u);
    CHECK_EQ(XgHiDpi_MapToPhysical(unbound, 1.0f, 1.0f, &px, &py),
             static_cast<long long>(XG_STALE_HANDLE));

    XgI_HiDpiUnbind(window);
    CHECK_EQ(XgHiDpi_AskScaleFactor(window, &scale), static_cast<long long>(XG_STALE_HANDLE));
}

/* ── 显示器 / 主题 / 剪贴板 / 光标 / 设备 ───────────────────────────────── */

XG_TEST(Platform, DisplayQueriesExposeLogicalGeometry) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgHandle display = XG_HANDLE_NULL;
    CHECK_EQ(XgI_PlatformDisplayHandle(0, &display), static_cast<long long>(XG_OK));
    CHECK(display != XG_HANDLE_NULL);
    CHECK_EQ(XgI_PlatformDisplayHandle(1, &display), static_cast<long long>(XG_RANGE));

    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 0;
    int32_t height = 0;
    CHECK_EQ(XgDisplay_AskGeometry(display, &x, &y, &width, &height),
             static_cast<long long>(XG_OK));
    CHECK_EQ(width, 1920);
    CHECK_EQ(height, 1080);
    CHECK_EQ(XgDisplay_AskWorkArea(display, &x, &y, &width, &height),
             static_cast<long long>(XG_OK));
    CHECK_EQ(width, 1920);

    float scale = 0.0f;
    CHECK_EQ(XgDisplay_AskScaleFactor(display, &scale), static_cast<long long>(XG_OK));
    CHECK_NEAR(scale, 1.0, 0.0);
    float refresh = 0.0f;
    CHECK_EQ(XgDisplay_AskRefreshRate(display, &refresh), static_cast<long long>(XG_OK));
    CHECK_NEAR(refresh, 60.0, 0.0);

    /* 两段式取名 */
    int32_t need = 0;
    CHECK_EQ(XgDisplay_AskName(display, nullptr, 0, &need), static_cast<long long>(XG_OK));
    CHECK(need > 0);
    char name[64];
    int32_t len = 0;
    CHECK_EQ(XgDisplay_AskName(display, name, static_cast<int32_t>(sizeof(name)), &len),
             static_cast<long long>(XG_OK));
    CHECK_EQ(len, need - 1);
    /* 容量不足 ⇒ 报需求长度 */
    char small[2];
    int32_t required = 0;
    CHECK_EQ(XgDisplay_AskName(display, small, 1, &required), static_cast<long long>(XG_OVERFLOW));
    CHECK(required > 1);

    uint64_t generation = 0u;
    CHECK_EQ(XgDisplay_AskGeneration(display, &generation), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

XG_TEST(Platform, BuiltInThemeIsStableAndGenerational) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgHandle theme = XG_HANDLE_NULL;
    CHECK_EQ(XgI_ThemeHandle(&theme), static_cast<long long>(XG_OK));

    XgPalette palette;
    memset(&palette, 0, sizeof(palette));
    CHECK_EQ(XgPlatformTheme_AskPalette(theme, &palette), static_cast<long long>(XG_OK));
    CHECK_EQ(palette.version, 1);
    CHECK(palette.colors[XG_PALETTE_ROLE_WINDOW] != 0u);
    CHECK(palette.colors[XG_PALETTE_ROLE_TEXT] != 0u);
    /* 角色数恒为 24：下标越界读不得越界 */
    CHECK(palette.colors[23] != 0u);

    uint64_t generation = 0u;
    CHECK_EQ(XgPlatformTheme_AskGeneration(theme, &generation), static_cast<long long>(XG_OK));
    CHECK(generation >= 1u);
    /* 刷新后代次递增（上层据此做增量刷新） */
    CHECK_EQ(XgPlatformTheme_Refresh(theme), static_cast<long long>(XG_OK));
    uint64_t after = 0u;
    CHECK_EQ(XgPlatformTheme_AskGeneration(theme, &after), static_cast<long long>(XG_OK));
    CHECK_EQ(after, generation + 1u);

    int32_t metric = 0;
    CHECK_EQ(XgPlatformTheme_AskPixelMetric(theme, XG_PIXEL_METRIC_SCROLLBAR_WIDTH, &metric),
             static_cast<long long>(XG_OK));
    CHECK(metric > 0);
    CHECK_EQ(XgPlatformTheme_AskPixelMetric(theme, 9999u, &metric), static_cast<long long>(XG_UNSUPPORTED));

    XgThemeFont request;
    memset(&request, 0, sizeof(request));
    request.structSize = static_cast<int32_t>(sizeof(request));
    request.pixelSize = 12;
    XgI_CopyText(request.family, static_cast<int32_t>(sizeof(request.family)), "Sans");
    XgThemeFont resolved;
    memset(&resolved, 0, sizeof(resolved));
    CHECK_EQ(XgPlatformTheme_AskFont(theme, &request, &resolved), static_cast<long long>(XG_OK));
    CHECK_EQ(resolved.pixelSize, 12);
    CHECK(strcmp(resolved.family, "Sans") == 0);

    /* 内置主题不含图标位图：MILD 级缺失 */
    XgThemeIconInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgPlatformTheme_AskIcon(theme, XG_THEME_ICON_CLOSE, &info, nullptr, 0, nullptr),
             static_cast<long long>(XG_UNSUPPORTED));
    XgPlatform_Shutdown();
}

XG_TEST(Platform, ClipboardOwnsItsCopyAndLimitsBytes) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    const char* text = "xgui clipboard";
    const int32_t textLen = static_cast<int32_t>(strlen(text));
    CHECK_EQ(XgClipboard_SetData(XG_CLIPBOARD_TEXT, text, textLen),
             static_cast<long long>(XG_OK));

    /* 两段式：先问长度 */
    int32_t need = 0;
    CHECK_EQ(XgClipboard_GetData(XG_CLIPBOARD_TEXT, nullptr, 0, &need),
             static_cast<long long>(XG_OK));
    CHECK_EQ(need, textLen);
    char buffer[64];
    /* ★ 公共契约是"**按字节计数、不承诺 NUL 终止**"（见 Clipboard.h 的
     *   `XgClipboard_GetData`）⇒ 判据必须**按字节比较**：
     *   ① 缓冲先填毒值 ⇒ 未被写入的字节是确定的（不是栈上的偶然内容）；
     *   ② 比较范围 = 实际字节数 `textLen`（`got` 已单独断言）。
     *   ⚠ 旧写法 `strcmp(buffer, text)` 会越过第 textLen 字节继续找 NUL ⇒
     *   读未初始化的栈 ⇒ **判据随编译器/栈布局而变**（gcc 绿 / clang 红）。 */
    memset(buffer, 0xAA, sizeof(buffer));
    int32_t got = 0;
    CHECK_EQ(XgClipboard_GetData(XG_CLIPBOARD_TEXT, buffer, static_cast<int32_t>(sizeof(buffer)), &got),
             static_cast<long long>(XG_OK));
    CHECK_EQ(got, textLen);
    CHECK(memcmp(buffer, text, static_cast<size_t>(textLen)) == 0);

    uint32_t mask = 0u;
    CHECK_EQ(XgClipboard_AskFormats(&mask), static_cast<long long>(XG_OK));
    CHECK((mask & XG_CLIPBOARD_TEXT) != 0u);

    /* 超限 ⇒ XG_RANGE（防炸弹闸门） */
    CHECK_EQ(XgClipboard_SetData(XG_CLIPBOARD_TEXT, text, XG_CLIPBOARD_MAX_BYTES + 1),
             static_cast<long long>(XG_RANGE));
    /* 未登记格式 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgClipboard_SetData(0x8000u, text, textLen), static_cast<long long>(XG_BAD_PARAM));
    /* 不存在的格式 ⇒ XG_NOT_FOUND */
    CHECK_EQ(XgClipboard_GetData(XG_CLIPBOARD_HTML, nullptr, 0, &need),
             static_cast<long long>(XG_NOT_FOUND));

    /* 变更通知 */
    const XgHandle owner = XgHandle_Make(2000u, static_cast<uint8_t>(1), 0u);
    CHECK_EQ(XgClipboard_RegisterOwner(owner, onClipboardChanged, nullptr),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgClipboard_RegisterOwner(owner, onClipboardChanged, nullptr),
             static_cast<long long>(XG_ALREADY_EXISTS));
    CHECK_EQ(XgClipboard_SetData(XG_CLIPBOARD_TEXT_LIST, text, textLen),
             static_cast<long long>(XG_OK));
    CHECK_EQ(gClipboardNotifyCount, 1);
    CHECK((gClipboardNotifyMask & XG_CLIPBOARD_TEXT_LIST) != 0u);

    CHECK_EQ(XgClipboard_Clear(), static_cast<long long>(XG_OK));
    CHECK_EQ(gClipboardNotifyCount, 2);
    CHECK_EQ(gClipboardNotifyMask, 0u);
    CHECK_EQ(XgClipboard_AskFormats(&mask), static_cast<long long>(XG_OK));
    CHECK_EQ(mask, 0u);
    XgPlatform_Shutdown();
}

XG_TEST(Platform, CursorLifecycleAndEmptyDeviceTable) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgCursorDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.structSize = static_cast<int32_t>(sizeof(XgCursorDesc));
    desc.shape = XG_CURSOR_SHAPE_IBEAM;
    XgHandle cursor = XG_HANDLE_NULL;
    CHECK_EQ(XgCursor_Create(&desc, &cursor), static_cast<long long>(XG_OK));
    CHECK(cursor != XG_HANDLE_NULL);

    CHECK_EQ(XgCursor_Set(cursor), static_cast<long long>(XG_OK));
    XgHandle current = XG_HANDLE_NULL;
    CHECK_EQ(XgCursor_AskCurrent(&current), static_cast<long long>(XG_OK));
    CHECK(current == cursor);

    /* 销毁当前光标 ⇒ 自动恢复平台默认 */
    CHECK_EQ(XgCursor_Destroy(cursor), static_cast<long long>(XG_OK));
    CHECK_EQ(XgCursor_AskCurrent(&current), static_cast<long long>(XG_OK));
    CHECK(current == XG_HANDLE_NULL);

    /* 自定义光标图像：能力位缺失 ⇒ MILD 级不支持 */
    desc.imageHandle = 12345u;
    CHECK_EQ(XgCursor_Create(&desc, &cursor), static_cast<long long>(XG_UNSUPPORTED));

    /* 无显示环境 ⇒ 无输入设备（是合法状态，不是错误） */
    int32_t count = 0;
    CHECK_EQ(XgInputDevice_AskCount(&count), static_cast<long long>(XG_OK));
    CHECK_EQ(count, 0);
    XgInputDeviceInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgInputDevice_AskInfo(0, &info), static_cast<long long>(XG_RANGE));
    uint64_t generation = 0u;
    CHECK_EQ(XgInputDevice_AskGeneration(&generation), static_cast<long long>(XG_OK));
    CHECK_EQ(generation, 0u);
    XgPlatform_Shutdown();
}

XG_TEST(Platform, DiagnosticsSnapshotDescribesThePlatform) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    char buffer[1024];
    int32_t len = 0;
    CHECK_EQ(XgPlatform_DumpDiagnostics(buffer, static_cast<int32_t>(sizeof(buffer)), &len),
             static_cast<long long>(XG_OK));
    CHECK(len > 0);
    CHECK(strstr(buffer, "backend: offscreen") != nullptr);
    CHECK(strstr(buffer, "caps:") != nullptr);
    CHECK(strstr(buffer, "displays:") != nullptr);
    CHECK(strstr(buffer, "surfaces:") != nullptr);

    /* 两段式：先问长度 */
    int32_t need = 0;
    CHECK_EQ(XgPlatform_DumpDiagnostics(nullptr, 0, &need), static_cast<long long>(XG_OK));
    CHECK(need > 0);
    char small[8];
    int32_t required = 0;
    CHECK_EQ(XgPlatform_DumpDiagnostics(small, 4, &required), static_cast<long long>(XG_OVERFLOW));
    CHECK(required > 4);
    XgPlatform_Shutdown();
}
