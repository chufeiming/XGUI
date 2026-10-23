/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestAppFrame.cpp
 *  模块:   tests（单元测试） / app/frame（应用帧循环）
 *  职责:   应用帧循环的编排性质：四步顺序、失败即中止、错误码逐位上报、脏驱动、
 *          内容脏/区域脏的区分
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **seam 级测试**：帧循环的步骤表 `XgAppFrameOps` 可注入 ⇒ 本文件用替身
 *      断言**编排性质**（"② 失败则 ③ 不执行""③ 失败则 ④ 不执行""失败码逐位
 *      上报"），**不依赖** L7 的几何桥是否已落地 ⇒ 与 W-A 的交付进度解耦。
 *
 *      **几何桥的断言是"逐位相等"而不是"某个固定码"**：帧循环上报的码必须与
 *      桥自己返回的码**逐位相同** ⇒ 桥落地前（NOT_IMPLEMENTED）与落地后（OK）
 *      都成立 ⇒ 判据不会因别人交付而变红。
 *
 *      **正例/负例成对**：每个"某步失败"的用例都配"全部成功"的同入口正例 ⇒
 *      "失败即中止"是真的被测到，而不是"什么都没发生也算过"。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、app/internal/appframe、
 *          app/internal/apptypes、app/application、app/loop、core/mem、
 *          core/status、layout/layoutmgr、render/paintsink、widget/widget
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（应用帧循环的编排性质测试）
 *      2026-10-23  rev2  补"区域脏只重绘"用例（只重绘 ⇒ 不重排；内容脏优先）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "App/Internal/AppFrame.h"
#include "App/Internal/AppStore.h"
#include "App/Internal/AppTypes.h"

#include "XGUI/App/Application.h"
#include "XGUI/App/Loop.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 步骤替身：记录调用顺序，并可让指定步骤失败 ──────────────────────────── */

constexpr int32_t kStepArrange = 0;
constexpr int32_t kStepSolve = 1;
constexpr int32_t kStepSync = 2;
constexpr int32_t kStepPaint = 3;

int32_t g_callOrder[8];
int32_t g_callCount = 0;
XgStatus g_failArrange = XG_OK;
XgStatus g_failSolve = XG_OK;
XgStatus g_failSync = XG_OK;
XgStatus g_failPaint = XG_OK;
int32_t g_solveUnsatisfied = 0;

void resetProbe(void) {
    g_callCount = 0;
    memset(g_callOrder, 0, sizeof(g_callOrder));
    g_failArrange = XG_OK;
    g_failSolve = XG_OK;
    g_failSync = XG_OK;
    g_failPaint = XG_OK;
    g_solveUnsatisfied = 0;
}

void recordStep(int32_t step) {
    if (g_callCount < static_cast<int32_t>(sizeof(g_callOrder) / sizeof(g_callOrder[0]))) {
        g_callOrder[g_callCount] = step;
    }
    g_callCount += 1;
}

XgStatus probeArrange(XgLayout, XgWidget, const XgRectF*) {
    recordStep(kStepArrange);
    return g_failArrange;
}

XgStatus probeSolve(XgLayout, XgHandle, int32_t* outUnsatisfied) {
    recordStep(kStepSolve);
    if (outUnsatisfied != nullptr) {
        *outUnsatisfied = g_solveUnsatisfied;
    }
    return g_failSolve;
}

XgStatus probeSync(XgWidget, XgLayout) {
    recordStep(kStepSync);
    return g_failSync;
}

XgStatus probePaint(XgWidget, void*, const XgRectI*) {
    recordStep(kStepPaint);
    return g_failPaint;
}

const XgAppFrameOps kProbeOps = {probeArrange, probeSolve, probeSync, probePaint};

/// 几何桥是否已绑定（弱符号可能未绑定 ⇒ 地址为 NULL）。
bool bridgeBound(void) {
    XgStatus (*volatile fn)(XgWidget, XgLayout) = &XgWidget_SyncLayoutGeometry;
    return fn != nullptr;
}

/* ── 应用实例夹具 ───────────────────────────────────────────────────────── */

/// 复位 L9 全部内部状态（单实例约束 ⇒ 每个用例都要复位）。
void resetApp(void) {
    XgI_App_ResetAll();
}

