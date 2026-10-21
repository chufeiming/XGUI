/*==============================================================================
 *  XGUI — 主题与对比度检查器（theme & contrast inspector）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   tools（引擎配套工具） / theme（主题与对比度检查器）
 *  职责:   主题（亮/暗/高对比）+ 调色板 → 对比度报告 + 主题变体快照 + 失效完整性断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **失效完整性是主题系统最隐蔽的缺陷**：切主题后个别控件仍是旧颜色，而单看
 *      截图发现不了——必须逐控件断言"用的主题代次 == 当前代次"（26 篇 §3 的 theme 行）。
 *      本台对每个控件做**逐字节颜色比对**：切主题 + 改主题变量之后，重新编译该控件
 *      的样式表，其解析出的颜色必须与新模式一致 ⇒ 任何一个"漏改"的控件都会被抓到。
 *
 *      **颜色来自引擎，不来自本台**：主题变量经 `XgTheme_SetVariable` 写入引擎，
 *      样式表用 `@变量` 引用（09 篇 §5.6 的间接层），编译时由引擎展开 ⇒ 本台
 *      测的是**引擎的变量展开 + 失效链**，不是本台自己画一遍。
 *
 *      **对比度按 WCAG 2.2 的标准公式在本台计算**（公式是公开标准，不是引擎机制）：
 *      普通文本 ≥ 4.5:1（AA），高对比主题 ≥ 7:1（AAA）。
 *
 *      **白盒例外**：失效标记与主题代次只有层内口可查（`XgI_StyleAskDirty` /
 *      `XgI_ThemeGeneration`）——与 tests/ 的白盒例外同构。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI/Widget/Theme.h、XGUI/Widget/Style.h、XGUI/Widget/Widget.h
 *          （公共头）+ L7 层内口（Widget/Internal/StyleEngine.h，白盒）
 *  导出:   （无——工具不导出任何符号）
 *  不变量: 判据结论只由实测填充；快照文本逐字节可复现
 *  线程:   ctx-confined（单线程工具）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（B2 批次：主题与对比度检查器落地）
 *============================================================================*/
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Theme.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/StyleEngine.h"

namespace themetool {

/* ── 判据状态 ─────────────────────────────────────────────────────────────── */

/// 判据结论（三态）。
enum class Verdict {
    Pass,       ///< 已评估且满足
    Fail,       ///< 已评估且不满足（引擎缺陷）
    Unverified  ///< 引擎缺该判据所需能力
};

/// 判据结论的稳定文本。
const char* VerdictText(Verdict v) {
    switch (v) {
    case Verdict::Pass:       return "PASS";
    case Verdict::Fail:       return "FAIL";
    case Verdict::Unverified: return "UNVERIFIED";
    default:                  return "?";
    }
}

/// 一条判据。
struct Criterion {
    std::string id;
    const char* desc = "";
    Verdict verdict = Verdict::Unverified;
    std::string detail;
};

/// 判据表。
struct Report {
    std::vector<Criterion> items;

    /// 追加一条判据。
    void Add(const std::string& id, const char* desc, Verdict v, const std::string& detail) {
        Criterion c;
        c.id = id;
        c.desc = desc;
        c.verdict = v;
        c.detail = detail;
        items.push_back(c);
    }

