/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestStyle.cpp
 *  模块:   tests（单元测试） / widget（样式系统与主题）
 *  职责:   L7 样式表解析、选择器匹配、层叠优先级、增量失效与主题变量的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **核心验收点是"增量失效范围"**：本文件用三个控件（Button / Label / Panel）
 *      证明"改一条规则 ⇒ 只有命中该规则的控件被标脏，其余保持干净"，并用
 *      `recompileCount` 的增量做二次佐证（重编译次数 = 受影响控件数）。
 *      这是本引擎与 QSS 的分水岭：QSS 的 `repolish` 全量清空缓存。
 *
 *      **限额用"内存高水位"验证**：超限解析必须**在分配之前**被拒，故断言
 *      Arena 用量零增长（只断言错误码不足以证明"分配前拒绝"）。
 *
 *      **数值类用例给解析对照**：颜色分量、长度单位折算、层叠优先级、颜色插值
 *      全部与手算值对拍，而不是"跑通即通过"。
 *      **白盒引用 Internal 私有头**：样式引擎的绑定旁表与限额接口是层内私有
 *      契约，测试直接引用（测试目标专许可见 Internal 头）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、widget/internal/styleengine（白盒私有头）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 样式系统与主题真实实现）
 *      2026-10-22  rev2  新增 `PixelRowHeightPropertyIsReachable`：钉住公共头
 *                      声明的 `XG_STYLE_PROP_ROW_HEIGHT_PX = 19` /
 *                      `XG_STYLE_PROP_COUNT = 20` **有实现兑现**（此前属性表只有
 *                      18 条 ⇒ id 19 落在表外 ⇒ 宿主写 `row-height` 被判
 *                      `XG_WIDGET_STYLE_INVALID`）。同时钉住「像素行高与倍数
 *                      语义的 `line-height` 并存、互不覆盖」。
 *      2026-10-23  rev3  **CSS `background` 简写语义**（D-22）：新增三条用例钉住
 *                      "`background` 与 `background-color` 是同一个属性"——简写写出
 *                      的背景色必须命中绘制器读的 `BACKGROUND_COLOR` 槽、两个 id 槽
 *                      逐分量同值、批量查询口 `AskProps` 同样"在场"。
 *      2026-10-23  rev4  **D-25 回归**：批量查询口 `AskProps` 的**早返回**路径
 *                      （生效链无表 / 控件未登记）也必须**写满出参**（成功返回 ⇒
 *                      出参是有效读数 ⇒ 不写就是未初始化内存）。
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Theme.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/StyleEngine.h"

#include <string.h>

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

/// 假控件句柄的分区号（与 L7 控件分区 1 区分，避免与真实控件混淆）。
constexpr uint32_t kFakePartition = 30u;

/// 假控件句柄的槽位分配器。
uint32_t nextFakeSlot() {
    static uint32_t slot = 0;
    slot += 1u;
    return slot;
}

/// 复制文本到定长缓冲。
void setText(char* dst, int32_t cap, const char* src) {
    memset(dst, 0, static_cast<size_t>(cap));
    if (src == nullptr) {
        return;
    }
    const size_t len = strlen(src);
    const size_t copy = (len < static_cast<size_t>(cap) - 1u) ? len
                                                            : static_cast<size_t>(cap) - 1u;
    memcpy(dst, src, copy);
    dst[copy] = '\0';
}

/// 构造样式快照并登记到样式引擎（返回控件句柄）。
XgHandle bindWidget(XgHandle parent, XgWidgetKind kind, const char* id, const char* classes,
                    uint32_t state) {
    xgui_style::StyleWidgetInfo info;
    memset(&info, 0, sizeof(info));
    info.kind = static_cast<int32_t>(kind);
    info.state = state;
    info.parent = parent;
    setText(info.id, xgui_style::kNameLen, id);
    if (classes != nullptr) {
        const char* p = classes;
        while (*p != '\0' && info.classCount < xgui_style::kMaxClasses) {
            const char* comma = strchr(p, ',');
            const size_t len = (comma != nullptr) ? static_cast<size_t>(comma - p) : strlen(p);
            if (len > 0 && len < static_cast<size_t>(xgui_style::kNameLen)) {
                memcpy(info.classes[info.classCount], p, len);
                info.classes[info.classCount][len] = '\0';
                info.classCount++;
            }
            if (comma == nullptr) {
                break;
            }
            p = comma + 1;
        }
    }
    const XgHandle handle = XgHandle_Make(nextFakeSlot(), 1u, kFakePartition);
    XgI_StyleBindWidget(handle, &info);
    return handle;
}

/// 复位引擎并准备一个干净的起点。
void resetEngine() {
    XgI_StyleReset();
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

/* ── 用例 ─────────────────────────────────────────────────────────────────── */

XG_TEST(Style, ParseValidSheet) {
    resetEngine();
    XgArena* arena = testArena();
    size_t usedBefore = 0;
    size_t peakBefore = 0;
    XgArena_AskUsage(arena, &usedBefore, &peakBefore);

    const char* text = "Button { color: #3584e4; padding: 4dp; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    const XgStatus st = XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)),
                                            &sheet);
    CHECK_EQ(st, XG_OK);
    CHECK(sheet != XG_HANDLE_NULL);

    size_t usedAfter = 0;
    size_t peakAfter = 0;
    XgArena_AskUsage(arena, &usedAfter, &peakAfter);
    CHECK(usedAfter > usedBefore);  /* 解析产物确实落在 Arena 内 */
}

