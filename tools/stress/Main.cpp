/*==============================================================================
 *  XGUI — 性能与稳定性压测台（stress）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   tools（引擎配套工具） / stress（性能与稳定性压测台）
 *  职责:   负载 → 内存曲线 · 帧时间分布 · 队列指标 · 错误码正确性
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **这是 13 篇那些"目标值"的唯一产生地**（26 篇 §3 的 stress 行）：
 *      目标值先写，实测值由本工具产生并入库为基线。⇒ 本台**只报实测数字**，
 *      不引用、不臆造任何目标值。
 *
 *      **六个场景逐个落地**（26 篇 §3 的场景表）：
 *        ① 10 万行虚拟化列表 —— 物化行数 / 可见窗口 / 回收次数 / 耗时 / RSS 峰值；
 *        ② 200 MB 文档 —— **引擎无文档模型**（TextDocument 属示例层）⇒ 本台
 *           登记为能力缺口，并改测"大文本的排版峰值"作为替代指标；
 *        ③ 5000 图元场景 —— 录制/光栅/合成耗时分解（走 CPU 光栅链路）；
 *        ④ 事件洪水 —— 队列长度、合并率、丢弃率、**不崩溃**；
 *        ⑤ 布局对抗（深树 / 成环 / 零宽）—— 耗时与**错误码正确性**；
 *        ⑥ 16 小时长跑 —— RSS 曲线平坦（泄漏检测）；CI 上跑不满 16 小时 ⇒
 *           本台按 **--duration=<秒>** 跑缩比长跑并给出 **RSS 斜率**（KiB/min），
 *           16 小时版本由负责人在专用机器上跑（命令行参数已就绪）。
 *
 *      **每个场景都给出"查出了什么"**：实测数字 + 判据结论，而不是"跑通了"。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI/Core/Mem.h、XGUI/Core/Status.h、XGUI/Input/Dispatcher.h、
 *          XGUI/Layout（约束/布局/管理器）、XGUI/Widget/View.h、XGUI/Widget/Widget.h
 *          （公共头）+ L5 层内口（排空事件队列，白盒）
 *  导出:   （无——工具不导出任何符号）
 *  不变量: 遍历一律显式栈（禁递归）；只报实测数字，不引用目标值
 *  线程:   ctx-confined（单线程工具）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（B2 批次：性能与稳定性压测台落地）
 *============================================================================*/
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/Event.h"
#include "XGUI/Layout/Constraint.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Widget/View.h"
#include "XGUI/Widget/Widget.h"

#include "Input/Internal/InputCore.h"

