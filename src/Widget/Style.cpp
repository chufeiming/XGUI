/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Style.cpp
 *  模块:   widget（L7 控件与样式） / style（样式表解析、级联编译与增量失效）
 *  职责:   样式表解析、选择器匹配、级联求值与按规则粒度的增量失效
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **解析两遍：先限额、后分配**：第一遍只做词法与结构扫描（**不碰 Arena**），
 *      得到规则数/声明数/最大选择器深度并校验四类限额（12 篇 §2.3）；超限直接
 *      拒绝，**Arena 用量零增长**。第二遍才按第一遍的计数一次性分配并填充。
 *      理由：12 篇 §2.2 明文——"先按声明尺寸分配再检查 = 无效防护"。
 *
 *      **失效按规则粒度而不是按代次全扫**：每个绑定记录自己命中过的规则指纹，
 *      样式表变更时只有"命中了变化规则"或"新规则开始命中"的绑定进入候选集，
 *      其余绑定**连候选都不进**，编译产物原样保留（09 篇 §5.5）。这是本引擎
 *      与 QSS 的分水岭：Qt 的 `QStyleSheet::repolish` 遍历全部控件全量清空缓存，
 *      5000 控件换主题就是 5000 次重匹配 + 全树重排。
 *
 *      **属性表值定长且逐字段可比**：Diff 逐字段比较而不是比较指针——指针比较
 *      会把"内容换了但地址相同"误判成未变化，静默漏掉失效（09 篇 §12 Q8）。
 *      **选择器匹配用显式栈**：后代/子代/兄弟选择器需要回溯，用递归会在深树上
 *      爆栈（17 篇 L018）；本实现用固定 64 层的显式帧栈，深度超限即不匹配。
 *------------------------------------------------------------------------------
 *  依赖:   widget/internal/styleengine、core/status、core/handle、core/mem、
 *          core/thread（仅允许向下或同层依赖）
 *  导出:   XgStyleSheet_Parse/LoadApp/LoadUser/Compile、XgStyleTable_Get、
 *          XgStyle_AskStats
 *  不变量: 属性表条目按 prop 升序且无重复；解析失败不产生半成品句柄；
 *          超限解析的 Arena 用量零增长；绑定表父子链双向一致
 *  线程:   thread-affine（样式表对象绑定创建线程）；引擎内部状态互斥保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 样式系统与主题真实实现）
 *      2026-10-22  rev2  **样式编译入口计数**（诊断）：`XgStyleSheet_Compile`
 *                      是"取控件编译后属性表"的唯一公共入口 ⇒ 它的调用次数
 *                      就是"绘制期样式编译次数"的**确定性度量**。计数在参数
 *                      校验之后、任何加锁之前 ⇒ 与锁竞争无关、可重复。
 *                      单独计数而不复用 `stats.lookupCount`：后者把"编译入口
 *                      调用"与"属性表命中"混在一起，回答不了绘制期成本问题。
 *      2026-10-22  rev3  **批量属性查询 + 编译产物代次**：新增
 *                      `XgI_StyleAskProps()`（一次加锁取回 N 个属性的生效值
 *                      与该绑定的产物代次）⇒ 控件层可把样式解析结果缓存起来，
 *                      绘制期**不再调用** `XgStyleSheet_Compile()`。
 *                      产物代次（`StyleBinding::tableGeneration`）**只在产物
 *                      被替换时 +1**（`recompileBinding` 与 `XgI_StyleBindWidget`
 *                      是唯二替换点）⇒ "代次没变"必然意味着"产物逐字段没变"
 *                      ⇒ 控件层的缓存**不可能漏失效**。
 *      2026-10-22  rev4  **补齐像素行高属性**：`kProps[]` 追加
 *                      `{"row-height", XG_STYLE_PROP_ROW_HEIGHT_PX, kValueLength,
 *                      可继承, 几何类}` ⇒ 公共头声明的 id 19 与
 *                      `XG_STYLE_PROP_COUNT = 20` **首次有实现兑现**（此前属性表
 *                      只有 18 条 ⇒ id 19 落在表外 ⇒ 宿主写 `row-height` 被判
 *                      `XG_WIDGET_STYLE_INVALID`、`XgStyleTable_Get` 恒
 *                      `XG_NOT_FOUND`）。语义按 09 篇 §1721 裁定：**像素**行高，
 *                      与 `LINE_HEIGHT` 的**倍数**语义**并存**（不改既有语义——
 *                      改语义即 ABI 破坏）。
 *      2026-10-23  rev5  **CSS `background` 简写语义**（D-22）：`background` 改为
 *                      `background-color` 的**简写展开**（两条声明同写 id2 与 id3，
 *                      值与元数据相同 ⇒ 两槽恒等）⇒ 写 `background:` 的值能到绘制器
 *                      读的 `BACKGROUND_COLOR` 槽（此前是**死属性**）。另：生效链
 *                      优先级改取**层位**（主题层 = 80）⇒ 主题层换表能正确失效。
 *============================================================================*/
#include "Widget/Internal/InteractionState.h"
#include "Widget/Internal/StyleEngine.h"

#include <string.h>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace xgui_style {

/* ───────────────────────────────────────────────────────────────────────────
 * 属性表（名称 → 属性 id / 值类别 / 可继承 / 几何类）
 * ------------------------------------------------------------------------ */
struct PropDef {
    const char*   name;
    XgStylePropId id;
    uint8_t       kind;
    bool          inheritable;
    bool          geometry;
};

const PropDef kProps[] = {
    {"color", XG_STYLE_PROP_COLOR, kValueColor, true, false},
    /* ⚠ **`background` 是 `background-color` 的简写**（CSS 语义）：本引擎的背景色
     *   只有一个 ⇒ 两条声明写**同一个**逻辑属性。id 2 与 id 3 都已冻结（枚举即
     *   ABI）⇒ 两个 id 都保留；但"各写各的"就是死属性的根因（`background` 落到
     *   id2，而**所有**默认绘制器读 id3）⇒ 简写展开在**级联**里做
     *   （`evaluateNode`：两条声明都写 id2 与 id3，值与元数据相同 ⇒ 两槽恒等）。 */
    {"background", XG_STYLE_PROP_BACKGROUND, kValueColor, false, false},
    {"background-color", XG_STYLE_PROP_BACKGROUND_COLOR, kValueColor, false, false},
    {"border", XG_STYLE_PROP_BORDER, kValueColor, false, false},
    {"border-radius", XG_STYLE_PROP_BORDER_RADIUS, kValueLength, false, false},
    {"padding", XG_STYLE_PROP_PADDING, kValueLength, false, true},
    {"margin", XG_STYLE_PROP_MARGIN, kValueLength, false, true},
    {"width", XG_STYLE_PROP_WIDTH, kValueLength, false, true},
    {"height", XG_STYLE_PROP_HEIGHT, kValueLength, false, true},
    {"min-width", XG_STYLE_PROP_MIN_WIDTH, kValueLength, false, true},
    {"max-width", XG_STYLE_PROP_MAX_WIDTH, kValueLength, false, true},
    {"font", XG_STYLE_PROP_FONT, kValueFont, true, false},
    {"font-size", XG_STYLE_PROP_FONT_SIZE, kValueLength, true, false},
    {"line-height", XG_STYLE_PROP_LINE_HEIGHT, kValueLength, true, false},
    {"text-align", XG_STYLE_PROP_TEXT_ALIGN, kValueEnum, true, false},
    {"opacity", XG_STYLE_PROP_OPACITY, kValueNumber, false, false},
    {"transform", XG_STYLE_PROP_TRANSFORM, kValueEnum, false, false},
    {"caret-color", XG_STYLE_PROP_CARET_COLOR, kValueColor, true, false},
    /* ⚠ **像素行高**（公共头 `XG_STYLE_PROP_ROW_HEIGHT_PX = 19`，09 篇 §1721 裁定
     *   "追加独立属性、与 LINE_HEIGHT 的**倍数**语义并存"）：本条是**实现侧**的
     *   落地——此前公共头已声明该 id 与 `XG_STYLE_PROP_COUNT = 20`，而属性表只有
     *   18 条 ⇒ **id 19 落在表外** ⇒ 宿主写 `row-height` 会被解析阶段判
     *   `XG_WIDGET_STYLE_INVALID`，且 `XgStyleTable_Get(ROW_HEIGHT_PX)` 恒
     *   `XG_NOT_FOUND` ⇒ **公共面承诺与实现不符**（公共头的 `COUNT` 是宿主遍历
     *   属性表的依据 ⇒ 宿主按 20 遍历会拿到引擎从未支持的属性）。
     *   ⇒ 写入侧早已按 `XG_STYLE_PROP_COUNT` 定容（`Cascade` 数组、级联遍历
     *   `p < COUNT`、属性表容量 `COUNT - 1`）⇒ **只缺这条名字 → id 的映射**。
     *   · 类型 `kValueLength`（**像素**；与 `line-height` 的**倍数**语义并存，
     *     消费方按各自语义解释，不得改 `LINE_HEIGHT` 的既有语义——改语义即 ABI 破坏）。
     *   · **可继承**（同 `line-height`）：容器上的行高应传到行。
     *   · **几何类**：行高影响行盒 ⇒ 变化须触发**布局失效**（只重绘会留下脏布局）。 */
    {"row-height", XG_STYLE_PROP_ROW_HEIGHT_PX, kValueLength, true, true},
};
constexpr int32_t kPropCount = static_cast<int32_t>(sizeof(kProps) / sizeof(kProps[0]));

/* ── 伪类 → 交互状态位（09 篇 §4.4 的映射表） ───────────────────────────── */
struct PseudoDef {
    const char* name;
    uint32_t    bit;
};

const PseudoDef kPseudos[] = {
    {"hover", XG_STATE_HOVERED},               {"active", XG_STATE_ACTIVE},
    {"pressed", XG_STATE_PRESSED},             {"focus", XG_STATE_FOCUSED},
    {"focus-visible", XG_STATE_FOCUS_VISIBLE}, {"disabled", XG_STATE_DISABLED},
    {"checked", XG_STATE_CHECKED},             {"indeterminate", XG_STATE_INDETERMINATE},
    {"selected", XG_STATE_SELECTED},           {"expanded", XG_STATE_EXPANDED},
    {"busy", XG_STATE_BUSY},                   {"readonly", XG_STATE_READONLY},
};
constexpr int32_t kPseudoCount = static_cast<int32_t>(sizeof(kPseudos) / sizeof(kPseudos[0]));

/* ── 具名颜色（CSS 基本色名的子集；未列出的名字一律判非法） ───────────────── */
struct NamedColor {
    const char* name;
    uint8_t     r;
    uint8_t     g;
    uint8_t     b;
};

const NamedColor kNamedColors[] = {
    {"transparent", 0, 0, 0},  {"black", 0, 0, 0},      {"white", 255, 255, 255},
    {"red", 255, 0, 0},       {"green", 0, 128, 0},    {"blue", 0, 0, 255},
    {"gray", 128, 128, 128},  {"grey", 128, 128, 128}, {"silver", 192, 192, 192},
    {"yellow", 255, 255, 0},  {"orange", 255, 165, 0}, {"purple", 128, 0, 128},
    {"navy", 0, 0, 128},      {"teal", 0, 128, 128},   {"aqua", 0, 255, 255},
    {"maroon", 128, 0, 0},    {"olive", 128, 128, 0},  {"lime", 0, 255, 0},
    {"fuchsia", 255, 0, 255},
};
constexpr int32_t kNamedColorCount =
    static_cast<int32_t>(sizeof(kNamedColors) / sizeof(kNamedColors[0]));

/* ───────────────────────────────────────────────────────────────────────────
 * 小工具
 * ------------------------------------------------------------------------ */
