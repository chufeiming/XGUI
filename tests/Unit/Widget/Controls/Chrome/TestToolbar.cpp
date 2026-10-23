/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestToolbar.cpp
 *  模块:   tests（单元测试） / widget/toolbar（工具栏控件）
 *  职责:   工具栏控件的条目集合、溢出折叠求解、条目激活状态机与默认绘制断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/ToolbarImpl.h` 与
 *      `Widget/Internal/WidgetCore.h`（内部私有头），因而能调用默认绘制入口
 *      `XgIToolbar_DefaultPaint()`、条目激活路由 `XgIToolbar_ActivateItem()`，
 *      并把控件**布置**（Arrange）出矩形（溢出折叠是**布局结果**，没有矩形就
 *      没有"可用宽度"，也就无从断言折叠）。
 *
 *      **负例为何非空转**（本文件的核心论证）：每个负例都断言**具体的错误码**
 *      与**失败后状态未被改动**。若把实现里的校验改成"恒返回无问题"，则
 *      ① `RejectsBadArguments` 会因期望 XG_BAD_PARAM / XG_RANGE 而得到 XG_OK
 *      ⇒ 失败；② `StaleHandleIsRejected` 会因期望 XG_STALE_HANDLE 而得到
 *      XG_OK ⇒ 失败；③ `CrossThreadAccessIsRejected` 会因期望 XG_WRONG_THREAD
 *      而得到 XG_OK ⇒ 失败；④ `OverflowIsLayoutResult` 会因"折叠数应由宽度裁定"
 *      而失败；⑤ `DisabledItemDoesNotToggle` 会因"禁用条目不得翻转勾选态"而失败。
 *
 *      **溢出是布局结果而不是数据**：本文件刻意**不**指定"哪几个条目被折叠"，
 *      只给定可用宽度，断言折叠数随宽度与条目可见性变化——这正是"双真相"被
 *      排除的判据。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/toolbar、widget/widget、widget/interaction、
 *          widget/a11y、render/paintsink、widget/internal/toolbarimpl、
 *          widget/internal/widgetcore
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 工具栏控件实现）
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
#include "XGUI/Widget/Toolbar.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/Controls/Chrome/ToolbarImpl.h"
#include "Widget/Internal/WidgetCore.h"

namespace {

/// 创建一个工具栏控件并给它一个已分配的矩形（溢出折叠需要可用宽度）。
XgWidget makeToolbar(float width, float height) {
    XgWidget w = XG_HANDLE_NULL;
    if (XgWidget_Create(XG_WIDGET_KIND_TOOLBAR, XG_HANDLE_NULL, &w) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, width, height);
    (void)XgWidgetCore_Arrange(w, &rect);
    return w;
}

/// 造一条工具栏条目描述（版本化选项结构：structSize 必须与冻结头一致）。
XgToolbarItemOpts makeOpts(const char* text, XgToolbarItemKind kind, uint32_t flags) {
    XgToolbarItemOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(XgToolbarItemOpts));
    opts.text = text;
    opts.tooltip = nullptr;
    opts.kind = kind;
    opts.flags = flags;
    return opts;
}

/// 造一个"非法枚举值"：按位复制，绕开编译期的枚举取值范围检查
/// （GCC 给 2 值枚举用 1 字节底层类型，越界字面量会被 -Wconversion 拒绝）。
/// ⚠ **必须整体 no_sanitize("undefined")**：越界枚举值按 C++ 标准就是 UB，UBSan
///   的 enum 检查会报"load of value 2, which is not a valid value for type"——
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

XG_TEST(Toolbar, AddAndQueryRoundTrip) {
    XgWidget w = makeToolbar(400.0f, 40.0f);
    int32_t index = -1;

    XgToolbarItemOpts button = makeOpts("打开", XG_TOOLBAR_ITEM_KIND_BUTTON, 0u);
    CHECK_EQ(XgToolbar_AddItem(w, &button, &index), XG_OK);
    CHECK_EQ(index, 0);

    XgToolbarItemOpts separator = makeOpts(nullptr, XG_TOOLBAR_ITEM_KIND_SEPARATOR, 0u);
    CHECK_EQ(XgToolbar_AddItem(w, &separator, &index), XG_OK);
    CHECK_EQ(index, 1);

    int32_t count = -1;
    CHECK_EQ(XgToolbar_AskItemCount(w, &count), XG_OK);
    CHECK_EQ(count, 2);

    const char* text = nullptr;
    int32_t len = -1;
    CHECK_EQ(XgToolbar_AskItemText(w, 0, &text, &len), XG_OK);
    CHECK(text != nullptr);
    if (text != nullptr) {
        CHECK_EQ(len, 6);  /* "打开" = 2 汉字 × 3 字节 */
        CHECK(strcmp(text, "打开") == 0);
    }

    XgToolbarOrientation orientation = XG_TOOLBAR_ORIENTATION_VERTICAL;
    CHECK_EQ(XgToolbar_AskOrientation(w, &orientation), XG_OK);
    CHECK_EQ(orientation, XG_TOOLBAR_ORIENTATION_HORIZONTAL);
    CHECK_EQ(XgToolbar_SetOrientation(w, XG_TOOLBAR_ORIENTATION_VERTICAL), XG_OK);
    CHECK_EQ(XgToolbar_AskOrientation(w, &orientation), XG_OK);
    CHECK_EQ(orientation, XG_TOOLBAR_ORIENTATION_VERTICAL);
}

XG_TEST(Toolbar, SetItemTextAndRemoveRoundTrip) {
    XgWidget w = makeToolbar(400.0f, 40.0f);
    int32_t index = -1;
    XgToolbarItemOpts opts = makeOpts("旧", XG_TOOLBAR_ITEM_KIND_BUTTON, 0u);
    CHECK_EQ(XgToolbar_AddItem(w, &opts, &index), XG_OK);

    CHECK_EQ(XgToolbar_SetItemText(w, 0, "新的文本"), XG_OK);
    const char* text = nullptr;
    CHECK_EQ(XgToolbar_AskItemText(w, 0, &text, nullptr), XG_OK);
    CHECK(text != nullptr);
    if (text != nullptr) {
        CHECK(strcmp(text, "新的文本") == 0);
    }

    CHECK_EQ(XgToolbar_RemoveItem(w, 0), XG_OK);
    int32_t count = -1;
    CHECK_EQ(XgToolbar_AskItemCount(w, &count), XG_OK);
    CHECK_EQ(count, 0);
}

/* ── 溢出折叠是布局结果 ───────────────────────────────────────────────── */

XG_TEST(Toolbar, OverflowIsLayoutResult) {
    XgWidget w = makeToolbar(60.0f, 40.0f);  /* 宽度只够放下两三个条目 */
    int32_t index = -1;
    for (int32_t i = 0; i < 6; ++i) {
        XgToolbarItemOpts opts = makeOpts("条目条目条目", XG_TOOLBAR_ITEM_KIND_BUTTON, 0u);
        CHECK_EQ(XgToolbar_AddItem(w, &opts, &index), XG_OK);
    }

    bool overflowing = false;
    int32_t count = -1;
    CHECK_EQ(XgToolbar_AskOverflow(w, &overflowing, &count), XG_OK);
    CHECK(overflowing);
    CHECK(count > 0);
    CHECK(count <= 6);

    /* 隐藏条目不占位 ⇒ 折叠数减少 */
    const int32_t folded = count;
    CHECK_EQ(XgToolbar_SetItemVisible(w, 0, false), XG_OK);
    CHECK_EQ(XgToolbar_AskOverflow(w, &overflowing, &count), XG_OK);
    CHECK(count < folded);

    /* 禁用溢出 ⇒ 始终平铺（宽度不足时条目被裁剪，而不是折叠） */
    CHECK_EQ(XgToolbar_SetOverflowEnabled(w, false), XG_OK);
    CHECK_EQ(XgToolbar_AskOverflow(w, &overflowing, &count), XG_OK);
    CHECK(!overflowing);
    CHECK_EQ(count, 0);
    CHECK_EQ(XgToolbar_SetOverflowEnabled(w, true), XG_OK);
    CHECK_EQ(XgToolbar_AskOverflow(w, &overflowing, &count), XG_OK);
    CHECK(overflowing);
}

XG_TEST(Toolbar, HiddenItemsDoNotOccupySpace) {
    XgWidget w = makeToolbar(400.0f, 40.0f);
    int32_t index = -1;
    XgToolbarItemOpts opts = makeOpts("条目", XG_TOOLBAR_ITEM_KIND_BUTTON, 0u);
    CHECK_EQ(XgToolbar_AddItem(w, &opts, &index), XG_OK);
    CHECK_EQ(XgToolbar_AddItem(w, &opts, &index), XG_OK);

    bool overflowing = false;
    int32_t count = -1;
    CHECK_EQ(XgToolbar_AskOverflow(w, &overflowing, &count), XG_OK);
    CHECK(!overflowing);

    CHECK_EQ(XgToolbar_SetItemVisible(w, 0, false), XG_OK);
    CHECK_EQ(XgToolbar_AskOverflow(w, &overflowing, &count), XG_OK);
    CHECK(!overflowing);
    /* 条目数不变（隐藏 ≠ 删除） */
    int32_t items = -1;
    CHECK_EQ(XgToolbar_AskItemCount(w, &items), XG_OK);
    CHECK_EQ(items, 2);
}

/* ── 状态机：条目激活与勾选聚合 ───────────────────────────────────────── */

XG_TEST(Toolbar, ActivateItemTogglesCheckState) {
    XgWidget w = makeToolbar(400.0f, 40.0f);
    int32_t index = -1;
    XgToolbarItemOpts checkable = makeOpts("勾选项", XG_TOOLBAR_ITEM_KIND_BUTTON,
                                           XG_TOOLBAR_ITEM_FLAG_CHECKABLE);
    CHECK_EQ(XgToolbar_AddItem(w, &checkable, &index), XG_OK);

    uint32_t bits = 0u;
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_CHECKED) == 0u);

    /* 激活可勾选条目 ⇒ 翻转勾选态并映射到 XG_STATE_CHECKED */
    CHECK_EQ(XgIToolbar_ActivateItem(w, 0), XG_OK);
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_CHECKED) != 0u);

    /* 再激活 ⇒ 取消勾选 */
    CHECK_EQ(XgIToolbar_ActivateItem(w, 0), XG_OK);
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_CHECKED) == 0u);
}

XG_TEST(Toolbar, PartialCheckMapsToIndeterminate) {
    XgWidget w = makeToolbar(400.0f, 40.0f);
    int32_t index = -1;
    XgToolbarItemOpts opts = makeOpts("勾选项", XG_TOOLBAR_ITEM_KIND_BUTTON,
                                       XG_TOOLBAR_ITEM_FLAG_CHECKABLE);
    CHECK_EQ(XgToolbar_AddItem(w, &opts, &index), XG_OK);
    CHECK_EQ(XgToolbar_AddItem(w, &opts, &index), XG_OK);

    CHECK_EQ(XgIToolbar_ActivateItem(w, 0), XG_OK);
    uint32_t bits = 0u;
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    /* 一个勾一个不勾 ⇒ 部分勾选（INDETERMINATE） */
    CHECK((bits & XG_STATE_INDETERMINATE) != 0u);
    CHECK((bits & XG_STATE_CHECKED) == 0u);

    CHECK_EQ(XgIToolbar_ActivateItem(w, 1), XG_OK);
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_CHECKED) != 0u);
    CHECK((bits & XG_STATE_INDETERMINATE) == 0u);
}

XG_TEST(Toolbar, DisabledItemDoesNotToggle) {
    XgWidget w = makeToolbar(400.0f, 40.0f);
    int32_t index = -1;
    XgToolbarItemOpts opts = makeOpts("禁用项", XG_TOOLBAR_ITEM_KIND_BUTTON,
                                       XG_TOOLBAR_ITEM_FLAG_CHECKABLE | XG_TOOLBAR_ITEM_FLAG_DISABLED);
    CHECK_EQ(XgToolbar_AddItem(w, &opts, &index), XG_OK);

    CHECK_EQ(XgIToolbar_ActivateItem(w, 0), XG_OK);
    uint32_t bits = 0u;
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    /* 强制规则：DISABLED 下交互转移不生效 ⇒ 勾选态不得翻转 */
    CHECK((bits & XG_STATE_CHECKED) == 0u);
    CHECK((bits & XG_STATE_ACTIVE) == 0u);
    CHECK((bits & XG_STATE_PRESSED) == 0u);
}

/* ── 负例（错误路径） ─────────────────────────────────────────────────── */

XG_TEST(Toolbar, RejectsBadArguments) {
    XgWidget w = makeToolbar(400.0f, 40.0f);
    int32_t index = -1;

    XgToolbarItemOpts opts = makeOpts("条目", XG_TOOLBAR_ITEM_KIND_BUTTON, 0u);
    CHECK_EQ(XgToolbar_AddItem(w, nullptr, &index), XG_BAD_PARAM);
    CHECK_EQ(XgToolbar_AddItem(w, &opts, nullptr), XG_BAD_PARAM);
    /* 版本化选项结构：尺寸不符即拒收 */
    XgToolbarItemOpts wrong = opts;
    wrong.structSize = static_cast<int32_t>(sizeof(XgToolbarItemOpts)) - 1;
    CHECK_EQ(XgToolbar_AddItem(w, &wrong, &index), XG_BAD_PARAM);
    /* 种类枚举非法（枚举底层类型的取值范围内，但不是合法枚举值） */
    XgToolbarItemOpts badKind = opts;
    badKind.kind = invalidEnum<XgToolbarItemKind>(3);
    CHECK_EQ(XgToolbar_AddItem(w, &badKind, &index), XG_BAD_PARAM);
    /* 空句柄与种类不符的句柄 */
    CHECK_EQ(XgToolbar_AskItemCount(XG_HANDLE_NULL, &index), XG_BAD_PARAM);
    XgWidget panel = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &panel), XG_OK);
    CHECK_EQ(XgToolbar_AskItemCount(panel, &index), XG_BAD_PARAM);
    /* 出参为空 */
    CHECK_EQ(XgToolbar_AskItemCount(w, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgToolbar_AskItemText(w, 0, nullptr, nullptr), XG_BAD_PARAM);
    /* 越界 */
    const char* text = nullptr;
    CHECK_EQ(XgToolbar_AskItemText(w, 5, &text, nullptr), XG_RANGE);
    CHECK_EQ(XgToolbar_RemoveItem(w, 5), XG_RANGE);
    CHECK_EQ(XgToolbar_SetItemVisible(w, -1, true), XG_RANGE);
    /* 空文字指针 */
    CHECK_EQ(XgToolbar_SetItemText(w, 0, nullptr), XG_BAD_PARAM);
    /* 方向枚举非法（枚举底层类型的取值范围内，但不是合法枚举值） */
    CHECK_EQ(XgToolbar_SetOrientation(w, invalidEnum<XgToolbarOrientation>(2)), XG_BAD_PARAM);

    /* 全部失败之后：一个条目也没进去 */
    int32_t count = -1;
    CHECK_EQ(XgToolbar_AskItemCount(w, &count), XG_OK);
    CHECK_EQ(count, 0);
}

XG_TEST(Toolbar, StaleHandleIsRejected) {
    XgWidget w = makeToolbar(400.0f, 40.0f);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(XgWidget_RequestDestroy(w), XG_OK);
    CHECK_EQ(XgWidget_PumpDeferredDeletes(), XG_OK);

    int32_t count = 0;
    CHECK_EQ(XgToolbar_AskItemCount(w, &count), XG_STALE_HANDLE);
    bool overflowing = false;
    CHECK_EQ(XgToolbar_AskOverflow(w, &overflowing, nullptr), XG_STALE_HANDLE);
}

XG_TEST(Toolbar, CrossThreadAccessIsRejected) {
    XgWidget w = makeToolbar(400.0f, 40.0f);
    CHECK(w != XG_HANDLE_NULL);
    XgStatus observed = XG_OK;
    std::thread worker([w, &observed]() {
        int32_t count = 0;
        observed = XgToolbar_AskItemCount(w, &count);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
}

/* ── 四件套：默认绘制 / a11y 角色 ─────────────────────────────────────── */

XG_TEST(Toolbar, DefaultPaintEmitsVisibleCommands) {
    XgWidget w = makeToolbar(400.0f, 40.0f);
    int32_t index = -1;
    XgToolbarItemOpts button = makeOpts("打开", XG_TOOLBAR_ITEM_KIND_BUTTON, 0u);
    CHECK_EQ(XgToolbar_AddItem(w, &button, &index), XG_OK);
    XgToolbarItemOpts separator = makeOpts(nullptr, XG_TOOLBAR_ITEM_KIND_SEPARATOR, 0u);
    CHECK_EQ(XgToolbar_AddItem(w, &separator, &index), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 18, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);

    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.scale = 1.0f;
    CHECK_EQ(XgIToolbar_DefaultPaint(w, &ctx, nullptr), XG_OK);

    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 底板 + 条目块 + 分隔线 ⇒ 至少 3 条命令 */
    CHECK(count >= 3u);
    XgArena_Destroy(arena);
}

XG_TEST(Toolbar, A11yRoleIsToolbar) {
    XgWidget w = makeToolbar(400.0f, 40.0f);
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgIToolbar_AskRole(w, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_TOOLBAR);

    int32_t index = -1;
    XgToolbarItemOpts opts = makeOpts("条目", XG_TOOLBAR_ITEM_KIND_BUTTON, 0u);
    CHECK_EQ(XgToolbar_AddItem(w, &opts, &index), XG_OK);
    CHECK_EQ(XgA11y_AskRole(w, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_TOOLBAR);
}