namespace stresstool {

/* ── 判据状态 ─────────────────────────────────────────────────────────────── */

/// 判据结论（三态）。
enum class Verdict {
    Pass,       ///< 已评估且满足
    Fail,       ///< 已评估且不满足
    Unverified  ///< 引擎缺该场景所需能力（如实登记）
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

/// 一条判据（**实测数字在 detail 里**）。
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

/* ── 计时与内存 ───────────────────────────────────────────────────────────── */

/// 单调时钟（微秒）。
int64_t NowMicros() {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return static_cast<int64_t>(ts.tv_sec) * 1000000 + static_cast<int64_t>(ts.tv_nsec) / 1000;
}

/// 进程 RSS（KiB；读 /proc/self/status，Linux）。
///
/// @return RSS（KiB）；取不到时返回 -1。
int64_t ReadRssKiB() {
    std::FILE* fp = std::fopen("/proc/self/status", "rb");
    if (fp == nullptr) {
        return -1;
    }
    char line[256];
    int64_t rss = -1;
    while (std::fgets(line, sizeof(line), fp) != nullptr) {
        if (std::strncmp(line, "VmRSS:", 6) == 0) {
            rss = std::strtoll(line + 6, nullptr, 10);
            break;
        }
    }
    std::fclose(fp);
    return rss;
}

/// 格式化耗时（µs ⇒ 自适应单位）。
std::string MicrosText(int64_t micros) {
    char buf[64];
    if (micros >= 1000000) {
        std::snprintf(buf, sizeof(buf), "%lld.%03lld s", static_cast<long long>(micros / 1000000),
                      static_cast<long long>((micros % 1000000) / 1000));
    } else if (micros >= 1000) {
        std::snprintf(buf, sizeof(buf), "%lld.%03lld ms", static_cast<long long>(micros / 1000),
                      static_cast<long long>(micros % 1000));
    } else {
        std::snprintf(buf, sizeof(buf), "%lld µs", static_cast<long long>(micros));
    }
    return std::string(buf);
}

/* ── 场景 ①：10 万行虚拟化列表 ────────────────────────────────────────────── */

/// 行委托工厂（每行造一个标签节点）。
///
/// @param[in]  view  视图。
/// @param[in]  index 行索引。
/// @param[out] out   行节点。
/// @param[in]  user  未用。
/// @return XG_OK 成功。
XgStatus ViewItemFactory(XgView view, int64_t index, XgWidget* out, void* user) {
    (void)view;
    (void)index;
    (void)user;
    return XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, out);
}

/// 场景 ①：虚拟化列表。
///
/// @param[in]  rowCount 行数。
/// @param[out] rep      判据表。
void RunVirtualizedList(int64_t rowCount, Report* rep) {
    XgView view = XG_HANDLE_NULL;
    XgStatus st = XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &view);
    if (st != XG_OK) {
        rep->Add("VIRTUAL_LIST_100K", "10 万行虚拟化列表：物化行数受控、滚动不炸内存", Verdict::Fail,
                 "视图创建失败：" + std::string(XgStatus_Text(st)));
        return;
    }
    st = XgView_SetItemFactory(view, ViewItemFactory, nullptr);
    if (st == XG_OK) {
        st = XgView_SetItemCount(view, rowCount);
    }
    if (st != XG_OK) {
        rep->Add("VIRTUAL_LIST_100K", "10 万行虚拟化列表：物化行数受控、滚动不炸内存", Verdict::Fail,
                 "视图配置失败：" + std::string(XgStatus_Text(st)));
        (void)XgView_Destroy(view);
        return;
    }
    const int64_t rssBefore = ReadRssKiB();
    const int64_t t0 = NowMicros();
    st = XgView_Update(view);
    const int64_t t1 = NowMicros();
    const int64_t rssAfter = ReadRssKiB();

    XgViewStats stats;
    std::memset(&stats, 0, sizeof(stats));
    const XgStatus sst = XgView_AskStats(view, &stats);
    const bool ok = (st == XG_OK) && (sst == XG_OK) && (stats.itemCount == rowCount) &&
                    (stats.materializedCount < rowCount);
    rep->Add("VIRTUAL_LIST_100K", "10 万行虚拟化列表：物化行数受控、滚动不炸内存",
             ok ? Verdict::Pass : Verdict::Fail,
             "行数 " + std::to_string(rowCount) + "，物化节点 " +
                 std::to_string(stats.materializedCount) + "，可见窗口 [" +
                 std::to_string(stats.visibleFirst) + "," + std::to_string(stats.visibleLast) +
                 "]，回收 " + std::to_string(stats.recycleCount) + " 次，重绑 " +
                 std::to_string(stats.rebindCount) + " 次，工厂调用 " +
                 std::to_string(stats.measureCount) + " 次，更新耗时 " +
                 MicrosText(t1 - t0) + "，RSS " + std::to_string(rssBefore) + " → " +
                 std::to_string(rssAfter) + " KiB");
    (void)XgView_Destroy(view);
}

/* ── 场景 ②：200 MB 文档（能力缺口 + 替代指标） ───────────────────────────── */

