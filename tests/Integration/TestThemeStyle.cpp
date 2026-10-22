/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestThemeStyle.cpp
 *  模块:   tests（集成测试） / integration（L4 链路④ 主题切换→样式重编译→重绘）
 *  职责:   L7 主题 → L7 样式编译 → L4 渲染路径的跨层链路集成测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **跨了哪几层**：L7 Theme（模式与变量）+ L7 Style（样式表解析与属性表
 *      编译）+ L7 Interaction（交互态）与 L4 Render（重绘路径是否还活着）。
 *
 *      **"无失效遗漏"是可观测的**：主题模式切换后重新编译，属性表必须**逐字段
 *      相同**——少了条目就是失效遗漏（控件样式被主题切换清空），多了条目就是
 *      悬空缓存（旧规则没被替换）。
 *
 *      **"无悬空缓存"是可观测的**：主题变量改值后立刻问回来，必须是**新值**；
 *      删掉变量后必须问不到（旧值还在 ⇒ 缓存悬空）。
 *
 *      **"重绘"也必须验**：主题切换后绘制路径若断了（样式编译失败导致控件不再
 *      产出命令），则"切换主题 ⇒ 界面变白/变空"。故本文件在切换后再走一遍
 *      绘制链路，确认命令流仍然有内容。
 *
 *      ⚠ **样式统计计数器在本构建里不可用作判据**：`XgStyle_AskStats()` 的
 *        `recompileCount` / `invalidVisualCount` 在主题模式切换、变量改写、
 *        交互态变化之后**均不变化**（实测）⇒ 本文件改用**内容**（编译产物
 *        逐字段、变量值逐分量）作为判据。见交付报告的"仍未验证的事项"。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、tests/integration/integrationharness
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（16 篇 §2 L4 集成测试层落地）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cstring>

#include "IntegrationHarness.h"
#include "XGUI/Input/Event.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Theme.h"
#include "XGUI/Widget/Widget.h"

using xguiint::FlatTree;
using xguiint::PaintProbe;

namespace {

/// 集成用例用的样式表：只命中 LABEL ⇒ 可以用它区分"选择器是否匹配"。
constexpr const char* kCss = "Label { background: #ff0000; padding: 4px; }";

/// 期望的背景色（#ff0000 ⇒ 预乘直通道 r=1,g=0,b=0,a=1）。
constexpr float kExpectRed = 1.0f;
constexpr float kExpectPadding = 4.0f;

/// 载入应用层样式表（失败返回空句柄）。
XgStyleSheet loadAppSheet() {
    XgStyleSheet sheet = XG_HANDLE_NULL;
    if (XgStyleSheet_LoadApp(xguiint::arena(), kCss, static_cast<int32_t>(std::strlen(kCss)),
                              &sheet) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    return sheet;
}

/// 属性表是否与期望的"背景红 + 内边距 4px"逐字段一致。
bool tableMatchesExpectation(const XgStyleTable& table) {
    XgStyleValue background;
    std::memset(&background, 0, sizeof(background));
    if (!xguiint::styleEntry(table, XG_STYLE_PROP_BACKGROUND, &background)) {
        return false;
    }
    if (background.type != XG_STYLE_VALUE_COLOR) {
        return false;
    }
    if (background.color.r < 0.999f || background.color.g > 0.001f ||
        background.color.b > 0.001f || background.color.a < 0.999f) {
        return false;
    }
    XgStyleValue padding;
    std::memset(&padding, 0, sizeof(padding));
    if (!xguiint::styleEntry(table, XG_STYLE_PROP_PADDING, &padding)) {
        return false;
    }
    if (padding.type != XG_STYLE_VALUE_LENGTH) {
        return false;
    }
    return padding.length > kExpectPadding - 0.001f && padding.length < kExpectPadding + 0.001f;
}

/// 两个颜色是否"明显不同"（容差 0.01；用于判定"不是同一个值"）。
bool colorsDiffer(const XgStyleValue& a, const XgStyleValue& b) {
    const float dr = a.color.r - b.color.r;
    const float dg = a.color.g - b.color.g;
    const float db = a.color.b - b.color.b;
    return (dr < -0.01f || dr > 0.01f) || (dg < -0.01f || dg > 0.01f) ||
           (db < -0.01f || db > 0.01f);
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、样式编译：样式表 → 属性表（逐字段）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationTheme, StylesheetCompilesToExactPropertyTable) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    const XgStyleSheet sheet = loadAppSheet();
    CHECK(sheet != XG_HANDLE_NULL);

    XgStyleTable table;
    std::memset(&table, 0, sizeof(table));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &table), static_cast<long long>(XG_OK));

    /* 两条规则命中两个属性（background / padding），不多不少。 */
    CHECK_EQ(table.count, 2);
    /* 条目按 prop 升序（公共契约）。 */
    CHECK_EQ(static_cast<long long>(table.entries[0].prop),
             static_cast<long long>(XG_STYLE_PROP_BACKGROUND));
    CHECK_EQ(static_cast<long long>(table.entries[1].prop),
             static_cast<long long>(XG_STYLE_PROP_PADDING));

    XgStyleValue background;
    std::memset(&background, 0, sizeof(background));
    CHECK(xguiint::styleEntry(table, XG_STYLE_PROP_BACKGROUND, &background));
    CHECK_EQ(static_cast<long long>(background.type),
             static_cast<long long>(XG_STYLE_VALUE_COLOR));
    CHECK_NEAR(background.color.r, kExpectRed, 1e-4);
    CHECK_NEAR(background.color.g, 0.0, 1e-4);
    CHECK_NEAR(background.color.b, 0.0, 1e-4);
    CHECK_NEAR(background.color.a, 1.0, 1e-4);

    XgStyleValue padding;
    std::memset(&padding, 0, sizeof(padding));
    CHECK(xguiint::styleEntry(table, XG_STYLE_PROP_PADDING, &padding));
    CHECK_EQ(static_cast<long long>(padding.type),
             static_cast<long long>(XG_STYLE_VALUE_LENGTH));
    CHECK_NEAR(padding.length, kExpectPadding, 1e-4);

    /* 没有 BACKGROUND_COLOR 这条属性 ⇒ 查不到（不是"读到 0 值"）。 */
    XgStyleValue absent;
    std::memset(&absent, 0, sizeof(absent));
    CHECK(!xguiint::styleEntry(table, XG_STYLE_PROP_BACKGROUND_COLOR, &absent));
}

