/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzLayout.cpp
 *  模块:   tests（模糊测试） / targets（布局求解器靶子）
 *  职责:   布局求解器的模糊靶子：种子·变异·不变量判定·合成对照
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **种子格式是"定长十进制记录"**（`Seeds/layout/ 下的 .txt`）：
 *        首行：`<节点数> <边数>`
 *        其后每行一条边：`<from> <to> <axis> <fromEdge> <toEdge> <kind>
 *                         <deltaQ> <strengthQ> <flags>`
 *      节点编号 1..N，0 表示"参照父容器"。`deltaQ`/`strengthQ` 是**定点整数**
 *      （实际值 = 整数 / 1000）⇒ 文本结构对变异鲁棒 ⇒ 十进制数字 +1 的变异
 *      绝大多数仍能解析 ⇒ **求解器被真正走到**（而不是每次都停在"解析失败"）。
 *
 *      **不变量（可观测）**：
 *        L1 状态码必须在公共面登记过；
 *        L2 求解成功 ⇒ 未满足的软约束数 ≥ 0；
 *        L3 求解成功 ⇒ 轨迹的 `droppedSoftCount` 必须**等于**未满足数
 *           （求解器自述的"被放弃的软约束数"与出参口径一致）；
 *        L4 **无无限迭代**：传播步数必须 ≤ 变量数（步数有界 ⇒ 不会打转）；
 *        L5 变量数必须 ≤ 2×(节点数+1)（图的规模有界 ⇒ 不会爆）；
 *        L6 **成环**（`XG_LAYOUT_CYCLE`）⇒ 传播步数必须为 0
 *           （成环在**拓扑排序**阶段被判定 ⇒ 那时还没进传播）。
 *           ⚠ **互斥（`XG_LAYOUT_INFEASIBLE`）不设步数判据**：公共契约
 *           （`include/XGUI/Layout/Layout.h` 的 `XgLayout_AskTrace`「失败路径
 *           的口径」）明写"求解失败时**已发生的部分保留**——`propagationSteps`
 *           = 中断前已完成的步数"⇒ 互斥失败时步数**可以** ≥ 1（求解器先确定
 *           了一个变量、再发现两条硬约束互斥）⇒ 对它断言"步数 == 0"必误报。
 *        L7 **约束不许被静默丢弃**：引擎**实际接受**的约束数必须等于按公共
 *           契约口径**应当**被接受的条数（`XgConstraint_Add` 的拒收必须与
 *           `constraintFieldsValid` / 判重的口径一致）。
 *      **不成环 / 深度受限（真实引擎证据）**：自检里做**同形正负例**——
 *        ① 造一个两节点环 ⇒ 必须报 `XG_LAYOUT_CYCLE`；删掉环上一条边 ⇒
 *           必须报 `XG_OK`（证明"成环"这条判据真的会咬，且不是"一律报错"）；
 *        ② 造一条超过 `XG_LAYOUT_DEPTH_MAX` 的链 ⇒ 必须报
 *           `XG_LAYOUT_DEPTH_LIMIT`（**不静默截断**）；
 *        ③ 造一个**真互斥**样本（两条硬约束给同一变量不同值）⇒ 必须报
 *           `XG_LAYOUT_INFEASIBLE`，且**步数判据不得报红**（失败保留已发生的
 *           部分 ⇒ 步数 ≥ 1 是合法的）。
 *      **不成环 / 深度受限（真实引擎证据）**：自检里做**同形正负例**——
 *        ① 造一个两节点环 ⇒ 必须报 `XG_LAYOUT_CYCLE`；删掉环上一条边 ⇒
 *           必须报 `XG_OK`（证明"成环"这条判据真的会咬，且不是"一律报错"）；
 *        ② 造一条超过 `XG_LAYOUT_DEPTH_MAX` 的链 ⇒ 必须报
 *           `XG_LAYOUT_DEPTH_LIMIT`（**不静默截断**）。
 *
 *      **句柄说明**：布局层按**句柄值**索引自己的状态表（不查全局对象表）
 *      ⇒ 假控件句柄（固定分区号 + 单调槽号）即可用；槽号单调递增 ⇒
 *      句柄两两不同 ⇒ 用例之间互不污染。
 *------------------------------------------------------------------------------
 *  依赖:   Targets/FuzzTarget.h、xgui（公共头）
 *  导出:   LayoutTarget()
 *  不变量: 见上（L1–L6）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *      2026-10-22  rev2  **与冻结契约对齐 + 补判据**（F-1 / F-13）：
 *                      · L6 收窄为**只对 `XG_LAYOUT_CYCLE`** 断言传播步数为 0（成环在
 *                        拓扑排序阶段判定）；`XG_LAYOUT_INFEASIBLE` **不再**对步数设判据
 *                        ——公共契约（`Layout.h` 的 `XgLayout_AskTrace`「失败路径的
 *                        口径」）明写「求解失败时已发生的部分保留」，原先的判据与之
 *                        **直接矛盾且必误报**。
 *                      · 补 L7：引擎**实际接受**的约束数与预期不符 ⇒ 报
 *                        `LAYOUT_CONSTRAINT_COUNT_MISMATCH`（非法字段被静默丢弃时不再无告警）。
 *                      · `flags` 夹到 0..3（与 `constraintFieldsValid` 的真实规则一致）。
 *      2026-10-24  rev3  加**回归语料钉子**（对抗语料 ＋ 具体期望码）：
 *                      抽出 `layoutSolveOnce` ＋ `layoutCorpusCheck`（同一条路径）。
 *============================================================================*/
#include "Targets/FuzzTarget.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "XGUI/Layout/Constraint.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"

#include "Common/FuzzCorpus.h"