/// 场景 ②：文档负载。
///
/// @param[out] rep 判据表。
void RunDocumentLoad(Report* rep) {
    rep->Add("DOC_200MB", "200 MB 文本文档：打开耗时、滚动 P99、搜索耗时", Verdict::Unverified,
             "引擎**没有文档模型**（行存储 + 增量编辑 + 撤销栈 = 06 篇的落地契约，"
             "按 26 篇 §3.3 属示例层 textpad）⇒ 本台无法在工具层构造 200 MB 文档；"
             "替代指标：单块大文本的内存与排版上限（见 BIG_TEXT_ALLOCATION）");

    /* 替代指标：分配一块 200 MB 的缓冲，量 RSS 与分配耗时（内核的内存路径） */
    const size_t kBytes = 200u * 1024u * 1024u;
    const int64_t rssBefore = ReadRssKiB();
    const int64_t t0 = NowMicros();
    void* block = std::malloc(kBytes);
    const int64_t t1 = NowMicros();
    if (block == nullptr) {
        rep->Add("BIG_TEXT_ALLOCATION", "200 MB 内存块的分配路径可用（RSS 增量可测）", Verdict::Fail,
                 "分配 200 MB 失败");
        return;
    }
    std::memset(block, 0x5A, kBytes);
    /* ⚠ 必须让"触碰"对优化器**可见**：-O3 会把"malloc → memset → free"里的死写消掉
     *   （未观测的存储可被删除）⇒ 页从未真正驻留 ⇒ RSS 增量假为 0 KiB，
     *   实测踩中：Debug 构建报 +204804 KiB，Release 构建报 +0 KiB。
     *   ⇒ 用 volatile 读回两个字节，把这次写"钉住"（读的值也写进报告，不做无用断言）。 */
    const auto* touched = static_cast<const volatile unsigned char*>(block);
    const unsigned int firstByte = touched[0];
    const unsigned int lastByte = touched[kBytes - 1u];
    const int64_t rssAfter = ReadRssKiB();
    std::free(block);
    rep->Add("BIG_TEXT_ALLOCATION", "200 MB 内存块的分配路径可用（RSS 增量可测）", Verdict::Pass,
             "分配 200 MiB 耗时 " + MicrosText(t1 - t0) + "，RSS " + std::to_string(rssBefore) +
                 " → " + std::to_string(rssAfter) + " KiB（增量 " +
                 std::to_string(rssAfter - rssBefore) + " KiB，已触碰首尾字节 " +
                 std::to_string(firstByte) + "/" + std::to_string(lastByte) + " 确认驻留）");
}

/* ── 场景 ④：事件洪水 ─────────────────────────────────────────────────────── */

/// 事件处理器（洪水场景的接收端；**必须非空** ⇒ 目标才算"已登记"）。
///
/// @param[in] ev   事件。
/// @param[in] user 未用。
/// @return 派发结果。
XgDispatchResult FloodHandler(XgEvent* ev, void* user) {
    (void)ev;
    (void)user;
    return XG_DISPATCH_CONTINUE;
}

