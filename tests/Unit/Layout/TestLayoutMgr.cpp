/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestLayoutMgr.cpp
 *  模块:   tests（单元测试） / layout（布局管理器的种类与生命周期）
 *  职责:   XgLayoutMgr_* 五个导出的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **每个负例都配同形正例**：同一入口、同一参数形状，只把非法值换成合法值，
 *      并断言正例**确实改变了状态**（不是"没报错"就算过）。例如"枚举外的种类
 *      ⇒ XG_BAD_PARAM"的对偶是"枚举内的每一种 ⇒ XG_OK 且 AskKind 读回一致"。
 *
 *      **XgLayoutMgr_ListKinds 是两段式查询**：buf 传 NULL 只取数量；容量不足
 *      返回 XG_OVERFLOW **并写入需求数**（两段式契约）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *      2026-10-23  rev2  批次 5 B5-1 **解禁 ANCHOR** ⇒ 更新两处**因裁定而过时**
 *                       的期望值：① ANCHOR 不再是 XG_UNSUPPORTED；② ListKinds
 *                       的种类数由 5 变 6。SPLITTER **仍**是 XG_UNSUPPORTED
 *                       （08 篇 §13.3.1）。这是"判据跟着冻结裁定走"，不是放宽。
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "LayoutFixtures.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/LayoutMgr.h"

using xguitest::fakeWidget;

XG_TEST(Layout, MgrCreateAndKind) {
    /* 正例：枚举内的每一种受支持种类都能创建，且 AskKind 读回一致。 */
    const XgLayoutKind kinds[] = {XG_LAYOUT_KIND_STACK, XG_LAYOUT_KIND_BOX_H,
                                   XG_LAYOUT_KIND_BOX_V, XG_LAYOUT_KIND_FLEX,
                                   XG_LAYOUT_KIND_GRID, XG_LAYOUT_KIND_ANCHOR};
    for (XgLayoutKind kind : kinds) {
        XgLayout layout = XG_HANDLE_NULL;
        CHECK_EQ(XgLayoutMgr_Create(kind, &layout), XG_OK);
        CHECK(layout != XG_HANDLE_NULL);
        XgLayoutKind got = XG_LAYOUT_KIND_STACK;
        CHECK_EQ(XgLayoutMgr_AskKind(layout, &got), XG_OK);
        CHECK_EQ(static_cast<int32_t>(got), static_cast<int32_t>(kind));
    }
}

XG_TEST(Layout, MgrCreateBadParams) {
    /* 负例：out 为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, nullptr), XG_BAD_PARAM);

    /* 负例：枚举外的种类 ⇒ XG_BAD_PARAM。 */
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(xguitest::outOfRangeEnum<XgLayoutKind>(99), &layout), XG_BAD_PARAM);
    CHECK(layout == XG_HANDLE_NULL);

    /* 同形正例：把非法值换成枚举内的合法值 ⇒ 成功且句柄被写出。 */
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    CHECK(layout != XG_HANDLE_NULL);
}

XG_TEST(Layout, MgrCreateUnsupportedKind) {
    /* 负例：本构建仍未启用的种类（无属性入口）⇒ XG_UNSUPPORTED（不是 BAD_PARAM）。
     * ⚠ **ANCHOR 已解禁**（批次 5 补了属性面 ⇒ 08 篇 §13.3.1 裁定）：它不再属于
     *   "本构建未启用"，而是**真实可创建**的能力（见 MgrCreateAndKind 与
     *   TestAnchorDirectionAbsolute.cpp）。 */
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_SPLITTER, &layout), XG_UNSUPPORTED);
    CHECK(layout == XG_HANDLE_NULL);

    /* 同形正例：已解禁的 ANCHOR ⇒ 成功且句柄被写出（能力位与实际能力一致）。 */
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_ANCHOR, &layout), XG_OK);
    CHECK(layout != XG_HANDLE_NULL);

    /* 同形正例：已启用的同类入口 ⇒ 成功。 */
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_GRID, &layout), XG_OK);
    CHECK(layout != XG_HANDLE_NULL);
}

XG_TEST(Layout, MgrSetAndAskLayout) {
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    const XgHandle widget = fakeWidget();

    /* 绑定前：控件没有布局管理器 ⇒ XG_HANDLE_NULL（不是错误）。 */
    XgLayout bound = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_AskLayout(widget, &bound), XG_OK);
    CHECK(bound == XG_HANDLE_NULL);

    /* 绑定 ⇒ 读回同一个句柄（状态确实变了）。 */
    CHECK_EQ(XgLayoutMgr_SetLayout(widget, layout), XG_OK);
    bound = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_AskLayout(widget, &bound), XG_OK);
    CHECK(bound == layout);

    /* 幂等：重复绑定到同一控件仍然成功。 */
    CHECK_EQ(XgLayoutMgr_SetLayout(widget, layout), XG_OK);

    /* 负例：同一管理器被别的控件占用 ⇒ XG_IN_USE。 */
    CHECK_EQ(XgLayoutMgr_SetLayout(fakeWidget(), layout), XG_IN_USE);

    /* 负例：控件句柄为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayoutMgr_SetLayout(XG_HANDLE_NULL, layout), XG_BAD_PARAM);

    /* 负例：布局句柄不是本层的 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayoutMgr_SetLayout(fakeWidget(), fakeWidget()), XG_BAD_PARAM);
}

XG_TEST(Layout, MgrAskKindBadParams) {
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_STACK, &layout), XG_OK);

    /* 负例：out 为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayoutMgr_AskKind(layout, nullptr), XG_BAD_PARAM);

    /* 负例：布局句柄悬空（从未创建）⇒ XG_BAD_PARAM（非本层分区）。 */
    XgLayoutKind kind = XG_LAYOUT_KIND_STACK;
    CHECK_EQ(XgLayoutMgr_AskKind(fakeWidget(), &kind), XG_BAD_PARAM);

    /* 同形正例：合法句柄 ⇒ 读回真实种类。 */
    CHECK_EQ(XgLayoutMgr_AskKind(layout, &kind), XG_OK);
    CHECK_EQ(static_cast<int32_t>(kind), static_cast<int32_t>(XG_LAYOUT_KIND_STACK));
}

