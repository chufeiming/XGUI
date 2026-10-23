/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Offscreen.cpp
 *  模块:   platform（L1 平台抽象） / backend（离屏后端）
 *  职责:   离屏后端：虚拟显示器、自持像素缓冲的离屏表面与能力位声明
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **离屏表面是引擎的正规能力，不是测试后门**：Qt 有 `offscreen` 平台插件，
 *      XGUI 的对应物在此。CI 与无显示环境没有 X server / compositor，若没有离屏
 *      表面，引擎的**像素级快照回归**根本无法产出——这不是"为测试开的旁门"，
 *      而是渲染管线在无显示环境下的唯一可测路径。
 *      **离屏表面不依赖任何显示服务**：后端全程只碰自己的内存，不读 DISPLAY、
 *      不连 X server、不初始化窗口系统。故它在任何进程里都能工作——
 *      这正是它存在的理由，也是它与"窗口表面"的根本区别。
 *      **像素缓冲由表面自持（owned）**：公共头的 `XgSurfaceDesc` 没有像素指针
 *      字段，调用方无法自带缓冲（契约缺口）。故缓冲由表面持有，走注入分配器。
 *      ⚠ **公共面交出像素，但不叫"原生句柄"**：公共面问"原生句柄"时如实报
 *      "当前平台不暴露原生句柄"（像素缓冲**不是**窗口系统句柄）⇒ 离屏后端**不**
 *      发布 `XG_PLATFORM_CAP_SURFACE_NATIVE`；像素另有一条**公共**通路
 *      `XgSurface_AskPixelBuffer`（离屏渲染/缩略图/黄金快照的唯一合法入口）。
 *      像素所有权 **borrowed**：**随尺寸变更失效**（换尺寸 ⇒ 重建缓冲 ⇒ 旧指针
 *      立刻悬空）。
 *
 *      **尺寸变更走"重建 + 明确报告"**：换尺寸时**不**原地扩容（旧缓冲的内容
 *      与新尺寸错配，且旧指针仍在别人手里），而是另建缓冲、释放旧缓冲，递增
 *      重建计数并回报新尺寸/步长/格式——调用方据此知道像素内容已被重置。
 *      **VSync 一律立即返回**：离屏后端没有垂直同步，但**绝不**因此阻塞——
 *      阻塞等待会直接卡死 UI 线程（04 篇 §8.2）。降级不是错误。
 *
 *      **能力位只报真有的**：离屏后端**没有真实窗口** ⇒ **不发布**
 *      `XG_PLATFORM_CAP_WINDOW_NATIVE`（宿主据此知道"这里没有窗口系统"）；
 *      离屏后端**也没有原生表面句柄**（像素缓冲不是原生句柄）⇒ **不发布**
 *      `XG_PLATFORM_CAP_SURFACE_NATIVE`（公共面 `XgSurface_AskNativeHandle`
 *      如实报"当前平台不暴露原生句柄"⇒ 能力位与实际能力一致）；
 *      它**能**做的（多窗口、程序化 resize、离屏表面）**如实发布**——少报与
 *      虚报同样是错的（04 篇 §3.1：能力位是"能不能"，不是"有没有用"）。
 *      **做不到的事一律报 `XG_UNSUPPORTED`**：无系统主题、无光标系统、无系统
 *      剪贴板、无输入设备 ⇒ 对应 op 恒返回 `XG_UNSUPPORTED`／计数 0，
 *      **绝不伪成功**。内核内置实现据此兜底（04 篇 §5 第 7 行）。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/{backend,offscreen}、core/mem、core/status
 *  导出:   XgI_OffscreenOps
 *  不变量: 缓冲字节数 = 步长 × 高；像素序与格式位一致；重建计数单调不减
 *  线程:   ctx-confined（后端实例属创建它的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：离屏后端）
 *      2026-10-22  rev2  补齐 04 篇 §4.2 的 vtable 形态（窗口/主题/光标/剪贴板/
 *                      设备/事件源）＋ 能力位按"真有的才报"订正
 *      2026-10-22  rev3  离屏后端**不发布**原生句柄：像素缓冲不再经公共面
 *                      `XgSurface_AskNativeHandle` 交出（改走白盒内部出口，P-4）
 *      2026-10-23  rev4  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Platform/Internal/Offscreen.h"
#include "Platform/Internal/Text.h"

#include <string.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

