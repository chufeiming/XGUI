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
 *      `XgPlatformTheme_AskPalette` / `XgPlatformTheme_AskGeneration`，自行把快照解释为
 *      `XgThemeMode`——这是**向下**依赖（L7 → L1），方向合规。
 *      **变量是编译期的间接层**：变量引用（`@accent`）在**编译期**展开为具体
 *      值，并记录"该值来自变量 @accent"；于是变量改值时只需重编译**引用了该
 *      变量**的控件，而不是整张样式表（09 篇 §5.6）。
 *
 *      **主题变量与样式表是两条正交的来源轴**：变量按"平台 > 应用 > 默认"消解
 *      （09 篇 §6.3），样式表按"应用 > 用户 > 主题 > 默认"层叠（§5.2）。本实现
 *      把两条轴分开：高对比等平台事实走变量轴，应用样式表走样式表轴。
 *      **高对比是一等模式而不是另一套皮肤**：切换模式会递增主题代次，并只把
 *      **真正受影响的控件**标脏（经样式引擎的规则级依赖），不做全量重排。
 *
 *      **变量改值/删除只重编译引用它的规则**（09 篇 §5.6）：本文件提供三个变量
 *      写入口——`SetVariable`（同名即 `XG_ALREADY_EXISTS`，不静默改写）、
 *      `SetVariableOverwrite`（**显式覆盖**）、`UnsetVariable`（**删除**）。三者
 *      走同一条失效路径：先按"变量→规则反向索引"补齐**规则级依赖**，再交给样式
 *      引擎的变量失效（重编译 → 差异比对 → 标脏）。
 *      **为什么依赖要按"规则级"补**：引擎挑候选时看的是**生效值**引用了哪些变量；
 *      而规则里写下的 `@name` 是**规则级依赖**——变量尚未绑定时那条声明被丢弃
 *      （属性不生效），依赖边随之消失，此后变量**新建/重建**就再也选不到该绑定
 *      ⇒ 规则永远停在"未定义"。规则的"引用了哪些变量"记在 `StyleRule::varRefs`
 *      （解析期采集，与值能否解析无关）⇒ 用它把依赖边补回来。
 *------------------------------------------------------------------------------
 *  依赖:   widget/internal/styleengine、platform/theme、core/status、
 *          core/handle、core/thread（仅允许向下或同层依赖）
 *  导出:   XgTheme_Create/SetMode/AskMode/SyncPlatform/SetVariable/
 *          SetVariableOverwrite/UnsetVariable/AskVariable/SetStyleSheet
 *  不变量: 同一变量名在同一主题内只有一个绑定；变量引用在编译期已展开；
 *          主题代次单调不减；主题对象绑定创建线程
 *  线程:   thread-affine（主题对象绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 样式系统与主题真实实现）
 *      2026-10-21  rev2  补主题变量的覆盖式设置与删除（§5.6 的"变量改值"入口：
 *                       `SetVariable` 同名即已存在 ⇒ 用户改设置没有入口），
 *                       并补"变量→规则反向索引"（规则级依赖 ⇒ 变量新建/重建后
 *                       引用它的规则同样会被重编译）
 *      2026-10-23  rev3  **主题「模式」到得了编译产物**（D-20）：① `SetMode` 在
 *                       公共面没有可推进的过渡时**立即生效**（过渡落到 1）⇒ 切模式
 *                       后编译产物逐分量变化（兑现 `Theme.h` 的冻结契约）；② 装表
 *                       改为**先切 `activeTheme` 再装表**（变量在编译期从
 *                       `activeTheme` 解析 ⇒ 原顺序让 `@var` 声明被丢弃 ⇒ 装表
 *                       顺序依赖）；③ 装表时按规则级依赖**补建变量依赖边**。
 *============================================================================*/
#include "Widget/Internal/StyleEngine.h"

#include "XGUI/Platform/Theme.h"

#include <string.h>
#include <string>
#include <vector>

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

/* ───────────────────────────────────────────────────────────────────────────
 * 变量 → 规则的反向索引（09 篇 §5.6）
 * ------------------------------------------------------------------------ */
