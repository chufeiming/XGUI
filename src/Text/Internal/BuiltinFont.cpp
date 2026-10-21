/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   BuiltinFont.cpp
 *  模块:   text（L3 文本与字体） / internal（内部数据模型）
 *  职责:   内建 5×7 位图字体的点阵数据与 XGBF1 字节构建实现
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **点阵是常量表**：构建器把它展开成 XGBF1 字节流，再交给**与宿主
 *      字体完全相同的解析器**（`parseFontBlob`）⇒ 内建字体与宿主字体走
 *      同一条代码路径，不会出现"只有内建字体能用"的旁路。
 *
 *      **"fi" 连字由 'f' 与 'i' 点阵拼合**：不另画一份点阵，避免两处维护
 *      同一字形而漂移。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、text/internal/builtinfont
 *  导出:   xgui::text::buildBuiltinFontBlob（内部）
 *  不变量: 输出字节流可被 parseFontBlob 解析成功
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L3 文本层真实实现）
 *============================================================================*/
#include "Text/Internal/BuiltinFont.h"

#include <string.h>

#include "Text/Internal/FontStore.h"

namespace xgui {
namespace text {
namespace {

/// 设计网格：5 列 × 7 行。
constexpr int32_t kGlyphCols = 5;
constexpr int32_t kGlyphRows = 7;

/// 字体单位与设计格的换算（em = 1000 ⇒ 每格 125 单位）。
constexpr int32_t kUnitsPerEm = 1000;
constexpr int32_t kUnitPerCell = 125;

/// 单元格宽 = 6 格 = 750 单位（5 列墨迹 + 1 列间隔）。
constexpr int32_t kAdvanceUnits = 750;

/// ascent = 7 行 = 875 单位；descent = 1 行 = 125 单位。
constexpr int32_t kAscentUnits = 875;
constexpr int32_t kDescentUnits = 125;

/// 墨迹盒（字体单位）。
constexpr int32_t kInkWidthUnits = kGlyphCols * kUnitPerCell;
constexpr int32_t kInkHeightUnits = kGlyphRows * kUnitPerCell;

/// 内建字体的可打印 ASCII 覆盖区间。
constexpr uint32_t kFirstCodepoint = 0x20u;
constexpr uint32_t kLastCodepoint = 0x7Eu;

/// `.notdef`（豆腐框）：5×7 空心矩形。
constexpr uint8_t kNotdefArt[kGlyphRows] = {0x1Fu, 0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x1Fu};

/// ASCII 点阵表（U+0020..U+007E，每字形 7 行，bit4 = 最左列）。
constexpr uint8_t kAsciiArt[95][kGlyphRows] = {
    {0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u},  /* 0x20 空格 */
    {0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x00u, 0x04u},  /* 0x21 ! */
    {0x0Au, 0x0Au, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u},  /* 0x22 " */
    {0x0Au, 0x0Au, 0x1Fu, 0x0Au, 0x1Fu, 0x0Au, 0x0Au},  /* 0x23 # */
    {0x04u, 0x0Fu, 0x14u, 0x0Eu, 0x05u, 0x1Eu, 0x04u},  /* 0x24 $ */
    {0x18u, 0x19u, 0x02u, 0x04u, 0x08u, 0x13u, 0x03u},  /* 0x25 % */
    {0x08u, 0x14u, 0x14u, 0x08u, 0x15u, 0x12u, 0x0Du},  /* 0x26 & */
    {0x04u, 0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u},  /* 0x27 ' */
    {0x02u, 0x04u, 0x08u, 0x08u, 0x08u, 0x04u, 0x02u},  /* 0x28 ( */
    {0x08u, 0x04u, 0x02u, 0x02u, 0x02u, 0x04u, 0x08u},  /* 0x29 ) */
    {0x00u, 0x04u, 0x15u, 0x0Eu, 0x15u, 0x04u, 0x00u},  /* 0x2A * */
    {0x00u, 0x04u, 0x04u, 0x1Fu, 0x04u, 0x04u, 0x00u},  /* 0x2B + */
    {0x00u, 0x00u, 0x00u, 0x00u, 0x04u, 0x04u, 0x08u},  /* 0x2C , */
    {0x00u, 0x00u, 0x00u, 0x1Fu, 0x00u, 0x00u, 0x00u},  /* 0x2D - */
    {0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x0Cu, 0x0Cu},  /* 0x2E . */
    {0x00u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x00u},  /* 0x2F / */
    {0x0Eu, 0x11u, 0x13u, 0x15u, 0x19u, 0x11u, 0x0Eu},  /* 0x30 0 */
    {0x04u, 0x0Cu, 0x04u, 0x04u, 0x04u, 0x04u, 0x0Eu},  /* 0x31 1 */
    {0x0Eu, 0x11u, 0x01u, 0x02u, 0x04u, 0x08u, 0x1Fu},  /* 0x32 2 */
    {0x1Fu, 0x02u, 0x04u, 0x02u, 0x01u, 0x11u, 0x0Eu},  /* 0x33 3 */
    {0x02u, 0x06u, 0x0Au, 0x12u, 0x1Fu, 0x02u, 0x02u},  /* 0x34 4 */
    {0x1Fu, 0x10u, 0x1Eu, 0x01u, 0x01u, 0x11u, 0x0Eu},  /* 0x35 5 */
    {0x06u, 0x08u, 0x10u, 0x1Eu, 0x11u, 0x11u, 0x0Eu},  /* 0x36 6 */
    {0x1Fu, 0x01u, 0x02u, 0x04u, 0x08u, 0x08u, 0x08u},  /* 0x37 7 */
    {0x0Eu, 0x11u, 0x11u, 0x0Eu, 0x11u, 0x11u, 0x0Eu},  /* 0x38 8 */
    {0x0Eu, 0x11u, 0x11u, 0x0Fu, 0x01u, 0x02u, 0x0Cu},  /* 0x39 9 */
    {0x00u, 0x0Cu, 0x0Cu, 0x00u, 0x0Cu, 0x0Cu, 0x00u},  /* 0x3A : */
    {0x00u, 0x0Cu, 0x0Cu, 0x00u, 0x04u, 0x04u, 0x08u},  /* 0x3B ; */
    {0x02u, 0x04u, 0x08u, 0x10u, 0x08u, 0x04u, 0x02u},  /* 0x3C < */
    {0x00u, 0x00u, 0x1Fu, 0x00u, 0x1Fu, 0x00u, 0x00u},  /* 0x3D = */
    {0x08u, 0x04u, 0x02u, 0x01u, 0x02u, 0x04u, 0x08u},  /* 0x3E > */
    {0x0Eu, 0x11u, 0x01u, 0x02u, 0x04u, 0x00u, 0x04u},  /* 0x3F ? */
    {0x0Eu, 0x11u, 0x01u, 0x0Du, 0x15u, 0x15u, 0x0Eu},  /* 0x40 @ */
    {0x0Eu, 0x11u, 0x11u, 0x1Fu, 0x11u, 0x11u, 0x11u},  /* 0x41 A */
    {0x1Eu, 0x11u, 0x11u, 0x1Eu, 0x11u, 0x11u, 0x1Eu},  /* 0x42 B */
    {0x0Eu, 0x11u, 0x10u, 0x10u, 0x10u, 0x11u, 0x0Eu},  /* 0x43 C */
    {0x1Cu, 0x12u, 0x11u, 0x11u, 0x11u, 0x12u, 0x1Cu},  /* 0x44 D */
    {0x1Fu, 0x10u, 0x10u, 0x1Eu, 0x10u, 0x10u, 0x1Fu},  /* 0x45 E */
    {0x1Fu, 0x10u, 0x10u, 0x1Eu, 0x10u, 0x10u, 0x10u},  /* 0x46 F */
    {0x0Eu, 0x11u, 0x10u, 0x17u, 0x11u, 0x11u, 0x0Fu},  /* 0x47 G */
    {0x11u, 0x11u, 0x11u, 0x1Fu, 0x11u, 0x11u, 0x11u},  /* 0x48 H */
    {0x0Eu, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x0Eu},  /* 0x49 I */
    {0x07u, 0x02u, 0x02u, 0x02u, 0x02u, 0x12u, 0x0Cu},  /* 0x4A J */
    {0x11u, 0x12u, 0x14u, 0x18u, 0x14u, 0x12u, 0x11u},  /* 0x4B K */
    {0x10u, 0x10u, 0x10u, 0x10u, 0x10u, 0x10u, 0x1Fu},  /* 0x4C L */
    {0x11u, 0x1Bu, 0x15u, 0x15u, 0x11u, 0x11u, 0x11u},  /* 0x4D M */
    {0x11u, 0x19u, 0x15u, 0x13u, 0x11u, 0x11u, 0x11u},  /* 0x4E N */
    {0x0Eu, 0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x0Eu},  /* 0x4F O */
    {0x1Eu, 0x11u, 0x11u, 0x1Eu, 0x10u, 0x10u, 0x10u},  /* 0x50 P */
    {0x0Eu, 0x11u, 0x11u, 0x11u, 0x15u, 0x12u, 0x0Du},  /* 0x51 Q */
    {0x1Eu, 0x11u, 0x11u, 0x1Eu, 0x14u, 0x12u, 0x11u},  /* 0x52 R */
    {0x0Fu, 0x10u, 0x10u, 0x0Eu, 0x01u, 0x01u, 0x1Eu},  /* 0x53 S */
    {0x1Fu, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u},  /* 0x54 T */
    {0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x0Eu},  /* 0x55 U */
    {0x11u, 0x11u, 0x11u, 0x11u, 0x11u, 0x0Au, 0x04u},  /* 0x56 V */
    {0x11u, 0x11u, 0x11u, 0x15u, 0x15u, 0x1Bu, 0x11u},  /* 0x57 W */
    {0x11u, 0x11u, 0x0Au, 0x04u, 0x0Au, 0x11u, 0x11u},  /* 0x58 X */
    {0x11u, 0x11u, 0x0Au, 0x04u, 0x04u, 0x04u, 0x04u},  /* 0x59 Y */
    {0x1Fu, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x1Fu},  /* 0x5A Z */
    {0x0Eu, 0x08u, 0x08u, 0x08u, 0x08u, 0x08u, 0x0Eu},  /* 0x5B [ */
    {0x00u, 0x10u, 0x08u, 0x04u, 0x02u, 0x01u, 0x00u},  /* 0x5C \ */
    {0x0Eu, 0x02u, 0x02u, 0x02u, 0x02u, 0x02u, 0x0Eu},  /* 0x5D ] */
    {0x04u, 0x0Au, 0x11u, 0x00u, 0x00u, 0x00u, 0x00u},  /* 0x5E ^ */
    {0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x1Fu},  /* 0x5F _ */
    {0x08u, 0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u},  /* 0x60 ` */
    {0x00u, 0x00u, 0x0Eu, 0x01u, 0x0Fu, 0x11u, 0x0Fu},  /* 0x61 a */
    {0x10u, 0x10u, 0x1Eu, 0x11u, 0x11u, 0x11u, 0x1Eu},  /* 0x62 b */
    {0x00u, 0x00u, 0x0Eu, 0x10u, 0x10u, 0x11u, 0x0Eu},  /* 0x63 c */
    {0x01u, 0x01u, 0x0Fu, 0x11u, 0x11u, 0x11u, 0x0Fu},  /* 0x64 d */
    {0x00u, 0x00u, 0x0Eu, 0x11u, 0x1Fu, 0x10u, 0x0Eu},  /* 0x65 e */
    {0x06u, 0x09u, 0x08u, 0x1Cu, 0x08u, 0x08u, 0x08u},  /* 0x66 f */
    {0x00u, 0x00u, 0x0Fu, 0x11u, 0x0Fu, 0x01u, 0x0Eu},  /* 0x67 g */
    {0x10u, 0x10u, 0x1Eu, 0x11u, 0x11u, 0x11u, 0x11u},  /* 0x68 h */
    {0x04u, 0x00u, 0x0Cu, 0x04u, 0x04u, 0x04u, 0x0Eu},  /* 0x69 i */
    {0x02u, 0x00u, 0x06u, 0x02u, 0x02u, 0x12u, 0x0Cu},  /* 0x6A j */
    {0x10u, 0x10u, 0x12u, 0x14u, 0x18u, 0x14u, 0x12u},  /* 0x6B k */
    {0x0Cu, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x0Eu},  /* 0x6C l */
    {0x00u, 0x00u, 0x1Au, 0x15u, 0x15u, 0x15u, 0x15u},  /* 0x6D m */
    {0x00u, 0x00u, 0x1Eu, 0x11u, 0x11u, 0x11u, 0x11u},  /* 0x6E n */
    {0x00u, 0x00u, 0x0Eu, 0x11u, 0x11u, 0x11u, 0x0Eu},  /* 0x6F o */
    {0x00u, 0x00u, 0x1Eu, 0x11u, 0x1Eu, 0x10u, 0x10u},  /* 0x70 p */
    {0x00u, 0x00u, 0x0Fu, 0x11u, 0x0Fu, 0x01u, 0x01u},  /* 0x71 q */
    {0x00u, 0x00u, 0x16u, 0x19u, 0x10u, 0x10u, 0x10u},  /* 0x72 r */
    {0x00u, 0x00u, 0x0Fu, 0x10u, 0x0Eu, 0x01u, 0x1Eu},  /* 0x73 s */
    {0x08u, 0x08u, 0x1Cu, 0x08u, 0x08u, 0x09u, 0x06u},  /* 0x74 t */
    {0x00u, 0x00u, 0x11u, 0x11u, 0x11u, 0x13u, 0x0Du},  /* 0x75 u */
    {0x00u, 0x00u, 0x11u, 0x11u, 0x11u, 0x0Au, 0x04u},  /* 0x76 v */
    {0x00u, 0x00u, 0x11u, 0x11u, 0x15u, 0x15u, 0x0Au},  /* 0x77 w */
    {0x00u, 0x00u, 0x11u, 0x0Au, 0x04u, 0x0Au, 0x11u},  /* 0x78 x */
    {0x00u, 0x00u, 0x11u, 0x11u, 0x0Fu, 0x01u, 0x0Eu},  /* 0x79 y */
    {0x00u, 0x00u, 0x1Fu, 0x02u, 0x04u, 0x08u, 0x1Fu},  /* 0x7A z */
    {0x02u, 0x04u, 0x04u, 0x08u, 0x04u, 0x04u, 0x02u},  /* 0x7B { */
    {0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u, 0x04u},  /* 0x7C | */
    {0x08u, 0x04u, 0x04u, 0x02u, 0x04u, 0x04u, 0x08u},  /* 0x7D } */
    {0x00u, 0x00u, 0x08u, 0x15u, 0x02u, 0x00u, 0x00u}   /* 0x7E ~ */
};

/// 字偶表项（字符对 ⇒ 调整量，字体单位；负值 = 收紧）。
struct KernPair {
    uint32_t left;
    uint32_t right;
    int32_t  adjust;
};

/// 内建字体的字偶表（常见拉丁组合）。
constexpr KernPair kKernPairs[] = {
    {'A', 'V', -60}, {'A', 'T', -70}, {'A', 'W', -50}, {'A', 'Y', -70},
    {'V', 'A', -60}, {'W', 'A', -50}, {'Y', 'A', -70}, {'T', 'o', -60},
    {'T', 'a', -60}, {'Y', 'o', -70}, {'P', '.', -90}, {'F', '.', -90},
    {'r', '.', -50}, {'v', '.', -50}, {'y', '.', -50}, {'L', 'T', -70},
    {'L', 'V', -60}, {'L', 'Y', -70}
};

/// "fi" 连字：'f' 与 'i' 的点阵下标（相对 kAsciiArt）。
constexpr int32_t kLigFIndex = 'f' - static_cast<int32_t>(kFirstCodepoint);
constexpr int32_t kLigIIndex = 'i' - static_cast<int32_t>(kFirstCodepoint);

/// 连字位图的列数（'f' 占 5 列，'i' 偏移 4 列 ⇒ 共 9 列）。
constexpr int32_t kLigCols = 9;

/// 连字推进量（8 列墨迹 = 1000 单位）。
constexpr int32_t kLigAdvanceUnits = 1000;

/// 写入小端 u16。
void putU16(std::vector<uint8_t>* out, uint16_t v) {
    out->push_back(static_cast<uint8_t>(v & 0xFFu));
    out->push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

/// 写入小端 u32。
void putU32(std::vector<uint8_t>* out, uint32_t v) {
    out->push_back(static_cast<uint8_t>(v & 0xFFu));
    out->push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out->push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out->push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

/// 写入小端 i32。
void putI32(std::vector<uint8_t>* out, int32_t v) {
    putU32(out, static_cast<uint32_t>(v));
}

/// 写入小端 i16。
void putI16(std::vector<uint8_t>* out, int16_t v) {
    putU16(out, static_cast<uint16_t>(v));
}

/// 点阵行 → 覆盖率字节（0 或 255），并按列偏移放置（写入字形局部缓冲）。
void blitRow(const uint8_t* art, int32_t row, int32_t xOffset, int32_t cols,
             std::vector<uint8_t>* out) {
    for (int32_t c = 0; c < kGlyphCols; ++c) {
        const uint8_t bit = static_cast<uint8_t>(1u << (4 - c));
        if ((art[row] & bit) != 0u) {
            const size_t idx = static_cast<size_t>(row) * static_cast<size_t>(cols) +
                               static_cast<size_t>(xOffset + c);
            if (idx < out->size()) {
                (*out)[idx] = 255u;
            }
        }
    }
}

/// 生成一个字形的位图缓冲（行优先，0/255 覆盖率）。
std::vector<uint8_t> makeGlyphBitmap(int32_t cols, const uint8_t* art, int32_t xOffset) {
    std::vector<uint8_t> bitmap(static_cast<size_t>(cols) * static_cast<size_t>(kGlyphRows), 0u);
    for (int32_t r = 0; r < kGlyphRows; ++r) {
        blitRow(art, r, xOffset, cols, &bitmap);
    }
    return bitmap;
}

/// 把一个缓冲追加到位图段。
void appendBitmap(std::vector<uint8_t>* segment, const std::vector<uint8_t>& bitmap) {
    segment->insert(segment->end(), bitmap.begin(), bitmap.end());
}

}  // namespace

XgStatus buildBuiltinFontBlob(std::vector<uint8_t>* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 字形数：.notdef + 95 个 ASCII + 1 个连字结果字形。 */
    const size_t glyphCount = 1u + (kLastCodepoint - kFirstCodepoint + 1u) + 1u;

    /* ── 位图段 ───────────────────────────────────────────────────────────── */
    std::vector<uint8_t> bitmaps;
    uint32_t bitmapOffset = 0u;
    appendBitmap(&bitmaps, makeGlyphBitmap(kGlyphCols, kNotdefArt, 0));
    bitmapOffset = static_cast<uint32_t>(bitmaps.size());
    for (uint32_t cp = kFirstCodepoint; cp <= kLastCodepoint; ++cp) {
        const int32_t artIndex = static_cast<int32_t>(cp - kFirstCodepoint);
        appendBitmap(&bitmaps, makeGlyphBitmap(kGlyphCols, kAsciiArt[artIndex], 0));
    }
    const uint32_t ligBitmapOffset = static_cast<uint32_t>(bitmaps.size());
    {
        std::vector<uint8_t> lig = makeGlyphBitmap(kLigCols, kAsciiArt[kLigFIndex], 0);
        for (int32_t r = 0; r < kGlyphRows; ++r) {
            blitRow(kAsciiArt[kLigIIndex], r, 4, kLigCols, &lig);
        }
        appendBitmap(&bitmaps, lig);
    }

    /* ── 字形表 ───────────────────────────────────────────────────────────── */
    std::vector<uint8_t> glyphTable;
    glyphTable.reserve(glyphCount * 24u);
    /* .notdef */
    putU32(&glyphTable, 0xFFFFFFFFu);
    putI32(&glyphTable, kAdvanceUnits);
    putU32(&glyphTable, 0u);
    putU16(&glyphTable, static_cast<uint16_t>(kInkWidthUnits));
    putU16(&glyphTable, static_cast<uint16_t>(kInkHeightUnits));
    putI16(&glyphTable, 0);
    putI16(&glyphTable, static_cast<int16_t>(kInkHeightUnits));
    glyphTable.push_back(static_cast<uint8_t>(kGlyphCols));
    glyphTable.push_back(static_cast<uint8_t>(kGlyphRows));
    putU16(&glyphTable, 0u);
    /* ASCII */
    for (uint32_t cp = kFirstCodepoint; cp <= kLastCodepoint; ++cp) {
        const bool blank = (cp == 0x20u);
        putU32(&glyphTable, cp);
        putI32(&glyphTable, kAdvanceUnits);
        putU32(&glyphTable, bitmapOffset);
        putU16(&glyphTable, static_cast<uint16_t>(blank ? 0 : kInkWidthUnits));
        putU16(&glyphTable, static_cast<uint16_t>(blank ? 0 : kInkHeightUnits));
        putI16(&glyphTable, 0);
        putI16(&glyphTable, static_cast<int16_t>(blank ? 0 : kInkHeightUnits));
        glyphTable.push_back(static_cast<uint8_t>(kGlyphCols));
        glyphTable.push_back(static_cast<uint8_t>(kGlyphRows));
        putU16(&glyphTable, 0u);
        bitmapOffset += static_cast<uint32_t>(kGlyphCols * kGlyphRows);
    }
    /* 连字结果字形（无直接码点映射） */
    putU32(&glyphTable, 0xFFFFFFFFu);
    putI32(&glyphTable, kLigAdvanceUnits);
    putU32(&glyphTable, ligBitmapOffset);
    putU16(&glyphTable, static_cast<uint16_t>(kLigAdvanceUnits));
    putU16(&glyphTable, static_cast<uint16_t>(kInkHeightUnits));
    putI16(&glyphTable, 0);
    putI16(&glyphTable, static_cast<int16_t>(kInkHeightUnits));
    glyphTable.push_back(static_cast<uint8_t>(kLigCols));
    glyphTable.push_back(static_cast<uint8_t>(kGlyphRows));
    putU16(&glyphTable, 0u);

    /* ── kern 段 / lig 段 ─────────────────────────────────────────────────── */
    std::vector<uint8_t> kernSection;
    for (const KernPair& p : kKernPairs) {
        putU32(&kernSection, p.left);
        putU32(&kernSection, p.right);
        putI32(&kernSection, p.adjust);
    }
    std::vector<uint8_t> ligSection;
    putU32(&ligSection, static_cast<uint32_t>('f'));
    putU32(&ligSection, static_cast<uint32_t>('i'));
    putU16(&ligSection, static_cast<uint16_t>(glyphCount - 1u));

    /* ── 头部 ─────────────────────────────────────────────────────────────── */
    const size_t familyLen = strlen(kBuiltinFamily);
    out->clear();
    out->reserve(kFontHeaderSize + familyLen + glyphTable.size() + bitmaps.size() +
                  kernSection.size() + ligSection.size());
    out->insert(out->end(), kFontMagic, kFontMagic + 4);
    putU16(out, 1u);
    putU16(out, 48u);
    putU16(out, static_cast<uint16_t>(kUnitsPerEm));
    putU32(out, static_cast<uint32_t>(glyphCount));
    putI16(out, static_cast<int16_t>(kAscentUnits));
    putI16(out, static_cast<int16_t>(kDescentUnits));
    putI16(out, 0);
    putI16(out, -100);   /* underlinePosition */
    putI16(out, 50);     /* underlineThickness */
    putI16(out, 250);    /* strikeoutPosition */
    putI16(out, 50);     /* strikeoutThickness */
    putU16(out, 0u);     /* fsType：可嵌入 */
    putU16(out, static_cast<uint16_t>(familyLen));
    out->push_back(0u);  /* style：正体 */
    out->push_back(4u);  /* weight：400 */
    out->push_back(1u);  /* stretch：100 */
    out->push_back(3u);  /* flags：bit0 kern + bit1 lig */
    putU16(out, 0u);     /* reserved */
    putU16(out, static_cast<uint16_t>(sizeof(kKernPairs) / sizeof(kKernPairs[0])));
    putU16(out, 1u);     /* ligCount */
    putU16(out, 0u);     /* reserved2 */
    putU32(out, static_cast<uint32_t>(bitmaps.size()));
    out->insert(out->end(), kBuiltinFamily, kBuiltinFamily + familyLen);
    out->insert(out->end(), glyphTable.begin(), glyphTable.end());
    out->insert(out->end(), bitmaps.begin(), bitmaps.end());
    out->insert(out->end(), kernSection.begin(), kernSection.end());
    out->insert(out->end(), ligSection.begin(), ligSection.end());
    return XG_OK;
}

}  // namespace text
}  // namespace xgui
