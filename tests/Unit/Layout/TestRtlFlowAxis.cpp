/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestRtlFlowAxis.cpp
 *  模块:   tests（单元测试） / layout（RTL 流式排列：主轴方向）
 *  职责:   Flex / Grid 主轴排列方向随布局 direction 翻转的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件补上 08 篇 §8 的另一半**：§13.3.2 裁定 1 登记的缺口是"Flex / Grid
 *      的主轴排列方向仍是物理的"⇒ 本文件逐条钉死：LTR 与 RTL 下的 x 坐标**镜像**
 *      （宽度 / 高度逐位不变）、gap 顺序随方向变、绝对定位**不翻转**、锚定侧**不
 *      回退**、切换方向触发**全量失效 + 重排**、垂直轴**不受影响**。
 *
 *      **几何断言走白盒**：与 TestAnchorDirectionAbsolute 同款，直接读层内私有头
 *      `Layout/Internal/LayoutStore.h` 的状态表（公共头只有 AskGeometry 一个读回
 *      口，它要求"已被布置"）。**子项尺寸用"已度量的首选尺寸"注入**（白盒）：L6
 *      没有内容尺寸入口（08 篇 §13.4）⇒ 叶子控件默认 0 尺寸。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、layout/internal/layoutstore（白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（08 篇 §8 流式排列的主轴方向落地）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "LayoutFixtures.h"

#include <vector>

#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Layout/Anchor.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Grid.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"

#include "Layout/Internal/LayoutStore.h"

using xguitest::fakeWidget;

namespace {

/// 容器矩形（**父坐标系**；原点非零 ⇒ 同时验证坐标系一致性）。
const XgRectF kContainerRect = {{10.0f, 20.0f}, {200.0f, 100.0f}};

/// 容器水平中心（精确镜像判据：LTR 的 [x, x+w) ⇒ RTL 的 [2c−x−w, 2c−x)）。
const float kContainerCenterX = 110.0f;

/// 读回子控件的已布置矩形（白盒：公共头无布局内的读回口）。
XgRectF boundsOf(XgHandle widget) {
    xgui::layout::LayoutRegistry& reg = xgui::layout::layoutRegistry();
    auto it = reg.widgets.find(widget);
    if (it == reg.widgets.end()) {
        return XgRectF{{0.0f, 0.0f}, {0.0f, 0.0f}};
    }
    return it->second.bounds;
}

/// 控件是否被标脏（白盒：失效标记在状态表里）。
bool isDirty(XgHandle widget) {
    xgui::layout::LayoutRegistry& reg = xgui::layout::layoutRegistry();
    auto it = reg.widgets.find(widget);
    if (it == reg.widgets.end()) {
        return false;
    }
    return it->second.dirty;
}

/// 注入子控件的"已度量首选尺寸"（白盒；L6 没有内容尺寸入口，08 篇 §13.4）。
void setMeasuredSize(XgHandle widget, float width, float height) {
    xgui::layout::LayoutRegistry& reg = xgui::layout::layoutRegistry();
    auto it = reg.widgets.find(widget);
    if (it == reg.widgets.end()) {
        xgui::layout::WidgetNode fresh;
        fresh.handle = widget;
        fresh.owner = XgThread_Current();
        it = reg.widgets.emplace(widget, fresh).first;
    }
    it->second.measured = XgMeasureResult{width, height, -1.0f};
    it->second.hasMeasured = true;
}

/// Flex 夹具：容器 + 若干子项（basis 逐个给定；grow / shrink 均为 0 ⇒ 不伸缩不压缩）。
struct FlexFixture {
    XgHandle              container = XG_HANDLE_NULL;
    std::vector<XgHandle> children;
    XgLayout              layout = XG_HANDLE_NULL;
};

/// 造 Flex 夹具（BOX_H / BOX_V 与 FLEX 同构，共用同一套属性入口）。
///
/// @param[in] kind  管理器种类。
/// @param[in] bases 子项的首选尺寸（主轴方向上的尺寸）。
/// @param[in] count 子项个数。
/// @param[in] gap   主轴间隙。
/// @return 夹具。
FlexFixture makeFlexFixture(XgLayoutKind kind, const float* bases, size_t count,
                             float gap) {
    FlexFixture fx;
    fx.container = fakeWidget();
    if (XgLayoutMgr_Create(kind, &fx.layout) != XG_OK) {
        return fx;
    }
    XgLayoutMgr_SetLayout(fx.container, fx.layout);
    XgFlex_SetGap(fx.layout, gap);
    for (size_t i = 0u; i < count; ++i) {
        const XgHandle child = fakeWidget();
        /* order 在同父容器内唯一 ⇒ 用下标（0, 1, 2…）。 */
        XgFlexItem item = {0.0f, 0.0f, bases[i], static_cast<int32_t>(i),
                           XG_FLEX_ALIGN_AUTO};
        XgFlex_SetItem(fx.layout, child, &item);
        fx.children.push_back(child);
    }
    return fx;
}

}  // namespace

