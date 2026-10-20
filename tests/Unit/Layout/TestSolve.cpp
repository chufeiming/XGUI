/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestSolve.cpp
 *  模块:   tests（单元测试） / layout（度量 / 布置 / 失效 / 求解 / 统计 / 转储）
 *  职责:   XgLayout_* 六个导出的单元测试（含限额、成环与互斥路径）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **成环与互斥都必须被"同形正例"反证**：同一个约束图，只把一条硬约束
 *      改成软约束（BREAKABLE）⇒ 互斥消失、退化为"1 条软约束未满足"；只删掉
 *      一条边 ⇒ 环消失。**若实现把两者都判红（或都判绿），这两对用例会立刻
 *      失败**——这正是负例非空转的证据。
 *
 *      **深度限额用真实的深树验证**：链式容器（每个容器的约束指向下一个容器）
 *      造出 1001 层 ⇒ XG_LAYOUT_DEPTH_LIMIT；同一条链造 100 层 ⇒ 正常返回。
 *      限额是"静默截断"与"如实报错"的分界线，必须可观测。
 *
 *      **度量缓存可观测**：同一 (控件, 可用宽高, 模式) 连续度量两次 ⇒ 第二次是
 *      缓存命中（cacheHitCount 递增）；失效后版本号变化 ⇒ 缓存失效并重测。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework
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

#include <string.h>

#include <string>
#include <vector>

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Constraint.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"

#include "Layout/Internal/LayoutStore.h"

using xguitest::fakeWidget;
using xguitest::parentConstraint;
using xguitest::siblingConstraint;

namespace {

/// 建一个 Flex 管理器并绑定到容器。
XgLayout makeFlex(XgHandle container) {
    XgLayout layout = XG_HANDLE_NULL;
    XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout);
    XgLayoutMgr_SetLayout(container, layout);
    return layout;
}

/// 取布局器的统计快照。
XgLayoutStats statsOf(XgLayout layout) {
    XgLayoutStats stats = {};
    XgLayout_AskStats(layout, &stats);
    return stats;
}

/// **逐位**比较两个浮点（"逐位相同"而非"数值接近"）。
///
/// @param[in] a 实参甲。
/// @param[in] b 实参乙。
/// @return true 表示位模式完全相同。
/// @note 布局几何是确定性的，"差不多"会掩盖真实的漂移 ⇒ 回读口必须逐位相等。
bool sameBits(float a, float b) {
    uint32_t bitsA = 0u;
    uint32_t bitsB = 0u;
    memcpy(&bitsA, &a, sizeof(bitsA));
    memcpy(&bitsB, &b, sizeof(bitsB));
    return bitsA == bitsB;
}

/// 断言两个矩形逐位相同。
void checkSameRect(const XgRectF& got, const XgRectF& expected) {
    CHECK(sameBits(got.origin.x, expected.origin.x));
    CHECK(sameBits(got.origin.y, expected.origin.y));
    CHECK(sameBits(got.size.width, expected.size.width));
    CHECK(sameBits(got.size.height, expected.size.height));
}

}  // namespace

