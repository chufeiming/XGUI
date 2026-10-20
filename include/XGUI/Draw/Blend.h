/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Blend.h
 *  模块:   draw（L2 绘制与几何） / blend（混合模式与预乘约束）
 *  职责:   29 种混合模式的定义、Porter-Duff 系数查询与可分离性判定
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **29 个模式是事实标准，不自创子集**：tiny-skia 的 BlendMode 枚举、Canvas 2D
 *      的 globalCompositeOperation、SVG 的 mix-blend-mode 均为同一集合。少一个
 *      模式就少一份与生态互操作的能力（05 篇 §6.1）。
 *
 *      **混合分三类，实现代价差一个数量级**：Porter-Duff 12 算子（固定功能混合
 *      器直接支持）、可分离混合 12 种（GPU 上一次 LUT）、不可分离混合 4 种
 *      （Hue/Saturation/Color/Luminosity，必须做 RGB↔HSL 往返）。实测（研究篇
 *      §13.1）不可分离混合比 Source Over 慢 5.09 倍（tiny-skia SSE2）到
 *      36.21 倍（cairo）——**必须实现正确，但不得承诺性能**。
 *
 *      **不支持时返回错误，绝不静默替换**：把不可分离混合悄悄换成
 *      SOURCE_OVER，会让"效果没出来"变成"效果悄悄变了"，是极难排查的问题。
 *      故后端不支持时返回 XG_DRAW_UNSUPPORTED_BLEND（MILD 级），调用方据能力
 *      探测跳过该路径。
 *------------------------------------------------------------------------------
 *  依赖:   core/status（仅允许向下依赖）
 *  导出:   XgBlendMode、XgBlendFactors、XgBlend_*、XG_BLEND_COUNT
 *  不变量: 混合模式值只追加不复用；XgBlend_QueryFactors 对可分离/不可分离模式
 *          返回 XG_UNSUPPORTED（它们不是 Porter-Duff 仿射算子）
 *  线程:   immutable（纯查表，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L2 绘制与几何）
 *============================================================================*/
#ifndef XGUI_DRAW_BLEND_H
#define XGUI_DRAW_BLEND_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 混合模式。枚举即 ABI，只追加不复用；29 个模式与生态对齐。[STABLE]
typedef enum XgBlendMode {
    XG_BLEND_CLEAR            = 0,   ///< 清除
    XG_BLEND_SOURCE           = 1,   ///< 源
    XG_BLEND_DESTINATION      = 2,   ///< 目标
    XG_BLEND_SOURCE_OVER      = 3,   ///< 源在目标之上（默认）
    XG_BLEND_DESTINATION_OVER = 4,   ///< 目标在源之上
    XG_BLEND_SOURCE_IN        = 5,   ///< 源在目标内
    XG_BLEND_DESTINATION_IN   = 6,   ///< 目标在源内
    XG_BLEND_SOURCE_OUT       = 7,   ///< 源在目标外
    XG_BLEND_DESTINATION_OUT  = 8,   ///< 目标在源外
    XG_BLEND_SOURCE_ATOP      = 9,   ///< 源在目标上（限于目标内）
    XG_BLEND_DESTINATION_ATOP = 10,  ///< 目标在源上（限于源内）
    XG_BLEND_XOR              = 11,  ///< 异或
    XG_BLEND_PLUS             = 12,  ///< 线性相加（饱和）
    XG_BLEND_MODULATE         = 13,  ///< 正片叠底
    XG_BLEND_SCREEN           = 14,  ///< 滤色
    XG_BLEND_OVERLAY          = 15,  ///< 叠加
    XG_BLEND_DARKEN           = 16,  ///< 变暗
    XG_BLEND_LIGHTEN          = 17,  ///< 变亮
    XG_BLEND_COLOR_DODGE      = 18,  ///< 颜色减淡
    XG_BLEND_COLOR_BURN       = 19,  ///< 颜色加深
    XG_BLEND_HARD_LIGHT       = 20,  ///< 强光
    XG_BLEND_SOFT_LIGHT       = 21,  ///< 柔光
    XG_BLEND_DIFFERENCE       = 22,  ///< 差值
    XG_BLEND_EXCLUSION        = 23,  ///< 排除
    XG_BLEND_MULTIPLY         = 24,  ///< 正片叠底（multiply）
    XG_BLEND_HUE              = 25,  ///< 色相（不可分离）
    XG_BLEND_SATURATION       = 26,  ///< 饱和度（不可分离）
    XG_BLEND_COLOR            = 27,  ///< 颜色（不可分离）
    XG_BLEND_LUMINOSITY       = 28,  ///< 明度（不可分离）
    XG_BLEND_COUNT            = 29   ///< 模式总数（哨兵，非模式）
} XgBlendMode;

/// Porter-Duff 系数对（预乘 alpha 下的合成系数）[STABLE]
typedef struct XgBlendFactors {
    float fs;  ///< 源系数（乘以 αs·Cs）
    float fb;  ///< 目标系数（乘以 αb·Cb）
} XgBlendFactors;

/**
 * @brief 查询 Porter-Duff 算子的合成系数。[STABLE]
 * @param[in]  mode 混合模式。
 * @param[out] f    系数对（fs, fb）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   mode 越界或 f 为空。
 * @retval XG_UNSUPPORTED 该模式不是 Porter-Duff 仿射算子（可分离/不可分离）。
 * @note 系数表对齐 W3C Compositing L1 §9.1；合成公式为
 *       `co = αs·fs·Cs + αb·fb·Cb`，`αo = αs·fs + αb·fb`。
 */
XgStatus XgBlend_QueryFactors(XgBlendMode mode, XgBlendFactors* f);

/**
 * @brief 判断模式是否为 Porter-Duff 仿射算子。[STABLE]
 * @param[in] mode 混合模式。
 * @return true 表示属于前 12 个 Porter-Duff 算子。
 * @note 纯函数，无分配。
 */
bool XgBlend_IsPorterDuff(XgBlendMode mode);

/**
 * @brief 判断模式是否为可分离混合（逐分量独立）。[STABLE]
 * @param[in] mode 混合模式。
 * @return true 表示可分离。
 * @note 可分离混合在 GPU 上可用一次查找表实现。
 */
bool XgBlend_IsSeparable(XgBlendMode mode);

/**
 * @brief 判断模式是否为不可分离混合（需 HSL 空间变换）。[STABLE]
 * @param[in] mode 混合模式。
 * @return true 表示不可分离（Hue/Saturation/Color/Luminosity）。
 * @note 不可分离混合是混合模式中最慢的一档（实测 5–36 倍），须按需使用。
 */
bool XgBlend_IsNonSeparable(XgBlendMode mode);

/**
 * @brief 取混合模式的稳定文本名（诊断用）。[STABLE]
 * @param[in] mode 混合模式。
 * @return 静态字符串指针（如 "SourceOver"），调用方禁止释放。
 * @note mode 越界时返回哨兵串 "Unknown"（**是字面量、不是符号**，恒非 NULL）。
 */
const char* XgBlend_Text(XgBlendMode mode);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_DRAW_BLEND_H */
