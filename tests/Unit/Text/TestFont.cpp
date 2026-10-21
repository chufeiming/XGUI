/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestFont.cpp
 *  模块:   tests（单元测试） / text（字体对象）
 *  职责:   XgFont_* 八个导出的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **负例配同形正例**：悬空句柄 ⇒ XG_STALE_HANDLE；同入口同形状的有效句柄
 *      ⇒ XG_OK 且度量**真的**随字号变化（不是"没报错"）。
 *
 *      **跨线程**：字体对象绑定创建线程 ⇒ 跨线程访问返回 XG_WRONG_THREAD。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（跨线程用例内部起线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架落盘（L3 文本层真实实现批次）
 *      2026-10-21  rev2  真实用例
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <thread>

#include "TextFixtures.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Text/Font.h"
#include "XGUI/Text/FontDb.h"

using xguitest::builtinFamily;
using xguitest::makeDesc;

namespace {

/// 打开字体库并取到内建字体句柄（成功返回 XG_OK）。
XgStatus openBuiltin(XgFontDb** outDb, XgFont* outFont) {
    XgFontDb* db = nullptr;
    const XgStatus status = XgFontDb_Open(&db);
    if (status != XG_OK) {
        return status;
    }
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgHandle font = XG_HANDLE_NULL;
    const XgStatus matched = XgFontDb_Match(db, &desc, &font);
    if (matched != XG_OK) {
        XgFontDb_Close(db);
        return matched;
    }
    *outDb = db;
    *outFont = font;
    return XG_OK;
}

}  // namespace

XG_TEST(TextFont, AskMetricsScaleWithPixelSize) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));

    XgFontMetrics small;
    XgFontMetrics large;
    CHECK_EQ(XgFont_AskMetrics(font, 16.0f, &small), static_cast<long long>(XG_OK));
    CHECK_EQ(XgFont_AskMetrics(font, 32.0f, &large), static_cast<long long>(XG_OK));
    CHECK(small.ascent > 0.0f);
    CHECK(small.descent > 0.0f);
    /* 字号翻倍 ⇒ 度量翻倍（**结果确实变了**，不是"没报错"）。 */
    CHECK_NEAR(large.ascent, small.ascent * 2.0f, 0.001);
    CHECK_NEAR(large.descent, small.descent * 2.0f, 0.001);
    CHECK_NEAR(large.emSize, 32.0, 0.001);
    CHECK(small.glyphCount > 0);
    XgFontDb_Close(db);
}

XG_TEST(TextFont, AskMetricsRejectsBadParameters) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgFontMetrics metrics;
    CHECK_EQ(XgFont_AskMetrics(font, 0.0f, &metrics), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgFont_AskMetrics(font, -1.0f, &metrics), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgFont_AskMetrics(font, 16.0f, nullptr), static_cast<long long>(XG_BAD_PARAM));
    XgFontDb_Close(db);
}

XG_TEST(TextFont, AskDescReturnsBorrowedFamily) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgFontDesc desc;
    memset(&desc, 0, sizeof(desc));
    CHECK_EQ(XgFont_AskDesc(font, &desc), static_cast<long long>(XG_OK));
    CHECK(desc.family != nullptr);
    CHECK_EQ(strcmp(desc.family, builtinFamily()), 0);
    CHECK_EQ(desc.weight, static_cast<long long>(XG_FONT_WEIGHT_NORMAL));
    CHECK_EQ(desc.stretch, static_cast<long long>(XG_FONT_STRETCH_NORMAL));
    /* 字体不携带字号 ⇒ sizePx 恒为 0（调用方自行填目标字号）。 */
    CHECK_NEAR(desc.sizePx, 0.0, 0.0001);
    CHECK_EQ(XgFont_AskDesc(font, nullptr), static_cast<long long>(XG_BAD_PARAM));
    XgFontDb_Close(db);
}

XG_TEST(TextFont, AskGlyphIdResolvesAsciiAndReportsMissing) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    uint32_t glyphId = 0xFFFFFFFFu;
    CHECK_EQ(XgFont_AskGlyphId(font, 'A', &glyphId), static_cast<long long>(XG_OK));
    const uint32_t aId = glyphId;
    CHECK_EQ(XgFont_AskGlyphId(font, 'z', &glyphId), static_cast<long long>(XG_OK));
    CHECK_NE(glyphId, aId);  /* 不同字符 ⇒ 不同字形（结果确实变了） */
    /* 不覆盖的码点（汉字）⇒ XG_TEXT_GLYPH_MISSING 且**不写**出参。 */
    glyphId = 0xFFFFFFFFu;
    CHECK_EQ(XgFont_AskGlyphId(font, 0x4E00u, &glyphId),
             static_cast<long long>(XG_TEXT_GLYPH_MISSING));
    CHECK_EQ(glyphId, static_cast<long long>(0xFFFFFFFFu));
    CHECK_EQ(XgFont_AskGlyphId(font, 'A', nullptr), static_cast<long long>(XG_BAD_PARAM));
    XgFontDb_Close(db);
}

