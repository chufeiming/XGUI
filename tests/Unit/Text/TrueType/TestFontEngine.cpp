/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestFontEngine.cpp
 *  模块:   tests（单元测试） / text（字体引擎）
 *  职责:   TrueType 解析与字形轮廓提取的单元测试（正常路径 + 对抗路径）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **断言错误类别，不只断言"失败了"**：字体是外部不可信输入，"解析失败"
 *      是一句没有排障价值的话——宿主需要知道是**头非法 / 表越界 / 表缺失 /
 *      触限额 / 字形损坏**中的哪一种，以及**坏在哪个字节**。故对抗路径一律
 *      断言 `XgTextErrorKind` + 字节偏移 + 出错表名。
 *
 *      **判据必须能判红**：每个对抗用例都配"同形正例"或"结果确实改变"的
 *      阳性对照——例如表顺序自证（两种字节排布解析结果必须相同）证明解析器
 *      真的读了表目录；打坏 head 后结果必须从成功变成失败，证明判据不是恒真。
 *
 *      **零外部资产**：全部用例用内存里拼出的最小 TrueType 字体（见
 *      TrueTypeFixtures.h），不依赖仓内任何字体文件。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、text/internal（白盒）、tests/framework
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（W-F 字体引擎组：TrueType 解析与轮廓提取）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string>
#include <vector>

#include "Unit/Text/TrueType/TrueTypeFixtures.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Text/Font.h"

#include "Text/Internal/FontEngine.h"

using xgui::text::FontEngineError;
using xgui::text::GlyphOutline;
using xgui::text::OutlineContour;
using xgui::text::OutlinePoint;
using xgui::text::TrueTypeFace;
using xguitest::MiniFont;
using xguitest::MiniFontBuilder;

namespace {

/// 打开一份字体（失败时把错误带出来）。
bool openFont(const MiniFont& font, TrueTypeFace* face, FontEngineError* err) {
    return face->open(font.bytes.data(), font.bytes.size(), err) == XG_OK;
}

/// 取轮廓点 (x, y)。
/// ⚠ **越界不访问**（返回 0,0）：断言失败不该让用例**进程崩溃**——框架的
///   纪律是"断言失败不中断用例"，越界访问会把"一条红"放大成"整个二进制 abort"。
void pointAt(const GlyphOutline& outline, size_t index, int32_t* x, int32_t* y) {
    if (index >= outline.points.size()) {
        *x = 0;
        *y = 0;
        return;
    }
    *x = outline.points[index].x;
    *y = outline.points[index].y;
}

/// 取轮廓项（越界返回首项零值）。
OutlineContour contourAt(const GlyphOutline& outline, size_t index) {
    if (index >= outline.contours.size()) {
        return OutlineContour();
    }
    return outline.contours[index];
}

/// 取点的 on/off 曲线标志（越界返回 false）。
bool onCurveAt(const GlyphOutline& outline, size_t index) {
    if (index >= outline.points.size()) {
        return false;
    }
    return outline.points[index].onCurve;
}

}  // namespace

// ── 正常路径 ────────────────────────────────────────────────────────────────

XG_TEST(TextFontEngine, OpenParsesDirectoryAndMetadata) {
    const MiniFont font = MiniFontBuilder().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_NONE));
    CHECK_EQ(face.unitsPerEm(), 1000u);
    CHECK_EQ(face.ascender(), 800);
    CHECK_EQ(face.descender(), -200);
    CHECK_EQ(face.lineGap(), 100);
    CHECK_EQ(face.numGlyphs(), static_cast<uint32_t>(xguitest::kMiniGlyphCount));
    CHECK_EQ(face.weightClass(), 700u);
    CHECK_EQ(face.fsType(), 0u);
    CHECK_NEAR(face.italicAngle(), 10.5, 0.001);
    CHECK(face.familyName() == std::string("XGUI Mini"));
    CHECK(face.hasOutlineTables());
}

