/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestMemDash.cpp
 *  模块:   tests（单元测试） / core（L0 底座） / mem（内存看板工具）
 *  职责:   内存看板工具的回归网：输出与公共面**逐字段一致**、判据**能判红**
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **看板的核心逻辑是头文件**（tools/memdash/MemDash.h）⇒ 单测直接复用它，
 *      测的就是**工具真正跑的那份代码**（不是"测试里另写一遍"——另写一遍必然
 *      漂移，漂移了就没人知道看板报的是不是引擎的真账）。
 *
 *      **一致性判据取"逐字段相等"**：看板采样与直接调用 `XgMem_Stats` 的结果
 *      必须**每个字段都相等**；只看"liveBytes 大于 0"式断言会让看板与公共面
 *      各说各话也照样绿。
 *
 *      **判据必须能判红**：本文件对每个判据都配**阳性对照**（喂一个错的期望值
 *      ⇒ 判据必须报"不通过"）⇒ 判据坏了（永远真）时本用例会红。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/core/mem（公共头）、tools/memdash/MemDash.h
 *  导出:   无（测试用例注册）
 *  不变量: 用例结束后引擎的 liveBytes 回到基线
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（W-B 组：内存看板的能判红回归网）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string>
#include <vector>

#include "XGUI/Core/Mem.h"

#include "../../../tools/memdash/MemDash.h"

namespace {

/// 直接调用公共面取快照（看板之外的**独立**读数）。
XgMemStats directStats() {
    XgMemStats stats = {};
    XgMem_Stats(&stats);
    return stats;
}

} // namespace

/* ── ① 看板采样 == 直接调用公共面 ────────────────────────────────────────── */

XG_TEST(CoreMemDash, SampleMatchesDirectStatsCall) {
    const memdash::Sample sample = memdash::takeSample(nullptr);
    const XgMemStats direct = directStats();
    /* 逐字段相等：看板不得有自己的口径 */
    CHECK_EQ(sample.stats.allocCount, direct.allocCount);
    CHECK_EQ(sample.stats.freeCount, direct.freeCount);
    CHECK_EQ(sample.stats.liveBytes, direct.liveBytes);
    CHECK_EQ(sample.stats.peakBytes, direct.peakBytes);
    CHECK_EQ(sample.stats.arenaCount, direct.arenaCount);
    CHECK_EQ(sample.stats.arenaLiveBytes, direct.arenaLiveBytes);
    CHECK_EQ(sample.stats.overLimitCount, direct.overLimitCount);
    /* 未挂 Arena ⇒ 不得出现 Arena 字段 */
    CHECK(!sample.hasArena);
}

XG_TEST(CoreMemDash, JsonCarriesTheSameNumbers) {
    const memdash::Sample sample = memdash::takeSample(nullptr);
    const std::string json = memdash::toJson(sample);
    int64_t value = 0;
    /* 键名稳定 + 数值与快照一致 ⇒ 脚本可稳定消费 */
    CHECK(memdash::readIntField(json, "live_bytes", &value));
    CHECK_EQ(value, sample.stats.liveBytes);
    CHECK(memdash::readIntField(json, "alloc_count", &value));
    CHECK_EQ(value, sample.stats.allocCount);
    CHECK(memdash::readIntField(json, "free_count", &value));
    CHECK_EQ(value, sample.stats.freeCount);
    CHECK(memdash::readIntField(json, "peak_bytes", &value));
    CHECK_EQ(value, sample.stats.peakBytes);
    CHECK(memdash::readIntField(json, "arena_count", &value));
    CHECK_EQ(value, sample.stats.arenaCount);
    CHECK(memdash::readIntField(json, "arena_live_bytes", &value));
    CHECK_EQ(value, sample.stats.arenaLiveBytes);
    CHECK(memdash::readIntField(json, "over_limit_count", &value));
    CHECK_EQ(value, sample.stats.overLimitCount);
    /* 不存在的键必须取不到（⇒ 解析器不会"什么都认"） */
    CHECK(!memdash::readIntField(json, "no_such_field", &value));
}

XG_TEST(CoreMemDash, SampleCarriesArenaUsageWhenArenaAttached) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), static_cast<long long>(XG_OK));
    void* p = nullptr;
    CHECK_EQ(XgArena_Alloc(arena, 1000, &p), static_cast<long long>(XG_OK));
    const memdash::Sample sample = memdash::takeSample(arena);
    CHECK(sample.hasArena);
    CHECK_EQ(sample.arenaUsed, 1000u);
    CHECK(sample.arenaPeak >= sample.arenaUsed);
    const std::string json = memdash::toJson(sample);
    int64_t value = 0;
    CHECK(memdash::readIntField(json, "arena_used", &value));
    CHECK_EQ(value, static_cast<int64_t>(sample.arenaUsed));
    XgArena_Destroy(arena);
}

/* ── ② 判据能判红（阳性对照） ─────────────────────────────────────────────── */

XG_TEST(CoreMemDash, LiveBytesDeltaCheckFailsOnWrongExpectation) {
    XgMemStats before = {};
    XgMemStats after = {};
    before.liveBytes = 1000;
    after.liveBytes = 3000;
    /* 正例：期望值对 ⇒ 通过 */
    CHECK(memdash::checkLiveBytesDelta(before, after, 2000, "delta").ok);
    /* 阳性对照：期望值错 ⇒ **必须报不通过**（否则判据是恒真的假绿灯） */
    CHECK(!memdash::checkLiveBytesDelta(before, after, 1000, "delta").ok);
    /* 阳性对照：口径"释放不减"（增量为 0）也必须被抓出来 */
    XgMemStats stale = before;
    CHECK(!memdash::checkLiveBytesDelta(before, stale, 2000, "delta").ok);
}

XG_TEST(CoreMemDash, CounterDeltaCheckFailsOnWrongExpectation) {
    CHECK(memdash::checkCounterDelta(3, 4, 1, "counter").ok);
    CHECK(!memdash::checkCounterDelta(3, 4, 2, "counter").ok);
    /* 重分配计一次分配、**不计**释放：期望 0 时必须通过 */
    CHECK(memdash::checkCounterDelta(7, 7, 0, "counter").ok);
}

XG_TEST(CoreMemDash, ArenaUsageCheckFailsOnWrongExpectation) {
    CHECK(memdash::checkArenaUsage(1000, 1000, 1000, "arena").ok);
    /* used 漏报 ⇒ 必须被抓出来 */
    CHECK(!memdash::checkArenaUsage(100, 1000, 1000, "arena").ok);
    /* peak < used ⇒ 量纲不自洽 ⇒ 必须被抓出来 */
    CHECK(!memdash::checkArenaUsage(1000, 100, 1000, "arena").ok);
}

/* ── ③ 端到端自检在真实引擎上必须是绿的 ───────────────────────────────────── */

XG_TEST(CoreMemDash, SelfCheckPassesOnLiveEngine) {
    const int64_t liveBefore = directStats().liveBytes;
    std::vector<memdash::Check> checks;
    const int failures = memdash::runSelfCheck(&checks);
    /* 每条判据都要有名字（否则失败时无法定位） */
    CHECK(!checks.empty());
    for (const memdash::Check& c : checks) {
        CHECK(!c.name.empty());
    }
    CHECK_EQ(failures, 0);
    /* 自检做完必须把内存还回去（否则看板自己就是个泄漏源） */
    CHECK_EQ(directStats().liveBytes, liveBefore);
}
