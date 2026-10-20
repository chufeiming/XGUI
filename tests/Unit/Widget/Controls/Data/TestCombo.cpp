/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestCombo.cpp
 *  模块:   tests（单元测试） / widget/combo（组合框控件）
 *  职责:   组合框控件的选项/当前项/编辑文本双状态、弹出态与错误路径的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/ComboImpl.h`
 *      与 `Widget/Internal/WidgetCore.h`——前者提供默认绘制入口，后者提供
 *      **布置**入口（布局引擎尚未落地）。
 *
 *      **"当前项"与"编辑文本"是两个状态**（冻结头说明）：本文件的核心断言是
 *      二者的**互推规则**——设当前项 ⇒ 编辑文本同步；设编辑文本 ⇒ 当前项重算
 *      （不匹配则 -1，即"编辑态"）。只测"能设能取"测不出这条规则是否实现。
 *
 *      **负例为何非空转**（E2-3 组的变异验证法）：每条负例都配一条**同形正例**——
 *      同一入口、同一参数形状，只把"非法值"换成"合法值"，断言正例成功且**状态
 *      确实变了**。若把校验改成"恒返回无问题"，正例会因状态未变而红，负例即失去
 *      判别力。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Combo/Widget 公共头）、widget/internal/comboimpl、
 *          widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 组合框控件真实实现）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/Controls/Data/ComboImpl.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Combo.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 创建一个组合框控件（游离）。
XgWidget makeCombo() {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(XG_WIDGET_KIND_COMBO, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 销毁一个控件（立即销毁 ⇒ 句柄随即悬空）。
void destroyWidget(XgWidget widget) {
    (void)XgWidget_DestroyNow(widget);
}

/// 造一个选项描述（structSize 正确）。
XgComboItemOpts makeItem(const char* text) {
    XgComboItemOpts spec;
    memset(&spec, 0, sizeof(spec));
    spec.structSize = static_cast<int32_t>(sizeof(XgComboItemOpts));
    spec.text = text;
    spec.flags = XG_COMBO_ITEM_FLAG_NONE;
    return spec;
}

/// 装入三个选项：A / B / C。
XgStatus loadItems(XgWidget widget) {
    XgComboItemOpts items[3];
    items[0] = makeItem("A");
    items[1] = makeItem("B");
    items[2] = makeItem("C");
    return XgCombo_SetItems(widget, items, 3);
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(Combo, ItemsRoundTrip) {
    XgWidget widget = makeCombo();
    CHECK_EQ(loadItems(widget), XG_OK);

    int32_t count = 0;
    CHECK_EQ(XgCombo_AskItemCount(widget, &count), XG_OK);
    CHECK_EQ(count, 3);

    const char* text = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgCombo_AskItemText(widget, 1, &text, &len), XG_OK);
    CHECK_EQ(len, 1);
    CHECK(text != nullptr && strcmp(text, "B") == 0);

    CHECK_EQ(XgCombo_SetItemText(widget, 1, "BB"), XG_OK);
    CHECK_EQ(XgCombo_AskItemText(widget, 1, &text, &len), XG_OK);
    CHECK_EQ(len, 2);
    CHECK(text != nullptr && strcmp(text, "BB") == 0);
    destroyWidget(widget);
}

XG_TEST(Combo, CurrentIndexAndEditTextAreTwoStates) {
    XgWidget widget = makeCombo();
    CHECK_EQ(loadItems(widget), XG_OK);

    /* 设当前项 ⇒ 编辑文本同步为该选项文本 */
    CHECK_EQ(XgCombo_SetCurrentIndex(widget, 2), XG_OK);
    int32_t index = -1;
    CHECK_EQ(XgCombo_AskCurrentIndex(widget, &index), XG_OK);
    CHECK_EQ(index, 2);
    const char* edit = nullptr;
    CHECK_EQ(XgCombo_AskEditText(widget, &edit, nullptr), XG_OK);
    CHECK(edit != nullptr && strcmp(edit, "C") == 0);

    /* 可编辑态下设编辑文本 ⇒ 当前项按文本重算 */
    CHECK_EQ(XgCombo_SetEditable(widget, true), XG_OK);
    CHECK_EQ(XgCombo_SetEditText(widget, "A"), XG_OK);
    CHECK_EQ(XgCombo_AskCurrentIndex(widget, &index), XG_OK);
    CHECK_EQ(index, 0);

    /* 文本与任何选项都不匹配 ⇒ 当前项归 -1（"编辑态"） */
    CHECK_EQ(XgCombo_SetEditText(widget, "ZZZ"), XG_OK);
    CHECK_EQ(XgCombo_AskCurrentIndex(widget, &index), XG_OK);
    CHECK_EQ(index, -1);
    destroyWidget(widget);
}

XG_TEST(Combo, EditableDrivesReadonlyStateBit) {
    XgWidget widget = makeCombo();

    /* 控件一被使用即建立状态语义：默认不可编辑 ⇒ 置 READONLY 位
       （T18：只读不阻止聚焦） */
    bool editable = true;
    CHECK_EQ(XgCombo_AskEditable(widget, &editable), XG_OK);
    CHECK_EQ(editable, 0);
    uint32_t bits = XG_STATE_NONE;
    CHECK_EQ(XgInteraction_AskState(widget, &bits), XG_OK);
    CHECK((bits & XG_STATE_READONLY) != 0u);

    /* 转为可编辑 ⇒ 清 READONLY 位 */
    CHECK_EQ(XgCombo_SetEditable(widget, true), XG_OK);
    CHECK_EQ(XgInteraction_AskState(widget, &bits), XG_OK);
    CHECK((bits & XG_STATE_READONLY) == 0u);
    CHECK_EQ(XgCombo_AskEditable(widget, &editable), XG_OK);
    CHECK_EQ(editable, 1);
    destroyWidget(widget);
}

XG_TEST(Combo, PopupOpenAndCloseAreIdempotent) {
    XgWidget widget = makeCombo();
    CHECK_EQ(loadItems(widget), XG_OK);

    bool open = true;
    CHECK_EQ(XgCombo_AskPopupOpen(widget, &open), XG_OK);
    CHECK_EQ(open, 0);

    CHECK_EQ(XgCombo_ShowPopup(widget), XG_OK);
    CHECK_EQ(XgCombo_AskPopupOpen(widget, &open), XG_OK);
    CHECK_EQ(open, 1);
    /* 幂等：已弹出时重复调用仍返回 XG_OK */
    CHECK_EQ(XgCombo_ShowPopup(widget), XG_OK);

    CHECK_EQ(XgCombo_HidePopup(widget), XG_OK);
    CHECK_EQ(XgCombo_AskPopupOpen(widget, &open), XG_OK);
    CHECK_EQ(open, 0);
    CHECK_EQ(XgCombo_HidePopup(widget), XG_OK);
    destroyWidget(widget);
}

XG_TEST(Combo, DisabledComboRefusesToOpenPopup) {
    XgWidget widget = makeCombo();
    CHECK_EQ(XgInteraction_SetState(widget, XG_STATE_DISABLED, true), XG_OK);
    /* 控件被禁用 ⇒ 拒绝弹出（XG_READONLY） */
    CHECK_EQ(XgCombo_ShowPopup(widget), XG_READONLY);
    bool open = true;
    CHECK_EQ(XgCombo_AskPopupOpen(widget, &open), XG_OK);
    CHECK_EQ(open, 0);
    destroyWidget(widget);
}

/* ── 负例（每条都配同形正例，说明校验非空转） ─────────────────────────── */

XG_TEST(Combo, EditingNonEditableComboIsRejectedButEditableOneIsNot) {
    XgWidget widget = makeCombo();
    CHECK_EQ(loadItems(widget), XG_OK);

    /* 负例：不可编辑时设编辑文本 */
    CHECK_EQ(XgCombo_SetEditText(widget, "x"), XG_READONLY);
    /* 同形正例：转为可编辑后同一调用必须成功**且文本确实变了**——
       若把校验改成"恒返回无问题"，本断言会因文本未变而红 ⇒ 负例非空转 */
    CHECK_EQ(XgCombo_SetEditable(widget, true), XG_OK);
    CHECK_EQ(XgCombo_SetEditText(widget, "x"), XG_OK);
    const char* edit = nullptr;
    CHECK_EQ(XgCombo_AskEditText(widget, &edit, nullptr), XG_OK);
    CHECK(edit != nullptr && strcmp(edit, "x") == 0);
    destroyWidget(widget);
}

XG_TEST(Combo, OutOfRangeIndexIsRejectedButValidIndexIsNot) {
    XgWidget widget = makeCombo();
    CHECK_EQ(loadItems(widget), XG_OK);

    /* 负例：选项号越界 */
    CHECK_EQ(XgCombo_SetCurrentIndex(widget, 9), XG_RANGE);
    CHECK_EQ(XgCombo_SetItemText(widget, 9, "x"), XG_RANGE);
    CHECK_EQ(XgCombo_AskItemText(widget, 9, nullptr, nullptr), XG_BAD_PARAM);
    /* 同形正例：合法选项号必须成功**且当前项确实变了** */
    CHECK_EQ(XgCombo_SetCurrentIndex(widget, 1), XG_OK);
    int32_t index = -1;
    CHECK_EQ(XgCombo_AskCurrentIndex(widget, &index), XG_OK);
    CHECK_EQ(index, 1);
    destroyWidget(widget);
}

XG_TEST(Combo, MalformedItemsAndNullTextAreRejected) {
    XgWidget widget = makeCombo();

    /* items 为空但 count 非 0 */
    CHECK_EQ(XgCombo_SetItems(widget, nullptr, 3), XG_BAD_PARAM);
    /* 负数选项数 */
    CHECK_EQ(XgCombo_SetItems(widget, nullptr, -1), XG_BAD_PARAM);
    /* structSize 不符 */
    XgComboItemOpts spec = makeItem("A");
    spec.structSize = static_cast<int32_t>(sizeof(XgComboItemOpts)) - 4;
    CHECK_EQ(XgCombo_SetItems(widget, &spec, 1), XG_BAD_PARAM);
    /* 空文本指针 */
    CHECK_EQ(loadItems(widget), XG_OK);
    CHECK_EQ(XgCombo_SetItemText(widget, 0, nullptr), XG_BAD_PARAM);
    /* 空出参 */
    CHECK_EQ(XgCombo_AskItemCount(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgCombo_AskCurrentIndex(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgCombo_AskEditable(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgCombo_AskPopupOpen(widget, nullptr), XG_BAD_PARAM);
    destroyWidget(widget);
}

/* ── 悬空句柄与线程亲和 ───────────────────────────────────────────────── */

XG_TEST(Combo, StaleHandleIsRejected) {
    XgWidget widget = makeCombo();
    destroyWidget(widget);
    int32_t count = 0;
    CHECK_EQ(XgCombo_AskItemCount(widget, &count), XG_STALE_HANDLE);
}

XG_TEST(Combo, CrossThreadAccessIsRejected) {
    XgWidget widget = makeCombo();
    XgStatus observed = XG_OK;
    std::thread worker([widget, &observed]() {
        int32_t count = 0;
        observed = XgCombo_AskItemCount(widget, &count);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
    destroyWidget(widget);
}

/* ── 四件套：默认绘制 ─────────────────────────────────────────────────── */

XG_TEST(Combo, DefaultPaintEmitsGeometry) {
    XgWidget widget = makeCombo();
    CHECK_EQ(loadItems(widget), XG_OK);
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 160.0f, 24.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);
    XgRectF clip = XgRectF_Make(0.0f, 0.0f, 160.0f, 24.0f);
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &clip;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    CHECK_EQ(XgICombo_DefaultPaint(widget, &ctx, nullptr), XG_OK);
    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 边框盒 + 下拉按钮 ⇒ 至少两条填充矩形命令 */
    CHECK(count >= 2u);
    XgArena_Destroy(arena);
    destroyWidget(widget);
}