XG_TEST(TextFontEngine, CmapMapsCodepointsToGlyphs) {
    const MiniFont font = MiniFontBuilder().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));

    uint32_t glyphId = 0xFFFFFFFFu;
    CHECK(face.glyphForCodepoint(0x41u, &glyphId));
    CHECK_EQ(glyphId, static_cast<uint32_t>(xguitest::kGlyphA));
    CHECK(face.glyphForCodepoint(0x42u, &glyphId));
    CHECK_EQ(glyphId, static_cast<uint32_t>(xguitest::kGlyphB));
    CHECK(face.glyphForCodepoint(0xC0u, &glyphId));
    CHECK_EQ(glyphId, static_cast<uint32_t>(xguitest::kGlyphComp));

    /* 未覆盖的码点：**不改写**出参。 */
    uint32_t untouched = 0xDEADBEEFu;
    CHECK(!face.glyphForCodepoint(0x4E2Du, &untouched));
    CHECK_EQ(untouched, 0xDEADBEEFu);
}

XG_TEST(TextFontEngine, SimpleGlyphYieldsContourPoints) {
    const MiniFont font = MiniFontBuilder().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));

    GlyphOutline outline;
    CHECK_EQ(face.outlineOf(xguitest::kGlyphA, &outline, &err),
             static_cast<long long>(XG_OK));
    CHECK_EQ(outline.points.size(), 4u);
    CHECK_EQ(outline.contours.size(), 1u);
    CHECK_EQ(contourAt(outline, 0).firstPoint, 0u);
    CHECK_EQ(contourAt(outline, 0).pointCount, 4u);

    int32_t x = 0;
    int32_t y = 0;
    pointAt(outline, 0, &x, &y);
    CHECK_EQ(x, 0);
    CHECK_EQ(y, 0);
    pointAt(outline, 1, &x, &y);
    CHECK_EQ(x, 300);
    CHECK_EQ(y, 700);
    pointAt(outline, 2, &x, &y);
    CHECK_EQ(x, 600);
    CHECK_EQ(y, 0);
    pointAt(outline, 3, &x, &y);
    CHECK_EQ(x, 300);
    CHECK_EQ(y, 350);
    /* 第 4 点是**控制点**（不在曲线上）⇒ on/off 曲线标志必须被读出来。 */
    CHECK(onCurveAt(outline, 0));
    CHECK(onCurveAt(outline, 1));
    CHECK(onCurveAt(outline, 2));
    CHECK(!onCurveAt(outline, 3));

    CHECK_EQ(outline.xMin, 0);
    CHECK_EQ(outline.yMin, 0);
    CHECK_EQ(outline.xMax, 600);
    CHECK_EQ(outline.yMax, 700);
}

XG_TEST(TextFontEngine, CompositeGlyphExpandsToComponentPoints) {
    const MiniFont font = MiniFontBuilder().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));

    GlyphOutline outline;
    CHECK_EQ(face.outlineOf(xguitest::kGlyphComp, &outline, &err),
             static_cast<long long>(XG_OK));
    /* 复合字形 = 分量的点**拼接**（不是一个轮廓）。 */
    CHECK_EQ(outline.points.size(), 4u);
    CHECK_EQ(outline.contours.size(), 1u);

    int32_t x = 0;
    int32_t y = 0;
    pointAt(outline, 0, &x, &y);
    CHECK_EQ(x, 100);   /* 分量平移 (100, 0) 生效 */
    CHECK_EQ(y, 0);
    pointAt(outline, 1, &x, &y);
    CHECK_EQ(x, 400);
    CHECK_EQ(y, 700);
    pointAt(outline, 2, &x, &y);
    CHECK_EQ(x, 700);
    CHECK_EQ(y, 0);
    CHECK(!onCurveAt(outline, 3));  /* 控制点标志在展开后仍保留 */
    CHECK_EQ(outline.xMin, 100);
    CHECK_EQ(outline.xMax, 700);
}

