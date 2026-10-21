/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestStyleInvalidation.cpp
 *  模块:   tests（单元测试） / widget（样式失效通知协议）
 *  职责:   A-048 兄弟模块失效通知协议（交互状态版本号 ⇒ 样式重编译）的链路测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件测的是一条链，不是一个函数**：交互状态位改变 ⇒ 交互层版本号
 *      自增 ⇒ 样式层在读编译产物时发现版本不符 ⇒ 该绑定作废重编 ⇒ 命中规则集
 *      与属性值真的变了。链上任一环断了，断言就会红。
 *
 *      **反例必须非空转**：负例要断言"确实没变"（重编计数不变），而不是"没报错"。
 *      只断言"没报错"的测试恒绿 ⇒ 等于没测。
 *
 *      **白盒引用 Internal 私有头**：交互状态版本号与样式绑定旁表是层内私有契约，
 *      测试直接引用（测试目标专许可见 Internal 头）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、widget/internal/interactionstate、widget/internal/styleengine
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（A-048 失效通知协议链路测试）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/InteractionState.h"
#include "Widget/Internal/StyleEngine.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* 样式引擎的内部接口在 xgui_style 命名空间里（层内私有契约） */
using namespace xgui_style;

/* ── 测试夹具 ─────────────────────────────────────────────────────────────── */

/**
 * 共享 Arena：样式表的解析产物在 Arena 内有效，故整个测试文件共用一个
 * （进程退出前不释放——释放会让引擎里仍挂着的样式表句柄悬空）。
 */
XgArena* testArena() {
    static XgArena* arena = nullptr;
    if (arena == nullptr) {
        XgArena_Create(0, &arena);
    }
    return arena;
}

/// 造一个控件（失败返回空句柄）。
XgWidget makeWidget(XgWidgetKind kind, XgWidget parent) {
    XgWidget w = XG_HANDLE_NULL;
    if (XgWidget_Create(kind, parent, &w) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    return w;
}

/// 取样式统计快照（失败返回全 0）。
XgStyleStats statsSnapshot() {
    XgStyleStats stats;
    memset(&stats, 0, sizeof(stats));
    if (XgStyle_AskStats(&stats) != XG_OK) {
        memset(&stats, 0, sizeof(stats));
    }
    return stats;
}

/// 取控件的失效标记（1 = 几何类，2 = 外观类）。
uint32_t dirtyOf(XgHandle widget) {
    uint32_t flags = 0u;
    XgI_StyleAskDirty(widget, &flags);
    return flags;
}

/// 取编译产物的某属性值（不存在时返回 false）。
bool tableValue(XgStyleTable table, XgStylePropId prop, XgStyleValue* out) {
    return XgStyleTable_Get(&table, prop, out) == XG_OK;
}

/// 装一张**应用层**样式表（安装是关键：只有安装过的表才走"读绑定的编译产物"
/// 这条路径 ⇒ 失效协议才在这条路径上生效）。
XgStyleSheet loadAppSheet(const char* text) {
    XgStyleSheet sheet = XG_HANDLE_NULL;
    if (XgStyleSheet_LoadApp(testArena(), text, static_cast<int32_t>(strlen(text)), &sheet) !=
        XG_OK) {
        return XG_HANDLE_NULL;
    }
    return sheet;
}

/// 造一棵"根 → 面板 → 按钮"的树（面板与按钮都是**已挂载**的 ⇒ 样式引擎已登记）。
///
/// ⚠ **根控件没有父 ⇒ 未挂载 ⇒ 样式引擎不登记它**（控件层只在挂载/换父/销毁
///   时登记样式快照）⇒ 故用"根"当纯容器，面板才是样式树上的节点。
void makeTree(XgWidget* root, XgWidget* panel, XgWidget* button) {
    *root = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    *panel = makeWidget(XG_WIDGET_KIND_PANEL, *root);
    *button = makeWidget(XG_WIDGET_KIND_BUTTON, *panel);
}

/* ── 用例 ─────────────────────────────────────────────────────────────────── */

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、交互层：状态版本号（兄弟模块失效通知的一端）
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(StyleInvalidation, InteractionVersionCountsRealChanges) {
    const XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 0u);

    /* T1：指针进入 ⇒ +HOVERED ⇒ 版本号 +1 */
    CHECK_EQ(xgui::widget::InteractionPointerEnter(w), XG_OK);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 1u);

    /* **重复进入：状态位没真变 ⇒ 版本号不动**（否则样式层会被无谓地反复失效） */
    CHECK_EQ(xgui::widget::InteractionPointerEnter(w), XG_OK);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 1u);

    /* T2：指针离开 ⇒ -HOVERED ⇒ 版本号 +1 */
    CHECK_EQ(xgui::widget::InteractionPointerLeave(w), XG_OK);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 2u);

    /* 语义位（公共面可设）同样计版本 */
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_CHECKED, true), XG_OK);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 3u);
    /* 重复置同一位 ⇒ 不计版本 */
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_CHECKED, true), XG_OK);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 3u);
}