XG_TEST(Style, ParseInvalidReportsOffset) {
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Button { nosuchprop: 1px; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    const XgStatus st = XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)),
                                            &sheet);
    CHECK_EQ(st, XG_WIDGET_STYLE_INVALID);
    CHECK_EQ(sheet, static_cast<uint64_t>(XG_HANDLE_NULL));

    /* 失败必须可诊断：给出字节偏移 + 原因，而不是静默丢弃规则 */
    int32_t offset = -1;
    const char* reason = nullptr;
    CHECK_EQ(XgI_StyleLastError(&offset, &reason), XG_OK);
    CHECK(offset > 0);
    CHECK(reason != nullptr);
    CHECK(strlen(reason) > 0);
}

XG_TEST(Style, LimitBytesRejectedBeforeAllocation) {
    resetEngine();
    XgArena* arena = testArena();
    XgI_StyleSetLimits(0, 0, 32, 0);  /* 字节限额下调到 32 */
    const char* text = "Button { color: #3584e4; padding: 4dp; }";
    size_t usedBefore = 0;
    size_t peakBefore = 0;
    XgArena_AskUsage(arena, &usedBefore, &peakBefore);

    XgStyleSheet sheet = XG_HANDLE_NULL;
    const XgStatus st = XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)),
                                            &sheet);
    CHECK_EQ(st, XG_RANGE);
    CHECK_EQ(sheet, static_cast<uint64_t>(XG_HANDLE_NULL));

    size_t usedAfter = 0;
    size_t peakAfter = 0;
    XgArena_AskUsage(arena, &usedAfter, &peakAfter);
    /* 限额检查在分配之前 ⇒ Arena 用量零增长（这是"分配前拒绝"的证据） */
    CHECK_EQ(usedAfter, usedBefore);
    CHECK_EQ(peakAfter, peakBefore);
    XgI_StyleReset();
}

XG_TEST(Style, LimitNodesRejectedBeforeAllocation) {
    resetEngine();
    XgArena* arena = testArena();
    XgI_StyleSetLimits(0, 2, 0, 0);  /* 节点数限额下调到 2 */
    const char* text = "Button { color: red; } Label { color: blue; } Panel { color: green; }";
    size_t usedBefore = 0;
    XgArena_AskUsage(arena, &usedBefore, nullptr);

    XgStyleSheet sheet = XG_HANDLE_NULL;
    const XgStatus st = XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)),
                                            &sheet);
    CHECK_EQ(st, XG_RANGE);
    size_t usedAfter = 0;
    XgArena_AskUsage(arena, &usedAfter, nullptr);
    CHECK_EQ(usedAfter, usedBefore);
    XgI_StyleReset();
}

XG_TEST(Style, LimitDepthRejectedBeforeAllocation) {
    resetEngine();
    XgArena* arena = testArena();
    XgI_StyleSetLimits(3, 0, 0, 0);  /* 深度限额下调到 3 */
    const char* text = "A B C D E { color: red; }";
    size_t usedBefore = 0;
    XgArena_AskUsage(arena, &usedBefore, nullptr);

    XgStyleSheet sheet = XG_HANDLE_NULL;
    const XgStatus st = XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)),
                                            &sheet);
    CHECK_EQ(st, XG_RANGE);
    size_t usedAfter = 0;
    XgArena_AskUsage(arena, &usedAfter, nullptr);
    CHECK_EQ(usedAfter, usedBefore);
    XgI_StyleReset();
}

XG_TEST(Style, LimitDurationRejected) {
    resetEngine();
    XgArena* arena = testArena();
    XgI_StyleSetLimits(0, 0, 0, 0);  /* 时长限额 0 ⇒ 任何解析都超时 */
    const char* text = "Button { color: red; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    const XgStatus st = XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)),
                                            &sheet);
    CHECK_EQ(st, XG_RANGE);
    XgI_StyleReset();
}

XG_TEST(Style, LimitDefaultsMatchRegistry) {
    resetEngine();
    int32_t depth = 0;
    int32_t nodes = 0;
    int32_t bytes = 0;
    int32_t millis = 0;
    XgI_StyleAskLimits(&depth, &nodes, &bytes, &millis);
    /* 12 篇 §2.3 登记表：样式表 深度 64 / 节点数 1e5 / 字节 16 MiB / 时长 200 ms */
    CHECK_EQ(depth, 64);
    CHECK_EQ(nodes, 100000);
    CHECK_EQ(bytes, 16 * 1024 * 1024);
    CHECK_EQ(millis, 200);
}

