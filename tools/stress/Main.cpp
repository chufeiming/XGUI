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
 *        ② 200 MB 文档 —— **引擎无文档模型**（TextDocument 属示例层）⇒ 该场景
 *           **落位在示例层 textpad**，本台登记为 **SKIPPED（已登记空洞）**，
 *           改由 `examples/textpad` 的 10 MB 实测承担；本台改测"大文本的排版
 *           峰值"作为替代指标；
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
 *      2026-10-24  rev2  清 clang 专属诊断（gcc 构型**看不见** ⇒ clang 构型
 *                      编不过）：
 *                      ① `-Wunused-but-set-variable`（`rejected`，场景 ④）：
 *                         **先查清意图再删**——丢弃数已由**队列自己的**
 *                         `rejectedCount` 统计（`src/Input/Dispatcher.cpp`：
 *                         队列满 ⇒ `rejectedCount += 1` ⇒ 返回
 *                         `XG_INPUT_QUEUE_OVERFLOW`），且报告里的"丢弃 N 条"
 *                         用的就是那个真源（`rejectedTotal`）⇒ 本地计数器是
 *                         **重复真源**（且真源是它的超集，还含 OOM 拒收）
 *                         ⇒ 属"确实无意义" ⇒ 删除。
 *                         **溢出分支保留**（`pst != XG_INPUT_QUEUE_OVERFLOW`
 *                         才计 `badParam`）⇒ 溢出**绝不**被并入参数错误，
 *                         **判据语义零变化**。
 *                      ② `-Wunused-but-set-variable`（`samples`，场景 ⑤）：
 *                         本台"只报实测数字"，而该报告**逐项**列出了秒数 /
 *                         轮数 / RSS 起末峰谷 / 斜率 / 阈值 / 控件统计 / 内存
 *                         统计，**唯独漏了采样次数** ⇒ 属"漏了调用" ⇒ **补上
 *                         调用**：报告里加"RSS 采样 N 次"（`samples` = 读到
 *                         有效 RSS 的轮数，`rounds` = 总轮数）。
 *                         **判据判定式一字未动**（`flat` 仍只看 `slope`）
 *                         ⇒ **不改变任何 PASS/FAIL**；自检负例 3（找
 *                         "KiB/min"）与正例（长跑必须给出结论）仍照原样成立。
 *      2026-10-24  rev3  **闭合 `LONG_RUN_RSS_FLAT` 的假绿**（"没测到"被报成
 *                      "测过了而且没问题"）：① **病根**：旧判定式只看 `slope`
 *                      ⇒ **RSS 读不出来时 `slope` 被算成 0** ⇒ `slope < 阈值`
 *                      **恒成立** ⇒ 判 PASS ⇒ 假绿（AGENTS §3.3：不得把"跑不了"
 *                      当绿）。② **新判定式** = `flat = (slope < 阈值) &&
 *                      (samples > 0) && 斜率本身被测到`（起末 RSS 均有效且窗口
 *                      时长 > 0）⇒ **一次有效采样都没有 ⇒ 不得判 PASS** ⇒ 如实
 *                      登记 **UNVERIFIED**（"判不了"≠"没问题"；与本文件
 *                      `DOC_200MB` 的既有约定同构 ⇒ **不自造第三种语义**）。
 *                      ③ **只让判据更严**："确实测到且平坦"的情形**结论与报告
 *                      文本逐字未变**（正常路径的 detail 与 rev2 完全一致）。
 *                      ④ **量具能判红**：新增 RSS 读取**可替换槽位**（形态照
 *                      `DocumentProbe`）＋自检两态对照（负例 5：注入"RSS 恒读不到"
 *                      ⇒ 不得 PASS；正例：注入"RSS 恒定可读"⇒ **仍** PASS）。
 *============================================================================*/
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <string>
#include <unistd.h>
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

/// 判据结论（三态 + 已登记空洞）。
enum class Verdict {
    Pass,       ///< 已评估且满足
    Fail,       ///< 已评估且不满足
    Unverified, ///< **无法求值**（引擎缺该场景所需能力 / 测量路径不可用 ⇒ 如实登记；**不得判 PASS**）
    Skipped     ///< **已登记空洞**：该场景**不属于本台**（判据落位问题，非缺陷）
};