XG_TEST(TextFont, AskCoverageMarksCoveredCodepoints) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    const uint32_t cps[3] = {'A', 0x4E00u, ' '};
    uint8_t covered[3] = {0u, 0u, 0u};
    CHECK_EQ(XgFont_AskCoverage(font, cps, 3, covered), static_cast<long long>(XG_OK));
    CHECK_EQ(covered[0], 1);
    CHECK_EQ(covered[1], 0);  /* 汉字不被内建字体覆盖 */
    CHECK_EQ(covered[2], 1);
    CHECK_EQ(XgFont_AskCoverage(font, cps, 0, covered), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgFont_AskCoverage(font, nullptr, 3, covered),
             static_cast<long long>(XG_BAD_PARAM));
    XgFontDb_Close(db);
}

XG_TEST(TextFont, AskColorSourceRejectsOutOfRangeGlyph) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgGlyphColorSource source = XG_GLYPH_COLOR_LAYERS;
    CHECK_EQ(XgFont_AskColorSource(font, 0u, &source), static_cast<long long>(XG_OK));
    /* 本层字体格式无彩色表 ⇒ 单色（**不假装支持彩色**）。 */
    CHECK_EQ(source, static_cast<long long>(XG_GLYPH_COLOR_NONE));
    CHECK_EQ(XgFont_AskColorSource(font, 0xFFFFFFu, &source),
             static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgFont_AskColorSource(font, 0u, nullptr), static_cast<long long>(XG_BAD_PARAM));
    XgFontDb_Close(db);
}

XG_TEST(TextFont, AskVariationsReportsNoAxes) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgFontVariation axes[4];
    int32_t count = -1;
    CHECK_EQ(XgFont_AskVariations(font, axes, 4, &count), static_cast<long long>(XG_OK));
    /* 本层字体格式无 fvar ⇒ 非可变字体（0 条轴），不是"假可变"。 */
    CHECK_EQ(count, 0);
    CHECK_EQ(XgFont_AskVariations(font, nullptr, 4, &count),
             static_cast<long long>(XG_BAD_PARAM));
    XgFontDb_Close(db);
}

XG_TEST(TextFont, AskEmbeddingRightsReturnsFlags) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    uint32_t flags = 0xFFFFFFFFu;
    CHECK_EQ(XgFont_AskEmbeddingRights(font, &flags), static_cast<long long>(XG_OK));
    CHECK_EQ(flags & XG_FONT_FSTYPE_NO_EMBEDDING, 0u);
    CHECK_EQ(XgFont_AskEmbeddingRights(font, nullptr), static_cast<long long>(XG_BAD_PARAM));
    XgFontDb_Close(db);
}

XG_TEST(TextFont, AskErrorInfoReportsNoErrorForHealthyFont) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgTextErrorInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgFont_AskErrorInfo(font, &info), static_cast<long long>(XG_OK));
    CHECK_EQ(info.kind, static_cast<long long>(XG_TEXT_ERROR_NONE));
    CHECK_EQ(info.byteOffset, -1);
    CHECK(info.tableTag == nullptr);
    CHECK_EQ(info.codepoint, -1);
    CHECK_EQ(XgFont_AskErrorInfo(font, nullptr), static_cast<long long>(XG_BAD_PARAM));
    XgFontDb_Close(db);
}

XG_TEST(TextFont, StaleHandleIsRejectedAfterDbClose) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgFontDesc desc;
    CHECK_EQ(XgFont_AskDesc(font, &desc), static_cast<long long>(XG_OK));
    XgFontDb_Close(db);
    /* 库关闭 ⇒ 派生句柄全部失效（XG_STALE_HANDLE），不指向已释放数据。 */
    CHECK_EQ(XgFont_AskDesc(font, &desc), static_cast<long long>(XG_STALE_HANDLE));
}

XG_TEST(TextFont, CrossThreadAccessIsRejected) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgFontMetrics metrics;
    XgStatus crossStatus = XG_OK;
    std::thread worker([font, &metrics, &crossStatus]() {
        crossStatus = XgFont_AskMetrics(font, 16.0f, &metrics);
    });
    worker.join();
    CHECK_EQ(crossStatus, static_cast<long long>(XG_WRONG_THREAD));
    XgFontDb_Close(db);
}
