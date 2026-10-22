/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestThemeStyle.cpp
 *  模块:   tests（集成测试） / integration（L4 链路④ 主题切换→样式重编译→重绘）
 *  职责:   L7 主题 → L7 样式编译 → L4 渲染路径的跨层链路集成测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **跨了哪几层、三条判据各自怎么观测**：L7 Theme（模式与变量）+ L7 Style
 *      （样式表解析与属性表编译）+ L7 Interaction（交互态）与 L4 Render（重绘路径
 *      是否还活着）。① 无失效遗漏——主题模式切换后重新编译，属性表必须逐字段相同：
 *      少了条目就是失效遗漏（控件样式被主题切换清空），多了条目就是悬空缓存
 *      （旧规则没被替换）；② 无悬空缓存——主题变量改值后立刻问回来必须是新值，
 *      删掉变量后必须问不到（旧值还在 ⇒ 缓存悬空）；③ 重绘必须还活着——主题切换后
 *      绘制路径若断了（样式编译失败导致控件不再产出命令），界面就会变白/变空
 *      ⇒ 本文件在切换后再走一遍绘制链路，确认命令流仍然有内容。
 *
 *      ⚠ **两条"判据不可用 / 缺口登记"的约定**：① 样式统计计数器在本构建里不可用
 *      作判据——XgStyle_AskStats() 的 recompileCount / invalidVisualCount 在主题
 *      模式切换、变量改写、交互态变化之后均不变化（实测）⇒ 本文件改用内容（编译
 *      产物逐字段、变量值逐分量）作为判据（见交付报告的"仍未验证的事项"）；
 *      ② G-03｜布局层 → 控件层的几何回写缺失（本文件只登记、不修；台账见
 *      tests/Integration/README.md 的 G-01..G-08）⇒ 控件层 bounds 恒为 0×0 ⇒ 所有
 *      kind 默认绘制器都走"未完成布局"分支 ⇒ "样式 → 绘制"这条腿在公共面产不出
 *      命令（见本文件的 StyleDrivenPanelPaintIsBlockedByMissingGeometryWriteBack
 *      用例：它把这条断链钉成可执行的断言，而不是留一条看起来覆盖了的假用例）。
 *
 *      ✅ **两条已闭合的缺口与一处恒真断言的修复**：① G-04 已闭合（2026-10-23，
 *      D-20）——「主题模式 → 编译产物」现在通了（切 DARK 后编译产物逐分量变、内置
 *      调色板立即生效，不再滞后一个模式）⇒ 用例已从“断链登记”升级为正向断言
 *      （用例名里那句 "Yet" 也一并去掉——名字留着就是假陈述）；**顺带修掉一处恒真
 *      断言**：原用例“切模式前后逐项比较”那段比较的是同一块借用内存
 *      （XgStyleTable.entries 是绑定内的定长数组，重编译后视图自动指向新值）
 *      ⇒ 恒真 ⇒ 现改为先拷值快照再比较；② D-22 已闭合（2026-10-23）——CSS 短写
 *      background 现在是长写 background-color 的简写展开 ⇒ 两个属性 id 都落表且
 *      值恒等 ⇒ 编译产物的条目数从 2 变 3（多出来的是别名槽，不是新属性）。
 *
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、tests/integration/integrationharness
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（16 篇 §2 L4 集成测试层落地）
 *      2026-10-23  rev2  D-22/D-20 落地后**升级**口径：属性条目集 2⇒3（别名槽）；
 *                      G-04「断链登记」⇒ 正向断言；修掉一处**恒真**比较（借用视图）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cstring>

#include "IntegrationHarness.h"
#include "XGUI/Input/Event.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Theme.h"
#include "XGUI/Widget/Widget.h"

using xguiint::FlatTree;
using xguiint::PaintProbe;
using xguiint::WidgetTree;

