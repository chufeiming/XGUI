/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AA.h
 *  模块:   draw（L2 绘制与几何） / aa（抗锯齿档位与覆盖率量化）
 *  职责:   几何/文本抗锯齿档位、子扫描线权重表与覆盖率钳位
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **抗锯齿档位分两族**：几何抗锯齿（XgGeometryAAMode）与文本抗锯齿
 *      （XgTextAAMode）**不是同一个东西**——前者决定路径边缘的覆盖率算法，
 *      后者决定字形位图的采样方式。合成一张图元时两者可不同（几何走灰度、
 *      文本走 LCD），但**同一绘制上下文内文本的 AA 模式必须唯一**。
 *
 *      **文本 AA 是上下文级约束，不是逐字形可选项**：MS 的 D1136 明确规定
 *      Direct2D 的文本抗锯齿模式必须与 DirectWrite 的渲染模式严格对齐，否则
 *      DrawGlyphRun 的**渲染结果与 GetGlyphRunWorldBounds 的几何查询结果不
 *      一致**。故 LCD 降级必须整批进行（05 篇 §7.3）。
 *
 *      **4 条子扫描线必须错位加权**：若四条子扫描线各贡献 1/4，水平边会看起来
 *      比斜线粗（同一水平边在 4 个不同子 Y 位置得到相同部分覆盖）。正确做法
 *      是让四条子扫描线的权重之和恒为 256 且逐行递减——权重表由本头统一提供，
 *      实现与测试都从这张表取，避免各处各写一份而漂移（05 篇 §7.2 Q5）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status（仅允许向下依赖）
 *  导出:   XgGeometryAAMode、XgTextAAMode、XgAA_QuerySubsampleWeights、
 *          XgAlpha_CatchOverflow、XG_AA_*
 *  不变量: 子扫描线权重之和恒为 256；XgAlpha_CatchOverflow(256) == 255
 *  线程:   immutable（纯查表，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L2 绘制与几何）
 *============================================================================*/
#ifndef XGUI_DRAW_AA_H
#define XGUI_DRAW_AA_H

#include <stdint.h>

#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 几何抗锯齿档位 [STABLE]
typedef enum XgGeometryAAMode {
    XG_GEOM_AA_NONE     = 0,  ///< 不抗锯齿
    XG_GEOM_AA_GRAY     = 1,  ///< 灰度 AA（默认：Y 4× 超采样 + X 解析）
    XG_GEOM_AA_ANALYTIC = 2   ///< 解析 AA（**首发留位不实现**，见 05 篇 §7.1）
} XgGeometryAAMode;

/// 文本抗锯齿模式（**上下文级**，不可逐字形切换）[STABLE]
typedef enum XgTextAAMode {
    XG_TEXT_AA_NONE  = 0,  ///< 不抗锯齿（位图字体 / 像素风 UI）
    XG_TEXT_AA_GRAY  = 1,  ///< 灰度 AA（8 bit 覆盖率，单通道）
    XG_TEXT_AA_LCD   = 2   ///< 亚像素 AA（RGB 三子像素相位）
} XgTextAAMode;

/// Y 方向超采样位数（2 ⇒ 4 条子扫描线）
#define XG_AA_SUBSAMPLE_SHIFT 2
/// Y 方向子扫描线数
#define XG_AA_SUBSAMPLE_COUNT 4
/// 覆盖率上限（8 bit；累加到 256 必须钳到 255）
#define XG_AA_COVERAGE_MAX 255
/// LCD 亚像素相位数（RGB 三子像素）
#define XG_AA_LCD_PHASE_COUNT 3

/**
 * @brief 取子扫描线权重表。[STABLE]
 * @param[out] weights 权重数组（长度至少 XG_AA_SUBSAMPLE_COUNT；**owned**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM weights 为空。
 * @note 权重之和**恒为 256**（不变式 INV-AA-1）；逐行递减以实现错位补偿，
 *       避免水平边比斜线粗（05 篇 §7.2）。
 */
XgStatus XgAA_QuerySubsampleWeights(uint8_t* weights);

/**
 * @brief 覆盖率累加并钳位（256 → 255）。[STABLE]
 * @param[in] a 累加值（0..256）。
 * @return 钳位后的覆盖率（0..255）。
 * @note 纯函数，无分配。256 映射为 255、255 映射为 255——"完全覆盖"与
 *       "几乎完全覆盖"在 8 bit 量化下本就不可区分（05 篇 §6.4 INV-3）。
 */
uint8_t XgAlpha_CatchOverflow(uint16_t a);

/**
 * @brief 求混合两档覆盖率后的结果覆盖率。[STABLE]
 * @param[in] src  源覆盖率（0..255）。
 * @param[in] dst  目标覆盖率（0..255）。
 * @return 合成后的覆盖率（0..255）。
 * @note 纯函数，无分配。
 */
uint8_t XgAlpha_Compose(uint8_t src, uint8_t dst);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_DRAW_AA_H */
