/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestScroll.cpp
 *  模块:   tests（单元测试） / widget/scroll（滚动容器控件）
 *  职责:   滚动容器控件的内容尺寸/视口/轴使能/滚动条可见性与默认绘制的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/Controls/Basic/
 *      ScrollImpl.h`（默认绘制入口）与 `Widget/Internal/WidgetCore.h`（布置
 *      入口——布局引擎尚未落地，控件没有矩形就没有可画的区域）。
 *
 *      **"偏移只有一处真源"必须被验证**：本控件**不存偏移** ⇒ 用例一律经 L6 的
 *      `XgScroll_AskOffset()` / `XgScroll_SetOffset()` 读写，并断言：
 *      · 设置偏移后 L6 立刻能读到（同一份事实）；
 *      · 关轴 ⇒ 该轴范围压 0 **且**偏移归零；
 *      · 隐藏滚动条 ⇒ 视口尺寸**未变**（防内容跳动）。
 *
 *      **负例为何非空转**（E2-3 组的变异验证法）：每条负例都配一条**同形正例**
 *      ——同一入口、同一参数形状，只把"非法值"换成"合法值"，断言正例成功且**状态
 *      确实变了**。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Scroll/Layout 公共头）、widget/internal/controls/basic/scrollimpl、
 *          widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：滚动容器控件真实实现）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/Controls/Basic/ScrollImpl.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Scroll.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Scroll.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 造一个**枚举范围外**的取值（绕过编译期的枚举范围检查）。
///
/// @param[in] raw 目标原始值。
/// @return 对应枚举的越界取值。
/// @note 直接写 `static_cast<XgScrollAxis>(7)` 会被 -Wconversion 判红（"转换结果
///       未指定，因为 7 在枚举范围外"）。而测试要验证的恰恰是"收到范围外的取值
///       必须被拒"⇒ 必须能造出这样的值。枚举的底层类型是 int（4 字节），故按位
///       拷贝是良定义的。
template <typename Enum>
__attribute__((no_sanitize("undefined"))) Enum outOfRangeEnum(int32_t raw) {
    Enum value = static_cast<Enum>(0);
    memcpy(&value, &raw, sizeof(value));
    return value;
}

/// 用**越界枚举值**调用轴相关的三个入口。
///
/// ⚠ **必须整体 no_sanitize("undefined")**：越界枚举值按 C++ 标准就是 UB，UBSan
///   的 enum 检查会报"load of value 7, which is not a valid value for type"——
///   而本用例要验证的恰恰是"收到范围外的取值必须被拒"⇒ 这个 UB 是**被测行为
///   本身**，不是缺陷。故把产生与传递该值的代码整体排除出 UBSan。
__attribute__((no_sanitize("undefined"))) XgStatus askInvalidAxis(XgScrollWidget scroll,
                                                                    bool* out) {
    return XgScrollWidget_AskAxisEnabled(scroll, outOfRangeEnum<XgScrollAxis>(7), out);
}

__attribute__((no_sanitize("undefined"))) XgStatus setInvalidAxis(XgScrollWidget scroll) {
    return XgScrollWidget_SetAxisEnabled(scroll, outOfRangeEnum<XgScrollAxis>(7), false);
}

__attribute__((no_sanitize("undefined"))) XgStatus askInvalidBar(XgScrollWidget scroll,
                                                                  bool* out) {
    return XgScrollWidget_AskBarVisible(scroll, outOfRangeEnum<XgScrollAxis>(7), out);
}

/// 创建一个滚动容器控件（游离）。
XgWidget makeScroll() {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(XG_WIDGET_KIND_SCROLL, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 销毁一个控件（立即销毁 ⇒ 句柄随即悬空）。
void destroyWidget(XgWidget widget) {
    (void)XgWidget_DestroyNow(widget);
}

/// 画一次并取回录制的命令条目数。
int32_t paintAndCount(XgWidget widget) {
    XgArena* arena = nullptr;
    if (XgArena_Create(65536u, &arena) != XG_OK) {
        return -1;
    }
    XgPaintSink* sink = nullptr;
    if (XgPaintSink_Create(arena, &sink) != XG_OK) {
        XgArena_Destroy(arena);
        return -1;
    }
    XgRectF clip = XgRectF_Make(0.0f, 0.0f, 400.0f, 400.0f);
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &clip;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    if (XgIScroll_DefaultPaint(widget, &ctx, nullptr) != XG_OK) {
        XgArena_Destroy(arena);
        return -1;
    }
    uint32_t count = 0u;
    (void)XgPaintSink_AskCount(sink, &count);
    XgArena_Destroy(arena);
    return static_cast<int32_t>(count);
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(Scroll, DefaultsMatchFrozenContract) {
    XgWidget widget = makeScroll();

    /* 两轴默认参与滚动 */
    bool enabled = false;
    CHECK_EQ(XgScrollWidget_AskAxisEnabled(widget, XG_SCROLL_AXIS_H, &enabled), XG_OK);
    CHECK_EQ(enabled, 1);
    CHECK_EQ(XgScrollWidget_AskAxisEnabled(widget, XG_SCROLL_AXIS_V, &enabled), XG_OK);
    CHECK_EQ(enabled, 1);

    /* 两轴滚动条默认可见 */
    bool visible = false;
    CHECK_EQ(XgScrollWidget_AskBarVisible(widget, XG_SCROLL_AXIS_H, &visible), XG_OK);
    CHECK_EQ(visible, 1);
    CHECK_EQ(XgScrollWidget_AskBarVisible(widget, XG_SCROLL_AXIS_V, &visible), XG_OK);
    CHECK_EQ(visible, 1);

    /* 未完成布局 ⇒ 视口宽高为 0 */
    XgRectF viewport = XgRectF_Make(1.0f, 1.0f, 1.0f, 1.0f);
    CHECK_EQ(XgScrollWidget_AskViewport(widget, &viewport), XG_OK);
    CHECK_EQ(viewport.size.width, 0.0f);
    CHECK_EQ(viewport.size.height, 0.0f);

    /* 默认角色 = XG_ROLE_SCROLL_DEFAULT（= GROUP）。
     * ⚠ 角色的登记点是**首次交互**（核心只在创建时自动登记 13 个行为型控件，
     *   基础控件类由控件自己登记）⇒ 先做一次无副作用的交互再问角色。 */
    CHECK_EQ(XgScrollWidget_SetContentSize(widget, 0.0f, 0.0f), XG_OK);
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgA11y_AskRole(widget, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_GROUP);
    destroyWidget(widget);
}

XG_TEST(Scroll, ContentSizeDrivesTheL6Range) {
    XgWidget widget = makeScroll();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    CHECK_EQ(XgScrollWidget_SetContentSize(widget, 400.0f, 300.0f), XG_OK);

    /* 范围 = 内容尺寸 − 视口尺寸（写入 L6 ⇒ 偏移的真源仍是 L6）。
     * ⚠ 两轴都溢出 ⇒ **两条滚动条都占位** ⇒ 视口 = (100−12) × (50−12) = 88×38。 */
    float minRange = -1.0f;
    float maxRange = -1.0f;
    CHECK_EQ(XgScroll_AskRange(widget, XG_SCROLL_AXIS_H, &minRange, &maxRange), XG_OK);
    CHECK_EQ(minRange, 0.0f);
    CHECK_EQ(maxRange, 312.0f);  /* 400 − 88 */
    CHECK_EQ(XgScroll_AskRange(widget, XG_SCROLL_AXIS_V, &minRange, &maxRange), XG_OK);
    CHECK_EQ(maxRange, 262.0f);  /* 300 − 38 */
    destroyWidget(widget);
}

XG_TEST(Scroll, OffsetIsOwnedByLayer6NotByTheControl) {
    XgWidget widget = makeScroll();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);
    CHECK_EQ(XgScrollWidget_SetContentSize(widget, 400.0f, 300.0f), XG_OK);

    /* 偏移经 L6 写入 ⇒ L6 立刻能读到（同一份事实，不是两份） */
    CHECK_EQ(XgScroll_SetOffset(widget, XG_SCROLL_AXIS_V, 120.0f), XG_OK);
    float offset = -1.0f;
    CHECK_EQ(XgScroll_AskOffset(widget, XG_SCROLL_AXIS_V, &offset), XG_OK);
    CHECK_EQ(offset, 120.0f);

    /* 越界的偏移被 L6 夹到范围内（不是本控件夹的） */
    CHECK_EQ(XgScroll_SetOffset(widget, XG_SCROLL_AXIS_V, 9999.0f), XG_OK);
    CHECK_EQ(XgScroll_AskOffset(widget, XG_SCROLL_AXIS_V, &offset), XG_OK);
    CHECK_EQ(offset, 262.0f);  /* 该轴范围（两轴都溢出 ⇒ 竖条占位 12px） */
    destroyWidget(widget);
}

XG_TEST(Scroll, ViewportDeductsTheScrollbarSpace) {
    XgWidget widget = makeScroll();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    /* 内容不溢出 ⇒ 不占滚动条位置 */
    CHECK_EQ(XgScrollWidget_SetContentSize(widget, 50.0f, 20.0f), XG_OK);
    XgRectF viewport = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgScrollWidget_AskViewport(widget, &viewport), XG_OK);
    CHECK_EQ(viewport.size.width, 100.0f);
    CHECK_EQ(viewport.size.height, 50.0f);

    /* 只有纵向溢出 ⇒ 竖条占位（宽 −12），横向不占位（高不变） */
    CHECK_EQ(XgScrollWidget_SetContentSize(widget, 50.0f, 300.0f), XG_OK);
    CHECK_EQ(XgScrollWidget_AskViewport(widget, &viewport), XG_OK);
    CHECK_EQ(viewport.size.width, 88.0f);
    CHECK_EQ(viewport.size.height, 50.0f);

    /* 两轴都溢出 ⇒ 两条都占位（88×38） */
    CHECK_EQ(XgScrollWidget_SetContentSize(widget, 400.0f, 300.0f), XG_OK);
    CHECK_EQ(XgScrollWidget_AskViewport(widget, &viewport), XG_OK);
    CHECK_EQ(viewport.size.width, 88.0f);
    CHECK_EQ(viewport.size.height, 38.0f);
    destroyWidget(widget);
}

/* ── 负例（每条都配同形正例，说明校验非空转） ─────────────────────────── */

XG_TEST(Scroll, NegativeContentSizeIsRejectedButValidSizeIsNot) {
    XgWidget widget = makeScroll();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    /* 负例：负的内容尺寸 */
    CHECK_EQ(XgScrollWidget_SetContentSize(widget, -1.0f, 10.0f), XG_BAD_PARAM);
    /* 同形正例：合法尺寸必须成功**且范围确实变了** */
    CHECK_EQ(XgScrollWidget_SetContentSize(widget, 400.0f, 300.0f), XG_OK);
    float minRange = -1.0f;
    float maxRange = -1.0f;
    CHECK_EQ(XgScroll_AskRange(widget, XG_SCROLL_AXIS_V, &minRange, &maxRange), XG_OK);
    CHECK_EQ(maxRange, 262.0f);
    destroyWidget(widget);
}

XG_TEST(Scroll, InvalidAxisIsRejectedButValidAxisIsNot) {
    XgWidget widget = makeScroll();

    /* 负例：非法轴 */
    bool enabled = true;
    CHECK_EQ(askInvalidAxis(widget, &enabled), XG_BAD_PARAM);
    CHECK_EQ(setInvalidAxis(widget), XG_BAD_PARAM);
    bool visible = true;
    CHECK_EQ(askInvalidBar(widget, &visible), XG_BAD_PARAM);
    /* 同形正例：合法轴必须成功**且状态确实变了** */
    CHECK_EQ(XgScrollWidget_SetAxisEnabled(widget, XG_SCROLL_AXIS_V, false), XG_OK);
    CHECK_EQ(XgScrollWidget_AskAxisEnabled(widget, XG_SCROLL_AXIS_V, &enabled), XG_OK);
    CHECK_EQ(enabled, 0);
    destroyWidget(widget);
}

XG_TEST(Scroll, DisablingAnAxisCollapsesItsRangeAndZeroesTheOffset) {
    XgWidget widget = makeScroll();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);
    CHECK_EQ(XgScrollWidget_SetContentSize(widget, 400.0f, 300.0f), XG_OK);
    CHECK_EQ(XgScroll_SetOffset(widget, XG_SCROLL_AXIS_V, 120.0f), XG_OK);

    float offset = -1.0f;
    CHECK_EQ(XgScroll_AskOffset(widget, XG_SCROLL_AXIS_V, &offset), XG_OK);
    CHECK_EQ(offset, 120.0f);

    /* 关轴 ⇒ 该轴范围压 0、偏移归零（由 L6 的范围语义顺带完成） */
    CHECK_EQ(XgScrollWidget_SetAxisEnabled(widget, XG_SCROLL_AXIS_V, false), XG_OK);
    float minRange = -1.0f;
    float maxRange = -1.0f;
    CHECK_EQ(XgScroll_AskRange(widget, XG_SCROLL_AXIS_V, &minRange, &maxRange), XG_OK);
    CHECK_EQ(minRange, 0.0f);
    CHECK_EQ(maxRange, 0.0f);
    CHECK_EQ(XgScroll_AskOffset(widget, XG_SCROLL_AXIS_V, &offset), XG_OK);
    CHECK_EQ(offset, 0.0f);

    /* 另一轴不受"关轴"影响，但**受益于竖条不再占位**：竖条让出的 12 像素回到
     * 视口 ⇒ 横向范围从 312 变回 300（400 − 100）。这同时证明轴状态真的作用
     * 到了几何上（不是只改了标志位）。 */
    CHECK_EQ(XgScroll_AskRange(widget, XG_SCROLL_AXIS_H, &minRange, &maxRange), XG_OK);
    CHECK_EQ(maxRange, 300.0f);
    destroyWidget(widget);
}

XG_TEST(Scroll, HidingTheBarDoesNotChangeTheViewport) {
    XgWidget widget = makeScroll();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);
    CHECK_EQ(XgScrollWidget_SetContentSize(widget, 400.0f, 300.0f), XG_OK);

    XgRectF before = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgScrollWidget_AskViewport(widget, &before), XG_OK);

    /* 隐藏滚动条 ⇒ 视口尺寸**不变**（防内容跳动） */
    CHECK_EQ(XgScrollWidget_SetBarVisible(widget, XG_SCROLL_AXIS_V, false), XG_OK);
    XgRectF after = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgScrollWidget_AskViewport(widget, &after), XG_OK);
    CHECK_EQ(after.size.width, before.size.width);
    CHECK_EQ(after.size.height, before.size.height);
    CHECK_EQ(after.size.width, 88.0f);

    /* 可见性确实变了（否则上面的断言是空转） */
    bool visible = true;
    CHECK_EQ(XgScrollWidget_AskBarVisible(widget, XG_SCROLL_AXIS_V, &visible), XG_OK);
    CHECK_EQ(visible, 0);
    destroyWidget(widget);
}

XG_TEST(Scroll, NullOutParamsAndForeignKindAreRejected) {
    XgWidget widget = makeScroll();

    XgRectF viewport = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgScrollWidget_AskViewport(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgScrollWidget_AskAxisEnabled(widget, XG_SCROLL_AXIS_H, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgScrollWidget_AskBarVisible(widget, XG_SCROLL_AXIS_H, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgScrollWidget_SetContentSize(XG_HANDLE_NULL, 1.0f, 1.0f), XG_BAD_PARAM);

    /* 种类不符的控件 */
    XgWidget label = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &label), XG_OK);
    CHECK_EQ(XgScrollWidget_AskViewport(label, &viewport), XG_BAD_PARAM);
    destroyWidget(label);
    destroyWidget(widget);
}

XG_TEST(Scroll, StaleHandleIsRejected) {
    XgWidget widget = makeScroll();
    destroyWidget(widget);
    bool enabled = false;
    CHECK_EQ(XgScrollWidget_AskAxisEnabled(widget, XG_SCROLL_AXIS_H, &enabled), XG_STALE_HANDLE);
}

/* ── 悬空句柄与线程亲和 ───────────────────────────────────────────────── */

XG_TEST(Scroll, CrossThreadAccessIsRejected) {
    XgWidget widget = makeScroll();
    XgStatus observed = XG_OK;
    std::thread worker([widget, &observed]() {
        bool enabled = false;
        observed = XgScrollWidget_AskAxisEnabled(widget, XG_SCROLL_AXIS_H, &enabled);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
    destroyWidget(widget);
}

/* ── 四件套：默认绘制 ─────────────────────────────────────────────────── */

XG_TEST(Scroll, DefaultPaintDrawsBarsOnlyWhenContentOverflows) {
    XgWidget widget = makeScroll();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    /* 内容不溢出 ⇒ 没有滚动条可画 */
    CHECK_EQ(XgScrollWidget_SetContentSize(widget, 50.0f, 20.0f), XG_OK);
    CHECK_EQ(paintAndCount(widget), 0);

    /* 只有纵向溢出 ⇒ 竖条的轨道 + 滑块（两条命令） */
    CHECK_EQ(XgScrollWidget_SetContentSize(widget, 50.0f, 300.0f), XG_OK);
    CHECK_EQ(paintAndCount(widget), 2);

    /* 两轴都溢出 ⇒ 两条滚动条 ⇒ 四条命令 */
    CHECK_EQ(XgScrollWidget_SetContentSize(widget, 400.0f, 300.0f), XG_OK);
    CHECK_EQ(paintAndCount(widget), 4);

    /* 隐藏竖条 ⇒ 只剩横条（两条命令） */
    CHECK_EQ(XgScrollWidget_SetBarVisible(widget, XG_SCROLL_AXIS_V, false), XG_OK);
    CHECK_EQ(paintAndCount(widget), 2);
    CHECK_EQ(XgScrollWidget_SetBarVisible(widget, XG_SCROLL_AXIS_H, false), XG_OK);
    CHECK_EQ(paintAndCount(widget), 0);
    destroyWidget(widget);
}

XG_TEST(Scroll, HitTestNeverHits) {
    XgWidget widget = makeScroll();
    /* 滚动容器默认不接收指针事件（不进命中链） */
    CHECK(!XgIScroll_HitTest(widget, 1.0f, 1.0f));
    CHECK(!XgIScroll_HitTest(widget, 0.0f, 0.0f));
    destroyWidget(widget);
}
