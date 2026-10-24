/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Offscreen.h
 *  模块:   platform（L1 平台抽象） / internal（私有契约：离屏后端的数据形态）
 *  职责:   离屏后端实例、离屏窗口对象与原始事件队列的私有数据契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **离屏窗口 = 离屏表面 ＋ 窗口状态机 ＋ 标题/bounds**：离屏后端没有窗口
 *      系统，它给每个窗口一块**自持的像素缓冲**（绘制目标），并如实维护标题与
 *      几何。窗口的**句柄**仍由内核铸造（分区 6）——后端只拿到一个**不透明令牌**
 *      （内核句柄），用途只有一个：让后端生成的原始事件能带上目标窗口。
 *      **尺寸变更 = 重建 ＋ 明确报告**：与表面同策略（不原地扩容）——旧缓冲的
 *      内容与新尺寸错配，且旧指针可能还在别人手里。重建后**像素内容被重置**，
 *      故同时排入一条 `XG_RAW_EVENT_WINDOW_RESIZED` 原始事件。
 *      ⚠ **旧缓冲的失效时机 = 尺寸变更那一刻**（不是"随窗口销毁"）：重建当场
 *      释放旧缓冲 ⇒ 持有旧指针者**立刻**悬空。契约必须写明这一点，否则调用方
 *      会按"随窗口销毁失效"去缓存它。
 *
 *      **原始事件队列有界**：容量固定（16 条），溢出时**丢最旧**并计数——绝不
 *      无界增长（内核禁动态分配失控）。丢的事件数由 `rawDropped` 如实记录。
*      **毒事件不得堵队列**（P-10）：注入口**恒拒**某事件时，若把它留在队头，
 *      后续事件**一条也送不出去**（且每次 pump 都在重复投递同一条）⇒ 拒绝即
 *      **丢弃并计数**，队列继续前进；而**无人注册注入口**时事件**保留**在队列
 *      里等注入口就位（那时"没人接收"不是"被拒绝"）。
 *
 *      **离屏后端没有原生窗口句柄**：`windowAskNative` 恒返回
 *      `XG_UNSUPPORTED` 且**不写出参**——**绝不返回伪指针**（伪指针会被上层
 *      当真实 HWND/XID 解引用）。能力位同步地**不发布**
 *      `XG_PLATFORM_CAP_WINDOW_NATIVE`。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、platform/internal/backend
 *  导出:   （私有，非公共 ABI 面）XgOffscreenBackend、XgOffscreenWindow
 *  不变量: 原始事件队列长度 <= 容量；离屏窗口的缓冲字节数 = 步长 × 高
 *  线程:   ctx-confined（后端实例属创建它的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（L1 离屏后端落地：窗口对象 ＋ 原始事件队列）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-25  rev3  **注释订正**：`pixelOrder` 字段补注"**由 format 推导**"
 *                      （颜色格式位 `R8G8B8A8` ⇒ RGBA、`B8G8R8A8` ⇒ BGRA）
 *                      ⇒ 原注释未说明两者关系，读者会误以为通道序可独立于格式位
 *                      ⇒ **仅注释**，零 ABI 改动（私有头，本就不在 ABI 面上）
 *============================================================================*/
#ifndef XGUI_PLATFORM_INTERNAL_OFFSCREEN_H
#define XGUI_PLATFORM_INTERNAL_OFFSCREEN_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Platform/Internal/Backend.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 原始事件环形队列容量（有界：溢出丢最旧并计数） ─────────────────────── */
#define XG_OFFSCREEN_RAW_QUEUE_CAP 16u

/* ── 限额（12 篇 §3 的"四类限额"之一：防炸弹输入） ──────────────────────── */
#define XG_OFFSCREEN_MAX_DIMENSION 16384u             /* 单边最大像素数 */
#define XG_OFFSCREEN_MAX_BUFFER_BYTES 268435456u      /* 单缓冲上限 256 MiB */

/* ── 离屏窗口对象（后端侧；内核句柄只作不透明令牌用） ───────────────────── */
typedef struct XgOffscreenWindow {
    void*    pixels;        ///< 绘制目标（owned：**随尺寸变更失效**（重建即释放旧
                           ///< 缓冲）、随窗口销毁释放；宽或高为 0 时为空）
    uint32_t width;         ///< 宽（逻辑像素）
    uint32_t height;        ///< 高（逻辑像素）
    uint32_t bytesPerPixel; ///< 每像素字节数（恒 4：RGBA8/BGRA8）
    uint32_t stride;        ///< 行跨度（字节）
    uint32_t format;        ///< 实际格式位（颜色格式位决定通道序）
    uint32_t pixelOrder;    ///< 像素序（XG_PIXEL_ORDER_*，由 format 推导）
    uint64_t rebuildCount;  ///< 缓冲重建次数
    char*    title;         ///< 平台侧标题（owned；离屏无标题栏，仅作平台侧记录）
    int32_t  titleBytes;    ///< 标题字节数（不含结尾 NUL）
    int32_t  x;             ///< 左（逻辑像素）
    int32_t  y;             ///< 上（逻辑像素）
    XgHandle handle;        ///< 内核窗口句柄（**不透明令牌**：后端不铸造、不校验）
    bool     mapped;        ///< 是否已映射（平台侧）
} XgOffscreenWindow;