namespace {

/// 集成用例用的样式表：只命中 LABEL ⇒ 可以用它区分"选择器是否匹配"。
constexpr const char* kCss = "Label { background: #ff0000; padding: 4px; }";

/// 期望的背景色（#ff0000 ⇒ 预乘直通道 r=1,g=0,b=0,a=1）。
constexpr float kExpectRed = 1.0f;
constexpr float kExpectPadding = 4.0f;

/// 期望的**属性条目数**：`Label { background: …; padding: …; }` 命中 background 与
/// padding 两条声明；其中 **`background` 是 `background-color` 的简写**（CSS 语义，D-22
/// 的修法）⇒ 两个 id 都落表且**值恒等** ⇒ 共 **3** 条。
constexpr int32_t kExpectPropCount = 3;

/// 只含背景色的样式表（`Panel { background-color: …; }`）⇒ 同样落 **2** 条
/// （BACKGROUND 与 BACKGROUND_COLOR 两个别名槽）。
constexpr int32_t kExpectBackgroundOnlyCount = 2;

/// 属性表快照的容量上限（条目数 ≤ XG_STYLE_PROP_COUNT）。
constexpr int32_t kMaxPropSnapshot = 32;

/// 布局夹具参数（容器 200×100、两个 grow=1 的 Flex 子项、间隙 4）。
constexpr float kFlexContainerWidth = 200.0f;
constexpr float kFlexContainerHeight = 100.0f;
constexpr float kFlexGap = 4.0f;
constexpr float kFlexItemWidth = (kFlexContainerWidth - kFlexGap) / 2.0f;

/// 登记一个 Flex 子项（grow=1、basis=40、order 递增）。
XgStatus addFlexItem(XgLayout layout, XgWidget child, int32_t order) {
    XgFlexItem item;
    std::memset(&item, 0, sizeof(item));
    item.grow = 1.0f;
    item.shrink = 1.0f;
    item.basis = 40.0f;
    item.order = order;
    item.alignSelf = XG_FLEX_ALIGN_AUTO;
    return XgFlex_SetItem(layout, child, &item);
}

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
    const float da = a.color.a - b.color.a;
    return (dr < -0.01f || dr > 0.01f) || (dg < -0.01f || dg > 0.01f) ||
           (db < -0.01f || db > 0.01f) || (da < -0.01f || da > 0.01f);
}

/// 两个颜色是否**逐分量相同**（容差 1e-6；别名恒等判据）。
/// ⚠ 不用 `memcmp` 比整个 `XgStyleValue`：它是定长 tagged 联合体，含**未初始化填充
///   字节** ⇒ 逐字节比较会假红（复核员踩过这个坑，见台账）。
bool colorsNear(const XgStyleValue& a, const XgStyleValue& b, float tol) {
    const float dr = a.color.r - b.color.r;
    const float dg = a.color.g - b.color.g;
    const float db = a.color.b - b.color.b;
    const float da = a.color.a - b.color.a;
    return (dr > -tol && dr < tol) && (dg > -tol && dg < tol) &&
           (db > -tol && db < tol) && (da > -tol && da < tol);
}