XG_TEST(Layout, MeasureComputesFlexPreferred) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    const XgLayout layout = makeFlex(container);

    XgFlexItem item = {0.0f, 1.0f, 40.0f, 0, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, child, &item), XG_OK);

    XgMeasureResult result = {0.0f, 0.0f, 0.0f};
    CHECK_EQ(XgLayout_Measure(layout, container, 200.0f, 100.0f,
                               XG_MEASURE_PREFERRED, &result),
             XG_OK);
    /* 首选宽度 = 子项 basis 之和；高度 = 子项交叉尺寸的最大值（本层无内容尺寸 ⇒ 0）。 */
    CHECK_NEAR(result.width, 40.0, 1e-3);
    CHECK_NEAR(result.height, 0.0, 1e-3);

    /* 负例：出参为空 / 模式非法 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_Measure(layout, container, 200.0f, 100.0f,
                               XG_MEASURE_PREFERRED, nullptr),
             XG_BAD_PARAM);
    CHECK_EQ(XgLayout_Measure(layout, container, 200.0f, 100.0f,
                               xguitest::outOfRangeEnum<XgMeasureMode>(7), &result),
             XG_BAD_PARAM);

    /* 负例：控件句柄为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_Measure(layout, XG_HANDLE_NULL, 200.0f, 100.0f,
                               XG_MEASURE_PREFERRED, &result),
             XG_BAD_PARAM);
}

XG_TEST(Layout, MeasureCacheHitAndInvalidate) {
    const XgHandle container = fakeWidget();
    const XgLayout layout = makeFlex(container);
    XgMeasureResult result = {0.0f, 0.0f, 0.0f};

    CHECK_EQ(XgLayout_Measure(layout, container, 100.0f, 50.0f, XG_MEASURE_PREFERRED,
                               &result),
             XG_OK);
    const int64_t hitsBefore = statsOf(layout).cacheHitCount;
    const int64_t measuresBefore = statsOf(layout).measureCount;

    /* 同键再测一次 ⇒ 命中缓存（不重新度量）。 */
    CHECK_EQ(XgLayout_Measure(layout, container, 100.0f, 50.0f, XG_MEASURE_PREFERRED,
                               &result),
             XG_OK);
    CHECK_EQ(statsOf(layout).cacheHitCount, hitsBefore + 1);
    CHECK_EQ(statsOf(layout).measureCount, measuresBefore);

    /* 失效 ⇒ 度量版本号变化 ⇒ 缓存失配 ⇒ 重新度量。 */
    CHECK_EQ(XgLayout_Invalidate(layout, container), XG_OK);
    CHECK_EQ(XgLayout_Measure(layout, container, 100.0f, 50.0f, XG_MEASURE_PREFERRED,
                               &result),
             XG_OK);
    CHECK_EQ(statsOf(layout).measureCount, measuresBefore + 1);

    /* 负例：失效的句柄为空 ⇒ XG_BAD_PARAM；统计出参为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_Invalidate(layout, XG_HANDLE_NULL), XG_BAD_PARAM);
    CHECK_EQ(XgLayout_AskStats(layout, nullptr), XG_BAD_PARAM);
}

XG_TEST(Layout, ArrangeRejectsBadParams) {
    const XgHandle container = fakeWidget();
    const XgLayout layout = makeFlex(container);
    XgRectF rect = {{0.0f, 0.0f}, {10.0f, 10.0f}};

    /* 负例：矩形为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_Arrange(layout, container, nullptr), XG_BAD_PARAM);
    /* 负例：控件句柄为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_Arrange(layout, XG_HANDLE_NULL, &rect), XG_BAD_PARAM);
    /* 负例：布局句柄非法 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_Arrange(fakeWidget(), container, &rect), XG_BAD_PARAM);

    /* 同形正例：合法参数 ⇒ 成功且布置计数递增。 */
    const int64_t before = statsOf(layout).arrangeCount;
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);
    CHECK_EQ(statsOf(layout).arrangeCount, before + 1);
}

