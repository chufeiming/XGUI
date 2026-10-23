/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestLayoutGeometrySync.cpp
 *  模块:   tests（单元测试） / widget（L7 控件与样式）
 *  职责:   L7 侧的「布局几何 → 控件分配矩形」桥的单元测试（坐标换算与失败契约）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **钉的是坐标系换算**：布局层把子项矩形表达在**容器自身矩形所在的空间**
 *      （实测：容器矩形在 (30,40) 时子项矩形回读为 (30,40)+偏移），而控件层的
 *      `bounds` 是**父坐标系** ⇒ 两者差一个**容器的原点**。换算错了 ⇒ 父子偏移
 *      被**双重计入**或**漏计** ⇒ 位置错而数量对。
 *
 *      **本文件用"非零偏移"钉换算**：容器 200 宽、两个子项 basis 60/40、间隙 10、
 *      居中 ⇒ 自由空间 90 ⇒ 偏移 45 ⇒ 中间节点落在 x=45、叶子落在 x=115。
 *      叶子是**中间节点的子项**（同一布局管辖的**后代**）⇒ 它的局部偏移必须是
 *      115-45=70（而不是 115）⇒ 这一条同时钉住"递归"与"逐层换算"。**另一条钉
 *      "差一层"**：**容器自己被该布局管辖**时（leaf 用绑在 mid 上的布局回写），
 *      布局给出的矩形在 **mid 的父空间**里，而 leaf 的 bounds 要在 **mid 的局部
 *      空间**里 ⇒ 必须减去 mid 在布局空间里的原点（70−70=0）；不减 ⇒ leaf 落在
 *      70（错位 70）⇒ "父偏移为 0"的既有用例遮蔽不了这一类错误。
 *
 *      **失败契约必须能判红**：空句柄、没绑定的布局 ⇒ 明确错误码，不是"静默成功"。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 4：布局几何 → 控件 bounds 的桥的单元测试）
 *      2026-10-23  rev2  补"容器被该布局管辖"分支的坐标换算用例（差**一个父原点**）
 *      2026-10-23  rev3  迁入 `tests/Unit/Widget/Layout/`（目录扇出硬阈 12 ⇒ 聚合
 *                      子目录；断言与用例一条未删）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include "Widget/Internal/WidgetCore.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 容器尺寸（手算基准）。
constexpr float kContainerWidth = 200.0f;
constexpr float kContainerHeight = 100.0f;
/// 中间节点的 basis（手算基准）。
constexpr float kMidBasis = 60.0f;
/// 叶子的 basis（手算基准）。
constexpr float kLeafBasis = 40.0f;
/// 间隙（手算基准）。
constexpr float kGap = 10.0f;
/// 期望的**绝对**位置（手算值）：总占用 60+10+40=110、自由 90、居中偏移 45。
constexpr float kExpectedOffset = (kContainerWidth - (kMidBasis + kGap + kLeafBasis)) * 0.5f;
/// 中间节点的绝对 X。
constexpr float kExpectedMidX = kExpectedOffset;
/// 叶子的绝对 X（= 中间节点的 X + 中间节点的宽 + 间隙）。
constexpr float kExpectedLeafX = kExpectedOffset + kMidBasis + kGap;
/// **两级布局**场景里 mid 的绝对 X（只有 mid 一个子项 ⇒ 自由 140 ⇒ 居中偏移 70）。
constexpr float kExpectedTwoLevelMidX = (kContainerWidth - kMidBasis) * 0.5f;

/// 登记一个 Flex 子项（basis 固定、grow=0、shrink=1）。
XgStatus addItem(XgLayout layout, XgHandle child, int32_t order, float basis) {
    XgFlexItem item;
    std::memset(&item, 0, sizeof(item));
    item.grow = 0.0f;
    item.shrink = 1.0f;
    item.basis = basis;
    item.order = order;
    item.alignSelf = XG_FLEX_ALIGN_AUTO;
    return XgFlex_SetItem(layout, child, &item);
}

/// 场景：root → mid → leaf（三个控件，两级父子）。
struct Scene {
    XgWidget root = XG_HANDLE_NULL;
    XgWidget mid = XG_HANDLE_NULL;
    XgWidget leaf = XG_HANDLE_NULL;
    XgLayout layout = XG_HANDLE_NULL;
};

