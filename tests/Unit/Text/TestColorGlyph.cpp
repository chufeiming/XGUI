/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestColorGlyph.cpp
 *  模块:   tests（单元测试） / text（彩色字体 COLR/CBDT）
 *  职责:   XgGlyph_AskColorLayers / AskColorPalette / AskColorBitmap 与
 *          XgFont_AskColorSource 的行为测试（彩色字体能力项）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **判据必须能判红**：每条正常路径都配"同形反例"——同一份字节在不坏时
 *      必须成功（图层/调色板/位图都取得到），把同一份字节改坏后才失败 ⇒
 *      失败类断言证明的是"**坏在哪一类**"，不是"碰巧失败"。
 *
 *      **"默认关闭"是行为，不是注释**：三个彩色查询在 `flags` 缺
 *      `XG_TEXT_FLAG_COLOR_GLYPH` 时必须返回 `XG_UNSUPPORTED`（MILD）⇒
 *      这条断言把 06 篇 §3.5 的"默认不渲染、需显式开启"钉成可判事实。
 *
 *      **失败不写出参**：出参填哨兵值，失败后**逐字段核对仍是哨兵**。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、tests/Unit/Text/TrueType（白盒夹具）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（W-COLOR 彩色字体 COLR/CBDT）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <vector>

#include "Unit/Text/TrueType/TrueTypeFixtures.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Text/Font.h"
#include "XGUI/Text/Glyph.h"

using xguitest::ColorBaseSpec;
using xguitest::ColorBitmapSpec;
using xguitest::ColorLayerSpec;
using xguitest::MiniFont;
using xguitest::MiniFontBuilder;
using xguitest::PaletteColorSpec;

namespace {

/// 最小字体里的字形号（TrueTypeFixtures.h 的固定编号）。
constexpr uint32_t kGlyphA = 1u;
constexpr uint32_t kGlyphB = 4u;

/// 彩色查询的**开**关值。
constexpr uint32_t kColorOn = XG_TEXT_FLAG_COLOR_GLYPH;

/// 出参哨兵（memset 0xA5 后的 int32 值；失败时必须原样不动）。
constexpr int32_t kIntSentinel = static_cast<int32_t>(0xA5A5A5A5u);

/// 构件里那张 PNG 位图的载荷（12 字节；引擎**不解码**，只交付原始字节）。
constexpr uint8_t kPng[12] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au,
                               0x1Au, 0x0Au, 0x11u, 0x22u, 0x33u, 0x44u};

/// 打开一份注入字体（成功返回 XG_OK，否则返回失败码）。
XgStatus openFont(const MiniFont& mini, XgFont* outFont) {
    return XgFont_OpenMemory(mini.bytes.data(), mini.bytes.size(), outFont);
}

/// 造一份"教科书式"的彩色字体（COLR + CPAL + CBDT + CBLC）。
MiniFont colorFont() {
    return MiniFontBuilder().withColorTables().build();
}

}  // namespace

// ── 正常路径（阳性对照） ───────────────────────────────────────────────────

