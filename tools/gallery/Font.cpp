/*==============================================================================
 *  XGUI — 控件画廊验收器（gallery）
 *------------------------------------------------------------------------------
 *  文件:   Font.cpp
 *  模块:   tools/devtools（引擎配套工具） / gallery（标注点阵）
 *  职责:   5x7 ASCII 点阵字模表 + 文本贴图
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      字模是**列主序**：每个字符 5 字节，每字节 bit0..bit6 = 该列自上而下的
 *      7 个像素（bit0 = 最上一行）。
 *
 *      **覆盖范围是刻意的**：只含画廊标注真正用到的字符（大写字母、数字、空格
 *      与少量符号）。小写字母不收录 ⇒ 控件名一律大写（标注是给人读的，不是
 *      给排版引擎练手的）。
 *------------------------------------------------------------------------------
 *  依赖:   无（纯点阵表 + 像素写入）
 *  导出:   gallery::MeasureText、gallery::DrawText
 *  不变量: 字模表只读；画布写入不越界
 *  线程:   ctx-confined（调用方独占画布）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版
 *============================================================================*/
#include "Font.h"

#include <cstddef>

namespace gallery {
namespace {

/// 点阵字模（列主序；bit0 = 该列最上一行）。
struct Glyph {
    char    ch;       ///< 字符
    uint8_t col[5];   ///< 5 列的像素位（bit0 = 顶行）
};

/// 字模表（静态、只读；按字符线性查找，50 余项，成本可忽略）。
const Glyph kGlyphs[] = {
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00}},
    {'!', {0x00, 0x00, 0x5F, 0x00, 0x00}},
    {'#', {0x36, 0x55, 0x14, 0x55, 0x36}},
    {'(', {0x00, 0x1C, 0x22, 0x41, 0x00}},
    {')', {0x41, 0x22, 0x1C, 0x00, 0x00}},
    {'*', {0x22, 0x1C, 0x3E, 0x1C, 0x22}},
    {'+', {0x00, 0x00, 0x3E, 0x00, 0x00}},
    {',', {0x00, 0x60, 0x20, 0x00, 0x00}},
    {'-', {0x00, 0x00, 0x08, 0x00, 0x00}},
    {'.', {0x00, 0x00, 0x40, 0x00, 0x00}},
    {'/', {0x60, 0x10, 0x08, 0x04, 0x03}},
    {'0', {0x3E, 0x41, 0x55, 0x41, 0x3E}},
    {'1', {0x40, 0x42, 0x7F, 0x00, 0x00}},
    {'2', {0x62, 0x51, 0x49, 0x45, 0x43}},
    {'3', {0x61, 0x41, 0x4D, 0x51, 0x43}},
    {'4', {0x14, 0x16, 0x1A, 0x7D, 0x71}},
    {'5', {0x6F, 0x45, 0x45, 0x51, 0x71}},
    {'6', {0x3C, 0x4A, 0x49, 0x49, 0x30}},
    {'7', {0x01, 0x01, 0x09, 0x05, 0x03}},
    {'8', {0x36, 0x49, 0x49, 0x49, 0x36}},
    {'9', {0x06, 0x49, 0x49, 0x29, 0x1E}},
    {':', {0x00, 0x00, 0x24, 0x00, 0x00}},
    {'=', {0x00, 0x00, 0x14, 0x00, 0x00}},
    {'?', {0x02, 0x01, 0x51, 0x09, 0x06}},
    {'[', {0x00, 0x00, 0x7F, 0x41, 0x00}},
    {']', {0x00, 0x41, 0x7F, 0x00, 0x00}},
    {'A', {0x7E, 0x09, 0x09, 0x09, 0x7E}},
    {'B', {0x7F, 0x49, 0x49, 0x49, 0x7F}},
    {'C', {0x3E, 0x41, 0x01, 0x01, 0x3E}},
    {'D', {0x7F, 0x41, 0x41, 0x41, 0x3E}},
    {'E', {0x7F, 0x49, 0x49, 0x49, 0x49}},
    {'F', {0x7F, 0x09, 0x09, 0x09, 0x09}},
    {'G', {0x3E, 0x41, 0x49, 0x49, 0x7E}},
    {'H', {0x7F, 0x08, 0x08, 0x08, 0x7F}},
    {'I', {0x41, 0x41, 0x7F, 0x41, 0x41}},
    {'J', {0x40, 0x40, 0x7F, 0x01, 0x01}},
    {'K', {0x7F, 0x08, 0x14, 0x22, 0x41}},
    {'L', {0x7F, 0x00, 0x00, 0x00, 0x40}},
    {'M', {0x7F, 0x06, 0x0A, 0x06, 0x7F}},
    {'N', {0x7F, 0x06, 0x0C, 0x12, 0x7F}},
    {'O', {0x3E, 0x41, 0x41, 0x41, 0x3E}},
    {'P', {0x7F, 0x09, 0x09, 0x09, 0x0E}},
    {'Q', {0x3E, 0x41, 0x49, 0x29, 0x4E}},
    {'R', {0x7F, 0x09, 0x09, 0x09, 0x7E}},
    {'S', {0x4E, 0x49, 0x49, 0x49, 0x71}},
    {'T', {0x01, 0x01, 0x7F, 0x01, 0x01}},
    {'U', {0x3F, 0x41, 0x41, 0x41, 0x3F}},
    {'V', {0x1F, 0x21, 0x41, 0x21, 0x1F}},
    {'W', {0x7F, 0x61, 0x11, 0x61, 0x7F}},
    {'X', {0x63, 0x14, 0x49, 0x14, 0x63}},
    {'Y', {0x03, 0x03, 0x7F, 0x03, 0x03}},
    {'Z', {0x61, 0x51, 0x49, 0x45, 0x43}},
};

