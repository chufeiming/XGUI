/*==============================================================================
 *  XGUI — 示例应用：wordpad（文档编辑器）
 *------------------------------------------------------------------------------
 *  文件:   RichDoc.h
 *  模块:   examples（示例应用） / wordpad / model（私有业务模型）
 *  职责:   富文本文档：段落序列 + 字符样式区间（run）+ 嵌入对象表 + 分页 + RTF/HTML 导出
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **富文本模型是本应用私有的业务语义**（26 篇 §5.3）："段落 + run + 嵌入对象
 *      表"是文档应用的领域模型——引擎与 Component 都不知道"加粗到哪几个字"是什么。
 *
 *      **与纯文本文档共用底层编辑核心**（26 篇 §5.2）：纯文本编辑（光标/选区/
 *      撤销栈/IME/查找替换）复用 `examples/textpad/TextDocument.h`——本文件
 *      **不含**任何编辑原语，只做**富文本结构**与**导出**。
 *
 *      **导出只出不进**（26 篇 §10 Q3）：RTF/HTML 导出是本示例的最小自研；
 *      **导入不在范围**。
 *
 *      **run 的坐标系是"段落内字符偏移"**：段落文本里的第 k 个字符（**按字符数，
 *      不是字节数**）——中英混排下这是唯一能让人读懂的坐标。
 *------------------------------------------------------------------------------
 *  依赖:   C++ 标准库（无引擎依赖）
 *  导出:   wordpad::CharStyle、wordpad::Run、wordpad::Paragraph、
 *          wordpad::EmbeddedObject、wordpad::RichDoc
 *  不变量: · 同一段落内的 run 区间互不重叠、按起点升序；
 *          · run 的字符偏移以段落文本的**字符数**为界
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E5 示例批次 B4：wordpad 私有业务模型）
 *============================================================================*/
#ifndef XGUI_EXAMPLES_WORDPAD_RICHDOC_H
#define XGUI_EXAMPLES_WORDPAD_RICHDOC_H

#include <cstdint>
#include <string>
#include <vector>

namespace wordpad {

/// 字符样式（**本示例的富文本语义**）。
struct CharStyle {
    bool bold = false;              ///< 加粗
    bool italic = false;            ///< 倾斜
    bool underline = false;         ///< 下划线
    int32_t sizePt = 12;            ///< 字号（磅）
    std::string color = "#000000";  ///< 颜色（十六进制 RGB）
};

/// 字符样式区间（run）：段落内的一段连续文本共享一份样式。
struct Run {
    int32_t start = 0;   ///< 起始字符偏移（段落内）
    int32_t length = 0;  ///< 长度（字符数）
    CharStyle style;    ///< 样式
};

/// 段落对齐。
enum class Align : int32_t {
    Left = 0,     ///< 左对齐
    Center = 1,  ///< 居中
    Right = 2,   ///< 右对齐
    Justify = 3  ///< 两端对齐
};

/// 段落。
struct Paragraph {
    std::string text;            ///< 段落文本
    std::vector<Run> runs;       ///< 字符样式区间（按起点升序、互不重叠）
    Align align = Align::Left;   ///< 对齐
    int32_t indentPt = 0;        ///< 左缩进（磅）
    int32_t objectId = -1;       ///< 嵌入对象 id（-1 = 无）
};

/// 嵌入对象（图片等）。
struct EmbeddedObject {
    int32_t id = 0;             ///< 对象 id
    std::string kind;           ///< 种类（"image"）
    std::string path;           ///< 资源路径
    int32_t widthPt = 0;        ///< 宽（磅）
    int32_t heightPt = 0;       ///< 高（磅）
};

/// 富文本文档。
class RichDoc {
public:
    /// 加段落（返回段落下标）。
    int32_t AddParagraph(const std::string& text, Align align = Align::Left) {
        Paragraph paragraph;
        paragraph.text = text;
        paragraph.align = align;
        paragraphs_.push_back(paragraph);
        return static_cast<int32_t>(paragraphs_.size()) - 1;
    }

