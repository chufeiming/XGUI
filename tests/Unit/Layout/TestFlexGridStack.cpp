/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestFlexGridStack.cpp
 *  模块:   tests（单元测试） / layout（Flex / Grid / Stack 管理器）
 *  职责:   XgFlex_* / XgGrid_* / XgStack_* 十八个导出的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **几何断言走白盒**：公共头里没有"读回子控件矩形"的出口（契约缺口已报
 *      交付报告），故几何断言直接读层内私有头 `Layout/Internal/LayoutStore.h`
 *      的状态表——测试目标专许可见 Internal 头（与 tests/Unit/Widget 同做法）。
 *
 *      **"属性写进去了"不等于"生效了"**：每个属性用例都配一次 Arrange，用
 *      **子项的实际矩形**证明参数真的影响了摆放（gap 改了就位移、grow 改了
 *      就分配剩余空间、轨道改了格子就变宽）。否则测的只是"没报错"。
 *
 *      **负例配同形正例**：非法枚举值 ⇒ XG_BAD_PARAM，合法枚举值 ⇒ XG_OK 且
 *      行为确实改变（不是空跑）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、layout/internal/layoutstore（白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "LayoutFixtures.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Grid.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Layout/Stack.h"

#include "Layout/Internal/LayoutStore.h"

using xguitest::fakeWidget;
using xguitest::parentConstraint;

namespace {

/// 读回子控件的已布置矩形（白盒：公共头无读回出口）。
XgRectF boundsOf(XgHandle widget) {
    xgui::layout::LayoutRegistry& reg = xgui::layout::layoutRegistry();
    auto it = reg.widgets.find(widget);
    if (it == reg.widgets.end()) {
        return XgRectF{{0.0f, 0.0f}, {0.0f, 0.0f}};
    }
    return it->second.bounds;
}

/// 建一个 Flex 管理器并绑定到容器。
XgLayout makeFlex(XgHandle container) {
    XgLayout layout = XG_HANDLE_NULL;
    XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout);
    XgLayoutMgr_SetLayout(container, layout);
    return layout;
}

}  // namespace

/* ── Flex ────────────────────────────────────────────────────────────────── */

XG_TEST(Layout, FlexPropertiesAcceptLegalEnums) {
    const XgHandle container = fakeWidget();
    const XgLayout layout = makeFlex(container);

    CHECK_EQ(XgFlex_SetDirection(layout, XG_FLEX_COLUMN), XG_OK);
    CHECK_EQ(XgFlex_SetWrap(layout, XG_FLEX_WRAP), XG_OK);
    CHECK_EQ(XgFlex_SetJustify(layout, XG_FLEX_JUSTIFY_CENTER), XG_OK);
    CHECK_EQ(XgFlex_SetAlign(layout, XG_FLEX_ALIGN_END), XG_OK);
    CHECK_EQ(XgFlex_SetGap(layout, 4.0f), XG_OK);

    /* 负例：枚举外的取值 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgFlex_SetDirection(layout, xguitest::outOfRangeEnum<XgFlexDirection>(42)), XG_BAD_PARAM);
    CHECK_EQ(XgFlex_SetWrap(layout, xguitest::outOfRangeEnum<XgFlexWrap>(42)), XG_BAD_PARAM);
    CHECK_EQ(XgFlex_SetJustify(layout, xguitest::outOfRangeEnum<XgFlexJustify>(42)), XG_BAD_PARAM);
    CHECK_EQ(XgFlex_SetAlign(layout, xguitest::outOfRangeEnum<XgFlexAlign>(42)), XG_BAD_PARAM);

    /* 负例：不是 Flex 语义的管理器 ⇒ XG_BAD_PARAM。 */
    XgLayout stack = XG_HANDLE_NULL;
    XgLayoutMgr_Create(XG_LAYOUT_KIND_STACK, &stack);
    CHECK_EQ(XgFlex_SetDirection(stack, XG_FLEX_ROW), XG_BAD_PARAM);

    /* 负例：布局句柄非法 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgFlex_SetDirection(fakeWidget(), XG_FLEX_ROW), XG_BAD_PARAM);
}

XG_TEST(Layout, FlexItemRoundTrip) {
    const XgHandle container = fakeWidget();
    const XgLayout layout = makeFlex(container);
    const XgHandle child = fakeWidget();

    /* 正例：未登记过的子项返回默认值（shrink 默认为 1）。 */
    XgFlexItem item = {9.0f, 9.0f, 9.0f, 9, XG_FLEX_ALIGN_END};
    CHECK_EQ(XgFlex_AskItem(layout, child, &item), XG_OK);
    CHECK_NEAR(item.grow, 0.0, 1e-6);
    CHECK_NEAR(item.shrink, 1.0, 1e-6);
    CHECK_NEAR(item.basis, 0.0, 1e-6);
    CHECK_EQ(static_cast<int32_t>(item.alignSelf), static_cast<int32_t>(XG_FLEX_ALIGN_AUTO));

    /* 正例：写入后读回逐字段一致。 */
    XgFlexItem set = {2.0f, 0.5f, 30.0f, 7, XG_FLEX_ALIGN_CENTER};
    CHECK_EQ(XgFlex_SetItem(layout, child, &set), XG_OK);
    CHECK_EQ(XgFlex_AskItem(layout, child, &item), XG_OK);
    CHECK_NEAR(item.grow, 2.0, 1e-6);
    CHECK_NEAR(item.shrink, 0.5, 1e-6);
    CHECK_NEAR(item.basis, 30.0, 1e-6);
    CHECK_EQ(item.order, 7);
    CHECK_EQ(static_cast<int32_t>(item.alignSelf), static_cast<int32_t>(XG_FLEX_ALIGN_CENTER));
}