/// 单字符宽度（5 列 + 1 列间距）。
constexpr int32_t kGlyphWidth = 5;
/// 单字符高度。
constexpr int32_t kGlyphHeight = 7;
/// 列间距。
constexpr int32_t kGlyphAdvance = 6;

/// 查字模（找不到返回空指针）。
const Glyph* FindGlyph(char c) {
    for (const Glyph& glyph : kGlyphs) {
        if (glyph.ch == c) {
            return &glyph;
        }
    }
    return nullptr;
}

}  // namespace

int32_t MeasureText(const char* text, int32_t scale) {
    if (text == nullptr) {
        return 0;
    }
    const int32_t s = (scale > 0) ? scale : 1;
    int32_t len = 0;
    for (const char* p = text; *p != '\0'; ++p) {
        ++len;
    }
    if (len == 0) {
        return 0;
    }
    return (len * kGlyphAdvance - 1) * s;
}

void DrawText(uint8_t* rgba, int32_t width, int32_t height, int32_t x, int32_t y,
              const char* text, uint8_t r, uint8_t g, uint8_t b, int32_t scale) {
    if (rgba == nullptr || text == nullptr) {
        return;
    }
    const int32_t s = (scale > 0) ? scale : 1;
    int32_t penX = x;
    for (const char* p = text; *p != '\0'; ++p) {
        const Glyph* glyph = FindGlyph(*p);
        if (glyph != nullptr) {
            for (int32_t col = 0; col < kGlyphWidth; ++col) {
                const uint8_t bits = glyph->col[col];
                for (int32_t row = 0; row < kGlyphHeight; ++row) {
                    if ((bits & (1u << row)) == 0u) {
                        continue;
                    }
                    for (int32_t sy = 0; sy < s; ++sy) {
                        const int32_t py = y + row * s + sy;
                        if (py < 0 || py >= height) {
                            continue;
                        }
                        for (int32_t sx = 0; sx < s; ++sx) {
                            const int32_t px = penX + col * s + sx;
                            if (px < 0 || px >= width) {
                                continue;
                            }
                            const size_t idx =
                                (static_cast<size_t>(py) * static_cast<size_t>(width) +
                                 static_cast<size_t>(px)) * 4u;
                            rgba[idx + 0] = r;
                            rgba[idx + 1] = g;
                            rgba[idx + 2] = b;
                            rgba[idx + 3] = 255u;
                        }
                    }
                }
            }
        }
        penX += kGlyphAdvance * s;
    }
}

}  // namespace gallery