/// **两级布局**场景：root → mid → leaf，各带一层布局（rootLayout 绑 root、midLayout 绑 mid）。
struct TwoLevelScene {
    XgWidget root = XG_HANDLE_NULL;
    XgWidget mid = XG_HANDLE_NULL;
    XgWidget leaf = XG_HANDLE_NULL;
    XgLayout rootLayout = XG_HANDLE_NULL;
    XgLayout midLayout = XG_HANDLE_NULL;
};

/// 搭场景：一个 Flex 布局同时管辖 mid 与 leaf（leaf 是 mid 的子项 ⇒ **后代**）。
XgStatus buildScene(Scene* scene) {
    if (scene == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &scene->root);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, scene->root, &scene->mid);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_LABEL, scene->mid, &scene->leaf);
    if (st != XG_OK) {
        return st;
    }
    st = XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &scene->layout);
    if (st != XG_OK) {
        return st;
    }
    st = XgLayoutMgr_SetLayout(scene->root, scene->layout);
    if (st != XG_OK) {
        return st;
    }
    st = XgFlex_SetDirection(scene->layout, XG_FLEX_ROW);
    if (st != XG_OK) {
        return st;
    }
    st = XgFlex_SetJustify(scene->layout, XG_FLEX_JUSTIFY_CENTER);
    if (st != XG_OK) {
        return st;
    }
    st = XgFlex_SetGap(scene->layout, kGap);
    if (st != XG_OK) {
        return st;
    }
    st = addItem(scene->layout, scene->mid, 0, kMidBasis);
    if (st != XG_OK) {
        return st;
    }
    return addItem(scene->layout, scene->leaf, 1, kLeafBasis);
}

