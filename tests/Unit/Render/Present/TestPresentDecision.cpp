/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPresentDecision.cpp
 *  模块:   tests（单元测试） / render（L4 渲染与合成） / present（呈现策略）
 *  职责:   呈现决策（纯函数）与呈现模式接线（后端呈现路径）的行为用例
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **判据全部走层内假时钟**：时刻由测试自己推进（gFakeNowNs），经层内注入
 *      点 XgRenderPresent_Configure 交给后端 ⇒ 呈现节奏的判据**不依赖真实时
 *      钟**（"等待 N 毫秒再断言"这类判据必然 flaky，且"多等一会儿就红"是伪
 *      绿灯）。纯函数部分则直接以入参驱动，两次调用必得同一结果。
 *
 *      **断言的是"逐模式的呈现/跳过序列"**：IMMEDIATE/MAILBOX 恒呈现；VSYNC
 *      与 FIFO 在刷新间隔未到时跳过、满间隔呈现（FIFO 的跳过含义是"排队"）。
 *      后端读点用例直接断言"设 IMMEDIATE 与设 VSYNC 的呈现次数不同"——这正
 *      是改前的缺陷形态（两者完全相同 ⇒ setter 静默无效）。
 *      **越界枚举的 UB-free 契约**：越界枚举值按 C++ 标准就是 UB（UBSan 的 enum
 *      检查会报 "load of value N, which is not a valid value for type"）⇒ 造越界
 *      值的那段代码按 tests/Framework/NoSanitizeEnum.h 局部豁免 ⇒ 而**实现侧仍
 *      受 UBSan 全量保护**（它必须能 UB-free 地拒绝越界值）⇒ 这些用例在 UBSan
 *      构型下**会咬**：实现一旦对越界枚举取值，进程直接 abort ⇒ 判红。
 *
 *      **白盒测试**：直接引用 Render 层的私有头（PresentDecision.h /
 *      PresentBackend.h / Internal/Rasterizer.h）——仅测试目标可见（tests/
 *      CMakeLists.txt 的白盒 include 约定）。
 *------------------------------------------------------------------------------
 *  依赖:   core/mem、core/status、draw/rect、render/backend、render/paintcmd、
 *          render/paintsink、render/rendergraph、render/present（层内）
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例至少执行一条断言
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-L4：呈现决策纯函数 + 模式接线的行为用例）
 *      2026-10-24  rev2  补越界模式的 UB-free 拒绝、setter 下界（不毒化通路）、
 *                      时刻归一三条判据（各带阳性对照）
 *      2026-10-24  rev3  "退回绝对纪元"那条判据**换采样顺序**（先采绝对纪元、
 *                      后采 now）＋ 订正注释（采样顺序是判据的一部分）
 *                      （W-V-D 入库条件 C1：原写法恒真 ⇒ 抓不住该回归）
 *============================================================================*/
#include <string.h>

#include <chrono>

#include "Framework/Assert.h"
#include "Framework/NoSanitizeEnum.h"
#include "Framework/Runner.h"

#include "Render/Internal/Rasterizer.h"
#include "Render/Present/Internal/PresentBackend.h"
#include "Render/Present/Internal/PresentDecision.h"
#include "Render/Present/Internal/PresentEnv.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/Backend.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Render/RenderGraph.h"