namespace fuzz {
namespace {

/// 假控件句柄的分区号（与 L6 布局分区 2、L7 控件分区 1 都不同）。
constexpr uint32_t kFakePartition = 30u;

/// 一个用例里允许的最大节点数（防止种子把求解器喂爆）。
constexpr int32_t kMaxNodes = 64u;

/// 一个用例里允许的最大边数。
constexpr int32_t kMaxEdges = 256u;

/// 布局靶子的观测（引擎读回的事实）。
struct LayoutObservation {
    XgStatus status = XG_OK;          ///< 求解返回码
    int32_t  unsatisfied = -1;        ///< 未满足的软约束数
    int32_t  variableCount = 0;       ///< 轨迹：变量数
    int32_t  propagationSteps = 0;    ///< 轨迹：传播步数
    int32_t  droppedSoftCount = 0;    ///< 轨迹：被放弃的软约束数
    int32_t  nodeCount = 0;           ///< 本次建图的节点数（含容器锚点）
    int32_t  constraintsAdded = 0;    ///< 引擎**实际接受**的约束数
    int32_t  constraintsExpected = 0; ///< 按契约口径**应当**被接受的约束数
};

/// 约束字段是否合法（**镜像** `src/Layout/Internal/ConstraintStore.h` 的
/// `constraintFieldsValid` 口径——公共头没有这个函数，模糊层不许引用 Internal
/// 私有头 ⇒ 只能镜像）。
///
/// @param[in] c 约束描述。
/// @return true 表示字段合法（引擎会接受）。
/// @note ⚠ **引擎改了校验规则 ⇒ 这里必须同步改**，否则 L7 判据会与引擎分家。
bool constraintFieldsValidMirror(const XgConstraint& c) {
    if (XgHandle_IsNull(c.from)) {
        return false;
    }
    if (c.axis != XG_AXIS_H && c.axis != XG_AXIS_V) {
        return false;
    }
    if (c.fromEdge != XG_EDGE_START && c.fromEdge != XG_EDGE_END &&
        c.fromEdge != XG_EDGE_CENTER && c.fromEdge != XG_EDGE_BASELINE) {
        return false;
    }
    if (c.toEdge != XG_EDGE_START && c.toEdge != XG_EDGE_END && c.toEdge != XG_EDGE_CENTER &&
        c.toEdge != XG_EDGE_BASELINE) {
        return false;
    }
    if (c.kind != XG_CONSTRAINT_EQUAL && c.kind != XG_CONSTRAINT_LESS &&
        c.kind != XG_CONSTRAINT_GREATER && c.kind != XG_CONSTRAINT_ADD &&
        c.kind != XG_CONSTRAINT_PERCENT) {
        return false;
    }
    /* 强度 ∈ [0,1]（否定式写法 ⇒ NaN 也被判非法）。 */
    if (!(c.strength >= 0.0f && c.strength <= 1.0f)) {
        return false;
    }
    /* delta / ratio 必须是有限值（NaN / Inf 判非法）。 */
    const auto finite = [](float v) { return (v == v) && (v <= 3.402823466e+38f) && (v >= -3.402823466e+38f); };
    if (!finite(c.delta) || !finite(c.ratio)) {
        return false;
    }
    /* flags 只能是已登记位（SOLVE | BREAKABLE）。 */
    const uint32_t known = XG_CONSTRAINT_FLAG_SOLVE | XG_CONSTRAINT_FLAG_BREAKABLE;
    if ((c.flags & ~known) != 0u) {
        return false;
    }
    /* 基线边只在垂直轴有效。 */
    if (c.axis == XG_AXIS_H &&
        (c.fromEdge == XG_EDGE_BASELINE || c.toEdge == XG_EDGE_BASELINE)) {
        return false;
    }
    return true;
}

/// 两条约束是否等价（**镜像** `constraintSame` 的口径：flags 不参与比较）。
bool constraintSameMirror(const XgConstraint& a, const XgConstraint& b) {
    return a.from == b.from && a.axis == b.axis && a.fromEdge == b.fromEdge && a.to == b.to &&
           a.toEdge == b.toEdge && a.kind == b.kind && a.delta == b.delta && a.ratio == b.ratio &&
           a.strength == b.strength;
}

/// 填违规记录。
void report(Violation* v, const char* code, const char* note, int64_t detail) {
    if (v == nullptr) {
        return;
    }
    v->hit = true;
    (void)std::snprintf(v->code, sizeof(v->code), "%s", code);
    (void)std::snprintf(v->note, sizeof(v->note), "%s", note);
    v->detail = detail;
}

/// 判定：布局求解的不变量（**纯函数** ⇒ 可被伪造观测证伪）。
bool layoutCheck(const LayoutObservation& o, Violation* v) {
    if (!IsKnownStatus(o.status)) {
        report(v, "LAYOUT_UNKNOWN_STATUS", "求解返回了公共面未登记的状态码",
               static_cast<int64_t>(o.status));
        return false;
    }
    if (o.propagationSteps < 0 || o.variableCount < 0 || o.droppedSoftCount < 0) {
        report(v, "LAYOUT_NEGATIVE_TRACE", "传播轨迹出现负计数",
               static_cast<int64_t>(o.propagationSteps));
        return false;
    }
    /* L4：传播步数有界（无无限迭代）。 */
    if (o.propagationSteps > o.variableCount) {
        report(v, "LAYOUT_UNBOUNDED_PROPAGATION", "传播步数超过变量数（迭代无界）",
               static_cast<int64_t>(o.propagationSteps) * 1000000ll +
                   static_cast<int64_t>(o.variableCount));
        return false;
    }
    /* L5：变量数有界（图规模有界）。 */
    const int32_t maxVariables = 2 * (o.nodeCount + 1);
    if (o.variableCount > maxVariables) {
        report(v, "LAYOUT_VARIABLES_OVER_BOUND", "变量数超过建图规模的 2 倍",
               static_cast<int64_t>(o.variableCount));
        return false;
    }
    if (o.status == XG_OK) {
        /* L2/L3：出参与轨迹口径一致。 */
        if (o.unsatisfied < 0) {
            report(v, "LAYOUT_NEGATIVE_UNSATISFIED", "求解成功但未满足数为负",
                   static_cast<int64_t>(o.unsatisfied));
            return false;
        }
        if (o.droppedSoftCount != o.unsatisfied) {
            report(v, "LAYOUT_TRACE_MISMATCH", "轨迹的被放弃软约束数与出参不一致",
                   static_cast<int64_t>(o.droppedSoftCount) * 1000000ll +
                       static_cast<int64_t>(o.unsatisfied));
            return false;
        }
    } else if (o.status == XG_LAYOUT_CYCLE) {
        /* L6（**只对成环**）：成环在**拓扑排序**阶段被判定 ⇒ 那时还没进传播
         * ⇒ 传播步数必须是 0。
         * ⚠ **XG_LAYOUT_INFEASIBLE 不在此列**：公共契约（Layout.h 的
         *   XgLayout_AskTrace「失败路径的口径」）明写"求解失败时**已发生的部分
         *   保留**——propagationSteps = 中断前已完成的步数"⇒ 互斥失败时步数
         *   可以 ≥ 1 ⇒ 对它断言"步数 == 0"必误报（且与冻结契约直接矛盾）。 */
        if (o.propagationSteps != 0) {
            report(v, "LAYOUT_STEPS_AFTER_CYCLE", "约束图成环却已传播了若干步（成环不在传播之前）",
                   static_cast<int64_t>(o.propagationSteps));
            return false;
        }
    }
    /* L7：约束不许被静默丢弃（引擎实际接受的条数必须与契约口径一致）。 */
    if (o.constraintsAdded != o.constraintsExpected) {
        report(v, "LAYOUT_CONSTRAINT_COUNT_MISMATCH",
               "引擎接受的约束数与契约口径不符（约束被静默丢弃或超额接受）",
               static_cast<int64_t>(o.constraintsAdded) * 1000000ll +
                   static_cast<int64_t>(o.constraintsExpected));
        return false;
    }
    return true;
}

/// 一条边的描述（从种子文本解析出来）。
struct Edge {
    int32_t from = 0;
    int32_t to = 0;
    int32_t axis = 0;
    int32_t fromEdge = 0;
    int32_t toEdge = 0;
    int32_t kind = 0;
    int32_t deltaQ = 0;
    int32_t strengthQ = 1000;
    int32_t flags = 1;
};

/// 一张图的描述。
struct Graph {
    int32_t nodeCount = 0;
    std::vector<Edge> edges;
};

/// 解析一个十进制整数（失败返回 false）。
bool parseInt(const char* text, size_t len, int32_t* out) {
    if (text == nullptr || out == nullptr || len == 0u) {
        return false;
    }
    int64_t value = 0;
    bool negative = false;
    size_t i = 0u;
    if (text[0] == '-') {
        negative = true;
        i = 1u;
        if (len == 1u) {
            return false;
        }
    }
    for (; i < len; ++i) {
        const char c = text[i];
        if (c < '0' || c > '9') {
            return false;
        }
        value = value * 10 + static_cast<int64_t>(c - '0');
        if (value > 1000000000ll) {
            return false;
        }
    }
    *out = static_cast<int32_t>(negative ? -value : value);
    return true;
}

/// 把一行拆成整数字段（**容错**：字段不足补 0、字段非法取 0）。
///
/// @param[in]  line  行文本。
/// @param[out] field 字段数组（长度必须 >= wanted）。
/// @param[in]  wanted 需要的字段数。
/// @return true 表示至少读到 wanted 个字段。
bool splitFields(const std::string& line, int32_t* field, size_t wanted) {
    size_t got = 0u;
    size_t pos = 0u;
    while (got < wanted) {
        const size_t sp = line.find(' ', pos);
        const size_t len = (sp == std::string::npos) ? (line.size() - pos) : (sp - pos);
        int32_t value = 0;
        if (!parseInt(line.c_str() + pos, len, &value)) {
            value = 0;  /* 容错：非法字段取 0（⇒ 该边被求解器忽略，不影响其它边） */
        }
        field[got] = value;
        ++got;
        if (sp == std::string::npos) {
            break;
        }
        pos = sp + 1u;
    }
    return got == wanted;
}

/// 把载荷（文本）解析成图。首行非法 ⇒ 失败（⇒ 计入 decodeRejected）；
/// 边行**容错**（字段非法取 0、缺行就少几条）⇒ 变异后的样本仍能进求解器。
bool parseGraph(const uint8_t* payload, size_t size, Graph* out) {
    if (payload == nullptr || out == nullptr) {
        return false;
    }
    out->nodeCount = 0;
    out->edges.clear();
    /* 切成"行"（\n 分隔；容忍 \r；'#' 到行尾是注释）。 */
    std::vector<std::string> lines;
    std::string current;
    bool inComment = false;
    for (size_t i = 0u; i < size; ++i) {
        const char c = static_cast<char>(payload[i]);
        if (inComment) {
            if (c == '\n') {
                inComment = false;
                lines.push_back(current);
                current.clear();
            }
            continue;
        }
        if (c == '\n') {
            lines.push_back(current);
            current.clear();
            continue;
        }
        if (c == '\r') {
            continue;
        }
        if (c == '#') {
            inComment = true;
            continue;
        }
        current.push_back(c);
    }
    if (!current.empty()) {
        lines.push_back(current);
    }
    /* 找首行"节点数 边数"。 */
    size_t head = 0u;
    while (head < lines.size() && lines[head].empty()) {
        ++head;
    }
    if (head >= lines.size()) {
        return false;
    }
    int32_t nodeCount = 0;
    int32_t edgeCount = 0;
    {
        const std::string& line = lines[head];
        const size_t sp = line.find(' ');
        if (sp == std::string::npos) {
            return false;
        }
        if (!parseInt(line.c_str(), sp, &nodeCount)) {
            return false;
        }
        if (!parseInt(line.c_str() + sp + 1u, line.size() - sp - 1u, &edgeCount)) {
            return false;
        }
    }
    if (nodeCount < 1 || nodeCount > kMaxNodes || edgeCount < 0 || edgeCount > kMaxEdges) {
        /* 容错：把越界的规模**夹到合法区间**（这样变异的样本仍能进求解器）。 */
        if (nodeCount < 1) {
            nodeCount = 1;
        }
        if (nodeCount > kMaxNodes) {
            nodeCount = kMaxNodes;
        }
        if (edgeCount < 0) {
            edgeCount = 0;
        }
        if (edgeCount > kMaxEdges) {
            edgeCount = kMaxEdges;
        }
    }
    out->nodeCount = nodeCount;
    ++head;
    for (int32_t e = 0; e < edgeCount; ++e) {
        while (head < lines.size() && lines[head].empty()) {
            ++head;
        }
        if (head >= lines.size()) {
            break;  /* 容错：边数与实际行数不符 ⇒ 取已有的边 */
        }
        int32_t field[9] = {0};
        (void)splitFields(lines[head], field, 9u);
        Edge edge;
        edge.from = field[0];
        edge.to = field[1];
        edge.axis = field[2];
        edge.fromEdge = field[3];
        edge.toEdge = field[4];
        edge.kind = field[5];
        edge.deltaQ = field[6];
        edge.strengthQ = field[7];
        edge.flags = field[8];
        out->edges.push_back(edge);
        ++head;
    }
    return true;
}

/// 造一个假控件句柄（槽号单调递增 ⇒ 句柄两两不同）。
XgHandle fakeHandle(FuzzContext* ctx) {
    ctx->handleSeq += 1u;
    return XgHandle_Make(ctx->handleSeq, 1u, kFakePartition);
}

/// 种子解码：布局载荷就是文件字节本身（文本图）。
bool layoutDecodeSeed(const uint8_t* fileBytes, size_t fileSize, std::vector<uint8_t>* payload) {
    if (fileBytes == nullptr || payload == nullptr) {
        return false;
    }
    payload->assign(fileBytes, fileBytes + fileSize);
    return true;
}

/// 建图并求解（**真实引擎路径**；`layoutRun` 与语料钉子共用 ⇒ 钉子验的是真实行为）。
///
/// @param[in]  ctx     共享夹具。
/// @param[in]  payload 载荷（种子文本）。
/// @param[in]  size    字节数。
/// @param[out] outObs  观测（成功时填写）。
/// @param[out] outHash 几何指纹（成功时填写）。
/// @return 0 = 已求解；1 = 载荷不可解析（样本没进引擎）；2 = 布局管理器创建失败。
int layoutSolveOnce(FuzzContext* ctx, const uint8_t* payload, size_t size, LayoutObservation* outObs,
                     uint64_t* outHash) {
    Graph graph;
    if (!parseGraph(payload, size, &graph)) {
        return 1;
    }

    const XgHandle container = fakeHandle(ctx);
    std::vector<XgHandle> nodes;
    nodes.reserve(static_cast<size_t>(graph.nodeCount) + 1u);
    for (int32_t i = 0; i < graph.nodeCount; ++i) {
        nodes.push_back(fakeHandle(ctx));
    }

    XgLayout layout = XG_HANDLE_NULL;
    if (XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout) != XG_OK) {
        return 2;
    }
    (void)XgLayoutMgr_SetLayout(container, layout);

