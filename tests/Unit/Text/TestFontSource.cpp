/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestFontSource.cpp
 *  模块:   tests（单元测试） / text（宿主注入字体源）
 *  职责:   注入字体（TrueType）的打开/查询/轮廓/注入字体库的行为测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **判据必须能判红**：每个失败类都配"同形正例"——同一份最小字体字节
 *      在**正常路径**下必须成功（字形号/度量/轮廓都取得到），把同一份字节
 *      改坏后才失败 ⇒ 失败类断言证明的是"**坏在哪一类**"，不是"碰巧失败"。
 *
 *      **失败不写出参**：出参填哨兵值，失败后**逐字段核对仍是哨兵**——
 *      这是"调用方拿不到半写状态"的机械判据。
 *
 *      **零外部资产**：全部用例用内存里拼出的最小 TrueType 字体（见
 *      Unit/Text/TrueType/TrueTypeFixtures.h），不依赖仓内任何字体文件。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 6 议题一：宿主注入字体源）
 *      2026-10-23  rev2  补两条**字节限额**用例（接管核验发现：字节数上限
 *                      原先无任何用例覆盖 ⇒ "超限字节被拒且先于分配"这条
 *                      纪律在注入面与字体库面上都缺判据）；两例都传
 *                      "**声明 size 超限、实际缓冲 8 字节**"的指针 ⇒
 *                      同时是**内存安全判据**（ASan 构型下越界读即判红）。
 *      2026-10-23  rev3  补一条「**库持有**的注入字体不可被宿主单独关闭」
 *                      用例（公共头承诺 `XgFont_Close` 对库管字体返回
 *                      `XG_UNSUPPORTED` ⇒ 宿主单独关闭会让字体从库里静默消失）。
 *      2026-10-23  rev4  补一条「**槽位复用不得继承库持有标记**」用例
 *                      （回归护栏：否则复用出来的宿主注入字体谁都关不掉）。
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <vector>

#include "Unit/Text/TrueType/TrueTypeFixtures.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Path.h"
#include "XGUI/Text/Font.h"
#include "XGUI/Text/FontDb.h"

using xguitest::MiniFont;
using xguitest::MiniFontBuilder;

namespace {

/// 出参哨兵（失败时必须原样不动）。
constexpr XgFont kSentinelFont = 0xA5A5A5A5A5A5A5A5ull;

/// 最小字体里的 'A' 字形号（TrueTypeFixtures.h 的固定编号）。
constexpr uint32_t kGlyphA = 1u;

/// 路径动词（用于断言轮廓转换结果）。
constexpr XgPathVerb kVerbMove = XG_PATH_VERB_MOVE;
constexpr XgPathVerb kVerbLine = XG_PATH_VERB_LINE;
constexpr XgPathVerb kVerbQuad = XG_PATH_VERB_QUAD;
constexpr XgPathVerb kVerbClose = XG_PATH_VERB_CLOSE;

/// 断言路径的第 index 段是某动词。
void checkVerb(const XgPath* path, uint32_t index, XgPathVerb expected) {
    XgPathVerb verb = XG_PATH_VERB_MOVE;
    uint32_t count = 0u;
    CHECK_EQ(XgPath_AskSegment(path, index, &verb, &count), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(verb), static_cast<long long>(expected));
}

/// 取路径的第 index 个点（越界返回 0,0 ⇒ 断言失败不越界）。
XgPointF pointAt(const XgPath* path, uint32_t index) {
    XgPointF pt = {0.0f, 0.0f};
    if (XgPath_AskPoint(path, index, &pt) != XG_OK) {
        return XgPointF{0.0f, 0.0f};
    }
    return pt;
}

}  // namespace

// ── 正常路径（阳性对照） ───────────────────────────────────────────────────