namespace {

/// 刷新间隔（缺省 60 Hz ≈ 16.67 ms；与层内缺省同源）。
constexpr int64_t kIntervalNs = XG_PRESENT_DEFAULT_INTERVAL_NS;

/// 注入的呈现环境（白盒替身）：**有垂直同步能力 ＋ 60 Hz**。
///
/// ⚠ **必须显式注入**：后端默认的环境来自**平台事实**（XgPlatform_HasCap ＋
///   显示器刷新率）⇒ 同一进程里"平台是否已初始化"会改变它 ⇒ 判据若依赖默认
///   环境就**不确定**（另一个用例先初始化平台 ⇒ 本用例读到不同的环境 ⇒ 假红/
///   假绿）⇒ 一律注入 ⇒ 判据确定。
XgPresentEnv injectedEnv() {
    XgPresentEnv env;
    env.hasVsync = true;
    env.refreshHz = 60.0f;
    env.source = XG_PRESENT_ENV_SOURCE_INJECTED;
    return env;
}

/// 半个间隔（5 ms）——落在间隔内 ⇒ VSYNC/FIFO 必跳过。
constexpr int64_t kHalfNs = 5000000LL;

/// 假时钟的当前时刻（纳秒）：**由测试自己推进**，不读真实时钟。
int64_t gFakeNowNs = 0;

/// 假时钟（层内注入点）：恒返回 gFakeNowNs。
int64_t fakeClock(void* /*user*/) {
    return gFakeNowNs;
}

/// 构造一个越界的枚举值（**运行期**转换：常量越界的转换在 C++ 里是未定义
/// 的，编译器会直接判红，故用运行期值绕过——测试要的是"越界被拒绝"）。
XGUI_TEST_NO_SANITIZE_ENUM
XgStatus decideWithOutOfRangeMode(const XgPresentInput* in, uint32_t raw,
                                  XgPresentDecision* out) {
    /* ⚠ **整段 no_sanitize**：越界枚举值按 C++ 标准就是 UB（UBSan 的 enum 检查
     *   会报 "load of value N, which is not a valid value for type"），而本用例
     *   要验证的恰恰是"越界的模式必须被拒"⇒ 这个 UB 是**被测行为本身**，不是
     *   缺陷 ⇒ 只把"产生并传递该值"的这段代码排除出 UBSan
     *   （见 tests/Framework/NoSanitizeEnum.h 与先例 TestNotify.cpp）。
     *   ⇒ **被调方（实现）仍受 UBSan 全量保护**：它必须能**不触发 UB** 地拒绝
     *   越界值（否则 UBSan 构型带 -fno-sanitize-recover=undefined ⇒ 进程 abort
     *   ⇒ 本用例判红）。 */
    XgPresentInput copy = *in;
    XgPresentMode invalid = XG_PRESENT_VSYNC;
    const size_t n = (sizeof(invalid) < sizeof(raw)) ? sizeof(invalid) : sizeof(raw);
    memcpy(&invalid, &raw, n);
    copy.mode = invalid;
    return XgPresent_Decide(&copy, out);
}

/// 造一个**越界**的呈现模式并交给后端 setter（**必须整体 no_sanitize**：理由同上）。
XGUI_TEST_NO_SANITIZE_ENUM
XgStatus setOutOfRangePresentMode(XgHandle backend, uint32_t raw) {
    XgPresentMode invalid = XG_PRESENT_VSYNC;
    const size_t n = (sizeof(invalid) < sizeof(raw)) ? sizeof(invalid) : sizeof(raw);
    memcpy(&invalid, &raw, n);
    return XgBackend_SetPresentMode(backend, invalid);
}

/// 负时刻的时刻源（层内注入点）：恒返回 -1。
int64_t negativeClock(void* /*user*/) {
    return -1;
}

/// 提交一帧用的渲染图与其作用域分配器。
struct FrameFixture {
    XgArena*      arena;  ///< 作用域分配器（渲染图的所有者）
    XgRenderGraph* graph; ///< 渲染图
};

/// 造一个可提交的渲染图（内部步骤逐条断言 ⇒ 夹具坏掉时报的是夹具不是被测物）。
FrameFixture makeFrame() {
    FrameFixture fixture;
    fixture.arena = nullptr;
    fixture.graph = nullptr;
    CHECK_EQ(XgArena_Create(256u * 1024u, &fixture.arena), XG_OK);

    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(fixture.arena, &sink), XG_OK);
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect.origin.x = 0;
    cmd.payload.fillRect.rect.origin.y = 0;
    cmd.payload.fillRect.rect.size.width = 4;
    cmd.payload.fillRect.rect.size.height = 4;
    cmd.payload.fillRect.brush = nullptr;
    CHECK_EQ(XgPaintSink_Emit(sink, &cmd), XG_OK);
    XgPaintCmdStream stream;
    CHECK_EQ(XgPaintSink_Freeze(sink, &stream), XG_OK);

    CHECK_EQ(XgRenderGraph_Create(fixture.arena, &fixture.graph), XG_OK);
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);
    CHECK_EQ(XgRenderGraph_Build(fixture.graph, &stream, &target), XG_OK);
    return fixture;
}

/// 一串提交时刻（纳秒）：0 → 半间隔 → 恰好一个间隔 → 间隔+半 → 两个间隔。
constexpr int64_t kSeqTimes[5] = {
    0,
    5000000LL,
    XG_PRESENT_DEFAULT_INTERVAL_NS,
    XG_PRESENT_DEFAULT_INTERVAL_NS + 5000000LL,
    2LL * XG_PRESENT_DEFAULT_INTERVAL_NS
};