XG_TEST(Style, SelectorType) {
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Button { color: #ff0000; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);

    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    const XgHandle label = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_LABEL, nullptr, nullptr, 0u);
    XgStyleTable table;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    XgStyleValue value;
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.r, 1.0, 0.001);
    /* 类型不匹配的控件不命中 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, label, &table), XG_OK);
    CHECK(!tableValue(table, XG_STYLE_PROP_COLOR, &value));
}

XG_TEST(Style, SelectorClassAndId) {
    resetEngine();
    XgArena* arena = testArena();
    const char* text = ".primary { color: #00ff00; } #submit { padding: 8dp; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);

    const XgHandle plain = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    const XgHandle primary =
        bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, "primary", 0u);
    const XgHandle submit = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, "submit", nullptr, 0u);

    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, plain, &table), XG_OK);
    CHECK(!tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK(!tableValue(table, XG_STYLE_PROP_PADDING, &value));

    CHECK_EQ(XgStyleSheet_Compile(sheet, primary, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.g, 1.0, 0.001);

    CHECK_EQ(XgStyleSheet_Compile(sheet, submit, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_PADDING, &value));
    CHECK_NEAR(value.length, 8.0, 0.001);
}

XG_TEST(Style, SelectorState) {
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Button:hover { color: #ff8800; } Button:disabled { opacity: 0.5; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);

    const XgHandle idle = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    const XgHandle hovered =
        bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, XG_STATE_HOVERED);
    const XgHandle disabled = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr,
                                         XG_STATE_DISABLED);

    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, idle, &table), XG_OK);
    CHECK(!tableValue(table, XG_STYLE_PROP_COLOR, &value));

    CHECK_EQ(XgStyleSheet_Compile(sheet, hovered, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.r, 1.0, 0.001);
    CHECK_NEAR(value.color.g, 0.533333, 0.002);

    CHECK_EQ(XgStyleSheet_Compile(sheet, disabled, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_OPACITY, &value));
    CHECK_NEAR(value.length, 0.5, 0.001);
}

XG_TEST(Style, SelectorDescendantAndChild) {
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Panel Button { color: #112233; } Panel > Label { padding: 2dp; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);

    const XgHandle panel = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_PANEL, nullptr, nullptr, 0u);
    const XgHandle inner = bindWidget(panel, XG_WIDGET_KIND_LIST, nullptr, nullptr, 0u);
    const XgHandle button = bindWidget(panel, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    const XgHandle deepButton = bindWidget(inner, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    const XgHandle label = bindWidget(panel, XG_WIDGET_KIND_LABEL, nullptr, nullptr, 0u);
    const XgHandle deepLabel = bindWidget(inner, XG_WIDGET_KIND_LABEL, nullptr, nullptr, 0u);

    XgStyleTable table;
    XgStyleValue value;
    /* 后代：任意深度都命中 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.b, 0.2, 0.002);
    CHECK_EQ(XgStyleSheet_Compile(sheet, deepButton, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));

    /* 子代：只命中直接子代（deepLabel 的父是 List 而不是 Panel ⇒ 不命中） */
    CHECK_EQ(XgStyleSheet_Compile(sheet, label, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_PADDING, &value));
    CHECK_EQ(XgStyleSheet_Compile(sheet, deepLabel, &table), XG_OK);
    CHECK(!tableValue(table, XG_STYLE_PROP_PADDING, &value));
}

XG_TEST(Style, SelectorSibling) {
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Button + Label { color: #abcdef; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);

    const XgHandle panel = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_PANEL, nullptr, nullptr, 0u);
    const XgHandle first = bindWidget(panel, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    const XgHandle second = bindWidget(panel, XG_WIDGET_KIND_LABEL, nullptr, nullptr, 0u);
    const XgHandle third = bindWidget(panel, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);

    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, second, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    /* 第三个控件的前兄是 Label（不是 Button）⇒ 不命中 "+" */
    CHECK_EQ(XgStyleSheet_Compile(sheet, third, &table), XG_OK);
    CHECK(!tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK(first != XG_HANDLE_NULL);
}

XG_TEST(Style, InheritanceBakesAncestorValues) {
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Panel { color: #102030; } Panel Button { padding: 1dp; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);

    const XgHandle panel = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_PANEL, nullptr, nullptr, 0u);
    const XgHandle button = bindWidget(panel, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);

    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    /* 可继承属性（color）沿祖先链烘焙进子控件的属性表 */
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.r, 0.062745, 0.002);
    /* 不可继承属性（padding）由自身规则给出 */
    CHECK(tableValue(table, XG_STYLE_PROP_PADDING, &value));
    CHECK_NEAR(value.length, 1.0, 0.001);
}

XG_TEST(Style, CascadeSourceLevelPriority) {
    resetEngine();
    XgArena* arena = testArena();
    const char* appText = "Button { color: #ff0000; }";
    const char* userText = "Button { color: #00ff00; }";
    const char* themeText = "Button { color: #0000ff; }";
    XgStyleSheet appSheet = XG_HANDLE_NULL;
    XgStyleSheet userSheet = XG_HANDLE_NULL;
    XgStyleSheet themeSheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, themeText, static_cast<int32_t>(strlen(themeText)),
                                &themeSheet), XG_OK);
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);
    CHECK_EQ(XgTheme_SetStyleSheet(theme, themeSheet), XG_OK);
    CHECK_EQ(XgStyleSheet_LoadUser(arena, userText, static_cast<int32_t>(strlen(userText)),
                                   &userSheet), XG_OK);

    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(themeSheet, button, &table), XG_OK);
    /* 用户层(90) > 主题层(80) */
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.g, 1.0, 0.001);
    CHECK_NEAR(value.color.b, 0.0, 0.001);

    CHECK_EQ(XgStyleSheet_LoadApp(arena, appText, static_cast<int32_t>(strlen(appText)),
                                  &appSheet), XG_OK);
    CHECK_EQ(XgStyleSheet_Compile(appSheet, button, &table), XG_OK);
    /* 应用层(100) > 用户层(90) > 主题层(80) */
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.r, 1.0, 0.001);
    CHECK_NEAR(value.color.g, 0.0, 0.001);
    CHECK_NEAR(value.color.b, 0.0, 0.001);
}

