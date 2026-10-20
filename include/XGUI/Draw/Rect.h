/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Rect.h
 *  模块:   draw（L2 绘制与几何） / rect（矩形、点、尺寸与向量）
 *  职责:   几何基元值类型（点/尺寸/向量/矩形）与其相交、包含、归一运算
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **纯值类型，不依赖任何层**：矩形/点/尺寸是几何的最小词汇，00 篇 §3 注
 *      明确"L2 的几何不依赖任何层，是纯值类型，故实际可视为 L0.5"。故本头
 *      只 include L0 的 Status.h，连 Handle.h 都不需要——它是**最底层的值契约**。
 *
 *      **整数与浮点两套并列，不做隐式转换**：XgRectI/XgPointI/XgSizeI 是**设备
 *      像素**（裁剪、脏区、相交测试——必须整数精确，否则相邻像素会漏画或重画）；
 *      XgRectF/XgPointF/XgSizeF 是**用户坐标**（路径包围盒、渐变端点——需要
 *      亚像素精度）。两者之间**必须显式转换**（XgRectI_ToRectF /
 *      XgRectF_ToRectI），因为隐式转换会把 0.4px 的误差变成 0 或 1 像素的
 *      错位——这类 bug 在缩放后才会显形，极难定位。
 *
 *      **字段按 8 字节对齐显式排布**（17 篇 §2）：XgRectF 与 XgRectI 均为
 *      16 字节，可放入单个 SIMD 寄存器；origin+size 的分解式排布让"只改位置
 *      不改大小"的常见操作（移动控件）只需写 8 字节。
 *------------------------------------------------------------------------------
 *  依赖:   core/status（仅允许向下依赖）
 *  导出:   XgPointF、XgPointI、XgSizeF、XgSizeI、XgVectorF、XgRectF、XgRectI、
 *          XgRectF_*、XgRectI_*、XgVectorF_*
 *  不变量: XgRectI 的宽高非负（构造时归一）；XgRectF 的宽高非负；
 *          XgRectI_ToRectF 往返不保证完全相等（量化误差 <= 0.5 像素）
 *  线程:   immutable（纯值类型，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L2 绘制与几何）
 *============================================================================*/
#ifndef XGUI_DRAW_RECT_H
#define XGUI_DRAW_RECT_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 点（浮点；用户坐标或逻辑像素）[STABLE]
typedef struct XgPointF {
    float x;  ///< X 分量
    float y;  ///< Y 分量
} XgPointF;

/// 点（整数；设备像素）[STABLE]
typedef struct XgPointI {
    int32_t x;  ///< X 分量（设备像素）
    int32_t y;  ///< Y 分量（设备像素）
} XgPointI;

/// 尺寸（浮点）[STABLE]
typedef struct XgSizeF {
    float width;   ///< 宽
    float height;  ///< 高
} XgSizeF;

/// 尺寸（整数；设备像素）[STABLE]
typedef struct XgSizeI {
    int32_t width;   ///< 宽（设备像素）
    int32_t height;  ///< 高（设备像素）
} XgSizeI;

/// 向量（浮点；方向量，忽略平移）[STABLE]
typedef struct XgVectorF {
    float x;  ///< X 分量
    float y;  ///< Y 分量
} XgVectorF;

/// 矩形（浮点；用户坐标）[STABLE]
typedef struct XgRectF {
    XgPointF origin;  ///< 左上角
    XgSizeF  size;    ///< 宽高（恒非负）
} XgRectF;

/// 矩形（整数；设备像素）[STABLE]
typedef struct XgRectI {
    XgPointI origin;  ///< 左上角
    XgSizeI  size;    ///< 宽高（恒非负）
} XgRectI;

/**
 * @brief 构造浮点矩形（负宽高被归一为零宽高）。[STABLE]
 * @param[in]  x      左边界。
 * @param[in]  y      上边界。
 * @param[in]  width  宽度（负值按 0 处理）。
 * @param[in]  height 高度（负值按 0 处理）。
 * @return 归一后的矩形。
 * @note 纯函数，无分配。
 */
XgRectF XgRectF_Make(float x, float y, float width, float height);

/**
 * @brief 构造整数矩形（负宽高被归一为零宽高）。[STABLE]
 * @param[in]  x      左边界（设备像素）。
 * @param[in]  y      上边界（设备像素）。
 * @param[in]  width  宽度（负值按 0 处理）。
 * @param[in]  height 高度（负值按 0 处理）。
 * @return 归一后的矩形。
 * @note 纯函数，无分配。
 */
XgRectI XgRectI_Make(int32_t x, int32_t y, int32_t width, int32_t height);

/**
 * @brief 判断浮点矩形是否为空。[STABLE]
 * @param[in] r 矩形。
 * @return true 表示宽或高不大于 0。
 * @note 纯函数，无分配。
 */
bool XgRectF_IsEmpty(const XgRectF* r);

/**
 * @brief 判断整数矩形是否为空。[STABLE]
 * @param[in] r 矩形。
 * @return true 表示宽或高不大于 0。
 * @note 纯函数，无分配。
 */
bool XgRectI_IsEmpty(const XgRectI* r);