namespace {

/* ── 离屏表面（后端侧记录：像素缓冲归它） ──────────────────────────────── */
struct OffscreenSurface {
    void*    pixels;        ///< 像素缓冲（owned：随表面销毁释放）
    uint32_t width;
    uint32_t height;
    uint32_t bytesPerPixel;
    uint32_t stride;
    uint32_t format;       ///< 实际格式位（像素序在格式位里）
    uint32_t pixelOrder;
    uint32_t rebuildCount;  ///< 缓冲重建次数
    size_t   byteSize;
    bool     lost;
};

/* ── 虚拟显示器（离屏后端提供一块"概念屏"，供上层取缩放与几何） ───────── */
constexpr int32_t kDisplayWidth = 1920;
constexpr int32_t kDisplayHeight = 1080;

/* ── 后端生命周期 ───────────────────────────────────────────────────────── */
XgStatus offscreenCreate(void** backendOut) {
    if (backendOut == nullptr) {
        return XG_BAD_PARAM;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(sizeof(XgOffscreenBackend), &mem);
    if (st != XG_OK) {
        return st;
    }
    memset(mem, 0, sizeof(XgOffscreenBackend));
    static_cast<XgOffscreenBackend*>(mem)->owner = XgThread_Current();
    *backendOut = mem;
    return XG_OK;
}

void offscreenDestroy(void* backend) {
    if (backend != nullptr) {
        XgMem_Free(backend);
    }
}

/* ── 显示器 ─────────────────────────────────────────────────────────────── */
int32_t offscreenDisplayCount(void* backend) {
    (void)backend;
    return 1;
}

XgStatus offscreenDisplayInfo(void* backend, int32_t index, XgDisplayDesc* out) {
    (void)backend;
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (index != 0) {
        return XG_RANGE;
    }
    memset(out, 0, sizeof(*out));
    out->structSize = static_cast<int32_t>(sizeof(XgDisplayDesc));
    out->id = 1u;
    out->boundsX = 0;
    out->boundsY = 0;
    out->boundsWidth = kDisplayWidth;
    out->boundsHeight = kDisplayHeight;
    out->workX = 0;
    out->workY = 0;
    out->workWidth = kDisplayWidth;
    out->workHeight = kDisplayHeight;
    out->scaleFactor = 1.0f;
    out->refreshRate = 60.0f;
    out->capabilities = XG_DISPLAY_CAP_PRIMARY | XG_DISPLAY_CAP_MAIN | XG_DISPLAY_CAP_VIRTUAL;
    out->colorDepth = 32u;
    XgI_CopyText(out->name, static_cast<int32_t>(sizeof(out->name)), "offscreen-0");
    return XG_OK;
}

/* ── 表面 ───────────────────────────────────────────────────────────────── */
XgStatus offscreenSurfaceCreate(void* backend, const XgSurfaceDesc* desc,
                                 void** nativeOut, XgSurfaceGeometry* geom) {
    (void)backend;
    if (desc == nullptr || nativeOut == nullptr || geom == nullptr) {
        return XG_BAD_PARAM;
    }
    if (desc->isWindow != 0u || (desc->usage & XG_SURFACE_USAGE_WINDOW) != 0u) {
        /* 离屏后端不提供窗口表面：窗口表面必须绑定真实窗口 */
        return XG_PLATFORM_WINDOW_CREATE_FAIL;
    }
    if (desc->width == 0u || desc->height == 0u) {
        return XG_RANGE;
    }
    if (desc->width > XG_OFFSCREEN_MAX_DIMENSION || desc->height > XG_OFFSCREEN_MAX_DIMENSION) {
        return XG_RANGE;
    }
    uint32_t format = 0u;
    uint32_t order = 0u;
    if (!XgI_OffscreenResolveFormat(desc->format, &format, &order)) {
        return XG_UNSUPPORTED;
    }

    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(sizeof(OffscreenSurface), &mem);
    if (st != XG_OK) {
        return st;
    }
    OffscreenSurface* surface = static_cast<OffscreenSurface*>(mem);
    memset(surface, 0, sizeof(OffscreenSurface));

    void* pixels = nullptr;
    size_t bytes = 0u;
    const XgStatus allocSt = XgI_OffscreenAllocPixels(desc->width, desc->height, 4u, &pixels, &bytes);
    if (allocSt != XG_OK) {
        XgMem_Free(mem);
        return allocSt;
    }
    surface->pixels = pixels;
    surface->width = desc->width;
    surface->height = desc->height;
    surface->bytesPerPixel = 4u;
    surface->stride = desc->width * 4u;
    surface->format = format;
    surface->pixelOrder = order;
    surface->rebuildCount = 0u;
    surface->byteSize = bytes;
    surface->lost = false;

    geom->width = surface->width;
    geom->height = surface->height;
    geom->bytesPerPixel = surface->bytesPerPixel;
    geom->stride = surface->stride;
    geom->format = surface->format;
    geom->pixelOrder = surface->pixelOrder;
    geom->rebuildCount = surface->rebuildCount;
    geom->byteSize = surface->byteSize;

    *nativeOut = surface;
    return XG_OK;
}

XgStatus offscreenSurfaceDestroy(void* backend, void* native) {
    (void)backend;
    if (native == nullptr) {
        return XG_STALE_HANDLE;
    }
    OffscreenSurface* surface = static_cast<OffscreenSurface*>(native);
    XgMem_Free(surface->pixels);
    XgMem_Free(surface);
    return XG_OK;
}

XgStatus offscreenSurfaceResize(void* backend, void* native, uint32_t width, uint32_t height,
                                 XgSurfaceGeometry* geom) {
    (void)backend;
    if (native == nullptr || geom == nullptr) {
        return XG_BAD_PARAM;
    }
    OffscreenSurface* surface = static_cast<OffscreenSurface*>(native);
    if (width == 0u || height == 0u) {
        return XG_RANGE;
    }
    if (width > XG_OFFSCREEN_MAX_DIMENSION || height > XG_OFFSCREEN_MAX_DIMENSION) {
        return XG_RANGE;
    }
    /* 先建新缓冲再建旧的：分配失败时旧缓冲保持有效（回滚语义） */
    void* pixels = nullptr;
    size_t bytes = 0u;
    const XgStatus st = XgI_OffscreenAllocPixels(width, height, surface->bytesPerPixel, &pixels, &bytes);
    if (st != XG_OK) {
        return st;
    }
    XgMem_Free(surface->pixels);
    surface->pixels = pixels;
    surface->width = width;
    surface->height = height;
    surface->stride = width * surface->bytesPerPixel;
    surface->byteSize = bytes;
    surface->rebuildCount += 1u;

    geom->width = surface->width;
    geom->height = surface->height;
    geom->bytesPerPixel = surface->bytesPerPixel;
    geom->stride = surface->stride;
    geom->format = surface->format;
    geom->pixelOrder = surface->pixelOrder;
    geom->rebuildCount = surface->rebuildCount;
    geom->byteSize = surface->byteSize;
    return XG_OK;
}

XgStatus offscreenSurfacePresent(void* backend, void* native, uint32_t flags) {
    (void)backend;
    if (native == nullptr) {
        return XG_STALE_HANDLE;
    }
    const uint32_t known = XG_SURFACE_PRESENT_VSYNC | XG_SURFACE_PRESENT_DISCARD |
                           XG_SURFACE_PRESENT_RECT;
    if ((flags & ~known) != 0u) {
        return XG_BAD_PARAM;
    }
    if ((flags & XG_SURFACE_PRESENT_RECT) != 0u) {
        /* 公共 API 没有矩形参数（契约缺口）：无法兑现"只呈现指定区域" */
        return XG_UNSUPPORTED;
    }
    /* VSync 降级：立即返回，**绝不**阻塞等待（04 篇 §8.2） */
    return XG_OK;
}

XgStatus offscreenSurfaceAskLost(void* backend, void* native, bool* lost) {
    (void)backend;
    if (native == nullptr || lost == nullptr) {
        return XG_BAD_PARAM;
    }
    const OffscreenSurface* surface = static_cast<const OffscreenSurface*>(native);
    *lost = surface->lost;
    return XG_OK;
}

const void* offscreenSurfaceNative(void* backend, void* native) {
    (void)backend;
    (void)native;
    /* ⚠ **离屏后端没有原生句柄**（P-4）：像素缓冲**不是**原生句柄——把它当
       "原生句柄"交出去，等于宣称"本平台能给出窗口系统句柄"，而能力位**不**
       发布 `XG_PLATFORM_CAP_SURFACE_NATIVE` ⇒ 能力位与实际能力不符（少报与
       虚报同样是错，04 篇 §3.1）。
       ⇒ 公共面 `XgSurface_AskNativeHandle` 如实报"当前平台不暴露原生句柄"
       （`XG_PLATFORM_NO_SURFACE`）；像素缓冲改由**公共面**
       `XgSurface_AskPixelBuffer` 交出（像素 ≠ 原生句柄，两者分工不同）。 */
    return nullptr;
}

/* ── 表面：CPU 可见像素（公共面 `XgSurface_AskPixelBuffer` 的实现） ───────────
 * 离屏表面的像素**就在进程内存里** ⇒ 它是**唯一**有 CPU 可见像素的后端。
 * 步长与 `XgI_SurfaceAskGeometry` 报告的是**同一份记录**（`OffscreenSurface::stride`）
 * ⇒ 两处不会分叉。
 * ---------------------------------------------------------------------- */
XgStatus offscreenSurfacePixels(void* backend, void* native, const void** outPixels,
                                uint32_t* outStride) {
    (void)backend;
    if (native == nullptr || outPixels == nullptr) {
        return XG_BAD_PARAM;
    }
    const void* pixels = nullptr;
    const XgStatus st = XgI_OffscreenSurfacePixels(native, &pixels);
    if (st != XG_OK) {
        return st;
    }
    if (pixels == nullptr) {
        /* 零尺寸表面**没有**绘制目标 ⇒ 没有 CPU 可见像素（如实说做不到） */
        return XG_UNSUPPORTED;
    }
    const OffscreenSurface* surface = static_cast<const OffscreenSurface*>(native);
    *outPixels = pixels;
    if (outStride != nullptr) {
        *outStride = surface->stride;
    }
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 主题：离屏后端**没有系统主题**
 *
 * 04 篇 §5 第 7 行：平台无原生主题时"用内核内置主题"。故这里的诚实答案是
 * `XG_UNSUPPORTED`（本平台做不到），由内核内置实现兜底——**不是**返回一份
 * 假的"平台主题"。
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus offscreenThemePalette(void* backend, XgPalette* out) {
    (void)backend;
    (void)out;
    return XG_UNSUPPORTED;  /* 无系统主题 ⇒ 内核内置主题兜底 */
}

XgStatus offscreenThemeFont(void* backend, const XgThemeFont* req, XgThemeFont* out) {
    (void)backend;
    (void)req;
    (void)out;
    return XG_UNSUPPORTED;
}

XgStatus offscreenThemeIcon(void* backend, uint32_t iconId, XgThemeIconInfo* out) {
    (void)backend;
    (void)iconId;
    (void)out;
    return XG_UNSUPPORTED;
}

XgStatus offscreenThemePixelMetric(void* backend, uint32_t metricId, int32_t* out) {
    (void)backend;
    (void)metricId;
    (void)out;
    return XG_UNSUPPORTED;
}

uint64_t offscreenThemeGeneration(void* backend) {
    (void)backend;
    return 0u;  /* 无平台主题 ⇒ 无主题代次（不是"第 0 代的主题"） */
}

/* ───────────────────────────────────────────────────────────────────────────
 * 光标：离屏后端**没有光标系统**（无 DISPLAY ⇒ 无指针形状）
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus offscreenCursorCreate(void* backend, const XgCursorDesc* desc, void** nativeOut) {
    (void)backend;
    (void)desc;
    (void)nativeOut;
    return XG_UNSUPPORTED;  /* 无光标系统 ⇒ 内置形状表兜底 */
}

XgStatus offscreenCursorSet(void* backend, void* native) {
    (void)backend;
    (void)native;
    return XG_UNSUPPORTED;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 剪贴板：离屏后端**没有系统剪贴板**
 *
 * 内核的进程内剪贴板仍然可用（那是内核语义）；但"系统剪贴板"（跨进程）在这
 * 个后端里**不存在** ⇒ 如实报能力缺失，**不**假装写入成功。
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus offscreenClipboardSet(void* backend, uint32_t fmt, const void* data, int32_t bytes) {
    (void)backend;
    (void)fmt;
    (void)data;
    (void)bytes;
    return XG_UNSUPPORTED;
}

XgStatus offscreenClipboardGet(void* backend, uint32_t fmt, void* buf, int32_t cap, int32_t* len) {
    (void)backend;
    (void)fmt;
    (void)buf;
    (void)cap;
    (void)len;
    return XG_UNSUPPORTED;
}

XgStatus offscreenClipboardFormats(void* backend, uint32_t* mask) {
    (void)backend;
    (void)mask;
    return XG_UNSUPPORTED;
}

XgStatus offscreenClipboardClear(void* backend) {
    (void)backend;
    return XG_UNSUPPORTED;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 原始设备：离屏/无显示环境**没有输入设备**
 * ──────────────────────────────────────────────────────────────────────── */
int32_t offscreenDeviceCount(void* backend) {
    (void)backend;
    return 0;  /* 无 DISPLAY ⇒ 无键盘/指针/触摸设备 */
}

XgStatus offscreenDeviceInfo(void* backend, int32_t index, XgInputDeviceInfo* out) {
    (void)backend;
    (void)index;
    (void)out;
    return XG_RANGE;  /* 无设备：任何下标都越界 */
}

/* ── 操作表（04 篇 §4.2 的形态；op 可空 = 该后端不提供该能力） ─────────── */
const XgBackendOps kOffscreenOps = {
    "offscreen",
    /* 能力位：**只报真有的**。离屏后端没有真实窗口 ⇒ 不发布
       XG_PLATFORM_CAP_WINDOW_NATIVE；没有系统主题/光标/剪贴板 ⇒ 对应位也不发。
       能做的（多窗口、程序化 resize、离屏表面）如实发布。 */
    static_cast<uint64_t>(XG_PLATFORM_CAP_SURFACE_OFFSCREEN) |
        static_cast<uint64_t>(XG_PLATFORM_CAP_WINDOW_MULTI) |
        static_cast<uint64_t>(XG_PLATFORM_CAP_WINDOW_RESIZE),
    offscreenCreate,
    offscreenDestroy,
    offscreenDisplayCount,
    offscreenDisplayInfo,
    /* 窗口（十个） */
    XgI_OffscreenWindowCreate,
    XgI_OffscreenWindowDestroy,
    XgI_OffscreenWindowShow,
    XgI_OffscreenWindowHide,
    XgI_OffscreenWindowSetTitle,
    XgI_OffscreenWindowAskTitle,
    XgI_OffscreenWindowSetBounds,
    XgI_OffscreenWindowAskBounds,
    XgI_OffscreenWindowAskState,
    XgI_OffscreenWindowAskNative,
    /* 表面 */
    offscreenSurfaceCreate,
    offscreenSurfaceDestroy,
    offscreenSurfaceResize,
    offscreenSurfacePresent,
    offscreenSurfaceAskLost,
    offscreenSurfaceNative,
    offscreenSurfacePixels,
    /* 主题（五个） */
    offscreenThemePalette,
    offscreenThemeFont,
    offscreenThemeIcon,
    offscreenThemePixelMetric,
    offscreenThemeGeneration,
    /* 光标（两个） */
    offscreenCursorCreate,
    offscreenCursorSet,
    /* 剪贴板（四个） */
    offscreenClipboardSet,
    offscreenClipboardGet,
    offscreenClipboardFormats,
    offscreenClipboardClear,
    /* 原始设备（两个） */
    offscreenDeviceCount,
    offscreenDeviceInfo,
    /* 事件源 */
    XgI_OffscreenPumpEvents,
};

} // namespace

/* 白盒：取离屏表面的像素缓冲（诊断与测试用）
 *
 * ⚠ **公共面不提供这条路**（P-4）：公共面问的是"原生句柄"，离屏后端没有
 *   原生句柄（像素缓冲不是原生句柄）⇒ `XgSurface_AskNativeHandle` 如实报
 *   "当前平台不暴露原生句柄"。本出口是**内部**取像素缓冲的路（borrowed）。
 * @note 缓冲是 **borrowed**：调用方禁止释放；**随尺寸变更失效**（重建即释放
 *   旧缓冲）——持有旧指针者会在改尺寸的那一刻悬空。
 */
XgStatus XgI_OffscreenSurfacePixels(void* native, const void** outPixels) {
    if (native == nullptr || outPixels == nullptr) {
        return XG_BAD_PARAM;
    }
    const OffscreenSurface* surface = static_cast<const OffscreenSurface*>(native);
    *outPixels = surface->pixels;
    return XG_OK;
}

const XgBackendOps* XgI_OffscreenOps(void) {
    return &kOffscreenOps;
}
