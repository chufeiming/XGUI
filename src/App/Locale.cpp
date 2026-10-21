/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Locale.cpp
 *  模块:   app（L9 应用与扩展） / locale（本地化与区域设置）
 *  职责:   App/Locale.h 全部导出：区域设置、方向、复数、格式化与变更通知
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **"当前语言"是进程级状态但必须可查询、可覆盖、可回滚**：区域设置影响
 *      排版（字体回退链）、布局（逻辑方向）、格式化（数字/日期）三处。一旦允许
 *      宿主临时覆盖，就必须能查询当前值、清除覆盖、查询代次号。
 *
 *      **代次号是变更检测的唯一机制**：语言/方向切换会引发全链路失效
 *      （资源 → 布局 → 重排 → 重绘 → 缓存失效）。用**计数器**而不是布尔标志，
 *      是因为"切回原语言"也必须触发失效（字号/回退链变了）。
 *
 *      **方向覆盖与语言覆盖分离**：语言不决定方向（同一语言可 LTR 也可 RTL），
 *      故 `XgLocale_SetDirection` 独立存在，覆盖优先于语言推断。
 *
 *      **不内置完整 CLDR**：本层只内置**最小默认集**（见 AppLang.h）；查不到的
 *      语言返回 `XG_NOT_FOUND`（**不猜、不回落成英文**）——悄悄回落会让"翻译
 *      缺失"变成"翻译错了"，后者更难发现。
 *
 *      **切换是原子的**：先解析新规则集，成功后才一次性换入并递增代次号；
 *      解析失败时**状态完全不变**（代次号不动）⇒ 不会出现"一半中文一半英文"。
 *
 *      **两段式输出**：传 `buf=NULL 且 cap=0` 可先查需求长度（公共头注记的
 *      两段式用法）；`buf=NULL 且 cap>0` 或 `buf!=NULL 且 cap=0` 是非法组合
 *      ⇒ `XG_BAD_PARAM`（公共头"buf 为空或 cap 为 0"的注记与两段式注记互相
 *      矛盾，本层按**可判定的两段式**取舍，差异见交付报告）。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/appstore、app/internal/applang、app/internal/apptypes、
 *          app/locale、core/handle、core/thread
 *  导出:   XgLocale_Open/Close/AskCurrent/SetCurrent/AskGeneration/SetDirection/
 *          AskDirection/ClearDirectionOverride/AskInputProfile/AskCalendar/
 *          AskCaretPolicy/AskTextStretch/AskPluralCategory/AskMissing/
 *          FormatNumber/FormatDateTime/RegisterChangeCallback
 *  不变量: 同一进程内至多一个活动区域设置；代次号单调递增且不回绕；
 *          方向覆盖存在时优先级高于语言推断
 *  线程:   thread-affine（对象绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：本地化与区域设置）
 *============================================================================*/
#include "App/Internal/AppLang.h"
#include "App/Internal/AppStore.h"
#include "App/Internal/AppTypes.h"

#include <stdio.h>
#include <string.h>

#include "XGUI/App/Locale.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

