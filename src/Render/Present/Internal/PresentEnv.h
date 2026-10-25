/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PresentEnv.h
 *  模块:   render（L4 渲染与合成） / present（呈现环境）
 *  职责:   呈现环境的层内契约：显示器事实（垂直同步能力 ＋ 刷新率）与刷新间隔推导
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **节奏由「呈现模式 ＋ 显示器」共同决定，不由宿主另配的数值决定**：07 篇
 *      §6.5 的 2026-10-24 裁定禁的是「自造一个可配置的帧率限制器」（把 L4 变成
 *      限流闸），而**不是**禁「呈现模式自带节奏语义」⇒ 本层把节奏拆成两个来源：
 *      **模式**决定「要不要对齐刷新槽」，**显示器刷新率**决定「一个槽有多长」
 *      ⇒ 宿主**没有**「限制到 N FPS」这个旋钮（那正是被禁的限流器）。
 *
 *      **无垂直同步能力 ⇒ 降级为「立即呈现」，不得阻塞**：04 篇 §2 规定 VSYNC 在
 *      无 VSync 能力的平台上**必须**降级为立即返回（阻塞等待会卡死 UI 线程）⇒
 *      本层把这条规则落成决策的**一个输入**（hasVsync），而不是等呈现时才撞上
 *      ⇒ 降级**可见**（计数 ＋ 诊断），不是静默的 60 Hz 节流。
 *
 *      **公共面零新增**：呈现模式仍由公共头 Backend.h 的 XgPresentMode 承载；本头
 *      只补「怎么从显示器事实推出节奏」的层内契约 ⇒ ABI 零漂移。**层内私有**：
 *      只在本层与白盒测试可见（17 篇 §1）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status（仅允许向下依赖）
 *  导出:   XgPresentEnv、XG_PRESENT_ENV_SOURCE_PLATFORM、
 *          XG_PRESENT_ENV_SOURCE_INJECTED、XgPresent_IntervalNsFromEnv、
 *          XgPresentEnv_QueryPlatform
 *  不变量: 未知刷新率 ⇒ 缺省 60 Hz；推导出的刷新间隔恒 > 0；查询失败不写失败出参
 *  线程:   thread-safe（纯推导 ＋ 只读平台查询，无共享可变状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（W-VSYNC：呈现环境 ＋ 刷新间隔推导 ＋ 无垂直同步
 *                      能力时的降级来源）
 *============================================================================*/
#ifndef XGUI_RENDER_PRESENT_INTERNAL_PRESENTENV_H
#define XGUI_RENDER_PRESENT_INTERNAL_PRESENTENV_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 呈现环境（显示器事实） ─────────────────────────────────────────────────── */

/// 呈现环境的来源：平台查询（L1 的能力位 ＋ 显示器描述）。
#define XG_PRESENT_ENV_SOURCE_PLATFORM 0u
/// 呈现环境的来源：层内注入（白盒测试与宿主显式指定）。
#define XG_PRESENT_ENV_SOURCE_INJECTED 1u

/**
 * @brief 呈现环境（**显示器事实**：垂直同步能力 ＋ 刷新率）。
 * @note 这是"节奏的另一半"：呈现模式决定**要不要对齐刷新槽**，本结构决定**一个
 *       刷新槽有多长**、以及**有没有垂直同步可用**。
 * @note ⚠ **不是帧率限制器**：refreshHz 是**显示器的刷新率**（显示器客观事实），
 *       不是"宿主想让本应用跑多快"⇒ 宿主据此配出"限到 30 FPS"是**限流器**
 *       （07 篇 §6.5 明禁），而本结构不提供那个旋钮。
 */
typedef struct XgPresentEnv {
    bool     hasVsync;   ///< 是否具备垂直同步能力（false ⇒ VSYNC/FIFO 降级为立即呈现）
    float    refreshHz;  ///< 刷新率（Hz；<= 0 = 未知 ⇒ 取缺省 60 Hz）
    uint32_t source;     ///< 来源标记（XG_PRESENT_ENV_SOURCE_*）
} XgPresentEnv;

/**
 * @brief 由呈现环境推导刷新间隔（**纯函数**）。
 * @param[in] env 呈现环境（可为空 ⇒ 取缺省 60 Hz）。
 * @return 刷新间隔（纳秒；恒 > 0）。
 * @note **未知刷新率 ⇒ 缺省 60 Hz**（07 篇 §6.5：16 ms/帧基线正是 VSync 60 Hz
 *       的预算）⇒ 不猜、不静默用 0（0 会让决策层直接 XG_BAD_PARAM ⇒ 毒化通路）。
 * @note 四舍五入到整数纳秒：60 Hz ⇒ 16666667 ns ＝ 缺省常量（逐位一致 ⇒ 白盒可断言）。
 */
int64_t XgPresent_IntervalNsFromEnv(const XgPresentEnv* env);

/**
 * @brief 查询呈现环境（**平台事实**：垂直同步能力 ＋ 显示器刷新率）。
 * @param[out] out 呈现环境（**失败时不写**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note **平台未就绪不是失败**：平台未初始化或无可用显示器时，垂直同步能力记为
 *       "无"、刷新率记为"未知"（0）⇒ 环境**仍然成立**⇒ 返回 XG_OK。
 * @note ⚠ **只取第 0 号显示器**：后端槽位当前不带"属于哪块屏"的信息（公共面缺口，
 *       见交付报告「提请裁定」）⇒ 多屏不同刷新率时**尚未逐屏区分**。
 */
XgStatus XgPresentEnv_QueryPlatform(XgPresentEnv* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_PRESENT_INTERNAL_PRESENTENV_H */
