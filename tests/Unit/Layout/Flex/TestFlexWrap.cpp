/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestFlexWrap.cpp
 *  模块:   tests（单元测试） / layout（Flex 换行：折行行为）
 *  职责:   `XG_FLEX_WRAP_*` 的**行为**断言（折行点、主轴偏移、容器交叉尺寸增长）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件补上"属性写进去了 ≠ 生效了"的缺口**：`XgFlex_SetWrap` 一直返回
 *      XG_OK，但求解器**从不读** `wrap`（旧实现只有 setter 与存储）⇒ 设成
 *      `XG_FLEX_WRAP` 与设成 `XG_FLEX_WRAP_NONE` 的行为**完全一样**。本文件
 *      断言的是**几何量**（主轴偏移 / 交叉轴偏移 / 尺寸 / 容器首选交叉尺寸），
 *      不是"调用成功"——后者恒真，测了等于没测。
 *
 *      **对照组在同一条用例里**：同一个夹具先用 `XG_FLEX_WRAP` 摆一次、再用
 *      `XG_FLEX_WRAP_NONE` 摆一次 ⇒ 断言两者的几何量**不同** ⇒ "折行真的发生
 *      了"与"不折行"互为反证，任一侧失效都会判红。
 *
 *      **几何断言走白盒**：公共头里没有"读回子控件矩形"的出口（契约缺口已报交
 *      付报告），故直接读层内私有头 `Layout/Internal/LayoutStore.h` 的状态表
 *      （与 tests/Unit/Layout 同款做法）。**子项尺寸用"已度量的首选尺寸"注入**
 *      （白盒）：L6 没有内容尺寸入口（08 篇 §13.4）⇒ 叶子控件默认 0 尺寸。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、layout/internal/layoutstore（白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（Flex 换行落地：折行行为断言 ＋ 对照组）
 *      2026-10-24  rev2  补 **P1 回归用例**（无界度量 + 确定宽度布置 ⇒ 容器
 *                       度量盒装得下实际内容）：旧行为（度量盒停在 20 高、
 *                       内容跨 40 高）⇒ 判红
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Unit/Layout/LayoutFixtures.h"

#include <math.h>

#include <vector>

#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"

#include "Layout/Internal/LayoutStore.h"

using xguitest::fakeWidget;

