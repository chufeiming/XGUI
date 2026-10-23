/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestSetBounds.cpp
 *  模块:   tests（单元测试） / widget（L7 控件与样式）
 *  职责:   `XgWidget_SetBounds` 的行为断言（写矩形契约 + 宿主/布局的所有权边界）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件钉的是"宿主写根、布局写子"这条所有权边界**（18 篇 §2.3.4 议题四）。
 *      公共面此前**没有写控件分配矩形的入口** ⇒ 根容器尺寸没有公共来源 ⇒ 新增
 *      `XgWidget_SetBounds` 后必须钉住三件事：① 写进去能**逐位**读回；② 非法
 *      入参**不改变**现有 bounds；③ **受布局管辖的子项**会被下一次布局求解
 *      **覆盖**（布局优先）。
 *
 *      **第 ③ 条是本文件的核心**：只钉"设置成功"等于没定义边界 ⇒ 宿主可能用它
 *      绕过布局写子项几何 ⇒ 与布局争用。⇒ 断言的是**布局算出的值**（手算基准：
 *      起点对齐 ＋ basis 60 ⇒ x=0、宽=60），而不是"设置过的那个值"。
 *
 *      **自由摆放控件**（不登记进布局）单独钉：它的值**不会**被求解覆盖 ⇒ 这
 *      正是本导出的正当用途之一；同一个布局里"受管"与"自由"两个子项并存 ⇒
 *      两条边界在**同一场景**里对撞。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、layout/layout、layout/flex、layout/layoutmgr、
 *          widget/widget
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 6 议题四：`XgWidget_SetBounds` 的行为断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <limits>
#include <string.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 容器尺寸（手算基准）。
constexpr float kContainerWidth = 200.0f;
constexpr float kContainerHeight = 100.0f;
/// 受管子项的 basis（手算基准）。
constexpr float kManagedBasis = 60.0f;

/// 场景：root（PANEL，挂一个 Flex 布局）→ managed（受管）＋ free（自由摆放）。
struct Scene {
    XgWidget root = XG_HANDLE_NULL;
    XgWidget managed = XG_HANDLE_NULL;
    XgWidget freeWidget = XG_HANDLE_NULL;
    XgLayout layout = XG_HANDLE_NULL;
};

/// 搭场景：root 上绑 Flex；managed 登记为子项（受布局管辖）；free **不登记**
/// （⇒ 自由摆放：布局不认它 ⇒ 求解不覆盖它的 bounds）。
XgStatus buildScene(Scene* scene) {
    if (scene == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &scene->root);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_LABEL, scene->root, &scene->managed);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_LABEL, scene->root, &scene->freeWidget);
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
    st = XgFlex_SetJustify(scene->layout, XG_FLEX_JUSTIFY_START);
    if (st != XG_OK) {
        return st;
    }
    XgFlexItem item;
    memset(&item, 0, sizeof(item));
    item.grow = 0.0f;
    item.shrink = 1.0f;
    item.basis = kManagedBasis;
    item.order = 0;
    item.alignSelf = XG_FLEX_ALIGN_AUTO;
    return XgFlex_SetItem(scene->layout, scene->managed, &item);
}

