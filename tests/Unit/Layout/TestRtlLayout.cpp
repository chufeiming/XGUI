/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestRtlLayout.cpp
 *  模块:   tests（单元测试） / layout（RTL 镜像与布局方向）
 *  职责:   布局方向（LTR/RTL）与各管理器几何镜像的对称性不变量测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件的主判据是"对称性不变量"而不是逐点期望值**：同一组约束、同一批
 *      子项，在 LTR 与 RTL 下必须**互为镜像**（父坐标系内）
 *          rtl_x = 2·container.x + container.width − ltr_x − child.width
 *      写成**关系**而不是**数值**⇒ 子项宽度不等时不会把期望值写错（写死期望值
 *      是这一族测试最常见的缺陷来源）。子项尺寸**故意取不等**（20/33/47），
 *      否则镜像关系退化成"两边都一样宽"，判据失去鉴别力。
 *
 *      **镜像只发生在语义→几何的映射层**（08 篇 §8）：约束图里写的是**逻辑边**
 *      （START/END），方向翻转时约束本身不用重写。本文件用两条独立判据钉住这个
 *      结构纪律：① **映射层**（`resolveConstraint`）显式收方向参数且只有它收；
 *      ② **求解器内核**（`solveConstraintGraph`）的签名里**没有**方向 ⇒ 这条
 *      是**编译期**钉子（函数指针类型不匹配 ⇒ 编不过），比运行期断言更强。
 *
 *      **覆盖的镜像面**：Flex（row / row-reverse / column / column-reverse）、
 *      Grid（列序与跨列整组）、Stack（对齐起止边）、锚定（START/END/CENTER）、
 *      显式约束图（逻辑边）、绝对定位（**不**镜像 ⇒ 物理逃生口）。
 *      **未覆盖**（如实登记，见交付报告）：L7 控件的绘制镜像（图标、文字对齐、
 *      chevron 方向、滚动条位置）——本批只做 L6 ⇒ 端到端不可见。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、layout/internal/{layoutstore,solver,geometry}
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c W-RTL：布局方向与镜像对称性不变量）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "LayoutFixtures.h"

#include <cstdio>

#include <vector>

#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Layout/Anchor.h"
#include "XGUI/Layout/Constraint.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Grid.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Layout/Stack.h"

#include "Layout/Internal/Geometry.h"
#include "Layout/Internal/LayoutStore.h"
#include "Layout/Internal/Solver.h"

using xguitest::fakeWidget;

