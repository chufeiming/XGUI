/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestGlyph.cpp
 *  模块:   tests（单元测试） / text（字形缓存与栅格化）
 *  职责:   XgGlyphCache_* 与 XgGlyph_Rasterize 的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **负例配同形正例**：同一入口、同一形状的入参，非法者返回错误码、
 *      合法者返回 XG_OK **且状态真的变了**（条目数、命中数、位图尺寸都变），
 *      不是"调用不崩即通过"。
 *
 *      **覆盖范围的边界**：本层字体格式是 XGBF1 位图字体 ⇒ 栅格化是**点阵
 *      重采样**（缩小面积平均、放大双线性），不是轮廓描边；测试据此断言
 *      "尺寸随字号变化、位图内容确定"，不断言与真实字体引擎的像素级一致。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、text/internal/fontstore（白盒）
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

#include <string.h>

#include <thread>
#include <vector>

#include "TextFixtures.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Text/Font.h"
#include "XGUI/Text/FontDb.h"
#include "XGUI/Text/Glyph.h"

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

/// 造一个栅格化参数（structSize 正确）。
XgGlyphRasterParams makeRasterParams(float pixelSize) {
    XgGlyphRasterParams params;
    memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgGlyphRasterParams));
    params.pixelSize = pixelSize;
    params.aaMode = 1u;   /* 灰度抗锯齿 */
    params.hinting = 0u;
    return params;
}

/// 造一个缓存键。
XgGlyphKey makeKey(XgFont font, uint32_t glyphId, float pixelSize) {
    XgGlyphKey key;
    memset(&key, 0, sizeof(key));
    key.font = font;
    key.glyphId = glyphId;
    key.pixelSize = pixelSize;
    key.aaMode = 1u;
    key.colorSource = 0u;
    key.subpixelPhase = 0u;
    key.hinting = 0u;
    return key;
}

/// 位图内容的指纹（逐字节累加；用于比较两次栅格化是否一致）。
uint32_t bitmapFingerprint(const XgGlyphBitmap& bitmap) {
    uint32_t hash = 2166136261u;
    for (int32_t y = 0; y < bitmap.height; ++y) {
        const uint8_t* row = bitmap.coverage + static_cast<size_t>(y) *
                                                static_cast<size_t>(bitmap.stride);
        for (int32_t x = 0; x < bitmap.width; ++x) {
            hash ^= static_cast<uint32_t>(row[x]);
            hash *= 16777619u;
        }
    }
    return hash;
}

}  // namespace

XG_TEST(TextGlyph, CacheOpenAllocatesAndCloseIsSafe) {
    XgGlyphCache* cache = nullptr;
    CHECK_EQ(XgGlyphCache_Open(XG_GLYPH_CACHE_BITMAP, 0u, &cache), static_cast<long long>(XG_OK));
    CHECK(cache != nullptr);
    XgGlyphCache_Close(cache);
    XgGlyphCache_Close(nullptr);  /* NULL 安全 */
}

