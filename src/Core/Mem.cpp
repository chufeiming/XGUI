/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Mem.cpp
 *  模块:   core（L0 底座） / mem（内存与 Arena）
 *  职责:   分配器注入、通用堆接口、作用域 Arena 与内存统计
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **Arena 用块链 + 游标，不做空闲链合并**：Arena 的语义是"整体释放"，
 *      单块 free 本就不支持，因此不需要空闲链——这正是刻意的取舍：
 *      省掉空闲链就省掉了碎片合并的全部复杂度，而操作级作用域整体释放已经
 *      杜绝了"泄漏"这一类 bug。
 *
 *      **块增长按 1.5 倍而非 2 倍**：2 倍在瞬时大分配（如一次离屏渲染缓冲）后
 *      会留下大量空置；1.5 倍在"分配次数多、单块不大"的典型 GUI 负载下碎片
 *      更少。两种策略的差异在小对象密集的渲染路径上可测，故此处固定为 1.5。
 *      配额在分配前检查，不在分配后补救：配额是第一道防炸弹闸门，
 *      必须在拿到指针之前拦截，否则"已分配超限内存"本身就是问题。
 *
 *      **通用堆用尺寸前缀（size prefix）自证块大小**：每块通用堆内存的头
 *      16 字节记录该块的用户请求尺寸，用户指针 = 基址 + 16。理由：分配器
 *      语义里"块有多大"只在分配那一刻可见，释放时无从得知 ⇒ liveBytes 只能
 *      单调递增，"泄漏看板"必然假阳性（越用越涨 ⇒ 必然"泄漏"）。尺寸前缀把
 *      "这块多大"变成可自证的事实，释放扣减、重分配按差额都是精确的。
 *      代价（宿主可见）见 kSizePrefix 处的登记。
 *------------------------------------------------------------------------------
 *  依赖:   core/mem
 *  导出:   XgMem_*、XgArena_*
 *  不变量: Arena 每次分配 8 字节对齐；块占用 <= capacity（capacity>0 时）；
 *          通用堆每块带 16 字节尺寸前缀，liveBytes == 存活块用户请求尺寸之和；
 *          Arena 块与 Arena 控制块**始终由创建它们的分配器释放**（切换分配器不换归还人）；
 *          AskUsage.used == 已交出字节（跨块累计），AskUsage.peak == 其历史峰值
 *  线程:   ctx-confined（Arena）；XgMem_Alloc 等为 thread-safe
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *      2026-10-21  rev2  修 liveBytes 只增不减：引入尺寸前缀，释放扣减、
 *                    重分配按差额（rev1 的 liveBytes 是单调递增的假指标）
 *      2026-10-23  rev3  「说明」段数收敛：4→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *      2026-10-23  rev4  Arena 口径与归属修正（W-B）：块/控制块自带分配器归属
 *                    （切换分配器后原路归还，不再污染宿主池）；AskUsage.used
 *                    改为**跨块累计的已交出字节**、peak 取其历史峰值（原口径下
 *                    多块时 used 漏报、peak 与 used 不同量纲）；arenaLiveBytes
 *                    改为 Arena 的**真实占用**（块头 + 数据区 + 控制块）
 *============================================================================*/
#include "XGUI/Core/Mem.h"

#include <stdlib.h>
#include <string.h>

#include <atomic>
#include <mutex>
#include <vector>

