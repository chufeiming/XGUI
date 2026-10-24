/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Surface.h
 *  模块:   platform（L1 平台抽象） / surface（绘制表面、交换链与呈现）
 *  职责:   绘制表面的创建、呈现与失效查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **表面是"绘制目标"不是"窗口"**：离屏渲染、离屏拾取、渲染缩略图都需要
 *      表面但不需要窗口。二者是一对多关系（一个窗口可有前后台两个表面），
 *      故 Surface 与 Window 是**两个独立抽象**（04 篇 §2.1 R3/R5）。
 *
 *      **表面的尺寸是物理像素**：表面对应后备缓冲，是 GPU 的事实；逻辑像素
 *      只存在于坐标与布局。混淆二者是 HiDPI 路径最常见的错源（04 篇 §6.1）。
 *
 *      **VSync 缺失时必须降级为立即返回，绝不阻塞**：无 VSync 能力的平台
 *      （部分 X11 驱动、部分 Wayland compositor）上阻塞等待会直接卡死 UI
 *      线程。降级不是错误，但对上层须可见（能力位 XG_PLATFORM_CAP_SURFACE_VSYNC）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XgSurfaceDesc、XG_SURFACE_FORMAT_*、XG_SURFACE_USAGE_*、
 *          XG_SURFACE_PRESENT_*、XG_PIXEL_ORDER_*、XgSurfaceGeometry、
 *          XgSurface_Create/Destroy/AskFormat/AskNativeHandle/AskPixelBuffer/
 *          Present/AskLost/AskGeometry/Resize
 *  不变量: 表面尺寸（物理像素）> 0；Present 失败不改变表面有效状态；
 *          同一表面不得并发 Present
 *  线程:   ctx-confined（表面属其创建线程；呈现为同线程同步操作）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L1 平台抽象）
 *      2026-10-23  rev2  **追加** `XgSurface_AskPixelBuffer`（批次 3 公共面冻结）：
 *                      **CPU 可见像素缓冲**的唯一公共通路（离屏渲染/缩略图/
 *                      黄金快照都要它）⇒ 公共面此前**没有**这条路，宿主无法
 *                      从离屏表面取像素（P-4 的波及面）。**只追加**，不改既有签名。
 *                      措辞按**后端能力**表述：`XG_PLATFORM_NO_SURFACE` 只在**该表面
 *                      确无** CPU 像素时返回（离屏后端的表面是进程内存 ⇒ 有）。
 *      2026-10-24  rev3  「导出」字段订正：删除冗余虚构类型 `XgSurfaceFormat`、
 *                      `XgSurfaceUsage`（真实宏族 `XG_SURFACE_FORMAT_*` /
 *                      `XG_SURFACE_USAGE_*` 已在列）
 *      2026-10-24  rev4  **追加**（批次 9b 公共面冻结 · 议题三）：
 *                      `XgSurfaceGeometry` 由**层内私有头迁入本头** —— 公共面是
 *                      **唯一定义处**（私有头另写一份即成"同名两份真相"：两处漂移
 *                      时编译期不报错、运行期行为不一致）；像素序宏 `XG_PIXEL_ORDER_*`
 *                      一并迁入（通道序代码**已是公共 ABI** ⇒ 值域必须**可公开
 *                      解读**，否则公共面就带上一个宿主读不懂的字段）。
 *                      另**纯追加**两个导出 `XgSurface_AskGeometry` /
 *                      `XgSurface_Resize`（薄转发层内既有实现，**不落桩**）。
 *                      **不改任何既有签名/字段/枚举值** ⇒ 结构体字段布局逐字不变。
 *============================================================================*/
#ifndef XGUI_PLATFORM_SURFACE_H
#define XGUI_PLATFORM_SURFACE_H