XG_TEST(TextGlyph, CacheOpenRejectsBadParameters) {
    XgGlyphCache* cache = nullptr;
    CHECK_EQ(XgGlyphCache_Open(XG_GLYPH_CACHE_BITMAP, 0u, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    /* ⚠ 形态值只有两个合法取值 ⇒ **不构造越界枚举**（越界枚举值是 UB，
     *   UBSan 会报"not a valid value for type"）。实现侧仍保留形态校验。 */
    CHECK_EQ(XgGlyphCache_Open(XG_GLYPH_CACHE_ATLAS, 0u, &cache), static_cast<long long>(XG_OK));
    CHECK(cache != nullptr);
    XgGlyphCache_Close(cache);
}

XG_TEST(TextGlyph, RasterizeProducesPositiveSizedBitmap) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgGlyphRasterParams params = makeRasterParams(16.0f);
    XgGlyphBitmap bitmap;
    memset(&bitmap, 0, sizeof(bitmap));
    /* 'A' 在内建字体里是第 0x41-0x20+1 = 34 号字形（.notdef 占 0 号）。 */
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, &params, &bitmap, arena),
             static_cast<long long>(XG_OK));
    CHECK(bitmap.coverage != nullptr);
    CHECK(bitmap.width > 0);
    CHECK(bitmap.height > 0);
    CHECK(bitmap.stride >= bitmap.width);
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextGlyph, RasterizeScalesWithPixelSize) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgGlyphRasterParams small = makeRasterParams(16.0f);
    XgGlyphRasterParams large = makeRasterParams(32.0f);
    XgGlyphBitmap bSmall;
    XgGlyphBitmap bLarge;
    memset(&bSmall, 0, sizeof(bSmall));
    memset(&bLarge, 0, sizeof(bLarge));
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, &small, &bSmall, arena),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, &large, &bLarge, arena),
             static_cast<long long>(XG_OK));
    /* 字号翻倍 ⇒ 位图尺寸变大（**结果确实变了**）。 */
    CHECK(bLarge.width > bSmall.width);
    CHECK(bLarge.height > bSmall.height);
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextGlyph, RasterizeIsDeterministic) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgGlyphRasterParams params = makeRasterParams(16.0f);
    XgGlyphBitmap first;
    XgGlyphBitmap second;
    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, &params, &first, arena),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, &params, &second, arena),
             static_cast<long long>(XG_OK));
    CHECK_EQ(first.width, second.width);
    CHECK_EQ(first.height, second.height);
    CHECK_EQ(bitmapFingerprint(first), bitmapFingerprint(second));
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextGlyph, RasterizeRejectsBadParameters) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgGlyphRasterParams params = makeRasterParams(16.0f);
    XgGlyphBitmap bitmap;
    memset(&bitmap, 0, sizeof(bitmap));
    /* 同入口同形状的**正例**先跑通（对照组）。 */
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, &params, &bitmap, arena),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, nullptr, &bitmap, arena),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, &params, nullptr, arena),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, &params, &bitmap, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    XgGlyphRasterParams badSize = makeRasterParams(16.0f);
    badSize.structSize = 4;
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, &badSize, &bitmap, arena),
             static_cast<long long>(XG_BAD_PARAM));
    XgGlyphRasterParams zeroSize = makeRasterParams(0.0f);
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, &zeroSize, &bitmap, arena),
             static_cast<long long>(XG_BAD_PARAM));
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextGlyph, RasterizeRejectsOutOfRangeGlyphId) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgGlyphRasterParams params = makeRasterParams(16.0f);
    XgGlyphBitmap bitmap;
    memset(&bitmap, 0, sizeof(bitmap));
    CHECK_EQ(XgGlyph_Rasterize(font, 99999u, &params, &bitmap, arena),
             static_cast<long long>(XG_RANGE));
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextGlyph, RasterizeRejectsStaleFontHandle) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgFontDb_Close(db);  /* 字体库关闭 ⇒ 字体句柄悬空 */
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgGlyphRasterParams params = makeRasterParams(16.0f);
    XgGlyphBitmap bitmap;
    memset(&bitmap, 0, sizeof(bitmap));
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, &params, &bitmap, arena),
             static_cast<long long>(XG_STALE_HANDLE));
    XgArena_Destroy(arena);
}