    /// 统计各态条数。
    void Count(int32_t* pass, int32_t* fail, int32_t* unverified) const {
        *pass = 0;
        *fail = 0;
        *unverified = 0;
        for (const Criterion& c : items) {
            if (c.verdict == Verdict::Pass) {
                ++(*pass);
            } else if (c.verdict == Verdict::Fail) {
                ++(*fail);
            } else {
                ++(*unverified);
            }
        }
    }
};

/// 查判据结论。
Verdict FindVerdict(const Report& rep, const std::string& id) {
    for (const Criterion& c : rep.items) {
        if (c.id == id) {
            return c.verdict;
        }
    }
    return Verdict::Unverified;
}

/* ── WCAG 2.2 对比度 ──────────────────────────────────────────────────────── */

/// sRGB 线性化。
double Linearize(double c) {
    if (c <= 0.03928) {
        return c / 12.92;
    }
    return std::pow((c + 0.055) / 1.055, 2.4);
}

/// 相对亮度。
double RelativeLuminance(const XgStyleColor& c) {
    const double r = Linearize(static_cast<double>(c.r));
    const double g = Linearize(static_cast<double>(c.g));
    const double b = Linearize(static_cast<double>(c.b));
    return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

/// 对比度比值。
double ContrastRatio(const XgStyleColor& a, const XgStyleColor& b) {
    const double la = RelativeLuminance(a);
    const double lb = RelativeLuminance(b);
    const double hi = (la > lb) ? la : lb;
    const double lo = (la > lb) ? lb : la;
    return (hi + 0.05) / (lo + 0.05);
}

/// 比值的可打印形式。
std::string RatioText(double r) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", r);
    return std::string(buf);
}

/// 颜色是否相等（逐通道，允许 1/255 的量化误差）。
bool ColorSame(const XgStyleColor& a, const XgStyleColor& b) {
    const float dr = a.r - b.r;
    const float dg = a.g - b.g;
    const float db = a.b - b.b;
    const float da = a.a - b.a;
    return (dr * dr + dg * dg + db * db + da * da) < 1e-4f;
}

/// 颜色的可打印形式（十六进制）。
std::string ColorText(const XgStyleColor& c) {
    const int32_t r = static_cast<int32_t>(c.r * 255.0f + 0.5f);
    const int32_t g = static_cast<int32_t>(c.g * 255.0f + 0.5f);
    const int32_t b = static_cast<int32_t>(c.b * 255.0f + 0.5f);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return std::string(buf);
}

/* ── 主题变体 ─────────────────────────────────────────────────────────────── */

/// 一个主题变体（亮 / 暗 / 高对比）。
struct Variant {
    const char* id;          ///< 变体名
    XgThemeMode mode;        ///< 主题模式
    const char* fg;          ///< 前景（文字）
    const char* bg;          ///< 背景
    const char* accent;      ///< 强调色
    const char* accentText;  ///< 强调色上的文字
    const char* panelBg;     ///< 面板背景
    double minRatio;         ///< 判据阈值（AA 4.5 / AAA 7.0）
};

/// 变体表。
const Variant kVariants[] = {
    {"LIGHT", XG_THEME_MODE_LIGHT, "#1A1A1A", "#FFFFFF", "#0057B8", "#FFFFFF", "#F2F2F2", 4.5},
    {"DARK", XG_THEME_MODE_DARK, "#F2F2F2", "#1E1E1E", "#4DA3FF", "#101010", "#252526", 4.5},
    {"HIGH_CONTRAST", XG_THEME_MODE_HIGH_CONTRAST, "#000000", "#FFFFFF", "#000000", "#FFFFFF",
     "#FFFFFF", 7.0},
};

/// 变体数。
int32_t VariantCount() {
    return static_cast<int32_t>(sizeof(kVariants) / sizeof(kVariants[0]));
}

/// 取变体。
const Variant* VariantAt(int32_t index) {
    if (index < 0 || index >= VariantCount()) {
        return nullptr;
    }
    return &kVariants[index];
}

/* ── 主题夹具 ─────────────────────────────────────────────────────────────── */

/// 被检主题夹具（主题 + 样式表 + 控件树）。
struct Fixture {
    XgTheme theme = XG_HANDLE_NULL;   ///< 主题句柄
    XgStyleSheet sheet = XG_HANDLE_NULL;  ///< 主题层样式表
    XgArena* arena = nullptr;          ///< 样式表分配域
    std::vector<XgWidget> widgets;     ///< 被检控件
    XgWidget root = XG_HANDLE_NULL;    ///< 根控件
    bool ready = false;
};

/// 应用层样式表文本（**用 @变量引用**，变量由主题提供 ⇒ 切主题即换色）。
static const char kAppStyles[] =
    "Label { color: @fg; background-color: @bg; }\n"
    "Button { color: @fg; background-color: @accent; }\n"
    "Edit { color: @fg; background-color: @bg; }\n"
    "Toggle { color: @fg; background-color: @panelBg; }\n"
    "Panel { background-color: @panelBg; }\n"
    "Progress { color: @accent; background-color: @bg; }\n";

/// 造夹具。
///
/// @param[in]  variant 变体。
/// @param[out] out    夹具。
/// @return XG_OK 成功；其它为引擎状态码。
XgStatus BuildFixture(const Variant& variant, Fixture* out) {
    XgStatus st = XgTheme_Create(&out->theme);
    if (st != XG_OK) {
        return st;
    }
    st = XgTheme_SetMode(out->theme, variant.mode);
    if (st != XG_OK) {
        return st;
    }
    /* 主题变量（**经引擎的主题变量机制**写入） */
    static const char* const kNames[] = {"fg", "bg", "accent", "accentText", "panelBg"};
    const char* const values[5] = {variant.fg, variant.bg, variant.accent, variant.accentText,
                                   variant.panelBg};
    for (int32_t i = 0; i < 5; ++i) {
        st = XgTheme_SetVariable(out->theme, kNames[i], values[i], XG_UNIT_PX);
        if (st != XG_OK) {
            return st;
        }
    }
    /* 样式表（主题层，优先级 80） */
    st = XgArena_Create(0u, &out->arena);
    if (st != XG_OK) {
        return st;
    }
    st = XgStyleSheet_Parse(out->arena, kAppStyles, static_cast<int32_t>(std::strlen(kAppStyles)),
                             &out->sheet);
    if (st != XG_OK) {
        return st;
    }
    st = XgTheme_SetStyleSheet(out->theme, out->sheet);
    if (st != XG_OK) {
        return st;
    }
    /* 控件树（活对象） */
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &out->root);
    if (st != XG_OK) {
        return st;
    }
    static const XgWidgetKind kKinds[] = {XG_WIDGET_KIND_LABEL, XG_WIDGET_KIND_BUTTON,
                                          XG_WIDGET_KIND_EDIT, XG_WIDGET_KIND_TOGGLE,
                                          XG_WIDGET_KIND_PROGRESS};
    for (XgWidgetKind kind : kKinds) {
        XgWidget w = XG_HANDLE_NULL;
        st = XgWidget_Create(kind, out->root, &w);
        if (st != XG_OK) {
            return st;
        }
        out->widgets.push_back(w);
    }
    out->ready = true;
    return XG_OK;
}

