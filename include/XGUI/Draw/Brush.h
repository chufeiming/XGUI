/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Brush.h
 *  模块:   draw（L2 绘制与几何） / brush（画刷、渐变与图案）
 *  职责:   画刷类型、渐变停靠点扩展、渐变/图案参数与画刷对象
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **画刷是不可变值**：画刷被画笔/命令流引用后不应被改动——命令流要可重放
 *      （07 篇 §2.3），若画刷在录制后被改，重放出来的画面就与录制时不同。
 *      故本头只提供"创建"与"整体替换"，不提供可变字段的 setter。
 *
 *      **渐变的形状由 localToUser 矩阵完全决定**：渐变在自己的局部单位空间
 *      （x ∈ [0,1] 为渐变轴）里定义，再由矩阵映到用户坐标。这与 Skia 的
 *      SkShader 矩阵参数同构，且使"锥形渐变的起止角"这类参数能统一表达。
 *
 *      **停靠点扩展的 REFLECT 与 MIRROR 必须分清**：REFLECT 的周期是
 *      2×(1-t1)，首尾色标**连续**；MIRROR 的周期是 2×(t2-t1)，两端各出现一次。
 *      二者只差一个色标，色标不等距时视觉差异明显（05 篇 §5.1）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/color、draw/transform、draw/blend、
 *          draw/image（仅允许向下依赖）
 *  导出:   XgBrushType、XgSpread、XgGradientStop、XgLinearGradient、
 *          XgRadialGradient、XgConicalGradient、XgPattern、XgBrush、
 *          XgBrush_*（含 XgBrush_AskLinearGradient）、XG_GRADIENT_MAX_STOPS
 *  不变量: 渐变停靠点位置单调不减；停靠点数 >= 2 且 <= XG_GRADIENT_MAX_STOPS；
 *          画刷创建后其渐变/图案参数不可变
 *  线程:   ctx-confined（一个画刷同一时刻仅一个线程使用）；
 *          创建后不可变的画刷可跨线程只读共享
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L2 绘制与几何）
 *      2026-10-20  rev2  追加 XgBrush_AskLinearGradient（渐变参数读取口；清偿 A-039）
 *      2026-10-24  rev3  订正 XgBrush_AskLinearGradient 的 @note：删去「失败时 out 被置
 *                    为中性值」的错述（与失败契约 E0 档冲突），改为失败不写出参
 *============================================================================*/
#ifndef XGUI_DRAW_BRUSH_H
#define XGUI_DRAW_BRUSH_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Blend.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Draw/Transform.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 画刷类型 [STABLE]
typedef enum XgBrushType {
    XG_BRUSH_SOLID   = 0,  ///< 实色
    XG_BRUSH_LINEAR  = 1,  ///< 线性渐变
    XG_BRUSH_RADIAL  = 2,  ///< 径向渐变（圆）
    XG_BRUSH_CONICAL = 3,  ///< 锥形渐变（绕中心旋转）
    XG_BRUSH_PATTERN = 4   ///< 图案（平铺图像）
} XgBrushType;

/// 渐变停靠点扩展模式 [STABLE]
typedef enum XgSpread {
    XG_SPREAD_PAD     = 0,  ///< 边界颜色延展（默认）
    XG_SPREAD_REPEAT  = 1,  ///< 重复
    XG_SPREAD_REFLECT = 2,  ///< 镜像重复（首尾色标连续）
    XG_SPREAD_MIRROR  = 3   ///< 镜像重复（两端各出现一次）
} XgSpread;

/// 渐变停靠点 [STABLE]
typedef struct XgGradientStop {
    float   pos;   ///< 位置（0..1，单调不减）
    XgColor color; ///< 颜色（预乘）
} XgGradientStop;

