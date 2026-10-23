/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestLayoutRender.cpp
 *  模块:   tests（集成测试） / integration（L4 链路② 控件变化→布局→渲染→像素）
 *  职责:   L7 控件树 → L6 布局 → L4 绘制命令流 → L4 CPU 光栅 → 像素的端到端测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **跨了哪几层**：L7 Widget（控件树与绘制回调）+ L6 Layout（Flex 求解与
 *      几何回读）+ L4 Render（绘制命令接收器、命令流冻结、CPU 光栅）。
 *      四层串成一条链，任一层的契约不一致都会在本文件被抓到。
 *      **几何必须有解析对照**（16 篇 §2 L4："布局算出的 bounds 与绘制命令的
 *      位置一致"）：容器 200×100、两个 grow=1 的 Flex 子项、间隙 4 ⇒
 *      可用宽 200-4=196、每项 196/2=98、第二项起点 98+4=102。断言的是
 *      **手算值**，不是"引擎给的数"——后者只能证明"没崩"。
 *
 *      **命令流必须逐条对得上**：绘制回调里发出的矩形必须原样出现在冻结后
 *      的命令流里（类型、坐标、尺寸逐字段相等），且顺序与控件树的文档序
 *      一致（父先于子）。"数量对"不够——位置错了、数量照样对。
 *
 *      **像素必须落在该落的地方**：光栅后，被矩形覆盖的像素非零、矩形之间
 *      与矩形之外的像素为零、混合像素数恰为各矩形面积之和。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、tests/integration/integrationharness
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（16 篇 §2 L4 集成测试层落地）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cstring>

#include "IntegrationHarness.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Widget.h"

using xguiint::FlatTree;
using xguiint::PaintProbe;
using xguiint::PixelBuffer;

namespace {

/// 夹具参数：容器宽高、子项个数、间隙。
constexpr float kContainerWidth = 200.0f;
constexpr float kContainerHeight = 100.0f;
constexpr float kGap = 4.0f;

/// 期望的单个子项宽度（解析对照：可用宽扣掉间隙后平分）。
constexpr float kExpectedItemWidth = (kContainerWidth - kGap) / 2.0f;

/// 登记一个 Flex 子项（grow=1、basis=40、order 递增）。
XgStatus addFlexItem(XgLayout layout, XgWidget child, int32_t order) {
    XgFlexItem item;
    std::memset(&item, 0, sizeof(item));
    item.grow = 1.0f;
    item.shrink = 1.0f;
    item.basis = 40.0f;
    item.order = order;
    item.alignSelf = XG_FLEX_ALIGN_AUTO;
    return XgFlex_SetItem(layout, child, &item);
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、布局：控件树 → Flex 求解 → 几何回读
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationLayout, FlexGeometryMatchesHandCalculation) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), static_cast<long long>(XG_OK));
    CHECK_EQ(XgLayoutMgr_SetLayout(tree.root, layout), static_cast<long long>(XG_OK));
    CHECK_EQ(XgFlex_SetDirection(layout, XG_FLEX_ROW), static_cast<long long>(XG_OK));
    CHECK_EQ(XgFlex_SetGap(layout, kGap), static_cast<long long>(XG_OK));
    CHECK_EQ(addFlexItem(layout, tree.childA, 0), static_cast<long long>(XG_OK));
    CHECK_EQ(addFlexItem(layout, tree.childB, 1), static_cast<long long>(XG_OK));

    /* 容器尺寸：布局需要一块可用空间才会把子项铺开。 */
    const XgRectF container = XgRectF_Make(0.0f, 0.0f, kContainerWidth, kContainerHeight);
    CHECK_EQ(XgLayout_Arrange(layout, tree.root, &container), static_cast<long long>(XG_OK));

    int32_t unsatisfied = -1;
    CHECK_EQ(XgLayout_Solve(layout, tree.root, &unsatisfied), static_cast<long long>(XG_OK));
    CHECK_EQ(unsatisfied, 0);

    /* 子项 A：起点 (0,0)，宽 = 解析值，高 = 容器高。 */
    XgRectF geoA;
    std::memset(&geoA, 0, sizeof(geoA));
    CHECK_EQ(XgLayout_AskGeometry(layout, tree.childA, &geoA), static_cast<long long>(XG_OK));
    CHECK_NEAR(geoA.origin.x, 0.0, 1e-4);
    CHECK_NEAR(geoA.origin.y, 0.0, 1e-4);
    CHECK_NEAR(geoA.size.width, kExpectedItemWidth, 1e-4);
    CHECK_NEAR(geoA.size.height, kContainerHeight, 1e-4);

    /* 子项 B：起点 = A 的宽 + 间隙。 */
    XgRectF geoB;
    std::memset(&geoB, 0, sizeof(geoB));
    CHECK_EQ(XgLayout_AskGeometry(layout, tree.childB, &geoB), static_cast<long long>(XG_OK));
    CHECK_NEAR(geoB.origin.x, kExpectedItemWidth + kGap, 1e-4);
    CHECK_NEAR(geoB.origin.y, 0.0, 1e-4);
    CHECK_NEAR(geoB.size.width, kExpectedItemWidth, 1e-4);
    CHECK_NEAR(geoB.size.height, kContainerHeight, 1e-4);

    /* 两个子项不得重叠：B 的左边界必须正好等于 A 的右边界 + 间隙。 */
    CHECK_NEAR((geoA.origin.x + geoA.size.width) + kGap, geoB.origin.x, 1e-4);
    /* 两个子项恰好铺满容器（间隙只在子项**之间**，末尾不留空）。 */
    CHECK_NEAR(geoB.origin.x + geoB.size.width, kContainerWidth, 1e-4);

    CHECK_EQ(XgLayoutMgr_Release(layout), static_cast<long long>(XG_OK));
}

