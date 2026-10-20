/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Color.h
 *  模块:   draw（L2 绘制与几何） / color（颜色表示、颜色空间与预乘转换）
 *  职责:   颜色的预乘表示、颜色空间标注与线性/编码空间互转
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **内部一律预乘 alpha**：预乘后混合可分解为「先乘 alpha，再做 Porter-Duff」，
 *      合成结果天然满足 `0 <= C <= A` 这一不变式（05 篇 §6.4 INV-1）。直通 alpha
 *      在混合过程中需要到处判断"是否半透明"，是 GUI 渲染里最常见的发灰/黑边
 *      来源。故本头的 `XgColor` 内存表示**恒为预乘**。
 *
 *      **混合必须区分"编码值空间"与"线性空间"**：Porter-Duff 合成是光的叠加，
 *      在线性光强空间才符合物理直觉；在 sRGB 编码值空间合成会让"两层 50% 不透明
 *      的黑色叠加"得到偏灰的结果。但**生态一致性优先**——浏览器、Skia、Cairo
 *      默认都在编码值空间合成，XGUI 跟随该默认，并提供显式的线性空间路径供
 *      专业场景使用（05 篇 §5.3）。
 *
 *      **颜色空间只标注、不转换**：真正的 ICC 转换需要色彩管理引擎（LittleCMS
 *      级别），会引入依赖与体积；"错误地转换一次"比"不转换"更糟（双重转换）。
 *      内核只保证**不丢信息**——颜色空间标注一路传到 GPU。
 *------------------------------------------------------------------------------
 *  依赖:   core/status（仅允许向下依赖）
 *  导出:   XgColorSpace、XgColor、XgColor_*、XG_COLOR_LUT_SIZE
 *  不变量: XgColor 的各通道满足 C <= A（预乘不变量）；
 *          XgColor_ToStraight 与 XgColor_FromPremul 往返误差 <= 1/255
 *  线程:   immutable（纯值类型，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L2 绘制与几何）
 *============================================================================*/
#ifndef XGUI_DRAW_COLOR_H
#define XGUI_DRAW_COLOR_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 颜色空间 [STABLE]
typedef enum XgColorSpace {
    XG_COLORSPACE_SRGB        = 0,  ///< sRGB 编码值空间（默认；与 CSS/Skia/Cairo 一致）
    XG_COLORSPACE_LINEAR_SRGB = 1   ///< 线性 sRGB（物理正确；用于光照/着色场景）
} XgColorSpace;

/// 颜色（**预乘 alpha** 的 RGBA8888 + 颜色空间标注）[STABLE]
/// 内存表示恒为预乘：直通道 <= alpha 通道
typedef struct XgColor {
    uint8_t     r;     ///< 红色通道（预乘）
    uint8_t     g;     ///< 绿色通道（预乘）
    uint8_t     b;     ///< 蓝色通道（预乘）
    uint8_t     a;     ///< 不透明度（0..255）
    XgColorSpace space;///< 颜色空间标注（只记录，不做 ICC 转换）
} XgColor;

/// 线性化/反线性化查找表长度（sRGB EOTF 的 256 项量化）
#define XG_COLOR_LUT_SIZE 256

/**
 * @brief 由直通（非预乘）RGBA 构造颜色。[STABLE]
 * @param[in] r 红色（0..255）。
 * @param[in] g 绿色（0..255）。
 * @param[in] b 蓝色（0..255）。
 * @param[in] a 不透明度（0..255）。
 * @return 预乘颜色。
 * @note 内部完成预乘（带舍入修正），保证 C <= A。
 */
XgColor XgColor_FromRgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a);

/**
 * @brief 由预乘 RGBA 构造颜色。[STABLE]
 * @param[in] r 红色（预乘，0..255）。
 * @param[in] g 绿色（预乘，0..255）。
 * @param[in] b 蓝色（预乘，0..255）。
 * @param[in] a 不透明度（0..255）。
 * @return 预乘颜色。
 * @note 调用方须自行保证 C <= A；违反时钳位到 a。
 */
XgColor XgColor_FromPremul(uint8_t r, uint8_t g, uint8_t b, uint8_t a);

/**
 * @brief 取直通（非预乘）颜色。[STABLE]
 * @param[in]  c   预乘颜色。
 * @param[out] out 直通颜色（alpha 为 0 时三通道取 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 反乘有舍入误差（<= 1/255），仅用于导出与外部交换。
 */
XgStatus XgColor_ToStraight(const XgColor* c, XgColor* out);

/**
 * @brief 颜色预乘（就地生成新值）。[STABLE]
 * @param[in]  c   直通颜色。
 * @param[out] out 预乘颜色。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 */
XgStatus XgColor_Premultiply(const XgColor* c, XgColor* out);

/**
 * @brief 颜色反预乘（就地生成新值）。[STABLE]
 * @param[in]  c   预乘颜色。
 * @param[out] out 直通颜色。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 */
XgStatus XgColor_Unpremultiply(const XgColor* c, XgColor* out);

/**
 * @brief 两色线性插值（用于渐变停靠点）。[STABLE]
 * @param[in]  c0   起点颜色（预乘）。
 * @param[in]  c1   终点颜色（预乘）。
 * @param[in]  t    插值参数（0..1；超出区间被钳位）。
 * @param[in]  space 插值所在颜色空间。
 * @param[out] out  插值结果（预乘）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 预乘颜色**不可**直接线性插值（alpha 变化时会产生暗边）；
 *       本函数先反预乘、在指定空间插值、再重新预乘。
 */
XgStatus XgColor_Lerp(const XgColor* c0, const XgColor* c1, float t,
                      XgColorSpace space, XgColor* out);

/**
 * @brief 颜色从 sRGB 编码值转线性值。[STABLE]
 * @param[in]  c   编码值颜色（预乘）。
 * @param[out] out 线性值颜色（仍预乘）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 查表实现（XG_COLOR_LUT_SIZE 项），无浮点分支。
 */
XgStatus XgColor_ToLinear(const XgColor* c, XgColor* out);

/**
 * @brief 颜色从线性值转 sRGB 编码值。[STABLE]
 * @param[in]  c   线性值颜色（预乘）。
 * @param[out] out 编码值颜色（预乘）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 */
XgStatus XgColor_FromLinear(const XgColor* c, XgColor* out);

/**
 * @brief 查询颜色的颜色空间标注。[STABLE]
 * @param[in]  c    颜色。
 * @param[out] space 颜色空间。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM c/space 为空。
 * @note 内核不做 ICC 转换，此标注随资源一路传到 GPU（05 篇 §8.4）。
 */
XgStatus XgColor_AskSpace(const XgColor* c, XgColorSpace* space);

/**
 * @brief 设置颜色的颜色空间标注。[STABLE]
 * @param[in,out] c     颜色。
 * @param[in]     space 颜色空间。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM c 为空。
 * @note 标注**不改变**颜色数值，只记录来源色彩空间。
 */
XgStatus XgColor_SetSpace(XgColor* c, XgColorSpace space);

/**
 * @brief 判断两个颜色是否相等（逐通道）。[STABLE]
 * @param[in] a 颜色甲。
 * @param[in] b 颜色乙。
 * @return true 表示四通道完全相同。
 * @note 纯函数，无分配。
 */
bool XgColor_Equal(const XgColor* a, const XgColor* b);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_DRAW_COLOR_H */
