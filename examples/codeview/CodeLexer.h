/*==============================================================================
 *  XGUI — 示例应用：codeview（代码编辑器）
 *------------------------------------------------------------------------------
 *  文件:   CodeLexer.h
 *  模块:   examples（示例应用） / codeview / model（私有业务模型）
 *  职责:   自研最小词法规则集（关键字/字符串/注释/数字/标识符）、括号匹配、缩进宽度
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **着色规则是"数据"不是"机制"**（26 篇 §2.4）：排版、增量布局、token 化
 *      接口归 Component 的 CodeEditor；**具体的词法规则集是本示例私有的业务
 *      数据**（关键字表、注释风格、字符串风格）——换个语言就换一套规则。
 *
 *      **跨行注释状态必须由调用方持有**：词法回调是**逐行**调用的（行文本借用），
 *      "当前是否在块注释里"是跨行状态 ⇒ 词法器对象持有它（Component 只管回调）。
 *
 *      **全程无递归**：词法扫描是单趟循环；括号匹配用显式栈。
 *------------------------------------------------------------------------------
 *  依赖:   C++ 标准库（无引擎依赖）
 *  导出:   codeview::TokenKind、codeview::TokenSpan、codeview::Lexer
 *  不变量: 词法输出的 token 区间**按起点升序且互不重叠**，覆盖整行
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E5 示例批次 B4：codeview 私有业务模型）
 *============================================================================*/
#ifndef XGUI_EXAMPLES_CODEVIEW_CODELEXER_H
#define XGUI_EXAMPLES_CODEVIEW_CODELEXER_H

#include <cstdint>
#include <string>
#include <vector>

namespace codeview {

/// token 类别（**本示例的着色规则**；整数即着色索引）。
enum class TokenKind : int32_t {
    Plain = 0,      ///< 空白/其它
    Keyword = 1,    ///< 关键字
    String = 2,     ///< 字符串/字符字面量
    Comment = 3,    ///< 注释
    Number = 4,     ///< 数字
    Identifier = 5, ///< 标识符
    Punct = 6       ///< 标点
};

/// token 类别名（快照与断言用）。
inline const char* TokenKindText(TokenKind kind) {
    switch (kind) {
        case TokenKind::Plain: return "plain";
        case TokenKind::Keyword: return "keyword";
        case TokenKind::String: return "string";
        case TokenKind::Comment: return "comment";
        case TokenKind::Number: return "number";
        case TokenKind::Identifier: return "identifier";
        case TokenKind::Punct: return "punct";
        default: return "unknown";
    }
}

/// token 区间（**字节**列偏移；与 Component 的 `XgCodeToken` 同口径）。
struct TokenSpan {
    int32_t start = 0;   ///< 起始列（字节）
    int32_t length = 0;  ///< 长度（字节）
    TokenKind kind = TokenKind::Plain;
};

/// 自研最小词法器（C 风格）。
class Lexer {
public:
    /// 设定关键字表。
    void SetKeywords(const std::vector<std::string>& keywords) { keywords_ = keywords; }
    /// 关键字数。
    size_t KeywordCount() const { return keywords_.size(); }
    /// 是否处于块注释中（跨行状态）。
    bool InBlockComment() const { return inBlockComment_; }
    /// 重置跨行状态。
    void Reset() { inBlockComment_ = false; }