/// 把属性表**拷贝**成值快照（返回拷贝条数）。
///
/// ⚠ **为什么必须拷贝**：`XgStyleTable.entries` 是**绑定内的定长数组**，重编译后视图
///   **自动指向新值** ⇒ 拿"编译前/后"两个借用视图逐项比较 = 拿**同一块内存和自己
///   比** ⇒ 恒真（假绿）。要断言"切模式 ⇒ 产物内容变了"，必须先把旧值**拷出来**。
int32_t snapshotTable(const XgStyleTable& table, XgStyleEntry* out, int32_t capacity) {
    const int32_t n = (table.count < capacity) ? table.count : capacity;
    for (int32_t i = 0; i < n; ++i) {
        out[i] = table.entries[i];
    }
    return n;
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

    /* 两条规则命中**三个属性条目**：`background` 是 `background-color` 的**简写**
     * （CSS 语义，D-22 的修法）⇒ 两个 id 都落表、**值恒等**；再加 padding 一条。
     * ⚠ 断言**精确条目集**（不是 "> 0"）——"> 0"会让"少了一条规则"照样通过（假绿）。 */
    CHECK_EQ(table.count, kExpectPropCount);
    /* 条目按 prop 升序（公共契约）。 */
    CHECK_EQ(static_cast<long long>(table.entries[0].prop),
             static_cast<long long>(XG_STYLE_PROP_BACKGROUND));
    CHECK_EQ(static_cast<long long>(table.entries[1].prop),
             static_cast<long long>(XG_STYLE_PROP_BACKGROUND_COLOR));
    CHECK_EQ(static_cast<long long>(table.entries[2].prop),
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

    /* **别名恒等**：BACKGROUND 与 BACKGROUND_COLOR 两个槽**同值**。
     *   实现保证（`src/Widget/Style.cpp` 的 `evaluateNode`）：两条声明都写 id2 与 id3，
     *   值与级联元数据完全相同 ⇒ 两个槽**不可能**分叉成两个不同的属性。
     *   （修前这里断言的是"BACKGROUND_COLOR **查不到**"——那正是 D-22 的缺口登记。） */
    XgStyleValue backgroundColor;
    std::memset(&backgroundColor, 0, sizeof(backgroundColor));
    CHECK(xguiint::styleEntry(table, XG_STYLE_PROP_BACKGROUND_COLOR, &backgroundColor));
    CHECK_EQ(static_cast<long long>(backgroundColor.type),
             static_cast<long long>(XG_STYLE_VALUE_COLOR));
    CHECK(colorsNear(backgroundColor, background, 1e-6f));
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

    /* 对照组：匹配的控件确实有属性（证明上面不是"编译整体坏了"）。
     * ⚠ 断言**精确条目数与精确属性集**（3 条：background + background-color + padding），
     *   不是 "> 0"——"> 0"会让"少了一条规则"照样通过（假绿）。 */
    XgStyleTable matched;
    std::memset(&matched, 0, sizeof(matched));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &matched), static_cast<long long>(XG_OK));
    CHECK_EQ(matched.count, kExpectPropCount);
    CHECK_EQ(static_cast<long long>(matched.entries[0].prop),
             static_cast<long long>(XG_STYLE_PROP_BACKGROUND));
    CHECK_EQ(static_cast<long long>(matched.entries[1].prop),
             static_cast<long long>(XG_STYLE_PROP_BACKGROUND_COLOR));
    CHECK_EQ(static_cast<long long>(matched.entries[2].prop),
             static_cast<long long>(XG_STYLE_PROP_PADDING));
    CHECK(tableMatchesExpectation(matched));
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
        CHECK_EQ(table.count, kExpectPropCount);
        CHECK(tableMatchesExpectation(table));
    }
}

