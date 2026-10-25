/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPresentScheduler.cpp
 *  模块:   tests（单元测试） / render（L4 渲染与合成） / present（呈现调度）
 *  职责:   帧调度（vsync/节流）的行为用例：刷新间隔推导、降级、无变化跳帧与并发
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **判据不依赖真实时钟，也不依赖平台是否已初始化**：时刻由测试自己推进
 *      （层内假时钟）＋ 呈现环境由测试**显式注入** ⇒ 判据确定（"等待 N 毫秒再
 *      断言"与"看平台当前状态"这两类判据必然 flaky）。**降级必须可见**：无垂直
 *      同步能力时 VSYNC/FIFO 降级为立即呈现 ⇒ 三件事同时断言：① 每帧都呈现
 *      （**不静默节流**）；② 降级计数递增；③ **记了诊断**（07 篇 §6.1）⇒ 降级
 *      不是静默行为，"界面发黏且无处可查"被堵住。
 *
 *      **不排队、不累积**：间隔内连续提交 N 次 ⇒ 跳过 N 次，但"下一个刷新槽"恒
 *      为 lastPresent ＋ interval（**不随跳过次数往后推**）⇒ 被跳过的帧不会积压。
 *      **并发的证据与边界**：各线程各持自己的后端并发提交 ⇒ 各槽计数**精确**、
 *      互不串扰 ⇒ 这是"槽位状态在锁内更新"的证据。★ 跨槽访问由**线程亲和**
 *      拒绝（XG_WRONG_THREAD）⇒ 本文件**不**用"一个后端多线程提交"当判据（那
 *      是被设计拒绝的用法，不是竞态）；锁必要性的阳性对照见交付报告。
 *------------------------------------------------------------------------------
 *  依赖:   core/diag、core/mem、core/status、render/backend、render/paintcmd、
 *          render/present（层内）
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例至少执行一条断言
 *  线程:   单线程（并发用例用 std::thread 造多后端并发提交）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（W-VSYNC：帧调度的判据——刷新间隔推导、无垂直同
 *                      步能力时的如实降级、无变化跳帧、不排队不累积、并发无串扰）
 *============================================================================*/
#include <string.h>

#include <limits>
#include <thread>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Render/Internal/Rasterizer.h"
#include "Render/Present/Internal/PresentBackend.h"
#include "Render/Present/Internal/PresentDecision.h"
#include "Render/Present/Internal/PresentEnv.h"

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/Backend.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Render/RenderGraph.h"