    int32_t added = 0;
    int32_t expected = 0;
    std::vector<XgConstraint> accepted;  /* 引擎**实际接受**的约束（判重口径用） */
    for (size_t i = 0u; i < graph.edges.size(); ++i) {
        const Edge& e = graph.edges[i];
        if (e.from < 1 || e.from > graph.nodeCount) {
            continue;
        }
        if (e.to < 0 || e.to > graph.nodeCount) {
            continue;
        }
        if (e.axis < 0 || e.axis > 1 || e.fromEdge < 0 || e.fromEdge > 3 || e.toEdge < 0 ||
            e.toEdge > 3 || e.kind < 0 || e.kind > 4) {
            continue;
        }
        XgConstraint c;
        memset(&c, 0, sizeof(c));
        c.from = nodes[static_cast<size_t>(e.from - 1)];
        c.axis = static_cast<XgAxis>(e.axis);
        c.fromEdge = static_cast<XgEdge>(e.fromEdge);
        c.to = (e.to == 0) ? XG_HANDLE_NULL : nodes[static_cast<size_t>(e.to - 1)];
        c.toEdge = static_cast<XgEdge>(e.toEdge);
        c.kind = static_cast<XgConstraintKind>(e.kind);
        /* 夹紧：强度必须在 [0,1]、偏移在合理范围内 ⇒ 约束才可能被接受。 */
        int32_t strengthQ = e.strengthQ;
        if (strengthQ < 0) {
            strengthQ = 0;
        }
        if (strengthQ > 1000) {
            strengthQ = 1000;
        }
        int32_t deltaQ = e.deltaQ;
        if (deltaQ < -1000000) {
            deltaQ = -1000000;
        }
        if (deltaQ > 1000000) {
            deltaQ = 1000000;
        }
        c.delta = static_cast<float>(deltaQ) / 1000.0f;
        c.ratio = 0.0f;
        c.strength = static_cast<float>(strengthQ) / 1000.0f;
        /* ⚠ **flags 必须夹到已登记位（0..3）**：`XgConstraint_Add` 会用
         *   `constraintFieldsValid` 校验 flags ⇒ 未登记位 ⇒ 整条约束被**静默
         *   丢弃**（返回 XG_BAD_PARAM）⇒ 图变空 ⇒ 求解器根本没被走到。
         *   掩码保留低 2 位（SOLVE | BREAKABLE）⇒ 非法值退化成合法行为位。 */
        c.flags = static_cast<uint32_t>(e.flags) & 0x3u;
        /* L7 的"应当被接受"口径（**按实现的契约**算 ⇒ 与引擎解耦 ⇒ 引擎行为
         * 一变，判据就会咬）。判重口径与 `constraintSame` 一致（flags 不参与）。 */
        bool shouldAccept = constraintFieldsValidMirror(c);
        if (shouldAccept) {
            for (size_t k = 0u; k < accepted.size(); ++k) {
                if (constraintSameMirror(accepted[k], c)) {
                    shouldAccept = false;
                    break;
                }
            }
        }
        if (shouldAccept) {
            expected += 1;
        }
        if (XgConstraint_Add(container, &c) == XG_OK) {
            added += 1;
            accepted.push_back(c);
        }
    }