XG_TEST(TextFontEngine, CompositeGlyphAppliesScaleTransform) {
    const MiniFont font = MiniFontBuilder().withScaledComposite(0x2000).build();  /* 0.5 */
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));

    GlyphOutline outline;
    CHECK_EQ(face.outlineOf(xguitest::kGlyphComp, &outline, &err),
             static_cast<long long>(XG_OK));
    CHECK_EQ(outline.points.size(), 4u);
    int32_t x = 0;
    int32_t y = 0;
    pointAt(outline, 0, &x, &y);
    CHECK_EQ(x, 100);  /* (0,0) * 0.5 + (100,0) */
    CHECK_EQ(y, 0);
    pointAt(outline, 1, &x, &y);
    CHECK_EQ(x, 250);  /* (300,700) * 0.5 + (100,0) */
    CHECK_EQ(y, 350);
    pointAt(outline, 2, &x, &y);
    CHECK_EQ(x, 400);
    CHECK_EQ(y, 0);
    pointAt(outline, 3, &x, &y);
    CHECK_EQ(x, 250);
    CHECK_EQ(y, 175);
}

XG_TEST(TextFontEngine, CompositeGlyphSupportsPointAlignment) {
    const MiniFont font = MiniFontBuilder().withPointAlignedComposite().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));

    GlyphOutline outline;
    CHECK_EQ(face.outlineOf(xguitest::kGlyphComp, &outline, &err),
             static_cast<long long>(XG_OK));
    /* 两个分量 ⇒ 8 个点、2 条轮廓。 */
    CHECK_EQ(outline.points.size(), 8u);
    CHECK_EQ(outline.contours.size(), 2u);

    int32_t x = 0;
    int32_t y = 0;
    pointAt(outline, 4, &x, &y);
    CHECK_EQ(x, -300);  /* 点对齐：父点 0 (100,0) ↔ 子点 1 (500,0) ⇒ 偏移 (-400,0) */
    CHECK_EQ(y, 0);
    pointAt(outline, 5, &x, &y);
    CHECK_EQ(x, 100);
    CHECK_EQ(y, 0);
    pointAt(outline, 6, &x, &y);
    CHECK_EQ(x, 100);
    CHECK_EQ(y, 700);
    pointAt(outline, 7, &x, &y);
    CHECK_EQ(x, -300);
    CHECK_EQ(y, 700);
}

XG_TEST(TextFontEngine, EmptyGlyphYieldsEmptyOutline) {
    const MiniFont font = MiniFontBuilder().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));

    GlyphOutline outline;
    CHECK_EQ(face.outlineOf(xguitest::kGlyphEmpty, &outline, &err),
             static_cast<long long>(XG_OK));
    CHECK_EQ(outline.points.size(), 0u);
    CHECK_EQ(outline.contours.size(), 0u);
}

XG_TEST(TextFontEngine, AdvanceSharesTrailingMetric) {
    const MiniFont font = MiniFontBuilder().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));

    int32_t advance = -1;
    CHECK_EQ(face.advanceOf(0, &advance, &err), static_cast<long long>(XG_OK));
    CHECK_EQ(advance, 600);
    CHECK_EQ(face.advanceOf(1, &advance, &err), static_cast<long long>(XG_OK));
    CHECK_EQ(advance, 700);
    /* numberOfHMetrics = 2 ⇒ 尾段**共享最后一条度量**（06 篇 §7.3）。 */
    CHECK_EQ(face.advanceOf(2, &advance, &err), static_cast<long long>(XG_OK));
    CHECK_EQ(advance, 700);
    CHECK_EQ(face.advanceOf(3, &advance, &err), static_cast<long long>(XG_OK));
    CHECK_EQ(advance, 700);
    CHECK_EQ(face.advanceOf(4, &advance, &err), static_cast<long long>(XG_OK));
    CHECK_EQ(advance, 700);
}

