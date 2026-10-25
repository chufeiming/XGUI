/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   RenderThread.cpp
 *  模块:   render（L4 渲染与合成） / internal（内部帧交接）
 *  职责:   sync/render 分离的帧交接实现：双缓冲槽位、发布/消费与背压
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **发布与取用都在同一把互斥量内**：sync 侧写完载荷（帧序号 ＋ 冻结的
 *      命令流 ＋ 脏区）后才把槽位状态置为 READY；render 侧在互斥量内取走槽位
 *      **并把载荷拷出来**，随后**脱锁**再做批处理/渲染图 ⇒ 互斥量的
 *      unlock/lock 给出 release/acquire 边 ⇒ 命令数组的写与读之间存在
 *      happens-before（10 篇 §3.1 条件 1 落地）。**脱锁后才做重活** ⇒ 光栅
 *      不阻塞 sync 侧发布。
 *
 *      **槽位状态用原子量做 CAS 迁移**（FREE→WRITING→READY→RENDERING→FREE）：
 *      状态迁移本身是原子的 ⇒ 即使在"去同步"模式下，槽位的独占性也不被破坏
 *      （不会两个线程同时录同一个槽）⇒ 阳性对照只破坏**载荷的可见性**，不制造
 *      内存破坏（那样判据就变成"崩溃"而不是"竞争"了）。
 *
 *      **背压＝顶掉未消费的 READY 槽**：没有空槽时，sync 侧 CAS 抢下一个还没
 *      被消费的 READY 槽（该帧作废、计数 +1、记诊断）⇒ 在途帧数恒 ≤ 2
 *      （**队列有界**），且"只保留最新"（07 篇 §9.3）。抢不到 READY 槽时
 *      （另一个槽正被消费）才**等**它归还 ⇒ 等待有界（消费方总会归还）。
 *------------------------------------------------------------------------------
 *  依赖:   core/diag、core/mem、core/status、core/thread、render/damage、
 *          render/paintcmd、render/paintsink、render/rendergraph、
 *          render/internal/batch（同层与向下；**不依赖任何更高层**）
 *  导出:   XgRenderThread_Create/Destroy/BeginFrame/CommitFrame/RenderOne/
 *          Start/Stop/AskStats/SetHandoffMode、XgRenderFrame_Digest
 *  不变量: 在途帧数 ≤ 2；帧序号单调递增；渲染顺序 = 发布顺序的子序列；
 *          被顶掉的帧必被计数；观察者回调在 render 侧被调用
 *  线程:   交接对象 thread-safe；PaintSink/Arena 归 sync 侧、批处理与渲染图
 *          缓冲归 render 侧（皆 ctx-confined ⇒ 互不共享可变状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：sync/render 分离的帧交接 ＋ 背压丢弃中间帧）
 *============================================================================*/
#include "Render/Internal/RenderThread.h"

#include <string.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <new>
#include <thread>

#include "Render/Internal/Batch.h"
#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Render/RenderGraph.h"

namespace {

/// 槽位数（双缓冲；07 篇 §9.3「环形缓冲 ＋ 原子索引」）。
constexpr uint32_t kSlotCount = 2u;

/// 单槽 arena 配额（命令流 ＋ 绘制状态栈；仅是配额，不预分配）。
constexpr size_t kSlotArenaBytes = 16u * 1024u * 1024u;

/// render 侧工作 arena 配额（渲染图；仅是配额，不预分配）。
constexpr size_t kRenderArenaBytes = 4u * 1024u * 1024u;

/// 渲染线程的轮询步长（毫秒；用于定期检查停止标志）。
constexpr int32_t kPollIntervalMs = 20;

/// 帧槽（一个命令流缓冲）。
struct FrameSlot {
    XgArena*         arena{nullptr};  ///< 槽的 arena（sync 侧独占）
    XgPaintSink*     sink{nullptr};   ///< 录制接收端（sync 侧独占）
    XgPaintCmdStream stream{};        ///< 冻结后的不可变快照（发布后只读）
    XgDamageRect     damages[XG_RENDER_THREAD_MAX_DAMAGE]{};
    uint32_t         damageCount{0u};
    uint64_t         seq{0u};
    std::atomic<int> state{XG_FRAME_SLOT_FREE};  ///< XgFrameSlotState
};

/// FNV-1a 64 位摘要累加器（**只混值字段**：指针身份随运行变化 ⇒ 不可纳入）。
class Digest {
public:
    /// 混入一个 64 位值。
    void mixU64(uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            hash_ ^= (v >> (i * 8)) & 0xFFu;
            hash_ *= 1099511628211ull;
        }
    }
    /// 混入一个 32 位无符号值。
    void mixU32(uint32_t v) { mixU64(static_cast<uint64_t>(v)); }
    /// 混入一个 32 位有符号值（按位混入，避免符号扩展差异）。
    void mixI32(int32_t v) { mixU64(static_cast<uint64_t>(static_cast<uint32_t>(v))); }
    /// 混入一个浮点值（按位混入 ⇒ -0.0 与 0.0 可区分，且不依赖比较语义）。
    void mixF32(float f) {
        uint32_t bits = 0u;
        memcpy(&bits, &f, sizeof(bits));
        mixU64(static_cast<uint64_t>(bits));
    }
    /// 取当前摘要。
    uint64_t value() const { return hash_; }

private:
    uint64_t hash_{1469598103934665603ull};  ///< FNV-1a 偏移基
};