    /* 先给容器一个**确定的**矩形（否则子项全落在原点 ⇒ 几何读回恒零 ⇒
     * 语义变化看不出来）；再求解 ⇒ 子项被布置到有意义的坐标上。 */
    XgRectF containerRect = {{0.0f, 0.0f}, {200.0f, 100.0f}};
    (void)XgLayout_Arrange(layout, container, &containerRect);

    int32_t unsatisfied = -1;
    const XgStatus status = XgLayout_Solve(layout, container, &unsatisfied);
    XgLayoutTrace trace;
    memset(&trace, 0, sizeof(trace));
    (void)XgLayout_AskTrace(layout, &trace);

    /* 几何/内容指纹：读回**引擎自己的**布局转储（`XgLayout_Dump` 是公共口）
     * ⇒ 约束里的数值变了 ⇒ 转储文本变了 ⇒ 语义变化被认出来。
     * （求解器的可观测出参只有"状态 + 三个计数"，对数值级变化不敏感。） */
    uint64_t geometryHash = 0u;
    int32_t dumpBytes = 0;
    if (XgLayout_Dump(layout, container, nullptr, 0, &dumpBytes) == XG_OK && dumpBytes > 0 &&
        dumpBytes < 65536) {
        std::vector<char> dump(static_cast<size_t>(dumpBytes) + 1u, '\0');
        int32_t written = 0;
        if (XgLayout_Dump(layout, container, dump.data(),
                           static_cast<int32_t>(dump.size()), &written) == XG_OK &&
            written > 0) {
            geometryHash = Hash64(dump.data(), static_cast<size_t>(written), geometryHash);
        }
    }

