/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   SurfaceImpl.h
 *  模块:   platform（L1 平台抽象） / internal（私有契约：表面、后端与变换）
 *  职责:   离屏表面实现、后端操作表、后端发现链与设备变换绑定的私有契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **为什么要有这个私有头**：公共头是冻结的 C ABI 面，而"像素缓冲归谁"、
 *      "尺寸变更怎么报告"、"窗口的设备变换从哪来"这三件事在公共头里没有表达位置。
 *      塞进公共头会破坏冻结面，故由 L1 内部承载；守住一条底线：**公共 API 能
 *      问出的事实，公共 API 一律能问**，私有面只承载公共面表达不了的部分。
 *
 *      **像素缓冲由表面自持（owned）**：`XgSurfaceDesc` 没有像素指针字段，调用方
 *      无法自带缓冲（契约缺口）。缓冲走注入分配器，以 **borrowed** 语义经
 *      `XgSurface_AskNativeHandle` 交出——调用方禁止释放，随表面销毁即失效。
 *
 *      **尺寸变更 = 重建 + 明确报告**：不原地扩容（旧缓冲的内容与新尺寸错配），
 *      而是另建缓冲、释放旧缓冲，递增重建计数并回报新尺寸/步长/格式，
 *      调用方据此知道"像素内容已被重置"，而不是拿到一个悄悄变样的表面。
 *
 *      **后端发现不做静默降级**：显式指定的后端不可用即返回
 *      `XG_PLATFORM_NO_BACKEND` 并给出原因；自动探测链走完同样返回该码。
 *      回退到离屏后端时，后端名必须带上回退原因（04 篇 §4.3）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、platform/{display,surface,theme,cursor,clipboard,inputdevice,hidpi}
 *  导出:   （私有，非公共 ABI 面）XgI_* 内部函数
 *  不变量: 表面记录与后端记录一一对应；重建计数单调不减；变换表内 scale > 0
 *  线程:   ctx-confined（平台实例属调用 Initialize 的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：离屏表面 + 后端发现链）
 *============================================================================*/
#ifndef XGUI_PLATFORM_INTERNAL_SURFACEIMPL_H
#define XGUI_PLATFORM_INTERNAL_SURFACEIMPL_H

#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Platform/Clipboard.h"
#include "XGUI/Platform/Cursor.h"
#include "XGUI/Platform/Display.h"
#include "XGUI/Platform/HiDpi.h"
#include "XGUI/Platform/InputDevice.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Surface.h"
#include "XGUI/Platform/Theme.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 表面像素序（私有；公共面以格式位表达，见 XG_SURFACE_FORMAT_*） ──────── */
#define XG_PIXEL_ORDER_RGBA 1u  ///< 字节序 R,G,B,A
#define XG_PIXEL_ORDER_BGRA 2u  ///< 字节序 B,G,R,A

/* ── 句柄分区号（跨 kind 隔离：Core 对象表用 0，平台对象自 1 起） ───────── */
#define XG_PARTITION_SURFACE 1u  ///< 绘制表面
#define XG_PARTITION_DISPLAY 2u  ///< 显示器
#define XG_PARTITION_THEME   3u  ///< 主题
#define XG_PARTITION_CURSOR  4u  ///< 光标
/* 窗口表**单开分区 6**（不挂共享组 G-1）：窗口句柄会被传给 L8/L9（窗口枚举、
   存活判据）⇒ 住在共享组里"跨层句柄"这件事**难以自证** ⇒ 负责人裁定单开分区。
   跨类误传（把表面句柄当窗口句柄）由**分区闸门**直接拦下 ⇒ XG_STALE_HANDLE。
   权威表：txt/XGUI/11 篇 §6.4（分区 6 / 共享组 = — / 定义位置 = 本文件）。
   ⚠ **私有分区常量一律 `k` 前缀**（kRenderPartition / kLayoutPartition /
     kPartitionSheet / kFontPartition …）：`XG_` 前缀是**公共头**标识符的约定，
     私有常量用它会让设计篇无法引用（ifacecheck 把 `XG_` 前缀当公共标识符）。 */
constexpr uint32_t kWindowPartition = 6u;  ///< 顶层窗口表分区（单占用者；分区 6）

/* ── 两段式文本交付 ─────────────────────────────────────────────────────── */

/**
 * 交付一段文本给调用方（两段式：buf 为空只报长度；容量不足报 XG_OVERFLOW）。
 * @param[out] buf  接收缓冲（可空 = 只问长度）
 * @param[in]  cap  缓冲字节数
 * @param[out] len  需求长度（含结尾 NUL）或实际长度（不含 NUL）
 * @param[in]  text 源文本（不可空）
 * @return XG_OK / XG_OVERFLOW / XG_BAD_PARAM
 */
static inline XgStatus XgI_CopyTwoStage(char* buf, int32_t cap, int32_t* len, const char* text) {
    if (text == nullptr) {
        text = "";
    }
    int32_t need = 0;
    while (text[need] != '\0') {
        ++need;
    }
    ++need;  /* 需求长度含结尾 NUL */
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
    int32_t i = 0;
    while (i < need) {
        buf[i] = text[i];
        ++i;
    }
    if (len != nullptr) {
        *len = need - 1;
    }
    return XG_OK;
}

