/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Path.h
 *  模块:   draw（L2 绘制与几何） / path（路径表示、构造与度量）
 *  职责:   路径的段表示、不可变构造、几何度量与命中测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **路径是不可变值**：任何"修改路径"的操作都返回新路径，不原地改。路径
 *      要跨线程共享、要缓存、要可哈希，要素一旦可原地修改，这些性质全部失效。
 *      故本头只提供"构造"与"派生"两类操作，不提供 setter。
 *
 *      **表示采用 verb 流 + 平行点数组**（而非每段一个变长结构）：verb 流内存
 *      紧凑（4 字节/点）、遍历快、易做区间二分，且与 Skia / tiny-skia 的结构
 *      同构，便于逐像素对拍（05 篇 §3.1）。
 *      弧不设独立动词：圆弧在构造时转换为不超过 90° 的三次贝塞尔段。保留
 *      原生弧需要额外实现弧长积分、弧的求值与命中测试，收益（半径误差从
 *      0.02% 降到 0）远小于成本。代价是 `XgPathVerb` 的值 5 永久空缺、不再
 *      分配（枚举值即 ABI，空缺比复用安全）。
 *
 *      **定点存储 + 浮点变换**：路径控制点用 SDF16.16 定点存储，保证跨平台
 *      逐位一致（渲染黄金快照可复现，01 篇 §9）；变换用浮点，因为变换要
 *      连续合成，累加误差用定点会迅速劣化。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/rect、draw/transform（仅允许向下依赖）
 *  导出:   XgPathVerb、XgPath、XgPath_*（含 XgPath_ArcTo）、XG_PATH_MAX_*
 *  不变量: 每条子路径以 MOVE 开始；verb 序列与点数组长度严格对应；
 *          路径内容创建后不可变（版本号恒定）；点数 <= XG_PATH_MAX_POINTS
 *  线程:   ctx-confined（一个路径同一时刻仅一个线程使用）；
 *          派生出的新路径可跨线程只读共享
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L2 绘制与几何）
 *      2026-10-20  rev2  追加 XgPath_ArcTo（当前点起点弧；清偿 A-040）
 *      2026-10-23  rev3  「说明」4→3 段：合并「verb 流 + 平行点数组」与「弧不设独立动词」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *============================================================================*/
#ifndef XGUI_DRAW_PATH_H
#define XGUI_DRAW_PATH_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Draw/Transform.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 路径动作（verb）。枚举即 ABI，只追加不复用；值 5 起永久空缺。[STABLE]
typedef enum XgPathVerb {
    XG_PATH_VERB_MOVE   = 0,  ///< 起点移动（moveTo）
    XG_PATH_VERB_LINE   = 1,  ///< 直线段（lineTo）
    XG_PATH_VERB_QUAD   = 2,  ///< 二次贝塞尔（quadTo）
    XG_PATH_VERB_CUBIC  = 3,  ///< 三次贝塞尔（cubicTo）
    XG_PATH_VERB_CLOSE  = 4   ///< 闭合当前子路径（closeSubpath）
    /* 值 5 起留空：原生弧动词已否决（05 篇 §3.1），永不分配。 */
} XgPathVerb;

/// 路径（不透明类型）：不可变的路径值
/// 布局私有（src/Draw/Path.cpp）；由 Arena 承载，**arena-scoped** 所有权
typedef struct XgPath XgPath;

/// 单条路径的最大段数（防炸弹输入，12 篇 §2）
#define XG_PATH_MAX_SEGMENTS 65536
/// 单条路径的最大点数（防炸弹输入，12 篇 §2）
#define XG_PATH_MAX_POINTS 262144
/// 单条曲线段的最大细分数（描边展平用）
#define XG_PATH_MAX_SUBDIVISION 64

/**
 * @brief 创建空路径。[STABLE]
 * @param[in]  arena 作用域分配器（路径的存储来自它；**arena-scoped** 所有权）。
 * @param[out] out   新建的空路径。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/out 为空。
 * @retval XG_OOM       超出 arena 配额。
 * @note 路径随 arena 作用域整体释放，**不支持单块释放**（11 篇 §3.2）。
 */
XgStatus XgPath_Create(XgArena* arena, XgPath** out);

/**
 * @brief 追加一个移动点，开始新子路径。[STABLE]
 * @param[in,out] path 路径。
 * @param[in]     x    终点 X（用户坐标）。
 * @param[in]     y    终点 Y（用户坐标）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM path 为空。
 * @retval XG_RANGE     段数超出 XG_PATH_MAX_SEGMENTS。
 * @note 自动关闭上一条未闭合的子路径（补一条隐式 LINE 到起点）。
 */
XgStatus XgPath_MoveTo(XgPath* path, float x, float y);

/**
 * @brief 追加直线段。[STABLE]
 * @param[in,out] path 路径。
 * @param[in]     x    终点 X。
 * @param[in]     y    终点 Y。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM path 为空。
 * @retval XG_DRAW_EMPTY_PATH 路径尚未有 MOVE（无起点）。
 * @retval XG_RANGE           段数超出 XG_PATH_MAX_SEGMENTS。
 */
