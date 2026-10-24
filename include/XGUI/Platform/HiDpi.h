/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   HiDpi.h
 *  模块:   platform（L1 平台抽象） / hidpi（缩放因子、坐标映射与取整策略）
 *  职责:   缩放因子的查询、逻辑与物理坐标的映射、缩放取整策略
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **缩放因子是"窗口上的不可变值对象"**：Qt 的 `QHighDpiScaling` 用**全局
 *      静态**保存因子，再由调用点各自调 `mapPositionToNative/FromNative` 折算
 *      （研究篇 §3 指出"每处漏加就是一次坐标错位 bug"）。XGUI 把缩放因子与
 *      原点绑成 `XgDeviceTransform` 挂在窗口上，**单一转换点**、**不可变快照**
 *      ——多线程渲染时旧快照不会读到撕裂的值（10 篇 §3.1 的前置条件）。
 *
 *      **缩放因子必须是 1/4 的整数倍**：字形位图缩放（灰度 AA 到目标尺寸）
 *      若遇任意有理数比例，质量与性能双输。故 `XgHiDpi_RoundScale` 的
 *      `XG_HIDI_ROUND_QUARTER` 是默认模式，`XG_HIDI_ROUND_NONE` 仅在平台明确
 *      支持分数缩放协议（Wayland `fractional-scale-v1`）且能力位
 *      `XG_PLATFORM_CAP_SCALE_FRACTIONAL` 存在时可用（04 篇 §6.4）。
 *
 *      **两套坐标系只有一处转换**：逻辑像素（上层用）与物理像素（GPU 用）。
 *      L1 之外的一切只认逻辑像素；物理像素只出现在绘制表面的尺寸上。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XgDeviceTransform、XgHiDpiRoundMode、XG_HIDI_ROUND_*、
 *          XgHiDpi_Bind/AskScaleFactor/AskPixelRatio/MapToPhysical/MapToLogical/
 *          AskTransform/RoundScale
 *  不变量: XgDeviceTransform::scale > 0；MapToPhysical 与 MapToLogical 互逆
 *  线程:   ctx-confined（变换快照属平台线程；查询为只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L1 平台抽象）
 *      2026-10-24  rev2  **纯追加** `XgHiDpi_Bind(XgHandle, const XgDeviceTransform*)`：
 *                    设备变换的**公共绑定入口**（此前窗口实现方必须调层内私有的
 *                    `XgI_HiDpiBind` ⇒ HiDPI 全线对宿主不可用；绑定后
 *                    `XgHiDpi_AskTransform()` 等查询才有数据）⇒ **不改任何既有签名**。
 *============================================================================*/
#ifndef XGUI_PLATFORM_HIDPI_H
#define XGUI_PLATFORM_HIDPI_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 缩放取整模式（值即 ABI，只追加不复用） ───────────────────────────── */
#define XG_HIDI_ROUND_NONE   0u  ///< 原值（如 1.375）
#define XG_HIDI_ROUND_INTEGER 1u  ///< 向上取整到整数（2.0）
#define XG_HIDI_ROUND_HALF    2u  ///< 取整到 0.5 步进（1.5）
#define XG_HIDI_ROUND_QUARTER 3u  ///< 取整到 0.25 步进（1.25/1.5/1.75，默认）

/// 缩放取整模式（值即 ABI，只追加不复用）
typedef enum XgHiDpiRoundMode {
    XG_ROUND_NONE   = XG_HIDI_ROUND_NONE,   ///< 原值
    XG_ROUND_INTEGER = XG_HIDI_ROUND_INTEGER, ///< 向上取整到整数
    XG_ROUND_HALF    = XG_HIDI_ROUND_HALF,    ///< 取整到 0.5 步进
    XG_ROUND_QUARTER = XG_HIDI_ROUND_QUARTER  ///< 取整到 0.25 步进（默认）
} XgHiDpiRoundMode;

