/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FontStore.cpp
 *  模块:   text（L3 文本与字体） / internal（内部数据模型）
 *  职责:   字体句柄注册表、XGBF1 字体字节解析器与字体查询辅助函数
 *  版权:   Copyright (c) 2026 XGUI 项目, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **解析器是本层唯一的"不可信输入"入口**：字体字节完全不可信
 *      （12 篇 T1/T2），故所有区间都用"offset <= size && len <= size -
 *      offset"校验（防加法溢出），所有限额都在**分配之前**检查。
 *
 *      **降级而非整体失败**：单个字形的位图损坏 ⇒ 该字形被丢弃并记录错误
 *      （`XgFont_AskErrorInfo` 可查），字体其余部分照常可用；只有**头部/
 *      段区间**级别的损坏才让整个字体不可用。
 *
 *      **注册表是"按句柄索引的对象状态"**：全局唯一、函数内 static 持有。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、text/font、
 *          text/internal/fontstore、text/internal/unicode
 *  导出:   xgui::text 的字体内部函数（内部）
 *  不变量: 解析成功时 face 的 sorted 按 codepoint 严格升序且无重复
 *  线程:   ctx-confined（注册表由创建线程独占访问）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L3 文本层真实实现）
 *============================================================================*/
#include "Text/Internal/FontStore.h"

#include <string.h>

#include <algorithm>

#include "Text/Internal/Unicode.h"

namespace xgui {
namespace text {
namespace {

/// 宿主字体来源的条数上限。
constexpr size_t kMaxFontSources = 64u;

/// 宿主字体来源的总字节上限（32 MiB，与单字体上限同量级）。
constexpr size_t kMaxFontSourceBytes = 33554432u;

/// 读小端 u16。
uint16_t readU16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint32_t>(p[0]) |
                                 (static_cast<uint32_t>(p[1]) << 8));
}

/// 读小端 u32。
uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

/// 读小端 i16。
int16_t readI16(const uint8_t* p) {
    return static_cast<int16_t>(readU16(p));
}

/// 读小端 i32。
int32_t readI32(const uint8_t* p) {
    return static_cast<int32_t>(readU32(p));
}

/// 记录解析错误（错误类别 + 字节偏移 + 表名 + 码点）。
void setError(FontFace* face, uint32_t kind, int32_t offset, const char* tag,
              int32_t codepoint) {
    if (face == nullptr) {
        return;
    }
    if (face->hasError) {
        return;  /* 只保留**首个**错误**：它最接近根因 */
    }
    face->hasError = true;
    face->errorKind = kind;
    face->errorOffset = offset;
    face->errorCodepoint = codepoint;
    face->errorTag[0] = '\0';
    if (tag != nullptr) {
        memcpy(face->errorTag, tag, 4u);
        face->errorTag[4] = '\0';
    }
}

}  // namespace

FontRegistry& fontRegistry() {
    /* 函数内 static：**按句柄索引的对象状态**（与 Core 对象表同类），
       全局唯一例外；不使用可写的全局变量。 */
    static FontRegistry registry;
    return registry;
}

XgHandle FontRegistry::addFace(const FontFace& face) {
    uint32_t slot = 0u;
    if (!freeSlots_.empty()) {
        slot = freeSlots_.back();
        freeSlots_.pop_back();
    } else {
        slot = static_cast<uint32_t>(faces_.size());
        faces_.emplace_back();
        gens_.push_back(1u);
    }
    faces_[slot] = face;
    faces_[slot].handle = XgHandle_Make(slot, gens_[slot], kFontPartition);
    faces_[slot].alive = true;
    ++metricVersion_;
    return faces_[slot].handle;
}

FontFace* FontRegistry::resolve(XgHandle handle) {
    if (XgHandle_IsNull(handle) || XgHandle_AskPartition(handle) != kFontPartition) {
        return nullptr;
    }
    const uint32_t slot = XgHandle_AskSlot(handle);
    if (static_cast<size_t>(slot) >= faces_.size()) {
        return nullptr;
    }
    if (gens_[slot] != XgHandle_AskGen(handle)) {
        return nullptr;  /* 世代号失配 ⇒ 旧句柄（ABA 防护） */
    }
    if (!faces_[slot].alive) {
        return nullptr;
    }
    return &faces_[slot];
}

void FontRegistry::invalidate(XgHandle handle) {
    FontFace* face = resolve(handle);
    if (face == nullptr) {
        return;
    }
    face->alive = false;
    const uint32_t slot = XgHandle_AskSlot(handle);
    if (gens_[slot] < 255u) {
        ++gens_[slot];  /* 槽位复用时世代号递增 ⇒ 旧句柄必然失配 */
        freeSlots_.push_back(slot);
    }
    /* 世代号已耗尽的槽位**不再复用**（与 L0 对象表同策略），
       否则世代号回绕会让旧句柄重新变"有效"。 */
    ++metricVersion_;
}

