/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AppLang.h
 *  模块:   app（L9 应用与扩展） / internal（语言规则表）
 *  职责:   L9 内置的最小语言集（方向/日历/光标策略/伸缩/复数/数字格式）的查询契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：只在本层（App）内可见。本层不内置完整 CLDR：
 *      21 篇 §1.4 明写"本篇不内置完整的 CLDR 数据（那是一大坨数据与许可问题），
 *      只定义数据格式与求值接口"。故本层只内置最小默认集（英文 + 简体中文 + 若
 *      干区域变体），其余语言由宿主经资源包提供 ⇒ 查不到时返回 `XG_NOT_FOUND`
 *      （不猜、不回落成英文：悄悄回落会让"翻译缺失"变成"翻译错了"，后者更难发
 *      现）。
 *
 *      **复数规则用 CLDR 关键类别**：ZERO/ONE/TWO/FEW/MANY/OTHER 六类，缺形态
 *      时回落到 OTHER（21 篇 §5.1 规则 3）。光标策略的取值口径：本层返回"光标
 *      前进方向"——RTL 语言的阅读方向是 RTL，光标随之在 RTL 方向上前进（公共头
 *      注记"RTL 语言的插入符方向与逻辑方向相反"描述的是视觉上光标向左移动的编
 *      辑体验；本层的取值必须能同时表达 LTR 与 RTL 两种情形，故取"光标前进方
 *      向 = 语言方向"，口径差异见交付报告）。
 *
 *      **查找按"最具体优先"**：标签先按 BCP 47 拆成（语言/文字/区域），再在表
 *      里选"文字与区域都相符或为通配"的最具体条目 ⇒ `zh-Hans-CN` 命中
 *      `zh-Hans-CN`，`zh-XX` 命中 `zh`。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/apptypes（仅本层可见）
 *  导出:   XgAppLangInfo、XgI_LangFind/XgI_LangDefault/XgI_LangIsWellFormed、
 *          XgI_LangPlural
 *  不变量: 表内条目的语言子标签非空；复数规则对任何输入恒返回合法类别
 *  线程:   immutable（只读静态表，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：内置语言规则表）
 *      2026-10-23  rev2  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *============================================================================*/
#ifndef XGUI_APP_INTERNAL_APPLANG_H
#define XGUI_APP_INTERNAL_APPLANG_H

#include "AppTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 日期分量顺序
#define XG_APP_DATE_YMD 0  ///< 年-月-日
#define XG_APP_DATE_DMY 1  ///< 日-月-年
#define XG_APP_DATE_MDY 2  ///< 月-日-年

/// 复数规则标识（表内索引；规则本体见 `XgI_LangPlural`）
#define XG_APP_PLURAL_EN    0u  ///< 英文型：1 → one，其余 → other
#define XG_APP_PLURAL_FR    1u  ///< 法文型：0/1 → one，其余 → other
#define XG_APP_PLURAL_OTHER 2u  ///< 东亚型：恒 other
#define XG_APP_PLURAL_AR    3u  ///< 阿拉伯型：zero/one/two/few/many/other
#define XG_APP_PLURAL_RU    4u  ///< 斯拉夫型：one/few/many/other
#define XG_APP_PLURAL_HE    5u  ///< 希伯来型：one/two/other
#define XG_APP_PLURAL_PL    6u  ///< 波兰型：one/few/many/other

/// 语言规则条目（静态表；字符串为字面量，永久有效）
typedef struct XgAppLangInfo {
    const char* tag;         ///< 规范标签（如 "zh-Hans-CN"）
    const char* lang;        ///< 语言子标签（如 "zh"）
    const char* script;      ///< 文字子标签（可空）
    const char* region;      ///< 区域子标签（可空）
    int32_t     direction;   ///< 方向（XG_DIRECTION_*）
    const char* calendar;    ///< 日历系统标识（如 "gregorian"）
    int32_t     caretPolicy; ///< 光标前进方向（XG_DIRECTION_*）
    int32_t     textStretch; ///< 默认文本伸缩策略（XG_STRETCH_*）
    uint32_t    pluralRule;  ///< 复数规则标识（XG_APP_PLURAL_*）
    const char* decimalSep;  ///< 小数分隔符
    const char* groupSep;    ///< 千位分隔符
    uint32_t    groupSize;   ///< 千位分组位数
    int32_t     dateOrder;   ///< 日期分量顺序（XG_APP_DATE_*）
    int32_t     hourCycle;   ///< 时制（0 = 24 小时制，1 = 12 小时制）
} XgAppLangInfo;

/**
 * @brief 按 BCP 47 标签查语言规则（**最具体优先**）。[INTERNAL]
 * @param[in] tag 语言标签（UTF-8）。
 * @return 命中的规则条目；未命中返回 NULL。
 * @note 标签可含（语言 / 文字 / 区域）子标签；未给出的部分按通配处理。
 */
const XgAppLangInfo* XgI_LangFind(const char* tag);

/**
 * @brief 取默认语言规则（内置表的兜底条目）。[INTERNAL]
 * @return 默认规则条目（恒非 NULL）。
 */
const XgAppLangInfo* XgI_LangDefault(void);

/**
 * @brief 判断标签是否**格式合法**（区分"格式非法"与"未知语言"）。[INTERNAL]
 * @param[in] tag 语言标签（UTF-8）。
 * @return true 表示格式合法。
 * @note 合法但未收录 ⇒ `XgI_LangFind` 返回 NULL ⇒ 上层报 XG_NOT_FOUND；
 *       格式非法 ⇒ 上层报 XG_BAD_PARAM（公共头要求二者可区分）。
 */
bool XgI_LangIsWellFormed(const char* tag);

/**
 * @brief 求某个数在某语言下的复数类别。[INTERNAL]
 * @param[in] lang 语言规则条目（可空 ⇒ 用默认条目）。
 * @param[in] n    数量。
 * @return 复数类别（XgPluralCategory 值；恒为合法类别）。
 */
int32_t XgI_LangPlural(const XgAppLangInfo* lang, double n);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* XGUI_APP_INTERNAL_APPLANG_H */
