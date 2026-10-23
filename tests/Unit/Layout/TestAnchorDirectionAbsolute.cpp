/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestAnchorDirectionAbsolute.cpp
 *  模块:   tests（单元测试） / layout（锚定 / 逻辑方向 / 绝对定位）
 *  职责:   XgAnchor_*、XgLayout_SetDirection/AskDirection、XgLayout_SetAbsolute/
 *          AskAbsolute/ClearAbsolute 与 XG_LAYOUT_KIND_ANCHOR 的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **几何断言走白盒**：与 TestFlexGridStack 同款，直接读层内私有头
 *      `Layout/Internal/LayoutStore.h` 的状态表（公共头只有 AskGeometry 一个
 *      读回口，它要求"已被布置"）。
 *      **"同一份规格在 LTR / RTL 下写法不变"是本文件的核心判据**：锚定规格
 *      与约束图里的逻辑边都**不因方向改变而重写**，只有物理解释翻转 ⇒ 用例
 *      写死同一份规格在两种方向下的**镜像结果**。
 *
 *      **子项尺寸用"已度量的首选尺寸"注入**（白盒）：L6 没有内容尺寸入口
 *      （08 篇 §13.4）⇒ 叶子控件默认 0 尺寸；这里直接写状态表，模拟"该子项
 *      已被度量"，才能让锚定的 END / CENTER 边有可核对的数值。
 *
 *      **负例配同形正例**：非法锚边 / 非法枚举 / 空指针 ⇒ XG_BAD_PARAM；合法
 *      值 ⇒ XG_OK 且行为确实改变（不是空跑）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、layout/internal/layoutstore（白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 5 B5-1/B5-2/B5-3 的实现侧判据）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "LayoutFixtures.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Layout/Anchor.h"
#include "XGUI/Layout/Constraint.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Layout/Stack.h"

#include "Layout/Internal/LayoutStore.h"

using xguitest::fakeWidget;
using xguitest::parentConstraint;

namespace {

/// 容器矩形（**父坐标系**；原点非零 ⇒ 同时验证坐标系一致性）。
const XgRectF kContainerRect = {{10.0f, 20.0f}, {200.0f, 100.0f}};

/// 子项的"已度量首选尺寸"（锚定用例会反复用到）。
const float kChildWidth = 30.0f;
const float kChildHeight = 20.0f;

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

/// 注入子控件的"已度量首选尺寸"（白盒）。
///
/// @param[in] widget 子控件句柄。
/// @param[in] width  首选宽度。
/// @param[in] height 首选高度。
/// @note L6 没有"这个控件想要多大"的入口（08 篇 §13.4）⇒ 子项尺寸只能来自
///       本层自己的数据；这里直接写状态表，模拟"该子项已被度量"。
/// @note 子项的节点状态**按需创建**（与层内 lookupWidgetLocked 的口径一致）：
///       只在约束图里出现过的子项（如 Stack 的子项）在首次布置前还没有节点。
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

/// 建一个 Anchor 管理器并绑定到容器。
XgLayout makeAnchor(XgHandle container) {
    XgLayout layout = XG_HANDLE_NULL;
    XgLayoutMgr_Create(XG_LAYOUT_KIND_ANCHOR, &layout);
    XgLayoutMgr_SetLayout(container, layout);
    return layout;
}

/// 锚定场景夹具：容器 + 一个锚定子项（子项的度量尺寸 = 30 × 20）。
struct AnchorFixture {
    XgHandle container = XG_HANDLE_NULL;
    XgHandle child = XG_HANDLE_NULL;
    XgLayout layout = XG_HANDLE_NULL;
};

/// 造锚定夹具（子项已登记 ⇒ 它是该布局的子项）。
AnchorFixture makeAnchorFixture() {
    AnchorFixture fx;
    fx.container = fakeWidget();
    fx.child = fakeWidget();
    fx.layout = makeAnchor(fx.container);
    XgAnchorItem spec = {XG_EDGE_START, XG_EDGE_START, 0.0f, 0.0f};
    XgAnchor_SetItem(fx.layout, fx.child, &spec);
    setMeasuredSize(fx.child, kChildWidth, kChildHeight);
    return fx;
}

}  // namespace