XG_TEST(TextFontEngine, LongLocaFormatGivesSameOutline) {
    const MiniFont shortLoca = MiniFontBuilder().withIndexToLocFormat(0).build();
    const MiniFont longLoca = MiniFontBuilder().withIndexToLocFormat(1).build();
    TrueTypeFace shortFace;
    TrueTypeFace longFace;
    FontEngineError err;
    CHECK(openFont(shortLoca, &shortFace, &err));
    CHECK(openFont(longLoca, &longFace, &err));

    GlyphOutline a;
    GlyphOutline b;
    CHECK_EQ(shortFace.outlineOf(xguitest::kGlyphA, &a, &err),
             static_cast<long long>(XG_OK));
    CHECK_EQ(longFace.outlineOf(xguitest::kGlyphA, &b, &err),
             static_cast<long long>(XG_OK));
    CHECK_EQ(a.points.size(), b.points.size());
    CHECK_EQ(a.points.size(), 4u);
    for (size_t i = 0; i < a.points.size(); ++i) {
        CHECK_EQ(a.points[i].x, b.points[i].x);
        CHECK_EQ(a.points[i].y, b.points[i].y);
        CHECK_EQ(a.points[i].onCurve, b.points[i].onCurve);
    }
}

XG_TEST(TextFontEngine, CmapFormatSixAndTwelveAreSupported) {
    for (uint16_t format = 6; format <= 12; format += 6) {
        const MiniFont font = MiniFontBuilder().withCmapFormat(format).build();
        TrueTypeFace face;
        FontEngineError err;
        CHECK(openFont(font, &face, &err));
        uint32_t glyphId = 0xFFFFFFFFu;
        CHECK(face.glyphForCodepoint(0x41u, &glyphId));
        CHECK_EQ(glyphId, static_cast<uint32_t>(xguitest::kGlyphA));
        CHECK(face.glyphForCodepoint(0x42u, &glyphId));
        CHECK_EQ(glyphId, static_cast<uint32_t>(xguitest::kGlyphB));
        CHECK(face.glyphForCodepoint(0xC0u, &glyphId));
        CHECK_EQ(glyphId, static_cast<uint32_t>(xguitest::kGlyphComp));
    }
}

// ── 惰性边界 ────────────────────────────────────────────────────────────────

XG_TEST(TextFontEngine, OutlineTablesAreParsedLazily) {
    const MiniFont font = MiniFontBuilder().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));
    /* 打开（加载期）**不解析**轮廓表 ⇒ 惰性边界成立。 */
    CHECK(!face.outlinesParsed());
    CHECK(!face.metricsParsed());

    GlyphOutline outline;
    CHECK_EQ(face.outlineOf(xguitest::kGlyphA, &outline, &err),
             static_cast<long long>(XG_OK));
    /* 首次取轮廓 ⇒ 才付轮廓表的代价。 */
    CHECK(face.outlinesParsed());
}

XG_TEST(TextFontEngine, BrokenOutlineTableDoesNotBreakOpen) {
    /* loca 被做短 ⇒ **轮廓表是坏的**；但打开（加载期）不该因此失败
       ⇒ 证明轮廓表确实到"首次取轮廓"才解析（06 篇 §2.3 的惰性边界）。 */
    const MiniFont font = MiniFontBuilder().withShortLoca().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));

    GlyphOutline outline;
    CHECK(face.outlineOf(xguitest::kGlyphA, &outline, &err) != XG_OK);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_GLYPH_CORRUPT));
    CHECK_EQ(err.tableTag[0], 'l');
    CHECK_EQ(err.tableTag[1], 'o');
    CHECK_EQ(err.tableTag[2], 'c');
    CHECK_EQ(err.tableTag[3], 'a');
}

XG_TEST(TextFontEngine, MetricsTableIsParsedLazily) {
    const MiniFont font = MiniFontBuilder().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));
    CHECK(!face.metricsParsed());
    int32_t advance = -1;
    CHECK_EQ(face.advanceOf(0, &advance, &err), static_cast<long long>(XG_OK));
    CHECK(face.metricsParsed());
}