    LayoutObservation obs;
    obs.status = status;
    obs.unsatisfied = unsatisfied;
    obs.variableCount = trace.variableCount;
    obs.propagationSteps = trace.propagationSteps;
    obs.droppedSoftCount = trace.droppedSoftCount;
    obs.nodeCount = graph.nodeCount;
    obs.constraintsAdded = added;
    obs.constraintsExpected = expected;

    (void)XgConstraint_Clear(container);
    (void)XgLayoutMgr_Release(layout);

    *outObs = obs;
    if (outHash != nullptr) {
        *outHash = geometryHash;
    }
    return 0;
}

/// 执行一个布局样本。
void layoutRun(FuzzContext* ctx, const uint8_t* payload, size_t size, CaseStats* st,
               Violation* v, uint64_t* fingerprint) {
    LayoutObservation obs;
    uint64_t geometryHash = 0u;
    const int rc = layoutSolveOnce(ctx, payload, size, &obs, &geometryHash);
    if (rc == 1) {
        /* 载荷不可解析 ⇒ 不是判据报红，只是"这个样本没进引擎"。 */
        st->decodeRejected += 1;
        st->cases += 1;
        if (fingerprint != nullptr) {
            *fingerprint = 0u;
        }
        return;
    }
    if (rc == 2) {
        report(v, "LAYOUT_CREATE_FAILED", "无法创建布局管理器", 0);
        st->violations += 1;
        return;
    }
    const XgStatus status = obs.status;

    uint64_t fp = Hash64(&obs.status, sizeof(obs.status), 0x4C41594Full);
    fp = Hash64(&obs.unsatisfied, sizeof(obs.unsatisfied), fp);
    fp = Hash64(&obs.variableCount, sizeof(obs.variableCount), fp);
    fp = Hash64(&obs.propagationSteps, sizeof(obs.propagationSteps), fp);
    fp = Hash64(&obs.droppedSoftCount, sizeof(obs.droppedSoftCount), fp);
    fp = Hash64(&obs.constraintsAdded, sizeof(obs.constraintsAdded), fp);
    fp = Hash64(&geometryHash, sizeof(geometryHash), fp);
    if (fingerprint != nullptr) {
        *fingerprint = fp;
    }

    st->cases += 1;
    if (status == XG_OK) {
        st->engineOk += 1;
    } else {
        st->engineFail += 1;
    }
    if (!IsKnownStatus(status)) {
        st->unexpectedStatus += 1;
    }
    if (!layoutCheck(obs, v)) {
        st->violations += 1;
        if (v != nullptr) {
            char hex[64];
            FormatHex(payload, size, 16u, hex, sizeof(hex));
            char extra[128];
            (void)std::snprintf(extra, sizeof(extra), " 载荷=%s", hex);
            const size_t used = std::strlen(v->note);
            if (used + std::strlen(extra) + 1u < sizeof(v->note)) {
                (void)std::snprintf(v->note + used, sizeof(v->note) - used, "%s", extra);
            }
        }
    }
}

/// 负例（合成对照）：伪造违规观测证明判定函数**会红**。
bool layoutNegativeControl(Violation* v) {
    /* 负例 A：传播步数超过变量数（无限迭代）。 */
    LayoutObservation badSteps;
    badSteps.status = XG_OK;
    badSteps.unsatisfied = 0;
    badSteps.variableCount = 4;
    badSteps.propagationSteps = 9;
    badSteps.droppedSoftCount = 0;
    badSteps.nodeCount = 2;
    Violation hitSteps;
    layoutCheck(badSteps, &hitSteps);
    if (!hitSteps.hit) {
        return false;
    }
    /* 负例 B：轨迹与出参口径不一致。 */
    LayoutObservation badTrace;
    badTrace.status = XG_OK;
    badTrace.unsatisfied = 1;
    badTrace.variableCount = 4;
    badTrace.propagationSteps = 1;
    badTrace.droppedSoftCount = 0;
    badTrace.nodeCount = 2;
    Violation hitTrace;
    layoutCheck(badTrace, &hitTrace);
    if (!hitTrace.hit) {
        return false;
    }
    /* 负例 C：变量数超出建图规模。 */
    LayoutObservation badVars;
    badVars.status = XG_OK;
    badVars.unsatisfied = 0;
    badVars.variableCount = 100;
    badVars.propagationSteps = 0;
    badVars.droppedSoftCount = 0;
    badVars.nodeCount = 2;
    Violation hitVars;
    layoutCheck(badVars, &hitVars);
    if (!hitVars.hit) {
        return false;
    }
    /* 负例 D：成环却已传播了若干步（成环在拓扑排序阶段判定 ⇒ 步数必须是 0）。 */
    LayoutObservation badFail;
    badFail.status = XG_LAYOUT_CYCLE;
    badFail.variableCount = 6;
    badFail.propagationSteps = 3;
    badFail.nodeCount = 3;
    Violation hitFail;
    layoutCheck(badFail, &hitFail);
    if (!hitFail.hit) {
        return false;
    }
    /* 负例 E：约束被静默丢弃（引擎实际接受的条数少于契约口径）。 */
    LayoutObservation badCount;
    badCount.status = XG_OK;
    badCount.unsatisfied = 0;
    badCount.variableCount = 4;
    badCount.propagationSteps = 1;
    badCount.droppedSoftCount = 0;
    badCount.nodeCount = 2;
    badCount.constraintsAdded = 2;
    badCount.constraintsExpected = 5;
    Violation hitCount;
    layoutCheck(badCount, &hitCount);
    if (!hitCount.hit) {
        return false;
    }
    /* **反负例**（钉住新口径）：互斥失败时**已发生的部分保留** ⇒ 步数可以 ≥ 1
     * ⇒ 判据**不得**报红（公共契约：Layout.h 的 XgLayout_AskTrace「失败路径
     * 的口径」；求解器实现：Engine.cpp 的阶段 H 先确定变量、再判互斥）。
     * 若这条将来报红 ⇒ 判据又退回了"失败 ⇒ 步数必须为 0"的错误契约。 */
    LayoutObservation infeasibleOk;
    infeasibleOk.status = XG_LAYOUT_INFEASIBLE;
    infeasibleOk.variableCount = 6;
    infeasibleOk.propagationSteps = 2;
    infeasibleOk.nodeCount = 3;
    Violation hitInfeasible;
    layoutCheck(infeasibleOk, &hitInfeasible);
    if (hitInfeasible.hit) {
        return false;
    }
    /* 正例：合法观测 ⇒ 判定不得报红。 */
    LayoutObservation good;
    good.status = XG_OK;
    good.unsatisfied = 0;
    good.variableCount = 6;
    good.propagationSteps = 2;
    good.droppedSoftCount = 0;
    good.nodeCount = 3;
    Violation hitGood;
    layoutCheck(good, &hitGood);
    if (hitGood.hit) {
        return false;
    }
    if (v != nullptr) {
        *v = hitSteps;
    }
    return true;
}

/// **回归语料钉子**（2026-10-24）：对抗语料的期望判定必须**逐条兑现**。
///
/// @param[in]  ctx      共享夹具。
/// @param[out] note     人类可读的说明（失败时写明哪一条不符）。
/// @param[in]  noteCap  缓冲容量。
/// @return true 表示全部兑现。
/// @note ⚠ 判定是**对具体期望码**的断言（`Sample::expectCodes`）⇒ 不是"非 0
///       就算过"；**两向**都有：合法约束图必须求解成功（`XG_OK`）、成环图必须被
///       拒（`XG_LAYOUT_CYCLE`）。
bool layoutCorpusCheck(FuzzContext* ctx, char* note, size_t noteCap) {
    const std::vector<corpus::Sample> samples = corpus::LayoutSamples();
    corpus::ExpectReport rep;
    for (size_t i = 0u; i < samples.size(); ++i) {
        const corpus::Sample& s = samples[i];
        LayoutObservation obs;
        uint64_t hash = 0u;
        const int rc = layoutSolveOnce(ctx, s.bytes.data(), s.bytes.size(), &obs, &hash);
        if (rc != 0) {
            (void)std::snprintf(note, noteCap, "corpusSolveFailed=%s rc=%d", s.name.c_str(), rc);
            return false;
        }
        (void)corpus::MatchExpect(s, obs.status, s.expectCodes, &rep);
    }
    if (rep.mismatched != 0) {
        (void)std::snprintf(note, noteCap, "corpusMismatch=%s got=%s want=%s",
                            rep.firstBadName.c_str(), corpus::StatusName(rep.firstGot).c_str(),
                            corpus::JoinCodes(rep.firstExpected).c_str());
        return false;
    }
    std::string bad;
    if (!corpus::CheckCorpusOnDisk(samples, "layout", ".txt", false, &bad)) {
        (void)std::snprintf(note, noteCap, "corpusOnDisk=%s", bad.c_str());
        return false;
    }
    (void)std::snprintf(note, noteCap, "corpus=%d accept=%d reject=%d mismatch=0 disk=1",
                        static_cast<int>(rep.total), static_cast<int>(rep.accepted),
                        static_cast<int>(rep.rejected));
    return true;
}

/// 引擎级正负例：**真实引擎**上的"必须被拒 / 必须被接受"同形对。
bool layoutSelfCheck(FuzzContext* ctx, char* report, size_t reportCap) {
    /* ① 成环 ⇒ 必须报 XG_LAYOUT_CYCLE；删掉环上一条边 ⇒ 必须报 XG_OK。 */
    const XgHandle container = fakeHandle(ctx);
    const XgHandle first = fakeHandle(ctx);
    const XgHandle second = fakeHandle(ctx);
    XgLayout layout = XG_HANDLE_NULL;
    if (XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout) != XG_OK) {
        (void)std::snprintf(report, reportCap, "layoutCreateFailed");
        return false;
    }
    (void)XgLayoutMgr_SetLayout(container, layout);