namespace {

/// 容器矩形（**父坐标系**；原点非零 ⇒ 同时验证坐标系一致性）。
const XgRectF kRowRect = {{10.0f, 20.0f}, {100.0f, 100.0f}};

/// 列主轴用的容器矩形（高度 40 ⇒ 折行点由**高度**决定）。
const XgRectF kColumnRect = {{10.0f, 20.0f}, {100.0f, 40.0f}};

/// 读回子控件的已布置矩形（白盒：公共头无布局内的读回口）。
XgRectF boundsOf(XgHandle widget) {
    xgui::layout::LayoutRegistry& reg = xgui::layout::layoutRegistry();
    auto it = reg.widgets.find(widget);
    if (it == reg.widgets.end()) {
        return XgRectF{{0.0f, 0.0f}, {0.0f, 0.0f}};
    }
    return it->second.bounds;
}

/// 读回控件的已度量尺寸（白盒：容器的"度量盒"＝ L6 记录的最近一次度量结果）。
XgMeasureResult measuredOf(XgHandle widget) {
    xgui::layout::LayoutRegistry& reg = xgui::layout::layoutRegistry();
    auto it = reg.widgets.find(widget);
    if (it == reg.widgets.end()) {
        return XgMeasureResult{0.0f, 0.0f, -1.0f};
    }
    return it->second.measured;
}

/// 子项已布置矩形的**高度跨度**（行主轴 ⇒ 交叉轴 = 垂直）。
float contentHeightSpan(const std::vector<XgHandle>& children) {
    float lo = 0.0f;
    float hi = 0.0f;
    for (size_t i = 0u; i < children.size(); ++i) {
        const XgRectF r = boundsOf(children[i]);
        const float top = r.origin.y;
        const float bottom = r.origin.y + r.size.height;
        if (i == 0u) {
            lo = top;
            hi = bottom;
        } else {
            if (top < lo) {
                lo = top;
            }
            if (bottom > hi) {
                hi = bottom;
            }
        }
    }
    return hi - lo;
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

/// 造一个 Flex 夹具。
///
/// @param[in] dir     主轴方向。
/// @param[in] bases   各子项的主轴基准尺寸（Flex 的 basis）。
/// @param[in] widths  各子项的**已度量宽度**（水平）。
/// @param[in] heights 各子项的**已度量高度**（垂直）。
/// @param[in] count   子项个数。
/// @return 夹具。
FlexFixture makeFlexFixture(XgFlexDirection dir, const float* bases, const float* widths,
                             const float* heights, size_t count) {
    FlexFixture fx;
    fx.container = fakeWidget();
    if (XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &fx.layout) != XG_OK) {
        return fx;
    }
    XgLayoutMgr_SetLayout(fx.container, fx.layout);
    XgFlex_SetDirection(fx.layout, dir);
    for (size_t i = 0u; i < count; ++i) {
        const XgHandle child = fakeWidget();
        /* order 在同父容器内唯一 ⇒ 用下标（0, 1, 2…）。 */
        XgFlexItem item = {0.0f, 0.0f, bases[i], static_cast<int32_t>(i),
                           XG_FLEX_ALIGN_AUTO};
        XgFlex_SetItem(fx.layout, child, &item);
        setMeasuredSize(child, widths[i], heights[i]);
        fx.children.push_back(child);
    }
    return fx;
}

/// 行主轴夹具：主轴尺寸 = basis，交叉轴（高度）= 20。
FlexFixture makeRowFixture(const float* bases, size_t count) {
    std::vector<float> widths(count);
    std::vector<float> heights(count);
    for (size_t i = 0u; i < count; ++i) {
        widths[i] = bases[i];
        heights[i] = 20.0f;
    }
    return makeFlexFixture(XG_FLEX_ROW, bases, widths.data(), heights.data(), count);
}

}  // namespace

/* ── 行主轴：溢出项落到第二行 ────────────────────────────────────────────── */

XG_TEST(Layout, FlexWrapMovesOverflowItemToSecondLine) {
    const float bases[3] = {60.0f, 60.0f, 30.0f};
    FlexFixture fx = makeRowFixture(bases, 3u);
    CHECK_EQ(XgFlex_SetWrap(fx.layout, XG_FLEX_WRAP), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kRowRect), XG_OK);

    /* 容器宽 100 ⇒ 行盒切分：第 1 行 = [60]（60 + 60 = 120 > 100 ⇒ 换行），
     * 第 2 行 = [60, 30]（90 ≤ 100 ⇒ 同行）。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.y, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[0]).size.width, 60.0, 1e-3);

    /* ★ **溢出项落到第二行**：主轴偏移归零（不是 60），交叉轴下移一行。 */
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.y, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).size.width, 60.0, 1e-3);

    /* 第二行的第二项：主轴偏移 = 行内第一项的宽度（60）。 */
    CHECK_NEAR(boundsOf(fx.children[2]).origin.x, 70.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).origin.y, 40.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).size.width, 30.0, 1e-3);
}