/* ── 管理器种类（批次 5 解禁 ANCHOR） ─────────────────────────────────────── */

XG_TEST(Layout, AnchorKindEnabledSplitterStillUnsupported) {
    /* 正例：ANCHOR 现在**可创建**（批次 5 补了属性面 ⇒ 08 篇 §13.3.1 裁定）。 */
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_ANCHOR, &layout), XG_OK);
    CHECK(layout != XG_HANDLE_NULL);
    XgLayoutKind kind = XG_LAYOUT_KIND_STACK;
    CHECK_EQ(XgLayoutMgr_AskKind(layout, &kind), XG_OK);
    CHECK_EQ(static_cast<int32_t>(kind), static_cast<int32_t>(XG_LAYOUT_KIND_ANCHOR));

    /* 负例：SPLITTER **仍然**未启用（"有属性面、无人能改"的半吊子公共面更坏）。 */
    XgLayout splitter = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_SPLITTER, &splitter), XG_UNSUPPORTED);
    CHECK(splitter == XG_HANDLE_NULL);

    /* ListKinds 如实列出 **6 种**：含 ANCHOR、不含 SPLITTER。 */
    int32_t count = 0;
    CHECK_EQ(XgLayoutMgr_ListKinds(nullptr, 0, &count), XG_OK);
    CHECK_EQ(count, 6);
    XgLayoutKind kinds[8] = {};
    CHECK_EQ(XgLayoutMgr_ListKinds(kinds, 8, &count), XG_OK);
    CHECK_EQ(count, 6);
    bool sawAnchor = false;
    bool sawSplitter = false;
    for (int32_t i = 0; i < count; ++i) {
        if (kinds[i] == XG_LAYOUT_KIND_ANCHOR) {
            sawAnchor = true;
        }
        if (kinds[i] == XG_LAYOUT_KIND_SPLITTER) {
            sawSplitter = true;
        }
    }
    CHECK(sawAnchor);
    CHECK(!sawSplitter);
}

/* ── 锚定属性的读写契约 ────────────────────────────────────────────────────── */

XG_TEST(Layout, AnchorItemRoundTripAndDefaults) {
    const XgHandle container = fakeWidget();
    const XgLayout layout = makeAnchor(container);
    const XgHandle child = fakeWidget();

    /* 正例：未设置过 ⇒ 默认值（h=START、v=START、偏移 0）。 */
    XgAnchorItem item = {XG_EDGE_END, XG_EDGE_CENTER, 9.0f, 9.0f};
    CHECK_EQ(XgAnchor_AskItem(layout, child, &item), XG_OK);
    CHECK_EQ(static_cast<int32_t>(item.h), static_cast<int32_t>(XG_EDGE_START));
    CHECK_EQ(static_cast<int32_t>(item.v), static_cast<int32_t>(XG_EDGE_START));
    CHECK_NEAR(item.offsetH, 0.0, 1e-6);
    CHECK_NEAR(item.offsetV, 0.0, 1e-6);

    /* 正例：写入后读回逐字段一致。 */
    XgAnchorItem set = {XG_EDGE_END, XG_EDGE_CENTER, 8.0f, 4.0f};
    CHECK_EQ(XgAnchor_SetItem(layout, child, &set), XG_OK);
    CHECK_EQ(XgAnchor_AskItem(layout, child, &item), XG_OK);
    CHECK_EQ(static_cast<int32_t>(item.h), static_cast<int32_t>(XG_EDGE_END));
    CHECK_EQ(static_cast<int32_t>(item.v), static_cast<int32_t>(XG_EDGE_CENTER));
    CHECK_NEAR(item.offsetH, 8.0, 1e-6);
    CHECK_NEAR(item.offsetV, 4.0, 1e-6);

    /* 正例：覆盖写（同一子项的属性唯一）。 */
    XgAnchorItem second = {XG_EDGE_CENTER, XG_EDGE_START, 1.0f, 2.0f};
    CHECK_EQ(XgAnchor_SetItem(layout, child, &second), XG_OK);
    CHECK_EQ(XgAnchor_AskItem(layout, child, &item), XG_OK);
    CHECK_EQ(static_cast<int32_t>(item.h), static_cast<int32_t>(XG_EDGE_CENTER));
    CHECK_NEAR(item.offsetH, 1.0, 1e-6);
}