XG_TEST(IntegrationTheme, NonMatchingSelectorYieldsNoProperties) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    const XgStyleSheet sheet = loadAppSheet();
    CHECK(sheet != XG_HANDLE_NULL);

    /* childB 是 BUTTON ⇒ 选择器不匹配 ⇒ 没有任何属性（不是继承来的默认值）。 */
    XgStyleTable table;
    std::memset(&table, 0, sizeof(table));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childB, &table), static_cast<long long>(XG_OK));
    CHECK_EQ(table.count, 0);

    /* 对照组：匹配的控件确实有属性（证明上面不是"编译整体坏了"）。 */
    XgStyleTable matched;
    std::memset(&matched, 0, sizeof(matched));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &matched), static_cast<long long>(XG_OK));
    CHECK(matched.count > 0);
}

XG_TEST(IntegrationTheme, RepeatedCompileIsStable) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    const XgStyleSheet sheet = loadAppSheet();
    CHECK(sheet != XG_HANDLE_NULL);

    XgStyleTable first;
    std::memset(&first, 0, sizeof(first));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &first), static_cast<long long>(XG_OK));

    XgStyleTable second;
    std::memset(&second, 0, sizeof(second));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &second), static_cast<long long>(XG_OK));

    /* 两次编译的产物必须逐字段相同（缓存不得漂移）。 */
    CHECK_EQ(second.count, first.count);
    for (int32_t i = 0; i < first.count && i < second.count; ++i) {
        CHECK_EQ(static_cast<long long>(second.entries[i].prop),
                 static_cast<long long>(first.entries[i].prop));
        CHECK_EQ(static_cast<long long>(second.entries[i].value.type),
                 static_cast<long long>(first.entries[i].value.type));
        CHECK_NEAR(second.entries[i].value.length, first.entries[i].value.length, 1e-6);
        CHECK_NEAR(second.entries[i].value.color.r, first.entries[i].value.color.r, 1e-6);
        CHECK_NEAR(second.entries[i].value.color.g, first.entries[i].value.color.g, 1e-6);
        CHECK_NEAR(second.entries[i].value.color.b, first.entries[i].value.color.b, 1e-6);
        CHECK_NEAR(second.entries[i].value.color.a, first.entries[i].value.color.a, 1e-6);
    }
    CHECK(tableMatchesExpectation(second));
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、主题切换 → 样式重编译（无失效遗漏）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationTheme, ThemeModeSwitchPreservesCompiledProperties) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    const XgStyleSheet sheet = loadAppSheet();
    CHECK(sheet != XG_HANDLE_NULL);

    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), static_cast<long long>(XG_OK));
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), static_cast<long long>(XG_OK));

    const XgThemeMode modes[] = {XG_THEME_MODE_DARK, XG_THEME_MODE_LIGHT,
                                 XG_THEME_MODE_HIGH_CONTRAST, XG_THEME_MODE_SYSTEM};
    for (XgThemeMode mode : modes) {
        CHECK_EQ(XgTheme_SetMode(theme, mode), static_cast<long long>(XG_OK));

        XgThemeMode got = XG_THEME_MODE_SYSTEM;
        CHECK_EQ(XgTheme_AskMode(theme, &got), static_cast<long long>(XG_OK));
        CHECK_EQ(static_cast<long long>(got), static_cast<long long>(mode));

        /* 切换后重编译：属性必须一条不少、一条不多（无失效遗漏、无悬空缓存）。 */
        XgStyleTable table;
        std::memset(&table, 0, sizeof(table));
        CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &table),
                 static_cast<long long>(XG_OK));
        CHECK_EQ(table.count, 2);
        CHECK(tableMatchesExpectation(table));
    }
}

