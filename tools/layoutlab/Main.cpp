/*==============================================================================
 *  XGUI — 约束图调试器（layoutlab）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   tools（引擎配套工具） / layoutlab（约束图调试器）
 *  职责:   约束图（可序列化）→ 求解结果 + 冲突诊断 + 迭代轨迹 + 未满足软约束列表
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **08 篇的软硬约束、冲突检测、环检测只有在这里才能被看见**（26 篇 §3.2）。
 *      本台是 L6 的验收器：约束图由**本台的用例表**（可序列化的文本描述）生成，
 *      交给引擎求解，再把**求解结果 / 诊断文本 / 未满足软约束数 / 求解耗时**
 *      逐条断言。
 *
 *      **约束表达是稳定契约** ⇒ 快照（约束图 + 求解结果的文本转储）必须**逐字节
 *      可复现**：本台连做两次求解并逐字节比对转储文本（`SNAPSHOT_DETERMINISM`）
 *      ——转储若含指针值或哈希顺序，这条判据就会红。
 *
 *      **深度 1000 / 10000 的求解时间进基准集**（26 篇 §3.2 验收 ③）：本台实测
 *      并把毫秒数写进报告；**入库由负责人接线**（benchgate 的套件清单是负责人的
 *      路权）。
 *
 *      **判据三态**（PASS / FAIL / UNVERIFIED）：引擎缺该判据所需能力时如实登记，
 *      不用"跑通了"冒充通过。⚠ 但**能力已具备**的判据必须**实测求值**——缺能力
 *      判 UNVERIFIED；能力在而结果不满足（导出不可用、计数为 0）判 **FAIL**（红）；
 *      两者都**不得**判 PASS。迭代轨迹判据（ITERATION_TRACE）已是实测项：真调
 *      `XgLayout_AskTrace`，用**变量数**与**传播步数**说话（实现是一趟传播、
 *      没有多轮迭代 ⇒ "迭代次数"对应变量数）。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI/Layout/Constraint.h、XGUI/Layout/Layout.h、XGUI/Layout/LayoutMgr.h、
 *          XGUI/Layout/Flex.h、XGUI/Widget/Widget.h（公共头；不新增公共 API）
 *  导出:   （无——工具不导出任何符号）
 *  不变量: 判据结论只由实测填充；转储文本逐字节可复现
 *  线程:   ctx-confined（单线程工具）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（B2 批次：约束图调试器落地）
 *      2026-10-22  rev2  ITERATION_TRACE 由硬编码 UNVERIFIED 改为**实测求值**
 *                       （真调 XgLayout_AskTrace；导出不可用 / 计数为 0 ⇒ 判 FAIL
 *                       并点名该导出，既不判 PASS 也不留 UNVERIFIED）；自检负例 3
 *                       换锚为"轨迹判据口径"（导出不可用 / 计数为 0 ⇒ 不得判 PASS），
 *                       仍是一条**能红**的负例
 *============================================================================*/
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Constraint.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Widget/Widget.h"

namespace layoutlab {

/* ── 判据状态 ─────────────────────────────────────────────────────────────── */

/// 判据结论（三态）。
enum class Verdict {
    Pass,       ///< 已评估且满足
    Fail,       ///< 已评估且不满足（引擎缺陷）
    Unverified  ///< 引擎缺该判据所需能力
};

/// 判据结论的稳定文本。
const char* VerdictText(Verdict v) {
    switch (v) {
    case Verdict::Pass:       return "PASS";
    case Verdict::Fail:       return "FAIL";
    case Verdict::Unverified: return "UNVERIFIED";
    default:                  return "?";
    }
}

/// 一条判据。
struct Criterion {
    std::string id;
    const char* desc = "";
    Verdict verdict = Verdict::Unverified;
    std::string detail;
};

/// 判据表。
struct Report {
    std::vector<Criterion> items;

    /// 追加一条判据。
    void Add(const std::string& id, const char* desc, Verdict v, const std::string& detail) {
        Criterion c;
        c.id = id;
        c.desc = desc;
        c.verdict = v;
        c.detail = detail;
        items.push_back(c);
    }