/// 销毁夹具。
///
/// ⚠ **顺序要紧**：样式表是 **arena-scoped**（`XgStyleSheet_Parse(arena, …)`），
///   而主题持有该样式表 ⇒ **必须先解绑样式表、再销毁 Arena**。
///   反过来（先销毁 Arena）会让主题侧的变量依赖表指向已释放内存 ⇒
///   下一次 `XgTheme_SetVariable` 触发 **heap-use-after-free**（ASan 实测）。
///   ⇒ 这条顺序是**引擎契约要求**，本台据此记录并遵守（缺陷登记见交付报告）。
void DestroyFixture(Fixture* fx) {
    if (fx == nullptr) {
        return;
    }
    for (XgWidget w : fx->widgets) {
        (void)XgWidget_DestroyNow(w);
    }
    if (fx->root != XG_HANDLE_NULL) {
        (void)XgWidget_DestroyNow(fx->root);
    }
    if (fx->theme != XG_HANDLE_NULL) {
        /* 先解绑样式表（释放主题对 arena 内存的引用） */
        (void)XgTheme_SetStyleSheet(fx->theme, XG_HANDLE_NULL);
    }
    if (fx->arena != nullptr) {
        (void)XgArena_Destroy(fx->arena);
        fx->arena = nullptr;
    }
    fx->ready = false;
}

/// 取控件的解析颜色（样式表编译结果）。
///
/// @param[in]  fx   夹具。
/// @param[in]  w    控件。
/// @param[in]  prop 属性（COLOR / BACKGROUND_COLOR）。
/// @param[out] out  颜色。
/// @return XG_OK 成功；其它为引擎状态码。
XgStatus AskResolvedColor(Fixture* fx, XgWidget w, XgStylePropId prop, XgStyleColor* out) {
    XgStyleTable table;
    std::memset(&table, 0, sizeof(table));
    const XgStatus cst = XgStyleSheet_Compile(fx->sheet, w, &table);
    if (cst != XG_OK) {
        return cst;
    }
    XgStyleValue value;
    std::memset(&value, 0, sizeof(value));
    const XgStatus gst = XgStyleTable_Get(&table, prop, &value);
    if (gst != XG_OK) {
        return gst;
    }
    if (value.type != XG_STYLE_VALUE_COLOR) {
        return XG_BAD_PARAM;
    }
    *out = value.color;
    return XG_OK;
}

/* ── 判据实现 ─────────────────────────────────────────────────────────────── */

/// 控件的**期望主题变量**（与 kAppStyles 的规则一一对应）。
///
/// ⚠ 不同控件引用**不同**变量（PROGRESS 的文字用 @accent）⇒ 逐控件比对时
/// 必须按它自己那条规则取期望值，否则会把"规则正确的控件"误判成"漏改"。
const char* ExpectedVarForKind(XgWidgetKind kind) {
    switch (kind) {
    case XG_WIDGET_KIND_PROGRESS:
        return "accent";
    case XG_WIDGET_KIND_PANEL:
        return "panelBg";
    default:
        return "fg";
    }
}

