/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TrueTypeFixtures.cpp
 *  模块:   tests（单元测试） / text（字体引擎）
 *  职责:   最小 TrueType 字体的字节拼装实现
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **拼装的是"结构合法"的真字体**，不是"能骗过解析器的假货"：表目录、
 *      head/hhea/maxp/hmtx/cmap/loca/glyf 全部按 OpenType 规范的字段布局与
 *      大端序写入，校验和写 0（真实解析器**不验校验和**，真字体常带错值）。
 *
 *      **对抗路径靠"精确变异"而非随机破坏**：变异的每一处都由构件显式开关
 *      控制（越界 / 重叠 / 缺表 / 坏 cmap / 自引用 / 深度 / 点数爆炸），
 *      失败类别因此可预期、可断言（随机变异只能得到"碰巧失败"）。
 *------------------------------------------------------------------------------
 *  依赖:   无（纯字节拼装）
 *  导出:   xguitest 的最小 TrueType 字体构件（实现）
 *  不变量: 同一部件的同一份字节在不同用例间可复现（无随机、无时间依赖）
 *  线程:   无状态
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（W-F 字体引擎组：TrueType 解析测试资产）
 *      2026-10-25  rev2  **彩色表构件**（W-COLOR）：COLR v0 / CPAL / CBDT /
 *                CBLC 的构建器与旋钮。★ 规范订正：CBDT 字形位图**数据块内没有
 *                格式字节**（格式在 CBLC 的 IndexSubtable 头）；CPAL 的颜色记录
 *                与调色板记录必须**落在自己声明的偏移上**。
 *============================================================================*/
#include "Unit/Text/TrueType/TrueTypeFixtures.h"

#include <string.h>

#include <algorithm>