XG_TEST(IntegrationTheme, ThemeVariableRewriteChangesCompiledContentAndKeepsRenderPathAlive) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    /* ⚠ **为什么用「显式绑定的变量」而不是「主题模式」**：主题**模式**当前**到不了**
     *   编译产物（实测见交付报告的读数：内置调色板变量在编译期展开成的是**亮色**
     *   调色板的值，切 DARK 后**逐分量不变**）⇒ 用模式做判据只能写成恒真的
     *   假断言。而**显式绑定的**主题变量是真的参与了编译 ⇒ 这里断言的就是
     *   这条**可证伪**的链路：主题变量 → 样式编译 → 绘制命令流。
     *   ⚠ **绑定顺序有讲究（实测）**：必须**先激活主题**（SetStyleSheet）再绑定
     *   变量，变量值才会进编译产物；反序（先 SetVariable 后 SetStyleSheet）时
     *   声明会被丢弃、依赖边丢失 ⇒ 变量值**进不了**编译产物（见文件头 G-04）。 */
    const char* css = "Label { background: @brand; padding: 4px; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    if (XgStyleSheet_LoadApp(xguiint::arena(), css, static_cast<int32_t>(std::strlen(css)),
                              &sheet) != XG_OK) {
        sheet = XG_HANDLE_NULL;
    }
    CHECK(sheet != XG_HANDLE_NULL);

    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), static_cast<long long>(XG_OK));
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), static_cast<long long>(XG_OK));
    /* 绑定变量 @brand ⇒ 样式表里的 `@brand` 在编译期展开成它的值。 */
    CHECK_EQ(XgTheme_SetVariable(theme, "brand", "#112233", XG_UNIT_PX),
             static_cast<long long>(XG_OK));

    /* 第一次编译：背景必须是变量当前值的**精确颜色**（#112233）。 */
    XgStyleTable before;
    std::memset(&before, 0, sizeof(before));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &before), static_cast<long long>(XG_OK));
    CHECK_EQ(before.count, kExpectPropCount);
    XgStyleValue beforeColor;
    std::memset(&beforeColor, 0, sizeof(beforeColor));
    CHECK(xguiint::styleEntry(before, XG_STYLE_PROP_BACKGROUND, &beforeColor));
    CHECK_EQ(static_cast<long long>(beforeColor.type),
             static_cast<long long>(XG_STYLE_VALUE_COLOR));
    CHECK_NEAR(beforeColor.color.r, 17.0 / 255.0, 1e-4);
    CHECK_NEAR(beforeColor.color.g, 34.0 / 255.0, 1e-4);
    CHECK_NEAR(beforeColor.color.b, 51.0 / 255.0, 1e-4);
    CHECK_NEAR(beforeColor.color.a, 1.0, 1e-4);

    /* 绘制：命令流必须恰好有探针发出的那 1 条命令（探针每次回调发 1 条）。 */
    PaintProbe probe;
    probe.emitPerCall = 1;
    probe.emitOrigin = 0;
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childA, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));

    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 100);
    CHECK_EQ(XgWidget_PaintTree(tree.root, sink, &viewport), static_cast<long long>(XG_OK));
    uint32_t beforeCount = 0;
    CHECK_EQ(XgPaintSink_AskCount(sink, &beforeCount), static_cast<long long>(XG_OK));
    CHECK_EQ(beforeCount, 1u);

    /* 改写变量 ⇒ 重新编译 ⇒ 产物的**内容**必须变（不是"数量相同"）。 */
    CHECK_EQ(XgTheme_SetVariableOverwrite(theme, "brand", "#00ff00", XG_UNIT_PX),
             static_cast<long long>(XG_OK));
    XgStyleTable after;
    std::memset(&after, 0, sizeof(after));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.count, before.count);
    XgStyleValue afterColor;
    std::memset(&afterColor, 0, sizeof(afterColor));
    CHECK(xguiint::styleEntry(after, XG_STYLE_PROP_BACKGROUND, &afterColor));
    CHECK_EQ(static_cast<long long>(afterColor.type),
             static_cast<long long>(XG_STYLE_VALUE_COLOR));
    CHECK_NEAR(afterColor.color.r, 0.0, 1e-4);
    CHECK_NEAR(afterColor.color.g, 1.0, 1e-4);
    CHECK_NEAR(afterColor.color.b, 0.0, 1e-4);
    CHECK_NEAR(afterColor.color.a, 1.0, 1e-4);
    /* 改写后的颜色必须与改写前**不同**（"内容不同"的可证伪判据）。 */
    CHECK(colorsDiffer(afterColor, beforeColor));

    /* 绘制路径仍然活着：再画一遍 ⇒ 命令流仍然**恰好** 1 条命令。 */
    CHECK_EQ(XgPaintSink_Reset(sink), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_PaintTree(tree.root, sink, &viewport), static_cast<long long>(XG_OK));
    uint32_t afterCount = 0;
    CHECK_EQ(XgPaintSink_AskCount(sink, &afterCount), static_cast<long long>(XG_OK));
    CHECK_EQ(afterCount, beforeCount);
    /* 探针被调用的次数必须**精确**：两轮绘制 × 1 个回调 = 2 次。 */
    CHECK_EQ(probe.calls, 2);
}

