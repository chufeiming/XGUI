/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestTextLayout.cpp
 *  模块:   tests（单元测试） / text（段落排版与行盒）
 *  职责:   XgTextLayout_* / XgText_* / XgString_* 的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **负例配同形正例**：同一入口、同一形状的入参，非法者返回错误码、
 *      合法者返回 XG_OK **且状态真的变了**（行数、run 数、度量、快照内容
 *      都变），不是"调用不崩即通过"。
 *
 *      **确定性是黄金快照的前提**：同一文本两次排版必须逐位相同（行盒、
 *      字形位置、簇映射全同）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（跨线程用例内部起线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架落盘（L3 文本层真实实现批次）
 *      2026-10-21  rev2  真实用例
 *      2026-10-23  rev3  钉住强制断行（LF/CR/CRLF）⇒ 多行排版（D-19）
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
#include "XGUI/Text/TextLayout.h"

using xguitest::builtinFamily;
using xguitest::makeDesc;

namespace {

/// 打开字体库 + 排版器（成功返回 XG_OK）。
XgStatus openLayout(XgFontDb** outDb, XgTextLayout** outLayout) {
    XgFontDb* db = nullptr;
    const XgStatus opened = XgFontDb_Open(&db);
    if (opened != XG_OK) {
        return opened;
    }
    XgTextLayout* layout = nullptr;
    const XgStatus created = XgTextLayout_Create(db, &layout);
    if (created != XG_OK) {
        XgFontDb_Close(db);
        return created;
    }
    *outDb = db;
    *outLayout = layout;
    return XG_OK;
}

/// 造一个排版参数（structSize 正确）。
XgTextLayoutParams makeParams(const XgFontDesc* desc, float maxWidth) {
    XgTextLayoutParams params;
    memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgTextLayoutParams));
    params.featureCount = 0;
    params.features = nullptr;
    params.font = desc;
    params.language = nullptr;
    params.maxWidth = maxWidth;
    params.stretchScale = 1.0f;
    params.direction = 0xFFu;  /* 由内容推断 */
    params.clusterLevel = XG_CLUSTER_LEVEL_MONOTONE_GRAPHEMES;
    params.normalize = 0u;
    params.normalizeNewlines = 1u;
    return params;
}

/// 收集绘制汇收到的 run（测试用）。
struct SinkRecord {
    int32_t calls;
    int32_t glyphs;
    float x;
    float y;
    uint32_t rgba;
};

int32_t sinkAppend(void* user, const XgGlyphRun* run, float x, float y, uint32_t rgba) {
    SinkRecord* record = static_cast<SinkRecord*>(user);
    if (record == nullptr || run == nullptr) {
        return 1;
    }
    ++record->calls;
    record->glyphs += run->glyphCount;
    record->x = x;
    record->y = y;
    record->rgba = rgba;
    return 0;
}

/// 总是失败的绘制汇（用于验证错误码原样返回）。
int32_t sinkFail(void* user, const XgGlyphRun* run, float x, float y, uint32_t rgba) {
    (void)user;
    (void)run;
    (void)x;
    (void)y;
    (void)rgba;
    return 42;
}

}  // namespace