    /**
     * @brief 对一行做词法分析。
     * @param[in]  line      行文本。
     * @param[in]  length    行长度（字节）。
     * @param[out] out       token 区间（按起点升序、互不重叠、覆盖整行）。
     * @note 逐行调用；块注释状态跨行保持（调用方持有本对象）。
     */
    void Tokenize(const char* line, int32_t length, std::vector<TokenSpan>* out) {
        if (out == nullptr) {
            return;
        }
        out->clear();
        if (line == nullptr || length <= 0) {
            return;
        }
        int32_t i = 0;
        int32_t plainStart = 0;
        while (i < length) {
            const char c = line[i];
            if (inBlockComment_) {
                const int32_t end = FindBlockCommentEnd(line, length, i);
                if (end < 0) {
                    /* 本行仍未闭合 ⇒ 整行是注释。 */
                    PushSpan(out, plainStart, i - plainStart, TokenKind::Plain);
                    PushSpan(out, i, length - i, TokenKind::Comment);
                    i = length;
                    plainStart = i;
                    continue;
                }
                inBlockComment_ = false;
                PushSpan(out, plainStart, i - plainStart, TokenKind::Plain);
                PushSpan(out, i, end - i, TokenKind::Comment);
                i = end;
                plainStart = i;
                continue;
            }
            if (c == '/' && i + 1 < length && line[i + 1] == '/') {
                PushSpan(out, plainStart, i - plainStart, TokenKind::Plain);
                PushSpan(out, i, length - i, TokenKind::Comment);
                i = length;
                plainStart = i;
                continue;
            }
            if (c == '/' && i + 1 < length && line[i + 1] == '*') {
                PushSpan(out, plainStart, i - plainStart, TokenKind::Plain);
                const int32_t end = FindBlockCommentEnd(line, length, i);
                if (end < 0) {
                    /* 未闭合 ⇒ 跨行注释（状态带到下一行）。 */
                    inBlockComment_ = true;
                    PushSpan(out, i, length - i, TokenKind::Comment);
                    i = length;
                    plainStart = i;
                    continue;
                }
                PushSpan(out, i, end - i, TokenKind::Comment);
                i = end;
                plainStart = i;
                continue;
            }
            if (c == '"' || c == '\'') {
                const int32_t end = FindStringEnd(line, length, i, c);
                PushSpan(out, plainStart, i - plainStart, TokenKind::Plain);
                PushSpan(out, i, end - i, TokenKind::String);
                i = end;
                plainStart = i;
                continue;
            }
            if (c >= '0' && c <= '9') {
                int32_t j = i;
                while (j < length && ((line[j] >= '0' && line[j] <= '9') || line[j] == '.' ||
                                      line[j] == 'x' || line[j] == 'X' ||
                                      (line[j] >= 'a' && line[j] <= 'f') ||
                                      (line[j] >= 'A' && line[j] <= 'F'))) {
                    ++j;
                }
                PushSpan(out, plainStart, i - plainStart, TokenKind::Plain);
                PushSpan(out, i, j - i, TokenKind::Number);
                i = j;
                plainStart = i;
                continue;
            }
            if (IsIdentStart(c)) {
                int32_t j = i;
                while (j < length && IsIdentPart(line[j])) {
                    ++j;
                }
                const std::string word(line + i, static_cast<size_t>(j - i));
                PushSpan(out, plainStart, i - plainStart, TokenKind::Plain);
                PushSpan(out, i, j - i, IsKeyword(word) ? TokenKind::Keyword
                                                        : TokenKind::Identifier);
                i = j;
                plainStart = i;
                continue;
            }
            if (c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}' ||
                c == ';' || c == ',' || c == '+' || c == '-' || c == '*' || c == '/' ||
                c == '=' || c == '<' || c == '>' || c == '!' || c == '&' || c == '|' ||
                c == ':' || c == '.' || c == '?') {
                PushSpan(out, plainStart, i - plainStart, TokenKind::Plain);
                PushSpan(out, i, 1, TokenKind::Punct);
                ++i;
                plainStart = i;
                continue;
            }
            ++i;  /* 其它字符归入 plain。 */
        }
        PushSpan(out, plainStart, length - plainStart, TokenKind::Plain);
    }

    /**
     * @brief 括号匹配（按**层级**配对；无递归）。
     * @param[in]  text     文本。
     * @param[in]  offset   起始偏移（必须是括号）。
     * @param[out] outMatch 匹配括号偏移（失败时不写）。
     * @return true 表示找到匹配。
     * @note ⚠ **不能用"栈 + 遇到闭括号就弹出"**来找**外层**括号的配对：那会把
     *   内层括号误配给外层（"foo(bar(baz))" 的 '(' 会配到第一个 ')'）⇒ 本实现
     *   用**相对深度**判定："深度回到 0 时的第一个闭括号"才是查询括号的配对。
     */
    static bool MatchBracket(const std::string& text, int32_t offset, int32_t* outMatch) {
        if (offset < 0 || offset >= static_cast<int32_t>(text.size())) {
            return false;
        }
        const char open = text[static_cast<size_t>(offset)];
        if (!IsOpen(open) && !IsClose(open)) {
            return false;
        }
        std::vector<bool> code;
        BuildCodeMask(text, &code);
        const int32_t length = static_cast<int32_t>(text.size());
        if (IsOpen(open)) {
            int32_t depth = 0;
            for (int32_t i = offset + 1; i < length; ++i) {
                if (!code[static_cast<size_t>(i)]) {
                    continue;
                }
                const char c = text[static_cast<size_t>(i)];
                if (IsOpen(c)) {
                    ++depth;
                    continue;
                }
                if (IsClose(c)) {
                    if (depth == 0) {
                        if (outMatch != nullptr) {
                            *outMatch = i;
                        }
                        return true;
                    }
                    --depth;
                }
            }
            return false;
        }
        /* 反向：闭括号 ⇒ 向前找它的开括号。 */
        int32_t depth = 0;
        for (int32_t i = offset - 1; i >= 0; --i) {
            if (!code[static_cast<size_t>(i)]) {
                continue;
            }
            const char c = text[static_cast<size_t>(i)];
            if (IsClose(c)) {
                ++depth;
                continue;
            }
            if (IsOpen(c)) {
                if (depth == 0) {
                    if (outMatch != nullptr) {
                        *outMatch = i;
                    }
                    return true;
                }
                --depth;
            }
        }
        return false;
    }

