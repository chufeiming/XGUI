/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestMemAlloc.cpp
 *  模块:   tests（单元测试） / core（L0 底座） / mem（分配器注入与 Arena 归属）
 *  职责:   分配器注入五条契约的实测用例（注入覆盖 / 统计口径 / 切换边界 /
 *          并发安全 / 外来指针）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **用"宿主内存池"当注入点，而不是打桩计数器**：桩计数器只能证明"回调被
 *      调过"，证明不了"**释放走的是同一个分配器**"——而后者才是宿主池不被污染
 *      的关键。故本文件的池是自实现的**静态内存池**（无 malloc：lint L004 亦
 *      然），池块自带 32 字节块头 ⇒ 池的用户指针**前方有 32 字节可读**（这正是
 *      "宿主池必须为内核的 16 字节尺寸前缀留余量"的可测形态）。
 *      **两个池实例（A/B）**：宿主"换池"用 A→B 模拟。池对自己不认识的指针
 *      **直接忽略**（宁可漏释放，也不碰别人的内存）⇒ 于是"内核把 A 的块交给 B
 *      释放"这条缺陷路径会表现为**可断言的残留**（A 仍有存活块），而不是
 *      进程崩溃 ⇒ 变异能给出**干净的判红**，不必靠崩溃充当信号。
 *
 *      **断言的是确切数字**：分配器看到的尺寸、两套统计口径的差值、池的存活块数
 *      全部给精确期望值——"大于 0"式断言会让口径缺陷悄悄通过。
 *
 *      **外来指针用"池自己的块"构造**：内核会读指针**前方 16 字节**做尺寸前缀
 *      校验 ⇒ 用裸系统指针会越界读（ASan 必红）；用池的块则前方 32 字节可读 ⇒
 *      既能走到"外来指针"分支，又不触发越界读（这正是宿主池该有的形态）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/core/mem（公共头）
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例退出时分配器恢复默认；池的块要么归还、要么明确登记为遗留
 *  线程:   单线程（另有一条用例专门验证"切换分配器时 Arena 仍在用"的并发路径）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（W-B 组：分配器注入五条契约的回归网）
 *      2026-10-23  rev2  池改为 A/B 双实例（"宿主换池"不再靠系统分配器 ⇒
 *                    跨池释放这条缺陷路径变成可断言的残留，而非进程崩溃）
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cstring>
#include <mutex>
#include <thread>

#include "XGUI/Core/Mem.h"