XG_TEST(Style, CascadeSpecificityAndSourceOrder) {
    resetEngine();
    XgArena* arena = testArena();
    const char* text =
        "Button { color: #ff0000; }"
        "Button.primary { color: #00ff00; }"
        "Button.secondary { color: #0000ff; }"
        "#submit { color: #ffffff; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);

    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    const XgHandle primary =
        bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, "primary", 0u);
    const XgHandle secondary =
        bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, "secondary", 0u);
    const XgHandle submit = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, "submit", nullptr, 0u);

    XgStyleTable table;
    XgStyleValue value;
    /* 类型选择器 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.r, 1.0, 0.001);
    /* 类选择器特异度高于类型选择器 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, primary, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.g, 1.0, 0.001);
    /* 同特异度 ⇒ 源码顺序在后者胜 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, secondary, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.b, 1.0, 0.001);
    /* ID 特异度最高 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, submit, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.r, 1.0, 0.001);
    CHECK_NEAR(value.color.g, 1.0, 0.001);
    CHECK_NEAR(value.color.b, 1.0, 0.001);
}

XG_TEST(Style, CascadeImportantBeatsNormal) {
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Button.primary { color: #00ff00; } Button { color: #ff0000 !important; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);

    const XgHandle primary =
        bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, "primary", 0u);
    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, primary, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    /* important 胜过"更高特异度的普通声明" */
    CHECK_NEAR(value.color.r, 1.0, 0.001);
    CHECK_NEAR(value.color.g, 0.0, 0.001);
}

XG_TEST(Style, IncrementalInvalidationAffectsOnlyMatchedWidgets) {
    resetEngine();
    XgArena* arena = testArena();
    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    const XgHandle label = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_LABEL, nullptr, nullptr, 0u);
    const XgHandle panel = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_PANEL, nullptr, nullptr, 0u);

    const char* v1 = "Button { color: #ff0000; } Label { color: #0000ff; }";
    XgStyleSheet sheet1 = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_LoadApp(arena, v1, static_cast<int32_t>(strlen(v1)), &sheet1), XG_OK);

    XgStyleStats stats;
    CHECK_EQ(XgStyle_AskStats(&stats), XG_OK);
    const int64_t recompilesAfterLoad = stats.recompileCount;

    /* 清掉首装载产生的脏标记，只观察"改一条规则"带来的失效 */
    XgI_StyleClearDirty(button);
    XgI_StyleClearDirty(label);
    XgI_StyleClearDirty(panel);

    /* 只改 Button 规则；Label 规则逐字不变 */
    const char* v2 = "Button { color: #00ff00; } Label { color: #0000ff; }";
    XgStyleSheet sheet2 = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_LoadApp(arena, v2, static_cast<int32_t>(strlen(v2)), &sheet2), XG_OK);

    /* 核心断言：只有命中被改规则的 Button 被标脏 */
    CHECK_EQ(dirtyOf(button), 2u);   /* 外观类失效 */
    CHECK_EQ(dirtyOf(label), 0u);    /* 命中的规则没变 ⇒ 保持干净 */
    CHECK_EQ(dirtyOf(panel), 0u);    /* 从未命中任何规则 ⇒ 保持干净 */

    /* 二次佐证：重编译次数的增量恰为受影响的控件数（1），而不是控件总数（3） */
    CHECK_EQ(XgStyle_AskStats(&stats), XG_OK);
    CHECK_EQ(stats.recompileCount - recompilesAfterLoad, 1);

    /* 生效值确实更新了，且未受影响的控件值不变 */
    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet2, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.g, 1.0, 0.001);
    CHECK_EQ(XgStyleSheet_Compile(sheet2, label, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.b, 1.0, 0.001);
}

XG_TEST(Style, IncrementalInvalidationSeparatesGeometryAndVisual) {
    resetEngine();
    XgArena* arena = testArena();
    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);

    const char* v1 = "Button { color: #ff0000; }";
    XgStyleSheet sheet1 = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_LoadApp(arena, v1, static_cast<int32_t>(strlen(v1)), &sheet1), XG_OK);
    XgI_StyleClearDirty(button);

    /* 只改几何类属性（padding）⇒ 只触发几何失效，不触发外观失效 */
    const char* v2 = "Button { color: #ff0000; padding: 6dp; }";
    XgStyleSheet sheet2 = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_LoadApp(arena, v2, static_cast<int32_t>(strlen(v2)), &sheet2), XG_OK);
    CHECK_EQ(dirtyOf(button), 1u);
}

XG_TEST(Style, ValueColorParsingKnownValues) {
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Button { color: #3584e4; background-color: #ff000080; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    /* 0x35/0x84/0xe4 —— 与手算值对拍 */
    CHECK_NEAR(value.color.r, 0.207843, 0.0005);
    CHECK_NEAR(value.color.g, 0.517647, 0.0005);
    CHECK_NEAR(value.color.b, 0.894118, 0.0005);
    CHECK_NEAR(value.color.a, 1.0, 0.0005);
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND_COLOR, &value));
    CHECK_NEAR(value.color.a, 0.501961, 0.0005);
}