XG_TEST(TextFontSource, OpenMemoryInjectsTrueTypeFontAndQueriesWork) {
    const MiniFont mini = MiniFontBuilder().build();
    std::vector<uint8_t> bytes = mini.bytes;

    XgFont font = kSentinelFont;
    CHECK_EQ(XgFont_OpenMemory(bytes.data(), bytes.size(), &font),
             static_cast<long long>(XG_OK));
    CHECK_NE(font, kSentinelFont);

    /* 字节是**拷贝持有**的 ⇒ 宿主释放源字节后字体仍然可用。 */
    bytes.clear();
    bytes.shrink_to_fit();

    /* 字形号：'A' ⇒ 构件里的 kGlyphA。 */
    uint32_t glyphId = 0xFFFFFFFFu;
    CHECK_EQ(XgFont_AskGlyphId(font, 'A', &glyphId), static_cast<long long>(XG_OK));
    CHECK_EQ(glyphId, static_cast<long long>(kGlyphA));

    /* 不覆盖的码点 ⇒ XG_TEXT_GLYPH_MISSING 且**不写**出参。 */
    glyphId = 0xFFFFFFFFu;
    CHECK_EQ(XgFont_AskGlyphId(font, 0x4E00u, &glyphId),
             static_cast<long long>(XG_TEXT_GLYPH_MISSING));
    CHECK_EQ(glyphId, static_cast<long long>(0xFFFFFFFFu));

    /* 度量按字号换算（构件：unitsPerEm=1000, ascent=800, descent=-200）。 */
    XgFontMetrics metrics;
    memset(&metrics, 0, sizeof(metrics));
    CHECK_EQ(XgFont_AskMetrics(font, 16.0f, &metrics), static_cast<long long>(XG_OK));
    CHECK_NEAR(metrics.ascent, 12.8, 0.001);
    CHECK_NEAR(metrics.descent, 3.2, 0.001);
    CHECK_EQ(metrics.unitsPerEm, 1000u);
    CHECK_EQ(metrics.glyphCount, 5);
    CHECK_NEAR(metrics.emSize, 16.0, 0.001);

    /* 描述：家族名来自 name 表；权重 700 ⇒ BOLD；斜角 10.5° ⇒ ITALIC。 */
    XgFontDesc desc;
    memset(&desc, 0, sizeof(desc));
    CHECK_EQ(XgFont_AskDesc(font, &desc), static_cast<long long>(XG_OK));
    CHECK(desc.family != nullptr);
    CHECK_EQ(strcmp(desc.family, "XGUI Mini"), 0);
    CHECK_EQ(static_cast<long long>(desc.weight), static_cast<long long>(XG_FONT_WEIGHT_BOLD));
    CHECK_EQ(static_cast<long long>(desc.style), static_cast<long long>(XG_FONT_STYLE_ITALIC));

    /* 覆盖判定。 */
    const uint32_t cps[2] = {'A', 0x4E00u};
    uint8_t covered[2] = {0u, 0u};
    CHECK_EQ(XgFont_AskCoverage(font, cps, 2, covered), static_cast<long long>(XG_OK));
    CHECK_EQ(covered[0], 1);
    CHECK_EQ(covered[1], 0);

    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextFontSource, AskOutlineConvertsGlyphIntoPath) {
    const MiniFont mini = MiniFontBuilder().build();
    XgFont font = kSentinelFont;
    CHECK_EQ(XgFont_OpenMemory(mini.bytes.data(), mini.bytes.size(), &font),
             static_cast<long long>(XG_OK));

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(64u * 1024u, &arena), static_cast<long long>(XG_OK));
    XgPath* path = nullptr;
    CHECK_EQ(XgFont_AskOutline(font, kGlyphA, arena, &path), static_cast<long long>(XG_OK));
    CHECK(path != nullptr);

    /* 'A' 的轮廓：MOVE(0,0) → LINE(300,700) → LINE(600,0) →
       QUAD(控制点 300,350 → 起点 0,0) → CLOSE。 */
    uint32_t segments = 0u;
    CHECK_EQ(XgPath_AskSegmentCount(path, &segments), static_cast<long long>(XG_OK));
    CHECK_EQ(segments, 5);
    checkVerb(path, 0u, kVerbMove);
    checkVerb(path, 1u, kVerbLine);
    checkVerb(path, 2u, kVerbLine);
    checkVerb(path, 3u, kVerbQuad);
    checkVerb(path, 4u, kVerbClose);

    /* 点序：起点、行点、终点、控制点、二次曲线终点。 */
    const XgPointF p0 = pointAt(path, 0u);
    const XgPointF p1 = pointAt(path, 1u);
    const XgPointF p2 = pointAt(path, 2u);
    const XgPointF p3 = pointAt(path, 3u);
    const XgPointF p4 = pointAt(path, 4u);
    CHECK_NEAR(p0.x, 0.0, 0.001);
    CHECK_NEAR(p0.y, 0.0, 0.001);
    CHECK_NEAR(p1.x, 300.0, 0.001);
    CHECK_NEAR(p1.y, 700.0, 0.001);
    CHECK_NEAR(p2.x, 600.0, 0.001);
    CHECK_NEAR(p2.y, 0.0, 0.001);
    CHECK_NEAR(p3.x, 300.0, 0.001);
    CHECK_NEAR(p3.y, 350.0, 0.001);
    CHECK_NEAR(p4.x, 0.0, 0.001);
    CHECK_NEAR(p4.y, 0.0, 0.001);

    /* 字形号越界 ⇒ XG_RANGE，且**不写**出参。 */
    XgPath* bad = reinterpret_cast<XgPath*>(kSentinelFont);
    CHECK_EQ(XgFont_AskOutline(font, 0xFFFFFFu, arena, &bad),
             static_cast<long long>(XG_RANGE));
    CHECK(bad == reinterpret_cast<XgPath*>(kSentinelFont));

    XgArena_Destroy(arena);
    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