namespace {

/// 缺省刷新间隔（60 Hz ≈ 16.67 ms；与层内缺省同源）。
constexpr int64_t kIntervalNs = XG_PRESENT_DEFAULT_INTERVAL_NS;
/// 半个间隔（5 ms）——落在间隔内 ⇒ VSYNC/FIFO 必跳过。
constexpr int64_t kHalfNs = 5000000LL;
/// 120 Hz 的刷新间隔（≈ 8.33 ms）——用来证明节奏**跟着显示器走**。
constexpr int64_t kInterval120Ns = 8333333LL;

/**
 * 假时钟（层内注入点）。
 *
 * ⚠ **线程局部**：并发用例里多个线程各自推进自己的时钟 ⇒ 共享一个全局时钟就是
 *   自造的数据竞争（判据会 flaky，且 TSan 会报）⇒ 每线程一份。
 */
thread_local int64_t gFakeNowNs = 0;

int64_t fakeClock(void* /*user*/) {
    return gFakeNowNs;
}

/// 注入的呈现环境（白盒替身）。
XgPresentEnv envWith(float refreshHz, bool hasVsync) {
    XgPresentEnv env;
    env.hasVsync = hasVsync;
    env.refreshHz = refreshHz;
    env.source = XG_PRESENT_ENV_SOURCE_INJECTED;
    return env;
}

/* ── 诊断捕获（降级必须留下诊断） ─────────────────────────────────────────── */

/// 诊断捕获（记录**第一条**诊断 ⇒ 不受后续无关诊断干扰）。
struct DiagCapture {
    int         count;
    XgStatus    firstStatus;
    XgDiagLevel firstLevel;
    char        firstMessage[128];
};

void captureDiag(const XgDiagRecord* record, void* user) {
    DiagCapture* capture = static_cast<DiagCapture*>(user);
    if (capture == nullptr || record == nullptr) {
        return;
    }
    ++capture->count;
    if (capture->count != 1) {
        return;  /* 只留第一条 */
    }
    capture->firstStatus = record->status;
    capture->firstLevel = record->level;
    const char* msg = (record->message != nullptr) ? record->message : "";
    size_t i = 0u;
    while (msg[i] != '\0' && (i + 1u) < sizeof(capture->firstMessage)) {
        capture->firstMessage[i] = msg[i];
        ++i;
    }
    capture->firstMessage[i] = '\0';
}

void beginDiagCapture(DiagCapture* capture) {
    memset(capture, 0, sizeof(*capture));
    capture->firstStatus = XG_OK;
    (void)XgDiag_SetHandler(captureDiag, capture);
}

void endDiagCapture() {
    (void)XgDiag_SetHandler(nullptr, nullptr);
}

/* ── 渲染图夹具 ───────────────────────────────────────────────────────────── */

/// 渲染图夹具（arena 承载；graph 是 arena-scoped 所有权）。
struct GraphFixture {
    XgArena*       arena;       ///< 作用域分配器
    XgRenderGraph* graph;       ///< 有内容的帧（1 个 pass）
    XgRenderGraph* emptyGraph;  ///< 空帧（0 个 pass ⇒ 无内容）
};

/// 造一个有内容的渲染图（1 条填充命令 ⇒ 1 个 pass）。
XgRenderGraph* makeContentGraph(XgArena* arena) {
    XgPaintSink* sink = nullptr;
    if (XgPaintSink_Create(arena, &sink) != XG_OK) {
        return nullptr;
    }
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect.origin.x = 0;
    cmd.payload.fillRect.rect.origin.y = 0;
    cmd.payload.fillRect.rect.size.width = 4;
    cmd.payload.fillRect.rect.size.height = 4;
    cmd.payload.fillRect.brush = nullptr;
    if (XgPaintSink_Emit(sink, &cmd) != XG_OK) {
        return nullptr;
    }
    XgPaintCmdStream stream;
    if (XgPaintSink_Freeze(sink, &stream) != XG_OK) {
        return nullptr;
    }
    XgRenderGraph* graph = nullptr;
    if (XgRenderGraph_Create(arena, &graph) != XG_OK) {
        return nullptr;
    }
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);
    if (XgRenderGraph_Build(graph, &stream, &target) != XG_OK) {
        return nullptr;
    }
    return graph;
}

/// 造一个**空**渲染图（0 条命令 ⇒ 0 个 pass ⇒ 本帧无内容）。
XgRenderGraph* makeEmptyGraph(XgArena* arena) {
    XgPaintSink* sink = nullptr;
    if (XgPaintSink_Create(arena, &sink) != XG_OK) {
        return nullptr;
    }
    XgPaintCmdStream stream;
    if (XgPaintSink_Freeze(sink, &stream) != XG_OK) {
        return nullptr;
    }
    XgRenderGraph* graph = nullptr;
    if (XgRenderGraph_Create(arena, &graph) != XG_OK) {
        return nullptr;
    }
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);
    if (XgRenderGraph_Build(graph, &stream, &target) != XG_OK) {
        return nullptr;
    }
    return graph;
}

/// 造好整套夹具（内部步骤逐条断言 ⇒ 夹具坏掉时报的是夹具不是被测物）。
GraphFixture makeGraphFixture() {
    GraphFixture fixture;
    fixture.arena = nullptr;
    fixture.graph = nullptr;
    fixture.emptyGraph = nullptr;
    CHECK_EQ(XgArena_Create(256u * 1024u, &fixture.arena), XG_OK);
    fixture.graph = makeContentGraph(fixture.arena);
    CHECK(fixture.graph != nullptr);
    fixture.emptyGraph = makeEmptyGraph(fixture.arena);
    CHECK(fixture.emptyGraph != nullptr);

    /* ★ 夹具自身的前置断言：**命令总数**才能判"有无内容"（pass 数恒 >= 1 ⇒
     *   用 pass 数判会恒为"有内容" ⇒ 判据无牙）⇒ 夹具必须坐实这条事实。 */
    uint32_t contentCmds = 0u;
    CHECK_EQ(XgRender_AskGraphCommandCount(fixture.graph, &contentCmds), XG_OK);
    CHECK(contentCmds > 0u);
    uint32_t emptyCmds = 0u;
    CHECK_EQ(XgRender_AskGraphCommandCount(fixture.emptyGraph, &emptyCmds), XG_OK);
    CHECK_EQ(emptyCmds, 0u);
    /* 反向对照：pass 数对空帧**也**是 1 ⇒ 证明"用 pass 数判有无内容"是错的。 */
    uint32_t emptyPasses = 0u;
    CHECK_EQ(XgRenderGraph_AskPassCount(fixture.emptyGraph, &emptyPasses), XG_OK);
    CHECK(emptyPasses >= 1u);
    return fixture;
}