namespace {

/* ── 宿主内存池（静态缓冲；不用 malloc ⇒ lint L004 不适用） ───────────────── */

constexpr uint64_t kPoolMagic = 0x504F4F4C4D454D53ull; /* "POOLMEMS" */
constexpr size_t   kPoolHeader = 32;   /* 池块头 32 字节（内核前缀 16 + 余量 16） */
constexpr size_t   kPoolCapacity = 2u << 20;

/// 池块头（位于**交给内核的基址之前**）。
struct PoolHeader {
    uint64_t    magic;
    size_t      size;   /* 本块可用字节数（不含块头） */
    PoolHeader* next;   /* 空闲链表 */
    uint64_t    used;   /* 1 = 在用 */
};

/// 池的观测量（每个用例前清零）。
struct PoolCounters {
    int    allocCalls;
    int    releaseCalls;
    int    liveBlocks;
    size_t lastAllocSize;
    size_t biggestAlloc;
};

/// 一个池实例（静态存储 ⇒ 无系统分配 ⇒ 也不会被系统分配器误释放）。
struct Pool {
    unsigned char  storage[kPoolCapacity];
    unsigned char* bump;
    PoolHeader*    freeList;
    PoolCounters   counters;
};

Pool gPoolA;
Pool gPoolB;

std::mutex& poolMutex() {
    static std::mutex m;
    return m;
}

/// 从静态缓冲切出一块（空闲链表首次适配；没有就顺序切分）。
PoolHeader* poolTake(Pool* pool, size_t size) {
    const size_t need = (size + 15u) & ~static_cast<size_t>(15u);
    PoolHeader** link = &pool->freeList;
    while (*link != nullptr) {
        PoolHeader* h = *link;
        if (h->size >= need) {
            *link = h->next;
            h->next = nullptr;
            h->used = 1u;
            return h;
        }
        link = &h->next;
    }
    const size_t used = static_cast<size_t>(pool->bump - pool->storage);
    if (used + kPoolHeader + need > kPoolCapacity) {
        return nullptr;
    }
    PoolHeader* h = reinterpret_cast<PoolHeader*>(pool->bump);
    pool->bump += kPoolHeader + need;
    h->magic = kPoolMagic;
    h->size = need;
    h->next = nullptr;
    h->used = 1u;
    return h;
}

/// 池的注入点（语义同 XgAllocFn）：ptr==nullptr 且 size>0 ⇒ 分配；size==0 ⇒ 释放；
/// ptr!=nullptr 且 size>0 ⇒ 重分配。
void* poolAllocator(void* ptr, size_t size, void* user) {
    std::lock_guard<std::mutex> lock(poolMutex());
    Pool* pool = (user != nullptr) ? static_cast<Pool*>(user) : &gPoolA;
    if (size == 0) {
        if (ptr == nullptr) {
            return nullptr;
        }
        PoolHeader* h =
            reinterpret_cast<PoolHeader*>(static_cast<unsigned char*>(ptr) - kPoolHeader);
        if (h->magic != kPoolMagic) {
            /* 不是本池的块（外来指针）⇒ 不动它：宁可漏释放，也不碰别人的内存。 */
            return nullptr;
        }
        pool->counters.releaseCalls += 1;
        pool->counters.liveBlocks -= 1;
        h->used = 0u;
        h->next = pool->freeList;
        pool->freeList = h;
        return nullptr;
    }
    if (ptr == nullptr) {
        PoolHeader* h = poolTake(pool, size);
        if (h == nullptr) {
            return nullptr;
        }
        pool->counters.allocCalls += 1;
        pool->counters.liveBlocks += 1;
        pool->counters.lastAllocSize = size;
        if (size > pool->counters.biggestAlloc) {
            pool->counters.biggestAlloc = size;
        }
        return reinterpret_cast<unsigned char*>(h) + kPoolHeader;
    }
    PoolHeader* h = reinterpret_cast<PoolHeader*>(static_cast<unsigned char*>(ptr) - kPoolHeader);
    if (h->magic != kPoolMagic) {
        return nullptr;
    }
    if (h->size >= size) {
        return ptr; /* 原地够大 ⇒ 不动 */
    }
    PoolHeader* fresh = poolTake(pool, size);
    if (fresh == nullptr) {
        return nullptr;
    }
    std::memcpy(reinterpret_cast<unsigned char*>(fresh) + kPoolHeader, ptr, h->size);
    pool->counters.allocCalls += 1;
    pool->counters.liveBlocks += 1;
    pool->counters.lastAllocSize = size;
    if (size > pool->counters.biggestAlloc) {
        pool->counters.biggestAlloc = size;
    }
    h->used = 0u;
    h->next = pool->freeList;
    pool->freeList = h;
    pool->counters.releaseCalls += 1;
    pool->counters.liveBlocks -= 1;
    return reinterpret_cast<unsigned char*>(fresh) + kPoolHeader;
}

/// 切一块"宿主自有"的内存（内核从未经手）⇒ 用于构造外来指针。
void* poolHostBlock(Pool* pool, size_t size) {
    std::lock_guard<std::mutex> lock(poolMutex());
    PoolHeader* h = poolTake(pool, size);
    if (h == nullptr) {
        return nullptr;
    }
    pool->counters.allocCalls += 1;
    pool->counters.liveBlocks += 1;
    pool->counters.lastAllocSize = size;
    return reinterpret_cast<unsigned char*>(h) + kPoolHeader;
}

/// 池的观测量快照（加锁读 ⇒ 并发用例下 TSan 也干净）。
PoolCounters poolSnapshot(const Pool& pool) {
    std::lock_guard<std::mutex> lock(poolMutex());
    return pool.counters;
}

/// 清空池（每个用例前复位）。
void poolReset(Pool* pool) {
    std::lock_guard<std::mutex> lock(poolMutex());
    pool->freeList = nullptr;
    pool->bump = pool->storage;
    std::memset(pool->storage, 0, sizeof(pool->storage));
    std::memset(&pool->counters, 0, sizeof(pool->counters));
}

/// 用例级守卫：进入时装上池 A，退出时恢复默认分配器。
class AllocatorScope {
public:
    AllocatorScope() {
        poolReset(&gPoolA);
        poolReset(&gPoolB);
        XgMem_SetAllocator(poolAllocator, &gPoolA);
    }
    ~AllocatorScope() {
        XgMem_SetAllocator(nullptr, nullptr);
    }
    AllocatorScope(const AllocatorScope&) = delete;
    AllocatorScope& operator=(const AllocatorScope&) = delete;
};

/// 统计快照。
XgMemStats snapshot() {
    XgMemStats stats = {};
    XgMem_Stats(&stats);
    return stats;
}

} // namespace

