/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestRenderThread.cpp
 *  模块:   tests（单元测试） / render（L4 渲染与合成）
 *  职责:   sync/render 分离的帧交接白盒回归：顺序、背压、确定性与线程安全判据
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **交接的判据落在"可观测的事实"上**：本文件只经层内私有头暴露的入口断言
 *      三件事——① 渲染侧看到的帧序号**严格递增**，且其摘要与 sync 侧**独立复算**
 *      的摘要逐帧一致（⇒ 交接保真：命令流一字不差地到了 render 侧）；② 被顶掉
 *      的中间帧**必被计数**，在途帧数 ≤ 2（⇒ 队列有界、不静默丢帧）；③ 场景图
 *      **仍严格线程亲和**（跨线程访问返回 XG_WRONG_THREAD ⇒ render 侧在结构上
 *      就**写不回**场景图，而不是"约定不写"）。
 *
 *      **线程安全判据自带阳性对照**：正常路径必须让 TSan **零报告**；而把交接
 *      同步弱化成"无互斥"（`XG_RENDER_HANDOFF_UNSYNCHRONIZED`）后，同一段代码
 *      **必须**被 TSan 报出竞争 ⇒ 判据"能判红"由此得到证明（否则"零报告"可能
 *      只是"消毒器没插上桩"的假绿）。两条阳性对照（弱化交接 ＋ 共享计数器）都
 *      由**环境变量显式开启**（`XGUI_RT_RACE_HANDOFF` / `XGUI_RT_RACE_COUNTER`）
 *      ⇒ 常规运行不制造噪声，判红时又能一键复现。
 *
 *      **摘要必须与指针身份无关**：命令流里的画刷/画笔/路径是 borrowed 指针，
 *      其地址随运行变化（ASLR）⇒ 把指针纳入摘要会让"同样的输入"得到不同的摘
 *      要 ⇒ 摘要就不再是确定性的事实 ⇒ 本文件用"两个不同画刷 ⇒ 摘要相同"把
 *      这条口径钉住，再用"改几何 ⇒ 摘要变"证明摘要对内容**敏感**。
 *------------------------------------------------------------------------------
 *  依赖:   core/diag、core/mem、core/status、core/thread、draw/brush、draw/color、
 *          draw/rect、render/damage、render/paintcmd、render/paintsink、
 *          render/scenegraph、render/internal/renderthread
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例至少执行一条断言
 *  线程:   单线程（**用例自己起线程** ⇒ 不依赖测试框架的并发设施）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：帧交接顺序/背压/确定性 ＋ TSan 判据与阳性对照）
 *============================================================================*/
#include <stdlib.h>
#include <string.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Render/Internal/RenderThread.h"

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/Damage.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Render/SceneGraph.h"