// ── 对抗路径 ────────────────────────────────────────────────────────────────

XG_TEST(TextFontEngine, TruncatedFileFailsWithTableRange) {
    const MiniFont font = MiniFontBuilder().truncatedTo(20u).build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(face.open(font.bytes.data(), font.bytes.size(), &err) != XG_OK);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_TABLE_RANGE));
    CHECK(err.byteOffset >= 0);
    CHECK(err.byteOffset < static_cast<int32_t>(font.bytes.size()));
}

XG_TEST(TextFontEngine, TooShortFileFailsWithBadHeader) {
    const MiniFont font = MiniFontBuilder().truncatedTo(8u).build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(face.open(font.bytes.data(), font.bytes.size(), &err) != XG_OK);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_BAD_HEADER));
    CHECK_EQ(err.byteOffset, 0);
}

XG_TEST(TextFontEngine, TableOutOfFileRangeFails) {
    const MiniFont font = MiniFontBuilder().withOutOfRangeTable("glyf").build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(face.open(font.bytes.data(), font.bytes.size(), &err) != XG_OK);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_TABLE_RANGE));
    CHECK(err.byteOffset >= 0);
    CHECK(err.byteOffset < static_cast<int32_t>(font.bytes.size()));
}

XG_TEST(TextFontEngine, OverlappingTablesFail) {
    const MiniFont font = MiniFontBuilder().withOverlappingTables().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(face.open(font.bytes.data(), font.bytes.size(), &err) != XG_OK);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_TABLE_RANGE));
    CHECK(err.byteOffset >= 0);
}

XG_TEST(TextFontEngine, MissingRequiredTableFails) {
    struct Case {
        const char* tag;
        const char* name;
    };
    const Case cases[3] = {{"cmap", "cmap"}, {"head", "head"}, {"hhea", "hhea"}};
    for (int i = 0; i < 3; ++i) {
        const MiniFont font = MiniFontBuilder().withoutTable(cases[i].tag).build();
        TrueTypeFace face;
        FontEngineError err;
        CHECK(face.open(font.bytes.data(), font.bytes.size(), &err) != XG_OK);
        CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_TABLE_MISSING));
        CHECK_EQ(err.byteOffset, -1);
        CHECK_EQ(err.tableTag[0], cases[i].name[0]);
        CHECK_EQ(err.tableTag[1], cases[i].name[1]);
        CHECK_EQ(err.tableTag[2], cases[i].name[2]);
        CHECK_EQ(err.tableTag[3], cases[i].name[3]);
    }
}

XG_TEST(TextFontEngine, BrokenCmapSubtableIsSkippedNotFatal) {
    /* 一个**优先级更高**的非法子表 + 一个合法子表 ⇒ 非法子表被跳过，合法子表仍生效。 */
    const MiniFont font = MiniFontBuilder().withBrokenCmapSubtable().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));
    uint32_t glyphId = 0xFFFFFFFFu;
    CHECK(face.glyphForCodepoint(0x41u, &glyphId));
    CHECK_EQ(glyphId, static_cast<uint32_t>(xguitest::kGlyphA));
}

XG_TEST(TextFontEngine, CorruptCmapSubtableIsSkippedNotFatal) {
    /* 子表**偏移合法但内容损坏**（length = 0）⇒ 解析该子表失败 ⇒ 跳过它，
       合法子表仍生效（"部分非法 ⇒ 跳过该子表，不整体失败"）。 */
    const MiniFont font = MiniFontBuilder().withCorruptCmapSubtable().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));
    uint32_t glyphId = 0xFFFFFFFFu;
    CHECK(face.glyphForCodepoint(0x41u, &glyphId));
    CHECK_EQ(glyphId, static_cast<uint32_t>(xguitest::kGlyphA));
    CHECK(face.glyphForCodepoint(0xC0u, &glyphId));
    CHECK_EQ(glyphId, static_cast<uint32_t>(xguitest::kGlyphComp));
}