#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 表面格式位（值即 ABI，只追加不复用） ──────────────────────────────── */
#define XG_SURFACE_FORMAT_R8G8B8A8     0x0001u  ///< 8 位无符号 RGBA
#define XG_SURFACE_FORMAT_B8G8R8A8     0x0002u  ///< 8 位无符号 BGRA
#define XG_SURFACE_FORMAT_R16G16B16A16 0x0004u  ///< 16 位/通道 RGBA
#define XG_SURFACE_FORMAT_SRGB         0x0008u  ///< sRGB 色彩空间
#define XG_SURFACE_FORMAT_DEPTH24      0x0010u  ///< 24 位深度缓冲
#define XG_SURFACE_FORMAT_STENCIL8     0x0020u  ///< 8 位模板缓冲
#define XG_SURFACE_FORMAT_MSAA4        0x0040u  ///< 4× 多重采样抗锯齿

/* ── 表面用途位（值即 ABI，只追加不复用） ──────────────────────────────── */
#define XG_SURFACE_USAGE_RENDER     0x0001u  ///< 作为渲染目标
#define XG_SURFACE_USAGE_PRESENT    0x0002u  ///< 可呈现到屏幕
#define XG_SURFACE_USAGE_READBACK   0x0004u  ///< 可回读像素
#define XG_SURFACE_USAGE_WINDOW     0x0008u  ///< 绑定到窗口（窗口表面）

/* ── 呈现标志位（可组合；与"呈现模式"枚举互为不同概念） ───────────────── */
#define XG_SURFACE_PRESENT_VSYNC   0x00000001u  ///< 等待下一次垂直同步
#define XG_SURFACE_PRESENT_DISCARD 0x00000002u  ///< 丢弃本帧内容（省带宽）
#define XG_SURFACE_PRESENT_RECT    0x00000004u  ///< 只呈现指定区域

/// 表面描述（版本化：structSize 打头）
typedef struct XgSurfaceDesc {
    int32_t  structSize;   ///< **必须** = sizeof(XgSurfaceDesc)（向前兼容守卫）
    uint32_t width;        ///< 宽（**物理像素**，对应后备缓冲）
    uint32_t height;       ///< 高（**物理像素**，对应后备缓冲）
    uint32_t format;       ///< 格式位（XG_SURFACE_FORMAT_*）
    uint32_t usage;        ///< 用途位（XG_SURFACE_USAGE_*）
    uint8_t  isWindow;     ///< 1 = 窗口表面；0 = 离屏表面
    uint8_t  _pad[3];      ///< 显式填充（保持 8 字节对齐）
} XgSurfaceDesc;

/**
 * @brief 创建绘制表面。[STABLE]
 * @param[in]  desc 表面描述（不可空；structSize 必须为 sizeof(XgSurfaceDesc)）。
 * @param[out] out  新建表面句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            desc 或 out 为空，或 structSize 不匹配。
 * @retval XG_RANGE                width/height 为 0。
 * @retval XG_UNSUPPORTED          请求的格式/用途当前平台不支持（MILD 级）。
 * @retval XG_PLATFORM_NO_SURFACE  后端无法创建表面。
 * @retval XG_PLATFORM_WINDOW_CREATE_FAIL 绑定窗口失败（isWindow=1 时）。
 * @note 尺寸是**物理像素**；逻辑尺寸须由调用方按 scaleFactor 换算。
 * @warning 表面属创建它的线程；跨线程使用返回 XG_WRONG_THREAD。
 * @see XgSurface_Destroy()
 */
XgStatus XgSurface_Create(const XgSurfaceDesc* desc, XgHandle* out);

/**
 * @brief 销毁绘制表面。[STABLE]
 * @param[in] surface 表面句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_IN_USE       表面正在被呈现或仍被窗口绑定。
 * @note 销毁后句柄立即失效；同一表面的原生句柄指针不可再访问。
 * @warning 表面属创建它的线程；跨线程使用返回 XG_WRONG_THREAD。
 * @see XgSurface_Create()
 */
XgStatus XgSurface_Destroy(XgHandle surface);

/**
 * @brief 查询表面实际格式。[STABLE]
 * @param[in]  surface 表面句柄。
 * @param[out] format  实际格式位（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    format 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 后端可能不满足请求的全部格式位；此处返回**实际**格式，调用方据此判定。
 */
XgStatus XgSurface_AskFormat(XgHandle surface, uint32_t* format);