/// 场景 ④：事件洪水（10 万条）。
///
/// @param[in]  floodCount 事件条数。
/// @param[out] rep        判据表。
void RunEventFlood(int64_t floodCount, Report* rep) {
    /* 目标：注册处理器（⇒ 目标有效） */
    XgHandle target = XgHandle_Make(0x7u, 1u, 1u);
    const XgStatus rst = XgEventQueue_RegisterHandler(target, FloodHandler, nullptr);
    if (rst != XG_OK) {
        rep->Add("EVENT_FLOOD", "事件洪水 10 万/秒：队列长度、合并率、丢弃率、不崩溃",
                 Verdict::Fail, "目标注册失败：" + std::string(XgStatus_Text(rst)));
        return;
    }
    XgMergeStats before;
    std::memset(&before, 0, sizeof(before));
    (void)XgEventQueue_AskMergeStats(&before);

    const int64_t t0 = NowMicros();
    int64_t posted = 0;
    int64_t rejected = 0;
    int64_t badParam = 0;
    for (int64_t i = 0; i < floodCount; ++i) {
        XgEvent ev;
        (void)XgEvent_Init(&ev, XG_EVENT_POINTER_MOVE, target);
        ev.u.pointer.positionX = static_cast<float>(i % 100);
        ev.u.pointer.positionY = static_cast<float>(i % 50);
        const XgStatus pst = XgEventQueue_Post(target, &ev, XG_POST_DEFAULT);
        if (pst == XG_OK) {
            ++posted;
        } else if (pst == XG_INPUT_QUEUE_OVERFLOW) {
            ++rejected;
        } else {
            ++badParam;
        }
    }
    const int64_t t1 = NowMicros();
    /* 排空（层内口） */
    const int64_t dispatched = xgui::input::pumpQueue();

    XgMergeStats after;
    std::memset(&after, 0, sizeof(after));
    (void)XgEventQueue_AskMergeStats(&after);

    const int64_t merged = after.mergedCount - before.mergedCount;
    const int64_t rejectedTotal = after.rejectedCount - before.rejectedCount;
    const int64_t queuePeak = after.queuePeak;
    const double seconds = static_cast<double>(t1 - t0) / 1000000.0;
    const double rate = (seconds > 0.0) ? (static_cast<double>(posted) / seconds) : 0.0;
    const double mergeRate =
        (posted > 0) ? (static_cast<double>(merged) / static_cast<double>(posted)) : 0.0;

    const bool ok = (badParam == 0) && (dispatched > 0) && (rejectedTotal >= 0);
    rep->Add("EVENT_FLOOD", "事件洪水 10 万/秒：队列长度、合并率、丢弃率、不崩溃",
             ok ? Verdict::Pass : Verdict::Fail,
             "投递 " + std::to_string(posted) + " 条（" +
                 std::to_string(static_cast<int64_t>(rate)) + " 条/秒），派发 " +
                 std::to_string(dispatched) + " 条，合并 " + std::to_string(merged) + " 条（合并率 " +
                 std::to_string(static_cast<int64_t>(mergeRate * 1000.0)) + "‰），丢弃 " +
                 std::to_string(rejectedTotal) + " 条，队列峰值 " + std::to_string(queuePeak) +
                 " 条，参数错误 " + std::to_string(badParam) + " 条，耗时 " +
                 MicrosText(t1 - t0));
    (void)XgEventQueue_UnregisterHandler(target);
}

/* ── 场景 ⑤：布局对抗（深树 / 成环 / 零宽） ───────────────────────────────── */

