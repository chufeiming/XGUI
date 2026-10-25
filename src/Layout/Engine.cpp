/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Engine.cpp
 *  模块:   layout（L6 布局） / engine（约束求解器与几何引擎）
 *  职责:   约束子图的求解（拓扑排序 + 传播 + 自由度填充）与度量 / 布置的几何计算
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是 L6 的算法内核**：约束求解（08 篇 §3）与度量 / 布置几何
 *      （08 篇 §2、§4）都在这里，公共头只做参数校验与转发。
 *      **约束化归为仿射关系**：控件尺寸是已知量（来自度量 / Flex basis / Grid
 *      轨道），约束只决定**位置**。于是每条等式都化归为
 *      `pos(from) = scale * pos(to) + offset`：
 *        EQUAL   ⇒ scale = 1，offset = off(to) - off(from)
 *        ADD     ⇒ scale = 1，offset = off(to) + delta - off(from)
 *        PERCENT ⇒ scale = ratio，offset = off(to) * ratio - off(from)
 *        LESS    ⇒ pos(from) <= pos(to) + off(to) - off(from)（不等式，不定位）
 *        GREATER ⇒ pos(from) >= pos(to) + off(to) - off(from)
 *      其中 off(edge) 是边相对控件起点的偏移（START=0、END=size、CENTER=size/2、
 *      BASELINE=baseline）。
 *      **硬软两段传播**：先传播硬约束（strength = 1 且未标 BREAKABLE），再传播
 *      软约束。软约束与硬值冲突 ⇒ **放弃软约束**（计入未满足数）；软约束之间
 *      冲突 ⇒ **取强度高者**。两段分离避免了"硬值被软值顶掉又顶回来"的反复
 *      传播，也让"哪个约束被放弃"可诊断（08 篇 §3.4 的可解释性要求）。
 *
 *      **无递归**：拓扑排序用 Kahn 的显式队列，传播用同一队列；度量与布置的
 *      树遍历用显式栈 + 深度计数，超 `XG_LAYOUT_DEPTH_MAX` 即
 *      `XG_LAYOUT_DEPTH_LIMIT`（不静默截断）。
 *      **管理器的几何是"约束图的预设"**：Flex / Grid / Stack 的摆放先算出来，
 *      再由**显式约束的求解结果覆盖位置**（显式声明优先于预设）。
 *      **方向翻转落在两处**：① **边的物理解释**（`resolveConstraint` /
 *      `edgeOffsetOf`）——约束图里写的是**逻辑边**（START/END），方向翻转时约束
 *      本身不用重写，只有"起止"的物理含义翻转（08 篇 §8）⇒ 同一份约束在 LTR/RTL
 *      下自动得到镜像摆放；锚定规格展开出的约束边同样走这条路径 ⇒ **同一份锚定
 *      规格写法不变**。★ 这条解释**发生在语义→几何的映射层**（求解之前），
 *      **不在求解器内核里** ⇒ 求解器与方向彻底解耦（批次 9c W-RTL 的结构裁定）。
 *      ② **流式排列的主轴**（`placeFlex` / `placeGrid` 按**逻辑起边**量距）⇒ RTL
 *      下水平主轴逐项镜像、**垂直轴不受影响**；绝对定位是**物理逃生口**，不翻转。
 *
 *      **锚定与绝对定位的落点**：锚定在求解前展开成两条约束边（与 Flex/Grid
 *      同源）；绝对定位的子项在 `layoutChildren` 里被**移出流式排列**但保留在
 *      子项序列里（⇒ 仍是该布局的子项，可读回 / 可遍历）。
 *      **传播轨迹的计数点**（08 篇 §3.4 的可解释性 ⇒ 公共头 XgLayout_AskTrace）：
 *        · `variableCount`     ← `varCount`（节点数 × 2 轴），即"参与求解的变量数"；
 *        · `propagationSteps`  ← **传播中新确定**的变量数：硬约束段 + 软约束段两处
 *          `target.determined = true` 各计一次（**自由度填充不算**——它不是传播）；
 *        · 被放弃的软约束数   ← `out.unsatisfied`（`dropped` 标记的边数）。
 *      ⚠ **实现是一趟传播、没有多轮迭代**（拓扑序上一趟，分两段）⇒ 不得凭空造
 *      "迭代轮次"字段。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/rect、layout/constraint、layout/flex、
 *          layout/grid、layout/layout、layout/layoutmgr、layout/stack、
 *          layout/internal 下的私有头（仅允许向下或同层依赖）
 *  导出:   无（层内算法实现；对外只经由 src/Layout 下的公共入口实现文件）
 *  不变量: 求解输出的坐标与输入节点同序同长；布置写入的矩形尺寸恒非负；
 *          任何失败路径都不留下半成品几何
 *  线程:   immutable（只读句柄表；写入由调用方在持锁下完成）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *      2026-10-22  rev2  求解器产出传播轨迹计数（variableCount / propagationSteps），
 *                       供公共头 XgLayout_AskTrace 读回（单次求解的可解释性）
 *      2026-10-23  rev3  批次 5 B5-1/B5-2/B5-3 的求解侧落地：边的物理解释**方向
 *                       感知**（edgeOffsetOf 是方向翻转的唯一落点）；锚定规格在
 *                       求解前展开成约束边；绝对定位子项移出流式排列但保留子项
 *                       身份；新增"绑定子树全量失效"（方向切换 ⇒ 重排）
 *      2026-10-23  rev4  **流式排列的主轴方向由布局的 direction 决定**（08 篇 §8）：
 *                       Flex 主轴按逻辑起边量距、Grid 列轨道在 RTL 下镜像 ⇒ 行内
 *                       排列从右到左；垂直轴不变；绝对定位仍不翻转
 *      2026-10-23  rev5  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev6  **Flex 换行落地**（`XG_FLEX_WRAP_*`）：切分规则抽到
 *                       Layout/Internal/FlexWrap.h（度量与布置共用一份；只在 LTR 生效）
 *      2026-10-24  rev7  **折行两阶段同源**（P1 整改）：布置后按容器自身尺寸重新
 *                       度量 ⇒ 度量盒装得下实际内容；订正「不漂移」这一未兑现保证
 *      2026-10-25  rev8  **批次 9c W-RTL：求解器内核去方向化**——方向解释从求解
 *                       器内核**上移到语义→几何映射层**（新增 `resolveConstraint`，
 *                       产出方向无关的 `ResolvedConstraint`）⇒ 约束图与方向不纠缠
 *                       （08 篇 §8）；几何逐位不变（默认 LTR 行为零回归）
 *============================================================================*/
#include "Layout/Internal/AnchorRules.h"
#include "Layout/Internal/ConstraintStore.h"
#include "Layout/Internal/FlexWrap.h"
#include "Layout/Internal/Geometry.h"
#include "Layout/Internal/LayoutStore.h"
#include "Layout/Internal/Solver.h"

#include <math.h>

#include <algorithm>
#include <unordered_map>

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Constraint.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Grid.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Layout/Stack.h"