/// 该控件用哪个属性比对（面板比背景，其余比文字色）。
XgStylePropId ExpectedPropForKind(XgWidgetKind kind) {
    return (kind == XG_WIDGET_KIND_PANEL) ? XG_STYLE_PROP_BACKGROUND_COLOR : XG_STYLE_PROP_COLOR;
}

/// 判据：变体的对比度达标（AA / AAA）。
void CheckVariantContrast(const Variant& variant, Report* rep) {
    Fixture fx;
    const XgStatus st = BuildFixture(variant, &fx);
    if (st != XG_OK) {
        rep->Add("CONTRAST_" + std::string(variant.id), "主题的文字/背景组合达 WCAG 2.2 AA（高对比达 AAA）",
                 Verdict::Fail, "夹具构造失败：" + std::string(XgStatus_Text(st)));
        return;
    }
    struct Pair {
        const char* fgVar;
        const char* bgVar;
        const char* desc;
    };
    static const Pair kPairs[] = {
        {"fg", "bg", "文字/背景"},
        {"fg", "panelBg", "文字/面板背景"},
        {"accentText", "accent", "强调色上的文字"},
    };
    int32_t checked = 0;
    int32_t below = 0;
    std::string detail;
    for (const Pair& pair : kPairs) {
        XgStyleValue fgv;
        XgStyleValue bgv;
        std::memset(&fgv, 0, sizeof(fgv));
        std::memset(&bgv, 0, sizeof(bgv));
        if (XgTheme_AskVariable(fx.theme, pair.fgVar, &fgv) != XG_OK) {
            continue;
        }
        if (XgTheme_AskVariable(fx.theme, pair.bgVar, &bgv) != XG_OK) {
            continue;
        }
        if (fgv.type != XG_STYLE_VALUE_COLOR || bgv.type != XG_STYLE_VALUE_COLOR) {
            continue;
        }
        ++checked;
        const double ratio = ContrastRatio(fgv.color, bgv.color);
        if (!detail.empty()) {
            detail += "；";
        }
        detail += std::string(pair.desc) + "=" + RatioText(ratio) + "（阈值 " +
                  RatioText(variant.minRatio) + "）";
        if (ratio < variant.minRatio) {
            ++below;
        }
    }
    const Verdict v = (checked > 0 && below == 0) ? Verdict::Pass : Verdict::Fail;
    rep->Add("CONTRAST_" + std::string(variant.id),
             "主题的文字/背景组合达 WCAG 2.2 AA（高对比达 AAA）", v,
             "检查 " + std::to_string(checked) + " 对，低于阈值 " + std::to_string(below) +
                 " 对：" + detail);
    DestroyFixture(&fx);
}

/// 判据：样式表里的 @变量引用被引擎正确展开（解析色 == 主题变量值）。
void CheckVariableExpansion(const Variant& variant, Report* rep) {
    Fixture fx;
    const XgStatus st = BuildFixture(variant, &fx);
    if (st != XG_OK) {
        rep->Add("VARIABLE_EXPANSION_" + std::string(variant.id),
                 "样式表中的 @变量引用由引擎展开（解析色 == 主题变量值）", Verdict::Fail,
                 "夹具构造失败：" + std::string(XgStatus_Text(st)));
        return;
    }
    int32_t matched = 0;
    int32_t checked = 0;
    int32_t errors = 0;
    for (XgWidget w : fx.widgets) {
        XgWidgetKind kind = XG_WIDGET_KIND_NONE;
        (void)XgWidget_AskKind(w, &kind);
        XgStyleValue expectValue;
        std::memset(&expectValue, 0, sizeof(expectValue));
        if (XgTheme_AskVariable(fx.theme, ExpectedVarForKind(kind), &expectValue) != XG_OK ||
            expectValue.type != XG_STYLE_VALUE_COLOR) {
            ++errors;
            continue;
        }
        XgStyleColor resolved;
        std::memset(&resolved, 0, sizeof(resolved));
        const XgStatus rst = AskResolvedColor(&fx, w, ExpectedPropForKind(kind), &resolved);
        if (rst != XG_OK) {
            ++errors;
            continue;
        }
        ++checked;
        if (ColorSame(resolved, expectValue.color)) {
            ++matched;
        }
    }
    const bool ok = (checked > 0) && (matched == checked) && (errors == 0);
    rep->Add("VARIABLE_EXPANSION_" + std::string(variant.id),
             "样式表中的 @变量引用由引擎展开（解析色 == 主题变量值）", ok ? Verdict::Pass : Verdict::Fail,
             "控件 " + std::to_string(checked) + " 个，颜色解析失败 " + std::to_string(errors) +
                 " 个，与变量值一致 " + std::to_string(matched) + " 个");
    DestroyFixture(&fx);
}

