/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Pen.h
 *  模块:   draw（L2 绘制与几何） / pen（画笔：线宽、线帽线接与虚线）
 *  职责:   画笔的线宽/线帽/线接/虚线参数与描边几何构造选项
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **描边宽度有两种语义，必须显式选择**：用户空间宽度（随变换缩放，与
 *      Skia/Qt 一致，"图形随内容一起缩放"）与设备空间宽度（恒为物理像素，
 *      1px 分隔线在 scale(1.5) 下仍是 1px，锐利）。后者存在的唯一理由就是
 *      表格线、分隔线、网格线这类**装饰性细线**（05 篇 §4.4）。
 *
 *      **设备空间宽度模式不能缓存描边几何**：描边轮廓在用户空间构造并缓存，
 *      设备空间模式必须每次变换变化都重建——故它只适合窄场景使用，样式系统
 *      应为"分隔线"这类语义预置该模式。
 *
 *      **斜接限必须先判 sin 再算**：斜接长度 = w / sin(θ/2)，θ 趋近 0 时发散。
 *      若先算 1/sin 再比较，会让 inf 参与运算（数值纪律，05 篇 §4.2）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/blend（仅允许向下依赖）
 *  导出:   XgLineJoin、XgLineCap、XgStrokeWidthMode、XgDashPattern、
 *          XgStrokeOpts、XgPen、XgPen_*、XG_STROKE_*
 *  不变量: 虚线数组长度必须为偶数；斜接限大于等于 1.0；线宽大于等于 0
 *  线程:   ctx-confined（一个画笔同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L2 绘制与几何）
 *============================================================================*/
#ifndef XGUI_DRAW_PEN_H
#define XGUI_DRAW_PEN_H

#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Blend.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 线接方式 [STABLE]
typedef enum XgLineJoin {
    XG_JOIN_MITER = 0,  ///< 斜接：延伸两边交点，miter 超限则退化为斜切
    XG_JOIN_ROUND = 1,  ///< 圆角：圆弧连接
    XG_JOIN_BEVEL = 2   ///< 斜切：直接以直线连接
} XgLineJoin;

/// 线帽方式 [STABLE]
typedef enum XgLineCap {
    XG_CAP_BUTT   = 0,  ///< 平头：止于端点
    XG_CAP_ROUND  = 1,  ///< 圆头：半圆延伸
    XG_CAP_SQUARE = 2   ///< 方头：延伸半个线宽
} XgLineCap;

/// 描边宽度模式 [STABLE]
typedef enum XgStrokeWidthMode {
    XG_STROKE_WIDTH_USER   = 0,  ///< 宽度在用户空间定义，随变换缩放（默认）
    XG_STROKE_WIDTH_DEVICE = 1   ///< 宽度在设备空间恒定（物理像素），不随变换缩放
} XgStrokeWidthMode;

/// 虚线样式 [STABLE]
typedef struct XgDashPattern {
    const float* dashes;  ///< 交替的实/虚长度数组（用户坐标；创建时拷贝）
    uint32_t    count;    ///< 数组长度（必须为偶数且 >= 2）
    float       phase;    ///< 起始相位偏移（负值等价于加一个周期）
} XgDashPattern;

/// 描边几何构造选项（版本化）[STABLE]
typedef struct XgStrokeOpts {
    int32_t         structSize;  ///< **必须** = sizeof(XgStrokeOpts)（向前兼容守卫）
    XgStrokeWidthMode widthMode; ///< 宽度模式
    XgLineJoin      join;        ///< 线接方式
    XgLineCap       cap;         ///< 线帽方式
    float           miterLimit;  ///< 斜接限（>= 1.0；0 表示用默认值 4.0）
    uint32_t        flags;       ///< 行为标志位（预留，当前必须为 0）
} XgStrokeOpts;

/// 画笔（不透明类型）：描边参数集合
/// 布局私有（src/Draw/Pen.cpp）；由 Arena 承载，**arena-scoped** 所有权
typedef struct XgPen XgPen;

/// 默认斜接限（与 SVG/CSS/Skia 一致）
#define XG_STROKE_DEFAULT_MITER_LIMIT 4.0f
/// 单次描边的最大宽度（用户坐标）
#define XG_STROKE_MAX_WIDTH 16384.0f

