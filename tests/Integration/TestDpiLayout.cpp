/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestDpiLayout.cpp
 *  模块:   tests（集成测试） / integration（L4 链路⑤ DPI 变化→布局重算→渲染）
 *  职责:   L1 HiDpi 取整策略 → L6 布局重算 → L4 设备空间命令的跨层链路集成测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **跨了哪几层**：L1 Platform（缩放因子与取整策略）+ L6 Layout（重算后的
 *      几何）+ L4 Render（设备空间里的绘制命令）。
 *
 *      **"分数缩放下的对齐与像素锐度"落到两条可判的契约上**：
 *        ① 取整策略必须落到**确定的档位**上（NONE / INTEGER / HALF / QUARTER
 *           四档各自的精确结果），且 QUARTER 档的结果**恒为 1/4 的整数倍**
 *           ——这是字形位图缩放的质量前提（HiDpi.h 的 @note）。
 *        ② **布局只认逻辑像素**：DPI 变化后重新求解布局，几何必须**逐位不变**
 *           ——缩放只能在绘制期施加；若它漏进布局，就等于缩放了两次。
 *
 *      **"像素锐度"在设备空间里可判**：绘制回调发出的逻辑矩形必须原样进入
 *      设备空间的命令流（scale = 1 时是恒等），且绘制上下文的两个缩放口径
 *      （scale / deviceScale）必须一致——不一致就意味着像素对齐用了两套因子。
 *
 *      ⚠ **窗口级链路依赖平台后端**：无后端时 `XgWindow_Create` 返回
 *        `XG_PLATFORM_NO_BACKEND`（MILD）⇒ 窗口上的缩放因子不可得。本文件
 *        对此**环境相关**部分只断言"失败必须是能力缺失码、不得是崩溃"，
 *        平台无关的取整策略才是本文件的主判据。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、tests/integration/integrationharness
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（16 篇 §2 L4 集成测试层落地）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cstring>

#include "IntegrationHarness.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Platform/HiDpi.h"
#include "XGUI/Platform/Window.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Widget.h"

using xguiint::FlatTree;
using xguiint::PaintProbe;