namespace {

/// 阳性对照用的**普通计数器**（sync 线程写、render 侧读；**刻意无同步**）。
///
/// ⚠ 必须是**文件级**（而非函数内 static）：函数内 static 的初始化守卫在首次
///   使用时才会走 ⇒ 若首次使用发生在 render 线程 ⇒ 守卫变量自身会成为另一处
///   竞争 ⇒ 阳性对照就"多报了一条不相干的竞争" ⇒ 读数会被稀释。
uint64_t g_raceCounter = 0u;

/// 观察者日志（**跨线程** ⇒ 互斥量保护）。
struct FrameLog {
    std::mutex                     mutex;
    std::vector<XgRenderFrameResult> frames;
};

/// 帧观察者（**在 render 侧被调用** ⇒ 回调体自行保证线程安全）。
void observeFrame(const XgRenderFrameResult* result, void* user) {
    FrameLog* log = static_cast<FrameLog*>(user);
    if (log == nullptr || result == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(log->mutex);
    log->frames.push_back(*result);
}

/// 已消费的帧数（**加锁读** ⇒ 不与观察者竞争）。
size_t consumedCount(FrameLog* log) {
    if (log == nullptr) {
        return 0u;
    }
    std::lock_guard<std::mutex> lock(log->mutex);
    return log->frames.size();
}

/// 阳性对照的观察者：**无同步地**读共享计数器（⇒ TSan 必须报出竞争）。
void observeRacyCounter(const XgRenderFrameResult* result, void* user) {
    uint64_t* observed = static_cast<uint64_t*>(user);
    if (observed == nullptr || result == nullptr) {
        return;
    }
    *observed = g_raceCounter;  /* ★ 故意不加同步 */
}

/// 诊断捕获（**跨线程** ⇒ 原子计数）：丢弃帧必须**留下诊断**（不静默）。
void captureDiagCount(const XgDiagRecord* record, void* user) {
    std::atomic<int>* counter = static_cast<std::atomic<int>*>(user);
    if (counter == nullptr || record == nullptr) {
        return;
    }
    counter->fetch_add(1, std::memory_order_relaxed);
}

/// 录制一条"填充矩形"命令（设备空间）。
void emitRect(XgPaintSink* sink, int32_t x, int32_t y, int32_t w, int32_t h,
              const XgBrush* brush) {
    if (sink == nullptr) {
        return;
    }
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = XgRectI_Make(x, y, w, h);
    cmd.payload.fillRect.brush = brush;
    (void)XgPaintSink_Emit(sink, &cmd);
}

/// 恒等变换（录制期的默认变换）。
XgMatrix3 identityTransform() {
    XgMatrix3 m;
    memset(&m, 0, sizeof(m));
    m.m00 = 1.0f;
    m.m11 = 1.0f;
    return m;
}

/// 环境变量是否开启（阳性对照的**显式**开关）。
bool envEnabled(const char* name) {
    if (name == nullptr) {
        return false;
    }
    const char* value = getenv(name);
    return (value != nullptr && value[0] != '\0');
}

/// 从命令流拷出一份**独立副本**并复算摘要（⇒ 与交接路径无关的第二条路径）。
uint64_t digestOfCopy(const XgPaintCmdStream* frozen) {
    if (frozen == nullptr) {
        return 0u;
    }
    std::vector<XgPaintCmd> copy;
    if (frozen->count > 0u && frozen->cmds != nullptr) {
        copy.assign(frozen->cmds, frozen->cmds + frozen->count);
    }
    XgPaintCmdStream local;
    local.cmds = copy.empty() ? nullptr : copy.data();
    local.count = static_cast<uint32_t>(copy.size());
    uint64_t digest = 0u;
    (void)XgRenderFrame_Digest(&local, &digest);
    return digest;
}

/// 在给定 arena 里录一帧（一条带画刷的填充矩形）并算出摘要。
XgStatus recordAndDigest(XgArena* arena, const XgBrush* brush, int32_t x, uint64_t* out) {
    if (arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgPaintSink* sink = nullptr;
    XG_PROPAGATE(XgPaintSink_Create(arena, &sink));
    emitRect(sink, x, 5, 7, 9, brush);
    XgPaintCmdStream frozen;
    memset(&frozen, 0, sizeof(frozen));
    XG_PROPAGATE(XgPaintSink_Freeze(sink, &frozen));
    XG_PROPAGATE(XgRenderFrame_Digest(&frozen, out));
    return XG_OK;
}

} // namespace

/* ────────────────────────────────────────────────────────────────────────────
 *  交接顺序与保真
 * ──────────────────────────────────────────────────────────────────────────── */

XG_TEST(MTRenderThread, HandoffOrderAndDigest) {
    FrameLog log;
    XgRenderThread* rt = nullptr;
    CHECK_EQ(XgRenderThread_Create(observeFrame, &log, &rt), XG_OK);
    CHECK(rt != nullptr);
    if (rt == nullptr) {
        return;
    }

    const uint64_t kFrames = 6u;
    for (uint64_t seq = 1u; seq <= kFrames; ++seq) {
        XgPaintSink* sink = nullptr;
        CHECK_EQ(XgRenderThread_BeginFrame(rt, &sink), XG_OK);
        CHECK(sink != nullptr);
        if (sink == nullptr) {
            break;
        }
        XgPaintState state;
        memset(&state, 0, sizeof(state));
        state.transform = identityTransform();
        state.opacity = 1.0f;
        CHECK_EQ(XgPaintSink_PushState(sink, &state), XG_OK);
        for (int32_t i = 0; i < 3; ++i) {
            emitRect(sink, i * 4, static_cast<int32_t>(seq) * 2, 4, 4, nullptr);
        }
        CHECK_EQ(XgPaintSink_PopState(sink), XG_OK);

        /* 冻结一份 ⇒ 独立复算摘要（**不走交接路径** ⇒ 复算与交接互不依赖） */
        XgPaintCmdStream frozen;
        memset(&frozen, 0, sizeof(frozen));
        CHECK_EQ(XgPaintSink_Freeze(sink, &frozen), XG_OK);
        const uint64_t expectedDigest = digestOfCopy(&frozen);
        const uint32_t expectedCount = frozen.count;

        XgDamageRect damage = XgDamage_Make(0, 0, 16, 16);
        CHECK_EQ(XgRenderThread_CommitFrame(rt, seq, &damage, 1u), XG_OK);

        XgRenderFrameResult result;
        memset(&result, 0, sizeof(result));
        CHECK_EQ(XgRenderThread_RenderOne(rt, 500, &result), XG_OK);
        CHECK_EQ(result.seq, seq);
        CHECK_EQ(result.cmdCount, expectedCount);
        CHECK_EQ(result.damageCount, 1u);
        CHECK_EQ(result.digest, expectedDigest);  /* ★ 交接保真 */
        CHECK(result.batchCount >= 1u);
        CHECK(result.passCount >= 1u);
    }

    /* 观察者看到的顺序必须与发布顺序一致（渲染顺序 = 发布顺序的子序列） */
    std::vector<XgRenderFrameResult> frames;
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        frames = log.frames;
    }
    CHECK_EQ(frames.size(), static_cast<size_t>(kFrames));
    for (size_t i = 0; i < frames.size(); ++i) {
        CHECK_EQ(frames[i].seq, static_cast<uint64_t>(i + 1u));
    }

    XgRenderThreadStats stats;
    XgRenderThread_AskStats(rt, &stats);
    CHECK_EQ(stats.published, kFrames);
    CHECK_EQ(stats.rendered, kFrames);
    CHECK_EQ(stats.dropped, 0u);
    CHECK_EQ(stats.pending, 0u);
    CHECK(stats.maxPending <= 2u);   /* ★ 队列有界 */
    CHECK_EQ(stats.slotCount, 2u);
    XgRenderThread_Destroy(rt);
}

/* ────────────────────────────────────────────────────────────────────────────
 *  背压：丢弃中间帧、只保留最新
 * ──────────────────────────────────────────────────────────────────────────── */

XG_TEST(MTRenderThread, BackpressureDropsIntermediateFrame) {
    FrameLog log;
    XgRenderThread* rt = nullptr;
    CHECK_EQ(XgRenderThread_Create(observeFrame, &log, &rt), XG_OK);
    CHECK(rt != nullptr);
    if (rt == nullptr) {
        return;
    }

    /* 连发 3 帧而**不消费** ⇒ 中间那帧必被顶掉（07 篇 §9.3） */
    std::atomic<int> diagCount{0};
    (void)XgDiag_SetHandler(captureDiagCount, &diagCount);
    for (uint64_t seq = 1u; seq <= 3u; ++seq) {
        XgPaintSink* sink = nullptr;
        CHECK_EQ(XgRenderThread_BeginFrame(rt, &sink), XG_OK);
        CHECK(sink != nullptr);
        if (sink == nullptr) {
            break;
        }
        emitRect(sink, 0, 0, 2, 2, nullptr);
        CHECK_EQ(XgRenderThread_CommitFrame(rt, seq, nullptr, 0u), XG_OK);
    }
    (void)XgDiag_SetHandler(nullptr, nullptr);

    XgRenderThreadStats stats;
    XgRenderThread_AskStats(rt, &stats);
    CHECK_EQ(stats.published, 3u);
    CHECK_EQ(stats.dropped, 1u);      /* ★ 顶掉了一个中间帧（且**必被计数**） */
    CHECK_EQ(stats.pending, 2u);      /* ★ 在途 ≤ 2 ⇒ 队列有界 */
    CHECK(stats.maxPending <= 2u);
    CHECK_EQ(stats.rendered, 0u);
    CHECK(diagCount.load() > 0);     /* ★ 丢弃**必被诊断**（不静默丢帧） */

    /* 消费：必须是**发布顺序的子序列**，且被顶掉的那帧不会再出现 */
    XgRenderFrameResult first;
    XgRenderFrameResult second;
    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));
    CHECK_EQ(XgRenderThread_RenderOne(rt, 500, &first), XG_OK);
    CHECK_EQ(XgRenderThread_RenderOne(rt, 500, &second), XG_OK);
    CHECK_EQ(first.seq, 2u);
    CHECK_EQ(second.seq, 3u);
    CHECK(second.seq > first.seq);
    CHECK_EQ(XgRenderThread_RenderOne(rt, 50, nullptr), XG_TIMEOUT);  /* 没有更多帧 */

    XgRenderThread_AskStats(rt, &stats);
    CHECK_EQ(stats.rendered, 2u);
    CHECK_EQ(stats.pending, 0u);
    CHECK_EQ(stats.published, stats.rendered + stats.dropped + stats.pending);
    XgRenderThread_Destroy(rt);
}