namespace xguitest {
namespace {

/// 表目录项。
struct TableBlob {
    std::string tag;
    std::vector<uint8_t> data;
};

/// cmap 格式 4 子表（每个码点一段 + 0xFFFF 终止段）。
std::vector<uint8_t> buildCmapFormat4(
    const std::vector<std::pair<uint32_t, uint16_t>>& entries) {
    const uint16_t segCount = static_cast<uint16_t>(entries.size() + 1);
    std::vector<uint8_t> out;
    putU16(&out, 4);
    putU16(&out, static_cast<uint16_t>(16 + 8 * segCount));  // length
    putU16(&out, 0);                                         // language
    putU16(&out, static_cast<uint16_t>(segCount * 2));       // segCountX2
    uint16_t entrySelector = 0;
    while ((1u << (entrySelector + 1)) <= segCount) {
        ++entrySelector;
    }
    const uint16_t searchRange = static_cast<uint16_t>((1u << entrySelector) * 2);
    putU16(&out, searchRange);
    putU16(&out, entrySelector);
    putU16(&out, static_cast<uint16_t>(segCount * 2 - searchRange));
    for (size_t i = 0; i < entries.size(); ++i) {
        putU16(&out, static_cast<uint16_t>(entries[i].first));
    }
    putU16(&out, 0xFFFFu);  // endCode 终止段
    putU16(&out, 0);        // reservedPad
    for (size_t i = 0; i < entries.size(); ++i) {
        putU16(&out, static_cast<uint16_t>(entries[i].first));
    }
    putU16(&out, 0xFFFFu);  // startCode 终止段
    for (size_t i = 0; i < entries.size(); ++i) {
        putU16(&out, static_cast<uint16_t>(entries[i].second - entries[i].first));
    }
    putU16(&out, 1);  // idDelta 终止段（0xFFFF + 1 ⇒ 字形 0）
    for (size_t i = 0; i < segCount; ++i) {
        putU16(&out, 0);  // idRangeOffset：全用 idDelta 形式
    }
    return out;
}

/// cmap 格式 6 子表（单段连续区间）。
std::vector<uint8_t> buildCmapFormat6(
    const std::vector<std::pair<uint32_t, uint16_t>>& entries) {
    uint32_t first = 0xFFFFFFFFu;
    uint32_t last = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        first = std::min(first, entries[i].first);
        last = std::max(last, entries[i].first);
    }
    const uint32_t count = (entries.empty() ? 0u : (last - first + 1u));
    std::vector<uint8_t> out;
    putU16(&out, 6);
    putU16(&out, static_cast<uint16_t>(10 + 2 * count));
    putU16(&out, 0);  // language
    putU16(&out, static_cast<uint16_t>(first));
    putU16(&out, static_cast<uint16_t>(count));
    std::vector<uint16_t> glyphs(count, 0u);
    for (size_t i = 0; i < entries.size(); ++i) {
        glyphs[entries[i].first - first] = entries[i].second;
    }
    for (size_t i = 0; i < glyphs.size(); ++i) {
        putU16(&out, glyphs[i]);
    }
    return out;
}

/// cmap 格式 12 子表（每码点一组）。
std::vector<uint8_t> buildCmapFormat12(
    const std::vector<std::pair<uint32_t, uint16_t>>& entries) {
    std::vector<uint8_t> out;
    putU16(&out, 12);
    putU16(&out, 0);  // reserved
    putU32(&out, static_cast<uint32_t>(16 + 12 * entries.size()));
    putU32(&out, 0);  // language
    putU32(&out, static_cast<uint32_t>(entries.size()));
    for (size_t i = 0; i < entries.size(); ++i) {
        putU32(&out, entries[i].first);
        putU32(&out, entries[i].first);
        putU32(&out, entries[i].second);
    }
    return out;
}

/// cmap 表（主子表 + 可选非法/损坏子表）。
std::vector<uint8_t> buildCmap(uint16_t format, bool broken, bool corrupt,
                               bool onlyBroken) {
    const std::vector<std::pair<uint32_t, uint16_t>> entries = {
        {0x41u, kGlyphA}, {0x42u, kGlyphB}, {0xC0u, kGlyphComp},
    };
    std::vector<uint8_t> sub;
    if (format == 6u) {
        sub = buildCmapFormat6(entries);
    } else if (format == 12u) {
        sub = buildCmapFormat12(entries);
    } else {
        sub = buildCmapFormat4(entries);
    }
    uint16_t numSub = 1u;
    if (onlyBroken) {
        numSub = 1u;
    } else {
        numSub = static_cast<uint16_t>(1u + (broken ? 1u : 0u) + (corrupt ? 1u : 0u));
    }
    std::vector<uint8_t> out;
    putU16(&out, 0);  // version
    putU16(&out, numSub);
    if (onlyBroken) {
        // 只登记非法子表（偏移越界）⇒ 全部非法。
        putU16(&out, 3);
        putU16(&out, 10);
        putU32(&out, 0xFFFFu);
    } else {
        putU16(&out, 3);
        putU16(&out, 1);
        putU32(&out, static_cast<uint32_t>(4 + 8 * numSub));
        if (broken) {
            // 追加一个**优先级更高**的非法子表：它被跳过，但不影响合法子表。
            putU16(&out, 3);
            putU16(&out, 10);
            putU32(&out, 0xFFFFu);
        }
        if (corrupt) {
            // 追加一个**内容损坏**的子表：偏移合法，但 length 非法 ⇒ 解析失败被跳过。
            putU16(&out, 3);
            putU16(&out, 10);
            putU32(&out, static_cast<uint32_t>(4u + 8u * static_cast<uint32_t>(numSub) +
                                                sub.size()));
        }
    }
    out.insert(out.end(), sub.begin(), sub.end());
    if (corrupt && !onlyBroken) {
        putU16(&out, 4);   // format = 4
        putU16(&out, 0);   // length = 0 ⇒ 非法（小于 16）
    }
    return out;
}

/// head 表（54 字节）。
std::vector<uint8_t> buildHead(uint16_t unitsPerEm, int16_t indexToLocFormat) {
    std::vector<uint8_t> out;
    putU32(&out, 0x00010000u);  // version
    putU32(&out, 0x00010000u);  // fontRevision
    putU32(&out, 0);            // checkSumAdjustment
    putU32(&out, 0x5F0F3CF5u);  // magicNumber
    putU16(&out, 0);            // flags
    putU16(&out, unitsPerEm);
    putI32(&out, 0);  // created（高 32 位）
    putI32(&out, 0);  // created（低 32 位）
    putI32(&out, 0);  // modified（高 32 位）
    putI32(&out, 0);  // modified（低 32 位）
    putI16(&out, 0);   // xMin
    putI16(&out, -200);// yMin
    putI16(&out, 800); // xMax
    putI16(&out, 700); // yMax
    putU16(&out, 0);   // macStyle
    putU16(&out, 8);   // lowestRecPPEM
    putI16(&out, 2);   // fontDirectionHint
    putI16(&out, indexToLocFormat);
    putI16(&out, 0);   // glyphDataFormat
    return out;
}

/// hhea 表（36 字节）。
std::vector<uint8_t> buildHhea(uint16_t numberOfHMetrics) {
    std::vector<uint8_t> out;
    putU32(&out, 0x00010000u);
    putI16(&out, 800);   // ascender
    putI16(&out, -200);  // descender
    putI16(&out, 100);   // lineGap
    putU16(&out, 1000);  // advanceWidthMax
    putI16(&out, 0);     // minLeftSideBearing
    putI16(&out, 0);     // minRightSideBearing
    putI16(&out, 1000);  // xMaxExtent
    putI16(&out, 1);     // caretSlopeRise
    putI16(&out, 0);     // caretSlopeRun
    putI16(&out, 0);     // caretOffset
    for (int i = 0; i < 4; ++i) {
        putI16(&out, 0);  // reserved
    }
    putI16(&out, 0);  // metricDataFormat
    putU16(&out, numberOfHMetrics);
    return out;
}

/// maxp 表（版本 1.0，32 字节）。
std::vector<uint8_t> buildMaxp(uint16_t numGlyphs, uint16_t maxPoints) {
    std::vector<uint8_t> out;
    putU32(&out, 0x00010000u);
    putU16(&out, numGlyphs);
    putU16(&out, maxPoints);        // maxPoints
    putU16(&out, 8);                // maxContours
    putU16(&out, maxPoints);        // maxCompositePoints
    putU16(&out, 8);                // maxCompositeContours
    putU16(&out, 2);                // maxZones
    putU16(&out, 0);                // maxTwilightPoints
    putU16(&out, 0);                // maxStorage
    putU16(&out, 0);                // maxFunctionDefs
    putU16(&out, 0);                // maxInstructionDefs
    putU16(&out, 0);                // maxStackElements
    putU16(&out, 0);                // maxSizeOfInstructions
    putU16(&out, 16);               // maxComponentElements
    putU16(&out, 4);                // maxComponentDepth
    return out;
}

/// hmtx 表（前 numberOfHMetrics 条带推进量，其余只带左边距）。
std::vector<uint8_t> buildHmtx(uint16_t numGlyphs, uint16_t numberOfHMetrics) {
    std::vector<uint8_t> out;
    const uint16_t adv0 = 600;
    const uint16_t adv1 = 700;
    for (uint16_t i = 0; i < numberOfHMetrics; ++i) {
        const uint16_t advance = (i == 0) ? adv0 : adv1;
        putU16(&out, advance);
        putI16(&out, static_cast<int16_t>(i * 10));  // lsb
    }
    for (uint16_t i = numberOfHMetrics; i < numGlyphs; ++i) {
        putI16(&out, static_cast<int16_t>(i * 10));  // lsb（无推进量）
    }
    return out;
}

/// name 表（家族名 "XGUI Mini"，UTF-16BE）。
std::vector<uint8_t> buildName() {
    const char* family = "XGUI Mini";
    const size_t units = strlen(family);
    std::vector<uint8_t> strings;
    for (size_t i = 0; i < units; ++i) {
        putU16(&strings, static_cast<uint16_t>(static_cast<uint8_t>(family[i])));
    }
    std::vector<uint8_t> out;
    putU16(&out, 0);                                            // format
    putU16(&out, 1);                                            // count
    putU16(&out, static_cast<uint16_t>(6 + 12));                // stringOffset
    putU16(&out, 3);                                            // platformID
    putU16(&out, 1);                                            // encodingID
    putU16(&out, 0x0409u);                                      // languageID
    putU16(&out, 1);                                            // nameID（家族名）
    putU16(&out, static_cast<uint16_t>(strings.size()));        // length
    putU16(&out, 0);                                            // offset
    out.insert(out.end(), strings.begin(), strings.end());
    return out;
}

/// OS/2 表（版本 1，10 字节够用）。
std::vector<uint8_t> buildOs2() {
    std::vector<uint8_t> out;
    putU16(&out, 1);      // version
    putU16(&out, 500);    // xAvgCharWidth
    putU16(&out, 700);    // usWeightClass
    putU16(&out, 5);      // usWidthClass
    putU16(&out, 0);      // fsType（可嵌入）
    return out;
}

/// post 表（版本 1.0，32 字节；倾斜角 10.5 度）。
std::vector<uint8_t> buildPost() {
    std::vector<uint8_t> out;
    putU32(&out, 0x00010000u);
    putI32(&out, 0x000A8000);  // italicAngle = 10.5
    for (int i = 0; i < 24; ++i) {
        putU8(&out, 0);
    }
    return out;
}

/// CPAL 表（版本 0；第 0 号调色板 = 给定的颜色序列）。
///
/// 布局：u16 version / u16 numPaletteEntries / u16 numPalettes / u16
///       numColorRecords / u32 colorRecordsArrayOffset / u32
///       paletteRecordsArrayOffset，随后是**颜色记录**（BGRA）与**调色板记录**。
///       ⚠ 两个偏移必须与实际写入位置一致（引擎按偏移取用，不按顺序）。
std::vector<uint8_t> buildCpal(const std::vector<PaletteColorSpec>& colors) {
    const uint16_t entries = static_cast<uint16_t>(colors.size());
    const uint32_t headerSize = 16u;  /* u16 × 4 + u32 × 2 */
    const uint32_t colorOffset = headerSize;
    const uint32_t paletteOffset = colorOffset + entries * 4u;
    std::vector<uint8_t> out;
    putU16(&out, 0);          // version
    putU16(&out, entries);    // numPaletteEntries
    putU16(&out, 1);          // numPalettes
    putU16(&out, entries);    // numColorRecords
    putU32(&out, colorOffset);
    putU32(&out, paletteOffset);
    // ── 颜色记录（BGRA），落在 colorOffset 上 ────────────────────────────────
    for (size_t i = 0; i < colors.size(); ++i) {
        putU8(&out, colors[i].blue);
        putU8(&out, colors[i].green);
        putU8(&out, colors[i].red);
        putU8(&out, colors[i].alpha);
    }
    // ── 调色板记录，落在 paletteOffset 上 ───────────────────────────────────
    putU16(&out, 0);          // 第 0 号调色板的起始颜色记录下标
    return out;
}

/// COLR 表（**v0**：基字形记录 + 图层记录）。
///
/// 布局：u16 version / u16 numBaseGlyphRecords / u32 baseGlyphRecordsOffset /
///       u32 layerRecordsOffset / u16 numLayerRecords，随后是两类记录。
std::vector<uint8_t> buildColr(uint16_t version, const std::vector<ColorBaseSpec>& bases) {
    size_t layerCount = 0;
    for (size_t i = 0; i < bases.size(); ++i) {
        layerCount += bases[i].layers.size();
    }
    const uint16_t baseCount = static_cast<uint16_t>(bases.size());
    const uint16_t layers = static_cast<uint16_t>(layerCount);
    const uint32_t headerSize = 14u;
    const uint32_t baseOffset = headerSize;
    const uint32_t layerOffset = baseOffset + baseCount * 6u;
    std::vector<uint8_t> out;
    putU16(&out, version);
    putU16(&out, baseCount);
    putU32(&out, baseOffset);
    putU32(&out, layerOffset);
    putU16(&out, layers);
    uint16_t firstLayer = 0;
    for (size_t i = 0; i < bases.size(); ++i) {
        putU16(&out, bases[i].glyphId);
        putU16(&out, firstLayer);
        putU16(&out, static_cast<uint16_t>(bases[i].layers.size()));
        firstLayer = static_cast<uint16_t>(firstLayer + bases[i].layers.size());
    }
    for (size_t i = 0; i < bases.size(); ++i) {
        for (size_t k = 0; k < bases[i].layers.size(); ++k) {
            putU16(&out, bases[i].layers[k].glyphId);
            putU16(&out, bases[i].layers[k].paletteIndex);
        }
    }
    return out;
}

/// 字形位图数据块里的**度量尺寸**（OpenType 1.9.1 CBDT/EBDT）。
///
/// 说明：格式 17/1/2 = 小度量（5 字节）、18/6/7 = 大度量（8 字节）；
///       19/5 的度量在 CBLC 里 ⇒ 本夹具不产出这两种格式。
uint32_t colorMetricsSize(uint16_t imageFormat) {
    switch (imageFormat) {
        case 17u:
        case 1u:
        case 2u:
            return 5u;
        case 18u:
        case 6u:
        case 7u:
            return 8u;
        default:
            return 0u;
    }
}

/// 字形位图数据块是否带 `dataLen`（u32）前缀（PNG 形态才有）。
bool colorHasDataLen(uint16_t imageFormat) {
    return imageFormat == 17u || imageFormat == 18u || imageFormat == 19u;
}

/// CBDT 表（版本 3.0；字形位图数据紧跟表头）。
///
/// 说明：**数据块里没有 imageFormat 字节** —— 格式号在 CBLC 的 IndexSubtable 头
///       （OpenType 1.9.1 CBDT）⇒ 本夹具只写「度量 + [dataLen] + 载荷」。
///       载荷长度由 `sbitOffsets` 差值给出（IndexSubtable 格式 1）。
std::vector<uint8_t> buildCbdt(const std::vector<ColorBitmapSpec>& bitmaps) {
    std::vector<uint8_t> out;
    putU16(&out, 3);  // majorVersion
    putU16(&out, 0);  // minorVersion
    for (size_t i = 0; i < bitmaps.size(); ++i) {
        const ColorBitmapSpec& spec = bitmaps[i];
        const uint32_t metricsSize = colorMetricsSize(spec.imageFormat);
        if (metricsSize >= 5u) {
            putU8(&out, spec.height);
            putU8(&out, spec.width);
            putU8(&out, static_cast<uint8_t>(spec.bearingX));
            putU8(&out, static_cast<uint8_t>(spec.bearingY));
            putU8(&out, spec.advance);
        }
        if (metricsSize == 8u) {
            /* 大度量多三项（纵向）。 */
            putU8(&out, 0);
            putU8(&out, 0);
            putU8(&out, spec.advance);
        }
        if (colorHasDataLen(spec.imageFormat)) {
            putU32(&out, static_cast<uint32_t>(spec.payload.size()));
        }
        out.insert(out.end(), spec.payload.begin(), spec.payload.end());
    }
    return out;
}

/// CBLC 表（版本 3.0；一个 strike + 一个 IndexSubtable 记录 + 格式 1 子表）。
///
/// 布局：u16 major / u16 minor / u32 numSizes，随后 BitmapSize[1]（48 字节）、
///       IndexSubtableList（记录 + 格式 1 子表）。
std::vector<uint8_t> buildCblc(const std::vector<ColorBitmapSpec>& bitmaps, uint8_t ppem,
                               uint8_t bitDepth) {
    const uint32_t headerSize = 8u;
    const uint32_t bitmapSizeSize = 48u;
    const uint32_t listOffset = headerSize + bitmapSizeSize;
    const uint32_t recordSize = 8u;
    const uint32_t subtableHeaderSize = 8u;
    const uint32_t numOffsets = static_cast<uint32_t>(bitmaps.size()) + 1u;
    const uint32_t listSize = recordSize + subtableHeaderSize + numOffsets * 4u;

    std::vector<uint8_t> out;
    putU16(&out, 3);  // majorVersion
    putU16(&out, 0);  // minorVersion
    putU32(&out, 1);  // numSizes
    // ── BitmapSize[0] ────────────────────────────────────────────────────────
    putU32(&out, listOffset);   // indexSubtableListOffset
    putU32(&out, listSize);     // indexSubtableListSize
    putU32(&out, 1);            // numberOfIndexSubtables
    putU32(&out, 0);            // colorRef
    for (int i = 0; i < 24; ++i) {
        putU8(&out, 0);  // hori + vert 两段 SbitLineMetrics（各 12 字节）
    }
    const uint16_t firstGlyph = bitmaps.empty() ? 0u : bitmaps.front().glyphId;
    const uint16_t lastGlyph = bitmaps.empty() ? 0u : bitmaps.back().glyphId;
    putU16(&out, firstGlyph);
    putU16(&out, lastGlyph);
    putU8(&out, ppem);       // ppemX
    putU8(&out, ppem);       // ppemY
    putU8(&out, bitDepth);   // bitDepth
    putU8(&out, 1);          // flags（水平度量）
    // ── IndexSubtableList ───────────────────────────────────────────────────
    putU16(&out, firstGlyph);
    putU16(&out, lastGlyph);
    putU32(&out, recordSize);  // IndexSubtable 相对列表起点的偏移
    putU16(&out, 1);           // indexFormat = 1（u32 偏移数组）
    putU16(&out, bitmaps.empty() ? 17u
                                 : static_cast<uint16_t>(bitmaps.front().imageFormat));
    putU32(&out, 4);  // imageDataOffset（相对 CBDT 表起点 = 表头之后）
    uint32_t cursor = 0u;
    for (size_t i = 0; i < bitmaps.size(); ++i) {
        putU32(&out, cursor);
        const ColorBitmapSpec& spec = bitmaps[i];
        /* 数据块长度 = 度量 + [dataLen] + 载荷（**不含**格式字节）。 */
        const uint32_t blockSize = colorMetricsSize(spec.imageFormat) +
                                   (colorHasDataLen(spec.imageFormat) ? 4u : 0u) +
                                   static_cast<uint32_t>(spec.payload.size());
        cursor += blockSize;
    }
    putU32(&out, cursor);  // 末字形的结束偏移
    return out;
}

}  // namespace