    XgConstraint parent;
    memset(&parent, 0, sizeof(parent));
    parent.axis = XG_AXIS_H;
    parent.fromEdge = XG_EDGE_START;
    parent.toEdge = XG_EDGE_START;
    parent.kind = XG_CONSTRAINT_EQUAL;
    parent.strength = 1.0f;
    parent.flags = XG_CONSTRAINT_FLAG_SOLVE;
    parent.from = first;
    (void)XgConstraint_Add(container, &parent);
    parent.from = second;
    (void)XgConstraint_Add(container, &parent);

    XgConstraint sibling;
    memset(&sibling, 0, sizeof(sibling));
    sibling.axis = XG_AXIS_H;
    sibling.fromEdge = XG_EDGE_START;
    sibling.toEdge = XG_EDGE_START;
    sibling.kind = XG_CONSTRAINT_EQUAL;
    sibling.strength = 1.0f;
    sibling.flags = XG_CONSTRAINT_FLAG_SOLVE;
    sibling.from = first;
    sibling.to = second;
    (void)XgConstraint_Add(container, &sibling);
    sibling.from = second;
    sibling.to = first;
    (void)XgConstraint_Add(container, &sibling);

    int32_t unsatisfied = -1;
    const XgStatus cycleStatus = XgLayout_Solve(layout, container, &unsatisfied);
    if (cycleStatus != XG_LAYOUT_CYCLE) {
        (void)std::snprintf(report, reportCap, "cycleExpectCycle got=%d",
                            static_cast<int>(cycleStatus));
        (void)XgLayoutMgr_Release(layout);
        return false;
    }
    /* 成环在**拓扑排序**阶段被判定 ⇒ 传播步数必须是 0 ⇒ 步数判据在成环上
     * **仍然成立**（L6 只对 CYCLE 生效，不是把这条判据整体废掉）。 */
    XgLayoutTrace cycleTrace;
    memset(&cycleTrace, 0, sizeof(cycleTrace));
    (void)XgLayout_AskTrace(layout, &cycleTrace);
    {
        LayoutObservation cycleObs;
        cycleObs.status = cycleStatus;
        cycleObs.variableCount = cycleTrace.variableCount;
        cycleObs.propagationSteps = cycleTrace.propagationSteps;
        cycleObs.droppedSoftCount = cycleTrace.droppedSoftCount;
        cycleObs.nodeCount = 3;
        cycleObs.constraintsAdded = 4;
        cycleObs.constraintsExpected = 4;
        Violation hitCycle;
        layoutCheck(cycleObs, &hitCycle);
        if (hitCycle.hit || cycleTrace.propagationSteps != 0) {
            (void)std::snprintf(report, reportCap,
                                "cycleStepsExpect0 got=%d code=%s",
                                static_cast<int>(cycleTrace.propagationSteps), hitCycle.code);
            (void)XgLayoutMgr_Release(layout);
            return false;
        }
    }
    /* 同形正例：删掉环上一条边 ⇒ 无环 ⇒ 求解成功。 */
    if (XgConstraint_Remove(container, &sibling) != XG_OK) {
        (void)std::snprintf(report, reportCap, "constraintRemoveFailed");
        (void)XgLayoutMgr_Release(layout);
        return false;
    }
    unsatisfied = -1;
    const XgStatus acyclicStatus = XgLayout_Solve(layout, container, &unsatisfied);
    if (acyclicStatus != XG_OK || unsatisfied != 0) {
        (void)std::snprintf(report, reportCap, "acyclicExpectOk got=%d unsat=%d",
                            static_cast<int>(acyclicStatus), static_cast<int>(unsatisfied));
        (void)XgLayoutMgr_Release(layout);
        return false;
    }
    (void)XgLayoutMgr_Release(layout);