/// 混入矩形（设备空间）。
void mixRect(Digest& d, const XgRectI& r) {
    d.mixI32(r.origin.x);
    d.mixI32(r.origin.y);
    d.mixI32(r.size.width);
    d.mixI32(r.size.height);
}

/// 混入绘制状态（**不含画刷/画笔指针身份** ⇒ 摘要可复现）。
void mixState(Digest& d, const XgPaintState& s) {
    d.mixF32(s.transform.m00);
    d.mixF32(s.transform.m01);
    d.mixF32(s.transform.m02);
    d.mixF32(s.transform.m10);
    d.mixF32(s.transform.m11);
    d.mixF32(s.transform.m12);
    d.mixU32(s.blend);
    d.mixU32(s.clipId);
    d.mixF32(s.opacity);
    d.mixU32(s.aaMode);
}

/// 混入资源引用（句柄 ＋ 版本 ⇒ 资源换代会被摘要看见）。
void mixRef(Digest& d, const XgPaintRef& ref) {
    d.mixU64(static_cast<uint64_t>(ref.handle));
    d.mixU32(ref.version);
    d.mixU32(static_cast<uint32_t>(ref.kind));
}

/// 两个矩形的并集（空矩形按"无约束"处理 ⇒ 结果取另一个）。
XgRectI unionRect(const XgRectI& a, const XgRectI& b) {
    if (a.size.width <= 0 || a.size.height <= 0) {
        return b;
    }
    if (b.size.width <= 0 || b.size.height <= 0) {
        return a;
    }
    const int32_t x0 = (a.origin.x < b.origin.x) ? a.origin.x : b.origin.x;
    const int32_t y0 = (a.origin.y < b.origin.y) ? a.origin.y : b.origin.y;
    const int32_t x1 = (a.origin.x + a.size.width > b.origin.x + b.size.width)
                           ? a.origin.x + a.size.width
                           : b.origin.x + b.size.width;
    const int32_t y1 = (a.origin.y + a.size.height > b.origin.y + b.size.height)
                           ? a.origin.y + a.size.height
                           : b.origin.y + b.size.height;
    XgRectI out = XgRectI_Make(x0, y0, x1 - x0, y1 - y0);
    return out;
}

/// 更新"观测到的最大值"（CAS 循环 ⇒ 两个模式下都无竞争）。
void updateMax(std::atomic<uint64_t>& target, uint64_t value) {
    uint64_t current = target.load(std::memory_order_relaxed);
    while (value > current &&
           !target.compare_exchange_weak(current, value, std::memory_order_relaxed,
                                         std::memory_order_relaxed)) {
        /* current 已被 CAS 刷新 ⇒ 循环重试 */
    }
}

/// 取交接模式的**原始整数值**（**UB-free**：只读对象表示的字节）。
///
/// ⚠ **为什么不能直接对枚举取值**：C++ [dcl.enum]p8 规定无固定底层类型的枚举
///   其值集为最小位宽整数类型的值、[expr.static.cast]p10 规定越界值转该枚举
///   为 UB ⇒ **对越界枚举值做取值（load）本身就是 UB** ⇒ 公共面是纯 C ABI，
///   调用方可以传任意位模式 ⇒ 范围判定只能**按对象表示的字节**取整数再比
///   （与 PresentDecision.h 的 `XgPresent_RawMode` 同一口径）。
uint32_t rawHandoffMode(const XgRenderHandoffMode* mode) {
    uint32_t raw = 0u;
    memcpy(&raw, mode, sizeof(raw));
    return raw;
}

/// 释放前 `count` 个槽的 arena（构造中途失败时的清理路径）。
void releaseSlots(XgRenderThread* rt, uint32_t count);

} // namespace