void putU8(std::vector<uint8_t>* out, uint8_t value) {
    out->push_back(value);
}

void putU16(std::vector<uint8_t>* out, uint16_t value) {
    out->push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
    out->push_back(static_cast<uint8_t>(value & 0xFFu));
}

void putU32(std::vector<uint8_t>* out, uint32_t value) {
    out->push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
    out->push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
    out->push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
    out->push_back(static_cast<uint8_t>(value & 0xFFu));
}

void putI16(std::vector<uint8_t>* out, int16_t value) {
    putU16(out, static_cast<uint16_t>(value));
}

void putI32(std::vector<uint8_t>* out, int32_t value) {
    putU32(out, static_cast<uint32_t>(value));
}

void patchU16(std::vector<uint8_t>* bytes, size_t offset, uint16_t value) {
    if (offset + 2u > bytes->size()) {
        return;
    }
    (*bytes)[offset] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    (*bytes)[offset + 1u] = static_cast<uint8_t>(value & 0xFFu);
}

void patchU32(std::vector<uint8_t>* bytes, size_t offset, uint32_t value) {
    if (offset + 4u > bytes->size()) {
        return;
    }
    (*bytes)[offset] = static_cast<uint8_t>((value >> 24) & 0xFFu);
    (*bytes)[offset + 1u] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    (*bytes)[offset + 2u] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    (*bytes)[offset + 3u] = static_cast<uint8_t>(value & 0xFFu);
}

