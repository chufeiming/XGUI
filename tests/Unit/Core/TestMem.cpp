/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestMem.cpp
 *  模块:   tests（单元测试） / core（L0 底座） / mem（内存统计）
 *  职责:   XgMem_Stats 各字段的自洽性用例，重点是 liveBytes 必须**会减少**
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **断言的是"确切数字"，不是"大于 0"**：liveBytes 这类指标一旦写成
 *      `CHECK(live > 0)`，就变成"看起来测了其实没测"的假绿灯——修前的实现
 *      （释放不减、重分配不减旧值）能通过任何"大于 0"式断言。故本文件一律
 *      断言**增量**（基线之差）且给出精确期望值。
 *
 *      **基线取"用例入口时的快照"**：XgMem_ResetStats 只清零计数类字段，
 *      不清 liveBytes（真实占用），且它是**进程级全局副作用**——调用它会
 *      破坏其它用例（乃至其它层）正在做的计数配平。故本文件只读增量，
 *      不调用 XgMem_ResetStats。
 *
 *      **并发用例验的是"配平"**：多线程各自"分配→释放"若干轮，结束时
 *      liveBytes 必须**精确回到基线**——原子 RMW 若有丢失更新，这里必红。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/core/mem（公共头）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例专门验证多线程分配/释放的配平）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L0 底座 liveBytes 契约修复）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <thread>

#include "XGUI/Core/Mem.h"

namespace {

/// 取当前统计快照。
XgMemStats snapshot() {
    XgMemStats stats = {};
    XgMem_Stats(&stats);
    return stats;
}

/// 当前存活字节数。
int64_t liveBytes() {
    return snapshot().liveBytes;
}

} // namespace

/* ── liveBytes：分配/释放 ────────────────────────────────────────────────── */

XG_TEST(CoreMem, AllocIncreasesLiveBytesByExactSize) {
    const int64_t base = liveBytes();
    void* p = nullptr;
    CHECK_EQ(XgMem_Alloc(1000, &p), static_cast<long long>(XG_OK));
    CHECK(p != nullptr);
    /* 精确 +1000：不是"大于 0" */
    CHECK_EQ(liveBytes() - base, 1000);
    XgMem_Free(p);
    /* 释放后精确回到基线 */
    CHECK_EQ(liveBytes(), base);
}

XG_TEST(CoreMem, FreeDecreasesLiveBytesByExactSize) {
    const int64_t base = liveBytes();
    void* p = nullptr;
    CHECK_EQ(XgMem_Alloc(4096, &p), static_cast<long long>(XG_OK));
    const int64_t afterAlloc = liveBytes();
    CHECK_EQ(afterAlloc - base, 4096);
    XgMem_Free(p);
    /* 释放必须**减少**：修前此处差值为 0（不减）⇒ 本断言即"负例非空转" */
    CHECK_EQ(afterAlloc - liveBytes(), 4096);
    CHECK_EQ(liveBytes(), base);
}

XG_TEST(CoreMem, LiveBytesIsNotMonotonic) {
    const int64_t base = liveBytes();
    void* p = nullptr;
    void* q = nullptr;
    CHECK_EQ(XgMem_Alloc(2048, &p), static_cast<long long>(XG_OK));
    CHECK_EQ(XgMem_Alloc(4096, &q), static_cast<long long>(XG_OK));
    const int64_t bothAllocated = liveBytes();
    CHECK_EQ(bothAllocated - base, 6144);
    XgMem_Free(q);
    const int64_t afterFree = liveBytes();
    /* 关键：释放后 liveBytes 变小，且恰好小 4096 */
    CHECK(afterFree < bothAllocated);
    CHECK_EQ(bothAllocated - afterFree, 4096);
    XgMem_Free(p);
    CHECK_EQ(liveBytes(), base);
}

XG_TEST(CoreMem, ZeroSizeAllocDoesNotChangeLiveBytes) {
    const int64_t base = liveBytes();
    void* p = reinterpret_cast<void*>(0x1);
    CHECK_EQ(XgMem_Alloc(0, &p), static_cast<long long>(XG_OK));
    CHECK(p == nullptr);
    CHECK_EQ(liveBytes(), base);
}

/* ── liveBytes：重分配按差额 ─────────────────────────────────────────────── */

XG_TEST(CoreMem, ReallocGrowAdjustsLiveBytesByDelta) {
    const int64_t base = liveBytes();
    void* p = nullptr;
    CHECK_EQ(XgMem_Alloc(1000, &p), static_cast<long long>(XG_OK));
    const int64_t afterAlloc = liveBytes();
    void* q = nullptr;
    CHECK_EQ(XgMem_Realloc(p, 4000, &q), static_cast<long long>(XG_OK));
    CHECK(q != nullptr);
    /* 差额 +3000：不是 +4000（加新值不减旧值），也不是 +0 */
    CHECK_EQ(liveBytes() - afterAlloc, 3000);
    XgMem_Free(q);
    CHECK_EQ(liveBytes(), base);
}

XG_TEST(CoreMem, ReallocShrinkAdjustsLiveBytesByDelta) {
    const int64_t base = liveBytes();
    void* p = nullptr;
    CHECK_EQ(XgMem_Alloc(4000, &p), static_cast<long long>(XG_OK));
    const int64_t afterAlloc = liveBytes();
    void* q = nullptr;
    CHECK_EQ(XgMem_Realloc(p, 1000, &q), static_cast<long long>(XG_OK));
    CHECK(q != nullptr);
    /* 差额 -3000：缩小必须减少 liveBytes */
    CHECK_EQ(afterAlloc - liveBytes(), 3000);
    XgMem_Free(q);
    CHECK_EQ(liveBytes(), base);
}

