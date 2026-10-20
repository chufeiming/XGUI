/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestConstraint.cpp
 *  模块:   tests（单元测试） / layout（约束图的增删查清）
 *  职责:   XgConstraint_* 四个导出的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **约束的"身份"不含 flags**：Constraint.h 的 Remove 明确"按值比较，flags
 *      不参与比较"⇒ 用例必须证明"改了 flags 之后仍能删掉同一条约束"，否则这条
 *      契约会在实现里悄悄漂移。
 *
 *      **两段式列举**：buf 传 NULL 只取数量；容量不足返回 XG_OVERFLOW **并写入
 *      需求数**——需求数不对的话，调用方按两段式协议分配缓冲就会越界。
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

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Constraint.h"

using xguitest::fakeWidget;
using xguitest::parentConstraint;

XG_TEST(Layout, ConstraintAddAndAsk) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    const XgConstraint c =
        parentConstraint(child, XG_AXIS_H, XG_EDGE_START, XG_CONSTRAINT_EQUAL, 0.0f,
                         1.0f, XG_CONSTRAINT_FLAG_SOLVE);

    /* 正例：追加成功。 */
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    /* 正例：列举能读回刚追加的那一条（内容逐字段一致）。 */
    XgConstraint buf[4];
    int32_t count = 0;
    CHECK_EQ(XgConstraint_Ask(container, buf, 4, &count), XG_OK);
    CHECK_EQ(count, 1);
    CHECK(buf[0].from == c.from);
    CHECK(buf[0].axis == c.axis);
    CHECK(buf[0].fromEdge == c.fromEdge);
    CHECK(buf[0].to == c.to);
    CHECK(buf[0].kind == c.kind);
    CHECK_NEAR(buf[0].strength, c.strength, 1e-6);

    /* 负例：同一条约束重复追加 ⇒ XG_ALREADY_EXISTS。 */
    CHECK_EQ(XgConstraint_Add(container, &c), XG_ALREADY_EXISTS);
    count = 0;
    CHECK_EQ(XgConstraint_Ask(container, nullptr, 0, &count), XG_OK);
    CHECK_EQ(count, 1);
}

XG_TEST(Layout, ConstraintAddBadParams) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgConstraint c =
        parentConstraint(child, XG_AXIS_H, XG_EDGE_START, XG_CONSTRAINT_EQUAL, 0.0f,
                         1.0f, XG_CONSTRAINT_FLAG_SOLVE);

    /* 先放一条合法约束，把容器纳入本层状态（否则"容器无效"与"容器为空"
     * 两种情形分不开）。 */
    XgConstraint seed = c;
    seed.strength = 1.0f;
    CHECK_EQ(XgConstraint_Add(container, &seed), XG_OK);
    int32_t count = 0;
    CHECK_EQ(XgConstraint_Ask(container, nullptr, 0, &count), XG_OK);
    CHECK_EQ(count, 1);

    /* 负例：约束描述为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgConstraint_Add(container, nullptr), XG_BAD_PARAM);

    /* 负例：容器句柄为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgConstraint_Add(XG_HANDLE_NULL, &c), XG_BAD_PARAM);

    /* 负例：强度越界（> 1）⇒ XG_BAD_PARAM。 */
    XgConstraint weak = c;
    weak.strength = 1.5f;
    CHECK_EQ(XgConstraint_Add(container, &weak), XG_BAD_PARAM);

    /* 负例：未登记的 flags 位 ⇒ XG_BAD_PARAM。 */
    XgConstraint badFlags = c;
    badFlags.flags = 0x80000000u;
    CHECK_EQ(XgConstraint_Add(container, &badFlags), XG_BAD_PARAM);

    /* 负例：基线边用在水平轴 ⇒ XG_BAD_PARAM。 */
    XgConstraint badEdge = c;
    badEdge.axis = XG_AXIS_H;
    badEdge.fromEdge = XG_EDGE_BASELINE;
    CHECK_EQ(XgConstraint_Add(container, &badEdge), XG_BAD_PARAM);

    /* 失败不留痕：上面 5 次失败之后，容器仍只有那 1 条（状态确实没被污染）。 */
    CHECK_EQ(XgConstraint_Ask(container, nullptr, 0, &count), XG_OK);
    CHECK_EQ(count, 1);

    /* 同形正例：把非法值换成合法值（strength = 0.5 是合法的弱强度）⇒ 成功且
     * 计数确实变了（1 → 2，说明"弱强度"这条被收下了）。 */
    XgConstraint ok = c;
    ok.strength = 0.5f;
    CHECK_EQ(XgConstraint_Add(container, &ok), XG_OK);
    count = 0;
    CHECK_EQ(XgConstraint_Ask(container, nullptr, 0, &count), XG_OK);
    CHECK_EQ(count, 2);
}