std::vector<uint8_t> buildSimpleGlyph(const std::vector<std::vector<GlyphPoint>>& contours,
                                      int32_t xMin, int32_t yMin, int32_t xMax, int32_t yMax) {
    std::vector<uint8_t> out;
    putI16(&out, static_cast<int16_t>(contours.size()));
    putI16(&out, static_cast<int16_t>(xMin));
    putI16(&out, static_cast<int16_t>(yMin));
    putI16(&out, static_cast<int16_t>(xMax));
    putI16(&out, static_cast<int16_t>(yMax));
    uint32_t total = 0;
    for (size_t c = 0; c < contours.size(); ++c) {
        total += static_cast<uint32_t>(contours[c].size());
        putU16(&out, static_cast<uint16_t>(total - 1u));  // endPtsOfContours
    }
    putU16(&out, 0);  // instructionLength
    std::vector<uint8_t> flags;
    std::vector<uint8_t> xs;
    std::vector<uint8_t> ys;
    int32_t prevX = 0;
    int32_t prevY = 0;
    for (size_t c = 0; c < contours.size(); ++c) {
        for (size_t i = 0; i < contours[c].size(); ++i) {
            const GlyphPoint& p = contours[c][i];
            flags.push_back(p.onCurve ? 0x01u : 0x00u);
            putI16(&xs, static_cast<int16_t>(p.x - prevX));
            putI16(&ys, static_cast<int16_t>(p.y - prevY));
            prevX = p.x;
            prevY = p.y;
        }
    }
    out.insert(out.end(), flags.begin(), flags.end());
    out.insert(out.end(), xs.begin(), xs.end());
    out.insert(out.end(), ys.begin(), ys.end());
    return out;
}