/// 取样式表句柄对应的解析产物（样式表注册表：句柄 → 槽位 → 产物）。
///
/// **为什么本地来一份**：样式层的 `resolveSheetLocked` 是样式模块的私有静态
/// 函数，主题层拿不到；这里按同一口径（分区号 + 槽位 + 世代号）复刻一份**只读**
/// 视图，不改注册表。
///
/// ⚠ **返回的是引擎自有副本的地址**（不是调用方 Arena 里的内存）⇒ 调用方
///   销毁 Arena 之后，这里读到的仍然是有效数据（这正是 ASan 实测的
///   heap-use-after-free 的根因修复点）。
static StyleSheetData* resolveSheetDataLocked(StyleEngine& eng, XgStyleSheet handle) {
    if (XgHandle_IsNull(handle) || XgHandle_AskPartition(handle) != kPartitionSheet) {
        return nullptr;
    }
    const uint32_t slot = XgHandle_AskSlot(handle);
    if (slot >= eng.sheets.size()) {
        return nullptr;
    }
    SheetSlot& entry = eng.sheets[slot];
    if (!entry.live || entry.gen != XgHandle_AskGen(handle)) {
        return nullptr;
    }
    return &entry.data;
}

/// 把"引用了该变量"的规则级依赖补进绑定（09 篇 §5.6 的变量→规则反向索引）。
///
/// **为什么需要**：引擎挑重编译候选时看的是**生效值**引用了哪些变量
/// （`compiled.varUsed`）。但规则里写下的 `@name` 是**规则级依赖**——变量尚未
/// 绑定时那条声明被丢弃（属性不生效），依赖边随之消失；此后变量**新建或重建**，
/// 引擎再也选不到这个绑定 ⇒ 规则永远停在"未定义"。
///
/// **怎么补**：规则的"引用了哪些变量"记在 `StyleRule::varRefs`（解析期采集，与值
/// 能否解析无关）⇒ 按它找出命中的规则，把变量名补进这些绑定的依赖集合，引擎的
/// 变量失效就能选到它们 ⇒ 走引擎自己的"重编译 → 差异比对 → 标脏"路径。
///
/// **副作用范围**：只往依赖集合里**追加**一个名字；不动属性表、不动指纹、不动
/// 命中规则集 ⇒ 真正的重编译与标脏仍由引擎按"值确实变了"决定。
static void widenVariableDependencyLocked(StyleEngine& eng, const char* name) {
    std::vector<uint64_t> ruleHashes;
    for (int32_t level = 0; level < kLevelCount; ++level) {
        StyleSheetData* data = resolveSheetDataLocked(eng, eng.installed[level]);
        if (data == nullptr) {
            continue;
        }
        for (int32_t r = 0; r < data->ruleCount; ++r) {
            const StyleRule& rule = data->rules[static_cast<size_t>(r)];
            for (int32_t v = 0; v < rule.varRefCount; ++v) {
                if (equalTextExact(rule.varRefs[v], name)) {
                    ruleHashes.push_back(rule.hash);
                    break;
                }
            }
        }
    }
    if (ruleHashes.empty()) {
        return;
    }
    for (size_t i = 0; i < eng.bindings.size(); ++i) {
        StyleBinding& binding = eng.bindings[i];
        if (!binding.live) {
            continue;
        }
        bool depends = false;
        for (size_t m = 0; m < binding.compiled.matched.size() && !depends; ++m) {
            for (size_t h = 0; h < ruleHashes.size() && !depends; ++h) {
                depends = (binding.compiled.matched[m].hash == ruleHashes[h]);
            }
        }
        if (!depends) {
            continue;
        }
        bool known = false;
        for (size_t v = 0; v < binding.compiled.varUsed.size() && !known; ++v) {
            known = (binding.compiled.varUsed[v] == name);
        }
        if (!known) {
            binding.compiled.varUsed.push_back(std::string(name));
        }
    }
}

/// 装表时按**规则级依赖**给这张表补建变量依赖边。
///
/// **为什么需要**：`widenVariableDependencyLocked` 是"变量**改值**那一刻"才跑的
/// 扫描，而它只扫**已装表**的规则 ⇒ 变量**先于**表被绑定时，那次扫描扫不到这张
/// 表 ⇒ 依赖边建不出来 ⇒ 变量值永远进不了产物（表里那条 `@var` 声明在编译期被
/// 丢弃 ⇒ 连"生效值引用了哪些变量"的记录都没有）。
/// ⇒ 装表这一刻按 `StyleRule::varRefs`（解析期采集，与值能否解析无关）补建。
static void widenVariableDependencyForSheetLocked(StyleEngine& eng, XgStyleSheet sheet) {
    StyleSheetData* data = resolveSheetDataLocked(eng, sheet);
    if (data == nullptr) {
        return;
    }
    for (int32_t r = 0; r < data->ruleCount; ++r) {
        const StyleRule& rule = data->rules[static_cast<size_t>(r)];
        for (int32_t v = 0; v < rule.varRefCount; ++v) {
            widenVariableDependencyLocked(eng, rule.varRefs[v]);
        }
    }
}