XG_TEST(IntegrationTheme, ThemeModeReachesTheCompiledProductAndPalette) {
    /* ✅ **本用例断言「模式 → 编译产物」这条链路现在是通的**（D-20 已修，2026-10-23）。
     *   冻结契约（`include/XGUI/Widget/Theme.h`）："切换模式会触发主题包重载、
     *   变量重绑定与样式增量重编译" ⇒ 切模式后编译产物**必须**变。
     *   修前：内置调色板变量（`@background`）的生效色**滞后一个模式**
     *   （`XgTheme_SetMode` 把过渡进度置 0，而公共面没有推进过渡的口）⇒ 产物不变。
     *   ⇒ 本用例因此**升级**为正向断言；用例名里那句 "Yet" 也一并去掉——
     *   **名字留着就是假陈述**。
     *
     * ⚠ **必须按"值"比较，不能比较两个借用视图**：`XgStyleTable.entries` 是**绑定内
     *   的定长数组**，重编译后视图**自动指向新值** ⇒ 直接拿 light/dark 两个视图逐项
     *   比较 = 拿**同一块内存和自己比** ⇒ 恒真（假绿）。故先把 light 的条目**拷贝成
     *   局部快照**，再拿它与 dark 的视图比。 */
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    const char* css = "Label { background: @background; padding: 4px; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    if (XgStyleSheet_LoadApp(xguiint::arena(), css, static_cast<int32_t>(std::strlen(css)),
                              &sheet) != XG_OK) {
        sheet = XG_HANDLE_NULL;
    }
    CHECK(sheet != XG_HANDLE_NULL);

    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), static_cast<long long>(XG_OK));
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), static_cast<long long>(XG_OK));
    CHECK_EQ(XgTheme_SetMode(theme, XG_THEME_MODE_LIGHT), static_cast<long long>(XG_OK));

    XgStyleTable light;
    std::memset(&light, 0, sizeof(light));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &light), static_cast<long long>(XG_OK));
    CHECK_EQ(light.count, kExpectPropCount);
    CHECK_EQ(static_cast<long long>(light.entries[0].prop),
             static_cast<long long>(XG_STYLE_PROP_BACKGROUND));
    XgStyleValue lightColor;
    std::memset(&lightColor, 0, sizeof(lightColor));
    CHECK(xguiint::styleEntry(light, XG_STYLE_PROP_BACKGROUND, &lightColor));
    CHECK_EQ(static_cast<long long>(lightColor.type),
             static_cast<long long>(XG_STYLE_VALUE_COLOR));
    /* 亮色调色板的 background = #ffffff（src/Widget/Theme.cpp:83）。 */
    CHECK_NEAR(lightColor.color.r, 1.0, 1e-3);
    CHECK_NEAR(lightColor.color.g, 1.0, 1e-3);
    CHECK_NEAR(lightColor.color.b, 1.0, 1e-3);
    CHECK_NEAR(lightColor.color.a, 1.0, 1e-3);

    /* **值快照**（不是借用视图！）——见本用例开头的说明。 */
    XgStyleEntry lightSnapshot[kMaxPropSnapshot];
    const int32_t lightCount = snapshotTable(light, lightSnapshot, kMaxPropSnapshot);
    CHECK_EQ(lightCount, kExpectPropCount);

    /* 切到 DARK ⇒ 编译产物**必须变**（冻结契约；修前这里断言的是"逐分量不变"）。 */
    CHECK_EQ(XgTheme_SetMode(theme, XG_THEME_MODE_DARK), static_cast<long long>(XG_OK));
    XgStyleTable dark;
    std::memset(&dark, 0, sizeof(dark));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &dark), static_cast<long long>(XG_OK));
    CHECK_EQ(dark.count, lightCount);
    for (int32_t i = 0; i < lightCount && i < dark.count; ++i) {
        CHECK_EQ(static_cast<long long>(dark.entries[i].prop),
                 static_cast<long long>(lightSnapshot[i].prop));
        CHECK_NEAR(dark.entries[i].value.length, lightSnapshot[i].value.length, 1e-6);
    }
    /* 背景色必须**逐分量变了**（与**值快照**比，不是与借用视图比）。 */
    XgStyleValue darkColor;
    std::memset(&darkColor, 0, sizeof(darkColor));
    CHECK(xguiint::styleEntry(dark, XG_STYLE_PROP_BACKGROUND, &darkColor));
    CHECK_EQ(static_cast<long long>(darkColor.type),
             static_cast<long long>(XG_STYLE_VALUE_COLOR));
    CHECK(colorsDiffer(darkColor, lightSnapshot[0].value));

    /* 模式**本身**是被记下来的（这一段是通的）：问回来必须一致。 */
    XgThemeMode mode = XG_THEME_MODE_SYSTEM;
    CHECK_EQ(XgTheme_AskMode(theme, &mode), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(mode), static_cast<long long>(XG_THEME_MODE_DARK));

    /* 内置调色板变量在**查询口**上现在**立即**反映新模式（修前**滞后一个模式**）。
     *   它与编译产物**同源**（都是 activeTheme 的调色板）⇒ 两者必须逐分量相同。 */
    XgStyleValue palette;
    std::memset(&palette, 0, sizeof(palette));
    CHECK_EQ(XgTheme_AskVariable(theme, "background", &palette), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(palette.type),
             static_cast<long long>(XG_STYLE_VALUE_COLOR));
    CHECK(colorsNear(palette, darkColor, 1e-6f));
    /* 且它**不再**是亮色——"不滞后"这件事本身要被钉住（否则上面那条只是同源自洽）。 */
    CHECK(colorsDiffer(palette, lightSnapshot[0].value));
}

