/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Backend.h
 *  模块:   render（L4 渲染与合成） / backend（后端抽象、能力协商与呈现）
 *  职责:   渲染后端的能力位、呈现模式、设备丢失通知与帧提交契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **能力协商而非最低公分母**：抽象层表达"后端支持到什么程度"，由能力位
 *      回答；上层据此选择路径并对不支持项**显式降级**（降级必须记诊断，
 *      否则"为什么这台机器上文字发虚"将无法回答，07 篇 §6.1）。
 *
 *      **呈现模式是互斥枚举，04 篇的呈现标志是可组合位**：本头的
 *      XG_PRESENT_* 是"呈现策略"的互斥选择（一次只处于一种），04 篇
 *      XgSurface_Present 的 XG_SURFACE_PRESENT_* 是"单次呈现请求"的可组合
 *      参数（VSYNC|DISCARD 可同时置位）。二者前缀不同、位空间不同、语义不同，
 *      刻意分层以免同名不同义。
 *
 *      **设备丢失是状态迁移而非错误**：驱动更新、笔记本切换显卡、远程桌面
 *      会话变化都会导致设备丢失，这是必然事件。后端进入 LOST 状态、标记全部
 *      GPU 资源为待重建，下一帧统一重建；**命令流仍然有效**（它描述"要画什么"，
 *      与设备无关）。重建失败则降级到 CPU 光栅后端（07 篇 §10）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/rect、render/paintcmd、
 *          render/rendergraph（仅允许向下依赖）
 *  导出:   XgBackendCaps、XgPresentMode、XgDeviceLostReason、XgGpuTiming、
 *          XgBackend、XgBackend_*、XG_BACKEND_CAP_*
 *  不变量: 能力位只增不减（后端降级由诊断表达，不撤销已声明能力）；
 *          提交后渲染图不可再修改；设备丢失后不得再提交该帧
 *  线程:   thread-affine（后端与 GPU 资源绑定渲染线程；
 *          跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L4 渲染与合成）
 *      2026-10-24  rev2  `QueryCaps` 的 `@param[out]` 补明失败契约（失败不写＝
 *                      E0 通则；成功时写后端实测能力位，无哨兵；注释级，不改签名）
 *============================================================================*/
#ifndef XGUI_RENDER_BACKEND_H
#define XGUI_RENDER_BACKEND_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/RenderGraph.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 后端能力位集合（64 位）[STABLE]
typedef uint64_t XgBackendCaps;

/// 呈现模式（**互斥枚举**：一次只能处于一种模式）[STABLE]
typedef enum XgPresentMode {
    XG_PRESENT_VSYNC     = 0,  ///< 垂直同步（默认）：与显示器刷新对齐
    XG_PRESENT_IMMEDIATE = 1,  ///< 立即呈现：不等 vsync（会撕裂）
    XG_PRESENT_MAILBOX   = 2,  ///< 邮箱：提交后立即返回，显示端取最新（无撕裂、可掉帧）
    XG_PRESENT_FIFO      = 3   ///< 先进先出：像 vsync 但允许排队
} XgPresentMode;

/// 设备丢失原因（后端特定原因码的归一化）[STABLE]
typedef enum XgDeviceLostReason {
    XG_DEVICE_LOST_NONE          = 0,  ///< 未丢失（哨兵）
    XG_DEVICE_LOST_DRIVER_RESET  = 1,  ///< 驱动重置 / TDR
    XG_DEVICE_LOST_ADAPTER_GONE  = 2,  ///< 适配器被移除（笔记本切换显卡）
    XG_DEVICE_LOST_DRIVER_UPGRADE = 3,  ///< 驱动升级
    XG_DEVICE_LOST_SESSION_CHANGE = 4,  ///< 远程桌面 / 会话切换
    XG_DEVICE_LOST_UNKNOWN       = 5   ///< 后端未归类的原因
} XgDeviceLostReason;

/// GPU 计时结果 [STABLE]
typedef struct XgGpuTiming {
    int64_t renderNs;  ///< 渲染耗时（纳秒，来自 GPU 时间戳查询）
    int64_t presentNs; ///< 呈现耗时（纳秒）
} XgGpuTiming;

/// 渲染后端（不透明类型）：设备、队列与资源集
/// 布局私有（src/Render/Backend.cpp）；由对象表持有
typedef struct XgBackend XgBackend;