XG_TEST(TextGlyph, CacheGetMissesUntilPrefetchFills) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgGlyphCache* cache = nullptr;
    CHECK_EQ(XgGlyphCache_Open(XG_GLYPH_CACHE_BITMAP, 0u, &cache), static_cast<long long>(XG_OK));
    const XgGlyphKey key = makeKey(font, 34u, 16.0f);
    XgGlyphRef ref;
    memset(&ref, 0, sizeof(ref));
    /* 负例：未预热 ⇒ 未命中。 */
    CHECK_EQ(XgGlyphCache_Get(cache, &key, &ref), static_cast<long long>(XG_NOT_FOUND));
    XgGlyphCacheStats before;
    CHECK_EQ(XgGlyphCache_AskStats(cache, &before), static_cast<long long>(XG_OK));
    CHECK_EQ(before.entryCount, 0);
    CHECK_EQ(before.misses, 1);
    /* 正例：同入口同形状 ⇒ 预热后命中，且**状态真的变了**。 */
    const uint32_t glyphIds[1] = {34u};
    CHECK_EQ(XgGlyphCache_Prefetch(cache, &key, glyphIds, 1), static_cast<long long>(XG_OK));
    CHECK_EQ(XgGlyphCache_Get(cache, &key, &ref), static_cast<long long>(XG_OK));
    CHECK(ref.data != nullptr);
    CHECK(ref.width > 0);
    CHECK(ref.height > 0);
    CHECK(ref.stride >= ref.width);
    XgGlyphCacheStats after;
    CHECK_EQ(XgGlyphCache_AskStats(cache, &after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.entryCount, 1);
    CHECK(after.liveBytes > 0);
    CHECK_EQ(after.hits, 1);
    CHECK_EQ(after.misses, 1);
    XgGlyphCache_Close(cache);
    XgFontDb_Close(db);
}

XG_TEST(TextGlyph, CachePrefetchRejectsBadParameters) {
    XgGlyphCache* cache = nullptr;
    CHECK_EQ(XgGlyphCache_Open(XG_GLYPH_CACHE_BITMAP, 0u, &cache), static_cast<long long>(XG_OK));
    const uint32_t glyphIds[1] = {34u};
    XgGlyphKey key;
    memset(&key, 0, sizeof(key));
    CHECK_EQ(XgGlyphCache_Prefetch(cache, &key, glyphIds, 1),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgGlyphCache_Prefetch(cache, nullptr, glyphIds, 1),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgGlyphCache_Prefetch(cache, &key, nullptr, 1),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgGlyphCache_Prefetch(cache, &key, glyphIds, 0),
             static_cast<long long>(XG_BAD_PARAM));
    XgGlyphCache_Close(cache);
}

XG_TEST(TextGlyph, CacheInvalidateDropsEntriesOfTargetFont) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgGlyphCache* cache = nullptr;
    CHECK_EQ(XgGlyphCache_Open(XG_GLYPH_CACHE_BITMAP, 0u, &cache), static_cast<long long>(XG_OK));
    const XgGlyphKey key = makeKey(font, 34u, 16.0f);
    const uint32_t glyphIds[1] = {34u};
    CHECK_EQ(XgGlyphCache_Prefetch(cache, &key, glyphIds, 1), static_cast<long long>(XG_OK));
    XgGlyphCacheStats before;
    CHECK_EQ(XgGlyphCache_AskStats(cache, &before), static_cast<long long>(XG_OK));
    CHECK_EQ(before.entryCount, 1);
    CHECK_EQ(XgGlyphCache_Invalidate(cache, font), static_cast<long long>(XG_OK));
    XgGlyphCacheStats after;
    CHECK_EQ(XgGlyphCache_AskStats(cache, &after), static_cast<long long>(XG_OK));
    /* **状态真的变了**：条目被清空，占用字节归零。 */
    CHECK_EQ(after.entryCount, 0);
    CHECK_EQ(after.liveBytes, 0);
    XgGlyphRef ref;
    memset(&ref, 0, sizeof(ref));
    CHECK_EQ(XgGlyphCache_Get(cache, &key, &ref), static_cast<long long>(XG_NOT_FOUND));
    XgGlyphCache_Close(cache);
    XgFontDb_Close(db);
}