/* ────────────────────────────────────────────────────────────────────────────
 *  失败可恢复：提交失败**不得毒化**交接对象
 * ──────────────────────────────────────────────────────────────────────────── */

XG_TEST(MTRenderThread, FailedCommitReleasesSlot) {
    XgRenderThread* rt = nullptr;
    CHECK_EQ(XgRenderThread_Create(nullptr, nullptr, &rt), XG_OK);
    CHECK(rt != nullptr);
    if (rt == nullptr) {
        return;
    }

    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgRenderThread_BeginFrame(rt, &sink), XG_OK);
    CHECK(sink != nullptr);
    if (sink == nullptr) {
        XgRenderThread_Destroy(rt);
        return;
    }

    /* 脏区条目数超限 ⇒ 提交失败（**帧不发布**） */
    XgDamageRect damages[XG_RENDER_THREAD_MAX_DAMAGE + 1u];
    for (uint32_t i = 0u; i <= XG_RENDER_THREAD_MAX_DAMAGE; ++i) {
        damages[i] = XgDamage_Make(0, 0, 1, 1);
    }
    CHECK_EQ(XgRenderThread_CommitFrame(rt, 1u, damages, XG_RENDER_THREAD_MAX_DAMAGE + 1u),
             XG_OVERFLOW);

    /* ★ 失败后交接对象**仍可用**：下一次取槽必须成功（否则一次参数错误就
     *   让整条渲染通路永久瘫痪 ⇒ "失败可恢复"是失败契约的一部分） */
    XgPaintSink* sink2 = nullptr;
    CHECK_EQ(XgRenderThread_BeginFrame(rt, &sink2), XG_OK);
    CHECK(sink2 != nullptr);
    if (sink2 != nullptr) {
        emitRect(sink2, 0, 0, 2, 2, nullptr);
        CHECK_EQ(XgRenderThread_CommitFrame(rt, 2u, nullptr, 0u), XG_OK);
        XgRenderFrameResult result;
        memset(&result, 0, sizeof(result));
        CHECK_EQ(XgRenderThread_RenderOne(rt, 500, &result), XG_OK);
        CHECK_EQ(result.seq, 2u);
    }
    XgRenderThread_Destroy(rt);
}

