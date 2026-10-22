/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AppLang.cpp
 *  模块:   app（L9 应用与扩展） / internal（语言规则表实现）
 *  职责:   内置最小语言集的查表、标签解析与复数规则求值
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **表是静态只读的**：语言规则是数据（21 篇 §1.4：规则集由宿主或可选组件
 *      提供，核心只保留查询与套用的机制）⇒ 本表 immutable，无锁、无状态。"最
 *      具体优先"的打分法：先按语言子标签过滤，再按（文字 / 区域）是否相符打分，
 *      取最高分者。通配条目（文字或区域为空）在标签未指定该项时得分更高 ⇒ `zh`
 *      命中 `zh` 而不是 `zh-Hans`。
 *
 *      **复数规则按 CLDR 关键类别实现**：俄语/波兰语用"末位 + 末两位"联合判定，
 *      阿拉伯语用 0/1/2 + 3..10 / 11..99 区间判定，希伯来语按整数词形（1→one、
 *      2→two）判定。
 *
 *      **非整数一律 OTHER**：CLDR 对带小数的量多用 other，本层不做更细的小数
 *      形态区分（最小默认集的取舍，见文件头说明）。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/applang、app/internal/apptypes
 *  导出:   XgI_LangFind/XgI_LangDefault/XgI_LangIsWellFormed/XgI_LangPlural
 *  不变量: 表内条目的语言子标签非空；复数规则对任何输入恒返回合法类别
 *  线程:   immutable（只读静态表，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：内置语言规则表）
 *      2026-10-23  rev2  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *============================================================================*/
#include "App/Internal/AppLang.h"

#include <math.h>
#include <string.h>