namespace {

/* ── 默认分配器 ─────────────────────────────────────────────────────────── */
void* defaultAlloc(void* ptr, size_t size, void* user) {
    (void)user;
    if (size == 0) {
        free(ptr);
        return nullptr;
    }
    return realloc(ptr, size);
}

/* ── 进程级分配器状态（可注入） ─────────────────────────────────────────── */
std::mutex& allocMutex() {
    static std::mutex m;
    return m;
}

XgAllocFn gAllocFn = defaultAlloc;
void*     gAllocUser = nullptr;

/* ── 统计计数 ───────────────────────────────────────────────────────────── */
std::atomic<int64_t> gAllocCount{0};
std::atomic<int64_t> gFreeCount{0};
std::atomic<int64_t> gLiveBytes{0};
std::atomic<int64_t> gPeakBytes{0};
std::atomic<int64_t> gArenaCount{0};
std::atomic<int64_t> gArenaLiveBytes{0};
std::atomic<int64_t> gOverLimitCount{0};

/* ── 尺寸前缀（size prefix） ────────────────────────────────────────────────
 * 每块**通用堆**内存的头 16 字节存放该块的用户请求尺寸，用户指针 = 基址 + 16。
 *
 * **为什么必须有它**：通用堆接口没有"查询块尺寸"的能力（原分配器语义里
 * size 只在分配那一刻可见），于是释放时无从扣减 liveBytes、重分配时也无从
 * 扣减旧尺寸 ⇒ liveBytes 只能单调递增——而 liveBytes 是**公开的诊断接口**
 * （宿主泄漏看板据此判泄漏），单调递增必然产生假阳性。
 * 尺寸前缀把"这块多大"变成**可自证的事实**：释放扣减、重分配按差额皆精确。
 *
 * **代价（必须诚实登记，宿主可见）**：
 *   · 注入分配器看到的尺寸 = 用户请求尺寸 + 16（内核的簿记开销）；
 *   · 宿主内存池的"最大块尺寸"须留 16 字节余量；
 *   · 8/16 字节对齐保证**不受影响**（16 是 8 与 16 的倍数）；仅 32 字节对齐
 *     的宿主会失去该保证（罕见）。
 *
 * **为什么是 16 而不是 8**：8 字节前缀会让用户指针退化为 8 字节对齐，在
 * ARM 等平台上打破"用户数据按 16 字节对齐"的隐含预期（对齐故障）。
 * ---------------------------------------------------------------------- */
constexpr size_t kSizePrefix = 16;
constexpr uint64_t kSizePrefixMagic = 0x584755494D454D53ull; /* "XGUIMEMS" */

struct SizePrefix {
    uint64_t magic;
    uint64_t size;
};

static_assert(sizeof(SizePrefix) == kSizePrefix, "尺寸前缀必须恰好 16 字节");

/// 写入尺寸前缀（base：分配器返回的基址）。
void writeSizePrefix(void* base, size_t size) {
    SizePrefix p;
    p.magic = kSizePrefixMagic;
    p.size = static_cast<uint64_t>(size);
    memcpy(base, &p, sizeof(p));
}

/// 读出尺寸前缀；magic 不匹配 ⇒ 该指针不是本层发出去的（外来指针）。
bool readSizePrefix(const void* base, size_t* size) {
    SizePrefix p;
    memcpy(&p, base, sizeof(p));
    if (p.magic != kSizePrefixMagic) {
        return false;
    }
    *size = static_cast<size_t>(p.size);
    return true;
}

/// 刷新峰值水位（只增不减；并发下取"至少有一次被观测到的最大值"）。
void updatePeak(int64_t live) {
    int64_t peak = gPeakBytes.load(std::memory_order_relaxed);
    while (live > peak && !gPeakBytes.compare_exchange_weak(peak, live, std::memory_order_relaxed)) {
        /* 循环直到写入成功或被更大的值抢先 */
    }
}

/// 内存块链表节点（Arena 内部）
///
/// ⚠ **块自带"创建它的分配器"**（ownerFn/ownerUser）：宿主中途切换分配器时，
///   旧块若交给**新**分配器释放，等于把不属于它的内存塞进宿主的池子
///   ⇒ 宿主池被污染（且崩溃点离现场很远，极难定位）。故块记住自己的归属，
///   释放时**原路归还**。
struct ArenaBlock {
    ArenaBlock* next;
    size_t      size;
    XgAllocFn   ownerFn;   /* 创建本块的分配器（切换后仍由它释放） */
    void*       ownerUser; /* 同上：宿主上下文 */
    /* 实际数据紧随其后（8 字节对齐由下方偏移保证） */
};

constexpr size_t kAlign = 8;

size_t alignUp(size_t v) {
    return (v + (kAlign - 1u)) & ~(kAlign - 1u);
}

/* ── 内部原始分配入口（一律走注入分配器） ─────────────────────────────────
 * ⚠ **Arena 曾绕过注入分配器直连 malloc**——那意味着宿主注入了内存池之后，
 *   Arena 仍然从系统堆上拿块，"宿主池无旁路"的契约是假的（本次实测发现）。
 *   故 Arena 的所有块分配/释放都改走这里。
 * ---------------------------------------------------------------------- */
void* memRawAlloc(size_t size) {
    XgAllocFn fn;
    void* user;
    {
        std::lock_guard<std::mutex> lock(allocMutex());
        fn = gAllocFn;
        user = gAllocUser;
    }
    return fn(nullptr, size, user);
}

/// 分配器的"归属"快照（函数 + 宿主上下文）。
///
/// **为什么需要它**：块必须记住"创建它的分配器"⇒ 宿主中途切换分配器时，
/// 旧块仍由旧分配器释放（否则宿主池被污染）。
struct AllocOwner {
    XgAllocFn fn;
    void*     user;
};

/// 分配一块内存，**同时**记录实际使用的分配器（两者必须来自同一次读取）。
void* memRawAllocOwned(size_t size, AllocOwner* owner) {
    XgAllocFn fn;
    void* user;
    {
        std::lock_guard<std::mutex> lock(allocMutex());
        fn = gAllocFn;
        user = gAllocUser;
    }
    if (owner != nullptr) {
        owner->fn = fn;
        owner->user = user;
    }
    return fn(nullptr, size, user);
}

/// 用**块自己的**分配器释放（归属快照来自块的记录，不是当前全局值）。
void memRawFreeOwned(const AllocOwner& owner, void* ptr) {
    owner.fn(ptr, 0, owner.user);
}

void* memRawRealloc(void* ptr, size_t size) {
    XgAllocFn fn;
    void* user;
    {
        std::lock_guard<std::mutex> lock(allocMutex());
        fn = gAllocFn;
        user = gAllocUser;
    }
    return fn(ptr, size, user);
}

void memRawFree(void* ptr) {
    XgAllocFn fn;
    void* user;
    {
        std::lock_guard<std::mutex> lock(allocMutex());
        fn = gAllocFn;
        user = gAllocUser;
    }
    fn(ptr, 0, user);
}

} // namespace