/* ────────────────────────────────────────────────────────────────────────────
 *  摘要的确定性
 * ──────────────────────────────────────────────────────────────────────────── */
XG_TEST(MTRenderThread, DigestIgnoresPointerIdentity) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(256u * 1024u, &arena), XG_OK);
    CHECK(arena != nullptr);
    if (arena == nullptr) {
        return;
    }

    const XgColor color = XgColor_FromRgba(10, 20, 30, 255);
    XgBrush* brushA = nullptr;
    XgBrush* brushB = nullptr;
    CHECK_EQ(XgBrush_CreateSolid(arena, &color, &brushA), XG_OK);
    CHECK_EQ(XgBrush_CreateSolid(arena, &color, &brushB), XG_OK);
    CHECK(brushA != nullptr);
    CHECK(brushB != nullptr);
    CHECK(brushA != brushB);  /* 两个**不同**的画刷对象 */
    if (brushA == nullptr || brushB == nullptr) {
        XgArena_Destroy(arena);
        return;
    }

    uint64_t digestA = 0u;
    uint64_t digestB = 0u;
    uint64_t digestC = 0u;
    CHECK_EQ(recordAndDigest(arena, brushA, 3, &digestA), XG_OK);
    CHECK_EQ(recordAndDigest(arena, brushB, 3, &digestB), XG_OK);
    CHECK_EQ(recordAndDigest(arena, brushA, 4, &digestC), XG_OK);
    CHECK_EQ(digestA, digestB);   /* ★ 画刷身份不同 ⇒ 摘要必须相同（可复现） */
    CHECK_NE(digestA, digestC);   /* ★ 几何不同 ⇒ 摘要必须不同（对内容敏感） */
    CHECK_NE(digestA, 0u);
    XgArena_Destroy(arena);
}