XgStatus XgPath_LineTo(XgPath* path, float x, float y);

/**
 * @brief 追加二次贝塞尔段。[STABLE]
 * @param[in,out] path  路径。
 * @param[in]     cx    控制点 X。
 * @param[in]     cy    控制点 Y。
 * @param[in]     x     终点 X。
 * @param[in]     y     终点 Y。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM path 为空。
 * @retval XG_RANGE     段数超出 XG_PATH_MAX_SEGMENTS。
 */
XgStatus XgPath_QuadTo(XgPath* path, float cx, float cy, float x, float y);

/**
 * @brief 追加三次贝塞尔段。[STABLE]
 * @param[in,out] path 路径。
 * @param[in]     c1x  第一控制点 X。
 * @param[in]     c1y  第一控制点 Y。
 * @param[in]     c2x  第二控制点 X。
 * @param[in]     c2y  第二控制点 Y。
 * @param[in]     x    终点 X。
 * @param[in]     y    终点 Y。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM path 为空。
 * @retval XG_RANGE     段数超出 XG_PATH_MAX_SEGMENTS。
 */
XgStatus XgPath_CubicTo(XgPath* path, float c1x, float c1y,
                         float c2x, float c2y, float x, float y);

/**
 * @brief 追加圆弧（内部转换为不超过 90° 的三次贝塞尔段）。[STABLE]
 * @param[in,out] path      路径。
 * @param[in]     cx        椭圆中心 X。
 * @param[in]     cy        椭圆中心 Y。
 * @param[in]     rx        椭圆半径 X（必须大于 0）。
 * @param[in]     ry        椭圆半径 Y（必须大于 0）。
 * @param[in]     startRad  起始角（弧度，逆时针为正）。
 * @param[in]     sweepRad  扫掠角（弧度，负值表示顺时针）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM     path 为空。
 * @retval XG_DRAW_DEGENERATE rx 或 ry 不大于 0。
 * @retval XG_RANGE         段数超出 XG_PATH_MAX_SEGMENTS。
 * @note 半径误差不大于 0.02%；不提供独立的弧动词。
 */
XgStatus XgPath_AddArc(XgPath* path, float cx, float cy, float rx, float ry,
                        float startRad, float sweepRad);

/**
 * @brief 追加圆弧（**从当前点起**，内部转换为不超过 90° 的三次贝塞尔段）。[STABLE]
 * @param[in,out] path     路径。
 * @param[in]     cx       椭圆中心 X。
 * @param[in]     cy       椭圆中心 Y。
 * @param[in]     rx       椭圆半径 X（必须大于 0）。
 * @param[in]     ry       椭圆半径 Y（必须大于 0）。
 * @param[in]     sweepRad 扫掠角（弧度，负值表示顺时针）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM       path 为空。
 * @retval XG_DRAW_EMPTY_PATH 路径尚未有 MOVE（无当前点）。
 * @retval XG_DRAW_DEGENERATE rx 或 ry 不大于 0，或当前点不在该椭圆上。
 * @retval XG_RANGE           段数超出 XG_PATH_MAX_SEGMENTS。
 * @note **与 XgPath_AddArc 的分工**：AddArc 适合"从任意**绝对角度**起画"——起点
 *       与当前点不重合时它自动补一条隐式 LINE 连过去；ArcTo 适合"**从我现在的位置**
 *       顺着这个椭圆画下去"——起点即当前点，**不补 LINE**。
 * @note 起始角由当前点反算（startRad = atan2((curY-cy)/ry, (curX-cx)/rx)）；当前点
 *       必须落在该椭圆上，判定用**归一化半径的相对偏差**，容差为半径量级的 1e-3
 *       （即到椭圆的相对距离 <= 0.1%）。
 * @note 扫掠方向与幅度沿用 XgPath_AddArc 的约定：sweepRad 的符号决定方向；
 *       |sweepRad| 超过 2π 时**不裁剪**（与 AddArc 一样按整圈累加）。
 * @note 曲线生成与 XgPath_AddArc **共用同一套**三次贝塞尔展开（同一 kappa 公式、
 *       同一分段策略）；半径误差不大于 0.02%，不提供独立的弧动词。
 * @note 弧的**首点即当前点本身**（不是椭圆上的重算点）⇒ 与前一段逐点连续，
 *       描边接缝处不会出现亚像素裂缝。
 * @see XgPath_AddArc()
 */
XgStatus XgPath_ArcTo(XgPath* path, float cx, float cy, float rx, float ry, float sweepRad);

/**
 * @brief 闭合当前子路径。[STABLE]
 * @param[in,out] path 路径。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM path 为空。
 * @retval XG_DRAW_EMPTY_PATH 路径尚未有 MOVE。
 */
XgStatus XgPath_Close(XgPath* path);

