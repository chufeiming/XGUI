/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Geometry.h
 *  模块:   layout（L6 布局） / internal（度量与布置的层内契约）
 *  职责:   度量子树、容器子项布局与布置子树的层内接口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **Measure 与 Arrange 拆成两阶段**（08 篇 §2）：Measure 回答"在给定可用
 *      空间下我想要多大"，Arrange 回答"拿到最终矩形后把子树摆进去"。拆开后
 *      Measure 可按 (控件, 可用宽高, 模式, 版本号) 缓存。
 *      **遍历一律显式栈**：布局树深度由用户数据决定，递归遍历会爆栈；本层的
 *      三个遍历函数都用显式栈并带**深度计数**，超 `XG_LAYOUT_DEPTH_MAX` 即
 *      返回 `XG_LAYOUT_DEPTH_LIMIT`（不静默截断）。
 *
 *      **管理器是约束图的预设**（08 篇 §4）：Flex / Grid / Stack 的几何计算
 *      只是"某组常见约束的快捷方式"，不是第二套语义。显式约束由求解器给出，
 *      优先级高于管理器的默认摆放。
 *
 *      **本层看不到控件对象表** ⇒ 子项尺寸只能来自本层自己的数据
 *      （Flex 的 basis、Grid 的轨道、已度量的结果）。内容尺寸的来源缺口写在
 *      交付报告里，由上层裁定。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/rect、layout/layout（仅允许向下或同层）
 *  导出:   无（内部契约；实现见 src/Layout/Engine.cpp）
 *  不变量: 度量与布置的输出尺寸恒非负；布置写入的矩形位于父容器坐标系
 *  线程:   immutable（只读句柄表；写入由调用方在持锁下完成）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *      2026-10-23  rev2  批次 5 B5-1/B5-2/B5-3：solveAndPlace 追加布局管理器参数
 *                       （逻辑方向 + 锚定属性）、新增"绑定子树全量失效"入口
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-25  rev4  批次 9c W-RTL：新增 `resolveConstraint`——**语义→几何
 *                       映射层**的唯一方向解释点（求解器内核去方向化，08 篇 §8）
 *============================================================================*/
#ifndef XGUI_LAYOUT_INTERNAL_GEOMETRY_H
#define XGUI_LAYOUT_INTERNAL_GEOMETRY_H

#include <stdint.h>

#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Layout/Layout.h"
#include "Layout/Internal/LayoutStore.h"
#include "Layout/Internal/Solver.h"

