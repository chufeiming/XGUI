/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestLayoutE0Contract.cpp
 *  模块:   tests（单元测试） / layout（L6 的 E0 族失败契约钉子）
 *  职责:   L6 布局层 2 处 E0 失败契约的钉子用例（XgConstraint_Ask / XgLayout_Solve）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **每处三条判据，缺一条就可能恒真**：① 负例（失败 ⇒ 出参**逐字节**未变）
 *      ② 同形正例（同一入口的成功路径 ⇒ 出参确实被写成真实值）③ 量具自检（把
 *      "缺陷会写的值"写进副本 ⇒ 逐字节比对**必须报差异**）。
 *
 *      **哨兵值必须不等于缺陷会写的值**：两处缺陷写的都是 `0` ⇒ 哨兵取
 *      `0x5A5A5A5A`。若哨兵也取 0 ⇒ "未变"恒真 ⇒ 判据无牙（AGENTS §3.3）。
 *
 *      **E1 档必须仍然成立**：`XgConstraint_Ask` 的容量不足（`XG_OVERFLOW`）
 *      那条路径**仍要写出需求数**（头里明写的档位）⇒ 用例显式钉住 ⇒ 本次清扫
 *      只抹掉普通失败路径上的写，不得把容量档一并抹掉。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（w_e0_2a：E0 族失败契约清扫的钉子用例）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stdint.h>
#include <string.h>

#include "Unit/Layout/LayoutFixtures.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Constraint.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"

using xguitest::fakeWidget;
using xguitest::parentConstraint;
using xguitest::siblingConstraint;

namespace {

/// 数量类出参的哨兵值（**非 0**：两处缺陷写的都是 `0`）。
constexpr int32_t kCountSentinel = 0x5A5A5A5A;

/// 建一个 Flex 管理器并绑定到容器。
///
/// @param[in] container 容器控件句柄。
/// @return 布局器句柄。
XgLayout makeFlex(XgHandle container) {
    XgLayout layout = XG_HANDLE_NULL;
    XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout);
    XgLayoutMgr_SetLayout(container, layout);
    return layout;
}

/// 判断两个出参**逐字节完全相同**。
///
/// @tparam T 出参类型。
/// @param[in] before 调用前的值。
/// @param[in] after  调用后的值。
/// @return true 表示逐字节相同。
template <typename T>
bool unchanged(const T& before, const T& after) {
    return memcmp(&before, &after, sizeof(T)) == 0;
}

}  // namespace

XG_TEST(LayoutE0, ConstraintAskKeepsOutCountUnchangedOnBadParam) {
    /* 负例：容器句柄在本层**没有任何状态**（从未登记过）⇒ XG_BAD_PARAM
     *   ⇒ `*outCount` 逐字节未变（哨兵非 0 ⇒ "未变"不是恒真）。 */
    const XgHandle unknown = fakeWidget();
    int32_t before = kCountSentinel;
    int32_t after = before;
    CHECK_EQ(XgConstraint_Ask(unknown, nullptr, 0, &after), XG_BAD_PARAM);
    CHECK(unchanged(before, after));

    /* 量具自检：模拟缺陷（`*outCount = 0`）⇒ 逐字节比对必须报差异。 */
    int32_t mutated = 0;
    CHECK(!unchanged(before, mutated));

    /* 同形正例：登记过约束的容器 ⇒ 成功路径把真实条数写进 `*outCount`。 */
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgConstraint c = parentConstraint(child, XG_AXIS_H, XG_EDGE_START, XG_CONSTRAINT_EQUAL,
                                      0.0f, 1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    int32_t count = 0;
    CHECK_EQ(XgConstraint_Ask(container, nullptr, 0, &count), XG_OK);
    CHECK_EQ(count, 1);

    /* E1 档仍成立：容量不足 ⇒ XG_OVERFLOW 且**已写入需求数**（不得被 E0 抹掉）。 */
    const XgHandle other = fakeWidget();
    XgConstraint second = siblingConstraint(child, other, XG_AXIS_H, XG_EDGE_START,
                                            XG_EDGE_START, XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                                            XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &second), XG_OK);
    XgConstraint buf[1];
    memset(buf, 0, sizeof(buf));
    int32_t need = 0;
    CHECK_EQ(XgConstraint_Ask(container, buf, 1, &need), XG_OVERFLOW);
    CHECK_EQ(need, 2);
}