XG_TEST(Layout, MgrReleaseFreesObject) {
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), XG_OK);
    const XgHandle widget = fakeWidget();
    CHECK_EQ(XgLayoutMgr_SetLayout(widget, layout), XG_OK);

    /* 正例：释放成功。 */
    CHECK_EQ(XgLayoutMgr_Release(layout), XG_OK);

    /* 释放后：任何句柄都必须失效（悬空 ⇒ XG_STALE_HANDLE，不是"静默成功"）。 */
    XgLayoutKind kind = XG_LAYOUT_KIND_FLEX;
    CHECK_EQ(XgLayoutMgr_AskKind(layout, &kind), XG_STALE_HANDLE);

    /* 幂等：再释放一次 ⇒ XG_STALE_HANDLE（父定的口径）。 */
    CHECK_EQ(XgLayoutMgr_Release(layout), XG_STALE_HANDLE);

    /* 释放后控件侧的绑定关系必须一并清掉（否则控件指向一个已死的布局）。 */
    XgLayout bound = layout;
    CHECK_EQ(XgLayoutMgr_AskLayout(widget, &bound), XG_OK);
    CHECK(bound == XG_HANDLE_NULL);
}

XG_TEST(Layout, MgrReleaseRejectsBadParams) {
    /* 负例：句柄不是本层的 ⇒ XG_BAD_PARAM（误用，不是悬空）。 */
    CHECK_EQ(XgLayoutMgr_Release(fakeWidget()), XG_BAD_PARAM);
    CHECK_EQ(XgLayoutMgr_Release(XG_HANDLE_NULL), XG_BAD_PARAM);

    /* 负例：从未创建过的本层句柄 ⇒ XG_STALE_HANDLE。 */
    XgLayout never = XgHandle_Make(9999u, static_cast<uint8_t>(1), 2u);
    CHECK_EQ(XgLayoutMgr_Release(never), XG_STALE_HANDLE);
}

XG_TEST(Layout, MgrReleaseThenReuseSlot) {
    XgLayout first = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &first), XG_OK);
    CHECK_EQ(XgLayoutMgr_Release(first), XG_OK);

    /* 槽位回收后新建：句柄**必须不同**（世代号递增 ⇒ ABA 防护）。
     * 若复用出同一个句柄，旧句柄就会"复活"⇒ 删除后访问到另一个对象。 */
    XgLayout second = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &second), XG_OK);
    CHECK(second != first);

    /* 同形正例：新句柄可用，旧句柄仍悬空。 */
    XgLayoutKind kind = XG_LAYOUT_KIND_STACK;
    CHECK_EQ(XgLayoutMgr_AskKind(second, &kind), XG_OK);
    CHECK_EQ(static_cast<int32_t>(kind), static_cast<int32_t>(XG_LAYOUT_KIND_FLEX));
    CHECK_EQ(XgLayoutMgr_AskKind(first, &kind), XG_STALE_HANDLE);
}

XG_TEST(Layout, MgrListKindsTwoStage) {
    /* 两段式：只取数量。 */
    int32_t count = 0;
    CHECK_EQ(XgLayoutMgr_ListKinds(nullptr, 0, &count), XG_OK);
    CHECK(count > 0);

    /* 负例：容量不足 ⇒ XG_OVERFLOW，且**已写入需求数**。 */
    XgLayoutKind kinds[8] = {XG_LAYOUT_KIND_STACK, XG_LAYOUT_KIND_STACK,
                              XG_LAYOUT_KIND_STACK, XG_LAYOUT_KIND_STACK,
                              XG_LAYOUT_KIND_STACK, XG_LAYOUT_KIND_STACK,
                              XG_LAYOUT_KIND_STACK, XG_LAYOUT_KIND_STACK};
    count = 0;
    CHECK_EQ(XgLayoutMgr_ListKinds(kinds, 1, &count), XG_OVERFLOW);
    CHECK_EQ(count, 6);

    /* 同形正例：容量恰好 ⇒ 成功且读回 6 种受支持种类（批次 5 解禁 ANCHOR 后）。 */
    count = 0;
    CHECK_EQ(XgLayoutMgr_ListKinds(kinds, 6, &count), XG_OK);
    CHECK_EQ(count, 6);
    bool sawFlex = false;
    bool sawGrid = false;
    bool sawAnchor = false;
    bool sawSplitter = false;
    for (int32_t i = 0; i < count; ++i) {
        if (kinds[i] == XG_LAYOUT_KIND_FLEX) {
            sawFlex = true;
        }
        if (kinds[i] == XG_LAYOUT_KIND_GRID) {
            sawGrid = true;
        }
        if (kinds[i] == XG_LAYOUT_KIND_ANCHOR) {
            sawAnchor = true;
        }
        if (kinds[i] == XG_LAYOUT_KIND_SPLITTER) {
            sawSplitter = true;
        }
    }
    CHECK(sawFlex);
    CHECK(sawGrid);
    CHECK(sawAnchor);
    /* SPLITTER 仍未启用 ⇒ 不得出现在能力位里（少报与虚报同样是错的）。 */
    CHECK(!sawSplitter);

    /* 负例：outCount 为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLayoutMgr_ListKinds(kinds, 6, nullptr), XG_BAD_PARAM);
}