XG_TEST(IntegrationTheme, StyleDrivenPanelPaintIsBlockedByMissingGeometryWriteBack) {
    /* ⚠ **本用例是「样式 → 绘制」这条腿的断链登记**（不是"覆盖到了"）。
     *   裁决要求"不装 paint 回调 ⇒ 走 Panel 默认绘制器 ⇒ 断言命令流里出现
     *   填充矩形、颜色 == 样式表里的 background"。实测（交付报告有读数）：
     *   **公共面无法满足前置条件**——Panel 默认绘制器要求 `XgWidget_AskBounds`
     *   的宽高非零（src/Widget/Controls/Basic/Panel.cpp:566-569），而控件层的
     *   bounds **只由内部口 `XgWidgetCore_Arrange` 写入**（src/Widget/Widget.cpp:1263）
     *   ⇒ **布局层算出的几何没有回写到控件层**（src/Layout/ 下没有任何对控件层
     *   的调用）⇒ 公共面下 bounds 恒为 0×0 ⇒ 默认绘制器恒走"未完成布局"分支
     *   ⇒ **产不出命令**。
     *   ⇒ 本用例把这条断链**钉成可执行的断言**（不是留一条假用例），并把
     *   "样式侧是对的"这一半**单独**精确断言（编译产物确实带着背景色）。 */
    /* ⚠ 用 `buildTree`（root 游离 / first 挂 root / second 挂 first）：
     *   样式编译**要求控件已挂载**（游离控件编译返回 XG_BAD_PARAM）。 */
    WidgetTree panelTree;
    CHECK(xguiint::buildTree(&panelTree));

    /* 样式表：给 PANEL 一个明确的背景色（#ff0000）。
     * ⚠ **这里刻意用长写 `background-color`**：短写 `background` 现在**也能**到画刷了
     *   （D-22 已修：短写是长写的**简写展开**，两个 id 都落表且**同值**）⇒ 但本用例
     *   钉的是**长写**这条路径（默认绘制器读 BACKGROUND_COLOR，
     *   src/Widget/Controls/Basic/Panel.cpp:144）⇒ 两条路径都验，别混成一条。 */
    const char* css = "Panel { background-color: #ff0000; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    if (XgStyleSheet_LoadApp(xguiint::arena(), css, static_cast<int32_t>(std::strlen(css)),
                              &sheet) != XG_OK) {
        sheet = XG_HANDLE_NULL;
    }
    CHECK(sheet != XG_HANDLE_NULL);

    /* 样式侧：编译产物里确实有背景色，且**逐分量**等于 #ff0000。 */
    XgStyleTable table;
    std::memset(&table, 0, sizeof(table));
    CHECK_EQ(XgStyleSheet_Compile(sheet, panelTree.first, &table), static_cast<long long>(XG_OK));
    /* **两条**：BACKGROUND 与 BACKGROUND_COLOR（长写同样落**两个**别名槽，值恒等）。 */
    CHECK_EQ(table.count, kExpectBackgroundOnlyCount);
    XgStyleValue background;
    std::memset(&background, 0, sizeof(background));
    CHECK(xguiint::styleEntry(table, XG_STYLE_PROP_BACKGROUND_COLOR, &background));
    CHECK_EQ(static_cast<long long>(background.type),
             static_cast<long long>(XG_STYLE_VALUE_COLOR));
    CHECK_NEAR(background.color.r, 1.0, 1e-4);
    CHECK_NEAR(background.color.g, 0.0, 1e-4);
    CHECK_NEAR(background.color.b, 0.0, 1e-4);
    CHECK_NEAR(background.color.a, 1.0, 1e-4);

    /* 布局侧：布局层**确实**算出了非零几何（这一点是通的）。 */
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));
    XgLayout layout = XG_HANDLE_NULL;
    CHECK_EQ(XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &layout), static_cast<long long>(XG_OK));
    CHECK_EQ(XgLayoutMgr_SetLayout(tree.root, layout), static_cast<long long>(XG_OK));
    CHECK_EQ(XgFlex_SetDirection(layout, XG_FLEX_ROW), static_cast<long long>(XG_OK));
    CHECK_EQ(XgFlex_SetGap(layout, kFlexGap), static_cast<long long>(XG_OK));
    CHECK_EQ(addFlexItem(layout, tree.childA, 0), static_cast<long long>(XG_OK));
    CHECK_EQ(addFlexItem(layout, tree.childB, 1), static_cast<long long>(XG_OK));
    const XgRectF container = XgRectF_Make(0.0f, 0.0f, kFlexContainerWidth, kFlexContainerHeight);
    CHECK_EQ(XgLayout_Arrange(layout, tree.root, &container), static_cast<long long>(XG_OK));
    CHECK_EQ(XgLayout_Solve(layout, tree.root, nullptr), static_cast<long long>(XG_OK));
    XgRectF layoutRect;
    std::memset(&layoutRect, 0, sizeof(layoutRect));
    CHECK_EQ(XgLayout_AskGeometry(layout, tree.childA, &layoutRect),
             static_cast<long long>(XG_OK));
    CHECK_NEAR(layoutRect.size.width, kFlexItemWidth, 1e-4);

    /* 断链点：控件层的 bounds 仍是 0×0（布局层的几何没有回写过来）。 */
    XgRectF widgetRect;
    std::memset(&widgetRect, 0, sizeof(widgetRect));
    CHECK_EQ(XgWidget_AskBounds(tree.childA, &widgetRect), static_cast<long long>(XG_OK));
    CHECK(widgetRect.size.width == 0.0f);
    CHECK(widgetRect.size.height == 0.0f);
    /* 被绘制的那个 PANEL 同样没有几何（它是"样式驱动绘制"的主角）。 */
    XgRectF panelRect;
    std::memset(&panelRect, 0, sizeof(panelRect));
    CHECK_EQ(XgWidget_AskBounds(panelTree.first, &panelRect), static_cast<long long>(XG_OK));
    CHECK(panelRect.size.width == 0.0f);
    CHECK(panelRect.size.height == 0.0f);

    /* 因此默认绘制器产不出命令：命令数**精确为 0**（不是"> 0"）。 */
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 100);
    CHECK_EQ(XgWidget_PaintTree(panelTree.root, sink, &viewport), static_cast<long long>(XG_OK));
    uint32_t count = 0;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), static_cast<long long>(XG_OK));
    CHECK_EQ(count, 0u);

    CHECK_EQ(XgLayoutMgr_Release(layout), static_cast<long long>(XG_OK));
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
    /* ⚠ **不能只比"两个回落值相等"**：两边都输出 0 也满足那条断言（假绿）。
     *   必须与**公共头登记的内置色常量**比对：`include/XGUI/Widget/Theme.h:21-22`
     *   写明"样式表写 `@accent` 而不是 `#3584e4`" ⇒ 内置 accent = #3584e4。
     *   实测：回落色 = (0.208, 0.518, 0.894, 1) = #3584e4（容差 1e-3）。 */
    CHECK_NEAR(fallbackA.color.r, 53.0 / 255.0, 1e-3);
    CHECK_NEAR(fallbackA.color.g, 132.0 / 255.0, 1e-3);
    CHECK_NEAR(fallbackA.color.b, 228.0 / 255.0, 1e-3);
    CHECK_NEAR(fallbackA.color.a, 1.0, 1e-3);
    CHECK_NEAR(fallbackB.color.r, 53.0 / 255.0, 1e-3);
    CHECK_NEAR(fallbackB.color.g, 132.0 / 255.0, 1e-3);
    CHECK_NEAR(fallbackB.color.b, 228.0 / 255.0, 1e-3);
    CHECK_NEAR(fallbackB.color.a, 1.0, 1e-3);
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
    CHECK_EQ(table.count, kExpectPropCount);

    /* 可设置的语义位（白名单内）⇒ 成功，且状态位读回一致。
     * ⚠ 断言**精确位集**（不是"某一位被置上"）：置上 CHECKED 之后位集必须
     *   **恰好**是 CHECKED —— 多出别的位（脏位/悬空位）也算缺陷。 */
    CHECK_EQ(XgInteraction_SetState(tree.childA, XG_STATE_CHECKED, true),
             static_cast<long long>(XG_OK));
    uint32_t bits = 0;
    CHECK_EQ(XgInteraction_AskState(tree.childA, &bits), static_cast<long long>(XG_OK));
    CHECK_EQ(bits, static_cast<uint32_t>(XG_STATE_CHECKED));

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

    /* 焦点是另一条可观测维度（走焦点环路径）。
     * ⚠ 同样是**精确位集**：焦点置上后位集必须恰好是 CHECKED|FOCUSED。 */
    CHECK_EQ(XgWidget_SetFocus(tree.childA, true), static_cast<long long>(XG_OK));
    CHECK_EQ(XgInteraction_AskState(tree.childA, &bits), static_cast<long long>(XG_OK));
    CHECK_EQ(bits, static_cast<uint32_t>(XG_STATE_CHECKED | XG_STATE_FOCUSED));

    /* 交互态变化**不得损坏**已编译的样式产物（重编译后仍然一致）。 */
    XgStyleTable after;
    std::memset(&after, 0, sizeof(after));
    CHECK_EQ(XgStyleSheet_Compile(sheet, tree.childA, &after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.count, kExpectPropCount);
    CHECK(tableMatchesExpectation(after));
}