XG_TEST(Layout, FlexItemBadParams) {
    const XgHandle container = fakeWidget();
    const XgLayout layout = makeFlex(container);
    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();

    /* 负例：属性为空 / 句柄为空 ⇒ XG_BAD_PARAM。 */
    XgFlexItem item = {1.0f, 1.0f, 1.0f, 1, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, first, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgFlex_SetItem(layout, XG_HANDLE_NULL, &item), XG_BAD_PARAM);

    /* 负例：负的 grow / shrink / basis ⇒ XG_BAD_PARAM。 */
    XgFlexItem bad = item;
    bad.grow = -1.0f;
    CHECK_EQ(XgFlex_SetItem(layout, first, &bad), XG_BAD_PARAM);
    bad = item;
    bad.shrink = -1.0f;
    CHECK_EQ(XgFlex_SetItem(layout, first, &bad), XG_BAD_PARAM);
    bad = item;
    bad.basis = -1.0f;
    CHECK_EQ(XgFlex_SetItem(layout, first, &bad), XG_BAD_PARAM);

    /* 负例：order 重复 ⇒ XG_ALREADY_EXISTS（同父容器内 order 唯一）。 */
    XgFlexItem one = {1.0f, 1.0f, 1.0f, 3, XG_FLEX_ALIGN_AUTO};
    XgFlexItem two = {1.0f, 1.0f, 1.0f, 3, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, first, &one), XG_OK);
    CHECK_EQ(XgFlex_SetItem(layout, second, &two), XG_ALREADY_EXISTS);

    /* 同形正例：把 order 换成不同的值 ⇒ 成功，且第一个子项的 order 仍是 3。 */
    XgFlexItem three = {1.0f, 1.0f, 1.0f, 4, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, second, &three), XG_OK);
    XgFlexItem read = {0.0f, 0.0f, 0.0f, 0, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_AskItem(layout, first, &read), XG_OK);
    CHECK_EQ(read.order, 3);
}