namespace {

/// 容器矩形（**父坐标系**；原点非零 ⇒ 同时验证坐标系一致性）。
const XgRectF kContainerRect = {{10.0f, 20.0f}, {200.0f, 100.0f}};

/// 容器水平方向的"镜像轴"（父坐标系；RTL 的 x 关于它对称）。
double mirrorAxisOf(const XgRectF& container) {
    return 2.0 * static_cast<double>(container.origin.x)
           + static_cast<double>(container.size.width);
}

/// 读回子控件的已布置矩形（白盒：公共头只有 AskGeometry，而它要求"已被布置"）。
///
/// @param[in] widget 子控件句柄。
/// @return 子控件矩形（未登记时返回零矩形）。
XgRectF boundsOf(XgHandle widget) {
    xgui::layout::LayoutRegistry& reg = xgui::layout::layoutRegistry();
    auto it = reg.widgets.find(widget);
    if (it == reg.widgets.end()) {
        return XgRectF{{0.0f, 0.0f}, {0.0f, 0.0f}};
    }
    return it->second.bounds;
}

/// 读回一组子控件的已布置矩形（白盒；与 children 同序）。
///
/// @param[in] children 子控件句柄序列。
/// @return 子控件矩形序列。
std::vector<XgRectF> boundsOfAll(const std::vector<XgHandle>& children) {
    std::vector<XgRectF> out;
    out.reserve(children.size());
    for (XgHandle child : children) {
        out.push_back(boundsOf(child));
    }
    return out;
}

/// 注入子控件的"已度量首选尺寸"（白盒；L6 没有内容尺寸入口，08 篇 §13.4）。
///
/// @param[in] widget 子控件句柄。
/// @param[in] width  首选宽度。
/// @param[in] height 首选高度。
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

/// 断言 LTR 与 RTL 的子项矩形**互为镜像**（对称性不变量：本文件的主判据）。
///
/// @param[in] ltr       LTR 下的子项矩形序列。
/// @param[in] rtl       RTL 下的子项矩形序列。
/// @param[in] container 容器矩形（父坐标系）。
/// @param[in] file      调用点文件（失败定位用）。
/// @param[in] line      调用点行号（失败定位用）。
/// @note **不写死期望值**：判据是**关系**（镜像）⇒ 子项宽度不等时依然成立。
/// @note 垂直轴**不随方向改变**（08 篇 §13.3.1 B5-2）⇒ y 与高必须逐位不变。
void checkMirrored(const std::vector<XgRectF>& ltr, const std::vector<XgRectF>& rtl,
                   const XgRectF& container, const char* file, int line) {
    if (ltr.size() != rtl.size()) {
        char buf[192];
        snprintf(buf, sizeof(buf), "镜像检查：子项数量不等（LTR=%zu, RTL=%zu）",
                 ltr.size(), rtl.size());
        xgtest::Fail(file, line, "ltr.size() == rtl.size()", buf);
        return;
    }
    const double axis = mirrorAxisOf(container);
    for (size_t i = 0u; i < ltr.size(); ++i) {
        char buf[192];
        snprintf(buf, sizeof(buf), "子项[%zu] 的 RTL 横坐标不是 LTR 的镜像", i);
        xgtest::CheckNear(static_cast<double>(rtl[i].origin.x),
                          axis - static_cast<double>(ltr[i].origin.x)
                              - static_cast<double>(ltr[i].size.width),
                          1e-3, file, line, buf);
        snprintf(buf, sizeof(buf), "子项[%zu] 的宽度在 RTL 下被改了", i);
        xgtest::CheckNear(static_cast<double>(rtl[i].size.width),
                          static_cast<double>(ltr[i].size.width), 1e-3, file, line, buf);
        snprintf(buf, sizeof(buf), "子项[%zu] 的高度在 RTL 下被改了", i);
        xgtest::CheckNear(static_cast<double>(rtl[i].size.height),
                          static_cast<double>(ltr[i].size.height), 1e-3, file, line, buf);
        snprintf(buf, sizeof(buf), "子项[%zu] 的纵坐标在 RTL 下被改了（垂直轴恒定）", i);
        xgtest::CheckNear(static_cast<double>(rtl[i].origin.y),
                          static_cast<double>(ltr[i].origin.y), 1e-3, file, line, buf);
    }
}

/// 调用点定位的镜像断言（把 __FILE__/__LINE__ 传进 helper ⇒ 失败定位到用例行）。
///
/// @param[in] ltr       LTR 下的子项矩形序列。
/// @param[in] rtl       RTL 下的子项矩形序列。
/// @param[in] container 容器矩形（父坐标系）。
#define CHECK_MIRRORED(ltr, rtl, container) \
    checkMirrored((ltr), (rtl), (container), __FILE__, __LINE__)

/// Flex 夹具：容器 + 若干子项（basis 逐个给定；grow / shrink 均为 0 ⇒ 不伸缩不压缩）。
struct FlexFixture {
    XgHandle              container = XG_HANDLE_NULL;
    std::vector<XgHandle> children;
    XgLayout              layout = XG_HANDLE_NULL;
};

/// 造 Flex 夹具（BOX_H / BOX_V 与 FLEX 同构，共用同一套属性入口）。
///
/// @param[in] kind   管理器种类。
/// @param[in] bases  子项的主轴基准尺寸（**逐个不等** ⇒ 镜像关系有鉴别力）。
/// @param[in] count  子项个数。
/// @param[in] gap    主轴间隙。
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
        XgFlexItem item = {0.0f, 0.0f, bases[i], static_cast<int32_t>(i),
                           XG_FLEX_ALIGN_AUTO};
        XgFlex_SetItem(fx.layout, child, &item);
        fx.children.push_back(child);
    }
    return fx;
}

}  // namespace

/* ── 布局方向：可查可设，默认 LTR ─────────────────────────────────────────── */