XG_TEST(IntegrationTheme, ThemeSwitchKeepsTheRenderPathAlive) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    const XgStyleSheet sheet = loadAppSheet();
    CHECK(sheet != XG_HANDLE_NULL);

    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), static_cast<long long>(XG_OK));
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), static_cast<long long>(XG_OK));

    PaintProbe probe;
    probe.emitPerCall = 1;
    probe.emitOrigin = 0;
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childA, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));

    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 100);

    CHECK_EQ(XgWidget_PaintTree(tree.root, sink, &viewport), static_cast<long long>(XG_OK));
    uint32_t before = 0;
    CHECK_EQ(XgPaintSink_AskCount(sink, &before), static_cast<long long>(XG_OK));
    CHECK(before > 0u);

    /* 切主题 ⇒ 样式重编译 ⇒ 重绘路径必须仍然产出命令。 */
    CHECK_EQ(XgTheme_SetMode(theme, XG_THEME_MODE_DARK), static_cast<long long>(XG_OK));
    XgStyleTable table;
    std::memset(&table, 0, sizeof(table));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &table), static_cast<long long>(XG_OK));
    CHECK(tableMatchesExpectation(table));

    CHECK_EQ(XgPaintSink_Reset(sink), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_PaintTree(tree.root, sink, &viewport), static_cast<long long>(XG_OK));
    uint32_t after = 0;
    CHECK_EQ(XgPaintSink_AskCount(sink, &after), static_cast<long long>(XG_OK));
    CHECK_EQ(after, before);
    CHECK(probe.calls >= 2);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、主题变量：无悬空缓存
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationTheme, ThemeVariableOverwriteIsVisibleImmediately) {
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), static_cast<long long>(XG_OK));

    /* 绑定变量 ⇒ 立刻能问回来。 */
    CHECK_EQ(XgTheme_SetVariable(theme, "accent", "#112233", XG_UNIT_PX),
             static_cast<long long>(XG_OK));
    XgStyleValue value;
    std::memset(&value, 0, sizeof(value));
    CHECK_EQ(XgTheme_AskVariable(theme, "accent", &value), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(value.type), static_cast<long long>(XG_STYLE_VALUE_COLOR));
    CHECK_NEAR(value.color.r, 17.0 / 255.0, 1e-4);
    CHECK_NEAR(value.color.g, 34.0 / 255.0, 1e-4);
    CHECK_NEAR(value.color.b, 51.0 / 255.0, 1e-4);

    /* 同名再绑 ⇒ 报"已存在"（不是静默改写）。 */
    CHECK_EQ(XgTheme_SetVariable(theme, "accent", "#ffffff", XG_UNIT_PX),
             static_cast<long long>(XG_ALREADY_EXISTS));

    /* 覆盖式改值 ⇒ 立刻看到**新值**（旧值不得留在缓存里）。 */
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "accent", "#445566", XG_UNIT_PX),
             static_cast<long long>(XG_OK));
    XgStyleValue updated;
    std::memset(&updated, 0, sizeof(updated));
    CHECK_EQ(XgTheme_AskVariable(theme, "accent", &updated), static_cast<long long>(XG_OK));
    CHECK_NEAR(updated.color.r, 68.0 / 255.0, 1e-4);
    CHECK_NEAR(updated.color.g, 85.0 / 255.0, 1e-4);
    CHECK_NEAR(updated.color.b, 102.0 / 255.0, 1e-4);
}