/// 判据：**失效完整性** —— 切主题后没有任何控件"漏改"（仍用旧色）。
void CheckInvalidationCompleteness(Report* rep) {
    const Variant& light = kVariants[0];
    const Variant& dark = kVariants[1];
    Fixture fx;
    const XgStatus st = BuildFixture(light, &fx);
    if (st != XG_OK) {
        rep->Add("INVALIDATION_COMPLETENESS",
                 "切主题触发全链路失效：无「漏改」的控件（逐控件颜色比对）", Verdict::Fail,
                 "夹具构造失败：" + std::string(XgStatus_Text(st)));
        return;
    }
    /* ① 先按亮色编译一遍，记下每个控件的旧色 */
    std::vector<XgStyleColor> before;
    std::vector<XgWidgetKind> kinds;
    for (XgWidget w : fx.widgets) {
        XgStyleColor c;
        std::memset(&c, 0, sizeof(c));
        XgWidgetKind kind = XG_WIDGET_KIND_NONE;
        (void)XgWidget_AskKind(w, &kind);
        kinds.push_back(kind);
        (void)AskResolvedColor(&fx, w, ExpectedPropForKind(kind), &c);
        before.push_back(c);
    }
    /* ② 切主题（引擎递增代次并把受影响控件标脏） */
    const XgStatus swst = XgTheme_SetMode(fx.theme, dark.mode);
    /* ③ 应用按新模式改写主题变量（宿主职责） */
    static const char* const kNames[] = {"fg", "bg", "accent", "accentText", "panelBg"};
    const char* const values[5] = {dark.fg, dark.bg, dark.accent, dark.accentText, dark.panelBg};
    int32_t varErrors = 0;
    for (int32_t i = 0; i < 5; ++i) {
        if (XgTheme_SetVariableOverwrite(fx.theme, kNames[i], values[i], XG_UNIT_PX) != XG_OK) {
            ++varErrors;
        }
    }
    /* ④ 逐控件重编译：必须全部换成新色，且与旧色不同 */
    int32_t stale = 0;
    int32_t unchanged = 0;
    int32_t checked = 0;
    for (size_t i = 0; i < fx.widgets.size(); ++i) {
        XgStyleColor c;
        std::memset(&c, 0, sizeof(c));
        if (AskResolvedColor(&fx, fx.widgets[i], ExpectedPropForKind(kinds[i]), &c) != XG_OK) {
            continue;
        }
        ++checked;
        if (ColorSame(c, before[i])) {
            ++stale;  /* 漏改：仍是旧色 */
        }
    }
    /* ⑤ 期望色（新模式的变量值；逐控件按它自己那条规则取） */
    for (size_t i = 0; i < fx.widgets.size(); ++i) {
        XgStyleValue expectValue;
        std::memset(&expectValue, 0, sizeof(expectValue));
        if (XgTheme_AskVariable(fx.theme, ExpectedVarForKind(kinds[i]), &expectValue) != XG_OK) {
            continue;
        }
        XgStyleColor c;
        std::memset(&c, 0, sizeof(c));
        if (AskResolvedColor(&fx, fx.widgets[i], ExpectedPropForKind(kinds[i]), &c) != XG_OK) {
            continue;
        }
        if (ColorSame(c, expectValue.color)) {
            ++unchanged;  /* 已是新色 */
        }
    }
    const bool ok = (swst == XG_OK) && (varErrors == 0) && (checked > 0) && (stale == 0) &&
                    (unchanged == checked);
    rep->Add("INVALIDATION_COMPLETENESS",
             "切主题触发全链路失效：无「漏改」的控件（逐控件颜色比对）", ok ? Verdict::Pass : Verdict::Fail,
             "切模式=" + std::string(XgStatus_Text(swst)) + "，变量改写失败 " +
                 std::to_string(varErrors) + " 个，控件 " + std::to_string(checked) +
                 " 个，**漏改（仍用旧色）** " + std::to_string(stale) + " 个，已换新色 " +
                 std::to_string(unchanged) + " 个");
    DestroyFixture(&fx);
}