    /// 统计各态条数。
    void Count(int32_t* pass, int32_t* fail, int32_t* unverified) const {
        *pass = 0;
        *fail = 0;
        *unverified = 0;
        for (const Criterion& c : items) {
            if (c.verdict == Verdict::Pass) {
                ++(*pass);
            } else if (c.verdict == Verdict::Fail) {
                ++(*fail);
            } else {
                ++(*unverified);
            }
        }
    }
};

/// 查判据结论。
Verdict FindVerdict(const Report& rep, const std::string& id) {
    for (const Criterion& c : rep.items) {
        if (c.id == id) {
            return c.verdict;
        }
    }
    return Verdict::Unverified;
}

/* ── 约束集（可序列化的用例描述） ─────────────────────────────────────────── */

/// 一条约束的用例描述（**文本可序列化**：字段与 XgConstraint 一一对应）。
struct ConstraintSpec {
    int32_t from;      ///< from 控件在用例里的下标（0 = 容器）
    int32_t to;        ///< to 控件下标（-1 = 父容器）
    XgAxis axis;       ///< 作用轴
    XgEdge fromEdge;   ///< from 的边
    XgEdge toEdge;     ///< to 的边
    XgConstraintKind kind;  ///< 关系类型
    float delta;       ///< 偏移
    float strength;    ///< 强度（1 = 硬）
    bool breakable;    ///< 是否可被放弃（软约束）
};

/// 一个用例：控件数 + 约束集 + 期望的求解结论。
struct CaseSpec {
    const char* id;            ///< 用例名
    const char* desc;          ///< 说明
    int32_t childCount;        ///< 子控件数
    const ConstraintSpec* cons;///< 约束集
    int32_t consCount;         ///< 约束条数
    XgStatus expectStatus;     ///< 期望的求解状态码
    int32_t expectUnsatisfied; ///< 期望的未满足软约束数（-1 = 不检查）
};

/// 约束集文本化（**快照的输入侧**：约束表达是稳定契约）。
std::string SerializeSpec(const CaseSpec& spec) {
    std::string text;
    for (int32_t i = 0; i < spec.consCount; ++i) {
        const ConstraintSpec& c = spec.cons[i];
        text += "constraint from=" + std::to_string(c.from) + " axis=" +
                std::to_string(static_cast<int32_t>(c.axis)) + " fromEdge=" +
                std::to_string(static_cast<int32_t>(c.fromEdge)) + " to=" +
                std::to_string(c.to) + " toEdge=" +
                std::to_string(static_cast<int32_t>(c.toEdge)) + " kind=" +
                std::to_string(static_cast<int32_t>(c.kind)) + " delta=" +
                std::to_string(static_cast<int32_t>(c.delta)) + " strength=" +
                std::to_string(static_cast<int32_t>(c.strength * 100.0f)) +
                (c.breakable ? " breakable\n" : " hard\n");
    }
    return text;
}

/* ── 求解夹具 ─────────────────────────────────────────────────────────────── */

/// 一个可求解的约束图夹具。
struct Fixture {
    XgWidget container = XG_HANDLE_NULL;  ///< 容器控件
    std::vector<XgWidget> kids;           ///< 子控件
    XgLayout layout = XG_HANDLE_NULL;     ///< 布局管理器
    bool ready = false;
};

/// 造夹具：容器 + N 个子控件 + Flex 管理器（子项 basis 固定 ⇒ 尺寸确定）。
///
/// @param[in]  childCount 子控件数。
/// @param[out] out        夹具。
/// @return XG_OK 成功；其它为引擎状态码。
XgStatus BuildFixture(int32_t childCount, Fixture* out) {
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &out->container);
    if (st != XG_OK) {
        return st;
    }
    out->kids.reserve(static_cast<size_t>(childCount));
    for (int32_t i = 0; i < childCount; ++i) {
        XgWidget w = XG_HANDLE_NULL;
        st = XgWidget_Create(XG_WIDGET_KIND_LABEL, out->container, &w);
        if (st != XG_OK) {
            return st;
        }
        out->kids.push_back(w);
    }
    st = XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &out->layout);
    if (st != XG_OK) {
        return st;
    }
    for (int32_t i = 0; i < childCount; ++i) {
        XgFlexItem item;
        std::memset(&item, 0, sizeof(item));
        item.grow = 0.0f;
        item.shrink = 0.0f;
        item.basis = 40.0f;  /* 固定 basis ⇒ 子项尺寸确定，位置由约束决定 */
        item.order = i;       /* order 在同父容器内必须唯一（否则报 ALREADY_EXISTS） */
        st = XgFlex_SetItem(out->layout, out->kids[static_cast<size_t>(i)], &item);
        if (st != XG_OK) {
            return st;
        }
    }
    st = XgLayoutMgr_SetLayout(out->container, out->layout);
    if (st != XG_OK) {
        return st;
    }
    out->ready = true;
    return XG_OK;
}

/// 销毁夹具。
void DestroyFixture(Fixture* fx) {
    if (fx == nullptr) {
        return;
    }
    if (fx->layout != XG_HANDLE_NULL) {
        (void)XgLayoutMgr_Release(fx->layout);
    }
    for (XgWidget w : fx->kids) {
        (void)XgWidget_DestroyNow(w);
    }
    if (fx->container != XG_HANDLE_NULL) {
        (void)XgWidget_DestroyNow(fx->container);
    }
    fx->ready = false;
}