/* ── ① 注入点是否被所有分配路径使用 ─────────────────────────────────────── */

XG_TEST(CoreMemAlloc, InjectedAllocatorServesGeneralHeap) {
    AllocatorScope scope;
    const XgMemStats before = snapshot();
    void* p = nullptr;
    CHECK_EQ(XgMem_Alloc(1000, &p), static_cast<long long>(XG_OK));
    CHECK(p != nullptr);
    /* 注入分配器看到的尺寸 = 用户请求 + 16 字节尺寸前缀（公共头承诺） */
    CHECK_EQ(poolSnapshot(gPoolA).lastAllocSize, 1016u);
    /* 引擎口径不含前缀 ⇒ 两个口径**每块差 16 字节**是刻意的 */
    CHECK_EQ(snapshot().liveBytes - before.liveBytes, 1000);
    CHECK_EQ(poolSnapshot(gPoolA).liveBlocks, 1);
    XgMem_Free(p);
    /* 释放必须回到**同一个**分配器（宿主池无旁路） */
    CHECK_EQ(poolSnapshot(gPoolA).releaseCalls, 1);
    CHECK_EQ(poolSnapshot(gPoolA).liveBlocks, 0);
    CHECK_EQ(snapshot().liveBytes, before.liveBytes);
}

XG_TEST(CoreMemAlloc, InjectedAllocatorServesArenaBlocks) {
    AllocatorScope scope;
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), static_cast<long long>(XG_OK));
    void* p = nullptr;
    CHECK_EQ(XgArena_Alloc(arena, 4096, &p), static_cast<long long>(XG_OK));
    const PoolCounters c = poolSnapshot(gPoolA);
    /* 控制块 + 首块都来自注入的池 ⇒ 没有任何一条路径绕开注入点 */
    CHECK(c.allocCalls >= 2);
    /* 首块不小于 64 KiB（11 篇 §3.3：首块最小 64 KiB）⇒ 大块也走注入点 */
    CHECK(c.biggestAlloc >= 64u * 1024u);
    XgArena_Destroy(arena);
    CHECK_EQ(poolSnapshot(gPoolA).liveBlocks, 0);
}

/* ── ② 统计口径 ──────────────────────────────────────────────────────────── */