XG_TEST(Layout, ConstraintRemoveIgnoresFlags) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgConstraint c =
        parentConstraint(child, XG_AXIS_V, XG_EDGE_END, XG_CONSTRAINT_ADD, 4.0f, 1.0f,
                         XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    /* 负例：flags 不同的"同一条"约束仍可被删掉 ⇒ flags 不参与身份比较。 */
    XgConstraint probe = c;
    probe.flags = XG_CONSTRAINT_FLAG_SOLVE | XG_CONSTRAINT_FLAG_BREAKABLE;
    int32_t count = 0;
    CHECK_EQ(XgConstraint_Ask(container, nullptr, 0, &count), XG_OK);
    CHECK_EQ(count, 1);

    /* 正例：flags 不参与比较 ⇒ 带着不同 flags 也能删掉同一条约束。 */
    CHECK_EQ(XgConstraint_Remove(container, &probe), XG_OK);
    count = 0;
    CHECK_EQ(XgConstraint_Ask(container, nullptr, 0, &count), XG_OK);
    CHECK_EQ(count, 0);

    /* 负例：再删一次 ⇒ XG_NOT_FOUND。 */
    CHECK_EQ(XgConstraint_Remove(container, &c), XG_NOT_FOUND);

    /* 负例：约束描述为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgConstraint_Remove(container, nullptr), XG_BAD_PARAM);
}

XG_TEST(Layout, ConstraintAskTwoStage) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgConstraint c =
        parentConstraint(child, XG_AXIS_H, XG_EDGE_START, XG_CONSTRAINT_EQUAL, 0.0f,
                         1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    /* 负例：容量不足 ⇒ XG_OVERFLOW，且已写入需求数。 */
    XgConstraint buf[1];
    int32_t count = 0;
    CHECK_EQ(XgConstraint_Ask(container, buf, 0, &count), XG_OVERFLOW);
    CHECK_EQ(count, 1);

    /* 同形正例：容量恰好 ⇒ 成功。 */
    count = 0;
    CHECK_EQ(XgConstraint_Ask(container, buf, 1, &count), XG_OK);
    CHECK_EQ(count, 1);

    /* 负例：outCount 为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgConstraint_Ask(container, buf, 1, nullptr), XG_BAD_PARAM);

    /* 负例：容器句柄为空 ⇒ XG_BAD_PARAM。 */
    count = 0;
    CHECK_EQ(XgConstraint_Ask(XG_HANDLE_NULL, nullptr, 0, &count), XG_BAD_PARAM);
}

XG_TEST(Layout, ConstraintClear) {
    const XgHandle container = fakeWidget();
    const XgHandle child = fakeWidget();
    XgConstraint c =
        parentConstraint(child, XG_AXIS_H, XG_EDGE_START, XG_CONSTRAINT_EQUAL, 0.0f,
                         1.0f, XG_CONSTRAINT_FLAG_SOLVE);
    CHECK_EQ(XgConstraint_Add(container, &c), XG_OK);

    /* 正例：清除后计数归零（状态确实变了）。 */
    int32_t count = 1;
    CHECK_EQ(XgConstraint_Clear(container), XG_OK);
    CHECK_EQ(XgConstraint_Ask(container, nullptr, 0, &count), XG_OK);
    CHECK_EQ(count, 0);

    /* 负例：句柄为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgConstraint_Clear(XG_HANDLE_NULL), XG_BAD_PARAM);

    /* 同形正例：幂等——对没有约束的容器再清一次仍成功。 */
    CHECK_EQ(XgConstraint_Clear(container), XG_OK);
}