/// 按用例描述把约束装进容器。
///
/// @param[in]  spec 用例。
/// @param[in]  fx   夹具。
/// @return XG_OK 成功；其它为引擎状态码（首个失败）。
XgStatus InstallConstraints(const CaseSpec& spec, Fixture* fx) {
    for (int32_t i = 0; i < spec.consCount; ++i) {
        const ConstraintSpec& cs = spec.cons[i];
        XgConstraint c;
        std::memset(&c, 0, sizeof(c));
        c.from = (cs.from == 0) ? fx->container : fx->kids[static_cast<size_t>(cs.from - 1)];
        c.to = (cs.to < 0) ? XG_HANDLE_NULL : fx->kids[static_cast<size_t>(cs.to - 1)];
        c.axis = cs.axis;
        c.fromEdge = cs.fromEdge;
        c.toEdge = cs.toEdge;
        c.kind = cs.kind;
        c.delta = cs.delta;
        c.ratio = 0.0f;
        c.strength = cs.strength;
        c.flags = XG_CONSTRAINT_FLAG_SOLVE;
        if (cs.breakable) {
            c.flags |= XG_CONSTRAINT_FLAG_BREAKABLE;
        }
        const XgStatus st = XgConstraint_Add(fx->container, &c);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

/// 一次求解的结果。
struct SolveOutcome {
    XgStatus status = XG_OK;      ///< 求解状态码
    int32_t unsatisfied = 0;       ///< 未满足软约束数
    std::string dump;              ///< 诊断转储文本
    std::vector<XgRectF> geometry; ///< 各子控件的几何
    double millis = 0.0;           ///< 求解耗时（毫秒）
    int64_t solveCount = 0;        ///< 引擎累计求解次数
};

/// 取单调时钟（微秒）——**只用于本台计时**，不进引擎。
int64_t NowMicros() {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return static_cast<int64_t>(ts.tv_sec) * 1000000 + static_cast<int64_t>(ts.tv_nsec) / 1000;
}

/// 求解并收集全部观测量。
///
/// @param[in]  fx  夹具。
/// @param[out] out 求解结果。
/// @return 求解状态码（XG_OK 表示求解成功）。
XgStatus SolveAndCollect(Fixture* fx, SolveOutcome* out) {
    XgRectF rect;
    std::memset(&rect, 0, sizeof(rect));
    rect.origin.x = 0.0f;
    rect.origin.y = 0.0f;
    rect.size.width = 200.0f;
    rect.size.height = 100.0f;
    (void)XgLayout_Arrange(fx->layout, fx->container, &rect);

    const int64_t t0 = NowMicros();
    out->status = XgLayout_Solve(fx->layout, fx->container, &out->unsatisfied);
    const int64_t t1 = NowMicros();
    out->millis = static_cast<double>(t1 - t0) / 1000.0;

    /* 诊断转储（两段式） */
    int32_t needed = 0;
    (void)XgLayout_Dump(fx->layout, fx->container, nullptr, 0, &needed);
    if (needed > 0) {
        std::vector<char> buf(static_cast<size_t>(needed) + 1u, '\0');
        int32_t got = 0;
        if (XgLayout_Dump(fx->layout, fx->container, buf.data(), needed + 1, &got) == XG_OK) {
            out->dump.assign(buf.data(), static_cast<size_t>(got));
        }
    }

    /* 几何回读 */
    for (XgWidget w : fx->kids) {
        XgRectF g;
        std::memset(&g, 0, sizeof(g));
        if (XgLayout_AskGeometry(fx->layout, w, &g) == XG_OK) {
            out->geometry.push_back(g);
        }
    }

    XgLayoutStats stats;
    std::memset(&stats, 0, sizeof(stats));
    if (XgLayout_AskStats(fx->layout, &stats) == XG_OK) {
        out->solveCount = stats.solveCount;
    }
    return out->status;
}

/* ── 用例表 ───────────────────────────────────────────────────────────────── */

/// 线性约束（子1 贴左，子2 跟在子1 之后 8px）。
const ConstraintSpec kConsLinear[] = {
    {1, -1, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START, XG_CONSTRAINT_ADD, 0.0f, 1.0f, false},
    {2, 1, XG_AXIS_H, XG_EDGE_START, XG_EDGE_END, XG_CONSTRAINT_ADD, 8.0f, 1.0f, false},
};

/// 软约束冲突（软约束要求子1 距左 100px，与硬约束矛盾 ⇒ 软约束被放弃）。
const ConstraintSpec kConsSoft[] = {
    {1, -1, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START, XG_CONSTRAINT_ADD, 0.0f, 1.0f, false},
    {1, -1, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START, XG_CONSTRAINT_ADD, 100.0f, 0.3f, true},
};

/// 成环（子1 依赖子2、子2 依赖子1）。
const ConstraintSpec kConsCycle[] = {
    {1, 2, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START, XG_CONSTRAINT_ADD, 0.0f, 1.0f, false},
    {2, 1, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START, XG_CONSTRAINT_ADD, 0.0f, 1.0f, false},
};

/// 硬约束互斥（子1 同时被要求贴左 0px 与 50px）。
const ConstraintSpec kConsInfeasible[] = {
    {1, -1, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START, XG_CONSTRAINT_ADD, 0.0f, 1.0f, false},
    {1, -1, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START, XG_CONSTRAINT_ADD, 50.0f, 1.0f, false},
};

/// 用例表。
const CaseSpec kCases[] = {
    {"LINEAR", "线性约束链：求解成功且几何可回读", 2, kConsLinear, 2, XG_OK, 0},
    {"SOFT_CONFLICT", "软约束与硬约束冲突：软约束被放弃且计数可读", 2, kConsSoft, 2, XG_OK, 1},
    {"CYCLE", "约束图成环：必须报 XG_LAYOUT_CYCLE", 2, kConsCycle, 2, XG_LAYOUT_CYCLE, 0},
    {"INFEASIBLE", "硬约束互斥：必须报 XG_LAYOUT_INFEASIBLE", 2, kConsInfeasible, 2,
     XG_LAYOUT_INFEASIBLE, 0},
};

/// 用例数。
int32_t CaseCount() {
    return static_cast<int32_t>(sizeof(kCases) / sizeof(kCases[0]));
}

/// 取用例。
const CaseSpec* CaseAt(int32_t index) {
    if (index < 0 || index >= CaseCount()) {
        return nullptr;
    }
    return &kCases[index];
}

/// 转储文本的**句柄归一化**（快照可进黄金回归的前提）。
///
/// **为什么要归一化**：引擎的转储里带**运行期句柄**（`handle=0x...`）⇒ 同一张
/// 约束图两次运行的转储**必然不同**（槽位复用/代次不同）⇒ 直接拿它当快照
/// 基线，每次都会红。归一化把句柄换成**夹具内的稳定序号**（h0=容器、h1..=子项），
/// 于是"约束表达是稳定契约"这句话才成立。
///
/// @param[in] dump 原始转储。
/// @param[in] ids  句柄 → 稳定序号的映射（按出现顺序）。
/// @return 归一化后的文本。
std::string NormalizeDump(const std::string& dump, const std::vector<XgHandle>& ids) {
    std::string out;
    out.reserve(dump.size());
    size_t i = 0u;
    while (i < dump.size()) {
        /* 句柄在文本里以 "0x" + 十六进制出现 ⇒ 命中则整段替换 */
        bool replaced = false;
        if (dump.compare(i, 2u, "0x") == 0) {
            size_t j = i + 2u;
            while (j < dump.size() && isxdigit(static_cast<unsigned char>(dump[j])) != 0) {
                ++j;
            }
            const std::string hex = dump.substr(i, j - i);
            for (size_t k = 0u; k < ids.size(); ++k) {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "0x%llx",
                              static_cast<unsigned long long>(ids[k]));
                if (hex == std::string(buf)) {
                    out += "h" + std::to_string(k);
                    i = j;
                    replaced = true;
                    break;
                }
            }
        }
        if (!replaced) {
            out += dump[i];
            ++i;
        }
    }
    return out;
}

/// 夹具的句柄表（容器 + 子项 + 布局管理器，顺序固定 ⇒ 归一化序号稳定）。
std::vector<XgHandle> HandleTable(const Fixture& fx) {
    std::vector<XgHandle> ids;
    ids.push_back(fx.container);
    for (XgWidget w : fx.kids) {
        ids.push_back(w);
    }
    ids.push_back(fx.layout);
    return ids;
}

/* ── 判据实现 ─────────────────────────────────────────────────────────────── */

/// 跑一个用例并给出判据。
void RunCase(const CaseSpec& spec, Report* rep) {
    Fixture fx;
    XgStatus st = BuildFixture(spec.childCount, &fx);
    if (st != XG_OK) {
        rep->Add(spec.id, spec.desc, Verdict::Fail,
                 "夹具构造失败：" + std::string(XgStatus_Text(st)));
        return;
    }
    st = InstallConstraints(spec, &fx);
    if (st != XG_OK) {
        rep->Add(spec.id, spec.desc, Verdict::Fail,
                 "约束装配失败：" + std::string(XgStatus_Text(st)));
        DestroyFixture(&fx);
        return;
    }
    SolveOutcome outcome;
    (void)SolveAndCollect(&fx, &outcome);

    std::string detail = "求解=" + std::string(XgStatus_Text(outcome.status)) +
                         "（期望 " + std::string(XgStatus_Text(spec.expectStatus)) + "），未满足软约束 " +
                         std::to_string(outcome.unsatisfied) + "（期望 " +
                         std::to_string(spec.expectUnsatisfied) + "），耗时 " +
                         std::to_string(static_cast<int32_t>(outcome.millis * 1000.0)) + " µs";
    if (!outcome.geometry.empty()) {
        const XgRectF& g = outcome.geometry[0];
        detail += "，子1 几何=(" + std::to_string(static_cast<int32_t>(g.origin.x)) + "," +
                  std::to_string(static_cast<int32_t>(g.origin.y)) + ") " +
                  std::to_string(static_cast<int32_t>(g.size.width)) + "x" +
                  std::to_string(static_cast<int32_t>(g.size.height));
    }
    if (outcome.geometry.size() > 1) {
        const XgRectF& g = outcome.geometry[1];
        detail += "，子2 几何=(" + std::to_string(static_cast<int32_t>(g.origin.x)) + "," +
                  std::to_string(static_cast<int32_t>(g.origin.y)) + ") " +
                  std::to_string(static_cast<int32_t>(g.size.width)) + "x" +
                  std::to_string(static_cast<int32_t>(g.size.height));
    }

    bool ok = (outcome.status == spec.expectStatus);
    if (spec.expectUnsatisfied >= 0) {
        ok = ok && (outcome.unsatisfied == spec.expectUnsatisfied);
    }
    rep->Add(spec.id, spec.desc, ok ? Verdict::Pass : Verdict::Fail, detail);
    DestroyFixture(&fx);
}

/// 判据：约束表往返（Add → Ask 逐字段一致）。
void CheckConstraintRoundTrip(Report* rep) {
    Fixture fx;
    if (BuildFixture(2, &fx) != XG_OK) {
        rep->Add("CONSTRAINT_ROUNDTRIP", "约束表往返：Add 的约束能被 Ask 原样读回", Verdict::Fail,
                 "夹具构造失败");
        return;
    }
    const CaseSpec& spec = kCases[0];
    const XgStatus st = InstallConstraints(spec, &fx);
    int32_t count = 0;
    const XgStatus qst = XgConstraint_Ask(fx.container, nullptr, 0, &count);
    int32_t matched = 0;
    if (st == XG_OK && qst == XG_OK && count == spec.consCount) {
        std::vector<XgConstraint> list(static_cast<size_t>(count));
        if (XgConstraint_Ask(fx.container, list.data(), count, &count) == XG_OK) {
            for (int32_t i = 0; i < spec.consCount && i < count; ++i) {
                const ConstraintSpec& cs = spec.cons[i];
                const XgConstraint& c = list[static_cast<size_t>(i)];
                const XgHandle expectFrom = (cs.from == 0) ? fx.container
                                                           : fx.kids[static_cast<size_t>(cs.from - 1)];
                const XgHandle expectTo = (cs.to < 0) ? XG_HANDLE_NULL
                                                      : fx.kids[static_cast<size_t>(cs.to - 1)];
                if (c.from == expectFrom && c.to == expectTo && c.axis == cs.axis &&
                    c.fromEdge == cs.fromEdge && c.toEdge == cs.toEdge && c.kind == cs.kind &&
                    c.delta == cs.delta && c.strength == cs.strength) {
                    ++matched;
                }
            }
        }
    }
    const bool ok = (st == XG_OK) && (qst == XG_OK) && (matched == spec.consCount);
    rep->Add("CONSTRAINT_ROUNDTRIP", "约束表往返：Add 的约束能被 Ask 原样读回",
             ok ? Verdict::Pass : Verdict::Fail,
             "装入 " + std::to_string(spec.consCount) + " 条，Ask 读回 " + std::to_string(count) +
                 " 条，逐字段一致 " + std::to_string(matched) + " 条");
    DestroyFixture(&fx);
}

/// 判据：诊断转储逐字节可复现（快照可进黄金回归的前提）。
void CheckSnapshotDeterminism(Report* rep) {
    std::string first;
    std::string second;
    for (int pass = 0; pass < 2; ++pass) {
        Fixture fx;
        if (BuildFixture(2, &fx) != XG_OK) {
            rep->Add("SNAPSHOT_DETERMINISM", "约束图快照逐字节可复现（两次求解转储一致）",
                     Verdict::Fail, "夹具构造失败");
            return;
        }
        (void)InstallConstraints(kCases[0], &fx);
        SolveOutcome outcome;
        (void)SolveAndCollect(&fx, &outcome);
        const std::string normalized = NormalizeDump(outcome.dump, HandleTable(fx));
        if (pass == 0) {
            first = normalized;
        } else {
            second = normalized;
        }
        DestroyFixture(&fx);
    }
    const bool ok = (!first.empty()) && (first == second);
    rep->Add("SNAPSHOT_DETERMINISM", "约束图快照逐字节可复现（两次求解转储一致）",
             ok ? Verdict::Pass : Verdict::Fail,
             "归一化后转储长度 " + std::to_string(static_cast<int32_t>(first.size())) + " / " +
                 std::to_string(static_cast<int32_t>(second.size())) + " 字节，" +
                 (ok ? "逐字节一致（句柄已归一化为 h0/h1/…）" : "**不一致**"));
}

/// 判据：环的诊断文本必须**指明**存在环（Layout.h 的契约："诊断中给出环上的控件路径"）。
void CheckCycleDiagnostic(Report* rep) {
    Fixture fx;
    if (BuildFixture(2, &fx) != XG_OK) {
        rep->Add("CYCLE_DIAGNOSTIC", "成环时诊断文本必须指明环的存在与环上控件", Verdict::Fail,
                 "夹具构造失败");
        return;
    }
    (void)InstallConstraints(kCases[2], &fx);
    SolveOutcome outcome;
    (void)SolveAndCollect(&fx, &outcome);
    const bool mentionsCycle = (outcome.dump.find("cycle") != std::string::npos) ||
                                (outcome.dump.find("环") != std::string::npos);
    rep->Add("CYCLE_DIAGNOSTIC", "成环时诊断文本必须指明环的存在与环上控件",
             mentionsCycle ? Verdict::Pass : Verdict::Fail,
             "求解=" + std::string(XgStatus_Text(outcome.status)) + "，转储 " +
                 std::to_string(static_cast<int32_t>(outcome.dump.size())) + " 字节，"+
                 (mentionsCycle ? "含环的指认" : "**未指明环**（转储只列约束，不含环路径）"));
    DestroyFixture(&fx);
}

/// 轨迹判据的**纯判定口径**（负例直接打它 ⇒ 负例非空转）。
///
/// @param[in] st    `XgLayout_AskTrace` 的返回码。
/// @param[in] trace 轨迹内容（st 非 XG_OK 时无意义）。
/// @return 判据结论。
/// @note **导出不可用（st != XG_OK）或计数为 0 ⇒ 判 FAIL**，绝不判 PASS：
///   "跑了一圈但没拿到轨迹"不是通过，是**没测到**。
Verdict JudgeTrace(XgStatus st, const XgLayoutTrace& trace) {
    if (st != XG_OK) {
        return Verdict::Fail;
    }
    if (trace.variableCount <= 0 || trace.propagationSteps <= 0) {
        return Verdict::Fail;
    }
    return Verdict::Pass;
}

/// 判据：求解器必须暴露迭代轨迹（08 篇 §3.4 的可解释性）。
///
/// **口径**：判据里的"迭代次数"对应 `variableCount`（参与求解的变量数）、"传播步数"
/// 对应 `propagationSteps`（传播中被确定的变量数）——**实现是一趟传播、没有多轮
/// 迭代**（公共头 XgLayoutTrace 的 @note 与 08 篇 §3.4 一致）。
///
/// **实测**：真调 `XgLayout_AskTrace`；导出**存在但不可用**（返回非 XG_OK）或**计数
/// 为 0** ⇒ 判 **FAIL** 并**点名具体缺失的导出**（既不判 PASS，也不留 UNVERIFIED）。
/// 导出**整个缺失** ⇒ 本台直接引用该符号 ⇒ **链接失败** ⇒ 巡检跑不起来（红）。
void CheckIterationTrace(Report* rep) {
    const char* kDesc = "求解器暴露迭代轨迹（迭代次数 / 传播步数）";
    Fixture fx;
    if (BuildFixture(2, &fx) != XG_OK) {
        rep->Add("ITERATION_TRACE", kDesc, Verdict::Fail, "夹具构造失败");
        return;
    }
    (void)InstallConstraints(kCases[0], &fx);  /* LINEAR：一条硬约束链 */
    SolveOutcome outcome;
    (void)SolveAndCollect(&fx, &outcome);

    XgLayoutTrace trace;
    std::memset(&trace, 0, sizeof(trace));
    const XgStatus st = XgLayout_AskTrace(fx.layout, &trace);
    const Verdict verdict = JudgeTrace(st, trace);
    std::string detail;
    if (st != XG_OK) {
        detail = "公共面缺少可用的「单次求解传播轨迹」导出 **XgLayout_AskTrace**"
                 "（调用返回 " + std::string(XgStatus_Text(st)) + "）⇒ 轨迹不可读";
    } else if (verdict != Verdict::Pass) {
        detail = "**XgLayout_AskTrace** 返回的轨迹为空（variableCount=" +
                 std::to_string(trace.variableCount) + "，propagationSteps=" +
                 std::to_string(trace.propagationSteps) + "）⇒ 导出在而不可用";
    } else {
        detail = "XgLayout_AskTrace 实测：变量数 " + std::to_string(trace.variableCount) +
                 "，传播步数 " + std::to_string(trace.propagationSteps) +
                 "，被放弃的软约束 " + std::to_string(trace.droppedSoftCount) +
                 "（实现是一趟传播、无多轮迭代 ⇒ 迭代次数对应变量数）";
    }
    rep->Add("ITERATION_TRACE", kDesc, verdict, detail);
    DestroyFixture(&fx);
}

/* ── 深度基准（深度 1000 / 10000 的求解时间） ─────────────────────────────── */

/// 造一条深度为 N 的约束链并计时求解。
///
/// @param[in]  depth 链长（子控件数）。
/// @param[out] out   求解结果。
/// @return XG_OK 成功。
XgStatus SolveDeepChain(int32_t depth, SolveOutcome* out) {
    Fixture fx;
    XgStatus st = BuildFixture(depth, &fx);
    if (st != XG_OK) {
        return st;
    }
    /* 链式约束：子 i 贴在子 i-1 之后（i 从 2 起） */
    for (int32_t i = 1; i < depth; ++i) {
        XgConstraint c;
        std::memset(&c, 0, sizeof(c));
        c.from = fx.kids[static_cast<size_t>(i)];
        c.to = fx.kids[static_cast<size_t>(i - 1)];
        c.axis = XG_AXIS_H;
        c.fromEdge = XG_EDGE_START;
        c.toEdge = XG_EDGE_END;
        c.kind = XG_CONSTRAINT_ADD;
        c.delta = 0.0f;
        c.ratio = 0.0f;
        c.strength = 1.0f;
        c.flags = XG_CONSTRAINT_FLAG_SOLVE;
        st = XgConstraint_Add(fx.container, &c);
        if (st != XG_OK) {
            DestroyFixture(&fx);
            return st;
        }
    }
    XgRectF rect;
    std::memset(&rect, 0, sizeof(rect));
    rect.size.width = 100000.0f;
    rect.size.height = 100.0f;
    (void)XgLayout_Arrange(fx.layout, fx.container, &rect);
    const int64_t t0 = NowMicros();
    out->status = XgLayout_Solve(fx.layout, fx.container, &out->unsatisfied);
    const int64_t t1 = NowMicros();
    out->millis = static_cast<double>(t1 - t0) / 1000.0;
    DestroyFixture(&fx);
    return XG_OK;
}

/// 判据：深度 1000 / 10000 的求解时间（进基准集的数据）。
void CheckDeepSolveTiming(Report* rep) {
    static const int32_t kDepths[] = {1000, 10000};
    for (int32_t d = 0; d < 2; ++d) {
        SolveOutcome outcome;
        const XgStatus st = SolveDeepChain(kDepths[d], &outcome);
        const std::string id = "SOLVE_TIME_DEPTH_" + std::to_string(kDepths[d]);
        if (st != XG_OK) {
            rep->Add(id, "深度约束链的求解时间进性能基准集", Verdict::Fail,
                     "构造失败：" + std::string(XgStatus_Text(st)));
            continue;
        }
        const bool ok = (outcome.status == XG_OK);
        rep->Add(id, "深度约束链的求解时间进性能基准集", ok ? Verdict::Pass : Verdict::Fail,
                 "深度 " + std::to_string(kDepths[d]) + "，求解=" +
                     std::string(XgStatus_Text(outcome.status)) + "，耗时 " +
                     std::to_string(static_cast<int32_t>(outcome.millis * 1000.0)) + " µs（" +
                     std::to_string(static_cast<int32_t>(outcome.millis * 100.0)) + " 厘秒）");
    }
}

/* ── 报告输出 ─────────────────────────────────────────────────────────────── */

/// 把判据表写成文本。
std::string FormatReport(const Report& rep) {
    std::string text;
    int32_t pass = 0;
    int32_t fail = 0;
    int32_t unverified = 0;
    rep.Count(&pass, &fail, &unverified);
    for (const Criterion& c : rep.items) {
        text += "[layoutlab] ";
        text += c.id;
        text += " verdict=";
        text += VerdictText(c.verdict);
        text += " :: ";
        text += c.desc;
        text += " :: ";
        text += c.detail;
        text += "\n";
    }
    text += "[layoutlab] SUMMARY pass=" + std::to_string(pass) + " fail=" + std::to_string(fail) +
            " unverified=" + std::to_string(unverified) + "\n";
    return text;
}

/// 写文件。
bool WriteTextFile(const char* path, const std::string& text) {
    std::FILE* fp = std::fopen(path, "wb");
    if (fp == nullptr) {
        return false;
    }
    const size_t written = std::fwrite(text.data(), 1, text.size(), fp);
    std::fclose(fp);
    return written == text.size();
}

/// 快照文本（约束集 + 求解结果转储）：**约束表达是稳定契约**。
std::string BuildSnapshot() {
    std::string text;
    for (int32_t i = 0; i < CaseCount(); ++i) {
        const CaseSpec& spec = kCases[i];
        text += "case " + std::string(spec.id) + "\n";
        text += SerializeSpec(spec);
        Fixture fx;
        if (BuildFixture(spec.childCount, &fx) != XG_OK) {
            text += "  <fixture failed>\n";
            continue;
        }
        (void)InstallConstraints(spec, &fx);
        SolveOutcome outcome;
        (void)SolveAndCollect(&fx, &outcome);
        text += "  status=" + std::string(XgStatus_Text(outcome.status)) +
                " unsatisfied=" + std::to_string(outcome.unsatisfied) + "\n";
        text += NormalizeDump(outcome.dump, HandleTable(fx));
        DestroyFixture(&fx);
    }
    return text;
}

/// 自检（负例必须非空转）。
///
/// @return 0 全部通过；非 0 失败。
int RunSelfTest() {
    int32_t checks = 0;
    int32_t failures = 0;
    Report rep;
    for (int32_t i = 0; i < CaseCount(); ++i) {
        RunCase(*CaseAt(i), &rep);
    }
    CheckConstraintRoundTrip(&rep);
    CheckSnapshotDeterminism(&rep);
    CheckCycleDiagnostic(&rep);
    CheckIterationTrace(&rep);
    CheckDeepSolveTiming(&rep);

    const char* const kGoodIds[] = {"LINEAR", "SOFT_CONFLICT", "CYCLE", "INFEASIBLE",
                                    "CONSTRAINT_ROUNDTRIP", "SNAPSHOT_DETERMINISM",
                                    "ITERATION_TRACE"};
    for (const char* id : kGoodIds) {
        ++checks;
        const Verdict v = FindVerdict(rep, id);
        if (v != Verdict::Pass) {
            ++failures;
            std::fprintf(stderr, "[layoutlab][selftest] 正例判据 %s = %s（期望 PASS）\n", id,
                         VerdictText(v));
        }
    }

    /* 负例 1：把线性用例的期望状态改成"成环" ⇒ 判据必须 FAIL */
    CaseSpec broken = kCases[0];
    broken.expectStatus = XG_LAYOUT_CYCLE;
    Report neg1;
    RunCase(broken, &neg1);
    ++checks;
    if (FindVerdict(neg1, "LINEAR") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[layoutlab][selftest] 负例1（期望状态不符）未被查出\n");
    }

    /* 负例 2：把未满足软约束数期望改成 0 ⇒ SOFT_CONFLICT 必须 FAIL */
    CaseSpec broken2 = kCases[1];
    broken2.expectUnsatisfied = 0;
    Report neg2;
    RunCase(broken2, &neg2);
    ++checks;
    if (FindVerdict(neg2, "SOFT_CONFLICT") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[layoutlab][selftest] 负例2（未满足数不符）未被查出\n");
    }

    /* 负例 3：轨迹判据的判定口径——导出**不可用**（st != XG_OK）或计数**为 0**
     * 时**不得判 PASS**。
     * ⚠ 这条负例直接打判定函数（JudgeTrace）⇒ **不是空转断言**：把口径改成
     *   "无条件 PASS"或"不可用也放行"，本条立刻失败。 */
    ++checks;
    XgLayoutTrace zeroTrace;
    std::memset(&zeroTrace, 0, sizeof(zeroTrace));
    XgLayoutTrace liveTrace;
    std::memset(&liveTrace, 0, sizeof(liveTrace));
    liveTrace.variableCount = 6;
    liveTrace.propagationSteps = 2;
    if (JudgeTrace(XG_UNSUPPORTED, zeroTrace) != Verdict::Fail
        || JudgeTrace(XG_OK, zeroTrace) != Verdict::Fail
        || JudgeTrace(XG_OK, liveTrace) != Verdict::Pass) {
        ++failures;
        std::fprintf(stderr,
                     "[layoutlab][selftest] 负例3（轨迹判据口径）判定不对："
                     "导出不可用 / 计数为 0 时必须判 FAIL\n");
    }

    std::fprintf(stdout, "[layoutlab][selftest] checks=%d failures=%d\n", checks, failures);
    return (failures == 0) ? 0 : 1;
}

}  // namespace layoutlab