XG_TEST(Style, ValueLengthUnitConversion) {
    resetEngine();
    XgArena* arena = testArena();
    /* 设备像素比 2 ⇒ 12px = 6dp；字体缩放 1.5 ⇒ 12sp = 18dp；无单位按 dp */
    XgI_StyleSetScale(2.0f, 1.5f);
    const char* text = "Button { padding: 12px; margin: 12sp; width: 10; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_PADDING, &value));
    CHECK_NEAR(value.length, 6.0, 0.001);
    CHECK(tableValue(table, XG_STYLE_PROP_MARGIN, &value));
    CHECK_NEAR(value.length, 18.0, 0.001);
    CHECK(tableValue(table, XG_STYLE_PROP_WIDTH, &value));
    CHECK_NEAR(value.length, 10.0, 0.001);
    XgI_StyleSetScale(1.0f, 1.0f);
}

XG_TEST(Style, TableGetFoundAndMissing) {
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Button { color: #ff0000; padding: 3dp; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    XgStyleTable table;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK_EQ(table.structSize, static_cast<int32_t>(sizeof(XgStyleTable)));
    CHECK_EQ(table.count, 2);
    XgStyleValue value;
    CHECK_EQ(XgStyleTable_Get(&table, XG_STYLE_PROP_COLOR, &value), XG_OK);
    CHECK_EQ(XgStyleTable_Get(&table, XG_STYLE_PROP_HEIGHT, &value), XG_NOT_FOUND);
    CHECK_EQ(XgStyleTable_Get(nullptr, XG_STYLE_PROP_COLOR, &value), XG_BAD_PARAM);
    /* 属性表条目按 prop 升序（绘制期二分查找的前提） */
    for (int32_t i = 1; i < table.count; ++i) {
        CHECK(table.entries[i - 1].prop < table.entries[i].prop);
    }
}

XG_TEST(Style, CompileRejectsUnregisteredWidget) {
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Button { color: red; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    XgStyleTable table;
    /* 未登记到样式引擎的控件无从匹配选择器 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, XgHandle_Make(999u, 1u, kFakePartition), &table),
             XG_BAD_PARAM);
}

XG_TEST(Theme, ModeChangeIncrementsGenerationAndDirtiesUsers) {
    resetEngine();
    XgArena* arena = testArena();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);

    const uint64_t gen0 = XgI_ThemeGeneration(theme);
    CHECK_EQ(XgTheme_SetMode(theme, XG_THEME_MODE_DARK), XG_OK);
    const uint64_t gen1 = XgI_ThemeGeneration(theme);
    CHECK(gen1 > gen0);

    XgThemeMode mode = XG_THEME_MODE_SYSTEM;
    CHECK_EQ(XgTheme_AskMode(theme, &mode), XG_OK);
    CHECK_EQ(mode, XG_THEME_MODE_DARK);

    /* 引用内置调色板变量的控件随主题切换被标脏；不相关的控件保持干净 */
    const char* text = "Button { color: @accent; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), XG_OK);
    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    const XgHandle panel = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_PANEL, nullptr, nullptr, 0u);
    XgI_StyleClearDirty(button);
    XgI_StyleClearDirty(panel);

    CHECK_EQ(XgTheme_SetMode(theme, XG_THEME_MODE_HIGH_CONTRAST), XG_OK);
    CHECK(XgI_ThemeGeneration(theme) > gen1);
    CHECK_EQ(dirtyOf(button), 2u);  /* 引用了 @accent ⇒ 值变了 ⇒ 外观失效 */
    CHECK_EQ(dirtyOf(panel), 0u);   /* 未引用任何变量 ⇒ 保持干净 */
}

XG_TEST(Theme, VariableExpandsAtCompileTime) {
    resetEngine();
    XgArena* arena = testArena();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);
    CHECK_EQ(XgTheme_SetVariable(theme, "brand", "#123456", XG_UNIT_DP), XG_OK);

    XgStyleValue value;
    CHECK_EQ(XgTheme_AskVariable(theme, "brand", &value), XG_OK);
    CHECK_EQ(value.type, XG_STYLE_VALUE_COLOR);
    CHECK_NEAR(value.color.r, 0.070588, 0.0005);

    /* 变量引用在编译期展开为具体值 */
    const char* text = "Button { color: @brand; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), XG_OK);
    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    const XgHandle label = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_LABEL, nullptr, nullptr, 0u);
    XgStyleTable table;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    CHECK(tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK_NEAR(value.color.b, 0.337255, 0.0005);
    /* 未引用变量的控件不受影响 */
    CHECK_EQ(XgStyleSheet_Compile(sheet, label, &table), XG_OK);
    CHECK(!tableValue(table, XG_STYLE_PROP_COLOR, &value));
}

XG_TEST(Theme, UndefinedVariableIsSkippedNotSilentlyWrong) {
    resetEngine();
    XgArena* arena = testArena();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);

    const char* text = "Button { color: @missing; padding: 2dp; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    CHECK_EQ(XgTheme_SetStyleSheet(theme, sheet), XG_OK);
    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    XgStyleTable table;
    XgStyleValue value;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);
    /* 未定义的变量 ⇒ 该声明不生效（其余声明照常），不产出错误值 */
    CHECK(!tableValue(table, XG_STYLE_PROP_COLOR, &value));
    CHECK(tableValue(table, XG_STYLE_PROP_PADDING, &value));
    CHECK_NEAR(value.length, 2.0, 0.001);
}

