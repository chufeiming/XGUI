/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestShaping.cpp
 *  模块:   tests（单元测试） / text（整形管线）
 *  职责:   XgShaping_Shape / AskStats / AskClusterMap 的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **负例配同形正例**：同一入口、同一形状的入参，非法者返回错误码、
 *      合法者返回 XG_OK **且状态真的变了**（字形数、推进量、簇映射都变）。
 *
 *      **覆盖范围的边界**：本层字体格式是 XGBF1 位图字体 ⇒ 连字/字偶来自
 *      字体自带的简化表（内建字体有 "fi" 连字与若干字偶对），OpenType 的
 *      其余特性不生效 ⇒ 测试不断言完整 OpenType 行为。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架落盘（L3 文本层真实实现批次）
 *      2026-10-21  rev2  真实用例
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <vector>

#include "TextFixtures.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Text/Font.h"
#include "XGUI/Text/FontDb.h"
#include "XGUI/Text/Shaping.h"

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

/// 造一个整形参数（structSize 正确）。
XgShapingParams makeParams() {
    XgShapingParams params;
    memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgShapingParams));
    params.featureCount = 0;
    params.features = nullptr;
    params.language = nullptr;
    params.script = XG_SCRIPT_LATIN;
    params.direction = XG_TEXT_DIR_LTR;
    params.clusterLevel = XG_CLUSTER_LEVEL_MONOTONE_GRAPHEMES;
    params.normalize = 0u;
    params.stretchScale = 1.0f;
    return params;
}

}  // namespace

XG_TEST(TextShaping, ShapeProducesOneGlyphPerCharacter) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgShapingParams params = makeParams();
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    CHECK_EQ(XgShaping_Shape(font, "Hi", 2, &params, &run, arena),
             static_cast<long long>(XG_OK));
    CHECK_EQ(run.glyphCount, 2);
    CHECK(run.glyphIds != nullptr);
    CHECK(run.clusters != nullptr);
    CHECK(run.clusters[0] == 0);
    CHECK(run.clusters[1] == 1);
    CHECK(run.advance > 0.0f);
    CHECK(run.ascent > 0.0f);
    CHECK(run.descent > 0.0f);
    CHECK_EQ(run.logicalBegin, 0);
    CHECK_EQ(run.logicalEnd, 2);
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextShaping, ShapeAppliesLigatureFromFontTable) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgShapingParams params = makeParams();
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    /* "fi" ⇒ 内建字体的连字表命中 ⇒ **两个字符合成一个字形**。 */
    CHECK_EQ(XgShaping_Shape(font, "fi", 2, &params, &run, arena),
             static_cast<long long>(XG_OK));
    CHECK_EQ(run.glyphCount, 1);
    CHECK_EQ(run.clusters[0], 0);
    /* 对照：不含连字的两个字符 ⇒ 两个字形（**结果确实变了**）。 */
    XgGlyphRun plain;
    memset(&plain, 0, sizeof(plain));
    CHECK_EQ(XgShaping_Shape(font, "fa", 2, &params, &plain, arena),
             static_cast<long long>(XG_OK));
    CHECK_EQ(plain.glyphCount, 2);
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextShaping, ShapeAppliesKerningFromFontTable) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgShapingParams params = makeParams();
    XgGlyphRun kerned;
    XgGlyphRun plain;
    memset(&kerned, 0, sizeof(kerned));
    memset(&plain, 0, sizeof(plain));
    CHECK_EQ(XgShaping_Shape(font, "AV", 2, &params, &kerned, arena),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgShaping_Shape(font, "AX", 2, &params, &plain, arena),
             static_cast<long long>(XG_OK));
    /* 内建字体有 ('A','V') 字偶对 ⇒ "AV" 比 "AX" 窄（**状态真的变了**）。 */
    CHECK(kerned.advance < plain.advance);
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextShaping, ShapeStretchScaleChangesAdvance) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgShapingParams normal = makeParams();
    XgShapingParams stretched = makeParams();
    stretched.stretchScale = 1.2f;
    XgGlyphRun a;
    XgGlyphRun b;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    CHECK_EQ(XgShaping_Shape(font, "Hello", 5, &normal, &a, arena),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgShaping_Shape(font, "Hello", 5, &stretched, &b, arena),
             static_cast<long long>(XG_OK));
    CHECK_NEAR(b.advance, a.advance * 1.2f, 0.001);
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextShaping, ShapeRejectsBadParameters) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgShapingParams params = makeParams();
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    /* 同入口同形状的**正例**先跑通（对照组）。 */
    CHECK_EQ(XgShaping_Shape(font, "Hi", 2, &params, &run, arena),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgShaping_Shape(XG_HANDLE_NULL, "Hi", 2, &params, &run, arena),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgShaping_Shape(font, nullptr, 2, &params, &run, arena),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgShaping_Shape(font, "Hi", 2, nullptr, &run, arena),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgShaping_Shape(font, "Hi", 2, &params, nullptr, arena),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgShaping_Shape(font, "Hi", 2, &params, &run, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgShaping_Shape(font, "Hi", 0, &params, &run, arena),
             static_cast<long long>(XG_BAD_PARAM));
    XgShapingParams badSize = makeParams();
    badSize.structSize = 4;
    CHECK_EQ(XgShaping_Shape(font, "Hi", 2, &badSize, &run, arena),
             static_cast<long long>(XG_BAD_PARAM));
    XgShapingParams tooMany = makeParams();
    tooMany.featureCount = XG_TEXT_MAX_FEATURES + 1;
    CHECK_EQ(XgShaping_Shape(font, "Hi", 2, &tooMany, &run, arena),
             static_cast<long long>(XG_BAD_PARAM));
    XgShapingParams noFeatures = makeParams();
    noFeatures.featureCount = 1;
    noFeatures.features = nullptr;
    CHECK_EQ(XgShaping_Shape(font, "Hi", 2, &noFeatures, &run, arena),
             static_cast<long long>(XG_BAD_PARAM));
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextShaping, ShapeRejectsInvalidUtf8) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgShapingParams params = makeParams();
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    const char bad[] = "ab\xC3";
    CHECK_EQ(XgShaping_Shape(font, bad, 3, &params, &run, arena),
             static_cast<long long>(XG_TEXT_ENCODING));
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextShaping, ShapeRejectsTooLongTextBeforeAllocating) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgShapingParams params = makeParams();
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    /* 超过 XG_TEXT_MAX_TEXT_BYTES ⇒ 限额错误（检查前置于分配）。 */
    std::vector<char> huge(static_cast<size_t>(XG_TEXT_MAX_TEXT_BYTES) + 1u, 'a');
    CHECK_EQ(XgShaping_Shape(font, huge.data(), static_cast<int32_t>(huge.size()), &params, &run,
                             arena),
             static_cast<long long>(XG_TEXT_TOO_LONG));
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextShaping, ShapeRejectsGlyphMissingFromFont) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgShapingParams params = makeParams();
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    /* 汉字 U+4E2D 不在内建字体的覆盖范围 ⇒ 缺字。 */
    const char cjk[] = "\xE4\xB8\xAD";
    CHECK_EQ(XgShaping_Shape(font, cjk, 3, &params, &run, arena),
             static_cast<long long>(XG_TEXT_GLYPH_MISSING));
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextShaping, ShapeRejectsStaleFontHandle) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgFontDb_Close(db);  /* 字体库关闭 ⇒ 字体句柄悬空 */
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgShapingParams params = makeParams();
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    CHECK_EQ(XgShaping_Shape(font, "Hi", 2, &params, &run, arena),
             static_cast<long long>(XG_STALE_HANDLE));
    XgArena_Destroy(arena);
}