XG_TEST(IntegrationTheme, UnsetVariableFallsBackToTheBuiltInDefault) {
    /* 两个主题各自绑**不同**颜色再删除 ⇒ 必须回落到**同一个**内置默认值
     * （公共契约："删除后引用它的规则会回落到内置默认值"）。若回落值随各自
     * 的历史而异 ⇒ 说明删的是"这一份绑定"而不是"变量"，那是另一种语义。 */
    XgTheme themeA = XG_HANDLE_NULL;
    XgTheme themeB = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&themeA), static_cast<long long>(XG_OK));
    CHECK_EQ(XgTheme_Create(&themeB), static_cast<long long>(XG_OK));
    CHECK_EQ(XgTheme_SetVariable(themeA, "accent", "#112233", XG_UNIT_PX),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgTheme_SetVariable(themeB, "accent", "#445566", XG_UNIT_PX),
             static_cast<long long>(XG_OK));

    CHECK_EQ(XgTheme_UnsetVariable(themeA, "accent"), static_cast<long long>(XG_OK));
    CHECK_EQ(XgTheme_UnsetVariable(themeB, "accent"), static_cast<long long>(XG_OK));

    XgStyleValue fallbackA;
    XgStyleValue fallbackB;
    std::memset(&fallbackA, 0, sizeof(fallbackA));
    std::memset(&fallbackB, 0, sizeof(fallbackB));
    CHECK_EQ(XgTheme_AskVariable(themeA, "accent", &fallbackA), static_cast<long long>(XG_OK));
    CHECK_EQ(XgTheme_AskVariable(themeB, "accent", &fallbackB), static_cast<long long>(XG_OK));

    /* 两者回落到同一个内置默认值。 */
    CHECK_NEAR(fallbackA.color.r, fallbackB.color.r, 1e-6);
    CHECK_NEAR(fallbackA.color.g, fallbackB.color.g, 1e-6);
    CHECK_NEAR(fallbackA.color.b, fallbackB.color.b, 1e-6);
    CHECK_EQ(static_cast<long long>(fallbackA.type),
             static_cast<long long>(XG_STYLE_VALUE_COLOR));
    /* 且**不是**刚被删掉的那个值（无悬空缓存）。参照值 = #445566。 */
    XgStyleValue removed;
    std::memset(&removed, 0, sizeof(removed));
    removed.type = XG_STYLE_VALUE_COLOR;
    removed.color.r = 68.0f / 255.0f;
    removed.color.g = 85.0f / 255.0f;
    removed.color.b = 102.0f / 255.0f;
    removed.color.a = 1.0f;
    CHECK(colorsDiffer(fallbackA, removed));
    CHECK(colorsDiffer(fallbackB, removed));

    /* 删除不存在的变量 ⇒ 明确报错（第一次删除成功 ⇒ 第二次必然 NOT_FOUND）。 */
    CHECK_EQ(XgTheme_UnsetVariable(themeA, "accent"), static_cast<long long>(XG_NOT_FOUND));
    CHECK_EQ(XgTheme_UnsetVariable(themeA, "never-set"), static_cast<long long>(XG_NOT_FOUND));
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 四、交互态 → 样式可见性（白名单 + 可查询 + 不损坏编译产物）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationTheme, InteractionStateIsWhitelistedAndObservable) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    const XgStyleSheet sheet = loadAppSheet();
    CHECK(sheet != XG_HANDLE_NULL);
    XgStyleTable table;
    std::memset(&table, 0, sizeof(table));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &table), static_cast<long long>(XG_OK));
    CHECK_EQ(table.count, 2);

    /* 可设置的语义位（白名单内）⇒ 成功，且状态位读回一致。 */
    CHECK_EQ(XgInteraction_SetState(tree.childA, XG_STATE_CHECKED, true),
             static_cast<long long>(XG_OK));
    uint32_t bits = 0;
    CHECK_EQ(XgInteraction_AskState(tree.childA, &bits), static_cast<long long>(XG_OK));
    CHECK((bits & static_cast<uint32_t>(XG_STATE_CHECKED)) != 0u);

    /* 子树查询：父控件能看到子控件的状态（跨子树的可见性）。 */
    bool hit = false;
    CHECK_EQ(XgInteraction_AskChildState(tree.root, XG_STATE_CHECKED, &hit),
             static_cast<long long>(XG_OK));
    CHECK(hit);
    /* 不存在的状态位 ⇒ 不命中。 */
    hit = true;
    CHECK_EQ(XgInteraction_AskChildState(tree.root, XG_STATE_BUSY, &hit),
             static_cast<long long>(XG_OK));
    CHECK(!hit);

    /* 非白名单位（HOVERED 由状态机根据输入推导）⇒ 必须明确报错，不静默忽略。 */
    CHECK_EQ(XgInteraction_SetState(tree.childA, XG_STATE_HOVERED, true),
             static_cast<long long>(XG_BAD_PARAM));

    /* 焦点是另一条可观测维度（走焦点环路径）。 */
    CHECK_EQ(XgWidget_SetFocus(tree.childA, true), static_cast<long long>(XG_OK));
    CHECK_EQ(XgInteraction_AskState(tree.childA, &bits), static_cast<long long>(XG_OK));
    CHECK((bits & static_cast<uint32_t>(XG_STATE_FOCUSED)) != 0u);

    /* 交互态变化**不得损坏**已编译的样式产物（重编译后仍然一致）。 */
    XgStyleTable after;
    std::memset(&after, 0, sizeof(after));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.count, 2);
    CHECK(tableMatchesExpectation(after));
}