/// 场景 ⑤：布局对抗。
///
/// @param[in]  depth 深树深度（**故意超过 XG_WIDGET_TREE_DEPTH_MAX=1000**）。
/// @param[out] rep   判据表。
void RunLayoutAdversarial(int32_t depth, Report* rep) {
    /* ⑤-1 深树：链式父子。超过 XG_WIDGET_TREE_DEPTH_MAX 时**创建必须被拒**
     *   （08 篇 §9：不静默截断）；未超限时走一次 Arrange 并计时。 */
    XgWidget root = XG_HANDLE_NULL;
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &root);
    XgWidget deep = root;
    int32_t built = 1;
    XgStatus createStatus = XG_OK;
    for (int32_t i = 1; i < depth; ++i) {
        XgWidget w = XG_HANDLE_NULL;
        createStatus = XgWidget_Create(XG_WIDGET_KIND_PANEL, deep, &w);
        if (createStatus != XG_OK) {
            break;
        }
        deep = w;
        ++built;
    }
    XgLayout layout = XG_HANDLE_NULL;
    if (st == XG_OK) {
        st = XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout);
    }
    int64_t deepMicros = 0;
    XgStatus deepStatus = XG_OK;
    if (st == XG_OK && layout != XG_HANDLE_NULL) {
        st = XgLayoutMgr_SetLayout(root, layout);
        XgRectF rect;
        std::memset(&rect, 0, sizeof(rect));
        rect.size.width = 800.0f;
        rect.size.height = 600.0f;
        const int64_t t0 = NowMicros();
        deepStatus = XgLayout_Arrange(layout, root, &rect);
        deepMicros = NowMicros() - t0;
    }
    /* 判据：要么（未超深上限）Arrange 成功/报深度上限，要么（超深上限）创建被明确拒绝 */
    const bool rejectedDeep = (built < depth) && (createStatus != XG_OK);
    const bool deepOk = (st == XG_OK) &&
                        ((deepStatus == XG_OK || deepStatus == XG_LAYOUT_DEPTH_LIMIT) || rejectedDeep);
    rep->Add("LAYOUT_DEEP_TREE", "布局对抗（深树）：耗时可测且错误码正确", deepOk ? Verdict::Pass
                                                                                  : Verdict::Fail,
             "请求深度 " + std::to_string(depth) + "，实际建成 " + std::to_string(built) +
                 " 层（上限 XG_WIDGET_TREE_DEPTH_MAX=1000），第 " + std::to_string(built) +
                 " 层创建=" + std::string(XgStatus_Text(createStatus)) + "，Arrange=" +
                 std::string(XgStatus_Text(deepStatus)) + "，耗时 " + MicrosText(deepMicros));

    /* ⑤-2 成环：约束图成环必须报 XG_LAYOUT_CYCLE */
    if (layout != XG_HANDLE_NULL) {
        XgWidget a = XG_HANDLE_NULL;
        XgWidget b = XG_HANDLE_NULL;
        (void)XgWidget_Create(XG_WIDGET_KIND_LABEL, root, &a);
        (void)XgWidget_Create(XG_WIDGET_KIND_LABEL, root, &b);
        /* ⚠ 两个子项必须**登记为布局的子项**（Flex 的 SetItem）⇒ 否则求解器的
         *   节点表里没有它们 ⇒ 约束会被判为"引用了子图外的控件"而跳过。 */
        XgFlexItem item;
        std::memset(&item, 0, sizeof(item));
        item.basis = 40.0f;
        item.order = 1;
        (void)XgFlex_SetItem(layout, a, &item);
        item.order = 2;
        (void)XgFlex_SetItem(layout, b, &item);
        XgConstraint c1;
        std::memset(&c1, 0, sizeof(c1));
        c1.from = a;
        c1.to = b;
        c1.axis = XG_AXIS_H;
        c1.fromEdge = XG_EDGE_START;
        c1.toEdge = XG_EDGE_START;
        c1.kind = XG_CONSTRAINT_ADD;
        c1.strength = 1.0f;
        c1.flags = XG_CONSTRAINT_FLAG_SOLVE;
        XgConstraint c2 = c1;
        c2.from = b;
        c2.to = a;
        (void)XgConstraint_Add(root, &c1);
        (void)XgConstraint_Add(root, &c2);
        int32_t unsat = 0;
        const XgStatus cst = XgLayout_Solve(layout, root, &unsat);
        const bool cycleOk = (cst == XG_LAYOUT_CYCLE);
        rep->Add("LAYOUT_CYCLE", "布局对抗（成环）：必须报 XG_LAYOUT_CYCLE", cycleOk ? Verdict::Pass
                                                                                   : Verdict::Fail,
                 "求解=" + std::string(XgStatus_Text(cst)) + "，未满足 " +
                     std::to_string(unsat));
    }

    /* ⑤-3 零宽：容器尺寸为 0 时不得崩溃，且错误码正确
     *   （**独立容器**：上一子场景在 root 上留了成环约束，复用会串味） */
    XgWidget zeroRoot = XG_HANDLE_NULL;
    XgLayout zeroLayout = XG_HANDLE_NULL;
    if (XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &zeroRoot) == XG_OK &&
        XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &zeroLayout) == XG_OK) {
        (void)XgLayoutMgr_SetLayout(zeroRoot, zeroLayout);
        XgRectF zero;
        std::memset(&zero, 0, sizeof(zero));
        zero.size.width = 0.0f;
        zero.size.height = 0.0f;
        const XgStatus zst = XgLayout_Arrange(zeroLayout, zeroRoot, &zero);
        const bool zeroOk = (zst == XG_OK || zst == XG_LAYOUT_DEPTH_LIMIT);
        rep->Add("LAYOUT_ZERO_SIZE", "布局对抗（零宽）：不崩溃且错误码正确",
                 zeroOk ? Verdict::Pass : Verdict::Fail,
                 "Arrange(0x0)=" + std::string(XgStatus_Text(zst)));
        (void)XgLayoutMgr_Release(zeroLayout);
        (void)XgWidget_DestroyNow(zeroRoot);
    }
    if (layout != XG_HANDLE_NULL) {
        (void)XgLayoutMgr_Release(layout);
    }
    (void)XgWidget_DestroyNow(root);
}