XgStatus FontRegistry::addSource(const uint8_t* bytes, size_t size) {
    if (bytes == nullptr) {
        return XG_BAD_PARAM;
    }
    if (size == 0u || size > XG_FONT_MAX_FILE_BYTES) {
        return XG_TEXT_TOO_LONG;
    }
    if (sources_.size() >= kMaxFontSources) {
        return XG_TEXT_TOO_LONG;
    }
    size_t total = 0u;
    for (const std::vector<uint8_t>& s : sources_) {
        total += s.size();
    }
    if (total + size > kMaxFontSourceBytes) {
        return XG_TEXT_TOO_LONG;
    }
    sources_.emplace_back(bytes, bytes + size);
    ++metricVersion_;
    return XG_OK;
}

XgStatus parseFontBlob(const uint8_t* bytes, size_t size, FontFace* outFace) {
    if (bytes == nullptr || outFace == nullptr) {
        return XG_BAD_PARAM;
    }
    FontFace& face = *outFace;
    face.glyphs.clear();
    face.sorted.clear();
    face.bitmaps.clear();
    face.ligatures.clear();
    face.kerning.clear();
    face.notdefIndex = -1;
    face.hasError = false;
    face.errorKind = 0u;
    face.errorOffset = -1;
    face.errorTag[0] = '\0';
    face.errorCodepoint = -1;

    if (size > static_cast<size_t>(XG_FONT_MAX_FILE_BYTES)) {
        setError(&face, XG_TEXT_ERROR_LIMIT_EXCEEDED, 0, nullptr, -1);
        return XG_TEXT_TOO_LONG;
    }
    if (size < static_cast<size_t>(kFontHeaderSize)) {
        setError(&face, XG_TEXT_ERROR_BAD_HEADER, 0, nullptr, -1);
        return XG_TEXT_NO_FONT;
    }
    if (memcmp(bytes, kFontMagic, 4u) != 0) {
        setError(&face, XG_TEXT_ERROR_BAD_HEADER, 0, nullptr, -1);
        return XG_TEXT_NO_FONT;
    }
    if (readU16(bytes + 4) != kFontFormatVersion) {
        setError(&face, XG_TEXT_ERROR_BAD_HEADER, 4, nullptr, -1);
        return XG_TEXT_NO_FONT;
    }
    if (readU16(bytes + 6) != kFontHeaderSize) {
        setError(&face, XG_TEXT_ERROR_BAD_HEADER, 6, nullptr, -1);
        return XG_TEXT_NO_FONT;
    }
    const uint16_t unitsPerEm = readU16(bytes + 8);
    if (unitsPerEm == 0u ||
        static_cast<uint32_t>(unitsPerEm) > XG_FONT_MAX_UNITS_PER_EM) {
        setError(&face, XG_TEXT_ERROR_LIMIT_EXCEEDED, 8, "head", -1);
        return XG_TEXT_TOO_LONG;
    }
    const uint32_t glyphCount = readU32(bytes + 10);
    /* ⚠ 限额 65536 用 u32 字段表达 ⇒ 恶意字体可以声明超限值 ⇒ 检查有效。 */
    if (glyphCount == 0u || glyphCount > XG_FONT_MAX_GLYPHS) {
        setError(&face, XG_TEXT_ERROR_LIMIT_EXCEEDED, 10, "maxp", -1);
        return XG_TEXT_TOO_LONG;
    }
    if (readU16(bytes + 36) != 0u || readU16(bytes + 42) != 0u) {
        setError(&face, XG_TEXT_ERROR_BAD_HEADER, 36, nullptr, -1);
        return XG_TEXT_NO_FONT;
    }

    const uint16_t familyNameLen = readU16(bytes + 30);
    const uint16_t kernCount = readU16(bytes + 38);
    const uint16_t ligCount = readU16(bytes + 40);
    const uint32_t bitmapBytes = readU32(bytes + 44);

    /* ── 段区间（全部用减法校验，防加法溢出） ────────────────────────────── */
    const size_t nameOff = kFontHeaderSize;
    if (static_cast<size_t>(familyNameLen) > size || nameOff > size - familyNameLen) {
        setError(&face, XG_TEXT_ERROR_TABLE_RANGE, 28, "name", -1);
        return XG_TEXT_NO_FONT;
    }
    const size_t glyphTableOff = nameOff + familyNameLen;
    const size_t glyphTableBytes = static_cast<size_t>(glyphCount) * 24u;
    if (glyphTableBytes > size || glyphTableOff > size - glyphTableBytes) {
        setError(&face, XG_TEXT_ERROR_TABLE_RANGE, 10, "glyf", -1);
        return XG_TEXT_NO_FONT;
    }
    const size_t bitmapOff = glyphTableOff + glyphTableBytes;
    if (static_cast<size_t>(bitmapBytes) > size || bitmapOff > size - bitmapBytes) {
        setError(&face, XG_TEXT_ERROR_TABLE_RANGE, 40, "glyf", -1);
        return XG_TEXT_NO_FONT;
    }
    const size_t kernOff = bitmapOff + bitmapBytes;
    const size_t kernBytes = static_cast<size_t>(kernCount) * 12u;
    if (kernBytes > size || kernOff > size - kernBytes) {
        setError(&face, XG_TEXT_ERROR_TABLE_RANGE, 36, "kern", -1);
        return XG_TEXT_NO_FONT;
    }
    const size_t ligOff = kernOff + kernBytes;
    const size_t ligBytes = static_cast<size_t>(ligCount) * 10u;
    if (ligBytes > size || ligOff > size - ligBytes) {
        setError(&face, XG_TEXT_ERROR_TABLE_RANGE, 38, "liga", -1);
        return XG_TEXT_NO_FONT;
    }

    /* ── 元数据 ───────────────────────────────────────────────────────────── */
    if (familyNameLen == 0u) {
        setError(&face, XG_TEXT_ERROR_TABLE_MISSING, 28, "name", -1);
        return XG_TEXT_NO_FONT;
    }
    face.family.assign(reinterpret_cast<const char*>(bytes + nameOff), familyNameLen);
    int32_t nameError = -1;
    if (validateUtf8(face.family.c_str(), static_cast<int32_t>(familyNameLen),
                      &nameError) != XG_OK) {
        setError(&face, XG_TEXT_ERROR_UNICODE, static_cast<int32_t>(nameOff) + nameError,
                 "name", -1);
        return XG_TEXT_ENCODING;
    }
    face.format = XG_FONT_FORMAT_BITMAP;
    face.colorSource = XG_GLYPH_COLOR_NONE;
    face.unitsPerEm = unitsPerEm;
    /* ⚠ **元数据偏移必须与文件头的 XGBF1 布局逐条对齐**（glyphCount 是 **u32**，
     *   占 10..13 ⇒ 其后的字段从 **14** 起；早前误按 u16 排布，整体前移了 2
     *   字节 ⇒ ascent 读成 0、fsType 读成 strikeoutThickness ⇒ 字体度量全错）。
     *   布局见本文件头"XGBF1 字体字节格式"表。 */
    face.ascent = readI16(bytes + 14);
    face.descent = readI16(bytes + 16);
    face.lineGap = readI16(bytes + 18);
    face.underlinePosition = readI16(bytes + 20);
    face.underlineThickness = readI16(bytes + 22);
    face.strikeoutPosition = readI16(bytes + 24);
    face.strikeoutThickness = readI16(bytes + 26);
    face.fsType = readU16(bytes + 28);
    face.style = (bytes[32] <= 2u) ? static_cast<XgFontStyle>(bytes[32]) : XG_FONT_STYLE_NORMAL;
    face.weight = static_cast<XgFontWeight>(static_cast<uint32_t>(bytes[33]) * 100u);
    face.stretch = static_cast<XgFontStretch>(static_cast<uint32_t>(bytes[34]) * 100u);
    if (face.weight < 1u) {
        face.weight = XG_FONT_WEIGHT_NORMAL;
    }
    if (face.stretch < 1u) {
        face.stretch = XG_FONT_STRETCH_NORMAL;
    }

    /* ── 字形表 ───────────────────────────────────────────────────────────── */
    face.glyphs.reserve(glyphCount);
    for (uint16_t i = 0; i < glyphCount; ++i) {
        const size_t entryOff = glyphTableOff + static_cast<size_t>(i) * 24u;
        const uint8_t* g = bytes + entryOff;
        GlyphEntry entry;
        entry.codepoint = readU32(g + 0);
        entry.advance = readI32(g + 4);
        entry.bitmapOffset = readU32(g + 8);
        entry.inkWidth = readU16(g + 12);
        entry.inkHeight = readU16(g + 14);
        entry.left = readI16(g + 16);
        entry.top = readI16(g + 18);
        entry.designWidth = g[20];
        entry.designHeight = g[21];
        if (readU16(g + 22) != 0u) {
            setError(&face, XG_TEXT_ERROR_BAD_HEADER, static_cast<int32_t>(entryOff) + 22,
                     "glyf", -1);
            return XG_TEXT_NO_FONT;
        }
        const size_t pixels = static_cast<size_t>(entry.designWidth) *
                              static_cast<size_t>(entry.designHeight);
        bool usable = true;
        if (entry.designWidth == 0u || entry.designHeight == 0u) {
            setError(&face, XG_TEXT_ERROR_GLYPH_CORRUPT, static_cast<int32_t>(entryOff) + 20,
                     "glyf", static_cast<int32_t>(entry.codepoint));
            usable = false;
        } else if (pixels > static_cast<size_t>(XG_FONT_MAX_OUTLINE_POINTS)) {
            setError(&face, XG_TEXT_ERROR_LIMIT_EXCEEDED, static_cast<int32_t>(entryOff) + 20,
                     "glyf", static_cast<int32_t>(entry.codepoint));
            usable = false;
        } else if (static_cast<size_t>(entry.bitmapOffset) > bitmapBytes ||
                   pixels > static_cast<size_t>(bitmapBytes) - entry.bitmapOffset) {
            setError(&face, XG_TEXT_ERROR_GLYPH_CORRUPT, static_cast<int32_t>(entryOff) + 8,
                     "glyf", static_cast<int32_t>(entry.codepoint));
            usable = false;
        }
        /* 公开字形号 = 本字形在 glyphs 中的下标 ⇒ **所有**字形（含 .notdef 与
           不可用字形）都必须取确定值：否则该字段是未定值（MSan 会告警，且日后
           任何读取都是 UB）。下标 = 下面 push_back 到的位置。 */
        entry.glyphIndex = static_cast<uint32_t>(face.glyphs.size());
        if (entry.codepoint == kGlyphNoCodepoint) {
            if (face.notdefIndex < 0) {
                face.notdefIndex = static_cast<int32_t>(face.glyphs.size());
            }
        } else if (usable) {
            face.sorted.push_back(entry);
        }
        /* **无论是否可用都保留在 glyphs 中**：连字表按下标引用字形，
           丢弃字形会让下标错位（指向别的字形）。 */
        face.glyphs.push_back(entry);
    }
    std::sort(face.sorted.begin(), face.sorted.end(),
              [](const GlyphEntry& a, const GlyphEntry& b) {
                  return a.codepoint < b.codepoint;
              });

    /* ── 位图段 ───────────────────────────────────────────────────────────── */
    face.bitmaps.assign(bytes + bitmapOff, bytes + bitmapOff + bitmapBytes);

    /* ── kern 段 ──────────────────────────────────────────────────────────── */
    for (uint16_t i = 0; i < kernCount; ++i) {
        const uint8_t* k = bytes + kernOff + static_cast<size_t>(i) * 12u;
        KernEntry e;
        e.left = readU32(k + 0);
        e.right = readU32(k + 4);
        e.adjust = readI32(k + 8);
        face.kerning.push_back(e);
    }

    /* ── lig 段 ───────────────────────────────────────────────────────────── */
    for (uint16_t i = 0; i < ligCount; ++i) {
        const uint8_t* l = bytes + ligOff + static_cast<size_t>(i) * 10u;
        LigatureEntry e;
        e.first = readU32(l + 0);
        e.second = readU32(l + 4);
        e.glyphIndex = readU16(l + 8);
        if (static_cast<size_t>(e.glyphIndex) >= face.glyphs.size()) {
            setError(&face, XG_TEXT_ERROR_GLYPH_CORRUPT, static_cast<int32_t>(ligOff) +
                     static_cast<int32_t>(i) * 10 + 8, "liga", -1);
            continue;
        }
        face.ligatures.push_back(e);
    }
    return XG_OK;
}