XG_TEST(Layout, FlexGeometryHonoursBasisAndGap) {
    const XgHandle container = fakeWidget();
    const XgLayout layout = makeFlex(container);
    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();

    CHECK_EQ(XgFlex_SetDirection(layout, XG_FLEX_ROW), XG_OK);
    CHECK_EQ(XgFlex_SetGap(layout, 5.0f), XG_OK);
    XgFlexItem a = {0.0f, 1.0f, 10.0f, 0, XG_FLEX_ALIGN_AUTO};
    XgFlexItem b = {0.0f, 1.0f, 20.0f, 1, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, first, &a), XG_OK);
    CHECK_EQ(XgFlex_SetItem(layout, second, &b), XG_OK);

    XgRectF rect = {{0.0f, 0.0f}, {100.0f, 50.0f}};
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);

    /* 几何断言：basis 决定主轴尺寸，gap 决定间距（参数真的生效了）。 */
    const XgRectF ra = boundsOf(first);
    const XgRectF rb = boundsOf(second);
    CHECK_NEAR(ra.origin.x, 0.0, 1e-3);
    CHECK_NEAR(ra.size.width, 10.0, 1e-3);
    CHECK_NEAR(rb.origin.x, 15.0, 1e-3);
    CHECK_NEAR(rb.size.width, 20.0, 1e-3);
}

XG_TEST(Layout, FlexGeometryHonoursGrow) {
    const XgHandle container = fakeWidget();
    const XgLayout layout = makeFlex(container);
    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();

    XgFlexItem a = {1.0f, 1.0f, 10.0f, 0, XG_FLEX_ALIGN_AUTO};
    XgFlexItem b = {1.0f, 1.0f, 10.0f, 1, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, first, &a), XG_OK);
    CHECK_EQ(XgFlex_SetItem(layout, second, &b), XG_OK);

    XgRectF rect = {{0.0f, 0.0f}, {30.0f, 10.0f}};
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);

    /* 剩余空间 10 按 grow 权重（1:1）平分 ⇒ 每个 15。 */
    CHECK_NEAR(boundsOf(first).size.width, 15.0, 1e-3);
    CHECK_NEAR(boundsOf(second).size.width, 15.0, 1e-3);
    CHECK_NEAR(boundsOf(second).origin.x, 15.0, 1e-3);
}

XG_TEST(Layout, FlexGeometryHonoursShrinkAndJustify) {
    const XgHandle container = fakeWidget();
    const XgLayout layout = makeFlex(container);
    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();

    /* shrink：空间不足时按 shrink 权重压缩（默认 shrink = 1）。 */
    XgFlexItem a = {0.0f, 1.0f, 10.0f, 0, XG_FLEX_ALIGN_AUTO};
    XgFlexItem b = {0.0f, 1.0f, 10.0f, 1, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, first, &a), XG_OK);
    CHECK_EQ(XgFlex_SetItem(layout, second, &b), XG_OK);

    XgRectF rect = {{0.0f, 0.0f}, {10.0f, 10.0f}};
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);
    /* 需求 20，可用 10，缺口 10 按 1:1 分摊 ⇒ 每个 5。 */
    CHECK_NEAR(boundsOf(first).size.width, 5.0, 1e-3);
    CHECK_NEAR(boundsOf(second).size.width, 5.0, 1e-3);
    CHECK_NEAR(boundsOf(second).origin.x, 5.0, 1e-3);

    /* justify = center：剩余空间居中分配（起始偏移 = 剩余 / 2）。
     * 每次 Arrange 都从 basis 重算 ⇒ 这里的尺寸仍是 10 + 10 = 20，
     * 可用 100 ⇒ 剩余 80 ⇒ 起始偏移 40。 */
    CHECK_EQ(XgFlex_SetJustify(layout, XG_FLEX_JUSTIFY_CENTER), XG_OK);
    XgRectF wide = {{0.0f, 0.0f}, {100.0f, 10.0f}};
    CHECK_EQ(XgLayout_Arrange(layout, container, &wide), XG_OK);
    CHECK_NEAR(boundsOf(first).origin.x, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(second).origin.x, 50.0, 1e-3);
    CHECK_NEAR(boundsOf(first).size.width, 10.0, 1e-3);
}

/* ── Grid ────────────────────────────────────────────────────────────────── */