/// 逐次提交后的呈现/跳过计数。
struct SeqResult {
    uint64_t presented[5];  ///< 每次提交后的已呈现帧数
    uint64_t skipped[5];    ///< 每次提交后的已跳过帧数
};

/// 在固定的一串时刻上跑一遍某种呈现模式，返回逐次计数。
///
/// ⚠ **同一渲染图重复提交**：公共面禁止的是"提交后**再修改**该图"，本用例
///   只提交不改图 ⇒ 合规；改图会引入与呈现决策无关的变量。
SeqResult runSequence(XgPresentMode mode, const FrameFixture& fixture) {
    SeqResult result;
    memset(&result, 0, sizeof(result));

    XgHandle backend = XG_HANDLE_NULL;
    CHECK_EQ(XgRenderBackend_Create(&backend), XG_OK);
    XgPresentConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.clock = fakeClock;
    cfg.clockUser = nullptr;
    cfg.env = injectedEnv();
    CHECK_EQ(XgRenderPresent_Configure(backend, &cfg), XG_OK);
    CHECK_EQ(XgBackend_SetPresentMode(backend, mode), XG_OK);

    const XgRectI target = XgRectI_Make(0, 0, 16, 16);
    for (int i = 0; i < 5; ++i) {
        gFakeNowNs = kSeqTimes[i];
        CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
        XgPresentStats stats;
        memset(&stats, 0, sizeof(stats));
        CHECK_EQ(XgRenderPresent_AskStats(backend, &stats), XG_OK);
        result.presented[i] = stats.presentedFrames;
        result.skipped[i] = stats.skippedFrames;
    }
    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
    return result;
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 *  纯函数：逐模式语义
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderPresent, ImmediateAlwaysPresents) {
    XgPresentInput in;
    memset(&in, 0, sizeof(in));
    /* 决策输入的**两项节奏事实**（W-VSYNC）：本帧**有内容** ＋ **有垂直同步能力**
     * ⇒ 走"正常路径"（无内容 ⇒ 跳帧；无垂直同步能力 ⇒ 降级为立即呈现）。 */
    in.hasContent = true;
    in.hasVsync = true;
    in.mode = XG_PRESENT_IMMEDIATE;
    in.intervalNs = kIntervalNs;
    in.nowNs = kHalfNs;
    in.lastPresentNs = 0;
    in.hasLastPresent = true;

    XgPresentDecision dec;
    memset(&dec, 0, sizeof(dec));
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_NONE);
    CHECK_EQ(dec.nextPresentNs, kHalfNs);

    /* 间隔刚过时仍呈现（IMMEDIATE 不等 vsync）。 */
    in.nowNs = kIntervalNs;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_NONE);

    /* 首帧（无对齐锚点）同样呈现。 */
    in.hasLastPresent = false;
    in.nowNs = 0;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_NONE);
}

XG_TEST(RenderPresent, MailboxAlwaysPresents) {
    XgPresentInput in;
    memset(&in, 0, sizeof(in));
    /* 决策输入的**两项节奏事实**（W-VSYNC）：本帧**有内容** ＋ **有垂直同步能力**
     * ⇒ 走"正常路径"（无内容 ⇒ 跳帧；无垂直同步能力 ⇒ 降级为立即呈现）。 */
    in.hasContent = true;
    in.hasVsync = true;
    in.mode = XG_PRESENT_MAILBOX;
    in.intervalNs = kIntervalNs;
    in.nowNs = kHalfNs;
    in.lastPresentNs = 0;
    in.hasLastPresent = true;

    XgPresentDecision dec;
    memset(&dec, 0, sizeof(dec));
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_NONE);
    CHECK_EQ(dec.nextPresentNs, kHalfNs);

    /* 间隔未到也呈现（提交后立即返回；掉帧发生在显示端，不在本层）。 */
    in.nowNs = kIntervalNs - 1;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);

    /* 与 IMMEDIATE 的差别不在"是否呈现"，而在显示端取哪一帧（平台侧未接线）。 */
    in.nowNs = kIntervalNs * 3;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_NONE);
}