XG_TEST(IntegrationLayout, UnknownChildHasNoGeometry) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), static_cast<long long>(XG_OK));
    CHECK_EQ(XgLayoutMgr_SetLayout(tree.root, layout), static_cast<long long>(XG_OK));
    CHECK_EQ(addFlexItem(layout, tree.childA, 0), static_cast<long long>(XG_OK));

    /* 从未登记进这个布局的控件 ⇒ 没有几何（明确错误，不是零矩形）。 */
    XgRectF geo;
    std::memset(&geo, 0, sizeof(geo));
    CHECK_EQ(XgLayout_AskGeometry(layout, tree.childB, &geo),
             static_cast<long long>(XG_NOT_FOUND));

    /* 出参为空 ⇒ 参数错误。 */
    CHECK_EQ(XgLayout_AskGeometry(layout, tree.childA, nullptr),
             static_cast<long long>(XG_BAD_PARAM));

    CHECK_EQ(XgLayoutMgr_Release(layout), static_cast<long long>(XG_OK));
}

XG_TEST(IntegrationLayout, ContentChangeInvalidatesTheLayout) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), static_cast<long long>(XG_OK));
    CHECK_EQ(XgLayoutMgr_SetLayout(tree.root, layout), static_cast<long long>(XG_OK));
    CHECK_EQ(addFlexItem(layout, tree.childA, 0), static_cast<long long>(XG_OK));
    CHECK_EQ(addFlexItem(layout, tree.childB, 1), static_cast<long long>(XG_OK));
    const XgRectF container = XgRectF_Make(0.0f, 0.0f, kContainerWidth, kContainerHeight);
    CHECK_EQ(XgLayout_Arrange(layout, tree.root, &container), static_cast<long long>(XG_OK));
    CHECK_EQ(XgLayout_Solve(layout, tree.root, nullptr), static_cast<long long>(XG_OK));

    XgLayoutStats before;
    std::memset(&before, 0, sizeof(before));
    CHECK_EQ(XgLayout_AskStats(layout, &before), static_cast<long long>(XG_OK));

    /* 内容变化 ⇒ 沿父链向上打失效标记（统计口径：invalidatedCount 增量）。 */
    CHECK_EQ(XgLayout_Invalidate(layout, tree.childA), static_cast<long long>(XG_OK));

    XgLayoutStats after;
    std::memset(&after, 0, sizeof(after));
    CHECK_EQ(XgLayout_AskStats(layout, &after), static_cast<long long>(XG_OK));
    CHECK(after.invalidatedCount > before.invalidatedCount);
    /* 失效本身不产生新的求解。 */
    CHECK_EQ(after.solveCount, before.solveCount);

    /* 再求解一次 ⇒ 求解计数递增，几何仍然可回读（失效不是"几何丢失"）。 */
    CHECK_EQ(XgLayout_Solve(layout, tree.root, nullptr), static_cast<long long>(XG_OK));
    XgLayoutStats solved;
    std::memset(&solved, 0, sizeof(solved));
    CHECK_EQ(XgLayout_AskStats(layout, &solved), static_cast<long long>(XG_OK));
    CHECK(solved.solveCount > before.solveCount);
    XgRectF geo;
    std::memset(&geo, 0, sizeof(geo));
    CHECK_EQ(XgLayout_AskGeometry(layout, tree.childA, &geo), static_cast<long long>(XG_OK));

    CHECK_EQ(XgLayoutMgr_Release(layout), static_cast<long long>(XG_OK));
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、渲染：控件树 → 绘制回调 → 命令流 → 像素
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationRender, PaintTreeVisitsEveryNodeInDocumentOrder) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    PaintProbe probe;
    CHECK_EQ(XgWidget_SetPaintHandler(tree.root, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childA, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childB, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));

    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 100);
    CHECK_EQ(XgWidget_PaintTree(tree.root, sink, &viewport), static_cast<long long>(XG_OK));

    /* 每个节点恰好被绘制一次（不多不少）。 */
    CHECK_EQ(probe.calls, 3);
    /* 文档序：父先于子 ⇒ root 的槽号最小。 */
    CHECK_EQ(probe.orderCount, 3);
    CHECK_EQ(probe.order[0], static_cast<int32_t>(XgHandle_AskSlot(tree.root)));
    CHECK_EQ(probe.order[1], static_cast<int32_t>(XgHandle_AskSlot(tree.childA)));
    CHECK_EQ(probe.order[2], static_cast<int32_t>(XgHandle_AskSlot(tree.childB)));
}