/* ────────────────────────────────────────────────────────────────────────────
 *  帧交接对象
 * ──────────────────────────────────────────────────────────────────────────── */

/// 帧交接对象（布局私有；由堆承载）。
struct XgRenderThread {
    FrameSlot slots[kSlotCount];

    std::mutex mutex;             ///< 保护槽位状态迁移与载荷拷贝
    std::condition_variable frameCv;  ///< render 侧等帧
    std::condition_variable slotCv;   ///< sync 侧等空槽

    std::atomic<bool>     stopping{false};
    std::atomic<int>      handoffMode{XG_RENDER_HANDOFF_STRICT};
    std::atomic<uint64_t> published{0u};
    std::atomic<uint64_t> rendered{0u};
    std::atomic<uint64_t> dropped{0u};
    std::atomic<uint64_t> maxPending{0u};

    std::thread worker;
    bool       workerRunning{false};

    XgRenderFrameObserver observer{nullptr};
    void*                 observerUser{nullptr};

    int writerSlot{-1};  ///< sync 侧当前持有的槽下标（-1 = 未持有）

    /* render 侧工作缓冲（**render 侧独占** ⇒ ctx-confined，不加锁） */
    XgBatchScratch batchScratch{};
    XgArena*       renderArena{nullptr};
    XgRenderGraph* graph{nullptr};
};

namespace {

/// 统计"在途帧数"（= READY 槽数 ＋ RENDERING 槽数）。
///
/// ⚠ **为什么不用"发布时 ++ / 消费时 --"的计数器**：那个计数的加与减发生在
///   **不同的时刻**（发布侧在置 READY 之后才 ++，消费侧在渲染**结束**之后才
///   --）⇒ 两者的时序错位会让计数器**瞬时超过结构上界**（实测：3，而槽只有
///   2 个 ⇒ 那不是"队列不有界"，而是**计数口径错**）⇒ 队列有界这条判据会被
///   假红污染。⇒ 改为**从槽位状态推导**：在途帧数 ＝ 持有未结算帧的槽数
///   ⇒ **恒 ≤ 槽数**（结构保证，与调度无关）。
uint32_t countInFlight(const XgRenderThread* rt) {
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < kSlotCount; ++i) {
        const int state = rt->slots[i].state.load(std::memory_order_acquire);
        if (state == XG_FRAME_SLOT_READY || state == XG_FRAME_SLOT_RENDERING) {
            ++n;
        }
    }
    return n;
}

/// 释放前 `count` 个槽的 arena（构造中途失败时的清理路径）。
void releaseSlots(XgRenderThread* rt, uint32_t count) {
    for (uint32_t i = 0u; i < count && i < kSlotCount; ++i) {
        if (rt->slots[i].arena != nullptr) {
            XgArena_Destroy(rt->slots[i].arena);
            rt->slots[i].arena = nullptr;
            rt->slots[i].sink = nullptr;
        }
    }
}

/// 归还 sync 侧持有的帧槽（提交失败时用 ⇒ 槽不会永久卡在 WRITING）。
///
/// ⚠ **失败必须可恢复**：提交失败（脏区超限等）后若不归还槽 ⇒ 该槽永远停在
///   WRITING ⇒ 后续 `BeginFrame` 一律返回 XG_BUSY ⇒ **交接对象被毒化** ⇒
///   一次参数错误就让整条渲染通路永久瘫痪。
void releaseWriterSlot(XgRenderThread* rt, FrameSlot* slot) {
    if (rt == nullptr || slot == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(rt->mutex);
        slot->state.store(XG_FRAME_SLOT_FREE, std::memory_order_release);
        rt->writerSlot = -1;
    }
    rt->slotCv.notify_one();
}

/// 尝试把某个槽从 `from` 迁到 `to`（CAS ⇒ 只有一个赢家；返回 nullptr 表示没有）。
FrameSlot* claimSlot(XgRenderThread* rt, int from, int to) {
    for (uint32_t i = 0u; i < kSlotCount; ++i) {
        FrameSlot& slot = rt->slots[i];
        int expected = from;
        if (slot.state.compare_exchange_strong(expected, to, std::memory_order_acq_rel,
                                                std::memory_order_acquire)) {
            return &slot;
        }
    }
    return nullptr;
}

/// 是否存在处于 `want` 状态的槽。
bool hasSlotInState(const XgRenderThread* rt, int want) {
    for (uint32_t i = 0u; i < kSlotCount; ++i) {
        if (rt->slots[i].state.load(std::memory_order_acquire) == want) {
            return true;
        }
    }
    return false;
}