XG_TEST(TextShaping, AskClusterMapReturnsCharacterRange) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgShapingParams params = makeParams();
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    CHECK_EQ(XgShaping_Shape(font, "Hi", 2, &params, &run, arena),
             static_cast<long long>(XG_OK));
    int32_t begin = -1;
    int32_t end = -1;
    CHECK_EQ(XgShaping_AskClusterMap(&run, 0, &begin, &end), static_cast<long long>(XG_OK));
    CHECK_EQ(begin, 0);
    CHECK_EQ(end, 1);
    CHECK_EQ(XgShaping_AskClusterMap(&run, 1, &begin, &end), static_cast<long long>(XG_OK));
    CHECK_EQ(begin, 1);
    CHECK_EQ(end, 2);
    /* 越界下标 ⇒ XG_RANGE。 */
    CHECK_EQ(XgShaping_AskClusterMap(&run, 2, &begin, &end), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgShaping_AskClusterMap(&run, -1, &begin, &end), static_cast<long long>(XG_RANGE));
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextShaping, AskClusterMapRejectsNullArguments) {
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    run.glyphCount = 1;
    int32_t begin = 0;
    int32_t end = 0;
    CHECK_EQ(XgShaping_AskClusterMap(nullptr, 0, &begin, &end),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgShaping_AskClusterMap(&run, 0, nullptr, &end),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgShaping_AskClusterMap(&run, 0, &begin, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(TextShaping, AskClusterMapCoversWholeLigatureCluster) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgShapingParams params = makeParams();
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    CHECK_EQ(XgShaping_Shape(font, "fi", 2, &params, &run, arena),
             static_cast<long long>(XG_OK));
    int32_t begin = -1;
    int32_t end = -1;
    CHECK_EQ(XgShaping_AskClusterMap(&run, 0, &begin, &end), static_cast<long long>(XG_OK));
    /* 连字簇覆盖**两个**字符（光标/选区必须按整簇走）。 */
    CHECK_EQ(begin, 0);
    CHECK_EQ(end, 2);
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextShaping, SecondShapeOfSameTextHitsCache) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgShapingParams params = makeParams();
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    XgShapingStats before;
    CHECK_EQ(XgShaping_AskStats(&before), static_cast<long long>(XG_OK));
    CHECK_EQ(XgShaping_Shape(font, "CacheMe", 7, &params, &run, arena),
             static_cast<long long>(XG_OK));
    XgShapingStats mid;
    CHECK_EQ(XgShaping_AskStats(&mid), static_cast<long long>(XG_OK));
    /* 第一次 ⇒ 未命中（结果真的写进了缓存）。 */
    CHECK_EQ(mid.missCount, before.missCount + 1);
    CHECK(mid.resultCount > before.resultCount);
    /* 第二次同文本同参数 ⇒ 命中缓存。 */
    XgGlyphRun again;
    memset(&again, 0, sizeof(again));
    CHECK_EQ(XgShaping_Shape(font, "CacheMe", 7, &params, &again, arena),
             static_cast<long long>(XG_OK));
    XgShapingStats after;
    CHECK_EQ(XgShaping_AskStats(&after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.resultHits, mid.resultHits + 1);
    CHECK_EQ(after.missCount, mid.missCount);  /* 命中不再计未命中 */
    /* 缓存命中 ⇒ 结果与首次逐位相同。 */
    CHECK_EQ(again.glyphCount, run.glyphCount);
    CHECK_NEAR(again.advance, run.advance, 0.0001);
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextShaping, AskStatsRejectsNullOut) {
    CHECK_EQ(XgShaping_AskStats(nullptr), static_cast<long long>(XG_BAD_PARAM));
}
