/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestProgress.cpp
 *  模块:   tests（单元测试） / widget/progress（进度条控件）
 *  职责:   进度条控件的范围/取值/不确定态、状态机、错误路径与默认绘制的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/ProgressImpl.h`
 *      与 `Widget/Internal/WidgetCore.h`——前者提供默认绘制入口，后者提供
 *      **布置**入口（布局引擎尚未落地，控件没有矩形就没有可画的区域）。
 *
 *      **负例为何非空转**（E2-3 组的变异验证法）：每条负例都配一条**同形正例**——
 *      同一入口、同一参数形状，只把"非法值"换成"合法值"，断言正例成功且**状态
 *      确实变了**。若把校验改成"恒返回无问题"，正例会因状态未变而红，负例即失去
 *      判别力。
 *
 *      **"范围收窄夹值"与"写入越界报错"是两件事**：前者是系统替你改（不报错），
 *      后者是你的数据错了（报错）。两条各有断言，避免把其中一条的实现套到另一条。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Progress/Widget 公共头）、widget/internal/progressimpl、
 *          widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 进度条控件真实实现）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/Controls/Chrome/ProgressImpl.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Progress.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 创建一个进度条控件（游离）。
XgWidget makeProgress() {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(XG_WIDGET_KIND_PROGRESS, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 销毁一个控件（立即销毁 ⇒ 句柄随即悬空）。
void destroyWidget(XgWidget widget) {
    (void)XgWidget_DestroyNow(widget);
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(Progress, DefaultsMatchFrozenContract) {
    XgWidget widget = makeProgress();

    int64_t minimum = -1;
    int64_t maximum = -1;
    CHECK_EQ(XgProgress_AskRange(widget, &minimum, &maximum), XG_OK);
    CHECK_EQ(minimum, 0);
    CHECK_EQ(maximum, 100);

    int64_t value = -1;
    CHECK_EQ(XgProgress_AskValue(widget, &value), XG_OK);
    CHECK_EQ(value, 0);

    bool indeterminate = true;
    CHECK_EQ(XgProgress_AskIndeterminate(widget, &indeterminate), XG_OK);
    CHECK_EQ(indeterminate, 0);

    float fraction = -1.0f;
    CHECK_EQ(XgProgress_AskFraction(widget, &fraction), XG_OK);
    CHECK_NEAR(fraction, 0.0f, 0.001);
    destroyWidget(widget);
}

XG_TEST(Progress, RangeAndValueRoundTrip) {
    XgWidget widget = makeProgress();

    CHECK_EQ(XgProgress_SetRange(widget, 10, 50), XG_OK);
    int64_t minimum = 0;
    int64_t maximum = 0;
    CHECK_EQ(XgProgress_AskRange(widget, &minimum, &maximum), XG_OK);
    CHECK_EQ(minimum, 10);
    CHECK_EQ(maximum, 50);

    CHECK_EQ(XgProgress_SetValue(widget, 30), XG_OK);
    int64_t value = 0;
    CHECK_EQ(XgProgress_AskValue(widget, &value), XG_OK);
    CHECK_EQ(value, 30);

    float fraction = 0.0f;
    CHECK_EQ(XgProgress_AskFraction(widget, &fraction), XG_OK);
    /* (30-10) / (50-10) = 0.5 */
    CHECK_NEAR(fraction, 0.5f, 0.001);
    destroyWidget(widget);
}

XG_TEST(Progress, RangeChangeClampsValueInsteadOfFailing) {
    XgWidget widget = makeProgress();

    CHECK_EQ(XgProgress_SetRange(widget, 0, 100), XG_OK);
    CHECK_EQ(XgProgress_SetValue(widget, 80), XG_OK);
    /* 范围收窄 ⇒ 当前值被夹到新范围内（**不报错**） */
    CHECK_EQ(XgProgress_SetRange(widget, 0, 50), XG_OK);
    int64_t value = 0;
    CHECK_EQ(XgProgress_AskValue(widget, &value), XG_OK);
    CHECK_EQ(value, 50);
    destroyWidget(widget);
}

XG_TEST(Progress, IndeterminateDrivesBusyState) {
    XgWidget widget = makeProgress();

    CHECK_EQ(XgProgress_SetIndeterminate(widget, true), XG_OK);
    bool indeterminate = false;
    CHECK_EQ(XgProgress_AskIndeterminate(widget, &indeterminate), XG_OK);
    CHECK_EQ(indeterminate, 1);

    /* 状态机联动：不确定态 ⇔ XG_STATE_BUSY（09 篇 §4.2 的 T17） */
    uint32_t bits = XG_STATE_NONE;
    CHECK_EQ(XgInteraction_AskState(widget, &bits), XG_OK);
    CHECK((bits & XG_STATE_BUSY) != 0u);

    /* 不确定态下当前值无意义 ⇒ 比例恒为 0 */
    float fraction = 1.0f;
    CHECK_EQ(XgProgress_AskFraction(widget, &fraction), XG_OK);
    CHECK_NEAR(fraction, 0.0f, 0.001);

    /* 退出不确定态 ⇒ 清 BUSY 位 */
    CHECK_EQ(XgProgress_SetIndeterminate(widget, false), XG_OK);
    CHECK_EQ(XgInteraction_AskState(widget, &bits), XG_OK);
    CHECK((bits & XG_STATE_BUSY) == 0u);
    destroyWidget(widget);
}

XG_TEST(Progress, SinglePointRangeYieldsFullFraction) {
    XgWidget widget = makeProgress();
    CHECK_EQ(XgProgress_SetRange(widget, 5, 5), XG_OK);
    float fraction = 0.0f;
    CHECK_EQ(XgProgress_AskFraction(widget, &fraction), XG_OK);
    /* 范围退化为单点 ⇒ 视为已完成 */
    CHECK_NEAR(fraction, 1.0f, 0.001);
    destroyWidget(widget);
}

/* ── 负例（每条都配同形正例，说明校验非空转） ─────────────────────────── */

XG_TEST(Progress, InvertedRangeIsRejectedButValidRangeIsNot) {
    XgWidget widget = makeProgress();

    /* 负例：最大值小于最小值 */
    CHECK_EQ(XgProgress_SetRange(widget, 10, 5), XG_BAD_PARAM);
    /* 同形正例：合法范围必须成功**且范围确实变了**——
       若把校验改成"恒返回无问题"，本断言会因范围未变而红 ⇒ 负例非空转 */
    CHECK_EQ(XgProgress_SetRange(widget, 5, 10), XG_OK);
    int64_t minimum = 0;
    int64_t maximum = 0;
    CHECK_EQ(XgProgress_AskRange(widget, &minimum, &maximum), XG_OK);
    CHECK_EQ(minimum, 5);
    CHECK_EQ(maximum, 10);
    destroyWidget(widget);
}

XG_TEST(Progress, OutOfRangeValueIsRejectedButInRangeValueIsNot) {
    XgWidget widget = makeProgress();

    CHECK_EQ(XgProgress_SetRange(widget, 0, 100), XG_OK);
    /* 负例：越界写入（不静默截断） */
    CHECK_EQ(XgProgress_SetValue(widget, 101), XG_RANGE);
    /* 同形正例：合法值必须成功**且值确实变了** */
    CHECK_EQ(XgProgress_SetValue(widget, 42), XG_OK);
    int64_t value = 0;
    CHECK_EQ(XgProgress_AskValue(widget, &value), XG_OK);
    CHECK_EQ(value, 42);
    destroyWidget(widget);
}

XG_TEST(Progress, NullOutParamsAndForeignKindsAreRejected) {
    XgWidget widget = makeProgress();

    CHECK_EQ(XgProgress_AskRange(widget, nullptr, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgProgress_AskValue(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgProgress_AskIndeterminate(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgProgress_AskFraction(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgProgress_SetRange(XG_HANDLE_NULL, 0, 1), XG_BAD_PARAM);
    /* 种类不符的控件 */
    XgWidget label = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &label), XG_OK);
    int64_t value = 0;
    CHECK_EQ(XgProgress_AskValue(label, &value), XG_BAD_PARAM);
    destroyWidget(label);
    destroyWidget(widget);
}

/* ── 悬空句柄与线程亲和 ───────────────────────────────────────────────── */

XG_TEST(Progress, StaleHandleIsRejected) {
    XgWidget widget = makeProgress();
    destroyWidget(widget);
    int64_t value = 0;
    CHECK_EQ(XgProgress_AskValue(widget, &value), XG_STALE_HANDLE);
}

XG_TEST(Progress, CrossThreadAccessIsRejected) {
    XgWidget widget = makeProgress();
    XgStatus observed = XG_OK;
    std::thread worker([widget, &observed]() {
        float fraction = 0.0f;
        observed = XgProgress_AskFraction(widget, &fraction);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
    destroyWidget(widget);
}

/* ── 四件套：默认绘制 ─────────────────────────────────────────────────── */

XG_TEST(Progress, DefaultPaintEmitsGeometry) {
    XgWidget widget = makeProgress();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 200.0f, 12.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);
    CHECK_EQ(XgProgress_SetRange(widget, 0, 100), XG_OK);
    CHECK_EQ(XgProgress_SetValue(widget, 50), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);
    XgRectF clip = XgRectF_Make(0.0f, 0.0f, 200.0f, 12.0f);
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &clip;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    CHECK_EQ(XgIProgress_DefaultPaint(widget, &ctx, nullptr), XG_OK);
    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 轨道 + 已填充段 ⇒ 至少两条填充矩形命令 */
    CHECK(count >= 2u);
    XgArena_Destroy(arena);
    destroyWidget(widget);
}