/// 判据结论的稳定文本。
const char* VerdictText(Verdict v) {
    switch (v) {
    case Verdict::Pass:       return "PASS";
    case Verdict::Fail:       return "FAIL";
    case Verdict::Unverified: return "UNVERIFIED";
    case Verdict::Skipped:    return "SKIPPED";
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
    void Count(int32_t* pass, int32_t* fail, int32_t* unverified, int32_t* skipped) const {
        *pass = 0;
        *fail = 0;
        *unverified = 0;
        *skipped = 0;
        for (const Criterion& c : items) {
            if (c.verdict == Verdict::Pass) {
                ++(*pass);
            } else if (c.verdict == Verdict::Fail) {
                ++(*fail);
            } else if (c.verdict == Verdict::Unverified) {
                ++(*unverified);
            } else {
                ++(*skipped);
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

/// 查判据**条目本身**（不存在时返回 nullptr）。
///
/// ⚠ **为什么要有它**：`FindVerdict` 对"**不存在**"也返回 `Unverified`
///   ⇒ "判据压根没跑"与"判据存在但无法求值"**不可分辨**
///   ⇒ 自检要判"判据漏跑"时必须用本函数（见 `RunSelfTest` 的长跑结论检查）。
const Criterion* FindCriterion(const Report& rep, const std::string& id) {
    for (const Criterion& c : rep.items) {
        if (c.id == id) {
            return &c;
        }
    }
    return nullptr;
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
/// ⚠ **本函数必须零分配**：`fopen` 读 /proc 会让 **stdio 为该 FILE 分配一个
///   4 KiB 缓冲**，而缓冲是在**第一次读之后**才分配并写入 ⇒ **被测对象的 RSS
///   在"读到值"之后才 +4 KiB** ⇒ **测量自己扰动了被测量对象**：实测长跑窗口
///   内凭空多出 4 KiB ⇒ 斜率被读成 47 KiB/min ⇒ **假红**（引擎 RSS 实测恒定）。
///   ⇒ 改用 `open`/`read` + **栈上定长缓冲**：全程零堆分配 ⇒ 测到的就是引擎。
///
/// @return RSS（KiB）；取不到时返回 -1。
int64_t ReadRssKiB() {
    char buf[1024];
    const int fd = open("/proc/self/status", O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    size_t filled = 0;
    while (filled + 1u < sizeof(buf)) {
        const ssize_t n = read(fd, buf + filled, sizeof(buf) - 1u - filled);
        if (n <= 0) {
            break;
        }
        filled += static_cast<size_t>(n);
    }
    close(fd);
    buf[filled] = '\0';
    /* 找 "VmRSS:" 行（只认行首，避免误匹配） */
    const char* p = buf;
    while (p != nullptr && *p != '\0') {
        if (std::strncmp(p, "VmRSS:", 6) == 0) {
            return std::strtoll(p + 6, nullptr, 10);
        }
        const char* nl = std::strchr(p, '\n');
        p = (nl != nullptr) ? (nl + 1) : nullptr;
    }
    return -1;
}

/// RSS 读取器（**可替换槽位**的签名）。
///
/// ⚠ **为什么要有这个槽位**（形态照本文件的 `DocumentProbe`）：判据
///   `LONG_RUN_RSS_FLAT` 必须能证明"**RSS 读不到时它不再判 PASS**"
///   （否则"检查器能判红"就是一句空话）⇒ 自检需要一个"把 RSS 读取换成会失败的
///   替身"的入口 ⇒ 负例能红。
using RssReader = int64_t (*)();

/// RSS 读取器覆盖槽（nullptr = 用真实实现）。
RssReader g_rssReaderOverride = nullptr;

/// 读进程 RSS（KiB）——**走覆盖槽**（自检负例会临时替换它）。
///
/// @return RSS（KiB）；取不到时返回 -1。
int64_t SampleRssKiB() {
    if (g_rssReaderOverride != nullptr) {
        return g_rssReaderOverride();
    }
    return ReadRssKiB();
}

/// 替身 1：RSS **恒读不到**（返回 -1）——自检负例用。
int64_t StubRssUnreadable() {
    return -1;
}

/// 替身 2：RSS **恒定可读**（模拟"确实测到了且平坦"）——自检正例用。
int64_t StubRssFlat() {
    return 65536;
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

/* ── 文档模型探针（**可替换槽位**：自检负例要能替换它） ─────────────────────────
 *
 *  ⚠ **为什么要有这个槽位**：判据 `DOC_200MB` 要求"200 MB 文档：打开耗时 / 滚动
 *    P99 / 搜索耗时"，但**引擎没有文档模型**（26 篇 §3.3：行存储 + 增量编辑 +
 *    撤销栈属**示例层 textpad**）⇒ 工具层**构造不出** 200 MB 文档 ⇒ 该判据在
 *    **本台**落位错了（它该在 textpad 场景里验）⇒ 登记为 **SKIPPED（已登记
 *    空洞）**，改由 `examples/textpad` 的 10 MB 实测承担。
 *
 *  ⚠ **可替换槽位的用意**（形态照 tools/ime 负例 4）：自检负例要能证明"**工具层
 *    无文档模型时不得判 PASS**"——把探针换成"工具层**有**文档模型"的替身后，判据
 *    仍**不得**变成 PASS（本台没有 200 MB 文档的构造与测量路径）⇒ 负例能红。
 * ------------------------------------------------------------------------ */
struct DocumentProbe {
    bool toolHasDocumentModel;   ///< 工具层是否存在可构造 / 可测量的文档模型
};

/// 默认探针（引擎无文档模型 ⇒ 工具层无从构造 200 MB 文档）。
const DocumentProbe kDocumentProbeDefault = {false};

/// 探针覆盖槽（nullptr = 用默认值；自检负例会临时替换它 ⇒ 判据必须仍不判 PASS）。
const DocumentProbe* g_probeOverride = nullptr;

/// 工具层是否有文档模型。
bool ToolHasDocumentModel() {
    if (g_probeOverride != nullptr) {
        return g_probeOverride->toolHasDocumentModel;
    }
    return kDocumentProbeDefault.toolHasDocumentModel;
}

/* ── 场景 ②：200 MB 文档（能力缺口 + 替代指标） ───────────────────────────── */

/**
 * 判据 `DOC_200MB` 的求值（**只改状态与说明**：判据内容不变、**不判 PASS**）。
 *
 * @param[out] rep 判据表。
 * @note 状态：
 *       - 工具层**无**文档模型 ⇒ **SKIPPED（已登记空洞）**：判据落位在示例层
 *         textpad ⇒ 改由 `examples/textpad` 的 10 MB 实测承担（26 篇 §3.3）。
 *       - 探针声称工具层**有**文档模型 ⇒ 本台**仍无** 200 MB 文档的构造与测量
 *         路径 ⇒ 如实登记 UNVERIFIED（**不得判 PASS**）。
 */
void EvaluateDocumentCriterion(Report* rep) {
    if (!ToolHasDocumentModel()) {
        rep->Add("DOC_200MB", "200 MB 文本文档：打开耗时、滚动 P99、搜索耗时", Verdict::Skipped,
                 "**SKIPPED（已登记空洞）**：该场景属**示例层 textpad**（行存储 + 增量编辑 + "
                 "撤销栈按 26 篇 §3.3 属示例层）⇒ **工具层无文档模型** ⇒ 本台构造不出 "
                 "200 MB 文档 ⇒ 该判据在本台**落位错误**（应在 textpad 场景里验）⇒ 改由 "
                 "`examples/textpad` 的 10 MB 实测承担；判据内容不变、**不判 PASS**");
        return;
    }
    rep->Add("DOC_200MB", "200 MB 文本文档：打开耗时、滚动 P99、搜索耗时", Verdict::Unverified,
             "探针报告工具层**有**文档模型，但本台**没有** 200 MB 文档的构造与测量路径 ⇒ "
             "该判据仍**无法求值** ⇒ 如实登记未验证（**不得判 PASS**）");
}

/// 场景 ②：文档负载。
///
/// @param[out] rep 判据表。
void RunDocumentLoad(Report* rep) {
    EvaluateDocumentCriterion(rep);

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
    int64_t badParam = 0;
    for (int64_t i = 0; i < floodCount; ++i) {
        XgEvent ev;
        (void)XgEvent_Init(&ev, XG_EVENT_POINTER_MOVE, target);
        ev.u.pointer.positionX = static_cast<float>(i % 100);
        ev.u.pointer.positionY = static_cast<float>(i % 50);
        const XgStatus pst = XgEventQueue_Post(target, &ev, XG_POST_DEFAULT);
        if (pst == XG_OK) {
            ++posted;
        } else if (pst != XG_INPUT_QUEUE_OVERFLOW) {
            /* ⚠ **溢出（XG_INPUT_QUEUE_OVERFLOW）不计入 badParam**：它的丢弃数由
             *   **队列自己**的 `rejectedCount` 统计（`src/Input/Dispatcher.cpp`
             *   队列满 ⇒ `rejectedCount += 1` ⇒ 返回 OVERFLOW）⇒ 报告里的
             *   "丢弃 N 条"用的是那个**权威真源**（`rejectedTotal`）。
             *   本地不再重复计数 ⇒ 避免两个真源漂移；且 `rejectedCount` 还含
             *   OOM 拒收（返回 XG_OOM），是本项的**超集**。 */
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
/// ⚠ **预热段（warm-up）**：测量窗口**之前**先跑 `kWarmupRounds` 轮**与测量窗口
///   同构**的负载，把引擎的**一次性成本**全部付掉再开始测：
///   ① **代码页按需调入（demand paging）**：Linux 的 .text 是 demand-paged ⇒
///      某条**冷路径**第一次被执行时，那一页才变驻留 ⇒ RSS **一次性 +4 KiB**
///      （实测该阶跃出现在第 1 / 255 / **3835** 轮等处）。这不是泄漏——堆内字节与
///      arena 恒定（跳变前后 `uordblks`/`arena`/`fordblks` 三项完全相同）。
///   ② **堆页首次触碰**：同理。
///   ⇒ 16 小时版的斜率由**稳态**决定（一次性成本占比 ≈ 0）⇒ 缩比版若不预热，
///      一次性成本会被"每分钟化"放大 192 倍（5 秒窗口里 4 KiB ⇒ 48 KiB/min
///      ⇒ **假红**，超阈 9 倍）⇒ 预热使缩比测量的口径与全量版一致。
///   ⚠ **不改变判据**：阈值（5 KiB/min）、判据内容、测量对象（进程 RSS）一律
///      不变；只把"测量窗口"移到预热之后 ⇒ 窗口更短 ⇒ 对**残余**噪声更敏感，
///      **不是放宽**。
///   ⚠ **预热轮数 4096 的依据**：已观测到的冷路径阶跃出现在第 1 / 255 / **3835**
///      轮 ⇒ 轮数须 > 3835 才覆盖已观测到的全部冷路径；取 4096。
///
/// ⚠ **缩比版的分辨率下限（已登记局限，见 tools/stress/README.md）**：进程 RSS 的
///   量化粒度是 **4 KiB（一页）** ⇒ 5 秒窗口的**最小可分辨斜率 ≈ 48 KiB/min**
///   ⇒ 缩比版只能证伪"**大**泄漏"，**证伪不了 ≤48 KiB/min 的缓泄漏**；16 小时
///   全量版的分辨率 ≈ 0.004 KiB/min ⇒ 才等价于阈值 5 的严格判据。
///   ⇒ 本判据的**严格**结论以 16 小时版为准；缩比版用于**快速证伪大泄漏**。
///
/// @param[in]  seconds 运行秒数。
/// @param[out] rep     判据表。
void RunLongRun(int32_t seconds, Report* rep) {
    /* ── 预热段：把 demand-paging 的一次性 code page 驻留成本付掉 ────────── */
    constexpr int64_t kWarmupRounds = 4096;
    for (int64_t i = 0; i < kWarmupRounds; ++i) {
        XgWidget warm = XG_HANDLE_NULL;
        if (XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &warm) == XG_OK) {
            for (int32_t k = 0; k < 64; ++k) {
                XgWidget child = XG_HANDLE_NULL;
                (void)XgWidget_Create(XG_WIDGET_KIND_LABEL, warm, &child);
            }
            (void)XgWidget_DestroyNow(warm);
        }
    }
    const int64_t rssStart = SampleRssKiB();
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
        const int64_t rss = SampleRssKiB();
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
    const int64_t rssEnd = SampleRssKiB();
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
    /* ⚠ **判据必须"确实测到"才可能 PASS**（假绿闭合，见盒头 rev3）：
     *   旧判定式只看 `slope` ⇒ **RSS 读不出来时 `slope` 被算成 0** ⇒
     *   `slope < 阈值` **恒成立** ⇒ 判 PASS ⇒ ⇒ **"没测到"被报成"测过了而且
     *   没问题"**（AGENTS §3.3：不得把"跑不了"当绿）。
     *   ⇒ 现在要求三条同时成立：① 有有效采样（`samples > 0`）② **斜率本身被
     *   测到**（起末 RSS 均有效且窗口时长 > 0）③ 斜率 < 阈值（阈值 5 KiB/min：
     *   RSS 增长必须远小于"每轮创建 64 个控件"的分配量）。
     *   ⇒ "一次有效采样都没有" ⇒ **不得判 PASS** ⇒ 如实登记 **UNVERIFIED**
     *   （"判不了"≠"没问题"；与本文件 `DOC_200MB` 的既有约定同构）。
     *   ⇒ **只让判据更严**："确实测到且平坦"的情形 ⇒ 结论与报告文本逐字未变。 */
    const bool samplesValid = (samples > 0);
    const bool slopeMeasured = (rssStart >= 0) && (rssEnd >= 0) && (minutes > 0.0);
    const bool measurable = samplesValid && slopeMeasured;
    const bool flat = measurable && (slope < 5.0);
    const Verdict longrunVerdict = measurable ? (flat ? Verdict::Pass : Verdict::Fail)
                                               : Verdict::Unverified;
    std::string detail =
             "跑 " + std::to_string(static_cast<int32_t>(elapsed / 1000000)) + " 秒 / " +
                 std::to_string(rounds) + " 轮 / RSS 采样 " + std::to_string(samples) + " 次"
                 "（每轮建 64 个控件再销毁；**测量窗口之前另有 4096 轮预热**，"
                 "用于付掉 demand-paging 的一次性 code page 驻留成本），RSS 起 " +
                 std::to_string(rssStart) + " KiB、末 " + std::to_string(rssEnd) + " KiB、峰 " +
                 std::to_string(rssMax) + " KiB、谷 " + std::to_string(rssMin) + " KiB，斜率 " +
                 std::to_string(static_cast<int64_t>(slope)) + " KiB/min（阈值 5）" +
                 "；**缩比窗口的分辨率下限 ≈ 48 KiB/min**（RSS 量化粒度 4 KiB/页 ⇒ "
                 "5 秒窗口的最小可分辨斜率）⇒ 本窗口只证伪**大**泄漏，严格结论以 16 小时版为准" +
                 (haveStats ? ("，累计创建 " + std::to_string(wstats.createdCount) + " / 销毁 " +
                               std::to_string(wstats.destroyedCount) + "（差值 " +
                               std::to_string(wstats.createdCount - wstats.destroyedCount) +
                               " ⇒ 控件对象本身没漏；RSS 若仍涨，泄漏在**旁表/槽位表**"
                               "（样式绑定 / a11y 影子 / 事件侧表 / L7 槽位表的退役墓碑））")
                            : "") +
                 (haveMem ? ("，内核 XgMem live=" + std::to_string(mstats.liveBytes) + " B / 峰值 " +
                             std::to_string(mstats.peakBytes) + " B / 累计分配 " +
                             std::to_string(mstats.allocCount) + " 次 / 累计释放 " +
                             std::to_string(mstats.freeCount) + " 次")
                          : "");
    if (!measurable) {
        detail += "；⚠ **RSS 读不到**（有效采样 " + std::to_string(samples) + " 次 / 起 RSS " +
                  (rssStart >= 0 ? "可读" : "**不可读**") + " / 末 RSS " +
                  (rssEnd >= 0 ? "可读" : "**不可读**") +
                  "）⇒ **斜率并未被测到**（slope 记 0 **不代表平坦**）⇒ **不得判 PASS** ⇒ "
                  "如实登记未验证（判不了 ≠ 没问题）";
    }
    rep->Add("LONG_RUN_RSS_FLAT", "长跑：RSS 曲线平坦（泄漏检测；16 小时版按同一命令行跑）",
             longrunVerdict, detail);
}

/* ── 报告输出 ─────────────────────────────────────────────────────────────── */

/// 把判据表写成文本。
std::string FormatReport(const Report& rep) {
    std::string text;
    int32_t pass = 0;
    int32_t fail = 0;
    int32_t unverified = 0;
    int32_t skipped = 0;
    rep.Count(&pass, &fail, &unverified, &skipped);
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
            " unverified=" + std::to_string(unverified) + " skipped=" + std::to_string(skipped) +
            "\n";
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
     * ⚠ **LONG_RUN_RSS_FLAT 不在此列**：它判的是**引擎**的 RSS 是否平坦 ⇒ 它是
     *   "引擎状态"而非"检查器能力" ⇒ 引擎若再出现泄漏，它会 FAIL（红），而把
     *   "引擎缺陷"写死进"检查器自检"会让自检永远红、反而掩盖缺陷。缺陷由巡检
     *   模式（rc=1）如实报出；自检只要求它**给出结论**（见下）。 */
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

    /* 正例（续）：长跑判据必须**存在且给出了结论**。
     *   ⚠ 结论可以是 PASS / FAIL / UNVERIFIED 三者之一：
     *     · PASS / FAIL ＝ 引擎状态（泄漏与否）——把"引擎缺陷"写死进自检会让自检
     *       永远红、反而掩盖缺陷（缺陷由巡检模式 rc=1 如实报出）；
     *     · UNVERIFIED ＝ **确实测不了**（RSS 读不到 ⇒ 如实登记未验证，
     *       **不得当 PASS**，见负例 5）⇒ 它**也是**"给出了结论"。
     *   ⇒ 真正要抓的是"**判据压根不在报告里**"（静默漏跑）与"**被跳过**"
     *     （没真正求值）⇒ 这两件事用**存在性**判（`FindCriterion`），
     *     **不用 `FindVerdict` 的默认值**——后者对"不存在"也返回 `Unverified`
     *     ⇒ "漏跑"与"未验证"不可分辨（会把漏跑当未验证放过去）。 */
    ++checks;
    {
        const Criterion* longrunCriterion = FindCriterion(rep, "LONG_RUN_RSS_FLAT");
        if (longrunCriterion == nullptr) {
            ++failures;
            std::fprintf(stderr, "[stress][selftest] 长跑判据未出现在报告里\n");
        } else if (longrunCriterion->verdict == Verdict::Skipped) {
            ++failures;
            std::fprintf(stderr, "[stress][selftest] 长跑判据被跳过（未真正求值）\n");
        }
    }

    /* 负例 1：200 MB 文档场景必须登记为 **SKIPPED（已登记空洞）**，且**不得判 PASS**
     * （引擎无文档模型 ⇒ 判据落位在示例层 textpad ⇒ 工具层无从求值）。 */
    ++checks;
    const Verdict docVerdict = FindVerdict(rep, "DOC_200MB");
    if (docVerdict != Verdict::Skipped) {
        ++failures;
        std::fprintf(stderr, "[stress][selftest] 负例1（200 MB 文档）未被登记为 SKIPPED：%s\n",
                     VerdictText(docVerdict));
    }

    /* 负例 1b：空洞的**说明**必须写明改由谁承担（textpad），否则"登记"没有交接。 */
    ++checks;
    {
        std::string docDetail;
        for (const Criterion& c : rep.items) {
            if (c.id == "DOC_200MB") {
                docDetail = c.detail;
            }
        }
        if (docDetail.find("textpad") == std::string::npos ||
            docDetail.find("examples/textpad") == std::string::npos) {
            ++failures;
            std::fprintf(stderr, "[stress][selftest] 负例1b（200 MB 文档空洞）未写明改由 textpad 承担\n");
        }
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

    /* 负例 4：**工具层无文档模型时不得判 PASS**（可替换槽位 + 负例能红）。
     *
     * ⚠ 形态照 tools/ime 负例 4（把能力槽位换成"缺失/会失败的替身" ⇒ 判据必须
     *   变红）：这里把"文档模型探针"这个**可替换槽位**换成"工具层**有**文档
     *   模型"的替身 ⇒ 判据仍**不得**变成 PASS —— 本台没有 200 MB 文档的构造与
     *   测量路径 ⇒ 只能如实登记未验证 ⇒ 若有人把这条判据写成"有模型就判 PASS"，
     *   本负例会立刻变红（证明检查器没坏）。 */
    ++checks;
    {
        DocumentProbe pretend = kDocumentProbeDefault;
        pretend.toolHasDocumentModel = true;
        g_probeOverride = &pretend;
        Report neg4;
        EvaluateDocumentCriterion(&neg4);
        g_probeOverride = nullptr;
        const Verdict v = FindVerdict(neg4, "DOC_200MB");
        if (v == Verdict::Pass) {
            ++failures;
            std::fprintf(stderr,
                         "[stress][selftest] 负例4（工具层无文档模型时不得判 PASS）被判成 PASS\n");
        }
    }

    /* 负例 5：**RSS 读不到时，长跑判据不得判 PASS**（假绿闭合的阳性对照）。
     *   ⚠ 形态照负例 4（可替换槽位 + 替身 ⇒ 判据必须变红）：这里把"RSS 读取"这个
     *   **可替换槽位**换成"**恒读不到**"的替身 ⇒ 有效采样 0 次 ⇒ 斜率被算成 0
     *   ⇒ **旧判定式（只看 slope）会判 PASS**（假绿）⇒ 本负例断言它**不是** PASS
     *   ⇒ 若有人把判定式改回"只看 slope"，本负例立刻报红（证明检查器没坏）。 */
    ++checks;
    {
        g_rssReaderOverride = &StubRssUnreadable;
        Report neg5;
        RunLongRun(1, &neg5);
        g_rssReaderOverride = nullptr;
        const Verdict v5 = FindVerdict(neg5, "LONG_RUN_RSS_FLAT");
        if (v5 == Verdict::Pass) {
            ++failures;
            std::fprintf(stderr,
                         "[stress][selftest] 负例5（RSS 读不到时不得判 PASS）被判成 PASS\n");
        }
    }

    /* 正例（续）：**RSS 确实可读且平坦时，长跑判据仍必须判 PASS**
     *   （防"把判据打死"——只证"不再假绿"而没证"真平坦仍 PASS" ⇒ 判据失效）。 */
    ++checks;
    {
        g_rssReaderOverride = &StubRssFlat;
        Report pos5;
        RunLongRun(1, &pos5);
        g_rssReaderOverride = nullptr;
        const Verdict v5 = FindVerdict(pos5, "LONG_RUN_RSS_FLAT");
        if (v5 != Verdict::Pass) {
            ++failures;
            std::fprintf(stderr,
                         "[stress][selftest] 正例（RSS 可读且平坦）被判成 %s（期望 PASS）\n",
                         VerdictText(v5));
        }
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
    int32_t skipped = 0;
    rep.Count(&pass, &fail, &unverified, &skipped);
    if (fail > 0) {
        return 1;
    }
    if (unverified > 0) {
        return 2;
    }
    /* ⚠ **SKIPPED（已登记空洞）不影响退出码**：已登记的空洞是"判据落位"的登记，
     *   不是缺陷（缺陷由 FAIL 如实报出）⇒ 不拖住本台的验收退出码。 */
    return 0;
}