/**
 * @brief 创建画笔。[STABLE]
 * @param[in]  arena 作用域分配器（画笔存储来自它；**arena-scoped** 所有权）。
 * @param[in]  opts  描边选项（可为 NULL，表示全部取默认）。
 * @param[out] out   新建的画笔。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/out 为空。
 * @retval XG_RANGE     opts 的 miterLimit 小于 1.0（且不为 0）。
 * @retval XG_OOM       超出 arena 配额。
 * @note opts 的 structSize 必须等于 sizeof(XgStrokeOpts)，否则拒绝（版本守卫）。
 */
XgStatus XgPen_Create(XgArena* arena, const XgStrokeOpts* opts, XgPen** out);

/**
 * @brief 设置线宽。[STABLE]
 * @param[in,out] pen   画笔。
 * @param[in]     width 线宽（用户坐标，>= 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM pen 为空。
 * @retval XG_RANGE     线宽为负或超出 XG_STROKE_MAX_WIDTH。
 */
XgStatus XgPen_SetWidth(XgPen* pen, float width);

/**
 * @brief 查询线宽。[STABLE]
 * @param[in]  pen   画笔。
 * @param[out] width 线宽。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM pen/width 为空。
 */
XgStatus XgPen_AskWidth(const XgPen* pen, float* width);

/**
 * @brief 设置描边宽度模式。[STABLE]
 * @param[in,out] pen  画笔。
 * @param[in]     mode 宽度模式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM pen 为空或 mode 越界。
 */
XgStatus XgPen_SetWidthMode(XgPen* pen, XgStrokeWidthMode mode);

/**
 * @brief 查询描边宽度模式。[STABLE]
 * @param[in]  pen  画笔。
 * @param[out] mode 宽度模式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM pen/mode 为空。
 */
XgStatus XgPen_AskWidthMode(const XgPen* pen, XgStrokeWidthMode* mode);

/**
 * @brief 设置线接与线帽方式。[STABLE]
 * @param[in,out] pen  画笔。
 * @param[in]     join 线接方式。
 * @param[in]     cap  线帽方式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM pen 为空或枚举越界。
 */
XgStatus XgPen_SetJoinCap(XgPen* pen, XgLineJoin join, XgLineCap cap);

/**
 * @brief 查询线接与线帽方式。[STABLE]
 * @param[in]  pen  画笔。
 * @param[out] join 线接方式（可空）。
 * @param[out] cap  线帽方式（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM pen 为空且 join/cap 均为空。
 */
XgStatus XgPen_AskJoinCap(const XgPen* pen, XgLineJoin* join, XgLineCap* cap);

/**
 * @brief 设置斜接限。[STABLE]
 * @param[in,out] pen        画笔。
 * @param[in]     miterLimit 斜接限（>= 1.0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM pen 为空。
 * @retval XG_RANGE     斜接限小于 1.0。
 */
XgStatus XgPen_SetMiterLimit(XgPen* pen, float miterLimit);

/**
 * @brief 设置虚线样式。[STABLE]
 * @param[in,out] pen     画笔。
 * @param[in]     pattern 虚线样式（数组在调用时**拷贝**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM pen/pattern 为空，或 count 为奇数，或 count 小于 2。
 * @note 传入 count 为 0 且 dashes 为 NULL 表示**清除虚线**（实线）。
 */
XgStatus XgPen_SetDash(XgPen* pen, const XgDashPattern* pattern);

/**
 * @brief 查询虚线样式。[STABLE]
 * @param[in]  pen     画笔。
 * @param[out] pattern 虚线样式（dashes 为 borrowed 视图，随画笔失效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM pen/pattern 为空。
 * @note 未设置虚线时 count 为 0、dashes 为 NULL。
 */
XgStatus XgPen_AskDash(const XgPen* pen, XgDashPattern* pattern);

/**
 * @brief 设置画笔的混合模式。[STABLE]
 * @param[in,out] pen  画笔。
 * @param[in]     mode 混合模式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM             pen 为空或 mode 越界。
 * @retval XG_DRAW_UNSUPPORTED_BLEND 当前后端不支持该混合模式。
 */
XgStatus XgPen_SetBlendMode(XgPen* pen, XgBlendMode mode);

/**
 * @brief 查询画笔的混合模式。[STABLE]
 * @param[in]  pen  画笔。
 * @param[out] mode 混合模式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM pen/mode 为空。
 */
XgStatus XgPen_AskBlendMode(const XgPen* pen, XgBlendMode* mode);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_DRAW_PEN_H */