XG_TEST(Layout, FlexNoWrapKeepsOverflowOnSingleLine) {
    const float bases[3] = {60.0f, 60.0f, 30.0f};
    FlexFixture fx = makeRowFixture(bases, 3u);
    CHECK_EQ(XgFlex_SetWrap(fx.layout, XG_FLEX_WRAP_NONE), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kRowRect), XG_OK);

    /* 对照组：**不折行** ⇒ 三项同一行，主轴偏移依次累加（60 / 120）。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.y, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 70.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.y, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).origin.x, 130.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).origin.y, 20.0, 1e-3);
}

XG_TEST(Layout, FlexWrapDiffersFromNoWrapOnSameFixture) {
    const float bases[3] = {60.0f, 60.0f, 30.0f};
    FlexFixture fx = makeRowFixture(bases, 3u);

    /* 折行：溢出项的主轴偏移归零、交叉轴下移一行。 */
    CHECK_EQ(XgFlex_SetWrap(fx.layout, XG_FLEX_WRAP), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kRowRect), XG_OK);
    const XgRectF wrapped = boundsOf(fx.children[1]);

    /* 同一夹具换成不换行：溢出项回到第一行、主轴偏移累加。 */
    CHECK_EQ(XgFlex_SetWrap(fx.layout, XG_FLEX_WRAP_NONE), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kRowRect), XG_OK);
    const XgRectF plain = boundsOf(fx.children[1]);

    /* ★ 两者的几何量**必须不同**（"设置成功"不等于"生效"）。 */
    CHECK(fabsf(wrapped.origin.x - plain.origin.x) > 1e-3f);
    CHECK(fabsf(wrapped.origin.y - plain.origin.y) > 1e-3f);
    CHECK_NEAR(wrapped.origin.x, 10.0, 1e-3);
    CHECK_NEAR(plain.origin.x, 70.0, 1e-3);
}

/* ── 容器交叉轴尺寸随行数增长（度量阶段） ────────────────────────────────── */

XG_TEST(Layout, FlexWrapGrowsContainerCrossSize) {
    const float bases[3] = {60.0f, 60.0f, 30.0f};
    FlexFixture fx = makeRowFixture(bases, 3u);
    XgMeasureResult m = {0.0f, 0.0f, -1.0f};

    /* 对照组（不换行）：首选宽度 = Σ 子项（150），首选高度 = 最大子项高度（20）。 */
    CHECK_EQ(XgLayout_Measure(fx.layout, fx.container, 100.0f, -1.0f,
                               XG_MEASURE_PREFERRED, &m), XG_OK);
    CHECK_NEAR(m.width, 150.0, 1e-3);
    CHECK_NEAR(m.height, 20.0, 1e-3);

    /* 换行：两行 ⇒ 首选宽度 = **最宽的一行**（90），首选高度 = **各行之和**（40）
     * ⇒ 容器随行数增长（这正是"容器高度/宽度随之增长"的可观测形态）。 */
    CHECK_EQ(XgFlex_SetWrap(fx.layout, XG_FLEX_WRAP), XG_OK);
    CHECK_EQ(XgLayout_Measure(fx.layout, fx.container, 100.0f, -1.0f,
                               XG_MEASURE_PREFERRED, &m), XG_OK);
    CHECK_NEAR(m.width, 90.0, 1e-3);
    CHECK_NEAR(m.height, 40.0, 1e-3);
}

/* ── 列主轴：按容器**高度**折行 ──────────────────────────────────────────── */

XG_TEST(Layout, FlexColumnWrapBreaksByContainerHeight) {
    const float bases[2] = {30.0f, 30.0f};
    const float widths[2] = {20.0f, 20.0f};
    const float heights[2] = {30.0f, 30.0f};
    FlexFixture fx = makeFlexFixture(XG_FLEX_COLUMN, bases, widths, heights, 2u);
    CHECK_EQ(XgFlex_SetWrap(fx.layout, XG_FLEX_WRAP), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kColumnRect), XG_OK);

    /* 容器高 40 ⇒ 30 + 30 = 60 > 40 ⇒ 折行：第 2 项落到第二行。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.y, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[0]).size.height, 30.0, 1e-3);
    /* 第二行：主轴（垂直）偏移归零，交叉轴（水平）右移一行的交叉尺寸（20）。 */
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 30.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.y, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).size.height, 30.0, 1e-3);

    /* 对照组（不换行）：第 2 项在第 1 项**下方**（主轴偏移累加到 50）。 */
    CHECK_EQ(XgFlex_SetWrap(fx.layout, XG_FLEX_WRAP_NONE), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kColumnRect), XG_OK);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.y, 50.0, 1e-3);
}