/// 线性渐变参数 [STABLE]
typedef struct XgLinearGradient {
    XgPointF        start;        ///< 渐变轴起点（用户坐标）
    XgPointF        end;          ///< 渐变轴终点（用户坐标）
    const XgGradientStop* stops;  ///< 停靠点数组（borrowed；创建时拷贝）
    uint32_t        stopCount;    ///< 停靠点数（>= 2）
    XgSpread        spread;       ///< 停靠点扩展模式
    XgMatrix3       localToUser;  ///< 渐变局部空间到用户坐标
} XgLinearGradient;

/// 径向渐变参数 [STABLE]
typedef struct XgRadialGradient {
    XgPointF              center;  ///< 圆心（用户坐标）
    float                 radius;  ///< 半径（用户坐标，> 0）
    const XgGradientStop* stops;   ///< 停靠点数组（borrowed；创建时拷贝）
    uint32_t              stopCount;///< 停靠点数（>= 2）
    XgSpread              spread;  ///< 停靠点扩展模式
    XgMatrix3             localToUser;///< 渐变局部空间到用户坐标
} XgRadialGradient;

/// 锥形渐变参数 [STABLE]
typedef struct XgConicalGradient {
    XgPointF              center;    ///< 旋转中心（用户坐标）
    float                 startRad;  ///< 起始角（弧度）
    float                 sweepRad;  ///< 扫掠角（弧度）
    const XgGradientStop* stops;     ///< 停靠点数组（borrowed；创建时拷贝）
    uint32_t              stopCount; ///< 停靠点数（>= 2）
    XgSpread              spread;    ///< 停靠点扩展模式
    XgMatrix3             localToUser;///< 渐变局部空间到用户坐标
} XgConicalGradient;

/// 图案参数 [STABLE]
typedef struct XgPattern {
    XgHandle  image;       ///< 图像句柄（borrowed；随宿主失效）
    XgMatrix3 localToUser; ///< 图案坐标系到用户坐标
    XgSpread  spread;      ///< 停靠点扩展模式
    XgFilter  filter;      ///< 采样过滤器
} XgPattern;

/// 画刷（不透明类型）：不可变的填充源
/// 布局私有（src/Draw/Brush.cpp）；由 Arena 承载，**arena-scoped** 所有权
typedef struct XgBrush XgBrush;

/// 单个渐变的最大停靠点数（防炸弹输入，12 篇 §2）
#define XG_GRADIENT_MAX_STOPS 256

/**
 * @brief 创建实色画刷。[STABLE]
 * @param[in]  arena 作用域分配器（画刷存储来自它；**arena-scoped** 所有权）。
 * @param[in]  color 颜色（预乘）。
 * @param[out] out   新建的画刷。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/out 为空。
 * @retval XG_OOM       超出 arena 配额。
 */
XgStatus XgBrush_CreateSolid(XgArena* arena, const XgColor* color, XgBrush** out);

/**
 * @brief 创建线性渐变画刷。[STABLE]
 * @param[in]  arena 作用域分配器（**arena-scoped** 所有权）。
 * @param[in]  grad  线性渐变参数（停靠点数组在调用时**拷贝**）。
 * @param[out] out   新建的画刷。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/grad/out 为空。
 * @retval XG_RANGE   停靠点数小于 2 或超出 XG_GRADIENT_MAX_STOPS。
 * @retval XG_OOM     超出 arena 配额。
 */
XgStatus XgBrush_CreateLinear(XgArena* arena, const XgLinearGradient* grad, XgBrush** out);

/**
 * @brief 创建径向渐变画刷。[STABLE]
 * @param[in]  arena 作用域分配器（**arena-scoped** 所有权）。
 * @param[in]  grad  径向渐变参数（停靠点数组在调用时**拷贝**）。
 * @param[out] out   新建的画刷。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/grad/out 为空。
 * @retval XG_DRAW_DEGENERATE 半径不大于 0。
 * @retval XG_RANGE           停靠点数小于 2 或超出 XG_GRADIENT_MAX_STOPS。
 * @retval XG_OOM             超出 arena 配额。
 */
XgStatus XgBrush_CreateRadial(XgArena* arena, const XgRadialGradient* grad, XgBrush** out);