const GlyphEntry* findGlyph(const FontFace* face, uint32_t codepoint) {
    if (face == nullptr) {
        return nullptr;
    }
    size_t lo = 0;
    size_t hi = face->sorted.size();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (face->sorted[mid].codepoint == codepoint) {
            return &face->sorted[mid];
        }
        if (face->sorted[mid].codepoint < codepoint) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return nullptr;
}

const GlyphEntry* glyphByIndex(const FontFace* face, uint32_t glyphIndex) {
    if (face == nullptr) {
        return nullptr;
    }
    if (static_cast<size_t>(glyphIndex) >= face->glyphs.size()) {
        return nullptr;
    }
    return &face->glyphs[glyphIndex];
}

const LigatureEntry* findLigature(const FontFace* face, uint32_t first, uint32_t second) {
    if (face == nullptr) {
        return nullptr;
    }
    for (const LigatureEntry& e : face->ligatures) {
        if (e.first == first && e.second == second) {
            return &e;
        }
    }
    return nullptr;
}

int32_t findKern(const FontFace* face, uint32_t left, uint32_t right) {
    if (face == nullptr) {
        return 0;
    }
    for (const KernEntry& e : face->kerning) {
        if (e.left == left && e.right == right) {
            return e.adjust;
        }
    }
    return 0;
}

