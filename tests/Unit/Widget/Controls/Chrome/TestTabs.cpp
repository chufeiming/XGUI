/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestTabs.cpp
 *  模块:   tests（单元测试） / widget/tabs（选项卡控件）
 *  职责:   选项卡控件的页签集合、当前页状态机、布局查询、关闭语义与默认绘制断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/TabsImpl.h` 与
 *      `Widget/Internal/WidgetCore.h`（内部私有头），因而能直接调用默认绘制
 *      入口 `XgITabs_DefaultPaint()` 并把控件**布置**（Arrange）出矩形——
 *      默认绘制要读到 bounds 才能算出页签栏矩形，否则它只能画空气。
 *
 *      **负例为何非空转**（本文件的核心论证）：每个负例都断言**具体的错误码**
 *      与**失败后状态未被改动**。若把实现里的校验改成"恒返回无问题"，则
 *      ① `RejectsBadArguments` 会因期望 XG_BAD_PARAM 而得到 XG_OK ⇒ 失败；
 *      ② `StaleHandleIsRejected` 会因期望 XG_STALE_HANDLE 而得到 XG_OK ⇒ 失败；
 *      ③ `CrossThreadAccessIsRejected` 会因期望 XG_WRONG_THREAD 而得到 XG_OK
 *      ⇒ 失败；④ `CloseRequiresClosableFlag` 会因期望 XG_READONLY 而得到 XG_OK
 *      ⇒ 失败；⑤ `RemoveKeepsStateConsistent` 会因"页签数不应变化"而失败。
 *      换言之：这些用例断言的是**错误码与状态不变式**，不是"调用没崩"。
 *
 *      **断言的是语义不变式，不是逐个值抄一遍**：页签数、当前页号在增删后的
 *      顺延规则、页签栏矩形恒包含于控件矩形、当前页驱动的状态位——这些才是
 *      "标签页控件做对了没有"的判据。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/tabs、widget/widget、widget/interaction、
 *          widget/a11y、render/paintsink、widget/internal/tabsimpl、
 *          widget/internal/widgetcore
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 选项卡控件实现）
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
#include "XGUI/Widget/Tabs.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/Controls/Chrome/TabsImpl.h"
#include "Widget/Internal/WidgetCore.h"

namespace {

/// 创建一个选项卡控件并给它一个已分配的矩形（默认绘制要读到 bounds）。
XgWidget makeTabs(float width, float height) {
    XgWidget w = XG_HANDLE_NULL;
    if (XgWidget_Create(XG_WIDGET_KIND_TABS, XG_HANDLE_NULL, &w) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, width, height);
    (void)XgWidgetCore_Arrange(w, &rect);
    return w;
}

/// 造一条页签描述（版本化选项结构：structSize 必须与冻结头一致）。
XgTabOpts makeOpts(const char* label, XgWidget page, uint32_t flags) {
    XgTabOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(XgTabOpts));
    opts.label = label;
    opts.page = page;
    opts.flags = flags;
    return opts;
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

XG_TEST(Tabs, AddAndQueryRoundTrip) {
    XgWidget w = makeTabs(200.0f, 120.0f);
    CHECK(w != XG_HANDLE_NULL);

    XgTabOpts first = makeOpts("第一个", XG_HANDLE_NULL, 0u);
    int32_t index = -1;
    CHECK_EQ(XgTabs_AddTab(w, &first, &index), XG_OK);
    CHECK_EQ(index, 0);

    XgTabOpts second = makeOpts("第二个", XG_HANDLE_NULL, XG_TAB_FLAG_CLOSABLE);
    CHECK_EQ(XgTabs_AddTab(w, &second, &index), XG_OK);
    CHECK_EQ(index, 1);

    int32_t count = -1;
    CHECK_EQ(XgTabs_AskTabCount(w, &count), XG_OK);
    CHECK_EQ(count, 2);

    const char* label = nullptr;
    int32_t len = -1;
    CHECK_EQ(XgTabs_AskTabLabel(w, 1, &label, &len), XG_OK);
    CHECK(label != nullptr);
    if (label != nullptr) {
        CHECK_EQ(len, 9);  /* "第二个" = 3 汉字 × 3 字节 */
        CHECK(strcmp(label, "第二个") == 0);
    }

    /* 追加后若此前无当前页 ⇒ 新页签成为当前页 */
    int32_t current = -99;
    CHECK_EQ(XgTabs_AskCurrentIndex(w, &current), XG_OK);
    CHECK_EQ(current, 0);

    XgTabPlacement placement = XG_TAB_PLACEMENT_LEFT;
    CHECK_EQ(XgTabs_AskPlacement(w, &placement), XG_OK);
    CHECK_EQ(placement, XG_TAB_PLACEMENT_TOP);
}

XG_TEST(Tabs, SetLabelAndPlacementRoundTrip) {
    XgWidget w = makeTabs(200.0f, 120.0f);
    XgTabOpts opts = makeOpts("旧标题", XG_HANDLE_NULL, 0u);
    int32_t index = -1;
    CHECK_EQ(XgTabs_AddTab(w, &opts, &index), XG_OK);

    CHECK_EQ(XgTabs_SetTabLabel(w, 0, "新标题"), XG_OK);
    const char* label = nullptr;
    CHECK_EQ(XgTabs_AskTabLabel(w, 0, &label, nullptr), XG_OK);
    CHECK(label != nullptr);
    if (label != nullptr) {
        CHECK(strcmp(label, "新标题") == 0);
    }

    CHECK_EQ(XgTabs_SetPlacement(w, XG_TAB_PLACEMENT_LEFT), XG_OK);
    XgTabPlacement placement = XG_TAB_PLACEMENT_TOP;
    CHECK_EQ(XgTabs_AskPlacement(w, &placement), XG_OK);
    CHECK_EQ(placement, XG_TAB_PLACEMENT_LEFT);
}

XG_TEST(Tabs, LayoutQueriesStayInsideControl) {
    XgWidget w = makeTabs(300.0f, 200.0f);
    XgTabOpts opts = makeOpts("页签", XG_HANDLE_NULL, 0u);
    int32_t index = -1;
    CHECK_EQ(XgTabs_AddTab(w, &opts, &index), XG_OK);

    XgRectF bar = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgTabs_AskTabBarRect(w, &bar), XG_OK);
    CHECK(bar.size.width > 0.0f);
    CHECK(bar.size.height > 0.0f);
    /* 页签栏恒包含于控件矩形 */
    CHECK(bar.origin.x >= 0.0f);
    CHECK(bar.origin.y >= 0.0f);
    CHECK(bar.origin.x + bar.size.width <= 300.0f);
    CHECK(bar.origin.y + bar.size.height <= 200.0f);

    XgRectF tab = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgTabs_AskTabRect(w, 0, &tab), XG_OK);
    /* 页签矩形恒包含于页签栏矩形 */
    CHECK(tab.size.width > 0.0f);
    CHECK(tab.size.height > 0.0f);
    CHECK(tab.origin.x >= bar.origin.x);
    CHECK(tab.origin.x + tab.size.width <= bar.origin.x + bar.size.width);
}

/* ── 状态机（当前页驱动 SELECTED / EXPANDED） ─────────────────────────── */

XG_TEST(Tabs, CurrentIndexDrivesStateBits) {
    XgWidget pageA = XG_HANDLE_NULL;
    XgWidget pageB = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &pageA), XG_OK);
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &pageB), XG_OK);
    XgWidget w = makeTabs(200.0f, 120.0f);

    XgTabOpts optsA = makeOpts("A", pageA, 0u);
    XgTabOpts optsB = makeOpts("B", pageB, 0u);
    int32_t index = -1;
    CHECK_EQ(XgTabs_AddTab(w, &optsA, &index), XG_OK);
    CHECK_EQ(XgTabs_AddTab(w, &optsB, &index), XG_OK);

    /* 第一个页签成为当前页 ⇒ 它的页面被置位 SELECTED + EXPANDED */
    uint32_t bits = 0u;
    CHECK_EQ(XgInteraction_AskState(pageA, &bits), XG_OK);
    CHECK((bits & XG_STATE_SELECTED) != 0u);
    CHECK((bits & XG_STATE_EXPANDED) != 0u);
    CHECK_EQ(XgInteraction_AskState(pageB, &bits), XG_OK);
    CHECK((bits & XG_STATE_SELECTED) == 0u);
    CHECK((bits & XG_STATE_EXPANDED) == 0u);

    /* 切换当前页 ⇒ 旧页的两个位被清除，新页置位 */
    CHECK_EQ(XgTabs_SetCurrentIndex(w, 1), XG_OK);
    CHECK_EQ(XgInteraction_AskState(pageA, &bits), XG_OK);
    CHECK((bits & XG_STATE_SELECTED) == 0u);
    CHECK((bits & XG_STATE_EXPANDED) == 0u);
    CHECK_EQ(XgInteraction_AskState(pageB, &bits), XG_OK);
    CHECK((bits & XG_STATE_SELECTED) != 0u);
    CHECK((bits & XG_STATE_EXPANDED) != 0u);

    /* 控件自身也置位 SELECTED（"我有当前页"） */
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_SELECTED) != 0u);

    /* 当前页清空（-1）⇒ 页面上的位被收回 */
    CHECK_EQ(XgTabs_SetCurrentIndex(w, -1), XG_OK);
    CHECK_EQ(XgInteraction_AskState(pageB, &bits), XG_OK);
    CHECK((bits & XG_STATE_SELECTED) == 0u);
    CHECK((bits & XG_STATE_EXPANDED) == 0u);
}

XG_TEST(Tabs, DisabledTabCannotBecomeCurrent) {
    XgWidget w = makeTabs(200.0f, 120.0f);
    XgTabOpts opts = makeOpts("禁用页", XG_HANDLE_NULL, XG_TAB_FLAG_DISABLED);
    int32_t index = -1;
    CHECK_EQ(XgTabs_AddTab(w, &opts, &index), XG_OK);
    /* 首个页签自动成为当前页，但禁用页签不得被再次设为当前页 */
    CHECK_EQ(XgTabs_SetCurrentIndex(w, 0), XG_READONLY);
    int32_t current = -99;
    CHECK_EQ(XgTabs_AskCurrentIndex(w, &current), XG_OK);
    CHECK_EQ(current, 0);
}

/* ── 关闭与移除的语义差异 ─────────────────────────────────────────────── */

XG_TEST(Tabs, CloseRequiresClosableFlag) {
    XgWidget w = makeTabs(200.0f, 120.0f);
    XgTabOpts plain = makeOpts("普通", XG_HANDLE_NULL, 0u);
    XgTabOpts closable = makeOpts("可关闭", XG_HANDLE_NULL, XG_TAB_FLAG_CLOSABLE);
    int32_t index = -1;
    CHECK_EQ(XgTabs_AddTab(w, &plain, &index), XG_OK);
    CHECK_EQ(XgTabs_AddTab(w, &closable, &index), XG_OK);

    /* 未置可关闭标志 ⇒ 拒绝关闭，但移除仍然可用（宿主可自行决定） */
    CHECK_EQ(XgTabs_CloseTab(w, 0), XG_READONLY);
    int32_t count = -1;
    CHECK_EQ(XgTabs_AskTabCount(w, &count), XG_OK);
    CHECK_EQ(count, 2);  /* 失败不改状态 */

    /* 置了可关闭标志 ⇒ 关闭即移除 */
    CHECK_EQ(XgTabs_CloseTab(w, 1), XG_OK);
    CHECK_EQ(XgTabs_AskTabCount(w, &count), XG_OK);
    CHECK_EQ(count, 1);
}

XG_TEST(Tabs, RemoveKeepsStateConsistent) {
    XgWidget w = makeTabs(200.0f, 120.0f);
    XgTabOpts opts = makeOpts("页签", XG_HANDLE_NULL, 0u);
    int32_t index = -1;
    for (int32_t i = 0; i < 3; ++i) {
        CHECK_EQ(XgTabs_AddTab(w, &opts, &index), XG_OK);
    }
    int32_t current = -99;
    CHECK_EQ(XgTabs_AskCurrentIndex(w, &current), XG_OK);
    CHECK_EQ(current, 0);

    /* 移除当前页 ⇒ 当前页号顺延到相邻页（这里移除的是第 0 个 ⇒ 顺延到 0） */
    CHECK_EQ(XgTabs_RemoveTab(w, 0), XG_OK);
    CHECK_EQ(XgTabs_AskCurrentIndex(w, &current), XG_OK);
    CHECK_EQ(current, 0);
    int32_t count = -1;
    CHECK_EQ(XgTabs_AskTabCount(w, &count), XG_OK);
    CHECK_EQ(count, 2);

    /* 移除越界 ⇒ XG_RANGE，且状态不变 */
    CHECK_EQ(XgTabs_RemoveTab(w, 5), XG_RANGE);
    CHECK_EQ(XgTabs_AskTabCount(w, &count), XG_OK);
    CHECK_EQ(count, 2);
}

/* ── 负例（错误路径） ─────────────────────────────────────────────────── */

XG_TEST(Tabs, RejectsBadArguments) {
    XgWidget w = makeTabs(200.0f, 120.0f);
    int32_t index = -1;

    /* 空指针 */
    CHECK_EQ(XgTabs_AddTab(w, nullptr, &index), XG_BAD_PARAM);
    XgTabOpts opts = makeOpts("页签", XG_HANDLE_NULL, 0u);
    CHECK_EQ(XgTabs_AddTab(w, &opts, nullptr), XG_BAD_PARAM);
    /* 版本化选项结构：尺寸不符即拒收 */
    XgTabOpts wrong = opts;
    wrong.structSize = static_cast<int32_t>(sizeof(XgTabOpts)) - 1;
    CHECK_EQ(XgTabs_AddTab(w, &wrong, &index), XG_BAD_PARAM);
    /* 标题为空指针 */
    XgTabOpts noLabel = opts;
    noLabel.label = nullptr;
    CHECK_EQ(XgTabs_AddTab(w, &noLabel, &index), XG_BAD_PARAM);
    /* 空句柄与种类不符的句柄 */
    CHECK_EQ(XgTabs_AskTabCount(XG_HANDLE_NULL, &index), XG_BAD_PARAM);
    XgWidget panel = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &panel), XG_OK);
    CHECK_EQ(XgTabs_AskTabCount(panel, &index), XG_BAD_PARAM);
    /* 出参为空 */
    CHECK_EQ(XgTabs_AskTabCount(w, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTabs_AskCurrentIndex(w, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTabs_AskTabLabel(w, 0, nullptr, nullptr), XG_BAD_PARAM);
    /* 越界 */
    const char* label = nullptr;
    CHECK_EQ(XgTabs_AskTabLabel(w, 3, &label, nullptr), XG_RANGE);
    CHECK_EQ(XgTabs_SetCurrentIndex(w, 7), XG_RANGE);
    CHECK_EQ(XgTabs_SetCurrentIndex(w, -2), XG_RANGE);
    /* 空标签指针 */
    CHECK_EQ(XgTabs_SetTabLabel(w, 0, nullptr), XG_BAD_PARAM);
    /* 摆放位置枚举非法（枚举底层类型的取值范围内，但不是合法枚举值） */
    CHECK_EQ(XgTabs_SetPlacement(w, invalidEnum<XgTabPlacement>(9)), XG_BAD_PARAM);

    /* 全部失败之后：一个页签也没进去 */
    int32_t count = -1;
    CHECK_EQ(XgTabs_AskTabCount(w, &count), XG_OK);
    CHECK_EQ(count, 0);
}

XG_TEST(Tabs, DuplicatePageIsRejected) {
    XgWidget page = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &page), XG_OK);
    XgWidget w = makeTabs(200.0f, 120.0f);

    XgTabOpts opts = makeOpts("页签", page, 0u);
    int32_t index = -1;
    CHECK_EQ(XgTabs_AddTab(w, &opts, &index), XG_OK);
    /* 同一页面控件被第二个页签占用 ⇒ 拒绝 */
    CHECK_EQ(XgTabs_AddTab(w, &opts, &index), XG_ALREADY_EXISTS);
    int32_t count = -1;
    CHECK_EQ(XgTabs_AskTabCount(w, &count), XG_OK);
    CHECK_EQ(count, 1);
}

XG_TEST(Tabs, StaleHandleIsRejected) {
    XgWidget w = makeTabs(200.0f, 120.0f);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(XgWidget_RequestDestroy(w), XG_OK);
    CHECK_EQ(XgWidget_PumpDeferredDeletes(), XG_OK);

    int32_t count = 0;
    CHECK_EQ(XgTabs_AskTabCount(w, &count), XG_STALE_HANDLE);
    XgTabOpts opts = makeOpts("页签", XG_HANDLE_NULL, 0u);
    int32_t index = -1;
    CHECK_EQ(XgTabs_AddTab(w, &opts, &index), XG_STALE_HANDLE);
}

XG_TEST(Tabs, CrossThreadAccessIsRejected) {
    XgWidget w = makeTabs(200.0f, 120.0f);
    CHECK(w != XG_HANDLE_NULL);
    XgStatus observed = XG_OK;
    std::thread worker([w, &observed]() {
        int32_t count = 0;
        observed = XgTabs_AskTabCount(w, &count);
    });
    worker.join();
    /* 亲和违例是可判定的错误码，不是 UB */
    CHECK_EQ(observed, XG_WRONG_THREAD);
}

/* ── 四件套：默认绘制 / a11y 角色 / 样式属性 ──────────────────────────── */

XG_TEST(Tabs, DefaultPaintEmitsVisibleCommands) {
    XgWidget w = makeTabs(300.0f, 200.0f);
    XgTabOpts opts = makeOpts("页签", XG_HANDLE_NULL, 0u);
    int32_t index = -1;
    CHECK_EQ(XgTabs_AddTab(w, &opts, &index), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 16, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);

    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.scale = 1.0f;
    CHECK_EQ(XgITabs_DefaultPaint(w, &ctx, nullptr), XG_OK);

    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 默认绘制必须有可见内容：页签栏底板 + 当前页签 + 分隔线 ⇒ 至少 3 条命令 */
    CHECK(count >= 3u);

    /* 无命令接收器不是错误（"没有可提交的内容"） */
    XgPaintCtx empty;
    memset(&empty, 0, sizeof(empty));
    empty.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    CHECK_EQ(XgITabs_DefaultPaint(w, &empty, nullptr), XG_OK);
    XgArena_Destroy(arena);
}

XG_TEST(Tabs, A11yRoleIsTabList) {
    XgWidget w = makeTabs(200.0f, 120.0f);
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgITabs_AskRole(w, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_TAB_LIST);

    /* 触达控件后即注册可访问影子（TAB_LIST 在平台映射表内 ⇒ 必然注册成功） */
    XgTabOpts opts = makeOpts("页签", XG_HANDLE_NULL, 0u);
    int32_t index = -1;
    CHECK_EQ(XgTabs_AddTab(w, &opts, &index), XG_OK);
    CHECK_EQ(XgA11y_AskRole(w, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_TAB_LIST);
}

XG_TEST(Tabs, MeasureReportsTabBarThickness) {
    XgWidget w = makeTabs(200.0f, 120.0f);
    XgTabOpts opts = makeOpts("页签", XG_HANDLE_NULL, 0u);
    int32_t index = -1;
    CHECK_EQ(XgTabs_AddTab(w, &opts, &index), XG_OK);

    XgMeasureResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgITabs_Measure(w, -1.0f, -1.0f, XG_MEASURE_PREFERRED, &result, nullptr), XG_OK);
    CHECK(result.width > 0.0f);
    CHECK(result.height > 0.0f);
    CHECK(result.height <= 120.0f);
}