namespace {

/* 窄不换行空格（法语千位分隔符）与不换行空格（斯拉夫语千位分隔符） */
const char kNarrowNbsp[] = "\xE2\x80\xAF";
const char kNbsp[] = "\xC2\xA0";

/* ── 内置最小语言集（最具体的条目排在前面） ─────────────────────────────── */
/* 字段序：tag / lang / script / region / dir / calendar / caret / stretch /
 *         plural / 小数分隔符 / 千位分隔符 / 分组位数 / 日期序 / 时制          */
const XgAppLangInfo kLangs[] = {
    {"zh-Hans-CN", "zh", "Hans", "CN", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_EXPAND, XG_APP_PLURAL_OTHER, ".", ",", 3u,
     XG_APP_DATE_YMD, 0},
    {"zh-Hans", "zh", "Hans", "", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_EXPAND, XG_APP_PLURAL_OTHER, ".", ",", 3u,
     XG_APP_DATE_YMD, 0},
    {"zh-Hant", "zh", "Hant", "", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_EXPAND, XG_APP_PLURAL_OTHER, ".", ",", 3u,
     XG_APP_DATE_YMD, 0},
    {"zh", "zh", "Hans", "CN", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_EXPAND, XG_APP_PLURAL_OTHER, ".", ",", 3u,
     XG_APP_DATE_YMD, 0},
    {"en-US", "en", "", "US", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_EN, ".", ",", 3u,
     XG_APP_DATE_MDY, 1},
    {"en-GB", "en", "", "GB", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_EN, ".", ",", 3u,
     XG_APP_DATE_DMY, 0},
    {"en", "en", "", "", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_EN, ".", ",", 3u,
     XG_APP_DATE_MDY, 1},
    {"ja", "ja", "Jpan", "JP", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_EXPAND, XG_APP_PLURAL_OTHER, ".", ",", 3u,
     XG_APP_DATE_YMD, 0},
    {"ko", "ko", "Kore", "KR", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_OTHER, ".", ",", 3u,
     XG_APP_DATE_YMD, 0},
    {"de", "de", "Latn", "DE", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_EN, ",", ".", 3u,
     XG_APP_DATE_DMY, 0},
    {"fr", "fr", "Latn", "FR", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_FR, ",", kNarrowNbsp, 3u,
     XG_APP_DATE_DMY, 0},
    {"es", "es", "Latn", "ES", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_EN, ",", ".", 3u,
     XG_APP_DATE_DMY, 0},
    {"it", "it", "Latn", "IT", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_EN, ",", ".", 3u,
     XG_APP_DATE_DMY, 0},
    {"pt", "pt", "Latn", "BR", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_EN, ",", ".", 3u,
     XG_APP_DATE_DMY, 0},
    {"nl", "nl", "Latn", "NL", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_EN, ",", ".", 3u,
     XG_APP_DATE_DMY, 0},
    {"tr", "tr", "Latn", "TR", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_EN, ",", ".", 3u,
     XG_APP_DATE_DMY, 0},
    {"pl", "pl", "Latn", "PL", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_PL, ",", kNbsp, 3u,
     XG_APP_DATE_DMY, 0},
    {"ru", "ru", "Cyrl", "RU", XG_DIRECTION_LTR, "gregorian",
     XG_DIRECTION_LTR, XG_STRETCH_NONE, XG_APP_PLURAL_RU, ",", kNbsp, 3u,
     XG_APP_DATE_DMY, 0},
    {"ar", "ar", "Arab", "EG", XG_DIRECTION_RTL, "islamic-umalqura",
     XG_DIRECTION_RTL, XG_STRETCH_NONE, XG_APP_PLURAL_AR, ".", ",", 3u,
     XG_APP_DATE_DMY, 1},
    {"he", "he", "Hebr", "IL", XG_DIRECTION_RTL, "hebrew",
     XG_DIRECTION_RTL, XG_STRETCH_NONE, XG_APP_PLURAL_HE, ".", ",", 3u,
     XG_APP_DATE_DMY, 0},
};

constexpr int32_t kLangCount = static_cast<int32_t>(sizeof(kLangs) / sizeof(kLangs[0]));

/// 解析出的 BCP 47 子标签
struct LangTag {
    char     lang[16];
    char     script[16];
    char     region[16];
};

bool isAlpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isDigit(char c) {
    return c >= '0' && c <= '9';
}

char lowerAscii(char c) {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

/// 大小写无关比较（BCP 47 的子标签**大小写不敏感**：zh-hans ≡ zh-Hans）。
bool equalsIgnoreCase(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (lowerAscii(*a) != lowerAscii(*b)) {
            return false;
        }
        a += 1;
        b += 1;
    }
    return *a == *b;
}

/// 把标签拆成（语言 / 文字 / 区域）；格式非法返回 false。
bool parseTag(const char* tag, LangTag* out) {
    if (tag == nullptr || out == nullptr) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    size_t len = strlen(tag);
    if (len == 0u || len >= 64u) {
        return false;
    }
    /* 切分子标签 */
    char parts[8][16];
    int32_t partCount = 0;
    size_t start = 0u;
    for (size_t i = 0; i <= len; ++i) {
        const bool atEnd = (i == len);
        const char c = atEnd ? '-' : tag[i];
        if (c == '-') {
            const size_t segLen = i - start;
            if (segLen == 0u || segLen >= 16u) {
                return false;  /* 空子标签或过长 ⇒ 格式非法 */
            }
            if (partCount >= 8) {
                return false;
            }
            for (size_t k = 0; k < segLen; ++k) {
                parts[partCount][k] = tag[start + k];  /* 保留原始大小写 */
            }
            parts[partCount][segLen] = '\0';
            partCount += 1;
            start = i + 1u;
        }
    }
    if (partCount == 0) {
        return false;
    }
    /* 语言子标签：2..3 个字母 */
    const size_t langLen = strlen(parts[0]);
    if (langLen < 2u || langLen > 3u) {
        return false;
    }
    for (size_t k = 0; k < langLen; ++k) {
        if (!isAlpha(parts[0][k])) {
            return false;
        }
    }
    memcpy(out->lang, parts[0], langLen + 1u);

    for (int32_t p = 1; p < partCount; ++p) {
        const size_t segLen = strlen(parts[p]);
        if (segLen == 4u) {
            bool allAlpha = true;
            for (size_t k = 0; k < segLen; ++k) {
                if (!isAlpha(parts[p][k])) {
                    allAlpha = false;
                    break;
                }
            }
            if (allAlpha) {
                if (out->script[0] != '\0') {
                    return false;  /* 文字子标签重复 */
                }
                memcpy(out->script, parts[p], segLen + 1u);
                continue;
            }
        }
        if (segLen == 2u) {
            bool allAlpha = true;
            for (size_t k = 0; k < segLen; ++k) {
                if (!isAlpha(parts[p][k])) {
                    allAlpha = false;
                    break;
                }
            }
            if (allAlpha) {
                if (out->region[0] != '\0') {
                    return false;  /* 区域子标签重复 */
                }
                memcpy(out->region, parts[p], segLen + 1u);
                continue;
            }
        }
        if (segLen == 3u) {
            bool allDigit = true;
            for (size_t k = 0; k < segLen; ++k) {
                if (!isDigit(parts[p][k])) {
                    allDigit = false;
                    break;
                }
            }
            if (allDigit) {
                if (out->region[0] != '\0') {
                    return false;
                }
                memcpy(out->region, parts[p], segLen + 1u);
                continue;
            }
        }
        return false;  /* 未知形态的子标签 ⇒ 格式非法 */
    }
    return true;
}

/// 判断输入是否为整数（CLDR 的 i/v 判据在本层简化为"是/否"）。
bool isIntegral(double n) {
    return n == floor(n);
}

}  // namespace