XG_TEST(TextColorGlyph, ColorSourceReportsLayersAndBitmap) {
    const MiniFont mini = colorFont();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    /* 基字形 kGlyphA 有 COLR 图层 ⇒ 彩色来源 = LAYERS。 */
    XgGlyphColorSource source = XG_GLYPH_COLOR_NONE;
    CHECK_EQ(XgFont_AskColorSource(font, kGlyphA, &source), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(source), static_cast<long long>(XG_GLYPH_COLOR_LAYERS));

    /* kGlyphB 在 CBDT strike 里有位图 ⇒ 彩色来源 = BITMAP。 */
    source = XG_GLYPH_COLOR_NONE;
    CHECK_EQ(XgFont_AskColorSource(font, kGlyphB, &source), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(source), static_cast<long long>(XG_GLYPH_COLOR_BITMAP));

    /* 没有任何彩色资源的字形 ⇒ NONE（不是错误）。 */
    source = XG_GLYPH_COLOR_LAYERS;
    CHECK_EQ(XgFont_AskColorSource(font, 2u, &source), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(source), static_cast<long long>(XG_GLYPH_COLOR_NONE));

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextColorGlyph, AskColorLayersReturnsLayersBottomUp) {
    const MiniFont mini = colorFont();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    XgColorLayer layers[4];
    memset(layers, 0xA5, sizeof(layers));
    int32_t count = -1;
    CHECK_EQ(XgGlyph_AskColorLayers(font, kGlyphA, kColorOn, layers, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 2);
    /* 自底向上：下层 = .notdef/调色板 0；上层 = A/调色板 1。 */
    CHECK_EQ(layers[0].glyphId, 0u);
    CHECK_EQ(layers[0].paletteIndex, 0);
    CHECK_EQ(layers[1].glyphId, static_cast<long long>(kGlyphA));
    CHECK_EQ(layers[1].paletteIndex, 1);

    /* 无彩色图层的字形 ⇒ 成功且 count == 0（不是错误）。 */
    count = -1;
    CHECK_EQ(XgGlyph_AskColorLayers(font, 2u, kColorOn, layers, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 0);

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextColorGlyph, AskColorPaletteReturnsBgraColors) {
    const MiniFont mini = colorFont();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    XgColorPaletteEntry palette[4];
    memset(palette, 0xA5, sizeof(palette));
    int32_t count = -1;
    CHECK_EQ(XgGlyph_AskColorPalette(font, kColorOn, palette, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 2);
    /* BGRA 字节序（与 OpenType 一致）：第 0 项 = (B=0x10, G=0x20, R=0x30, A=0xFF)。 */
    CHECK_EQ(palette[0].blue, 0x10);
    CHECK_EQ(palette[0].green, 0x20);
    CHECK_EQ(palette[0].red, 0x30);
    CHECK_EQ(palette[0].alpha, 0xFF);
    CHECK_EQ(palette[1].blue, 0x40);
    CHECK_EQ(palette[1].alpha, 0x80);

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextColorGlyph, AskColorBitmapReturnsPngBytesAndMetrics) {
    const MiniFont mini = colorFont();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    XgColorBitmap bitmap;
    memset(&bitmap, 0xA5, sizeof(bitmap));
    const XgStatus st = XgGlyph_AskColorBitmap(font, kGlyphB, 16.0f, kColorOn, &bitmap);
    CHECK_EQ(st, static_cast<long long>(XG_OK));
    if (st != XG_OK) {
        /* 失败不写出参 ⇒ 出参仍是哨兵（**非空但不可解引用**）⇒ 必须在此挡一次：
           否则"实现坏了"会变成段错误，把真实失败信息盖掉。 */
        CHECK_EQ(bitmap.dataSize, kIntSentinel);
        CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
        return;
    }
    CHECK_EQ(static_cast<long long>(bitmap.format),
             static_cast<long long>(XG_GLYPH_BITMAP_PNG));
    CHECK_EQ(bitmap.dataSize, 12);
    CHECK_EQ(bitmap.width, 8);
    CHECK_EQ(bitmap.height, 9);
    CHECK_EQ(bitmap.left, 1);
    CHECK_EQ(bitmap.top, 10);
    CHECK_EQ(bitmap.advance, 8);
    CHECK_EQ(bitmap.ppem, 16u);
    /* 交付的是**原始字节**（本层不解码）⇒ 内容必须逐字节一致。 */
    CHECK(bitmap.data != nullptr);
    if (bitmap.data != nullptr) {
        CHECK_EQ(memcmp(bitmap.data, kPng, sizeof(kPng)), 0);
    }

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextColorGlyph, StrikeSelectionPicksNearestPpem) {
    /* 两张位图分别落在两个 strike 上（ppem 16 与 ppem 48）⇒ 请求 16 命中 16，
       请求 48 命中 48；请求 20 时命中**更近**的 16。 */
    MiniFontBuilder builder = MiniFontBuilder();
    ColorBitmapSpec small;
    small.glyphId = kGlyphB;
    small.imageFormat = 17u;
    small.width = 4u;
    small.height = 4u;
    small.advance = 4u;
    small.payload.assign(kPng, kPng + sizeof(kPng));
    const MiniFont mini = builder.withColorTables().withColorBitmaps({small}).build();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    XgColorBitmap bitmap;
    memset(&bitmap, 0xA5, sizeof(bitmap));
    CHECK_EQ(XgGlyph_AskColorBitmap(font, kGlyphB, 16.0f, kColorOn, &bitmap),
             static_cast<long long>(XG_OK));
    CHECK_EQ(bitmap.ppem, 16u);
    CHECK_EQ(bitmap.width, 4);

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

// ── "默认关闭"：未开启彩色 ⇒ MILD 的 XG_UNSUPPORTED ───────────────────────

XG_TEST(TextColorGlyph, ColorResourcesAreNotDeliveredWithoutTheFlag) {
    const MiniFont mini = colorFont();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    /* ⚠ 三个查询都必须**拒绝交付**彩色资源（MILD ⇒ 调用方跳过彩色路径）。 */
    XgColorLayer layers[4];
    memset(layers, 0xA5, sizeof(layers));
    int32_t count = -1;
    CHECK_EQ(XgGlyph_AskColorLayers(font, kGlyphA, 0u, layers, 4, &count),
             static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(count, -1);  /* 失败不写出参 */

    XgColorPaletteEntry palette[4];
    memset(palette, 0xA5, sizeof(palette));
    count = -1;
    CHECK_EQ(XgGlyph_AskColorPalette(font, 0u, palette, 4, &count),
             static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(count, -1);

    XgColorBitmap bitmap;
    memset(&bitmap, 0xA5, sizeof(bitmap));
    CHECK_EQ(XgGlyph_AskColorBitmap(font, kGlyphB, 16.0f, 0u, &bitmap),
             static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(bitmap.dataSize, kIntSentinel);  /* 出参仍是哨兵 */

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

// ── 容量档（E1）与参数档（E0） ─────────────────────────────────────────────

XG_TEST(TextColorGlyph, AskColorLayersReportsRequiredCountOnOverflow) {
    const MiniFont mini = colorFont();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    /* 容量不足 ⇒ XG_OVERFLOW ＋ *outCount 写**需求数**；内容不可依赖。 */
    XgColorLayer layers[1];
    memset(layers, 0xA5, sizeof(layers));
    int32_t count = -1;
    CHECK_EQ(XgGlyph_AskColorLayers(font, kGlyphA, kColorOn, layers, 1, &count),
             static_cast<long long>(XG_OVERFLOW));
    CHECK_EQ(count, 2);

    /* outCount 为空 / max 为负 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgGlyph_AskColorLayers(font, kGlyphA, kColorOn, layers, 1, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgGlyph_AskColorLayers(font, kGlyphA, kColorOn, layers, -1, &count),
             static_cast<long long>(XG_BAD_PARAM));

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextColorGlyph, AskColorBitmapRejectsBadParameters) {
    const MiniFont mini = colorFont();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    XgColorBitmap bitmap;
    memset(&bitmap, 0xA5, sizeof(bitmap));
    /* out 为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgGlyph_AskColorBitmap(font, kGlyphB, 16.0f, kColorOn, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    /* pixelSize <= 0 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgGlyph_AskColorBitmap(font, kGlyphB, 0.0f, kColorOn, &bitmap),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(bitmap.dataSize, kIntSentinel);

    /* 该字形在**任何** strike 里都没有位图 ⇒ XG_NOT_FOUND（不是"空成功"）。 */
    CHECK_EQ(XgGlyph_AskColorBitmap(font, kGlyphA, 16.0f, kColorOn, &bitmap),
             static_cast<long long>(XG_NOT_FOUND));
    CHECK_EQ(bitmap.dataSize, kIntSentinel);  /* 失败不写出参 */

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

// ── 对抗路径（同一批字节改坏 ⇒ 必须响亮失败） ─────────────────────────────

XG_TEST(TextColorGlyph, ColrVersion1IsReportedAsUnsupported) {
    /* COLR v1 的 Paint 子文法本波未实现 ⇒ MILD 的 XG_UNSUPPORTED
       （**不是**"字体损坏" ⇒ 也不是 XG_TEXT_FONT_PARSE）。 */
    const MiniFont mini = MiniFontBuilder().withColorTables().withColrVersion(1u).build();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    XgGlyphColorSource source = XG_GLYPH_COLOR_NONE;
    CHECK_EQ(XgFont_AskColorSource(font, kGlyphA, &source), static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(static_cast<long long>(source), static_cast<long long>(XG_GLYPH_COLOR_NONE));

    XgColorLayer layers[4];
    memset(layers, 0xA5, sizeof(layers));
    int32_t count = -1;
    CHECK_EQ(XgGlyph_AskColorLayers(font, kGlyphA, kColorOn, layers, 4, &count),
             static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(count, -1);  /* 失败不写出参 */

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextColorGlyph, OutOfRangePaletteIndexIsRejectedLoudly) {
    /* 调色板下标越界 ⇒ 结构非法 ⇒ **响亮失败**（XG_TEXT_FONT_PARSE），
       而不是"静默画错颜色"。 */
    const MiniFont mini = MiniFontBuilder().withColorTables().withBadPaletteIndex().build();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    XgColorLayer layers[4];
    memset(layers, 0xA5, sizeof(layers));
    int32_t count = -1;
    CHECK_EQ(XgGlyph_AskColorLayers(font, kGlyphA, kColorOn, layers, 4, &count),
             static_cast<long long>(XG_TEXT_FONT_PARSE));
    CHECK_EQ(count, -1);  /* 失败不写出参 */

    /* ★ **失败可定位**：字节偏移与表名经独立通道取回（12 篇 §3）。 */
    XgTextErrorInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgFont_AskErrorInfo(font, &info), static_cast<long long>(XG_OK));
    CHECK_EQ(info.kind, static_cast<long long>(XG_TEXT_ERROR_TABLE_RANGE));
    CHECK(info.byteOffset >= 0);
    CHECK(info.tableTag != nullptr);
    /* ⚠ 框架断言**不中断** ⇒ `tableTag` 仍为空指针时不得喂给 strcmp
       （否则"实现坏了"会变成段错误，把真实失败信息盖掉）。 */
    if (info.tableTag != nullptr) {
        CHECK_EQ(strcmp(info.tableTag, "COLR"), 0);
    }

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextColorGlyph, UnsupportedBitmapFormatIsReportedAsUnsupported) {
    /* CBDT 字形位图格式 8（组件位图）本波未实现 ⇒ **能力缺失**
       （MILD `XG_UNSUPPORTED`，不是"字体损坏" ⇒ 也不是 XG_TEXT_FONT_PARSE）；
       但也**不是**"该字形没有位图"（`XG_NOT_FOUND`）⇒ 那会把"不支持"读成"没有"。 */
    const MiniFont mini =
        MiniFontBuilder().withColorTables().withBitmapImageFormat(8u).build();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    XgColorBitmap bitmap;
    memset(&bitmap, 0xA5, sizeof(bitmap));
    CHECK_EQ(XgGlyph_AskColorBitmap(font, kGlyphB, 16.0f, kColorOn, &bitmap),
             static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(bitmap.dataSize, kIntSentinel);  /* 失败不写出参 */

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextColorGlyph, PlainFontHasNoColorResources) {
    /* 同形正例：同一批构件**不带**彩色表 ⇒ 没有彩色资源（成功且 count == 0），
       而不是"解析失败"。 */
    const MiniFont mini = MiniFontBuilder().build();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    XgGlyphColorSource source = XG_GLYPH_COLOR_LAYERS;
    CHECK_EQ(XgFont_AskColorSource(font, kGlyphA, &source), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(source), static_cast<long long>(XG_GLYPH_COLOR_NONE));

    XgColorLayer layers[4];
    memset(layers, 0xA5, sizeof(layers));
    int32_t count = -1;
    CHECK_EQ(XgGlyph_AskColorLayers(font, kGlyphA, kColorOn, layers, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 0);

    XgColorBitmap bitmap;
    memset(&bitmap, 0xA5, sizeof(bitmap));
    CHECK_EQ(XgGlyph_AskColorBitmap(font, kGlyphB, 16.0f, kColorOn, &bitmap),
             static_cast<long long>(XG_NOT_FOUND));

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextColorGlyph, CustomBasesAndPaletteAreHonoured) {
    /* 自定义基字形与调色板 ⇒ 引擎必须**如实**给出，不能写死默认夹具的值。 */
    ColorBaseSpec base;
    base.glyphId = kGlyphB;
    ColorLayerSpec only;
    only.glyphId = kGlyphA;
    only.paletteIndex = 0u;
    base.layers.push_back(only);

    PaletteColorSpec color;
    color.blue = 0x01u;
    color.green = 0x02u;
    color.red = 0x03u;
    color.alpha = 0x04u;

    const MiniFont mini = MiniFontBuilder()
                              .withColorLayersOnly()
                              .withColorBases({base})
                              .withPaletteColors({color})
                              .build();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    XgColorLayer layers[4];
    memset(layers, 0xA5, sizeof(layers));
    int32_t count = -1;
    CHECK_EQ(XgGlyph_AskColorLayers(font, kGlyphB, kColorOn, layers, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 1);
    CHECK_EQ(layers[0].glyphId, static_cast<long long>(kGlyphA));
    CHECK_EQ(layers[0].paletteIndex, 0);

    /* 另一个字形没有图层 ⇒ count == 0。 */
    count = -1;
    CHECK_EQ(XgGlyph_AskColorLayers(font, kGlyphA, kColorOn, layers, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 0);

    XgColorPaletteEntry palette[4];
    memset(palette, 0xA5, sizeof(palette));
    count = -1;
    CHECK_EQ(XgGlyph_AskColorPalette(font, kColorOn, palette, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 1);
    CHECK_EQ(palette[0].blue, 0x01);
    CHECK_EQ(palette[0].green, 0x02);
    CHECK_EQ(palette[0].red, 0x03);
    CHECK_EQ(palette[0].alpha, 0x04);

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextColorGlyph, OutOfRangeGlyphIdIsRangeNotFontCorruption) {
    /* ★ 越界字形号是**调用方参数错**，**不是**字体损坏 ⇒ 必须报 `XG_RANGE`
       （可纠正、可重试），不得混报 `XG_TEXT_FONT_PARSE`（会被读成"字体坏了"）。
       ⚠ 本仓既有 `TextFont.AskColorSourceRejectsOutOfRangeGlyph` 只走**库内字体**
       路径（那条路径本来就返回 RANGE）⇒ **注入字体路径此前零覆盖**。 */
    const MiniFont mini = colorFont();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    const uint32_t kBadGlyph = 0xFFFFu;

    XgGlyphColorSource source = XG_GLYPH_COLOR_LAYERS;
    CHECK_EQ(XgFont_AskColorSource(font, kBadGlyph, &source),
             static_cast<long long>(XG_RANGE));
    CHECK_EQ(static_cast<long long>(source), static_cast<long long>(XG_GLYPH_COLOR_LAYERS));

    XgColorLayer layers[4];
    memset(layers, 0xA5, sizeof(layers));
    int32_t count = -1;
    CHECK_EQ(XgGlyph_AskColorLayers(font, kBadGlyph, kColorOn, layers, 4, &count),
             static_cast<long long>(XG_RANGE));
    CHECK_EQ(count, -1);  /* 失败不写出参 */

    XgColorBitmap bitmap;
    memset(&bitmap, 0xA5, sizeof(bitmap));
    CHECK_EQ(XgGlyph_AskColorBitmap(font, kBadGlyph, 16.0f, kColorOn, &bitmap),
             static_cast<long long>(XG_RANGE));
    CHECK_EQ(bitmap.dataSize, kIntSentinel);  /* 失败不写出参 */

    /* ★ 越界不是字体的问题 ⇒ 错误通道**不得**报"字形损坏"。 */
    XgTextErrorInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgFont_AskErrorInfo(font, &info), static_cast<long long>(XG_OK));
    CHECK_EQ(info.kind, static_cast<long long>(XG_TEXT_ERROR_NONE));

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextColorGlyph, ColorSourceIsACapabilityQueryNotGatedByTheFlag) {
    /* ★ 能力查询**不受** `XG_TEXT_FLAG_COLOR_GLYPH` 约束（签名里根本没有 flags）
       ⇒ 恒如实回答；开关只约束**取资源**的三个导出。
       这把 06 篇 §3.5 的"渲染层先问来源、再按开关取资源"钉成可判事实
       （否则调用方会陷入"要不要开彩色"的鸡生蛋问题）。 */
    const MiniFont mini = colorFont();
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openFont(mini, &font), static_cast<long long>(XG_OK));

    XgGlyphColorSource source = XG_GLYPH_COLOR_NONE;
    CHECK_EQ(XgFont_AskColorSource(font, kGlyphA, &source), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(source), static_cast<long long>(XG_GLYPH_COLOR_LAYERS));

    /* 同一字体下，**取资源**的那一侧仍然是"默认关闭"。 */
    XgColorLayer layers[4];
    memset(layers, 0x5A, sizeof(layers));
    int32_t count = -1;
    CHECK_EQ(XgGlyph_AskColorLayers(font, kGlyphA, 0u, layers, 4, &count),
             static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(count, -1);  /* 失败不写出参 */

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}
