/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestSeparator.cpp
 *  模块:   tests（单元测试） / widget/separator（分隔线控件）
 *  职责:   分隔线控件的方向/厚度/可拖状态、错误路径与默认绘制的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/SeparatorImpl.h`
 *      与 `Widget/Internal/WidgetCore.h`——前者提供默认绘制入口（公共面没有
 *      "绘制一次看看画了什么"的口子），后者提供**布置**入口（布局引擎尚未落地，
 *      控件没有矩形就没有可画的区域）。这不是偷懒：默认绘制若不被断言，就只是
 *      "看起来实现了"。
 *
 *      **负例为何非空转**（E2-3 组的变异验证法）：每条负例都配一条**同形正例**——
 *      同一入口、同一参数形状，只把"非法值"换成"合法值"，断言正例成功且**状态
 *      确实变了**。若把校验改成"恒返回无问题"，正例会因状态未变而红，负例即失去
 *      判别力。逐条说明见各用例注释。
 *
 *      **"有效厚度"不是回声**：`XgSeparator_AskThickness()` 返回的是**几何量**
 *      （显式值；为 0 时取样式默认 1.0），不是"0"这个哨兵。故负例断言的是
 *      "显式 0 ⇒ 拿到默认 1.0"，而不是"写什么读什么"。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Separator/Widget 公共头）、widget/internal/separatorimpl、
 *          widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 分隔线控件真实实现）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/NoSanitizeEnum.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/Controls/Chrome/SeparatorImpl.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Separator.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 创建一个分隔线控件（游离）。
XgWidget makeSeparator() {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(XG_WIDGET_KIND_SEPARATOR, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 销毁一个控件（立即销毁 ⇒ 句柄随即悬空）。
void destroyWidget(XgWidget widget) {
    (void)XgWidget_DestroyNow(widget);
}

/// 造一个非法枚举值（绕过编译期的枚举范围检查：范围外的字面量转换是 UB）。
///
/// @tparam E 枚举类型。
/// @param[in] raw 原始位值。
/// @return 位值为 raw 的枚举值。
/// ⚠ **必须整体 no_sanitize("undefined")**：越界枚举值按 C++ 标准就是 UB，UBSan
///   的 enum 检查会报"load of value 7, which is not a valid value for type"——
///   而本用例要验证的恰恰是"收到范围外的取值必须被拒"⇒ 这个 UB 是**被测行为
///   本身**，不是缺陷。故把产生与传递该值的代码整体排除出 UBSan。
template <typename E>
XGUI_TEST_NO_SANITIZE_ENUM E invalidEnum(int32_t raw) {
    E value;
    memcpy(&value, &raw, sizeof(value));
    return value;
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(Separator, DefaultsMatchFrozenContract) {
    XgWidget widget = makeSeparator();
    CHECK(widget != XG_HANDLE_NULL);

    XgSeparatorOrientation orientation = XG_SEPARATOR_ORIENTATION_VERTICAL;
    CHECK_EQ(XgSeparator_AskOrientation(widget, &orientation), XG_OK);
    /* 默认方向 = 水平 */
    CHECK_EQ(orientation, XG_SEPARATOR_ORIENTATION_HORIZONTAL);

    float thickness = -1.0f;
    CHECK_EQ(XgSeparator_AskThickness(widget, &thickness), XG_OK);
    /* 默认厚度 = 样式默认（SEPARATOR 的 HEIGHT 默认 1.0 逻辑像素） */
    CHECK_NEAR(thickness, 1.0f, 0.001);

    bool draggable = true;
    CHECK_EQ(XgSeparator_AskDraggable(widget, &draggable), XG_OK);
    CHECK_EQ(draggable, 0);
    destroyWidget(widget);
}

XG_TEST(Separator, OrientationAndThicknessRoundTrip) {
    XgWidget widget = makeSeparator();

    CHECK_EQ(XgSeparator_SetOrientation(widget, XG_SEPARATOR_ORIENTATION_VERTICAL), XG_OK);
    XgSeparatorOrientation orientation = XG_SEPARATOR_ORIENTATION_HORIZONTAL;
    CHECK_EQ(XgSeparator_AskOrientation(widget, &orientation), XG_OK);
    CHECK_EQ(orientation, XG_SEPARATOR_ORIENTATION_VERTICAL);

    CHECK_EQ(XgSeparator_SetThickness(widget, 3.5f), XG_OK);
    float thickness = 0.0f;
    CHECK_EQ(XgSeparator_AskThickness(widget, &thickness), XG_OK);
    CHECK_NEAR(thickness, 3.5f, 0.001);

    CHECK_EQ(XgSeparator_SetDraggable(widget, true), XG_OK);
    bool draggable = false;
    CHECK_EQ(XgSeparator_AskDraggable(widget, &draggable), XG_OK);
    CHECK_EQ(draggable, 1);
    destroyWidget(widget);
}

/* ── 负例（每条都配同形正例，说明校验非空转） ─────────────────────────── */

XG_TEST(Separator, InvalidOrientationIsRejectedButValidOneIsNot) {
    XgWidget widget = makeSeparator();

    /* 负例：非法枚举值 */
    CHECK_EQ(XgSeparator_SetOrientation(widget, invalidEnum<XgSeparatorOrientation>(7)), XG_BAD_PARAM);
    /* 同形正例：合法枚举值必须成功**且状态确实改变**——
       若把校验改成"恒返回无问题"，本断言会因方向未变而红 ⇒ 负例非空转 */
    CHECK_EQ(XgSeparator_SetOrientation(widget, XG_SEPARATOR_ORIENTATION_VERTICAL), XG_OK);
    XgSeparatorOrientation orientation = XG_SEPARATOR_ORIENTATION_HORIZONTAL;
    CHECK_EQ(XgSeparator_AskOrientation(widget, &orientation), XG_OK);
    CHECK_EQ(orientation, XG_SEPARATOR_ORIENTATION_VERTICAL);
    destroyWidget(widget);
}

XG_TEST(Separator, NegativeThicknessIsRejectedButZeroFallsBackToStyleDefault) {
    XgWidget widget = makeSeparator();

    /* 负例：负厚度 */
    CHECK_EQ(XgSeparator_SetThickness(widget, -1.0f), XG_BAD_PARAM);
    /* 同形正例：0 是合法输入，但**有效厚度**应回落到样式默认 1.0，
       而不是回声 0 —— 断言"读到 1.0"才能证明负例的校验分支真的被走到 */
    CHECK_EQ(XgSeparator_SetThickness(widget, 0.0f), XG_OK);
    float thickness = 0.0f;
    CHECK_EQ(XgSeparator_AskThickness(widget, &thickness), XG_OK);
    CHECK_NEAR(thickness, 1.0f, 0.001);
    destroyWidget(widget);
}

XG_TEST(Separator, NullOutParamsAndForeignKindsAreRejected) {
    XgWidget widget = makeSeparator();

    /* 空出参 */
    CHECK_EQ(XgSeparator_AskOrientation(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgSeparator_AskThickness(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgSeparator_AskDraggable(widget, nullptr), XG_BAD_PARAM);
    /* 空句柄 */
    CHECK_EQ(XgSeparator_SetOrientation(XG_HANDLE_NULL, XG_SEPARATOR_ORIENTATION_HORIZONTAL),
             XG_BAD_PARAM);
    /* 种类不符的控件（不是分隔线） */
    XgWidget label = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &label), XG_OK);
    CHECK_EQ(XgSeparator_SetOrientation(label, XG_SEPARATOR_ORIENTATION_VERTICAL), XG_BAD_PARAM);
    CHECK_EQ(XgSeparator_AskDraggable(label, nullptr), XG_BAD_PARAM);
    destroyWidget(label);
    destroyWidget(widget);
}

/* ── 悬空句柄与线程亲和 ───────────────────────────────────────────────── */

XG_TEST(Separator, StaleHandleIsRejected) {
    XgWidget widget = makeSeparator();
    destroyWidget(widget);
    XgSeparatorOrientation orientation = XG_SEPARATOR_ORIENTATION_HORIZONTAL;
    /* 控件已销毁 ⇒ 句柄悬空（世代号不匹配） */
    CHECK_EQ(XgSeparator_AskOrientation(widget, &orientation), XG_STALE_HANDLE);
}

XG_TEST(Separator, CrossThreadAccessIsRejected) {
    XgWidget widget = makeSeparator();
    XgStatus observed = XG_OK;
    std::thread worker([widget, &observed]() {
        float thickness = 0.0f;
        observed = XgSeparator_AskThickness(widget, &thickness);
    });
    worker.join();
    /* 亲和违例是可判定的错误码，不是 UB */
    CHECK_EQ(observed, XG_WRONG_THREAD);
    destroyWidget(widget);
}

/* ── 四件套：默认绘制 ─────────────────────────────────────────────────── */

XG_TEST(Separator, DefaultPaintEmitsGeometry) {
    XgWidget widget = makeSeparator();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 120.0f, 20.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);
    XgRectF clip = XgRectF_Make(0.0f, 0.0f, 120.0f, 20.0f);
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &clip;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    CHECK_EQ(XgISeparator_DefaultPaint(widget, &ctx, nullptr), XG_OK);
    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 默认绘制**真的画了东西**：至少一条填充矩形命令。
       若默认绘制退化为空实现，本断言会红 ⇒ "四件套"不是纸面承诺 */
    CHECK(count >= 1u);
    XgArena_Destroy(arena);
    destroyWidget(widget);
}