namespace {

/* ── 内置最小翻译目录（英文 + 简体中文；21 篇 §1.4 的"最小默认集"） ─────── */
struct BuiltinEntry {
    const char* key;  ///< 消息键
    const char* en;   ///< 英文译文
    const char* zh;   ///< 简体中文译文
};

const BuiltinEntry kBuiltinCatalog[] = {
    {"app.ok", "OK", "确定"},
    {"app.cancel", "Cancel", "取消"},
    {"app.yes", "Yes", "是"},
    {"app.no", "No", "否"},
    {"app.close", "Close", "关闭"},
};

constexpr int32_t kBuiltinCount = static_cast<int32_t>(sizeof(kBuiltinCatalog) / sizeof(kBuiltinCatalog[0]));

/// 内部格式化缓冲上限（字节）：超出即报 XG_OVERFLOW（不静默截断）。
constexpr int32_t kFormatBufferBytes = 1024;

/// 解析区域设置并校验线程亲和（**调用方须已持有层内互斥量**）。
XgStatus resolveLocale(XgHandle locale, XgAppSlot** out) {
    const XgStatus st = XgI_AppStore_Resolve(locale, XG_APP_OBJ_LOCALE, out);
    if (st != XG_OK) {
        return st;
    }
    if ((*out)->affinity != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    return XG_OK;
}

/// 取语言根标签（"zh-Hans-CN" → "zh"）。
void rootLanguage(const char* tag, char* out, int32_t cap) {
    int32_t i = 0;
    if (tag == nullptr || out == nullptr || cap <= 0) {
        return;
    }
    while (tag[i] != '\0' && tag[i] != '-' && i + 1 < cap) {
        out[i] = tag[i];
        i += 1;
    }
    out[i] = '\0';
}

/// 当前生效方向（覆盖优先于语言推断）。
int32_t effectiveDirection(const XgAppSlot* slot) {
    if (slot->locale.directionOverride >= 0) {
        return slot->locale.directionOverride;
    }
    const XgAppLangInfo* info = XgI_LangFind(slot->locale.language);
    if (info == nullptr) {
        return XG_DIRECTION_LTR;
    }
    return info->direction;
}

/// 变更后：递增代次号 → 通知宿主回调 → 通知应用实例的事件循环。
void notifyChanged(XgAppSlot* slot, XgHandle handle) {
    slot->locale.generation += 1u;
    if (slot->locale.hasCallback && slot->locale.callback != nullptr) {
        slot->locale.callback(handle, slot->locale.generation, slot->locale.callbackUser);
    }
    XgI_App_NotifyLocaleChanged(handle, slot->locale.generation);
}

/// 查语言规则（区分"格式非法"与"未知语言"）。
XgStatus lookupLang(const char* language, const XgAppLangInfo** out) {
    if (language == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!XgI_LangIsWellFormed(language)) {
        return XG_BAD_PARAM;  /* 格式非法 */
    }
    const XgAppLangInfo* info = XgI_LangFind(language);
    if (info == nullptr) {
        return XG_NOT_FOUND;  /* 格式合法但本层未收录 */
    }
    *out = info;
    return XG_OK;
}

/// 把语言规则写进区域设置负载（**owned 副本**）。
XgStatus applyLanguage(XgAppSlot* slot, const XgAppLangInfo* info) {
    char* lang = nullptr;
    char* region = nullptr;
    char* script = nullptr;
    XgStatus st = XgI_AppStore_CopyText(info->tag, XG_APP_MAX_LANGUAGE_BYTES, &lang);
    if (st != XG_OK) {
        return st;
    }
    if (info->region[0] != '\0') {
        st = XgI_AppStore_CopyText(info->region, XG_APP_MAX_REGION_BYTES, &region);
        if (st != XG_OK) {
            XgMem_Free(lang);
            return st;
        }
    }
    if (info->script[0] != '\0') {
        st = XgI_AppStore_CopyText(info->script, XG_APP_MAX_SCRIPT_BYTES, &script);
        if (st != XG_OK) {
            XgMem_Free(lang);
            XgMem_Free(region);
            return st;
        }
    }
    XgMem_Free(slot->locale.language);
    XgMem_Free(slot->locale.region);
    XgMem_Free(slot->locale.script);
    slot->locale.language = lang;
    slot->locale.region = region;
    slot->locale.script = script;
    return XG_OK;
}

/// 两段式交付：把结果文本交给调用方的缓冲。
XgStatus deliver(const char* text, char* buf, int32_t cap, int32_t* len) {
    const int32_t need = static_cast<int32_t>(strlen(text));
    if (buf == nullptr && cap == 0) {
        if (len != nullptr) {
            *len = need;  /* 两段式：只查需求长度 */
        }
        return XG_OK;
    }
    if (buf == nullptr || cap <= 0) {
        return XG_BAD_PARAM;
    }
    if (cap < need + 1) {
        if (len != nullptr) {
            *len = need;
        }
        return XG_OVERFLOW;
    }
    memcpy(buf, text, static_cast<size_t>(need) + 1u);
    if (len != nullptr) {
        *len = need;
    }
    return XG_OK;
}

/// 数字格式化：千位分组 + 区域小数分隔符。
XgStatus formatNumber(const XgAppLangInfo* info, double value, const char* style,
                       char* out, int32_t cap) {
    char raw[512];
    const bool percent = (style != nullptr && strcmp(style, "percent") == 0);
    const bool integer = (style != nullptr && strcmp(style, "integer") == 0);
    const double scaled = percent ? (value * 100.0) : value;

    int written = 0;
    if (integer) {
        written = snprintf(raw, sizeof(raw), "%.0f", scaled);
    } else {
        written = snprintf(raw, sizeof(raw), "%.6f", scaled);
    }
    if (written < 0 || static_cast<size_t>(written) >= sizeof(raw)) {
        return XG_OVERFLOW;  /* 数值过大，无法表达 */
    }

    /* 去掉尾随零（若小数部分被清空，连小数点一起去掉） */
    char* dot = strchr(raw, '.');
    if (dot != nullptr) {
        char* end = raw + strlen(raw);
        while (end > dot + 1 && end[-1] == '0') {
            end -= 1;
            *end = '\0';
        }
        if (end == dot + 1) {
            *dot = '\0';
        }
    }

    /* 千位分组 + 区域小数分隔符 */
    const char* sign = "";
    const char* body = raw;
    if (body[0] == '-') {
        sign = "-";
        body += 1;
    }
    const uint32_t groupSize = (info->groupSize > 0u) ? info->groupSize : 3u;
    const char* frac = strchr(body, '.');
    const size_t intLen = (frac != nullptr) ? static_cast<size_t>(frac - body) : strlen(body);
    const size_t groupLen = strlen(info->groupSep);
    const size_t decLen = strlen(info->decimalSep);
    const size_t fracLen = (frac != nullptr) ? strlen(frac) : 0u;

    size_t need = strlen(sign) + intLen + groupLen * (intLen / groupSize) + fracLen + decLen;
    if (percent) {
        need += 1u;
    }
    if (need + 1u > static_cast<size_t>(cap)) {
        return XG_OVERFLOW;
    }
    size_t w = 0;
    memcpy(out + w, sign, strlen(sign));
    w += strlen(sign);
    for (size_t i = 0; i < intLen; ++i) {
        if (i > 0u && (intLen - i) % groupSize == 0u) {
            memcpy(out + w, info->groupSep, groupLen);
            w += groupLen;
        }
        out[w] = body[i];
        w += 1;
    }
    if (frac != nullptr) {
        /* 小数部分：跳过 snprintf 产出的 '.'，换成区域小数分隔符 */
        memcpy(out + w, info->decimalSep, decLen);
        w += decLen;
        memcpy(out + w, frac + 1, fracLen - 1u);
        w += fracLen - 1u;
    }
    if (percent) {
        out[w] = '%';
        w += 1;
    }
    out[w] = '\0';
    return XG_OK;
}

/// 日期时间格式化：按区域的日期顺序与时制。
XgStatus formatDateTime(const XgAppLangInfo* info, int32_t y, int32_t m, int32_t d,
                         int32_t h, int32_t mi, int32_t s, const char* style, char* out,
                         int32_t cap) {
    char buffer[128];
    int written = 0;
    const bool dateOnly = (style != nullptr && strcmp(style, "date") == 0);
    const bool timeOnly = (style != nullptr && strcmp(style, "time") == 0);
    const bool shortDate = (style != nullptr && strcmp(style, "short") == 0);
    const bool iso = (style != nullptr && strcmp(style, "iso") == 0);

    if (iso) {
        /* ISO 风格：**不随区域变**（Y-M-D + 24 小时制），便于机器解析与排序 */
        if (dateOnly) {
            written = snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d", y, m, d);
        } else if (timeOnly) {
            written = snprintf(buffer, sizeof(buffer), "%02d:%02d:%02d", h, mi, s);
        } else {
            written = snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d %02d:%02d:%02d", y, m, d, h,
                               mi, s);
        }
    } else if (timeOnly) {
        if (info->hourCycle == 1) {
            int32_t h12 = h % 12;
            if (h12 == 0) {
                h12 = 12;
            }
            written = snprintf(buffer, sizeof(buffer), "%02d:%02d:%02d %s", h12, mi, s,
                               (h < 12) ? "AM" : "PM");
        } else {
            written = snprintf(buffer, sizeof(buffer), "%02d:%02d:%02d", h, mi, s);
        }
    } else if (dateOnly || shortDate) {
        const char* sep = shortDate ? "/" : "-";
        if (info->dateOrder == XG_APP_DATE_DMY) {
            written = snprintf(buffer, sizeof(buffer), "%02d%s%02d%s%04d", d, sep, m, sep, y);
        } else if (info->dateOrder == XG_APP_DATE_MDY) {
            written = snprintf(buffer, sizeof(buffer), "%02d%s%02d%s%04d", m, sep, d, sep, y);
        } else {
            written = snprintf(buffer, sizeof(buffer), "%04d%s%02d%s%02d", y, sep, m, sep, d);
        }
    } else {
        char datePart[64];
        char timePart[32];
        if (info->dateOrder == XG_APP_DATE_DMY) {
            snprintf(datePart, sizeof(datePart), "%02d.%02d.%04d", d, m, y);
        } else if (info->dateOrder == XG_APP_DATE_MDY) {
            snprintf(datePart, sizeof(datePart), "%02d/%02d/%04d", m, d, y);
        } else {
            snprintf(datePart, sizeof(datePart), "%04d-%02d-%02d", y, m, d);
        }
        if (info->hourCycle == 1) {
            int32_t h12 = h % 12;
            if (h12 == 0) {
                h12 = 12;
            }
            snprintf(timePart, sizeof(timePart), "%02d:%02d:%02d %s", h12, mi, s,
                     (h < 12) ? "AM" : "PM");
        } else {
            snprintf(timePart, sizeof(timePart), "%02d:%02d:%02d", h, mi, s);
        }
        written = snprintf(buffer, sizeof(buffer), "%s %s", datePart, timePart);
    }
    if (written < 0 || static_cast<size_t>(written) >= sizeof(buffer)) {
        return XG_OVERFLOW;
    }
    const size_t need = strlen(buffer);
    if (need + 1u > static_cast<size_t>(cap)) {
        return XG_OVERFLOW;
    }
    memcpy(out, buffer, need + 1u);
    return XG_OK;
}

}  // namespace