XG_TEST(Layout, AnchorItemRejectsBadParams) {
    const XgHandle container = fakeWidget();
    const XgLayout layout = makeAnchor(container);
    const XgHandle child = fakeWidget();
    XgAnchorItem item = {XG_EDGE_START, XG_EDGE_START, 0.0f, 0.0f};

    /* 负例：属性为空 / 子项句柄为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgAnchor_SetItem(layout, child, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgAnchor_SetItem(layout, XG_HANDLE_NULL, &item), XG_BAD_PARAM);

    /* 负例：BASELINE 不是合法锚边（Anchor.h 的不变量：只允许 START/END/CENTER）。 */
    XgAnchorItem baseline = {XG_EDGE_BASELINE, XG_EDGE_START, 0.0f, 0.0f};
    CHECK_EQ(XgAnchor_SetItem(layout, child, &baseline), XG_BAD_PARAM);
    baseline = {XG_EDGE_START, XG_EDGE_BASELINE, 0.0f, 0.0f};
    CHECK_EQ(XgAnchor_SetItem(layout, child, &baseline), XG_BAD_PARAM);

    /* 负例：枚举外的取值 ⇒ XG_BAD_PARAM。 */
    XgAnchorItem outOfRange = {xguitest::outOfRangeEnum<XgEdge>(42), XG_EDGE_START, 0.0f,
                                0.0f};
    CHECK_EQ(XgAnchor_SetItem(layout, child, &outOfRange), XG_BAD_PARAM);

    /* 负例：出参为空 / 布局句柄非法（不是本层分区）。 */
    CHECK_EQ(XgAnchor_AskItem(layout, child, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgAnchor_AskItem(layout, XG_HANDLE_NULL, &item), XG_BAD_PARAM);
    CHECK_EQ(XgAnchor_SetItem(fakeWidget(), child, &item), XG_BAD_PARAM);
    CHECK_EQ(XgAnchor_AskItem(fakeWidget(), child, &item), XG_BAD_PARAM);

    /* 同形正例：合法参数 ⇒ 成功且属性真的写进去了。 */
    CHECK_EQ(XgAnchor_SetItem(layout, child, &item), XG_OK);
    CHECK_EQ(XgAnchor_AskItem(layout, child, &item), XG_OK);
    CHECK_EQ(static_cast<int32_t>(item.h), static_cast<int32_t>(XG_EDGE_START));
}

/* ── 锚定的几何 ────────────────────────────────────────────────────────────── */

XG_TEST(Layout, AnchorPlacesChildAtLogicalStart) {
    AnchorFixture fx = makeAnchorFixture();
    XgAnchorItem spec = {XG_EDGE_START, XG_EDGE_START, 8.0f, 4.0f};
    CHECK_EQ(XgAnchor_SetItem(fx.layout, fx.child, &spec), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);

    /* LTR：逻辑起 = 左 ⇒ 子项左边缘 = 容器左边缘 + 8；上边缘 = 容器上边缘 + 4。 */
    const XgRectF r = boundsOf(fx.child);
    CHECK_NEAR(r.origin.x, 18.0, 1e-3);
    CHECK_NEAR(r.origin.y, 24.0, 1e-3);
    /* 锚定**只定位，不定尺寸** ⇒ 尺寸取首选尺寸（30 × 20）。 */
    CHECK_NEAR(r.size.width, kChildWidth, 1e-3);
    CHECK_NEAR(r.size.height, kChildHeight, 1e-3);

    /* 锚定子项**仍是该布局的子项** ⇒ 可被 AskGeometry 读回。 */
    XgRectF read = {{0.0f, 0.0f}, {0.0f, 0.0f}};
    CHECK_EQ(XgLayout_AskGeometry(fx.layout, fx.child, &read), XG_OK);
    CHECK_NEAR(read.origin.x, 18.0, 1e-3);
    CHECK_NEAR(read.origin.y, 24.0, 1e-3);
}

XG_TEST(Layout, AnchorSameSpecMirrorsUnderRtl) {
    AnchorFixture fx = makeAnchorFixture();
    XgAnchorItem spec = {XG_EDGE_START, XG_EDGE_START, 8.0f, 4.0f};
    CHECK_EQ(XgAnchor_SetItem(fx.layout, fx.child, &spec), XG_OK);
    /* 切成 RTL：**同一份规格不重写**（属性表里的字节没变）⇒ 只改解释。 */
    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);

    /* RTL：逻辑起 = 右 ⇒ 子项右边缘 = 容器右边缘 − 8 = 202 ⇒ 左边缘 = 172。 */
    CHECK_NEAR(boundsOf(fx.child).origin.x, 172.0, 1e-3);
    /* 垂直轴**不受方向影响**（START=上、END=下恒定）。 */
    CHECK_NEAR(boundsOf(fx.child).origin.y, 24.0, 1e-3);
}

