//==============================================================================
//  XGUI — 示例支撑层
//------------------------------------------------------------------------------
//  文件:   TextStore.h
//  模块:   examples/support（支撑层） / textstore（文本存储）
//  职责:   UTF-8 文本的加载/保存、行索引、换行符规范化、BOM 处理
//  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
//------------------------------------------------------------------------------
//  说明:
//      **换行符规范化**：Windows 的 `\r\n`、旧 Mac 的 `\r`、Unix 的 `\n`
//      三种都存在。若不规范化，行索引会与显示行数不符——表现为
//      "编辑器里行号跳格"、"状态栏行号比实际多"这类诡异 bug。
//      规范化在**加载时**做一次，之后内部一律 `\n`；保存时按平台默认写出。
//
//      **BOM 处理**：UTF-8 BOM（EF BB BF）若不剥离，会成为第 0 行的
//      第一个字符，表现为"文件第一行开头有个看不见的字符"，
//      且任何精确匹配都会失败。
//
//      **行索引是"起始偏移 + 长度"而非"字符串"**：大文档下，
//      按行存字符串会复制整份内容；只存偏移则内存与文件大小同阶。
//------------------------------------------------------------------------------
#ifndef XGUI_EXAMPLES_SUPPORT_TEXTSTORE_H
#define XGUI_EXAMPLES_SUPPORT_TEXTSTORE_H

#include <cstdint>
#include <string>
#include <vector>

#include "FileIO.h"

namespace xgsupport {

/// 一行在缓冲区中的位置。
struct LineRef {
    size_t begin;  ///< 起始字节偏移
    size_t end;    ///< 结束字节偏移（不含行尾符）
};

/// 文本的换行符风格。
enum class NewlineStyle {
    Lf,     ///< Unix（\n）
    CrLf,   ///< Windows（\r\n）
    Cr,     ///< 经典 Mac（\r）
    Mixed   ///< 混合（加载时会被规范化）
};

/// UTF-8 文本缓冲区：行索引 + 换行符规范化 + BOM 处理。
class TextStore {
public:
    TextStore() = default;

    /// 从文件加载（自动做 BOM 剥离与换行符规范化）。
    IoStatus LoadFile(const std::string& path);

    /// 直接设置内容（自动做 BOM 剥离与换行符规范化）。
    void SetText(const std::string& text);

    /// 取规范化后的全文（不含 BOM，换行符一律 `\n`）。
    const std::string& Text() const { return text_; }

    /// 取行数（末尾有空行时也计入，与编辑器显示一致）。
    size_t LineCount() const { return lines_.size(); }

    /// 取第 index 行的内容（不含行尾符）；越界返回空串。
    std::string Line(size_t index) const;

    /// 取第 index 行在全文中的字节区间。
    LineRef LineRange(size_t index) const;

    /// 取行号（从 0 起）对应的字节偏移；越界返回 text_.size()。
    size_t OffsetOfLine(size_t index) const;

    /// 取给定字节偏移所在的行号。
    size_t LineOfOffset(size_t offset) const;

    /// 取全文字节数。
    size_t Size() const { return text_.size(); }

    /// 记录加载时的原始换行符风格（保存时据此还原）。
    NewlineStyle DetectedNewline() const { return newline_; }

    /// 按检测到的风格写回文件（不检测则用平台默认）。
    IoStatus SaveFile(const std::string& path) const;

    /// 按指定风格写回文件。
    IoStatus SaveFileAs(const std::string& path, NewlineStyle style) const;

    /// 校验 UTF-8 合法性。
    ///
    /// @param[out] badOffset 首个非法字节的偏移（合法时为 npos）。
    /// @return true 表示全文是合法 UTF-8。
    ///
    /// 合法性必须在进入文本层**之前**检查——否则非法序列会让
    /// UTF-8 长度计算得出错误的字符数，进而破坏选区与光标位置。
    bool ValidateUtf8(size_t& badOffset) const;

private:
    /// 重建行索引。
    void RebuildIndex();

    std::string  text_;
    std::vector<LineRef> lines_;
    NewlineStyle newline_ = NewlineStyle::Lf;
};

/// 写文件时把 `\n` 转成目标风格的行尾符。
std::string ApplyNewline(const std::string& text, NewlineStyle style);

} // namespace xgsupport

#endif // XGUI_EXAMPLES_SUPPORT_TEXTSTORE_H