/// 抢下**序号最小**的那个 READY 槽（⇒ 渲染顺序 = 发布顺序的子序列）。
///
/// ⚠ **为什么按序号挑而不是按槽下标挑**：两个槽都 READY 时，按下标挑会把"后
///   发布的帧"先渲染 ⇒ 渲染顺序不再是发布顺序的子序列 ⇒ 画面会"倒着来"。
///   ⇒ 一律挑序号最小者：**消费端**取最老的（保证顺序），**生产端**顶掉最老的
///   （保证"只保留最新"）。
FrameSlot* claimOldestReady(XgRenderThread* rt, int to) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        FrameSlot* best = nullptr;
        for (uint32_t i = 0u; i < kSlotCount; ++i) {
            FrameSlot& candidate = rt->slots[i];
            if (candidate.state.load(std::memory_order_acquire) != XG_FRAME_SLOT_READY) {
                continue;
            }
            if (best == nullptr || candidate.seq < best->seq) {
                best = &candidate;
            }
        }
        if (best == nullptr) {
            return nullptr;
        }
        int expected = XG_FRAME_SLOT_READY;
        if (best->state.compare_exchange_strong(expected, to, std::memory_order_acq_rel,
                                                std::memory_order_acquire)) {
            return best;
        }
        /* CAS 失败 ⇒ 状态已被改（只可能是并发消费者）⇒ 重试 */
    }
    return nullptr;
}

/// 记录一次"背压丢弃"（计数 ＋ 诊断 ⇒ 丢弃**绝不静默**）。
///
/// ⚠ **不碰"在途"计数**：在途数是从**槽位状态**推导的（见 countInFlight）⇒
///   被顶掉的帧所占的槽**立刻**被新帧接管 ⇒ 在途数不变 ⇒ 无需补偿计数
///   （早先的"发布 ++ / 消费 --"口径正是在这里产生了与结构上界不符的瞬时值）。
void noteDrop(XgRenderThread* rt) {
    rt->dropped.fetch_add(1u, std::memory_order_relaxed);
    XgDiag_Emit(XG_DIAG_WARN, XG_BUSY,
                "RenderThread: 背压丢弃中间帧（只保留最新；07 篇 §9.3）", __FILE__, __LINE__);
}

/// render 侧的工作：批处理 ＋ 渲染图 ＋ 摘要（**纯消费**：不回写任何上游状态）。
XgStatus renderFrame(XgRenderThread* rt, const XgPaintCmdStream* stream,
                     const XgDamageRect* damages, uint32_t damageCount, uint64_t seq,
                     XgRenderFrameResult* out) {
    /* ① 层次 1：相邻同状态命令合批（draw call 数） */
    XgBatchList list{};
    XG_PROPAGATE(XgBatch_Build(stream, &rt->batchScratch, nullptr, nullptr, &list));

    /* ② 渲染图：pass 划分（目标区域取本帧脏区的并集） */
    XgRectI bounds = XgRectI_Make(0, 0, 0, 0);
    bool haveBounds = false;
    for (uint32_t i = 0u; i < damageCount; ++i) {
        XgRectI r = XgRectI_Make(0, 0, 0, 0);
        if (XgDamage_ToRectI(&damages[i], &r) != XG_OK) {
            continue;
        }
        bounds = haveBounds ? unionRect(bounds, r) : r;
        haveBounds = true;
    }
    XG_PROPAGATE(XgRenderGraph_Build(rt->graph, stream, &bounds));
    uint32_t passCount = 0u;
    XG_PROPAGATE(XgRenderGraph_AskPassCount(rt->graph, &passCount));

    /* ③ 内容摘要（确定性 ⇒ 同样输入 ⇒ 同样输出） */
    uint64_t digest = 0u;
    XG_PROPAGATE(XgRenderFrame_Digest(stream, &digest));

    out->seq = seq;
    out->cmdCount = stream->count;
    out->batchCount = list.batchCount;
    out->passCount = passCount;
    out->damageCount = damageCount;
    out->digest = digest;
    return XG_OK;
}