XG_TEST(RenderPresent, VsyncSkipsInsideIntervalAndPresentsAtBoundary) {
    XgPresentInput in;
    memset(&in, 0, sizeof(in));
    /* 决策输入的**两项节奏事实**（W-VSYNC）：本帧**有内容** ＋ **有垂直同步能力**
     * ⇒ 走"正常路径"（无内容 ⇒ 跳帧；无垂直同步能力 ⇒ 降级为立即呈现）。 */
    in.hasContent = true;
    in.hasVsync = true;
    in.mode = XG_PRESENT_VSYNC;
    in.intervalNs = kIntervalNs;
    in.lastPresentNs = 0;
    in.hasLastPresent = true;

    XgPresentDecision dec;
    memset(&dec, 0, sizeof(dec));

    /* 间隔内 ⇒ 跳过（对齐刷新槽）。 */
    in.nowNs = kHalfNs;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(!dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_INTERVAL);
    CHECK_EQ(dec.nextPresentNs, kIntervalNs);

    /* 恰好满一个间隔 ⇒ 呈现。 */
    in.nowNs = kIntervalNs;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_NONE);
    CHECK_EQ(dec.nextPresentNs, kIntervalNs * 2);

    /* 再过半间隔 ⇒ 又跳过。 */
    in.lastPresentNs = kIntervalNs;
    in.nowNs = kIntervalNs + kHalfNs;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(!dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_INTERVAL);
    CHECK_EQ(dec.nextPresentNs, kIntervalNs * 2);
}

XG_TEST(RenderPresent, FifoMatchesVsyncTimingButQueues) {
    XgPresentInput in;
    memset(&in, 0, sizeof(in));
    /* 决策输入的**两项节奏事实**（W-VSYNC）：本帧**有内容** ＋ **有垂直同步能力**
     * ⇒ 走"正常路径"（无内容 ⇒ 跳帧；无垂直同步能力 ⇒ 降级为立即呈现）。 */
    in.hasContent = true;
    in.hasVsync = true;
    in.mode = XG_PRESENT_FIFO;
    in.intervalNs = kIntervalNs;
    in.lastPresentNs = 0;
    in.hasLastPresent = true;

    XgPresentDecision dec;
    memset(&dec, 0, sizeof(dec));

    /* 间隔未到 ⇒ 跳过，但理由是"排队"（FIFO 像 vsync 但允许排队）。 */
    in.nowNs = kHalfNs;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(!dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_QUEUED);
    CHECK_EQ(dec.nextPresentNs, kIntervalNs);

    /* 时刻判定与 VSYNC 同：满间隔 ⇒ 呈现。 */
    in.nowNs = kIntervalNs;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_NONE);
}

XG_TEST(RenderPresent, FirstFrameAlwaysPresents) {
    XgPresentInput in;
    memset(&in, 0, sizeof(in));
    /* 决策输入的**两项节奏事实**（W-VSYNC）：本帧**有内容** ＋ **有垂直同步能力**
     * ⇒ 走"正常路径"（无内容 ⇒ 跳帧；无垂直同步能力 ⇒ 降级为立即呈现）。 */
    in.hasContent = true;
    in.hasVsync = true;
    in.intervalNs = kIntervalNs;
    in.nowNs = kHalfNs;
    in.hasLastPresent = false;  /* 首帧：没有对齐锚点 */

    XgPresentDecision dec;
    memset(&dec, 0, sizeof(dec));

    in.mode = XG_PRESENT_VSYNC;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_NONE);

    in.mode = XG_PRESENT_FIFO;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_NONE);
}

XG_TEST(RenderPresent, DecisionIsPureAndDoesNotTouchInput) {
    XgPresentInput in;
    memset(&in, 0, sizeof(in));
    /* 决策输入的**两项节奏事实**（W-VSYNC）：本帧**有内容** ＋ **有垂直同步能力**
     * ⇒ 走"正常路径"（无内容 ⇒ 跳帧；无垂直同步能力 ⇒ 降级为立即呈现）。 */
    in.hasContent = true;
    in.hasVsync = true;
    in.mode = XG_PRESENT_VSYNC;
    in.intervalNs = kIntervalNs;
    in.nowNs = kHalfNs;
    in.lastPresentNs = 0;
    in.hasLastPresent = true;
    const XgPresentInput snapshot = in;

    XgPresentDecision first;
    XgPresentDecision second;
    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));
    CHECK_EQ(XgPresent_Decide(&in, &first), XG_OK);
    CHECK_EQ(XgPresent_Decide(&in, &second), XG_OK);
    CHECK_EQ(first.present, second.present);
    CHECK_EQ(first.reason, second.reason);
    CHECK_EQ(first.nextPresentNs, second.nextPresentNs);
    /* 入参未被决策修改（纯函数）。 */
    CHECK_EQ(memcmp(&in, &snapshot, sizeof(in)), 0);
}

