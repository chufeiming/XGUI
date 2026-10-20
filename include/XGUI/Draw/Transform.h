/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Transform.h
 *  模块:   draw（L2 绘制与几何） / transform（仿射矩阵与变换栈）
 *  职责:   2×3 仿射矩阵的值运算，以及不可变节点链式变换栈
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **用 2×3 而非 3×3**：GUI 的二维变换是仿射变换（平移/旋转/缩放/错切），
 *      不需要透视。2×3 省 3 个 float（24 字节 vs 36 字节），逆矩阵只需解一次
 *      2×2 线性方程（分母恒为单一 det），且天然对齐到两个 128 位寄存器。
 *      透视会破坏"包围盒由四角确定"这一核心简化，使裁剪/脏区/相交全部复杂化，
 *      故 L2 **不支持透视**（05 篇 §2.2）。
 *
 *      **变换栈用不可变节点链 + 索引栈，而不是整份状态拷贝**：Qt 的
 *      QPainterState 在 save()/restore() 时逐字段拷贝整份状态（22 篇 §2.1
 *      已列该问题），状态字段越多、嵌套越深，拷贝成本越高，且 save/restore
 *      稍不平衡就泄漏状态。本实现把栈做成**只追加的不可变节点链**：push 只写
 *      一个新节点（父指针 + 局部矩阵 + 与根的组合矩阵），pop 只移动栈索引，
 *      两者均 O(1)；节点随 Arena 作用域整体回收（11 篇 §3.2：Arena 不支持
 *      单块释放）。
 *
 *      **快照可长期持有**：节点一旦创建即不可变，故"某时刻的变换快照"就是
 *      一个节点指针，在其后的任意 push/pop 之后仍然有效——这是"整份状态拷贝"
 *      方案给不出的性质。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/rect（仅允许向下依赖）
 *  导出:   XgMatrix3、XgTransformParts、XgTransformStack、XgTransformSnapshot、
 *          XgMatrix3_*、XgTransformStack_*、XgTransformSnapshot_*
 *  不变量: 矩阵为 6 个 float、行主序、24 字节；变换栈节点不可变；
 *          栈顶的组合矩阵 == 从根到顶的局部矩阵连乘；奇异矩阵（|det| < 1e-6）
 *          的逆运算返回 XG_DRAW_DEGENERATE
 *  线程:   ctx-confined（一个变换栈同一时刻仅一个线程使用）；
 *          XgMatrix3_* 为 immutable（纯值运算）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L2 绘制与几何）
 *============================================================================*/
#ifndef XGUI_DRAW_TRANSFORM_H
#define XGUI_DRAW_TRANSFORM_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 仿射矩阵（2 行 3 列，行主序，24 字节）[STABLE]
/// 语义：x' = m00*x + m01*y + m02；y' = m10*x + m11*y + m12
typedef struct XgMatrix3 {
    float m00;  ///< 第 0 行第 0 列
    float m01;  ///< 第 0 行第 1 列
    float m02;  ///< 第 0 行第 2 列（X 平移）
    float m10;  ///< 第 1 行第 0 列
    float m11;  ///< 第 1 行第 1 列
    float m12;  ///< 第 1 行第 2 列（Y 平移）
} XgMatrix3;

/// 变换分解结果（平移/旋转/缩放/错切）[STABLE]
typedef struct XgTransformParts {
    XgPointF  translate;  ///< 平移分量
    float     rotate;     ///< 旋转角（弧度，区间 (-π, π]）
    XgVectorF scale;      ///< 缩放分量
    XgVectorF shear;      ///< 错切分量
} XgTransformParts;

/// 变换栈（不透明类型）：不可变节点链 + 栈索引
/// 布局私有（src/Draw/Transform.cpp），调用方只经 XgTransformStack_* 接口访问
typedef struct XgTransformStack XgTransformStack;

/// 变换快照（不透明类型）：指向栈中某个不可变节点
/// 快照在栈继续 push/pop 之后仍然有效
typedef struct XgTransformSnapshot XgTransformSnapshot;

/**
 * @brief 初始化矩阵为单位阵。[STABLE]
 * @param[out] m 目标矩阵。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM m 为空。
 * @note 纯函数，无分配。
 */
XgStatus XgMatrix3_InitIdentity(XgMatrix3* m);

/**
 * @brief 构造平移矩阵。[STABLE]
 * @param[in]  tx 平移 X。
 * @param[in]  ty 平移 Y。
 * @param[out] m  目标矩阵。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM m 为空。
 */
XgStatus XgMatrix3_MakeTranslate(float tx, float ty, XgMatrix3* m);

/**
 * @brief 构造缩放矩阵。[STABLE]
 * @param[in]  sx    缩放 X。
 * @param[in]  sy    缩放 Y。
 * @param[out] m     目标矩阵。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM m 为空。
 */
XgStatus XgMatrix3_MakeScale(float sx, float sy, XgMatrix3* m);

/**
 * @brief 构造旋转矩阵（绕原点，逆时针为正）。[STABLE]
 * @param[in]  rad 旋转角（弧度）。
 * @param[out] m   目标矩阵。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM m 为空。
 */
XgStatus XgMatrix3_MakeRotate(float rad, XgMatrix3* m);