XG_TEST(TextFontSource, CapabilitiesReportPathAsUnavailable) {
    uint32_t caps = 0u;
    CHECK_EQ(XgFont_AskCapabilities(&caps), static_cast<long long>(XG_OK));
    CHECK((caps & XG_FONT_CAP_MEMORY) != 0u);
    CHECK((caps & XG_FONT_CAP_TRUETYPE) != 0u);
    CHECK((caps & XG_FONT_CAP_OUTLINE) != 0u);
    CHECK((caps & XG_FONT_CAP_DB_SOURCE) != 0u);
    /* 路径来源**当前不可用** ⇒ 能力位如实为 0（不假装支持）。 */
    CHECK_EQ(caps & XG_FONT_CAP_PATH, 0u);

    /* 能力位为 0 ⇒ 调用返回 XG_UNSUPPORTED（MILD），且**不写**出参。 */
    XgFont font = kSentinelFont;
    CHECK_EQ(XgFont_OpenPath("some/font.ttf", &font), static_cast<long long>(XG_UNSUPPORTED));
    CHECK_EQ(font, kSentinelFont);
    CHECK_EQ(XgFont_AskCapabilities(nullptr), static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(TextFontSource, AddSourceMakesInjectedFontMatchableInDatabase) {
    const MiniFont mini = MiniFontBuilder().build();
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));

    /* 注入前：库里没有这个家族。 */
    XgHandle family[4] = {XG_HANDLE_NULL, XG_HANDLE_NULL, XG_HANDLE_NULL, XG_HANDLE_NULL};
    int32_t count = -1;
    CHECK_EQ(XgFontDb_AskFamily(db, "XGUI Mini", family, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 0);

    CHECK_EQ(XgFontDb_AddSource(db, mini.bytes.data(), mini.bytes.size()),
             static_cast<long long>(XG_OK));

    /* 注入后：族列举与匹配都能命中它。 */
    count = -1;
    CHECK_EQ(XgFontDb_AskFamily(db, "XGUI Mini", family, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 1);

    XgFontDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.family = "XGUI Mini";
    desc.style = XG_FONT_STYLE_ITALIC;
    desc.weight = XG_FONT_WEIGHT_BOLD;
    desc.stretch = XG_FONT_STRETCH_NORMAL;
    desc.sizePx = 16.0f;
    XgFont matched = XG_HANDLE_NULL;
    CHECK_EQ(XgFontDb_Match(db, &desc, &matched), static_cast<long long>(XG_OK));
    uint32_t glyphId = 0u;
    CHECK_EQ(XgFont_AskGlyphId(matched, 'A', &glyphId), static_cast<long long>(XG_OK));
    CHECK_EQ(glyphId, static_cast<long long>(kGlyphA));

    /* 同一份字节重复注入 ⇒ 幂等（不产生重复 face）。 */
    CHECK_EQ(XgFontDb_AddSource(db, mini.bytes.data(), mini.bytes.size()),
             static_cast<long long>(XG_OK));
    count = -1;
    CHECK_EQ(XgFontDb_AskFamily(db, "XGUI Mini", family, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 1);

    XgFontDb_Close(db);
}

XG_TEST(TextFontSource, DatabaseOwnedInjectedFontCannotBeClosedByHost) {
    /* 公共头承诺：`XgFont_Close` 对「**由字体库管理**」的字体返回
     * `XG_UNSUPPORTED`（应由 `XgFontDb_Close` 释放）⇒ `XgFontDb_AddSource`
     * 注入的字体同样由库持有 ⇒ 宿主不得单独关闭它（否则该字体会**从库里
     * 静默消失**，而宿主自己并不知情）。 */
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));

    const MiniFont mini = MiniFontBuilder().build();
    CHECK_EQ(XgFontDb_AddSource(db, mini.bytes.data(), mini.bytes.size()),
             static_cast<long long>(XG_OK));

    XgHandle family[4] = {XG_HANDLE_NULL, XG_HANDLE_NULL, XG_HANDLE_NULL, XG_HANDLE_NULL};
    int32_t count = -1;
    CHECK_EQ(XgFontDb_AskFamily(db, "XGUI Mini", family, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 1);

    /* 宿主单独关闭 ⇒ 被拒（XG_UNSUPPORTED）。 */
    CHECK_EQ(XgFont_Close(family[0]), static_cast<long long>(XG_UNSUPPORTED));

    /* 被拒 ⇒ 字体**仍在库里**（族列举仍是 1 条，不是 0 条）。 */
    count = -1;
    CHECK_EQ(XgFontDb_AskFamily(db, "XGUI Mini", family, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 1);

    XgFontDb_Close(db);
}

XG_TEST(TextFontSource, SlotReuseAfterDatabaseCloseYieldsHostClosableFont) {
    /* 槽位复用 ⇒ **不得**继承上一个字体的「库持有」标记 ⇒ 复用出来的
     * **宿主注入**字体必须仍可由宿主 `XgFont_Close` 关闭（否则该字体
     * 变成"谁都关不掉"⇒ 字体泄漏）。 */
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    const MiniFont mini = MiniFontBuilder().build();
    CHECK_EQ(XgFontDb_AddSource(db, mini.bytes.data(), mini.bytes.size()),
             static_cast<long long>(XG_OK));
    XgFontDb_Close(db);  /* 库关闭 ⇒ 槽位回到空闲池（带着「库持有」标记） */

    XgFont font = kSentinelFont;
    CHECK_EQ(XgFont_OpenMemory(mini.bytes.data(), mini.bytes.size(), &font),
             static_cast<long long>(XG_OK));
    /* 复用出来的字体由**宿主**持有 ⇒ 必须能关（不是 XG_UNSUPPORTED）。 */
    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));
}

// ── 对抗路径（失败类必须可区分） ───────────────────────────────────────────

XG_TEST(TextFontSource, OpenMemoryRejectsCorruptBytesWithParseError) {
    /* 同形正例：同一份字节不坏时必须成功（证明判据不是恒红）。 */
    const MiniFont good = MiniFontBuilder().build();
    XgFont okFont = kSentinelFont;
    CHECK_EQ(XgFont_OpenMemory(good.bytes.data(), good.bytes.size(), &okFont),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgFont_Close(okFont), static_cast<long long>(XG_OK));

    /* 坏字节：sfnt 版本号非法 ⇒ 头非法 ⇒ XG_TEXT_FONT_PARSE。 */
    const MiniFont bad = MiniFontBuilder().withSfntVersion(0xDEADBEEFu).build();
    XgFont font = kSentinelFont;
    CHECK_EQ(XgFont_OpenMemory(bad.bytes.data(), bad.bytes.size(), &font),
             static_cast<long long>(XG_TEXT_FONT_PARSE));
    /* 失败不写出参：出参仍是哨兵。 */
    CHECK_EQ(font, kSentinelFont);

    /* 失败可定位：错误类别与字节偏移经独立通道取回。 */
    XgTextErrorInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgFont_AskLastOpenError(&info), static_cast<long long>(XG_OK));
    CHECK_EQ(info.kind, static_cast<long long>(XG_TEXT_ERROR_BAD_HEADER));
    CHECK_EQ(info.byteOffset, 0);
}