XG_TEST(RenderPresent, BadInputRejectedWithoutWritingOut) {
    XgPresentInput in;
    memset(&in, 0, sizeof(in));
    /* 决策输入的**两项节奏事实**（W-VSYNC）：本帧**有内容** ＋ **有垂直同步能力**
     * ⇒ 走"正常路径"（无内容 ⇒ 跳帧；无垂直同步能力 ⇒ 降级为立即呈现）。 */
    in.hasContent = true;
    in.hasVsync = true;
    in.mode = XG_PRESENT_VSYNC;
    in.intervalNs = kIntervalNs;
    in.nowNs = 100;
    in.lastPresentNs = 0;
    in.hasLastPresent = true;

    XgPresentDecision dec;
    memset(&dec, 0x5A, sizeof(dec));
    const XgPresentDecision sentinel = dec;

    CHECK_EQ(XgPresent_Decide(nullptr, &dec), XG_BAD_PARAM);
    CHECK_EQ(memcmp(&dec, &sentinel, sizeof(dec)), 0);
    CHECK_EQ(XgPresent_Decide(&in, nullptr), XG_BAD_PARAM);

    /* 越界模式（**实现侧必须 UB-free 地拒绝**：若实现对越界枚举做取值 ⇒
     *   UBSan 报 "load of value 99 …" ⇒ 转硬 ⇒ 进程 abort ⇒ 本用例判红）。 */
    CHECK_EQ(decideWithOutOfRangeMode(&in, 99u, &dec), XG_BAD_PARAM);
    CHECK_EQ(memcmp(&dec, &sentinel, sizeof(dec)), 0);

    /* 刷新间隔非正。 */
    in.mode = XG_PRESENT_VSYNC;
    in.intervalNs = 0;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_BAD_PARAM);
    in.intervalNs = -1;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_BAD_PARAM);

    /* 当前时刻为负。 */
    in.intervalNs = kIntervalNs;
    in.nowNs = -1;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_BAD_PARAM);

    /* 时钟倒流（上次呈现晚于当前时刻）。 */
    in.nowNs = 100;
    in.lastPresentNs = 200;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_BAD_PARAM);
    CHECK_EQ(memcmp(&dec, &sentinel, sizeof(dec)), 0);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  接线：呈现模式在后端呈现路径上真的生效
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderPresent, BackendVsyncSkipsInsideInterval) {
    XgHandle backend = XG_HANDLE_NULL;
    CHECK_EQ(XgRenderBackend_Create(&backend), XG_OK);
    XgPresentConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.clock = fakeClock;
    cfg.env = injectedEnv();
    CHECK_EQ(XgRenderPresent_Configure(backend, &cfg), XG_OK);
    CHECK_EQ(XgBackend_SetPresentMode(backend, XG_PRESENT_VSYNC), XG_OK);

    const FrameFixture fixture = makeFrame();
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);

    gFakeNowNs = 0;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
    gFakeNowNs = kHalfNs;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
    gFakeNowNs = kIntervalNs;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);

    XgPresentStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgRenderPresent_AskStats(backend, &stats), XG_OK);
    CHECK_EQ(stats.presentedFrames, 2u);
    CHECK_EQ(stats.skippedFrames, 1u);
    CHECK(stats.hasLastPresent);
    CHECK_EQ(stats.lastPresentNs, kIntervalNs);

    XgArena_Destroy(fixture.arena);
    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
}