/**
 * @brief 查询表面原生句柄。[STABLE]
 * @param[in]  surface 表面句柄。
 * @param[out] out     原生句柄指针（**borrowed**；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            out 为空。
 * @retval XG_STALE_HANDLE         句柄悬空（世代号不匹配）。
 * @retval XG_PLATFORM_NO_SURFACE  当前平台不暴露原生句柄。
 * @note 所有权为 **borrowed**：随表面失效，**禁止释放**；仅供后端互操作使用。
 */
XgStatus XgSurface_AskNativeHandle(XgHandle surface, const void** out);

/**
 * @brief 取 CPU 可见的像素缓冲（**离屏渲染的唯一公共通路**）。[STABLE]
 * @param[in]  surface   表面句柄。
 * @param[out] outPixels 像素缓冲首地址（**borrowed**；失败时不写）。
 * @param[out] outStride 行跨度（字节；**可空**；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            surface 为空句柄，或 outPixels 为空。
 * @retval XG_STALE_HANDLE         句柄悬空（世代号不匹配）。
 * @retval XG_PLATFORM_NO_SURFACE  该表面**没有** CPU 可见的像素缓冲（**按后端能力
 *                                  判定**：GPU 后端等无 CPU 像素者；本仓离屏后端的
 *                                  表面是进程内存 ⇒ **有** CPU 像素，返 `XG_OK`）。
 * @note ⚠ **这不是"原生句柄"**：像素缓冲**不是**窗口系统句柄 ⇒ 离屏后端**不**发布
 *       `XG_PLATFORM_CAP_SURFACE_NATIVE`（能力位少报与虚报同样是错，04 篇 §3.1），
 *       `XgSurface_AskNativeHandle` 如实报"当前平台不暴露原生句柄"。两者**分工不同**：
 *       本导出给**像素**，那个给**窗口系统句柄**。
 * @note 所有权 **borrowed**：**禁止释放**；⚠ **随尺寸变更失效**（表面换尺寸 ⇒ 重建
 *       缓冲并释放旧缓冲 ⇒ 持有旧指针者会在那一刻悬空）。
 * @note 公共头 `XgSurfaceDesc` **没有**像素指针字段 ⇒ 调用方**不能自带**缓冲
 *       （缓冲由表面自持；04 篇 §11 ① 的采纳项）。
 * @see XgSurface_AskNativeHandle()
 */
XgStatus XgSurface_AskPixelBuffer(XgHandle surface, const void** outPixels,
                                   uint32_t* outStride);

/**
 * @brief 呈现表面内容。[STABLE]
 * @param[in] surface 表面句柄。
 * @param[in] flags   呈现标志（XG_SURFACE_PRESENT_*，可组合）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM             surface 为空句柄。
 * @retval XG_STALE_HANDLE          句柄悬空（世代号不匹配）。
 * @retval XG_PLATFORM_NO_SURFACE   交换链已失效（设备重置/窗口丢失）。
 * @retval XG_RENDER_PRESENT_FAIL   后端呈现失败。
 * @note 无 VSync 能力时，VSYNC 标志**降级为立即返回**（绝不阻塞 UI 线程）。
 * @warning 同一表面不得并发 Present；跨线程使用返回 XG_WRONG_THREAD。
 * @see XgSurface_AskLost()
 */
XgStatus XgSurface_Present(XgHandle surface, uint32_t flags);

/**
 * @brief 查询表面是否已失效。[STABLE]
 * @param[in]  surface 表面句柄。
 * @param[out] lost    是否失效（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    lost 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 两种成因需区分：**窗口丢失**（表面随窗口消失，须销毁窗口）与
 *       **设备/交换链重建**（表面句柄仍有效但后备缓冲失效，须重建表面）。
 */
XgStatus XgSurface_AskLost(XgHandle surface, bool* lost);

/* ── 表面像素序（通道序；值即 ABI，只追加不复用） ──────────────────────────
 * ★ 本族宏**由层内私有头迁入**（批次 9b）：迁移前住在
 *   `src/Platform/Internal/Backend.h` ⇒ 与公共面另写一份即成"同名两份真相"。
 *   迁移后公共面是**唯一定义处**，私有头只 include 本头。
 * ---------------------------------------------------------------------- */