/* ────────────────────────────────────────────────────────────────────────────
 *  多线程：sync 线程改场景图 ＋ render 线程持续光栅（TSan 判据的主用例）
 * ──────────────────────────────────────────────────────────────────────────── */

XG_TEST(MTRenderThread, ThreadedSyncRenderHandoff) {
    FrameLog log;
    XgRenderThread* rt = nullptr;
    CHECK_EQ(XgRenderThread_Create(observeFrame, &log, &rt), XG_OK);
    CHECK(rt != nullptr);
    if (rt == nullptr) {
        return;
    }

    /* sync 侧独立复算的摘要表（跨线程 ⇒ 互斥量保护） */
    struct DigestTable {
        std::mutex                                    mutex;
        std::vector<std::pair<uint64_t, uint64_t>>     entries;
    } table;

    const uint64_t kFrames = 200u;
    CHECK_EQ(XgRenderThread_Start(rt), XG_OK);

    /* 诊断捕获：丢弃帧**必被诊断**（同时避免刷屏） */
    std::atomic<int> diagCount{0};
    (void)XgDiag_SetHandler(captureDiagCount, &diagCount);

    std::thread sync([&]() {
        (void)XgThread_SetName("xgui-sync");
        /* 场景图建在 sync 线程 ⇒ 亲和线程 = sync 线程（render 侧碰不到它） */
        XgHandle graph = XG_HANDLE_NULL;
        if (XgSceneGraph_Create(&graph) != XG_OK) {
            return;
        }
        XgHandle node = XG_HANDLE_NULL;
        if (XgSceneGraph_AppendChild(graph, XG_SCENE_NODE_CONTENT, &node) != XG_OK) {
            (void)XgSceneGraph_Destroy(graph);
            return;
        }
        XgMatrix3 transform = identityTransform();
        for (uint64_t seq = 1u; seq <= kFrames; ++seq) {
            transform.m02 = static_cast<float>(seq);
            (void)XgSceneGraph_SetTransform(node, &transform);
            (void)XgSceneGraph_SetOpacity(node, 0.5f);
            (void)XgSceneGraph_MarkDirty(node);

            XgPaintSink* sink = nullptr;
            if (XgRenderThread_BeginFrame(rt, &sink) != XG_OK) {
                break;
            }
            XgPaintState state;
            memset(&state, 0, sizeof(state));
            state.transform = transform;
            state.opacity = 0.5f;
            (void)XgPaintSink_PushState(sink, &state);
            emitRect(sink, static_cast<int32_t>(seq % 64u), 0, 4, 4, nullptr);
            (void)XgPaintSink_PopState(sink);

            XgPaintCmdStream frozen;
            memset(&frozen, 0, sizeof(frozen));
            if (XgPaintSink_Freeze(sink, &frozen) != XG_OK) {
                break;
            }
            const uint64_t expected = digestOfCopy(&frozen);
            {
                std::lock_guard<std::mutex> lock(table.mutex);
                table.entries.push_back(std::make_pair(seq, expected));
            }
            XgDamageRect damage = XgDamage_Make(0, 0, 8, 8);
            if (XgRenderThread_CommitFrame(rt, seq, &damage, 1u) != XG_OK) {
                break;
            }
        }
        (void)XgSceneGraph_Destroy(graph);
    });

    sync.join();
    /* 等 render 侧至少消费一帧（**有界等待** ⇒ 判据不依赖"调度运气"） */
    for (int i = 0; i < 200 && consumedCount(&log) == 0u; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_EQ(XgRenderThread_Stop(rt), XG_OK);
    (void)XgDiag_SetHandler(nullptr, nullptr);

    std::vector<XgRenderFrameResult> frames;
    {
        std::lock_guard<std::mutex> lock(log.mutex);
        frames = log.frames;
    }
    CHECK(!frames.empty());

    /* ⚠ **断言数必须与调度无关**（断言数是进度事实源 ⇒ 不能随运行浮动）⇒
     *   逐帧检查**归约成一个布尔**再断言 ⇒ 断言条数固定。 */
    bool orderOk = true;
    uint64_t prevSeq = 0u;
    for (size_t i = 0; i < frames.size(); ++i) {
        if (frames[i].seq <= prevSeq) {
            orderOk = false;
        }
        prevSeq = frames[i].seq;
    }
    CHECK(orderOk);  /* ★ 帧序号严格递增 */

    /* 每帧的摘要必须与 sync 侧独立复算的一致（⇒ 交接保真，与调度无关） */
    std::vector<std::pair<uint64_t, uint64_t>> entries;
    {
        std::lock_guard<std::mutex> lock(table.mutex);
        entries = table.entries;
    }
    CHECK(!entries.empty());
    bool digestOk = true;
    for (size_t i = 0; i < frames.size(); ++i) {
        bool found = false;
        for (size_t e = 0; e < entries.size(); ++e) {
            if (entries[e].first == frames[i].seq) {
                found = true;
                if (frames[i].digest != entries[e].second) {
                    digestOk = false;
                }
                break;
            }
        }
        if (!found) {
            digestOk = false;
        }
    }
    CHECK(digestOk);  /* ★ 逐帧摘要一致（交接保真） */

    XgRenderThreadStats stats;
    XgRenderThread_AskStats(rt, &stats);
    /* ★ 恒等式：每一帧要么被渲染、要么被丢弃、要么仍在途 ⇒ **无帧静默丢失** */
    CHECK_EQ(stats.published, stats.rendered + stats.dropped + stats.pending);
    CHECK(stats.maxPending <= 2u);   /* ★ 队列有界 */
    CHECK(stats.rendered > 0u);
    CHECK(stats.published > 0u);
    CHECK(stats.dropped == 0u || diagCount.load() > 0);  /* ★ 丢弃必被诊断 */
    XgRenderThread_Destroy(rt);
}

/* ────────────────────────────────────────────────────────────────────────────
 *  场景图仍是线程亲和的（render 侧写不回场景图）
 * ──────────────────────────────────────────────────────────────────────────── */

XG_TEST(MTRenderThread, SceneGraphStaysThreadAffine) {
    XgHandle graph = XG_HANDLE_NULL;
    CHECK_EQ(XgSceneGraph_Create(&graph), XG_OK);
    CHECK(!XgHandle_IsNull(graph));
    if (XgHandle_IsNull(graph)) {
        return;
    }
    XgHandle node = XG_HANDLE_NULL;
    CHECK_EQ(XgSceneGraph_AppendChild(graph, XG_SCENE_NODE_CONTENT, &node), XG_OK);

    /* 另一个线程访问 ⇒ XG_WRONG_THREAD（**可诊断的错误码**，不是 UB） */
    XgStatus foreign = XG_OK;
    std::thread other([&]() { foreign = XgSceneGraph_SetOpacity(node, 0.25f); });
    other.join();
    CHECK_EQ(foreign, XG_WRONG_THREAD);

    /* 亲和线程访问 ⇒ 正常 */
    CHECK_EQ(XgSceneGraph_SetOpacity(node, 0.25f), XG_OK);
    CHECK_EQ(XgSceneGraph_Destroy(graph), XG_OK);
}

/* ────────────────────────────────────────────────────────────────────────────
 *  阳性对照 ①：弱化交接同步 ⇒ TSan 必须报出竞争
 * ──────────────────────────────────────────────────────────────────────────── */

XG_TEST(MTRenderThread, RaceControlWeakenedHandoff) {
    XgRenderThread* rt = nullptr;
    CHECK_EQ(XgRenderThread_Create(nullptr, nullptr, &rt), XG_OK);
    CHECK(rt != nullptr);
    if (rt == nullptr) {
        return;
    }

    XgRenderHandoffMode mode = XG_RENDER_HANDOFF_UNSYNCHRONIZED;
    CHECK_EQ(XgRenderThread_AskHandoffMode(rt, &mode), XG_OK);
    CHECK_EQ(mode, XG_RENDER_HANDOFF_STRICT);  /* ★ 默认必须是严格模式 */

    /* 越界位模式必须被拒（**按原始位模式判定** ⇒ 不触发枚举越界的 UB） */
    XgRenderHandoffMode bogus = XG_RENDER_HANDOFF_STRICT;
    const int32_t rawBogus = 7;
    memcpy(&bogus, &rawBogus, sizeof(bogus));
    CHECK_EQ(XgRenderThread_SetHandoffMode(rt, bogus), XG_BAD_PARAM);

    if (!envEnabled("XGUI_RT_RACE_HANDOFF")) {
        XgRenderThread_Destroy(rt);
        return;
    }

    /* 弱化同步（去掉互斥量）⇒ 同一段代码**必须**被 TSan 报出竞争。
     * ⚠ **必须是两个线程**：生产与消费若在同一线程 ⇒ 程序序已定序 ⇒ **没有
     *   竞争** ⇒ 判据会"假绿"（这正是阳性对照自身要防的坑）⇒ 这里让 sync
     *   侧跑在本线程、render 侧跑在库起的渲染线程上。 */
    CHECK_EQ(XgRenderThread_SetHandoffMode(rt, XG_RENDER_HANDOFF_UNSYNCHRONIZED), XG_OK);
    CHECK_EQ(XgRenderThread_Start(rt), XG_OK);
    std::thread sync([&]() {
        for (uint64_t i = 0u; i < 50u; ++i) {
            XgPaintSink* sink = nullptr;
            if (XgRenderThread_BeginFrame(rt, &sink) != XG_OK) {
                break;
            }
            emitRect(sink, 1, 2, 3, 4, nullptr);
            if (XgRenderThread_CommitFrame(rt, i + 1u, nullptr, 0u) != XG_OK) {
                break;
            }
        }
    });
    sync.join();
    CHECK_EQ(XgRenderThread_Stop(rt), XG_OK);
    XgRenderThread_Destroy(rt);
}

/* ────────────────────────────────────────────────────────────────────────────
 *  阳性对照 ②：render 线程读一个被 sync 线程写的**共享计数器**（无同步）
 * ──────────────────────────────────────────────────────────────────────────── */

XG_TEST(MTRenderThread, RaceControlSharedCounter) {
    if (!envEnabled("XGUI_RT_RACE_COUNTER")) {
        /* ★ 默认**不**制造竞争（否则常规构建一直报竞争 ⇒ 噪声淹没真红） */
        CHECK_EQ(g_raceCounter, 0u);
        return;
    }

    uint64_t observed = 0u;
    XgRenderThread* rt = nullptr;
    CHECK_EQ(XgRenderThread_Create(observeRacyCounter, &observed, &rt), XG_OK);
    CHECK(rt != nullptr);
    if (rt == nullptr) {
        return;
    }
    CHECK_EQ(XgRenderThread_Start(rt), XG_OK);

    std::thread sync([&]() {
        for (uint64_t i = 0u; i < 50u; ++i) {
            XgPaintSink* sink = nullptr;
            if (XgRenderThread_BeginFrame(rt, &sink) != XG_OK) {
                break;
            }
            emitRect(sink, 1, 1, 2, 2, nullptr);
            if (XgRenderThread_CommitFrame(rt, i + 1u, nullptr, 0u) != XG_OK) {
                break;
            }
            /* ★ 无同步的写：发生在**发布之后** ⇒ 与 render 侧的读并发 */
            g_raceCounter += 1u;
        }
    });
    sync.join();
    CHECK_EQ(XgRenderThread_Stop(rt), XG_OK);
    CHECK(g_raceCounter > 0u);
    XgRenderThread_Destroy(rt);
}