XG_TEST(IntegrationRender, PaintCommandsSurviveIntoTheCommandStream) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    PaintProbe probe;
    probe.emitPerCall = 1;
    probe.emitOrigin = 0;
    CHECK_EQ(XgWidget_SetPaintHandler(tree.root, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childA, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childB, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));

    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 100);
    CHECK_EQ(XgWidget_PaintTree(tree.root, sink, &viewport), static_cast<long long>(XG_OK));

    uint32_t count = 0;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), static_cast<long long>(XG_OK));
    CHECK_EQ(count, 3u);

    XgPaintCmdStream stream;
    std::memset(&stream, 0, sizeof(stream));
    CHECK_EQ(XgPaintSink_Freeze(sink, &stream), static_cast<long long>(XG_OK));
    CHECK_EQ(stream.count, 3u);

    /* 逐条核对：类型与矩形必须逐字段等于回调里发出的那一条。 */
    for (uint32_t i = 0; i < stream.count; ++i) {
        XgPaintCmd cmd;
        std::memset(&cmd, 0, sizeof(cmd));
        CHECK_EQ(XgPaintCmdStream_Ask(&stream, i, &cmd), static_cast<long long>(XG_OK));
        CHECK_EQ(static_cast<long long>(cmd.type),
                 static_cast<long long>(XG_PAINT_CMD_FILL_RECT));
        const XgRectI& rect = cmd.payload.fillRect.rect;
        CHECK_EQ(rect.origin.x, static_cast<int32_t>(i) * 10);
        CHECK_EQ(rect.origin.y, 2);
        CHECK_EQ(rect.size.width, 7);
        CHECK_EQ(rect.size.height, 5);
    }
}