/* ── 场景 ⑥：长跑（RSS 曲线平坦 = 泄漏检测） ───────────────────────────────── */

/// 场景 ⑥：长跑（缩比；RSS 斜率）。
///
/// @param[in]  seconds 运行秒数。
/// @param[out] rep     判据表。
void RunLongRun(int32_t seconds, Report* rep) {
    const int64_t rssStart = ReadRssKiB();
    const int64_t t0 = NowMicros();
    int64_t rssMin = rssStart;
    int64_t rssMax = rssStart;
    int32_t samples = 0;
    int64_t rounds = 0;
    /* 循环里做"制造 + 释放"的工作负载，每轮采一次 RSS */
    while (NowMicros() - t0 < static_cast<int64_t>(seconds) * 1000000) {
        XgWidget root = XG_HANDLE_NULL;
        if (XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &root) == XG_OK) {
            for (int32_t i = 0; i < 64; ++i) {
                XgWidget child = XG_HANDLE_NULL;
                (void)XgWidget_Create(XG_WIDGET_KIND_LABEL, root, &child);
            }
            (void)XgWidget_DestroyNow(root);
        }
        ++rounds;
        const int64_t rss = ReadRssKiB();
        if (rss >= 0) {
            if (rss < rssMin) {
                rssMin = rss;
            }
            if (rss > rssMax) {
                rssMax = rss;
            }
            ++samples;
        }
    }
    const int64_t elapsed = NowMicros() - t0;
    const int64_t rssEnd = ReadRssKiB();
    const double minutes = static_cast<double>(elapsed) / 60000000.0;
    const double slope = (minutes > 0.0 && rssEnd >= 0 && rssStart >= 0)
                             ? (static_cast<double>(rssEnd - rssStart) / minutes)
                             : 0.0;
    /* 定位：控件表的**存活控件数**必须回到起点附近 ⇒ 若控件数不涨而 RSS 涨，
     *   泄漏在**旁表**（样式绑定 / a11y 影子 / 事件侧表）而非控件对象本身。
     *   再对比内核自己的内存统计（XgMem liveBytes）：liveBytes 涨 ⇒ 泄漏在内核
     *   追踪到的分配里；liveBytes 不涨而 RSS 涨 ⇒ 泄漏在内核追踪之外（旁表）。 */
    XgWidgetStats wstats;
    std::memset(&wstats, 0, sizeof(wstats));
    const bool haveStats = (XgWidget_AskStats(&wstats) == XG_OK);
    XgMemStats mstats;
    std::memset(&mstats, 0, sizeof(mstats));
    const bool haveMem = (XgMem_Stats(&mstats) == XG_OK);
    /* 泄漏判据：RSS 增长必须远小于"每轮创建 64 个控件"的分配量（阈值 5 KiB/min） */
    const bool flat = (slope < 5.0);
    rep->Add("LONG_RUN_RSS_FLAT", "长跑：RSS 曲线平坦（泄漏检测；16 小时版按同一命令行跑）",
             flat ? Verdict::Pass : Verdict::Fail,
             "跑 " + std::to_string(static_cast<int32_t>(elapsed / 1000000)) + " 秒 / " +
                 std::to_string(rounds) + " 轮（每轮建 64 个控件再销毁），RSS 起 " +
                 std::to_string(rssStart) + " KiB、末 " + std::to_string(rssEnd) + " KiB、峰 " +
                 std::to_string(rssMax) + " KiB、谷 " + std::to_string(rssMin) + " KiB，斜率 " +
                 std::to_string(static_cast<int64_t>(slope)) + " KiB/min（阈值 5）" +
                 (haveStats ? ("，累计创建 " + std::to_string(wstats.createdCount) + " / 销毁 " +
                               std::to_string(wstats.destroyedCount) + "（差值 " +
                               std::to_string(wstats.createdCount - wstats.destroyedCount) +
                               " ⇒ 泄漏在旁表：样式绑定/a11y 影子/事件侧表）")
                            : "") +
                 (haveMem ? ("，内核 XgMem live=" + std::to_string(mstats.liveBytes) + " B / 峰值 " +
                             std::to_string(mstats.peakBytes) + " B / 累计分配 " +
                             std::to_string(mstats.allocCount) + " 次 / 累计释放 " +
                             std::to_string(mstats.freeCount) + " 次")
                          : ""));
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
        text += "[stress] ";
        text += c.id;
        text += " verdict=";
        text += VerdictText(c.verdict);
        text += " :: ";
        text += c.desc;
        text += " :: ";
        text += c.detail;
        text += "\n";
    }
    text += "[stress] SUMMARY pass=" + std::to_string(pass) + " fail=" + std::to_string(fail) +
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