/// 渲染线程的主循环（周期性地取一帧；停止标志一到即退出）。
void renderLoop(XgRenderThread* rt) {
    (void)XgThread_SetName("xgui-render");
    while (!rt->stopping.load(std::memory_order_acquire)) {
        const XgStatus st = XgRenderThread_RenderOne(rt, kPollIntervalMs, nullptr);
        if (st == XG_CANCELLED) {
            break;
        }
        if (st != XG_OK && st != XG_TIMEOUT) {
            /* 其它错误 ⇒ 停机（不吞错误：否则会静默"半分离"） */
            XgDiag_Emit(XG_DIAG_ERROR, st, "RenderThread: 渲染线程因错误停机", __FILE__, __LINE__);
            break;
        }
    }
}

} // namespace

/* ────────────────────────────────────────────────────────────────────────────
 *  生命周期
 * ──────────────────────────────────────────────────────────────────────────── */

XgStatus XgRenderThread_Create(XgRenderFrameObserver observer, void* observerUser,
                                XgRenderThread** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgMem_Alloc(sizeof(XgRenderThread), &mem));
    XgRenderThread* rt = new (mem) XgRenderThread();
    rt->observer = observer;
    rt->observerUser = observerUser;

    for (uint32_t i = 0u; i < kSlotCount; ++i) {
        FrameSlot& slot = rt->slots[i];
        XgStatus st = XgArena_Create(kSlotArenaBytes, &slot.arena);
        if (st != XG_OK) {
            releaseSlots(rt, i);
            rt->~XgRenderThread();
            XgMem_Free(mem);
            return st;
        }
        st = XgPaintSink_Create(slot.arena, &slot.sink);
        if (st != XG_OK) {
            releaseSlots(rt, i + 1u);
            rt->~XgRenderThread();
            XgMem_Free(mem);
            return st;
        }
    }

    XgStatus st = XgArena_Create(kRenderArenaBytes, &rt->renderArena);
    if (st != XG_OK) {
        releaseSlots(rt, kSlotCount);
        rt->~XgRenderThread();
        XgMem_Free(mem);
        return st;
    }
    st = XgRenderGraph_Create(rt->renderArena, &rt->graph);
    if (st != XG_OK) {
        XgArena_Destroy(rt->renderArena);
        rt->renderArena = nullptr;
        releaseSlots(rt, kSlotCount);
        rt->~XgRenderThread();
        XgMem_Free(mem);
        return st;
    }
    XgBatchScratch_Init(&rt->batchScratch);

    *out = rt;
    return XG_OK;
}

void XgRenderThread_Destroy(XgRenderThread* rt) {
    if (rt == nullptr) {
        return;
    }
    (void)XgRenderThread_Stop(rt);
    XgBatchScratch_Release(&rt->batchScratch);
    if (rt->renderArena != nullptr) {
        XgArena_Destroy(rt->renderArena);
        rt->renderArena = nullptr;
    }
    for (uint32_t i = 0u; i < kSlotCount; ++i) {
        if (rt->slots[i].arena != nullptr) {
            XgArena_Destroy(rt->slots[i].arena);
            rt->slots[i].arena = nullptr;
            rt->slots[i].sink = nullptr;
        }
    }
    rt->~XgRenderThread();
    XgMem_Free(rt);
}

/* ────────────────────────────────────────────────────────────────────────────
 *  sync 侧：录制与发布
 * ──────────────────────────────────────────────────────────────────────────── */

XgStatus XgRenderThread_BeginFrame(XgRenderThread* rt, XgPaintSink** outSink) {
    if (rt == nullptr || outSink == nullptr) {
        return XG_BAD_PARAM;
    }
    FrameSlot* slot = nullptr;
    {
        std::unique_lock<std::mutex> lock(rt->mutex);
        if (rt->writerSlot >= 0) {
            /* 上一帧还没提交 ⇒ 拒绝（同一时刻只允许持有一个帧槽） */
            return XG_BUSY;
        }
        /* ① 空槽优先 */
        slot = claimSlot(rt, XG_FRAME_SLOT_FREE, XG_FRAME_SLOT_WRITING);
        if (slot == nullptr) {
            /* ② 没有空槽 ⇒ 顶掉**最老**的 READY 槽（背压：只保留最新） */
            slot = claimOldestReady(rt, XG_FRAME_SLOT_WRITING);
            if (slot != nullptr) {
                noteDrop(rt);
            }
        }
        if (slot == nullptr) {
            /* ③ 只剩"正被消费"的槽 ⇒ 等它归还（**有界等待**：消费方总会归还） */
            rt->slotCv.wait(lock, [rt] {
                return hasSlotInState(rt, XG_FRAME_SLOT_FREE) ||
                       hasSlotInState(rt, XG_FRAME_SLOT_READY);
            });
            slot = claimSlot(rt, XG_FRAME_SLOT_FREE, XG_FRAME_SLOT_WRITING);
            if (slot == nullptr) {
                slot = claimOldestReady(rt, XG_FRAME_SLOT_WRITING);
                if (slot != nullptr) {
                    noteDrop(rt);
                }
            }
            if (slot == nullptr) {
                return XG_BUSY;
            }
        }
        rt->writerSlot = static_cast<int>(slot - rt->slots);
    }

    /* 重置接收端（保留已分配容量 ⇒ 稳态零分配） */
    XG_PROPAGATE(XgPaintSink_Reset(slot->sink));
    slot->damageCount = 0u;
    slot->seq = 0u;
    *outSink = slot->sink;
    return XG_OK;
}