namespace xgui {
namespace layout {
namespace {

/// 位置比较容差（逻辑像素；1e-4 足以区分"排版差"与"浮点噪声"）。
constexpr float kEps = 1e-4f;

/// 求解变量：控件在某轴上的起点坐标。
struct SolveVar {
    float    pos = 0.0f;        ///< 起点坐标
    bool     determined = false;///< 是否已被确定
    bool     hard = false;      ///< 当前值是否来自硬约束
    int32_t  indegree = 0;      ///< 入度（以本变量为目标的等式数）
    std::vector<int32_t> outEdges;  ///< 以本变量为**源**的等式下标
};

/// 求解等式：pos(target) = scale * pos(source) + offset。
struct SolveEdge {
    int32_t source = -1;        ///< 源变量（to 侧）
    int32_t target = -1;        ///< 目标变量（from 侧）
    float   scale = 1.0f;       ///< 比例系数
    float   offset = 0.0f;      ///< 常数项
    bool    hard = true;        ///< 是否硬约束
    float   strength = 1.0f;    ///< 强度（软约束的取舍权重）
    bool    inequality = false; ///< true = 不等式（只判定，不定位）
    bool    greater = false;    ///< true = >=（否则 <=）
    bool    dropped = false;    ///< true = 已被放弃（计入未满足数）
};

/// 边相对控件起点的偏移（**方向感知**：水平轴的 START/END 是**逻辑边**）。
///
/// @param[in] edge      边。
/// @param[in] size      控件在该轴上的尺寸。
/// @param[in] baseline  基线偏移（仅 BASELINE 边用）。
/// @param[in] rtl       水平轴是否处于 RTL（逻辑起 = 右、逻辑止 = 左）。
/// @param[in] axisIndex 轴下标（0 = 水平，1 = 垂直）。
/// @return 边相对控件起点的偏移。
/// @note **方向只影响水平轴**：垂直轴的 START=上、END=下恒定（08 篇 §8）。
/// @note 这是**方向翻转的唯一落点**：约束图里写的是逻辑边（START/END），
///       方向翻转时约束本身不用重写，只有"起止"的物理解释翻转 ⇒ 同一份约束
///       在 LTR / RTL 下自动得到镜像的摆放。
float edgeOffsetOf(XgEdge edge, float size, float baseline, bool rtl, int32_t axisIndex) {
    switch (edge) {
        case XG_EDGE_START:
            return (axisIndex == 0 && rtl) ? size : 0.0f;
        case XG_EDGE_END:
            return (axisIndex == 0 && rtl) ? 0.0f : size;
        case XG_EDGE_CENTER:
            return size * 0.5f;
        case XG_EDGE_BASELINE:
            return baseline;
        default:
            return 0.0f;
    }
}

/// 约束的轴下标（0 = 水平，1 = 垂直）。
int32_t axisIndexOf(XgAxis axis) {
    return (axis == XG_AXIS_V) ? 1 : 0;
}

/// 变量下标 = 节点下标 * 2 + 轴下标。
int32_t varIndexOf(int32_t nodeIndex, int32_t axisIndex) {
    return nodeIndex * 2 + axisIndex;
}

/// 已解析约束是否**参与本轮求解**（SOLVE 位）。
///
/// @param[in] c 已解析约束。
/// @return true 表示参与。
/// @note 与 `constraintParticipates()` 同口径，但作用于**方向无关**的形态
///       （求解器内核看不到 `XgConstraint` ⇒ 也不依赖 ConstraintStore.h）。
bool resolvedParticipates(const ResolvedConstraint& c) {
    return (c.flags & XG_CONSTRAINT_FLAG_SOLVE) != 0u;
}

/// 已解析约束是否**可被放弃**（BREAKABLE 位 ⇒ 软约束）。
///
/// @param[in] c 已解析约束。
/// @return true 表示可放弃。
bool resolvedBreakable(const ResolvedConstraint& c) {
    return (c.flags & XG_CONSTRAINT_FLAG_BREAKABLE) != 0u;
}

}  // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 语义 → 几何：逻辑边的物理解释（**方向翻转的唯一落点**）
 * ─────────────────────────────────────────────────────────────────────────── */

ResolvedConstraint resolveConstraint(const XgConstraint& c, float sizeFrom, float sizeTo,
                                     float baseFrom, float baseTo, bool rtl) {
    ResolvedConstraint out;
    out.from = c.from;
    out.to = c.to;
    out.axis = c.axis;
    out.kind = c.kind;
    out.delta = c.delta;
    out.ratio = c.ratio;
    out.strength = c.strength;
    out.flags = c.flags;
    /* 逻辑边（START/END/CENTER/BASELINE）⇒ 相对该控件**起点**的物理偏移。
     * ★ 方向只在这里被解释：RTL 下水平轴的 START = 右（偏移 = size）、
     *   END = 左（偏移 = 0）⇒ 约束本身不用重写（08 篇 §8）。 */
    const int32_t axis = axisIndexOf(c.axis);
    out.offFrom = edgeOffsetOf(c.fromEdge, sizeFrom, baseFrom, rtl, axis);
    out.offTo = edgeOffsetOf(c.toEdge, sizeTo, baseTo, rtl, axis);
    return out;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 约束求解
 * ─────────────────────────────────────────────────────────────────────────── */

XgStatus solveConstraintGraph(const std::vector<ResolvedConstraint>& constraints,
                              const std::vector<SolveNode>& nodes,
                              SolveResult& out) {
    out.status = XG_OK;
    out.unsatisfied = 0;
    out.cycleCount = 0;
    out.variableCount = 0;
    out.propagationSteps = 0;
    out.widgets.clear();
    out.posH.clear();
    out.posV.clear();
    if (nodes.empty()) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **本函数不含方向**（批次 9c W-RTL 的结构裁定）：逻辑边已在**映射层**
     *   被解析成"相对起点的物理偏移"（`ResolvedConstraint::offFrom/offTo`）⇒
     *   求解器内核与方向彻底解耦 ⇒ 约束图与方向不纠缠（08 篇 §8）。
     *   ⇒ 同一份逻辑约束在 LTR / RTL 下自动得到镜像的摆放（偏移量不同而已）。 */

    /* 节点下标查找（句柄 → 下标）。 */
    std::unordered_map<XgHandle, int32_t> indexOf;
    indexOf.reserve(nodes.size() * 2u);
    for (size_t i = 0u; i < nodes.size(); ++i) {
        indexOf[nodes[i].widget] = static_cast<int32_t>(i);
    }

    const size_t varCount = nodes.size() * 2u;
    /* 传播轨迹的"变量数"＝**节点数 × 2 轴**（变量下标见 varIndexOf）：这才是
     * "参与本次求解的变量数"——不是控件数、也不是约束数。 */
    out.variableCount = static_cast<int32_t>(varCount);
    std::vector<SolveVar> vars(varCount);
    std::vector<SolveEdge> edges;

    /* 锚点：nodes[0] 是容器，其位置由最终矩形给定。 */
    for (int32_t axis = 0; axis < 2; ++axis) {
        const size_t v = static_cast<size_t>(varIndexOf(0, axis));
        vars[v].determined = nodes[0].anchored;
        vars[v].hard = true;
        vars[v].pos = (axis == 0) ? nodes[0].anchorH : nodes[0].anchorV;
    }

    /* 建边：每条参与求解的约束化归为一条仿射关系。 */
    for (const ResolvedConstraint& c : constraints) {
        if (!resolvedParticipates(c)) {
            continue;
        }
        auto fromIt = indexOf.find(c.from);
        if (fromIt == indexOf.end()) {
            continue;  /* 引用了本子图外的控件 ⇒ 不参与本轮求解 */
        }
        int32_t toIndex = 0;
        if (!XgHandle_IsNull(c.to)) {
            auto toIt = indexOf.find(c.to);
            if (toIt == indexOf.end()) {
                continue;
            }
            toIndex = toIt->second;
        }
        const int32_t axis = axisIndexOf(c.axis);
        const float offFrom = c.offFrom;
        const float offTo = c.offTo;

        SolveEdge edge;
        edge.source = varIndexOf(toIndex, axis);
        edge.target = varIndexOf(fromIt->second, axis);
        edge.hard = (c.strength >= 1.0f) && !resolvedBreakable(c);
        edge.strength = c.strength;
        switch (c.kind) {
            case XG_CONSTRAINT_EQUAL:
                edge.scale = 1.0f;
                edge.offset = offTo - offFrom;
                break;
            case XG_CONSTRAINT_ADD:
                edge.scale = 1.0f;
                edge.offset = offTo + c.delta - offFrom;
                break;
            case XG_CONSTRAINT_PERCENT:
                edge.scale = c.ratio;
                edge.offset = offTo * c.ratio - offFrom;
                break;
            case XG_CONSTRAINT_LESS:
                edge.inequality = true;
                edge.greater = false;
                edge.scale = 1.0f;
                edge.offset = offTo - offFrom;
                break;
            case XG_CONSTRAINT_GREATER:
                edge.inequality = true;
                edge.greater = true;
                edge.scale = 1.0f;
                edge.offset = offTo - offFrom;
                break;
            default:
                break;
        }
        const int32_t edgeIndex = static_cast<int32_t>(edges.size());
        edges.push_back(edge);
        vars[static_cast<size_t>(edge.source)].outEdges.push_back(edgeIndex);
        vars[static_cast<size_t>(edge.target)].indegree += 1;
    }

    /* ── 阶段 0：整图拓扑排序（检环） ─────────────────────────────────────── */
    std::vector<int32_t> queue;
    queue.reserve(varCount);
    for (size_t i = 0u; i < varCount; ++i) {
        if (vars[i].indegree == 0) {
            queue.push_back(static_cast<int32_t>(i));
        }
    }
    std::vector<int32_t> order;
    order.reserve(varCount);
    size_t head = 0u;
    while (head < queue.size()) {
        const int32_t v = queue[head];
        ++head;
        order.push_back(v);
        for (int32_t ei : vars[static_cast<size_t>(v)].outEdges) {
            const SolveEdge& e = edges[static_cast<size_t>(ei)];
            vars[static_cast<size_t>(e.target)].indegree -= 1;
            if (vars[static_cast<size_t>(e.target)].indegree == 0) {
                queue.push_back(e.target);
            }
        }
    }
    if (order.size() != varCount) {
        /* 队列耗尽而变量未全部出队 ⇒ 图中有环。 */
        out.status = XG_LAYOUT_CYCLE;
        out.cycleCount = static_cast<int32_t>(varCount - order.size());
        return XG_LAYOUT_CYCLE;
    }

    /* ── 阶段 H：硬约束传播 ──────────────────────────────────────────────── */
    for (int32_t v : order) {
        if (!vars[static_cast<size_t>(v)].determined) {
            continue;
        }
        for (int32_t ei : vars[static_cast<size_t>(v)].outEdges) {
            SolveEdge& e = edges[static_cast<size_t>(ei)];
            if (!e.hard || e.inequality) {
                continue;
            }
            const float value = e.scale * vars[static_cast<size_t>(v)].pos + e.offset;
            SolveVar& target = vars[static_cast<size_t>(e.target)];
            if (!target.determined) {
                target.pos = value;
                target.determined = true;
                target.hard = true;
                out.propagationSteps += 1;  /* 传播中**新确定**了一个变量 */
            } else if (fabsf(target.pos - value) > kEps) {
                /* 两个硬约束对同一位置给出不同的值 ⇒ 互斥。 */
                out.status = XG_LAYOUT_INFEASIBLE;
                return XG_LAYOUT_INFEASIBLE;
            }
        }
    }

    /* ── 阶段 S：软约束预选与传播 ────────────────────────────────────────── */
    /* 同一目标变量只保留强度最高的一条软约束，其余直接标记为"未满足"。 */
    std::vector<int32_t> bestSoft(varCount, -1);
    for (size_t ei = 0u; ei < edges.size(); ++ei) {
        SolveEdge& e = edges[ei];
        if (e.hard || e.inequality) {
            continue;
        }
        int32_t& best = bestSoft[static_cast<size_t>(e.target)];
        if (best < 0) {
            best = static_cast<int32_t>(ei);
            continue;
        }
        if (e.strength > edges[static_cast<size_t>(best)].strength) {
            edges[static_cast<size_t>(best)].dropped = true;
            best = static_cast<int32_t>(ei);
        } else {
            e.dropped = true;
        }
    }
    for (int32_t v : order) {
        if (!vars[static_cast<size_t>(v)].determined) {
            continue;
        }
        for (int32_t ei : vars[static_cast<size_t>(v)].outEdges) {
            SolveEdge& e = edges[static_cast<size_t>(ei)];
            if (e.hard || e.inequality || e.dropped) {
                continue;
            }
            const float value = e.scale * vars[static_cast<size_t>(v)].pos + e.offset;
            SolveVar& target = vars[static_cast<size_t>(e.target)];
            if (!target.determined) {
                target.pos = value;
                target.determined = true;
                target.hard = false;
                out.propagationSteps += 1;  /* 软约束段**新确定**了一个变量 */
            } else if (fabsf(target.pos - value) > kEps) {
                /* 与已确定值（硬值或更强的软值）冲突 ⇒ 放弃本条软约束。 */
                e.dropped = true;
            }
        }
    }

    /* ── 自由度填充 ──────────────────────────────────────────────────────── */
    /* 既无硬约束又无软约束的位置变量：优先采用**管理器的预设位置**（管理器是
     * 约束图的预设，它的位置不该被填充覆盖）；没有预设时按锚点顺序铺开。 */
    float cursorH = nodes[0].anchorH;
    float cursorV = nodes[0].anchorV;
    for (size_t i = 0u; i < nodes.size(); ++i) {
        const int32_t vh = varIndexOf(static_cast<int32_t>(i), 0);
        const int32_t vv = varIndexOf(static_cast<int32_t>(i), 1);
        if (!vars[static_cast<size_t>(vh)].determined) {
            vars[static_cast<size_t>(vh)].pos =
                nodes[i].hasPreferred ? nodes[i].prefH : cursorH;
            vars[static_cast<size_t>(vh)].determined = true;
        }
        if (!vars[static_cast<size_t>(vv)].determined) {
            vars[static_cast<size_t>(vv)].pos =
                nodes[i].hasPreferred ? nodes[i].prefV : cursorV;
            vars[static_cast<size_t>(vv)].determined = true;
        }
        const float endH = vars[static_cast<size_t>(vh)].pos + nodes[i].sizeH;
        const float endV = vars[static_cast<size_t>(vv)].pos + nodes[i].sizeV;
        if (endH > cursorH) {
            cursorH = endH;
        }
        if (endV > cursorV) {
            cursorV = endV;
        }
    }

    /* ── 不等式判定 ──────────────────────────────────────────────────────── */
    for (SolveEdge& e : edges) {
        if (!e.inequality) {
            continue;
        }
        const SolveVar& src = vars[static_cast<size_t>(e.source)];
        const SolveVar& tgt = vars[static_cast<size_t>(e.target)];
        if (!src.determined || !tgt.determined) {
            continue;  /* 自由端 ⇒ 无从判定（不是冲突） */
        }
        const float rhs = e.scale * src.pos + e.offset;
        const bool violated = e.greater ? (tgt.pos < rhs - kEps) : (tgt.pos > rhs + kEps);
        if (!violated) {
            continue;
        }
        if (e.hard) {
            out.status = XG_LAYOUT_INFEASIBLE;
            return XG_LAYOUT_INFEASIBLE;
        }
        e.dropped = true;
    }

    int32_t unsatisfied = 0;
    for (const SolveEdge& e : edges) {
        if (e.dropped) {
            unsatisfied += 1;
        }
    }
    out.unsatisfied = unsatisfied;
    out.widgets.resize(nodes.size());
    out.posH.resize(nodes.size());
    out.posV.resize(nodes.size());
    for (size_t i = 0u; i < nodes.size(); ++i) {
        out.widgets[i] = nodes[i].widget;
        out.posH[i] = vars[static_cast<size_t>(varIndexOf(static_cast<int32_t>(i), 0))].pos;
        out.posV[i] = vars[static_cast<size_t>(varIndexOf(static_cast<int32_t>(i), 1))].pos;
    }
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 几何引擎
 * ─────────────────────────────────────────────────────────────────────────── */

namespace {

/// 遍历帧（控件 + 深度）。
struct Visit {
    XgHandle widget = XG_HANDLE_NULL;
    int32_t  depth = 1;
};

/// 取控件在某轴上的已知尺寸（度量结果优先，其次已布置的矩形）。
float knownSizeOf(const LayoutRegistry& reg, XgHandle widget, int32_t axisIndex) {
    auto it = reg.widgets.find(widget);
    if (it == reg.widgets.end()) {
        return 0.0f;
    }
    const WidgetNode& node = it->second;
    if (node.hasMeasured) {
        return (axisIndex == 0) ? node.measured.width : node.measured.height;
    }
    return (axisIndex == 0) ? node.bounds.size.width : node.bounds.size.height;
}

/// Flex 子项属性表（**索引化**：子控件句柄 → 子项属性）。
///
/// ⚠ **为什么要索引化**：子项属性原先靠"线性扫描 `obj.children`"查 ⇒ N 个子项
///   就是 N² 次比较（深度 10000 的链式用例实测 698 ms 的主因）⇒ 一次建表、
///   之后 O(1) 查。建表保持"**首个匹配胜出**"的口径（与线性扫描同语义）。
using FlexItemMap = std::unordered_map<XgHandle, XgFlexItem>;

/// 建 Flex 子项属性表（未登记的子项不在表里 ⇒ 查时用默认值）。
///
/// @param[in] obj 布局对象。
/// @return 子控件 → 子项属性。
FlexItemMap buildFlexItemMap(const LayoutObject& obj) {
    FlexItemMap map;
    map.reserve(obj.children.size() * 2u + 8u);
    for (const ChildEntry& entry : obj.children) {
        map.emplace(entry.child, entry.flex);  /* 首个匹配胜出 */
    }
    return map;
}

/// 取 Flex 子项属性（未登记 ⇒ 默认：grow=0 / shrink=1 / basis=0）。
///
/// @param[in] map   子项属性表。
/// @param[in] child 子控件句柄。
/// @return 子项属性。
XgFlexItem flexItemOf(const FlexItemMap& map, XgHandle child) {
    const auto it = map.find(child);
    if (it != map.end()) {
        return it->second;
    }
    XgFlexItem fresh = {0.0f, 1.0f, 0.0f, 0, XG_FLEX_ALIGN_AUTO};
    return fresh;
}

/// Flex 排序项（order + 登记序号 ⇒ 稳定排序）。
struct FlexOrderEntry {
    XgHandle child = XG_HANDLE_NULL;
    int32_t  order = 0;
    int32_t  seq = 0;
};

/// 按 order 升序（相同则保持登记顺序）。
bool byFlexOrder(const FlexOrderEntry& a, const FlexOrderEntry& b) {
    if (a.order != b.order) {
        return a.order < b.order;
    }
    return a.seq < b.seq;
}

/// 收集子项并按 Flex 的 order 排序（仅 Flex 语义需要）。
void collectOrderedChildren(const LayoutRegistry& reg, const LayoutObject& obj,
                            std::vector<XgHandle>& out) {
    std::vector<XgHandle> kids;
    collectManagerChildren(reg, obj, kids);
    if (!isFlexKind(obj.kind)) {
        out = kids;
        return;
    }
    const FlexItemMap items = buildFlexItemMap(obj);
    std::vector<FlexOrderEntry> ordered;
    ordered.reserve(kids.size());
    int32_t seq = 0;
    for (XgHandle child : kids) {
        FlexOrderEntry entry;
        entry.child = child;
        entry.order = flexItemOf(items, child).order;
        entry.seq = seq;
        seq += 1;
        ordered.push_back(entry);
    }
    std::stable_sort(ordered.begin(), ordered.end(), byFlexOrder);
    out.clear();
    out.reserve(ordered.size());
    for (const FlexOrderEntry& entry : ordered) {
        out.push_back(entry.child);
    }
}

/// Flex 主轴下标（0 = 水平，1 = 垂直）。
int32_t flexMainAxis(const LayoutObject& obj) {
    return (obj.direction == XG_FLEX_ROW || obj.direction == XG_FLEX_ROW_REVERSE) ? 0 : 1;
}

/// Flex 是否为反方向。
bool flexIsReversed(const LayoutObject& obj) {
    return obj.direction == XG_FLEX_ROW_REVERSE || obj.direction == XG_FLEX_COLUMN_REVERSE;
}

/// 交叉轴对齐（返回 0=起始 1=居中 2=终止 3=拉伸）。
int32_t flexAlignOf(const FlexItemMap& items, const LayoutObject& obj, XgHandle child) {
    const XgFlexItem item = flexItemOf(items, child);
    if (item.alignSelf != XG_FLEX_ALIGN_AUTO) {
        switch (item.alignSelf) {
            case XG_FLEX_ALIGN_START:
                return kStackAlignStart;
            case XG_FLEX_ALIGN_END:
                return kStackAlignEnd;
            case XG_FLEX_ALIGN_CENTER:
                return kStackAlignCenter;
            case XG_FLEX_ALIGN_STRETCH:
                return kStackAlignStretch;
            case XG_FLEX_ALIGN_BASELINE:
                return kStackAlignStretch;  /* 基线对齐在下方单独处理 */
            default:
                break;
        }
    }
    switch (obj.align) {
        case XG_FLEX_ALIGN_START:
            return kStackAlignStart;
        case XG_FLEX_ALIGN_END:
            return kStackAlignEnd;
        case XG_FLEX_ALIGN_CENTER:
            return kStackAlignCenter;
        case XG_FLEX_ALIGN_STRETCH:
            return kStackAlignStretch;
        default:
            return kStackAlignStretch;
    }
}

}  // namespace
/* ── Flex 布局 ─────────────────────────────────────────────────────────── */

namespace {

/// Flex 的子项摆放（主轴分配 + justify + 交叉轴 align ＋ **折行**）。
///
/// ⚠ **折行（`XG_FLEX_WRAP_*`）**：主轴放不下就换行，切分规则见
///   `Layout/Internal/FlexWrap.h`（度量与布置**共用同一份**）。
///   · **只在 LTR 生效**：08 篇 §13.3.2 明写「RTL 下的折行点未定义」⇒ RTL
///     **不折行**（未闭合项）⇒ 本函数**不自行定义** RTL 的折行点。
///   · **折行点在逻辑主轴上判定**：行盒切分用"距逻辑起边"的距离（与摆放用的
///     `d` 同一空间）⇒ 镜像只作用在**结果坐标**上 ⇒ 不会**双镜像**。
///   · **单行时逐位沿用既有语义**（交叉轴尺寸 = 容器交叉轴尺寸 ⇒ 子项拉伸填满
///     容器）：折行**只在真的折出第二行时**才改变行为。
void placeFlex(const LayoutRegistry& reg, const LayoutObject& obj,
               const XgRectF& rect, const std::vector<XgHandle>& children,
               std::vector<XgRectF>& outRects) {
    const int32_t main = flexMainAxis(obj);
    const int32_t cross = 1 - main;
    const float mainStart = (main == 0) ? rect.origin.x : rect.origin.y;
    const float mainSize = (main == 0) ? rect.size.width : rect.size.height;
    const float crossStart = (cross == 0) ? rect.origin.x : rect.origin.y;
    const float crossSize = (cross == 0) ? rect.size.width : rect.size.height;
    const size_t count = children.size();
    outRects.assign(count, rect);
    if (count == 0u) {
        return;
    }

    /* 反方向：把序列倒过来摆放（其余算法对序列方向不敏感）。 */
    std::vector<XgHandle> seq = children;
    if (flexIsReversed(obj)) {
        std::reverse(seq.begin(), seq.end());
    }

    /* 主轴基准尺寸与权重。 */
    const FlexItemMap items = buildFlexItemMap(obj);
    std::vector<float> sizes(count, 0.0f);
    std::vector<float> growW(count, 0.0f);
    std::vector<float> shrinkW(count, 0.0f);
    float total = 0.0f;
    for (size_t i = 0u; i < count; ++i) {
        XgFlexItem item = flexItemOf(items, seq[i]);
        float base = item.basis;
        if (base <= 0.0f) {
            base = knownSizeOf(reg, seq[i], main);
        }
        sizes[i] = base;
        growW[i] = item.grow;
        shrinkW[i] = item.shrink;
        total += base;
    }
    const float gaps = (count > 1u) ? obj.gap * static_cast<float>(count - 1u) : 0.0f;
    total += gaps;

    /* ── 折行：行盒切分 ────────────────────────────────────────────────── */
    const bool wrapOn = (obj.wrap != XG_FLEX_WRAP_NONE) && !isRtlLayout(obj);
    std::vector<FlexLine> lines;
    if (wrapOn && mainSize > 0.0f) {
        std::vector<float> base(count);
        std::vector<float> crossOf(count);
        for (size_t i = 0u; i < count; ++i) {
            base[i] = sizes[i];
            crossOf[i] = knownSizeOf(reg, seq[i], cross);
        }
        flexBreakLines(base, crossOf, obj.gap, mainSize, lines);
    }
    if (lines.size() <= 1u) {
        /* 单行：主轴内容 = Σ 基准 + 间隙；交叉轴尺寸 = 容器的交叉轴尺寸
         * （子项拉伸填满容器 ⇒ 与折行落地前的语义**逐位一致**）。 */
        FlexLine one;
        one.begin = 0u;
        one.count = count;
        one.main = total;
        one.cross = crossSize;
        lines.assign(1u, one);
    }

    /* 行盒的交叉轴起点：沿交叉轴依次排布；**反向换行**（`XG_FLEX_WRAP_REVERSE`）
     * 从交叉轴**止边**起排（首行贴止边）⇒ 与 CSS `flex-wrap: wrap-reverse` 同形。 */
    std::vector<float> lineCrossStart(lines.size(), crossStart);
    if (obj.wrap == XG_FLEX_WRAP_REVERSE) {
        float acc = crossStart + crossSize;
        for (size_t li = 0u; li < lines.size(); ++li) {
            acc -= lines[li].cross;
            lineCrossStart[li] = acc;
        }
    } else {
        float acc = crossStart;
        for (size_t li = 0u; li < lines.size(); ++li) {
            lineCrossStart[li] = acc;
            acc += lines[li].cross;
        }
    }

    /* 交叉轴：基线对齐需要所有子项的基线，故先取最大基线。 */
    float maxBaseline = 0.0f;
    bool anyBaseline = false;
    for (size_t i = 0u; i < count; ++i) {
        auto it = reg.widgets.find(seq[i]);
        if (it == reg.widgets.end() || !it->second.hasMeasured) {
            continue;
        }
        const float b = it->second.measured.baseline;
        if (b < 0.0f) {
            continue;
        }
        if (!anyBaseline || b > maxBaseline) {
            maxBaseline = b;
            anyBaseline = true;
        }
    }

    /* 主轴按**逻辑方向**摆放（08 篇 §8）：`d` = 距**逻辑起边**的距离。
     *  · 水平主轴：RTL 时逻辑起边 = 右 ⇒ 物理位置逐项镜像（行内排列从右到左）。
     *  · 垂直主轴：**不随方向改变**（方向只影响水平轴，08 篇 §13.3.1 B5-2）。
     * 镜像是**精确**的：LTR 下 [x, x+w) 的项在 RTL 下落在 [2c−x−w, 2c−x)（c = 容器
     * 水平中心）⇒ 宽度 / 高度逐位不变，只有位置与顺序翻转。 */
    const bool rtlMain = (main == 0) && isRtlLayout(obj);

    /* 逐**行盒**摆放：剩余空间（grow / shrink）与 justify 都是**行内**的
     * ⇒ 折行后的每一行各自对齐（CSS 同形）。 */
    for (size_t li = 0u; li < lines.size(); ++li) {
        const FlexLine& line = lines[li];
        const size_t first = line.begin;
        const size_t n = line.count;
        if (n == 0u) {
            continue;
        }
        float lineMain = 0.0f;
        float lineGrow = 0.0f;
        float lineShrink = 0.0f;
        for (size_t k = 0u; k < n; ++k) {
            const size_t i = first + k;
            lineMain += sizes[i];
            lineGrow += growW[i];
            lineShrink += shrinkW[i];
        }
        if (n > 1u) {
            lineMain += obj.gap * static_cast<float>(n - 1u);
        }

        /* 剩余空间：先按 grow 伸展，不足则按 shrink 压缩（**行内**分配）。 */
        float freeSpace = mainSize - lineMain;
        if (freeSpace > 0.0f && lineGrow > 0.0f) {
            for (size_t k = 0u; k < n; ++k) {
                const size_t i = first + k;
                sizes[i] += freeSpace * (growW[i] / lineGrow);
            }
            freeSpace = 0.0f;
        } else if (freeSpace < 0.0f && lineShrink > 0.0f) {
            const float need = -freeSpace;
            for (size_t k = 0u; k < n; ++k) {
                const size_t i = first + k;
                const float take = need * (shrinkW[i] / lineShrink);
                sizes[i] = (sizes[i] > take) ? (sizes[i] - take) : 0.0f;
            }
            /* 重新汇总（压缩后各子项尺寸之和 + 间隙）。 */
            lineMain = (n > 1u) ? obj.gap * static_cast<float>(n - 1u) : 0.0f;
            for (size_t k = 0u; k < n; ++k) {
                lineMain += sizes[first + k];
            }
            freeSpace = mainSize - lineMain;
        }

        /* justify：决定起始偏移与额外的项间间距。
         * ⚠ 偏移量从**逻辑起边**量起（不是物理左边）⇒ RTL 下 JUSTIFY_START 即"贴右"
         *   （08 篇 §8：START / END 是**逻辑边**，只随方向改变而解释不同）。 */
        float offset = 0.0f;
        float extra = 0.0f;
        const float space = freeSpace;
        switch (obj.justify) {
            case XG_FLEX_JUSTIFY_START:
                offset = 0.0f;
                break;
            case XG_FLEX_JUSTIFY_END:
                offset = space;
                break;
            case XG_FLEX_JUSTIFY_CENTER:
                offset = space * 0.5f;
                break;
            case XG_FLEX_JUSTIFY_SPACE_BETWEEN:
                if (n > 1u) {
                    extra = space / static_cast<float>(n - 1u);
                }
                break;
            case XG_FLEX_JUSTIFY_SPACE_AROUND:
                extra = space / static_cast<float>(n);
                offset = extra * 0.5f;
                break;
            case XG_FLEX_JUSTIFY_SPACE_EVENLY:
                extra = space / static_cast<float>(n + 1u);
                offset = extra;
                break;
            default:
                break;
        }

        float d = offset;
        for (size_t k = 0u; k < n; ++k) {
            const size_t i = first + k;
            const float mainExtent = sizes[i];
            const float childCross = knownSizeOf(reg, seq[i], cross);
            int32_t align = flexAlignOf(items, obj, seq[i]);
            /* 交叉轴若是**水平轴**（主轴垂直）⇒ 交叉轴对齐是**逻辑**的（与 08 篇
             * §13.2 的 Stack 口径同款）：RTL 下"起始边"= 右、"终止边"= 左。 */
            if (cross == 0 && isRtlLayout(obj)) {
                if (align == kStackAlignStart) {
                    align = kStackAlignEnd;
                } else if (align == kStackAlignEnd) {
                    align = kStackAlignStart;
                }
            }
            float childCrossStart = lineCrossStart[li];
            float childCrossExtent = childCross;
            if (align == kStackAlignStretch) {
                childCrossExtent = line.cross;  /* 拉伸填满**本行**的交叉轴 */
            } else if (align == kStackAlignCenter) {
                childCrossStart = lineCrossStart[li] + (line.cross - childCross) * 0.5f;
            } else if (align == kStackAlignEnd) {
                childCrossStart = lineCrossStart[li] + (line.cross - childCross);
            }
            /* 基线对齐：把子项的基线对齐到共同基线。 */
            if (obj.align == XG_FLEX_ALIGN_BASELINE && anyBaseline) {
                auto it = reg.widgets.find(seq[i]);
                const float b = (it != reg.widgets.end() && it->second.hasMeasured
                                 && it->second.measured.baseline >= 0.0f)
                                    ? it->second.measured.baseline
                                    : 0.0f;
                childCrossStart = lineCrossStart[li] + (maxBaseline - b);
                childCrossExtent = childCross;
            }

            XgRectF out = rect;
            if (main == 0) {
                out.origin.x = rtlMain ? (mainStart + mainSize - d - mainExtent) : (mainStart + d);
                out.origin.y = childCrossStart;
                out.size.width = mainExtent;
                out.size.height = childCrossExtent;
            } else {
                out.origin.x = childCrossStart;
                out.origin.y = mainStart + d;
                out.size.width = childCrossExtent;
                out.size.height = mainExtent;
            }
            out.size.width = (out.size.width > 0.0f) ? out.size.width : 0.0f;
            out.size.height = (out.size.height > 0.0f) ? out.size.height : 0.0f;

            /* 反方向：写回到原序号。 */
            const size_t slot = flexIsReversed(obj) ? (count - 1u - i) : i;
            outRects[slot] = out;
            d += mainExtent + obj.gap + extra;
        }
    }
}

/// Grid 的子项摆放（行轨道 + 列轨道 + 单元格占位）。
void placeGrid(const LayoutObject& obj, const XgRectF& rect,
               const std::vector<XgHandle>& children,
               std::vector<XgRectF>& outRects) {
    const size_t count = children.size();
    outRects.assign(count, rect);
    if (count == 0u) {
        return;
    }
    const size_t colCount = static_cast<size_t>(obj.columnCount);
    const size_t rowCount = static_cast<size_t>(obj.rowCount);
    if (colCount == 0u || rowCount == 0u) {
        return;
    }

    /* 轨道基准尺寸（preferred 优先，其次 min）。 */
    std::vector<float> colSizes(colCount, 0.0f);
    std::vector<float> rowSizes(rowCount, 0.0f);
    std::vector<float> colGrow(colCount, 0.0f);
    std::vector<float> rowGrow(rowCount, 0.0f);
    float colTotal = 0.0f;
    float rowTotal = 0.0f;
    float colGrowSum = 0.0f;
    float rowGrowSum = 0.0f;
    for (size_t c = 0u; c < colCount; ++c) {
        XgGridTrack track = (c < obj.columnTracks.size()) ? obj.columnTracks[c]
                                                          : XgGridTrack{0.0f, 0.0f, 0.0f};
        colSizes[c] = (track.preferred > 0.0f) ? track.preferred : track.min;
        colGrow[c] = track.grow;
        colTotal += colSizes[c];
        colGrowSum += track.grow;
    }
    for (size_t r = 0u; r < rowCount; ++r) {
        XgGridTrack track = (r < obj.rowTracks.size()) ? obj.rowTracks[r]
                                                       : XgGridTrack{0.0f, 0.0f, 0.0f};
        rowSizes[r] = (track.preferred > 0.0f) ? track.preferred : track.min;
        rowGrow[r] = track.grow;
        rowTotal += rowSizes[r];
        rowGrowSum += track.grow;
    }
    colTotal += obj.gapX * static_cast<float>(colCount - 1u);
    rowTotal += obj.gapY * static_cast<float>(rowCount - 1u);

    /* 剩余空间按 grow 权重分配。 */
    const float colFree = rect.size.width - colTotal;
    if (colFree > 0.0f && colGrowSum > 0.0f) {
        for (size_t c = 0u; c < colCount; ++c) {
            colSizes[c] += colFree * (colGrow[c] / colGrowSum);
        }
    }
    const float rowFree = rect.size.height - rowTotal;
    if (rowFree > 0.0f && rowGrowSum > 0.0f) {
        for (size_t r = 0u; r < rowCount; ++r) {
            rowSizes[r] += rowFree * (rowGrow[r] / rowGrowSum);
        }
    }

    /* 轨道起点。 */
    std::vector<float> colPos(colCount, 0.0f);
    std::vector<float> rowPos(rowCount, 0.0f);
    float x = rect.origin.x;
    for (size_t c = 0u; c < colCount; ++c) {
        colPos[c] = x;
        x += colSizes[c] + obj.gapX;
    }
    float y = rect.origin.y;
    for (size_t r = 0u; r < rowCount; ++r) {
        rowPos[r] = y;
        y += rowSizes[r] + obj.gapY;
    }

    /* 子项 → 单元格占位 → 矩形。 */
    for (size_t i = 0u; i < count; ++i) {
        XgGridSpan span{0, 0, 1, 1};
        for (const ChildEntry& entry : obj.children) {
            if (entry.child == children[i]) {
                span = entry.span;
                break;
            }
        }
        const int32_t col = span.col;
        const int32_t row = span.row;
        if (col < 0 || row < 0 || static_cast<size_t>(col) >= colCount
            || static_cast<size_t>(row) >= rowCount) {
            continue;  /* 占位越界 ⇒ 落在容器原点（不报错，见 Grid.h 的 @note） */
        }
        const int32_t lastCol = (span.colSpan > 1)
                                    ? col + span.colSpan - 1
                                    : col;
        const int32_t lastRow = (span.rowSpan > 1) ? row + span.rowSpan - 1 : row;
        const size_t c0 = static_cast<size_t>(col);
        const size_t r0 = static_cast<size_t>(row);
        const size_t c1 = (static_cast<size_t>(lastCol) < colCount)
                              ? static_cast<size_t>(lastCol)
                              : colCount - 1u;
        const size_t r1 = (static_cast<size_t>(lastRow) < rowCount)
                              ? static_cast<size_t>(lastRow)
                              : rowCount - 1u;
        float w = 0.0f;
        for (size_t k = c0; k <= c1; ++k) {
            w += colSizes[k];
        }
        w += obj.gapX * static_cast<float>(c1 - c0);
        float h = 0.0f;
        for (size_t k = r0; k <= r1; ++k) {
            h += rowSizes[k];
        }
        h += obj.gapY * static_cast<float>(r1 - r0);
        if (w < 0.0f) {
            w = 0.0f;
        }
        if (h < 0.0f) {
            h = 0.0f;
        }
        XgRectF out = rect;
        /* 列轨道按**逻辑方向**摆放（08 篇 §8）：列 0 在**逻辑起边** ⇒ RTL 下逻辑
         * 起边 = 右 ⇒ 第 0 列贴右、列序从右往左。整组（可能跨多列）作为一个整体
         * 在右边界内镜像 ⇒ 跨列子项的宽度与间隙**逐位不变**。
         * 行轨道**不随方向改变**（方向只影响水平轴）。 */
        out.origin.x = isRtlLayout(obj)
                          ? (rect.origin.x + rect.size.width - (colPos[c0] - rect.origin.x) - w)
                          : colPos[c0];
        out.origin.y = rowPos[r0];
        out.size.width = w;
        out.size.height = h;
        outRects[i] = out;
    }
}

/// Stack 的子项摆放（默认四边钉到容器；按对齐缩放）。
///
/// @note **水平对齐是逻辑的**（08 篇 §13.2："水平对齐对应 XG_AXIS_H 的起止边——
///       逻辑方向而非物理左右"）：RTL 下"起始边"= 右、"终止边"= 左 ⇒ 对齐编码
///       本身不随方向改变，只随方向改变而解释不同。
void placeStack(const LayoutRegistry& reg, const LayoutObject& obj,
                const XgRectF& rect, const std::vector<XgHandle>& children,
                std::vector<XgRectF>& outRects) {
    const size_t count = children.size();
    outRects.assign(count, rect);
    const int32_t hAlign = stackAlignPart(obj.stackAlign, 0);
    const int32_t vAlign = stackAlignPart(obj.stackAlign, kStackAlignVShift);
    /* 逻辑对齐 ⇒ 物理对齐（RTL 下起止互换；居中与拉伸与方向无关）。 */
    int32_t hPhysical = hAlign;
    if (isRtlLayout(obj)) {
        if (hAlign == kStackAlignStart) {
            hPhysical = kStackAlignEnd;
        } else if (hAlign == kStackAlignEnd) {
            hPhysical = kStackAlignStart;
        }
    }
    for (size_t i = 0u; i < count; ++i) {
        const float w = knownSizeOf(reg, children[i], 0);
        const float h = knownSizeOf(reg, children[i], 1);
        XgRectF out = rect;
        switch (hPhysical) {
            case kStackAlignCenter:
                out.origin.x = rect.origin.x + (rect.size.width - w) * 0.5f;
                out.size.width = w;
                break;
            case kStackAlignEnd:
                out.origin.x = rect.origin.x + rect.size.width - w;
                out.size.width = w;
                break;
            case kStackAlignStart:
                out.origin.x = rect.origin.x;
                out.size.width = w;
                break;
            default:
                out.origin.x = rect.origin.x;
                out.size.width = rect.size.width;
                break;
        }
        switch (vAlign) {
            case kStackAlignCenter:
                out.origin.y = rect.origin.y + (rect.size.height - h) * 0.5f;
                out.size.height = h;
                break;
            case kStackAlignEnd:
                out.origin.y = rect.origin.y + rect.size.height - h;
                out.size.height = h;
                break;
            case kStackAlignStart:
                out.origin.y = rect.origin.y;
                out.size.height = h;
                break;
            default:
                out.origin.y = rect.origin.y;
                out.size.height = rect.size.height;
                break;
        }
        if (out.size.width < 0.0f) {
            out.size.width = 0.0f;
        }
        if (out.size.height < 0.0f) {
            out.size.height = 0.0f;
        }
        outRects[i] = out;
    }
}

/// 无管理器时的兜底摆放：子项落在容器原点，按自身尺寸。
void placeFallback(const LayoutRegistry& reg, const XgRectF& rect,
                   const std::vector<XgHandle>& children,
                   std::vector<XgRectF>& outRects) {
    const size_t count = children.size();
    outRects.assign(count, rect);
    for (size_t i = 0u; i < count; ++i) {
        XgRectF out = rect;
        out.origin.x = rect.origin.x;
        out.origin.y = rect.origin.y;
        out.size.width = knownSizeOf(reg, children[i], 0);
        out.size.height = knownSizeOf(reg, children[i], 1);
        outRects[i] = out;
    }
}

/// 度量一个节点（子项尺寸已由调用方算好）。
XgMeasureResult measureNode(const LayoutRegistry& reg,
                            const std::unordered_map<XgHandle, XgMeasureResult>& childResults,
                            XgHandle widget, float availWidth, float availHeight,
                            XgMeasureMode mode) {
    XgMeasureResult result = {0.0f, 0.0f, -1.0f};
    auto nodeIt = reg.widgets.find(widget);
    if (nodeIt == reg.widgets.end()) {
        return result;
    }
    const WidgetNode& node = nodeIt->second;

    const LayoutObject* obj = nullptr;
    if (!XgHandle_IsNull(node.boundLayout)) {
        auto objIt = reg.layouts.find(node.boundLayout);
        if (objIt != reg.layouts.end()) {
            obj = &objIt->second;
        }
    }
    if (obj == nullptr) {
        /* 叶子：尺寸取本层已知的值（度量结果优先，其次已布置的矩形）。 */
        result.width = knownSizeOf(reg, widget, 0);
        result.height = knownSizeOf(reg, widget, 1);
        return result;
    }

    std::vector<XgHandle> kids;
    collectOrderedChildren(reg, *obj, kids);
    if (kids.empty()) {
        result.width = knownSizeOf(reg, widget, 0);
        result.height = knownSizeOf(reg, widget, 1);
        return result;
    }

    if (isFlexKind(obj->kind)) {
        const FlexItemMap items = buildFlexItemMap(*obj);
        const int32_t main = flexMainAxis(*obj);
        const float availMain = (main == 0) ? availWidth : availHeight;
        const float availCross = (main == 0) ? availHeight : availWidth;
        float mainTotal = 0.0f;
        float crossMax = 0.0f;
        float growSum = 0.0f;
        float shrinkSum = 0.0f;
        std::vector<float> baseMain(kids.size(), 0.0f);
        std::vector<float> crossOf(kids.size(), 0.0f);
        for (size_t i = 0u; i < kids.size(); ++i) {
            const XgHandle child = kids[i];
            const XgFlexItem item = flexItemOf(items, child);
            auto it = childResults.find(child);
            const XgMeasureResult cr = (it != childResults.end())
                                           ? it->second
                                           : XgMeasureResult{0.0f, 0.0f, -1.0f};
            const float childMain = (main == 0) ? cr.width : cr.height;
            const float childCross = (main == 0) ? cr.height : cr.width;
            float base = item.basis;
            if (mode == XG_MEASURE_MINIMUM) {
                base = childMain;
            } else if (base <= 0.0f) {
                base = childMain;
            }
            baseMain[i] = base;
            crossOf[i] = childCross;
            mainTotal += base;
            if (childCross > crossMax) {
                crossMax = childCross;
            }
            growSum += item.grow;
            shrinkSum += item.shrink;
        }
        const float gaps = (kids.size() > 1u)
                               ? obj->gap * static_cast<float>(kids.size() - 1u)
                               : 0.0f;
        mainTotal += gaps;
        /* ── 折行：溢出换行 ⇒ 首选主轴尺寸取"**最宽的一行**"（折行替代表溢出的
         * 首选宽度），首选交叉轴尺寸取"**各行交叉尺寸之和**"（容器随行数增长）。
         * 切分规则与布置阶段**共用同一份**（Layout/Internal/FlexWrap.h）——
         * ⚠ **规则共享只是必要条件**：两阶段还必须收到**同一个可用主轴尺寸**
         * （此处按**调用方给的可用尺寸**、布置阶段按**容器自身尺寸** ⇒ 两者不等
         * 时"有几行"仍会漂）⇒ 布置完成后由 `refreshWrapMeasureBox` 按容器自身
         * 尺寸**重新度量**（同源 ⇒ 同一行盒切分）⇒ 度量盒必然装得下实际内容。
         * ⚠ **只在 LTR 生效**（RTL 折行点未定义）。 */
        const bool wrapOn = (obj->wrap != XG_FLEX_WRAP_NONE) && !isRtlLayout(*obj);
        bool folded = false;
        if (wrapOn && availMain > 0.0f) {
            /* 反向主轴（`ROW_REVERSE` / `COLUMN_REVERSE`）下布置阶段摆的是**倒序
             * 序列** ⇒ 折行也必须按同一序列切分，否则两阶段的"行数"会漂移。 */
            if (flexIsReversed(*obj)) {
                std::reverse(baseMain.begin(), baseMain.end());
                std::reverse(crossOf.begin(), crossOf.end());
            }
            std::vector<FlexLine> lines;
            flexBreakLines(baseMain, crossOf, obj->gap, availMain, lines);
            if (lines.size() > 1u) {
                folded = true;
                float widest = 0.0f;
                float crossTotal = 0.0f;
                for (const FlexLine& line : lines) {
                    if (line.main > widest) {
                        widest = line.main;
                    }
                    crossTotal += line.cross;
                }
                mainTotal = widest;
                crossMax = crossTotal;
            }
        }
        if (!folded && availMain >= 0.0f && mainTotal > availMain && shrinkSum > 0.0f
            && mode == XG_MEASURE_PREFERRED) {
            /* 空间不足且可压缩 ⇒ 按 shrink 权重压缩（首选尺寸的上界）。 */
            const float need = mainTotal - availMain;
            float removed = 0.0f;
            for (XgHandle child : kids) {
                const XgFlexItem item = flexItemOf(items, child);
                auto it = childResults.find(child);
                const XgMeasureResult cr = (it != childResults.end())
                                               ? it->second
                                               : XgMeasureResult{0.0f, 0.0f, -1.0f};
                const float childMain = (main == 0) ? cr.width : cr.height;
                const float base = (item.basis > 0.0f) ? item.basis : childMain;
                const float take = need * (item.shrink / shrinkSum);
                removed += (base > take) ? take : base;
            }
            mainTotal -= removed;
        }
        /* 不可压缩时**不截断**首选尺寸：子控件可以返回大于可用空间的首选尺寸
         * （表示"我需要这么多"，08 篇 §2.1）⇒ 截断会掩盖真实的溢出。 */
        if (availCross >= 0.0f && crossMax > availCross) {
            crossMax = availCross;  /* 首选交叉尺寸不超过可用交叉空间 */
        }
        (void)growSum;
        if (main == 0) {
            result.width = mainTotal;
            result.height = crossMax;
        } else {
            result.width = crossMax;
            result.height = mainTotal;
        }
        return result;
    }

    if (obj->kind == XG_LAYOUT_KIND_GRID) {
        const size_t cols = static_cast<size_t>(obj->columnCount);
        const size_t rows = static_cast<size_t>(obj->rowCount);
        float width = 0.0f;
        float height = 0.0f;
        for (size_t c = 0u; c < cols; ++c) {
            const XgGridTrack track = (c < obj->columnTracks.size())
                                          ? obj->columnTracks[c]
                                          : XgGridTrack{0.0f, 0.0f, 0.0f};
            width += (mode == XG_MEASURE_MINIMUM) ? track.min : track.preferred;
        }
        for (size_t r = 0u; r < rows; ++r) {
            const XgGridTrack track = (r < obj->rowTracks.size())
                                          ? obj->rowTracks[r]
                                          : XgGridTrack{0.0f, 0.0f, 0.0f};
            height += (mode == XG_MEASURE_MINIMUM) ? track.min : track.preferred;
        }
        if (cols > 1u) {
            width += obj->gapX * static_cast<float>(cols - 1u);
        }
        if (rows > 1u) {
            height += obj->gapY * static_cast<float>(rows - 1u);
        }
        result.width = width;
        result.height = height;
        return result;
    }

    /* Stack：所有子项完全叠放 ⇒ 取最大者。 */
    float width = 0.0f;
    float height = 0.0f;
    for (XgHandle child : kids) {
        auto it = childResults.find(child);
        const XgMeasureResult cr = (it != childResults.end())
                                       ? it->second
                                       : XgMeasureResult{0.0f, 0.0f, -1.0f};
        if (cr.width > width) {
            width = cr.width;
        }
        if (cr.height > height) {
            height = cr.height;
        }
    }
    result.width = width;
    result.height = height;
    return result;
}

/// 折行容器：**用容器自身的主轴尺寸**重新度量一次，令容器自报的度量盒
/// 装得下实际摆出的内容。
///
/// @param[in,out] reg   句柄表（写入容器的度量结果）。
/// @param[in,out] node  容器节点（写入其度量盒）。
/// @param[in]     rect  容器本次的布置矩形（容器自身主轴尺寸的来源）。
///
/// @note **为什么需要**：度量阶段按**调用方给的可用尺寸**切行、布置阶段按
///       **容器自身尺寸**切行 ⇒ 两者不等时（先无界度量、再赋确定尺寸）"有几行"
///       会漂 ⇒ 容器自报 20 高、实际摆出 40 高 ⇒ 第二行溢出容器自身的度量盒。
/// @note **同源**：此处用**容器自身的主轴尺寸**重新度量 —— 与布置阶段**同一
///       约束**、**同一份折行规则**（Layout/Internal/FlexWrap.h）⇒ **同一行盒
///       切分** ⇒ 度量盒必然装得下实际内容。
/// @note **只许长大**：仅当新的交叉尺寸**大于**既有交叉尺寸时才采纳 ⇒ 既有
///       首选尺寸语义不动；单行时新值不大于既有值 ⇒ 不触发 ⇒ 08 篇 §13.3.4
///       「单行逐位沿用既有语义」不受影响。
void refreshWrapMeasureBox(LayoutRegistry& reg, WidgetNode& node, const XgRectF& rect) {
    const LayoutObject* obj = boundLayoutOf(reg, node);
    if (obj == nullptr || !isFlexKind(obj->kind)) {
        return;  /* 非 Flex 容器 ⇒ 无折行可言 */
    }
    if (obj->wrap == XG_FLEX_WRAP_NONE || isRtlLayout(*obj)) {
        return;  /* 不折行 / RTL（折行点未定义）⇒ 行为不变 */
    }
    if (!node.hasMeasured) {
        return;  /* 从未度量过 ⇒ 没有"自报的度量盒"可对齐 */
    }
    const int32_t main = flexMainAxis(*obj);
    const float ownMain = (main == 0) ? rect.size.width : rect.size.height;
    if (ownMain <= 0.0f) {
        return;  /* 容器自身的主轴尺寸未知 ⇒ 无从同源 */
    }
    /* 子项的已度量尺寸（与度量阶段同一来源：子项自身的度量结果）。 */
    std::vector<XgHandle> kids;
    collectOrderedChildren(reg, *obj, kids);
    std::unordered_map<XgHandle, XgMeasureResult> childResults;
    childResults.reserve(kids.size() * 2u);
    for (XgHandle child : kids) {
        childResults[child] = XgMeasureResult{knownSizeOf(reg, child, 0),
                                              knownSizeOf(reg, child, 1), -1.0f};
    }
    /* 主轴按**容器自身尺寸**（= 布置阶段的约束），交叉轴按**无界**（容器比内容
     * 矮时不得截断 ⇒ 度量盒要装得下内容）。 */
    const float availWidth = (main == 0) ? ownMain : -1.0f;
    const float availHeight = (main == 1) ? ownMain : -1.0f;
    const XgMeasureResult fresh =
        measureNode(reg, childResults, node.handle, availWidth, availHeight,
                    XG_MEASURE_PREFERRED);
    const float freshCross = (main == 0) ? fresh.height : fresh.width;
    float& oldCross = (main == 0) ? node.measured.height : node.measured.width;
    if (freshCross > oldCross) {
        oldCross = freshCross;  /* 度量盒只许长大，不许缩水 */
    }
}

/// 收集子树（显式栈；深度超限返回 XG_LAYOUT_DEPTH_LIMIT）。
XgStatus collectTree(const LayoutRegistry& reg, XgHandle root,
                      std::vector<Visit>& visits) {
    visits.clear();
    std::vector<Visit> stack;
    stack.push_back(Visit{root, 1});
    while (!stack.empty()) {
        const Visit v = stack.back();
        stack.pop_back();
        if (v.depth > XG_LAYOUT_DEPTH_MAX) {
            return XG_LAYOUT_DEPTH_LIMIT;
        }
        visits.push_back(v);
        std::vector<XgHandle> kids;
        collectChildren(reg, v.widget, kids);
        for (size_t i = kids.size(); i > 0u; --i) {
            stack.push_back(Visit{kids[i - 1u], v.depth + 1});
        }
    }
    return XG_OK;
}

}  // namespace

/* ── 公开的层内契约 ─────────────────────────────────────────────────────── */

XgStatus measureSubtree(LayoutRegistry& reg, XgHandle widget,
                        float availWidth, float availHeight,
                        XgMeasureMode mode, XgMeasureResult& out) {
    std::vector<Visit> visits;
    const XgStatus status = collectTree(reg, widget, visits);
    if (status != XG_OK) {
        return status;
    }
    std::unordered_map<XgHandle, XgMeasureResult> results;
    results.reserve(visits.size() * 2u);
    /* 逆序处理 ⇒ 子项先于父项（度量是自底向上的）。 */
    for (size_t i = visits.size(); i > 0u; --i) {
        const Visit& v = visits[i - 1u];
        const XgMeasureResult r = measureNode(reg, results, v.widget, availWidth,
                                              availHeight, mode);
        results[v.widget] = r;
        auto nodeIt = reg.widgets.find(v.widget);
        if (nodeIt != reg.widgets.end()) {
            nodeIt->second.measured = r;
            nodeIt->second.hasMeasured = true;
        }
    }
    auto it = results.find(widget);
    if (it == results.end()) {
        out = XgMeasureResult{0.0f, 0.0f, -1.0f};
        return XG_OK;
    }
    out = it->second;
    return XG_OK;
}

void layoutChildren(const LayoutRegistry& reg, const WidgetNode& node,
                    const XgRectF& rect, std::vector<XgHandle>& outChildren,
                    std::vector<XgRectF>& outRects) {
    outChildren.clear();
    outRects.clear();
    const LayoutObject* obj = boundLayoutOf(reg, node);
    std::vector<XgHandle> kids;
    if (obj != nullptr) {
        collectOrderedChildren(reg, *obj, kids);
    } else {
        collectChildren(reg, node.handle, kids);
    }
    if (kids.empty()) {
        return;
    }
    outChildren = kids;
    outRects.assign(kids.size(), rect);

    /* **绝对定位的子项不参与流式排列**（不占位、不被 gap/track 影响），但**仍是
     * 该布局的子项** ⇒ 它保留在 outChildren 里（可被 AskGeometry 读回、可被
     * 遍历、可被绘制），只是不进管理器的排列算法。
     * 优先级：绝对定位 > 锚定属性 > 流式排列（08 篇 §13.3.1）。 */
    std::vector<XgHandle> flowKids;
    std::vector<size_t> flowSlots;
    flowKids.reserve(kids.size());
    flowSlots.reserve(kids.size());
    for (size_t i = 0u; i < kids.size(); ++i) {
        XgRectF absolute = rect;
        if (obj != nullptr && absoluteRectOf(*obj, kids[i], &absolute)) {
            outRects[i] = absolute;  /* 绝对定位：矩形直接给定（父坐标系） */
            continue;
        }
        flowKids.push_back(kids[i]);
        flowSlots.push_back(i);
    }
    if (flowKids.empty()) {
        return;
    }

    std::vector<XgRectF> flowRects;
    flowRects.assign(flowKids.size(), rect);
    if (obj == nullptr) {
        placeFallback(reg, rect, flowKids, flowRects);
    } else if (isFlexKind(obj->kind)) {
        placeFlex(reg, *obj, rect, flowKids, flowRects);
    } else if (obj->kind == XG_LAYOUT_KIND_GRID) {
        placeGrid(*obj, rect, flowKids, flowRects);
    } else if (obj->kind == XG_LAYOUT_KIND_STACK) {
        placeStack(reg, *obj, rect, flowKids, flowRects);
    } else {
        /* ANCHOR 等：子项的位置由**锚定属性**（展开成约束边）决定，
         * 管理器只给"兜底预设"（原点 + 首选尺寸）。 */
        placeFallback(reg, rect, flowKids, flowRects);
    }
    for (size_t j = 0u; j < flowKids.size(); ++j) {
        outRects[flowSlots[j]] = flowRects[j];
    }
}

XgStatus solveAndPlace(const WidgetNode& node, const XgRectF& rect,
                        const std::vector<XgHandle>& kids,
                        std::vector<XgRectF>& kidRects, SolveResult& solved,
                        const LayoutObject* obj) {
    solved.status = XG_OK;
    solved.unsatisfied = 0;
    solved.cycleCount = 0;
    solved.variableCount = 0;
    solved.propagationSteps = 0;
    /* 逻辑方向（批次 5 B5-2）：默认 LTR ⇒ 既有行为逐位不变。 */
    const XgLayoutDirection direction =
        (obj != nullptr) ? obj->layoutDirection : XG_LAYOUT_DIRECTION_LTR;

    /* 约束表 = **用户显式约束** + **锚定展开的约束边**。
     * ⚠ **锚定是约束图的一种形状，不是第二套求解器**（08 篇 §4.1）：一条锚定
     *   规格展开成两条边（水平 + 垂直），与 Flex/Grid 同源 ⇒ 求解器只有一套。
     * ⚠ **锚定边排在用户约束之后**：求解器在同一目标变量上只保留强度最高的
     *   软约束，强度相同时**先到者胜** ⇒ 用户显式约束优先于锚定属性
     *   （锚定属性负责"默认位置"，见 Anchor.h 的 @note）。 */
    std::vector<XgConstraint> allConstraints = node.constraints;
    if (obj != nullptr) {
        const bool rtl = isRtlLayout(*obj);
        for (XgHandle child : kids) {
            if (isAbsoluteChild(*obj, child)) {
                continue;  /* 绝对定位优先于锚定属性 */
            }
            auto it = obj->anchorItems.find(child);
            if (it == obj->anchorItems.end()) {
                continue;
            }
            expandAnchorConstraints(child, it->second, rtl, allConstraints);
        }
    }
    if (allConstraints.empty() || kids.empty()) {
        return XG_OK;
    }
    /* 子图节点：容器锚点 + 子项 + 约束里引用到的其它控件。 */
    std::vector<SolveNode> solveNodes;
    SolveNode anchor;
    anchor.widget = node.handle;
    anchor.anchored = true;
    anchor.anchorH = rect.origin.x;
    anchor.anchorV = rect.origin.y;
    anchor.sizeH = rect.size.width;
    anchor.sizeV = rect.size.height;
    solveNodes.push_back(anchor);
    for (size_t i = 0u; i < kids.size(); ++i) {
        SolveNode sn;
        sn.widget = kids[i];
        sn.sizeH = kidRects[i].size.width;
        sn.sizeV = kidRects[i].size.height;
        sn.hasPreferred = true;
        sn.prefH = kidRects[i].origin.x;
        sn.prefV = kidRects[i].origin.y;
        solveNodes.push_back(sn);
    }
    /* ── 句柄 → 节点下标（**索引化**） ──────────────────────────────────────
     * ⚠ **为什么必须索引化**：约束目标是否"已在子图里"若用线性扫描判定，
     *   复杂度是 O(约束数 × 节点数) ⇒ 深链式约束图（深度 10000 ⇒ 9999 条约束
     *   × 10001 个节点）退化成 O(n²)：实测 1 739 930 µs，是深度 1000 的 92×。
     *   改成哈希索引后是 O(节点数 + 约束数) ⇒ 期望线性。
     * ⚠ **语义等价**：线性扫描取的是**首个**匹配项 ⇒ 这里用 `emplace`
     *   （后插入的同键项不覆盖）保持"首个胜出"的口径，求解结果逐位不变。 */
    std::unordered_map<XgHandle, int32_t> nodeIndex;
    nodeIndex.reserve(solveNodes.size() * 2u + 8u);
    for (size_t i = 0u; i < solveNodes.size(); ++i) {
        nodeIndex.emplace(solveNodes[i].widget, static_cast<int32_t>(i));
    }
    for (const XgConstraint& c : allConstraints) {
        if (XgHandle_IsNull(c.to)) {
            continue;
        }
        if (nodeIndex.find(c.to) != nodeIndex.end()) {
            continue;  /* 已在子图里 */
        }
        SolveNode sn;
        sn.widget = c.to;
        nodeIndex.emplace(c.to, static_cast<int32_t>(solveNodes.size()));
        solveNodes.push_back(sn);
    }
    /* ── 语义 → 几何：把逻辑边解析成物理偏移（**镜像的唯一落点**） ─────────
     * ⚠ **方向只在这里被解释一次**（08 篇 §8）：求解器内核**不知道方向**
     *   （批次 9c W-RTL 的结构裁定）⇒ 约束图与方向不纠缠 ⇒ 同一份逻辑约束在
     *   LTR / RTL 下自动得到镜像的摆放。
     * ⚠ **尺寸取自节点表**（与改动前求解器内部用的是**同一份**）：`from` 取子项
     *   的已摆放尺寸、`to` 为空时取**父容器**尺寸（求解器的 toIndex = 0 口径）、
     *   `to` 不在子图里时求解器会整条跳过 ⇒ 此处填 0 不影响结果。 */
    std::vector<ResolvedConstraint> resolvedConstraints;
    resolvedConstraints.reserve(allConstraints.size());
    for (const XgConstraint& c : allConstraints) {
        float sizeFrom = 0.0f;
        float baseFrom = 0.0f;
        const auto fromIt = nodeIndex.find(c.from);
        if (fromIt != nodeIndex.end()) {
            const SolveNode& sn = solveNodes[static_cast<size_t>(fromIt->second)];
            sizeFrom = (c.axis == XG_AXIS_H) ? sn.sizeH : sn.sizeV;
            baseFrom = sn.baseline;
        }
        float sizeTo = 0.0f;
        float baseTo = 0.0f;
        if (XgHandle_IsNull(c.to)) {
            /* 参照父容器 ⇒ 容器自身的尺寸（求解器的 toIndex = 0 口径）。 */
            const SolveNode& sn = solveNodes[0];
            sizeTo = (c.axis == XG_AXIS_H) ? sn.sizeH : sn.sizeV;
            baseTo = sn.baseline;
        } else {
            const auto toIt = nodeIndex.find(c.to);
            if (toIt != nodeIndex.end()) {
                const SolveNode& sn = solveNodes[static_cast<size_t>(toIt->second)];
                sizeTo = (c.axis == XG_AXIS_H) ? sn.sizeH : sn.sizeV;
                baseTo = sn.baseline;
            }
        }
        resolvedConstraints.push_back(
            resolveConstraint(c, sizeFrom, sizeTo, baseFrom, baseTo,
                              direction == XG_LAYOUT_DIRECTION_RTL));
    }
    const XgStatus solveStatus = solveConstraintGraph(resolvedConstraints, solveNodes, solved);
    if (solveStatus != XG_OK) {
        return solveStatus;
    }
    /* 显式约束优先于管理器的预设摆放。
     * ⚠ **索引化**（同上的理由）：子项 → 求解结果位置若线性扫描，是 O(子项数 ×
     *   求解节点数) ⇒ 同样退化到 O(n²)。这里用哈希索引取"首个匹配"，语义不变。 */
    std::unordered_map<XgHandle, size_t> solvedIndex;
    solvedIndex.reserve(solved.widgets.size() * 2u + 8u);
    for (size_t k = 0u; k < solved.widgets.size(); ++k) {
        solvedIndex.emplace(solved.widgets[k], k);  /* 首个胜出（与线性扫描同口径） */
    }
    for (size_t i = 0u; i < kids.size(); ++i) {
        const auto it = solvedIndex.find(kids[i]);
        if (it == solvedIndex.end()) {
            continue;
        }
        kidRects[i].origin.x = solved.posH[it->second];
        kidRects[i].origin.y = solved.posV[it->second];
    }
    return XG_OK;
}

XgStatus arrangeSubtree(LayoutRegistry& reg, XgHandle widget,
                         const XgRectF& rect) {
    std::vector<Visit> visits;
    const XgStatus status = collectTree(reg, widget, visits);
    if (status != XG_OK) {
        return status;
    }
    std::unordered_map<XgHandle, XgRectF> rects;
    rects.reserve(visits.size() * 2u);
    rects[widget] = rect;
    for (const Visit& v : visits) {
        auto nodeIt = reg.widgets.find(v.widget);
        if (nodeIt == reg.widgets.end()) {
            continue;
        }
        const WidgetNode& node = nodeIt->second;
        const XgRectF selfRect = rects[v.widget];
        std::vector<XgHandle> kids;
        std::vector<XgRectF> kidRects;
        layoutChildren(reg, node, selfRect, kids, kidRects);
        if (kids.empty()) {
            continue;
        }
        SolveResult solved;
        const XgStatus solveStatus =
            solveAndPlace(node, selfRect, kids, kidRects, solved, boundLayoutOf(reg, node));
        if (solveStatus != XG_OK) {
            return solveStatus;
        }
        for (size_t i = 0u; i < kids.size(); ++i) {
            /* 子项的节点状态按需创建（Stack 的子项只来自约束图，未必有节点）。 */
            WidgetNode* childNode = nullptr;
            if (lookupWidgetLocked(reg, kids[i], true, &childNode) == XG_OK) {
                childNode->bounds = kidRects[i];
                childNode->dirty = false;
                childNode->hasArranged = true;
            }
            rects[kids[i]] = kidRects[i];
        }
    }

    /* ── 折行容器：把"自报的度量盒"与"实际摆出的内容"对齐（同源） ──────────────
     * ⚠ **自下而上**（反向遍历）：父容器的重新度量要用子容器**已对齐**的度量盒
     * ⇒ 逐层向上 ⇒ 每层容器的度量盒都装得下自己的实际内容。
     */
    for (size_t i = visits.size(); i > 0u; --i) {
        const Visit& v = visits[i - 1u];
        auto nodeIt = reg.widgets.find(v.widget);
        if (nodeIt == reg.widgets.end()) {
            continue;
        }
        auto rectIt = rects.find(v.widget);
        if (rectIt == rects.end()) {
            continue;
        }
        refreshWrapMeasureBox(reg, nodeIt->second, rectIt->second);
    }
    return XG_OK;
}

/* ── 全量失效（方向切换 ⇒ 布局全量失效 + 重排，08 篇 §8 实现要点第 4 条） ── */

void invalidateBoundSubtree(LayoutRegistry& reg, LayoutObject& obj) {
    if (XgHandle_IsNull(obj.boundWidget)) {
        return;  /* 未绑定容器 ⇒ 无子树可失效 */
    }
    std::vector<Visit> visits;
    if (collectTree(reg, obj.boundWidget, visits) != XG_OK) {
        /* 深度超限 ⇒ 退化为"全表标脏"（不留半失效状态；深度本身仍由求解 / 布置
         * 的深度检查把关——这里不静默截断，而是把能失效的全部失效掉）。 */
        for (auto& entry : reg.widgets) {
            entry.second.dirty = true;
            entry.second.measureVersion += 1u;
            obj.stats.invalidatedCount += 1;
        }
        return;
    }
    for (const Visit& v : visits) {
        auto it = reg.widgets.find(v.widget);
        if (it == reg.widgets.end()) {
            continue;
        }
        it->second.dirty = true;
        it->second.measureVersion += 1u;
        obj.stats.invalidatedCount += 1;
    }
}

}  // namespace layout
}  // namespace xgui