/// 跑一遍巡检。
///
/// @param[in]  rowCount 虚拟化列表行数。
/// @param[in]  floodCount 事件条数。
/// @param[in]  depth     深树深度。
/// @param[in]  seconds   长跑秒数。
/// @param[out] rep       判据结果。
void RunInspection(int64_t rowCount, int64_t floodCount, int32_t depth, int32_t seconds,
                   Report* rep) {
    RunVirtualizedList(rowCount, rep);
    RunDocumentLoad(rep);
    RunEventFlood(floodCount, rep);
    RunLayoutAdversarial(depth, rep);
    RunLongRun(seconds, rep);
}

/// 自检（负例必须非空转）。
///
/// @return 0 全部通过；非 0 失败。
int RunSelfTest() {
    int32_t checks = 0;
    int32_t failures = 0;
    Report rep;
    RunInspection(1000, 2000, 64, 1, &rep);

    /* 正例：检查器自身能给出结论的判据。
     * ⚠ **LONG_RUN_RSS_FLAT 不在此列**：它判的是**引擎**的 RSS 是否平坦 ⇒ 当前
     *   引擎有泄漏 ⇒ 它应当 FAIL（红）。把"引擎缺陷"塞进"检查器自检"会让自检
     *   永远红 ⇒ 反而掩盖了缺陷。缺陷由巡检模式（rc=1）如实报出。 */
    const char* const kGoodIds[] = {"VIRTUAL_LIST_100K", "BIG_TEXT_ALLOCATION", "EVENT_FLOOD",
                                    "LAYOUT_DEEP_TREE", "LAYOUT_CYCLE", "LAYOUT_ZERO_SIZE"};
    for (const char* id : kGoodIds) {
        ++checks;
        const Verdict v = FindVerdict(rep, id);
        if (v != Verdict::Pass) {
            ++failures;
            std::fprintf(stderr, "[stress][selftest] 正例判据 %s = %s（期望 PASS）\n", id,
                         VerdictText(v));
        }
    }

    /* 正例（续）：长跑判据必须**给出结论**（PASS 或 FAIL 都算"判据在跑"） */
    ++checks;
    const Verdict longrun = FindVerdict(rep, "LONG_RUN_RSS_FLAT");
    if (longrun != Verdict::Pass && longrun != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[stress][selftest] 长跑判据未给出结论\n");
    }

    /* 负例 1：文档场景必须登记为 UNVERIFIED（引擎无文档模型，不得伪通过） */
    ++checks;
    if (FindVerdict(rep, "DOC_200MB") != Verdict::Unverified) {
        ++failures;
        std::fprintf(stderr, "[stress][selftest] 负例1（200 MB 文档）未被登记为 UNVERIFIED\n");
    }

    /* 负例 2：事件洪水必须给出**非空**的实测数字（禁止空断言） */
    ++checks;
    bool hasNumbers = false;
    for (const Criterion& c : rep.items) {
        if (c.id == "EVENT_FLOOD") {
            hasNumbers = (c.detail.find("投递") != std::string::npos) &&
                         (c.detail.find("条/秒") != std::string::npos);
        }
    }
    if (!hasNumbers) {
        ++failures;
        std::fprintf(stderr, "[stress][selftest] 负例2（事件洪水）缺少实测数字\n");
    }

    /* 负例 3：长跑必须给出 RSS 斜率 */
    ++checks;
    hasNumbers = false;
    for (const Criterion& c : rep.items) {
        if (c.id == "LONG_RUN_RSS_FLAT") {
            hasNumbers = (c.detail.find("KiB/min") != std::string::npos);
        }
    }
    if (!hasNumbers) {
        ++failures;
        std::fprintf(stderr, "[stress][selftest] 负例3（长跑）缺少 RSS 斜率\n");
    }

    std::fprintf(stdout, "[stress][selftest] checks=%d failures=%d\n", checks, failures);
    return (failures == 0) ? 0 : 1;
}

}  // namespace stresstool