XG_TEST(StyleInvalidation, InteractionSnapshotIsConsistent) {
    const XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);

    uint32_t version = 0xFFFFFFFFu;
    const uint32_t bits = xgui::widget::InteractionStateSnapshot(w, &version);
    CHECK_EQ(bits, 0u);
    CHECK_EQ(version, 0u);

    CHECK_EQ(xgui::widget::InteractionPointerEnter(w), XG_OK);
    uint32_t version2 = 0u;
    const uint32_t bits2 = xgui::widget::InteractionStateSnapshot(w, &version2);
    CHECK_EQ(bits2 & XG_STATE_HOVERED, static_cast<uint32_t>(XG_STATE_HOVERED));
    CHECK_EQ(version2, 1u);

    /* 版本号可空：只取掩码也必须可用 */
    CHECK_EQ(xgui::widget::InteractionStateSnapshot(w, nullptr) & XG_STATE_HOVERED,
             static_cast<uint32_t>(XG_STATE_HOVERED));
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、样式层：状态版本比对 ⇒ 编译产物作废重编（A-048 的链路）
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(StyleInvalidation, StateChangeInvalidatesCompiledTable) {
    XgI_StyleReset();
    XgWidget root = XG_HANDLE_NULL;
    XgWidget panel = XG_HANDLE_NULL;
    XgWidget button = XG_HANDLE_NULL;
    makeTree(&root, &panel, &button);
    CHECK(button != XG_HANDLE_NULL);

    const char* text = "Button { background: #0000ff; } Button:hover { background: #ff0000; }";
    const XgStyleSheet sheet = loadAppSheet(text);
    CHECK(sheet != XG_HANDLE_NULL);

    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    /* 未悬停 ⇒ 只命中 Button 规则 ⇒ 蓝色 */
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND, &value));
    CHECK_NEAR(value.color.b, 1.0, 0.001);
    CHECK_NEAR(value.color.r, 0.0, 0.001);

    const XgStyleStats before = statsSnapshot();

    /* 状态变了：置 HOVERED（交互层状态版本号 +1） */
    CHECK_EQ(xgui::widget::InteractionPointerEnter(button), XG_OK);
    CHECK_NE(xgui::widget::InteractionStateVersion(button), 0u);

    /* 再读编译产物 ⇒ 版本不符 ⇒ 该绑定作废 ⇒ 重编译 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    /* **确实变了**：命中规则集变了（:hover 规则开始命中）⇒ 值从蓝变红 */
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND, &value));
    CHECK_NEAR(value.color.r, 1.0, 0.001);
    CHECK_NEAR(value.color.b, 0.0, 0.001);

    /* 重编译计数确实 +1（不是"没报错"，是"确实重编了"） */
    const XgStyleStats after = statsSnapshot();
    CHECK_EQ(after.recompileCount - before.recompileCount, 1);
    /* 外观类失效标记被置位（宿主据此重绘） */
    CHECK_NE(dirtyOf(button) & 2u, 0u);
}

XG_TEST(StyleInvalidation, UnchangedStateDoesNotRecompile) {
    XgI_StyleReset();
    XgWidget root = XG_HANDLE_NULL;
    XgWidget panel = XG_HANDLE_NULL;
    XgWidget button = XG_HANDLE_NULL;
    makeTree(&root, &panel, &button);
    CHECK(button != XG_HANDLE_NULL);

    const char* text = "Button { background: #0000ff; } Button:hover { background: #ff0000; }";
    const XgStyleSheet sheet = loadAppSheet(text);
    CHECK(sheet != XG_HANDLE_NULL);

    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);

    const XgStyleStats before = statsSnapshot();
    /* 状态**没变** ⇒ 反复读编译产物 ⇒ 不得发生任何重编（失效判定不是恒真） */
    for (int32_t i = 0; i < 3; ++i) {
        CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    }
    const XgStyleStats after = statsSnapshot();
    CHECK_EQ(after.recompileCount - before.recompileCount, 0);
    /* 连"尝试重编后按指纹跳过"都不该发生 ⇒ 版本比对在进重编前就短路了 */
    CHECK_EQ(after.skippedCount - before.skippedCount, 0);
    /* 值不变 */
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND, &value));
    CHECK_NEAR(value.color.b, 1.0, 0.001);
}

