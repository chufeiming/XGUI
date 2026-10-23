/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestSlider.cpp
 *  模块:   tests（单元测试） / widget/basic（滑块）
 *  职责:   滑块的范围/步长/值/方向/拖动开关与值变更回调的断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/Controls/Basic/
 *      SliderImpl.h`（内部私有头），因而能调用"用户调整"派发口
 *      `XgISlider_AdjustValue()`。
 *      **"夹值 vs 报错"是两件事**：范围收窄把当前值**夹**到新范围（不报错），
 *      显式写入越界值则返回 `XG_RANGE`（**不静默截断**）——两者必须分别被
 *      断言，否则其中一条契约会悄悄退化。
 *
 *      **吸附只作用于用户调整**：程序化 `XgSlider_SetValue()` 给的是精确值，
 *      不吸附；用户调整后的值才吸附到"最小值 + n×步长"。
 *
 *      **负例必须与正例同入口同形状**：每个负例都紧挨一个"同入口、同形状"的
 *      正例，并断言**状态真的变了**。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/a11y、widget/slider、widget/widget、
 *          widget/internal/sliderimpl
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：滑块测试）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <cmath>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Slider.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/Controls/Basic/SliderImpl.h"

namespace {

/// **故意**构造越界枚举值的辅助函数：局部关闭 UBSan 的 enum 检查。
///
/// 理由：C++ 标准规定枚举对象**只能**持有其值域内的值 ⇒ "非法枚举值被拒"这条
/// 契约在纯 C++ 里**无法被合法地测到**（而公共面是纯 C ABI，C 侧可以传任意
/// 整数）。本辅助函数用 memcpy 造出越界的位模式来验证**运行期校验**，其 UB
/// 是**有意且局部**的 ⇒ 只在这一个函数上关闭 enum 消毒器，不影响其它断言。
#if defined(__GNUC__)
#define XGUI_TEST_NO_SANITIZE_ENUM __attribute__((no_sanitize("undefined")))
#else
#define XGUI_TEST_NO_SANITIZE_ENUM
#endif

/// 值变更回调的计数袋（借用 user 的持有方是**测试**，不是控件）。
struct ChangedCounter {
    int32_t calls = 0;         ///< 回调被调用的次数
    double lastValue = 0.0;    ///< 最近一次回调收到的值
    void* lastUser = nullptr;  ///< 最近一次回调收到的 user
};

/// 计数袋上的值变更回调。
XgStatus onChanged(XgSlider slider, double value, void* user) {
    ChangedCounter* counter = static_cast<ChangedCounter*>(user);
    if (counter == nullptr) {
        return XG_BAD_PARAM;
    }
    counter->calls += 1;
    counter->lastValue = value;
    counter->lastUser = user;
    (void)slider;
    return XG_OK;
}

/// 造一个滑块（游离控件）。
XgStatus makeSlider(XgSlider* out) {
    return XgWidget_Create(XG_WIDGET_KIND_SLIDER, XG_HANDLE_NULL, out);
}

/// 造一个**非法**的方向枚举值（越出枚举的值域）。
///
/// ⚠ 不能用 `static_cast`：编译器知道枚举的值域（0..1），越界转换会被
/// -Wconversion 判红 ⇒ "非法值被拒"这条契约就**根本写不出来**。这里用
/// memcpy 绕过编译期检查（位模式本身合法，运行时校验必须拒绝它）。
/// ⚠ 该越界位模式对 C++ 枚举对象而言是 UB ⇒ 本函数局部关闭 UBSan 的 enum
/// 检查（见上方宏的定义与理由）。
XGUI_TEST_NO_SANITIZE_ENUM
XgSliderOrientation invalidOrientation() {
    const uint32_t raw = 42u;
    XgSliderOrientation out = XG_SLIDER_ORIENT_HORIZONTAL;
    memcpy(&out, &raw, sizeof(out));
    return out;
}

}  // namespace

/* ── 范围 ─────────────────────────────────────────────────────────────── */

XG_TEST(Slider, RangeRoundTrips) {
    XgSlider slider = XG_HANDLE_NULL;
    CHECK_EQ(makeSlider(&slider), XG_OK);
    double minimum = -1.0;
    double maximum = -1.0;

    /* 正例：默认范围 0..100。 */
    CHECK_EQ(XgSlider_AskRange(slider, &minimum, &maximum), XG_OK);
    CHECK_NEAR(minimum, 0.0, 1e-9);
    CHECK_NEAR(maximum, 100.0, 1e-9);

    /* 正例：设置范围 ⇒ 读回同一范围。 */
    CHECK_EQ(XgSlider_SetRange(slider, -10.0, 10.0), XG_OK);
    CHECK_EQ(XgSlider_AskRange(slider, &minimum, &maximum), XG_OK);
    CHECK_NEAR(minimum, -10.0, 1e-9);
    CHECK_NEAR(maximum, 10.0, 1e-9);

    /* 负例：最大 < 最小 ⇒ XG_BAD_PARAM，且**范围未变**（同入口同形状对照）。 */
    CHECK_EQ(XgSlider_SetRange(slider, 10.0, -10.0), XG_BAD_PARAM);
    CHECK_EQ(XgSlider_AskRange(slider, &minimum, &maximum), XG_OK);
    CHECK_NEAR(minimum, -10.0, 1e-9);
    CHECK_NEAR(maximum, 10.0, 1e-9);

    /* 负例：出参为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgSlider_AskRange(slider, nullptr, &maximum), XG_BAD_PARAM);
}

XG_TEST(Slider, NarrowingRangeClampsValue) {
    XgSlider slider = XG_HANDLE_NULL;
    CHECK_EQ(makeSlider(&slider), XG_OK);
    CHECK_EQ(XgSlider_SetRange(slider, 0.0, 100.0), XG_OK);
    CHECK_EQ(XgSlider_SetValue(slider, 80.0), XG_OK);
    double value = 0.0;
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 80.0, 1e-9);

    /* 范围收窄 ⇒ 当前值被**夹**到新范围内（不报错）。 */
    CHECK_EQ(XgSlider_SetRange(slider, 0.0, 50.0), XG_OK);
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 50.0, 1e-9);

    /* 范围再收窄到负区间 ⇒ 值被夹到上界。 */
    CHECK_EQ(XgSlider_SetRange(slider, -20.0, -10.0), XG_OK);
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, -10.0, 1e-9);
}

XG_TEST(Slider, OutOfRangeWriteIsRejectedNotTruncated) {
    XgSlider slider = XG_HANDLE_NULL;
    CHECK_EQ(makeSlider(&slider), XG_OK);
    CHECK_EQ(XgSlider_SetRange(slider, 0.0, 100.0), XG_OK);
    CHECK_EQ(XgSlider_SetValue(slider, 50.0), XG_OK);
    double value = 0.0;
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 50.0, 1e-9);

    /* 负例：越界写入 ⇒ XG_RANGE，且**值未变**（不静默截断）。 */
    CHECK_EQ(XgSlider_SetValue(slider, 150.0), XG_RANGE);
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 50.0, 1e-9);
    CHECK_EQ(XgSlider_SetValue(slider, -1.0), XG_RANGE);
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 50.0, 1e-9);

    /* 正例：范围内的写入 ⇒ 值**真的**变了。 */
    CHECK_EQ(XgSlider_SetValue(slider, 75.0), XG_OK);
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 75.0, 1e-9);
}

/* ── 步长与吸附 ───────────────────────────────────────────────────────── */

XG_TEST(Slider, StepRoundTrips) {
    XgSlider slider = XG_HANDLE_NULL;
    CHECK_EQ(makeSlider(&slider), XG_OK);
    double step = -1.0;
    /* 正例：默认步长 0（连续取值）。 */
    CHECK_EQ(XgSlider_AskStep(slider, &step), XG_OK);
    CHECK_NEAR(step, 0.0, 1e-9);

    /* 正例：设置步长 ⇒ 读回同一步长。 */
    CHECK_EQ(XgSlider_SetStep(slider, 0.5), XG_OK);
    CHECK_EQ(XgSlider_AskStep(slider, &step), XG_OK);
    CHECK_NEAR(step, 0.5, 1e-9);

    /* 负例：负步长 ⇒ XG_BAD_PARAM，且**步长未变**（同入口同形状对照）。 */
    CHECK_EQ(XgSlider_SetStep(slider, -1.0), XG_BAD_PARAM);
    CHECK_EQ(XgSlider_AskStep(slider, &step), XG_OK);
    CHECK_NEAR(step, 0.5, 1e-9);
}

XG_TEST(Slider, UserAdjustmentSnapsToStep) {
    XgSlider slider = XG_HANDLE_NULL;
    CHECK_EQ(makeSlider(&slider), XG_OK);
    CHECK_EQ(XgSlider_SetRange(slider, 0.0, 10.0), XG_OK);
    CHECK_EQ(XgSlider_SetStep(slider, 2.0), XG_OK);
    double value = 0.0;

    /* 正例：用户调整 4.6 ⇒ 吸附到 4（最小值 + n×步长 的最近点）。 */
    CHECK_EQ(XgISlider_AdjustValue(slider, 4.6), XG_OK);
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 4.0, 1e-9);

    /* 正例：用户调整 5.4 ⇒ 吸附到 6。 */
    CHECK_EQ(XgISlider_AdjustValue(slider, 5.4), XG_OK);
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 6.0, 1e-9);

    /* 负例（对照）：程序化写入**不吸附**（宿主给的是精确值）。 */
    CHECK_EQ(XgSlider_SetValue(slider, 4.6), XG_OK);
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 4.6, 1e-9);
}

XG_TEST(Slider, UserAdjustmentClampsOutOfRange) {
    XgSlider slider = XG_HANDLE_NULL;
    CHECK_EQ(makeSlider(&slider), XG_OK);
    CHECK_EQ(XgSlider_SetRange(slider, 0.0, 10.0), XG_OK);
    double value = 0.0;

    /* 正例：超范围的用户调整 ⇒ 被夹到上界（用户调整不报错）。 */
    CHECK_EQ(XgISlider_AdjustValue(slider, 99.0), XG_OK);
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 10.0, 1e-9);

    /* 正例：低于范围的用户调整 ⇒ 被夹到下界。 */
    CHECK_EQ(XgISlider_AdjustValue(slider, -99.0), XG_OK);
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 0.0, 1e-9);
}

XG_TEST(Slider, NonFiniteValuesAreRejected) {
    XgSlider slider = XG_HANDLE_NULL;
    CHECK_EQ(makeSlider(&slider), XG_OK);
    CHECK_EQ(XgSlider_SetRange(slider, 0.0, 100.0), XG_OK);
    CHECK_EQ(XgSlider_SetValue(slider, 50.0), XG_OK);
    double value = 0.0;
    double minimum = 0.0;
    double maximum = 0.0;

    /* 负例：NaN 写入 ⇒ XG_BAD_PARAM，且**值未变**（NaN 会让区间检查失效）。 */
    CHECK_EQ(XgSlider_SetValue(slider, std::nan("")), XG_BAD_PARAM);
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 50.0, 1e-9);

    /* 负例：NaN 区间 ⇒ XG_BAD_PARAM，且**范围未变**。 */
    CHECK_EQ(XgSlider_SetRange(slider, std::nan(""), 10.0), XG_BAD_PARAM);
    CHECK_EQ(XgSlider_AskRange(slider, &minimum, &maximum), XG_OK);
    CHECK_NEAR(minimum, 0.0, 1e-9);
    CHECK_NEAR(maximum, 100.0, 1e-9);

    /* 负例：NaN 步长 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgSlider_SetStep(slider, std::nan("")), XG_BAD_PARAM);

    /* 正例（同入口同形状）：合法值**真的**写入。 */
    CHECK_EQ(XgSlider_SetValue(slider, 42.0), XG_OK);
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 42.0, 1e-9);
}

/* ── 方向与拖动开关 ───────────────────────────────────────────────────── */

XG_TEST(Slider, OrientationRoundTrips) {
    XgSlider slider = XG_HANDLE_NULL;
    CHECK_EQ(makeSlider(&slider), XG_OK);
    XgSliderOrientation orientation = XG_SLIDER_ORIENT_VERTICAL;
    /* 正例：默认水平。 */
    CHECK_EQ(XgSlider_AskOrientation(slider, &orientation), XG_OK);
    CHECK_EQ(orientation, XG_SLIDER_ORIENT_HORIZONTAL);

    /* 正例：切换方向 ⇒ 方向**真的**变了。 */
    CHECK_EQ(XgSlider_SetOrientation(slider, XG_SLIDER_ORIENT_VERTICAL), XG_OK);
    CHECK_EQ(XgSlider_AskOrientation(slider, &orientation), XG_OK);
    CHECK_EQ(orientation, XG_SLIDER_ORIENT_VERTICAL);

    /* 负例：非法枚举值 ⇒ XG_BAD_PARAM，且**方向未变**（同入口同形状对照）。 */
    CHECK_EQ(XgSlider_SetOrientation(slider, invalidOrientation()), XG_BAD_PARAM);
    CHECK_EQ(XgSlider_AskOrientation(slider, &orientation), XG_OK);
    CHECK_EQ(orientation, XG_SLIDER_ORIENT_VERTICAL);
}

XG_TEST(Slider, DraggableIsNotDisabling) {
    XgSlider slider = XG_HANDLE_NULL;
    CHECK_EQ(makeSlider(&slider), XG_OK);
    CHECK_EQ(XgSlider_SetRange(slider, 0.0, 10.0), XG_OK);
    bool draggable = false;
    /* 正例：默认允许拖动。 */
    CHECK_EQ(XgSlider_AskDraggable(slider, &draggable), XG_OK);
    CHECK(draggable);

    /* 正例：关闭拖动 ⇒ 标志**真的**变了。 */
    CHECK_EQ(XgSlider_SetDraggable(slider, false), XG_OK);
    CHECK_EQ(XgSlider_AskDraggable(slider, &draggable), XG_OK);
    CHECK(!draggable);

    /* 正例：关闭拖动**不等于禁用**——键盘调整（用户调整口）仍然可用。 */
    CHECK_EQ(XgISlider_AdjustValue(slider, 7.0), XG_OK);
    double value = 0.0;
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 7.0, 1e-9);

    /* 负例：出参为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgSlider_AskDraggable(slider, nullptr), XG_BAD_PARAM);
}

/* ── 回调生命周期 ─────────────────────────────────────────────────────── */

XG_TEST(Slider, ProgrammaticSetDoesNotFireCallback) {
    XgSlider slider = XG_HANDLE_NULL;
    CHECK_EQ(makeSlider(&slider), XG_OK);
    ChangedCounter counter;
    CHECK_EQ(XgSlider_SetValueChangedHandler(slider, &onChanged, &counter), XG_OK);

    /* 负例：程序化设置值**不触发**回调（避免回环）。 */
    CHECK_EQ(XgSlider_SetValue(slider, 25.0), XG_OK);
    CHECK_EQ(counter.calls, 0);

    /* 正例（同入口同形状）：用户调整**真的**派发了回调，且值原样回传。 */
    CHECK_EQ(XgISlider_AdjustValue(slider, 30.0), XG_OK);
    CHECK_EQ(counter.calls, 1);
    CHECK_NEAR(counter.lastValue, 30.0, 1e-9);
    CHECK(counter.lastUser == &counter);
}

/* ── 默认绘制与清扫 ───────────────────────────────────────────────────── */

XG_TEST(Slider, DefaultPaintRejectsNullContext) {
    XgSlider slider = XG_HANDLE_NULL;
    CHECK_EQ(makeSlider(&slider), XG_OK);
    /* 负例：绘制上下文为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgISlider_DefaultPaint(slider, nullptr, nullptr), XG_BAD_PARAM);
    /* 正例（同入口同形状）：合法上下文 ⇒ XG_OK。 */
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(ctx));
    ctx.scale = 1.0f;
    CHECK_EQ(XgISlider_DefaultPaint(slider, &ctx, nullptr), XG_OK);
}

XG_TEST(Slider, ResetRegistryIsIdempotent) {
    XgSlider slider = XG_HANDLE_NULL;
    CHECK_EQ(makeSlider(&slider), XG_OK);
    CHECK_EQ(XgSlider_SetValue(slider, 42.0), XG_OK);
    /* 正例：清扫返回 XG_OK 且**可重复调用**（幂等）。 */
    CHECK_EQ(XgISlider_ResetRegistry(), XG_OK);
    CHECK_EQ(XgISlider_ResetRegistry(), XG_OK);
    /* 清扫后既有控件的控件层状态失效（须重新创建）——值回到初始的 0。 */
    double value = -1.0;
    CHECK_EQ(XgSlider_AskValue(slider, &value), XG_OK);
    CHECK_NEAR(value, 0.0, 1e-9);
}