/// 造一个已配置好的后端（注入环境 ＋ 假时钟）。
XgHandle makeBackend(float refreshHz, bool hasVsync, XgPresentMode mode) {
    XgHandle backend = XG_HANDLE_NULL;
    CHECK_EQ(XgRenderBackend_Create(&backend), XG_OK);
    XgPresentConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.clock = fakeClock;
    cfg.clockUser = nullptr;
    cfg.env = envWith(refreshHz, hasVsync);
    CHECK_EQ(XgRenderPresent_Configure(backend, &cfg), XG_OK);
    CHECK_EQ(XgBackend_SetPresentMode(backend, mode), XG_OK);
    return backend;
}

/// 读统计（夹具化 ⇒ 失败时报的是夹具）。
XgPresentStats askStats(XgHandle backend) {
    XgPresentStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgRenderPresent_AskStats(backend, &stats), XG_OK);
    return stats;
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 *  一、刷新间隔由**显示器刷新率**推导（宿主没有帧率旋钮）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderScheduler, IntervalIsDerivedFromDisplayRefreshRate) {
    /* 60 Hz ⇒ 16666667 ns（与缺省常量**逐位**一致 ⇒ 判据锚在缺省常量上）。 */
    CHECK_EQ(XgPresent_IntervalNsFromEnv(nullptr), XG_PRESENT_DEFAULT_INTERVAL_NS);
    XgPresentEnv env = envWith(60.0f, true);
    CHECK_EQ(XgPresent_IntervalNsFromEnv(&env), XG_PRESENT_DEFAULT_INTERVAL_NS);
    CHECK_EQ(XgPresent_IntervalNsFromEnv(&env), 16666667LL);

    /* 120 Hz / 144 Hz：间隔随刷新率缩放（⇒ 高刷屏上不会被限到 60 Hz）。 */
    env = envWith(120.0f, true);
    CHECK_EQ(XgPresent_IntervalNsFromEnv(&env), kInterval120Ns);
    env = envWith(144.0f, true);
    CHECK_EQ(XgPresent_IntervalNsFromEnv(&env), 6944444LL);

    /* 未知/非法刷新率 ⇒ 缺省 60 Hz（不猜、不静默用 0 ⇒ 0 会毒化决策层）。 */
    env = envWith(0.0f, true);
    CHECK_EQ(XgPresent_IntervalNsFromEnv(&env), XG_PRESENT_DEFAULT_INTERVAL_NS);
    env = envWith(-30.0f, true);
    CHECK_EQ(XgPresent_IntervalNsFromEnv(&env), XG_PRESENT_DEFAULT_INTERVAL_NS);
    env = envWith(std::numeric_limits<float>::quiet_NaN(), true);
    CHECK_EQ(XgPresent_IntervalNsFromEnv(&env), XG_PRESENT_DEFAULT_INTERVAL_NS);

    /* 极端刷新率 ⇒ 间隔恒 > 0（不产出 0，也不溢出成垃圾值）。 */
    env = envWith(1.0e9f, true);
    CHECK(XgPresent_IntervalNsFromEnv(&env) > 0);
    env = envWith(1.0e-6f, true);
    CHECK(XgPresent_IntervalNsFromEnv(&env) > 0);
}