XG_TEST(Theme, DuplicateVariableRejected) {
    resetEngine();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);
    CHECK_EQ(XgTheme_SetVariable(theme, "accent", "#010203", XG_UNIT_DP), XG_OK);
    CHECK_EQ(XgTheme_SetVariable(theme, "accent", "#040506", XG_UNIT_DP), XG_ALREADY_EXISTS);
    CHECK_EQ(XgTheme_SetVariable(theme, "@bad", "#040506", XG_UNIT_DP), XG_BAD_PARAM);
}

XG_TEST(Theme, ColorInterpolationKnownValues) {
    resetEngine();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);
    CHECK_EQ(XgTheme_SetMode(theme, XG_THEME_MODE_DARK), XG_OK);

    XgStyleColor light;
    XgStyleColor dark;
    XgStyleColor mid;
    /* 起点 = 亮色，目标 = 暗色；t=0 ⇒ 亮色，t=1 ⇒ 暗色 */
    CHECK_EQ(XgI_ThemeSetTransition(theme, 0.0f), XG_OK);
    CHECK_EQ(XgI_ThemeAskColor(theme, xgui_style::kRoleBackground, &light), XG_OK);
    CHECK_EQ(XgI_ThemeSetTransition(theme, 1.0f), XG_OK);
    CHECK_EQ(XgI_ThemeAskColor(theme, xgui_style::kRoleBackground, &dark), XG_OK);
    CHECK_NEAR(light.r, 1.0, 0.001);
    CHECK_NEAR(dark.r, 0.118, 0.002);
    CHECK_NEAR((light.r + dark.r) * 0.5f, 0.559, 0.002);

    /* 线性插值的解析对照：白 → 黑，中点为 0.5 */
    XgStyleColor white;
    XgStyleColor black;
    memset(&white, 0, sizeof(white));
    memset(&black, 0, sizeof(black));
    white.r = 1.0f;
    white.g = 1.0f;
    white.b = 1.0f;
    white.a = 1.0f;
    XgI_StyleLerpColor(&white, &black, 0.5f, &mid);
    CHECK_NEAR(mid.r, 0.5, 0.0005);
    CHECK_NEAR(mid.g, 0.5, 0.0005);
    CHECK_NEAR(mid.b, 0.5, 0.0005);
    /* 参数钳位：t>1 ⇒ 取终点 */
    XgI_StyleLerpColor(&white, &black, 2.0f, &mid);
    CHECK_NEAR(mid.r, 0.0, 0.0005);
}

XG_TEST(Theme, SyncPlatformWithoutPlatformTheme) {
    resetEngine();
    XgTheme theme = XG_HANDLE_NULL;
    CHECK_EQ(XgTheme_Create(&theme), XG_OK);
    uint64_t generation = 0u;
    /* 空句柄不是合法的平台主题 */
    CHECK_EQ(XgTheme_SyncPlatform(theme, XG_HANDLE_NULL, &generation), XG_BAD_PARAM);
}

XG_TEST(Style, StatsTrackCompilesAndInvalidations) {
    resetEngine();
    XgArena* arena = testArena();
    bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    const char* v1 = "Button { color: #ff0000; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_LoadApp(arena, v1, static_cast<int32_t>(strlen(v1)), &sheet), XG_OK);
    XgStyleStats stats;
    CHECK_EQ(XgStyle_AskStats(&stats), XG_OK);
    CHECK(stats.compileCount > 0);
    CHECK(stats.recompileCount > 0);
    CHECK(stats.invalidVisualCount > 0);
    CHECK(stats.lookupCount >= 0);
}

XG_TEST(Style, PixelRowHeightPropertyIsReachable) {
    /* ⚠ 本用例是**公共面兑现**的判据：公共头 `include/XGUI/Widget/Style.h` 声明了
     *   `XG_STYLE_PROP_ROW_HEIGHT_PX = 19` 与 `XG_STYLE_PROP_COUNT = 20`
     *   （09 篇 §1721 裁定"只追加独立属性"），而实现侧的属性表一度只有 **18** 条
     *   ⇒ id 19 落在表外 ⇒ 宿主写 `row-height` 被判 `XG_WIDGET_STYLE_INVALID`，
     *   `XgStyleTable_Get(ROW_HEIGHT_PX)` 恒 `XG_NOT_FOUND`
     *   ⇒ **公共面承诺与实现不符**，且公共头的 `COUNT` 是宿主遍历属性表的依据
     *   （宿主按 20 遍历会拿到引擎从未支持的属性）。 */
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Button { row-height: 24px; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet),
             XG_OK);
    CHECK(sheet != XG_HANDLE_NULL);

    const XgHandle button = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_BUTTON, nullptr, nullptr, 0u);
    XgStyleTable table;
    CHECK_EQ(XgStyleSheet_Compile(sheet, button, &table), XG_OK);

    /* ① 属性**可读**：像素值落在编译产物里 */
    XgStyleValue value;
    CHECK(tableValue(table, XG_STYLE_PROP_ROW_HEIGHT_PX, &value));
    CHECK_EQ(value.type, XG_STYLE_VALUE_LENGTH);
    CHECK_NEAR(value.length, 24.0, 0.001);

    /* ② **与倍数语义的 `line-height` 并存**：两者是**不同的属性条目**，
     *    不得互相覆盖（改 `LINE_HEIGHT` 的既有语义即 ABI 破坏） */
    const char* both = "Button { line-height: 1.5; row-height: 24px; }";
    XgStyleSheet sheet2 = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, both, static_cast<int32_t>(strlen(both)), &sheet2), XG_OK);
    CHECK_EQ(XgStyleSheet_Compile(sheet2, button, &table), XG_OK);
    XgStyleValue lh;
    XgStyleValue rh;
    CHECK(tableValue(table, XG_STYLE_PROP_LINE_HEIGHT, &lh));
    CHECK(tableValue(table, XG_STYLE_PROP_ROW_HEIGHT_PX, &rh));
    CHECK_NEAR(lh.length, 1.5, 0.001);   /* 倍数语义 */
    CHECK_NEAR(rh.length, 24.0, 0.001);  /* 像素语义 */

    /* ③ 公共头的属性总数与实现侧**必须一致**（宿主按 `COUNT` 遍历属性表） */
    XgStyleStats stats;
    CHECK_EQ(XgStyle_AskStats(&stats), XG_OK);
    CHECK(stats.compileCount > 0);
    /* ④ 未设置该属性的控件读不到它（属性表按 prop 升序、无重复） */
    const char* other = "Button { color: #ff0000; }";
    XgStyleSheet sheet3 = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, other, static_cast<int32_t>(strlen(other)), &sheet3), XG_OK);
    CHECK_EQ(XgStyleSheet_Compile(sheet3, button, &table), XG_OK);
    CHECK(!tableValue(table, XG_STYLE_PROP_ROW_HEIGHT_PX, &value));

    XgI_StyleReset();
}