/* ── 反向换行：行盒从交叉轴止边起排 ──────────────────────────────────────── */

XG_TEST(Layout, FlexWrapReverseStacksLinesFromCrossEnd) {
    const float bases[3] = {60.0f, 60.0f, 30.0f};
    FlexFixture fx = makeRowFixture(bases, 3u);
    CHECK_EQ(XgFlex_SetWrap(fx.layout, XG_FLEX_WRAP_REVERSE), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kRowRect), XG_OK);

    /* 反向换行：**首行贴交叉轴止边**（容器上沿 20 + 高 100 = 120 ⇒ 首行起点
     * 120 − 20 = 100），第二行在其**上方**（80）。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.y, 100.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.y, 80.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.x, 10.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).origin.y, 80.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).origin.x, 70.0, 1e-3);
}

/* ── RTL：折行点未定义 ⇒ 换行**不生效**（未闭合项） ───────────────────────── */

XG_TEST(Layout, FlexWrapNotAppliedInRtlUntilFoldPointDefined) {
    const float bases[3] = {60.0f, 60.0f, 30.0f};
    FlexFixture fx = makeRowFixture(bases, 3u);
    CHECK_EQ(XgFlex_SetWrap(fx.layout, XG_FLEX_WRAP), XG_OK);
    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kRowRect), XG_OK);

    /* 08 篇 §13.3.2：「RTL 下的折行点未定义」⇒ 本实现**不自行定义**它 ⇒ RTL 下
     * **不折行**（三项仍在同一行）。⚠ 本用例**钉住当前状态**（未闭合项）：设计
     * 一旦定下 RTL 折行点，本用例与实现必须**同时**改。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.y, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.y, 20.0, 1e-3);
    CHECK_NEAR(boundsOf(fx.children[2]).origin.y, 20.0, 1e-3);
    /* 水平主轴仍按逻辑起边镜像（RTL ⇒ 首项贴右：10 + 100 − 60 = 50）。 */
    CHECK_NEAR(boundsOf(fx.children[0]).origin.x, 50.0, 1e-3);
}

/* ── 无界度量 + 确定宽度布置：容器度量盒必须装得下实际内容 ────────────────── */

XG_TEST(Layout, FlexWrapMeasureBoxContainsPlacedContent) {
    const float bases[3] = {60.0f, 60.0f, 30.0f};
    FlexFixture fx = makeRowFixture(bases, 3u);
    CHECK_EQ(XgFlex_SetWrap(fx.layout, XG_FLEX_WRAP), XG_OK);

    /* ① 无界度量（"最大内容"查询）：此刻**还不知道**容器会被赋多宽 ⇒ 容器
     * 自报 150 × 20（子项全在一行）。 */
    XgMeasureResult m = {0.0f, 0.0f, -1.0f};
    CHECK_EQ(XgLayout_Measure(fx.layout, fx.container, -1.0f, -1.0f,
                               XG_MEASURE_PREFERRED, &m), XG_OK);
    CHECK_NEAR(m.width, 150.0, 1e-3);
    CHECK_NEAR(m.height, 20.0, 1e-3);

    /* ② 确定宽度布置：容器 100 宽 ⇒ 折成两行（60 | 60+30）⇒ 内容跨 40 高。 */
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kRowRect), XG_OK);
    CHECK_NEAR(boundsOf(fx.children[1]).origin.y, 40.0, 1e-3);  /* 落到第二行 */
    const float contentCross = contentHeightSpan(fx.children);
    CHECK_NEAR(contentCross, 40.0, 1e-3);

    /* ③ ★ 容器**自报的度量盒**必须装得下实际内容：度量盒的交叉尺寸 ≥ 实际
     *    内容的交叉跨度。⚠ 本断言**能判红**：修回旧行为（度量盒停在 20 高、
     *    而内容跨 40 高 ⇒ 第二行溢出度量盒）即报红。 */
    const XgMeasureResult box = measuredOf(fx.container);
    CHECK(box.height >= contentCross - 1e-3f);
}