XG_TEST(Layout, SolveDetectsCycle) {
    const XgHandle container = fakeWidget();
    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();
    const XgLayout layout = makeFlex(container);

    /* 两个孩子都挂在容器下（约束图口径）。 */
    XgConstraint c = parentConstraint(first, XG_AXIS_H, XG_EDGE_START,
                                      XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                                      XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    c = parentConstraint(second, XG_AXIS_H, XG_EDGE_START, XG_CONSTRAINT_EQUAL, 0.0f,
                         1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    /* 制造环：first 依赖 second 且 second 依赖 first。 */
    c = siblingConstraint(first, second, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START,
                          XG_CONSTRAINT_EQUAL, 0.0f, 1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    c = siblingConstraint(second, first, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START,
                          XG_CONSTRAINT_EQUAL, 0.0f, 1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    int32_t unsatisfied = -1;
    CHECK_EQ(XgLayout_Solve(layout, container, &unsatisfied), XG_LAYOUT_CYCLE);

    /* 同形正例：删掉环上的一条边 ⇒ 无环 ⇒ 求解成功。 */
    CHECK_EQ(XgConstraint_Remove(container, &c), XG_OK);
    unsatisfied = -1;
    CHECK_EQ(XgLayout_Solve(layout, container, &unsatisfied), XG_OK);
    CHECK_EQ(unsatisfied, 0);
}

XG_TEST(Layout, SolveDetectsInfeasible) {
    const XgHandle container = fakeWidget();
    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();
    const XgLayout layout = makeFlex(container);

    XgConstraint c = parentConstraint(first, XG_AXIS_H, XG_EDGE_START,
                                      XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                                      XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    c = parentConstraint(second, XG_AXIS_H, XG_EDGE_START, XG_CONSTRAINT_EQUAL, 0.0f,
                         1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    /* 两条硬约束给 first 的位置两个不同的值 ⇒ 互斥。 */
    c = siblingConstraint(first, second, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START,
                          XG_CONSTRAINT_EQUAL, 0.0f, 1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    XgConstraint conflict = siblingConstraint(first, second, XG_AXIS_H, XG_EDGE_START,
                                              XG_EDGE_START, XG_CONSTRAINT_ADD, 10.0f,
                                              1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &conflict), XG_OK);

    int32_t unsatisfied = -1;
    CHECK_EQ(XgLayout_Solve(layout, container, &unsatisfied), XG_LAYOUT_INFEASIBLE);

    /* 同形正例：把冲突那条降为软约束 ⇒ 不再互斥，退化为"1 条软约束未满足"。 */
    XgConstraint soft = conflict;
    soft.strength = 0.5f;
    soft.flags = XG_CONSTRAINT_FLAG_SOLVE | XG_CONSTRAINT_FLAG_BREAKABLE;
    CHECK_EQ(XgConstraint_Remove(container, &conflict), XG_OK);
    CHECK_EQ(XgConstraint_Add(container, &soft), XG_OK);
    unsatisfied = -1;
    CHECK_EQ(XgLayout_Solve(layout, container, &unsatisfied), XG_OK);
    CHECK_EQ(unsatisfied, 1);
}

XG_TEST(Layout, SolveRejectsBadParams) {
    const XgHandle container = fakeWidget();
    const XgLayout layout = makeFlex(container);
    int32_t unsatisfied = -1;

    /* 负例：容器句柄为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_Solve(layout, XG_HANDLE_NULL, &unsatisfied), XG_BAD_PARAM);
    /* 负例：布局句柄非法 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_Solve(fakeWidget(), container, &unsatisfied), XG_BAD_PARAM);

    /* 同形正例：outUnsatisfied 可空（契约明说"可空"）。 */
    CHECK_EQ(XgLayout_Solve(layout, container, nullptr), XG_OK);
}

XG_TEST(Layout, DumpTwoStage) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    const XgLayout layout = makeFlex(container);
    XgConstraint c = parentConstraint(child, XG_AXIS_H, XG_EDGE_START,
                                      XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                                      XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    /* 两段式：只取长度。 */
    int32_t bytes = 0;
    CHECK_EQ(XgLayout_Dump(layout, container, nullptr, 0, &bytes), XG_OK);
    CHECK(bytes > 0);

    /* 负例：容量不足 ⇒ XG_OVERFLOW，且已写入需求数。 */
    char small[8];
    int32_t needed = 0;
    CHECK_EQ(XgLayout_Dump(layout, container, small, 4, &needed), XG_OVERFLOW);
    CHECK_EQ(needed, bytes);

    /* 同形正例：容量恰好 ⇒ 成功且内容可读（UTF-8 文本，含布局种类与约束）。 */
    std::vector<char> buffer(static_cast<size_t>(bytes) + 1u, '\0');
    int32_t written = 0;
    CHECK_EQ(XgLayout_Dump(layout, container, buffer.data(),
                            static_cast<int32_t>(buffer.size()), &written),
             XG_OK);
    CHECK_EQ(written, bytes);
    const std::string text(buffer.data(), static_cast<size_t>(bytes));
    CHECK(text.find("layout kind=") != std::string::npos);
    CHECK(text.find("constraint from=") != std::string::npos);

    /* 负例：容器句柄为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_Dump(layout, XG_HANDLE_NULL, nullptr, 0, &bytes), XG_BAD_PARAM);
}

XG_TEST(Layout, AskGeometryMatchesArrangeBitwise) {
    const XgHandle container = fakeWidget();
    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();
    const XgLayout layout = makeFlex(container);

    XgFlexItem a = {0.0f, 1.0f, 20.0f, 0, XG_FLEX_ALIGN_AUTO};
    XgFlexItem b = {0.0f, 1.0f, 30.0f, 1, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, first, &a), XG_OK);
    CHECK_EQ(XgFlex_SetItem(layout, second, &b), XG_OK);
    CHECK_EQ(XgFlex_SetGap(layout, 5.0f), XG_OK);

    /* 负例：尚未布置 ⇒ 没有几何可回读 ⇒ XG_NOT_FOUND。 */
    XgRectF got = {{-1.0f, -1.0f}, {-1.0f, -1.0f}};
    CHECK_EQ(XgLayout_AskGeometry(layout, first, &got), XG_NOT_FOUND);

    const XgRectF rect = {{0.0f, 0.0f}, {100.0f, 50.0f}};
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);

    /* 正例：回读的矩形与 Arrange 写入的**逐位相同**（同一份期望值断言两者）。 */
    const XgRectF expectedFirst = {{0.0f, 0.0f}, {20.0f, 50.0f}};
    const XgRectF expectedSecond = {{25.0f, 0.0f}, {30.0f, 50.0f}};
    XgRectF readFirst = {{0.0f, 0.0f}, {0.0f, 0.0f}};
    XgRectF readSecond = {{0.0f, 0.0f}, {0.0f, 0.0f}};
    CHECK_EQ(XgLayout_AskGeometry(layout, first, &readFirst), XG_OK);
    CHECK_EQ(XgLayout_AskGeometry(layout, second, &readSecond), XG_OK);
    checkSameRect(readFirst, expectedFirst);
    checkSameRect(readSecond, expectedSecond);

    /* 一致性的另一面：回读值与层内状态表里 Arrange 写入的那份**逐位相同**
     * （证明回读口没有自造第二套几何算法）。 */
    xgui::layout::LayoutRegistry& reg = xgui::layout::layoutRegistry();
    auto it = reg.widgets.find(first);
    CHECK(it != reg.widgets.end());
    if (it != reg.widgets.end()) {
        checkSameRect(readFirst, it->second.bounds);
    }
}

XG_TEST(Layout, AskGeometryRejectsBadParams) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    const XgLayout layout = makeFlex(container);
    XgFlexItem item = {0.0f, 1.0f, 10.0f, 0, XG_FLEX_ALIGN_AUTO};
    CHECK_EQ(XgFlex_SetItem(layout, child, &item), XG_OK);

    XgRectF got = {{0.0f, 0.0f}, {0.0f, 0.0f}};
    /* 负例：出参为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_AskGeometry(layout, child, nullptr), XG_BAD_PARAM);
    /* 负例：子项句柄为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_AskGeometry(layout, XG_HANDLE_NULL, &got), XG_BAD_PARAM);
    /* 负例：布局句柄非法（不是本层分区）⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayout_AskGeometry(fakeWidget(), child, &got), XG_BAD_PARAM);
    /* 负例：控件不是该布局的子项 ⇒ XG_NOT_FOUND。 */
    CHECK_EQ(XgLayout_AskGeometry(layout, fakeWidget(), &got), XG_NOT_FOUND);

    /* 同形正例：子项已布置 ⇒ 成功（上面的用例已覆盖逐位一致性）。 */
    const XgRectF rect = {{0.0f, 0.0f}, {50.0f, 20.0f}};
    CHECK_EQ(XgLayout_Arrange(layout, container, &rect), XG_OK);
    CHECK_EQ(XgLayout_AskGeometry(layout, child, &got), XG_OK);
    CHECK_NEAR(got.size.width, 10.0, 1e-6);
}

XG_TEST(Layout, DepthLimitOnDeepTree) {
    XgLayout layout = XG_HANDLE_NULL;
    XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout);

    /* 浅链（100 层）⇒ 正常返回（同一形状的合法值）。 */
    const XgHandle shallowRoot = fakeWidget();
    XgHandle cursor = shallowRoot;
    for (int32_t i = 0; i < 100; ++i) {
        const XgHandle next = fakeWidget();
        XgConstraint c = parentConstraint(next, XG_AXIS_H, XG_EDGE_START,
                                          XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                                          XG_CONSTRAINT_FLAG_SOLVE);
        CHECK_EQ(XgConstraint_Add(cursor, &c), XG_OK);
        cursor = next;
    }
    XgMeasureResult result = {0.0f, 0.0f, 0.0f};
    CHECK_EQ(XgLayout_Measure(layout, shallowRoot, 100.0f, 100.0f,
                               XG_MEASURE_PREFERRED, &result),
             XG_OK);

    /* 深链（超过 XG_LAYOUT_DEPTH_MAX）⇒ XG_LAYOUT_DEPTH_LIMIT（不静默截断）。 */
    const XgHandle deepRoot = fakeWidget();
    cursor = deepRoot;
    for (int32_t i = 0; i < XG_LAYOUT_DEPTH_MAX + 1; ++i) {
        const XgHandle next = fakeWidget();
        XgConstraint c = parentConstraint(next, XG_AXIS_H, XG_EDGE_START,
                                          XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                                          XG_CONSTRAINT_FLAG_SOLVE);
        CHECK_EQ(XgConstraint_Add(cursor, &c), XG_OK);
        cursor = next;
    }
    CHECK_EQ(XgLayout_Measure(layout, deepRoot, 100.0f, 100.0f, XG_MEASURE_PREFERRED,
                               &result),
             XG_LAYOUT_DEPTH_LIMIT);
}