void copyText(char* dst, int32_t cap, const char* src) {
    if (dst == nullptr || cap <= 0) {
        return;
    }
    int32_t i = 0;
    for (; i < cap - 1 && src[i] != '\0'; ++i) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

bool equalText(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        const char ca = (*a >= 'A' && *a <= 'Z') ? static_cast<char>(*a + 32) : *a;
        const char cb = (*b >= 'A' && *b <= 'Z') ? static_cast<char>(*b + 32) : *b;
        if (ca != cb) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == *b;
}

bool equalTextExact(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == *b;
}

uint64_t hashInit() {
    return 1469598103934665603ULL;
}

uint64_t hashBytes(uint64_t h, const void* data, size_t bytes) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < bytes; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

int32_t levelPriority(int32_t level) {
    switch (level) {
    case kLevelApp:   return kPriorityApp;
    case kLevelUser:  return kPriorityUser;
    case kLevelTheme: return kPriorityTheme;
    default:          return kPriorityStandalone;
    }
}

/// 控件种类 → 类型名（选择器的类型段与之比对）。
const char* kindName(int32_t kind) {
    switch (kind) {
    case XG_WIDGET_KIND_LABEL:     return "Label";
    case XG_WIDGET_KIND_BUTTON:    return "Button";
    case XG_WIDGET_KIND_EDIT:      return "Edit";
    case XG_WIDGET_KIND_IMAGE:     return "Image";
    case XG_WIDGET_KIND_PANEL:     return "Panel";
    case XG_WIDGET_KIND_SCROLL:    return "Scroll";
    case XG_WIDGET_KIND_SLIDER:    return "Slider";
    case XG_WIDGET_KIND_TOGGLE:    return "Toggle";
    case XG_WIDGET_KIND_TEXT:      return "Text";
    case XG_WIDGET_KIND_VIEW:      return "View";
    case XG_WIDGET_KIND_STACK:     return "Stack";
    case XG_WIDGET_KIND_TABS:      return "Tabs";
    case XG_WIDGET_KIND_SPLITTER:  return "Splitter";
    case XG_WIDGET_KIND_COMBO:     return "Combo";
    case XG_WIDGET_KIND_LIST:      return "List";
    case XG_WIDGET_KIND_TREE:      return "Tree";
    case XG_WIDGET_KIND_TABLE:     return "Table";
    case XG_WIDGET_KIND_MENU:      return "Menu";
    case XG_WIDGET_KIND_TOOLBAR:   return "Toolbar";
    case XG_WIDGET_KIND_STATUSBAR: return "StatusBar";
    case XG_WIDGET_KIND_TOOLTIP:   return "Tooltip";
    case XG_WIDGET_KIND_POPUP:     return "Popup";
    case XG_WIDGET_KIND_PROGRESS:  return "Progress";
    case XG_WIDGET_KIND_SEPARATOR: return "Separator";
    default:                       return "";
    }
}

/// 伪类名 → 状态位（未登记的伪类返回 0 ⇒ 解析期判非法）。
uint32_t pseudoBit(const char* name) {
    for (int32_t i = 0; i < kPseudoCount; ++i) {
        if (equalText(kPseudos[i].name, name)) {
            return kPseudos[i].bit;
        }
    }
    return 0u;
}

const PropDef* findProp(const char* name) {
    for (int32_t i = 0; i < kPropCount; ++i) {
        if (equalText(kProps[i].name, name)) {
            return &kProps[i];
        }
    }
    return nullptr;
}

bool isGeometryProp(XgStylePropId prop) {
    for (int32_t i = 0; i < kPropCount; ++i) {
        if (kProps[i].id == prop) {
            return kProps[i].geometry;
        }
    }
    return false;
}

bool isInheritableProp(XgStylePropId prop) {
    for (int32_t i = 0; i < kPropCount; ++i) {
        if (kProps[i].id == prop) {
            return kProps[i].inheritable;
        }
    }
    return false;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 解析器
 * ------------------------------------------------------------------------ */
struct ParseState {
    const char*     text;
    int32_t         bytes;
    int32_t         pos;
    StyleLimits     limits;
    int32_t         ruleCount;
    int32_t         declCount;
    int32_t         maxDepth;
    int32_t         errOffset;
    const char*     errReason;
    ParsedSheet*    out;        ///< 非空 = 构建模式（第二遍；产物落在调用方 Arena 内）
    int32_t         ruleIndex;
    int32_t         declIndex;
    float           deviceScale;
    float           fontScale;
    std::chrono::steady_clock::time_point start;
    std::vector<StyleSelectorPart> scratch;
};

/// 记录首个失败位置与原因（只记第一个 ⇒ 报错指向真正的病灶）。
void failParse(ParseState& st, const char* reason) {
    if (st.errReason == nullptr) {
        st.errOffset = st.pos;
        st.errReason = reason;
    }
}

bool isSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

bool isDigit(char c) {
    return c >= '0' && c <= '9';
}

bool isHexDigit(char c) {
    return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool isIdentStart(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool isIdentChar(char c) {
    return isIdentStart(c) || isDigit(c) || c == '-';
}

/// 跳过空白与注释（`/* */` 与 `//`）。
void skipTrivia(ParseState& st) {
    while (st.pos < st.bytes) {
        const char c = st.text[st.pos];
        if (isSpace(c)) {
            st.pos++;
            continue;
        }
        if (c == '/' && st.pos + 1 < st.bytes && st.text[st.pos + 1] == '*') {
            st.pos += 2;
            while (st.pos < st.bytes) {
                if (st.text[st.pos] == '*' && st.pos + 1 < st.bytes &&
                    st.text[st.pos + 1] == '/') {
                    st.pos += 2;
                    break;
                }
                st.pos++;
            }
            continue;
        }
        if (c == '/' && st.pos + 1 < st.bytes && st.text[st.pos + 1] == '/') {
            while (st.pos < st.bytes && st.text[st.pos] != '\n') {
                st.pos++;
            }
            continue;
        }
        break;
    }
}

/// 读一个标识符到 buf（超长判非法）。
bool readIdent(ParseState& st, char* buf, int32_t cap) {
    const int32_t start = st.pos;
    while (st.pos < st.bytes && isIdentChar(st.text[st.pos])) {
        st.pos++;
    }
    const int32_t len = st.pos - start;
    if (len <= 0) {
        failParse(st, "缺少标识符");
        return false;
    }
    if (len >= cap) {
        failParse(st, "标识符过长");
        return false;
    }
    memcpy(buf, st.text + start, static_cast<size_t>(len));
    buf[len] = '\0';
    return true;
}

/// 扫描十进制数（不支持指数；样式表里没有必要）。
bool scanNumber(const char* text, int32_t bytes, int32_t pos, double* out, int32_t* endPos) {
    int32_t i = pos;
    bool negative = false;
    if (i < bytes && (text[i] == '+' || text[i] == '-')) {
        negative = text[i] == '-';
        i++;
    }
    double value = 0.0;
    int32_t digits = 0;
    while (i < bytes && isDigit(text[i])) {
        value = value * 10.0 + static_cast<double>(text[i] - '0');
        i++;
        digits++;
    }
    if (i < bytes && text[i] == '.') {
        i++;
        double scale = 0.1;
        while (i < bytes && isDigit(text[i])) {
            value += static_cast<double>(text[i] - '0') * scale;
            scale *= 0.1;
            i++;
            digits++;
        }
    }
    if (digits == 0) {
        return false;
    }
    *out = negative ? -value : value;
    *endPos = i;
    return true;
}

/// 扫描固定位数的十六进制数。
bool scanHex(const char* text, int32_t bytes, int32_t pos, int32_t digits, uint32_t* out,
             int32_t* endPos) {
    if (pos + digits > bytes) {
        return false;
    }
    uint32_t value = 0;
    for (int32_t i = 0; i < digits; ++i) {
        const char c = text[pos + i];
        uint32_t digit = 0;
        if (isDigit(c)) {
            digit = static_cast<uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<uint32_t>(c - 'a') + 10u;
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<uint32_t>(c - 'A') + 10u;
        } else {
            return false;
        }
        value = (value << 4) | digit;
    }
    *out = value;
    *endPos = pos + digits;
    return true;
}

/// 单位后缀 → 单位枚举（无后缀 = dp）。
bool readUnit(ParseState& st, XgLengthUnit* out) {
    const int32_t save = st.pos;
    const int32_t len = st.pos;
    while (st.pos < st.bytes && isIdentChar(st.text[st.pos])) {
        st.pos++;
    }
    const int32_t n = st.pos - len;
    if (n == 0) {
        st.pos = save;
        *out = XG_UNIT_DP;
        return true;
    }
    char name[8];
    if (n >= static_cast<int32_t>(sizeof(name))) {
        failParse(st, "单位标识符过长");
        return false;
    }
    memcpy(name, st.text + len, static_cast<size_t>(n));
    name[n] = '\0';
    if (equalText(name, "px")) {
        *out = XG_UNIT_PX;
    } else if (equalText(name, "dp")) {
        *out = XG_UNIT_DP;
    } else if (equalText(name, "sp")) {
        *out = XG_UNIT_SP;
    } else {
        failParse(st, "未知长度单位");
        return false;
    }
    return true;
}

/// 长度/数值 → dp 归一值（px 按设备比例折算；sp 按字体比例放大）。
///
/// **为什么折算在解析期**：样式值是定长联合体，**没有单位字段**（公共头已冻结），
/// 故值域统一为 dp；px 与 sp 在解析期按引擎当前的缩放比例折算。代价是运行期
/// HiDPI 比例变化需要重载样式表（已列入报告的契约问题）。
float toDp(float value, XgLengthUnit unit, const ParseState& st) {
    switch (unit) {
    case XG_UNIT_PX:
        return st.deviceScale > 0.0f ? value / st.deviceScale : value;
    case XG_UNIT_SP:
        return value * st.fontScale;
    case XG_UNIT_DP:
    default:
        return value;
    }
}

/// 解析十六进制颜色字面量（样式表与主题变量共用）。
bool parseHexColor(const char* text, int32_t bytes, XgStyleColor* out) {
    if (text == nullptr || out == nullptr || bytes < 2 || text[0] != '#') {
        return false;
    }
    uint32_t raw = 0;
    int32_t end = 0;
    int32_t digits = 0;
    if (scanHex(text, bytes, 1, 8, &raw, &end)) {
        digits = 8;
    } else if (scanHex(text, bytes, 1, 6, &raw, &end)) {
        digits = 6;
    } else if (scanHex(text, bytes, 1, 4, &raw, &end)) {
        digits = 4;
    } else if (scanHex(text, bytes, 1, 3, &raw, &end)) {
        digits = 3;
    } else {
        return false;
    }
    uint32_t r = 0;
    uint32_t g = 0;
    uint32_t b = 0;
    uint32_t a = 255u;
    if (digits == 3 || digits == 4) {
        /* #RGB / #RGBA：每个分量 4 位，按 R→G→B→A 排列 */
        r = ((raw >> 8) & 0xFu) * 17u;
        g = ((raw >> 4) & 0xFu) * 17u;
        b = (raw & 0xFu) * 17u;
        a = (digits == 4) ? (((raw >> 12) & 0xFu) * 17u) : 255u;
    } else if (digits == 8) {
        /* #RRGGBBAA：按 R→G→B→A 排列（CSS 约定） */
        r = (raw >> 24) & 0xFFu;
        g = (raw >> 16) & 0xFFu;
        b = (raw >> 8) & 0xFFu;
        a = raw & 0xFFu;
    } else {
        /* #RRGGBB */
        r = (raw >> 16) & 0xFFu;
        g = (raw >> 8) & 0xFFu;
        b = raw & 0xFFu;
        a = 255u;
    }
    out->r = static_cast<float>(r) / 255.0f;
    out->g = static_cast<float>(g) / 255.0f;
    out->b = static_cast<float>(b) / 255.0f;
    out->a = static_cast<float>(a) / 255.0f;
    return true;
}

/// 解析颜色字面量（`#RGB` / `#RGBA` / `#RRGGBB` / `#RRGGBBAA` / `rgb()` / 具名色）。
XgStatus parseColorLiteral(ParseState& st, XgStyleColor* out) {
    if (st.pos >= st.bytes) {
        failParse(st, "缺少颜色值");
        return XG_WIDGET_STYLE_INVALID;
    }
    const char c = st.text[st.pos];
    if (c == '#') {
        if (!parseHexColor(st.text + st.pos, st.bytes - st.pos, out)) {
            failParse(st, "十六进制颜色字面量非法");
            return XG_WIDGET_STYLE_INVALID;
        }
        /* 跳过已消费的十六进制数字 */
        int32_t i = 1;
        while (st.pos + i < st.bytes && isHexDigit(st.text[st.pos + i])) {
            i++;
        }
        st.pos += i;
        return XG_OK;
    }
    if (c == 'r' && st.pos + 3 < st.bytes && equalTextExact("rgb(", st.text + st.pos)) {
        st.pos += 4;
        uint32_t comp[4] = {0u, 0u, 0u, 255u};
        for (int32_t i = 0; i < 4; ++i) {
            skipTrivia(st);
            if (i == 3 && st.pos < st.bytes && st.text[st.pos] == ')') {
                break;
            }
            double value = 0.0;
            int32_t end = st.pos;
            if (!scanNumber(st.text, st.bytes, st.pos, &value, &end)) {
                failParse(st, "rgb() 分量非法");
                return XG_WIDGET_STYLE_INVALID;
            }
            st.pos = end;
            if (value < 0.0 || value > 255.0) {
                failParse(st, "rgb() 分量越界");
                return XG_WIDGET_STYLE_INVALID;
            }
            comp[i] = static_cast<uint32_t>(value);
            skipTrivia(st);
            if (st.pos < st.bytes && st.text[st.pos] == ',') {
                st.pos++;
                continue;
            }
            if (st.pos < st.bytes && st.text[st.pos] == ')') {
                st.pos++;
                if (i < 2) {
                    failParse(st, "rgb() 分量不足");
                    return XG_WIDGET_STYLE_INVALID;
                }
                out->r = static_cast<float>(comp[0]) / 255.0f;
                out->g = static_cast<float>(comp[1]) / 255.0f;
                out->b = static_cast<float>(comp[2]) / 255.0f;
                out->a = static_cast<float>(comp[3]) / 255.0f;
                return XG_OK;
            }
            failParse(st, "rgb() 语法错误");
            return XG_WIDGET_STYLE_INVALID;
        }
        failParse(st, "rgb() 未闭合");
        return XG_WIDGET_STYLE_INVALID;
    }
    char name[24];
    if (!readIdent(st, name, static_cast<int32_t>(sizeof(name)))) {
        return XG_WIDGET_STYLE_INVALID;
    }
    for (int32_t i = 0; i < kNamedColorCount; ++i) {
        if (equalText(kNamedColors[i].name, name)) {
            out->r = static_cast<float>(kNamedColors[i].r) / 255.0f;
            out->g = static_cast<float>(kNamedColors[i].g) / 255.0f;
            out->b = static_cast<float>(kNamedColors[i].b) / 255.0f;
            out->a = (equalText(name, "transparent")) ? 0.0f : 1.0f;
            return XG_OK;
        }
    }
    failParse(st, "未知颜色名");
    return XG_WIDGET_STYLE_INVALID;
}

/// 解析枚举字面量（text-align / transform）。
XgStatus parseEnumLiteral(ParseState& st, XgStylePropId prop, int32_t* out) {
    char name[24];
    if (!readIdent(st, name, static_cast<int32_t>(sizeof(name)))) {
        return XG_WIDGET_STYLE_INVALID;
    }
    if (prop == XG_STYLE_PROP_TEXT_ALIGN) {
        if (equalText(name, "left"))    { *out = kAlignLeft; return XG_OK; }
        if (equalText(name, "center"))  { *out = kAlignCenter; return XG_OK; }
        if (equalText(name, "right"))   { *out = kAlignRight; return XG_OK; }
        if (equalText(name, "justify")) { *out = kAlignJustify; return XG_OK; }
        failParse(st, "未知 text-align 取值");
        return XG_WIDGET_STYLE_INVALID;
    }
    if (equalText(name, "none"))      { *out = kTransformNone; return XG_OK; }
    if (equalText(name, "scale"))     { *out = kTransformScale; return XG_OK; }
    if (equalText(name, "rotate"))    { *out = kTransformRotate; return XG_OK; }
    if (equalText(name, "translate")) { *out = kTransformTranslate; return XG_OK; }
    failParse(st, "未知 transform 取值");
    return XG_WIDGET_STYLE_INVALID;
}

/// 解析字体字面量（`族名` 或 `族名, 字号`）。
XgStatus parseFontLiteral(ParseState& st, XgStyleValue* out) {
    out->type = XG_STYLE_VALUE_FONT;
    out->fontSize = 0.0f;
    if (st.pos < st.bytes && st.text[st.pos] == '"') {
        st.pos++;
        int32_t i = 0;
        while (st.pos < st.bytes && st.text[st.pos] != '"') {
            if (i >= static_cast<int32_t>(sizeof(out->fontFamily)) - 1) {
                failParse(st, "字体族名过长");
                return XG_WIDGET_STYLE_INVALID;
            }
            out->fontFamily[i] = st.text[st.pos];
            i++;
            st.pos++;
        }
        if (st.pos >= st.bytes) {
            failParse(st, "字体族名未闭合");
            return XG_WIDGET_STYLE_INVALID;
        }
        st.pos++;
        out->fontFamily[i] = '\0';
    } else {
        char family[32];
        if (!readIdent(st, family, static_cast<int32_t>(sizeof(family)))) {
            return XG_WIDGET_STYLE_INVALID;
        }
        copyText(out->fontFamily, static_cast<int32_t>(sizeof(out->fontFamily)), family);
    }
    skipTrivia(st);
    if (st.pos < st.bytes && st.text[st.pos] == ',') {
        st.pos++;
        skipTrivia(st);
        double value = 0.0;
        int32_t end = st.pos;
        if (!scanNumber(st.text, st.bytes, st.pos, &value, &end)) {
            failParse(st, "字体字号非法");
            return XG_WIDGET_STYLE_INVALID;
        }
        st.pos = end;
        XgLengthUnit unit = XG_UNIT_DP;
        if (!readUnit(st, &unit)) {
            return XG_WIDGET_STYLE_INVALID;
        }
        out->fontSize = toDp(static_cast<float>(value), unit, st);
    }
    return XG_OK;
}

/// 解析一个声明的值（按属性类别解释字面量；`@name` 记为变量引用）。
XgStatus parseDeclValue(ParseState& st, const PropDef* prop, XgStyleValue* out, char* varRef) {
    memset(out, 0, sizeof(*out));
    varRef[0] = '\0';
    skipTrivia(st);
    if (st.pos >= st.bytes) {
        failParse(st, "缺少属性值");
        return XG_WIDGET_STYLE_INVALID;
    }
    if (st.text[st.pos] == '@') {
        st.pos++;
        char name[kNameLen];
        if (!readIdent(st, name, kNameLen)) {
            return XG_WIDGET_STYLE_INVALID;
        }
        copyText(varRef, kNameLen, name);
        /* 值的类别由属性决定；具体值在编译期按主题变量展开（09 篇 §5.6） */
        switch (prop->kind) {
        case kValueColor:  out->type = XG_STYLE_VALUE_COLOR; break;
        case kValueLength: out->type = XG_STYLE_VALUE_LENGTH; break;
        case kValueNumber: out->type = XG_STYLE_VALUE_NUMBER; break;
        case kValueFont:   out->type = XG_STYLE_VALUE_FONT; break;
        default:           out->type = XG_STYLE_VALUE_ENUM; break;
        }
        return XG_OK;
    }
    switch (prop->kind) {
    case kValueColor: {
        out->type = XG_STYLE_VALUE_COLOR;
        return parseColorLiteral(st, &out->color);
    }
    case kValueLength:
    case kValueNumber: {
        double value = 0.0;
        int32_t end = st.pos;
        if (!scanNumber(st.text, st.bytes, st.pos, &value, &end)) {
            failParse(st, "属性值不是数值");
            return XG_WIDGET_STYLE_INVALID;
        }
        st.pos = end;
        XgLengthUnit unit = XG_UNIT_DP;
        if (!readUnit(st, &unit)) {
            return XG_WIDGET_STYLE_INVALID;
        }
        if (prop->kind == kValueNumber) {
            if (unit != XG_UNIT_DP) {
                failParse(st, "该属性不接受单位");
                return XG_WIDGET_STYLE_INVALID;
            }
            out->type = XG_STYLE_VALUE_NUMBER;
            out->length = static_cast<float>(value);
            return XG_OK;
        }
        out->type = XG_STYLE_VALUE_LENGTH;
        out->length = toDp(static_cast<float>(value), unit, st);
        return XG_OK;
    }
    case kValueEnum: {
        out->type = XG_STYLE_VALUE_ENUM;
        return parseEnumLiteral(st, prop->id, &out->enumValue);
    }
    default:
        return parseFontLiteral(st, out);
    }
}

/// 解析一个简单选择段（类型/类/ID/伪类的组合）。
XgStatus parseCompound(ParseState& st, StyleSelectorPart* part, uint8_t combinator) {
    memset(part, 0, sizeof(*part));
    part->combinator = combinator;
    bool any = false;
    while (st.pos < st.bytes) {
        const char c = st.text[st.pos];
        if (c == '*') {
            st.pos++;
            any = true;
            continue;
        }
        if (c == '.') {
            st.pos++;
            char name[kNameLen];
            if (!readIdent(st, name, kNameLen)) {
                return XG_WIDGET_STYLE_INVALID;
            }
            if (part->classCount >= kMaxClasses) {
                failParse(st, "类名过多");
                return XG_WIDGET_STYLE_INVALID;
            }
            copyText(part->classes[part->classCount], kNameLen, name);
            part->classCount++;
            any = true;
            continue;
        }
        if (c == '#') {
            st.pos++;
            char name[kNameLen];
            if (!readIdent(st, name, kNameLen)) {
                return XG_WIDGET_STYLE_INVALID;
            }
            copyText(part->id, kNameLen, name);
            any = true;
            continue;
        }
        if (c == ':') {
            st.pos++;
            char name[24];
            if (!readIdent(st, name, static_cast<int32_t>(sizeof(name)))) {
                return XG_WIDGET_STYLE_INVALID;
            }
            const uint32_t bit = pseudoBit(name);
            if (bit == 0u) {
                failParse(st, "未知伪类");
                return XG_WIDGET_STYLE_INVALID;
            }
            part->pseudo |= bit;
            any = true;
            continue;
        }
        if (isIdentStart(c)) {
            char name[kTypeLen];
            if (!readIdent(st, name, kTypeLen)) {
                return XG_WIDGET_STYLE_INVALID;
            }
            copyText(part->type, kTypeLen, name);
            any = true;
            continue;
        }
        break;
    }
    if (!any) {
        failParse(st, "选择器段为空");
        return XG_WIDGET_STYLE_INVALID;
    }
    return XG_OK;
}

/// 解析整个选择器（简单选择序列 + 组合符），并累计特异度。
XgStatus parseSelector(ParseState& st, StyleSelector* sel) {
    st.scratch.clear();
    sel->partCount = 0;
    sel->specId = 0;
    sel->specClass = 0;
    sel->specType = 0;
    sel->parts = nullptr;
    uint8_t pending = kCombNone;
    while (true) {
        skipTrivia(st);
        if (st.pos >= st.bytes) {
            failParse(st, "选择器缺少声明块");
            return XG_WIDGET_STYLE_INVALID;
        }
        const char c = st.text[st.pos];
        if (c == '{') {
            break;
        }
        if (c == '>' || c == '+' || c == '~') {
            if (st.scratch.empty()) {
                failParse(st, "组合符前缺少选择序列");
                return XG_WIDGET_STYLE_INVALID;
            }
            pending = (c == '>') ? kCombChild
                                 : ((c == '+') ? kCombNextSibling : kCombLaterSibling);
            st.pos++;
            continue;
        }
        if (static_cast<int32_t>(st.scratch.size()) >= st.limits.depth) {
            failParse(st, "选择器深度超限");
            return XG_RANGE;
        }
        StyleSelectorPart part;
        const XgStatus stt = parseCompound(st, &part, pending);
        if (stt != XG_OK) {
            return stt;
        }
        if (part.id[0] != '\0') {
            sel->specId++;
        }
        sel->specClass += static_cast<uint32_t>(part.classCount);
        if (part.pseudo != 0u) {
            sel->specClass++;
        }
        if (part.type[0] != '\0') {
            sel->specType++;
        }
        st.scratch.push_back(part);
        pending = kCombDescendant;
    }
    sel->partCount = static_cast<int32_t>(st.scratch.size());
    if (sel->partCount <= 0) {
        failParse(st, "选择器为空");
        return XG_WIDGET_STYLE_INVALID;
    }
    if (sel->partCount > st.maxDepth) {
        st.maxDepth = sel->partCount;
    }
    return XG_OK;
}

/// 解析一条声明（`属性: 值[!important];`）。
XgStatus parseDeclaration(ParseState& st, StyleDecl* decl) {
    memset(decl, 0, sizeof(*decl));
    char name[32];
    if (!readIdent(st, name, static_cast<int32_t>(sizeof(name)))) {
        return XG_WIDGET_STYLE_INVALID;
    }
    const PropDef* prop = findProp(name);
    if (prop == nullptr) {
        failParse(st, "未知样式属性");
        return XG_WIDGET_STYLE_INVALID;
    }
    decl->prop = prop->id;
    skipTrivia(st);
    if (st.pos >= st.bytes || st.text[st.pos] != ':') {
        failParse(st, "属性缺少冒号");
        return XG_WIDGET_STYLE_INVALID;
    }
    st.pos++;
    XgStyleValue value;
    char varRef[kNameLen];
    const XgStatus stt = parseDeclValue(st, prop, &value, varRef);
    if (stt != XG_OK) {
        return stt;
    }
    decl->value = value;
    copyText(decl->varRef, kNameLen, varRef);
    skipTrivia(st);
    if (st.pos < st.bytes && st.text[st.pos] == '!') {
        st.pos++;
        char word[16];
        if (!readIdent(st, word, static_cast<int32_t>(sizeof(word)))) {
            return XG_WIDGET_STYLE_INVALID;
        }
        if (!equalText(word, "important")) {
            failParse(st, "未知修饰符");
            return XG_WIDGET_STYLE_INVALID;
        }
        decl->important = 1u;
        skipTrivia(st);
    }
    if (st.pos < st.bytes && st.text[st.pos] == ';') {
        st.pos++;
        return XG_OK;
    }
    if (st.pos < st.bytes && st.text[st.pos] == '}') {
        return XG_OK;  /* 末条声明允许省略分号 */
    }
    failParse(st, "声明缺少分号");
    return XG_WIDGET_STYLE_INVALID;
}

/// 规则内容指纹（选择器 + 声明）。
uint64_t hashRule(const StyleSelector& sel, const StyleDecl* decls, int32_t declCount) {
    uint64_t h = hashInit();
    h = hashBytes(h, &sel.partCount, sizeof(sel.partCount));
    h = hashBytes(h, &sel.specId, sizeof(sel.specId));
    h = hashBytes(h, &sel.specClass, sizeof(sel.specClass));
    h = hashBytes(h, &sel.specType, sizeof(sel.specType));
    for (int32_t i = 0; i < sel.partCount && sel.parts != nullptr; ++i) {
        const StyleSelectorPart& part = sel.parts[i];
        h = hashBytes(h, &part.combinator, sizeof(part.combinator));
        h = hashBytes(h, &part.classCount, sizeof(part.classCount));
        h = hashBytes(h, &part.pseudo, sizeof(part.pseudo));
        h = hashBytes(h, part.type, sizeof(part.type));
        h = hashBytes(h, part.id, sizeof(part.id));
        for (int32_t c = 0; c < part.classCount; ++c) {
            h = hashBytes(h, part.classes[c], sizeof(part.classes[c]));
        }
    }
    for (int32_t i = 0; i < declCount; ++i) {
        h = hashBytes(h, &decls[i].prop, sizeof(decls[i].prop));
        h = hashBytes(h, &decls[i].value, sizeof(decls[i].value));
        h = hashBytes(h, decls[i].varRef, sizeof(decls[i].varRef));
        h = hashBytes(h, &decls[i].important, sizeof(decls[i].important));
    }
    return h;
}

/// 解析时限检查（12 篇 §2.3 的时长闸门）。
bool overTime(const ParseState& st) {
    const int64_t elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - st.start)
                                .count();
    return elapsed >= static_cast<int64_t>(st.limits.millis);
}

/// 样式表主解析循环（两遍共用；`st.out == nullptr` 时只校验与计数）。
XgStatus parseSheetText(ParseState& st) {
    while (true) {
        skipTrivia(st);
        if (st.pos >= st.bytes) {
            break;
        }
        if (overTime(st)) {
            failParse(st, "解析时长超限");
            return XG_RANGE;
        }
        StyleSelector sel;
        XgStatus stt = parseSelector(st, &sel);
        if (stt != XG_OK) {
            return stt;
        }
        skipTrivia(st);
        if (st.pos >= st.bytes || st.text[st.pos] != '{') {
            failParse(st, "选择器缺少声明块起始");
            return XG_WIDGET_STYLE_INVALID;
        }
        st.pos++;
        const int32_t declStart = st.declCount;
        while (true) {
            skipTrivia(st);
            if (st.pos >= st.bytes) {
                failParse(st, "声明块未闭合");
                return XG_WIDGET_STYLE_INVALID;
            }
            if (st.text[st.pos] == '}') {
                st.pos++;
                break;
            }
            if (st.ruleCount + st.declCount >= st.limits.nodes) {
                failParse(st, "节点数超限");
                return XG_RANGE;
            }
            StyleDecl decl;
            stt = parseDeclaration(st, &decl);
            if (stt != XG_OK) {
                return stt;
            }
            if (st.out != nullptr) {
                st.out->decls[static_cast<size_t>(st.declIndex)] = decl;
            }
            st.declIndex++;
            st.declCount++;
        }
        const int32_t declCount = st.declCount - declStart;
        if (st.ruleCount >= st.limits.nodes) {
            failParse(st, "规则数超限");
            return XG_RANGE;
        }
        if (st.out != nullptr) {
            StyleRule& rule = st.out->rules[static_cast<size_t>(st.ruleIndex)];
            rule = StyleRule{};
            rule.order = static_cast<uint32_t>(st.ruleIndex);
            rule.declStart = declStart;
            rule.declCount = declCount;
            rule.selector = sel;
            if (sel.partCount > 0) {
                const size_t bytes =
                    sizeof(StyleSelectorPart) * static_cast<size_t>(sel.partCount);
                void* mem = nullptr;
                const XgStatus sta = XgArena_Alloc(st.out->arena, bytes, &mem);
                if (sta != XG_OK) {
                    failParse(st, "Arena 配额不足");
                    return sta;
                }
                rule.selector.parts = static_cast<StyleSelectorPart*>(mem);
                memcpy(rule.selector.parts, st.scratch.data(), bytes);
            }
            /* 记录规则引用的变量（供"变量改值只重编译引用它的控件"用） */
            for (int32_t d = 0; d < declCount; ++d) {
                const char* ref = st.out->decls[static_cast<size_t>(declStart + d)].varRef;
                if (ref[0] == '\0') {
                    continue;
                }
                bool known = false;
                for (int32_t v = 0; v < rule.varRefCount; ++v) {
                    if (equalTextExact(rule.varRefs[v], ref)) {
                        known = true;
                        break;
                    }
                }
                if (!known && rule.varRefCount < kMaxVarRefs) {
                    copyText(rule.varRefs[rule.varRefCount], kNameLen, ref);
                    rule.varRefCount++;
                }
            }
            rule.hash = hashRule(rule.selector,
                                 st.out->decls + static_cast<size_t>(declStart), declCount);
        }
        st.ruleIndex++;
        st.ruleCount++;
    }
    return XG_OK;
}

/// 把 Arena 里的解析产物**拷进引擎自有内存**。
///
/// **为什么必须有这一步**（缺陷根因）：解析产物按公共契约落在**调用方的 Arena**
/// 里，而引擎此后还要长期使用它（匹配、重编译、变量依赖）⇒ 若引擎一直持有指向
/// Arena 内存的指针，调用方先销毁 Arena（样式表句柄仍在用）时，引擎的变量依赖
/// 表就会指向**已释放内存**（ASan 实测 heap-use-after-free，栈：
/// widenVariableDependencyLocked ← invalidateVariableScopeLocked ←
/// XgTheme_SetVariable）。⇒ 引擎自持一份副本，此后**不再触碰调用方的 Arena**。
///
/// **拷贝后地址稳定性**：`parts` 一次定容 ⇒ `selector.parts` 重定位后始终有效。
///
/// @param[in]  src Arena 内的解析产物。
/// @param[out] dst 引擎自有副本。
void copySheetToEngine(const ParsedSheet* src, StyleSheetData* dst) {
    dst->priority = src->priority;
    dst->ruleCount = src->ruleCount;
    dst->declCount = src->declCount;
    dst->contentHash = src->contentHash;
    dst->epoch = src->epoch;
    dst->affinity = src->affinity;
    dst->installed = src->installed;
    /* ① 段总数先数出来 ⇒ 一次定容（否则 vector 扩容会让已重定位的指针失效） */
    size_t partTotal = 0u;
    for (int32_t i = 0; i < src->ruleCount; ++i) {
        const StyleRule& rule = src->rules[static_cast<size_t>(i)];
        if (rule.selector.partCount > 0 && rule.selector.parts != nullptr) {
            partTotal += static_cast<size_t>(rule.selector.partCount);
        }
    }
    dst->parts.resize(partTotal);
    dst->rules.resize(static_cast<size_t>(src->ruleCount));
    size_t cursor = 0u;  /* 段平铺的写游标（一次定容 ⇒ 地址稳定） */
    for (int32_t i = 0; i < src->ruleCount; ++i) {
        const StyleRule& rule = src->rules[static_cast<size_t>(i)];
        StyleRule& copy = dst->rules[static_cast<size_t>(i)];
        copy = rule;
        const int32_t partCount = rule.selector.partCount;
        if (partCount <= 0 || rule.selector.parts == nullptr) {
            copy.selector.parts = nullptr;
            copy.selector.partCount = 0;
            continue;
        }
        memcpy(dst->parts.data() + cursor, rule.selector.parts,
               sizeof(StyleSelectorPart) * static_cast<size_t>(partCount));
        copy.selector.parts = dst->parts.data() + cursor;
        cursor += static_cast<size_t>(partCount);
    }
    if (src->declCount > 0 && src->decls != nullptr) {
        dst->decls.assign(src->decls, src->decls + src->declCount);
    }
}

/* ───────────────────────────────────────────────────────────────────────────
 * 样式表注册表（句柄 → 解析产物）
 * ------------------------------------------------------------------------ */
StyleSheetData* resolveSheetLocked(StyleEngine& eng, XgStyleSheet handle) {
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

XgStatus checkSheetAccess(StyleEngine& eng, XgStyleSheet handle, StyleSheetData** out) {
    StyleSheetData* data = resolveSheetLocked(eng, handle);
    if (data == nullptr) {
        return XG_STALE_HANDLE;
    }
    if (data->affinity != XG_THREAD_INVALID && data->affinity != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    *out = data;
    return XG_OK;
}

/// 分配样式表槽位（世代号递增 ⇒ ABA 防护；耗尽则换槽而不回绕）。
///
/// @param[in,out] eng  引擎引用（调用方须已持锁）。
/// @param[in]     data 解析产物（**移入**槽位 ⇒ 引擎自有）。
/// @param[out]    out  样式表句柄。
/// @return XG_OK 成功。
XgStatus allocSheetSlot(StyleEngine& eng, StyleSheetData* data, XgStyleSheet* out) {
    uint32_t slot = 0;
    if (!eng.sheetFree.empty()) {
        slot = eng.sheetFree.back();
        eng.sheetFree.pop_back();
    } else {
        slot = static_cast<uint32_t>(eng.sheets.size());
        eng.sheets.push_back(SheetSlot{});
    }
    uint8_t gen = eng.sheets[slot].gen;
    if (gen == 0u) {
        gen = 1u;
    } else if (gen < 255u) {
        gen = static_cast<uint8_t>(gen + 1u);
    } else {
        /* 世代号用尽 ⇒ 换新槽（世代号从 1 重新开始）。
         * ⚠ push_back 之后必须**重新取引用**（deque 虽然不搬家，但引用规则要
         *   显式遵守：下面的 target 一律在 push 之后取）。 */
        eng.sheets.push_back(SheetSlot{});
        slot = static_cast<uint32_t>(eng.sheets.size() - 1u);
        gen = 1u;
    }
    SheetSlot& target = eng.sheets[slot];
    target.live = true;
    target.gen = gen;
    target.data = std::move(*data);
    *out = XgHandle_Make(slot, gen, kPartitionSheet);
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 绑定旁表
 * ------------------------------------------------------------------------ */
int32_t findBinding(StyleEngine& eng, XgHandle widget) {
    const auto it = eng.bindingIndex.find(widget);
    if (it == eng.bindingIndex.end()) {
        return -1;
    }
    return it->second;
}

/// 按下标取绑定（deque 的下标是无符号的 ⇒ 显式转换，避免符号转换告警）。
StyleBinding& bindingAt(StyleEngine& eng, int32_t index) {
    return eng.bindings.operator[](static_cast<size_t>(index));
}

int32_t parentBinding(StyleEngine& eng, int32_t index) {
    const XgHandle parent = bindingAt(eng, index).info.parent;
    if (XgHandle_IsNull(parent)) {
        return -1;
    }
    return findBinding(eng, parent);
}

/// 从父的子链上摘除一个绑定（父子链双向一致）。
void unlinkChild(StyleEngine& eng, int32_t index) {
    StyleBinding& node = bindingAt(eng, index);
    const int32_t prev = node.prevSibling;
    const int32_t next = node.nextSibling;
    if (prev >= 0) {
        bindingAt(eng, prev).nextSibling = next;
    }
    if (next >= 0) {
        bindingAt(eng, next).prevSibling = prev;
    }
    const int32_t parent = parentBinding(eng, index);
    if (parent >= 0) {
        StyleBinding& p = bindingAt(eng, parent);
        if (p.firstChild == index) {
            p.firstChild = next;
        }
        if (p.lastChild == index) {
            p.lastChild = prev;
        }
    }
    node.prevSibling = -1;
    node.nextSibling = -1;
}

/// 把绑定挂到父的子链尾（保持与控件树的追加顺序一致）。
void linkChild(StyleEngine& eng, int32_t index, int32_t parent) {
    if (parent < 0 || parent == index) {
        return;
    }
    StyleBinding& p = bindingAt(eng, parent);
    StyleBinding& node = bindingAt(eng, index);
    node.prevSibling = p.lastChild;
    node.nextSibling = -1;
    if (p.lastChild >= 0) {
        bindingAt(eng, p.lastChild).nextSibling = index;
    } else {
        p.firstChild = index;
    }
    p.lastChild = index;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 选择器匹配
 * ------------------------------------------------------------------------ */
bool matchPart(const StyleSelectorPart& part, const StyleWidgetInfo& info) {
    if (part.type[0] != '\0') {
        if (!equalText(part.type, kindName(info.kind))) {
            return false;
        }
    }
    if (part.id[0] != '\0' && !equalTextExact(part.id, info.id)) {
        return false;
    }
    for (int32_t i = 0; i < part.classCount; ++i) {
        bool found = false;
        for (int32_t c = 0; c < info.classCount; ++c) {
            if (equalTextExact(part.classes[i], info.classes[c])) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    if (part.pseudo != 0u && (info.state & part.pseudo) != part.pseudo) {
        return false;
    }
    return true;
}

/// 取第 cursor+1 个祖先（cursor = 0 即父）；不存在时返回 -1。
int32_t nthAncestor(StyleEngine& eng, int32_t node, int32_t cursor) {
    int32_t current = parentBinding(eng, node);
    for (int32_t i = 0; i < cursor && current >= 0; ++i) {
        current = parentBinding(eng, current);
    }
    return current;
}

/// 取第 cursor+1 个前兄（cursor = 0 即紧邻前兄）；不存在时返回 -1。
int32_t nthPrevSibling(StyleEngine& eng, int32_t node, int32_t cursor) {
    int32_t current = bindingAt(eng, node).prevSibling;
    for (int32_t i = 0; i < cursor && current >= 0; ++i) {
        current = bindingAt(eng, current).prevSibling;
    }
    return current;
}

/// 按组合符取候选节点（回溯枚举器）。
int32_t candidateNode(StyleEngine& eng, uint8_t combinator, int32_t node, int32_t cursor) {
    switch (combinator) {
    case kCombChild:
        return cursor == 0 ? parentBinding(eng, node) : -1;
    case kCombDescendant:
        return nthAncestor(eng, node, cursor);
    case kCombNextSibling:
        return cursor == 0 ? bindingAt(eng, node).prevSibling : -1;
    case kCombLaterSibling:
        return nthPrevSibling(eng, node, cursor);
    default:
        return -1;
    }
}

/// 选择器匹配（显式帧栈回溯；禁递归）。
bool matchSelector(StyleEngine& eng, const StyleSelector& sel, int32_t node) {
    if (sel.partCount <= 0 || sel.parts == nullptr) {
        return false;
    }
    /* 最右段必须先与控件自身匹配（它是整条选择器的锚点） */
    if (!matchPart(sel.parts[sel.partCount - 1], bindingAt(eng, node).info)) {
        return false;
    }
    if (sel.partCount == 1) {
        return true;
    }
    struct Frame {
        int32_t part;
        int32_t node;
        int32_t cursor;
    };
    Frame stack[kMaxParts];
    int32_t top = 0;
    stack[0].part = sel.partCount - 1;
    stack[0].node = node;
    stack[0].cursor = 0;
    while (top >= 0) {
        Frame& frame = stack[top];
        if (frame.part <= 0) {
            /* 最左段已在入栈时与候选节点比对过 ⇒ 整条选择器命中 */
            return true;
        }
        const uint8_t combinator = sel.parts[frame.part].combinator;
        bool pushed = false;
        while (true) {
            const int32_t cand = candidateNode(eng, combinator, frame.node, frame.cursor);
            if (cand < 0) {
                break;
            }
            frame.cursor++;
            if (matchPart(sel.parts[frame.part - 1], bindingAt(eng, cand).info)) {
                stack[top + 1].part = frame.part - 1;
                stack[top + 1].node = cand;
                stack[top + 1].cursor = 0;
                top++;
                pushed = true;
                break;
            }
        }
        if (!pushed) {
            top--;
        }
    }
    return false;
}

bool ruleMatches(StyleEngine& eng, const StyleRule& rule, int32_t node) {
    return matchSelector(eng, rule.selector, node);
}

/* ───────────────────────────────────────────────────────────────────────────
 * 级联求值
 * ------------------------------------------------------------------------ */
struct Cascade {
    bool         set[XG_STYLE_PROP_COUNT];
    XgStyleValue value[XG_STYLE_PROP_COUNT];
    bool         important[XG_STYLE_PROP_COUNT];
    int32_t      priority[XG_STYLE_PROP_COUNT];
    uint32_t     specId[XG_STYLE_PROP_COUNT];
    uint32_t     specClass[XG_STYLE_PROP_COUNT];
    uint32_t     specType[XG_STYLE_PROP_COUNT];
    uint32_t     order[XG_STYLE_PROP_COUNT];
    uint64_t     ruleHash[XG_STYLE_PROP_COUNT];
    char         varName[XG_STYLE_PROP_COUNT][kNameLen];
};

/// 候选声明是否胜过当前胜者（important > 来源层 > 特异度 > 源码序）。
///
/// **为什么 important 排在来源层之前**：`!important` 的语义是"这条必须赢"，
/// 若把它排在来源层之后，应用样式表里的普通声明会永久压过用户样式表里的
/// important 声明，important 就失去意义了。代价是与 CSS 的"important 反转来源
/// 序"不同——已列入报告的契约问题。
bool declBeats(const Cascade& cur, XgStylePropId prop, bool important, int32_t priority,
               const StyleSelector& sel, uint32_t order) {
    const int32_t index = static_cast<int32_t>(prop);
    if (!cur.set[index]) {
        return true;
    }
    if (important != cur.important[index]) {
        return important;
    }
    if (priority != cur.priority[index]) {
        return priority > cur.priority[index];
    }
    if (sel.specId != cur.specId[index]) {
        return sel.specId > cur.specId[index];
    }
    if (sel.specClass != cur.specClass[index]) {
        return sel.specClass > cur.specClass[index];
    }
    if (sel.specType != cur.specType[index]) {
        return sel.specType > cur.specType[index];
    }
    return order > cur.order[index];
}

/// 把声明的值解析成最终值（变量引用在编译期展开）。
bool resolveDeclValue(StyleEngine& eng, const StyleDecl& decl, XgStyleValue* out) {
    if (decl.varRef[0] == '\0') {
        *out = decl.value;
        return true;
    }
    XgStyleValue resolved;
    if (XgI_ThemeResolveVarLocked(eng, eng.activeTheme, decl.varRef, &resolved) != XG_OK) {
        eng.unresolvedVarCount++;
        return false;
    }
    if (resolved.type != decl.value.type) {
        eng.unresolvedVarCount++;
        return false;
    }
    *out = resolved;
    return true;
}

/// 级联来源（一张样式表 + 其来源层优先级）。
struct CascadeSource {
    StyleSheetData* data;
    int32_t         priority;
};

/// 构造当前生效链（应用 > 用户 > 主题）。
int32_t chainSources(StyleEngine& eng, CascadeSource* out, int32_t max) {
    int32_t count = 0;
    for (int32_t level = 0; level < kLevelCount && count < max; ++level) {
        StyleSheetData* data = resolveSheetLocked(eng, eng.installed[level]);
        if (data == nullptr) {
            continue;
        }
        out[count].data = data;
        /* ⚠ **层位优先级**，不是表自身的**解析期优先级**：主题层的表是宿主用
         *   `XgStyleSheet_Parse` 解析的（解析期优先级 = 0 = 独立表），若沿用解析期
         *   优先级，主题层的规则在级联里等于"控件默认"级 ⇒ ① 主题失效路径的
         *   "命中了主题层规则"判据（优先级 == 80）**恒不成立**；② 主题层换表时
         *   按表变更失效找不到候选（旧规则删不掉 ⇒ 产物残留旧值）。
         *   ⇒ 生效链上的优先级一律取**层位**（应用 100 > 用户 90 > 主题 80，
         *   见公共头 `XGUI/Widget/Style.h` 的优先级链契约）。 */
        out[count].priority = levelPriority(level);
        count++;
    }
    return count;
}

/// 求值一个节点的级联结果。
void evaluateNode(StyleEngine& eng, const CascadeSource* sources, int32_t sourceCount,
                  int32_t node, Cascade* out, std::vector<MatchedRule>* matched) {
    for (int32_t s = 0; s < sourceCount; ++s) {
        StyleSheetData* data = sources[s].data;
        if (data == nullptr) {
            continue;
        }
        const int32_t priority = sources[s].priority;
        for (int32_t r = 0; r < data->ruleCount; ++r) {
            const StyleRule& rule = data->rules[static_cast<size_t>(r)];
            if (!ruleMatches(eng, rule, node)) {
                continue;
            }
            if (matched != nullptr) {
                MatchedRule edge;
                edge.hash = rule.hash;
                edge.priority = priority;
                edge.order = rule.order;
                matched->push_back(edge);
            }
            for (int32_t d = 0; d < rule.declCount; ++d) {
                const StyleDecl& decl = data->decls[static_cast<size_t>(rule.declStart + d)];
                XgStyleValue value;
                if (!resolveDeclValue(eng, decl, &value)) {
                    continue;
                }
                const int32_t index = static_cast<int32_t>(decl.prop);
                if (index <= 0 || index >= XG_STYLE_PROP_COUNT) {
                    continue;
                }
                /* ⚠ **背景色简写展开**（CSS 语义）：`background` 是
                 *   `background-color` 的**简写** ⇒ 两者写的是**同一个**逻辑属性。
                 *   两个 id（2 / 3）都已在公共头冻结（枚举即 ABI）⇒ 都得留着；
                 *   但"各写各的"正是死属性的根因：`background` 落到 id2，而**所有**
                 *   默认绘制器读的是 id3 ⇒ 写 `background:` 的值永远到不了画刷。
                 *   ⇒ 两条声明都写 id2 与 id3 两个槽，且**值与级联元数据完全相同**
                 *   ⇒ 两个槽永远同值 ⇒ 简写与长写**不可能**互相覆盖成两个不同的
                 *   属性；绘制器读 id3 一定拿得到简写的值。
                 *   其余属性只有一个槽（原路径不变）。 */
                int32_t slots[2];
                int32_t slotCount = 1;
                slots[0] = index;
                if (index == static_cast<int32_t>(XG_STYLE_PROP_BACKGROUND) ||
                    index == static_cast<int32_t>(XG_STYLE_PROP_BACKGROUND_COLOR)) {
                    slots[1] = (index == static_cast<int32_t>(XG_STYLE_PROP_BACKGROUND))
                                   ? static_cast<int32_t>(XG_STYLE_PROP_BACKGROUND_COLOR)
                                   : static_cast<int32_t>(XG_STYLE_PROP_BACKGROUND);
                    slotCount = 2;
                }
                for (int32_t k = 0; k < slotCount; ++k) {
                    const int32_t slot = slots[k];
                    if (!declBeats(*out, static_cast<XgStylePropId>(slot), decl.important != 0u,
                                   priority, rule.selector, rule.order)) {
                        continue;
                    }
                    out->set[slot] = true;
                    out->value[slot] = value;
                    out->important[slot] = decl.important != 0u;
                    out->priority[slot] = priority;
                    out->specId[slot] = rule.selector.specId;
                    out->specClass[slot] = rule.selector.specClass;
                    out->specType[slot] = rule.selector.specType;
                    out->order[slot] = rule.order;
                    out->ruleHash[slot] = rule.hash;
                    copyText(out->varName[slot], kNameLen, decl.varRef);
                }
            }
        }
    }
}

/// 属性表值指纹（与逐字段比较等价：哈希同样的字段）。
uint64_t hashTable(const CompiledTable& table) {
    uint64_t h = hashInit();
    h = hashBytes(h, &table.count, sizeof(table.count));
    for (int32_t i = 0; i < table.count; ++i) {
        h = hashBytes(h, &table.entries[i].prop, sizeof(table.entries[i].prop));
        h = hashBytes(h, &table.entries[i].value, sizeof(table.entries[i].value));
    }
    return h;
}

/// 命中规则集指纹。
uint64_t hashMatched(const std::vector<MatchedRule>& matched) {
    uint64_t h = hashInit();
    const size_t count = matched.size();
    h = hashBytes(h, &count, sizeof(count));
    for (size_t i = 0; i < count; ++i) {
        h = hashBytes(h, &matched[i].hash, sizeof(matched[i].hash));
        h = hashBytes(h, &matched[i].priority, sizeof(matched[i].priority));
        h = hashBytes(h, &matched[i].order, sizeof(matched[i].order));
    }
    return h;
}

/// 编译输入指纹 = 命中规则集 + **引用到的变量及其当前值**。
///
/// **为什么必须把变量值算进指纹**：属性表是（命中规则集, 变量取值）的纯函数；
/// 若指纹只覆盖规则集，变量改值时指纹不变 ⇒ 被判为"未变化"而跳过重编译 ⇒
/// 漏掉失效（09 篇 §5.4 要求指纹变化即重编译，宁可保守不可漏）。
uint64_t hashInputs(StyleEngine& eng, const std::vector<MatchedRule>& matched,
                    const std::vector<std::string>& varUsed) {
    uint64_t h = hashMatched(matched);
    const size_t count = varUsed.size();
    h = hashBytes(h, &count, sizeof(count));
    for (size_t i = 0; i < count; ++i) {
        const std::string& name = varUsed[i];
        h = hashBytes(h, name.data(), name.size());
        XgStyleValue value;
        if (XgI_ThemeResolveVarLocked(eng, eng.activeTheme, name.c_str(), &value) == XG_OK) {
            h = hashBytes(h, &value, sizeof(value));
        }
    }
    return h;
}

/// 编译一个节点：沿祖先链累积可继承属性，再叠加自身规则（09 篇 §5.3）。
void compileNode(StyleEngine& eng, const CascadeSource* sources, int32_t sourceCount,
                 int32_t node, CompiledTable* out) {
    Cascade own;
    memset(&own, 0, sizeof(own));
    out->matched.clear();
    out->varUsed.clear();

    /* 祖先链（自顶向下）：可继承属性沿链累积并烘焙进本控件的属性表 */
    int32_t chain[kMaxChain];
    int32_t chainLen = 0;
    chain[chainLen++] = node;
    int32_t cursor = parentBinding(eng, node);
    while (cursor >= 0 && chainLen < kMaxChain) {
        chain[chainLen++] = cursor;
        cursor = parentBinding(eng, cursor);
    }
    Cascade inherited;
    memset(&inherited, 0, sizeof(inherited));
    for (int32_t i = chainLen - 1; i >= 1; --i) {
        Cascade step;
        memset(&step, 0, sizeof(step));
        evaluateNode(eng, sources, sourceCount, chain[i], &step, nullptr);
        for (int32_t p = 1; p < XG_STYLE_PROP_COUNT; ++p) {
            if (!step.set[p] || !isInheritableProp(static_cast<XgStylePropId>(p))) {
                continue;
            }
            inherited.set[p] = true;
            inherited.value[p] = step.value[p];
            copyText(inherited.varName[p], kNameLen, step.varName[p]);
        }
    }

    evaluateNode(eng, sources, sourceCount, node, &own, &out->matched);

    out->count = 0;
    for (int32_t p = 1; p < XG_STYLE_PROP_COUNT; ++p) {
        const bool hasOwn = own.set[p];
        const bool hasInherited = inherited.set[p];
        if (!hasOwn && !hasInherited) {
            continue;
        }
        XgStyleEntry& entry = out->entries[out->count];
        entry.prop = static_cast<XgStylePropId>(p);
        entry.value = hasOwn ? own.value[p] : inherited.value[p];
        out->count++;
        const char* varName = hasOwn ? own.varName[p] : inherited.varName[p];
        if (varName[0] != '\0') {
            /* 依赖集合按**集合**语义记：同一变量被多个属性引用只记一次
             * （背景色简写展开 ⇒ id2 与 id3 引用的是同一个变量）。 */
            bool known = false;
            for (size_t v = 0; v < out->varUsed.size() && !known; ++v) {
                known = (out->varUsed[v] == varName);
            }
            if (!known) {
                out->varUsed.push_back(std::string(varName));
            }
        }
    }
}

/* ───────────────────────────────────────────────────────────────────────────
 * 增量失效
 * ------------------------------------------------------------------------ */
/// 比对两张属性表，产出几何类/外观类差异标记。
///
/// @param[out] geom    true = 有几何类属性变化。
/// @param[out] visual  true = 有外观类属性变化。
/// @param[out] inherit true = 有**可继承属性**的有效值变化（⇒ 后代继承到的值变了）。
void diffTables(const CompiledTable& oldTable, const CompiledTable& newTable, bool* geom,
                bool* visual, bool* inherit) {
    int32_t i = 0;
    int32_t j = 0;
    while (i < oldTable.count || j < newTable.count) {
        XgStylePropId prop = XG_STYLE_PROP_NONE;
        bool removed = false;
        bool added = false;
        if (j >= newTable.count) {
            prop = oldTable.entries[i].prop;
            removed = true;
        } else if (i >= oldTable.count) {
            prop = newTable.entries[j].prop;
            added = true;
        } else if (oldTable.entries[i].prop < newTable.entries[j].prop) {
            prop = oldTable.entries[i].prop;
            removed = true;
        } else if (newTable.entries[j].prop < oldTable.entries[i].prop) {
            prop = newTable.entries[j].prop;
            added = true;
        } else {
            prop = oldTable.entries[i].prop;
        }
        bool changed = removed || added;
        if (!changed) {
            const XgStyleValue& a = oldTable.entries[i].value;
            const XgStyleValue& b = newTable.entries[j].value;
            changed = a.type != b.type || a.length != b.length || a.fontSize != b.fontSize ||
                      a.enumValue != b.enumValue || a.color.r != b.color.r ||
                      a.color.g != b.color.g || a.color.b != b.color.b ||
                      a.color.a != b.color.a || memcmp(a.fontFamily, b.fontFamily,
                                                      sizeof(a.fontFamily)) != 0;
        }
        if (changed) {
            if (isGeometryProp(prop)) {
                *geom = true;
            } else {
                *visual = true;
            }
            if (isInheritableProp(prop)) {
                /* 可继承属性的有效值变了 ⇒ 后代继承到的值也变了 */
                *inherit = true;
            }
        }
        if (removed) {
            i++;
        } else if (added) {
            j++;
        } else {
            i++;
            j++;
        }
    }
}

/// 重编译一个绑定并比对差异（增量失效的核心动作）。
///
/// @param[in,out] eng   引擎引用（调用方必须已持有引擎锁）。
/// @param[in]     index 绑定下标。
/// @param[in]     force true = **无视**"指纹一致则跳过"的短路。
/// @param[out]    inheritChanged true = 本绑定的**可继承属性**有效值变了
///                              （⇒ 后代继承到的值变了，后代必须跟着重编）。
/// @return true 表示本次真的替换了编译产物（属性表变了）。
/// @note **force 的必要性**：指纹只覆盖"自己的命中规则集 + 引用到的变量"，
///   **不含祖先的规则集**；而可继承属性是沿祖先链烘焙进本控件的属性表的
///   ⇒ 祖先的状态变化改写了继承值时，指纹**不会**变 ⇒ 靠指纹短路会漏失效。
bool recompileBinding(StyleEngine& eng, int32_t index, bool force = false,
                      bool* inheritChanged = nullptr) {
    StyleBinding& binding = bindingAt(eng, index);
    CascadeSource sources[kLevelCount];
    const int32_t sourceCount = chainSources(eng, sources, kLevelCount);
    CompiledTable fresh;
    compileNode(eng, sources, sourceCount, index, &fresh);
    const uint64_t ruleFingerprint = hashInputs(eng, fresh.matched, fresh.varUsed);
    if (!force && ruleFingerprint == binding.ruleFingerprint) {
        /* 命中规则集未变 ⇒ 属性表必不变（纯函数性质）⇒ 跳过重编译 */
        eng.stats.skippedCount++;
        if (inheritChanged != nullptr) {
            *inheritChanged = false;
        }
        return false;
    }
    bool geom = false;
    bool visual = false;
    bool inherit = false;
    diffTables(binding.compiled, fresh, &geom, &visual, &inherit);
    binding.compiled = std::move(fresh);
    /* ⚠ **产物被替换 ⇒ 代次 +1**（缓存失效的权威判据）：控件层（面板内容区
     *   缓存）拿"代次"判断缓存要不要失效 ⇒ 凡是产物变过的地方都必须 +1，
     *   否则控件层会拿着过期的属性值画图（渲染出过期内容区）。
     *   本函数与 `XgI_StyleBindWidget` 是**唯二**替换产物的地方。 */
    binding.tableGeneration++;
    binding.ruleFingerprint = ruleFingerprint;
    binding.valueFingerprint = hashTable(binding.compiled);
    if (geom) {
        binding.dirtyGeom = true;
        eng.stats.invalidGeomCount++;
    }
    if (visual) {
        binding.dirtyVisual = true;
        eng.stats.invalidVisualCount++;
    }
    if (force && !geom && !visual) {
        /* 强制重算但属性表逐字段相同 ⇒ 与"跳过"同义（不计重编译） */
        eng.stats.skippedCount++;
        if (inheritChanged != nullptr) {
            *inheritChanged = false;
        }
        return false;
    }
    eng.stats.recompileCount++;
    if (inheritChanged != nullptr) {
        *inheritChanged = inherit;
    }
    return true;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 交互状态版本失效（A-048：兄弟模块失效通知协议）
 * ------------------------------------------------------------------------
 *
 *  **为什么是"版本号"而不是"回调"**：交互状态写入发生在**持交互注册表锁**的
 *  原语 `applyBit()` 里；若在那里回调样式引擎，就形成「交互锁 → 样式锁」，
 *  而样式编译路径要**回访交互**（读状态掩码）⇒ 形成「样式锁 → 交互锁」
 *  ⇒ **锁序反转 ⇒ 死锁**。跨模块的失效通知不是"顺手加一行回调"。
 *
 *  **采用的协议（零回调 ⇒ 零锁序环）**：
 *      ① 交互层：状态位**真的**变了 ⇒ 该控件的状态版本号 +1（`applyBit` 内，
 *         已在锁内 ⇒ 原子）；
 *      ② 样式层：绑定记下"编译时看到的版本号"；
 *      ③ 样式层读编译产物时：当前版本 ≠ 编译时版本 ⇒ 该绑定作废 ⇒ 重编译。
 *  ⇒ 锁序恒为「样式锁 → 交互锁」（**只读**），而**交互层从不取样式锁**
 *    ⇒ 无环。
 * ------------------------------------------------------------------------ */

/// 刷新一个绑定的交互状态快照（校版本号 ⇒ 刷新喂入的状态掩码）。
///
/// @param[in,out] eng   引擎引用（调用方必须已持有引擎锁）。
/// @param[in]     index 绑定下标。
/// @return true 表示该绑定的交互状态自上次编译以来**真的**变了。
/// @note **锁序**：本函数取交互注册表锁（**只读**）⇒ 样式锁 → 交互锁；
///       交互层**从不**取样式锁 ⇒ 无锁序环。
bool refreshStateSnapshot(StyleEngine& eng, int32_t index) {
    StyleBinding& binding = bindingAt(eng, index);
    uint32_t version = 0u;
    const uint32_t bits = xgui::widget::InteractionStateSnapshot(binding.widget, &version);
    if (version == binding.stateVersion) {
        return false;
    }
    binding.info.state = bits;
    binding.stateVersion = version;
    return true;
}

/// 收集一个绑定的子绑定下标（显式栈；禁递归 —— 树深由用户数据决定）。
///
/// @param[in]     eng   引擎引用（调用方必须已持有引擎锁）。
/// @param[in]     index 绑定下标。
/// @param[out]    out   子绑定下标序列（追加）。
void collectChildren(StyleEngine& eng, int32_t index, std::vector<int32_t>* out) {
    int32_t child = bindingAt(eng, index).firstChild;
    while (child >= 0) {
        out->push_back(child);
        child = bindingAt(eng, child).nextSibling;
    }
}

/// 交互状态版本失效检查：版本变了 ⇒ 刷新状态快照 ⇒ 该绑定作废 ⇒ 重编译。
///
/// @param[in,out] eng   引擎引用（调用方必须已持有引擎锁）。
/// @param[in]     index 绑定下标。
/// @return true 表示检测到交互状态变化并做了处理（可能重编译）。
/// @note **后代传播**：可继承属性是沿祖先链**烘焙**进子控件属性表的 ⇒ 祖先的
///       状态变化改写了继承值时，后代的属性表也过期了。但后代的指纹**不含**
///       祖先的规则集 ⇒ 靠指纹短路会漏失效 ⇒ 必须**强制**重编。
bool refreshStateLocked(StyleEngine& eng, int32_t index) {
    if (index < 0 || !bindingAt(eng, index).live) {
        return false;
    }
    if (!refreshStateSnapshot(eng, index)) {
        /* 版本未变 ⇒ 编译产物仍然新鲜 ⇒ **不重编**（失效判定不是恒真） */
        return false;
    }
    /* 本节点：交互状态真变了 ⇒ 命中规则集可能变了 ⇒ 重编译 */
    bool inheritChanged = false;
    (void)recompileBinding(eng, index, false, &inheritChanged);
    if (!inheritChanged) {
        /* 本节点的可继承属性没变 ⇒ 后代继承到的值没变 ⇒ 后代不必重编 */
        return true;
    }
    /* 后代：祖先的可继承值被改写 ⇒ 强制重编（显式栈遍历；禁递归） */
    std::vector<int32_t> queue;
    std::vector<uint8_t> inherited;
    std::vector<int32_t> children;
    collectChildren(eng, index, &children);
    for (size_t c = 0; c < children.size(); ++c) {
        queue.push_back(children[c]);
        inherited.push_back(1u);
    }
    for (size_t i = 0; i < queue.size(); ++i) {
        const int32_t node = queue[i];
        bool nodeInheritChanged = false;
        if (inherited[i] != 0u) {
            /* 自己的交互状态也要先刷新（否则用旧掩码重算 ⇒ 值错） */
            (void)refreshStateSnapshot(eng, node);
            (void)recompileBinding(eng, node, true, &nodeInheritChanged);
        }
        std::vector<int32_t> kids;
        collectChildren(eng, node, &kids);
        for (size_t c = 0; c < kids.size(); ++c) {
            queue.push_back(kids[c]);
            inherited.push_back(nodeInheritChanged ? 1u : 0u);
        }
    }
    return true;
}

/// 样式表替换后的增量失效：只有"命中了变化规则"或"新规则开始命中"的绑定被重编译。
///
/// **这就是"失效范围 = 实际受影响的控件"的实现**：其余绑定既不重编译也不
/// 被标脏，编译产物原样保留——没有全量清空（09 篇 §5.5）。
void invalidateBySheetChange(StyleEngine& eng, StyleSheetData* oldData, StyleSheetData* newData,
                             int32_t level) {
    if (oldData == nullptr && newData == nullptr) {
        return;
    }
    const int32_t priority = levelPriority(level);
    std::vector<uint64_t> oldHashes;
    std::vector<uint64_t> newHashes;
    if (oldData != nullptr) {
        oldHashes.reserve(static_cast<size_t>(oldData->ruleCount));
        for (int32_t i = 0; i < oldData->ruleCount; ++i) {
            oldHashes.push_back(oldData->rules[static_cast<size_t>(i)].hash);
        }
    }
    if (newData != nullptr) {
        newHashes.reserve(static_cast<size_t>(newData->ruleCount));
        for (int32_t i = 0; i < newData->ruleCount; ++i) {
            newHashes.push_back(newData->rules[static_cast<size_t>(i)].hash);
        }
    }
    std::sort(oldHashes.begin(), oldHashes.end());
    std::sort(newHashes.begin(), newHashes.end());

    /* 变化 = 旧表有、新表没有（规则被改写或被删除） */
    std::vector<uint64_t> changed;
    for (size_t i = 0; i < oldHashes.size(); ++i) {
        if (!std::binary_search(newHashes.begin(), newHashes.end(), oldHashes[i])) {
            changed.push_back(oldHashes[i]);
        }
    }
    /* 新增 = 新表有、旧表没有（规则被新增） */
    std::vector<const StyleRule*> added;
    if (newData != nullptr) {
        for (int32_t i = 0; i < newData->ruleCount; ++i) {
            if (!std::binary_search(oldHashes.begin(), oldHashes.end(), newData->rules[static_cast<size_t>(i)].hash)) {
                added.push_back(&newData->rules[static_cast<size_t>(i)]);
            }
        }
    }

    for (size_t i = 0; i < eng.bindings.size(); ++i) {
        StyleBinding& binding = bindingAt(eng, static_cast<int32_t>(i));
        if (!binding.live) {
            continue;
        }
        bool candidate = false;
        for (size_t m = 0; m < binding.compiled.matched.size() && !candidate; ++m) {
            const MatchedRule& edge = binding.compiled.matched[m];
            if (edge.priority != priority) {
                continue;
            }
            candidate = std::binary_search(changed.begin(), changed.end(), edge.hash);
        }
        if (!candidate) {
            for (size_t a = 0; a < added.size() && !candidate; ++a) {
                candidate = ruleMatches(eng, *added[a], static_cast<int32_t>(i));
            }
        }
        if (candidate) {
            recompileBinding(eng, static_cast<int32_t>(i));
        }
    }
}

/// 变量改值后的增量失效（只重编译引用了该变量的控件）。
void invalidateByVariable(StyleEngine& eng, const char* name) {
    for (size_t i = 0; i < eng.bindings.size(); ++i) {
        StyleBinding& binding = bindingAt(eng, static_cast<int32_t>(i));
        if (!binding.live) {
            continue;
        }
        bool candidate = false;
        for (size_t v = 0; v < binding.compiled.varUsed.size() && !candidate; ++v) {
            candidate = (binding.compiled.varUsed[v] == name);
        }
        if (candidate) {
            recompileBinding(eng, static_cast<int32_t>(i));
        }
    }
}

/// 主题变更后的增量失效（只重编译受主题影响的控件）。
void invalidateThemeScope(StyleEngine& eng) {
    for (size_t i = 0; i < eng.bindings.size(); ++i) {
        StyleBinding& binding = bindingAt(eng, static_cast<int32_t>(i));
        if (!binding.live) {
            continue;
        }
        /* 候选判据：① 生效值引用过变量（变量轴 ⇒ 主题模式一变就可能变）；
         * ② 命中过**主题层**的规则（样式表轴 ⇒ 主题包重载要重算）。
         * ⚠ ② 的优先级取**层位**优先级（`levelPriority(kLevelTheme)` = 80）：
         *   生效链记录的优先级已是层位优先级（`chainSources`）⇒ 主题层安装的
         *   表（宿主用 `XgStyleSheet_Parse` 解析 ⇒ 解析期优先级 0）也能被选中。 */
        bool candidate = !binding.compiled.varUsed.empty();
        for (size_t m = 0; m < binding.compiled.matched.size() && !candidate; ++m) {
            candidate = binding.compiled.matched[m].priority == kPriorityTheme;
        }
        if (candidate) {
            recompileBinding(eng, static_cast<int32_t>(i));
        }
    }
}

/* ───────────────────────────────────────────────────────────────────────────
 * 引擎
 * ------------------------------------------------------------------------ */
StyleEngine& engine() {
    static StyleEngine instance;
    return instance;
}

void initEngineDefaults(StyleEngine& eng) {
    eng.limits.depth = kLimitDepth;
    eng.limits.nodes = kLimitNodes;
    eng.limits.bytes = kLimitBytes;
    eng.limits.millis = kLimitMillis;
    eng.deviceScale = 1.0f;
    eng.fontScale = 1.0f;
}

} // namespace xgui_style

/* ═══════════════════════════════════════════════════════════════════════════
 * 内部接口（L7 私有）
 * ═══════════════════════════════════════════════════════════════════════════ */

namespace xgui_style {

XgStatus XgI_StyleBindWidget(XgHandle widget, const StyleWidgetInfo* info) {
    if (XgHandle_IsNull(widget) || info == nullptr) {
        return XG_BAD_PARAM;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    int32_t index = findBinding(eng, widget);
    if (index < 0) {
        StyleBinding fresh{};
        fresh.widget = widget;
        fresh.live = true;
        fresh.firstChild = -1;
        fresh.lastChild = -1;
        fresh.nextSibling = -1;
        fresh.prevSibling = -1;
        if (!eng.bindingFree.empty()) {
            /* **回收复用**：解绑的空槽位立即回池，本次绑定直接复用 ⇒ 绑定表不再
             * 单调增长。⚠ 为什么不是"从 deque 里 erase"：父子/兄弟链用的是**槽位
             * 下标**（firstChild/nextSibling…），erase 会让后面所有槽位下标错位
             * ⇒ 只能"墓碑 + 复用"（下标稳定 ⇒ O(1) 解绑、无需重建索引）。
             * ⚠ 为什么是**就地重置**而不是整体搬入：整体搬入会把 compiled 的两个
             *   向量（matched / varUsed）的容量一起丢掉 ⇒ 每次复用都要重新分配
             *   ⇒ 长跑时每轮都在 malloc/free ⇒ 堆碎片缓慢增长（RSS 曲线不平）。
             *   就地重置保留容量 ⇒ 重编译零分配。 */
            const int32_t slot = eng.bindingFree.back();
            eng.bindingFree.pop_back();
            StyleBinding& reused = bindingAt(eng, slot);
            reused.widget = widget;
            reused.live = true;
            reused.info = StyleWidgetInfo{};
            reused.firstChild = -1;
            reused.lastChild = -1;
            reused.nextSibling = -1;
            reused.prevSibling = -1;
            reused.compiled.count = 0;
            reused.compiled.matched.clear();
            reused.compiled.varUsed.clear();
            reused.ruleFingerprint = 0;
            reused.valueFingerprint = 0;
            reused.dirtyGeom = false;
            reused.dirtyVisual = false;
            reused.stateVersion = 0;
            index = slot;
        } else {
            eng.bindings.push_back(std::move(fresh));
            index = static_cast<int32_t>(eng.bindings.size()) - 1;
        }
        eng.bindingIndex[widget] = index;
    }
    StyleBinding& binding = bindingAt(eng, index);
    const XgHandle oldParent = binding.info.parent;
    binding.info = *info;
    binding.info.parent = info->parent;
    if (oldParent != info->parent) {
        unlinkChild(eng, index);
        const int32_t parent = parentBinding(eng, index);
        linkChild(eng, index, parent);
    } else if (binding.prevSibling < 0 && binding.nextSibling < 0) {
        const int32_t parent = parentBinding(eng, index);
        linkChild(eng, index, parent);
    }
    CascadeSource sources[kLevelCount];
    const int32_t sourceCount = chainSources(eng, sources, kLevelCount);
    compileNode(eng, sources, sourceCount, index, &binding.compiled);
    /* ⚠ **产物被替换 ⇒ 代次 +1**（与 `recompileBinding` 同口径）：本函数与
     *   `recompileBinding` 是唯二替换产物的地方 ⇒ 两处都 +1 ⇒ "代次没变"必然
     *   意味着"产物逐字段没变" ⇒ 控件层的缓存不会漏失效。 */
    binding.tableGeneration++;
    binding.ruleFingerprint = hashInputs(eng, binding.compiled.matched, binding.compiled.varUsed);
    binding.valueFingerprint = hashTable(binding.compiled);
    /* 记下"编译时看到的交互状态版本号"（A-048）：此后版本变了 ⇒ 产物过期 */
    uint32_t version = 0u;
    (void)xgui::widget::InteractionStateSnapshot(widget, &version);
    binding.stateVersion = version;
    eng.stats.compileCount++;
    return XG_OK;
}

XgStatus XgI_StyleUnbindWidget(XgHandle widget) {
    if (XgHandle_IsNull(widget)) {
        return XG_BAD_PARAM;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    const int32_t index = findBinding(eng, widget);
    if (index < 0) {
        return XG_OK;  /* 幂等 */
    }
    unlinkChild(eng, index);
    /* 子节点改挂到根（父没了 ⇒ 游离） */
    int32_t child = bindingAt(eng, index).firstChild;
    while (child >= 0) {
        const int32_t next = bindingAt(eng, child).nextSibling;
        bindingAt(eng, child).info.parent = XG_HANDLE_NULL;
        bindingAt(eng, child).prevSibling = -1;
        bindingAt(eng, child).nextSibling = -1;
        child = next;
    }
    bindingAt(eng, index).live = false;
    bindingAt(eng, index).firstChild = -1;
    bindingAt(eng, index).lastChild = -1;
    eng.bindingIndex.erase(widget);
    /* **回收**：空槽位回池（下次绑定直接复用）⇒ 绑定表不再单调增长。
     * ⚠ 槽位下标保持稳定（父子/兄弟链按下标寻址）⇒ 不能从 deque 里 erase。 */
    eng.bindingFree.push_back(index);
    return XG_OK;
}

/// 在编译产物里二分查找属性值（**调用方必须已持引擎锁** ⇒ 不能走公共的
/// `XgStyleTable_Get`：它自己会取引擎锁 ⇒ 重入非递归互斥量 ⇒ 死锁）。
///
/// @param[in]  table 编译产物。
/// @param[in]  prop  属性标识。
/// @param[out] out   属性值（命中时写）。
/// @return true = 命中。
bool findCompiledValue(const CompiledTable& table, XgStylePropId prop, XgStyleValue* out) {
    int32_t low = 0;
    int32_t high = table.count - 1;
    while (low <= high) {
        const int32_t mid = low + (high - low) / 2;
        const XgStylePropId current = table.entries[mid].prop;
        if (current == prop) {
            *out = table.entries[mid].value;
            return true;
        }
        if (current < prop) {
            low = mid + 1;
        } else {
            high = mid - 1;
        }
    }
    return false;
}

XgStatus XgI_StyleAskGeneration(XgHandle widget, uint64_t* generation) {
    if (generation == nullptr) {
        return XG_BAD_PARAM;
    }
    *generation = 0u;
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    const int32_t index = findBinding(eng, widget);
    if (index < 0) {
        return XG_OK;  /* 未登记 ⇒ 控件层回落 kind 默认值（代次恒为 0） */
    }
    /* 校交互状态版本（A-048）：版本变了 ⇒ 产物作废 ⇒ 重编译 ⇒ 代次随之 +1。 */
    (void)refreshStateLocked(eng, index);
    *generation = bindingAt(eng, index).tableGeneration;
    return XG_OK;
}

/// 写满"一个属性都没命中"的出参（`present` 全 false + `values` 全零）。
///
/// ⚠ **契约**（见 `StyleEngine.h` 的 `@param[out]` 约定）：本接口**必须**写满两个
///   出参——调用方的缓冲是**未初始化**的 ⇒ 少写一个位置 = 调用方读到未初始化内存。
///   "控件未在样式引擎登记"与"生效链无表"两条**早返回**路径同样适用（契约注释
///   ①② 已写明这两种情形一律 `present=false` ⇒ 调用方回落 kind 默认值）。
///
/// @param[out] values 属性值序列（逐位置写零值）。
/// @param[out] present 命中标记序列（逐位置写 false）。
/// @param[in]  count  属性个数。
static void writeAbsentProps(XgStyleValue* values, bool* present, int32_t count) {
    for (int32_t i = 0; i < count; ++i) {
        present[i] = false;
        values[i] = XgStyleValue{};
    }
}

XgStatus XgI_StyleAskProps(XgHandle widget, const XgStylePropId* props, int32_t count,
                            XgStyleValue* values, bool* present, uint64_t* generation) {
    if (props == nullptr || values == nullptr || present == nullptr || generation == nullptr ||
        count < 0) {
        return XG_BAD_PARAM;
    }
    *generation = 0u;
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    /* ① 生效链上第一张已装载的表（与控件层 `resolveStyle` 同口径）：
     *    **一张都没装载 ⇒ 一律回落 kind 默认值**（不看绑定产物）。 */
    XgStyleSheet sheet = XG_HANDLE_NULL;
    for (int32_t level = 0; level < kLevelCount; ++level) {
        if (eng.installed[level] != XG_HANDLE_NULL) {
            sheet = eng.installed[level];
            break;
        }
    }
    /* ② 控件未登记 ⇒ 无从匹配选择器 ⇒ 一律回落 kind 默认值。 */
    const int32_t index = findBinding(eng, widget);
    if (index < 0) {
        writeAbsentProps(values, present, count);  /* 早返回**也**要写满出参（契约） */
        return XG_OK;
    }
    /* ③ 读产物前先校交互状态版本（A-048）：版本变了 ⇒ 产物作废 ⇒ 重编译
     *    ⇒ 本次返回的**就是**新鲜的值与代次。 */
    (void)refreshStateLocked(eng, index);
    const StyleBinding& binding = bindingAt(eng, index);
    *generation = binding.tableGeneration;
    if (sheet == XG_HANDLE_NULL) {
        writeAbsentProps(values, present, count);  /* 早返回**也**要写满出参（契约） */
        return XG_OK;
    }
    /* ④ 逐属性二分查找（属性表按 prop 升序）。
     *    ⚠ **每个位置都必须写**（命中写值、未命中写零值）⇒ 调用方的缓冲
     *    不需要自己清零（少一次 3×64 字节的栈清零）。 */
    for (int32_t i = 0; i < count; ++i) {
        present[i] = findCompiledValue(binding.compiled, props[i], &values[i]);
        if (!present[i]) {
            values[i] = XgStyleValue{};
        }
    }
    eng.stats.lookupCount++;
    return XG_OK;
}

XgStatus XgI_StyleAskTable(XgHandle widget, XgStyleTable* out) {
    if (out == nullptr || XgHandle_IsNull(widget)) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **逐字段写，不做整结构体赋值**（`*out = XgStyleTable{}`）：公共结构体
     *   日后在**末尾追加字段**时，整结构体赋值会按**库侧** sizeof 写满调用方的
     *   缓冲区 ⇒ 按旧头编译的调用方被越界写。与 `XgStyleSheet_Compile` 同口径。 */
    out->structSize = 0;
    out->count = 0;
    out->entries = nullptr;
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    /* ① 生效链上**一张**样式表都没装载 ⇒ 没有样式表可言（与 `XgI_StyleAskProps`
     *    的口径一致：调用方回落 kind 默认值）。 */
    bool installed = false;
    for (int32_t level = 0; level < kLevelCount; ++level) {
        if (eng.installed[level] != XG_HANDLE_NULL) {
            installed = true;
            break;
        }
    }
    if (!installed) {
        return XG_OK;
    }
    /* ② 控件未在样式引擎登记 ⇒ 无编译产物 ⇒ 同样"无表"。 */
    const int32_t index = findBinding(eng, widget);
    if (index < 0) {
        return XG_OK;
    }
    /* ③ 读产物前先校交互状态版本（A-048）：版本变了 ⇒ 产物作废 ⇒ 重编译
     *    ⇒ 本次返回的就是**新鲜**的产物。 */
    (void)refreshStateLocked(eng, index);
    const StyleBinding& binding = bindingAt(eng, index);
    out->structSize = static_cast<int32_t>(sizeof(XgStyleTable));
    out->count = binding.compiled.count;
    /* ⚠ **借用视图**：`entries` 指向绑定里的编译产物数组（`deque` 元素 ⇒ 地址
     *   稳定）⇒ 样式变更时**内容就地替换**、控件解绑后**槽位回收** ⇒ 宿主
     *   只能在本次绘制回调内使用，不得跨帧持有（见 StyleEngine.h 的 @note）。 */
    out->entries = binding.compiled.entries;
    eng.stats.lookupCount++;
    return XG_OK;
}

XgStatus XgI_StyleAskDirty(XgHandle widget, uint32_t* flags) {
    if (XgHandle_IsNull(widget) || flags == nullptr) {
        return XG_BAD_PARAM;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    const int32_t index = findBinding(eng, widget);
    if (index < 0) {
        return XG_NOT_FOUND;
    }
    /* 问失效标记前先校交互状态版本：宿主轮询本接口来决定要不要重绘
     * ⇒ 标记必须反映"交互状态变了 ⇒ 产物已作废重编"这一事实（A-048）。 */
    (void)refreshStateLocked(eng, index);
    const StyleBinding& binding = bindingAt(eng, index);
    uint32_t result = 0u;
    if (binding.dirtyGeom) {
        result |= 1u;
    }
    if (binding.dirtyVisual) {
        result |= 2u;
    }
    *flags = result;
    return XG_OK;
}

XgStatus XgI_StyleClearDirty(XgHandle widget) {
    if (XgHandle_IsNull(widget)) {
        return XG_BAD_PARAM;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    const int32_t index = findBinding(eng, widget);
    if (index < 0) {
        return XG_NOT_FOUND;
    }
    bindingAt(eng, index).dirtyGeom = false;
    bindingAt(eng, index).dirtyVisual = false;
    return XG_OK;
}

int64_t XgI_StyleAskCompileCalls(void) {
    StyleEngine& eng = engine();
    return eng.compileCalls.load(std::memory_order_relaxed);
}

XgStatus XgI_StyleChainSheet(int32_t index, XgStyleSheet* out) {
    if (out == nullptr || index < 0 || index >= kLevelCount) {
        return XG_BAD_PARAM;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    *out = eng.installed[index];
    return XG_OK;
}

void XgI_StyleSetScale(float deviceScale, float fontScale) {
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    eng.deviceScale = deviceScale > 0.0f ? deviceScale : 1.0f;
    eng.fontScale = fontScale > 0.0f ? fontScale : 1.0f;
}

void XgI_StyleAskLimits(int32_t* depth, int32_t* nodes, int32_t* bytes, int32_t* millis) {
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    if (depth != nullptr) {
        *depth = eng.limits.depth;
    }
    if (nodes != nullptr) {
        *nodes = eng.limits.nodes;
    }
    if (bytes != nullptr) {
        *bytes = eng.limits.bytes;
    }
    if (millis != nullptr) {
        *millis = eng.limits.millis;
    }
}

void XgI_StyleSetLimits(int32_t depth, int32_t nodes, int32_t bytes, int32_t millis) {
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    if (depth > 0 && depth < eng.limits.depth) {
        eng.limits.depth = depth;
    }
    if (nodes > 0 && nodes < eng.limits.nodes) {
        eng.limits.nodes = nodes;
    }
    if (bytes > 0 && bytes < eng.limits.bytes) {
        eng.limits.bytes = bytes;
    }
    if (millis >= 0 && millis < eng.limits.millis) {
        eng.limits.millis = millis;
    }
}

XgStatus XgI_StyleLastError(int32_t* offset, const char** reason) {
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    if (eng.lastErrorReason == nullptr) {
        return XG_NOT_FOUND;
    }
    if (offset != nullptr) {
        *offset = eng.lastErrorOffset;
    }
    if (reason != nullptr) {
        *reason = eng.lastErrorReason;
    }
    return XG_OK;
}

void XgI_StyleLerpColor(const XgStyleColor* a, const XgStyleColor* b, float t, XgStyleColor* out) {
    if (out == nullptr) {
        return;
    }
    if (a == nullptr || b == nullptr) {
        memset(out, 0, sizeof(*out));
        return;
    }
    if (t < 0.0f) {
        t = 0.0f;
    }
    if (t > 1.0f) {
        t = 1.0f;
    }
    const float inv = 1.0f - t;
    out->r = a->r * inv + b->r * t;
    out->g = a->g * inv + b->g * t;
    out->b = a->b * inv + b->b * t;
    out->a = a->a * inv + b->a * t;
}

void XgI_StyleReset(void) {
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    eng.sheets.clear();
    eng.sheetFree.clear();
    eng.bindings.clear();
    eng.bindingIndex.clear();
    eng.bindingFree.clear();
    eng.themes.clear();
    eng.themeFree.clear();
    for (int32_t i = 0; i < kLevelCount; ++i) {
        eng.installed[i] = XG_HANDLE_NULL;
    }
    eng.activeTheme = XG_HANDLE_NULL;
    memset(&eng.stats, 0, sizeof(eng.stats));
    eng.epoch = 0;
    eng.lastErrorOffset = -1;
    eng.lastErrorReason = nullptr;
    eng.unresolvedVarCount = 0;
    initEngineDefaults(eng);
}

XgStatus XgI_StyleInstallSheetLocked(StyleEngine& eng, XgStyleSheet sheet, int32_t level) {
    if (level < 0 || level >= kLevelCount) {
        return XG_BAD_PARAM;
    }
    StyleSheetData* data = nullptr;
    const XgStatus st = checkSheetAccess(eng, sheet, &data);
    if (st != XG_OK) {
        return st;
    }
    const XgStyleSheet old = eng.installed[level];
    if (old == sheet) {
        return XG_OK;
    }
    StyleSheetData* oldData = resolveSheetLocked(eng, old);
    if (oldData != nullptr) {
        oldData->installed = false;
    }
    data->installed = true;
    eng.installed[level] = sheet;
    invalidateBySheetChange(eng, oldData, data, level);
    return XG_OK;
}

XgStatus XgI_StyleUninstallSheetLocked(StyleEngine& eng, int32_t level) {
    if (level < 0 || level >= kLevelCount) {
        return XG_BAD_PARAM;
    }
    const XgStyleSheet old = eng.installed[level];
    if (old == XG_HANDLE_NULL) {
        return XG_OK;
    }
    StyleSheetData* oldData = resolveSheetLocked(eng, old);
    if (oldData != nullptr) {
        oldData->installed = false;
    }
    eng.installed[level] = XG_HANDLE_NULL;
    invalidateBySheetChange(eng, oldData, nullptr, level);
    return XG_OK;
}

XgStatus XgI_StyleInvalidateVariableLocked(StyleEngine& eng, const char* name) {
    if (name == nullptr || name[0] == '\0') {
        return XG_BAD_PARAM;
    }
    invalidateByVariable(eng, name);
    return XG_OK;
}

XgStatus XgI_StyleInvalidateThemeLocked(StyleEngine& eng, XgTheme theme) {
    if (XgHandle_IsNull(theme)) {
        return XG_BAD_PARAM;
    }
    invalidateThemeScope(eng);
    return XG_OK;
}

void XgI_StyleSetActiveThemeLocked(StyleEngine& eng, XgTheme theme) {
    eng.activeTheme = theme;
}

} // namespace xgui_style

/* ═══════════════════════════════════════════════════════════════════════════
 * 公共 API
 * ═══════════════════════════════════════════════════════════════════════════ */

using namespace xgui_style;

/* ── 样式表解析（两遍：先限额后分配） ─────────────────────────────────────── */
static XgStatus parseSheetLocked(StyleEngine& eng, XgArena* arena, const char* text,
                                 int32_t bytes, int32_t priority, XgStyleSheet* out) {
    ParseState st;
    st.text = text;
    st.bytes = bytes;
    st.pos = 0;
    st.limits = eng.limits;
    st.ruleCount = 0;
    st.declCount = 0;
    st.maxDepth = 0;
    st.errOffset = 0;
    st.errReason = nullptr;
    st.out = nullptr;
    st.ruleIndex = 0;
    st.declIndex = 0;
    st.deviceScale = eng.deviceScale;
    st.fontScale = eng.fontScale;
    st.start = std::chrono::steady_clock::now();

    /* ① 字节限额：在任何分配之前检查（12 篇 §2.2） */
    if (bytes > st.limits.bytes) {
        eng.lastErrorOffset = 0;
        eng.lastErrorReason = "样式表字节数超限";
        return XG_RANGE;
    }

    /* ② 第一遍：只校验与计数（**不碰 Arena**） */
    XgStatus stt = parseSheetText(st);
    if (stt != XG_OK) {
        eng.lastErrorOffset = st.errOffset;
        eng.lastErrorReason = st.errReason != nullptr ? st.errReason : "样式表语法非法";
        return stt;
    }

    /* ③ 第二遍：按第一遍的计数一次性分配并填充（**产物落在调用方 Arena 内**：
     *    公共契约如此，见 Style.h 的 XgStyleSheet_Parse） */
    void* mem = nullptr;
    stt = XgArena_Alloc(arena, sizeof(ParsedSheet), &mem);
    if (stt != XG_OK) {
        eng.lastErrorOffset = 0;
        eng.lastErrorReason = "Arena 配额不足";
        return stt;
    }
    ParsedSheet* parsed = static_cast<ParsedSheet*>(mem);
    memset(parsed, 0, sizeof(*parsed));
    parsed->arena = arena;
    parsed->priority = priority;
    parsed->affinity = XgThread_Current();
    parsed->epoch = ++eng.epoch;

    const int32_t ruleCount = st.ruleCount;
    const int32_t declCount = st.declCount;
    if (ruleCount > 0) {
        stt = XgArena_Alloc(arena, sizeof(StyleRule) * static_cast<size_t>(ruleCount), &mem);
        if (stt != XG_OK) {
            eng.lastErrorOffset = 0;
            eng.lastErrorReason = "Arena 配额不足";
            return stt;
        }
        parsed->rules = static_cast<StyleRule*>(mem);
        memset(parsed->rules, 0, sizeof(StyleRule) * static_cast<size_t>(ruleCount));
    }
    if (declCount > 0) {
        stt = XgArena_Alloc(arena, sizeof(StyleDecl) * static_cast<size_t>(declCount), &mem);
        if (stt != XG_OK) {
            eng.lastErrorOffset = 0;
            eng.lastErrorReason = "Arena 配额不足";
            return stt;
        }
        parsed->decls = static_cast<StyleDecl*>(mem);
        memset(parsed->decls, 0, sizeof(StyleDecl) * static_cast<size_t>(declCount));
    }

    st.out = parsed;
    st.ruleIndex = 0;
    st.declIndex = 0;
    st.ruleCount = 0;
    st.declCount = 0;
    st.pos = 0;
    st.errReason = nullptr;
    st.start = std::chrono::steady_clock::now();
    stt = parseSheetText(st);
    if (stt != XG_OK) {
        eng.lastErrorOffset = st.errOffset;
        eng.lastErrorReason = st.errReason != nullptr ? st.errReason : "样式表语法非法";
        return stt;
    }
    parsed->ruleCount = st.ruleCount;
    parsed->declCount = st.declCount;

    /* ④ 全表指纹（供增量失效判定"哪些规则变了"） */
    uint64_t content = hashInit();
    for (int32_t i = 0; i < parsed->ruleCount; ++i) {
        content = hashBytes(content, &parsed->rules[static_cast<size_t>(i)].hash, sizeof(uint64_t));
    }
    parsed->contentHash = content;

    /* ⑤ **拷进引擎自有内存**（引擎此后的权威数据）⇒ 调用方销毁 Arena 也不会
     *    让引擎的依赖表/重编译路径指向已释放内存（ASan 实测的 UAF 根因）。 */
    StyleSheetData owned;
    copySheetToEngine(parsed, &owned);

    XgStyleSheet handle = XG_HANDLE_NULL;
    stt = allocSheetSlot(eng, &owned, &handle);
    if (stt != XG_OK) {
        return stt;
    }
    *out = handle;
    eng.lastErrorOffset = -1;
    eng.lastErrorReason = nullptr;
    return XG_OK;
}

XgStatus XgStyleSheet_Parse(XgArena* arena, const char* text, int32_t bytes,
                             XgStyleSheet* out) {
    if (arena == nullptr || text == nullptr || out == nullptr || bytes <= 0) {
        return XG_BAD_PARAM;
    }
    *out = XG_HANDLE_NULL;
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    if (eng.limits.depth <= 0) {
        initEngineDefaults(eng);
    }
    return parseSheetLocked(eng, arena, text, bytes, kPriorityStandalone, out);
}

XgStatus XgStyleSheet_LoadApp(XgArena* arena, const char* text, int32_t bytes,
                              XgStyleSheet* out) {
    if (arena == nullptr || text == nullptr || out == nullptr || bytes <= 0) {
        return XG_BAD_PARAM;
    }
    *out = XG_HANDLE_NULL;
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    if (eng.limits.depth <= 0) {
        initEngineDefaults(eng);
    }
    XgStyleSheet handle = XG_HANDLE_NULL;
    const XgStatus st = parseSheetLocked(eng, arena, text, bytes, kPriorityApp, &handle);
    if (st != XG_OK) {
        return st;
    }
    const XgStatus sta = XgI_StyleInstallSheetLocked(eng, handle, static_cast<int32_t>(kLevelApp));
    if (sta != XG_OK) {
        return sta;
    }
    *out = handle;
    return XG_OK;
}

XgStatus XgStyleSheet_LoadUser(XgArena* arena, const char* text, int32_t bytes,
                               XgStyleSheet* out) {
    if (arena == nullptr || text == nullptr || out == nullptr || bytes <= 0) {
        return XG_BAD_PARAM;
    }
    *out = XG_HANDLE_NULL;
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    if (eng.limits.depth <= 0) {
        initEngineDefaults(eng);
    }
    XgStyleSheet handle = XG_HANDLE_NULL;
    const XgStatus st = parseSheetLocked(eng, arena, text, bytes, kPriorityUser, &handle);
    if (st != XG_OK) {
        return st;
    }
    const XgStatus sta = XgI_StyleInstallSheetLocked(eng, handle, static_cast<int32_t>(kLevelUser));
    if (sta != XG_OK) {
        return sta;
    }
    *out = handle;
    return XG_OK;
}

XgStatus XgStyleSheet_Compile(XgStyleSheet sheet, XgHandle widget, XgStyleTable* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **编译入口计数**（诊断）：本函数是"取某控件编译后属性表"的**唯一**
     *   公共入口 ⇒ 它的调用次数就是"绘制期样式编译次数"的确定性度量。
     *   计数在**参数校验之后、任何加锁之前** ⇒ 与锁竞争无关（可重复）。 */
    engine().compileCalls.fetch_add(1, std::memory_order_relaxed);
    /* ⚠ **逐字段写，不做整结构体赋值**（`*out = XgStyleTable{}`）：
    *   公共结构体日后在**末尾追加字段**时，整结构体赋值会按**库侧** sizeof
    *   写满调用方的缓冲区 ⇒ 按旧头编译的调用方被越界写（heap-buffer-overflow）。
    *   逐字段写只碰"当前这三个字段" ⇒ 追加字段不会外溢。
    *   （追加字段的**读取侧**版本守卫见 `XgStyleTable_Get`。） */
    out->structSize = 0;
    out->count = 0;
    out->entries = nullptr;
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    StyleSheetData* data = nullptr;
    const XgStatus st = checkSheetAccess(eng, sheet, &data);
    if (st != XG_OK) {
        return st;
    }
    const int32_t index = findBinding(eng, widget);
    if (index < 0) {
        /* 控件未在样式引擎登记 ⇒ 无从匹配选择器（宿主需调用 XgI_StyleBindWidget） */
        return XG_BAD_PARAM;
    }
    /* 读编译产物前先校交互状态版本：版本变了 ⇒ 该绑定作废 ⇒ 重编译（A-048） */
    (void)refreshStateLocked(eng, index);
    /* 已装载的表 ⇒ 编译当前生效链；独立表 ⇒ 只编译它自己（隔离编译） */
    bool installed = false;
    for (int32_t level = 0; level < kLevelCount; ++level) {
        if (eng.installed[level] == sheet) {
            installed = true;
            break;
        }
    }
    if (installed) {
        const CompiledTable& table = bindingAt(eng, index).compiled;
        out->structSize = static_cast<int32_t>(sizeof(XgStyleTable));
        out->count = table.count;
        out->entries = table.entries;
    } else {
        CascadeSource sources[1];
        sources[0].data = data;
        sources[0].priority = data->priority;
        compileNode(eng, sources, 1, index, &eng.scratch);
        out->structSize = static_cast<int32_t>(sizeof(XgStyleTable));
        out->count = eng.scratch.count;
        out->entries = eng.scratch.entries;
    }
    eng.stats.lookupCount++;
    return XG_OK;
}

XgStatus XgStyleTable_Get(const XgStyleTable* t, XgStylePropId prop, XgStyleValue* out) {
    if (t == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (prop <= XG_STYLE_PROP_NONE || prop >= XG_STYLE_PROP_COUNT) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **版本守卫 + 元素上界**（把 UB 换成显式错误，而不是静默越界读）：
    *   `t` 是**调用方给的借用视图** ⇒ 它的 structSize / count / entries 都可能
    *   与本库不符（异版本产物、手工拼的表、越界的 count）。直接拿 `t->count`
    *   去索引 `t->entries`，等于"拿调用方的数据当数组长度"⇒ 越界读。
    *   仓内惯例（List/Combo 逐元素、Tabs/Toolbar/Popup/Menu/View/Widget…）：
    *   尺寸不符即以 XG_BAD_PARAM **拒收**。 */
    if (t->structSize != static_cast<int32_t>(sizeof(XgStyleTable))) {
        return XG_BAD_PARAM;
    }
    /* 属性表的容量上限 = 属性个数（prop 1..COUNT-1）⇒ count 越界即拒收 */
    if (t->count < 0 || t->count > XG_STYLE_PROP_COUNT - 1) {
        return XG_BAD_PARAM;
    }
    if (t->count > 0 && t->entries == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 属性表按 prop 升序 ⇒ 二分查找（绘制期 O(log n)，零选择器匹配） */
    int32_t low = 0;
    int32_t high = t->count - 1;
    while (low <= high) {
        const int32_t mid = low + (high - low) / 2;
        const XgStylePropId current = t->entries[mid].prop;
        if (current == prop) {
            *out = t->entries[mid].value;
            StyleEngine& eng = engine();
            std::lock_guard<std::mutex> lock(eng.mutex);
            eng.stats.lookupCount++;
            return XG_OK;
        }
        if (current < prop) {
            low = mid + 1;
        } else {
            high = mid - 1;
        }
    }
    return XG_NOT_FOUND;
}

XgStatus XgStyle_AskStats(XgStyleStats* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    StyleEngine& eng = engine();
    std::lock_guard<std::mutex> lock(eng.mutex);
    *out = eng.stats;
    return XG_OK;
}