void metricsAt(const FontFace* face, float pixelSize, XgFontMetrics* out) {
    if (face == nullptr || out == nullptr) {
        return;
    }
    const float scale = pixelSize / static_cast<float>(face->unitsPerEm);
    out->ascent = static_cast<float>(face->ascent) * scale;
    out->descent = static_cast<float>(face->descent) * scale;
    out->lineGap = static_cast<float>(face->lineGap) * scale;
    out->underlinePosition = static_cast<float>(face->underlinePosition) * scale;
    out->underlineThickness = static_cast<float>(face->underlineThickness) * scale;
    out->strikeoutPosition = static_cast<float>(face->strikeoutPosition) * scale;
    out->strikeoutThickness = static_cast<float>(face->strikeoutThickness) * scale;
    out->emSize = pixelSize;
    out->unitsPerEm = face->unitsPerEm;
    out->glyphCount = static_cast<int32_t>(face->glyphs.size());
}

uint32_t hashBytes(const uint8_t* bytes, size_t size) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < size; ++i) {
        hash ^= static_cast<uint32_t>(bytes[i]);
        hash *= 16777619u;
    }
    return hash;
}

XgStatus resolveFontFace(XgFont font, FontFace** outFace) {
    if (outFace == nullptr) {
        return XG_BAD_PARAM;
    }
    FontFace* face = fontRegistry().resolve(font);
    if (face == nullptr) {
        return XG_STALE_HANDLE;  /* 悬空句柄（世代号失配 / 已关闭） */
    }
    if (XgThread_Current() != face->owner) {
        return XG_WRONG_THREAD;  /* 字体对象绑定创建线程 */
    }
    *outFace = face;
    return XG_OK;
}