XG_TEST(StyleInvalidation, StateChangeWithoutRuleMatchDoesNotRecompile) {
    XgI_StyleReset();
    XgWidget root = XG_HANDLE_NULL;
    XgWidget panel = XG_HANDLE_NULL;
    XgWidget button = XG_HANDLE_NULL;
    makeTree(&root, &panel, &button);
    CHECK(button != XG_HANDLE_NULL);

    /* 表里**没有** :hover 规则 ⇒ 悬停不改变命中规则集 ⇒ 不该有重编 */
    const char* text = "Button { background: #0000ff; }";
    const XgStyleSheet sheet = loadAppSheet(text);
    CHECK(sheet != XG_HANDLE_NULL);

    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    const XgStyleStats before = statsSnapshot();

    CHECK_EQ(xgui::widget::InteractionPointerEnter(button), XG_OK);
    CHECK_NE(xgui::widget::InteractionStateVersion(button), 0u);

    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    const XgStyleStats after = statsSnapshot();
    /* 版本变了但命中规则集没变 ⇒ 走"指纹一致 ⇒ 跳过"分支 ⇒ 不计重编译 */
    CHECK_EQ(after.recompileCount - before.recompileCount, 0);
    CHECK_EQ(after.skippedCount - before.skippedCount, 1);
    /* 值不变（确实没变） */
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND, &value));
    CHECK_NEAR(value.color.b, 1.0, 0.001);
}

XG_TEST(StyleInvalidation, HoverPropagatesInheritedValueToChild) {
    XgI_StyleReset();
    XgWidget root = XG_HANDLE_NULL;
    XgWidget panel = XG_HANDLE_NULL;
    XgWidget button = XG_HANDLE_NULL;
    makeTree(&root, &panel, &button);
    CHECK(panel != XG_HANDLE_NULL);
    CHECK(button != XG_HANDLE_NULL);

    /* color 是**可继承**属性 ⇒ 祖先的状态变化会改写后代的属性表 */
    const char* text = "Panel:hover { color: #ff0000; }";
    const XgStyleSheet sheet = loadAppSheet(text);
    CHECK(sheet != XG_HANDLE_NULL);

    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    /* 未悬停 ⇒ 面板没设 color ⇒ 子控件继承不到 ⇒ 表里无 color */
    CHECK(!tableValue(table, XG_STYLE_PROP_COLOR, &value));

    CHECK_EQ(xgui::widget::InteractionPointerEnter(panel), XG_OK);

    /* 读面板 ⇒ 面板的状态版本被检出 ⇒ 重编 ⇒ 沿祖先链把继承值推给后代 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, panel, &table), XG_OK);
    /* 读子控件 ⇒ 继承值已更新（确实变了） */
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.r, 1.0, 0.001);
}

XG_TEST(StyleInvalidation, RepeatedStateSequenceIsDeterministic) {
    XgI_StyleReset();
    XgWidget root = XG_HANDLE_NULL;
    XgWidget panel = XG_HANDLE_NULL;
    XgWidget button = XG_HANDLE_NULL;
    makeTree(&root, &panel, &button);
    CHECK(button != XG_HANDLE_NULL);

    const char* text = "Button { background: #0000ff; } Button:hover { background: #ff0000; }";
    const XgStyleSheet sheet = loadAppSheet(text);
    CHECK(sheet != XG_HANDLE_NULL);

    XgStyleTable table;
    XgStyleValue first;
    XgStyleValue second;
    /* 第一轮：进入 → 读 */
    CHECK_EQ(xgui::widget::InteractionPointerEnter(button), XG_OK);
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND, &first));
    /* 第二轮：离开 → 再进入 → 读 */
    CHECK_EQ(xgui::widget::InteractionPointerLeave(button), XG_OK);
    CHECK_EQ(xgui::widget::InteractionPointerEnter(button), XG_OK);
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND, &second));
    /* **逐位相同**：同一串状态变化两次 ⇒ 结果必须逐位一致 */
    CHECK_EQ(memcmp(&first, &second, sizeof(XgStyleValue)), 0);
}