/**
 * @brief 矩阵复合：out = a ∘ b（先施加 b 再施加 a）。[STABLE]
 * @param[out] out 结果矩阵。
 * @param[in]  a   左乘矩阵。
 * @param[in]  b   右乘矩阵。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM 任一参数为空。
 * @note 复合顺序与 SVG/Qt 一致：书写顺序 T∘R∘S 即施加顺序。
 */
XgStatus XgMatrix3_Multiply(XgMatrix3* out, const XgMatrix3* a, const XgMatrix3* b);

/**
 * @brief 求矩阵逆。[STABLE]
 * @param[in]  m   矩阵。
 * @param[out] out 逆矩阵。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM       任一参数为空。
 * @retval XG_DRAW_DEGENERATE 矩阵奇异（行列式绝对值小于 1e-6）。
 * @note 奇异判定用**单次**行列式计算，不做除法后判 inf（数值纪律）。
 */
XgStatus XgMatrix3_Invert(const XgMatrix3* m, XgMatrix3* out);

/**
 * @brief 变换点（齐次变换，w 分量恒为 1）。[STABLE]
 * @param[in]  m  矩阵。
 * @param[in]  x  源点 X。
 * @param[in]  y  源点 Y。
 * @param[out] ox 变换后 X。
 * @param[out] oy 变换后 Y。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM m/ox/oy 为空。
 */
XgStatus XgMatrix3_MapPoint(const XgMatrix3* m, float x, float y, float* ox, float* oy);

/**
 * @brief 变换向量（忽略平移分量）。[STABLE]
 * @param[in]  m  矩阵。
 * @param[in]  x  向量 X。
 * @param[in]  y  向量 Y。
 * @param[out] ox 结果 X。
 * @param[out] oy 结果 Y。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM m/ox/oy 为空。
 */
XgStatus XgMatrix3_MapVector(const XgMatrix3* m, float x, float y, float* ox, float* oy);

/**
 * @brief 取矩阵的行列式。[STABLE]
 * @param[in] m 矩阵。
 * @return 行列式值。
 * @note 纯函数，无分配。
 */
float XgMatrix3_Determinant(const XgMatrix3* m);

/**
 * @brief 分解复合矩阵为平移/旋转/缩放/错切。[STABLE]
 * @param[in]  m     矩阵。
 * @param[out] parts 分解结果。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM       m/parts 为空。
 * @retval XG_DRAW_DEGENERATE 矩阵奇异，无法分解。
 * @note 分解在**设备空间**进行（先缩放再旋转再平移），避免用户空间病态累乘。
 */
XgStatus XgMatrix3_Decompose(const XgMatrix3* m, XgTransformParts* parts);

/**
 * @brief 创建变换栈。[STABLE]
 * @param[in]  arena    作用域分配器（节点在其上分配；**arena-scoped** 所有权）。
 * @param[out] outStack 栈对象。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/outStack 为空。
 * @retval XG_OOM       超出 arena 配额。
 * @note 栈内节点不可变；push 只追加，pop 只移动栈索引。
 */
XgStatus XgTransformStack_Create(XgArena* arena, XgTransformStack* outStack);

/**
 * @brief 压入局部变换（追加不可变节点）。[STABLE]
 * @param[in,out] stack 变换栈。
 * @param[in]     local 局部矩阵（相对当前栈顶）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM stack 为空。
 * @retval XG_OOM       超出 arena 配额。
 * @note O(1)；新节点缓存"到根的组合矩阵"，故取栈顶也是 O(1)。
 */
XgStatus XgTransformStack_Push(XgTransformStack* stack, const XgMatrix3* local);

/**
 * @brief 弹出栈顶。[STABLE]
 * @param[in,out] stack 变换栈。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM stack 为空。
 * @retval XG_RANGE     栈已空（无节点可弹）。
 * @note O(1)；节点**不释放**，随 arena 作用域整体回收。
 */
XgStatus XgTransformStack_Pop(XgTransformStack* stack);

/**
 * @brief 取当前栈顶的复合矩阵。[STABLE]
 * @param[in]  stack 变换栈。
 * @param[out] out   复合矩阵。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM stack/out 为空。
 * @note O(1)；空栈时输出单位阵。
 */
XgStatus XgTransformStack_AskCurrent(const XgTransformStack* stack, XgMatrix3* out);

/**
 * @brief 取栈深。[STABLE]
 * @param[in] stack 变换栈。
 * @return 当前节点数（空栈为 0）。
 * @note 纯读，无分配。
 */
uint32_t XgTransformStack_AskDepth(const XgTransformStack* stack);

/**
 * @brief 取得当前栈顶的不可变快照。[STABLE]
 * @param[in]  stack 变换栈。
 * @param[out] snap  快照。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM stack/snap 为空。
 * @note 快照在其后任意 push/pop 之后仍然有效。
 */
XgStatus XgTransformStack_Snapshot(const XgTransformStack* stack, XgTransformSnapshot* snap);

/**
 * @brief 由快照取回当时的复合矩阵。[STABLE]
 * @param[in]  snap 快照。
 * @param[out] out  矩阵。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM snap/out 为空。
 * @note 快照是 borrowed 视图，随其宿主栈的 arena 作用域失效。
 */
XgStatus XgTransformSnapshot_AskMatrix(const XgTransformSnapshot* snap, XgMatrix3* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_DRAW_TRANSFORM_H */