/**
 * @brief 求两个浮点矩形的交集。[STABLE]
 * @param[in]  a   矩形甲。
 * @param[in]  b   矩形乙。
 * @param[out] out 交集（无交集时为空矩形）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 交集为空时**写入空矩形**（不返回错误）——"无交集"是正常的绘制结果。
 */
XgStatus XgRectF_Intersect(const XgRectF* a, const XgRectF* b, XgRectF* out);

/**
 * @brief 求两个整数矩形的交集。[STABLE]
 * @param[in]  a   矩形甲。
 * @param[in]  b   矩形乙。
 * @param[out] out 交集（无交集时为空矩形）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 交集为空时写入空矩形；这是裁剪与脏区的**快路径**（05 篇 §7.4）。
 */
XgStatus XgRectI_Intersect(const XgRectI* a, const XgRectI* b, XgRectI* out);

/**
 * @brief 求两个浮点矩形的并集（最小包围盒）。[STABLE]
 * @param[in]  a   矩形甲。
 * @param[in]  b   矩形乙。
 * @param[out] out 并集。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 */
XgStatus XgRectF_Union(const XgRectF* a, const XgRectF* b, XgRectF* out);

/**
 * @brief 求两个整数矩形的并集（最小包围盒）。[STABLE]
 * @param[in]  a   矩形甲。
 * @param[in]  b   矩形乙。
 * @param[out] out 并集。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 */
XgStatus XgRectI_Union(const XgRectI* a, const XgRectI* b, XgRectI* out);

/**
 * @brief 判断浮点矩形是否包含给定点。[STABLE]
 * @param[in] r  矩形。
 * @param[in] x  点的 X。
 * @param[in] y  点的 Y。
 * @return true 表示点在矩形内（含边界）。
 * @note 边界按闭区间处理（命中测试的惯例）。
 */
bool XgRectF_Contains(const XgRectF* r, float x, float y);

/**
 * @brief 判断整数矩形是否包含给定点。[STABLE]
 * @param[in] r  矩形。
 * @param[in] x  点的 X（设备像素）。
 * @param[in] y  点的 Y（设备像素）。
 * @return true 表示点在矩形内（含边界）。
 */
bool XgRectI_Contains(const XgRectI* r, int32_t x, int32_t y);

/**
 * @brief 判断浮点矩形是否包含另一个矩形。[STABLE]
 * @param[in] outer 外框。
 * @param[in] inner 内框。
 * @return true 表示 inner 完全落在 outer 内。
 */
bool XgRectF_ContainsRect(const XgRectF* outer, const XgRectF* inner);

/**
 * @brief 判断整数矩形是否包含另一个矩形。[STABLE]
 * @param[in] outer 外框。
 * @param[in] inner 内框。
 * @return true 表示 inner 完全落在 outer 内。
 */
bool XgRectI_ContainsRect(const XgRectI* outer, const XgRectI* inner);

/**
 * @brief 判断两个浮点矩形是否相交。[STABLE]
 * @param[in] a 矩形甲。
 * @param[in] b 矩形乙。
 * @return true 表示存在非空交集。
 */
bool XgRectF_Intersects(const XgRectF* a, const XgRectF* b);

/**
 * @brief 判断两个整数矩形是否相交。[STABLE]
 * @param[in] a 矩形甲。
 * @param[in] b 矩形乙。
 * @return true 表示存在非空交集。
 */
bool XgRectI_Intersects(const XgRectI* a, const XgRectI* b);

/**
 * @brief 整数矩形向外扩张指定量（脏区安全边）。[STABLE]
 * @param[in]  r   源矩形。
 * @param[in]  dx  X 方向扩张量（可为负，表示收缩）。
 * @param[in]  dy  Y 方向扩张量（可为负，表示收缩）。
 * @param[out] out 扩张后的矩形。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 收缩到负尺寸时归一为空矩形；不返回错误。
 */
XgStatus XgRectI_Inflate(const XgRectI* r, int32_t dx, int32_t dy, XgRectI* out);

/**
 * @brief 整数矩形转浮点矩形（设备像素 → 用户坐标）。[STABLE]
 * @param[in]  r   源矩形。
 * @param[out] out 目标矩形。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 转换是**有损**的（亚像素信息已丢失），不可用于往返相等性断言。
 */
XgStatus XgRectI_ToRectF(const XgRectI* r, XgRectF* out);

/**
 * @brief 浮点矩形转整数矩形（按左上角向下取整、右下角向上取整）。[STABLE]
 * @param[in]  r   源矩形。
 * @param[out] out 目标矩形。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 采用**外扩**取整（floor 左上 / ceil 右下）以保证覆盖而非裁剪——
 *       取整方向错了会让边缘像素被裁掉（画不出 1px 边框）。
 */
XgStatus XgRectF_ToRectI(const XgRectF* r, XgRectI* out);

/**
 * @brief 向量加法。[STABLE]
 * @param[in]  a  向量甲。
 * @param[in]  b  向量乙。
 * @param[out] out 和向量。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 */
XgStatus XgVectorF_Add(const XgVectorF* a, const XgVectorF* b, XgVectorF* out);

/**
 * @brief 向量标量乘法。[STABLE]
 * @param[in]  a    向量。
 * @param[in]  s    标量。
 * @param[out] out  结果向量。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 */
XgStatus XgVectorF_Scale(const XgVectorF* a, float s, XgVectorF* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_DRAW_RECT_H */