XG_TEST(TextFontSource, OpenMemoryRejectsLimitExceededBlob) {
    /* 表目录条目数顶过上限（XG_FONT_MAX_TABLES = 256）⇒ 触限额。 */
    const MiniFont bomb = MiniFontBuilder().withDummyTables(300u).build();
    XgFont font = kSentinelFont;
    CHECK_EQ(XgFont_OpenMemory(bomb.bytes.data(), bomb.bytes.size(), &font),
             static_cast<long long>(XG_TEXT_FONT_LIMIT));
    CHECK_EQ(font, kSentinelFont);

    XgTextErrorInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgFont_AskLastOpenError(&info), static_cast<long long>(XG_OK));
    CHECK_EQ(info.kind, static_cast<long long>(XG_TEXT_ERROR_LIMIT_EXCEEDED));
}

XG_TEST(TextFontSource, OpenMemoryRejectsOversizedBlobBeforeAnyByteRead) {
    /* ⚠ **超限字节必须在任何"按 size 读字节"的动作之前被拒**（12 篇 §2.2：
     *   "限额若在分配之后检查，就已经是攻击成果了"；§3「不信任长度字段」）。
     *   这里故意传"**声明 size 超限、实际缓冲只有 8 字节**"的指针 ⇒ 正确实现
     *   **一个字节都不许读** ⇒ 否则越界读 32 MiB（ASan 构型下判红）。
     *   ⇒ 这条断言同时是**内存安全判据**，不是只钉一个错误码。 */
    const uint8_t tiny[8] = {0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
    XgFont font = kSentinelFont;
    CHECK_EQ(XgFont_OpenMemory(tiny, static_cast<size_t>(XG_FONT_MAX_FILE_BYTES) + 1u, &font),
             static_cast<long long>(XG_TEXT_FONT_LIMIT));
    /* 失败不写出参：出参仍是哨兵。 */
    CHECK_EQ(font, kSentinelFont);

    /* 失败可定位：类别为「触限额」。 */
    XgTextErrorInfo info;
    memset(&info, 0, sizeof(info));
    CHECK_EQ(XgFont_AskLastOpenError(&info), static_cast<long long>(XG_OK));
    CHECK_EQ(info.kind, static_cast<long long>(XG_TEXT_ERROR_LIMIT_EXCEEDED));
}

XG_TEST(TextFontSource, AddSourceRejectsOversizedBlobBeforeAnyByteRead) {
    /* 同一条纪律在**字体库注入面**上也必须成立：注入面会先算内容哈希（按 size
     * 逐字节读满）⇒ 限额闸门若排在哈希之后，越界读就发生在闸门之前。 */
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));

    const uint8_t tiny[8] = {0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
    CHECK_EQ(XgFontDb_AddSource(db, tiny, static_cast<size_t>(XG_FONT_MAX_FILE_BYTES) + 1u),
             static_cast<long long>(XG_TEXT_FONT_LIMIT));

    /* 失败后库状态不变：族列举仍然是 0 条。 */
    XgHandle family[4] = {XG_HANDLE_NULL, XG_HANDLE_NULL, XG_HANDLE_NULL, XG_HANDLE_NULL};
    int32_t count = -1;
    CHECK_EQ(XgFontDb_AskFamily(db, "XGUI Mini", family, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 0);

    XgFontDb_Close(db);
}

XG_TEST(TextFontSource, OpenMemoryRejectsUnsupportedFormat) {
    /* 'OTTO' = OpenType/CFF（本波不支持）⇒ XG_TEXT_FONT_UNSUPPORTED（MILD）。 */
    const MiniFont cff = MiniFontBuilder().withSfntVersion(0x4F54544Fu).build();
    XgFont font = kSentinelFont;
    CHECK_EQ(XgFont_OpenMemory(cff.bytes.data(), cff.bytes.size(), &font),
             static_cast<long long>(XG_TEXT_FONT_UNSUPPORTED));
    CHECK_EQ(font, kSentinelFont);

    /* 轮廓点数爆炸 ⇒ 轮廓阶段触限额（XG_TEXT_FONT_LIMIT），**不是**截断。 */
    const MiniFont bomb = MiniFontBuilder().withPointExplosion(70u, 1000u).build();
    XgFont bombFont = kSentinelFont;
    CHECK_EQ(XgFont_OpenMemory(bomb.bytes.data(), bomb.bytes.size(), &bombFont),
             static_cast<long long>(XG_OK));
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(64u * 1024u, &arena), static_cast<long long>(XG_OK));
    XgPath* path = nullptr;
    CHECK_EQ(XgFont_AskOutline(bombFont, bomb.explodeCompositeGlyph, arena, &path),
             static_cast<long long>(XG_TEXT_FONT_LIMIT));
    CHECK(path == nullptr);
    XgArena_Destroy(arena);
    CHECK_EQ(XgFont_Close(bombFont), static_cast<long long>(XG_OK));
}