/* ── 公共导出 ───────────────────────────────────────────────────────────── */
XgStatus XgLocale_Open(const XgLocaleDesc* desc, XgLocale* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (desc != nullptr && desc->structSize != static_cast<int32_t>(sizeof(XgLocaleDesc))) {
        return XG_BAD_PARAM;
    }
    const char* tag = "en";
    if (desc != nullptr && desc->language != nullptr && desc->language[0] != '\0') {
        tag = desc->language;
    }
    const XgAppLangInfo* info = nullptr;
    const XgStatus lst = lookupLang(tag, &info);
    if (lst != XG_OK) {
        return lst;
    }

    XgI_App_Lock();
    if (XgI_AppStore_CountKind(XG_APP_OBJ_LOCALE) > 0u) {
        XgI_App_Unlock();
        return XG_ALREADY_EXISTS;  /* 同一进程内至多一个活动区域设置 */
    }
    XgHandle handle = XG_HANDLE_NULL;
    XgStatus st = XgI_AppStore_Create(XG_APP_OBJ_LOCALE, &handle);
    if (st != XG_OK) {
        XgI_App_Unlock();
        return st;
    }
    XgAppSlot* slot = nullptr;
    st = XgI_AppStore_Resolve(handle, XG_APP_OBJ_LOCALE, &slot);
    if (st != XG_OK) {
        XgI_App_Unlock();
        return st;
    }
    st = applyLanguage(slot, info);
    if (st != XG_OK) {
        XgI_AppStore_Destroy(handle);
        XgI_App_Unlock();
        return st;
    }
    slot->locale.generation = 1u;
    slot->locale.directionOverride = -1;
    if (desc != nullptr && desc->direction >= 0) {
        if (desc->direction > XG_DIRECTION_AUTO) {
            XgI_AppStore_Destroy(handle);
            XgI_App_Unlock();
            return XG_BAD_PARAM;
        }
        slot->locale.directionOverride = desc->direction;
    }
    slot->locale.direction = effectiveDirection(slot);

    *out = handle;
    XgI_App_Unlock();
    return XG_OK;
}