/// 进程级 Arena（**受控全局**：承载绘制命令接收器；与进程同寿，故意不释放）。
XgArena* testArena(void) {
    static XgArena* instance = nullptr;
    if (instance == nullptr) {
        (void)XgArena_Create(0, &instance);
    }
    return instance;
}

/// 造一个应用实例（配置用默认）。
XgStatus makeApp(XgApplication* out) {
    XgAppConfig config;
    memset(&config, 0, sizeof(config));
    config.structSize = static_cast<int32_t>(sizeof(XgAppConfig));
    config.appName = "appframe-test";
    config.orgName = "XGUI-Test";
    config.argc = 0;
    return XgApplication_Create(&config, out);
}

/// 假句柄（非空；替身步骤不触碰它们）。
XgHandle fakeHandle(uint32_t slot) {
    return XgHandle_Make(slot, 1u, 0u);
}

/// 挂一个"假帧图"（替身步骤 ⇒ 不需要真实控件树）。
XgStatus attachFakeFrame(XgApplication app) {
    int32_t sinkToken = 0;
    return XgI_AppFrame_Attach(app, fakeHandle(11u), fakeHandle(12u), &sinkToken, nullptr,
                               nullptr);
}

}  // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、编排：四步的顺序
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(AppFrame, StepsRunInOrderArrangeSolveSyncPaint) {
    resetApp();
    resetProbe();
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);
    CHECK_EQ(attachFakeFrame(app), XG_OK);

    XgAppFrameStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_OK);

    /* 正例：四步**按序**各执行一次（顺序错了 ⇒ 几何会写进未求解的 bounds）。 */
    CHECK_EQ(g_callCount, 4);
    CHECK_EQ(g_callOrder[0], kStepArrange);
    CHECK_EQ(g_callOrder[1], kStepSolve);
    CHECK_EQ(g_callOrder[2], kStepSync);
    CHECK_EQ(g_callOrder[3], kStepPaint);
    CHECK_EQ(stats.frames, 1u);
    CHECK_EQ(stats.layoutPasses, 1u);
    CHECK_EQ(stats.syncPasses, 1u);
    CHECK_EQ(stats.paintPasses, 1u);
    CHECK_EQ(stats.errors, 0u);
    CHECK_EQ(stats.lastStatus, XG_OK);

    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(AppFrame, SolveUnsatisfiedCountIsCarriedOut) {
    resetApp();
    resetProbe();
    g_solveUnsatisfied = 3;
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);
    CHECK_EQ(attachFakeFrame(app), XG_OK);

    XgAppFrameStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_OK);
    /* 未满足的软约束数被如实带出（可解释性：哪个约束没满足是诊断的前提）。 */
    CHECK_EQ(stats.lastUnsatisfied, 3);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、失败即中止：错误码逐位上报
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(AppFrame, ArrangeFailureAbortsEveryLaterStep) {
    resetApp();
    resetProbe();
    g_failArrange = XG_RANGE;
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);
    CHECK_EQ(attachFakeFrame(app), XG_OK);

    XgAppFrameStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_RANGE);
    /* 负例：第一步就失败 ⇒ 后面三步一步都不执行。 */
    CHECK_EQ(g_callCount, 1);
    CHECK_EQ(g_callOrder[0], kStepArrange);
    CHECK_EQ(stats.frames, 0u);
    CHECK_EQ(stats.layoutPasses, 0u);
    CHECK_EQ(stats.syncPasses, 0u);
    CHECK_EQ(stats.paintPasses, 0u);
    CHECK_EQ(stats.errors, 1u);
    CHECK_EQ(stats.lastStatus, XG_RANGE);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(AppFrame, SolveFailureAbortsSyncAndPaint) {
    resetApp();
    resetProbe();
    g_failSolve = XG_LAYOUT_CYCLE;
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);
    CHECK_EQ(attachFakeFrame(app), XG_OK);

    XgAppFrameStats stats;
    memset(&stats, 0, sizeof(stats));
    /* 失败码**逐位**上报（不吞、不改写成通用码）。 */
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_LAYOUT_CYCLE);
    /* 负例：② 失败 ⇒ ③（回写）与 ④（绘制）都不执行 ⇒ 不会把上一次的旧几何
     * 写进控件 bounds（那正是公共头注释里点名的"只 ② 不 ③ / 只 ③ 不 ②"坑）。 */
    CHECK_EQ(g_callCount, 2);
    CHECK_EQ(g_callOrder[0], kStepArrange);
    CHECK_EQ(g_callOrder[1], kStepSolve);
    CHECK_EQ(stats.syncPasses, 0u);
    CHECK_EQ(stats.paintPasses, 0u);
    CHECK_EQ(stats.errors, 1u);
    CHECK_EQ(stats.lastStatus, XG_LAYOUT_CYCLE);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(AppFrame, SyncFailureAbortsPaint) {
    resetApp();
    resetProbe();
    g_failSync = XG_NOT_IMPLEMENTED;
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);
    CHECK_EQ(attachFakeFrame(app), XG_OK);

    XgAppFrameStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_NOT_IMPLEMENTED);
    /* 负例：③（回写）失败 ⇒ ④（绘制）不执行 ⇒ 不会画出"几何未回写"的旧画面。 */
    CHECK_EQ(g_callCount, 3);
    CHECK_EQ(g_callOrder[2], kStepSync);
    CHECK_EQ(stats.syncPasses, 0u);
    CHECK_EQ(stats.paintPasses, 0u);
    CHECK_EQ(stats.errors, 1u);
    CHECK_EQ(stats.lastStatus, XG_NOT_IMPLEMENTED);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(AppFrame, PaintFailureIsReported) {
    resetApp();
    resetProbe();
    g_failPaint = XG_BAD_PARAM;
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);
    CHECK_EQ(attachFakeFrame(app), XG_OK);

    XgAppFrameStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_BAD_PARAM);
    CHECK_EQ(g_callCount, 4);
    CHECK_EQ(stats.paintPasses, 0u);
    CHECK_EQ(stats.errors, 1u);
    CHECK_EQ(stats.lastStatus, XG_BAD_PARAM);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(AppFrame, FailedFrameStaysDirtySoItRetries) {
    resetApp();
    resetProbe();
    g_failSync = XG_NOT_IMPLEMENTED;
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);
    CHECK_EQ(attachFakeFrame(app), XG_OK);

    XgAppFrameStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_NOT_IMPLEMENTED);
    const int32_t callsAfterFirst = g_callCount;

    /* 失败 ⇒ 帧保持脏 ⇒ 下一次仍会真的跑（而不是"失败一次就再也不画了"）。 */
    g_failSync = XG_OK;
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_OK);
    CHECK(g_callCount > callsAfterFirst);
    CHECK_EQ(stats.errors, 1u);   /* 错误计数不被后来的成功抹掉 */
    CHECK_EQ(stats.lastStatus, XG_OK);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、脏驱动与失效传播
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(AppFrame, CleanFrameIsSkippedWithoutRunningSteps) {
    resetApp();
    resetProbe();
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);
    CHECK_EQ(attachFakeFrame(app), XG_OK);

    XgAppFrameStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_OK);
    CHECK_EQ(g_callCount, 4);   /* 首帧：脏 ⇒ 真跑 */
    const uint64_t framesAfterFirst = stats.frames;

    /* 第二帧：不脏 ⇒ 四步一步都不执行（事件空转时不会反复求解）。 */
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_OK);
    CHECK_EQ(g_callCount, 4);
    CHECK_EQ(stats.frames, framesAfterFirst);
    CHECK_EQ(stats.skipped, 1u);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(AppFrame, InvalidatePropagatesUpTheParentChainAndMarksDirty) {
    resetApp();
    resetProbe();
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);

    /* 真实控件 + 真实布局（失效传播要真的走到 L6）。 */
    XgWidget root = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &root), XG_OK);
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(root, layout), XG_OK);

    int32_t sinkToken = 0;
    CHECK_EQ(XgI_AppFrame_Attach(app, root, layout, &sinkToken, nullptr, nullptr), XG_OK);

    XgLayoutStats before;
    memset(&before, 0, sizeof(before));
    CHECK_EQ(XgLayout_AskStats(layout, &before), XG_OK);

    /* 内容变化 ⇒ 失效沿父链向上传播（08 篇 §6.2）。 */
    CHECK_EQ(XgI_AppFrame_Invalidate(app, root), XG_OK);

    XgLayoutStats after;
    memset(&after, 0, sizeof(after));
    CHECK_EQ(XgLayout_AskStats(layout, &after), XG_OK);
    CHECK(after.invalidatedCount > before.invalidatedCount);
    /* 失效本身不产生新的求解（求解在下一帧统一进行）。 */
    CHECK_EQ(after.solveCount, before.solveCount);

    /* 失效后帧是脏的 ⇒ 下一帧会真的跑。 */
    XgAppFrameStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_OK);
    CHECK_EQ(g_callCount, 4);

    CHECK_EQ(XgLayoutMgr_Release(layout), XG_OK);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(AppFrame, RepaintOnlyRequestSkipsLayoutSteps) {
    resetApp();
    resetProbe();
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);

    /* 真实控件 + 真实布局：失效传播要真的走到 L6；步骤仍用替身（不碰几何桥）。 */
    XgWidget root = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &root), XG_OK);
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(root, layout), XG_OK);
    int32_t sinkToken = 0;
    CHECK_EQ(XgI_AppFrame_Attach(app, root, layout, &sinkToken, nullptr, nullptr), XG_OK);

    XgAppFrameStats stats;
    memset(&stats, 0, sizeof(stats));
    /* 首帧：脏 ⇒ 完整四步。 */
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_OK);
    CHECK_EQ(g_callCount, 4);
    CHECK_EQ(stats.layoutPasses, 1u);
    CHECK_EQ(stats.syncPasses, 1u);
    CHECK_EQ(stats.paintPasses, 1u);

    /* "区域脏"（只重绘）⇒ 下一帧**只跑绘制**：arrange/solve/sync 都不执行
     * （②③ 必须成对 ⇒ 一并跳过）⇒ 一次纯重绘不重跑整棵布局求解（07 篇 §3.3）。 */
    resetProbe();
    CHECK_EQ(XgI_AppFrame_RequestPaint(app), XG_OK);
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_OK);
    CHECK_EQ(g_callCount, 1);
    CHECK_EQ(g_callOrder[0], kStepPaint);
    CHECK_EQ(stats.layoutPasses, 1u);
    CHECK_EQ(stats.syncPasses, 1u);
    CHECK_EQ(stats.paintPasses, 2u);
    CHECK_EQ(stats.frames, 2u);

    /* 内容脏**优先**：失效 ⇒ 重排 + 重绘（"只重绘"被覆盖）。 */
    resetProbe();
    CHECK_EQ(XgI_AppFrame_RequestPaint(app), XG_OK);
    CHECK_EQ(XgI_AppFrame_InvalidateAll(app), XG_OK);
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, &stats), XG_OK);
    CHECK_EQ(g_callCount, 4);
    CHECK_EQ(stats.layoutPasses, 2u);
    CHECK_EQ(stats.syncPasses, 2u);
    CHECK_EQ(stats.paintPasses, 3u);

    CHECK_EQ(XgLayoutMgr_Release(layout), XG_OK);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(AppFrame, InvalidateWithoutFrameGraphReportsNotFound) {
    resetApp();
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);
    /* 负例：没有帧图 ⇒ 明确报错（不是"静默成功"）。 */
    CHECK_EQ(XgI_AppFrame_Invalidate(app, fakeHandle(11u)), XG_NOT_FOUND);
    CHECK_EQ(XgI_AppFrame_InvalidateAll(app), XG_NOT_FOUND);
    CHECK_EQ(XgI_AppFrame_RequestPaint(app), XG_NOT_FOUND);
    CHECK_EQ(XgI_AppFrame_Step(app, &kProbeOps, nullptr), XG_NOT_FOUND);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(AppFrame, AttachRejectsInvalidArguments) {
    resetApp();
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);
    int32_t sinkToken = 0;
    /* 负例：空句柄 / 空接收器 ⇒ 参数错误（不挂半个帧图）。 */
    CHECK_EQ(XgI_AppFrame_Attach(app, XG_HANDLE_NULL, fakeHandle(12u), &sinkToken, nullptr,
                                 nullptr),
             XG_BAD_PARAM);
    CHECK_EQ(XgI_AppFrame_Attach(app, fakeHandle(11u), XG_HANDLE_NULL, &sinkToken, nullptr,
                                 nullptr),
             XG_BAD_PARAM);
    CHECK_EQ(XgI_AppFrame_Attach(app, fakeHandle(11u), fakeHandle(12u), nullptr, nullptr, nullptr),
             XG_BAD_PARAM);
    /* 正例：合法参数挂得上，且可摘下。 */
    CHECK_EQ(attachFakeFrame(app), XG_OK);
    CHECK_EQ(XgI_AppFrame_Detach(app), XG_OK);
    /* 负例：摘第二次 ⇒ 明确报错。 */
    CHECK_EQ(XgI_AppFrame_Detach(app), XG_NOT_FOUND);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 四、与真实几何桥的对账（逐位相等 ⇒ 桥落地前后都成立）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(AppFrame, RealBridgeStatusIsReportedVerbatim) {
    resetApp();
    resetProbe();
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);
    CHECK_EQ(attachFakeFrame(app), XG_OK);

    /* 只把 ③（回写）换成**真实**的几何桥，其余仍是替身 ⇒ 帧必然走到桥那一步，
     * 且不依赖真实控件树。 */
    XgAppFrameOps mixed = *XgI_AppFrame_RealOps();
    mixed.arrange = probeArrange;
    mixed.solve = probeSolve;
    mixed.paint = probePaint;

    XgAppFrameStats stats;
    memset(&stats, 0, sizeof(stats));
    const XgStatus frameStatus = XgI_AppFrame_Step(app, &mixed, &stats);

    XgStatus bridgeStatus = XG_NOT_IMPLEMENTED;
    if (bridgeBound()) {
        XgStatus (*volatile bridge)(XgWidget, XgLayout) = &XgWidget_SyncLayoutGeometry;
        bridgeStatus = bridge(fakeHandle(11u), fakeHandle(12u));
    }
    /* 帧上报的码与桥自己的码**逐位相同** ⇒ 桥落地前（NOT_IMPLEMENTED）与
     * 落地后（真实现）都成立；"如实上报、不吞不改写"才是被测到的东西。 */
    CHECK_EQ(frameStatus, bridgeStatus);
    CHECK_EQ(stats.lastStatus, bridgeStatus);
    /* 桥失败 ⇒ 绘制不执行（"② 未发生 ⇒ ③ 不发生" 这条性质对真实桥同样成立）。 */
    if (bridgeStatus != XG_OK) {
        CHECK_EQ(stats.paintPasses, 0u);
    }
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 五、生产接线：事件循环空闲 ⇒ 驱动应用帧循环
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(AppFrame, EventLoopIdleDrivesTheFrame) {
    resetApp();
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(makeApp(&app), XG_OK);

    /* 真实控件 + 真实布局 + 真实绘制接收器 ⇒ 帧的四步都能真的走一遍。 */
    XgWidget root = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &root), XG_OK);
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(root, layout), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(testArena(), &sink), XG_OK);

    const XgRectF container = XgRectF_Make(0.0f, 0.0f, 200.0f, 100.0f);
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 100);
    CHECK_EQ(XgI_AppFrame_Attach(app, root, layout, sink, &container, &viewport), XG_OK);

    XgLoop* loop = nullptr;
    CHECK_EQ(XgApplication_AskLoop(app, &loop), XG_OK);
    CHECK(loop != nullptr);

    /* 空闲的一轮（timeout = 0 ⇒ 不等待）⇒ 循环驱动了帧。 */
    XgLoopResult result = XG_LOOP_ERROR;
    CHECK_EQ(XgLoop_ProcessOnce(loop, 0, &result), XG_OK);
    CHECK_EQ(result, XG_LOOP_IDLE);

    XgAppFrameStats stats;
    memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgI_AppFrame_AskStats(app, &stats), XG_OK);
    /* 正例：帧循环真的被事件循环驱动了（布局求解在生产路径上发生 ⇒ D-16 的
     * "生产路径上没有任何人求解布局"被打破）。 */
    CHECK(stats.layoutPasses >= 1u);
    CHECK(stats.syncPasses + stats.errors >= 1u);

    CHECK_EQ(XgLayoutMgr_Release(layout), XG_OK);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}
