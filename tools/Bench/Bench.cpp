/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Bench.cpp
 *  模块:   tools（性能基准） / bench（基准框架）
 *  职责:   基准套件注册表、采样与报告输出
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **离散度必须被报告**：若一个套件自身的方差超过 5%，该套件的测量**不可信**。
 *      正确做法是报告出来并修测量，而不是放宽阈值（13 篇 §4）。
 *------------------------------------------------------------------------------
 *  依赖:   tools/bench
 *  导出:   namespace xgbench 的实现
 *  不变量: 每套件样本数 ≥ 5
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W0-O130）
 *      2026-10-20  rev2  跳过登记与可见化（W2-O100）
 *      2026-10-23  rev4  报告里补打**采样窗口长度**（窗口太短是离散度超阈的
 *                       头号原因 ⇒ "不可信"必须看得见根因；判据本身未动）
 *============================================================================*/
#include "Bench.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>

namespace xgbench {
namespace {

struct Entry {
    const char* name;
    SuiteFn     fn;
    uint64_t    iterations;
};

std::map<std::string, Entry>& registry() {
    static std::map<std::string, Entry> r;
    return r;
}

/// 已登记但**尚未落地**的套件（名字 → 跳过原因）。原因必填：不可见的跳过
/// 与"没这个套件"无法区分，等于把门禁挖了个洞还装作没看见。
std::map<std::string, std::string>& skips() {
    static std::map<std::string, std::string> s;
    return s;
}

constexpr uint32_t kSamples = 7;
constexpr uint32_t kWarmup = 2;

} // namespace

int64_t NowNs() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               clock::now().time_since_epoch())
        .count();
}

Timing Sample(void (*fn)(), uint64_t iterations, uint32_t samples) {
    std::vector<int64_t> times;
    times.reserve(samples);
    for (uint32_t i = 0; i < samples + kWarmup; ++i) {
        const int64_t t0 = NowNs();
        for (uint64_t k = 0; k < iterations; ++k) {
            fn();
        }
        const int64_t t1 = NowNs();
        if (i >= kWarmup) {
            times.push_back(t1 - t0);
        }
    }
    std::sort(times.begin(), times.end());

    Timing out{};
    out.minNs = times.front();
    out.maxNs = times.back();
    out.medianNs = times[times.size() / 2];
    out.iterations = iterations;
    out.opsPerSec = out.minNs > 0
                        ? static_cast<double>(iterations) * 1e9 / static_cast<double>(out.minNs)
                        : 0.0;
    return out;
}

int Register(const char* name, SuiteFn fn, uint64_t iterations) {
    registry()[name] = Entry{name, fn, iterations};
    return 0;
}

int RegisterSkipped(const char* name, const char* reason) {
    skips()[name] = (reason != nullptr && reason[0] != '\0')
                        ? std::string(reason)
                        : std::string("未说明原因（**原因必填**：不可见的跳过等于假绿）");
    return 0;
}

int Run(const std::string& filter) {
    std::printf("# XGUI benchmark\n");
    std::printf("# samples=%u (min is the baseline value), warmup=%u\n",
                kSamples, kWarmup);
    std::printf("# suite\tsamples\top_per_sec\tmin_ns\tmedian_ns\tmax_ns\t"
                "spread_pct\ttrusted\n");

    /* 合并"可测"与"跳过"两表：跳过的套件必须**出现在报告里**（按名排序），
     * 否则"没跑"与"不存在"无法区分。 */
    std::map<std::string, const Entry*> all;
    for (const auto& kv : registry()) {
        all[kv.first] = &kv.second;
    }
    for (const auto& kv : skips()) {
        if (all.find(kv.first) == all.end()) {
            all[kv.first] = nullptr;
        }
    }

    int failed = 0;
    for (const auto& kv : all) {
        if (!filter.empty() && kv.first.find(filter) == std::string::npos) {
            continue;
        }
        const Entry* e = kv.second;
        if (e == nullptr) {
            /* 跳过行以 '#' 开头：门禁比对（tools/benchgate.py）只解析数据行，
             * 注释行不会被误当成测量值——**不产生假数字**。 */
            std::printf("#   SKIP: %s — %s\n", kv.first.c_str(),
                        skips()[kv.first].c_str());
            continue;
        }
        const Timing t = e->fn();
        /* 离散度 = (max-min)/min。> 5% ⇒ 测量不可信，标记为 untrusted */
        const double spread = t.minNs > 0
                                  ? static_cast<double>(t.maxNs - t.minNs) * 100.0 /
                                        static_cast<double>(t.minNs)
                                  : 0.0;
        const bool trusted = spread <= 5.0;
        std::printf("%s\t%llu\t%.0f\t%lld\t%lld\t%lld\t%.2f\t%s\n",
                    e->name,
                    static_cast<unsigned long long>(t.iterations),
                    t.opsPerSec,
                    static_cast<long long>(t.minNs),
                    static_cast<long long>(t.medianNs),
                    static_cast<long long>(t.maxNs),
                    spread,
                    trusted ? "yes" : "NO");
        /* **采样窗口长度必须显式可见**：窗口太短是离散度超阈的头号原因
         * （固定大小的调度抖动落在 1.5ms 的窗口里就是 20%~60% 的相对离散度
         * ——见 tools/Bench/Main.cpp 的窗口标定说明）⇒ 把"每次采样多少毫秒"
         * 一并打进报告 ⇒ "不可信"不再只剩一个孤零零的百分比，根因看得见。 */
        std::printf("#   window: 每次采样 ≈ %.1f ms（iterations=%llu，samples=%u，warmup=%u）\n",
                    static_cast<double>(t.medianNs) / 1e6,
                    static_cast<unsigned long long>(t.iterations),
                    kSamples, kWarmup);
        if (!trusted) {
            /* 不可信不算失败，但必须**显式可见**——不可见才是危险 */
            std::printf("#   WARN: %s spread %.2f%% > 5%% ⇒ 测量不可信，"
                        "本套件不参与 G6 判定\n",
                        e->name, spread);
        }
    }
    return failed;
}

} // namespace xgbench