/* ── Flex：主轴镜像 ────────────────────────────────────────────────────────── */

XG_TEST(Layout, FlexRowMirrorsUnderRtl) {
    const float bases[3] = {20.0f, 30.0f, 40.0f};
    FlexFixture fx = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 3u, 10.0f);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);

    /* LTR：行内排列从左到右。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).origin.x, 80.0, 1e-3);

    XgRectF ltr[3] = {};
    for (size_t i = 0u; i < 3u; ++i) {
        ltr[i] = boundsOf(fx.children[i]);
    }

    /* RTL：同一组子项**镜像**（首项贴右、末项贴左）。 */
    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 190.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 150.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).origin.x, 100.0, 1e-3);

    /* 精确镜像 + 宽高逐位不变 + 垂直轴逐位不变。 */
    for (size_t i = 0u; i < 3u; ++i) {
        const XgRectF r = boundsOf(fx.children[i]);
        CHECK_NEAR(r.size.width, ltr[i].size.width, 1e-3);
        CHECK_NEAR(r.size.height, ltr[i].size.height, 1e-3);
        CHECK_NEAR(r.origin.x,
                   2.0f * kContainerCenterX - ltr[i].origin.x - ltr[i].size.width, 1e-3);
        CHECK_NEAR(r.origin.y, ltr[i].origin.y, 1e-3);
    }
    /* 首项贴容器右边缘、末项贴左 ⇒ 顺序真的反了。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x + boundsOf(fx.children[0]).size.width,
               kContainerRect.origin.x + kContainerRect.size.width, 1e-3);
    CHECK(boundsOf(fx.children[0]).origin.x > boundsOf(fx.children[1]).origin.x);
    CHECK(boundsOf(fx.children[1]).origin.x > boundsOf(fx.children[2]).origin.x);
}

XG_TEST(Layout, FlexGapOrderFollowsDirection) {
    const float bases[3] = {20.0f, 30.0f, 40.0f};
    FlexFixture fx = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 3u, 10.0f);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);

    /* LTR：相邻间距 = 间隙。 */
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x
                   - (boundsOf(fx.children[0]).origin.x + boundsOf(fx.children[0]).size.width),
               10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).origin.x
                   - (boundsOf(fx.children[1]).origin.x + boundsOf(fx.children[1]).size.width),
               10.0, 1e-3);

    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);

    /* RTL：间距**数值不变**，只是顺序反了（首项在右 ⇒ 间距从右往左量）。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x
                   - (boundsOf(fx.children[1]).origin.x + boundsOf(fx.children[1]).size.width),
               10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x
                   - (boundsOf(fx.children[2]).origin.x + boundsOf(fx.children[2]).size.width),
               10.0, 1e-3);
    /* 顺序确实反了。 */
    CHECK(boundsOf(fx.children[0]).origin.x > boundsOf(fx.children[1]).origin.x);
    CHECK(boundsOf(fx.children[1]).origin.x > boundsOf(fx.children[2]).origin.x);
}

XG_TEST(Layout, FlexJustifyFollowsLogicalDirection) {
    const float bases[2] = {30.0f, 30.0f};
    FlexFixture fx = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 2u, 0.0f);
    CHECK_EQ(XgFlex_SetJustify(fx.layout, XG_FLEX_JUSTIFY_START), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    /* LTR：起始边 = 左 ⇒ 贴左。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 40.0, 1e-3);

    /* RTL：JUSTIFY_START 是**逻辑**起边 ⇒ 贴右。 */
    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 180.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 150.0, 1e-3);

    /* JUSTIFY_END 同样按逻辑边解释 ⇒ RTL 下贴左。 */
    CHECK_EQ(XgFlex_SetJustify(fx.layout, XG_FLEX_JUSTIFY_END), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 10.0, 1e-3);
}