XG_TEST(Layout, AnchorEndEdgeFollowsLogicalDirection) {
    /* h == END：LTR 贴右、RTL 贴左（同一份规格 ⇒ 镜像结果）。 */
    AnchorFixture ltr = makeAnchorFixture();
    XgAnchorItem spec = {XG_EDGE_END, XG_EDGE_START, 8.0f, 0.0f};
    CHECK_EQ(XgAnchor_SetItem(ltr.layout, ltr.child, &spec), XG_OK);
    CHECK_EQ(XgLayout_Arrange(ltr.layout, ltr.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(ltr.child).origin.x, 172.0, 1e-3);  /* 202 − 30 */

    AnchorFixture rtl = makeAnchorFixture();
    CHECK_EQ(XgAnchor_SetItem(rtl.layout, rtl.child, &spec), XG_OK);
    CHECK_EQ(XgLayout_SetDirection(rtl.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(rtl.layout, rtl.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(rtl.child).origin.x, 18.0, 1e-3);  /* 10 + 8 */
}

XG_TEST(Layout, AnchorCenterEdgeFollowsLogicalDirection) {
    /* h == CENTER：中心对齐 ⇒ 与方向无关（中心是对称的）。 */
    AnchorFixture centered = makeAnchorFixture();
    XgAnchorItem spec = {XG_EDGE_CENTER, XG_EDGE_CENTER, 0.0f, 0.0f};
    CHECK_EQ(XgAnchor_SetItem(centered.layout, centered.child, &spec), XG_OK);
    CHECK_EQ(XgLayout_Arrange(centered.layout, centered.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(centered.child).origin.x, 95.0, 1e-3);  /* 中心 110 − 15 */
    CHECK_NEAR(boundsOf(centered.child).origin.y, 60.0, 1e-3);  /* 中心 70 − 10 */

    /* RTL + 中心偏移 10 ⇒ 中心沿**逻辑方向**（左）偏 10 ⇒ 100 ⇒ 左边缘 85。 */
    AnchorFixture shifted = makeAnchorFixture();
    XgAnchorItem offsetSpec = {XG_EDGE_CENTER, XG_EDGE_CENTER, 10.0f, 0.0f};
    CHECK_EQ(XgAnchor_SetItem(shifted.layout, shifted.child, &offsetSpec), XG_OK);
    CHECK_EQ(XgLayout_SetDirection(shifted.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(shifted.layout, shifted.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(shifted.child).origin.x, 85.0, 1e-3);  /* 中心 100 − 15 */
}

XG_TEST(Layout, AnchorVerticalEdgeIgnoresDirection) {
    /* v == END：上下缘的语义**不随方向改变**（方向只影响水平轴）。 */
    AnchorFixture ltr = makeAnchorFixture();
    XgAnchorItem spec = {XG_EDGE_START, XG_EDGE_END, 0.0f, 6.0f};
    CHECK_EQ(XgAnchor_SetItem(ltr.layout, ltr.child, &spec), XG_OK);
    CHECK_EQ(XgLayout_Arrange(ltr.layout, ltr.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(ltr.child).origin.y, 94.0, 1e-3);  /* 120 − 6 − 20 */

    AnchorFixture rtl = makeAnchorFixture();
    CHECK_EQ(XgAnchor_SetItem(rtl.layout, rtl.child, &spec), XG_OK);
    CHECK_EQ(XgLayout_SetDirection(rtl.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(rtl.layout, rtl.container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(rtl.child).origin.y, 94.0, 1e-3);
}

XG_TEST(Layout, AnchorMixesWithFlowChildren) {
    /* Flex 容器里混排：一个流式子项 + 一个锚定子项（锚定子项与流式子项同源）。 */
    const XgHandle container = fakeWidget();
    const XgHandle flow = fakeWidget();
    const XgHandle anchored = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    XgFlexItem flexItem = {0.0f, 1.0f, 40.0f, 0, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, flow, &flexItem), XG_OK);
    XgAnchorItem spec = {XG_EDGE_END, XG_EDGE_START, 8.0f, 0.0f};
    CHECK_EQ(XgAnchor_SetItem(layout, anchored, &spec), XG_OK);
    setMeasuredSize(anchored, kChildWidth, kChildHeight);

    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    /* 流式子项不受锚定影响（仍在主轴起点）。 */
    CHECK_NEAR(boundsOf(flow).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(flow).size.width, 40.0, 1e-3);
    /* 锚定子项按锚定规格摆放（END ⇒ 贴容器右边缘内缩 8）。 */
    CHECK_NEAR(boundsOf(anchored).origin.x, 172.0, 1e-3);
    /* 锚定子项仍是该布局的子项 ⇒ 可被读回。 */
    XgRectF read = {{0.0f, 0.0f}, {0.0f, 0.0f}};
    CHECK_EQ(XgLayout_AskGeometry(layout, anchored, &read), XG_OK);
    CHECK_NEAR(read.origin.x, 172.0, 1e-3);
}

/* ── 逻辑方向（求解期的物理解释） ─────────────────────────────────────────── */

XG_TEST(Layout, DirectionRoundTripAndBadParams) {
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_ANCHOR, &layout), XG_OK);

    /* 正例：从未设置过时为 LTR（契约明说）。 */
    XgLayoutDirection dir = XG_LAYOUT_DIRECTION_RTL;
    CHECK_EQ(XgLayout_AskDirection(layout, &dir), XG_OK);
    CHECK_EQ(static_cast<int32_t>(dir), static_cast<int32_t>(XG_LAYOUT_DIRECTION_LTR));

    /* 正例：写入后读回一致。 */
    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_AskDirection(layout, &dir), XG_OK);
    CHECK_EQ(static_cast<int32_t>(dir), static_cast<int32_t>(XG_LAYOUT_DIRECTION_RTL));

    /* 负例：枚举外的取值 ⇒ XG_BAD_PARAM；出参为空 / 句柄非法 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_SetDirection(layout, xguitest::outOfRangeEnum<XgLayoutDirection>(42)),
             XG_BAD_PARAM);
    CHECK_EQ(XgLayout_AskDirection(layout, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgLayout_SetDirection(fakeWidget(), XG_LAYOUT_DIRECTION_RTL), XG_BAD_PARAM);
    CHECK_EQ(XgLayout_AskDirection(fakeWidget(), &dir), XG_BAD_PARAM);

    /* 同形正例：非法调用没有改坏状态（方向仍是 RTL）。 */
    CHECK_EQ(XgLayout_AskDirection(layout, &dir), XG_OK);
    CHECK_EQ(static_cast<int32_t>(dir), static_cast<int32_t>(XG_LAYOUT_DIRECTION_RTL));
}

XG_TEST(Layout, DirectionFlipsLogicalEdgesInConstraintGraph) {
    /* 约束图里写的是**逻辑边**（START/END）⇒ 方向翻转时**约束不用重写**。 */
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    XgFlexItem item = {0.0f, 1.0f, 30.0f, 0, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, child, &item), XG_OK);

    /* END(child) == END(container) ⇒ LTR 贴右、RTL 贴左。
     * ⚠ 夹具的 parentConstraint 把 toEdge 固定为 START ⇒ 这里显式改成 END，
     *   才是真正的"止边对止边"（逻辑边对逻辑边）。 */
    XgConstraint c = parentConstraint(child, XG_AXIS_H, XG_EDGE_END, XG_CONSTRAINT_EQUAL,
                                      0.0f, 1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    c.toEdge = XG_EDGE_END;
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(child).origin.x, 180.0, 1e-3);  /* 210 − 30 */

    /* 切到 RTL：同一份约束（字节未变）⇒ 贴左。 */
    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(child).origin.x, 10.0, 1e-3);
}

XG_TEST(Layout, DirectionDoesNotAffectVerticalAxis) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    XgFlexItem item = {0.0f, 1.0f, 30.0f, 0, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, child, &item), XG_OK);

    /* END(child) == END(container)（垂直轴）⇒ 两种方向下结果相同。 */
    XgConstraint c = parentConstraint(child, XG_AXIS_V, XG_EDGE_END, XG_CONSTRAINT_EQUAL,
                                      0.0f, 1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    c.toEdge = XG_EDGE_END;
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    const float ltrY = boundsOf(child).origin.y;
    CHECK_NEAR(ltrY, 20.0, 1e-3);

    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(child).origin.y, ltrY, 1e-3);
    CHECK_NEAR(boundsOf(child).origin.y, 20.0, 1e-3);
}

XG_TEST(Layout, DirectionSwitchInvalidatesBoundSubtree) {
    AnchorFixture fx = makeAnchorFixture();
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    /* 布置后：容器与子项都是干净的。 */
    CHECK(!isDirty(fx.container));
    CHECK(!isDirty(fx.child));

    /* 切换方向 ⇒ 布局**全量失效**（绑定容器的整棵子树标脏 ⇒ 下一帧重排）。 */
    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK(isDirty(fx.container));
    CHECK(isDirty(fx.child));
}

XG_TEST(Layout, StackAlignmentFollowsLogicalDirection) {
    /* 08 篇 §13.2：Stack 的对齐编码是**逻辑**的（水平对齐对应 XG_AXIS_H 的起止边
     * ——逻辑方向而非物理左右）⇒ RTL 下"起始边"= 右、"终止边"= 左。 */
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_STACK, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);

    /* Stack 的子项来自约束图：只给一条**垂直**约束 ⇒ 水平位置由对齐决定。 */
    XgConstraint c = parentConstraint(child, XG_AXIS_V, XG_EDGE_END, XG_CONSTRAINT_EQUAL,
                                      0.0f, 1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    setMeasuredSize(child, kChildWidth, kChildHeight);
    const XgRectF rect = {{10.0f, 20.0f}, {200.0f, 100.0f}};

    /* ① align = 0x32：水平 = 终止边(2)、垂直 = 拉伸(3)。 */
    CHECK_EQ(XgStack_SetAlignment(layout, 0x32), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);
    /* LTR：终止边 = 右 ⇒ 子项右边缘贴容器右边缘（210 − 30）。 */
    CHECK_NEAR(boundsOf(child).origin.x, 180.0, 1e-3);

    /* RTL：终止边 = 左 ⇒ 子项左边缘贴容器左边缘（对齐编码本身不变）。 */
    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);
    CHECK_NEAR(boundsOf(child).origin.x, 10.0, 1e-3);

    /* ② align = 0x30：水平 = 起始边(0)、垂直 = 拉伸(3) ⇒ 另一侧也要翻。 */
    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_LTR), XG_OK);
    CHECK_EQ(XgStack_SetAlignment(layout, 0x30), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);
    /* LTR：起始边 = 左。 */
    CHECK_NEAR(boundsOf(child).origin.x, 10.0, 1e-3);

    /* RTL：起始边 = 右 ⇒ 子项右边缘贴容器右边缘。 */
    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);
    CHECK_NEAR(boundsOf(child).origin.x, 180.0, 1e-3);
}