XG_TEST(IntegrationRender, RasterizedPixelsLandWhereTheCommandsSay) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    PaintProbe probe;
    probe.emitPerCall = 1;
    probe.emitOrigin = 0;
    CHECK_EQ(XgWidget_SetPaintHandler(tree.root, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childA, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childB, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));

    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 100);
    CHECK_EQ(XgWidget_PaintTree(tree.root, sink, &viewport), static_cast<long long>(XG_OK));

    XgPaintCmdStream stream;
    std::memset(&stream, 0, sizeof(stream));
    CHECK_EQ(XgPaintSink_Freeze(sink, &stream), static_cast<long long>(XG_OK));

    PixelBuffer buffer;
    XgRasterStats stats;
    std::memset(&stats, 0, sizeof(stats));
    CHECK_EQ(XgCpuRaster_Rasterize(&stream, &buffer.view, &stats),
             static_cast<long long>(XG_OK));

    /* 三块 7×5 的矩形互不重叠 ⇒ 混合像素数 = 3×35。 */
    CHECK_EQ(stats.blendedPixels, 105);
    CHECK_EQ(stats.pixelCount, 105);

    /* 被覆盖的像素必须**逐通道**等于期望值，而不是"非零"。
     * ⚠ 探针发出的填充矩形**不带画刷** ⇒ 光栅侧走 `defaultSolidColor()`
     *   （src/Render/CPURaster.cpp:627-634：不透明黑 r=g=b=0、a=255）⇒ 预乘
     *   RGBA = (0,0,0,255) ⇒ 打包（0xAARRGGBB）= 0xFF000000。
     *   **"非零即过"会让画刷色错 / 预乘错 / 画成别的颜色全部通过** ⇒ 这里断
     *   精确值。 */
    constexpr uint32_t kExpectedOpaqueBlack = 0xFF000000u;
    CHECK_EQ(buffer.at(0, 2), kExpectedOpaqueBlack);
    CHECK_EQ(buffer.at(6, 6), kExpectedOpaqueBlack);
    CHECK_EQ(buffer.at(10, 2), kExpectedOpaqueBlack);
    CHECK_EQ(buffer.at(20, 2), kExpectedOpaqueBlack);
    /* alpha 分量**单独**校验：预乘错误在 alpha 上最容易露（RGB 全 0 时，
     * alpha 错 ⇒ 整块像素错，但 RGB 看着"一样"）。 */
    CHECK_EQ(buffer.at(0, 2) >> 24, 0xFFu);
    CHECK_EQ(buffer.at(6, 6) >> 24, 0xFFu);
    CHECK_EQ(buffer.at(10, 2) >> 24, 0xFFu);
    CHECK_EQ(buffer.at(20, 2) >> 24, 0xFFu);
    /* 矩形之间的空隙与矩形之外保持为零（不多画，也不画歪）。 */
    CHECK_EQ(buffer.at(8, 2), 0u);
    CHECK_EQ(buffer.at(18, 2), 0u);
    CHECK_EQ(buffer.at(0, 9), 0u);
    CHECK_EQ(buffer.at(0, 20), 0u);
}

XG_TEST(IntegrationRender, PaintingMarksTheNodeRenderedAndInvalidationRollsItBack) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    PaintProbe probe;
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childA, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));

    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 100);
    CHECK_EQ(XgWidget_PaintTree(tree.root, sink, &viewport), static_cast<long long>(XG_OK));

    /* 绘制过 ⇒ 状态推进到 RENDERED。 */
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(tree.childA, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(state),
             static_cast<long long>(XG_WIDGET_STATE_RENDERED));

    /* 几何失效 ⇒ 状态回退到 MEASURED（不是继续停在 RENDERED）。 */
    CHECK_EQ(XgWidget_QueueRelayout(tree.childA), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_AskState(tree.childA, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(state),
             static_cast<long long>(XG_WIDGET_STATE_MEASURED));

    /* 外观失效是**另一条正交通路**：只请求重绘不动几何。 */
    CHECK_EQ(XgWidget_QueueRepaint(tree.childA), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_AskState(tree.childA, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(state),
             static_cast<long long>(XG_WIDGET_STATE_MEASURED));
}