    /**
     * @brief 加一个字符样式区间（run）。
     * @return true 表示成功（越界/重叠/空区间 ⇒ 失败）。
     */
    bool AddRun(int32_t paragraphIndex, int32_t start, int32_t length,
                const CharStyle& style) {
        Paragraph* paragraph = MutableParagraph(paragraphIndex);
        if (paragraph == nullptr || length <= 0) {
            return false;
        }
        const int32_t charCount = CharCount(paragraph->text);
        if (start < 0 || start + length > charCount) {
            return false;  // 越界
        }
        for (const Run& run : paragraph->runs) {
            if (start < run.start + run.length && run.start < start + length) {
                return false;  // 与已有 run 重叠
            }
        }
        Run run;
        run.start = start;
        run.length = length;
        run.style = style;
        paragraph->runs.push_back(run);
        /* 保持按起点升序。 */
        for (size_t i = 1; i < paragraph->runs.size(); ++i) {
            for (size_t k = i; k > 0 && paragraph->runs[k].start < paragraph->runs[k - 1].start;
                 --k) {
                const Run tmp = paragraph->runs[k];
                paragraph->runs[k] = paragraph->runs[k - 1];
                paragraph->runs[k - 1] = tmp;
            }
        }
        return true;
    }

    /// 加嵌入对象（返回对象 id）。
    int32_t AddObject(const std::string& kind, const std::string& path, int32_t widthPt,
                      int32_t heightPt) {
        EmbeddedObject object;
        object.id = static_cast<int32_t>(objects_.size());
        object.kind = kind;
        object.path = path;
        object.widthPt = widthPt;
        object.heightPt = heightPt;
        objects_.push_back(object);
        return object.id;
    }

    /// 把嵌入对象挂到段落上。
    bool AttachObject(int32_t paragraphIndex, int32_t objectId) {
        Paragraph* paragraph = MutableParagraph(paragraphIndex);
        if (paragraph == nullptr || GetObject(objectId) == nullptr) {
            return false;
        }
        paragraph->objectId = objectId;
        return true;
    }

    /// 段落数。
    int32_t ParagraphCount() const { return static_cast<int32_t>(paragraphs_.size()); }
    /// 嵌入对象数。
    int32_t ObjectCount() const { return static_cast<int32_t>(objects_.size()); }
    /// run 总数。
    int32_t RunCount() const {
        int32_t count = 0;
        for (const Paragraph& paragraph : paragraphs_) {
            count += static_cast<int32_t>(paragraph.runs.size());
        }
        return count;
    }
    /// 取段落（越界返回 nullptr）。
    const Paragraph* GetParagraph(int32_t index) const {
        if (index < 0 || index >= ParagraphCount()) {
            return nullptr;
        }
        return &paragraphs_[static_cast<size_t>(index)];
    }
    /// 取对象（越界返回 nullptr）。
    const EmbeddedObject* GetObject(int32_t id) const {
        if (id < 0 || id >= ObjectCount()) {
            return nullptr;
        }
        return &objects_[static_cast<size_t>(id)];
    }

    /// 纯文本全文（段落以 '\n' 分隔；嵌入对象以 U+FFFC 占位）。
    std::string PlainText() const {
        std::string text;
        for (size_t i = 0; i < paragraphs_.size(); ++i) {
            if (i > 0) {
                text += "\n";
            }
            text += paragraphs_[i].text;
            if (paragraphs_[i].objectId >= 0) {
                text += "\xEF\xBF\xBC";  // U+FFFC 对象替换符
            }
        }
        return text;
    }