XG_TEST(CoreMemAlloc, ReallocAccountingMatchesDocumentedCaliber) {
    AllocatorScope scope;
    const XgMemStats before = snapshot();
    void* p = nullptr;
    CHECK_EQ(XgMem_Alloc(1000, &p), static_cast<long long>(XG_OK));
    CHECK_EQ(poolSnapshot(gPoolA).lastAllocSize, 1016u);
    const XgMemStats afterAlloc = snapshot();
    CHECK_EQ(afterAlloc.liveBytes - before.liveBytes, 1000);
    CHECK_EQ(afterAlloc.allocCount - before.allocCount, 1);

    void* q = nullptr;
    CHECK_EQ(XgMem_Realloc(p, 4000, &q), static_cast<long long>(XG_OK));
    CHECK_EQ(poolSnapshot(gPoolA).lastAllocSize, 4016u);
    const XgMemStats afterRealloc = snapshot();
    /* 差额调整（+3000），不是"只加不减"（+4000）也不是"只增不减" */
    CHECK_EQ(afterRealloc.liveBytes - afterAlloc.liveBytes, 3000);
    /* realloc 计一次分配、**不计**释放 */
    CHECK_EQ(afterRealloc.allocCount - afterAlloc.allocCount, 1);
    CHECK_EQ(afterRealloc.freeCount - afterAlloc.freeCount, 0);
    XgMem_Free(q);
    CHECK_EQ(snapshot().liveBytes, before.liveBytes);
}

XG_TEST(CoreMemAlloc, ArenaLiveBytesCountsRealFootprint) {
    const int64_t base = snapshot().arenaLiveBytes;
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), static_cast<long long>(XG_OK));
    void* p = nullptr;
    CHECK_EQ(XgArena_Alloc(arena, 100, &p), static_cast<long long>(XG_OK));
    const int64_t after = snapshot().arenaLiveBytes;
    /* 首块**数据区**是 64 KiB；真实占用还含块头与 Arena 控制块 ⇒ 必须 > 64 KiB
     * （只算数据区 ⇒ 看板看到的不是引擎真正占走的字节） */
    CHECK(after - base > 64 * 1024);
    XgArena_Destroy(arena);
    CHECK_EQ(snapshot().arenaLiveBytes, base);
}

XG_TEST(CoreMemAlloc, ArenaUsedCountsBytesHandedOutAcrossBlocks) {
    AllocatorScope scope;
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), static_cast<long long>(XG_OK));
    void* first = nullptr;
    void* second = nullptr;
    /* 第一次分配大到撑爆首块（首块最小 64 KiB）⇒ 第二块必须另起 */
    CHECK_EQ(XgArena_Alloc(arena, 100u * 1024u, &first), static_cast<long long>(XG_OK));
    CHECK_EQ(XgArena_Alloc(arena, 100u, &second), static_cast<long long>(XG_OK));
    CHECK(first != nullptr);
    CHECK(second != nullptr);
    size_t used = 0;
    size_t peak = 0;
    XgArena_AskUsage(arena, &used, &peak);
    /* used = **跨块累计**的已交出字节（100 KiB + 104；按 8 字节对齐）
     * ⇒ 只报"当前块"会在多块时漏报一大截 */
    CHECK_EQ(used, 100u * 1024u + 104u);
    /* peak 是 used 的历史峰值 ⇒ 两者必须同量纲 */
    CHECK_EQ(peak, used);
    XgArena_Reset(arena);
    size_t usedAfterReset = 1;
    size_t peakAfterReset = 0;
    XgArena_AskUsage(arena, &usedAfterReset, &peakAfterReset);
    /* Reset 后已交出字节归零（此前指针全部失效），峰值按契约保持 */
    CHECK_EQ(usedAfterReset, 0u);
    CHECK_EQ(peakAfterReset, peak);
    XgArena_Destroy(arena);
}

/* ── ③ 切换分配器（恢复默认 / Arena 存活时切换） ─────────────────────────── */

XG_TEST(CoreMemAlloc, NullAllocatorRestoresDefault) {
    AllocatorScope scope;
    void* p = nullptr;
    CHECK_EQ(XgMem_Alloc(64, &p), static_cast<long long>(XG_OK));
    const int poolAllocs = poolSnapshot(gPoolA).allocCalls;
    CHECK(poolAllocs >= 1);
    /* 传 NULL ⇒ 恢复默认分配器（malloc/free） */
    CHECK_EQ(XgMem_SetAllocator(nullptr, nullptr), static_cast<long long>(XG_OK));
    void* q = nullptr;
    CHECK_EQ(XgMem_Alloc(64, &q), static_cast<long long>(XG_OK));
    /* 新块**不再**来自池 ⇒ 默认分配器确实回到了注入点 */
    CHECK_EQ(poolSnapshot(gPoolA).allocCalls, poolAllocs);
    XgMem_Free(q);
    /* 把池装回去再释放 p（按公共头契约，切换后不得再释放"旧分配器"的遗留内存） */
    XgMem_SetAllocator(poolAllocator, &gPoolA);
    XgMem_Free(p);
    CHECK_EQ(poolSnapshot(gPoolA).liveBlocks, 0);
}