/**
 * @brief 用仿射矩阵变换路径（派生新路径）。[STABLE]
 * @param[in]  src 源路径。
 * @param[in]  m   变换矩阵。
 * @param[out] dst 目标路径（内容被整体替换）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM src/m/dst 为空，或 src 与 dst 是同一路径。
 * @retval XG_RANGE     变换后点数超出 XG_PATH_MAX_POINTS。
 * @note 变换后按 SDF16.16 量化，保证可哈希、可比较。
 */
XgStatus XgPath_Transform(const XgPath* src, const XgMatrix3* m, XgPath* dst);

/**
 * @brief 取控制点包围盒（快，O(n)）。[STABLE]
 * @param[in]  p   路径。
 * @param[out] out 包围盒（用户坐标）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM p/out 为空。
 * @note 控制点包围盒可能大于实际图形；渲染热路径用它，精确可见区域用
 *       XgPath_GetTightBounds。
 */
XgStatus XgPath_GetBounds(const XgPath* p, XgRectF* out);

/**
 * @brief 取曲线实际极值包围盒（准，O(n)）。[STABLE]
 * @param[in]  p   路径。
 * @param[out] out 包围盒（用户坐标）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM p/out 为空。
 * @note 对每段曲线求导并取极值点，闭式解。
 */
XgStatus XgPath_GetTightBounds(const XgPath* p, XgRectF* out);

/**
 * @brief 路径逐点相等比较。[STABLE]
 * @param[in] a 路径甲。
 * @param[in] b 路径乙。
 * @return true 表示 verb 序列与全部点完全相同。
 * @note 用于命令缓存键；相等的路径必得相同哈希。
 */
bool XgPath_Equal(const XgPath* a, const XgPath* b);

/**
 * @brief 路径哈希（命令缓存键）。[STABLE]
 * @param[in] p 路径。
 * @return 32 位哈希值。
 * @note 与 XgPath_Equal 一致：相等路径必得相同哈希。
 */
uint32_t XgPath_Hash(const XgPath* p);

/**
 * @brief 取路径版本号（构造序号）。[STABLE]
 * @param[in] p 路径。
 * @return 版本号；恒定不变（路径不可变）。
 * @note 路径内容不可变，故"内容变化"只可能来自构造新路径——版本号实为构造
 *       序号，用于路径缓存的失效判定（11 篇 §5.3）。
 */
uint32_t XgPath_AskVersion(const XgPath* p);

/**
 * @brief 取路径的段数。[STABLE]
 * @param[in]  p 路径。
 * @param[out] n 段数。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM p/n 为空。
 */
XgStatus XgPath_AskSegmentCount(const XgPath* p, uint32_t* n);

/**
 * @brief 取路径第 index 段的动词与点数。[STABLE]
 * @param[in]  p     路径。
 * @param[in]  index 段序号（从 0 起）。
 * @param[out] verb  动词。
 * @param[out] count 该段占用的点数。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM p/verb/count 为空。
 * @retval XG_RANGE     index 越界。
 */
XgStatus XgPath_AskSegment(const XgPath* p, uint32_t index, XgPathVerb* verb, uint32_t* count);

/**
 * @brief 取路径第 index 个点。[STABLE]
 * @param[in]  p     路径。
 * @param[in]  index 点序号（从 0 起，按 verb 顺序展开）。
 * @param[out] pt    点坐标。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM p/pt 为空。
 * @retval XG_RANGE     index 越界。
 */
XgStatus XgPath_AskPoint(const XgPath* p, uint32_t index, XgPointF* pt);

/**
 * @brief 简化路径（移除冗余点与近似共线段）。[STABLE]
 * @param[in]  p    路径。
 * @param[in]  eps  简化容差（用户坐标；不大于 0 时用默认值 0.25）。
 * @param[out] dst  简化后的路径。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM p/dst 为空，或 p 与 dst 是同一路径。
 * @warning 这是**近似**简化，不是精确布尔运算；不保证可逆。
 */
XgStatus XgPath_Simplify(const XgPath* p, float eps, XgPath* dst);

/**
 * @brief 路径是否包含给定点（命中测试）。[STABLE]
 * @param[in] p   路径。
 * @param[in] x   测试点 X（用户坐标）。
 * @param[in] y   测试点 Y（用户坐标）。
 * @return true 表示点在路径内部。
 * @note 采用扫描线奇偶规则 + 保守 epsilon；**不是**精确布尔运算。
 */
bool XgPath_Contains(const XgPath* p, float x, float y);

/**
 * @brief 路径布尔并集（**首发不实现**）。[STABLE]
 * @param[in]  a   路径甲。
 * @param[in]  b   路径乙。
 * @param[out] dst 并集结果。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_NOT_IMPLEMENTED 首发不提供精确路径布尔运算（05 篇 §9）。
 * @note 精确布尔需要鲁棒谓词（无 epsilon 的符号判定），其实现成本高于整个
 *       2D 光栅内核。调用方应据本返回值**能力探测**并跳过该路径（MILD 级）。
 */
XgStatus XgPath_Union(const XgPath* a, const XgPath* b, XgPath* dst);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_DRAW_PATH_H */