    /// 段落的字符数（**字符数**，不是字节数——中英混排的坐标系）。
    static int32_t CharCount(const std::string& text) {
        int32_t count = 0;
        for (size_t i = 0; i < text.size();) {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            int32_t width = 1;
            if ((c & 0xE0u) == 0xC0u) {
                width = 2;
            } else if ((c & 0xF0u) == 0xE0u) {
                width = 3;
            } else if ((c & 0xF8u) == 0xF0u) {
                width = 4;
            }
            i += static_cast<size_t>(width);
            ++count;
        }
        return count;
    }

    /**
     * @brief 分页（按每页行数把段落切页）。
     * @param[in] linesPerPage 每页行数（须 > 0）。
     * @return 页数（0 = 参数非法）。
     * @note 一个段落**不可拆分**（段落级分页；行内分页是排版层的活）。
     */
    int32_t Paginate(int32_t linesPerPage) const {
        if (linesPerPage <= 0) {
            return 0;
        }
        const int32_t count = ParagraphCount();
        if (count == 0) {
            return 0;
        }
        /* 向上取整（段落数恰为整页倍数时**不**多算一页）。 */
        return (count + linesPerPage - 1) / linesPerPage;
    }

    /// 分页后每页的段落数（用于导出与断言）。
    std::vector<int32_t> PageParagraphCounts(int32_t linesPerPage) const {
        std::vector<int32_t> counts;
        if (linesPerPage <= 0) {
            return counts;
        }
        int32_t lines = 0;
        int32_t current = 0;
        for (size_t i = 0; i < paragraphs_.size(); ++i) {
            ++lines;
            ++current;
            if (lines >= linesPerPage) {
                counts.push_back(current);
                lines = 0;
                current = 0;
            }
        }
        if (current > 0) {
            counts.push_back(current);
        }
        return counts;
    }

    /// 导出 HTML（最小自研；只出不进）。
    std::string ExportHtml() const {
        std::string html = "<!DOCTYPE html>\n<html>\n<head><meta charset=\"utf-8\"></head>\n<body>\n";
        for (const Paragraph& paragraph : paragraphs_) {
            html += "<p";
            if (paragraph.align != Align::Left) {
                html += " style=\"text-align:";
                html += AlignText(paragraph.align);
                html += "\"";
            }
            html += ">";
            html += ExportRunsHtml(paragraph);
            if (paragraph.objectId >= 0) {
                const EmbeddedObject* object = GetObject(paragraph.objectId);
                if (object != nullptr) {
                    html += "<img src=\"";
                    html += object->path;
                    html += "\" width=\"";
                    html += std::to_string(object->widthPt);
                    html += "\" height=\"";
                    html += std::to_string(object->heightPt);
                    html += "\">";
                }
            }
            html += "</p>\n";
        }
        html += "</body>\n</html>\n";
        return html;
    }

    /// 导出 RTF（最小自研；只出不进）。
    std::string ExportRtf() const {
        std::string rtf = "{\\rtf1\\ansi\\deff0\n";
        for (const Paragraph& paragraph : paragraphs_) {
            rtf += "\\pard";
            switch (paragraph.align) {
                case Align::Left: rtf += "\\ql"; break;
                case Align::Center: rtf += "\\qc"; break;
                case Align::Right: rtf += "\\qr"; break;
                case Align::Justify: rtf += "\\qj"; break;
            }
            rtf += "\\f0\\fs";
            rtf += std::to_string(paragraph.runs.empty() ? 24 : paragraph.runs.front().style.sizePt * 2);
            rtf += " ";
            rtf += ExportRunsRtf(paragraph);
            rtf += "\\par\n";
        }
        rtf += "}\n";
        return rtf;
    }

private:
    /// 取可写段落（越界返回 nullptr）。
    Paragraph* MutableParagraph(int32_t index) {
        if (index < 0 || index >= ParagraphCount()) {
            return nullptr;
        }
        return &paragraphs_[static_cast<size_t>(index)];
    }

    /// 对齐的稳定文本。
    static const char* AlignText(Align align) {
        switch (align) {
            case Align::Left: return "left";
            case Align::Center: return "center";
            case Align::Right: return "right";
            case Align::Justify: return "justify";
            default: return "left";
        }
    }