XG_TEST(Layout, FlexRowReverseMirrorsUnderRtl) {
    const float bases[2] = {30.0f, 30.0f};
    FlexFixture fx = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 2u, 0.0f);
    CHECK_EQ(XgFlex_SetDirection(fx.layout, XG_FLEX_ROW_REVERSE), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    /* LTR + 反向：order 0 的子项落在**终止边**一侧（右）。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 10.0, 1e-3);

    /* RTL + 反向：整条主轴镜像 ⇒ order 0 的子项回到左侧。 */
    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 150.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 180.0, 1e-3);
}

XG_TEST(Layout, BoxHMirrorsUnderRtl) {
    /* BOX_H 是"方向固定的 Flex"⇒ 主轴同样是水平的 ⇒ 随方向翻转。 */
    const float bases[2] = {30.0f, 30.0f};
    FlexFixture fx = makeFlexFixture(XG_LAYOUT_KIND_BOX_H, bases, 2u, 0.0f);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 40.0, 1e-3);

    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 180.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 150.0, 1e-3);
}

/* ── Grid：列轨道镜像 ─────────────────────────────────────────────────────── */

XG_TEST(Layout, GridColumnsMirrorUnderRtl) {
    const XgHandle container = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_GRID, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    CHECK_EQ(XgGrid_SetColumnCount(layout, 2), XG_OK);
    CHECK_EQ(XgGrid_SetRowCount(layout, 1), XG_OK);
    CHECK_EQ(XgGrid_SetGap(layout, 8.0f, 4.0f), XG_OK);
    XgGridTrack col0 = {0.0f, 40.0f, 0.0f};
    XgGridTrack col1 = {0.0f, 60.0f, 0.0f};
    XgGridTrack row0 = {0.0f, 30.0f, 0.0f};
    CHECK_EQ(XgGrid_SetColumnTrack(layout, 0, &col0), XG_OK);
    CHECK_EQ(XgGrid_SetColumnTrack(layout, 1, &col1), XG_OK);
    CHECK_EQ(XgGrid_SetRowTrack(layout, 0, &row0), XG_OK);

    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();
    /* ⚠ XgGridSpan 的字段序是 **(row, col, rowSpan, colSpan)**（Grid.h 的结构体
     *   定义）⇒ 第 0 列 = {行 0, 列 0}、第 1 列 = {行 0, 列 1}。 */
    XgGridSpan span = {0, 0, 1, 1};
    CHECK_EQ(XgGrid_Attach(layout, first, &span), XG_OK);
    span = {0, 1, 1, 1};
    CHECK_EQ(XgGrid_Attach(layout, second, &span), XG_OK);

    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    /* LTR：第 0 列贴左。 */
    CHECK_NEAR(boundsOf(first).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(second).origin.x, 58.0, 1e-3);
    CHECK_NEAR(boundsOf(first).size.width, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(second).size.width, 60.0, 1e-3);

    /* RTL：第 0 列贴右、列序从右往左。 */
    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(first).origin.x, 170.0, 1e-3);
    CHECK_NEAR(boundsOf(second).origin.x, 102.0, 1e-3);
    /* 宽高逐位不变。 */
    CHECK_NEAR(boundsOf(first).size.width, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(second).size.width, 60.0, 1e-3);
    /* 列间隙**数值不变**，只是顺序反了。 */
    CHECK_NEAR(boundsOf(first).origin.x
                   - (boundsOf(second).origin.x + boundsOf(second).size.width),
               8.0, 1e-3);
    /* 行轨道**不随方向改变**（方向只影响水平轴）。 */
    CHECK_NEAR(boundsOf(first).origin.y, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(second).origin.y, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(first).size.height, 30.0, 1e-3);
}

