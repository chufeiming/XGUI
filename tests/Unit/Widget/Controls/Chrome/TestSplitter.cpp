/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestSplitter.cpp
 *  模块:   tests（单元测试） / widget/splitter（分割器控件）
 *  职责:   分割器控件的面板集合、尺寸数组、拖拽三段式与默认绘制断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/SplitterImpl.h` 与
 *      `Widget/Internal/WidgetCore.h`（内部私有头），因而能调用默认绘制入口
 *      `XgISplitter_DefaultPaint()` 并把控件**布置**（Arrange）出矩形。
 *
 *      **负例为何非空转**（本文件的核心论证）：每个负例都断言**具体的错误码**
 *      与**失败后状态未被改动**。若把实现里的校验改成"恒返回无问题"，则
 *      ① `RejectsBadArguments` 会因期望 XG_BAD_PARAM / XG_RANGE 而得到 XG_OK
 *      ⇒ 失败；② `StaleHandleIsRejected` 会因期望 XG_STALE_HANDLE 而得到
 *      XG_OK ⇒ 失败；③ `CrossThreadAccessIsRejected` 会因期望 XG_WRONG_THREAD
 *      而得到 XG_OK ⇒ 失败；④ `DragThreeStageIsStrict` 会因"未 BeginDrag 就不
 *      能 DragTo"与"不能同时拖两条"而失败；⑤ `PaneSizeMismatchIsRejected` 会因
 *      "尺寸数组长度必须等于面板数"而失败。
 *
 *      **拖拽三段式是本控件的核心契约**：分开断言 Begin / DragTo / End 三个
 *      出口，比"调一次拖拽看结果"强得多——三段中任一段被抹平（如让 DragTo 在
 *      未 Begin 时也接受），本文件立刻判红。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/splitter、widget/widget、widget/interaction、
 *          widget/a11y、render/paintsink、widget/internal/splitterimpl、
 *          widget/internal/widgetcore
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 分割器控件实现）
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
#include "XGUI/Widget/Splitter.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/Controls/Chrome/SplitterImpl.h"
#include "Widget/Internal/WidgetCore.h"

namespace {

/// 创建一个分割器控件并给它一个已分配的矩形（默认绘制要读到 bounds）。
XgWidget makeSplitter(float width, float height) {
    XgWidget w = XG_HANDLE_NULL;
    if (XgWidget_Create(XG_WIDGET_KIND_SPLITTER, XG_HANDLE_NULL, &w) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, width, height);
    (void)XgWidgetCore_Arrange(w, &rect);
    return w;
}

/// 创建一个作为面板的普通控件。
XgWidget makePane() {
    XgWidget w = XG_HANDLE_NULL;
    if (XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &w) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    return w;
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

XG_TEST(Splitter, AddAndQueryRoundTrip) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    XgWidget left = makePane();
    XgWidget right = makePane();

    int32_t index = -1;
    CHECK_EQ(XgSplitter_AddPane(w, left, 120.0f, &index), XG_OK);
    CHECK_EQ(index, 0);
    CHECK_EQ(XgSplitter_AddPane(w, right, 240.0f, &index), XG_OK);
    CHECK_EQ(index, 1);

    int32_t count = -1;
    CHECK_EQ(XgSplitter_AskPaneCount(w, &count), XG_OK);
    CHECK_EQ(count, 2);

    XgSplitterOrientation orientation = XG_SPLITTER_ORIENTATION_VERTICAL;
    CHECK_EQ(XgSplitter_AskOrientation(w, &orientation), XG_OK);
    CHECK_EQ(orientation, XG_SPLITTER_ORIENTATION_HORIZONTAL);
    CHECK_EQ(XgSplitter_SetOrientation(w, XG_SPLITTER_ORIENTATION_VERTICAL), XG_OK);
    CHECK_EQ(XgSplitter_AskOrientation(w, &orientation), XG_OK);
    CHECK_EQ(orientation, XG_SPLITTER_ORIENTATION_VERTICAL);
}

XG_TEST(Splitter, PaneSizesRoundTrip) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    XgWidget left = makePane();
    XgWidget right = makePane();
    int32_t index = -1;
    CHECK_EQ(XgSplitter_AddPane(w, left, 100.0f, &index), XG_OK);
    CHECK_EQ(XgSplitter_AddPane(w, right, 200.0f, &index), XG_OK);

    const float sizes[2] = {150.0f, 250.0f};
    CHECK_EQ(XgSplitter_SetPaneSizes(w, sizes, 2), XG_OK);

    float readback[2] = {0.0f, 0.0f};
    int32_t count = -1;
    CHECK_EQ(XgSplitter_AskPaneSizes(w, readback, 2, &count), XG_OK);
    CHECK_EQ(count, 2);
    CHECK_NEAR(readback[0], 150.0, 0.01);
    CHECK_NEAR(readback[1], 250.0, 0.01);

    /* 可空 ⇒ 按等分重置（期望值清零，布局求解器自然等分） */
    CHECK_EQ(XgSplitter_SetPaneSizes(w, nullptr, 2), XG_OK);
    CHECK_EQ(XgSplitter_AskPaneSizes(w, readback, 2, &count), XG_OK);
    CHECK_NEAR(readback[0], 0.0, 0.01);
    CHECK_NEAR(readback[1], 0.0, 0.01);
}

XG_TEST(Splitter, AskPaneSizesIsTwoStage) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    XgWidget pane = makePane();
    int32_t index = -1;
    CHECK_EQ(XgSplitter_AddPane(w, pane, 100.0f, &index), XG_OK);

    /* 第一段：只取数量 */
    int32_t count = -1;
    CHECK_EQ(XgSplitter_AskPaneSizes(w, nullptr, 0, &count), XG_OK);
    CHECK_EQ(count, 1);

    /* 第二段：容量不足 ⇒ XG_OVERFLOW，且**已写入需求数** */
    float readback[1] = {0.0f};
    count = -1;
    CHECK_EQ(XgSplitter_AskPaneSizes(w, readback, 0, &count), XG_OVERFLOW);
    CHECK_EQ(count, 1);
}

XG_TEST(Splitter, HandleWidthRoundTrip) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    float width = -1.0f;
    CHECK_EQ(XgSplitter_AskHandleWidth(w, &width), XG_OK);
    CHECK(width > 0.0f);  /* 未显式设置时取样式默认 */

    CHECK_EQ(XgSplitter_SetHandleWidth(w, 8.0f), XG_OK);
    CHECK_EQ(XgSplitter_AskHandleWidth(w, &width), XG_OK);
    CHECK_NEAR(width, 8.0, 0.01);
}

/* ── 拖拽三段式 ───────────────────────────────────────────────────────── */

XG_TEST(Splitter, DragThreeStageIsStrict) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    XgWidget left = makePane();
    XgWidget right = makePane();
    int32_t index = -1;
    CHECK_EQ(XgSplitter_AddPane(w, left, 100.0f, &index), XG_OK);
    CHECK_EQ(XgSplitter_AddPane(w, right, 200.0f, &index), XG_OK);

    /* 未 BeginDrag ⇒ DragTo 拒绝（XG_WIDGET_BUSY） */
    CHECK_EQ(XgSplitter_DragTo(w, 150.0f), XG_WIDGET_BUSY);

    /* 分隔条号越界（面板数 2 ⇒ 合法分隔条号只有 0） */
    CHECK_EQ(XgSplitter_BeginDrag(w, 1, 100.0f), XG_RANGE);
    CHECK_EQ(XgSplitter_BeginDrag(w, -1, 100.0f), XG_RANGE);

    /* 正常三段 */
    CHECK_EQ(XgSplitter_BeginDrag(w, 0, 100.0f), XG_OK);
    bool dragging = false;
    CHECK_EQ(XgSplitter_AskDragging(w, &dragging), XG_OK);
    CHECK(dragging);

    /* 已有分隔条在拖 ⇒ 拒绝第二次 BeginDrag */
    CHECK_EQ(XgSplitter_BeginDrag(w, 0, 120.0f), XG_WIDGET_BUSY);

    /* 拖动 ⇒ 两侧面板尺寸此消彼长 */
    CHECK_EQ(XgSplitter_DragTo(w, 150.0f), XG_OK);
    float sizes[2] = {0.0f, 0.0f};
    int32_t count = -1;
    CHECK_EQ(XgSplitter_AskPaneSizes(w, sizes, 2, &count), XG_OK);
    CHECK_NEAR(sizes[0], 150.0, 0.01);
    CHECK_NEAR(sizes[1], 150.0, 0.01);

    /* 结束 ⇒ 不再是拖拽态；且 EndDrag 幂等 */
    CHECK_EQ(XgSplitter_EndDrag(w), XG_OK);
    CHECK_EQ(XgSplitter_AskDragging(w, &dragging), XG_OK);
    CHECK(!dragging);
    CHECK_EQ(XgSplitter_EndDrag(w), XG_OK);
}

XG_TEST(Splitter, DragDrivesStateBit) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    XgWidget left = makePane();
    XgWidget right = makePane();
    int32_t index = -1;
    CHECK_EQ(XgSplitter_AddPane(w, left, 100.0f, &index), XG_OK);
    CHECK_EQ(XgSplitter_AddPane(w, right, 200.0f, &index), XG_OK);

    uint32_t bits = 0u;
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_DRAGGING) == 0u);

    CHECK_EQ(XgSplitter_BeginDrag(w, 0, 100.0f), XG_OK);
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_DRAGGING) != 0u);

    CHECK_EQ(XgSplitter_EndDrag(w), XG_OK);
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_DRAGGING) == 0u);
}

/* ── 负例（错误路径） ─────────────────────────────────────────────────── */

XG_TEST(Splitter, RejectsBadArguments) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    XgWidget pane = makePane();
    int32_t index = -1;

    CHECK_EQ(XgSplitter_AddPane(w, pane, 100.0f, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgSplitter_AddPane(w, XG_HANDLE_NULL, 100.0f, &index), XG_BAD_PARAM);
    CHECK_EQ(XgSplitter_AskPaneCount(w, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgSplitter_AskPaneCount(XG_HANDLE_NULL, &index), XG_BAD_PARAM);
    CHECK_EQ(XgSplitter_AskHandleWidth(w, nullptr), XG_BAD_PARAM);
    /* 负厚度非法 */
    CHECK_EQ(XgSplitter_SetHandleWidth(w, -1.0f), XG_BAD_PARAM);
    /* 方向枚举非法（枚举底层类型的取值范围内，但不是合法枚举值） */
    CHECK_EQ(XgSplitter_SetOrientation(w, invalidEnum<XgSplitterOrientation>(2)), XG_BAD_PARAM);
    /* 种类不符的句柄 */
    XgWidget button = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &button), XG_OK);
    CHECK_EQ(XgSplitter_AskPaneCount(button, &index), XG_BAD_PARAM);

    /* 全部失败之后：一个面板也没进去 */
    int32_t count = -1;
    CHECK_EQ(XgSplitter_AskPaneCount(w, &count), XG_OK);
    CHECK_EQ(count, 0);
}

XG_TEST(Splitter, PaneSizeMismatchIsRejected) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    XgWidget pane = makePane();
    int32_t index = -1;
    CHECK_EQ(XgSplitter_AddPane(w, pane, 100.0f, &index), XG_OK);

    const float sizes[2] = {10.0f, 20.0f};
    /* 尺寸数组长度必须等于面板数 */
    CHECK_EQ(XgSplitter_SetPaneSizes(w, sizes, 2), XG_BAD_PARAM);
    float readback[1] = {0.0f};
    int32_t count = -1;
    CHECK_EQ(XgSplitter_AskPaneSizes(w, readback, 1, &count), XG_OK);
    CHECK_NEAR(readback[0], 100.0, 0.01);  /* 失败不改状态 */
}

XG_TEST(Splitter, DuplicatePaneIsRejected) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    XgWidget pane = makePane();
    int32_t index = -1;
    CHECK_EQ(XgSplitter_AddPane(w, pane, 100.0f, &index), XG_OK);
    CHECK_EQ(XgSplitter_AddPane(w, pane, 100.0f, &index), XG_ALREADY_EXISTS);
    int32_t count = -1;
    CHECK_EQ(XgSplitter_AskPaneCount(w, &count), XG_OK);
    CHECK_EQ(count, 1);
}

XG_TEST(Splitter, StaleHandleIsRejected) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(XgWidget_RequestDestroy(w), XG_OK);
    CHECK_EQ(XgWidget_PumpDeferredDeletes(), XG_OK);

    int32_t count = 0;
    CHECK_EQ(XgSplitter_AskPaneCount(w, &count), XG_STALE_HANDLE);
    float width = 0.0f;
    CHECK_EQ(XgSplitter_AskHandleWidth(w, &width), XG_STALE_HANDLE);
}

XG_TEST(Splitter, CrossThreadAccessIsRejected) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    CHECK(w != XG_HANDLE_NULL);
    XgStatus observed = XG_OK;
    std::thread worker([w, &observed]() {
        int32_t count = 0;
        observed = XgSplitter_AskPaneCount(w, &count);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
}

/* ── 四件套：默认绘制 / a11y 角色 ─────────────────────────────────────── */

XG_TEST(Splitter, DefaultPaintEmitsVisibleCommands) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    XgWidget left = makePane();
    XgWidget right = makePane();
    int32_t index = -1;
    CHECK_EQ(XgSplitter_AddPane(w, left, 100.0f, &index), XG_OK);
    CHECK_EQ(XgSplitter_AddPane(w, right, 200.0f, &index), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 18, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);

    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.scale = 1.0f;
    CHECK_EQ(XgISplitter_DefaultPaint(w, &ctx, nullptr), XG_OK);

    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 两个面板 ⇒ 至少一条分隔条 */
    CHECK(count >= 1u);
    XgArena_Destroy(arena);
}

XG_TEST(Splitter, A11yRoleIsSplitter) {
    XgWidget w = makeSplitter(400.0f, 300.0f);
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    /* 有效角色恒为 SPLITTER；⚠ 平台映射表（A11y.cpp 的 kRoleMap）当前没有
     * SPLITTER 项 ⇒ `XgA11y_Register()` 返回 XG_A11Y_MAPPING_MISSING 且不建立
     * 影子（负责人接线项，已登记）。故此处断言"选对了哪个角色"。 */
    CHECK_EQ(XgISplitter_AskRole(w, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_SPLITTER);
}