XgStatus XgLocale_Close(XgLocale locale) {
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    const XgStatus st = resolveLocale(locale, &slot);
    if (st != XG_OK) {
        XgI_App_Unlock();
        return st;
    }
    const XgStatus dst = XgI_AppStore_Destroy(locale);
    XgI_App_Unlock();
    return dst;
}

XgStatus XgLocale_AskCurrent(XgLocale locale, XgLocaleDesc* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    const XgStatus st = resolveLocale(locale, &slot);
    if (st == XG_OK) {
        out->structSize = static_cast<int32_t>(sizeof(XgLocaleDesc));
        out->language = slot->locale.language;
        out->region = slot->locale.region;
        out->script = slot->locale.script;
        out->direction = effectiveDirection(slot);
        out->reserved = 0;
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_SetCurrent(XgLocale locale, const char* language) {
    if (language == nullptr || language[0] == '\0') {
        return XG_BAD_PARAM;
    }
    const XgAppLangInfo* info = nullptr;
    const XgStatus lst = lookupLang(language, &info);
    if (lst != XG_OK) {
        return lst;  /* 解析失败 ⇒ 状态完全不变（原子切换的前置条件） */
    }

    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveLocale(locale, &slot);
    if (st == XG_OK) {
        st = applyLanguage(slot, info);
        if (st == XG_OK) {
            slot->locale.direction = effectiveDirection(slot);
            notifyChanged(slot, locale);
        }
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_AskGeneration(XgLocale locale, uint64_t* generation) {
    if (generation == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    const XgStatus st = resolveLocale(locale, &slot);
    if (st == XG_OK) {
        *generation = slot->locale.generation;
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_SetDirection(XgLocale locale, int32_t direction) {
    if (direction < XG_DIRECTION_LTR || direction > XG_DIRECTION_AUTO) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveLocale(locale, &slot);
    if (st == XG_OK) {
        const int32_t before = effectiveDirection(slot);
        slot->locale.directionOverride = direction;
        const int32_t after = effectiveDirection(slot);
        slot->locale.direction = after;
        if (after != before) {
            notifyChanged(slot, locale);  /* 生效方向变了 ⇒ 排版要失效 */
        }
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_AskDirection(XgLocale locale, int32_t* direction) {
    if (direction == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    const XgStatus st = resolveLocale(locale, &slot);
    if (st == XG_OK) {
        *direction = effectiveDirection(slot);
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_ClearDirectionOverride(XgLocale locale) {
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveLocale(locale, &slot);
    if (st == XG_OK && slot->locale.directionOverride >= 0) {
        const int32_t before = effectiveDirection(slot);
        slot->locale.directionOverride = -1;
        const int32_t after = effectiveDirection(slot);
        slot->locale.direction = after;
        if (after != before) {
            notifyChanged(slot, locale);
        }
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_AskInputProfile(XgLocale locale, const char* language, XgLocaleDesc* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgAppLangInfo* info = nullptr;
    const XgStatus lst = lookupLang(language, &info);
    if (lst != XG_OK) {
        return lst;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    const XgStatus st = resolveLocale(locale, &slot);
    if (st == XG_OK) {
        out->structSize = static_cast<int32_t>(sizeof(XgLocaleDesc));
        out->language = info->tag;
        out->region = info->region[0] != '\0' ? info->region : nullptr;
        out->script = info->script[0] != '\0' ? info->script : nullptr;
        out->direction = info->direction;
        out->reserved = 0;
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_AskCalendar(XgLocale locale, const char* language, const char** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgAppLangInfo* info = nullptr;
    const XgStatus lst = lookupLang(language, &info);
    if (lst != XG_OK) {
        return lst;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    const XgStatus st = resolveLocale(locale, &slot);
    if (st == XG_OK) {
        *out = info->calendar;  /* 静态字面量：借用视图永久有效 */
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_AskCaretPolicy(XgLocale locale, const char* language, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgAppLangInfo* info = nullptr;
    const XgStatus lst = lookupLang(language, &info);
    if (lst != XG_OK) {
        return lst;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    const XgStatus st = resolveLocale(locale, &slot);
    if (st == XG_OK) {
        *out = info->caretPolicy;
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_AskTextStretch(XgLocale locale, const char* language, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgAppLangInfo* info = nullptr;
    const XgStatus lst = lookupLang(language, &info);
    if (lst != XG_OK) {
        return lst;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    const XgStatus st = resolveLocale(locale, &slot);
    if (st == XG_OK) {
        *out = info->textStretch;
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_AskPluralCategory(XgLocale locale, const char* language, double n,
                                     int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgAppLangInfo* info = nullptr;
    const XgStatus lst = lookupLang(language, &info);
    if (lst != XG_OK) {
        return lst;
    }
    const int32_t category = XgI_LangPlural(info, n);
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    const XgStatus st = resolveLocale(locale, &slot);
    if (st == XG_OK) {
        *out = category;
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_AskMissing(XgLocale locale, const char* key, bool* found) {
    if (found == nullptr || key == nullptr) {
        return XG_BAD_PARAM;
    }
    if (key[0] == '\0' || strlen(key) > XG_APP_MAX_KEY_BYTES) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveLocale(locale, &slot);
    if (st != XG_OK) {
        XgI_App_Unlock();
        return st;
    }
    char root[16];
    rootLanguage(slot->locale.language, root, static_cast<int32_t>(sizeof(root)));
    const bool chinese = (strcmp(root, "zh") == 0);

    bool hit = false;
    for (int32_t i = 0; i < kBuiltinCount && !hit; ++i) {
        if (strcmp(kBuiltinCatalog[i].key, key) != 0) {
            continue;
        }
        const char* text = chinese ? kBuiltinCatalog[i].zh : kBuiltinCatalog[i].en;
        hit = (text != nullptr && text[0] != '\0');
    }
    if (!hit) {
        /* 资源包里的翻译目录（宿主提供；路径形如 "locale/<lang>/xxx.txt"） */
        const char* text = nullptr;
        uint32_t bytes = 0u;
        if (XgI_Resource_FindTranslation(root, key, &text, &bytes) == XG_OK) {
            hit = true;
        }
    }
    *found = hit;
    XgI_App_Unlock();
    return XG_OK;
}

XgStatus XgLocale_FormatNumber(XgLocale locale, double value, const char* style, char* buf,
                                int32_t cap, int32_t* len) {
    if (style != nullptr && strcmp(style, "decimal") != 0 && strcmp(style, "percent") != 0 &&
        strcmp(style, "integer") != 0) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveLocale(locale, &slot);
    if (st != XG_OK) {
        XgI_App_Unlock();
        return st;
    }
    const XgAppLangInfo* info = XgI_LangFind(slot->locale.language);
    if (info == nullptr) {
        info = XgI_LangDefault();
    }
    char text[kFormatBufferBytes];
    st = formatNumber(info, value, style, text, static_cast<int32_t>(sizeof(text)));
    if (st == XG_OK) {
        st = deliver(text, buf, cap, len);
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_FormatDateTime(XgLocale locale, int32_t y, int32_t m, int32_t d, int32_t h,
                                  int32_t mi, int32_t s, const char* style, char* buf,
                                  int32_t cap, int32_t* len) {
    if (y < 1 || y > 9999 || m < 1 || m > 12 || d < 1 || d > 31) {
        return XG_BAD_PARAM;
    }
    if (h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 59) {
        return XG_BAD_PARAM;
    }
    if (style != nullptr && strcmp(style, "default") != 0 && strcmp(style, "iso") != 0 &&
        strcmp(style, "date") != 0 && strcmp(style, "time") != 0 && strcmp(style, "short") != 0) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveLocale(locale, &slot);
    if (st != XG_OK) {
        XgI_App_Unlock();
        return st;
    }
    const XgAppLangInfo* info = XgI_LangFind(slot->locale.language);
    if (info == nullptr) {
        info = XgI_LangDefault();
    }
    char text[kFormatBufferBytes];
    st = formatDateTime(info, y, m, d, h, mi, s, style, text, static_cast<int32_t>(sizeof(text)));
    if (st == XG_OK) {
        st = deliver(text, buf, cap, len);
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgLocale_RegisterChangeCallback(XgLocale locale, XgLocaleChangedFn fn, void* user) {
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveLocale(locale, &slot);
    if (st == XG_OK) {
        slot->locale.callback = fn;
        slot->locale.callbackUser = user;
        slot->locale.hasCallback = (fn != nullptr);
    }
    XgI_App_Unlock();
    return st;
}