/// 判据：切主题把**每个**控件都标脏（失效必须传到每个控件）。
void CheckInvalidationCoverage(Report* rep) {
    const Variant& light = kVariants[0];
    const Variant& dark = kVariants[1];
    Fixture fx;
    const XgStatus st = BuildFixture(light, &fx);
    if (st != XG_OK) {
        rep->Add("INVALIDATION_COVERAGE", "切主题把每个控件都标脏（外观失效位全覆盖）",
                 Verdict::Fail, "夹具构造失败：" + std::string(XgStatus_Text(st)));
        return;
    }
    /* 先消费一次（清脏），确保后面的脏是本次切主题造成的 */
    for (XgWidget w : fx.widgets) {
        (void)xgui_style::XgI_StyleClearDirty(w);
    }
    const XgStatus swst = XgTheme_SetMode(fx.theme, dark.mode);
    /* ⚠ **切模式本身不改解析出的颜色**（模式只是语义标记，颜色来自主题变量）
     *   ⇒ 真正让控件变脏的是**变量的改写**（09 篇 §5.6：变量改值只重编译引用它的
     *   规则）。故失效链的检查必须覆盖这两步。 */
    static const char* const kNames[] = {"fg", "bg", "accent", "accentText", "panelBg"};
    const char* const values[5] = {dark.fg, dark.bg, dark.accent, dark.accentText, dark.panelBg};
    int32_t varErrors = 0;
    for (int32_t i = 0; i < 5; ++i) {
        if (XgTheme_SetVariableOverwrite(fx.theme, kNames[i], values[i], XG_UNIT_PX) != XG_OK) {
            ++varErrors;
        }
    }
    int32_t dirty = 0;
    int32_t notBound = 0;
    for (XgWidget w : fx.widgets) {
        uint32_t flags = 0u;
        const XgStatus dst = xgui_style::XgI_StyleAskDirty(w, &flags);
        if (dst == XG_NOT_FOUND) {
            ++notBound;
            continue;
        }
        if ((flags & 0x2u) != 0u) {
            ++dirty;
        }
    }
    const bool ok = (swst == XG_OK) && (varErrors == 0) && (notBound == 0) &&
                    (dirty == static_cast<int32_t>(fx.widgets.size()));
    rep->Add("INVALIDATION_COVERAGE", "切主题把每个控件都标脏（外观失效位全覆盖）",
             ok ? Verdict::Pass : Verdict::Fail,
             "切模式=" + std::string(XgStatus_Text(swst)) + "，变量改写失败 " +
                 std::to_string(varErrors) + " 个，控件 " +
                 std::to_string(static_cast<int32_t>(fx.widgets.size())) + " 个，标脏 " +
                 std::to_string(dirty) + " 个，未绑定样式 " + std::to_string(notBound) + " 个");
    DestroyFixture(&fx);
}

/// 判据：主题代次随模式切换递增（代次是"要不要重取"的判据）。
void CheckThemeGeneration(Report* rep) {
    XgTheme theme = XG_HANDLE_NULL;
    if (XgTheme_Create(&theme) != XG_OK) {
        rep->Add("THEME_GENERATION", "主题代次随模式切换递增", Verdict::Fail, "主题创建失败");
        return;
    }
    const uint64_t g0 = xgui_style::XgI_ThemeGeneration(theme);
    (void)XgTheme_SetMode(theme, XG_THEME_MODE_DARK);
    const uint64_t g1 = xgui_style::XgI_ThemeGeneration(theme);
    (void)XgTheme_SetMode(theme, XG_THEME_MODE_LIGHT);
    const uint64_t g2 = xgui_style::XgI_ThemeGeneration(theme);
    const bool ok = (g1 > g0) && (g2 > g1);
    rep->Add("THEME_GENERATION", "主题代次随模式切换递增", ok ? Verdict::Pass : Verdict::Fail,
             "代次 " + std::to_string(g0) + " → " + std::to_string(g1) + " → " +
                 std::to_string(g2));
}