    /* ② 深度限额：链式容器（1001 层）⇒ 必须报 XG_LAYOUT_DEPTH_LIMIT；
     *    同形的浅链（100 层）⇒ 必须正常返回。 */
    XgLayout deepLayout = XG_HANDLE_NULL;
    if (XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &deepLayout) != XG_OK) {
        (void)std::snprintf(report, reportCap, "layoutCreateFailed");
        return false;
    }
    const XgHandle deepRoot = fakeHandle(ctx);
    XgHandle cursor = deepRoot;
    for (int32_t i = 0; i < XG_LAYOUT_DEPTH_MAX + 1; ++i) {
        const XgHandle next = fakeHandle(ctx);
        XgConstraint c;
        memset(&c, 0, sizeof(c));
        c.from = next;
        c.axis = XG_AXIS_H;
        c.fromEdge = XG_EDGE_START;
        c.toEdge = XG_EDGE_START;
        c.kind = XG_CONSTRAINT_EQUAL;
        c.strength = 1.0f;
        c.flags = XG_CONSTRAINT_FLAG_SOLVE;
        (void)XgConstraint_Add(cursor, &c);
        cursor = next;
    }
    XgMeasureResult measure;
    memset(&measure, 0, sizeof(measure));
    const XgStatus deepStatus = XgLayout_Measure(deepLayout, deepRoot, 100.0f, 100.0f,
                                                  XG_MEASURE_PREFERRED, &measure);
    const XgHandle shallowRoot = fakeHandle(ctx);
    cursor = shallowRoot;
    for (int32_t i = 0; i < 100; ++i) {
        const XgHandle next = fakeHandle(ctx);
        XgConstraint c;
        memset(&c, 0, sizeof(c));
        c.from = next;
        c.axis = XG_AXIS_H;
        c.fromEdge = XG_EDGE_START;
        c.toEdge = XG_EDGE_START;
        c.kind = XG_CONSTRAINT_EQUAL;
        c.strength = 1.0f;
        c.flags = XG_CONSTRAINT_FLAG_SOLVE;
        (void)XgConstraint_Add(cursor, &c);
        cursor = next;
    }
    memset(&measure, 0, sizeof(measure));
    const XgStatus shallowStatus = XgLayout_Measure(deepLayout, shallowRoot, 100.0f, 100.0f,
                                                     XG_MEASURE_PREFERRED, &measure);
    (void)XgLayoutMgr_Release(deepLayout);
    if (deepStatus != XG_LAYOUT_DEPTH_LIMIT || shallowStatus != XG_OK) {
        (void)std::snprintf(report, reportCap, "depthExpectLimit got=%d shallow=%d",
                            static_cast<int>(deepStatus), static_cast<int>(shallowStatus));
        return false;
    }

    /* ③ 互斥（**真样本**）：两条硬约束给同一变量不同值 ⇒ 必须报
     *    XG_LAYOUT_INFEASIBLE；且**步数判据不得报红**（失败保留已发生的部分
     *    ⇒ 步数 ≥ 1 是合法的 ⇒ 老口径"失败 ⇒ 步数 == 0"在这里必误报）。 */
    const XgHandle infContainer = fakeHandle(ctx);
    const XgHandle infA = fakeHandle(ctx);
    const XgHandle infB = fakeHandle(ctx);
    XgLayout infLayout = XG_HANDLE_NULL;
    if (XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &infLayout) != XG_OK) {
        (void)std::snprintf(report, reportCap, "layoutCreateFailed");
        return false;
    }
    (void)XgLayoutMgr_SetLayout(infContainer, infLayout);

    XgConstraint toParent;  /* A 的起点 = 父容器起点（⇒ A = 0） */
    memset(&toParent, 0, sizeof(toParent));
    toParent.axis = XG_AXIS_H;
    toParent.fromEdge = XG_EDGE_START;
    toParent.toEdge = XG_EDGE_START;
    toParent.kind = XG_CONSTRAINT_EQUAL;
    toParent.strength = 1.0f;
    toParent.flags = XG_CONSTRAINT_FLAG_SOLVE;
    toParent.from = infA;
    (void)XgConstraint_Add(infContainer, &toParent);

    XgConstraint bToParent = toParent;  /* B 的起点 = 父容器起点（⇒ B = 0） */
    bToParent.from = infB;
    (void)XgConstraint_Add(infContainer, &bToParent);

    XgConstraint bFromA;  /* B = A + 10 ⇒ 与 B = 0 **互斥** */
    memset(&bFromA, 0, sizeof(bFromA));
    bFromA.axis = XG_AXIS_H;
    bFromA.fromEdge = XG_EDGE_START;
    bFromA.toEdge = XG_EDGE_START;
    bFromA.kind = XG_CONSTRAINT_ADD;
    bFromA.delta = 10.0f;
    bFromA.strength = 1.0f;
    bFromA.flags = XG_CONSTRAINT_FLAG_SOLVE;
    bFromA.from = infB;
    bFromA.to = infA;
    (void)XgConstraint_Add(infContainer, &bFromA);

    XgRectF infRect = {{0.0f, 0.0f}, {200.0f, 100.0f}};
    (void)XgLayout_Arrange(infLayout, infContainer, &infRect);
    int32_t infUnsatisfied = -1;
    const XgStatus infStatus = XgLayout_Solve(infLayout, infContainer, &infUnsatisfied);
    XgLayoutTrace infTrace;
    memset(&infTrace, 0, sizeof(infTrace));
    (void)XgLayout_AskTrace(infLayout, &infTrace);
    (void)XgLayoutMgr_Release(infLayout);
    if (infStatus != XG_LAYOUT_INFEASIBLE) {
        (void)std::snprintf(report, reportCap, "infeasibleExpectInfeasible got=%d",
                            static_cast<int>(infStatus));
        return false;
    }
    {
        LayoutObservation infObs;
        infObs.status = infStatus;
        infObs.variableCount = infTrace.variableCount;
        infObs.propagationSteps = infTrace.propagationSteps;
        infObs.droppedSoftCount = infTrace.droppedSoftCount;
        infObs.nodeCount = 3;
        infObs.constraintsAdded = 3;
        infObs.constraintsExpected = 3;
        Violation hitInf;
        layoutCheck(infObs, &hitInf);
        if (hitInf.hit) {
            (void)std::snprintf(report, reportCap, "infeasibleFalsePositive code=%s", hitInf.code);
            return false;
        }
    }

    /* **回归语料钉子**（对抗语料的期望判定必须逐条兑现）。 */
    char note[96];
    note[0] = '\0';
    if (!layoutCorpusCheck(ctx, note, sizeof(note))) {
        (void)std::snprintf(report, reportCap, "%s", note);
        return false;
    }
    (void)std::snprintf(report, reportCap,
                        "cycle=Cycle acyclic=Ok deepChain=DepthLimit shallowChain=Ok "
                        "infeasible=Infeasible cycleSteps=0 infeasibleSteps=%d %s",
                        static_cast<int>(infTrace.propagationSteps), note);
    return true;
}

/// 靶子描述。
const TargetApi kLayoutApi = {
    "layout",                /* name */
    "layout",                /* seedDir */
    ".txt",                  /* seedSuffix */
    &layoutDecodeSeed,       /* decodeSeed */
    &layoutRun,              /* run */
    nullptr,                 /* mutate（用通用变异） */
    &layoutNegativeControl,  /* negativeControl */
    &layoutSelfCheck,        /* selfCheck */
};

}  // namespace

const TargetApi* LayoutTarget() {
    return &kLayoutApi;
}

#if defined(XGUI_FUZZ_LIBFUZZER)
/* libFuzzer 入口（clang + -fsanitize=fuzzer 构建时生效）。
 * ⚠ 本机构无 clang ⇒ 该路径**只交付代码**，未经实跑验证。 */
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    FuzzContext& ctx = LibFuzzerContext();
    CaseStats stats;
    Violation violation;
    uint64_t fingerprint = 0u;
    layoutRun(&ctx, data, size, &stats, &violation, &fingerprint);
    if (violation.hit) {
        std::fprintf(stderr, "[XGUI-FUZZ] violation code=%s note=%s\n", violation.code,
                     violation.note);
        std::abort();
    }
    return 0;
}
#endif

}  // namespace fuzz