/**
 * @brief 创建锥形渐变画刷。[STABLE]
 * @param[in]  arena 作用域分配器（**arena-scoped** 所有权）。
 * @param[in]  grad  锥形渐变参数（停靠点数组在调用时**拷贝**）。
 * @param[out] out   新建的画刷。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/grad/out 为空。
 * @retval XG_DRAW_DEGENERATE 扫掠角为 0。
 * @retval XG_RANGE           停靠点数小于 2 或超出 XG_GRADIENT_MAX_STOPS。
 * @retval XG_OOM             超出 arena 配额。
 */
XgStatus XgBrush_CreateConical(XgArena* arena, const XgConicalGradient* grad, XgBrush** out);

/**
 * @brief 创建图案画刷。[STABLE]
 * @param[in]  arena   作用域分配器（**arena-scoped** 所有权）。
 * @param[in]  pattern 图案参数（图像句柄为 borrowed）。
 * @param[out] out     新建的画刷。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/pattern/out 为空。
 * @retval XG_OOM       超出 arena 配额。
 * @note 图案在**用户空间**采样，故随几何一起变换（与 Skia 的 localToUser 同构）。
 */
XgStatus XgBrush_CreatePattern(XgArena* arena, const XgPattern* pattern, XgBrush** out);

/**
 * @brief 设置画刷的混合模式。[STABLE]
 * @param[in,out] brush 画刷。
 * @param[in]     mode  混合模式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            brush 为空或 mode 越界。
 * @retval XG_DRAW_UNSUPPORTED_BLEND 当前后端不支持该混合模式。
 * @warning **不静默降级为 SOURCE_OVER**——静默替换会让"效果没出来"变成
 *          "效果悄悄变了"（05 篇 §6.5）。
 */
XgStatus XgBrush_SetBlendMode(XgBrush* brush, XgBlendMode mode);

/**
 * @brief 查询画刷的混合模式。[STABLE]
 * @param[in]  brush 画刷。
 * @param[out] mode  混合模式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM brush/mode 为空。
 */
XgStatus XgBrush_AskBlendMode(const XgBrush* brush, XgBlendMode* mode);

/**
 * @brief 查询画刷类型。[STABLE]
 * @param[in]  brush 画刷。
 * @param[out] type  画刷类型。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM brush/type 为空。
 */
XgStatus XgBrush_AskType(const XgBrush* brush, XgBrushType* type);

/**
 * @brief 查询实色画刷的颜色。[STABLE]
 * @param[in]  brush 画刷。
 * @param[out] color 颜色。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM brush/color 为空。
 * @retval XG_UNSUPPORTED 该画刷不是实色类型。
 */
XgStatus XgBrush_AskSolidColor(const XgBrush* brush, XgColor* color);

/**
 * @brief 读取线性渐变画刷的渐变参数。[STABLE]
 * @param[in]  brush 画刷。
 * @param[out] out   线性渐变参数（出参后置）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   brush/out 为空。
 * @retval XG_UNSUPPORTED 该画刷不是线性渐变类型（MILD 级：调用方应跳过该路径）。
 * @note out->stops 是**指向画刷内部副本的 borrowed 指针**：随画刷（及其 arena
 *       作用域）失效，调用方**不得释放、不得修改**；要长期持有请自行拷贝。
 * @note 停靠点颜色按**存储原样**返回——`XgGradientStop.color` 是**预乘**色，
 *       本接口**不做任何色彩空间转换**；需要直通 alpha 请自行反预乘。
 * @note 失败时**不写** out（E0 档，01 篇 §6）：调用方须先判返回码，
 *       不得读取未被写过的 out。
 * @warning 返回的停靠点指针在画刷失效后即悬垂——不要跨帧缓存。
 * @see XgBrush_AskSolidColor()
 */
XgStatus XgBrush_AskLinearGradient(const XgBrush* brush, XgLinearGradient* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_DRAW_BRUSH_H */