XG_TEST(CoreMem, ReallocToZeroFreesAndDecreasesLiveBytes) {
    const int64_t base = liveBytes();
    void* p = nullptr;
    CHECK_EQ(XgMem_Alloc(2048, &p), static_cast<long long>(XG_OK));
    const int64_t afterAlloc = liveBytes();
    void* q = reinterpret_cast<void*>(0x1);
    CHECK_EQ(XgMem_Realloc(p, 0, &q), static_cast<long long>(XG_OK));
    CHECK(q == nullptr);
    CHECK_EQ(afterAlloc - liveBytes(), 2048);
    CHECK_EQ(liveBytes(), base);
}

XG_TEST(CoreMem, ReallocNullActsAsAlloc) {
    const int64_t base = liveBytes();
    void* p = nullptr;
    CHECK_EQ(XgMem_Realloc(nullptr, 512, &p), static_cast<long long>(XG_OK));
    CHECK(p != nullptr);
    CHECK_EQ(liveBytes() - base, 512);
    XgMem_Free(p);
    CHECK_EQ(liveBytes(), base);
}

/* ── 峰值与计数 ───────────────────────────────────────────────────────────── */

XG_TEST(CoreMem, PeakBytesTracksPeakOfLiveBytes) {
    const int64_t base = liveBytes();
    void* p = nullptr;
    void* q = nullptr;
    CHECK_EQ(XgMem_Alloc(3000, &p), static_cast<long long>(XG_OK));
    CHECK_EQ(XgMem_Alloc(5000, &q), static_cast<long long>(XG_OK));
    const int64_t bothAllocated = liveBytes();
    CHECK_EQ(bothAllocated - base, 8000);
    XgMem_Free(q);
    XgMem_Free(p);
    /* 峰值是 liveBytes 的历史最大值：只增不减，且 ≥ 本轮观测到的峰值 */
    const XgMemStats stats = snapshot();
    CHECK(stats.peakBytes >= bothAllocated);
    CHECK(stats.peakBytes > liveBytes());
}

XG_TEST(CoreMem, AllocAndFreeCountsMoveTogether) {
    const XgMemStats before = snapshot();
    void* p = nullptr;
    CHECK_EQ(XgMem_Alloc(256, &p), static_cast<long long>(XG_OK));
    XgMemStats after = snapshot();
    CHECK_EQ(after.allocCount - before.allocCount, 1);
    CHECK_EQ(after.freeCount - before.freeCount, 0);
    XgMem_Free(p);
    after = snapshot();
    CHECK_EQ(after.allocCount - before.allocCount, 1);
    CHECK_EQ(after.freeCount - before.freeCount, 1);
}

/* ── Arena 计数与通用堆计数互不串扰 ─────────────────────────────────────── */

XG_TEST(CoreMem, ArenaAllocationsDoNotTouchLiveBytes) {
    const int64_t liveBase = liveBytes();
    const int64_t arenaBase = snapshot().arenaLiveBytes;
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), static_cast<long long>(XG_OK));
    void* p = nullptr;
    CHECK_EQ(XgArena_Alloc(arena, 1000, &p), static_cast<long long>(XG_OK));
    /* Arena 有自己的口径（arenaLiveBytes），不得串到 liveBytes */
    CHECK_EQ(liveBytes(), liveBase);
    CHECK(snapshot().arenaLiveBytes > arenaBase);
    XgArena_Destroy(arena);
    CHECK_EQ(liveBytes(), liveBase);
    CHECK_EQ(snapshot().arenaLiveBytes, arenaBase);
}

XG_TEST(CoreMem, OverLimitCountCountsRejectedAllocations) {
    const int64_t base = snapshot().overLimitCount;
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1024, &arena), static_cast<long long>(XG_OK));
    int64_t rejected = 0;
    for (int i = 0; i < 1000; ++i) {
        void* p = nullptr;
        if (XgArena_Alloc(arena, 64, &p) != XG_OK) {
            rejected += 1;
            break;
        }
    }
    /* 被配额拒绝的次数与"实际被拒的分配次数"精确相等 */
    CHECK_EQ(rejected, 1);
    CHECK_EQ(snapshot().overLimitCount - base, rejected);
    XgArena_Destroy(arena);
}

/* ── 并发：分配/释放配平 ─────────────────────────────────────────────────── */

XG_TEST(CoreMem, ConcurrentAllocFreeReturnsToBaseline) {
    const int64_t base = liveBytes();
    constexpr int kThreads = 4;
    constexpr int kIterations = 500;
    std::thread workers[kThreads];
    for (int t = 0; t < kThreads; ++t) {
        workers[t] = std::thread([]() {
            for (int i = 0; i < kIterations; ++i) {
                void* p = nullptr;
                if (XgMem_Alloc(64, &p) == XG_OK) {
                    void* q = nullptr;
                    if (XgMem_Realloc(p, 128, &q) == XG_OK) {
                        XgMem_Free(q);
                    } else {
                        XgMem_Free(p);
                    }
                }
            }
        });
    }
    for (int t = 0; t < kThreads; ++t) {
        workers[t].join();
    }
    /* 每轮"分配→重分配→释放"净值为 0 ⇒ 结束时必须精确回到基线 */
    CHECK_EQ(liveBytes(), base);
}