/* ── 绝对定位 ──────────────────────────────────────────────────────────────── */

XG_TEST(Layout, AbsoluteChildSkipsFlowButKeepsIdentity) {
    const XgHandle container = fakeWidget();
    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();
    const XgHandle floating = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    CHECK_EQ(XgFlex_SetGap(layout, 5.0f), XG_OK);
    XgFlexItem a = {0.0f, 1.0f, 20.0f, 0, XG_FLEX_ALIGN_AUTO};
    XgFlexItem b = {0.0f, 1.0f, 30.0f, 1, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, first, &a), XG_OK);
    CHECK_EQ(XgFlex_SetItem(layout, second, &b), XG_OK);

    /* 绝对定位的子项有**自己的尺寸**（若它参与流式排列，会占掉 10 px）。
     * ⚠ 顺序：先 SetAbsolute（顺带把子项登记进本层状态表），再注入度量尺寸。 */
    XgRectF absolute = {{100.0f, 50.0f}, {10.0f, 10.0f}};
    CHECK_EQ(XgLayout_SetAbsolute(layout, floating, &absolute), XG_OK);
    setMeasuredSize(floating, 10.0f, 10.0f);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);

    /* 流式子项**相邻**（绝对定位子项不占位、不被 gap 影响）。 */
    CHECK_NEAR(boundsOf(first).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(first).size.width, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(second).origin.x, 35.0, 1e-3);
    CHECK_NEAR(boundsOf(second).size.width, 30.0, 1e-3);

    /* 绝对定位子项：矩形**逐位**取给定值（父坐标系）。 */
    CHECK_NEAR(boundsOf(floating).origin.x, 100.0, 1e-3);
    CHECK_NEAR(boundsOf(floating).origin.y, 50.0, 1e-3);
    CHECK_NEAR(boundsOf(floating).size.width, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(floating).size.height, 10.0, 1e-3);

    /* **仍是该布局的子项** ⇒ 可被 AskGeometry 读回、可被遍历。 */
    XgRectF read = {{0.0f, 0.0f}, {0.0f, 0.0f}};
    CHECK_EQ(XgLayout_AskGeometry(layout, floating, &read), XG_OK);
    CHECK_NEAR(read.origin.x, 100.0, 1e-3);
    CHECK_NEAR(read.origin.y, 50.0, 1e-3);

    /* 读回口与状态表逐位一致（同一份几何，没有第二套算法）。 */
    XgRectF asked = {{0.0f, 0.0f}, {0.0f, 0.0f}};
    CHECK_EQ(XgLayout_AskAbsolute(layout, floating, &asked), XG_OK);
    CHECK_NEAR(asked.origin.x, 100.0, 1e-3);
    CHECK_NEAR(asked.size.width, 10.0, 1e-3);
}