    /**
     * @brief 标出"属于代码"的位置（跳过字符串/字符字面量/注释）。
     * @param[in]  text 文本。
     * @param[out] mask  掩码（true = 代码）。
     * @note 括号匹配**必须**跳过字面量：字符串里的 '{' 不是括号（本次实测踩中：
     *   `"if (a[i] == '{') {"` 里的字面量括号把配对算歪了）。
     */
    static void BuildCodeMask(const std::string& text, std::vector<bool>* mask) {
        if (mask == nullptr) {
            return;
        }
        const int32_t length = static_cast<int32_t>(text.size());
        mask->assign(static_cast<size_t>(length), true);
        int32_t i = 0;
        while (i < length) {
            const char c = text[static_cast<size_t>(i)];
            if (c == '/' && i + 1 < length && text[static_cast<size_t>(i + 1)] == '/') {
                for (int32_t k = i; k < length; ++k) {
                    (*mask)[static_cast<size_t>(k)] = false;
                }
                break;
            }
            if (c == '/' && i + 1 < length && text[static_cast<size_t>(i + 1)] == '*') {
                int32_t k = i;
                for (; k < length; ++k) {
                    (*mask)[static_cast<size_t>(k)] = false;
                    if (k + 1 < length && text[static_cast<size_t>(k)] == '*' &&
                        text[static_cast<size_t>(k + 1)] == '/') {
                        (*mask)[static_cast<size_t>(k + 1)] = false;
                        ++k;
                        break;
                    }
                }
                i = k + 1;
                continue;
            }
            if (c == '"' || c == '\'') {
                const int32_t end = FindStringEnd(text.c_str(), length, i, c);
                for (int32_t k = i; k < end; ++k) {
                    (*mask)[static_cast<size_t>(k)] = false;
                }
                i = end;
                continue;
            }
            ++i;
        }
    }

    /// 行缩进宽度（空格数；制表符按 4 计）。
    static int32_t IndentWidth(const std::string& line) {
        int32_t width = 0;
        for (const char c : line) {
            if (c == ' ') {
                ++width;
            } else if (c == '\t') {
                width += 4;
            } else {
                break;
            }
        }
        return width;
    }

private:
    /// 追加 token（空区间不追加）。
    static void PushSpan(std::vector<TokenSpan>* out, int32_t start, int32_t length,
                          TokenKind kind) {
        if (length <= 0) {
            return;
        }
        TokenSpan span;
        span.start = start;
        span.length = length;
        span.kind = kind;
        out->push_back(span);
    }

    /// 找块注释结束位置（**未闭合返回 -1**；"恰好在行尾闭合"是已闭合）。
    static int32_t FindBlockCommentEnd(const char* line, int32_t length, int32_t from) {
        for (int32_t i = from; i + 1 < length; ++i) {
            if (line[i] == '*' && line[i + 1] == '/') {
                return i + 2;
            }
        }
        return -1;
    }

    /// 找字符串结束位置（含引号；未闭合则到行尾）。
    static int32_t FindStringEnd(const char* line, int32_t length, int32_t from, char quote) {
        for (int32_t i = from + 1; i < length; ++i) {
            if (line[i] == '\\') {
                ++i;
                continue;
            }
            if (line[i] == quote) {
                return i + 1;
            }
        }
        return length;
    }

    /// 是否为标识符首字符。
    static bool IsIdentStart(char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
    }
    /// 是否为标识符续字符。
    static bool IsIdentPart(char c) {
        return IsIdentStart(c) || (c >= '0' && c <= '9');
    }
    /// 是否为左括号。
    static bool IsOpen(char c) { return c == '(' || c == '[' || c == '{'; }
    /// 是否为右括号。
    static bool IsClose(char c) { return c == ')' || c == ']' || c == '}'; }
    /// 是否为关键字。
    bool IsKeyword(const std::string& word) const {
        for (const std::string& keyword : keywords_) {
            if (keyword == word) {
                return true;
            }
        }
        return false;
    }

    std::vector<std::string> keywords_;
    bool inBlockComment_ = false;
};

}  // namespace codeview

#endif /* XGUI_EXAMPLES_CODEVIEW_CODELEXER_H */