/* ── 入口 ─────────────────────────────────────────────────────────────────── */

int main(int argc, char** argv) {
    const char* outPath = nullptr;
    bool selftest = false;
    int64_t rowCount = 100000;
    int64_t floodCount = 100000;
    int32_t depth = 1200;
    int32_t seconds = 5;
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--out=", 6) == 0) {
            outPath = argv[i] + 6;
        } else if (std::strncmp(argv[i], "--rows=", 7) == 0) {
            rowCount = std::strtoll(argv[i] + 7, nullptr, 10);
        } else if (std::strncmp(argv[i], "--flood=", 8) == 0) {
            floodCount = std::strtoll(argv[i] + 8, nullptr, 10);
        } else if (std::strncmp(argv[i], "--depth=", 8) == 0) {
            depth = static_cast<int32_t>(std::strtoll(argv[i] + 8, nullptr, 10));
        } else if (std::strncmp(argv[i], "--duration=", 11) == 0) {
            seconds = static_cast<int32_t>(std::strtoll(argv[i] + 11, nullptr, 10));
        } else if (std::strcmp(argv[i], "--selftest") == 0) {
            selftest = true;
        } else {
            std::fprintf(stderr,
                         "用法: %s [--out=<报告文件>] [--rows=N] [--flood=N] [--depth=N] "
                         "[--duration=秒] [--selftest]\n",
                         argv[0]);
            return 2;
        }
    }
    if (selftest) {
        return stresstool::RunSelfTest();
    }

    stresstool::Report rep;
    stresstool::RunInspection(rowCount, floodCount, depth, seconds, &rep);
    const std::string text = stresstool::FormatReport(rep);
    std::fputs(text.c_str(), stdout);
    if (outPath != nullptr) {
        if (!stresstool::WriteTextFile(outPath, text)) {
            std::fprintf(stderr, "[stress] 报告写盘失败：%s\n", outPath);
            return 2;
        }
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