/* ── Arena 的具体布局（头文件对外不透明） ───────────────────────────────── */
struct XgArena {
    ArenaBlock* first;
    ArenaBlock* current;
    size_t      capacity;   /* 配额上限；0 = 不限 */
    size_t      blockBytes; /* 已分配**块**的数据区字节数（块占用，配额按它算） */
    size_t      handedOut;  /* 已交出调用方的字节数（跨块累计；= AskUsage.used） */
    size_t      peak;       /* handedOut 的历史峰值（Reset 不清零） */
    size_t      blockSize;  /* 下一块的目标大小 */
    size_t      blockOffset;/* 当前块内已用偏移 */
    AllocOwner  owner;      /* 创建本 Arena 控制块的分配器（切换后仍由它释放） */
    bool        failed;
};

namespace {

/// 追加一个新块到 Arena（失败时置 failed 标志并返回 false）
bool arenaGrow(XgArena* arena, size_t need) {
    size_t want = arena->blockSize;
    if (want < need) {
        want = need;
    }
    /* 1.5 倍增长；下限 64 KiB，避免碎片化小块 */
    if (arena->blockSize == 0) {
        want = need < (64u * 1024u) ? (64u * 1024u) : need;
    } else {
        arena->blockSize = arena->blockSize + arena->blockSize / 2u;
        want = arena->blockSize;
        if (want < need) {
            want = need;
        }
    }
    /* 配额检查在分配之前（见文件头说明） */
    if (arena->capacity != 0 && arena->blockBytes + want > arena->capacity) {
        gOverLimitCount.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    AllocOwner owner = {};
    ArenaBlock* block =
        static_cast<ArenaBlock*>(memRawAllocOwned(sizeof(ArenaBlock) + want, &owner));
    if (block == nullptr) {
        gOverLimitCount.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    block->next = nullptr;
    block->size = want;
    block->ownerFn = owner.fn;
    block->ownerUser = owner.user;
    if (arena->first == nullptr) {
        arena->first = block;
    } else {
        arena->current->next = block;
    }
    arena->current = block;
    arena->blockBytes += want;
    arena->blockOffset = 0;
    /* arenaLiveBytes = Arena 的**真实占用**（块头 + 数据区）⇒ 看板看的是真账，
     * 而非"只算数据区"的近似值（块头也是从宿主分配器拿走的字节）。 */
    gArenaLiveBytes.fetch_add(static_cast<int64_t>(sizeof(ArenaBlock) + want),
                              std::memory_order_relaxed);
    return true;
}

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 分配器注入与通用堆
 * ──────────────────────────────────────────────────────────────────────── */

XgStatus XgMem_SetAllocator(XgAllocFn fn, void* user) {
    std::lock_guard<std::mutex> lock(allocMutex());
    gAllocFn = (fn != nullptr) ? fn : defaultAlloc;
    gAllocUser = user;
    return XG_OK;
}

XgStatus XgMem_Alloc(size_t size, void** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (size == 0) {
        *out = nullptr;
        return XG_OK;
    }
    if (size > SIZE_MAX - kSizePrefix) {
        /* 加尺寸前缀会溢出 ⇒ 必然分配失败，直接判 OOM（不碰分配器） */
        return XG_OOM;
    }
    void* base = memRawAlloc(size + kSizePrefix);
    if (base == nullptr) {
        return XG_OOM;
    }
    writeSizePrefix(base, size);
    gAllocCount.fetch_add(1, std::memory_order_relaxed);
    const int64_t live = gLiveBytes.fetch_add(static_cast<int64_t>(size), std::memory_order_relaxed) +
                         static_cast<int64_t>(size);
    updatePeak(live);
    *out = static_cast<char*>(base) + kSizePrefix;
    return XG_OK;
}

XgStatus XgMem_Realloc(void* ptr, size_t size, void** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (size == 0) {
        XgMem_Free(ptr);
        *out = nullptr;
        return XG_OK;
    }
    if (ptr == nullptr) {
        /* 文档契约：NULL 等价 Alloc */
        return XgMem_Alloc(size, out);
    }
    if (size > SIZE_MAX - kSizePrefix) {
        return XG_OOM;
    }
    void* base = static_cast<char*>(ptr) - kSizePrefix;
    size_t oldSize = 0;
    if (!readSizePrefix(base, &oldSize)) {
        /* 外来指针：本层从未把它计入 liveBytes ⇒ 也不改 liveBytes（不凭空
         * 造数也不凭空销数），只按原语义交给分配器重分配。 */
        void* p = memRawRealloc(ptr, size);
        if (p == nullptr) {
            return XG_OOM;
        }
        gAllocCount.fetch_add(1, std::memory_order_relaxed);
        *out = p;
        return XG_OK;
    }
    void* newBase = memRawRealloc(base, size + kSizePrefix);
    if (newBase == nullptr) {
        /* 原块与其尺寸前缀保持有效（Realloc 失败语义） */
        return XG_OOM;
    }
    writeSizePrefix(newBase, size);
    gAllocCount.fetch_add(1, std::memory_order_relaxed);
    /* liveBytes 按**差额**调整：减旧尺寸、加新尺寸（不是"只加不减"） */
    const int64_t delta = static_cast<int64_t>(size) - static_cast<int64_t>(oldSize);
    const int64_t live = gLiveBytes.fetch_add(delta, std::memory_order_relaxed) + delta;
    updatePeak(live);
    *out = static_cast<char*>(newBase) + kSizePrefix;
    return XG_OK;
}

void XgMem_Free(void* ptr) {
    if (ptr == nullptr) {
        return;
    }
    void* base = static_cast<char*>(ptr) - kSizePrefix;
    size_t size = 0;
    if (readSizePrefix(base, &size)) {
        memRawFree(base);
        gFreeCount.fetch_add(1, std::memory_order_relaxed);
        gLiveBytes.fetch_sub(static_cast<int64_t>(size), std::memory_order_relaxed);
        return;
    }
    /* 外来指针：不是本层发出去的 ⇒ 不扣减 liveBytes（扣了就是凭空销数），
     * 且**按原样归还**——不把 ptr-16 当基址释放，否则会破坏堆。 */
    memRawFree(ptr);
    gFreeCount.fetch_add(1, std::memory_order_relaxed);
}

XgStatus XgMem_Stats(XgMemStats* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->allocCount = gAllocCount.load(std::memory_order_relaxed);
    out->freeCount = gFreeCount.load(std::memory_order_relaxed);
    out->liveBytes = gLiveBytes.load(std::memory_order_relaxed);
    out->peakBytes = gPeakBytes.load(std::memory_order_relaxed);
    out->arenaCount = gArenaCount.load(std::memory_order_relaxed);
    out->arenaLiveBytes = gArenaLiveBytes.load(std::memory_order_relaxed);
    out->overLimitCount = gOverLimitCount.load(std::memory_order_relaxed);
    return XG_OK;
}

XgStatus XgMem_ResetStats(void) {
    gAllocCount.store(0, std::memory_order_relaxed);
    gFreeCount.store(0, std::memory_order_relaxed);
    gOverLimitCount.store(0, std::memory_order_relaxed);
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * Arena
 * ──────────────────────────────────────────────────────────────────────── */

XgStatus XgArena_Create(size_t capacity, XgArena** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    AllocOwner owner = {};
    XgArena* arena = static_cast<XgArena*>(memRawAllocOwned(sizeof(XgArena), &owner));
    if (arena == nullptr) {
        return XG_OOM;
    }
    memset(arena, 0, sizeof(XgArena));
    arena->capacity = capacity;
    arena->blockSize = 0;
    arena->owner = owner;
    gArenaCount.fetch_add(1, std::memory_order_relaxed);
    /* 控制块也是从分配器拿走的字节 ⇒ 计入 arenaLiveBytes（真实占用口径） */
    gArenaLiveBytes.fetch_add(static_cast<int64_t>(sizeof(XgArena)), std::memory_order_relaxed);
    *out = arena;
    return XG_OK;
}

void XgArena_Destroy(XgArena* arena) {
    if (arena == nullptr) {
        return;
    }
    ArenaBlock* block = arena->first;
    while (block != nullptr) {
        ArenaBlock* next = block->next;
        gArenaLiveBytes.fetch_sub(static_cast<int64_t>(sizeof(ArenaBlock) + block->size),
                                  std::memory_order_relaxed);
        /* ⚠ **原路归还**：用**创建本块的**分配器释放（不是当前全局分配器）——
         *   宿主中途切换分配器时，旧块交给新分配器 ⇒ 宿主池被污染。 */
        memRawFreeOwned(AllocOwner{block->ownerFn, block->ownerUser}, block);
        block = next;
    }
    gArenaCount.fetch_sub(1, std::memory_order_relaxed);
    gArenaLiveBytes.fetch_sub(static_cast<int64_t>(sizeof(XgArena)), std::memory_order_relaxed);
    memRawFreeOwned(arena->owner, arena);
}

XgStatus XgArena_Alloc(XgArena* arena, size_t size, void** out) {
    if (arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (size == 0) {
        *out = nullptr;
        return XG_OK;
    }
    const size_t need = alignUp(size);
    if (arena->current == nullptr || arena->blockOffset + need > arena->current->size) {
        if (!arenaGrow(arena, need)) {
            return XG_OOM;
        }
    }
    char* base = reinterpret_cast<char*>(arena->current + 1);
    /* 块头尺寸 sizeof(ArenaBlock) 已是 8 的倍数（指针+size_t+归属），故 base 已对齐 */
    *out = base + arena->blockOffset;
    arena->blockOffset += need;
    /* **已交出字节**跨块累计（原先只记"当前块内偏移"⇒ 多块时 used 会漏报）；
     * 峰值取它的历史最大值 ⇒ used 与 peak 终于在同一口径上（peak 是 used 的峰）。 */
    arena->handedOut += need;
    if (arena->handedOut > arena->peak) {
        arena->peak = arena->handedOut;
    }
    return XG_OK;
}

void XgArena_Reset(XgArena* arena) {
    if (arena == nullptr) {
        return;
    }
    /* 释放除首块外的所有块，保留首块以复用（避免反复分配的抖动） */
    if (arena->first != nullptr) {
        ArenaBlock* block = arena->first->next;
        while (block != nullptr) {
            ArenaBlock* next = block->next;
            gArenaLiveBytes.fetch_sub(static_cast<int64_t>(sizeof(ArenaBlock) + block->size),
                                      std::memory_order_relaxed);
            memRawFreeOwned(AllocOwner{block->ownerFn, block->ownerUser}, block);
            block = next;
        }
        arena->first->next = nullptr;
        arena->current = arena->first;
        arena->blockOffset = 0;
    }
    /* 块占用不变（首块仍在），但**已交出字节归零**（此前取得的指针全部失效）；
     * 峰值按契约保持不变（配额审计要用）。 */
    arena->blockBytes = arena->first != nullptr ? arena->first->size : 0;
    arena->handedOut = 0;
}

void XgArena_AskUsage(const XgArena* arena, size_t* used, size_t* peak) {
    if (used != nullptr) {
        *used = arena != nullptr ? arena->handedOut : 0;
    }
    if (peak != nullptr) {
        *peak = arena != nullptr ? arena->peak : 0;
    }
}

XgStatus XgArena_SetCapacity(XgArena* arena, size_t capacity) {
    if (arena == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 配额按**块占用**算（不是"已交出字节"）⇒ 下限检查与配额同口径：
     * 新配额不得低于已经占住的块，否则下一块无处安放。 */
    if (capacity != 0 && arena->blockBytes > capacity) {
        return XG_RANGE;
    }
    arena->capacity = capacity;
    return XG_OK;
}
