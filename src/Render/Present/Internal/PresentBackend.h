/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PresentBackend.h
 *  模块:   render（L4 渲染与合成） / present（呈现策略）
 *  职责:   L4 后端呈现策略的层内入口：注入时刻源与刷新间隔、读呈现统计
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **公共面没有"设置刷新间隔/读呈现次数"的入口**：Backend.h 只给了
 *      XgBackend_SetPresentMode（选模式）。本头补两个**层内**入口——配置呈现
 *      策略（时刻源 ＋ **呈现环境**）与读呈现统计——使呈现决策既能接进真实呈
 *      现路径，又能被白盒测试用假时钟逐帧断言。**配置里没有"刷新间隔"旋钮**：
 *      间隔由**呈现环境**（显示器刷新率）推导（XgPresent_IntervalNsFromEnv）⇒
 *      宿主**不能**配出"限到 N FPS"那种限流器（07 篇 §6.5 明禁）⇒ 节奏只由
 *      「模式 ＋ 显示器」决定。
 *
 *      **读点缺失才是缺陷的根**：改前呈现模式只有写点、没有读点 ⇒
 *      SetPresentMode 静默无效（设 IMMEDIATE 与设 VSYNC 行为完全相同）。本
 *      头提供读数（presentedFrames/skippedFrames ＋ 分类计数 ＋ 降级计数 ＋ 下
 *      一次可呈现时刻），使"模式是否生效""降级是否发生""下一个刷新槽何时"**可
 *      被观测**，而不是靠"调用返回 XG_OK"自证。
 *
 *      **层内私有**：只在本层与白盒测试可见；公共面零新增 ⇒ ABI 零漂移。宿主
 *      若要设置刷新率或读呈现统计，仍需负责人裁定是否补公共 API（登记项）。
 *------------------------------------------------------------------------------
 *  依赖:   core/handle、core/status、render/backend、render/present（层内）
 *  导出:   XgPresentConfig、XgPresentStats、XgRenderPresent_Configure、
 *          XgRenderPresent_AskStats
 *  不变量: 配置后端与后端亲和线程一致；配置会重置对齐锚点（下次提交必呈现）；
 *          统计读数与提交序列一一对应；skippedNoChange ＋ skippedInterval
 *          恒等于 skippedFrames
 *  线程:   thread-affine（与后端同亲和线程；跨线程返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-L4：呈现决策接线与读点）
 *      2026-10-25  rev2  配置项的 intervalNs 换成**呈现环境**（env：垂直同步能力
 *                      ＋ 刷新率）⇒ 宿主不再能配"限到 N FPS"的限流器（07 篇 §6.5）；
 *                      统计补分类计数（无内容/未到间隔/降级）＋ 下一可呈现时刻
 *                      （W-VSYNC）
 *============================================================================*/
#ifndef XGUI_RENDER_PRESENT_INTERNAL_PRESENTBACKEND_H
#define XGUI_RENDER_PRESENT_INTERNAL_PRESENTBACKEND_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/Backend.h"
#include "Render/Present/Internal/PresentDecision.h"
#include "Render/Present/Internal/PresentEnv.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 呈现配置（层内注入点）。
typedef struct XgPresentConfig {
    XgPresentClockFn clock;      ///< 时刻源（为空 ⇒ 缺省 steady_clock）
    void*            clockUser;  ///< 时刻源上下文（透传给 clock）
    XgPresentEnv     env;        ///< 呈现环境（垂直同步能力 ＋ 刷新率 ⇒ 刷新间隔）
} XgPresentConfig;

/// 呈现统计（层内读数）：呈现次数、跳过次数与上次呈现时刻。
typedef struct XgPresentStats {
    uint64_t presentedFrames;   ///< 已呈现帧数
    uint64_t skippedFrames;     ///< 已跳过帧数（未到刷新间隔 ＋ 本帧无内容）
    uint64_t skippedNoChange;   ///< 其中：因**本帧无内容**跳过（不占刷新槽）
    uint64_t skippedInterval;   ///< 其中：因**未到刷新间隔**跳过
    uint64_t degradedFrames;    ///< 因**无垂直同步能力**而降级呈现的帧数
    int64_t  lastPresentNs;     ///< 上一次呈现时刻（纳秒）
    int64_t  nextPresentNs;     ///< 下一次允许呈现的最早时刻（纳秒）
    bool     hasLastPresent;    ///< 是否已有呈现（对齐锚点是否已建立）
} XgPresentStats;

/**
 * @brief 配置后端的呈现策略（**层内入口**）。
 * @param[in] backend 后端句柄。
 * @param[in] cfg     呈现配置（时刻源 ＋ 刷新间隔）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM       backend/cfg 为空。
 * @retval XG_STALE_HANDLE    句柄悬空。
 * @retval XG_WRONG_THREAD    跨线程访问。
 * @note **重置对齐锚点**：配置会使"上次呈现时刻"失效 ⇒ 下一次提交必呈现
 *       （否则旧锚点与新间隔不自洽）。
 */
XgStatus XgRenderPresent_Configure(XgHandle backend, const XgPresentConfig* cfg);

/**
 * @brief 读后端的呈现统计（**层内入口**）。
 * @param[in]  backend 后端句柄。
 * @param[out] out     呈现统计（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    backend/out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 */
XgStatus XgRenderPresent_AskStats(XgHandle backend, XgPresentStats* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_PRESENT_INTERNAL_PRESENTBACKEND_H */