XG_TEST(CoreMemAlloc, ArenaMemoryIsReleasedByItsOwnAllocator) {
    AllocatorScope scope;
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), static_cast<long long>(XG_OK));
    void* p = nullptr;
    CHECK_EQ(XgArena_Alloc(arena, 4096, &p), static_cast<long long>(XG_OK));
    CHECK(poolSnapshot(gPoolA).liveBlocks >= 2); /* 控制块 + 首块 */
    /* 宿主换池：注入点从池 A 切到池 B（Arena 仍然活着） */
    CHECK_EQ(XgMem_SetAllocator(poolAllocator, &gPoolB), static_cast<long long>(XG_OK));
    XgArena_Destroy(arena);
    /* Arena 的块必须回到**它自己的池** ⇒ 宿主池不被污染（否则池里留下野块，
     * 宿主后续复用即读到别人的内存；池 B 也会收到不属于自己的指针） */
    CHECK_EQ(poolSnapshot(gPoolA).liveBlocks, 0);
    CHECK_EQ(poolSnapshot(gPoolB).liveBlocks, 0);
    CHECK(poolSnapshot(gPoolA).releaseCalls >= 2);
}

/* ── ④ 并发：切换分配器与 Arena 使用并行 ─────────────────────────────────── */

XG_TEST(CoreMemAlloc, SwitchingAllocatorWhileArenaIsAliveKeepsPoolIntact) {
    AllocatorScope scope;
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), static_cast<long long>(XG_OK));

    std::thread toggler([]() {
        for (int i = 0; i < 200; ++i) {
            XgMem_SetAllocator(poolAllocator, &gPoolA);
            XgMem_SetAllocator(poolAllocator, &gPoolB);
        }
    });
    std::thread worker([arena]() {
        for (int i = 0; i < 200; ++i) {
            void* p = nullptr;
            if (XgArena_Alloc(arena, 1024, &p) == XG_OK) {
                std::memset(p, 0xA5, 1024);
            }
        }
    });
    toggler.join();
    worker.join();

    XgArena_Destroy(arena);
    /* 每个块都回到创建它的分配器 ⇒ 两个池里都不留野块（并发切换也不污染） */
    CHECK_EQ(poolSnapshot(gPoolA).liveBlocks, 0);
    CHECK_EQ(poolSnapshot(gPoolB).liveBlocks, 0);
}

/* ── ⑤ 外来指针（宿主误用） ──────────────────────────────────────────────── */

XG_TEST(CoreMemAlloc, ForeignPointerIsHandedBackToTheAllocator) {
    AllocatorScope scope;
    /* 宿主自己的块（内核从未经手）⇒ 前方 32 字节可读 ⇒ 前缀校验不越界 */
    void* hostBlock = poolHostBlock(&gPoolA, 64);
    CHECK(hostBlock != nullptr);
    const int64_t liveBefore = snapshot().liveBytes;
    const int64_t allocBefore = snapshot().allocCount;
    const int releasesBefore = poolSnapshot(gPoolA).releaseCalls;

    XgMem_Free(hostBlock);

    /* 外来指针从未被计入 liveBytes ⇒ 释放它不得凭空销数 */
    CHECK_EQ(snapshot().liveBytes, liveBefore);
    CHECK_EQ(snapshot().allocCount, allocBefore);
    /* 但必须**原样交给分配器**（宿主自己的池自己认得它） */
    CHECK_EQ(poolSnapshot(gPoolA).releaseCalls, releasesBefore + 1);
    CHECK_EQ(poolSnapshot(gPoolA).liveBlocks, 0);
}