/// 设备变换（不可变快照）：逻辑像素 ↔ 物理像素的唯一折算依据
typedef struct XgDeviceTransform {
    float    scale;           ///< 缩放因子（> 0；物理 = 逻辑 × scale）
    float    originX;         ///< 物理坐标原点 X 偏移（多屏时非零）
    float    originY;         ///< 物理坐标原点 Y 偏移（多屏时非零）
    uint32_t physicalWidth;   ///< 后备缓冲宽（物理像素）
    uint32_t physicalHeight;  ///< 后备缓冲高（物理像素）
} XgDeviceTransform;

/**
 * @brief 绑定窗口的设备变换。[STABLE]
 * @param[in] window    窗口句柄。
 * @param[in] transform 设备变换（scale > 0；绑定失败时不改动既有绑定）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM window 为空、transform 为空，或 transform->scale <= 0。
 * @note 绑定是**覆盖式**的：同一窗口再次绑定即替换旧变换（至多一个绑定项）。
 * @note 绑定后用 XgHiDpi_AskTransform() 读回该快照。
 * @see XgHiDpi_AskTransform()
 */
XgStatus XgHiDpi_Bind(XgHandle window, const XgDeviceTransform* transform);

/**
 * @brief 查询窗口所在显示器的缩放因子。[STABLE]
 * @param[in]  window 窗口句柄。
 * @param[out] out    缩放因子（失败时不写；恒 > 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 窗口跨屏移动时因子可能变化；变化时上层须重排（04 篇 §6.5）。
 * @see XgHiDpi_AskTransform()
 */
XgStatus XgHiDpi_AskScaleFactor(XgHandle window, float* out);

/**
 * @brief 查询窗口的像素比（物理像素 / 逻辑像素）。[STABLE]
 * @param[in]  window 窗口句柄。
 * @param[out] out    像素比（失败时不写；恒 > 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 与 AskScaleFactor 同值，单独提供以便表达"每设备像素"语义。
 * @see XgHiDpi_AskScaleFactor()
 */
XgStatus XgHiDpi_AskPixelRatio(XgHandle window, float* out);

/**
 * @brief 逻辑坐标映射到物理坐标。[STABLE]
 * @param[in]  window 窗口句柄。
 * @param[in]  inX    逻辑坐标 x（逻辑像素）。
 * @param[in]  inY    逻辑坐标 y（逻辑像素）。
 * @param[out] outX   物理坐标 x（失败时不写）。
 * @param[out] outY   物理坐标 y（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    任一出参为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 与 XgHiDpi_MapToLogical 互逆；这是 L1 之外唯一的坐标折算入口。
 * @see XgHiDpi_MapToLogical()
 */
XgStatus XgHiDpi_MapToPhysical(XgHandle window, float inX, float inY,
                                float* outX, float* outY);

/**
 * @brief 物理坐标映射到逻辑坐标。[STABLE]
 * @param[in]  window 窗口句柄。
 * @param[in]  inX    物理坐标 x（物理像素）。
 * @param[in]  inY    物理坐标 y（物理像素）。
 * @param[out] outX   逻辑坐标 x（失败时不写）。
 * @param[out] outY   逻辑坐标 y（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    任一出参为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @see XgHiDpi_MapToPhysical()
 */
XgStatus XgHiDpi_MapToLogical(XgHandle window, float inX, float inY,
                               float* outX, float* outY);

/**
 * @brief 查询窗口的设备变换快照。[STABLE]
 * @param[in]  window 窗口句柄。
 * @param[out] out    设备变换（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 快照**不可变**：多线程渲染可安全持有旧值（10 篇 §3.1 的分离前置条件）。
 * @see XgHiDpi_AskScaleFactor()
 */
XgStatus XgHiDpi_AskTransform(XgHandle window, XgDeviceTransform* out);

/**
 * @brief 按策略取整缩放因子。[STABLE]
 * @param[in]  raw  原始缩放比例（> 0）。
 * @param[in]  mode 取整模式（XgHiDpiRoundMode 之一）。
 * @param[out] out  取整后的因子（失败时不写；恒 > 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空，或 raw <= 0，或 mode 越界。
 * @note XG_HIDI_ROUND_QUARTER 保证结果为 1/4 的整数倍（字形缩放质量前提）。
 * @see XgHiDpiRoundMode
 */
XgStatus XgHiDpi_RoundScale(float raw, uint32_t mode, float* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_HIDPI_H */
