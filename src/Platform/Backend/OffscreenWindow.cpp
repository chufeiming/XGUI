/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   OffscreenWindow.cpp
 *  模块:   platform（L1 平台抽象） / backend（离屏后端）
 *  职责:   离屏后端的窗口类操作（离屏表面 + 标题 + 几何）与原始事件泵送
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **离屏窗口不是"假装有窗口"**：它没有 HWND、没有 XID、没有 wl_surface——
 *      它只有一块**自持的像素缓冲**（绘制目标）＋ 标题 ＋ 几何。凡是离屏后端
 *      做不到的事，一律**如实报能力缺失**：
 *        · `windowAskNative` 恒返回 `XG_UNSUPPORTED` 且**不写出参**（无伪指针）；
 *        · 没有系统主题 / 光标 / 剪贴板 ⇒ 对应 op 恒返回 `XG_UNSUPPORTED`；
 *        · 没有输入设备 ⇒ `deviceCount` 恒为 0。
 *      **绘制目标随尺寸重建**：窗口尺寸变了就重建缓冲（不原地扩容——旧内容与
 *      新尺寸错配），并**排入一条 `XG_RAW_EVENT_WINDOW_RESIZED` 原始事件**：
 *      这条事件由 `pumpEvents` 沿 **L1 → L5 通道**送出，**平台层绝不自己造
 *      `XgEvent`**（04 篇 §4.2 的边界）。
 *
 *      **注入口没注册时事件不丢、也不假装送达**：`pumpEvents` 把事件送给注入口，
 *      注入口缺席（返回 `XG_UNSUPPORTED`）时**事件留在队列里**等注入口注册，
 *      且 `handled` **不增**——如实报告"没有送达任何事件"。
 *      **注入口拒绝 ≠ 注入口缺席**（P-10）：拒绝者恒拒某事件时，把事件留在
 *      队头会**永久堵住队列**（后续事件一条也送不出去）⇒ 拒绝即**丢弃并计数**，
 *      队列继续前进；两种情形必须能分开（`XgI_PlatformHasEventSink`）。
 *
 *      **时间戳缺席即缺席**：离屏后端没有事件时钟 ⇒ `timeUs` 恒为 0（表示未知），
 *      **不**编造时间。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/{offscreen,backend}、core/mem、core/status
 *  导出:   XgI_OffscreenWindow*（离屏后端窗口类 op）、XgI_OffscreenPumpEvents
 *  不变量: 绘制目标字节数 = 步长 × 高；原始事件队列长度 <= 容量
 *  线程:   ctx-confined（后端实例属创建它的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（L1 离屏后端落地：窗口类 op ＋ 原始事件泵送）
 *      2026-10-22  rev2  队头毒事件不再堵队列（拒绝⇒丢弃并计数，P-10）；
 *                      绘制目标的失效时机改写为"随尺寸变更失效"（P-12）
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Platform/Internal/Offscreen.h"

#include <string.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