/// 走一遍生产链：宿主给根尺寸 → 布局求解 → 回写到控件 bounds。
XgStatus solveScene(Scene* scene) {
    if (scene == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgRectF containerRect = XgRectF_Make(0.0f, 0.0f, kContainerWidth, kContainerHeight);
    /* 宿主把窗口尺寸交给根容器（这正是本导出的公共来源）。 */
    XgStatus st = XgWidget_SetBounds(scene->root, &containerRect);
    if (st != XG_OK) {
        return st;
    }
    st = XgLayout_Arrange(scene->layout, scene->root, &containerRect);
    if (st != XG_OK) {
        return st;
    }
    int32_t unsatisfied = 0;
    st = XgLayout_Solve(scene->layout, scene->root, &unsatisfied);
    if (st != XG_OK) {
        return st;
    }
    return XgWidget_SyncLayoutGeometry(scene->root, scene->layout);
}

/// 读回某控件的分配矩形（失败时返回错误码，调用方据此判红）。
XgStatus askBounds(XgWidget w, XgRectF* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    memset(out, 0, sizeof(*out));
    return XgWidget_AskBounds(w, out);
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、根容器路径：宿主写根尺寸 ⇒ 读回**逐位**一致
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(SetBounds, RootContainerRectIsReadBackBitExact) {
    Scene scene;
    CHECK_EQ(buildScene(&scene), static_cast<long long>(XG_OK));

    /* 宿主把窗口尺寸交给根容器。
     * ⚠ 数值**故意带小数**（10.5 / 20.25 / 300.75 / 200.5）：若实现偷偷做了
     *   "像素对齐/取整"，整数数据会**看不出来** ⇒ 用小数把"逐位相等"钉死。 */
    const XgRectF target = XgRectF_Make(10.5f, 20.25f, 300.75f, 200.5f);
    CHECK_EQ(XgWidget_SetBounds(scene.root, &target), static_cast<long long>(XG_OK));

    XgRectF readback;
    CHECK_EQ(askBounds(scene.root, &readback), static_cast<long long>(XG_OK));
    /* ⚠ **逐位**相等（不是"容差内相等"）：公共面承诺"读回的值与传入值逐位相等"
     *   ⇒ 用 memcmp 钉住**位模式** ⇒ 任何隐式转换/归一/截断/取整都会判红。 */
    CHECK_EQ(memcmp(&readback, &target, sizeof(XgRectF)), 0);
    /* 逐字段再钉一遍（人可读的对照）：坐标与尺寸都必须是传入值。 */
    CHECK_NEAR(readback.origin.x, 10.5, 0.0);
    CHECK_NEAR(readback.origin.y, 20.25, 0.0);
    CHECK_NEAR(readback.size.width, 300.75, 0.0);
    CHECK_NEAR(readback.size.height, 200.5, 0.0);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、自由摆放控件路径：不参与布局 ⇒ 布局求解**不覆盖**它
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(SetBounds, FreeStandingWidgetKeepsItsRectAcrossLayoutSolve) {
    Scene scene;
    CHECK_EQ(buildScene(&scene), static_cast<long long>(XG_OK));

    /* free 未登记进布局 ⇒ 自由摆放（正当用途之一）。 */
    const XgRectF target = XgRectF_Make(5.0f, 6.0f, 20.0f, 30.0f);
    CHECK_EQ(XgWidget_SetBounds(scene.freeWidget, &target), static_cast<long long>(XG_OK));

    XgRectF readback;
    CHECK_EQ(askBounds(scene.freeWidget, &readback), static_cast<long long>(XG_OK));
    CHECK_EQ(memcmp(&readback, &target, sizeof(XgRectF)), 0);

    /* 走完整的"求解 → 回写" ⇒ 自由摆放控件的 bounds **不被覆盖**。 */
    CHECK_EQ(solveScene(&scene), static_cast<long long>(XG_OK));
    XgRectF afterSolve;
    CHECK_EQ(askBounds(scene.freeWidget, &afterSolve), static_cast<long long>(XG_OK));
    CHECK_EQ(memcmp(&afterSolve, &target, sizeof(XgRectF)), 0);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、失败契约：非法矩形 ⇒ XG_BAD_PARAM 且**不改**现有 bounds（哨兵读回）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(SetBounds, InvalidRectsAreRejectedAndKeepPreviousBounds) {
    Scene scene;
    CHECK_EQ(buildScene(&scene), static_cast<long long>(XG_OK));

    /* 哨兵：先写一个合法矩形（后面每条失败路径都必须**保住**它）。 */
    const XgRectF sentinel = XgRectF_Make(1.0f, 2.0f, 30.0f, 40.0f);
    CHECK_EQ(XgWidget_SetBounds(scene.root, &sentinel), static_cast<long long>(XG_OK));

    /* ⚠ 负宽/负高/NaN/Inf 必须**直接构造结构体**：`XgRectF_Make` 会把负值
     *   归零 ⇒ 用它构造"负宽"根本造不出来（造出来的是 0 宽 ⇒ 测的不是负宽）。 */
    XgRectF bad[4];
    memset(bad, 0, sizeof(bad));
    bad[0].size.width = -1.0f;                                    /* 负宽 */
    bad[1].size.height = -2.0f;                                   /* 负高 */
    bad[2].size.width = std::numeric_limits<float>::quiet_NaN();  /* NaN */
    bad[3].origin.y = std::numeric_limits<float>::infinity();     /* Inf */
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        CHECK_EQ(XgWidget_SetBounds(scene.root, &bad[i]),
                 static_cast<long long>(XG_BAD_PARAM));
    }

    /* 空矩形指针。 */
    CHECK_EQ(XgWidget_SetBounds(scene.root, nullptr), static_cast<long long>(XG_BAD_PARAM));
    /* 空句柄（既有错误码，不新造）。 */
    CHECK_EQ(XgWidget_SetBounds(XG_HANDLE_NULL, &sentinel), static_cast<long long>(XG_BAD_PARAM));

    /* 悬空句柄 ⇒ 悬空错误码（不是参数错误）。 */
    XgWidget dead = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &dead),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_DestroyNow(dead), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetBounds(dead, &sentinel), static_cast<long long>(XG_STALE_HANDLE));

    /* 哨兵读回：所有失败路径**都没有**改写现有 bounds。 */
    XgRectF readback;
    CHECK_EQ(askBounds(scene.root, &readback), static_cast<long long>(XG_OK));
    CHECK_EQ(memcmp(&readback, &sentinel, sizeof(XgRectF)), 0);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 四、**核心边界**：受布局管辖的子项 ⇒ 布局求解**覆盖**宿主写的值
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(SetBounds, LayoutManagedChildIsOverwrittenByLayoutSolve) {
    Scene scene;
    CHECK_EQ(buildScene(&scene), static_cast<long long>(XG_OK));

    /* 先跑一遍布局 ⇒ 受管子项拿到布局算出的几何。 */
    CHECK_EQ(solveScene(&scene), static_cast<long long>(XG_OK));
    XgRectF laid;
    CHECK_EQ(askBounds(scene.managed, &laid), static_cast<long long>(XG_OK));
    /* 手算基准：起点对齐 ＋ basis 60 ⇒ x=0、宽=60。 */
    CHECK_NEAR(laid.origin.x, 0.0, 1e-3);
    CHECK_NEAR(laid.size.width, kManagedBasis, 1e-3);

    /* 宿主对**受管子项**写矩形：契约是"**不报错**，但会被布局覆盖"。 */
    const XgRectF hostile = XgRectF_Make(77.0f, 88.0f, 33.0f, 44.0f);
    CHECK_EQ(XgWidget_SetBounds(scene.managed, &hostile), static_cast<long long>(XG_OK));
    XgRectF afterSet;
    CHECK_EQ(askBounds(scene.managed, &afterSet), static_cast<long long>(XG_OK));
    /* 写确实生效了（否则"被覆盖"这条断言就是空洞的：没写进去自然不会被覆盖）。 */
    CHECK_EQ(memcmp(&afterSet, &hostile, sizeof(XgRectF)), 0);

    /* ⚠ **决定性断言**：下一次布局求解 ⇒ 布局的值**覆盖**宿主写的值。 */
    CHECK_EQ(solveScene(&scene), static_cast<long long>(XG_OK));
    XgRectF afterSolve;
    CHECK_EQ(askBounds(scene.managed, &afterSolve), static_cast<long long>(XG_OK));
    CHECK_NEAR(afterSolve.origin.x, 0.0, 1e-3);
    CHECK_NEAR(afterSolve.size.width, kManagedBasis, 1e-3);
    /* 宿主写的那个值**不得**残留。 */
    CHECK_NE(memcmp(&afterSolve, &hostile, sizeof(XgRectF)), 0);
}