const XgAppLangInfo* XgI_LangFind(const char* tag) {
    LangTag parsed;
    if (!parseTag(tag, &parsed)) {
        return nullptr;
    }
    const XgAppLangInfo* best = nullptr;
    int32_t bestScore = -1;
    for (int32_t i = 0; i < kLangCount; ++i) {
        const XgAppLangInfo& e = kLangs[i];
        if (!equalsIgnoreCase(e.lang, parsed.lang)) {
            continue;
        }
        int32_t score = 0;
        if (parsed.script[0] != '\0') {
            if (e.script[0] != '\0' && !equalsIgnoreCase(e.script, parsed.script)) {
                continue;  /* 文字不符 ⇒ 排除 */
            }
            score += (e.script[0] != '\0') ? 4 : 1;
        } else {
            score += (e.script[0] == '\0') ? 2 : 1;
        }
        if (parsed.region[0] != '\0') {
            if (e.region[0] != '\0' && !equalsIgnoreCase(e.region, parsed.region)) {
                continue;  /* 区域不符 ⇒ 排除 */
            }
            score += (e.region[0] != '\0') ? 2 : 1;
        } else {
            score += (e.region[0] == '\0') ? 1 : 0;
        }
        if (score > bestScore) {
            bestScore = score;
            best = &e;
        }
    }
    return best;
}

const XgAppLangInfo* XgI_LangDefault(void) {
    return &kLangs[6];  /* "en" */
}

bool XgI_LangIsWellFormed(const char* tag) {
    LangTag parsed;
    return parseTag(tag, &parsed);
}

int32_t XgI_LangPlural(const XgAppLangInfo* lang, double n) {
    if (lang == nullptr) {
        lang = XgI_LangDefault();
    }
    const double absN = (n < 0.0) ? -n : n;
    const double intPart = floor(absN);
    const bool integral = isIntegral(absN);
    const long long i = static_cast<long long>(intPart);
    const long long i100 = i % 100;
    const long long i10 = i % 10;

    switch (lang->pluralRule) {
        case XG_APP_PLURAL_FR:
            if (integral && (i == 0 || i == 1)) {
                return XG_PLURAL_ONE;
            }
            return XG_PLURAL_OTHER;
        case XG_APP_PLURAL_OTHER:
            return XG_PLURAL_OTHER;
        case XG_APP_PLURAL_AR:
            if (!integral) {
                return XG_PLURAL_OTHER;
            }
            if (i == 0) {
                return XG_PLURAL_ZERO;
            }
            if (i == 1) {
                return XG_PLURAL_ONE;
            }
            if (i == 2) {
                return XG_PLURAL_TWO;
            }
            if (i100 >= 3 && i100 <= 10) {
                return XG_PLURAL_FEW;
            }
            if (i100 >= 11 && i100 <= 99) {
                return XG_PLURAL_MANY;
            }
            return XG_PLURAL_OTHER;
        case XG_APP_PLURAL_RU:
            if (!integral) {
                return XG_PLURAL_OTHER;
            }
            if (i10 == 1 && i100 != 11) {
                return XG_PLURAL_ONE;
            }
            if (i10 >= 2 && i10 <= 4 && !(i100 >= 12 && i100 <= 14)) {
                return XG_PLURAL_FEW;
            }
            if (i10 == 0 || (i10 >= 5 && i10 <= 9) || (i100 >= 11 && i100 <= 14)) {
                return XG_PLURAL_MANY;
            }
            return XG_PLURAL_OTHER;
        case XG_APP_PLURAL_HE:
            if (!integral) {
                return XG_PLURAL_OTHER;
            }
            if (i == 1) {
                return XG_PLURAL_ONE;
            }
            if (i == 2) {
                return XG_PLURAL_TWO;
            }
            return XG_PLURAL_OTHER;
        case XG_APP_PLURAL_PL:
            if (!integral) {
                return XG_PLURAL_OTHER;
            }
            if (i == 1) {
                return XG_PLURAL_ONE;
            }
            if (i10 >= 2 && i10 <= 4 && !(i100 >= 12 && i100 <= 14)) {
                return XG_PLURAL_FEW;
            }
            return XG_PLURAL_MANY;
        case XG_APP_PLURAL_EN:
        default:
            if (integral && i == 1) {
                return XG_PLURAL_ONE;
            }
            return XG_PLURAL_OTHER;
    }
}
