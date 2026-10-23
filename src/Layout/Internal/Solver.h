/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Solver.h
 *  模块:   layout（L6 布局） / internal（约束求解器的层内契约）
 *  职责:   约束子图的求解接口（拓扑排序 + 传播 + 自由度填充）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **算法是"拓扑排序 + 传播 + 自由度填充"，不是通用 LP**（08 篇 §3.4）：
 *      传播法给出**具体哪个约束被放弃**，可解释性是可诊断性的前提；通用 LP
 *      只给一组权重，宿主无法回答"哪条约束没满足、为什么"。
 *      **变量取"控件在某轴上的起点"**：控件的尺寸由它自己的度量/管理器给出
 *      （已知量），约束只决定**位置**。这样每条约束都化归为
 *      `pos(from) = scale * pos(to) + offset` 的仿射关系，等式可传播、不等式
 *      只在求值后判定。
 *
 *      **无递归**：拓扑排序用 Kahn 的显式队列，传播用显式队列；环由"队列耗尽
 *      而变量未全部出队"判定 ⇒ XG_LAYOUT_CYCLE。
 *      **硬软两段传播**：先传播硬约束（不可违反），再传播软约束。软约束与硬
 *      冲突时**放弃软约束**（计入未满足数），软约束之间冲突时**取强度高者**
 *      （08 篇 §3.4 第 5 步）。两段分离避免了"硬值被软值顶掉后又顶回来"的
 *      反复传播。
 *
 *      **自由度填充**：既无硬约束又无软约束的位置变量按容器锚点顺序铺开——
 *      这是"没有约束就没有位置"时的确定性兜底，不是猜测。
 *      **传播轨迹是可导出的**（08 篇 §3.4 的可解释性）：求解结果带两个计数——
 *      `variableCount`（参与求解的变量数 = 节点数 × 2 轴）与 `propagationSteps`
 *      （**传播中被确定**的变量数，硬软两段合计）。⚠ **实现是一趟传播、没有多轮
 *      迭代** ⇒ "迭代次数"只能对应前者，"传播步数"对应后者（不得凭空造字段）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/constraint、layout/layout（同层或向下）
 *  导出:   无（内部契约；实现见 src/Layout/Engine.cpp）
 *  不变量: 求解输出与输入节点**同序同长**；节点[0] 为容器锚点；
 *          失败时 status 非 XG_OK 且不产出位置
 *  线程:   immutable（纯函数：输入只读，输出写调用方的缓冲）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *      2026-10-22  rev2  求解结果追加 variableCount / propagationSteps 两个传播轨迹
 *                       计数（单次求解的可解释性读回口，见公共头 XgLayout_AskTrace）
 *      2026-10-23  rev3  求解入口追加**逻辑方向**参数（批次 5 B5-2）：方向只影响
 *                       水平轴的逻辑边解释，约束本身不用重写（08 篇 §8）
 *      2026-10-23  rev4  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_LAYOUT_INTERNAL_SOLVER_H
#define XGUI_LAYOUT_INTERNAL_SOLVER_H

#include <stdint.h>

#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Constraint.h"
#include "XGUI/Layout/Layout.h"

namespace xgui {
namespace layout {

/// 求解输入节点（控件 + 已知尺寸 + 可选锚点 + 可选预设位置）。
struct SolveNode {
    XgHandle widget = XG_HANDLE_NULL;  ///< 控件句柄
    float    sizeH = 0.0f;             ///< 已知横向尺寸（0 = 未知）
    float    sizeV = 0.0f;             ///< 已知纵向尺寸（0 = 未知）
    float    baseline = 0.0f;          ///< 基线偏移（相对顶边；0 = 无基线）
    bool     anchored = false;         ///< true = 位置已知（容器锚点）
    float    anchorH = 0.0f;           ///< 锚点横坐标
    float    anchorV = 0.0f;           ///< 锚点纵坐标
    bool     hasPreferred = false;     ///< true = 有预设位置（管理器的摆放结果）
    float    prefH = 0.0f;             ///< 预设横坐标（自由度填充时采用）
    float    prefV = 0.0f;             ///< 预设纵坐标（自由度填充时采用）
};

/// 求解结果。
struct SolveResult {
    XgStatus status = XG_OK;           ///< XG_OK / XG_LAYOUT_CYCLE / XG_LAYOUT_INFEASIBLE
    int32_t  unsatisfied = 0;          ///< 未满足（被放弃）的软约束数
    int32_t  cycleCount = 0;           ///< 环上的变量数（诊断用）
    int32_t  variableCount = 0;        ///< 参与求解的变量数（节点数 × 2 轴）
    int32_t  propagationSteps = 0;     ///< 传播中被确定的变量数（硬+软两段合计）
    std::vector<XgHandle> widgets;     ///< 被求解的控件（与输入同序）
    std::vector<float> posH;           ///< 各控件的横向起点
    std::vector<float> posV;           ///< 各控件的纵向起点
};

/// 求解容器的约束子图（**无递归**：拓扑排序与传播都用显式队列）。
///
/// @param[in]  constraints 容器的约束表（只取参与求解的项）。
/// @param[in]  nodes      节点表；**nodes[0] 必须是容器锚点**。
/// @param[in]  direction  布局的逻辑方向（**只影响水平轴**的逻辑边解释）。
/// @param[out] out        求解结果（失败时只写 status 与诊断计数）。
/// @return XG_OK 成功；XG_LAYOUT_CYCLE 约束图成环；XG_LAYOUT_INFEASIBLE 硬约束互斥。
/// @note 失败时**不产出位置**（调用方不得使用半成品几何）。
/// @note 方向是**求解期**的物理解释：约束图里写的是逻辑边（START/END），方向
///       翻转时约束本身不用重写（08 篇 §8）。
XgStatus solveConstraintGraph(const std::vector<XgConstraint>& constraints,
                              const std::vector<SolveNode>& nodes,
                              XgLayoutDirection direction,
                              SolveResult& out);

}  // namespace layout
}  // namespace xgui

#endif /* XGUI_LAYOUT_INTERNAL_SOLVER_H */
