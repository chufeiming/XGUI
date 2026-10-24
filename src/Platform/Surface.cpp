/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Surface.cpp
 *  模块:   platform（L1 平台抽象） / surface（绘制表面与句柄表）
 *  职责:   表面句柄表、表面创建/销毁/呈现/失效查询与尺寸重建
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **句柄表在平台层、像素缓冲在后端**：这样"句柄有效性/世代号/线程亲和"
 *      由 L1 统一裁决（唯一的悬空判定点），而"缓冲怎么分配、什么格式"由后端
 *      裁决（平台差异只在一处，00 篇 §3 判据 2）。两层职责不交叉。
 *      **世代号饱和就换槽，不回绕**：回绕会让旧句柄重新"变有效"，ABA 防护
 *      失效——那等于"安静地指向了另一个表面"，比崩溃更难查。故 gen 用满 255 的
 *      槽位不再复用。
 *
 *      **尺寸变更是"重建 + 明确报告"**：不原地扩容（旧缓冲的内容与新尺寸错配，
 *      且旧指针可能已被别人拿走），而是另建缓冲、释放旧缓冲、递增重建计数，
 *      并把新几何明确回报给调用方。调用方据此知道像素内容已被重置。
 *
 *      **呈现绝不阻塞**：VSync 能力缺失时降级为立即返回（04 篇 §8.2）——
 *      阻塞等待会直接卡死 UI 线程。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/surfaceimpl、core/status、core/handle、core/thread、core/mem
 *  导出:   XgSurface_Create/Destroy/AskFormat/AskNativeHandle/AskPixelBuffer/
 *          Present/AskLost/AskGeometry/Resize
 *  不变量: 句柄世代号单调递增不复用；表面记录与后端记录一一对应
 *  线程:   ctx-confined（表面属创建它的线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：表面层）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  **新增公共导出** `XgSurface_AskGeometry` / `XgSurface_Resize`
 *                      （批次 9b · 议题三）：**薄转发**层内 `XgI_SurfaceAskGeometry` /
 *                      `XgI_SurfaceResize`（不复制逻辑、不改既有语义）⇒ 尺寸查询与
 *                      尺寸变更首次有了**公共入口**（此前只能走私有接口）；
 *                      几何类型 `XgSurfaceGeometry` 同批**迁入公共面**
 *                      （`XGUI/Platform/Surface.h`）⇒ 公共面是**唯一定义处**。
 *============================================================================*/
#include "Platform/Internal/SurfaceImpl.h"

#include <string.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