XG_TEST(RenderPresent, BackendModeChangeTakesEffect) {
    XgHandle backend = XG_HANDLE_NULL;
    CHECK_EQ(XgRenderBackend_Create(&backend), XG_OK);
    XgPresentConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.clock = fakeClock;
    cfg.env = injectedEnv();
    CHECK_EQ(XgRenderPresent_Configure(backend, &cfg), XG_OK);

    const FrameFixture fixture = makeFrame();
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);

    /* VSYNC：首帧呈现 → 间隔内跳过 → 满间隔呈现。 */
    CHECK_EQ(XgBackend_SetPresentMode(backend, XG_PRESENT_VSYNC), XG_OK);
    gFakeNowNs = 0;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
    gFakeNowNs = kHalfNs;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);

    XgPresentStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgRenderPresent_AskStats(backend, &stats), XG_OK);
    CHECK_EQ(stats.presentedFrames, 1u);
    CHECK_EQ(stats.skippedFrames, 1u);

    /* 换成 IMMEDIATE ⇒ 同一个间隔内也呈现 ⇒ **模式真的生效**。 */
    CHECK_EQ(XgBackend_SetPresentMode(backend, XG_PRESENT_IMMEDIATE), XG_OK);
    gFakeNowNs = kHalfNs + 1;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
    CHECK_EQ(XgRenderPresent_AskStats(backend, &stats), XG_OK);
    CHECK_EQ(stats.presentedFrames, 2u);
    CHECK_EQ(stats.skippedFrames, 1u);

    /* 换回 VSYNC ⇒ 间隔未到 ⇒ 又跳过。 */
    CHECK_EQ(XgBackend_SetPresentMode(backend, XG_PRESENT_VSYNC), XG_OK);
    gFakeNowNs = kHalfNs + 2;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
    CHECK_EQ(XgRenderPresent_AskStats(backend, &stats), XG_OK);
    CHECK_EQ(stats.presentedFrames, 2u);
    CHECK_EQ(stats.skippedFrames, 2u);

    XgArena_Destroy(fixture.arena);
    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
}

XG_TEST(RenderPresent, BackendPerModeSequences) {
    const FrameFixture fixture = makeFrame();

    /* VSYNC：0 呈现 → 5ms 跳过 → 16.67ms 呈现 → 21.67ms 跳过 → 33.33ms 呈现。 */
    const SeqResult vsync = runSequence(XG_PRESENT_VSYNC, fixture);
    CHECK_EQ(vsync.presented[0], 1u);
    CHECK_EQ(vsync.presented[1], 1u);
    CHECK_EQ(vsync.presented[2], 2u);
    CHECK_EQ(vsync.presented[3], 2u);
    CHECK_EQ(vsync.presented[4], 3u);
    CHECK_EQ(vsync.skipped[0], 0u);
    CHECK_EQ(vsync.skipped[1], 1u);
    CHECK_EQ(vsync.skipped[2], 1u);
    CHECK_EQ(vsync.skipped[3], 2u);
    CHECK_EQ(vsync.skipped[4], 2u);

    /* FIFO：时刻判定与 VSYNC 同（07 篇 §6.5「与 vsync 等价」）。 */
    const SeqResult fifo = runSequence(XG_PRESENT_FIFO, fixture);
    CHECK_EQ(fifo.presented[0], 1u);
    CHECK_EQ(fifo.presented[1], 1u);
    CHECK_EQ(fifo.presented[2], 2u);
    CHECK_EQ(fifo.presented[3], 2u);
    CHECK_EQ(fifo.presented[4], 3u);
    CHECK_EQ(fifo.skipped[4], 2u);

    /* IMMEDIATE：恒呈现。 */
    const SeqResult immediate = runSequence(XG_PRESENT_IMMEDIATE, fixture);
    CHECK_EQ(immediate.presented[0], 1u);
    CHECK_EQ(immediate.presented[1], 2u);
    CHECK_EQ(immediate.presented[2], 3u);
    CHECK_EQ(immediate.presented[3], 4u);
    CHECK_EQ(immediate.presented[4], 5u);
    CHECK_EQ(immediate.skipped[4], 0u);

    /* MAILBOX：恒呈现（掉帧发生在显示端）。 */
    const SeqResult mailbox = runSequence(XG_PRESENT_MAILBOX, fixture);
    CHECK_EQ(mailbox.presented[0], 1u);
    CHECK_EQ(mailbox.presented[1], 2u);
    CHECK_EQ(mailbox.presented[2], 3u);
    CHECK_EQ(mailbox.presented[3], 4u);
    CHECK_EQ(mailbox.presented[4], 5u);
    CHECK_EQ(mailbox.skipped[4], 0u);

    XgArena_Destroy(fixture.arena);
}