XG_TEST(TextGlyph, CacheInvalidateWithNullFontClearsEverything) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    XgGlyphCache* cache = nullptr;
    CHECK_EQ(XgGlyphCache_Open(XG_GLYPH_CACHE_BITMAP, 0u, &cache), static_cast<long long>(XG_OK));
    const XgGlyphKey key = makeKey(font, 34u, 16.0f);
    const uint32_t glyphIds[2] = {34u, 35u};
    CHECK_EQ(XgGlyphCache_Prefetch(cache, &key, glyphIds, 2), static_cast<long long>(XG_OK));
    XgGlyphCacheStats before;
    CHECK_EQ(XgGlyphCache_AskStats(cache, &before), static_cast<long long>(XG_OK));
    CHECK_EQ(before.entryCount, 2);
    CHECK_EQ(XgGlyphCache_Invalidate(cache, XG_HANDLE_NULL), static_cast<long long>(XG_OK));
    XgGlyphCacheStats after;
    CHECK_EQ(XgGlyphCache_AskStats(cache, &after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.entryCount, 0);
    CHECK_EQ(after.liveBytes, 0);
    XgGlyphCache_Close(cache);
    XgFontDb_Close(db);
}

XG_TEST(TextGlyph, CacheEvictsLeastRecentlyUsedWhenOverBudget) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(openBuiltin(&db, &font), static_cast<long long>(XG_OK));
    /* 先测出单个字形的字节数（栅格化到 Arena）⇒ 预算取"两个字形"的大小，
     * 放第三个时必须淘汰最久未用者（不写死字节数 ⇒ 不依赖点阵尺寸假设）。 */
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgGlyphRasterParams params = makeRasterParams(16.0f);
    XgGlyphBitmap probe;
    memset(&probe, 0, sizeof(probe));
    CHECK_EQ(XgGlyph_Rasterize(font, 34u, &params, &probe, arena),
             static_cast<long long>(XG_OK));
    const uint32_t glyphBytes = static_cast<uint32_t>(probe.height) *
                                static_cast<uint32_t>(probe.stride);
    XgArena_Destroy(arena);
    CHECK(glyphBytes > 0u);

    XgGlyphCache* cache = nullptr;
    CHECK_EQ(XgGlyphCache_Open(XG_GLYPH_CACHE_BITMAP, glyphBytes * 2u, &cache),
             static_cast<long long>(XG_OK));
    const XgGlyphKey key = makeKey(font, 34u, 16.0f);
    const uint32_t glyphIds[3] = {34u, 35u, 36u};
    CHECK_EQ(XgGlyphCache_Prefetch(cache, &key, glyphIds, 3), static_cast<long long>(XG_OK));
    XgGlyphCacheStats stats;
    CHECK_EQ(XgGlyphCache_AskStats(cache, &stats), static_cast<long long>(XG_OK));
    /* **状态真的变了**：只装得下两个 ⇒ 淘汰一个（最久未用者 = 首个）。 */
    CHECK_EQ(stats.entryCount, 2);
    CHECK_EQ(stats.evictions, 1);
    XgGlyphRef ref;
    memset(&ref, 0, sizeof(ref));
    CHECK_EQ(XgGlyphCache_Get(cache, &key, &ref), static_cast<long long>(XG_NOT_FOUND));
    XgGlyphKey lastKey = makeKey(font, 36u, 16.0f);
    CHECK_EQ(XgGlyphCache_Get(cache, &lastKey, &ref), static_cast<long long>(XG_OK));
    CHECK(ref.data != nullptr);
    XgGlyphCache_Close(cache);
    XgFontDb_Close(db);
}

XG_TEST(TextGlyph, CacheRejectsCrossThreadAccess) {
    XgGlyphCache* cache = nullptr;
    CHECK_EQ(XgGlyphCache_Open(XG_GLYPH_CACHE_BITMAP, 0u, &cache), static_cast<long long>(XG_OK));
    XgGlyphCacheStats stats;
    XgStatus status = XG_OK;
    std::thread worker([&cache, &status, &stats]() {
        status = XgGlyphCache_AskStats(cache, &stats);
    });
    worker.join();
    CHECK_EQ(status, static_cast<long long>(XG_WRONG_THREAD));
    XgGlyphCache_Close(cache);
}