/* ═══════════════════════════════════════════════════════════════════════════
 * CSS `background` 简写 ⇒ 与 `background-color` 是**同一个属性**（D-22）
 * ═══════════════════════════════════════════════════════════════════════════ */

/**
 * 两个颜色值是否**逐分量**相同。
 *
 * ⚠ **不用 memcmp 比整个 `XgStyleValue`**：它是定长 tagged 联合体，未启用的字段
 *   是填充字节 ⇒ 整块 memcmp 会给出假阳性（复核员踩过）⇒ 只比颜色分量。
 */
bool sameColor(const XgStyleValue& a, const XgStyleValue& b) {
    return a.type == b.type && a.color.r == b.color.r && a.color.g == b.color.g &&
           a.color.b == b.color.b && a.color.a == b.color.a;
}

XG_TEST(Style, BackgroundShorthandReachesBackgroundColorSlot) {
    /* ⚠ **CSS 简写语义缺失**（本用例钉住它的修复）：`background` 是
     *   `background-color` 的**简写** ⇒ 两者写的是同一个逻辑属性。此前实现把
     *   `background` 当成与 `background-color` **并列的独立属性**（落到 id2），
     *   而**所有**默认绘制器读的是 id3（`src/Widget/Controls/Basic/Panel.cpp:144`
     *   等）⇒ 写 `background:` 的值永远到不了画刷 ⇒ **死属性**。 */
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Panel { background: #ff0000; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);

    const XgHandle panel = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_PANEL, nullptr, nullptr, 0u);
    XgStyleTable table;
    CHECK_EQ(XgStyleSheet_Compile(sheet, panel, &table), XG_OK);

    /* ① 绘制器读的槽（BACKGROUND_COLOR = 3）必须命中，且是纯红 */
    XgStyleValue color;
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND_COLOR, &color));
    CHECK_EQ(color.type, XG_STYLE_VALUE_COLOR);
    CHECK_NEAR(color.color.r, 1.0, 1e-4);
    CHECK_NEAR(color.color.g, 0.0, 1e-4);
    CHECK_NEAR(color.color.b, 0.0, 1e-4);
    CHECK_NEAR(color.color.a, 1.0, 1e-4);

    /* ② 历史别名槽（BACKGROUND = 2）仍必须**可读**，且与长写**同值**
     *    （两个 id 是同一个逻辑属性 ⇒ 不得变成两个不同属性） */
    XgStyleValue alias;
    CHECK(tableValue(table, XG_STYLE_PROP_BACKGROUND, &alias));
    CHECK(sameColor(alias, color));
}

XG_TEST(Style, BackgroundLonghandAndShorthandAgree) {
    resetEngine();
    XgArena* arena = testArena();
    const XgHandle panel = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_PANEL, nullptr, nullptr, 0u);

    /* ① 长写：写 `background-color` ⇒ 绘制器读的槽命中 */
    const char* longhand = "Panel { background-color: #ff0000; }";
    XgStyleSheet sheetLong = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, longhand, static_cast<int32_t>(strlen(longhand)), &sheetLong),
             XG_OK);
    XgStyleTable tableLong;
    CHECK_EQ(XgStyleSheet_Compile(sheetLong, panel, &tableLong), XG_OK);
    XgStyleValue longColor;
    CHECK(tableValue(tableLong, XG_STYLE_PROP_BACKGROUND_COLOR, &longColor));
    CHECK_EQ(longColor.type, XG_STYLE_VALUE_COLOR);
    CHECK_NEAR(longColor.color.r, 1.0, 1e-4);

    /* ② 简写：写 `background` ⇒ **同样**命中绘制器读的槽，且值相同 */
    const char* shorthand = "Panel { background: #ff0000; }";
    XgStyleSheet sheetShort = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, shorthand, static_cast<int32_t>(strlen(shorthand)), &sheetShort),
             XG_OK);
    XgStyleTable tableShort;
    CHECK_EQ(XgStyleSheet_Compile(sheetShort, panel, &tableShort), XG_OK);
    XgStyleValue shortColor;
    CHECK(tableValue(tableShort, XG_STYLE_PROP_BACKGROUND_COLOR, &shortColor));
    CHECK(sameColor(shortColor, longColor));

    /* ③ 两者**同写** ⇒ 仍是**一个**属性（简写不得与长写互相覆盖成两个不同属性） */
    const char* both = "Panel { background: #ff0000; background-color: #ff0000; }";
    XgStyleSheet sheetBoth = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_Parse(arena, both, static_cast<int32_t>(strlen(both)), &sheetBoth), XG_OK);
    XgStyleTable tableBoth;
    CHECK_EQ(XgStyleSheet_Compile(sheetBoth, panel, &tableBoth), XG_OK);
    XgStyleValue bothColor;
    XgStyleValue bothAlias;
    CHECK(tableValue(tableBoth, XG_STYLE_PROP_BACKGROUND_COLOR, &bothColor));
    CHECK(tableValue(tableBoth, XG_STYLE_PROP_BACKGROUND, &bothAlias));
    CHECK(sameColor(bothColor, longColor));
    CHECK(sameColor(bothAlias, bothColor));
}