float advanceOf(const FontFace* face, uint32_t codepoint, float pixelSize) {
    if (face == nullptr) {
        return 0.0f;
    }
    const GlyphEntry* entry = findGlyph(face, codepoint);
    if (entry == nullptr) {
        return 0.0f;  /* 不覆盖该码点 ⇒ 推进量 0（调用方据此判缺字） */
    }
    const float scale = pixelSize / static_cast<float>(face->unitsPerEm);
    return static_cast<float>(entry->advance) * scale;
}

namespace {

/// 该字节偏移是否为字符边界（0 / 片段末尾 / 非续字节）。
bool isCharBoundary(const char* text, int32_t bytes, int32_t offset) {
    if (offset < 0 || offset > bytes) {
        return false;
    }
    if (offset == 0 || offset == bytes) {
        return true;
    }
    const uint8_t b = static_cast<uint8_t>(text[offset]);
    return (b & 0xC0u) != 0x80u;  /* 续字节 ⇒ 不是边界 */
}

}  // namespace

bool measureRange(const FontFace* face, const char* text, int32_t bytes,
                  int32_t begin, int32_t end, float pixelSize, float* outWidth) {
    if (face == nullptr || text == nullptr || outWidth == nullptr) {
        return false;
    }
    if (begin < 0 || end > bytes || begin >= end) {
        return false;
    }
    if (!isCharBoundary(text, bytes, begin) || !isCharBoundary(text, bytes, end)) {
        return false;  /* 不是合法断点 */
    }
    const float scale = pixelSize / static_cast<float>(face->unitsPerEm);
    float width = 0.0f;
    int32_t pos = begin;
    uint32_t prevCodepoint = 0u;
    bool hasPrev = false;
    while (pos < end) {
        DecodedChar ch;
        if (!decodeUtf8(text, bytes, pos, &ch)) {
            return false;
        }
        const GlyphEntry* entry = findGlyph(face, ch.codepoint);
        if (entry != nullptr) {
            width += static_cast<float>(entry->advance) * scale;
            if (hasPrev) {
                width += static_cast<float>(findKern(face, prevCodepoint, ch.codepoint)) * scale;
            }
            prevCodepoint = ch.codepoint;
            hasPrev = true;
        }
        pos += ch.length;
    }
    *outWidth = width;
    return true;
}

}  // namespace text
}  // namespace xgui