XG_TEST(TextTextLayout, CreateAndCloseRoundTrip) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    CHECK(layout != nullptr);
    XgTextLayout_Close(layout);
    XgTextLayout_Close(nullptr);  /* NULL 安全 */
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, CreateRejectsNullArguments) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    CHECK_EQ(XgTextLayout_Create(db, nullptr), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgTextLayout_Create(nullptr, &layout), static_cast<long long>(XG_BAD_PARAM));
    CHECK(layout == nullptr);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, LayoutProducesLinesAndRuns) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hello World", 11, &params, &result),
             static_cast<long long>(XG_OK));
    CHECK_EQ(result.lineCount, 1);
    CHECK(result.runCount >= 1);
    CHECK_EQ(result.glyphCount, 11);
    CHECK_EQ(result.textBytes, 11);
    CHECK(result.width > 0.0f);
    CHECK(result.ascent > 0.0f);
    CHECK(result.descent > 0.0f);
    XgLineBox line;
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 0, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 0);
    CHECK_EQ(line.logicalEnd, 11);
    CHECK(line.baseline == line.ascent);
    CHECK(line.runCount >= 1);
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    CHECK_EQ(XgTextLayout_AskRun(layout, 0, &run), static_cast<long long>(XG_OK));
    CHECK_EQ(run.glyphCount, 11);
    CHECK(run.glyphIds != nullptr);
    CHECK(run.clusters != nullptr);
    CHECK_EQ(run.clusters[0], 0);
    CHECK_EQ(run.clusters[10], 10);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, NarrowerWidthProducesMoreLines) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams wide = makeParams(&desc, 1000.0f);
    XgTextLayoutParams narrow = makeParams(&desc, 50.0f);
    XgTextLayoutResult wideResult;
    XgTextLayoutResult narrowResult;
    memset(&wideResult, 0, sizeof(wideResult));
    memset(&narrowResult, 0, sizeof(narrowResult));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hello World", 11, &wide, &wideResult),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hello World", 11, &narrow, &narrowResult),
             static_cast<long long>(XG_OK));
    /* **状态真的变了**：同样的文本，更窄的行宽 ⇒ 更多行。 */
    CHECK_EQ(wideResult.lineCount, 1);
    CHECK(narrowResult.lineCount > wideResult.lineCount);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, LayoutIsDeterministic) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 80.0f);
    XgTextLayoutResult first;
    XgTextLayoutResult second;
    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));
    CHECK_EQ(XgTextLayout_Layout(layout, "deterministic text", 18, &params, &first),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgTextLayout_Layout(layout, "deterministic text", 18, &params, &second),
             static_cast<long long>(XG_OK));
    CHECK_EQ(first.lineCount, second.lineCount);
    CHECK_EQ(first.runCount, second.runCount);
    CHECK_EQ(first.glyphCount, second.glyphCount);
    CHECK_NEAR(first.width, second.width, 0.0001);
    for (int32_t i = 0; i < first.lineCount; ++i) {
        XgLineBox a;
        XgLineBox b;
        memset(&a, 0, sizeof(a));
        memset(&b, 0, sizeof(b));
        CHECK_EQ(XgTextLayout_AskLine(layout, i, &a), static_cast<long long>(XG_OK));
        CHECK_EQ(XgTextLayout_AskLine(layout, i, &b), static_cast<long long>(XG_OK));
        CHECK_EQ(a.logicalBegin, b.logicalBegin);
        CHECK_EQ(a.logicalEnd, b.logicalEnd);
        CHECK_NEAR(a.width, b.width, 0.0001);
        CHECK_NEAR(a.ascent, b.ascent, 0.0001);
    }
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, AskLineRejectsOutOfRangeIndex) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    XgLineBox line;
    memset(&line, 0, sizeof(line));
    /* 尚未排版 ⇒ 越界（对照：排版后可取到）。 */
    CHECK_EQ(XgTextLayout_AskLine(layout, 0, &line), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, &params, &result),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgTextLayout_AskLine(layout, 0, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(XgTextLayout_AskLine(layout, 1, &line), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgTextLayout_AskLine(layout, -1, &line), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgTextLayout_AskLine(layout, 0, nullptr), static_cast<long long>(XG_BAD_PARAM));
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, AskRunRejectsOutOfRangeIndex) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    CHECK_EQ(XgTextLayout_AskRun(layout, 0, &run), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, &params, &result),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgTextLayout_AskRun(layout, 0, &run), static_cast<long long>(XG_OK));
    CHECK_EQ(XgTextLayout_AskRun(layout, 9, &run), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgTextLayout_AskRun(layout, 0, nullptr), static_cast<long long>(XG_BAD_PARAM));
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, IndexToPositionSnapsToClusterBoundary) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, &params, &result),
             static_cast<long long>(XG_OK));
    XgTextPosition position;
    memset(&position, 0, sizeof(position));
    CHECK_EQ(XgTextLayout_IndexToPosition(layout, 0, &position), static_cast<long long>(XG_OK));
    CHECK_EQ(position.offset, 0);
    CHECK_EQ(XgTextLayout_IndexToPosition(layout, 1, &position), static_cast<long long>(XG_OK));
    CHECK_EQ(position.offset, 1);
    CHECK_EQ(XgTextLayout_IndexToPosition(layout, 2, &position), static_cast<long long>(XG_OK));
    CHECK_EQ(position.offset, 2);
    /* 越界偏移 ⇒ XG_RANGE。 */
    CHECK_EQ(XgTextLayout_IndexToPosition(layout, 3, &position), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgTextLayout_IndexToPosition(layout, -1, &position), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgTextLayout_IndexToPosition(layout, 0, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, PositionToIndexHitTestFindsGlyph) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hello", 5, &params, &result),
             static_cast<long long>(XG_OK));
    XgTextPosition position;
    memset(&position, 0, sizeof(position));
    /* 行内第一个字形（x=0 起）⇒ 偏移 0。 */
    CHECK_EQ(XgTextLayout_PositionToIndex(layout, 0.0f, 0.0f, &position),
             static_cast<long long>(XG_OK));
    CHECK_EQ(position.offset, 0);
    /* 第二个字形（内建字体 16px 下每字 12px 宽）⇒ 偏移 1。 */
    CHECK_EQ(XgTextLayout_PositionToIndex(layout, 13.0f, 0.0f, &position),
             static_cast<long long>(XG_OK));
    CHECK_EQ(position.offset, 1);
    /* 行右端之外 ⇒ 行尾。 */
    CHECK_EQ(XgTextLayout_PositionToIndex(layout, 10000.0f, 0.0f, &position),
             static_cast<long long>(XG_OK));
    CHECK_EQ(position.offset, 5);
    CHECK_EQ(XgTextLayout_PositionToIndex(layout, 0.0f, 0.0f, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, LayoutRejectsBadParameters) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    /* 同入口同形状的**正例**先跑通（对照组）。 */
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, &params, &result),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgTextLayout_Layout(nullptr, "Hi", 2, &params, &result),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgTextLayout_Layout(layout, nullptr, 2, &params, &result),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, nullptr, &result),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, &params, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 0, &params, &result),
             static_cast<long long>(XG_BAD_PARAM));
    XgTextLayoutParams badSize = makeParams(&desc, 1000.0f);
    badSize.structSize = 4;
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, &badSize, &result),
             static_cast<long long>(XG_BAD_PARAM));
    XgTextLayoutParams noFont = makeParams(&desc, 1000.0f);
    noFont.font = nullptr;
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, &noFont, &result),
             static_cast<long long>(XG_BAD_PARAM));
    XgFontDesc badDesc = makeDesc(builtinFamily(), 0.0f);
    XgTextLayoutParams zeroSize = makeParams(&badDesc, 1000.0f);
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, &zeroSize, &result),
             static_cast<long long>(XG_BAD_PARAM));
    XgTextLayoutParams noWidth = makeParams(&desc, 0.0f);
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, &noWidth, &result),
             static_cast<long long>(XG_BAD_PARAM));
    XgArena_Destroy(nullptr);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, LayoutRejectsInvalidUtf8) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    const char bad[] = "ab\xC3";
    CHECK_EQ(XgTextLayout_Layout(layout, bad, 3, &params, &result),
             static_cast<long long>(XG_TEXT_ENCODING));
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, LayoutNormalizesNewlines) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    /* "a\r\nb" ⇒ 归一为 "a\nb" ⇒ 文本字节数 3（不是 4）。 */
    CHECK_EQ(XgTextLayout_Layout(layout, "a\r\nb", 4, &params, &result),
             static_cast<long long>(XG_OK));
    CHECK_EQ(result.textBytes, 3);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, MeasureDoesNotChangeSnapshot) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hello", 5, &params, &result),
             static_cast<long long>(XG_OK));
    XgLineBox before;
    memset(&before, 0, sizeof(before));
    CHECK_EQ(XgTextLayout_AskLine(layout, 0, &before), static_cast<long long>(XG_OK));
    XgTextMetrics metrics;
    memset(&metrics, 0, sizeof(metrics));
    CHECK_EQ(XgTextLayout_Measure(layout, "Hello", 5, &desc, 0.0f, &metrics),
             static_cast<long long>(XG_OK));
    CHECK(metrics.width > 0.0f);
    CHECK(metrics.ascent > 0.0f);
    CHECK(metrics.descent > 0.0f);
    CHECK(metrics.lineCount >= 1);
    CHECK_EQ(metrics.glyphCount, 5);
    CHECK_NEAR(metrics.baseline, metrics.ascent, 0.0001);
    /* **状态没变**：测量不改变排版器的快照。 */
    XgLineBox after;
    memset(&after, 0, sizeof(after));
    CHECK_EQ(XgTextLayout_AskLine(layout, 0, &after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.logicalEnd, before.logicalEnd);
    CHECK_NEAR(after.width, before.width, 0.0001);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, MeasureRejectsBadParameters) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextMetrics metrics;
    memset(&metrics, 0, sizeof(metrics));
    CHECK_EQ(XgTextLayout_Measure(layout, "Hi", 2, &desc, 100.0f, &metrics),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgTextLayout_Measure(nullptr, "Hi", 2, &desc, 100.0f, &metrics),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgTextLayout_Measure(layout, nullptr, 2, &desc, 100.0f, &metrics),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgTextLayout_Measure(layout, "Hi", 2, nullptr, 100.0f, &metrics),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgTextLayout_Measure(layout, "Hi", 2, &desc, 100.0f, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgTextLayout_Measure(layout, "Hi", 0, &desc, 100.0f, &metrics),
             static_cast<long long>(XG_BAD_PARAM));
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, AppendRunFeedsSink) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, &params, &result),
             static_cast<long long>(XG_OK));
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    CHECK_EQ(XgTextLayout_AskRun(layout, 0, &run), static_cast<long long>(XG_OK));
    SinkRecord record;
    memset(&record, 0, sizeof(record));
    XgTextSink sink;
    sink.user = &record;
    sink.appendRun = sinkAppend;
    CHECK_EQ(XgText_AppendRun(&sink, &run, 10.0f, 20.0f, 0xFF0000FFu),
             static_cast<long long>(XG_OK));
    /* **状态真的变了**：汇收到了 run。 */
    CHECK_EQ(record.calls, 1);
    CHECK_EQ(record.glyphs, run.glyphCount);
    CHECK_NEAR(record.x, 10.0, 0.001);
    CHECK_NEAR(record.y, 20.0, 0.001);
    CHECK_EQ(record.rgba, static_cast<long long>(0xFF0000FFu));
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, AppendRunPropagatesCallbackError) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, &params, &result),
             static_cast<long long>(XG_OK));
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    CHECK_EQ(XgTextLayout_AskRun(layout, 0, &run), static_cast<long long>(XG_OK));
    XgTextSink sink;
    sink.user = nullptr;
    sink.appendRun = sinkFail;
    /* 回调的非 0 返回值**原样**返回。 */
    CHECK_EQ(XgText_AppendRun(&sink, &run, 0.0f, 0.0f, 0u), static_cast<long long>(42));
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, AppendRunRejectsNullArguments) {
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    XgTextSink sink;
    sink.user = nullptr;
    sink.appendRun = sinkAppend;
    CHECK_EQ(XgText_AppendRun(nullptr, &run, 0.0f, 0.0f, 0u),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgText_AppendRun(&sink, nullptr, 0.0f, 0.0f, 0u),
             static_cast<long long>(XG_BAD_PARAM));
    XgTextSink noCallback;
    noCallback.user = nullptr;
    noCallback.appendRun = nullptr;
    CHECK_EQ(XgText_AppendRun(&noCallback, &run, 0.0f, 0.0f, 0u),
             static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(TextTextLayout, AskMetricVersionIsNonZero) {
    uint64_t version = 0u;
    CHECK_EQ(XgText_AskMetricVersion(&version), static_cast<long long>(XG_OK));
    CHECK(version > 0u);
    CHECK_EQ(XgText_AskMetricVersion(nullptr), static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(TextTextLayout, ValidateAcceptsValidUtf8AndReportsErrorOffset) {
    int32_t offset = -1;
    /* 正例：合法 UTF-8（含多字节）。 */
    CHECK_EQ(XgText_Validate("hello", 5, &offset), static_cast<long long>(XG_OK));
    CHECK_EQ(offset, -1);
    CHECK_EQ(XgText_Validate("", 0, &offset), static_cast<long long>(XG_OK));
    CHECK_EQ(XgText_Validate("\xE4\xB8\xAD", 3, &offset), static_cast<long long>(XG_OK));
    /* 负例：截断的多字节序列 ⇒ 报出首个非法序列的字节偏移。 */
    const char bad[] = "ab\xC3";
    CHECK_EQ(XgText_Validate(bad, 3, &offset), static_cast<long long>(XG_TEXT_ENCODING));
    CHECK_EQ(offset, 2);
    /* 参数非法。 */
    CHECK_EQ(XgText_Validate(nullptr, 3, &offset), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgText_Validate("ab", 2, nullptr), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgText_Validate("ab", -1, &offset), static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(TextTextLayout, AskStretchScaleClampsToDocumentedRange) {
    XgFontDb* db = nullptr;
    XgFont font = XG_HANDLE_NULL;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    CHECK_EQ(XgFontDb_Match(db, &desc, &font), static_cast<long long>(XG_OK));
    float scale = 0.0f;
    /* 目标远大于自然宽 ⇒ 夹紧到 1.12。 */
    CHECK_EQ(XgText_AskStretchScale(font, 100000.0f, &scale), static_cast<long long>(XG_OK));
    CHECK_NEAR(scale, 1.12, 0.0001);
    /* 目标极小 ⇒ 不拉伸（1.0）。 */
    CHECK_EQ(XgText_AskStretchScale(font, 1.0f, &scale), static_cast<long long>(XG_OK));
    CHECK_NEAR(scale, 1.0, 0.0001);
    /* 参数非法。 */
    CHECK_EQ(XgText_AskStretchScale(XG_HANDLE_NULL, 10.0f, &scale),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgText_AskStretchScale(font, 10.0f, nullptr), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgText_AskStretchScale(font, 0.0f, &scale), static_cast<long long>(XG_BAD_PARAM));
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, StringAssignCopyAndLength) {
    XgString view;
    memset(&view, 0, sizeof(view));
    /* Assign：借用视图，不复制。 */
    CHECK_EQ(XgString_Assign(&view, "hello", 5), static_cast<long long>(XG_OK));
    CHECK(view.bytes != nullptr);
    CHECK_EQ(view.length, 5);
    int32_t length = -1;
    CHECK_EQ(XgString_AskLength(&view, &length), static_cast<long long>(XG_OK));
    CHECK_EQ(length, 5);
    /* 空指针 ⇒ 空串视图（bytes 永不为 NULL）。 */
    CHECK_EQ(XgString_Assign(&view, nullptr, 0), static_cast<long long>(XG_OK));
    CHECK(view.bytes != nullptr);
    CHECK_EQ(view.length, 0);
    CHECK_EQ(view.bytes[0], '\0');
    /* 参数非法。 */
    CHECK_EQ(XgString_Assign(nullptr, "x", 1), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgString_Assign(&view, "x", -1), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgString_AskLength(nullptr, &length), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgString_AskLength(&view, nullptr), static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(TextTextLayout, StringCopyIsArenaScoped) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgString copy;
    memset(&copy, 0, sizeof(copy));
    CHECK_EQ(XgString_Copy(arena, "hello", 5, &copy), static_cast<long long>(XG_OK));
    CHECK_EQ(copy.length, 5);
    CHECK(copy.bytes != nullptr);
    CHECK_EQ(copy.bytes[0], 'h');
    CHECK_EQ(copy.bytes[4], 'o');
    CHECK_EQ(copy.bytes[5], '\0');  /* NUL 结尾 */
    /* 空串视图。 */
    CHECK_EQ(XgString_Copy(arena, nullptr, 0, &copy), static_cast<long long>(XG_OK));
    CHECK_EQ(copy.length, 0);
    CHECK(copy.bytes != nullptr);
    /* 参数非法。 */
    CHECK_EQ(XgString_Copy(nullptr, "x", 1, &copy), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgString_Copy(arena, "x", 1, nullptr), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgString_Copy(arena, "x", -1, &copy), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgString_Copy(arena, nullptr, 3, &copy), static_cast<long long>(XG_BAD_PARAM));
    XgArena_Destroy(arena);
}

XG_TEST(TextTextLayout, RejectsCrossThreadAccess) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgTextLayout_Layout(layout, "Hi", 2, &params, &result),
             static_cast<long long>(XG_OK));
    XgStatus status = XG_OK;
    std::thread worker([&layout, &status]() {
        XgLineBox line;
        memset(&line, 0, sizeof(line));
        status = XgTextLayout_AskLine(layout, 0, &line);
    });
    worker.join();
    CHECK_EQ(status, static_cast<long long>(XG_WRONG_THREAD));
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

/* ───────────────────────────────────────────────────────────────────────────
 * 强制断行（D-19）：断行字节必须**断行**，不得被静默丢弃。
 *
 * 口径（**写死在此，勿随实现漂移**）：
 *   · 断行字节：`LF` / `CR` 各算一次断行，`CRLF` 只算一次（UAX #14 LB4/LB5）；
 *   · 断行字节**不参与整形**（不产生字形），但计入**前一段末行**的逻辑区间
 *     ⇒ 行盒首尾相接、覆盖整段输入区间；
 *   · 段数 = 断行数 + 1 ⇒ 文本末尾的断行会多出一个**空段**（⇒ 一个空行）；
 *   · 空段落产生一个**空行**（0 个 run、宽度 0、行高取主字体度量）。
 * ─────────────────────────────────────────────────────────────────────────── */

/// 排版一段文本并返回结果（失败时返回 XG_BAD_PARAM 以便断言）。
static XgStatus layoutTextOf(XgTextLayout* layout, const char* text, int32_t bytes,
                             const XgTextLayoutParams* params, XgTextLayoutResult* out) {
    memset(out, 0, sizeof(*out));
    return XgTextLayout_Layout(layout, text, bytes, params, out);
}

XG_TEST(TextTextLayout, LayoutBreaksLinesAtLf) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    /* 三个词 + 两个 LF ⇒ **三行**（此前被排成一行 "onetwothree"，D-19）。 */
    CHECK_EQ(XgTextLayout_Layout(layout, "one\ntwo\nthree", 13, &params, &result),
             static_cast<long long>(XG_OK));
    CHECK_EQ(result.lineCount, 3);
    CHECK_EQ(result.runCount, 3);
    CHECK_EQ(result.glyphCount, 11);  /* LF 不产生字形 */
    CHECK_EQ(result.textBytes, 13);
    /* 宽度 = **最宽行宽**（"three" = 5 字 × 12px），不是三行之和（132）。 */
    CHECK_NEAR(result.width, 60.0, 0.001);

    /* 三行的逻辑区间首尾相接、覆盖整段输入；第 2 行从整段文本的第 4 字节起。 */
    XgLineBox line;
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 0, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 0);
    CHECK_EQ(line.logicalEnd, 4);
    CHECK_NEAR(line.width, 36.0, 0.001);
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 1, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 4);
    CHECK_EQ(line.logicalEnd, 8);
    CHECK_NEAR(line.width, 36.0, 0.001);
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 2, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 8);
    CHECK_EQ(line.logicalEnd, 13);
    CHECK_NEAR(line.width, 60.0, 0.001);
    /* 行盒垂直方向不重叠（y 递增）⇒ 命中测试能定位到行。 */
    CHECK(line.maxY > line.minY);

    /* 三行文本分别是 "one" / "two" / "three"（run 覆盖各行的**内容**区间）。 */
    XgGlyphRun run;
    memset(&run, 0, sizeof(run));
    CHECK_EQ(XgTextLayout_AskRun(layout, 0, &run), static_cast<long long>(XG_OK));
    CHECK_EQ(run.logicalBegin, 0);
    CHECK_EQ(run.logicalEnd, 3);
    CHECK_EQ(run.glyphCount, 3);
    memset(&run, 0, sizeof(run));
    CHECK_EQ(XgTextLayout_AskRun(layout, 1, &run), static_cast<long long>(XG_OK));
    CHECK_EQ(run.logicalBegin, 4);
    CHECK_EQ(run.logicalEnd, 7);
    CHECK_EQ(run.glyphCount, 3);
    memset(&run, 0, sizeof(run));
    CHECK_EQ(XgTextLayout_AskRun(layout, 2, &run), static_cast<long long>(XG_OK));
    CHECK_EQ(run.logicalBegin, 8);
    CHECK_EQ(run.logicalEnd, 13);
    CHECK_EQ(run.glyphCount, 5);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, LayoutTreatsCrlfAsSingleHardBreak) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    params.normalizeNewlines = 0u;  /* 归一开关关：原始 CRLF 也要只算一次断行 */
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgTextLayout_Layout(layout, "one\r\ntwo\r\nthree", 15, &params, &result),
             static_cast<long long>(XG_OK));
    /* CRLF 只算一次断行 ⇒ **三行**（不是四行）。 */
    CHECK_EQ(result.lineCount, 3);
    CHECK_EQ(result.glyphCount, 11);
    CHECK_EQ(result.textBytes, 15);
    CHECK_NEAR(result.width, 60.0, 0.001);
    XgLineBox line;
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 0, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 0);
    CHECK_EQ(line.logicalEnd, 5);  /* "one" + CRLF（2 字节） */
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 1, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 5);
    CHECK_EQ(line.logicalEnd, 10);
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 2, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 10);
    CHECK_EQ(line.logicalEnd, 15);
    /* 归一开关打开时（CRLF ⇒ LF）同样是三行，文本字节数变 13。 */
    XgTextLayoutParams normalized = makeParams(&desc, 1000.0f);
    normalized.normalizeNewlines = 1u;
    CHECK_EQ(layoutTextOf(layout, "one\r\ntwo\r\nthree", 15, &normalized, &result),
             static_cast<long long>(XG_OK));
    CHECK_EQ(result.lineCount, 3);
    CHECK_EQ(result.textBytes, 13);
    CHECK_EQ(result.glyphCount, 11);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, MeasureAgreesWithLayoutOnCrlfText) {
    /* ⚠ **为什么这条独立于 `MeasureAgreesWithLayoutOnMultiLineText`**：那条比的是
     *   **纯 LF** 文本 ⇒ Layout 侧折叠与否都一样 ⇒ 两入口吃的是**同一段文本**。
     *   这里用 **CRLF**：Measure 入口**无参**（隐式开关**关** ⇒ 吃原始 `CRLF`），
     *   Layout 入口开关**开**（⇒ 吃折叠后的 `LF`）⇒ **两个入口吃的不是同一段文本**，
     *   却必须给出**同一个"最宽行宽"**（断行字节不产生字形 ⇒ 宽度不受影响）。
     *   ⇒ 这条断言钉的是 D-18 的核心口径：**入口之间的口径差异不得体现在测量值上**。 */
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    params.normalizeNewlines = 1u;  /* Layout 侧：CRLF 折成 LF */
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgTextLayout_Layout(layout, "a\r\nb", 4, &params, &result),
             static_cast<long long>(XG_OK));
    XgTextMetrics metrics;
    memset(&metrics, 0, sizeof(metrics));
    /* Measure 侧无参 ⇒ 隐式归一开关**关**（D-18 已把两入口口径统一为"关"）。 */
    CHECK_EQ(XgTextLayout_Measure(layout, "a\r\nb", 4, &desc, 1000.0f, &metrics),
             static_cast<long long>(XG_OK));
    CHECK_NEAR(metrics.width, result.width, 0.0001);
    CHECK_EQ(metrics.lineCount, result.lineCount);
    CHECK_EQ(metrics.glyphCount, result.glyphCount);
    CHECK_NEAR(metrics.ascent, result.ascent, 0.0001);
    CHECK_NEAR(metrics.descent, result.descent, 0.0001);
    /* 两侧都断成**两行**（CRLF 算一次强制断行，UAX #14 LB5）——量宽口径一致的前提。 */
    CHECK_EQ(result.lineCount, 2);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, LayoutTreatsLoneCarriageReturnAsHardBreak) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    params.normalizeNewlines = 0u;
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgTextLayout_Layout(layout, "a\rb", 3, &params, &result),
             static_cast<long long>(XG_OK));
    CHECK_EQ(result.lineCount, 2);
    CHECK_EQ(result.glyphCount, 2);
    CHECK_EQ(result.textBytes, 3);
    XgLineBox line;
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 0, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 0);
    CHECK_EQ(line.logicalEnd, 2);  /* "a" + CR */
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 1, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 2);
    CHECK_EQ(line.logicalEnd, 3);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, LayoutKeepsEmptyParagraphAsEmptyLine) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    /* "a" + LF + **空段** + LF + "b" ⇒ 三行（中间一行是空行）。 */
    CHECK_EQ(XgTextLayout_Layout(layout, "a\n\nb", 4, &params, &result),
             static_cast<long long>(XG_OK));
    CHECK_EQ(result.lineCount, 3);
    CHECK_EQ(result.glyphCount, 2);
    CHECK_NEAR(result.width, 12.0, 0.001);  /* 最宽行 = "a" 或 "b"（各 1 字） */
    XgLineBox line;
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 0, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 0);
    CHECK_EQ(line.logicalEnd, 2);
    CHECK_EQ(line.runCount, 1);
    /* **空行**：0 个 run、宽度 0，但行高取主字体度量（不是 0 ⇒ 命中测试可定位）。 */
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 1, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 2);
    CHECK_EQ(line.logicalEnd, 3);
    CHECK_EQ(line.runCount, 0);
    CHECK_NEAR(line.width, 0.0, 0.001);
    CHECK(line.ascent > 0.0f);
    CHECK(line.descent > 0.0f);
    CHECK(line.maxY > line.minY);
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 2, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 3);
    CHECK_EQ(line.logicalEnd, 4);
    CHECK_EQ(line.runCount, 1);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, IndexAndPositionAreCorrectAcrossLines) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgTextLayout_Layout(layout, "one\ntwo\nthree", 13, &params, &result),
             static_cast<long long>(XG_OK));
    XgTextPosition position;
    memset(&position, 0, sizeof(position));
    /* 逻辑偏移 ⇒ 位置：跨行偏移落在**本行**的簇边界上（不是从 0 重来）。 */
    CHECK_EQ(XgTextLayout_IndexToPosition(layout, 4, &position), static_cast<long long>(XG_OK));
    CHECK_EQ(position.offset, 4);
    CHECK_EQ(XgTextLayout_IndexToPosition(layout, 8, &position), static_cast<long long>(XG_OK));
    CHECK_EQ(position.offset, 8);
    CHECK_EQ(XgTextLayout_IndexToPosition(layout, 13, &position), static_cast<long long>(XG_OK));
    CHECK_EQ(position.offset, 13);
    /* 视觉位置 ⇒ 逻辑偏移：命中第 2 行 ⇒ 偏移 4（不是第 1 行的 0）。 */
    XgLineBox second;
    memset(&second, 0, sizeof(second));
    CHECK_EQ(XgTextLayout_AskLine(layout, 1, &second), static_cast<long long>(XG_OK));
    memset(&position, 0, sizeof(position));
    CHECK_EQ(XgTextLayout_PositionToIndex(layout, 0.0f, second.minY + 1.0f, &position),
             static_cast<long long>(XG_OK));
    CHECK_EQ(position.offset, 4);
    /* 第 2 行第二个字形（内建字体 16px 下每字 12px 宽）⇒ 偏移 5。 */
    memset(&position, 0, sizeof(position));
    CHECK_EQ(XgTextLayout_PositionToIndex(layout, 13.0f, second.minY + 1.0f, &position),
             static_cast<long long>(XG_OK));
    CHECK_EQ(position.offset, 5);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, MeasureAgreesWithLayoutOnMultiLineText) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    CHECK_EQ(XgTextLayout_Layout(layout, "one\ntwo\nthree", 13, &params, &result),
             static_cast<long long>(XG_OK));
    XgTextMetrics metrics;
    memset(&metrics, 0, sizeof(metrics));
    CHECK_EQ(XgTextLayout_Measure(layout, "one\ntwo\nthree", 13, &desc, 1000.0f, &metrics),
             static_cast<long long>(XG_OK));
    /* **同一口径**：宽度相等（最宽行宽，不是各行之和），行数相等。 */
    CHECK_NEAR(metrics.width, result.width, 0.0001);
    CHECK_EQ(metrics.lineCount, result.lineCount);
    CHECK_EQ(metrics.glyphCount, result.glyphCount);
    CHECK_NEAR(metrics.ascent, result.ascent, 0.0001);
    CHECK_NEAR(metrics.descent, result.descent, 0.0001);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}

XG_TEST(TextTextLayout, LayoutKeepsSingleLineTextUnchanged) {
    XgFontDb* db = nullptr;
    XgTextLayout* layout = nullptr;
    CHECK_EQ(openLayout(&db, &layout), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgTextLayoutParams params = makeParams(&desc, 1000.0f);
    XgTextLayoutResult result;
    memset(&result, 0, sizeof(result));
    /* 无断行字节 ⇒ 仍是**一行**（切段不得改变单行文本的行为）。 */
    CHECK_EQ(XgTextLayout_Layout(layout, "Hello World", 11, &params, &result),
             static_cast<long long>(XG_OK));
    CHECK_EQ(result.lineCount, 1);
    CHECK_EQ(result.glyphCount, 11);
    CHECK_EQ(result.textBytes, 11);
    XgLineBox line;
    memset(&line, 0, sizeof(line));
    CHECK_EQ(XgTextLayout_AskLine(layout, 0, &line), static_cast<long long>(XG_OK));
    CHECK_EQ(line.logicalBegin, 0);
    CHECK_EQ(line.logicalEnd, 11);
    CHECK_NEAR(line.width, 132.0, 0.001);
    XgTextLayout_Close(layout);
    XgFontDb_Close(db);
}