XG_TEST(LayoutE0, SolveKeepsOutUnsatisfiedUnchangedOnCycle) {
    const XgHandle container = fakeWidget();
    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();
    const XgLayout layout = makeFlex(container);

    /* 两个孩子都挂在容器下（约束图口径）。 */
    XgConstraint c = parentConstraint(first, XG_AXIS_H, XG_EDGE_START, XG_CONSTRAINT_EQUAL,
                                      0.0f, 1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    c = parentConstraint(second, XG_AXIS_H, XG_EDGE_START, XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                         XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    /* 制造环：first 依赖 second 且 second 依赖 first。 */
    c = siblingConstraint(first, second, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START,
                          XG_CONSTRAINT_EQUAL, 0.0f, 1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    c = siblingConstraint(second, first, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START,
                          XG_CONSTRAINT_EQUAL, 0.0f, 1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    /* 负例：成环 ⇒ XG_LAYOUT_CYCLE ⇒ `*outUnsatisfied` 逐字节未变。 */
    int32_t before = kCountSentinel;
    int32_t after = before;
    CHECK_EQ(XgLayout_Solve(layout, container, &after), XG_LAYOUT_CYCLE);
    CHECK(unchanged(before, after));

    /* 量具自检：模拟缺陷（`*outUnsatisfied = 0`）⇒ 逐字节比对必须报差异。 */
    int32_t mutated = 0;
    CHECK(!unchanged(before, mutated));

    /* 同形正例：删掉环上的一条边 ⇒ 无环 ⇒ 成功路径把真实未满足数写进出参。 */
    CHECK_EQ(XgConstraint_Remove(container, &c), XG_OK);
    int32_t unsatisfied = 0;
    CHECK_EQ(XgLayout_Solve(layout, container, &unsatisfied), XG_OK);
    CHECK_EQ(unsatisfied, 0);
}

XG_TEST(LayoutE0, SolveKeepsOutUnsatisfiedUnchangedOnInfeasible) {
    const XgHandle container = fakeWidget();
    const XgHandle first = fakeWidget();
    const XgHandle second = fakeWidget();
    const XgLayout layout = makeFlex(container);

    XgConstraint c = parentConstraint(first, XG_AXIS_H, XG_EDGE_START, XG_CONSTRAINT_EQUAL,
                                      0.0f, 1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    c = parentConstraint(second, XG_AXIS_H, XG_EDGE_START, XG_CONSTRAINT_EQUAL, 0.0f, 1.0f,
                         XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    /* 两条硬约束给 first 的位置两个不同的值 ⇒ 互斥。 */
    c = siblingConstraint(first, second, XG_AXIS_H, XG_EDGE_START, XG_EDGE_START,
                          XG_CONSTRAINT_EQUAL, 0.0f, 1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);
    XgConstraint conflict = siblingConstraint(first, second, XG_AXIS_H, XG_EDGE_START,
                                              XG_EDGE_START, XG_CONSTRAINT_ADD, 10.0f, 1.0f,
                                              XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &conflict), XG_OK);

    /* 负例：互斥 ⇒ XG_LAYOUT_INFEASIBLE ⇒ `*outUnsatisfied` 逐字节未变。 */
    int32_t before = kCountSentinel;
    int32_t after = before;
    CHECK_EQ(XgLayout_Solve(layout, container, &after), XG_LAYOUT_INFEASIBLE);
    CHECK(unchanged(before, after));

    /* 同形正例：把冲突那条降为软约束 ⇒ 成功且写出真实未满足数（1 条）。 */
    XgConstraint soft = conflict;
    soft.strength = 0.5f;
    soft.flags = XG_CONSTRAINT_FLAG_SOLVE | XG_CONSTRAINT_FLAG_BREAKABLE;
    CHECK_EQ(XgConstraint_Remove(container, &conflict), XG_OK);
    CHECK_EQ(XgConstraint_Add(container, &soft), XG_OK);
    int32_t unsatisfied = 0;
    CHECK_EQ(XgLayout_Solve(layout, container, &unsatisfied), XG_OK);
    CHECK_EQ(unsatisfied, 1);
}