XG_TEST(TextFontEngine, AllCmapSubtablesInvalidFails) {
    const MiniFont font = MiniFontBuilder().withOnlyBrokenCmapSubtable().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(face.open(font.bytes.data(), font.bytes.size(), &err) != XG_OK);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_TABLE_MISSING));
    CHECK_EQ(err.tableTag[0], 'c');
    CHECK_EQ(err.tableTag[1], 'm');
    CHECK_EQ(err.tableTag[2], 'a');
    CHECK_EQ(err.tableTag[3], 'p');
}

XG_TEST(TextFontEngine, ShortLocaFailsWhenOutlineIsRequested) {
    const MiniFont font = MiniFontBuilder().withShortLoca().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));
    GlyphOutline outline;
    CHECK(face.outlineOf(xguitest::kGlyphA, &outline, &err) != XG_OK);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_GLYPH_CORRUPT));
}

XG_TEST(TextFontEngine, SelfReferencingCompositeHitsDepthLimit) {
    const MiniFont font = MiniFontBuilder().withSelfReferencingComposite().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));
    GlyphOutline outline;
    CHECK(face.outlineOf(xguitest::kGlyphComp, &outline, &err) != XG_OK);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_LIMIT_EXCEEDED));
    CHECK_EQ(err.tableTag[0], 'g');
}

XG_TEST(TextFontEngine, DeepCompositeChainHitsDepthLimit) {
    const MiniFont font = MiniFontBuilder().withCompositeChain(12u).build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));
    CHECK(font.chainLength > 8u);
    GlyphOutline outline;
    const uint32_t deepest =
        static_cast<uint32_t>(font.chainFirstGlyph) + font.chainLength - 1u;
    CHECK(face.outlineOf(deepest, &outline, &err) != XG_OK);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_LIMIT_EXCEEDED));
}

XG_TEST(TextFontEngine, PointExplosionHitsOutlinePointLimit) {
    const MiniFont font = MiniFontBuilder().withPointExplosion(70u, 1000u).build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));
    GlyphOutline outline;
    CHECK(face.outlineOf(font.explodeCompositeGlyph, &outline, &err) != XG_OK);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_LIMIT_EXCEEDED));
}

XG_TEST(TextFontEngine, InvalidSfntVersionFailsWithBadHeader) {
    const MiniFont font = MiniFontBuilder().withSfntVersion(0x12345678u).build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(face.open(font.bytes.data(), font.bytes.size(), &err) != XG_OK);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_BAD_HEADER));
    CHECK_EQ(err.byteOffset, 0);
}

XG_TEST(TextFontEngine, CffFontIsExplicitlyUnsupported) {
    /* 'OTTO' = CFF/CFF2 ⇒ 本波**明确不可用**，不是"伪成功"，也不是"文件坏了"。 */
    const MiniFont font = MiniFontBuilder().withSfntVersion(0x4F54544Fu).build();
    TrueTypeFace face;
    FontEngineError err;
    const XgStatus status = face.open(font.bytes.data(), font.bytes.size(), &err);
    CHECK(status != XG_OK);
    CHECK_EQ(status, static_cast<long long>(XG_UNSUPPORTED));
    CHECK(err.unsupported);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_NONE));
}

XG_TEST(TextFontEngine, TooManyTablesHitsLimit) {
    const MiniFont font = MiniFontBuilder().withDummyTables(300u).build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(face.open(font.bytes.data(), font.bytes.size(), &err) != XG_OK);
    CHECK_EQ(err.kind, static_cast<long long>(XG_TEXT_ERROR_LIMIT_EXCEEDED));
    CHECK(err.byteOffset >= 0);
}