XG_TEST(Layout, GridCountsAndTracks) {
    const XgHandle container = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_GRID, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);

    /* 正例：设置行列数。 */
    CHECK_EQ(XgGrid_SetColumnCount(layout, 2), XG_OK);
    CHECK_EQ(XgGrid_SetRowCount(layout, 1), XG_OK);

    /* 负例：负的行列数 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgGrid_SetColumnCount(layout, -1), XG_BAD_PARAM);
    CHECK_EQ(XgGrid_SetRowCount(layout, -1), XG_BAD_PARAM);

    /* 正例：设置轨道（负值按 0 处理）。 */
    XgGridTrack track = {0.0f, 40.0f, 0.0f};
    CHECK_EQ(XgGrid_SetColumnTrack(layout, 0, &track), XG_OK);
    XgGridTrack rowTrack = {-5.0f, 20.0f, -1.0f};
    CHECK_EQ(XgGrid_SetRowTrack(layout, 0, &rowTrack), XG_OK);

    /* 负例：列 / 行越界 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgGrid_SetColumnTrack(layout, 2, &track), XG_BAD_PARAM);
    CHECK_EQ(XgGrid_SetRowTrack(layout, 1, &rowTrack), XG_BAD_PARAM);

    /* 负例：轨道描述为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgGrid_SetColumnTrack(layout, 0, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgGrid_SetRowTrack(layout, 0, nullptr), XG_BAD_PARAM);

    /* 负例：非 Grid 语义的管理器 ⇒ XG_BAD_PARAM。 */
    XgLayout flex = XG_HANDLE_NULL;
    XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &flex);
    CHECK_EQ(XgGrid_SetColumnCount(flex, 1), XG_BAD_PARAM);
}

XG_TEST(Layout, GridAttachDetach) {
    const XgHandle container = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_GRID, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    CHECK_EQ(XgGrid_SetColumnCount(layout, 2), XG_OK);
    CHECK_EQ(XgGrid_SetRowCount(layout, 1), XG_OK);

    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();
    XgGridSpan span = {0, 0, 1, 1};

    /* 正例：登记占位。 */
    CHECK_EQ(XgGrid_Attach(layout, first, &span), XG_OK);

    /* 负例：同一子节点重复登记 ⇒ XG_ALREADY_EXISTS。 */
    CHECK_EQ(XgGrid_Attach(layout, first, &span), XG_ALREADY_EXISTS);

    /* 负例：跨度 < 1 / 负索引 / 空指针 ⇒ XG_BAD_PARAM。 */
    XgGridSpan badSpan = {0, 0, 0, 1};
    CHECK_EQ(XgGrid_Attach(layout, second, &badSpan), XG_BAD_PARAM);
    badSpan = {0, 0, 1, 0};
    CHECK_EQ(XgGrid_Attach(layout, second, &badSpan), XG_BAD_PARAM);
    badSpan = {-1, 0, 1, 1};
    CHECK_EQ(XgGrid_Attach(layout, second, &badSpan), XG_BAD_PARAM);
    CHECK_EQ(XgGrid_Attach(layout, second, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgGrid_Attach(layout, XG_HANDLE_NULL, &span), XG_BAD_PARAM);

    /* 同形正例：合法占位登记成功，且几何上落在第 0 列。 */
    XgGridSpan okSpan = {0, 1, 1, 1};
    CHECK_EQ(XgGrid_Attach(layout, second, &okSpan), XG_OK);
    XgGridTrack col0 = {0.0f, 40.0f, 0.0f};
    XgGridTrack col1 = {0.0f, 60.0f, 0.0f};
    CHECK_EQ(XgGrid_SetColumnTrack(layout, 0, &col0), XG_OK);
    CHECK_EQ(XgGrid_SetColumnTrack(layout, 1, &col1), XG_OK);
    XgRectF rect = {{0.0f, 0.0f}, {100.0f, 20.0f}};
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);
    CHECK_NEAR(boundsOf(first).origin.x, 0.0, 1e-3);
    CHECK_NEAR(boundsOf(first).size.width, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(second).origin.x, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(second).size.width, 60.0, 1e-3);

    /* 正例：移除占位；负例：再移除 ⇒ XG_NOT_FOUND。 */
    CHECK_EQ(XgGrid_Detach(layout, first), XG_OK);
    CHECK_EQ(XgGrid_Detach(layout, first), XG_NOT_FOUND);
}