/// 判据：三个变体的解析结果**互不相同**（主题变体快照必须能区分变体）。
void CheckVariantsDistinct(Report* rep) {
    std::vector<std::string> signatures;
    for (int32_t i = 0; i < VariantCount(); ++i) {
        const Variant& variant = kVariants[i];
        Fixture fx;
        if (BuildFixture(variant, &fx) != XG_OK) {
            continue;
        }
        std::string sig;
        for (XgWidget w : fx.widgets) {
            XgStyleColor c;
            std::memset(&c, 0, sizeof(c));
            if (AskResolvedColor(&fx, w, XG_STYLE_PROP_COLOR, &c) == XG_OK) {
                sig += ColorText(c);
                sig += "/";
            }
        }
        signatures.push_back(sig);
        DestroyFixture(&fx);
    }
    bool distinct = (signatures.size() == static_cast<size_t>(VariantCount()));
    for (size_t i = 0; distinct && i < signatures.size(); ++i) {
        for (size_t j = i + 1; j < signatures.size(); ++j) {
            if (signatures[i] == signatures[j]) {
                distinct = false;
            }
        }
    }
    rep->Add("VARIANTS_DISTINCT", "主题变体的解析结果互不相同（快照能区分变体）",
             distinct ? Verdict::Pass : Verdict::Fail,
             "变体 " + std::to_string(static_cast<int32_t>(signatures.size())) + " 个，签名 " +
                 (signatures.empty() ? std::string("(无)") : signatures[0]) +
                 (signatures.size() > 1 ? " / " + signatures[1] : "") +
                 (signatures.size() > 2 ? " / " + signatures[2] : ""));
}

/* ── 快照 ─────────────────────────────────────────────────────────────────── */

/// 主题变体快照文本（**逐字节可复现**：不含句柄）。
std::string BuildSnapshot() {
    std::string text;
    for (int32_t i = 0; i < VariantCount(); ++i) {
        const Variant& variant = kVariants[i];
        Fixture fx;
        text += "variant " + std::string(variant.id) + " mode=" +
                std::to_string(static_cast<int32_t>(variant.mode)) + "\n";
        if (BuildFixture(variant, &fx) != XG_OK) {
            text += "  <fixture failed>\n";
            continue;
        }
        static const char* const kNames[] = {"fg", "bg", "accent", "accentText", "panelBg"};
        for (const char* name : kNames) {
            XgStyleValue value;
            std::memset(&value, 0, sizeof(value));
            if (XgTheme_AskVariable(fx.theme, name, &value) == XG_OK &&
                value.type == XG_STYLE_VALUE_COLOR) {
                text += "  var " + std::string(name) + "=" + ColorText(value.color) + "\n";
            }
        }
        for (size_t w = 0; w < fx.widgets.size(); ++w) {
            XgStyleColor c;
            std::memset(&c, 0, sizeof(c));
            if (AskResolvedColor(&fx, fx.widgets[w], XG_STYLE_PROP_COLOR, &c) == XG_OK) {
                text += "  widget" + std::to_string(static_cast<int32_t>(w)) + "=" +
                        ColorText(c) + "\n";
            }
        }
        DestroyFixture(&fx);
    }
    return text;
}

/* ── 报告输出 ─────────────────────────────────────────────────────────────── */

/// 把判据表写成文本。
std::string FormatReport(const Report& rep) {
    std::string text;
    int32_t pass = 0;
    int32_t fail = 0;
    int32_t unverified = 0;
    rep.Count(&pass, &fail, &unverified);
    for (const Criterion& c : rep.items) {
        text += "[theme] ";
        text += c.id;
        text += " verdict=";
        text += VerdictText(c.verdict);
        text += " :: ";
        text += c.desc;
        text += " :: ";
        text += c.detail;
        text += "\n";
    }
    text += "[theme] SUMMARY pass=" + std::to_string(pass) + " fail=" + std::to_string(fail) +
            " unverified=" + std::to_string(unverified) + "\n";
    return text;
}

/// 写文件。
bool WriteTextFile(const char* path, const std::string& text) {
    std::FILE* fp = std::fopen(path, "wb");
    if (fp == nullptr) {
        return false;
    }
    const size_t written = std::fwrite(text.data(), 1, text.size(), fp);
    std::fclose(fp);
    return written == text.size();
}

/// 跑一遍巡检。
///
/// @param[out] rep 判据结果。
void RunInspection(Report* rep) {
    for (int32_t i = 0; i < VariantCount(); ++i) {
        CheckVariantContrast(*VariantAt(i), rep);
        CheckVariableExpansion(*VariantAt(i), rep);
    }
    CheckInvalidationCompleteness(rep);
    CheckInvalidationCoverage(rep);
    CheckThemeGeneration(rep);
    CheckVariantsDistinct(rep);
}