XG_TEST(TextFontSource, AddSourceFailureLeavesDatabaseUnchanged) {
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));

    const MiniFont bad = MiniFontBuilder().withSfntVersion(0xDEADBEEFu).build();
    CHECK_EQ(XgFontDb_AddSource(db, bad.bytes.data(), bad.bytes.size()),
             static_cast<long long>(XG_TEXT_FONT_PARSE));

    /* 失败后库状态不变：族列举仍然是 0 条。 */
    XgHandle family[4] = {XG_HANDLE_NULL, XG_HANDLE_NULL, XG_HANDLE_NULL, XG_HANDLE_NULL};
    int32_t count = -1;
    CHECK_EQ(XgFontDb_AskFamily(db, "XGUI Mini", family, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 0);

    /* 路径来源不可用 ⇒ XG_UNSUPPORTED，且库状态不变。 */
    CHECK_EQ(XgFontDb_AddSourcePath(db, "some/font.ttf"), static_cast<long long>(XG_UNSUPPORTED));
    count = -1;
    CHECK_EQ(XgFontDb_AskFamily(db, "XGUI Mini", family, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 0);

    XgFontDb_Close(db);
}

XG_TEST(TextFontSource, CloseInvalidatesInjectedFont) {
    const MiniFont mini = MiniFontBuilder().build();
    XgFont font = kSentinelFont;
    CHECK_EQ(XgFont_OpenMemory(mini.bytes.data(), mini.bytes.size(), &font),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_OK));

    /* 关闭后访问 ⇒ 悬空（XG_STALE_HANDLE），重复关闭同样悬空。 */
    uint32_t glyphId = 0u;
    CHECK_EQ(XgFont_AskGlyphId(font, 'A', &glyphId), static_cast<long long>(XG_STALE_HANDLE));
    CHECK_EQ(XgFont_Close(font), static_cast<long long>(XG_STALE_HANDLE));
    CHECK_EQ(XgFont_Close(XG_HANDLE_NULL), static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(TextFontSource, SlotReuseAfterCloseYieldsUsableFont) {
    const MiniFont mini = MiniFontBuilder().build();
    /* 第一个字体：占用槽位 0。 */
    XgFont first = kSentinelFont;
    CHECK_EQ(XgFont_OpenMemory(mini.bytes.data(), mini.bytes.size(), &first),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgFont_Close(first), static_cast<long long>(XG_OK));

    /* 第二个字体：**复用**槽位 0 ⇒ 句柄必须仍然可用（不是"一出生就悬空"）。 */
    XgFont second = kSentinelFont;
    CHECK_EQ(XgFont_OpenMemory(mini.bytes.data(), mini.bytes.size(), &second),
             static_cast<long long>(XG_OK));
    CHECK_NE(second, kSentinelFont);
    uint32_t glyphId = 0u;
    CHECK_EQ(XgFont_AskGlyphId(second, 'A', &glyphId), static_cast<long long>(XG_OK));
    CHECK_EQ(glyphId, static_cast<long long>(kGlyphA));

    /* 旧句柄仍然是悬空的（世代号递增 ⇒ ABA 防护）。 */
    CHECK_EQ(XgFont_AskGlyphId(first, 'A', &glyphId), static_cast<long long>(XG_STALE_HANDLE));
    CHECK_EQ(XgFont_Close(second), static_cast<long long>(XG_OK));
}