XG_TEST(TextFontEngine, IllegalUnitsPerEmFails) {
    const MiniFont zero = MiniFontBuilder().withUnitsPerEm(0u).build();
    TrueTypeFace zeroFace;
    FontEngineError zeroErr;
    CHECK(zeroFace.open(zero.bytes.data(), zero.bytes.size(), &zeroErr) != XG_OK);
    CHECK_EQ(zeroErr.kind, static_cast<long long>(XG_TEXT_ERROR_BAD_HEADER));

    const MiniFont huge = MiniFontBuilder().withUnitsPerEm(20000u).build();
    TrueTypeFace hugeFace;
    FontEngineError hugeErr;
    CHECK(hugeFace.open(huge.bytes.data(), huge.bytes.size(), &hugeErr) != XG_OK);
    CHECK_EQ(hugeErr.kind, static_cast<long long>(XG_TEXT_ERROR_LIMIT_EXCEEDED));
}

XG_TEST(TextFontEngine, FailureDoesNotWriteOutParams) {
    const MiniFont font = MiniFontBuilder().withSelfReferencingComposite().build();
    TrueTypeFace face;
    FontEngineError err;
    CHECK(openFont(font, &face, &err));

    OutlinePoint sentinel;
    sentinel.x = 0x5A5A;
    sentinel.y = 0x5A5A;
    sentinel.onCurve = true;
    GlyphOutline outline;
    outline.points.push_back(sentinel);
    outline.contours.push_back(OutlineContour());
    outline.xMin = 0x1234;
    outline.yMin = 0x1234;
    outline.xMax = 0x1234;
    outline.yMax = 0x1234;

    CHECK(face.outlineOf(xguitest::kGlyphComp, &outline, &err) != XG_OK);
    /* 失败 ⇒ **不写出参**（调用方拿不到半写状态）。 */
    CHECK_EQ(outline.points.size(), 1u);
    CHECK_EQ(outline.points[0].x, 0x5A5A);
    CHECK_EQ(outline.contours.size(), 1u);
    CHECK_EQ(outline.xMin, 0x1234);
    CHECK_EQ(outline.yMax, 0x1234);

    int32_t advance = 0x2468;
    CHECK(face.advanceOf(9999u, &advance, &err) != XG_OK);
    CHECK_EQ(advance, 0x2468);
}

// ── 判据自证（阳性对照 + 构造器自证）────────────────────────────────────────

XG_TEST(TextFontEngine, PhysicalTableOrderDoesNotChangeParseResult) {
    /* 构造器自证：同一份字体用**两种字节排布**拼出来，解析结果必须相同
       ⇒ 证明解析器真的读了表目录，而不是"按固定偏移猜表"。 */
    const MiniFont first = MiniFontBuilder().build();
    const MiniFont second =
        MiniFontBuilder().withTableOrder({"glyf", "loca", "head"}).build();
    /* 前置条件：两份字节**确实不同**（否则本用例恒真）。 */
    CHECK(first.bytes != second.bytes);
    CHECK(first.bytes.size() == second.bytes.size());

    TrueTypeFace a;
    TrueTypeFace b;
    FontEngineError err;
    CHECK(openFont(first, &a, &err));
    CHECK(openFont(second, &b, &err));

    CHECK_EQ(a.unitsPerEm(), b.unitsPerEm());
    CHECK_EQ(a.ascender(), b.ascender());
    CHECK_EQ(a.numGlyphs(), b.numGlyphs());
    CHECK(a.familyName() == b.familyName());

    uint32_t gidA = 0;
    uint32_t gidB = 0;
    CHECK(a.glyphForCodepoint(0x41u, &gidA));
    CHECK(b.glyphForCodepoint(0x41u, &gidB));
    CHECK_EQ(gidA, gidB);

    GlyphOutline outlineA;
    GlyphOutline outlineB;
    CHECK_EQ(a.outlineOf(xguitest::kGlyphComp, &outlineA, &err),
             static_cast<long long>(XG_OK));
    CHECK_EQ(b.outlineOf(xguitest::kGlyphComp, &outlineB, &err),
             static_cast<long long>(XG_OK));
    CHECK_EQ(outlineA.points.size(), outlineB.points.size());
    CHECK_EQ(outlineA.points.size(), 4u);
    for (size_t i = 0; i < outlineA.points.size(); ++i) {
        CHECK_EQ(outlineA.points[i].x, outlineB.points[i].x);
        CHECK_EQ(outlineA.points[i].y, outlineB.points[i].y);
        CHECK_EQ(outlineA.points[i].onCurve, outlineB.points[i].onCurve);
    }

    int32_t advanceA = -1;
    int32_t advanceB = -1;
    CHECK_EQ(a.advanceOf(2, &advanceA, &err), static_cast<long long>(XG_OK));
    CHECK_EQ(b.advanceOf(2, &advanceB, &err), static_cast<long long>(XG_OK));
    CHECK_EQ(advanceA, advanceB);
}