    /// 段落内 run 的 HTML（**按字符偏移切片**；UTF-8 多字节需按字符切）。
    static std::string ExportRunsHtml(const Paragraph& paragraph) {
        std::string html;
        int32_t cursor = 0;  // 字符偏移
        for (const Run& run : paragraph.runs) {
            const std::string head = SliceChars(paragraph.text, cursor, run.start);
            html += EscapeHtml(head);
            const std::string body = SliceChars(paragraph.text, run.start, run.start + run.length);
            html += "<span";
            if (run.style.bold) {
                html += " style=\"font-weight:bold\"";
            } else if (run.style.italic) {
                html += " style=\"font-style:italic\"";
            } else if (run.style.underline) {
                html += " style=\"text-decoration:underline\"";
            }
            html += ">";
            html += EscapeHtml(body);
            html += "</span>";
            cursor = run.start + run.length;
        }
        html += EscapeHtml(SliceChars(paragraph.text, cursor, CharCount(paragraph.text)));
        return html;
    }

    /// 段落内 run 的 RTF。
    static std::string ExportRunsRtf(const Paragraph& paragraph) {
        std::string rtf;
        int32_t cursor = 0;
        for (const Run& run : paragraph.runs) {
            rtf += SliceChars(paragraph.text, cursor, run.start);
            rtf += RunPrefixRtf(run.style);
            rtf += EscapeRtf(SliceChars(paragraph.text, run.start, run.start + run.length));
            rtf += "}";
            cursor = run.start + run.length;
        }
        rtf += EscapeRtf(SliceChars(paragraph.text, cursor, CharCount(paragraph.text)));
        return rtf;
    }

    /// RTF 的 run 前缀（{ + 控制字）。
    static std::string RunPrefixRtf(const CharStyle& style) {
        std::string prefix = "{";
        if (style.bold) {
            prefix += "\\b ";
        }
        if (style.italic) {
            prefix += "\\i ";
        }
        if (style.underline) {
            prefix += "\\ul ";
        }
        prefix += "\\fs";
        prefix += std::to_string(style.sizePt * 2);
        prefix += " ";
        return prefix;
    }

    /// 按字符偏移切片（UTF-8 安全）。
    static std::string SliceChars(const std::string& text, int32_t from, int32_t to) {
        int32_t index = 0;
        size_t begin = 0;
        size_t end = text.size();
        for (size_t i = 0; i < text.size();) {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            int32_t width = 1;
            if ((c & 0xE0u) == 0xC0u) {
                width = 2;
            } else if ((c & 0xF0u) == 0xE0u) {
                width = 3;
            } else if ((c & 0xF8u) == 0xF0u) {
                width = 4;
            }
            if (index == from) {
                begin = i;
            }
            if (index == to) {
                end = i;
                break;
            }
            i += static_cast<size_t>(width);
            ++index;
        }
        if (begin > end) {
            return std::string();
        }
        return text.substr(begin, end - begin);
    }

    /// HTML 转义。
    static std::string EscapeHtml(const std::string& text) {
        std::string out;
        for (const char c : text) {
            switch (c) {
                case '&': out += "&amp;"; break;
                case '<': out += "&lt;"; break;
                case '>': out += "&gt;"; break;
                case '"': out += "&quot;"; break;
                default: out.push_back(c); break;
            }
        }
        return out;
    }

    /// RTF 转义（\ { }）。
    static std::string EscapeRtf(const std::string& text) {
        std::string out;
        for (const char c : text) {
            if (c == '\\' || c == '{' || c == '}') {
                out.push_back('\\');
            }
            out.push_back(c);
        }
        return out;
    }

    std::vector<Paragraph> paragraphs_;
    std::vector<EmbeddedObject> objects_;
};

}  // namespace wordpad

#endif /* XGUI_EXAMPLES_WORDPAD_RICHDOC_H */