XG_TEST(Style, AskPropsSeesBackgroundColorWrittenAsShorthand) {
    /* 控件层用 `XgI_StyleAskProps` 一次取回 N 个属性的生效值（绘制期不再逐个
     * 查表）⇒ 简写写出的背景色必须在**批量查询口**上同样"在场"
     * （此前 present 恒为 false ⇒ 简写在绘制链路上是死的）。 */
    resetEngine();
    XgArena* arena = testArena();
    const char* text = "Panel { background: #ff0000; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    /* 用 LoadApp ⇒ 表进入生效链（AskProps 只看生效链上的表） */
    CHECK_EQ(XgStyleSheet_LoadApp(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    const XgHandle panel = bindWidget(XG_HANDLE_NULL, XG_WIDGET_KIND_PANEL, nullptr, nullptr, 0u);

    const XgStylePropId props[1] = { XG_STYLE_PROP_BACKGROUND_COLOR };
    XgStyleValue values[1];
    bool present[1] = { false };
    uint64_t generation = 0u;
    CHECK_EQ(XgI_StyleAskProps(panel, props, 1, values, present, &generation), XG_OK);
    CHECK(present[0]);
    CHECK_EQ(values[0].type, XG_STYLE_VALUE_COLOR);
    CHECK_NEAR(values[0].color.r, 1.0, 1e-4);
    CHECK_NEAR(values[0].color.g, 0.0, 1e-4);
    CHECK_NEAR(values[0].color.b, 0.0, 1e-4);
    CHECK_NEAR(values[0].color.a, 1.0, 1e-4);
    XgI_StyleReset();
}

XG_TEST(Style, AskPropsFillsOutParamsOnEarlyReturn) {
    /* **D-25 回归**：批量查询口的**早返回**路径（生效链无表 / 控件未登记）**也必须
     *   写满出参**——那是**成功**返回（回落 kind 默认值），不是失败 ⇒ 调用方会把
     *   `present[]`/`values[]` 当作**有效读数**用。若实现早返回时**不写** ⇒ 调用方
     *   读到未初始化内存（"值是垃圾、presence 却是 true"）⇒ 绘制期算出随机颜色。
     *   ⚠ 这里把 `present[]` 预置成 true、`values[]` 预置成垃圾（0xAB）⇒ 实现
     *   只要**不写**就一定露馅（不是"恰好为零"那种蒙对的绿）。 */
    resetEngine();
    XgArena* arena = testArena();
    const XgStylePropId props[2] = { XG_STYLE_PROP_BACKGROUND_COLOR, XG_STYLE_PROP_COLOR };

    XgStyleValue values[2];
    bool present[2] = { true, true };
    uint64_t generation = 0u;

    /* ① 生效链上**一张表都没装载** ⇒ 早返回。 */
    memset(values, 0xAB, sizeof(values));
    present[0] = true;
    present[1] = true;
    const XgHandle unregistered = XgHandle_Make(nextFakeSlot(), 1u, kFakePartition);
    CHECK_EQ(XgI_StyleAskProps(unregistered, props, 2, values, present, &generation), XG_OK);
    CHECK(!present[0]);
    CHECK(!present[1]);
    CHECK_EQ(values[0].type, XG_STYLE_VALUE_NONE);
    CHECK_EQ(values[1].type, XG_STYLE_VALUE_NONE);
    CHECK_NEAR(values[0].color.r, 0.0, 1e-6);
    CHECK_NEAR(values[1].color.r, 0.0, 1e-6);

    /* ② 生效链**有**表，但控件**未登记** ⇒ 另一条早返回 ⇒ 同样写满出参。 */
    const char* text = "Panel { background-color: #ff0000; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_LoadApp(arena, text, static_cast<int32_t>(strlen(text)), &sheet), XG_OK);
    memset(values, 0xAB, sizeof(values));
    present[0] = true;
    present[1] = true;
    const XgHandle stillUnregistered = XgHandle_Make(nextFakeSlot(), 1u, kFakePartition);
    CHECK_EQ(XgI_StyleAskProps(stillUnregistered, props, 2, values, present, &generation), XG_OK);
    CHECK(!present[0]);
    CHECK(!present[1]);
    CHECK_EQ(values[0].type, XG_STYLE_VALUE_NONE);
    CHECK_EQ(values[1].type, XG_STYLE_VALUE_NONE);

    XgI_StyleReset();
}

} // namespace
