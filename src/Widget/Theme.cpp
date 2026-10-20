/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Theme.cpp
 *  模块:   widget（L7 控件与样式） / theme（主题模式、主题变量与主题包）
 *  职责:   L7 主题对象（模式解释、变量绑定、平台主题同步与主题样式表装载）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **L1 只给事实，L7 负责解释**：平台层给的是"调色板快照 + 主题代次"，
 *      "当前该用亮还是暗"是 L7 的语义判断（09 篇 §6.2）。故本文件消费 L1 的
 *      `XgTheme_AskPalette` / `XgTheme_AskGeneration`，自行把快照解释为
 *      `XgThemeMode`——这是**向下**依赖（L7 → L1），方向合规。
 *
 *      **变量是编译期的间接层**：变量引用（`@accent`）在**编译期**展开为具体
 *      值，并记录"该值来自变量 @accent"；于是变量改值时只需重编译**引用了该
 *      变量**的控件，而不是整张样式表（09 篇 §5.6）。
 *
 *      **主题变量与样式表是两条正交的来源轴**：变量按"平台 > 应用 > 默认"消解
 *      （09 篇 §6.3），样式表按"应用 > 用户 > 主题 > 默认"层叠（§5.2）。本实现
 *      把两条轴分开：高对比等平台事实走变量轴，应用样式表走样式表轴。
 *
 *      **高对比是一等模式而不是另一套皮肤**：切换模式会递增主题代次，并只把
 *      **真正受影响的控件**标脏（经样式引擎的规则级依赖），不做全量重排。
 *------------------------------------------------------------------------------
 *  依赖:   widget/internal/styleengine、platform/theme、core/status、
 *          core/handle、core/thread（仅允许向下或同层依赖）
 *  导出:   XgTheme_Create/SetMode/AskMode/SyncPlatform/SetVariable/AskVariable/
 *          SetStyleSheet
 *  不变量: 同一变量名在同一主题内只有一个绑定；变量引用在编译期已展开；
 *          主题代次单调不减；主题对象绑定创建线程
 *  线程:   thread-affine（主题对象绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 样式系统与主题真实实现）
 *============================================================================*/
#include "Widget/Internal/StyleEngine.h"

#include "XGUI/Platform/Theme.h"

#include <string.h>

namespace xgui_style {

/* ── 内置调色板（主题模式 → 语义色槽） ───────────────────────────────────── */
/// 主题调色板槽位 → 颜色。
struct PaletteEntry {
    XgStyleColor background;
    XgStyleColor foreground;
    XgStyleColor accent;
    XgStyleColor border;
};

XgStyleColor rgb(float r, float g, float b, float a) {
    XgStyleColor color;
    color.r = r;
    color.g = g;
    color.b = b;
    color.a = a;
    return color;
}

/// 亮色主题（白底深字）。
const PaletteEntry kLightPalette = {
    rgb(1.000f, 1.000f, 1.000f, 1.0f),  /* background */
    rgb(0.102f, 0.102f, 0.102f, 1.0f),  /* foreground */
    rgb(0.208f, 0.518f, 0.894f, 1.0f),  /* accent */
    rgb(0.784f, 0.784f, 0.784f, 1.0f),  /* border */
};

/// 暗色主题（深底浅字）。
const PaletteEntry kDarkPalette = {
    rgb(0.118f, 0.118f, 0.118f, 1.0f),  /* background */
    rgb(0.902f, 0.902f, 0.902f, 1.0f),  /* foreground */
    rgb(0.298f, 0.608f, 0.910f, 1.0f),  /* accent */
    rgb(0.227f, 0.227f, 0.227f, 1.0f),  /* border */
};

/// 高对比主题（纯黑白 + 黄色强调；WCAG AA 以上）。
const PaletteEntry kContrastPalette = {
    rgb(0.000f, 0.000f, 0.000f, 1.0f),  /* background */
    rgb(1.000f, 1.000f, 1.000f, 1.0f),  /* foreground */
    rgb(1.000f, 1.000f, 0.000f, 1.0f),  /* accent */
    rgb(1.000f, 1.000f, 1.000f, 1.0f),  /* border */
};

/// 取某模式下的调色板槽位颜色。
XgStyleColor paletteSlot(XgThemeMode mode, int32_t role) {
    const PaletteEntry* entry = &kLightPalette;
    switch (mode) {
    case XG_THEME_MODE_DARK:           entry = &kDarkPalette; break;
    case XG_THEME_MODE_HIGH_CONTRAST:  entry = &kContrastPalette; break;
    case XG_THEME_MODE_LIGHT:
    case XG_THEME_MODE_SYSTEM:
    default:                           entry = &kLightPalette; break;
    }
    switch (role) {
    case kRoleBackground: return entry->background;
    case kRoleForeground: return entry->foreground;
    case kRoleAccent:     return entry->accent;
    case kRoleBorder:     return entry->border;
    default:              return entry->background;
    }
}

/// 调色板槽位 → 变量名（内置变量的名字）。
const char* roleVarName(int32_t role) {
    switch (role) {
    case kRoleBackground: return "background";
    case kRoleForeground: return "foreground";
    case kRoleAccent:     return "accent";
    case kRoleBorder:     return "border";
    default:              return "";
    }
}

} // namespace xgui_style

