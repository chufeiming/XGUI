//==============================================================================
//  XGUI — 示例支撑层
//------------------------------------------------------------------------------
//  文件:   TextStore.cpp
//  模块:   examples/support（支撑层） / textstore（文本存储）
//  职责:   文本加载/保存、行索引、换行符规范化、BOM 处理
//  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
//------------------------------------------------------------------------------
//  说明:
//      **UTF-8 校验按 U+0800..U+FFFF 的经典定义实现**（无代理对、无
//      over-long 编码、无超出 U+10FFFF 的序列）。这比"只检查续字节个数"
//      严格，但足够——GUI 文本层的实际输入都来自正常编辑器。
//------------------------------------------------------------------------------
#include "TextStore.h"

#include <cstring>

namespace xgsupport {
namespace {

constexpr size_t kNpos = static_cast<size_t>(-1);

/// 剥离 UTF-8 BOM（EF BB BF）。
std::string StripBom(const std::string& in) {
    if (in.size() >= 3 &&
        static_cast<uint8_t>(in[0]) == 0xEF &&
        static_cast<uint8_t>(in[1]) == 0xBB &&
        static_cast<uint8_t>(in[2]) == 0xBF) {
        return in.substr(3);
    }
    return in;
}

/// 检测并规范化换行符；返回原始风格。
NewlineStyle NormalizeNewlines(std::string& text) {
    NewlineStyle style = NewlineStyle::Lf;
    bool mixed = false;
    bool sawCr = false;
    bool sawLf = false;
    bool sawCrLf = false;

    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\r') {
            if (i + 1 < text.size() && text[i + 1] == '\n') {
                sawCrLf = true;
                ++i;
            } else {
                sawCr = true;
            }
            out.push_back('\n');
        } else if (c == '\n') {
            sawLf = true;
            out.push_back('\n');
        } else {
            out.push_back(c);
        }
    }
    if (sawCrLf && !sawCr && !sawLf) {
        style = NewlineStyle::CrLf;
    } else if (sawCr && !sawLf && !sawCrLf) {
        style = NewlineStyle::Cr;
    } else if (sawCrLf && (sawCr || sawLf)) {
        mixed = true;
    } else if (sawLf && (sawCr || sawCrLf)) {
        mixed = true;
    }
    if (mixed) {
        style = NewlineStyle::Mixed;
    }
    text.swap(out);
    return style;
}

} // namespace

std::string ApplyNewline(const std::string& text, NewlineStyle style) {
    if (style == NewlineStyle::Lf || style == NewlineStyle::Mixed) {
        return text;
    }
    const char* eol = (style == NewlineStyle::CrLf) ? "\r\n" : "\r";
    std::string out;
    out.reserve(text.size() + text.size() / 16);
    for (const char c : text) {
        if (c == '\n') {
            out += eol;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

void TextStore::SetText(const std::string& text) {
    text_ = StripBom(text);
    newline_ = NormalizeNewlines(text_);
    RebuildIndex();
}

IoStatus TextStore::LoadFile(const std::string& path) {
    std::string raw;
    const IoStatus st = FileReadText(path, raw);
    if (st != IoStatus::Ok) {
        return st;
    }
    SetText(raw);
    return IoStatus::Ok;
}

void TextStore::RebuildIndex() {
    lines_.clear();
    size_t begin = 0;
    for (size_t i = 0; i < text_.size(); ++i) {
        if (text_[i] == '\n') {
            lines_.push_back(LineRef{begin, i});
            begin = i + 1;
        }
    }
    // 末尾（即使为空）也算一行——与编辑器显示一致
    lines_.push_back(LineRef{begin, text_.size()});
}

std::string TextStore::Line(size_t index) const {
    if (index >= lines_.size()) {
        return std::string();
    }
    const LineRef& r = lines_[index];
    return text_.substr(r.begin, r.end - r.begin);
}

LineRef TextStore::LineRange(size_t index) const {
    if (index >= lines_.size()) {
        return LineRef{text_.size(), text_.size()};
    }
    return lines_[index];
}

size_t TextStore::OffsetOfLine(size_t index) const {
    if (index >= lines_.size()) {
        return text_.size();
    }
    return lines_[index].begin;
}

size_t TextStore::LineOfOffset(size_t offset) const {
    if (offset > text_.size()) {
        offset = text_.size();
    }
    // 二分：行索引按偏移递增
    size_t lo = 0;
    size_t hi = lines_.size();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (lines_[mid].begin <= offset) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo == 0 ? 0 : lo - 1;
}

IoStatus TextStore::SaveFile(const std::string& path) const {
    return SaveFileAs(path, newline_);
}

IoStatus TextStore::SaveFileAs(const std::string& path, NewlineStyle style) const {
    const std::string out = ApplyNewline(text_, style);
    return FileWriteText(path, out);
}

bool TextStore::ValidateUtf8(size_t& badOffset) const {
    badOffset = kNpos;
    size_t i = 0;
    const size_t n = text_.size();
    while (i < n) {
        const uint8_t c = static_cast<uint8_t>(text_[i]);
        size_t extra = 0;
        uint32_t cp = 0;
        if (c < 0x80) {
            ++i;
            continue;
        } else if ((c & 0xE0) == 0xC0) {
            extra = 1;
            cp = c & 0x1Fu;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            cp = c & 0x0Fu;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            cp = c & 0x07u;
        } else {
            badOffset = i;
            return false;
        }
        // 需要 i+1 .. i+extra 共 extra 个续字节 ⇒ 须 i+extra < n
        if (i + extra >= n) {
            badOffset = i;
            return false;
        }
        for (size_t k = 1; k <= extra; ++k) {
            const uint8_t cc = static_cast<uint8_t>(text_[i + k]);
            if ((cc & 0xC0) != 0x80) {
                badOffset = i;
                return false;
            }
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        // over-long 与超范围检查
        if ((extra == 1 && cp < 0x80) ||
            (extra == 2 && cp < 0x800) ||
            (extra == 3 && cp < 0x10000) ||
            cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF)) {
            badOffset = i;
            return false;
        }
        i += extra + 1;
    }
    return true;
}

} // namespace xgsupport
