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
 *        L6 求解失败（成环/互斥/深度超限）⇒ 传播步数必须为 0
 *           （失败发生在传播之前 ⇒ 没有"半途无限迭代"）。
 *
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
};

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
    } else {
        /* L6：失败发生在传播之前。 */
        if (o.propagationSteps != 0) {
            report(v, "LAYOUT_STEPS_AFTER_FAILURE", "求解失败却已传播了若干步",
                   static_cast<int64_t>(o.propagationSteps));
            return false;
        }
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

/// 执行一个布局样本。
void layoutRun(FuzzContext* ctx, const uint8_t* payload, size_t size, CaseStats* st,
               Violation* v, uint64_t* fingerprint) {
    Graph graph;
    if (!parseGraph(payload, size, &graph)) {
        /* 载荷不可解析 ⇒ 不是判据报红，只是"这个样本没进引擎"。 */
        st->decodeRejected += 1;
        st->cases += 1;
        if (fingerprint != nullptr) {
            *fingerprint = 0u;
        }
        return;
    }

    const XgHandle container = fakeHandle(ctx);
    std::vector<XgHandle> nodes;
    nodes.reserve(static_cast<size_t>(graph.nodeCount) + 1u);
    for (int32_t i = 0; i < graph.nodeCount; ++i) {
        nodes.push_back(fakeHandle(ctx));
    }

    XgLayout layout = XG_HANDLE_NULL;
    if (XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout) != XG_OK) {
        report(v, "LAYOUT_CREATE_FAILED", "无法创建布局管理器", 0);
        st->violations += 1;
        return;
    }
    (void)XgLayoutMgr_SetLayout(container, layout);

    int32_t added = 0;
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
        c.flags = static_cast<uint32_t>(e.flags);
        if (XgConstraint_Add(container, &c) == XG_OK) {
            added += 1;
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

    (void)XgConstraint_Clear(container);
    (void)XgLayoutMgr_Release(layout);

    uint64_t fp = Hash64(&obs.status, sizeof(obs.status), 0x4C41594Full);
    fp = Hash64(&obs.unsatisfied, sizeof(obs.unsatisfied), fp);
    fp = Hash64(&obs.variableCount, sizeof(obs.variableCount), fp);
    fp = Hash64(&obs.propagationSteps, sizeof(obs.propagationSteps), fp);
    fp = Hash64(&obs.droppedSoftCount, sizeof(obs.droppedSoftCount), fp);
    fp = Hash64(&added, sizeof(added), fp);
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
    /* 负例 D：失败却已传播了若干步。 */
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

    (void)std::snprintf(report, reportCap,
                        "cycle=Cycle acyclic=Ok deepChain=DepthLimit shallowChain=Ok");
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