/// 搭**两级布局**场景：rootLayout 管 mid（居中 ⇒ 非零偏移）、midLayout 管 leaf。
XgStatus buildTwoLevelScene(TwoLevelScene* scene) {
    if (scene == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &scene->root);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, scene->root, &scene->mid);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_LABEL, scene->mid, &scene->leaf);
    if (st != XG_OK) {
        return st;
    }

    /* rootLayout 绑在 root 上：mid 居中 ⇒ **父偏移非零**（70）。 */
    st = XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &scene->rootLayout);
    if (st != XG_OK) {
        return st;
    }
    st = XgLayoutMgr_SetLayout(scene->root, scene->rootLayout);
    if (st != XG_OK) {
        return st;
    }
    st = XgFlex_SetDirection(scene->rootLayout, XG_FLEX_ROW);
    if (st != XG_OK) {
        return st;
    }
    st = XgFlex_SetJustify(scene->rootLayout, XG_FLEX_JUSTIFY_CENTER);
    if (st != XG_OK) {
        return st;
    }
    st = addItem(scene->rootLayout, scene->mid, 0, kMidBasis);
    if (st != XG_OK) {
        return st;
    }

    /* midLayout 绑在 mid 上：leaf 排在第一个（偏移 0）。 */
    st = XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &scene->midLayout);
    if (st != XG_OK) {
        return st;
    }
    st = XgLayoutMgr_SetLayout(scene->mid, scene->midLayout);
    if (st != XG_OK) {
        return st;
    }
    st = XgFlex_SetDirection(scene->midLayout, XG_FLEX_ROW);
    if (st != XG_OK) {
        return st;
    }
    st = addItem(scene->midLayout, scene->leaf, 0, kLeafBasis);
    if (st != XG_OK) {
        return st;
    }
    return XG_OK;
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、坐标换算：逐层减去"父节点在布局空间里的原点"
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(LayoutSync, ComposesOffsetsForNestedManagedDescendants) {
    Scene scene;
    CHECK_EQ(buildScene(&scene), static_cast<long long>(XG_OK));

    const XgRectF containerRect = XgRectF_Make(0.0f, 0.0f, kContainerWidth, kContainerHeight);
    CHECK_EQ(XgLayout_Arrange(scene.layout, scene.root, &containerRect),
             static_cast<long long>(XG_OK));
    int32_t unsatisfied = 0;
    CHECK_EQ(XgLayout_Solve(scene.layout, scene.root, &unsatisfied), static_cast<long long>(XG_OK));

    /* 布局侧的手算对照（同一坐标系）：mid 在 45、leaf 在 115。 */
    XgRectF geoMid;
    std::memset(&geoMid, 0, sizeof(geoMid));
    CHECK_EQ(XgLayout_AskGeometry(scene.layout, scene.mid, &geoMid), static_cast<long long>(XG_OK));
    CHECK_NEAR(geoMid.origin.x, kExpectedMidX, 1e-3);
    XgRectF geoLeaf;
    std::memset(&geoLeaf, 0, sizeof(geoLeaf));
    CHECK_EQ(XgLayout_AskGeometry(scene.layout, scene.leaf, &geoLeaf),
             static_cast<long long>(XG_OK));
    CHECK_NEAR(geoLeaf.origin.x, kExpectedLeafX, 1e-3);

    /* 回写。 */
    CHECK_EQ(XgWidget_SyncLayoutGeometry(scene.root, scene.layout), static_cast<long long>(XG_OK));

    /* mid 是 root 的直接子项 ⇒ 局部偏移 = 布局矩形 - root 的原点(=0)。 */
    XgRectF boundsMid;
    std::memset(&boundsMid, 0, sizeof(boundsMid));
    CHECK_EQ(XgWidget_AskBounds(scene.mid, &boundsMid), static_cast<long long>(XG_OK));
    CHECK_NEAR(boundsMid.origin.x, kExpectedMidX, 1e-3);
    CHECK_NEAR(boundsMid.size.width, kMidBasis, 1e-3);

    /* leaf 是 mid 的子项 ⇒ 局部偏移 = 布局矩形(115) - mid 在布局空间里的原点(45) = 70。
     * ⚠ 这条断言钉的是**逐层换算**：若不减 mid 的原点，leaf 会落在 115（错位 45）。 */
    XgRectF boundsLeaf;
    std::memset(&boundsLeaf, 0, sizeof(boundsLeaf));
    CHECK_EQ(XgWidget_AskBounds(scene.leaf, &boundsLeaf), static_cast<long long>(XG_OK));
    CHECK_NEAR(boundsLeaf.origin.x, kExpectedLeafX - kExpectedMidX, 1e-3);
    CHECK_NEAR(boundsLeaf.size.width, kLeafBasis, 1e-3);

    /* 合成后的树空间位置必须等于布局给出的**绝对**位置。 */
    CHECK_NEAR(boundsMid.origin.x + boundsLeaf.origin.x, kExpectedLeafX, 1e-3);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 一之二、**容器自己被该布局管辖**（case a）：布局空间 → 父坐标系差**一个父原点**
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(LayoutSync, ManagedContainerIsConvertedFromLayoutSpaceToParentSpace) {
    TwoLevelScene scene;
    CHECK_EQ(buildTwoLevelScene(&scene), static_cast<long long>(XG_OK));

    /* 先把 rootLayout 摆好并回写 ⇒ mid 的分配矩形拿到**非零**父偏移。 */
    const XgRectF rootRect = XgRectF_Make(0.0f, 0.0f, kContainerWidth, kContainerHeight);
    CHECK_EQ(XgLayout_Arrange(scene.rootLayout, scene.root, &rootRect),
             static_cast<long long>(XG_OK));
    int32_t unsatisfied = 0;
    CHECK_EQ(XgLayout_Solve(scene.rootLayout, scene.root, &unsatisfied),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SyncLayoutGeometry(scene.root, scene.rootLayout),
             static_cast<long long>(XG_OK));

    XgRectF boundsMid;
    std::memset(&boundsMid, 0, sizeof(boundsMid));
    CHECK_EQ(XgWidget_AskBounds(scene.mid, &boundsMid), static_cast<long long>(XG_OK));
    CHECK_NEAR(boundsMid.origin.x, kExpectedTwoLevelMidX, 1e-3);

    /* midLayout 绑在 mid 上 ⇒ 它的空间 = mid 的父空间（= root 的局部空间）。 */
    CHECK_EQ(XgLayout_Arrange(scene.midLayout, scene.mid, &boundsMid),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgLayout_Solve(scene.midLayout, scene.mid, &unsatisfied),
             static_cast<long long>(XG_OK));

    /* 布局侧：leaf 在 midLayout 空间里的原点 = mid 的原点（leaf 偏移 0）。 */
    XgRectF geoLeaf;
    std::memset(&geoLeaf, 0, sizeof(geoLeaf));
    CHECK_EQ(XgLayout_AskGeometry(scene.midLayout, scene.leaf, &geoLeaf),
             static_cast<long long>(XG_OK));
    CHECK_NEAR(geoLeaf.origin.x, kExpectedTwoLevelMidX, 1e-3);

    /* **决定性调用**：leaf 自己被 midLayout 管辖（leaf 的父是 mid，而 midLayout 绑在
     * mid 上 ⇒ 空间可比）⇒ 走"容器被该布局管辖"这条分支。 */
    CHECK_EQ(XgWidget_SyncLayoutGeometry(scene.leaf, scene.midLayout),
             static_cast<long long>(XG_OK));

    /* leaf 的 bounds 是**mid 的局部空间**里的矩形 ⇒ 必须减去 mid 在布局空间里的
     * 原点（70）：70 − 70 = 0。
     * ⚠ **这条断言钉的是"差一层"**：不减 mid 的原点 ⇒ leaf 会落在 70（错位 70），
     *   而"父偏移为 0"的既有用例根本看不出这个差别。 */
    XgRectF boundsLeaf;
    std::memset(&boundsLeaf, 0, sizeof(boundsLeaf));
    CHECK_EQ(XgWidget_AskBounds(scene.leaf, &boundsLeaf), static_cast<long long>(XG_OK));
    CHECK_NEAR(boundsLeaf.origin.x, geoLeaf.origin.x - boundsMid.origin.x, 1e-3);
    CHECK_NEAR(boundsLeaf.origin.x, 0.0, 1e-3);
    CHECK_NEAR(boundsLeaf.size.width, kLeafBasis, 1e-3);

    /* 合成后的树空间位置必须仍然等于布局给出的**绝对**位置（70）。 */
    CHECK_NEAR(boundsMid.origin.x + boundsLeaf.origin.x, geoLeaf.origin.x, 1e-3);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、幂等与状态推进
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(LayoutSync, IsIdempotentAndAdvancesTheStateToArranged) {
    Scene scene;
    CHECK_EQ(buildScene(&scene), static_cast<long long>(XG_OK));
    const XgRectF containerRect = XgRectF_Make(0.0f, 0.0f, kContainerWidth, kContainerHeight);
    CHECK_EQ(XgLayout_Arrange(scene.layout, scene.root, &containerRect),
             static_cast<long long>(XG_OK));
    int32_t unsatisfied = 0;
    CHECK_EQ(XgLayout_Solve(scene.layout, scene.root, &unsatisfied), static_cast<long long>(XG_OK));

    CHECK_EQ(XgWidget_SyncLayoutGeometry(scene.root, scene.layout), static_cast<long long>(XG_OK));
    XgRectF first;
    std::memset(&first, 0, sizeof(first));
    CHECK_EQ(XgWidget_AskBounds(scene.mid, &first), static_cast<long long>(XG_OK));

    /* 再跑一遍 ⇒ 逐位相同（回写是**幂等**的，不累加偏移）。 */
    CHECK_EQ(XgWidget_SyncLayoutGeometry(scene.root, scene.layout), static_cast<long long>(XG_OK));
    XgRectF second;
    std::memset(&second, 0, sizeof(second));
    CHECK_EQ(XgWidget_AskBounds(scene.mid, &second), static_cast<long long>(XG_OK));
    CHECK_NEAR(second.origin.x, first.origin.x, 0.0);
    CHECK_NEAR(second.origin.y, first.origin.y, 0.0);

    /* 回写后状态推进到 ARRANGED（bounds 有效且非负）。 */
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(scene.mid, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(state), static_cast<long long>(XG_WIDGET_STATE_ARRANGED));
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、失败契约
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(LayoutSync, RejectsInvalidArgumentsAndUnboundLayouts) {
    Scene scene;
    CHECK_EQ(buildScene(&scene), static_cast<long long>(XG_OK));

    /* 空句柄 ⇒ 参数错误。 */
    CHECK_EQ(XgWidget_SyncLayoutGeometry(XG_HANDLE_NULL, scene.layout),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgWidget_SyncLayoutGeometry(scene.root, XG_HANDLE_NULL),
             static_cast<long long>(XG_BAD_PARAM));

    /* 布局**没有绑定在容器自己身上**、也不管辖它 ⇒ 空间关系不可比 ⇒ 拒绝。 */
    CHECK_EQ(XgWidget_SyncLayoutGeometry(scene.leaf, scene.layout),
             static_cast<long long>(XG_BAD_PARAM));

    /* 悬空容器句柄 ⇒ 悬空错误（不是参数错误）。 */
    XgWidget dead = scene.leaf;
    CHECK_EQ(XgWidget_DestroyNow(dead), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SyncLayoutGeometry(dead, scene.layout),
             static_cast<long long>(XG_STALE_HANDLE));
}