XG_TEST(RenderScheduler, RhythmFollowsDisplayRefreshRateNotAHostKnob) {
    const GraphFixture fixture = makeGraphFixture();
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);

    /* 120 Hz：间隔 ≈ 8.33 ms ⇒ 在 8.4 ms 处**已经满了一个刷新槽** ⇒ 呈现。 */
    XgHandle fast = makeBackend(120.0f, true, XG_PRESENT_VSYNC);
    gFakeNowNs = 0;
    CHECK_EQ(XgBackend_SubmitFrame(fast, fixture.graph, &target), XG_OK);
    gFakeNowNs = kInterval120Ns + 1;
    CHECK_EQ(XgBackend_SubmitFrame(fast, fixture.graph, &target), XG_OK);
    const XgPresentStats fastStats = askStats(fast);
    CHECK_EQ(fastStats.presentedFrames, 2u);
    CHECK_EQ(fastStats.skippedFrames, 0u);

    /* ★ **对照组**（判据有牙的关键）：同一时刻序列在 60 Hz 下**必须**跳过那一帧
     *   ⇒ 若"间隔不跟着显示器走"（例如实现把间隔写死成缺省值）⇒ 两边读数相同
     *   ⇒ 这条断言与上面那条**一起**把"节奏由显示器决定"钉死。 */
    XgHandle slow = makeBackend(60.0f, true, XG_PRESENT_VSYNC);
    gFakeNowNs = 0;
    CHECK_EQ(XgBackend_SubmitFrame(slow, fixture.graph, &target), XG_OK);
    gFakeNowNs = kInterval120Ns + 1;
    CHECK_EQ(XgBackend_SubmitFrame(slow, fixture.graph, &target), XG_OK);
    const XgPresentStats slowStats = askStats(slow);
    CHECK_EQ(slowStats.presentedFrames, 1u);
    CHECK_EQ(slowStats.skippedFrames, 1u);
    CHECK_EQ(slowStats.skippedInterval, 1u);

    XgArena_Destroy(fixture.arena);
    CHECK_EQ(XgRenderBackend_Destroy(fast), XG_OK);
    CHECK_EQ(XgRenderBackend_Destroy(slow), XG_OK);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  二、无垂直同步能力 ⇒ **如实降级**（不静默节流、不阻塞等待）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderScheduler, DecisionDegradesVsyncWhenNoVsyncCapability) {
    XgPresentInput in;
    memset(&in, 0, sizeof(in));
    in.mode = XG_PRESENT_VSYNC;
    in.intervalNs = kIntervalNs;
    in.nowNs = kHalfNs;       /* 落在间隔内 ⇒ 若不降级就该跳过 */
    in.lastPresentNs = 0;
    in.hasLastPresent = true;
    in.hasContent = true;
    in.hasVsync = false;      /* ★ 无垂直同步能力 */

    XgPresentDecision dec;
    memset(&dec, 0, sizeof(dec));
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);                        /* 降级 ⇒ 仍然呈现（立即呈现） */
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_NONE);
    CHECK(dec.degraded);                       /* 降级**可见** */
    CHECK_EQ(dec.nextPresentNs, kHalfNs);      /* 没有"下一个刷新槽"可等 */

    /* FIFO 同样降级（07 篇 §6.5：与 vsync 等价）。 */
    in.mode = XG_PRESENT_FIFO;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);
    CHECK(dec.degraded);

    /* ★ **反向对照**：IMMEDIATE/MAILBOX 本就不需要垂直同步 ⇒ **不得**标降级
     *   （否则"降级"这个信号就失去了判别力 ⇒ 恒真）。 */
    in.mode = XG_PRESENT_IMMEDIATE;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);
    CHECK(!dec.degraded);
    in.mode = XG_PRESENT_MAILBOX;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);
    CHECK(!dec.degraded);

    /* ★ 再一条反向对照：**有**垂直同步能力时**不得**标降级（否则恒真）。 */
    in.mode = XG_PRESENT_VSYNC;
    in.hasVsync = true;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(!dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_INTERVAL);
    CHECK(!dec.degraded);
}