namespace {

constexpr uint32_t kInitialCapacity = 16u;
constexpr uint8_t  kMaxGen = 255u;

/* ── 表面槽位 ───────────────────────────────────────────────────────────── */
struct SurfaceSlot {
    void*       native;        ///< 后端侧记录（像素缓冲归后端）
    uint32_t    width;
    uint32_t    height;
    uint32_t    bytesPerPixel;
    uint32_t    stride;
    uint32_t    format;
    uint32_t    pixelOrder;
    uint32_t    rebuildCount;
    bool        lost;
    bool        used;
    uint8_t     gen;
    XgThreadId  owner;
};

/* ── 句柄表 ─────────────────────────────────────────────────────────────── */
struct SurfaceTable {
    SurfaceSlot* slots;
    uint32_t     capacity;
    uint32_t     highWater;
};

SurfaceTable gSurfaces = {nullptr, 0u, 0u};

/* 扩容（失败时旧表保持有效） */
XgStatus ensureCapacity(uint32_t need) {
    if (need <= gSurfaces.capacity) {
        return XG_OK;
    }
    uint32_t cap = gSurfaces.capacity == 0u ? kInitialCapacity : gSurfaces.capacity;
    while (cap < need) {
        cap *= 2u;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Realloc(gSurfaces.slots,
                                       sizeof(SurfaceSlot) * static_cast<size_t>(cap), &mem);
    if (st != XG_OK) {
        return st;
    }
    memset(static_cast<char*>(mem) +
               sizeof(SurfaceSlot) * static_cast<size_t>(gSurfaces.capacity),
           0, sizeof(SurfaceSlot) * static_cast<size_t>(cap - gSurfaces.capacity));
    gSurfaces.slots = static_cast<SurfaceSlot*>(mem);
    gSurfaces.capacity = cap;
    return XG_OK;
}

/* 按句柄找槽位（世代号必须匹配：防 ABA） */
SurfaceSlot* findSlot(XgHandle handle) {
    if (XgHandle_IsNull(handle)) {
        return nullptr;
    }
    if (XgHandle_AskPartition(handle) != XG_PARTITION_SURFACE) {
        return nullptr;
    }
    const uint32_t index = XgHandle_AskSlot(handle);
    if (index >= gSurfaces.capacity) {
        return nullptr;
    }
    SurfaceSlot* slot = &gSurfaces.slots[index];
    if (!slot->used) {
        return nullptr;
    }
    if (slot->gen != XgHandle_AskGen(handle)) {
        return nullptr;
    }
    return slot;
}

/* 解析句柄：存在性 + 世代号 + 线程亲和 */
XgStatus resolve(XgHandle handle, SurfaceSlot** out) {
    SurfaceSlot* slot = findSlot(handle);
    if (slot == nullptr) {
        return XG_STALE_HANDLE;
    }
    const XgStatus affinity = XgThread_AssertAffinity(slot->owner);
    if (affinity != XG_OK) {
        return affinity;
    }
    *out = slot;
    return XG_OK;
}

/* 分配槽位（世代号饱和的槽位不再复用：防 ABA 回绕） */
XgStatus allocSlot(SurfaceSlot** outSlot, XgHandle* outHandle) {
    uint32_t index = gSurfaces.highWater;
    for (uint32_t i = 0; i < gSurfaces.highWater; ++i) {
        if (!gSurfaces.slots[i].used && gSurfaces.slots[i].gen < kMaxGen) {
            index = i;
            break;
        }
    }
    if (index == gSurfaces.highWater) {
        const XgStatus st = ensureCapacity(index + 1u);
        if (st != XG_OK) {
            return st;
        }
        gSurfaces.highWater = index + 1u;
    }
    SurfaceSlot* slot = &gSurfaces.slots[index];
    slot->gen = static_cast<uint8_t>(slot->gen + 1u);
    slot->used = true;
    slot->owner = XgThread_Current();
    *outSlot = slot;
    *outHandle = XgHandle_Make(index, slot->gen, XG_PARTITION_SURFACE);
    return XG_OK;
}

/* 几何快照填充 */
void fillGeometry(const SurfaceSlot* slot, XgSurfaceGeometry* geom) {
    geom->width = slot->width;
    geom->height = slot->height;
    geom->bytesPerPixel = slot->bytesPerPixel;
    geom->stride = slot->stride;
    geom->format = slot->format;
    geom->pixelOrder = slot->pixelOrder;
    geom->rebuildCount = slot->rebuildCount;
    geom->byteSize = static_cast<size_t>(slot->stride) * static_cast<size_t>(slot->height);
}

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 内部实现
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_SurfaceCreate(const XgSurfaceDesc* desc, XgHandle* out) {
    if (desc == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgBackendOps* ops = XgI_PlatformOps();
    if (ops == nullptr) {
        return XG_PLATFORM_NO_BACKEND;
    }
    void* native = nullptr;
    XgSurfaceGeometry geom;
    memset(&geom, 0, sizeof(geom));
    const XgStatus st = ops->surfaceCreate(XgI_PlatformBackend(), desc, &native, &geom);
    if (st != XG_OK) {
        return st;
    }
    SurfaceSlot* slot = nullptr;
    XgHandle handle = XG_HANDLE_NULL;
    const XgStatus slotSt = allocSlot(&slot, &handle);
    if (slotSt != XG_OK) {
        ops->surfaceDestroy(XgI_PlatformBackend(), native);  /* 回滚：不让后端资源泄漏 */
        return slotSt;
    }
    slot->native = native;
    slot->width = geom.width;
    slot->height = geom.height;
    slot->bytesPerPixel = geom.bytesPerPixel;
    slot->stride = geom.stride;
    slot->format = geom.format;
    slot->pixelOrder = geom.pixelOrder;
    slot->rebuildCount = geom.rebuildCount;
    slot->lost = false;
    *out = handle;
    return XG_OK;
}

XgStatus XgI_SurfaceDestroy(XgHandle surface) {
    SurfaceSlot* slot = nullptr;
    const XgStatus st = resolve(surface, &slot);
    if (st != XG_OK) {
        return st;
    }
    const XgBackendOps* ops = XgI_PlatformOps();
    if (ops != nullptr && slot->native != nullptr) {
        ops->surfaceDestroy(XgI_PlatformBackend(), slot->native);
    }
    slot->native = nullptr;
    slot->used = false;
    slot->lost = false;
    return XG_OK;
}

XgStatus XgI_SurfaceAskFormat(XgHandle surface, uint32_t* format) {
    SurfaceSlot* slot = nullptr;
    const XgStatus st = resolve(surface, &slot);
    if (st != XG_OK) {
        return st;
    }
    *format = slot->format;
    return XG_OK;
}

XgStatus XgI_SurfaceAskNative(XgHandle surface, const void** out) {
    SurfaceSlot* slot = nullptr;
    const XgStatus st = resolve(surface, &slot);
    if (st != XG_OK) {
        return st;
    }
    const XgBackendOps* ops = XgI_PlatformOps();
    if (ops == nullptr) {
        return XG_PLATFORM_NO_BACKEND;
    }
    const void* native = ops->surfaceNative(XgI_PlatformBackend(), slot->native);
    if (native == nullptr) {
        return XG_PLATFORM_NO_SURFACE;
    }
    *out = native;
    return XG_OK;
}

XgStatus XgI_SurfacePresent(XgHandle surface, uint32_t flags) {
    SurfaceSlot* slot = nullptr;
    const XgStatus st = resolve(surface, &slot);
    if (st != XG_OK) {
        return st;
    }
    const XgBackendOps* ops = XgI_PlatformOps();
    if (ops == nullptr) {
        return XG_PLATFORM_NO_BACKEND;
    }
    return ops->surfacePresent(XgI_PlatformBackend(), slot->native, flags);
}

XgStatus XgI_SurfaceAskLost(XgHandle surface, bool* lost) {
    SurfaceSlot* slot = nullptr;
    const XgStatus st = resolve(surface, &slot);
    if (st != XG_OK) {
        return st;
    }
    const XgBackendOps* ops = XgI_PlatformOps();
    if (ops == nullptr) {
        return XG_PLATFORM_NO_BACKEND;
    }
    bool backendLost = false;
    const XgStatus lostSt = ops->surfaceAskLost(XgI_PlatformBackend(), slot->native, &backendLost);
    if (lostSt != XG_OK) {
        return lostSt;
    }
    slot->lost = backendLost;
    *lost = backendLost;
    return XG_OK;
}

XgStatus XgI_SurfaceResize(XgHandle surface, uint32_t width, uint32_t height,
                            XgSurfaceGeometry* out) {
    SurfaceSlot* slot = nullptr;
    const XgStatus st = resolve(surface, &slot);
    if (st != XG_OK) {
        return st;
    }
    if (width == 0u || height == 0u) {
        return XG_RANGE;
    }
    const XgBackendOps* ops = XgI_PlatformOps();
    if (ops == nullptr) {
        return XG_PLATFORM_NO_BACKEND;
    }
    XgSurfaceGeometry geom;
    memset(&geom, 0, sizeof(geom));
    const XgStatus resizeSt = ops->surfaceResize(XgI_PlatformBackend(), slot->native,
                                                 width, height, &geom);
    if (resizeSt != XG_OK) {
        return resizeSt;  /* 旧缓冲保持有效（后端负责回滚） */
    }
    slot->width = geom.width;
    slot->height = geom.height;
    slot->bytesPerPixel = geom.bytesPerPixel;
    slot->stride = geom.stride;
    slot->format = geom.format;
    slot->pixelOrder = geom.pixelOrder;
    slot->rebuildCount = geom.rebuildCount;
    if (out != nullptr) {
        fillGeometry(slot, out);
    }
    return XG_OK;
}

XgStatus XgI_SurfaceAskGeometry(XgHandle surface, XgSurfaceGeometry* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    SurfaceSlot* slot = nullptr;
    const XgStatus st = resolve(surface, &slot);
    if (st != XG_OK) {
        return st;
    }
    fillGeometry(slot, out);
    return XG_OK;
}

int32_t XgI_SurfaceCount(void) {
    int32_t count = 0;
    for (uint32_t i = 0; i < gSurfaces.highWater; ++i) {
        if (gSurfaces.slots[i].used) {
            ++count;
        }
    }
    return count;
}

XgStatus XgI_SurfaceSnapshot(int32_t index, XgSurfaceSnapshot* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    int32_t seen = 0;
    for (uint32_t i = 0; i < gSurfaces.highWater; ++i) {
        const SurfaceSlot* slot = &gSurfaces.slots[i];
        if (!slot->used) {
            continue;
        }
        if (seen != index) {
            ++seen;
            continue;
        }
        out->handle = XgHandle_Make(i, slot->gen, XG_PARTITION_SURFACE);
        out->width = slot->width;
        out->height = slot->height;
        out->format = slot->format;
        out->lost = slot->lost;
        return XG_OK;
    }
    return XG_RANGE;
}

void XgI_SurfaceShutdown(void) {
    const XgBackendOps* ops = XgI_PlatformOps();
    for (uint32_t i = gSurfaces.highWater; i > 0u; --i) {
        SurfaceSlot* slot = &gSurfaces.slots[i - 1u];
        if (!slot->used) {
            continue;
        }
        if (ops != nullptr && slot->native != nullptr) {
            ops->surfaceDestroy(XgI_PlatformBackend(), slot->native);
        }
        slot->native = nullptr;
        slot->used = false;
    }
    if (gSurfaces.slots != nullptr) {
        XgMem_Free(gSurfaces.slots);
    }
    gSurfaces.slots = nullptr;
    gSurfaces.capacity = 0u;
    gSurfaces.highWater = 0u;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 公共 API
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgSurface_Create(const XgSurfaceDesc* desc, XgHandle* out) {
    if (desc == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (desc->structSize != static_cast<int32_t>(sizeof(XgSurfaceDesc))) {
        return XG_BAD_PARAM;
    }
    if (desc->width == 0u || desc->height == 0u) {
        return XG_RANGE;
    }
    return XgI_SurfaceCreate(desc, out);
}

XgStatus XgSurface_Destroy(XgHandle surface) {
    if (XgHandle_IsNull(surface)) {
        return XG_STALE_HANDLE;
    }
    return XgI_SurfaceDestroy(surface);
}

XgStatus XgSurface_AskFormat(XgHandle surface, uint32_t* format) {
    if (format == nullptr) {
        return XG_BAD_PARAM;
    }
    return XgI_SurfaceAskFormat(surface, format);
}

XgStatus XgSurface_AskNativeHandle(XgHandle surface, const void** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    return XgI_SurfaceAskNative(surface, out);
}

XgStatus XgSurface_AskPixelBuffer(XgHandle surface, const void** outPixels, uint32_t* outStride) {
    /* 公共头契约（批次 3 冻结）：失败**不写**出参；`outStride` 可空。
       ⚠ 这条导出给的是**像素**，不是"原生句柄"——两者分工不同：像素归这里，
       窗口系统句柄归 `XgSurface_AskNativeHandle`（离屏后端没有后者）。 */
    if (outPixels == nullptr || XgHandle_IsNull(surface)) {
        return XG_BAD_PARAM;
    }
    SurfaceSlot* slot = nullptr;
    const XgStatus st = resolve(surface, &slot);
    if (st != XG_OK) {
        return st;  /* XG_STALE_HANDLE（句柄悬空）/ XG_WRONG_THREAD（跨线程） */
    }
    const XgBackendOps* ops = XgI_PlatformOps();
    if (ops == nullptr || ops->surfacePixels == nullptr) {
        /* 后端没有像素出口（如 GPU 后端）⇒ 如实说"没有 CPU 可见像素" */
        return XG_PLATFORM_NO_SURFACE;
    }
    const void* pixels = nullptr;
    uint32_t stride = 0u;
    const XgStatus backendSt =
        ops->surfacePixels(XgI_PlatformBackend(), slot->native, &pixels, &stride);
    if (backendSt != XG_OK) {
        /* 后端报"做不到"（`XG_UNSUPPORTED`）⇒ 同样归一到"没有 CPU 可见像素"；
           其它错误码如实上报（不掩盖）。 */
        return backendSt == XG_UNSUPPORTED ? XG_PLATFORM_NO_SURFACE : backendSt;
    }
    if (pixels == nullptr) {
        return XG_PLATFORM_NO_SURFACE;  /* 绝不交出空指针（上层会当指针解引用） */
    }
    *outPixels = pixels;  /* borrowed：禁止释放；**随尺寸变更失效** */
    if (outStride != nullptr) {
        *outStride = stride;  /* 行跨度（字节） */
    }
    return XG_OK;
}

XgStatus XgSurface_Present(XgHandle surface, uint32_t flags) {
    if (XgHandle_IsNull(surface)) {
        return XG_BAD_PARAM;
    }
    return XgI_SurfacePresent(surface, flags);
}

XgStatus XgSurface_AskLost(XgHandle surface, bool* lost) {
    if (lost == nullptr) {
        return XG_BAD_PARAM;
    }
    return XgI_SurfaceAskLost(surface, lost);
}

XgStatus XgSurface_AskGeometry(XgHandle surface, XgSurfaceGeometry* out) {
    /* **薄转发**：层内 `XgI_SurfaceAskGeometry`（本文件上方）已含完整语义
     *   （out 空 ⇒ XG_BAD_PARAM；句柄悬空 ⇒ XG_STALE_HANDLE；跨线程 ⇒
     *   XG_WRONG_THREAD；**成功才写** out）⇒ 此处**不复制逻辑**、不改语义。 */
    return XgI_SurfaceAskGeometry(surface, out);
}

XgStatus XgSurface_Resize(XgHandle surface, uint32_t width, uint32_t height,
                           XgSurfaceGeometry* out) {
    /* **薄转发**：层内 `XgI_SurfaceResize`（本文件上方）已含完整语义
     *   （尺寸为 0 ⇒ XG_RANGE；句柄悬空 ⇒ XG_STALE_HANDLE；跨线程 ⇒
     *   XG_WRONG_THREAD；无后端 ⇒ XG_PLATFORM_NO_BACKEND；后端负责重建缓冲
     *   并回报新几何）⇒ 此处**只补一条公共面契约**：**out 不可空**
     *   （尺寸变更必须"明确报告"新几何，否则调用方拿到的是一个悄悄变样的表面）。 */
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    return XgI_SurfaceResize(surface, width, height, out);
}