namespace xgui {
namespace layout {

/// 度量子树（**无递归**：显式栈；深度超限返回 XG_LAYOUT_DEPTH_LIMIT）。
///
/// @param[in]  reg          句柄表（调用方持锁；本函数会写回度量结果）。
/// @param[in]  widget       被度量的控件句柄。
/// @param[in]  availWidth   可用宽度（负值 = 无界）。
/// @param[in]  availHeight  可用高度（负值 = 无界）。
/// @param[in]  mode         度量模式。
/// @param[out] out          度量结果。
/// @return XG_OK 成功；XG_LAYOUT_DEPTH_LIMIT 布局树深度超限。
XgStatus measureSubtree(LayoutRegistry& reg, XgHandle widget,
                        float availWidth, float availHeight,
                        XgMeasureMode mode, XgMeasureResult& out);

/// 计算容器子项的矩形（管理器驱动；**无递归**：只看直接子项）。
///
/// @param[in]  reg         句柄表（调用方持锁）。
/// @param[in]  node        容器节点。
/// @param[in]  rect        容器最终矩形（父坐标系）。
/// @param[out] outChildren 子控件句柄序列（与 outRects 同序）。
/// @param[out] outRects    子控件矩形序列（与 outChildren 同序）。
/// @note **绝对定位的子项不参与流式排列，但仍在 outChildren 里**（仍是该布局
///       的子项：可被 AskGeometry 读回、可被遍历）。
void layoutChildren(const LayoutRegistry& reg, const WidgetNode& node,
                    const XgRectF& rect, std::vector<XgHandle>& outChildren,
                    std::vector<XgRectF>& outRects);

/// 求解容器约束并把解出的位置覆盖到子项矩形上。
///
/// @param[in]  node     容器节点。
/// @param[in]  rect     容器最终矩形（父坐标系）。
/// @param[in]  kids     子项句柄序列。
/// @param[in]  kidRects 子项矩形（进：管理器摆放；出：约束覆盖后的位置）。
/// @param[out] solved   求解结果（未满足软约束数等）。
/// @param[in]  obj      容器绑定的布局管理器（可空 ⇒ 无方向、无锚定属性）。
/// @return XG_OK 成功；XG_LAYOUT_CYCLE 约束图成环；XG_LAYOUT_INFEASIBLE 硬约束互斥。
/// @note 参与求解的约束 = **用户显式约束 ＋ 锚定属性展开的约束边**（锚定是
///       约束图的一种形状，不是第二套求解器，08 篇 §4.1）。
XgStatus solveAndPlace(const WidgetNode& node, const XgRectF& rect,
                        const std::vector<XgHandle>& kids,
                        std::vector<XgRectF>& kidRects, SolveResult& solved,
                        const LayoutObject* obj);

/// 把一条**逻辑边**约束解析为**方向无关**的求解输入（**镜像的唯一落点**）。
///
/// @param[in]  c        逻辑约束（边是逻辑边：START / END / CENTER / BASELINE）。
/// @param[in]  sizeFrom from 控件在该轴上的尺寸。
/// @param[in]  sizeTo   to 控件（父容器）在该轴上的尺寸。
/// @param[in]  baseFrom from 控件的基线偏移（仅 BASELINE 边用）。
/// @param[in]  baseTo   to 控件的基线偏移（仅 BASELINE 边用）。
/// @param[in]  rtl      水平轴是否处于 RTL（逻辑起 = 右、逻辑止 = 左）。
/// @return 方向无关的求解输入（`ResolvedConstraint`）。
/// @note ★ **方向只在这里被解释一次**（08 篇 §8）：约束图里写的是逻辑边，
///       方向翻转时**约束本身不用重写**，只有"起止"的物理含义翻转 ⇒ 同一份
///       约束在 LTR / RTL 下自动得到镜像的摆放。
/// @note ★ **求解器内核不含方向**（批次 9c W-RTL 的结构裁定）：方向判断若进入
///       求解器内核，会让约束图与方向纠缠 ⇒ 求解器只处理"已解析的物理偏移"。
/// @note **方向只影响水平轴**：垂直轴的 START = 上、END = 下恒定。
ResolvedConstraint resolveConstraint(const XgConstraint& c, float sizeFrom, float sizeTo,
                                     float baseFrom, float baseTo, bool rtl);

/// 布置子树（**无递归**：显式栈；深度超限返回 XG_LAYOUT_DEPTH_LIMIT）。
///
/// @param[in] reg    句柄表（调用方持锁；本函数会写回子项矩形）。
/// @param[in] widget 被布置的控件句柄。
/// @param[in] rect   最终矩形（父坐标系）。
/// @return XG_OK 成功；XG_LAYOUT_DEPTH_LIMIT 深度超限；
///         XG_LAYOUT_CYCLE 约束图成环；XG_LAYOUT_INFEASIBLE 硬约束互斥。
XgStatus arrangeSubtree(LayoutRegistry& reg, XgHandle widget,
                         const XgRectF& rect);

/// 把布局**绑定容器的整棵子树**标脏并递增度量版本号（**全量失效**）。
///
/// @param[in] reg 句柄表（调用方持锁）。
/// @param[in] obj 布局管理器（失效计数写回其中）。
/// @note 用途：切换逻辑方向 ⇒ 布局全量失效 + 重排（08 篇 §8 实现要点第 4 条）。
/// @note 深度超限时退化为"全表标脏"（不留半失效状态）。
void invalidateBoundSubtree(LayoutRegistry& reg, LayoutObject& obj);

}  // namespace layout
}  // namespace xgui

#endif /* XGUI_LAYOUT_INTERNAL_GEOMETRY_H */