XgStatus XgRenderThread_CommitFrame(XgRenderThread* rt, uint64_t seq,
                                     const XgDamageRect* damages, uint32_t damageCount) {
    if (rt == nullptr) {
        return XG_BAD_PARAM;
    }
    const int writerIndex = rt->writerSlot;
    if (writerIndex < 0) {
        return XG_BAD_PARAM;  /* 当前没有持有帧槽 */
    }
    FrameSlot& slot = rt->slots[writerIndex];

    if (damageCount > XG_RENDER_THREAD_MAX_DAMAGE) {
        /* 失败不发布（帧不进入交接）**且归还槽位** ⇒ 失败后交接对象仍可用 */
        releaseWriterSlot(rt, &slot);
        return XG_OVERFLOW;
    }
    if (damageCount > 0u && damages == nullptr) {
        releaseWriterSlot(rt, &slot);
        return XG_BAD_PARAM;
    }
    /* 冻结 ⇒ 不可变快照（10 篇 §3.1 条件 1） */
    XgPaintCmdStream stream{};
    XG_PROPAGATE(XgPaintSink_Freeze(slot.sink, &stream));

    if (rt->handoffMode.load(std::memory_order_acquire) == XG_RENDER_HANDOFF_STRICT) {
        std::lock_guard<std::mutex> lock(rt->mutex);
        slot.stream = stream;
        slot.seq = seq;
        slot.damageCount = damageCount;
        for (uint32_t i = 0u; i < damageCount; ++i) {
            slot.damages[i] = damages[i];
        }
        slot.state.store(XG_FRAME_SLOT_READY, std::memory_order_release);
        rt->writerSlot = -1;
    } else {
        /* ⚠ **故意不持互斥量**（阳性对照）：载荷的写与读之间没有 happens-before
         *   ⇒ TSan **必须**报出数据竞争 ⇒ 判据"能判红"由此得到证明。 */
        slot.stream = stream;
        slot.seq = seq;
        slot.damageCount = damageCount;
        for (uint32_t i = 0u; i < damageCount; ++i) {
            slot.damages[i] = damages[i];
        }
        slot.state.store(XG_FRAME_SLOT_READY, std::memory_order_relaxed);
        rt->writerSlot = -1;
    }

    rt->published.fetch_add(1u, std::memory_order_relaxed);
    updateMax(rt->maxPending, static_cast<uint64_t>(countInFlight(rt)));
    rt->frameCv.notify_one();
    return XG_OK;
}

/* ────────────────────────────────────────────────────────────────────────────
 *  render 侧：消费
 * ──────────────────────────────────────────────────────────────────────────── */