XG_TEST(Layout, AbsoluteAskClearContracts) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);

    /* 负例：不是绝对定位的子项 ⇒ XG_NOT_FOUND，且**失败不写出参**。 */
    XgRectF asked = {{-1.0f, -1.0f}, {-1.0f, -1.0f}};
    CHECK_EQ(XgLayout_AskAbsolute(layout, child, &asked), XG_NOT_FOUND);
    CHECK_NEAR(asked.origin.x, -1.0, 1e-6);
    CHECK_NEAR(asked.size.width, -1.0, 1e-6);

    /* 负例：本来就不是绝对定位 ⇒ 清除也返回 XG_NOT_FOUND。 */
    CHECK_EQ(XgLayout_ClearAbsolute(layout, child), XG_NOT_FOUND);

    /* 负例：矩形为空 / 宽高为负 / 子项句柄为空 ⇒ XG_BAD_PARAM。 */
    XgRectF absolute = {{10.0f, 10.0f}, {20.0f, 20.0f}};
    CHECK_EQ(XgLayout_SetAbsolute(layout, child, nullptr), XG_BAD_PARAM);
    XgRectF negative = {{10.0f, 10.0f}, {-1.0f, 20.0f}};
    CHECK_EQ(XgLayout_SetAbsolute(layout, child, &negative), XG_BAD_PARAM);
    CHECK_EQ(XgLayout_SetAbsolute(layout, XG_HANDLE_NULL, &absolute), XG_BAD_PARAM);
    CHECK_EQ(XgLayout_AskAbsolute(layout, child, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgLayout_ClearAbsolute(layout, XG_HANDLE_NULL), XG_BAD_PARAM);

    /* 正例：设置 ⇒ 读回一致。 */
    CHECK_EQ(XgLayout_SetAbsolute(layout, child, &absolute), XG_OK);
    CHECK_EQ(XgLayout_AskAbsolute(layout, child, &asked), XG_OK);
    CHECK_NEAR(asked.origin.x, 10.0, 1e-6);
    CHECK_NEAR(asked.size.height, 20.0, 1e-6);

    /* 正例：清除 ⇒ 读回变成 XG_NOT_FOUND（状态确实变了）。 */
    CHECK_EQ(XgLayout_ClearAbsolute(layout, child), XG_OK);
    CHECK_EQ(XgLayout_AskAbsolute(layout, child, &asked), XG_NOT_FOUND);
    /* 负例：再清除 ⇒ XG_NOT_FOUND（不是"静默成功"）。 */
    CHECK_EQ(XgLayout_ClearAbsolute(layout, child), XG_NOT_FOUND);

    /* 负例：布局句柄非法 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_SetAbsolute(fakeWidget(), child, &absolute), XG_BAD_PARAM);
    CHECK_EQ(XgLayout_AskAbsolute(fakeWidget(), child, &asked), XG_BAD_PARAM);
    CHECK_EQ(XgLayout_ClearAbsolute(fakeWidget(), child), XG_BAD_PARAM);
}

XG_TEST(Layout, AbsoluteBeatsAnchor) {
    /* 优先级：绝对定位 > 锚定属性 > 流式排列（08 篇 §13.3.1）。 */
    AnchorFixture fx = makeAnchorFixture();
    XgAnchorItem spec = {XG_EDGE_START, XG_EDGE_START, 8.0f, 4.0f};
    CHECK_EQ(XgAnchor_SetItem(fx.layout, fx.child, &spec), XG_OK);
    XgRectF absolute = {{120.0f, 60.0f}, {40.0f, 15.0f}};
    CHECK_EQ(XgLayout_SetAbsolute(fx.layout, fx.child, &absolute), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);

    /* 绝对定位生效（锚定被压过）。 */
    CHECK_NEAR(boundsOf(fx.child).origin.x, 120.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.child).origin.y, 60.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.child).size.width, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.child).size.height, 15.0, 1e-3);
}

XG_TEST(Layout, ClearedAbsoluteChildReturnsToFlow) {
    const XgHandle container = fakeWidget();
    const XgHandle first = fakeWidget();
    const XgHandle floating = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    XgFlexItem a = {0.0f, 1.0f, 20.0f, 0, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, first, &a), XG_OK);
    XgRectF absolute = {{100.0f, 50.0f}, {10.0f, 10.0f}};
    CHECK_EQ(XgLayout_SetAbsolute(layout, floating, &absolute), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    CHECK_NEAR(boundsOf(floating).origin.x, 100.0, 1e-3);

    /* 清除绝对定位 ⇒ 该子项**回到流式排列**（不再被钉在给定矩形上）。 */
    CHECK_EQ(XgLayout_ClearAbsolute(layout, floating), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    CHECK(boundsOf(floating).origin.x != 100.0f);
}
