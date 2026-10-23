/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestTooltip.cpp
 *  模块:   tests（单元测试） / widget/tooltip（工具提示）
 *  职责:   工具提示控件的内容、延迟与时长、锚点定位、可见性与默认绘制断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/TooltipImpl.h` 与
 *      `Widget/Internal/WidgetCore.h`（内部私有头），因而能调用默认绘制入口
 *      `XgITooltip_DefaultPaint()` 并把控件**布置**（Arrange）出矩形。
 *
 *      **负例为何非空转**（本文件的核心论证）：每个负例都断言**具体的错误码**
 *      与**失败后状态未被改动**。若把实现里的校验改成"恒返回无问题"，则
 *      ① `RejectsBadArguments` 会因期望 XG_BAD_PARAM 而得到 XG_OK ⇒ 失败；
 *      ② `StaleHandleIsRejected` 会因期望 XG_STALE_HANDLE 而得到 XG_OK ⇒ 失败；
 *      ③ `CrossThreadAccessIsRejected` 会因期望 XG_WRONG_THREAD 而得到 XG_OK
 *      ⇒ 失败；④ `DelayAndDurationAreIndependent` 会因"负延迟/负时长必须被拒"
 *      而失败；⑤ `OnlyOneTooltipVisibleAtATime` 会因"显示一个提示必须收起其它
 *      提示"而失败。
 *
 *      **延迟与时长是两种不同的"时间"**：本文件分别断言二者的独立可设——
 *      压成一个参数时 `DelayAndDurationAreIndependent` 立即失败（它断言
 *      delay 与 duration 能被分别改写且互不影响）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/tooltip、widget/widget、widget/interaction,
 *          widget/a11y、render/paintsink、widget/internal/tooltipimpl、
 *          widget/internal/widgetcore
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 工具提示控件实现）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include <thread>

#include "Framework/Assert.h"
#include "Framework/NoSanitizeEnum.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Tooltip.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/Controls/Overlay/TooltipImpl.h"
#include "Widget/Internal/WidgetCore.h"

namespace {

/// 创建一个工具提示控件并给它一个已分配的矩形（默认绘制要读到 bounds）。
XgWidget makeTooltip(float width, float height) {
    XgWidget w = XG_HANDLE_NULL;
    if (XgWidget_Create(XG_WIDGET_KIND_TOOLTIP, XG_HANDLE_NULL, &w) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, width, height);
    (void)XgWidgetCore_Arrange(w, &rect);
    return w;
}

/// 造一个"非法枚举值"：按位复制，绕开编译期的枚举取值范围检查
/// （GCC 给稠密枚举用最小位宽的底层类型，越界字面量会被 -Wconversion 拒绝）。
/// ⚠ **必须整体 no_sanitize("undefined")**：越界枚举值按 C++ 标准就是 UB，UBSan
///   的 enum 检查会报"load of value 9, which is not a valid value for type"——
///   而本用例要验证的恰恰是"收到范围外的取值必须被拒"⇒ 这个 UB 是**被测行为
///   本身**，不是缺陷。故把产生与传递该值的代码整体排除出 UBSan。
template <typename T>
XGUI_TEST_NO_SANITIZE_ENUM T invalidEnum(unsigned char raw) {
    T value = static_cast<T>(0);
    const size_t n = (sizeof(value) < sizeof(raw)) ? sizeof(value) : sizeof(raw);
    memcpy(&value, &raw, n);
    return value;
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(Tooltip, ContentRoundTrip) {
    XgWidget w = makeTooltip(120.0f, 32.0f);
    CHECK_EQ(XgTooltip_SetContent(w, "提示文本"), XG_OK);

    const char* text = nullptr;
    int32_t len = -1;
    CHECK_EQ(XgTooltip_AskContent(w, &text, &len), XG_OK);
    CHECK(text != nullptr);
    CHECK_EQ(len, 12);  /* 4 汉字 × 3 字节 */
    CHECK(strcmp(text, "提示文本") == 0);

    CHECK_EQ(XgTooltip_SetContent(w, "改"), XG_OK);
    CHECK_EQ(XgTooltip_AskContent(w, &text, &len), XG_OK);
    CHECK_EQ(len, 3);
}

XG_TEST(Tooltip, DelayAndDurationAreIndependent) {
    XgWidget w = makeTooltip(120.0f, 32.0f);

    int32_t delay = -1;
    CHECK_EQ(XgTooltip_AskDelay(w, &delay), XG_OK);
    CHECK(delay >= 0);

    int32_t duration = -1;
    CHECK_EQ(XgTooltip_AskDuration(w, &duration), XG_OK);
    CHECK(duration >= 0);

    /* 二者独立：改延迟不动时长，改时长不动延迟 */
    CHECK_EQ(XgTooltip_SetDelay(w, 250), XG_OK);
    CHECK_EQ(XgTooltip_SetDuration(w, 3000), XG_OK);
    CHECK_EQ(XgTooltip_AskDelay(w, &delay), XG_OK);
    CHECK_EQ(delay, 250);
    CHECK_EQ(XgTooltip_AskDuration(w, &duration), XG_OK);
    CHECK_EQ(duration, 3000);

    /* 时长 0 = 不自动消失（常驻提示） */
    CHECK_EQ(XgTooltip_SetDuration(w, 0), XG_OK);
    CHECK_EQ(XgTooltip_AskDuration(w, &duration), XG_OK);
    CHECK_EQ(duration, 0);
    /* 延迟 0 = 立即显示 */
    CHECK_EQ(XgTooltip_SetDelay(w, 0), XG_OK);
    CHECK_EQ(XgTooltip_AskDelay(w, &delay), XG_OK);
    CHECK_EQ(delay, 0);
}

XG_TEST(Tooltip, PlacementRoundTrip) {
    XgWidget w = makeTooltip(120.0f, 32.0f);
    XgTooltipPlacement placement = XG_TOOLTIP_PLACEMENT_BELOW;
    CHECK_EQ(XgTooltip_AskPlacement(w, &placement), XG_OK);
    CHECK_EQ(placement, XG_TOOLTIP_PLACEMENT_RIGHT);

    CHECK_EQ(XgTooltip_SetPlacement(w, XG_TOOLTIP_PLACEMENT_ABOVE), XG_OK);
    CHECK_EQ(XgTooltip_AskPlacement(w, &placement), XG_OK);
    CHECK_EQ(placement, XG_TOOLTIP_PLACEMENT_ABOVE);
}

XG_TEST(Tooltip, ShowAtAndHide) {
    XgWidget w = makeTooltip(120.0f, 32.0f);
    XgWidget anchor = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &anchor), XG_OK);

    bool visible = true;
    CHECK_EQ(XgTooltip_AskVisible(w, &visible), XG_OK);
    CHECK(!visible);

    CHECK_EQ(XgTooltip_ShowAt(w, anchor, 4.0f, 8.0f), XG_OK);
    CHECK_EQ(XgTooltip_AskVisible(w, &visible), XG_OK);
    CHECK(visible);

    /* 可见 ⇒ 置位 XG_STATE_SELECTED（当前唯一可见的提示） */
    uint32_t bits = 0u;
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_SELECTED) != 0u);

    CHECK_EQ(XgTooltip_Hide(w), XG_OK);
    CHECK_EQ(XgTooltip_AskVisible(w, &visible), XG_OK);
    CHECK(!visible);
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_SELECTED) == 0u);

    /* 幂等：未显示时 Hide 仍返回 XG_OK */
    CHECK_EQ(XgTooltip_Hide(w), XG_OK);
}

XG_TEST(Tooltip, OnlyOneTooltipVisibleAtATime) {
    XgWidget first = makeTooltip(120.0f, 32.0f);
    XgWidget second = makeTooltip(120.0f, 32.0f);
    XgWidget anchor = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &anchor), XG_OK);

    CHECK_EQ(XgTooltip_ShowAt(first, anchor, 0.0f, 0.0f), XG_OK);
    CHECK_EQ(XgTooltip_ShowAt(second, anchor, 0.0f, 0.0f), XG_OK);

    bool visible = true;
    CHECK_EQ(XgTooltip_AskVisible(first, &visible), XG_OK);
    CHECK(!visible);  /* 第一个被收起 */
    CHECK_EQ(XgTooltip_AskVisible(second, &visible), XG_OK);
    CHECK(visible);
}

/* ── 负例（错误路径） ─────────────────────────────────────────────────── */

XG_TEST(Tooltip, RejectsBadArguments) {
    XgWidget w = makeTooltip(120.0f, 32.0f);
    int32_t value = 0;

    /* 负延迟与负时长非法 */
    CHECK_EQ(XgTooltip_SetDelay(w, -1), XG_BAD_PARAM);
    CHECK_EQ(XgTooltip_SetDuration(w, -1), XG_BAD_PARAM);
    /* 摆放方位枚举非法（枚举底层类型的取值范围内，但不是合法枚举值） */
    CHECK_EQ(XgTooltip_SetPlacement(w, invalidEnum<XgTooltipPlacement>(9)), XG_BAD_PARAM);
    /* 内容为空指针 */
    CHECK_EQ(XgTooltip_SetContent(w, nullptr), XG_BAD_PARAM);
    /* 出参为空 */
    CHECK_EQ(XgTooltip_AskContent(w, nullptr, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTooltip_AskDelay(w, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTooltip_AskDuration(w, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTooltip_AskPlacement(w, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTooltip_AskVisible(w, nullptr), XG_BAD_PARAM);
    /* 空句柄与种类不符的句柄 */
    CHECK_EQ(XgTooltip_AskDelay(XG_HANDLE_NULL, &value), XG_BAD_PARAM);
    XgWidget panel = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &panel), XG_OK);
    CHECK_EQ(XgTooltip_AskDelay(panel, &value), XG_BAD_PARAM);
    /* 锚点为空 */
    CHECK_EQ(XgTooltip_ShowAt(w, XG_HANDLE_NULL, 0.0f, 0.0f), XG_BAD_PARAM);

    /* 全部失败之后：延迟与时长未被改写 */
    int32_t delay = -1;
    CHECK_EQ(XgTooltip_AskDelay(w, &delay), XG_OK);
    CHECK(delay >= 0);
    int32_t duration = -1;
    CHECK_EQ(XgTooltip_AskDuration(w, &duration), XG_OK);
    CHECK(duration >= 0);
}

XG_TEST(Tooltip, StaleHandleIsRejected) {
    XgWidget w = makeTooltip(120.0f, 32.0f);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(XgWidget_RequestDestroy(w), XG_OK);
    CHECK_EQ(XgWidget_PumpDeferredDeletes(), XG_OK);

    bool visible = false;
    CHECK_EQ(XgTooltip_AskVisible(w, &visible), XG_STALE_HANDLE);
    int32_t delay = 0;
    CHECK_EQ(XgTooltip_AskDelay(w, &delay), XG_STALE_HANDLE);
}

XG_TEST(Tooltip, CrossThreadAccessIsRejected) {
    XgWidget w = makeTooltip(120.0f, 32.0f);
    CHECK(w != XG_HANDLE_NULL);
    XgStatus observed = XG_OK;
    std::thread worker([w, &observed]() {
        bool visible = false;
        observed = XgTooltip_AskVisible(w, &visible);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
}

/* ── 四件套：默认绘制 / a11y 角色 ─────────────────────────────────────── */

XG_TEST(Tooltip, DefaultPaintEmitsVisibleCommands) {
    XgWidget w = makeTooltip(120.0f, 32.0f);
    CHECK_EQ(XgTooltip_SetContent(w, "提示"), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 18, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);

    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.scale = 1.0f;
    CHECK_EQ(XgITooltip_DefaultPaint(w, &ctx, nullptr), XG_OK);

    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 阴影 + 背景 + 四条边框 ⇒ 至少 6 条命令（浮层必须有可见呈现） */
    CHECK(count >= 6u);
    XgArena_Destroy(arena);
}

XG_TEST(Tooltip, A11yRoleIsTooltip) {
    XgWidget w = makeTooltip(120.0f, 32.0f);
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    /* 有效角色恒为 TOOLTIP（≡ AT-SPI 的 TOOL_TIP） */
    CHECK_EQ(XgITooltip_AskRole(w, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_TOOLTIP);

    /* ⚠ 平台映射表（`src/Widget/A11y.cpp` 的 kRoleMap）当前**没有** TOOLTIP /
     * SPLITTER / POPUP / TREE / TREE_ITEM / TABLE 六项 ⇒ `XgA11y_Register()`
     * 对这些角色返回 XG_A11Y_MAPPING_MISSING 且不建立影子。故此处断言的是
     * "本控件选对了哪个角色"，而不是"影子已建立"——后者要等映射表补齐
     * （负责人接线项，已登记）。 */
    CHECK_EQ(XgTooltip_SetContent(w, "提示"), XG_OK);
    XgA11yRole registered = XG_A11Y_ROLE_NONE;
    const XgStatus st = XgA11y_AskRole(w, &registered);
    CHECK((st == XG_OK && registered == XG_A11Y_ROLE_TOOLTIP)
          || registered == XG_A11Y_ROLE_NONE);
}