XG_TEST(RtlLayout, DirectionIsQueryableAndDefaultsToLtr) {
    const XgHandle container = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);

    /* 正例：从未设置过 ⇒ 默认 LTR（公共头 XgLayout_AskDirection 的契约）。 */
    XgLayoutDirection dir = XG_LAYOUT_DIRECTION_RTL;
    CHECK_EQ(XgLayout_AskDirection(layout, &dir), XG_OK);
    CHECK_EQ(static_cast<int32_t>(dir), static_cast<int32_t>(XG_LAYOUT_DIRECTION_LTR));

    /* 正例：设置后可读回。 */
    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_AskDirection(layout, &dir), XG_OK);
    CHECK_EQ(static_cast<int32_t>(dir), static_cast<int32_t>(XG_LAYOUT_DIRECTION_RTL));

    /* 负例：非法枚举值 ⇒ XG_BAD_PARAM，且**不改坏状态**（方向仍是 RTL）。 */
    CHECK_EQ(XgLayout_SetDirection(layout, xguitest::outOfRangeEnum<XgLayoutDirection>(42)),
             XG_BAD_PARAM);
    CHECK_EQ(XgLayout_AskDirection(layout, &dir), XG_OK);
    CHECK_EQ(static_cast<int32_t>(dir), static_cast<int32_t>(XG_LAYOUT_DIRECTION_RTL));

    /* 负例：出参为空 / 句柄非法 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_AskDirection(layout, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgLayout_SetDirection(fakeWidget(), XG_LAYOUT_DIRECTION_RTL), XG_BAD_PARAM);
}

/* ── 默认行为不变：默认 LTR ≡ 显式 LTR ────────────────────────────────────── */

XG_TEST(RtlLayout, DefaultLtrGeometryMatchesExplicitLtr) {
    /* 两个**完全同构**的夹具：一个从不设置方向，一个显式设 LTR
     * ⇒ 几何必须逐位相同（"默认 LTR ⇒ 既有行为逐位不变"）。 */
    const float bases[3] = {20.0f, 33.0f, 47.0f};
    FlexFixture implicit = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 3u, 7.0f);
    FlexFixture explicitLtr = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 3u, 7.0f);
    CHECK_EQ(XgLayout_SetDirection(explicitLtr.layout, XG_LAYOUT_DIRECTION_LTR), XG_OK);

    CHECK_EQ(XgLayout_Arrange(implicit.layout, implicit.container, &kContainerRect), XG_OK);
    CHECK_EQ(XgLayout_Arrange(explicitLtr.layout, explicitLtr.container, &kContainerRect),
             XG_OK);

    const std::vector<XgRectF> a = boundsOfAll(implicit.children);
    const std::vector<XgRectF> b = boundsOfAll(explicitLtr.children);
    CHECK_EQ(a.size(), b.size());
    for (size_t i = 0u; i < a.size() && i < b.size(); ++i) {
        CHECK_NEAR(a[i].origin.x, b[i].origin.x, 1e-6);
        CHECK_NEAR(a[i].origin.y, b[i].origin.y, 1e-6);
        CHECK_NEAR(a[i].size.width, b[i].size.width, 1e-6);
        CHECK_NEAR(a[i].size.height, b[i].size.height, 1e-6);
    }
}

/* ── Flex：主轴镜像（对称性不变量） ────────────────────────────────────────── */

XG_TEST(RtlLayout, FlexRowIsMirrorSymmetric) {
    /* 子项宽度**不等**（20/33/47）⇒ 镜像关系有鉴别力。 */
    const float bases[3] = {20.0f, 33.0f, 47.0f};
    FlexFixture fx = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 3u, 7.0f);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> ltr = boundsOfAll(fx.children);

    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> rtl = boundsOfAll(fx.children);

    /* ★ 主判据：LTR 与 RTL 互为镜像（关系断言，非写死数值）。 */
    CHECK_MIRRORED(ltr, rtl, kContainerRect);

    /* 具体值断言：RTL 下**首项贴容器右边缘**（行内排列从右到左）。 */
    const double containerRight = static_cast<double>(kContainerRect.origin.x)
                                  + static_cast<double>(kContainerRect.size.width);
    CHECK_NEAR(static_cast<double>(rtl[0].origin.x) + static_cast<double>(rtl[0].size.width),
               containerRight, 1e-3);
    /* 顺序真的反了（首项在最右、末项在最左）。 */
    CHECK(rtl[0].origin.x > rtl[1].origin.x);
    CHECK(rtl[1].origin.x > rtl[2].origin.x);
    /* 间隙数值不变，只是顺序反了。 */
    CHECK_NEAR(static_cast<double>(rtl[0].origin.x)
                   - (static_cast<double>(rtl[1].origin.x)
                      + static_cast<double>(rtl[1].size.width)),
               7.0, 1e-3);
}

