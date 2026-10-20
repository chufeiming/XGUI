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

int Run(const std::string& filter) {
    std::printf("# XGUI benchmark\n");
    std::printf("# samples=%u (min is the baseline value), warmup=%u\n",
                kSamples, kWarmup);
    std::printf("# suite\tsamples\top_per_sec\tmin_ns\tmedian_ns\tmax_ns\t"
                "spread_pct\ttrusted\n");

    int failed = 0;
    for (const auto& kv : registry()) {
        const Entry& e = kv.second;
        if (!filter.empty() && kv.first.find(filter) == std::string::npos) {
            continue;
        }
        const Timing t = e.fn();
        /* 离散度 = (max-min)/min。> 5% ⇒ 测量不可信，标记为 untrusted */
        const double spread = t.minNs > 0
                                  ? static_cast<double>(t.maxNs - t.minNs) * 100.0 /
                                        static_cast<double>(t.minNs)
                                  : 0.0;
        const bool trusted = spread <= 5.0;
        std::printf("%s\t%llu\t%.0f\t%lld\t%lld\t%lld\t%.2f\t%s\n",
                    e.name,
                    static_cast<unsigned long long>(t.iterations),
                    t.opsPerSec,
                    static_cast<long long>(t.minNs),
                    static_cast<long long>(t.medianNs),
                    static_cast<long long>(t.maxNs),
                    spread,
                    trusted ? "yes" : "NO");
        if (!trusted) {
            /* 不可信不算失败，但必须**显式可见**——不可见才是危险 */
            std::printf("#   WARN: %s spread %.2f%% > 5%% ⇒ 测量不可信，"
                        "本套件不参与 G6 判定\n",
                        e.name, spread);
        }
    }
    return failed;
}

} // namespace xgbench