XG_TEST(Layout, GridColumnSpanMirrorsAsWhole) {
    const XgHandle container = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_GRID, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    CHECK_EQ(XgGrid_SetColumnCount(layout, 2), XG_OK);
    CHECK_EQ(XgGrid_SetRowCount(layout, 1), XG_OK);
    CHECK_EQ(XgGrid_SetGap(layout, 8.0f, 4.0f), XG_OK);
    XgGridTrack col0 = {0.0f, 40.0f, 0.0f};
    XgGridTrack col1 = {0.0f, 60.0f, 0.0f};
    CHECK_EQ(XgGrid_SetColumnTrack(layout, 0, &col0), XG_OK);
    CHECK_EQ(XgGrid_SetColumnTrack(layout, 1, &col1), XG_OK);

    const XgHandle spanning = fakeWidget();
    /* 跨两列：{行 0, 列 0, 跨行 1, 跨列 2}。 */
    XgGridSpan span = {0, 0, 1, 2};
    CHECK_EQ(XgGrid_Attach(layout, spanning, &span), XG_OK);

    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    /* 跨两列的子项：宽度 = 两列宽 + 列间隙 = 40 + 60 + 8。 */
    CHECK_NEAR(boundsOf(spanning).size.width, 108.0, 1e-3);
    CHECK_NEAR(boundsOf(spanning).origin.x, 10.0, 1e-3);

    /* RTL：整组在右边界内镜像 ⇒ 宽度不变、位置翻转。 */
    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(spanning).size.width, 108.0, 1e-3);
    CHECK_NEAR(boundsOf(spanning).origin.x, 102.0, 1e-3);
    CHECK_NEAR(boundsOf(spanning).origin.x + boundsOf(spanning).size.width,
               kContainerRect.origin.x + kContainerRect.size.width, 1e-3);
}

/* ── 绝对定位是物理逃生口（不随方向翻转） ─────────────────────────────────── */

XG_TEST(Layout, AbsoluteRectStaysPhysicalUnderRtl) {
    const float bases[2] = {20.0f, 30.0f};
    FlexFixture fx = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 2u, 5.0f);
    const XgHandle floating = fakeWidget();
    XgRectF absolute = {{100.0f, 50.0f}, {10.0f, 10.0f}};
    CHECK_EQ(XgLayout_SetAbsolute(fx.layout, floating, &absolute), XG_OK);
    setMeasuredSize(floating, 10.0f, 10.0f);

    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(floating).origin.x, 100.0, 1e-3);
    CHECK_NEAR(boundsOf(floating).origin.y, 50.0, 1e-3);
    CHECK_NEAR(boundsOf(floating).size.width, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(floating).size.height, 10.0, 1e-3);

    /* 切成 RTL：绝对定位矩形**逐位不变**（08 篇 §13.3.2 裁定 3：物理逃生口）。 */
    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(floating).origin.x, 100.0, 1e-3);
    CHECK_NEAR(boundsOf(floating).origin.y, 50.0, 1e-3);
    CHECK_NEAR(boundsOf(floating).size.width, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(floating).size.height, 10.0, 1e-3);
    /* 读回口与状态表逐位一致（同一份几何，没有第二套算法）。 */
    XgRectF asked = {{0.0f, 0.0f}, {0.0f, 0.0f}};
    CHECK_EQ(XgLayout_AskAbsolute(fx.layout, floating, &asked), XG_OK);
    CHECK_NEAR(asked.origin.x, 100.0, 1e-3);
    CHECK_NEAR(asked.origin.y, 50.0, 1e-3);
}

/* ── 锚定侧不回退（逻辑边解释不变） ───────────────────────────────────────── */

XG_TEST(Layout, AnchorSideNotRegressedByFlowFlip) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_ANCHOR, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    XgAnchorItem spec = {XG_EDGE_START, XG_EDGE_START, 8.0f, 4.0f};
    CHECK_EQ(XgAnchor_SetItem(layout, child, &spec), XG_OK);
    setMeasuredSize(child, 30.0f, 20.0f);

    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    /* LTR：逻辑起 = 左 ⇒ 左边缘 = 容器左边缘 + 8。 */
    CHECK_NEAR(boundsOf(child).origin.x, 18.0, 1e-3);
    CHECK_NEAR(boundsOf(child).origin.y, 24.0, 1e-3);

    /* RTL：逻辑起 = 右 ⇒ 同一份规格不重写，右边缘 = 容器右边缘 − 8 = 202。 */
    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(child).origin.x, 172.0, 1e-3);
    CHECK_NEAR(boundsOf(child).origin.y, 24.0, 1e-3);
    CHECK_NEAR(boundsOf(child).size.width, 30.0, 1e-3);
}