/* ── Flex：反向主轴的映射规则（可预测） ───────────────────────────────────── */

XG_TEST(RtlLayout, FlexRowReverseFollowsLogicalOrder) {
    /* ★ 规则（08 篇 §8 + §13.3.3 裁定 1）：
     *   **逻辑顺序** = 沿**逻辑主轴**、从**逻辑起边**排布的顺序；
     *   `ROW` = 登记顺序，`ROW_REVERSE` = 登记顺序的**逆序**；
     *   **逻辑起边**在 LTR 是左、在 RTL 是右。
     *   ⇒ 逻辑首项（ROW ⇒ 登记第 0 项；ROW_REVERSE ⇒ 登记**末**项）
     *     永远贴着**逻辑起边**。 */
    const float bases[3] = {20.0f, 33.0f, 47.0f};

    /* LTR + ROW_REVERSE：逻辑首项 = 登记末项 ⇒ 贴**左**。 */
    FlexFixture ltr = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 3u, 0.0f);
    CHECK_EQ(XgFlex_SetDirection(ltr.layout, XG_FLEX_ROW_REVERSE), XG_OK);
    CHECK_EQ(XgLayout_Arrange(ltr.layout, ltr.container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> ltrRects = boundsOfAll(ltr.children);
    CHECK_NEAR(ltrRects[2].origin.x, kContainerRect.origin.x, 1e-3);

    /* RTL + ROW_REVERSE：同一份规格**不重写** ⇒ 逻辑首项改为贴**右**。 */
    FlexFixture rtl = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 3u, 0.0f);
    CHECK_EQ(XgFlex_SetDirection(rtl.layout, XG_FLEX_ROW_REVERSE), XG_OK);
    CHECK_EQ(XgLayout_SetDirection(rtl.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(rtl.layout, rtl.container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> rtlRects = boundsOfAll(rtl.children);
    CHECK_NEAR(rtlRects[2].origin.x + rtlRects[2].size.width,
               kContainerRect.origin.x + kContainerRect.size.width, 1e-3);

    /* ★ 反向主轴同样满足镜像不变量（"反向"与"镜像"可叠加且可预测）。 */
    CHECK_MIRRORED(ltrRects, rtlRects, kContainerRect);
}

XG_TEST(RtlLayout, FlexColumnReverseIsDirectionAgnostic) {
    /* 垂直主轴**不随方向改变**（08 篇 §13.3.1 B5-2）⇒ RTL + COLUMN_REVERSE
     * 与 LTR + COLUMN_REVERSE 的几何**逐位相同**（不是镜像，是恒等）。 */
    const float bases[2] = {20.0f, 33.0f};
    FlexFixture ltr = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 2u, 0.0f);
    CHECK_EQ(XgFlex_SetDirection(ltr.layout, XG_FLEX_COLUMN_REVERSE), XG_OK);
    CHECK_EQ(XgLayout_Arrange(ltr.layout, ltr.container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> ltrRects = boundsOfAll(ltr.children);

    FlexFixture rtl = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 2u, 0.0f);
    CHECK_EQ(XgFlex_SetDirection(rtl.layout, XG_FLEX_COLUMN_REVERSE), XG_OK);
    CHECK_EQ(XgLayout_SetDirection(rtl.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(rtl.layout, rtl.container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> rtlRects = boundsOfAll(rtl.children);

    CHECK_EQ(ltrRects.size(), rtlRects.size());
    for (size_t i = 0u; i < ltrRects.size() && i < rtlRects.size(); ++i) {
        CHECK_NEAR(rtlRects[i].origin.x, ltrRects[i].origin.x, 1e-6);
        CHECK_NEAR(rtlRects[i].origin.y, ltrRects[i].origin.y, 1e-6);
        CHECK_NEAR(rtlRects[i].size.width, ltrRects[i].size.width, 1e-6);
        CHECK_NEAR(rtlRects[i].size.height, ltrRects[i].size.height, 1e-6);
    }
}

/* ── Flex：交叉轴是水平轴时，对齐语义按逻辑边翻转 ────────────────────────── */

XG_TEST(RtlLayout, FlexColumnCrossAxisAlignmentIsLogical) {
    /* 垂直主轴 ⇒ 交叉轴是**水平轴** ⇒ 交叉轴的"起始边/终止边"是**逻辑边**
     * （08 篇 §13.3.3 裁定 2）：RTL 下 START = 右。 */
    const float bases[2] = {20.0f, 33.0f};  /* 垂直主轴的基准尺寸 = 高度 */
    FlexFixture fx = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 2u, 0.0f);
    CHECK_EQ(XgFlex_SetDirection(fx.layout, XG_FLEX_COLUMN), XG_OK);
    CHECK_EQ(XgFlex_SetAlign(fx.layout, XG_FLEX_ALIGN_START), XG_OK);
    for (XgHandle child : fx.children) {
        setMeasuredSize(child, 30.0f, 20.0f);  /* 交叉轴（宽）= 30 */
    }

    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> ltr = boundsOfAll(fx.children);
    /* LTR：交叉轴起始边 = 左 ⇒ 贴左。 */
    CHECK_NEAR(ltr[0].origin.x, kContainerRect.origin.x, 1e-3);

    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> rtl = boundsOfAll(fx.children);
    /* RTL：交叉轴起始边 = 右 ⇒ 贴右。 */
    CHECK_NEAR(rtl[0].origin.x + rtl[0].size.width,
               kContainerRect.origin.x + kContainerRect.size.width, 1e-3);

    /* 交叉轴的对齐翻转同样满足镜像不变量。 */
    CHECK_MIRRORED(ltr, rtl, kContainerRect);
}

/* ── Grid：列序在 RTL 下从右往左 ──────────────────────────────────────────── */

XG_TEST(RtlLayout, GridColumnsMirrorFromRight) {
    const XgHandle container = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_GRID, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    CHECK_EQ(XgGrid_SetColumnCount(layout, 2), XG_OK);
    CHECK_EQ(XgGrid_SetRowCount(layout, 1), XG_OK);
    CHECK_EQ(XgGrid_SetGap(layout, 8.0f, 4.0f), XG_OK);
    /* 列宽**不等**（40/60）⇒ 镜像关系有鉴别力。 */
    XgGridTrack col0 = {0.0f, 40.0f, 0.0f};
    XgGridTrack col1 = {0.0f, 60.0f, 0.0f};
    XgGridTrack row0 = {0.0f, 30.0f, 0.0f};
    CHECK_EQ(XgGrid_SetColumnTrack(layout, 0, &col0), XG_OK);
    CHECK_EQ(XgGrid_SetColumnTrack(layout, 1, &col1), XG_OK);
    CHECK_EQ(XgGrid_SetRowTrack(layout, 0, &row0), XG_OK);

    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();
    /* XgGridSpan 的字段序是 (row, col, rowSpan, colSpan)。 */
    XgGridSpan span = {0, 0, 1, 1};
    CHECK_EQ(XgGrid_Attach(layout, first, &span), XG_OK);
    span = {0, 1, 1, 1};
    CHECK_EQ(XgGrid_Attach(layout, second, &span), XG_OK);

    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> ltr = boundsOfAll({first, second});

    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> rtl = boundsOfAll({first, second});

    /* ★ 镜像不变量（含列宽不等 ⇒ 不会被"两边一样宽"蒙混过去）。 */
    CHECK_MIRRORED(ltr, rtl, kContainerRect);

    /* 具体值断言：RTL 下**第 0 列贴容器右边缘**、列序从右往左。 */
    CHECK_NEAR(rtl[0].origin.x + rtl[0].size.width,
               kContainerRect.origin.x + kContainerRect.size.width, 1e-3);
    CHECK(rtl[0].origin.x > rtl[1].origin.x);
    /* 行轨道**不随方向改变**。 */
    CHECK_NEAR(rtl[0].origin.y, ltr[0].origin.y, 1e-3);
    CHECK_NEAR(rtl[0].size.height, ltr[0].size.height, 1e-3);
}

/* ── Stack：起止边按逻辑方向解释 ──────────────────────────────────────────── */

XG_TEST(RtlLayout, StackStartAlignmentHugsRightUnderRtl) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_STACK, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    /* 对齐编码：低 4 位 = 水平（0 = 起始边）、高 4 位 = 垂直（0 = 起始边）。 */
    CHECK_EQ(XgStack_SetAlignment(layout, 0), XG_OK);
    /* Stack 的子项来自绑定容器的约束图（公共头没有登记子项的入口）。
     * ⚠ 这里只约束**垂直轴**：水平位置交给 Stack 的对齐语义（否则显式约束会
     *   抢先定位，测的就不是对齐而是约束了）。 */
    XgConstraint c = xguitest::parentConstraint(child, XG_AXIS_V, XG_EDGE_START,
                                                XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                                                XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    setMeasuredSize(child, 30.0f, 20.0f);

    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> ltr = boundsOfAll({child});
    /* LTR：起始边 = 左 ⇒ 贴左。 */
    CHECK_NEAR(ltr[0].origin.x, kContainerRect.origin.x, 1e-3);

    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> rtl = boundsOfAll({child});
    /* RTL：起始边 = 右 ⇒ 贴右。 */
    CHECK_NEAR(rtl[0].origin.x + rtl[0].size.width,
               kContainerRect.origin.x + kContainerRect.size.width, 1e-3);

    CHECK_MIRRORED(ltr, rtl, kContainerRect);
}

/* ── 锚定：同一份规格在 RTL 下只改解释、不改写法 ─────────────────────────── */

XG_TEST(RtlLayout, AnchorStartHugsRightUnderRtl) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_ANCHOR, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    XgAnchorItem spec = {XG_EDGE_START, XG_EDGE_START, 8.0f, 4.0f};
    CHECK_EQ(XgAnchor_SetItem(layout, child, &spec), XG_OK);
    setMeasuredSize(child, 30.0f, 20.0f);

    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> ltr = boundsOfAll({child});
    /* LTR：逻辑起 = 左 ⇒ 左边缘 = 容器左边缘 + 8。 */
    CHECK_NEAR(ltr[0].origin.x, kContainerRect.origin.x + 8.0f, 1e-3);

    /* ★ 同一份规格**不重写**（属性表里的字节没变）⇒ 只改解释。 */
    XgAnchorItem asked = {XG_EDGE_END, XG_EDGE_END, 0.0f, 0.0f};
    CHECK_EQ(XgAnchor_AskItem(layout, child, &asked), XG_OK);
    CHECK_EQ(static_cast<int32_t>(asked.h), static_cast<int32_t>(XG_EDGE_START));
    CHECK_EQ(static_cast<int32_t>(asked.v), static_cast<int32_t>(XG_EDGE_START));
    CHECK_NEAR(asked.offsetH, 8.0, 1e-6);
    CHECK_NEAR(asked.offsetV, 4.0, 1e-6);

    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> rtl = boundsOfAll({child});
    /* RTL：逻辑起 = 右 ⇒ 右边缘 = 容器右边缘 − 8。 */
    CHECK_NEAR(rtl[0].origin.x + rtl[0].size.width,
               kContainerRect.origin.x + kContainerRect.size.width - 8.0f, 1e-3);
    /* 垂直轴不受影响。 */
    CHECK_NEAR(rtl[0].origin.y, ltr[0].origin.y, 1e-3);

    CHECK_MIRRORED(ltr, rtl, kContainerRect);
}

/* ── 显式约束图：逻辑边在 RTL 下镜像 ────────────────────────────────────── */

XG_TEST(RtlLayout, ExplicitConstraintGraphMirrors) {
    /* 约束图里写的是**逻辑边**（START）⇒ 方向翻转时**约束本身不用重写**，
     * 只有"起止"的物理解释翻转（08 篇 §8）。 */
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK_EQ(XgLayoutMgr_SetLayout(container, layout), XG_OK);
    setMeasuredSize(child, 30.0f, 20.0f);

    XgConstraint c = xguitest::parentConstraint(child, XG_AXIS_H, XG_EDGE_START,
                                                XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                                                XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> ltr = boundsOfAll({child});
    /* LTR：START(child) == START(container) ⇒ 子项左边缘 = 容器左边缘。 */
    CHECK_NEAR(ltr[0].origin.x, kContainerRect.origin.x, 1e-3);

    /* ★ 约束**字节未变**（切方向不改写约束图）。 */
    XgConstraint asked = {};
    int32_t count = 0;
    CHECK_EQ(XgConstraint_Ask(container, &asked, 1, &count), XG_OK);
    CHECK_EQ(count, 1);
    CHECK_EQ(static_cast<int32_t>(asked.fromEdge), static_cast<int32_t>(XG_EDGE_START));
    CHECK_EQ(static_cast<int32_t>(asked.toEdge), static_cast<int32_t>(XG_EDGE_START));

    CHECK_EQ(XgLayout_SetDirection(layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(layout, container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> rtl = boundsOfAll({child});
    /* RTL：START = 右 ⇒ 子项右边缘 = 容器右边缘。 */
    CHECK_NEAR(rtl[0].origin.x + rtl[0].size.width,
               kContainerRect.origin.x + kContainerRect.size.width, 1e-3);

    CHECK_MIRRORED(ltr, rtl, kContainerRect);
}

/* ── 绝对定位是物理逃生口（不镜像） ───────────────────────────────────────── */

XG_TEST(RtlLayout, AbsoluteChildIsNotMirrored) {
    /* 同一个容器里既有流式子项又有绝对定位子项 ⇒ RTL 下：
     * 流式子项**镜像**，绝对定位子项**逐位不动**（08 篇 §13.3.2 裁定 3）。 */
    const float bases[2] = {20.0f, 33.0f};
    FlexFixture fx = makeFlexFixture(XG_LAYOUT_KIND_FLEX, bases, 2u, 5.0f);
    const XgHandle floating = fakeWidget();
    XgRectF absolute = {{100.0f, 50.0f}, {10.0f, 10.0f}};
    CHECK_EQ(XgLayout_SetAbsolute(fx.layout, floating, &absolute), XG_OK);
    setMeasuredSize(floating, 10.0f, 10.0f);

    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> ltr = boundsOfAll(fx.children);

    CHECK_EQ(XgLayout_SetDirection(fx.layout, XG_LAYOUT_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLayout_Arrange(fx.layout, fx.container, &kContainerRect), XG_OK);
    const std::vector<XgRectF> rtl = boundsOfAll(fx.children);

    /* 流式子项仍然满足镜像不变量。 */
    CHECK_MIRRORED(ltr, rtl, kContainerRect);

    /* 绝对定位子项**逐位不动**（矩形是物理坐标）。 */
    const XgRectF abs = boundsOf(floating);
    CHECK_NEAR(abs.origin.x, 100.0, 1e-6);
    CHECK_NEAR(abs.origin.y, 50.0, 1e-6);
    CHECK_NEAR(abs.size.width, 10.0, 1e-6);
    CHECK_NEAR(abs.size.height, 10.0, 1e-6);
}

/* ── 结构纪律：镜像只发生在语义→几何的映射层 ─────────────────────────────── */

XG_TEST(RtlLayout, SolverKernelTakesNoDirection) {
    /* ★ **编译期钉子**：把求解器的签名写成"**不含方向**"的函数指针类型 ⇒
     *   任何人把方向参数加回 `solveConstraintGraph`，本文件就**编不过**
     *   （比运行期断言更强：它钉的是结构，不是某次运行的结果）。 */
    using SolverFn = XgStatus (*)(const std::vector<xgui::layout::ResolvedConstraint>&,
                                  const std::vector<xgui::layout::SolveNode>&,
                                  xgui::layout::SolveResult&);
    SolverFn solver = &xgui::layout::solveConstraintGraph;

    /* 映射层**显式**收方向 ⇒ 方向解释只有一个落点。 */
    using ResolveFn = xgui::layout::ResolvedConstraint (*)(const XgConstraint&, float, float,
                                                          float, float, bool);
    ResolveFn resolver = &xgui::layout::resolveConstraint;

    /* 运行期：真调一次求解器（空节点表 ⇒ XG_BAD_PARAM），证明这条路径是活的，
     * 而不是一个"取到地址就当通过"的恒真断言。 */
    xgui::layout::SolveResult result;
    std::vector<xgui::layout::ResolvedConstraint> noConstraints;
    std::vector<xgui::layout::SolveNode> noNodes;
    CHECK_EQ(solver(noConstraints, noNodes, result), XG_BAD_PARAM);

    /* 运行期：映射层对**同一条逻辑约束**在两个方向下给出**不同**的物理偏移
     * （这正是"镜像发生在映射层"的直接证据）。 */
    XgConstraint c = xguitest::parentConstraint(XG_HANDLE_NULL, XG_AXIS_H, XG_EDGE_START,
                                                XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                                                XG_CONSTRAINT_FLAG_SOLVE);
    const xgui::layout::ResolvedConstraint ltr = resolver(c, 30.0f, 200.0f, 0.0f, 0.0f, false);
    const xgui::layout::ResolvedConstraint rtl = resolver(c, 30.0f, 200.0f, 0.0f, 0.0f, true);
    CHECK_NEAR(ltr.offFrom, 0.0, 1e-6);    /* LTR：START = 左 ⇒ 偏移 0 */
    CHECK_NEAR(rtl.offFrom, 30.0, 1e-6);   /* RTL：START = 右 ⇒ 偏移 = 尺寸 */
    CHECK_NEAR(ltr.offTo, 0.0, 1e-6);
    CHECK_NEAR(rtl.offTo, 200.0, 1e-6);
}

XG_TEST(RtlLayout, SolverConsumesResolvedOffsetsVerbatim) {
    /* ★ 求解器内核**只认已解析的偏移**：同一份节点表下，喂 LTR 解析结果与
     *   喂 RTL 解析结果，得到**镜像**的两个位置 ⇒ 镜像的成因**全部**在映射层
     *   （求解器对方向无感）。 */
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();

    std::vector<xgui::layout::SolveNode> nodes;
    xgui::layout::SolveNode anchor;
    anchor.widget = container;
    anchor.anchored = true;
    anchor.anchorH = kContainerRect.origin.x;
    anchor.anchorV = kContainerRect.origin.y;
    anchor.sizeH = kContainerRect.size.width;
    anchor.sizeV = kContainerRect.size.height;
    nodes.push_back(anchor);
    xgui::layout::SolveNode kid;
    kid.widget = child;
    kid.sizeH = 30.0f;
    kid.sizeV = 20.0f;
    nodes.push_back(kid);

    XgConstraint c = xguitest::parentConstraint(child, XG_AXIS_H, XG_EDGE_START,
                                                XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                                                XG_CONSTRAINT_FLAG_SOLVE);

    xgui::layout::SolveResult ltrResult;
    std::vector<xgui::layout::ResolvedConstraint> ltrConstraints;
    ltrConstraints.push_back(
        xgui::layout::resolveConstraint(c, 30.0f, 200.0f, 0.0f, 0.0f, false));
    CHECK_EQ(xgui::layout::solveConstraintGraph(ltrConstraints, nodes, ltrResult), XG_OK);
    CHECK_EQ(ltrResult.posH.size(), nodes.size());
    CHECK_NEAR(ltrResult.posH[1], kContainerRect.origin.x, 1e-3);

    xgui::layout::SolveResult rtlResult;
    std::vector<xgui::layout::ResolvedConstraint> rtlConstraints;
    rtlConstraints.push_back(
        xgui::layout::resolveConstraint(c, 30.0f, 200.0f, 0.0f, 0.0f, true));
    CHECK_EQ(xgui::layout::solveConstraintGraph(rtlConstraints, nodes, rtlResult), XG_OK);
    CHECK_EQ(rtlResult.posH.size(), nodes.size());
    /* RTL：子项右边缘 = 容器右边缘 ⇒ 左边缘 = 210 − 30 = 180。 */
    CHECK_NEAR(static_cast<double>(rtlResult.posH[1]) + 30.0,
               kContainerRect.origin.x + kContainerRect.size.width, 1e-3);
    /* 两者互为镜像（同一份逻辑约束，只因解析方向不同而镜像）。 */
    CHECK_NEAR(static_cast<double>(rtlResult.posH[1]),
               mirrorAxisOf(kContainerRect) - static_cast<double>(ltrResult.posH[1]) - 30.0,
               1e-3);
}