/* ── 入口 ─────────────────────────────────────────────────────────────────── */

int main(int argc, char** argv) {
    const char* outPath = nullptr;
    const char* snapshotPath = nullptr;
    bool selftest = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--out=", 6) == 0) {
            outPath = argv[i] + 6;
        } else if (std::strncmp(argv[i], "--snapshot=", 11) == 0) {
            snapshotPath = argv[i] + 11;
        } else if (std::strcmp(argv[i], "--selftest") == 0) {
            selftest = true;
        } else {
            std::fprintf(stderr,
                         "用法: %s [--out=<报告文件>] [--snapshot=<快照文件>] [--selftest]\n",
                         argv[0]);
            return 2;
        }
    }
    if (selftest) {
        return layoutlab::RunSelfTest();
    }

    layoutlab::Report rep;
    for (int32_t i = 0; i < layoutlab::CaseCount(); ++i) {
        layoutlab::RunCase(*layoutlab::CaseAt(i), &rep);
    }
    layoutlab::CheckConstraintRoundTrip(&rep);
    layoutlab::CheckSnapshotDeterminism(&rep);
    layoutlab::CheckCycleDiagnostic(&rep);
    layoutlab::CheckIterationTrace(&rep);
    layoutlab::CheckDeepSolveTiming(&rep);

    const std::string text = layoutlab::FormatReport(rep);
    std::fputs(text.c_str(), stdout);
    if (outPath != nullptr) {
        if (!layoutlab::WriteTextFile(outPath, text)) {
            std::fprintf(stderr, "[layoutlab] 报告写盘失败：%s\n", outPath);
            return 2;
        }
    }
    if (snapshotPath != nullptr) {
        const std::string snapshot = layoutlab::BuildSnapshot();
        if (!layoutlab::WriteTextFile(snapshotPath, snapshot)) {
            std::fprintf(stderr, "[layoutlab] 快照写盘失败：%s\n", snapshotPath);
            return 2;
        }
        std::fprintf(stdout, "[layoutlab] 快照已写出：%s（%zu 字节）\n", snapshotPath,
                     snapshot.size());
    }
    (void)XgWidget_Shutdown();
    int32_t pass = 0;
    int32_t fail = 0;
    int32_t unverified = 0;
    rep.Count(&pass, &fail, &unverified);
    if (fail > 0) {
        return 1;
    }
    if (unverified > 0) {
        return 2;
    }
    return 0;
}