namespace {

constexpr float kContainerWidth = 200.0f;
constexpr float kContainerHeight = 100.0f;
constexpr float kGap = 4.0f;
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

/// 两个矩形是否逐字段相等（布局几何的"逐位相同"判据）。
bool rectEqual(const XgRectF& a, const XgRectF& b) {
    return a.origin.x == b.origin.x && a.origin.y == b.origin.y &&
           a.size.width == b.size.width && a.size.height == b.size.height;
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、取整策略：确定档位 + 1/4 整数倍不变量
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationDpi, RoundScaleFallsOnDeterministicSteps) {
    /* raw → {NONE, INTEGER, HALF, QUARTER} 的精确期望值（实测自 04 篇 §6.4）。 */
    struct Expect {
        float raw;
        float none;
        float integer;
        float half;
        float quarter;
    };
    const Expect table[] = {
        {1.000f, 1.000f, 1.000f, 1.000f, 1.000f},
        {1.250f, 1.250f, 2.000f, 1.500f, 1.250f},
        {1.375f, 1.375f, 2.000f, 1.500f, 1.500f},
        {1.500f, 1.500f, 2.000f, 1.500f, 1.500f},
        {1.750f, 1.750f, 2.000f, 2.000f, 1.750f},
        {2.000f, 2.000f, 2.000f, 2.000f, 2.000f},
    };

    for (const Expect& e : table) {
        float none = 0.0f;
        float integer = 0.0f;
        float half = 0.0f;
        float quarter = 0.0f;
        CHECK_EQ(XgHiDpi_RoundScale(e.raw, XG_ROUND_NONE, &none),
                 static_cast<long long>(XG_OK));
        CHECK_EQ(XgHiDpi_RoundScale(e.raw, XG_ROUND_INTEGER, &integer),
                 static_cast<long long>(XG_OK));
        CHECK_EQ(XgHiDpi_RoundScale(e.raw, XG_ROUND_HALF, &half),
                 static_cast<long long>(XG_OK));
        CHECK_EQ(XgHiDpi_RoundScale(e.raw, XG_ROUND_QUARTER, &quarter),
                 static_cast<long long>(XG_OK));

        CHECK_NEAR(none, e.none, 1e-6);
        CHECK_NEAR(integer, e.integer, 1e-6);
        CHECK_NEAR(half, e.half, 1e-6);
        CHECK_NEAR(quarter, e.quarter, 1e-6);

        /* INTEGER 档恒为整数。 */
        CHECK_NEAR(integer - static_cast<float>(static_cast<int32_t>(integer)), 0.0, 1e-6);
        /* HALF 档恒为 0.5 的整数倍。 */
        CHECK_NEAR(half * 2.0f - static_cast<float>(static_cast<int32_t>(half * 2.0f)), 0.0, 1e-6);
        /* QUARTER 档恒为 0.25 的整数倍（字形缩放质量的前提）。 */
        CHECK_NEAR(quarter * 4.0f - static_cast<float>(static_cast<int32_t>(quarter * 4.0f)), 0.0,
                   1e-6);
    }
}

XG_TEST(IntegrationDpi, QuarterStepIsAlwaysAQuarterMultiple) {
    /* 连续扫 100 个原始比例 ⇒ QUARTER 档的结果必须**恒**落在 1/4 步进上。 */
    for (int32_t step = 0; step < 100; ++step) {
        const float raw = 1.0f + static_cast<float>(step) * 0.037f;
        float quarter = 0.0f;
        CHECK_EQ(XgHiDpi_RoundScale(raw, XG_ROUND_QUARTER, &quarter),
                 static_cast<long long>(XG_OK));
        const float quarters = quarter * 4.0f;
        CHECK_NEAR(quarters - static_cast<float>(static_cast<int32_t>(quarters)), 0.0, 1e-4);
        /* 取整不得改变量级（不得把 1.x 取成 0 或 3）。 */
        CHECK(quarter >= 1.0f);
        CHECK(quarter <= 4.75f);
    }
}

XG_TEST(IntegrationDpi, RoundScaleRejectsInvalidInput) {
    float out = 0.0f;
    /* 比例必须为正。 */
    CHECK_EQ(XgHiDpi_RoundScale(0.0f, XG_ROUND_QUARTER, &out),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgHiDpi_RoundScale(-1.0f, XG_ROUND_QUARTER, &out),
             static_cast<long long>(XG_BAD_PARAM));
    /* 档位越界。 */
    CHECK_EQ(XgHiDpi_RoundScale(1.5f, 4u, &out), static_cast<long long>(XG_BAD_PARAM));
    /* 出参为空。 */
    CHECK_EQ(XgHiDpi_RoundScale(1.5f, XG_ROUND_QUARTER, nullptr),
             static_cast<long long>(XG_BAD_PARAM));

    /* 对照组：合法输入必须成功并给出正因子。 */
    CHECK_EQ(XgHiDpi_RoundScale(1.5f, XG_ROUND_QUARTER, &out),
             static_cast<long long>(XG_OK));
    CHECK(out > 0.0f);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、DPI 变化 → 布局重算：布局只认逻辑像素
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationDpi, LayoutRecomputeAfterScaleChangeKeepsLogicalGeometry) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), static_cast<long long>(XG_OK));
    CHECK_EQ(XgLayoutMgr_SetLayout(tree.root, layout), static_cast<long long>(XG_OK));
    CHECK_EQ(XgFlex_SetDirection(layout, XG_FLEX_ROW), static_cast<long long>(XG_OK));
    CHECK_EQ(XgFlex_SetGap(layout, kGap), static_cast<long long>(XG_OK));
    CHECK_EQ(addFlexItem(layout, tree.childA, 0), static_cast<long long>(XG_OK));
    CHECK_EQ(addFlexItem(layout, tree.childB, 1), static_cast<long long>(XG_OK));
    const XgRectF container = XgRectF_Make(0.0f, 0.0f, kContainerWidth, kContainerHeight);
    CHECK_EQ(XgLayout_Arrange(layout, tree.root, &container), static_cast<long long>(XG_OK));
    CHECK_EQ(XgLayout_Solve(layout, tree.root, nullptr), static_cast<long long>(XG_OK));

    XgRectF beforeA;
    XgRectF beforeB;
    std::memset(&beforeA, 0, sizeof(beforeA));
    std::memset(&beforeB, 0, sizeof(beforeB));
    CHECK_EQ(XgLayout_AskGeometry(layout, tree.childA, &beforeA),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgLayout_AskGeometry(layout, tree.childB, &beforeB),
             static_cast<long long>(XG_OK));
    CHECK_NEAR(beforeA.size.width, kExpectedItemWidth, 1e-4);

    /* DPI 变化：缩放因子从 1.0 变到 1.25（分数缩放）。 */
    float scaleBefore = 0.0f;
    float scaleAfter = 0.0f;
    CHECK_EQ(XgHiDpi_RoundScale(1.0f, XG_ROUND_QUARTER, &scaleBefore),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgHiDpi_RoundScale(1.25f, XG_ROUND_QUARTER, &scaleAfter),
             static_cast<long long>(XG_OK));
    CHECK(scaleAfter > scaleBefore);

    /* 缩放变化 ⇒ 布局重算。 */
    CHECK_EQ(XgLayout_Invalidate(layout, tree.root), static_cast<long long>(XG_OK));
    CHECK_EQ(XgLayout_Solve(layout, tree.root, nullptr), static_cast<long long>(XG_OK));

    XgRectF afterA;
    XgRectF afterB;
    std::memset(&afterA, 0, sizeof(afterA));
    std::memset(&afterB, 0, sizeof(afterB));
    CHECK_EQ(XgLayout_AskGeometry(layout, tree.childA, &afterA),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgLayout_AskGeometry(layout, tree.childB, &afterB),
             static_cast<long long>(XG_OK));

    /* 布局的几何是**逻辑像素** ⇒ 缩放变化不得改变它（否则等于缩放了两次）。 */
    CHECK(rectEqual(beforeA, afterA));
    CHECK(rectEqual(beforeB, afterB));
    CHECK_NEAR(afterA.size.width, kExpectedItemWidth, 1e-4);

    CHECK_EQ(XgLayoutMgr_Release(layout), static_cast<long long>(XG_OK));
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、渲染：设备空间里的像素锐度（scale 口径一致 + 逻辑矩形原样落地）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationDpi, PaintPipelineKeepsOneScaleNotionAndDeviceSpaceIdentity) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    PaintProbe probe;
    probe.emitPerCall = 1;
    probe.emitOrigin = 0;
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childA, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));

    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 100);
    CHECK_EQ(XgWidget_PaintTree(tree.root, sink, &viewport), static_cast<long long>(XG_OK));

    /* 两个缩放口径必须一致（不一致 ⇒ 像素对齐用了两套因子 ⇒ 边缘发虚）。 */
    CHECK(probe.scale > 0.0f);
    CHECK_NEAR(probe.scale, probe.deviceScale, 1e-6);

    /* 逻辑矩形原样进入设备空间的命令流（scale = 1 时是恒等变换）。 */
    XgPaintCmdStream stream;
    std::memset(&stream, 0, sizeof(stream));
    CHECK_EQ(XgPaintSink_Freeze(sink, &stream), static_cast<long long>(XG_OK));
    CHECK(stream.count >= 1u);
    XgPaintCmd cmd;
    std::memset(&cmd, 0, sizeof(cmd));
    CHECK_EQ(XgPaintCmdStream_Ask(&stream, 0, &cmd), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(cmd.type),
             static_cast<long long>(XG_PAINT_CMD_FILL_RECT));
    CHECK_EQ(cmd.payload.fillRect.rect.origin.x, 0);
    CHECK_EQ(cmd.payload.fillRect.rect.origin.y, 2);
    CHECK_EQ(cmd.payload.fillRect.rect.size.width, 7);
    CHECK_EQ(cmd.payload.fillRect.rect.size.height, 5);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 四、窗口级 DPI：环境相关部分只断言"能力缺失码"，不假设有后端
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationDpi, WindowScaleIsQueriedWhenBackendExists) {
    XgWindowDesc desc;
    std::memset(&desc, 0, sizeof(desc));
    desc.structSize = static_cast<int32_t>(sizeof(XgWindowDesc));
    desc.title = "xgui-integration-dpi";
    desc.width = 320;
    desc.height = 240;

    XgHandle window = XG_HANDLE_NULL;
    const XgStatus created = XgWindow_Create(&desc, &window);
    if (created != XG_OK) {
        /* 无平台后端 ⇒ 必须是**能力缺失**级错误（不是崩溃、不是参数错误）。 */
        CHECK_EQ(created, static_cast<long long>(XG_PLATFORM_NO_BACKEND));
        CHECK(window == XG_HANDLE_NULL);
        return;
    }

    /* 有后端时：缩放因子必须为正，且逻辑↔物理映射必须互逆。 */
    float scale = 0.0f;
    CHECK_EQ(XgHiDpi_AskScaleFactor(window, &scale), static_cast<long long>(XG_OK));
    CHECK(scale > 0.0f);

    float physicalX = 0.0f;
    float physicalY = 0.0f;
    CHECK_EQ(XgHiDpi_MapToPhysical(window, 10.0f, 20.0f, &physicalX, &physicalY),
             static_cast<long long>(XG_OK));
    float logicalX = 0.0f;
    float logicalY = 0.0f;
    CHECK_EQ(XgHiDpi_MapToLogical(window, physicalX, physicalY, &logicalX, &logicalY),
             static_cast<long long>(XG_OK));
    CHECK_NEAR(logicalX, 10.0, 0.01);
    CHECK_NEAR(logicalY, 20.0, 0.01);

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
}
