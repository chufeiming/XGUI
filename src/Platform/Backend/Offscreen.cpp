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
 *
 *      **离屏表面不依赖任何显示服务**：后端全程只碰自己的内存，不读 DISPLAY、
 *      不连 X server、不初始化窗口系统。故它在任何进程里都能工作——
 *      这正是它存在的理由，也是它与"窗口表面"的根本区别。
 *
 *      **像素缓冲由表面自持（owned）**：公共头的 `XgSurfaceDesc` 没有像素指针
 *      字段，调用方无法自带缓冲（契约缺口）。故缓冲由表面持有，走注入分配器，
 *      以 **borrowed** 语义经 `XgSurface_AskNativeHandle` 交出；调用方**禁止
 *      释放**，随表面销毁而失效。
 *
 *      **尺寸变更走"重建 + 明确报告"**：换尺寸时**不**原地扩容（旧缓冲的内容
 *      与新尺寸错配，且旧指针仍在别人手里），而是另建缓冲、释放旧缓冲，递增
 *      重建计数并回报新尺寸/步长/格式——调用方据此知道像素内容已被重置。
 *
 *      **VSync 一律立即返回**：离屏后端没有垂直同步，但**绝不**因此阻塞——
 *      阻塞等待会直接卡死 UI 线程（04 篇 §8.2）。降级不是错误。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/surfaceimpl、core/mem、core/status
 *  导出:   XgI_OffscreenOps
 *  不变量: 缓冲字节数 = 步长 × 高；像素序与格式位一致；重建计数单调不减
 *  线程:   ctx-confined（后端实例属创建它的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：离屏后端）
 *============================================================================*/
#include "Platform/Internal/SurfaceImpl.h"

#include <string.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

namespace {

/* ── 离屏后端实例 ───────────────────────────────────────────────────────── */
struct OffscreenBackend {
    XgThreadId owner;
};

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

/* ── 限额（12 篇 §3 的"四类限额"之一：防炸弹输入） ────────────────────── */
constexpr uint32_t kMaxDimension = 16384u;              ///< 单边最大像素数
constexpr size_t   kMaxBufferBytes = 268435456u;        ///< 单缓冲上限 256 MiB

/* ── 虚拟显示器（离屏后端提供一块"概念屏"，供上层取缩放与几何） ───────── */
constexpr int32_t kDisplayWidth = 1920;
constexpr int32_t kDisplayHeight = 1080;

/* ── 格式解析：像素序由格式位决定，不猜测 ──────────────────────────────── */
bool resolveFormat(uint32_t requested, uint32_t* outFormat, uint32_t* outOrder) {
    const uint32_t depthMask = XG_SURFACE_FORMAT_DEPTH24 | XG_SURFACE_FORMAT_STENCIL8 |
                               XG_SURFACE_FORMAT_MSAA4;
    if ((requested & depthMask) != 0u) {
        return false;  /* 离屏后端只有颜色缓冲：无深度/模板/多采样 */
    }
    const uint32_t colorMask = XG_SURFACE_FORMAT_R8G8B8A8 | XG_SURFACE_FORMAT_B8G8R8A8 |
                               XG_SURFACE_FORMAT_R16G16B16A16;
    const uint32_t color = requested & colorMask;
    uint32_t resolved = color;
    if (color == 0u) {
        resolved = XG_SURFACE_FORMAT_R8G8B8A8;  /* 未指定 ⇒ 默认 RGBA8 */
    } else if (color != XG_SURFACE_FORMAT_R8G8B8A8 && color != XG_SURFACE_FORMAT_B8G8R8A8) {
        return false;  /* 16 位色或多个色格式并存 ⇒ 无法判定像素序 */
    }
    *outOrder = (resolved == XG_SURFACE_FORMAT_B8G8R8A8) ? XG_PIXEL_ORDER_BGRA
                                                          : XG_PIXEL_ORDER_RGBA;
    *outFormat = resolved | (requested & XG_SURFACE_FORMAT_SRGB);
    return true;
}

/* ── 分配并清零像素缓冲 ─────────────────────────────────────────────────── */
XgStatus allocPixels(uint32_t width, uint32_t height, uint32_t bytesPerPixel,
                      void** outPixels, size_t* outBytes) {
    const size_t stride = static_cast<size_t>(width) * static_cast<size_t>(bytesPerPixel);
    const size_t bytes = stride * static_cast<size_t>(height);
    if (bytes > kMaxBufferBytes) {
        return XG_RANGE;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(bytes, &mem);
    if (st != XG_OK) {
        return st;
    }
    memset(mem, 0, bytes);
    *outPixels = mem;
    *outBytes = bytes;
    return XG_OK;
}

/* ── 后端生命周期 ───────────────────────────────────────────────────────── */
XgStatus offscreenCreate(void** backendOut) {
    if (backendOut == nullptr) {
        return XG_BAD_PARAM;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(sizeof(OffscreenBackend), &mem);
    if (st != XG_OK) {
        return st;
    }
    memset(mem, 0, sizeof(OffscreenBackend));
    static_cast<OffscreenBackend*>(mem)->owner = XgThread_Current();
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
    if (desc->width > kMaxDimension || desc->height > kMaxDimension) {
        return XG_RANGE;
    }
    uint32_t format = 0u;
    uint32_t order = 0u;
    if (!resolveFormat(desc->format, &format, &order)) {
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
    const XgStatus allocSt = allocPixels(desc->width, desc->height, 4u, &pixels, &bytes);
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
    if (width > kMaxDimension || height > kMaxDimension) {
        return XG_RANGE;
    }
    /* 先建新缓冲再建旧的：分配失败时旧缓冲保持有效（回滚语义） */
    void* pixels = nullptr;
    size_t bytes = 0u;
    const XgStatus st = allocPixels(width, height, surface->bytesPerPixel, &pixels, &bytes);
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
    if (native == nullptr) {
        return nullptr;
    }
    const OffscreenSurface* surface = static_cast<const OffscreenSurface*>(native);
    return surface->pixels;
}

const XgBackendOps kOffscreenOps = {
    "offscreen",
    static_cast<uint64_t>(XG_PLATFORM_CAP_SURFACE_OFFSCREEN),
    offscreenCreate,
    offscreenDestroy,
    offscreenDisplayCount,
    offscreenDisplayInfo,
    offscreenSurfaceCreate,
    offscreenSurfaceDestroy,
    offscreenSurfaceResize,
    offscreenSurfacePresent,
    offscreenSurfaceAskLost,
    offscreenSurfaceNative,
};

} // namespace

const XgBackendOps* XgI_OffscreenOps(void) {
    return &kOffscreenOps;
}