XG_TEST(Layout, AnchorStillWinsOverMirroredFlow) {
    /* 同一容器里既有流式子项又有锚定子项 ⇒ 两者在 RTL 下各自成立：
     * 流式子项镜像到右侧、锚定子项按逻辑 START 贴右（锚定仍是"定位形状"）。 */
    const XgHandle container = fakeWidget();
    const XgHandle flow = fakeWidget();
    const XgHandle anchored = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    XgFlexItem item = {0.0f, 0.0f, 40.0f, 0, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, flow, &item), XG_OK);
    XgAnchorItem spec = {XG_EDGE_START, XG_EDGE_START, 8.0f, 0.0f};
    CHECK_EQ(XgAnchor_SetItem(layout, anchored, &spec), XG_OK);
    setMeasuredSize(anchored, 30.0f, 20.0f);

    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);

    /* 流式子项：RTL 下贴右（镜像）。 */
    CHECK_NEAR(boundsOf(flow).origin.x, 170.0, 1e-3);
    CHECK_NEAR(boundsOf(flow).size.width, 40.0, 1e-3);
    /* 锚定子项：逻辑 START = 右 ⇒ 右边缘 = 容器右边缘 − 8 = 202 ⇒ 左边缘 172。 */
    CHECK_NEAR(boundsOf(anchored).origin.x, 172.0, 1e-3);
    CHECK_NEAR(boundsOf(anchored).size.width, 30.0, 1e-3);
}

/* ── 切换方向 ⇒ 全量失效 + 重排 ───────────────────────────────────────────── */

XG_TEST(Layout, DirectionSwitchRearrangesFlexGeometry) {
    const float bases[2] = {40.0f, 40.0f};
    FlexFixture fx = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 2u, 0.0f);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    const float ltrX = boundsOf(fx.children[0]).origin.x;
    CHECK_NEAR(ltrX, 10.0, 1e-3);
    /* 布置后：容器与子项都是干净的。 */
    CHECK(!isDirty(fx.container));
    CHECK(!isDirty(fx.children[0]));

    /* 切换方向 ⇒ 布局**全量失效**（绑定容器的整棵子树标脏 ⇒ 下一帧重排）。 */
    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK(isDirty(fx.container));
    CHECK(isDirty(fx.children[0]));
    CHECK(isDirty(fx.children[1]));

    /* 重排 ⇒ 几何**确实更新**（不是缓存命中旧值）。 */
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    const float rtlX = boundsOf(fx.children[0]).origin.x;
    CHECK_NEAR(rtlX, 170.0, 1e-3);
    CHECK(rtlX != ltrX);
    /* 重排后子项不再标脏。 */
    CHECK(!isDirty(fx.children[0]));
}

/* ── 垂直轴不受方向影响 ───────────────────────────────────────────────────── */

XG_TEST(Layout, VerticalAxisUnaffectedByRtl) {
    const float bases[3] = {20.0f, 30.0f, 40.0f};
    FlexFixture fx = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 3u, 0.0f);
    /* 主轴改为垂直（COLUMN）：方向**只影响水平轴** ⇒ 垂直排列逐位不变。 */
    CHECK_EQ(XgFlex_SetDirection(fx.layout, XG_FLEX_COLUMN), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.y, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.y, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).origin.y, 70.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[0]).size.height, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).size.height, 30.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).size.height, 40.0, 1e-3);

    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    /* 垂直轴：逐位相同。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.y, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.y, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).origin.y, 70.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[0]).size.height, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).size.height, 30.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).size.height, 40.0, 1e-3);
}

XG_TEST(Layout, CrossAxisAlignIsLogical) {
    /* 主轴垂直 ⇒ 交叉轴是**水平轴** ⇒ 交叉轴对齐按逻辑边解释（08 篇 §13.2）。 */
    const float bases[1] = {20.0f};
    FlexFixture fx = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 1u, 0.0f);
    CHECK_EQ(XgFlex_SetDirection(fx.layout, XG_FLEX_COLUMN), XG_OK);
    CHECK_EQ(XgFlex_SetAlign(fx.layout, XG_FLEX_ALIGN_START), XG_OK);
    setMeasuredSize(fx.children[0], 30.0f, 20.0f);

    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    /* LTR：交叉轴"起始边" = 左。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[0]).size.width, 30.0, 1e-3);

    /* RTL：交叉轴"起始边" = 右 ⇒ 10 + (200 − 30)。 */
    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 180.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[0]).size.width, 30.0, 1e-3);

    /* ALIGN_END 在 RTL 下即"终止边" = 左 ⇒ 与 LTR 的 START 同一位置。 */
    CHECK_EQ(XgFlex_SetAlign(fx.layout, XG_FLEX_ALIGN_END), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[0]).size.width, 30.0, 1e-3);
}