/* ── 表面几何快照（私有） ───────────────────────────────────────────────── */
typedef struct XgSurfaceGeometry {
    uint32_t width;         ///< 宽（物理像素）
    uint32_t height;        ///< 高（物理像素）
    uint32_t bytesPerPixel;  ///< 每像素字节数
    uint32_t stride;        ///< 行跨度（字节）
    uint32_t format;        ///< 实际格式位（像素序在格式位里）
    uint32_t pixelOrder;    ///< 像素序（XG_PIXEL_ORDER_*）
    uint32_t rebuildCount;  ///< 缓冲重建次数（尺寸变更计数）
    size_t   byteSize;      ///< 缓冲总字节数
} XgSurfaceGeometry;

/* ── 后端操作表（私有；公共面不暴露后端类型，见 20 篇纪律 1） ───────────── */
typedef struct XgBackendOps {
    const char* name;  ///< 后端自述名（如 "offscreen"）
    uint64_t    caps;  ///< 后端能力位（分域，见 XG_PLATFORM_CAP_*）

    XgStatus (*create)(void** backendOut);   ///< 创建后端实例
    void      (*destroy)(void* backend);     ///< 销毁后端实例

    int32_t  (*displayCount)(void* backend);
    XgStatus (*displayInfo)(void* backend, int32_t index, XgDisplayDesc* out);

    XgStatus (*surfaceCreate)(void* backend, const XgSurfaceDesc* desc,
                              void** nativeOut, XgSurfaceGeometry* geom);
    XgStatus (*surfaceDestroy)(void* backend, void* native);
    XgStatus (*surfaceResize)(void* backend, void* native, uint32_t width,
                              uint32_t height, XgSurfaceGeometry* geom);
    XgStatus (*surfacePresent)(void* backend, void* native, uint32_t flags);
    XgStatus (*surfaceAskLost)(void* backend, void* native, bool* lost);
    const void* (*surfaceNative)(void* backend, void* native);  ///< borrowed
} XgBackendOps;

/* ── 后端描述（注册表条目） ─────────────────────────────────────────────── */
typedef struct XgBackendEntry {
    const char*         name;       ///< 后端名（探测与回退链的键）
    uint64_t            caps;       ///< 后端能力位
    bool                available;  ///< 本批次是否已实现
    const char*         note;       ///< 不可用原因（供诊断文本）
    const XgBackendOps* ops;        ///< 操作表（available 为真时有效）
} XgBackendEntry;

/* ── 离屏后端操作表（Offscreen.cpp 提供） ───────────────────────────────── */
const XgBackendOps* XgI_OffscreenOps(void);

/* ── 定长文本工具（内核禁动态字符串；所有文本缓冲长度都已知或有上限） ─── */

