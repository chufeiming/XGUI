/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Damage.h
 *  模块:   render（L4 渲染与合成） / damage（脏区表示与合并）
 *  职责:   设备空间脏矩形的表示、合并策略与局部重绘范围计算
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **脏区用矩形而非任意区域**：矩形的求交/并集是 O(1)，且后端的
 *      scissor/attachment 都是矩形；任意区域需要蒙版，成本高一个数量级。
 *      代价是"擦除一个圆形"这类非矩形脏区会退化为其包围盒（多画一点，
 *      但不会画错）。
 *
 *      **合并必须设熔断**：几百个分散的小脏区，合并本身会成为瓶颈，且最终
 *      覆盖面积可能接近全屏。故条目数超过阈值时**直接退化为整体并集包围盒**
 *      ——宁可多画，不可卡顿（07 篇 §8.1）。
 *
 *      **间隙不合并**：严格重叠才合并。若允许间隙合并，会引入"看起来相邻
 *      但实际不相邻"的区域被强行并成大块，重绘面积远大于必要。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、draw/rect（仅允许向下依赖）
 *  导出:   XgDamageRect、XgDamageMergeStrategy、XgDamage_*
 *  不变量: 脏矩形的宽高恒非负；合并结果条目数 <= 请求的容量（超出报
 *          XG_OVERFLOW 并写出需求数）
 *  线程:   immutable（纯值类型，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L4 渲染与合成）
 *============================================================================*/
#ifndef XGUI_RENDER_DAMAGE_H
#define XGUI_RENDER_DAMAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 设备空间脏矩形（整数像素）[STABLE]
typedef struct XgDamageRect {
    int32_t x;  ///< 左边界（设备像素）
    int32_t y;  ///< 上边界（设备像素）
    int32_t w;  ///< 宽（设备像素；0 表示空）
    int32_t h;  ///< 高（设备像素；0 表示空）
} XgDamageRect;

/// 脏区合并策略 [STABLE]
typedef enum XgDamageMergeStrategy {
    XG_DAMAGE_MERGE_STRICT = 0,  ///< 严格重叠才合并（**默认**；间隙不合并）
    XG_DAMAGE_MERGE_BBOX  = 1   ///< 直接取并集包围盒（最保守，重绘面积最大）
} XgDamageMergeStrategy;

/// 合并后脏矩形的最大条目数（超出即熔断为包围盒，07 篇 §8.1）
#define XG_RENDER_MAX_DAMAGE_RECTS 16

/**
 * @brief 构造脏矩形（负宽高被归一为零宽高）。[STABLE]
 * @param[in] x      左边界。
 * @param[in] y      上边界。
 * @param[in] w      宽。
 * @param[in] h      高。
 * @return 归一后的脏矩形。
 * @note 纯函数，无分配。
 */
XgDamageRect XgDamage_Make(int32_t x, int32_t y, int32_t w, int32_t h);

/**
 * @brief 判断脏矩形是否为空。[STABLE]
 * @param[in] r 脏矩形。
 * @return true 表示宽或高不大于 0。
 * @note 纯函数，无分配。
 */
bool XgDamage_IsEmpty(const XgDamageRect* r);

/**
 * @brief 合并一组脏矩形。[STABLE]
 * @param[in]  rects   输入矩形数组（不得与 out 重叠）。
 * @param[in]  count   数组长度。
 * @param[in]  strategy 合并策略。
 * @param[out] out     合并结果（调用方提供缓冲）。
 * @param[in]  cap     out 缓冲容量。
 * @param[out] outCount 实际写入的矩形数。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM rects/out/outCount 为空。
 * @retval XG_OVERFLOW 合并后仍超出 cap（*outCount 写入需求数）。
 * @note 合并后条目数超过 XG_RENDER_MAX_DAMAGE_RECTS 时**退化为整体包围盒**
 *       （熔断，宁可多画不可卡顿）。
 */
XgStatus XgDamage_Merge(const XgDamageRect* rects, uint32_t count,
                         XgDamageMergeStrategy strategy,
                         XgDamageRect* out, uint32_t cap, uint32_t* outCount);

/**
 * @brief 求两个脏矩形的并集（最小包围盒）。[STABLE]
 * @param[in]  a   脏矩形甲。
 * @param[in]  b   脏矩形乙。
 * @param[out] out 并集。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 任一为空时输出另一方。
 */
XgStatus XgDamage_Union(const XgDamageRect* a, const XgDamageRect* b, XgDamageRect* out);

/**
 * @brief 求两个脏矩形的交集。[STABLE]
 * @param[in]  a   脏矩形甲。
 * @param[in]  b   脏矩形乙。
 * @param[out] out 交集（无交集时为空矩形）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 无交集时写入空矩形（"无交集"是正常结果，不返回错误）。
 */
XgStatus XgDamage_Intersect(const XgDamageRect* a, const XgDamageRect* b, XgDamageRect* out);

/**
 * @brief 脏矩形向外扩张指定量。[STABLE]
 * @param[in]  r   源脏矩形。
 * @param[in]  dx  X 方向扩张量（可为负）。
 * @param[in]  dy  Y 方向扩张量（可为负）。
 * @param[out] out 扩张后的矩形。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 */
XgStatus XgDamage_Inflate(const XgDamageRect* r, int32_t dx, int32_t dy, XgDamageRect* out);

/**
 * @brief 脏矩形转整数矩形。[STABLE]
 * @param[in]  r   源脏矩形。
 * @param[out] out 整数矩形。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 */
XgStatus XgDamage_ToRectI(const XgDamageRect* r, XgRectI* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_DAMAGE_H */