/* ── 离屏后端实例 ───────────────────────────────────────────────────────── */
typedef struct XgOffscreenBackend {
    XgThreadId owner;                                ///< 归属线程（ctx-confined）
    XgRawEvent rawQueue[XG_OFFSCREEN_RAW_QUEUE_CAP];  ///< 原始事件队列（环形）
    uint32_t    rawHead;      ///< 队首下标
    uint32_t    rawCount;     ///< 队列长度
    uint32_t    rawDropped;   ///< 因溢出丢弃的事件数（如实计数）
} XgOffscreenBackend;

/* ── 共享工具（表面与窗口共用同一套格式/缓冲规则） ─────────────────────── */

/**
 * 解析表面格式：像素序由格式位决定，**不猜测**。
 * @param[in]  requested 请求的格式位（XG_SURFACE_FORMAT_*）。
 * @param[out] outFormat 实际格式位（未指定颜色格式时默认 RGBA8）。
 * @param[out] outOrder  像素序（XG_PIXEL_ORDER_*）。
 * @return true = 解析成功；false = 本后端不支持该格式组合。
 */
static inline bool XgI_OffscreenResolveFormat(uint32_t requested, uint32_t* outFormat,
                                              uint32_t* outOrder) {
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

/**
 * 分配并清零像素缓冲。
 * @param[in]  width  宽（像素）。
 * @param[in]  height 高（像素）。
 * @param[in]  bytesPerPixel 每像素字节数。
 * @param[out] outPixels 缓冲指针（owned：调用方负责释放）。
 * @param[out] outBytes  缓冲字节数。
 * @return XG_OK / XG_RANGE（超限额）/ XgMem_Alloc 的错误码。
 */
static inline XgStatus XgI_OffscreenAllocPixels(uint32_t width, uint32_t height,
                                                 uint32_t bytesPerPixel, void** outPixels,
                                                 size_t* outBytes) {
    const size_t stride = static_cast<size_t>(width) * static_cast<size_t>(bytesPerPixel);
    const size_t bytes = stride * static_cast<size_t>(height);
    if (bytes > static_cast<size_t>(XG_OFFSCREEN_MAX_BUFFER_BYTES)) {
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

/* ── 离屏后端的窗口类 op 与事件源 op（OffscreenWindow.cpp 提供） ─────────── */

/**
 * 创建平台侧窗口对象（离屏表面 ＋ 标题 ＋ 几何）。
 * @param[in]  backend    后端实例。
 * @param[in]  handle     内核窗口句柄（**不透明令牌**：仅用于原始事件的目标）。
 * @param[in]  desc       窗口描述（不可空）。
 * @param[out] nativeOut  平台侧窗口对象（owned：由 windowDestroy 释放）。
 * @return XG_OK / XG_BAD_PARAM / XG_UNSUPPORTED（格式不支持）/ XG_RANGE（超限额）。
 */
XgStatus XgI_OffscreenWindowCreate(void* backend, XgHandle handle, const XgWindowDesc* desc,
                                   void** nativeOut);
XgStatus XgI_OffscreenWindowDestroy(void* backend, void* native);
XgStatus XgI_OffscreenWindowShow(void* backend, void* native, uint32_t flags);
XgStatus XgI_OffscreenWindowHide(void* backend, void* native);
XgStatus XgI_OffscreenWindowSetTitle(void* backend, void* native, const char* utf8);
XgStatus XgI_OffscreenWindowAskTitle(void* backend, void* native, char* buf, int32_t cap,
                                     int32_t* len);
XgStatus XgI_OffscreenWindowSetBounds(void* backend, void* native, int32_t x, int32_t y,
                                      int32_t width, int32_t height);
XgStatus XgI_OffscreenWindowAskBounds(void* backend, void* native, int32_t* x, int32_t* y,
                                      int32_t* width, int32_t* height);
XgStatus XgI_OffscreenWindowAskState(void* backend, void* native, uint32_t* state);
XgStatus XgI_OffscreenWindowAskNative(void* backend, void* native, const void** out);
XgStatus XgI_OffscreenPumpEvents(void* backend, int32_t timeoutMs, int32_t* handled);

/**
 * 取离屏窗口的绘制目标（白盒：诊断与测试用）。
 * @param[in]  native 平台侧窗口对象（不可空）。
 * @param[out] outPixels 像素缓冲指针（borrowed；宽或高为 0 时为空；失败时不写）。
 * @return XG_OK / XG_BAD_PARAM（出参空）。
 * @note ⚠ **失效时机 = 尺寸变更**（P-12）：改尺寸会重建绘制目标并**当场释放旧
 *       缓冲** ⇒ 旧指针**立刻**悬空（不是"随窗口销毁才失效"）。持有者要么
 *       每次现取，要么自己保证在改尺寸前不再使用它。
 */
XgStatus XgI_OffscreenWindowPixels(void* native, const void** outPixels);

/**
 * 取离屏**表面**的像素缓冲（白盒：诊断与测试用）。
 * @param[in]  native 平台侧表面对象（不可空）。
 * @param[out] outPixels 像素缓冲指针（borrowed；失败时不写）。
 * @return XG_OK / XG_BAD_PARAM（出参空）。
 * @note 公共面**不**提供这条路（P-4）：公共面问的是"原生句柄"，像素缓冲不是
 *       原生句柄 ⇒ `XgSurface_AskNativeHandle` 如实报"当前平台不暴露原生句柄"。
 * @note ⚠ **失效时机 = 尺寸变更**：同窗口绘制目标（重建即释放旧缓冲）。
 */
XgStatus XgI_OffscreenSurfacePixels(void* native, const void** outPixels);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_INTERNAL_OFFSCREEN_H */