/** 定长拷贝（总是 NUL 结尾；超长部分被截断） */
static inline void XgI_CopyText(char* dst, int32_t cap, const char* src) {
    if (dst == nullptr || cap <= 0) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    int32_t i = 0;
    while (i < cap - 1 && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

/** 定长追加（len 为当前长度；返回后 len 为新长度） */
static inline void XgI_AppendText(char* dst, int32_t cap, int32_t* len, const char* src) {
    if (dst == nullptr || cap <= 0 || len == nullptr || src == nullptr) {
        return;
    }
    int32_t i = *len;
    int32_t s = 0;
    while (i < cap - 1 && src[s] != '\0') {
        dst[i] = src[s];
        ++i;
        ++s;
    }
    dst[i] = '\0';
    *len = i;
}

/* ── 后端发现链（Registry） ─────────────────────────────────────────────── */

/**
 * 选择后端：显式指定优先，否则走"平台默认探测链 → 回退链"。
 * @param[in]  requestedName 期望的后端名；NULL = 自动选择
 * @param[in]  requiredCaps  宿主硬需求能力位（不满足即判不匹配）
 * @param[out] outEntry      选中的后端条目
 * @param[out] reason        回退原因文本（无回退时为空串）
 * @param[in]  reasonCap     原因缓冲字节数
 * @return XG_OK / XG_PLATFORM_NO_BACKEND（无匹配后端，不做静默降级）
 */
XgStatus XgI_BackendSelect(const char* requestedName, uint64_t requiredCaps,
                            const XgBackendEntry** outEntry,
                            char* reason, int32_t reasonCap);

/* ── 表面（平台层持有句柄表；后端持有像素缓冲） ─────────────────────────── */
XgStatus XgI_SurfaceCreate(const XgSurfaceDesc* desc, XgHandle* out);
XgStatus XgI_SurfaceDestroy(XgHandle surface);
XgStatus XgI_SurfaceAskFormat(XgHandle surface, uint32_t* format);
XgStatus XgI_SurfaceAskNative(XgHandle surface, const void** out);
XgStatus XgI_SurfacePresent(XgHandle surface, uint32_t flags);
XgStatus XgI_SurfaceAskLost(XgHandle surface, bool* lost);

/** 尺寸变更：重建缓冲并明确回报新几何（私有；公共头无对应 API，见契约缺口） */
XgStatus XgI_SurfaceResize(XgHandle surface, uint32_t width, uint32_t height,
                            XgSurfaceGeometry* out);
XgStatus XgI_SurfaceAskGeometry(XgHandle surface, XgSurfaceGeometry* out);
int32_t  XgI_SurfaceCount(void);
void     XgI_SurfaceShutdown(void);

/* ── 表面快照（私有；诊断快照用） ───────────────────────────────────────── */
typedef struct XgSurfaceSnapshot {
    XgHandle handle;
    uint32_t width;        ///< 宽（物理像素）
    uint32_t height;       ///< 高（物理像素）
    uint32_t format;       ///< 实际格式位
    bool     lost;         ///< 是否已失效
} XgSurfaceSnapshot;

/** 取第 index 个表面（含已失效者）的快照（诊断用）。 */
XgStatus XgI_SurfaceSnapshot(int32_t index, XgSurfaceSnapshot* out);

/* ── 窗口（平台层持有句柄表；平台无关的状态机） ─────────────────────────── */

/**
 * 窗口快照（私有）。
 * @note 公共面已有窗口枚举（`XgWindow_AskCount/AskInfo`）⇒ 本快照是那套遍历的
 *       **内部载体**（公共导出只做薄封装，**不另写一份遍历**）。
 *       `title` 为 **borrowed** 指针（随窗口销毁失效，调用方禁止释放）——
 *       公共面 `XgWindowInfo` 不含标题（标题走 `XgWindow_AskTitle` 的两段式）。
 */
typedef struct XgWindowSnapshot {
    XgHandle    handle;
    uint32_t    flags;          ///< 窗口标志位（XG_WINDOW_FLAG_*）
    uint32_t    state;          ///< 状态位（XG_WINDOW_STATE_*）
    uint32_t    surfaceFormat;  ///< 期望的表面格式位
    int32_t     x;              ///< 左（逻辑像素）
    int32_t     y;              ///< 上（逻辑像素）
    int32_t     width;          ///< 宽（逻辑像素）
    int32_t     height;         ///< 高（逻辑像素）
    XgHandle    parent;         ///< 逻辑父窗口（空 = 顶层）
    const char* title;          ///< 标题（borrowed；可空）
    bool        hasNative;      ///< 是否有平台原生句柄
} XgWindowSnapshot;

/** 存活窗口数（**不含**已丢失者：窗口丢失即"不再存活"，见公共头状态迁移约定）。 */
int32_t  XgI_WindowLiveCount(void);

/** 窗口表条目数（**含**已丢失者：诊断用）。 */
int32_t  XgI_WindowCount(void);

/**
 * 取第 index 个**存活**窗口的快照。
 * @param[in]  index 下标（0 .. XgI_WindowLiveCount()-1；与公共面枚举同一空间）。
 * @param[out] out   快照（失败时不写）。
 * @return XG_OK / XG_BAD_PARAM（out 空）/ XG_RANGE（index 越界）
 * @note 已丢失（平台已销毁）的窗口**不在**枚举内——与公共面"存活窗口"口径一致。
 */
XgStatus XgI_WindowSnapshot(int32_t index, XgWindowSnapshot* out);

/**
 * 标记窗口"已被平台销毁"（状态迁移，**不可逆**）。
 * @param[in] window 目标窗口。
 * @return XG_OK / XG_STALE_HANDLE（句柄悬空）/ XG_WRONG_THREAD（跨线程）
 * @note 平台后端上报窗口丢失（用户注销、显示器热插拔迁走、宿主崩溃）时调用；
 *       标记后句柄仍可查询，但一切改变平台状态的操作返回 XG_PLATFORM_WINDOW_LOST。
 */
XgStatus XgI_WindowMarkLost(XgHandle window);

/** 平台关闭时清扫窗口表（释放标题与槽位）。 */
void     XgI_WindowShutdown(void);

/* ── 设备变换绑定（HiDPI 是唯一的坐标折算点） ──────────────────────────── */
XgStatus XgI_HiDpiBind(XgHandle window, const XgDeviceTransform* transform);
void    XgI_HiDpiUnbind(XgHandle window);
XgStatus XgI_HiDpiLookup(XgHandle window, XgDeviceTransform* out);
void    XgI_HiDpiShutdown(void);

/* ── 平台实例访问 ───────────────────────────────────────────────────────── */
bool               XgI_PlatformReady(void);
const XgBackendOps* XgI_PlatformOps(void);
void*              XgI_PlatformBackend(void);
XgStatus           XgI_PlatformCaps(uint64_t* caps);
XgStatus           XgI_PlatformDisplayHandle(int32_t index, XgHandle* out);
XgStatus           XgI_ThemeHandle(XgHandle* out);

/* ── 内置主题与内置剪贴板（供诊断快照） ─────────────────────────────────── */
uint64_t  XgI_ThemeGeneration(void);
XgStatus  XgI_ClipboardFormatsMask(uint32_t* mask);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_INTERNAL_SURFACEIMPL_H */