std::vector<uint8_t> buildCompositeGlyph(const std::vector<GlyphComponent>& components,
                                          int32_t xMin, int32_t yMin, int32_t xMax,
                                          int32_t yMax) {
    std::vector<uint8_t> out;
    putI16(&out, -1);  // numberOfContours < 0 ⇒ 复合字形
    putI16(&out, static_cast<int16_t>(xMin));
    putI16(&out, static_cast<int16_t>(yMin));
    putI16(&out, static_cast<int16_t>(xMax));
    putI16(&out, static_cast<int16_t>(yMax));
    for (size_t i = 0; i < components.size(); ++i) {
        const GlyphComponent& c = components[i];
        uint16_t flags = 0x0001u;  // ARG_1_AND_2_ARE_WORDS
        if (!c.pointAligned) {
            flags |= 0x0002u;  // ARGS_ARE_XY_VALUES
        }
        if (i + 1u < components.size()) {
            flags |= 0x0020u;  // MORE_COMPONENTS
        }
        if (c.useScale) {
            flags |= 0x0008u;  // WE_HAVE_A_SCALE
        }
        putU16(&out, flags);
        putU16(&out, c.glyphIndex);
        if (c.pointAligned) {
            putI16(&out, static_cast<int16_t>(c.parentPoint));
            putI16(&out, static_cast<int16_t>(c.childPoint));
        } else {
            putI16(&out, static_cast<int16_t>(c.dx));
            putI16(&out, static_cast<int16_t>(c.dy));
        }
        if (c.useScale) {
            putI16(&out, c.scale);
        }
    }
    return out;
}

MiniFontBuilder::MiniFontBuilder() = default;