XG_TEST(RenderScheduler, BackendVsyncDegradesToImmediateAndRecordsDiagnostic) {
    const GraphFixture fixture = makeGraphFixture();
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);
    XgHandle backend = makeBackend(60.0f, /*hasVsync=*/false, XG_PRESENT_VSYNC);

    DiagCapture capture;
    beginDiagCapture(&capture);

    /* 三个远小于刷新间隔的时刻 ⇒ **不降级**的话这三帧都会被跳过（静默 60 Hz
     * 节流，表现为"界面发黏且无处可查"）；降级后**每帧都呈现**。 */
    gFakeNowNs = 0;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
    gFakeNowNs = kHalfNs;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
    gFakeNowNs = kHalfNs + 1;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);

    const XgPresentStats stats = askStats(backend);
    CHECK_EQ(stats.presentedFrames, 3u);
    CHECK_EQ(stats.skippedFrames, 0u);
    CHECK_EQ(stats.degradedFrames, 3u);

    /* 降级**必须留下诊断**（07 篇 §6.1：每次降级记 XgDiag）⇒ 不是静默行为。 */
    CHECK(capture.count >= 1);
    CHECK_EQ(capture.firstStatus, XG_PLATFORM_VSYNC_UNAVAILABLE);
    CHECK_EQ(capture.firstLevel, XG_DIAG_WARN);
    CHECK(strstr(capture.firstMessage, "vsync") != nullptr);

    endDiagCapture();
    XgArena_Destroy(fixture.arena);
    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  三、本帧无内容 ⇒ 跳帧（不占刷新槽），且理由与"未到间隔"**分列**
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderScheduler, DecisionSkipsEmptyFrameBeforeIntervalCheck) {
    XgPresentInput in;
    memset(&in, 0, sizeof(in));
    in.mode = XG_PRESENT_VSYNC;
    in.intervalNs = kIntervalNs;
    in.nowNs = kHalfNs;
    in.lastPresentNs = 0;
    in.hasLastPresent = true;
    in.hasContent = false;   /* ★ 本帧无内容 */
    in.hasVsync = true;

    XgPresentDecision dec;
    memset(&dec, 0, sizeof(dec));
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(!dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_NO_CHANGE);
    CHECK(!dec.degraded);
    /* 锚点不动 ⇒ 下一个刷新槽仍是 lastPresent ＋ interval。 */
    CHECK_EQ(dec.nextPresentNs, kIntervalNs);
}