XG_TEST(TextFontEngine, CorruptingHeadChangesResultFromOkToFailure) {
    /* 阳性对照：同形正例（打开成功）⇒ 精确打坏 head 的一个字段 ⇒ 结果**必须变**。
       若解析器对 head 不敏感，本用例会因"仍然成功"而判红。 */
    const MiniFont good = MiniFontBuilder().build();
    TrueTypeFace goodFace;
    FontEngineError goodErr;
    CHECK(openFont(good, &goodFace, &goodErr));

    MiniFont bad = MiniFontBuilder().build();
    /* head.unitsPerEm = 0 ⇒ 非法。 */
    xguitest::patchU16(&bad.bytes, bad.headOffset + 18u, 0u);
    TrueTypeFace badFace;
    FontEngineError badErr;
    CHECK(badFace.open(bad.bytes.data(), bad.bytes.size(), &badErr) != XG_OK);
    CHECK_EQ(badErr.kind, static_cast<long long>(XG_TEXT_ERROR_BAD_HEADER));
    CHECK_EQ(badErr.byteOffset, static_cast<int32_t>(bad.headOffset + 18u));
}

XG_TEST(TextFontEngine, CorruptingHeadMagicChangesResult) {
    const MiniFont good = MiniFontBuilder().build();
    TrueTypeFace goodFace;
    FontEngineError goodErr;
    CHECK(openFont(good, &goodFace, &goodErr));

    MiniFont bad = MiniFontBuilder().build();
    xguitest::patchU32(&bad.bytes, bad.headOffset + 12u, 0xDEADBEEFu);
    TrueTypeFace badFace;
    FontEngineError badErr;
    CHECK(badFace.open(bad.bytes.data(), bad.bytes.size(), &badErr) != XG_OK);
    CHECK_EQ(badErr.kind, static_cast<long long>(XG_TEXT_ERROR_BAD_HEADER));
}

XG_TEST(TextFontEngine, CorruptingCmapChangesMapping) {
    const MiniFont good = MiniFontBuilder().build();
    TrueTypeFace goodFace;
    FontEngineError goodErr;
    CHECK(openFont(good, &goodFace, &goodErr));
    uint32_t goodGlyph = 0xFFFFFFFFu;
    CHECK(goodFace.glyphForCodepoint(0x41u, &goodGlyph));
    CHECK_EQ(goodGlyph, static_cast<uint32_t>(xguitest::kGlyphA));

    /* 把 cmap 主子表的格式从 4 改成 0（不支持的格式）⇒ 该子表被跳过
       ⇒ 全部子表非法 ⇒ 打开失败（**结果确实变了**）。 */
    MiniFont bad = MiniFontBuilder().build();
    xguitest::patchU16(&bad.bytes, bad.cmapOffset + 12u, 0u);
    TrueTypeFace badFace;
    FontEngineError badErr;
    CHECK(badFace.open(bad.bytes.data(), bad.bytes.size(), &badErr) != XG_OK);
    CHECK_EQ(badErr.kind, static_cast<long long>(XG_TEXT_ERROR_TABLE_MISSING));
}