/// 变量改值/删除后的增量失效：只重编译**引用了该变量**的规则（09 篇 §5.6）。
///
/// ① 先按"变量→规则反向索引"补齐规则级依赖；② 再交给引擎的变量失效路径，由它
/// 完成"重编译 → 差异比对 → 标脏"，增量范围仍限于引用者（其余绑定不进候选集）。
static void invalidateVariableScopeLocked(StyleEngine& eng, const char* name) {
    widenVariableDependencyLocked(eng, name);
    XgI_StyleInvalidateVariableLocked(eng, name);
}

/* ───────────────────────────────────────────────────────────────────────────
 * 参数校验（三个变量写入口共用同一口径）
 * ------------------------------------------------------------------------ */
/// 校验变量名（空 / 带 '@' 前缀 / 超长 ⇒ XG_BAD_PARAM）。
static XgStatus checkVariableName(const char* name) {
    if (name == nullptr || name[0] == '\0') {
        return XG_BAD_PARAM;
    }
    if (name[0] == '@') {
        return XG_BAD_PARAM;  /* 变量名不含 '@' 前缀 */
    }
    if (strlen(name) >= static_cast<size_t>(kNameLen)) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 校验变量写入的公共参数（名字 / 表达式 / 单位）。
static XgStatus checkVariableWriteParams(const char* name, const char* expr, XgLengthUnit unit) {
    if (expr == nullptr || expr[0] == '\0') {
        return XG_BAD_PARAM;
    }
    if (unit != XG_UNIT_PX && unit != XG_UNIT_DP && unit != XG_UNIT_SP) {
        return XG_BAD_PARAM;
    }
    return checkVariableName(name);
}

/// 严格的主题访问检查（覆盖式设置与删除两个入口用）。
///
/// **为什么不用 `checkThemeAccess`**：那把"空句柄 / 非主题句柄 / 槽位越界 /
/// 世代号不匹配"一律判成 `XG_STALE_HANDLE`。冻结契约要求区分：**空/无效** ⇒
/// `XG_BAD_PARAM`，**悬空（世代号不匹配）** ⇒ `XG_STALE_HANDLE` ⇒ 这里按口径拆开。
static XgStatus checkThemeAccessStrict(StyleEngine& eng, XgTheme handle, StyleTheme** out) {
    if (XgHandle_IsNull(handle) || XgHandle_AskPartition(handle) != kPartitionTheme) {
        return XG_BAD_PARAM;  /* 空句柄 / 不是主题句柄 = 参数非法 */
    }
    const uint32_t slot = XgHandle_AskSlot(handle);
    if (slot >= eng.themes.size()) {
        return XG_STALE_HANDLE;  /* 槽位已被回收 = 悬空 */
    }
    StyleTheme& theme = eng.themes[slot];
    if (!theme.live || theme.gen != XgHandle_AskGen(handle)) {
        return XG_STALE_HANDLE;  /* 世代号不匹配 = 悬空 */
    }
    if (theme.affinity != XG_THREAD_INVALID && theme.affinity != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    *out = &theme;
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
    /* ⚠ **模式立即生效**（过渡落到 1）：公共面**没有**推进过渡的入口
     *   （`XgI_ThemeSetTransition` 是层内私有接口，宿主无从调用）⇒ 若把
     *   transition 留在 0，生效色 = **旧模式**调色板 ⇒ "切模式 ⇒ 编译产物变化"
     *   在公共面**不可构造** ⇒ 违反 `include/XGUI/Widget/Theme.h` 的冻结契约
     *   （"切换模式会触发主题包重载、变量重绑定与样式增量重编译"）。
     *   ⇒ 没有可推进的过渡时，模式立即生效；过渡动画待公共面开出推进口后
     *   再恢复（登记项，本批不公开推进口）。 */
    obj->transition = 1.0f;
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
    XgStatus pst = XgPlatformTheme_AskGeneration(platformTheme, &platformGen);
    if (pst != XG_OK) {
        return pst;
    }
    XgPalette palette;
    memset(&palette, 0, sizeof(palette));
    pst = XgPlatformTheme_AskPalette(platformTheme, &palette);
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
    if (XgPlatformTheme_AskPixelMetric(platformTheme, 12u, &contrast) == XG_OK && contrast != 0) {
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
    const XgStatus pcheck = checkVariableWriteParams(name, expr, unit);
    if (pcheck != XG_OK) {
        return pcheck;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    StyleTheme* obj = nullptr;
    const XgStatus st = checkThemeAccess(eng, theme, &obj);
    if (st != XG_OK) {
        return st;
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
    /* 变量改值 ⇒ 只重编译引用了该变量的规则 */
    invalidateVariableScopeLocked(eng, name);
    return XG_OK;
}

XgStatus XgTheme_SetVariableOverwrite(XgTheme theme, const char* name, const char* expr,
                                      XgLengthUnit unit) {
    const XgStatus pcheck = checkVariableWriteParams(name, expr, unit);
    if (pcheck != XG_OK) {
        return pcheck;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    StyleTheme* obj = nullptr;
    const XgStatus st = checkThemeAccessStrict(eng, theme, &obj);
    if (st != XG_OK) {
        return st;
    }
    XgStyleValue value;
    char ref[kNameLen];
    bool isRef = false;
    const XgStatus pst = parseVarExpression(expr, unit, &value, ref, &isRef);
    if (pst != XG_OK) {
        return pst;
    }
    /* 覆盖：同名即替换旧值（与 SetVariable 的"同名即已存在"是两种契约）；
       不存在即新建（变量表满了才是 XG_RANGE）。 */
    int32_t slot = -1;
    for (int32_t i = 0; i < obj->varCount; ++i) {
        if (equalTextExact(obj->vars[i].name, name)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (obj->varCount >= kMaxVars) {
            return XG_RANGE;
        }
        slot = obj->varCount;
        obj->varCount++;
        memset(&obj->vars[slot], 0, sizeof(obj->vars[slot]));
        copyText(obj->vars[slot].name, kNameLen, name);
    }
    StyleVar& var = obj->vars[slot];
    copyText(var.ref, kNameLen, ref);
    var.value = value;
    var.unit = unit;
    var.hasValue = !isRef;
    obj->generation++;
    /* 变量改值 ⇒ 只重编译引用了该变量的规则 */
    invalidateVariableScopeLocked(eng, name);
    return XG_OK;
}

XgStatus XgTheme_UnsetVariable(XgTheme theme, const char* name) {
    const XgStatus pcheck = checkVariableName(name);
    if (pcheck != XG_OK) {
        return pcheck;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    StyleTheme* obj = nullptr;
    const XgStatus st = checkThemeAccessStrict(eng, theme, &obj);
    if (st != XG_OK) {
        return st;
    }
    int32_t slot = -1;
    for (int32_t i = 0; i < obj->varCount; ++i) {
        if (equalTextExact(obj->vars[i].name, name)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return XG_NOT_FOUND;  /* 响亮失败：不存在即报错，不静默 */
    }
    /* 删除：后继槽位前移（保持表内顺序 ⇒ 覆盖与回读的顺序稳定） */
    for (int32_t i = slot; i + 1 < obj->varCount; ++i) {
        obj->vars[i] = obj->vars[i + 1];
    }
    obj->varCount--;
    memset(&obj->vars[obj->varCount], 0, sizeof(obj->vars[obj->varCount]));
    obj->generation++;
    /* 删除 ⇒ 引用它的规则回落内置默认值 ⇒ 同样要重编译 */
    invalidateVariableScopeLocked(eng, name);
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
    /* ⚠ **先切 `activeTheme` 再装表**：变量在**编译期**从 `eng.activeTheme` 解析
     * （`resolveDeclValue`）⇒ 若装表触发的重编译发生在 `activeTheme` 切换**之前**，
     * 表里那条 `@var` 声明解析不出来 ⇒ 声明被丢弃 ⇒ 产物停在旧值 ⇒ **装表顺序
     * 依赖**（先装表后设变量 与 先设变量后装表 产物不同）。
     * ⇒ 先切 `activeTheme`；装表失败则回滚（不留下半切换状态）。 */
    const XgTheme previous = eng.activeTheme;
    XgI_StyleSetActiveThemeLocked(eng, theme);
    const XgStatus sta = XgI_StyleInstallSheetLocked(eng, sheet, kLevelTheme);
    if (sta != XG_OK) {
        XgI_StyleSetActiveThemeLocked(eng, previous);
        return sta;
    }
    obj->sheet = sheet;
    obj->generation++;
    XgI_StyleInvalidateThemeLocked(eng, theme);
    /* 装表时给"引用了变量"的规则**补建依赖边**：变量若**尚未绑定**，那条声明在
     * 编译期被丢弃（属性不生效）⇒ 依赖边随声明一起消失；而
     * `widenVariableDependencyLocked` 只在**变量改值那一刻**扫描**已装表**的规则
     * ⇒ 变量**先于**表绑定时那次扫描什么也扫不到 ⇒ 此后变量即使被绑定也选不到
     * 这个绑定 ⇒ 变量值永远进不了产物。
     * ⇒ 装表这一刻按**规则级依赖**（`StyleRule::varRefs`，解析期采集、与值能否
     * 解析无关）把依赖边补回来。 */
    widenVariableDependencyForSheetLocked(eng, sheet);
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
