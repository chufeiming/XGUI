/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Regex.h
 *  模块:   component（可选高级控件库） / internal / regex（正则引擎）
 *  职责:   正则子集的编译与匹配（Thompson NFA + 并行状态集模拟）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Component 层的 Internal 私有头**：禁止被任何公共头 include
 *      （17 篇 §1）。它只在 `src/Component/` 内可见。
 *
 *      **为什么自带一个正则引擎**：查找替换的"正则开关"是正则**机制**而不是
 *      业务语义（26 篇 §0.1 的推论 1：token 着色规则同理，规则是数据）。核心
 *      库不依赖任何第三方正则库（核心零外部运行时依赖），故此处实现一个
 *      **够用且可控**的子集，而不是引入 PCRE 之类的依赖。
 *
 *      **为什么是 NFA 而不是回溯**：回溯在病态输入上是指数级的（"炸弹输入"，
 *      12 篇 §3）；NFA 模拟的复杂度是**线性于文本长度**的。代价是不支持回溯
 *      特有的语义（如反向引用、环视）——本子集本来就不支持它们。
 *
 *      **禁递归**：解析、编译与模拟全部用**显式栈/显式数组**实现 ⇒ 无栈深
 *      风险，且满足 lint 的 L018（禁递归）。
 *
 *      **支持的语法子集**：
 *        · 字面字符、`.`（任意非换行字符）；
 *        · 字符类 `[abc]`、`[a-z]`、`[^abc]`（取反）；
 *        · 转义 `\d \D \w \W \s \S` 与 `\. \\ \n \t` 等；
 *        · 量词 `*`（0 次以上）、`+`（1 次以上）、`?`（0 或 1 次）；
 *        · 分组 `(...)` 与分支 `|`；
 *        · 锚点 `^`（文本开头）、`$`（文本结尾）。
 *      **不支持**（按"非法模式"报错，不静默降级）：反向引用、环视、`{n,m}`
 *      计数重复、Unicode 类别（`\p{...}`）、多行模式。
 *
 *      **左优先语义**：同一起点下，**先出现的分支优先**（与 Perl 一致：
 *      `a|ab` 匹配 "ab" 得到 "a"）；多个起点中，**最靠左的起点优先**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status（仅允许向下依赖）
 *  导出:   namespace xgcomp { RegexOp, RegexInst, RegexProgram, regexCompile,
 *                            regexSearch }
 *  不变量: 编译产物的状态数 <= XG_REGEX_MAX_STATES；匹配结果满足
 *          outStart <= outEnd <= 文本长度
 *  线程:   无状态（编译与匹配都是纯函数；调用方保证同一程序不被并发改写）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *============================================================================*/
#ifndef XGUI_COMPONENT_FINDREPLACE_REGEX_H
#define XGUI_COMPONENT_FINDREPLACE_REGEX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"

namespace xgcomp {

/// 正则程序的最大状态数（模式过长或过于复杂时返回 XG_OVERFLOW）。
constexpr int32_t kRegexMaxStates = 256;

/// 正则程序的最大模式长度（含结尾 NUL）。
constexpr int32_t kRegexMaxPattern = 128;

/// 正则指令类型。
enum class RegexOp : uint8_t {
    Char,   ///< 匹配一个具体字符（ch）
    Any,    ///< 匹配任意一个字符（非换行）
    Class,  ///< 匹配属于字符类的字符（cls 位图）
    Split,  ///< 无消耗分支（out1 优先，out2 次之）
    Jmp,    ///< 无消耗跳转（out）
    Match,  ///< 匹配成功（无消耗）
    Bol,    ///< 文本开头锚点（无消耗）
    Eol     ///< 文本结尾锚点（无消耗）
};

/// 正则指令（Thompson NFA 的一条状态）。
struct RegexInst {
    RegexOp   op;     ///< 指令类型
    uint8_t   ch;     ///< Char 指令的字符
    uint8_t   cls[32]; ///< Class 指令的 256 位字符位图
    int32_t   out;    ///< Char/Any/Class 的后继、Jmp 的目标、Split 的第一分支
    int32_t   out2;   ///< Split 的第二分支
};

/// 已编译的正则程序（定长状态数组；POD ⇒ 可 memset 初始化）。
struct RegexProgram {
    int32_t  count;                       ///< 状态数
    int32_t  start;                       ///< 起始状态（搜索的注入点）
    bool     foldCase;                    ///< 是否忽略大小写
    RegexInst inst[kRegexMaxStates];      ///< 状态数组
};

/**
 * @brief 编译正则模式。
 * @param[in]  pattern  模式文本（不可空）。
 * @param[in]  foldCase true ⇒ 匹配时忽略大小写。
 * @param[out] out      编译产物（不可空；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM pattern 或 out 为空。
 * @retval XG_BAD_PARAM 模式非法（未闭合的括号/方括号、悬空的量词、越界的
 *                 转义、用了不支持的语法）。
 * @retval XG_OVERFLOW 模式过长或过于复杂。
 */
XgStatus regexCompile(const char* pattern, bool foldCase, RegexProgram* out);

/**
 * @brief 在文本中搜索最靠左的匹配。
 * @param[in]  prog     已编译的程序（不可空）。
 * @param[in]  text     文本（不可空）。
 * @param[in]  textLen  文本长度（字节）。
 * @param[in]  from     起始偏移（> textLen ⇒ 无匹配）。
 * @param[out] outStart 匹配起点（不可空）。
 * @param[out] outEnd   匹配终点（不含；不可空）。
 * @return bool 找到匹配返回 true。
 */
bool regexSearch(const RegexProgram* prog, const char* text, size_t textLen, size_t from,
                 size_t* outStart, size_t* outEnd);

}  // namespace xgcomp

#endif /* XGUI_COMPONENT_FINDREPLACE_REGEX_H */