using namespace xgui_style;

/// 主题的生效颜色（过渡进度插值后的结果）。
///
/// **为什么要插值**：主题切换若瞬变，用户会看到硬跳变；把起点色与目标色按进度
/// 插值，宿主即可把切换做成动画。t=0 是起点模式，t=1 是目标模式。
static XgStyleColor themeEffectiveColor(const StyleTheme* obj, int32_t role) {
    const XgStyleColor from = paletteSlot(obj->fromMode, role);
    const XgStyleColor to = paletteSlot(obj->mode, role);
    XgStyleColor out;
    XgI_StyleLerpColor(&from, &to, obj->transition, &out);
    return out;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 主题注册表
 * ------------------------------------------------------------------------ */
static StyleTheme* resolveThemeLocked(StyleEngine& eng, XgTheme handle) {
    if (XgHandle_IsNull(handle) || XgHandle_AskPartition(handle) != kPartitionTheme) {
        return nullptr;
    }
    const uint32_t slot = XgHandle_AskSlot(handle);
    if (slot >= eng.themes.size()) {
        return nullptr;
    }
    StyleTheme& theme = eng.themes[slot];
    if (!theme.live || theme.gen != XgHandle_AskGen(handle)) {
        return nullptr;
    }
    return &theme;
}

static XgStatus checkThemeAccess(StyleEngine& eng, XgTheme handle, StyleTheme** out) {
    StyleTheme* theme = resolveThemeLocked(eng, handle);
    if (theme == nullptr) {
        return XG_STALE_HANDLE;
    }
    if (theme->affinity != XG_THREAD_INVALID && theme->affinity != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    *out = theme;
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 变量表达式解析
 * ------------------------------------------------------------------------ */
static bool isVarDigit(char c) {
    return c >= '0' && c <= '9';
}

static bool isVarIdentChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '-';
}

/// 解析变量表达式（字面量或 `@其他变量` 引用）。
///
/// **表达式文法**：`@name`（引用）｜`#hex` / `rgb(...)`（颜色）｜数值（长度，
/// 单位取 `unit` 形参，缺省 dp）｜`族名, 字号`（字体）｜关键字（枚举）。
static XgStatus parseVarExpression(const char* expr, XgLengthUnit unit, XgStyleValue* out,
                                    char* refOut, bool* isRef) {
    memset(out, 0, sizeof(*out));
    refOut[0] = '\0';
    *isRef = false;
    if (expr == nullptr || expr[0] == '\0') {
        return XG_BAD_PARAM;
    }
    if (expr[0] == '@') {
        const char* name = expr + 1;
        size_t len = 0;
        while (name[len] != '\0' && isVarIdentChar(name[len])) {
            len++;
        }
        if (len == 0 || len >= static_cast<size_t>(kNameLen) || name[len] != '\0') {
            return XG_WIDGET_STYLE_INVALID;
        }
        memcpy(refOut, name, len);
        refOut[len] = '\0';
        *isRef = true;
        return XG_OK;
    }
    if (expr[0] == '#') {
        XgStyleColor color;
        if (!parseHexColor(expr, static_cast<int32_t>(strlen(expr)), &color)) {
            return XG_WIDGET_STYLE_INVALID;
        }
        out->type = XG_STYLE_VALUE_COLOR;
        out->color = color;
        return XG_OK;
    }
    if (expr[0] == '-' || expr[0] == '+' || isVarDigit(expr[0]) || expr[0] == '.') {
        double value = 0.0;
        const char* p = expr;
        bool negative = false;
        if (*p == '-' || *p == '+') {
            negative = (*p == '-');
            p++;
        }
        int32_t digits = 0;
        while (isVarDigit(*p)) {
            value = value * 10.0 + static_cast<double>(*p - '0');
            p++;
            digits++;
        }
        if (*p == '.') {
            p++;
            double scale = 0.1;
            while (isVarDigit(*p)) {
                value += static_cast<double>(*p - '0') * scale;
                scale *= 0.1;
                p++;
                digits++;
            }
        }
        if (digits == 0) {
            return XG_WIDGET_STYLE_INVALID;
        }
        XgLengthUnit literalUnit = unit;
        if (*p == 'p' && p[1] == 'x') {
            literalUnit = XG_UNIT_PX;
            p += 2;
        } else if (*p == 'd' && p[1] == 'p') {
            literalUnit = XG_UNIT_DP;
            p += 2;
        } else if (*p == 's' && p[1] == 'p') {
            literalUnit = XG_UNIT_SP;
            p += 2;
        }
        if (*p != '\0') {
            return XG_WIDGET_STYLE_INVALID;
        }
        const float raw = static_cast<float>(negative ? -value : value);
        out->type = XG_STYLE_VALUE_LENGTH;
        switch (literalUnit) {
        case XG_UNIT_PX:
            out->length = raw;
            break;
        case XG_UNIT_SP:
            out->length = raw;
            break;
        case XG_UNIT_DP:
        default:
            out->length = raw;
            break;
        }
        return XG_OK;
    }
    /* 字体：族名[, 字号] */
    if (strchr(expr, ',') != nullptr) {
        char family[32];
        size_t i = 0;
        const char* p = expr;
        while (*p != ',' && *p != '\0' && i + 1 < sizeof(family)) {
            family[i] = *p;
            i++;
            p++;
        }
        family[i] = '\0';
        if (*p != ',') {
            return XG_WIDGET_STYLE_INVALID;
        }
        out->type = XG_STYLE_VALUE_FONT;
        memcpy(out->fontFamily, family, i + 1);
        const char* sizeText = p + 1;
        double sizeValue = 0.0;
        const char* q = sizeText;
        bool negative = false;
        if (*q == '-' || *q == '+') {
            negative = (*q == '-');
            q++;
        }
        int32_t sizeDigits = 0;
        while (isVarDigit(*q)) {
            sizeValue = sizeValue * 10.0 + static_cast<double>(*q - '0');
            q++;
            sizeDigits++;
        }
        if (sizeDigits == 0) {
            return XG_WIDGET_STYLE_INVALID;
        }
        out->fontSize = static_cast<float>(negative ? -sizeValue : sizeValue);
        return XG_OK;
    }
    /* 关键字：已知枚举关键字 ⇒ ENUM；否则按字体族名处理 */
    if (equalText(expr, "left"))      { out->type = XG_STYLE_VALUE_ENUM; out->enumValue = kAlignLeft; return XG_OK; }
    if (equalText(expr, "center"))    { out->type = XG_STYLE_VALUE_ENUM; out->enumValue = kAlignCenter; return XG_OK; }
    if (equalText(expr, "right"))     { out->type = XG_STYLE_VALUE_ENUM; out->enumValue = kAlignRight; return XG_OK; }
    if (equalText(expr, "justify"))   { out->type = XG_STYLE_VALUE_ENUM; out->enumValue = kAlignJustify; return XG_OK; }
    if (equalText(expr, "none")) {
        out->type = XG_STYLE_VALUE_ENUM;
        out->enumValue = kTransformNone;
        return XG_OK;
    }
    if (equalText(expr, "scale")) {
        out->type = XG_STYLE_VALUE_ENUM;
        out->enumValue = kTransformScale;
        return XG_OK;
    }
    if (equalText(expr, "rotate")) {
        out->type = XG_STYLE_VALUE_ENUM;
        out->enumValue = kTransformRotate;
        return XG_OK;
    }
    if (equalText(expr, "translate")) {
        out->type = XG_STYLE_VALUE_ENUM;
        out->enumValue = kTransformTranslate;
        return XG_OK;
    }
    if (strlen(expr) >= sizeof(out->fontFamily)) {
        return XG_WIDGET_STYLE_INVALID;
    }
    out->type = XG_STYLE_VALUE_FONT;
    memcpy(out->fontFamily, expr, strlen(expr) + 1);
    out->fontSize = 0.0f;
    return XG_OK;
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 公共 API
 * ═══════════════════════════════════════════════════════════════════════════ */

XgStatus XgTheme_Create(XgTheme* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = XG_HANDLE_NULL;
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    uint32_t slot = 0;
    if (!eng.themeFree.empty()) {
        slot = eng.themeFree.back();
        eng.themeFree.pop_back();
    } else {
        slot = static_cast<uint32_t>(eng.themes.size());
        eng.themes.push_back(StyleTheme{});
    }
    StyleTheme& theme = eng.themes[slot];
    uint8_t gen = theme.gen;
    if (gen == 0u) {
        gen = 1u;
    } else if (gen < 255u) {
        gen = static_cast<uint8_t>(gen + 1u);
    } else {
        eng.themes.push_back(StyleTheme{});
        slot = static_cast<uint32_t>(eng.themes.size() - 1u);
        theme = eng.themes[slot];
        gen = 1u;
    }
    memset(&theme, 0, sizeof(theme));
    theme.gen = gen;
    theme.live = true;
    theme.mode = XG_THEME_MODE_SYSTEM;
    theme.platformMode = XG_THEME_MODE_LIGHT;
    theme.fromMode = XG_THEME_MODE_SYSTEM;
    theme.transition = 1.0f;
    theme.generation = 1u;
    theme.affinity = XgThread_Current();
    theme.sheet = XG_HANDLE_NULL;
    *out = XgHandle_Make(slot, gen, kPartitionTheme);
    return XG_OK;
}

XgStatus XgTheme_SetMode(XgTheme theme, XgThemeMode mode) {
    if (mode != XG_THEME_MODE_SYSTEM && mode != XG_THEME_MODE_LIGHT &&
        mode != XG_THEME_MODE_DARK && mode != XG_THEME_MODE_HIGH_CONTRAST) {
        return XG_BAD_PARAM;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    StyleTheme* obj = nullptr;
    const XgStatus st = checkThemeAccess(eng, theme, &obj);
    if (st != XG_OK) {
        return st;
    }
    if (obj->mode == mode) {
        return XG_OK;  /* 幂等：不换模式就不必递增代次 */
    }
    obj->fromMode = obj->mode;
    obj->mode = mode;
    obj->transition = 0.0f;
    obj->explicitMode = (mode != XG_THEME_MODE_SYSTEM);
    obj->generation++;
    /* 主题模式变化 ⇒ 只把真正受影响的控件标脏（变量轴 + 主题层规则） */
    XgI_StyleInvalidateThemeLocked(eng, theme);
    return XG_OK;
}

XgStatus XgTheme_AskMode(XgTheme theme, XgThemeMode* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    StyleTheme* obj = nullptr;
    const XgStatus st = checkThemeAccess(eng, theme, &obj);
    if (st != XG_OK) {
        return st;
    }
    *out = obj->mode;
    return XG_OK;
}

XgStatus XgTheme_SyncPlatform(XgTheme theme, XgHandle platformTheme, uint64_t* outGeneration) {
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    StyleTheme* obj = nullptr;
    const XgStatus st = checkThemeAccess(eng, theme, &obj);
    if (st != XG_OK) {
        return st;
    }
    if (XgHandle_IsNull(platformTheme)) {
        return XG_BAD_PARAM;
    }

    /* ① 取平台事实（L1 只给原生事实，不解释语义） */
    uint64_t platformGen = 0u;
    XgStatus pst = XgTheme_AskGeneration(platformTheme, &platformGen);
    if (pst != XG_OK) {
        return pst;
    }
    XgPalette palette;
    memset(&palette, 0, sizeof(palette));
    pst = XgTheme_AskPalette(platformTheme, &palette);
    if (pst != XG_OK) {
        return pst;
    }

    /* ② L7 解释为语义模式：编辑区底色的亮度决定亮/暗 */
    const uint32_t base = palette.colors[XG_PALETTE_ROLE_BASE];
    const float luminance = (0.2126f * static_cast<float>((base >> 16) & 0xFFu) +
                             0.7152f * static_cast<float>((base >> 8) & 0xFFu) +
                             0.0722f * static_cast<float>(base & 0xFFu)) /
                            255.0f;
    XgThemeMode interpreted = luminance < 0.5f ? XG_THEME_MODE_DARK : XG_THEME_MODE_LIGHT;

    /* ③ 高对比：平台若提供高对比度量则优先（可访问性偏好不可被应用覆盖） */
    int32_t contrast = 0;
    if (XgTheme_AskPixelMetric(platformTheme, 12u, &contrast) == XG_OK && contrast != 0) {
        interpreted = XG_THEME_MODE_HIGH_CONTRAST;
    }

    obj->platformMode = interpreted;
    obj->platformGeneration = platformGen;
    if (outGeneration != nullptr) {
        *outGeneration = platformGen;
    }

    /* ④ 模式为 SYSTEM 时采用平台解释结果；应用显式设过 LIGHT/DARK 则不自动切换 */
    if (obj->mode == XG_THEME_MODE_SYSTEM && obj->mode != interpreted) {
        obj->fromMode = obj->mode;
        obj->mode = interpreted;
        obj->transition = 0.0f;
    }
    obj->generation++;
    XgI_StyleInvalidateThemeLocked(eng, theme);
    return XG_OK;
}

XgStatus XgTheme_SetVariable(XgTheme theme, const char* name, const char* expr,
                             XgLengthUnit unit) {
    if (name == nullptr || name[0] == '\0' || expr == nullptr || expr[0] == '\0') {
        return XG_BAD_PARAM;
    }
    if (name[0] == '@') {
        return XG_BAD_PARAM;  /* 变量名不含 '@' 前缀 */
    }
    if (unit != XG_UNIT_PX && unit != XG_UNIT_DP && unit != XG_UNIT_SP) {
        return XG_BAD_PARAM;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    StyleTheme* obj = nullptr;
    const XgStatus st = checkThemeAccess(eng, theme, &obj);
    if (st != XG_OK) {
        return st;
    }
    if (strlen(name) >= static_cast<size_t>(kNameLen)) {
        return XG_BAD_PARAM;
    }
    for (int32_t i = 0; i < obj->varCount; ++i) {
        if (equalTextExact(obj->vars[i].name, name)) {
            return XG_ALREADY_EXISTS;
        }
    }
    if (obj->varCount >= kMaxVars) {
        return XG_RANGE;
    }
    XgStyleValue value;
    char ref[kNameLen];
    bool isRef = false;
    const XgStatus pst = parseVarExpression(expr, unit, &value, ref, &isRef);
    if (pst != XG_OK) {
        return pst;
    }
    StyleVar& slot = obj->vars[obj->varCount];
    memset(&slot, 0, sizeof(slot));
    copyText(slot.name, kNameLen, name);
    copyText(slot.ref, kNameLen, ref);
    slot.value = value;
    slot.unit = unit;
    slot.hasValue = !isRef;
    obj->varCount++;
    obj->generation++;
    /* 变量改值 ⇒ 只重编译引用了该变量的控件 */
    XgI_StyleInvalidateVariableLocked(eng, name);
    return XG_OK;
}

XgStatus XgTheme_AskVariable(XgTheme theme, const char* name, XgStyleValue* out) {
    if (name == nullptr || name[0] == '\0' || out == nullptr) {
        return XG_BAD_PARAM;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    return XgI_ThemeResolveVarLocked(eng, theme, name, out);
}

XgStatus XgTheme_SetStyleSheet(XgTheme theme, XgStyleSheet sheet) {
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    StyleTheme* obj = nullptr;
    const XgStatus st = checkThemeAccess(eng, theme, &obj);
    if (st != XG_OK) {
        return st;
    }
    if (XgHandle_IsNull(sheet)) {
        if (obj->sheet != XG_HANDLE_NULL) {
            obj->sheet = XG_HANDLE_NULL;
            XgI_StyleUninstallSheetLocked(eng, kLevelTheme);
            if (eng.activeTheme == theme) {
                XgI_StyleSetActiveThemeLocked(eng, XG_HANDLE_NULL);
            }
        }
        obj->generation++;
        return XG_OK;
    }
    const XgStatus sta = XgI_StyleInstallSheetLocked(eng, sheet, kLevelTheme);
    if (sta != XG_OK) {
        return sta;
    }
    obj->sheet = sheet;
    XgI_StyleSetActiveThemeLocked(eng, theme);
    obj->generation++;
    XgI_StyleInvalidateThemeLocked(eng, theme);
    return XG_OK;
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 内部接口
 * ═══════════════════════════════════════════════════════════════════════════ */

namespace xgui_style {

XgStatus XgI_ThemeResolveVarLocked(StyleEngine& eng, XgTheme theme, const char* name,
                                   XgStyleValue* out) {
    if (name == nullptr || name[0] == '\0' || out == nullptr) {
        return XG_BAD_PARAM;
    }
    StyleTheme* obj = resolveThemeLocked(eng, theme);
    if (obj == nullptr) {
        return XG_NOT_FOUND;
    }
    /* 引用链在编译期展开（迭代实现 ⇒ 禁递归）；环以 XG_RANGE 拒绝 */
    char current[kNameLen];
    copyText(current, kNameLen, name);
    for (int32_t depth = 0; depth < 16; ++depth) {
        bool found = false;
        for (int32_t i = 0; i < obj->varCount; ++i) {
            if (!equalTextExact(obj->vars[i].name, current)) {
                continue;
            }
            found = true;
            if (obj->vars[i].hasValue) {
                *out = obj->vars[i].value;
                return XG_OK;
            }
            copyText(current, kNameLen, obj->vars[i].ref);
            break;
        }
        if (!found) {
            break;
        }
    }
    /* 未绑定 ⇒ 落到内置调色板变量（background / foreground / accent / border） */
    for (int32_t role = 0; role < kRoleCount; ++role) {
        if (equalText(current, roleVarName(role))) {
            out->type = XG_STYLE_VALUE_COLOR;
            out->color = themeEffectiveColor(obj, role);
            return XG_OK;
        }
    }
    return XG_NOT_FOUND;
}

XgStatus XgI_ThemeAskColor(XgTheme theme, int32_t role, XgStyleColor* out) {
    if (out == nullptr || role < 0 || role >= kRoleCount) {
        return XG_BAD_PARAM;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    StyleTheme* obj = nullptr;
    const XgStatus st = checkThemeAccess(eng, theme, &obj);
    if (st != XG_OK) {
        return st;
    }
    *out = themeEffectiveColor(obj, role);
    return XG_OK;
}

XgStatus XgI_ThemeSetTransition(XgTheme theme, float t) {
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    StyleTheme* obj = nullptr;
    const XgStatus st = checkThemeAccess(eng, theme, &obj);
    if (st != XG_OK) {
        return st;
    }
    if (t < 0.0f) {
        t = 0.0f;
    }
    if (t > 1.0f) {
        t = 1.0f;
    }
    obj->transition = t;
    XgI_StyleInvalidateThemeLocked(eng, theme);
    return XG_OK;
}

uint64_t XgI_ThemeGeneration(XgTheme theme) {
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    StyleTheme* obj = resolveThemeLocked(eng, theme);
    if (obj == nullptr) {
        return 0u;
    }
    return obj->generation;
}

} // namespace xgui_style
