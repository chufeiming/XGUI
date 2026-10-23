/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestList.cpp
 *  模块:   tests（单元测试） / widget/list（列表控件）
 *  职责:   列表控件的条目集合、选择模型、可见区间、无障碍语义与错误路径的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/ListImpl.h`
 *      与 `Widget/Internal/WidgetCore.h`——前者提供条目控件查询入口（公共面
 *      不暴露条目句柄），后者提供**布置**入口。
 *      **"条目即控件"是可断言的事实**：条目控件进入控件树（因而进入 a11y 树），
 *      取 LIST_ITEM 角色、以条目文本为可访问名；选中态写在条目控件上。故本文件
 *      断言的是**角色、名称、状态**三件事，而不只是"选中项号等于 2"。
 *
 *      **两段式查询的失败契约**：`XG_OVERFLOW` 时 `*count` **必须**写入需求数
 *      （这是调用方扩容的唯一依据），其余失败**必须不写**。两条都断言。
 *
 *      **负例为何非空转**（E2-3 组的变异验证法）：每条负例都配一条**同形正例**——
 *      同一入口、同一参数形状，只把"非法值"换成"合法值"，断言正例成功且**状态
 *      确实变了**。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（List/Widget/A11y 公共头）、widget/internal/listimpl、
 *          widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 列表控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/Controls/Data/ListImpl.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/List.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 创建一个列表控件（游离）。
XgWidget makeList() {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(XG_WIDGET_KIND_LIST, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 销毁一个控件（立即销毁 ⇒ 句柄随即悬空）。
void destroyWidget(XgWidget widget) {
    (void)XgWidget_DestroyNow(widget);
}

/// 造一个条目描述（structSize 正确）。
XgListItemOpts makeItem(const char* text, uint32_t flags) {
    XgListItemOpts spec;
    memset(&spec, 0, sizeof(spec));
    spec.structSize = static_cast<int32_t>(sizeof(XgListItemOpts));
    spec.text = text;
    spec.flags = flags;
    spec.height = 0;
    return spec;
}

/// 装入三个条目：A / B / C。
XgStatus loadItems(XgWidget widget) {
    XgListItemOpts items[3];
    items[0] = makeItem("A", XG_LIST_ITEM_FLAG_SELECTABLE);
    items[1] = makeItem("B", XG_LIST_ITEM_FLAG_SELECTABLE);
    items[2] = makeItem("C", XG_LIST_ITEM_FLAG_SELECTABLE);
    return XgList_SetItems(widget, items, 3);
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(List, ItemsRoundTrip) {
    XgWidget widget = makeList();
    CHECK_EQ(loadItems(widget), XG_OK);

    int32_t count = 0;
    CHECK_EQ(XgList_AskItemCount(widget, &count), XG_OK);
    CHECK_EQ(count, 3);

    const char* text = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgList_AskItemText(widget, 1, &text, &len), XG_OK);
    CHECK_EQ(len, 1);
    CHECK(text != nullptr && strcmp(text, "B") == 0);

    CHECK_EQ(XgList_SetItemText(widget, 1, "B2"), XG_OK);
    CHECK_EQ(XgList_AskItemText(widget, 1, &text, &len), XG_OK);
    CHECK_EQ(len, 2);
    CHECK(text != nullptr && strcmp(text, "B2") == 0);
    destroyWidget(widget);
}

XG_TEST(List, SingleSelectionIsExclusive) {
    XgWidget widget = makeList();
    CHECK_EQ(loadItems(widget), XG_OK);
    CHECK_EQ(XgList_SetSelectionMode(widget, XG_LIST_SELECTION_SINGLE), XG_OK);

    CHECK_EQ(XgList_SetSelected(widget, 0, true), XG_OK);
    CHECK_EQ(XgList_SetSelected(widget, 2, true), XG_OK);

    bool selected = true;
    CHECK_EQ(XgList_AskSelected(widget, 0, &selected), XG_OK);
    CHECK_EQ(selected, 0);  /* 单选语义：新选中的排他掉旧的 */
    CHECK_EQ(XgList_AskSelected(widget, 2, &selected), XG_OK);
    CHECK_EQ(selected, 1);

    /* 多选 ⇒ 两个可同时选中 */
    CHECK_EQ(XgList_SetSelectionMode(widget, XG_LIST_SELECTION_MULTIPLE), XG_OK);
    CHECK_EQ(XgList_SetSelected(widget, 0, true), XG_OK);
    CHECK_EQ(XgList_AskSelected(widget, 0, &selected), XG_OK);
    CHECK_EQ(selected, 1);
    CHECK_EQ(XgList_AskSelected(widget, 2, &selected), XG_OK);
    CHECK_EQ(selected, 1);

    CHECK_EQ(XgList_ClearSelection(widget), XG_OK);
    CHECK_EQ(XgList_AskSelected(widget, 0, &selected), XG_OK);
    CHECK_EQ(selected, 0);
    destroyWidget(widget);
}

XG_TEST(List, SelectedItemsTwoStageQuery) {
    XgWidget widget = makeList();
    CHECK_EQ(loadItems(widget), XG_OK);
    CHECK_EQ(XgList_SetSelectionMode(widget, XG_LIST_SELECTION_MULTIPLE), XG_OK);
    CHECK_EQ(XgList_SetSelected(widget, 0, true), XG_OK);
    CHECK_EQ(XgList_SetSelected(widget, 2, true), XG_OK);

    /* 第一段：只取数量 */
    int32_t count = 0;
    CHECK_EQ(XgList_AskSelectedItems(widget, nullptr, 0, &count), XG_OK);
    CHECK_EQ(count, 2);

    /* 第二段：缓冲区不足 ⇒ XG_OVERFLOW 且**写入需求数** */
    int32_t small[1] = {0};
    count = 0;
    CHECK_EQ(XgList_AskSelectedItems(widget, small, 1, &count), XG_OVERFLOW);
    CHECK_EQ(count, 2);

    /* 容量足够 ⇒ 写出条目号 */
    int32_t buf[4] = {0};
    count = 0;
    CHECK_EQ(XgList_AskSelectedItems(widget, buf, 4, &count), XG_OK);
    CHECK_EQ(count, 2);
    CHECK_EQ(buf[0], 0);
    CHECK_EQ(buf[1], 2);
    destroyWidget(widget);
}

XG_TEST(List, VisibleRangeAndEnsureVisible) {
    XgWidget widget = makeList();
    CHECK_EQ(loadItems(widget), XG_OK);

    CHECK_EQ(XgList_SetVisibleRange(widget, 1, 2), XG_OK);
    int32_t first = -1;
    int32_t last = -1;
    CHECK_EQ(XgList_AskVisibleRange(widget, &first, &last), XG_OK);
    CHECK_EQ(first, 1);
    CHECK_EQ(last, 2);

    /* 已可见 ⇒ 不滚动（幂等） */
    CHECK_EQ(XgList_EnsureVisible(widget, 2), XG_OK);
    CHECK_EQ(XgList_AskVisibleRange(widget, &first, &last), XG_OK);
    CHECK_EQ(first, 1);
    CHECK_EQ(last, 2);

    /* 最小位移使其可见 */
    CHECK_EQ(XgList_EnsureVisible(widget, 0), XG_OK);
    CHECK_EQ(XgList_AskVisibleRange(widget, &first, &last), XG_OK);
    CHECK_EQ(first, 0);
    CHECK_EQ(last, 1);
    destroyWidget(widget);
}

XG_TEST(List, ItemsAreAccessibleObjects) {
    XgWidget widget = makeList();
    CHECK_EQ(loadItems(widget), XG_OK);

    XgWidget item = XG_HANDLE_NULL;
    CHECK_EQ(XgIList_AskItemWidget(widget, 0, &item), XG_OK);
    CHECK(item != XG_HANDLE_NULL);

    /* 角色 = LIST_ITEM（表头说明："列表 LIST；条目 LIST_ITEM"） */
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgA11y_AskRole(item, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_LIST_ITEM);

    /* 可访问名 = 条目文本 */
    const char* name = nullptr;
    CHECK_EQ(XgA11y_AskName(item, &name, nullptr), XG_OK);
    CHECK(name != nullptr && strcmp(name, "A") == 0);

    /* 选中态写在条目控件上（T12） */
    uint32_t bits = XG_STATE_NONE;
    CHECK_EQ(XgInteraction_AskState(item, &bits), XG_OK);
    CHECK((bits & XG_STATE_SELECTED) == 0u);
    CHECK_EQ(XgList_SetSelected(widget, 0, true), XG_OK);
    CHECK_EQ(XgInteraction_AskState(item, &bits), XG_OK);
    CHECK((bits & XG_STATE_SELECTED) != 0u);
    destroyWidget(widget);
}

/* ── 负例（每条都配同形正例，说明校验非空转） ─────────────────────────── */

XG_TEST(List, DisabledItemCannotBeSelectedButNormalOneCan) {
    XgWidget widget = makeList();
    XgListItemOpts items[2];
    items[0] = makeItem("A", XG_LIST_ITEM_FLAG_SELECTABLE);
    items[1] = makeItem("B", XG_LIST_ITEM_FLAG_SELECTABLE | XG_LIST_ITEM_FLAG_DISABLED);
    CHECK_EQ(XgList_SetItems(widget, items, 2), XG_OK);

    /* 负例：禁用条目不可选中 */
    CHECK_EQ(XgList_SetSelected(widget, 1, true), XG_READONLY);
    /* 同形正例：正常条目必须成功**且选中态确实变了**——
       若把校验改成"恒返回无问题"，本断言会因选中态未变而红 ⇒ 负例非空转 */
    CHECK_EQ(XgList_SetSelected(widget, 0, true), XG_OK);
    bool selected = false;
    CHECK_EQ(XgList_AskSelected(widget, 0, &selected), XG_OK);
    CHECK_EQ(selected, 1);
    destroyWidget(widget);
}

XG_TEST(List, NoneSelectionModeRejectsSelectionButSingleAcceptsIt) {
    XgWidget widget = makeList();
    CHECK_EQ(loadItems(widget), XG_OK);

    /* 负例：选择模式为 NONE（只读展示） */
    CHECK_EQ(XgList_SetSelectionMode(widget, XG_LIST_SELECTION_NONE), XG_OK);
    CHECK_EQ(XgList_SetSelected(widget, 0, true), XG_READONLY);
    /* 同形正例：切回单选后同一调用必须成功**且选中态确实变了** */
    CHECK_EQ(XgList_SetSelectionMode(widget, XG_LIST_SELECTION_SINGLE), XG_OK);
    CHECK_EQ(XgList_SetSelected(widget, 0, true), XG_OK);
    bool selected = false;
    CHECK_EQ(XgList_AskSelected(widget, 0, &selected), XG_OK);
    CHECK_EQ(selected, 1);
    destroyWidget(widget);
}

XG_TEST(List, OutOfRangeIndexIsRejectedButValidIndexIsNot) {
    XgWidget widget = makeList();
    CHECK_EQ(loadItems(widget), XG_OK);

    /* 负例：条目号越界 */
    CHECK_EQ(XgList_SetItemText(widget, 9, "x"), XG_RANGE);
    CHECK_EQ(XgList_AskItemText(widget, 9, nullptr, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgList_EnsureVisible(widget, 9), XG_RANGE);
    CHECK_EQ(XgList_SetVisibleRange(widget, 0, 9), XG_RANGE);
    /* 同形正例：合法条目号必须成功**且文本确实变了** */
    CHECK_EQ(XgList_SetItemText(widget, 2, "x"), XG_OK);
    const char* text = nullptr;
    CHECK_EQ(XgList_AskItemText(widget, 2, &text, nullptr), XG_OK);
    CHECK(text != nullptr && strcmp(text, "x") == 0);
    destroyWidget(widget);
}

XG_TEST(List, MalformedItemsAndNullArgsAreRejected) {
    XgWidget widget = makeList();

    CHECK_EQ(XgList_SetItems(widget, nullptr, 2), XG_BAD_PARAM);
    CHECK_EQ(XgList_SetItems(widget, nullptr, -1), XG_BAD_PARAM);
    XgListItemOpts spec = makeItem("A", XG_LIST_ITEM_FLAG_NONE);
    spec.structSize = static_cast<int32_t>(sizeof(XgListItemOpts)) - 4;
    CHECK_EQ(XgList_SetItems(widget, &spec, 1), XG_BAD_PARAM);
    CHECK_EQ(loadItems(widget), XG_OK);
    CHECK_EQ(XgList_SetItemText(widget, 0, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgList_AskItemCount(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgList_AskSelectionMode(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgList_AskSelectedItems(widget, nullptr, 0, nullptr), XG_BAD_PARAM);
    destroyWidget(widget);
}

/* ── 悬空句柄与线程亲和 ───────────────────────────────────────────────── */

XG_TEST(List, StaleHandleIsRejected) {
    XgWidget widget = makeList();
    destroyWidget(widget);
    int32_t count = 0;
    CHECK_EQ(XgList_AskItemCount(widget, &count), XG_STALE_HANDLE);
}

XG_TEST(List, CrossThreadAccessIsRejected) {
    XgWidget widget = makeList();
    XgStatus observed = XG_OK;
    std::thread worker([widget, &observed]() {
        int32_t count = 0;
        observed = XgList_AskItemCount(widget, &count);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
    destroyWidget(widget);
}

/* ── 四件套：默认绘制 ─────────────────────────────────────────────────── */

XG_TEST(List, DefaultPaintEmitsGeometry) {
    XgWidget widget = makeList();
    CHECK_EQ(loadItems(widget), XG_OK);
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 200.0f, 72.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);
    CHECK_EQ(XgList_SetSelected(widget, 1, true), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);
    XgRectF clip = XgRectF_Make(0.0f, 0.0f, 200.0f, 72.0f);
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &clip;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    CHECK_EQ(XgIList_DefaultPaint(widget, &ctx, nullptr), XG_OK);
    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 底色 + 选中条 ⇒ 至少两条填充矩形命令 */
    CHECK(count >= 2u);
    XgArena_Destroy(arena);
    destroyWidget(widget);
}
