/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   SurfaceImpl.h
 *  模块:   platform（L1 平台抽象） / internal（私有契约：表面、窗口与变换）
 *  职责:   离屏表面实现、窗口表与设备变换绑定的私有契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **为什么要有这个私有头**：公共头是冻结的 C ABI 面，而"像素缓冲归谁"、
 *      "窗口的设备变换从哪来"这两件事在公共头里没有表达位置。
 *      塞进公共头会破坏冻结面，故由 L1 内部承载；守住一条底线：**公共 API 能
 *      问出的事实，公共 API 一律能问**，私有面只承载公共面表达不了的部分。
 *      **后端操作表已独立成 `Backend.h`**：vtable（04 篇 §4.2 的形态）、后端条目
 *      与原始事件通道是一组"后端契约"，与"表面的内核句柄表"是两件事 ⇒ 分头
 *      承载，避免本头继续膨胀（目录扇出与可读性都受益）。
 *
 *      **像素缓冲由表面自持（owned）**：`XgSurfaceDesc` 没有像素指针字段，调用方
 *      无法自带缓冲（契约缺口）。缓冲走注入分配器；公共面**有**一条合法的取像素
 *      通路（`XgSurface_AskPixelBuffer`，批次 3 冻结）⇒ 像素**不是**"原生句柄"
 *      （离屏后端不发布 `XG_PLATFORM_CAP_SURFACE_NATIVE`，`XgSurface_AskNativeHandle`
 *      仍如实报"当前平台不暴露原生句柄"）。像素所有权 **borrowed**、
 *      **随尺寸变更失效**。
 *      **尺寸变更 = 重建 + 明确报告**：不原地扩容（旧缓冲的内容与新尺寸错配），
 *      而是另建缓冲、释放旧缓冲，递增重建计数并回报新尺寸/步长/格式，
 *      调用方据此知道"像素内容已被重置"，而不是拿到一个悄悄变样的表面。
 *      （**公共面已有对应导出** `XgSurface_AskGeometry` / `XgSurface_Resize`
 *      ⇒ 本文件只承载其实现；几何类型 `XgSurfaceGeometry` 已迁入公共面）
 *
 *      **后端发现不做静默降级**：显式指定的后端不可用即返回
 *      `XG_PLATFORM_NO_BACKEND` 并给出原因；自动探测链走完同样返回该码。
 *      回退到离屏后端时，后端名必须带上回退原因（04 篇 §4.3）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、
 *          platform/{display,surface,theme,cursor,clipboard,inputdevice,hidpi}、
 *          platform/internal/{backend,text}
 *  导出:   （私有，非公共 ABI 面）XgI_* 内部函数
 *  不变量: 表面记录与后端记录一一对应；重建计数单调不减；变换表内 scale > 0
 *  线程:   ctx-confined（平台实例属调用 Initialize 的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：离屏表面 + 后端发现链）
 *      2026-10-22  rev2  后端操作表/条目/原始事件通道迁出至 `Internal/Backend.h`
 *                      （公共面零改动；不触发 ABI 冻结）
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev4  批次 9b · 议题三：几何类型 `XgSurfaceGeometry` **迁入公共面**
 *                      （`XGUI/Platform/Surface.h`）⇒ 本文件经 `Backend.h` 间接
 *                      include 公共面那一份；本文件声明的两个私有函数成为公共面
 *                      `XgSurface_AskGeometry` / `XgSurface_Resize` 的**转发目标**
 *                      ⇒ 「公共头无对应 API」的旧注释与说明同步订正。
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

#include "Platform/Internal/Backend.h"
#include "Platform/Internal/Text.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 表面像素序：见 `Platform/Internal/Backend.h`（XG_PIXEL_ORDER_*） ──────── */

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

/* ── 定长文本工具：见 `Platform/Internal/Text.h` ─────────────────────────── */

/* ── 表面（平台层持有句柄表；后端持有像素缓冲） ─────────────────────────── */
XgStatus XgI_SurfaceCreate(const XgSurfaceDesc* desc, XgHandle* out);
XgStatus XgI_SurfaceDestroy(XgHandle surface);
XgStatus XgI_SurfaceAskFormat(XgHandle surface, uint32_t* format);
XgStatus XgI_SurfaceAskNative(XgHandle surface, const void** out);
XgStatus XgI_SurfacePresent(XgHandle surface, uint32_t flags);
XgStatus XgI_SurfaceAskLost(XgHandle surface, bool* lost);

/** 尺寸变更：重建缓冲并明确回报新几何（层内实现；公共面 `XgSurface_Resize`
 *  **薄转发**到此 ⇒ 类型 `XgSurfaceGeometry` 已迁入公共面 `XGUI/Platform/Surface.h`） */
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

/**
 * 取窗口的**平台侧对象**（白盒：诊断与测试用）。
 * @param[in]  window 窗口句柄。
 * @param[out] out    平台侧对象指针（无后端对象时写空；失败时不写）。
 * @return XG_OK / XG_BAD_PARAM（out 空）/ XG_STALE_HANDLE（句柄悬空）。
 * @note 平台侧对象由后端创建与销毁 ⇒ **只在窗口存活期间有效**。
 */
XgStatus XgI_WindowBackendObj(XgHandle window, void** out);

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

/**
 * 覆盖当前后端的操作表（**仅测试用**的白盒口子；生产路径恒为 nullptr）。
 * @param[in] ops 覆盖用的操作表（可空 = 撤销覆盖，回到注册表里的那一份）。
 * @note 用途：让单元测试复现**真实后端的能力缺口**（例如"后端没有 show 能力"
 *       ⇒ 公共面读到的可见位必须为 0），而不必为每个缺口各写一个后端。
 * @note 覆盖只在**本次平台实例存活期间**有效；`XgPlatform_Shutdown` 会撤销它
 *       （否则测试里的局部操作表会变成悬空指针）。
 */
void XgI_PlatformSetOpsForTesting(const XgBackendOps* ops);

/* ── 内置主题与内置剪贴板（供诊断快照） ─────────────────────────────────── */
uint64_t  XgI_ThemeGeneration(void);
XgStatus  XgI_ClipboardFormatsMask(uint32_t* mask);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_INTERNAL_SURFACEIMPL_H */