XG_TEST(RenderScheduler, EmptyFrameIsSkippedWithoutConsumingTheSlot) {
    const GraphFixture fixture = makeGraphFixture();
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);
    XgHandle backend = makeBackend(60.0f, /*hasVsync=*/true, XG_PRESENT_VSYNC);

    /* ★ **首帧必呈现**（沿用既有不变量）：没有对齐锚点时，空帧**也**呈现 ⇒ 且
     *   首帧会把**目标清空**（窗口 resize 后目标重建 ⇒ 首帧若被跳过 ⇒ 旧像素
     *   会留在屏幕上）⇒ 这是"无内容跳帧"的**边界**，不是例外。 */
    gFakeNowNs = 0;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.emptyGraph, &target), XG_OK);
    XgPresentStats stats = askStats(backend);
    CHECK_EQ(stats.presentedFrames, 1u);
    CHECK_EQ(stats.skippedFrames, 0u);
    CHECK(stats.hasLastPresent);
    CHECK_EQ(stats.lastPresentNs, 0);

    /* 已有锚点后的**空帧** ⇒ 不呈现、不占刷新槽（"无变化时的跳帧"）。 */
    gFakeNowNs = kHalfNs;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.emptyGraph, &target), XG_OK);
    stats = askStats(backend);
    CHECK_EQ(stats.presentedFrames, 1u);
    CHECK_EQ(stats.skippedFrames, 1u);
    CHECK_EQ(stats.skippedNoChange, 1u);
    CHECK_EQ(stats.skippedInterval, 0u);
    /* 锚点**没有**被空帧推动（仍停在 0）⇒ 下一个刷新槽不变。 */
    CHECK_EQ(stats.lastPresentNs, 0);
    CHECK_EQ(stats.nextPresentNs, kIntervalNs);

    /* ★ 间隔内的**空帧**仍判"无变化"（不是"未到间隔"）⇒ 两种跳帧**分列**
     *   （否则统计里混成一类 ⇒ 排障时分不出来）。 */
    gFakeNowNs = kHalfNs + 1;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.emptyGraph, &target), XG_OK);
    stats = askStats(backend);
    CHECK_EQ(stats.presentedFrames, 1u);
    CHECK_EQ(stats.skippedFrames, 2u);
    CHECK_EQ(stats.skippedNoChange, 2u);
    CHECK_EQ(stats.skippedInterval, 0u);
    /* 分类计数之和恒等于总跳过数（统计自洽）。 */
    CHECK_EQ(stats.skippedNoChange + stats.skippedInterval, stats.skippedFrames);

    /* 到了刷新槽的**有内容**帧 ⇒ 呈现（锚点推进）。 */
    gFakeNowNs = kIntervalNs;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
    stats = askStats(backend);
    CHECK_EQ(stats.presentedFrames, 2u);
    CHECK_EQ(stats.skippedFrames, 2u);
    CHECK_EQ(stats.lastPresentNs, kIntervalNs);

    XgArena_Destroy(fixture.arena);
    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  四、**不排队、不累积**（07 篇 §6.5 的 2026-10-24 裁定）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderScheduler, SkippedFramesDoNotAccumulateIntoTheNextSlot) {
    const GraphFixture fixture = makeGraphFixture();
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);
    XgHandle backend = makeBackend(60.0f, /*hasVsync=*/true, XG_PRESENT_VSYNC);

    /* 首帧呈现 ⇒ 锚点 = 0。 */
    gFakeNowNs = 0;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
    XgPresentStats stats = askStats(backend);
    CHECK_EQ(stats.presentedFrames, 1u);
    CHECK_EQ(stats.lastPresentNs, 0);

    /* 间隔内连提 5 次 ⇒ 全部跳过。 */
    for (int i = 1; i <= 5; ++i) {
        gFakeNowNs = static_cast<int64_t>(i) * 1000LL;
        CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
    }
    stats = askStats(backend);
    CHECK_EQ(stats.presentedFrames, 1u);
    CHECK_EQ(stats.skippedFrames, 5u);
    CHECK_EQ(stats.skippedInterval, 5u);
    CHECK_EQ(stats.skippedNoChange, 0u);
    /* ★ **不累积**：下一个刷新槽恒为 lastPresent ＋ interval（= 缺省间隔），
     *   **不是**"now ＋ 5×间隔"（那是限流器/积压队列的形态）。 */
    CHECK_EQ(stats.nextPresentNs, kIntervalNs);
    CHECK_EQ(stats.lastPresentNs, 0);

    /* 到了那个槽就呈现 ⇒ 跳过的 5 帧**没有**把槽往后推。 */
    gFakeNowNs = kIntervalNs;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
    stats = askStats(backend);
    CHECK_EQ(stats.presentedFrames, 2u);
    CHECK_EQ(stats.skippedFrames, 5u);
    CHECK_EQ(stats.lastPresentNs, kIntervalNs);
    CHECK_EQ(stats.nextPresentNs, kIntervalNs * 2);

    XgArena_Destroy(fixture.arena);
    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  五、平台事实查询：诚实、可重复、失败不写出参
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderScheduler, PlatformEnvQueryIsHonestAndRepeatable) {
    XgPresentEnv env;
    memset(&env, 0, sizeof(env));
    /* 平台未就绪**不是失败**（环境仍然成立 ⇒ 决策据此降级为立即呈现）。 */
    CHECK_EQ(XgPresentEnv_QueryPlatform(&env), XG_OK);
    CHECK_EQ(env.source, XG_PRESENT_ENV_SOURCE_PLATFORM);
    /* 刷新率不会是负数（0 = 未知 ⇒ 推导时取缺省 60 Hz）。 */
    CHECK(!(env.refreshHz < 0.0f));
    CHECK(XgPresent_IntervalNsFromEnv(&env) > 0);

    /* ★ **可重复**：两次查询结果一致 ⇒ 判据不会因为"平台上一次状态"而漂移。 */
    XgPresentEnv again;
    memset(&again, 0, sizeof(again));
    CHECK_EQ(XgPresentEnv_QueryPlatform(&again), XG_OK);
    CHECK_EQ(env.hasVsync, again.hasVsync);
    CHECK_NEAR(env.refreshHz, again.refreshHz, 0.001);

    /* 空出参 ⇒ XG_BAD_PARAM（且**不写**任何东西）。 */
    CHECK_EQ(XgPresentEnv_QueryPlatform(nullptr), XG_BAD_PARAM);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  七、跨线程访问后端：**必须**被线程亲和拒绝，且不得改动状态
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderScheduler, CrossThreadSubmitIsRejectedAndKeepsStateIntact) {
    const GraphFixture fixture = makeGraphFixture();
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);
    XgHandle backend = makeBackend(60.0f, /*hasVsync=*/true, XG_PRESENT_VSYNC);

    /* 主线程先呈现一帧（建立对齐锚点）。 */
    gFakeNowNs = 0;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);

    /* 别的线程提交同一后端 ⇒ **必须**被线程亲和拒绝（XG_WRONG_THREAD），
     * 且**不得**改动后端的计数与锚点（⇒ 帧调度状态是**线程独占**的）。 */
    XgStatus foreign = XG_OK;
    std::thread worker([&foreign, backend, &fixture, &target]() {
        foreign = XgBackend_SubmitFrame(backend, fixture.graph, &target);
    });
    worker.join();
    CHECK_EQ(foreign, XG_WRONG_THREAD);

    const XgPresentStats stats = askStats(backend);
    CHECK_EQ(stats.presentedFrames, 1u);
    CHECK_EQ(stats.skippedFrames, 0u);
    CHECK_EQ(stats.lastPresentNs, 0);
    CHECK(stats.hasLastPresent);

    XgArena_Destroy(fixture.arena);
    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  六、并发：各后端并发提交 ⇒ 计数精确、互不串扰
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderScheduler, ConcurrentBackendsDoNotInterfere) {
    constexpr int kThreads = 4;
    constexpr int kFrames = 64;

    /* 每个线程一个后端（后端是**线程亲和**的 ⇒ 跨线程提交本就被拒绝 ⇒ 这里
     * 造的是"多后端并发"这一真实场景，而不是被设计拒绝的用法）。 */
    struct Outcome {
        bool     ok;
        uint64_t presented;
        uint64_t skipped;
    };
    Outcome outcomes[kThreads];
    memset(outcomes, 0, sizeof(outcomes));

    std::thread workers[kThreads];
    for (int t = 0; t < kThreads; ++t) {
        workers[t] = std::thread([t, &outcomes]() {
            Outcome result;
            result.ok = false;
            result.presented = 0u;
            result.skipped = 0u;

            XgArena* arena = nullptr;
            if (XgArena_Create(256u * 1024u, &arena) != XG_OK) {
                outcomes[t] = result;
                return;
            }
            XgRenderGraph* graph = makeContentGraph(arena);
            XgHandle backend = XG_HANDLE_NULL;
            if (graph == nullptr || XgRenderBackend_Create(&backend) != XG_OK) {
                XgArena_Destroy(arena);
                outcomes[t] = result;
                return;
            }
            XgPresentConfig cfg;
            memset(&cfg, 0, sizeof(cfg));
            cfg.clock = fakeClock;
            cfg.env = envWith(60.0f, true);
            (void)XgRenderPresent_Configure(backend, &cfg);
            (void)XgBackend_SetPresentMode(backend, XG_PRESENT_VSYNC);
            const XgRectI target = XgRectI_Make(0, 0, 16, 16);
            for (int i = 0; i < kFrames; ++i) {
                /* 每帧都落在间隔之外 ⇒ 恒呈现（⇒ 计数可精确预测）。 */
                gFakeNowNs = static_cast<int64_t>(i) * kIntervalNs;
                (void)XgBackend_SubmitFrame(backend, graph, &target);
            }
            XgPresentStats stats;
            memset(&stats, 0, sizeof(stats));
            if (XgRenderPresent_AskStats(backend, &stats) == XG_OK) {
                result.presented = stats.presentedFrames;
                result.skipped = stats.skippedFrames;
                result.ok = true;
            }
            (void)XgRenderBackend_Destroy(backend);
            XgArena_Destroy(arena);
            outcomes[t] = result;
        });
    }
    for (int t = 0; t < kThreads; ++t) {
        workers[t].join();
    }

    for (int t = 0; t < kThreads; ++t) {
        CHECK(outcomes[t].ok);
        /* 每个后端各自呈现了 kFrames 帧（间隔恰好 ⇒ 每帧都落在槽边界上）
         * ⇒ **互不串扰**：别的线程的提交不会把自己的计数搅进来。 */
        CHECK_EQ(outcomes[t].presented, static_cast<uint64_t>(kFrames));
        CHECK_EQ(outcomes[t].skipped, 0u);
    }
}