XG_TEST(RenderPresent, BackendStatsRejectBadParams) {
    XgPresentStats stats;
    memset(&stats, 0x5A, sizeof(stats));
    const XgPresentStats sentinel = stats;

    CHECK_EQ(XgRenderPresent_AskStats(XG_HANDLE_NULL, &stats), XG_BAD_PARAM);
    CHECK_EQ(memcmp(&stats, &sentinel, sizeof(stats)), 0);

    XgHandle backend = XG_HANDLE_NULL;
    CHECK_EQ(XgRenderBackend_Create(&backend), XG_OK);
    CHECK_EQ(XgRenderPresent_AskStats(backend, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgRenderPresent_Configure(backend, nullptr), XG_BAD_PARAM);

    XgPresentConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.clock = fakeClock;
    cfg.env = injectedEnv();
    CHECK_EQ(XgRenderPresent_Configure(XG_HANDLE_NULL, &cfg), XG_BAD_PARAM);
    CHECK_EQ(XgRenderPresent_Configure(backend, &cfg), XG_OK);
    /* 刷新率未知（<= 0）⇒ 取缺省 60 Hz（不猜、不静默用 0）。 */
    cfg.env.refreshHz = 0.0f;
    CHECK_EQ(XgRenderPresent_Configure(backend, &cfg), XG_OK);

    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
    /* 句柄悬空 ⇒ 统计读数失败且**不写**出参。 */
    CHECK_EQ(XgRenderPresent_AskStats(backend, &stats), XG_STALE_HANDLE);
    CHECK_EQ(memcmp(&stats, &sentinel, sizeof(stats)), 0);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  越界模式：实现侧必须** UB-free ** 地拒绝（UBSan 构型下会咬）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderPresent, OutOfRangeModeRejectedWithoutUndefinedBehavior) {
    XgPresentInput in;
    memset(&in, 0, sizeof(in));
    /* 决策输入的**两项节奏事实**（W-VSYNC）：本帧**有内容** ＋ **有垂直同步能力**
     * ⇒ 走"正常路径"（无内容 ⇒ 跳帧；无垂直同步能力 ⇒ 降级为立即呈现）。 */
    in.hasContent = true;
    in.hasVsync = true;
    in.mode = XG_PRESENT_VSYNC;
    in.intervalNs = kIntervalNs;
    in.nowNs = 100;
    in.lastPresentNs = 0;
    in.hasLastPresent = true;

    XgPresentDecision dec;
    memset(&dec, 0x5A, sizeof(dec));
    const XgPresentDecision sentinel = dec;

    /* 99：明显越界。 */
    CHECK_EQ(decideWithOutOfRangeMode(&in, 99u, &dec), XG_BAD_PARAM);
    CHECK_EQ(memcmp(&dec, &sentinel, sizeof(dec)), 0);

    /* 全 1 位模式（按有符号解释是 -1 ⇒ **下界**；按无符号解释是越界）：必须被拒。 */
    CHECK_EQ(decideWithOutOfRangeMode(&in, 0xFFFFFFFFu, &dec), XG_BAD_PARAM);
    CHECK_EQ(memcmp(&dec, &sentinel, sizeof(dec)), 0);

    /* 刚过上限（4）：**上界**必须被拒。 */
    CHECK_EQ(decideWithOutOfRangeMode(&in, 4u, &dec), XG_BAD_PARAM);
    CHECK_EQ(memcmp(&dec, &sentinel, sizeof(dec)), 0);

    /* 极大值：位模式任意 ⇒ 仍必须被拒。 */
    CHECK_EQ(decideWithOutOfRangeMode(&in, 0x80000000u, &dec), XG_BAD_PARAM);
    CHECK_EQ(memcmp(&dec, &sentinel, sizeof(dec)), 0);

    /* **反向对照**：合法模式仍然通过（判据不是恒红），且结果正确。 */
    in.mode = XG_PRESENT_VSYNC;
    CHECK_EQ(XgPresent_Decide(&in, &dec), XG_OK);
    CHECK(!dec.present);
    CHECK_EQ(dec.reason, XG_PRESENT_SKIP_INTERVAL);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  setter 的下界：越界模式被拒 ⇒ **渲染通路不被毒化**
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderPresent, SetPresentModeRejectsOutOfRangeAndKeepsPathAlive) {
    XgHandle backend = XG_HANDLE_NULL;
    CHECK_EQ(XgRenderBackend_Create(&backend), XG_OK);
    XgPresentConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.clock = fakeClock;
    cfg.env = injectedEnv();
    CHECK_EQ(XgRenderPresent_Configure(backend, &cfg), XG_OK);
    CHECK_EQ(XgBackend_SetPresentMode(backend, XG_PRESENT_VSYNC), XG_OK);

    const FrameFixture fixture = makeFrame();
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);

    /* 公共头 Backend.h 承诺"mode 越界 ⇒ XG_BAD_PARAM"⇒ 旧写法只判上界 ⇒ 负值
     *   被收下（rc=XG_OK）⇒ 槽位被写进越界模式 ⇒ 此后每一帧提交都被拒。 */
    CHECK_EQ(setOutOfRangePresentMode(backend, 0xFFFFFFFFu), XG_BAD_PARAM);
    CHECK_EQ(setOutOfRangePresentMode(backend, 99u), XG_BAD_PARAM);
    CHECK_EQ(setOutOfRangePresentMode(backend, 4u), XG_BAD_PARAM);

    /* **没有毒化通路**：被拒之后提交仍然正常（不是每帧都 XG_BAD_PARAM）。 */
    gFakeNowNs = 0;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);
    gFakeNowNs = kHalfNs;
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);

    /* 模式仍是 VSYNC（被拒的设置**没有**写进槽位）⇒ 间隔内的那一帧被跳过。 */
    XgPresentStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgRenderPresent_AskStats(backend, &stats), XG_OK);
    CHECK_EQ(stats.presentedFrames, 1u);
    CHECK_EQ(stats.skippedFrames, 1u);

    XgArena_Destroy(fixture.arena);
    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  时刻归一：缺省时钟与注入时钟给出负值时，渲染通路不被毒化
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderPresent, NegativeClockReadingDoesNotPoisonPath) {
    /* 归一是**纯函数** ⇒ 可直接断言（判据能判红：去掉归一 ⇒ 这四条全红）。 */
    CHECK_EQ(XgPresent_NormalizeNowNs(-1), 0);
    CHECK_EQ(XgPresent_NormalizeNowNs(-123456789LL), 0);
    CHECK_EQ(XgPresent_NormalizeNowNs(0), 0);
    CHECK_EQ(XgPresent_NormalizeNowNs(42), 42);

    /* 缺省时刻源是**进程内相对时长**（不是绝对纪元时间戳）⇒ 必然非负，且量级
     *   远小于 steady_clock 的绝对纪元（Linux 上是开机以来的纳秒数，~10^15）。
     *   ⚠ **采样顺序是判据的一部分**：必须**先采绝对纪元、后采 now** ⇒ 若实现
     *   退回绝对纪元，now（后采）必然 ≥ absoluteNs（先采）⇒ 下面那条真判红；
     *   反过来（先采 now）则 now 必然 < 后采的 absoluteNs ⇒ 该断言**恒真** ⇒
     *   抓不住"退回绝对纪元"的回归（⇒ 注释在说谎、判据无牙）。 */
    const int64_t absoluteNs = static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    const int64_t now = XgPresent_NowNs();
    CHECK(now >= 0);        /* 相对纪元的**前提**（对"退回绝对纪元"无判别力） */
    CHECK(now < absoluteNs); /* ← **判别力在此**：抓住"退回绝对纪元"的回归 */

    XgHandle backend = XG_HANDLE_NULL;
    CHECK_EQ(XgRenderBackend_Create(&backend), XG_OK);
    XgPresentConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.clock = negativeClock;
    cfg.env = injectedEnv();
    CHECK_EQ(XgRenderPresent_Configure(backend, &cfg), XG_OK);
    CHECK_EQ(XgBackend_SetPresentMode(backend, XG_PRESENT_VSYNC), XG_OK);

    const FrameFixture fixture = makeFrame();
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);

    /* 负时刻**不许**毒化渲染通路（未归一时：决策层 XG_BAD_PARAM ⇒ 提交也红）。 */
    CHECK_EQ(XgBackend_SubmitFrame(backend, fixture.graph, &target), XG_OK);

    /* 归一后的时刻是 0（决策看到的 nowNs = 0 ⇒ 首帧呈现 ⇒ lastPresentNs = 0）。 */
    XgPresentStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgRenderPresent_AskStats(backend, &stats), XG_OK);
    CHECK_EQ(stats.presentedFrames, 1u);
    CHECK_EQ(stats.skippedFrames, 0u);
    CHECK_EQ(stats.lastPresentNs, 0);

    XgArena_Destroy(fixture.arena);
    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
}