namespace {

/* 取后端实例 */
XgOffscreenBackend* backendOf(void* backend) {
    return static_cast<XgOffscreenBackend*>(backend);
}

/* 取窗口对象（后端侧） */
XgOffscreenWindow* windowOf(void* native) {
    return static_cast<XgOffscreenWindow*>(native);
}

/* 排入一条原始事件（队列有界：溢出丢最旧并如实计数） */
void enqueueRaw(XgOffscreenBackend* backend, const XgRawEvent* event) {
    if (backend->rawCount >= XG_OFFSCREEN_RAW_QUEUE_CAP) {
        backend->rawHead = (backend->rawHead + 1u) % XG_OFFSCREEN_RAW_QUEUE_CAP;
        backend->rawCount -= 1u;
        backend->rawDropped += 1u;  /* 如实计数：丢了几条 */
    }
    const uint32_t tail =
        (backend->rawHead + backend->rawCount) % XG_OFFSCREEN_RAW_QUEUE_CAP;
    backend->rawQueue[tail] = *event;
    backend->rawCount += 1u;
}

/* 平台侧标题留存（内核已校验 UTF-8 与长度上限；后端只做记录） */
XgStatus storeTitle(XgOffscreenWindow* window, const char* utf8) {
    if (utf8 == nullptr) {
        if (window->title != nullptr) {
            XgMem_Free(window->title);
            window->title = nullptr;
        }
        window->titleBytes = 0;
        return XG_OK;
    }
    const int32_t bytes = static_cast<int32_t>(strlen(utf8));
    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(static_cast<size_t>(bytes) + 1u, &mem);
    if (st != XG_OK) {
        return st;
    }
    char* copy = static_cast<char*>(mem);
    if (bytes > 0) {
        memcpy(copy, utf8, static_cast<size_t>(bytes));
    }
    copy[bytes] = '\0';
    if (window->title != nullptr) {
        XgMem_Free(window->title);
    }
    window->title = copy;
    window->titleBytes = bytes;
    return XG_OK;
}

/* 两段式文本交付（平台侧标题） */
XgStatus deliverTitle(const XgOffscreenWindow* window, char* buf, int32_t cap, int32_t* len) {
    const int32_t bytes = window->titleBytes;
    const int32_t need = bytes + 1;
    if (buf == nullptr) {
        if (len != nullptr) {
            *len = need;
        }
        return XG_OK;
    }
    if (cap <= 0) {
        return XG_BAD_PARAM;
    }
    if (cap < need) {
        if (len != nullptr) {
            *len = need;
        }
        return XG_OVERFLOW;
    }
    if (bytes > 0) {
        memcpy(buf, window->title, static_cast<size_t>(bytes));
    }
    buf[bytes] = '\0';
    if (len != nullptr) {
        *len = bytes;
    }
    return XG_OK;
}

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 窗口：创建/销毁
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_OffscreenWindowCreate(void* backend, XgHandle handle, const XgWindowDesc* desc,
                                   void** nativeOut) {
    if (backend == nullptr || desc == nullptr || nativeOut == nullptr) {
        return XG_BAD_PARAM;
    }
    if (desc->width < 0 || desc->height < 0) {
        return XG_BAD_PARAM;
    }
    const uint32_t width = static_cast<uint32_t>(desc->width);
    const uint32_t height = static_cast<uint32_t>(desc->height);
    if (width > XG_OFFSCREEN_MAX_DIMENSION || height > XG_OFFSCREEN_MAX_DIMENSION) {
        return XG_RANGE;
    }
    uint32_t format = 0u;
    uint32_t order = 0u;
    if (!XgI_OffscreenResolveFormat(desc->surfaceFormat, &format, &order)) {
        return XG_UNSUPPORTED;  /* 离屏后端只有 8 位颜色缓冲 */
    }

    void* mem = nullptr;
    XgStatus st = XgMem_Alloc(sizeof(XgOffscreenWindow), &mem);
    if (st != XG_OK) {
        return st;
    }
    XgOffscreenWindow* window = static_cast<XgOffscreenWindow*>(mem);
    memset(window, 0, sizeof(XgOffscreenWindow));
    window->handle = handle;  /* 不透明令牌：后端不铸造、不校验 */
    window->x = desc->x;
    window->y = desc->y;
    window->width = width;
    window->height = height;
    window->bytesPerPixel = 4u;
    window->format = format;
    window->pixelOrder = order;
    window->mapped = false;

    /* 绘制目标：宽或高为 0 ⇒ **没有**绘制目标（不造 1x1 假缓冲） */
    if (width > 0u && height > 0u) {
        void* pixels = nullptr;
        size_t bytes = 0u;
        st = XgI_OffscreenAllocPixels(width, height, 4u, &pixels, &bytes);
        if (st != XG_OK) {
            XgMem_Free(mem);
            return st;
        }
        window->pixels = pixels;
        window->stride = width * 4u;
    }

    if (desc->title != nullptr) {
        st = storeTitle(window, desc->title);
        if (st != XG_OK) {
            XgMem_Free(window->pixels);
            XgMem_Free(mem);
            return st;
        }
    }

    *nativeOut = window;
    return XG_OK;
}

XgStatus XgI_OffscreenWindowDestroy(void* backend, void* native) {
    (void)backend;
    if (native == nullptr) {
        return XG_STALE_HANDLE;
    }
    XgOffscreenWindow* window = windowOf(native);
    XgMem_Free(window->title);
    XgMem_Free(window->pixels);
    XgMem_Free(window);
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 窗口：显隐
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_OffscreenWindowShow(void* backend, void* native, uint32_t flags) {
    (void)backend;
    if (native == nullptr) {
        return XG_STALE_HANDLE;
    }
    if (flags != 0u) {
        return XG_BAD_PARAM;  /* 保留位必须为 0 */
    }
    XgOffscreenWindow* window = windowOf(native);
    window->mapped = true;
    return XG_OK;
}

XgStatus XgI_OffscreenWindowHide(void* backend, void* native) {
    (void)backend;
    if (native == nullptr) {
        return XG_STALE_HANDLE;
    }
    XgOffscreenWindow* window = windowOf(native);
    window->mapped = false;
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 窗口：标题
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_OffscreenWindowSetTitle(void* backend, void* native, const char* utf8) {
    (void)backend;
    if (native == nullptr) {
        return XG_STALE_HANDLE;
    }
    return storeTitle(windowOf(native), utf8);
}

XgStatus XgI_OffscreenWindowAskTitle(void* backend, void* native, char* buf, int32_t cap,
                                     int32_t* len) {
    (void)backend;
    if (native == nullptr) {
        return XG_STALE_HANDLE;
    }
    return deliverTitle(windowOf(native), buf, cap, len);
}

/* ───────────────────────────────────────────────────────────────────────────
 * 窗口：几何
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_OffscreenWindowSetBounds(void* backend, void* native, int32_t x, int32_t y,
                                      int32_t width, int32_t height) {
    if (backend == nullptr || native == nullptr) {
        return XG_BAD_PARAM;
    }
    if (width < 0 || height < 0) {
        return XG_BAD_PARAM;
    }
    const uint32_t newWidth = static_cast<uint32_t>(width);
    const uint32_t newHeight = static_cast<uint32_t>(height);
    if (newWidth > XG_OFFSCREEN_MAX_DIMENSION || newHeight > XG_OFFSCREEN_MAX_DIMENSION) {
        return XG_RANGE;
    }
    XgOffscreenWindow* window = windowOf(native);
    if (newWidth != window->width || newHeight != window->height) {
        /* 重建绘制目标：先建新的再建旧的 ⇒ 分配失败时旧缓冲保持有效 */
        void* pixels = nullptr;
        size_t bytes = 0u;
        if (newWidth > 0u && newHeight > 0u) {
            const XgStatus st =
                XgI_OffscreenAllocPixels(newWidth, newHeight, window->bytesPerPixel, &pixels, &bytes);
            if (st != XG_OK) {
                return st;  /* 旧几何与旧缓冲均保持有效（回滚语义） */
            }
        }
        XgMem_Free(window->pixels);
        window->pixels = pixels;
        window->width = newWidth;
        window->height = newHeight;
        window->stride = (newWidth > 0u) ? newWidth * window->bytesPerPixel : 0u;
        window->rebuildCount += 1u;

        /* 绘制目标已重建 ⇒ 排入原始事件（**平台层不造 XgEvent**） */
        XgRawEvent event;
        memset(&event, 0, sizeof(event));
        event.kind = XG_RAW_EVENT_WINDOW_RESIZED;
        event.window = window->handle;
        event.x = x;
        event.y = y;
        event.width = width;
        event.height = height;
        event.timeUs = 0u;  /* 离屏后端无事件时钟 ⇒ 时间戳未知，不编造 */
        enqueueRaw(backendOf(backend), &event);
    }
    window->x = x;
    window->y = y;
    return XG_OK;
}

XgStatus XgI_OffscreenWindowAskBounds(void* backend, void* native, int32_t* x, int32_t* y,
                                      int32_t* width, int32_t* height) {
    (void)backend;
    if (native == nullptr || x == nullptr || y == nullptr || width == nullptr || height == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgOffscreenWindow* window = windowOf(native);
    *x = window->x;
    *y = window->y;
    *width = static_cast<int32_t>(window->width);
    *height = static_cast<int32_t>(window->height);
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 窗口：状态位与原生句柄
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_OffscreenWindowAskState(void* backend, void* native, uint32_t* state) {
    (void)backend;
    if (native == nullptr || state == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgOffscreenWindow* window = windowOf(native);
    /* 平台侧只报映射状态；LOST/FOCUSED 是内核语义，由内核持有 */
    uint32_t bits = 0u;
    if (window->mapped) {
        bits |= XG_WINDOW_STATE_VISIBLE;
    }
    *state = bits;
    return XG_OK;
}

XgStatus XgI_OffscreenWindowAskNative(void* backend, void* native, const void** out) {
    (void)backend;
    if (native == nullptr) {
        return XG_STALE_HANDLE;
    }
    (void)out;
    /* 离屏后端没有真实窗口 ⇒ **不写出参**、不返回伪指针（伪指针会被当 HWND 用） */
    return XG_UNSUPPORTED;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 白盒：取绘制目标（诊断与测试用）
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_OffscreenWindowPixels(void* native, const void** outPixels) {
    if (native == nullptr || outPixels == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgOffscreenWindow* window = windowOf(native);
    *outPixels = window->pixels;  /* borrowed：**随尺寸变更失效**（重建即释放旧
                                     缓冲），并随窗口销毁失效 */
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 事件源：把原始事件沿 L1 → L5 通道送出
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_OffscreenPumpEvents(void* backend, int32_t timeoutMs, int32_t* handled) {
    if (backend == nullptr || handled == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 离屏后端没有事件源可等 ⇒ 立即返回（**绝不**阻塞 UI 线程，04 篇 §8.2） */
    (void)timeoutMs;
    XgOffscreenBackend* instance = backendOf(backend);
    int32_t sent = 0;
    while (instance->rawCount > 0u) {
        const XgStatus st = XgI_PlatformPostRawEvent(&instance->rawQueue[instance->rawHead]);
        if (st != XG_OK) {
            if (!XgI_PlatformHasEventSink()) {
                /* **无人注册注入口** ⇒ 事件留在队列里等它注册；**不**假装送达
                   （`handled` 不增，事件也不丢）。 */
                break;
            }
            /* ⚠ **注入口拒绝**（P-10）⇒ **丢弃**该事件并计入 `rawDropped`，
               然后**继续**送下一条：拒绝者若恒拒某事件，把它留在队头会
               **永久堵住整个队列**（后续事件一条也送不出去，且每次 pump 都在
               重复投递同一条毒事件）。⇒ 队头毒事件不得阻塞队列。 */
            instance->rawHead = (instance->rawHead + 1u) % XG_OFFSCREEN_RAW_QUEUE_CAP;
            instance->rawCount -= 1u;
            instance->rawDropped += 1u;  /* 如实计数：丢了几条 */
            continue;
        }
        instance->rawHead = (instance->rawHead + 1u) % XG_OFFSCREEN_RAW_QUEUE_CAP;
        instance->rawCount -= 1u;
        ++sent;
    }
    *handled = sent;
    return XG_OK;
}