XG_TEST(StyleInvalidation, InvalidParametersRejected) {
    XgI_StyleReset();
    XgWidget root = XG_HANDLE_NULL;
    XgWidget panel = XG_HANDLE_NULL;
    XgWidget button = XG_HANDLE_NULL;
    makeTree(&root, &panel, &button);
    CHECK(button != XG_HANDLE_NULL);

    const char* text = "Button { background: #0000ff; }";
    const XgStyleSheet sheet = loadAppSheet(text);
    CHECK(sheet != XG_HANDLE_NULL);

    XgStyleTable table;
    /* 空控件句柄 ⇒ 参数非法 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, XG_HANDLE_NULL, &table), XG_BAD_PARAM);
    /* 空出参 ⇒ 参数非法 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, nullptr), XG_BAD_PARAM);
    /* 未登记到样式引擎的控件 ⇒ 参数非法 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, XgHandle_Make(9999u, 1u, 30u), &table), XG_BAD_PARAM);
    /* 未绑定控件问失效标记 ⇒ 找不到 */
    uint32_t flags = 0xFFFFFFFFu;
    CHECK_EQ(XgI_StyleAskDirty(XG_HANDLE_NULL, &flags), XG_BAD_PARAM);
}

XG_TEST(StyleInvalidation, CrossThreadStateChangeRejected) {
    XgI_StyleReset();
    XgWidget root = XG_HANDLE_NULL;
    XgWidget panel = XG_HANDLE_NULL;
    XgWidget button = XG_HANDLE_NULL;
    makeTree(&root, &panel, &button);
    CHECK(button != XG_HANDLE_NULL);

    const uint32_t versionBefore = xgui::widget::InteractionStateVersion(button);

    XgStatus st = XG_OK;
    std::thread worker([&st, button]() {
        st = xgui::widget::InteractionPointerEnter(button);
    });
    worker.join();
    /* 线程亲和违例 ⇒ 拒绝 */
    CHECK_EQ(st, XG_WRONG_THREAD);
    /* 被拒的跨线程调用**不得**改动状态 ⇒ 版本号不动 ⇒ 样式层不会无谓失效 */
    CHECK_EQ(xgui::widget::InteractionStateVersion(button), versionBefore);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、属性表视图的版本守卫（sizeof 步长排查的落地）
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(StyleInvalidation, StyleTableViewGuardsRejectForeignTables) {
    XgI_StyleReset();
    XgWidget root = XG_HANDLE_NULL;
    XgWidget panel = XG_HANDLE_NULL;
    XgWidget button = XG_HANDLE_NULL;
    makeTree(&root, &panel, &button);
    CHECK(button != XG_HANDLE_NULL);

    const char* text = "Button { background: #0000ff; }";
    const XgStyleSheet sheet = loadAppSheet(text);
    CHECK(sheet != XG_HANDLE_NULL);

    XgStyleValue value;
    XgStyleEntry entry;
    memset(&entry, 0, sizeof(entry));
    entry.prop = XG_STYLE_PROP_BACKGROUND;

    /* ① 版本不符的视图（异版本产物 / 手工拼的表）⇒ **响亮失败**，不越界读 */
    XgStyleTable bad;
    memset(&bad, 0, sizeof(bad));
    bad.structSize = static_cast<int32_t>(sizeof(XgStyleTable)) - 1;
    bad.count = 1;
    bad.entries = &entry;
    CHECK_EQ(XgStyleTable_Get(&bad, XG_STYLE_PROP_BACKGROUND, &value), XG_BAD_PARAM);

    /* ② 条目数超出属性表容量（count 是"长度"⇒ 拿它去索引就越界）⇒ 拒收 */
    XgStyleTable over;
    memset(&over, 0, sizeof(over));
    over.structSize = static_cast<int32_t>(sizeof(XgStyleTable));
    over.count = XG_STYLE_PROP_COUNT + 1;
    over.entries = &entry;
    CHECK_EQ(XgStyleTable_Get(&over, XG_STYLE_PROP_BACKGROUND, &value), XG_BAD_PARAM);

    /* ③ 负条目数 ⇒ 拒收 */
    XgStyleTable negative;
    memset(&negative, 0, sizeof(negative));
    negative.structSize = static_cast<int32_t>(sizeof(XgStyleTable));
    negative.count = -1;
    negative.entries = &entry;
    CHECK_EQ(XgStyleTable_Get(&negative, XG_STYLE_PROP_BACKGROUND, &value), XG_BAD_PARAM);

    /* ④ 有条目但数组指针为空 ⇒ 拒收 */
    XgStyleTable empty;
    memset(&empty, 0, sizeof(empty));
    empty.structSize = static_cast<int32_t>(sizeof(XgStyleTable));
    empty.count = 1;
    empty.entries = nullptr;
    CHECK_EQ(XgStyleTable_Get(&empty, XG_STYLE_PROP_BACKGROUND, &value), XG_BAD_PARAM);

    /* ⑤ 本库产出的正常视图照常可读（守卫不能误伤正常路径） */
    XgStyleTable table;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK_EQ(table.structSize, static_cast<int32_t>(sizeof(XgStyleTable)));
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND, &value));
    CHECK_NEAR(value.color.b, 1.0, 0.001);
}

}  // namespace