#define XG_PIXEL_ORDER_RGBA 1u  ///< 字节序 R,G,B,A
#define XG_PIXEL_ORDER_BGRA 2u  ///< 字节序 B,G,R,A（蓝绿红 alpha）

/**
 * 表面几何快照（尺寸与缓冲布局的一次性读出）。
 * @note ★ **由层内私有头迁入公共面**（批次 9b · 议题三）：迁移前定义在
 *       `src/Platform/Internal/Backend.h` ⇒ 公共面若**另写一份**同名同构的类型，
 *       两处漂移时**编译期不报错、运行期行为不一致**（最难查的一类缺陷）⇒
 *       公共面是**唯一定义处**，私有头只 include 本头。
 * @note 字段名、字段顺序与类型**逐字不变** ⇒ 结构体布局不变 ⇒ 库内 ABI 不变。
 * @note 尺寸一律是**物理像素**（与 `XgSurfaceDesc` 同口径）；逻辑尺寸须由调用方
 *       按 scaleFactor 换算（04 篇 §6.1）。
 */
typedef struct XgSurfaceGeometry {
    uint32_t width;         ///< 宽（物理像素）
    uint32_t height;        ///< 高（物理像素）
    uint32_t bytesPerPixel;  ///< 每像素字节数
    uint32_t stride;        ///< 行跨度（字节）
    uint32_t format;        ///< 实际格式位（XG_SURFACE_FORMAT_* 位掩码）
    uint32_t pixelOrder;    ///< 像素序（XG_PIXEL_ORDER_*）—— **由 format 推导**：
                            ///<   颜色格式位 R8G8B8A8 ⇒ RGBA、B8G8R8A8 ⇒ BGRA
                            ///<   ⇒ 与 format **保持一致**，不是可独立写的量
    uint32_t rebuildCount;  ///< 缓冲重建次数（尺寸变更计数）
    size_t   byteSize;      ///< 缓冲总字节数
} XgSurfaceGeometry;

/**
 * @brief 查询表面几何快照。[STABLE]
 * @param[in]  surface 表面句柄。
 * @param[out] out     几何快照（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @note **失败不写出参**（失败契约默认档 E0）：失败时 `out` 的内容保持调用方原样
 *       ⇒ 调用方拿不到"半写状态"。
 * @note 读出的是**当前**几何：尺寸变更后旧缓冲被重建 ⇒ 旧像素指针同时失效
 *       （同 `XgSurface_AskPixelBuffer` 的 borrowed 约定）。
 * @see XgSurface_Resize()
 */
XgStatus XgSurface_AskGeometry(XgHandle surface, XgSurfaceGeometry* out);

/**
 * @brief 变更表面尺寸（**重建 ＋ 明确报告**）。[STABLE]
 * @param[in]  surface 表面句柄。
 * @param[in]  width   新宽（物理像素；必须 > 0）。
 * @param[in]  height  新高（物理像素；必须 > 0）。
 * @param[out] out     新几何快照（**不可空**；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            out 为空。
 * @retval XG_RANGE                width 或 height 为 0。
 * @retval XG_STALE_HANDLE         句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD         跨线程访问。
 * @retval XG_PLATFORM_NO_BACKEND  平台未初始化/无后端。
 * @note **失败不写出参**（失败契约默认档 E0）：失败时 `out` 的内容保持调用方原样。
 * @note **尺寸变更 ＝ 重建 ＋ 明确报告**：不原地扩容（旧缓冲内容与新尺寸错配）
 *       ⇒ 旧像素缓冲被释放并重建 ⇒ `rebuildCount` 递增 ⇒ 持有旧缓冲指针者失效。
 * @note `out` **不可空**：尺寸变更必须把新几何**明确报告**给调用方，否则它拿到
 *       的是一个"悄悄变样"的表面（`XG_BAD_PARAM`）。
 * @warning 表面属创建它的线程；跨线程使用返回 XG_WRONG_THREAD。
 * @see XgSurface_AskGeometry()
 */
XgStatus XgSurface_Resize(XgHandle surface, uint32_t width, uint32_t height,
                           XgSurfaceGeometry* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_SURFACE_H */