XgStatus XgRenderThread_RenderOne(XgRenderThread* rt, int32_t timeoutMs,
                                   XgRenderFrameResult* out) {
    if (rt == nullptr) {
        return XG_BAD_PARAM;
    }
    const bool strict =
        (rt->handoffMode.load(std::memory_order_acquire) == XG_RENDER_HANDOFF_STRICT);
    const int32_t waitMs = (timeoutMs < 0) ? kPollIntervalMs : timeoutMs;

    FrameSlot* slot = nullptr;
    XgPaintCmdStream stream{};
    uint64_t seq = 0u;
    uint32_t damageCount = 0u;
    XgDamageRect damages[XG_RENDER_THREAD_MAX_DAMAGE];

    if (strict) {
        std::unique_lock<std::mutex> lock(rt->mutex);
        const bool ready = rt->frameCv.wait_for(
            lock, std::chrono::milliseconds(static_cast<int64_t>(waitMs)), [rt] {
                return hasSlotInState(rt, XG_FRAME_SLOT_READY);
            });
        if (!ready) {
            return (rt->stopping.load(std::memory_order_acquire)) ? XG_CANCELLED : XG_TIMEOUT;
        }
        slot = claimOldestReady(rt, XG_FRAME_SLOT_RENDERING);
        if (slot == nullptr) {
            return XG_BUSY;  /* 理论不可达：READY 槽被本线程抢走 */
        }
        /* 载荷在互斥量内拷出 ⇒ 与发布侧构成 happens-before */
        stream = slot->stream;
        seq = slot->seq;
        damageCount = slot->damageCount;
        for (uint32_t i = 0u; i < damageCount; ++i) {
            damages[i] = slot->damages[i];
        }
    } else {
        /* ⚠ **故意不用互斥量与条件变量**（阳性对照）：自旋等 READY ⇒ 载荷的读
         *   与发布侧的写之间没有 happens-before ⇒ TSan 必须报出竞争。 */
        const std::chrono::steady_clock::time_point deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<int64_t>(waitMs));
        while (slot == nullptr) {
            slot = claimOldestReady(rt, XG_FRAME_SLOT_RENDERING);
            if (slot != nullptr) {
                break;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return (rt->stopping.load(std::memory_order_acquire)) ? XG_CANCELLED : XG_TIMEOUT;
            }
            std::this_thread::yield();
        }
        stream = slot->stream;  /* 无同步读 ⇒ 竞争（阳性对照） */
        seq = slot->seq;
        damageCount = slot->damageCount;
        /* ⚠ **弱化模式下载荷可能被撕裂** ⇒ 夹住条目数（否则会越界写栈数组） */
        if (damageCount > XG_RENDER_THREAD_MAX_DAMAGE) {
            damageCount = 0u;
        }
        for (uint32_t i = 0u; i < damageCount; ++i) {
            damages[i] = slot->damages[i];
        }
    }

    /* ⚠ **载荷合法性闸门**：弱化模式下撕裂的 count 可能越界 ⇒ 先校验再渲染
     *   （命令数组的容量上限即 XG_PAINT_MAX_COMMANDS ⇒ count 在界内必不越界）。 */
    if (stream.count > XG_PAINT_MAX_COMMANDS ||
        (stream.count > 0u && stream.cmds == nullptr)) {
        std::lock_guard<std::mutex> lock(rt->mutex);
        slot->state.store(XG_FRAME_SLOT_FREE, std::memory_order_release);
        rt->rendered.fetch_add(1u, std::memory_order_relaxed);
        rt->slotCv.notify_one();
        return XG_BAD_PARAM;
    }

    /* 渲染（**脱锁** ⇒ 重活不阻塞 sync 侧发布） */
    XgRenderFrameResult result{};
    const XgStatus status = renderFrame(rt, &stream, damages, damageCount, seq, &result);

    /* 归还槽位（无论渲染成功与否都必须归还 ⇒ 槽位不会永久卡在 RENDERING） */
    {
        std::lock_guard<std::mutex> lock(rt->mutex);
        slot->state.store(XG_FRAME_SLOT_FREE, std::memory_order_release);
    }
    rt->rendered.fetch_add(1u, std::memory_order_relaxed);
    rt->slotCv.notify_one();

    if (status != XG_OK) {
        return status;
    }
    if (rt->observer != nullptr) {
        rt->observer(&result, rt->observerUser);
    }
    if (out != nullptr) {
        *out = result;
    }
    return XG_OK;
}

/* ────────────────────────────────────────────────────────────────────────────
 *  渲染线程与观测
 * ──────────────────────────────────────────────────────────────────────────── */

XgStatus XgRenderThread_Start(XgRenderThread* rt) {
    if (rt == nullptr) {
        return XG_BAD_PARAM;
    }
    if (rt->workerRunning) {
        return XG_BUSY;
    }
    rt->stopping.store(false, std::memory_order_release);
    rt->worker = std::thread(renderLoop, rt);
    rt->workerRunning = true;
    return XG_OK;
}

XgStatus XgRenderThread_Stop(XgRenderThread* rt) {
    if (rt == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!rt->workerRunning) {
        return XG_OK;
    }
    rt->stopping.store(true, std::memory_order_release);
    rt->frameCv.notify_all();
    rt->slotCv.notify_all();
    if (rt->worker.joinable()) {
        rt->worker.join();
    }
    rt->workerRunning = false;
    return XG_OK;
}

void XgRenderThread_AskStats(XgRenderThread* rt, XgRenderThreadStats* out) {
    if (rt == nullptr || out == nullptr) {
        return;
    }
    out->published = rt->published.load(std::memory_order_relaxed);
    out->rendered = rt->rendered.load(std::memory_order_relaxed);
    out->dropped = rt->dropped.load(std::memory_order_relaxed);
    out->maxPending = rt->maxPending.load(std::memory_order_relaxed);
    out->slotCount = kSlotCount;
    out->pending = countInFlight(rt);
}