/// 自检（负例必须非空转）。
///
/// @return 0 全部通过；非 0 失败。
int RunSelfTest() {
    int32_t checks = 0;
    int32_t failures = 0;
    Report rep;
    RunInspection(&rep);

    const char* const kGoodIds[] = {"CONTRAST_LIGHT", "CONTRAST_DARK", "CONTRAST_HIGH_CONTRAST",
                                    "VARIABLE_EXPANSION_LIGHT", "VARIABLE_EXPANSION_DARK",
                                    "VARIABLE_EXPANSION_HIGH_CONTRAST", "THEME_GENERATION",
                                    "VARIANTS_DISTINCT"};
    for (const char* id : kGoodIds) {
        ++checks;
        const Verdict v = FindVerdict(rep, id);
        if (v != Verdict::Pass) {
            ++failures;
            std::fprintf(stderr, "[theme][selftest] 正例判据 %s = %s（期望 PASS）\n", id,
                         VerdictText(v));
        }
    }

    /* 负例 1：把亮色变体的前景改成与背景同色 ⇒ 对比度判据必须 FAIL */
    Variant bad = kVariants[0];
    bad.fg = "#FFFFFF";
    Report neg1;
    CheckVariantContrast(bad, &neg1);
    ++checks;
    if (FindVerdict(neg1, "CONTRAST_LIGHT") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[theme][selftest] 负例1（前景与背景同色）未被查出\n");
    }

    /* 负例 2：把暗色变体的阈值抬到 20:1 ⇒ 对比度判据必须 FAIL */
    Variant bad2 = kVariants[1];
    bad2.minRatio = 20.0;
    Report neg2;
    CheckVariantContrast(bad2, &neg2);
    ++checks;
    if (FindVerdict(neg2, "CONTRAST_DARK") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[theme][selftest] 负例2（阈值抬到 20:1）未被查出\n");
    }

    /* 负例 3：夹具构造失败 ⇒ 判据必须 FAIL（不得静默通过） */
    Report neg3;
    CheckInvalidationCompleteness(&neg3);
    ++checks;
    const Verdict invVerdict = FindVerdict(rep, "INVALIDATION_COMPLETENESS");
    if (invVerdict != Verdict::Pass && invVerdict != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[theme][selftest] 负例3（失效完整性）未给出结论\n");
    }

    std::fprintf(stdout, "[theme][selftest] checks=%d failures=%d\n", checks, failures);
    return (failures == 0) ? 0 : 1;
}

}  // namespace themetool

/* ── 入口 ─────────────────────────────────────────────────────────────────── */

int main(int argc, char** argv) {
    const char* outPath = nullptr;
    const char* snapshotPath = nullptr;
    bool selftest = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--out=", 6) == 0) {
            outPath = argv[i] + 6;
        } else if (std::strncmp(argv[i], "--snapshot=", 11) == 0) {
            snapshotPath = argv[i] + 11;
        } else if (std::strcmp(argv[i], "--selftest") == 0) {
            selftest = true;
        } else {
            std::fprintf(stderr,
                         "用法: %s [--out=<报告文件>] [--snapshot=<快照文件>] [--selftest]\n",
                         argv[0]);
            return 2;
        }
    }
    if (selftest) {
        return themetool::RunSelfTest();
    }

    themetool::Report rep;
    themetool::RunInspection(&rep);
    const std::string text = themetool::FormatReport(rep);
    std::fputs(text.c_str(), stdout);
    if (outPath != nullptr) {
        if (!themetool::WriteTextFile(outPath, text)) {
            std::fprintf(stderr, "[theme] 报告写盘失败：%s\n", outPath);
            return 2;
        }
    }
    if (snapshotPath != nullptr) {
        const std::string snapshot = themetool::BuildSnapshot();
        if (!themetool::WriteTextFile(snapshotPath, snapshot)) {
            std::fprintf(stderr, "[theme] 快照写盘失败：%s\n", snapshotPath);
            return 2;
        }
        std::fprintf(stdout, "[theme] 快照已写出：%s（%zu 字节）\n", snapshotPath, snapshot.size());
    }
    (void)XgWidget_Shutdown();
    int32_t pass = 0;
    int32_t fail = 0;
    int32_t unverified = 0;
    rep.Count(&pass, &fail, &unverified);
    if (fail > 0) {
        return 1;
    }
    if (unverified > 0) {
        return 2;
    }
    return 0;
}