MiniFontBuilder& MiniFontBuilder::withSfntVersion(uint32_t value) {
    sfntVersion_ = value;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withIndexToLocFormat(int16_t value) {
    locFormat_ = value;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withUnitsPerEm(uint16_t value) {
    unitsPerEm_ = value;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withNumberOfHMetrics(uint16_t value) {
    hMetricCount_ = value;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withCmapFormat(uint16_t value) {
    cmapFormat_ = value;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withoutTable(const std::string& tag) {
    omitted_.push_back(tag);
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withTableOrder(const std::vector<std::string>& order) {
    order_ = order;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withBrokenCmapSubtable() {
    brokenCmap_ = true;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withCorruptCmapSubtable() {
    corruptCmap_ = true;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withOnlyBrokenCmapSubtable() {
    onlyBrokenCmap_ = true;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withSelfReferencingComposite() {
    selfRef_ = true;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withCompositeChain(uint16_t chainLength) {
    chainLength_ = chainLength;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withPointExplosion(uint16_t components,
                                                     uint16_t pointsPerComponent) {
    explodeComponents_ = components;
    explodePoints_ = pointsPerComponent;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withScaledComposite(int16_t scale) {
    compositeScale_ = scale;
    scaledComposite_ = true;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withPointAlignedComposite() {
    pointAlignedComposite_ = true;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withDummyTables(uint16_t count) {
    dummyTables_ = count;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withOutOfRangeTable(const std::string& tag) {
    outOfRangeTag_ = tag;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withOverlappingTables() {
    overlap_ = true;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withShortLoca() {
    shortLoca_ = true;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::truncatedTo(size_t bytes) {
    truncateTo_ = bytes;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withColorTables() {
    colorTables_ = true;
    colorLayersOnly_ = false;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withColorLayersOnly() {
    colorTables_ = true;
    colorLayersOnly_ = true;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withColorBases(const std::vector<ColorBaseSpec>& bases) {
    colorBases_ = bases;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withPaletteColors(const std::vector<PaletteColorSpec>& colors) {
    paletteColors_ = colors;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withColorBitmaps(const std::vector<ColorBitmapSpec>& bitmaps) {
    colorBitmaps_ = bitmaps;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withColrVersion(uint16_t version) {
    colrVersion_ = version;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withBadPaletteIndex() {
    badPaletteIndex_ = true;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withBitmapImageFormat(uint16_t imageFormat) {
    bitmapImageFormat_ = imageFormat;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withBitmapPpem(uint8_t ppem) {
    bitmapPpem_ = ppem;
    return *this;
}

MiniFontBuilder& MiniFontBuilder::withBitmapBitDepth(uint8_t bitDepth) {
    bitmapBitDepth_ = bitDepth;
    return *this;
}

MiniFont MiniFontBuilder::build() const {
    // ── 1. 字形表 ─────────────────────────────────────────────────────────
    std::vector<std::vector<uint8_t>> glyphs;

    // [0] .notdef —— 方框（4 点，单轮廓）。
    {
        std::vector<GlyphPoint> box;
        const GlyphPoint pts[4] = {{100, 0, true}, {500, 0, true}, {500, 700, true},
                                   {100, 700, true}};
        for (int i = 0; i < 4; ++i) {
            box.push_back(pts[i]);
        }
        std::vector<std::vector<GlyphPoint>> contours;
        contours.push_back(box);
        glyphs.push_back(buildSimpleGlyph(contours, 100, 0, 500, 700));
    }
    // [1] 'A' —— 三角形（4 点，其中末点是控制点 ⇒ 检验 on/off 曲线标志）。
    {
        std::vector<GlyphPoint> tri;
        const GlyphPoint pts[4] = {{0, 0, true}, {300, 700, true}, {600, 0, true},
                                   {300, 350, false}};
        for (int i = 0; i < 4; ++i) {
            tri.push_back(pts[i]);
        }
        std::vector<std::vector<GlyphPoint>> contours;
        contours.push_back(tri);
        glyphs.push_back(buildSimpleGlyph(contours, 0, 0, 600, 700));
    }
    // [2] 复合字形 —— 引用 [1] 并平移 (100, 0)；自引用模式下引用自己。
    {
        GlyphComponent comp;
        comp.glyphIndex = selfRef_ ? 2u : 1u;
        comp.dx = 100;
        comp.dy = 0;
        comp.useScale = scaledComposite_;
        comp.scale = compositeScale_;
        std::vector<GlyphComponent> comps;
        comps.push_back(comp);
        if (pointAlignedComposite_) {
            // 第二个分量：点对齐（父点 0 ↔ 子点 1）⇒ 偏移由点号算出。
            GlyphComponent aligned;
            aligned.glyphIndex = 0u;  // .notdef（首点 (100,0)，次点 (500,0)）
            aligned.pointAligned = true;
            aligned.parentPoint = 0;
            aligned.childPoint = 1;
            comps.push_back(aligned);
        }
        glyphs.push_back(buildCompositeGlyph(comps, 100, 0, 700, 700));
    }
    // [3] 空字形（loca 两端相等 ⇒ 空轮廓）。
    glyphs.push_back(std::vector<uint8_t>());
    // [4] 'B' —— 小方框（落在 hmtx 尾段里 ⇒ 共享最后一条推进量）。
    {
        std::vector<GlyphPoint> box;
        const GlyphPoint pts[4] = {{0, 0, true}, {200, 0, true}, {200, 300, true},
                                   {0, 300, true}};
        for (int i = 0; i < 4; ++i) {
            box.push_back(pts[i]);
        }
        std::vector<std::vector<GlyphPoint>> contours;
        contours.push_back(box);
        glyphs.push_back(buildSimpleGlyph(contours, 0, 0, 200, 300));
    }
    // [5..] 复合链（每层引用上一层）。
    uint16_t chainFirst = 0;
    for (uint16_t i = 0; i < chainLength_; ++i) {
        GlyphComponent comp;
        comp.glyphIndex = (i == 0) ? 2u : static_cast<uint16_t>(5u + i - 1u);
        comp.dx = 0;
        comp.dy = 0;
        std::vector<GlyphComponent> comps;
        comps.push_back(comp);
        glyphs.push_back(buildCompositeGlyph(comps, 0, 0, 700, 700));
        if (i == 0) {
            chainFirst = static_cast<uint16_t>(glyphs.size() - 1u);
        }
    }
    // 点数爆炸：一个大点数的简单字形 + 引用它很多次的复合字形。
    uint16_t explodeSimple = 0;
    uint16_t explodeComposite = 0;
    if (explodeComponents_ > 0u && explodePoints_ > 0u) {
        std::vector<GlyphPoint> many;
        for (uint32_t i = 0; i < explodePoints_; ++i) {
            GlyphPoint p;
            p.x = static_cast<int32_t>(i % 100);
            p.y = static_cast<int32_t>(i / 100);
            p.onCurve = true;
            many.push_back(p);
        }
        std::vector<std::vector<GlyphPoint>> contours;
        contours.push_back(many);
        glyphs.push_back(buildSimpleGlyph(contours, 0, 0, 100, 100));
        explodeSimple = static_cast<uint16_t>(glyphs.size() - 1u);
        std::vector<GlyphComponent> comps;
        for (uint16_t i = 0; i < explodeComponents_; ++i) {
            GlyphComponent comp;
            comp.glyphIndex = explodeSimple;
            comp.dx = 0;
            comp.dy = 0;
            comps.push_back(comp);
        }
        glyphs.push_back(buildCompositeGlyph(comps, 0, 0, 100, 100));
        explodeComposite = static_cast<uint16_t>(glyphs.size() - 1u);
    }

    const uint16_t numGlyphs = static_cast<uint16_t>(glyphs.size());

    // ── 2. glyf 与 loca ───────────────────────────────────────────────────
    std::vector<uint8_t> glyf;
    std::vector<uint32_t> glyphOffsets;
    for (size_t i = 0; i < glyphs.size(); ++i) {
        if ((glyf.size() % 2u) != 0u) {
            glyf.push_back(0);  // 字形按 2 字节对齐（短 loca 要求偏移为偶数）
        }
        glyphOffsets.push_back(static_cast<uint32_t>(glyf.size()));
        glyf.insert(glyf.end(), glyphs[i].begin(), glyphs[i].end());
    }
    if ((glyf.size() % 2u) != 0u) {
        glyf.push_back(0);
    }
    glyphOffsets.push_back(static_cast<uint32_t>(glyf.size()));

    std::vector<uint8_t> loca;
    for (size_t i = 0; i < glyphOffsets.size(); ++i) {
        if (locFormat_ == 0) {
            putU16(&loca, static_cast<uint16_t>(glyphOffsets[i] / 2u));
        } else {
            putU32(&loca, glyphOffsets[i]);
        }
    }
    if (shortLoca_ && !loca.empty()) {
        loca.resize(loca.size() - (locFormat_ == 0 ? 2u : 4u));
    }

    // ── 3. 各表 ───────────────────────────────────────────────────────────
    uint16_t maxPoints = 8;
    if (explodePoints_ > 0u) {
        maxPoints = explodePoints_;
    }
    std::vector<TableBlob> tables;
    TableBlob head;
    head.tag = "head";
    head.data = buildHead(unitsPerEm_, locFormat_);
    tables.push_back(head);
    TableBlob hhea;
    hhea.tag = "hhea";
    hhea.data = buildHhea(hMetricCount_);
    tables.push_back(hhea);
    TableBlob maxp;
    maxp.tag = "maxp";
    maxp.data = buildMaxp(numGlyphs, maxPoints);
    tables.push_back(maxp);
    TableBlob hmtx;
    hmtx.tag = "hmtx";
    hmtx.data = buildHmtx(numGlyphs, hMetricCount_);
    tables.push_back(hmtx);
    TableBlob cmap;
    cmap.tag = "cmap";
    cmap.data = buildCmap(cmapFormat_, brokenCmap_ || onlyBrokenCmap_, corruptCmap_,
                           onlyBrokenCmap_);
    tables.push_back(cmap);
    TableBlob locaBlob;
    locaBlob.tag = "loca";
    locaBlob.data = loca;
    tables.push_back(locaBlob);
    TableBlob glyfBlob;
    glyfBlob.tag = "glyf";
    glyfBlob.data = glyf;
    tables.push_back(glyfBlob);
    TableBlob name;
    name.tag = "name";
    name.data = buildName();
    tables.push_back(name);
    TableBlob os2;
    os2.tag = "OS/2";
    os2.data = buildOs2();
    tables.push_back(os2);
    TableBlob post;
    post.tag = "post";
    post.data = buildPost();
    tables.push_back(post);

    // ── 彩色表（COLR v0 + CPAL + CBDT + CBLC）──────────────────────────────
    std::vector<ColorBaseSpec> colorBases = colorBases_;
    std::vector<PaletteColorSpec> paletteColors = paletteColors_;
    std::vector<ColorBitmapSpec> colorBitmaps = colorBitmaps_;
    if (colorBases.empty()) {
        /* 教科书式默认：基字形 kGlyphA 两层（下层 = kGlyphNotdef/调色板 0，
           上层 = kGlyphA/调色板 1）。 */
        ColorBaseSpec base;
        base.glyphId = kGlyphA;
        ColorLayerSpec lower;
        lower.glyphId = kGlyphNotdef;
        lower.paletteIndex = 0u;
        ColorLayerSpec upper;
        upper.glyphId = kGlyphA;
        upper.paletteIndex = 1u;
        base.layers.push_back(lower);
        base.layers.push_back(upper);
        colorBases.push_back(base);
    }
    if (paletteColors.empty()) {
        PaletteColorSpec first;
        first.blue = 0x10u;
        first.green = 0x20u;
        first.red = 0x30u;
        first.alpha = 0xFFu;
        PaletteColorSpec second;
        second.blue = 0x40u;
        second.green = 0x50u;
        second.red = 0x60u;
        second.alpha = 0x80u;
        paletteColors.push_back(first);
        paletteColors.push_back(second);
    }
    if (colorBitmaps.empty()) {
        ColorBitmapSpec bitmap;
        bitmap.glyphId = kGlyphB;
        bitmap.imageFormat = bitmapImageFormat_;
        bitmap.width = 8u;
        bitmap.height = 9u;
        bitmap.bearingX = 1;
        bitmap.bearingY = 10;
        bitmap.advance = 8u;
        bitmap.payload.push_back(0x89u);
        bitmap.payload.push_back(0x50u);  /* 'P' */
        bitmap.payload.push_back(0x4Eu);  /* 'N' */
        bitmap.payload.push_back(0x47u);  /* 'G' */
        bitmap.payload.push_back(0x0Du);
        bitmap.payload.push_back(0x0Au);
        bitmap.payload.push_back(0x1Au);
        bitmap.payload.push_back(0x0Au);
        bitmap.payload.push_back(0x11u);
        bitmap.payload.push_back(0x22u);
        bitmap.payload.push_back(0x33u);
        bitmap.payload.push_back(0x44u);
        colorBitmaps.push_back(bitmap);
    }
    if (badPaletteIndex_) {
        /* 对抗路径：把第一个图层的调色板下标改成越界值。 */
        colorBases[0].layers[0].paletteIndex = 0xFFF0u;
    }
    if (colorTables_) {
        TableBlob colr;
        colr.tag = "COLR";
        colr.data = buildColr(colrVersion_, colorBases);
        tables.push_back(colr);

        TableBlob cpal;
        cpal.tag = "CPAL";
        cpal.data = buildCpal(paletteColors);
        tables.push_back(cpal);

        if (!colorLayersOnly_) {
            TableBlob cbdt;
            cbdt.tag = "CBDT";
            cbdt.data = buildCbdt(colorBitmaps);
            tables.push_back(cbdt);

            TableBlob cblc;
            cblc.tag = "CBLC";
            cblc.data = buildCblc(colorBitmaps, bitmapPpem_, bitmapBitDepth_);
            tables.push_back(cblc);
        }
    }
    for (uint16_t i = 0; i < dummyTables_; ++i) {
        TableBlob dummy;
        char tag[5] = {'d', 'u', 'm', 'm', '\0'};
        dummy.tag = std::string(tag, 4) + std::to_string(i);
        dummy.data.clear();  // 零长表：合法，不参与区间重叠判定
        tables.push_back(dummy);
    }

    // 删表。
    for (size_t i = 0; i < omitted_.size(); ++i) {
        for (size_t t = 0; t < tables.size(); ++t) {
            if (tables[t].tag == omitted_[i]) {
                tables.erase(tables.begin() + static_cast<long>(t));
                break;
            }
        }
    }

    // 物理排布顺序：order_ 里列出的 tag 排前面，其余保持默认顺序。
    if (!order_.empty()) {
        std::vector<TableBlob> ordered;
        for (size_t i = 0; i < order_.size(); ++i) {
            for (size_t t = 0; t < tables.size(); ++t) {
                if (tables[t].tag == order_[i]) {
                    ordered.push_back(tables[t]);
                    tables.erase(tables.begin() + static_cast<long>(t));
                    break;
                }
            }
        }
        ordered.insert(ordered.end(), tables.begin(), tables.end());
        tables = ordered;
    }

    const uint16_t numTables = static_cast<uint16_t>(tables.size());
    const size_t headerSize = 12u + 16u * static_cast<size_t>(numTables);
    std::vector<uint32_t> offsets(tables.size(), 0u);
    size_t cursor = headerSize;
    for (size_t i = 0; i < tables.size(); ++i) {
        cursor = (cursor + 3u) & ~static_cast<size_t>(3u);
        offsets[i] = static_cast<uint32_t>(cursor);
        cursor += tables[i].data.size();
    }
    const size_t fileSize = cursor;

    // 表目录（tag / checkSum / offset / length）+ sfnt 头。
    // ⚠ 头与目录必须落在**文件最前**（偏移 0 起）⇒ 先在独立缓冲里拼好再拷进去
    //   （直接往已按长度预分配的文件尾部 push 会把头写到表数据之后）。
    std::vector<uint8_t> headBytes;
    putU32(&headBytes, sfntVersion_);
    putU16(&headBytes, numTables);
    uint16_t entrySelector = 0;
    while ((1u << (entrySelector + 1)) <= numTables) {
        ++entrySelector;
    }
    const uint16_t searchRange = static_cast<uint16_t>((1u << entrySelector) * 16);
    putU16(&headBytes, searchRange);
    putU16(&headBytes, entrySelector);
    putU16(&headBytes, static_cast<uint16_t>(numTables * 16 - searchRange));
    for (size_t i = 0; i < tables.size(); ++i) {
        for (int k = 0; k < 4; ++k) {
            const char ch = (static_cast<size_t>(k) < tables[i].tag.size())
                                ? tables[i].tag[static_cast<size_t>(k)]
                                : ' ';
            headBytes.push_back(static_cast<uint8_t>(ch));
        }
        putU32(&headBytes, 0);  // checkSum（不验）
        putU32(&headBytes, offsets[i]);
        putU32(&headBytes, static_cast<uint32_t>(tables[i].data.size()));
    }

    std::vector<uint8_t> bytes(fileSize, 0u);
    if (headBytes.size() > bytes.size()) {
        headBytes.resize(bytes.size());
    }
    memcpy(bytes.data(), headBytes.data(), headBytes.size());
    for (size_t i = 0; i < tables.size(); ++i) {
        if (!tables[i].data.empty()) {
            memcpy(&bytes[offsets[i]], tables[i].data.data(), tables[i].data.size());
        }
    }

    // ── 4. 变异 ───────────────────────────────────────────────────────────
    MiniFont font;
    for (size_t i = 0; i < tables.size(); ++i) {
        const size_t rec = 12u + 16u * i;
        const std::string& tag = tables[i].tag;
        if (tag == "head") {
            font.headOffset = offsets[i];
        } else if (tag == "hhea") {
            font.hheaOffset = offsets[i];
        } else if (tag == "maxp") {
            font.maxpOffset = offsets[i];
        } else if (tag == "hmtx") {
            font.hmtxOffset = offsets[i];
        } else if (tag == "cmap") {
            font.cmapOffset = offsets[i];
        } else if (tag == "loca") {
            font.locaOffset = offsets[i];
        } else if (tag == "glyf") {
            font.glyfOffset = offsets[i];
            font.glyfLength = static_cast<uint32_t>(tables[i].data.size());
        } else if (tag == "name") {
            font.nameOffset = offsets[i];
        } else if (tag == "COLR") {
            font.colrOffset = offsets[i];
        } else if (tag == "CPAL") {
            font.cpalOffset = offsets[i];
        } else if (tag == "CBDT") {
            font.cbdtOffset = offsets[i];
        } else if (tag == "CBLC") {
            font.cblcOffset = offsets[i];
        }
        if (!outOfRangeTag_.empty() && tag == outOfRangeTag_) {
            patchU32(&bytes, rec + 8, static_cast<uint32_t>(fileSize + 100u));
        }
    }
    if (overlap_) {
        // 让 hmtx 与 loca 的区间重叠。
        for (size_t i = 0; i < tables.size(); ++i) {
            if (tables[i].tag == "loca") {
                for (size_t t = 0; t < tables.size(); ++t) {
                    if (tables[t].tag == "hmtx") {
                        patchU32(&bytes, 12u + 16u * t + 8u, offsets[i]);
                    }
                }
            }
        }
    }
    if (truncateTo_ != 0u && truncateTo_ < bytes.size()) {
        bytes.resize(truncateTo_);
    }

    font.bytes = bytes;
    font.numGlyphs = numGlyphs;
    font.chainFirstGlyph = chainFirst;
    font.chainLength = chainLength_;
    font.explodeSimpleGlyph = explodeSimple;
    font.explodeCompositeGlyph = explodeComposite;
    return font;
}

}  // namespace xguitest