/// 支持全部 29 个混合模式
#define XG_BACKEND_CAP_BLEND_ALL (1ull << 0)
/// 支持可分离混合（12 个）
#define XG_BACKEND_CAP_BLEND_SEPARABLE (1ull << 1)
/// 支持不可分离混合（4 个）
#define XG_BACKEND_CAP_NONSEPARABLE (1ull << 2)
/// 支持 MSAA
#define XG_BACKEND_CAP_MSAA (1ull << 3)
/// 支持 alpha-to-coverage
#define XG_BACKEND_CAP_ALPHA_TO_COV (1ull << 4)
/// 支持 SDF/MSDF 文本
#define XG_BACKEND_CAP_SDF_TEXT (1ull << 5)
/// 支持 LCD 亚像素文本
#define XG_BACKEND_CAP_LCD_TEXT (1ull << 6)
/// 支持 mipmap
#define XG_BACKEND_CAP_MIPMAP (1ull << 7)
/// 支持各向异性过滤
#define XG_BACKEND_CAP_ANISO_FILTER (1ull << 8)
/// 支持 tile 内存预算（移动端）
#define XG_BACKEND_CAP_TILE_BUDGET (1ull << 9)
/// 支持资源别名
#define XG_BACKEND_CAP_RESOURCE_ALIAS (1ull << 10)
/// 支持 GPU 时间戳查询
#define XG_BACKEND_CAP_TIMESTAMP_QUERY (1ull << 11)
/// 支持命令包（预录制重用）
#define XG_BACKEND_CAP_COMMAND_BUNDLE (1ull << 12)

/**
 * @brief 查询后端能力位。[STABLE]
 * @param[in]  backend 后端句柄。
 * @param[out] caps   能力位集合。**失败时不写**（E0 通则：失败路径出参逐字节
 *                    保持调用方原值）；成功时写出后端的实测能力位（**无哨兵**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM       backend/caps 为空。
 * @retval XG_STALE_HANDLE    句柄悬空。
 * @retval XG_WRONG_THREAD    跨线程访问。
 * @note 能力位只增不减；降级由诊断事件表达，不撤销已声明能力。
 */
XgStatus XgBackend_QueryCaps(XgHandle backend, XgBackendCaps* caps);

/**
 * @brief 提交一帧。[STABLE]
 * @param[in]     backend 后端句柄。
 * @param[in,out] graph  渲染图（提交后不可再修改）。
 * @param[in]     target 目标区域（设备空间）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            backend/graph 为空。
 * @retval XG_RENDER_NO_TARGET     无有效渲染目标。
 * @retval XG_RENDER_BACKEND_LOST  设备丢失（**非致命**：命令流仍有效，资源待重建）。
 * @retval XG_RENDER_PRESENT_FAIL  呈现失败。
 * @retval XG_WRONG_THREAD         跨线程访问。
 */
XgStatus XgBackend_SubmitFrame(XgHandle backend, XgRenderGraph* graph, const XgRectI* target);

/**
 * @brief 设置呈现模式。[STABLE]
 * @param[in] backend 后端句柄。
 * @param[in] mode    呈现模式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    backend 为空或 mode 越界。
 * @retval XG_UNSUPPORTED  该后端不支持此模式（MILD 级，调用方应改用其他模式）。
 * @retval XG_WRONG_THREAD 跨线程访问。
 */
XgStatus XgBackend_SetPresentMode(XgHandle backend, XgPresentMode mode);

/**
 * @brief 重建因设备丢失而失效的 GPU 资源。[STABLE]
 * @param[in] backend 后端句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_RENDER_BACKEND_LOST 重建失败（上层应降级到 CPU 光栅后端）。
 * @retval XG_WRONG_THREAD        跨线程访问。
 * @note 重建时机由渲染线程在下一帧统一处理（11 篇 §5.2）。
 */
XgStatus XgBackend_RebuildResources(XgHandle backend);

/**
 * @brief 查询 GPU 计时。[STABLE]
 * @param[in]  backend 后端句柄。
 * @param[out] out    计时结果。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_UNSUPPORTED  后端不支持时间戳查询（MILD 级）。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @note 计时来自 GPU 时间戳查询，**不得**用 CPU 等待阻塞渲染线程。
 */
XgStatus XgBackend_QueryGpuTiming(XgHandle backend, XgGpuTiming* out);

/**
 * @brief 通知后端设备已丢失。[STABLE]
 * @param[in] backend 后端句柄。
 * @param[in] reason  丢失原因。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM backend 为空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @note 设备丢失**不是错误**（11 篇 §5.2）：后端进入 LOST 状态，标记全部 GPU
 *       资源为待重建；下一帧由 XgBackend_RebuildResources 统一重建。
 *       重建失败时上层应降级到 CPU 光栅后端。
 */
XgStatus XgBackend_NotifyDeviceLost(XgHandle backend, XgDeviceLostReason reason);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_BACKEND_H */