XgStatus XgRenderThread_SetHandoffMode(XgRenderThread* rt, XgRenderHandoffMode mode) {
    if (rt == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **按原始位模式判定**（不取枚举的值 ⇒ 对越界位模式不触发 UB） */
    const uint32_t raw = rawHandoffMode(&mode);
    if (raw != static_cast<uint32_t>(XG_RENDER_HANDOFF_STRICT) &&
        raw != static_cast<uint32_t>(XG_RENDER_HANDOFF_UNSYNCHRONIZED)) {
        return XG_BAD_PARAM;
    }
    rt->handoffMode.store(static_cast<int>(raw), std::memory_order_release);
    return XG_OK;
}

XgStatus XgRenderThread_AskHandoffMode(const XgRenderThread* rt, XgRenderHandoffMode* mode) {
    if (rt == nullptr || mode == nullptr) {
        return XG_BAD_PARAM;
    }
    *mode = static_cast<XgRenderHandoffMode>(
        rt->handoffMode.load(std::memory_order_acquire));
    return XG_OK;
}

/* ────────────────────────────────────────────────────────────────────────────
 *  内容摘要
 * ──────────────────────────────────────────────────────────────────────────── */

XgStatus XgRenderFrame_Digest(const XgPaintCmdStream* stream, uint64_t* out) {
    if (stream == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (stream->count > XG_PAINT_MAX_COMMANDS) {
        return XG_RENDER_COMMAND_LIMIT;
    }
    if (stream->count > 0u && stream->cmds == nullptr) {
        return XG_BAD_PARAM;
    }
    Digest d;
    d.mixU32(stream->count);
    for (uint32_t i = 0u; i < stream->count; ++i) {
        const XgPaintCmd* cmd = &stream->cmds[i];
        d.mixU32(static_cast<uint32_t>(cmd->type));
        d.mixU32(static_cast<uint32_t>(cmd->flags));
        switch (cmd->type) {
        case XG_PAINT_CMD_FILL_RECT:
            mixRect(d, cmd->payload.fillRect.rect);
            break;
        case XG_PAINT_CMD_FILL_PATH:
            mixRect(d, cmd->payload.fillPath.bounds);
            break;
        case XG_PAINT_CMD_STROKE_PATH:
            mixRect(d, cmd->payload.strokePath.bounds);
            break;
        case XG_PAINT_CMD_DRAW_IMAGE:
        case XG_PAINT_CMD_DRAW_IMAGE_N:
            mixRect(d, cmd->payload.drawImage.dst);
            mixRect(d, cmd->payload.drawImage.src);
            mixRef(d, cmd->payload.drawImage.ref);
            break;
        case XG_PAINT_CMD_DRAW_GLYPHS: {
            mixRect(d, cmd->payload.drawGlyphs.bounds);
            const uint32_t glyphCount = cmd->payload.drawGlyphs.glyphCount;
            d.mixU32(glyphCount);
            const XgPaintGlyph* glyphs = cmd->payload.drawGlyphs.glyphs;
            if (glyphs != nullptr) {
                for (uint32_t g = 0u; g < glyphCount; ++g) {
                    d.mixF32(glyphs[g].x);
                    d.mixF32(glyphs[g].y);
                    d.mixU32(static_cast<uint32_t>(glyphs[g].u));
                    d.mixU32(static_cast<uint32_t>(glyphs[g].v));
                    d.mixU32(static_cast<uint32_t>(glyphs[g].w));
                    d.mixU32(static_cast<uint32_t>(glyphs[g].h));
                    d.mixU32(glyphs[g].color);
                }
            }
            break;
        }
        case XG_PAINT_CMD_PUSH_STATE:
        case XG_PAINT_CMD_SET_BLEND:
        case XG_PAINT_CMD_SET_CLIP:
        case XG_PAINT_CMD_SET_TRANSFORM:
            mixState(d, cmd->payload.state);
            break;
        case XG_PAINT_CMD_PUSH_LAYER:
            mixRect(d, cmd->payload.layer.bounds);
            break;
        case XG_PAINT_CMD_POP_STATE:
        case XG_PAINT_CMD_POP_LAYER:
        case XG_PAINT_CMD_NONE:
            break;
        default:
            /* 未知类型：类型值已混入摘要 ⇒ 仍可区分 */
            break;
        }
    }
    *out = d.value();
    return XG_OK;
}