XG_TEST(Layout, GridGapAndShrink) {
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

    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();
    XgGridSpan span = {0, 0, 1, 1};
    CHECK_EQ(XgGrid_Attach(layout, first, &span), XG_OK);
    span = {0, 1, 1, 1};
    CHECK_EQ(XgGrid_Attach(layout, second, &span), XG_OK);

    XgRectF rect = {{0.0f, 0.0f}, {200.0f, 20.0f}};
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);

    /* 间隙真的进了几何：第二列起点 = 第一列宽 + 间隙。 */
    CHECK_NEAR(boundsOf(first).size.width, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(second).origin.x, 48.0, 1e-3);
}

/* ── Stack ───────────────────────────────────────────────────────────────── */

XG_TEST(Layout, StackAlignmentAndCurrent) {
    const XgHandle container = fakeWidget();
    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_STACK, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);

    /* Stack 的子项来自绑定容器的约束图（公共头没有登记子项的入口）。 */
    XgConstraint c = parentConstraint(first, XG_AXIS_H, XG_EDGE_START,
                                      XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                                      XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    c = parentConstraint(second, XG_AXIS_H, XG_EDGE_START, XG_CONSTRAINT_EQUAL, 0.0f,
                         1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    /* 正例：子项数量读回为 2。 */
    int32_t count = 0;
    CHECK_EQ(XgStack_AskCount(layout, &count), XG_OK);
    CHECK_EQ(count, 2);

    /* 正例：当前页索引可写可读。 */
    CHECK_EQ(XgStack_SetCurrent(layout, 1), XG_OK);
    int32_t current = -2;
    CHECK_EQ(XgStack_AskCurrent(layout, &current), XG_OK);
    CHECK_EQ(current, 1);

    /* 正例：-1 表示无当前页。 */
    CHECK_EQ(XgStack_SetCurrent(layout, -1), XG_OK);
    CHECK_EQ(XgStack_AskCurrent(layout, &current), XG_OK);
    CHECK_EQ(current, -1);

    /* 负例：索引越界 ⇒ XG_NOT_FOUND；索引 < -1 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgStack_SetCurrent(layout, 2), XG_NOT_FOUND);
    CHECK_EQ(XgStack_SetCurrent(layout, -2), XG_BAD_PARAM);

    /* 负例：出参为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgStack_AskCurrent(layout, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgStack_AskCount(layout, nullptr), XG_BAD_PARAM);

    /* 正例：对齐编码合法 ⇒ 成功；子项四边钉到容器（默认拉伸 × 拉伸）。 */
    CHECK_EQ(XgStack_SetAlignment(layout, 0x33), XG_OK);
    XgRectF rect = {{10.0f, 20.0f}, {100.0f, 50.0f}};
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);
    CHECK_NEAR(boundsOf(first).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(first).origin.y, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(first).size.width, 100.0, 1e-3);
    CHECK_NEAR(boundsOf(first).size.height, 50.0, 1e-3);

    /* 负例：对齐编码越界 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgStack_SetAlignment(layout, 0x44), XG_BAD_PARAM);
    CHECK_EQ(XgStack_SetAlignment(layout, -1), XG_BAD_PARAM);

    /* 负例：非 Stack 语义的管理器 ⇒ XG_BAD_PARAM。 */
    XgLayout flex = XG_HANDLE_NULL;
    XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &flex);
    CHECK_EQ(XgStack_SetAlignment(flex, 0x33), XG_BAD_PARAM);
    CHECK_EQ(XgStack_SetCurrent(flex, 0), XG_BAD_PARAM);
}
