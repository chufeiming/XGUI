/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestLineBreak.cpp
 *  模块:   tests（单元测试） / text（断行）
 *  职责:   XgLineBreak_Split / XgLineBreak_AskBreakStrength 的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **度量回调决定候选断点**：断行模块没有原文，靠回调的成败判定"这是
 *      不是字符边界"⇒ 夹具的回调必须真的校验边界（见 TextFixtures.h）。
 *
 *      **负例配同形正例**：非法 UTF-8 ⇒ XG_TEXT_ENCODING；同入口同形状的
 *      合法文本 ⇒ XG_OK 且**行数/行宽真的变了**（不是"没报错"）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架落盘（L3 文本层真实实现批次）
 *      2026-10-21  rev2  真实用例
 *      2026-10-23  rev3  钉住硬换行的强断点强度（D-19）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include "TextFixtures.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Text/BiDi.h"
#include "XGUI/Text/LineBreak.h"

using xguitest::MeasureCtx;
using xguitest::measureFn;

namespace {

/// 造一个单 run 的方向分析结果（调用方持有 runs 的生命周期）。
XgBidiPara makePara(XgBidiRun* run, int32_t bytes) {
    run->logicalBegin = 0;
    run->logicalEnd = bytes;
    run->level = 0u;
    XgBidiPara para;
    para.paraLevel = 0u;
    para.runCount = 1;
    para.runs = run;
    return para;
}

}  // namespace

XG_TEST(TextLineBreak, AskBreakStrengthMarksSpaceAsWeak) {
    const char* text = "ab cd";
    uint8_t strength[5];
    memset(strength, 0, sizeof(strength));
    CHECK_EQ(XgLineBreak_AskBreakStrength(text, 5, strength),
             static_cast<long long>(XG_OK));
    /* 词内不断 */
    CHECK_EQ(strength[1], static_cast<long long>(XG_BREAK_FORBIDDEN));
    /* 空格之后 ⇒ 弱断点 */
    CHECK_EQ(strength[3], static_cast<long long>(XG_BREAK_WEAK));
    /* 空格之前 ⇒ 不断（空格不与前文分离） */
    CHECK_EQ(strength[2], static_cast<long long>(XG_BREAK_FORBIDDEN));
}

XG_TEST(TextLineBreak, AskBreakStrengthMarksIdeographicBreak) {
    /* 汉字之间可断（NORMAL）；汉字与拉丁之间也可断。 */
    const char* text = "\xE4\xB8\xAD\xE6\x96\x87";
    uint8_t strength[6];
    memset(strength, 0, sizeof(strength));
    CHECK_EQ(XgLineBreak_AskBreakStrength(text, 6, strength),
             static_cast<long long>(XG_OK));
    CHECK_EQ(strength[3], static_cast<long long>(XG_BREAK_NORMAL));
}

XG_TEST(TextLineBreak, AskBreakStrengthRejectsInvalidUtf8AndBadParams) {
    const char bad[] = "ab\xC3";
    uint8_t strength[3];
    CHECK_EQ(XgLineBreak_AskBreakStrength(bad, 3, strength),
             static_cast<long long>(XG_TEXT_ENCODING));
    CHECK_EQ(XgLineBreak_AskBreakStrength(nullptr, 3, strength),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgLineBreak_AskBreakStrength("abc", 3, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgLineBreak_AskBreakStrength("abc", 0, strength),
             static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(TextLineBreak, AskBreakStrengthMarksHardBreakAsStrong) {
    /* 硬换行（UAX #14 LB4/LB5）⇒ **强断点**（公共头 `XG_BREAK_STRONG` 的既有
     * 语义；上层按它把输入切成段落）。 */
    const char* lf = "a\nb";
    uint8_t strength[3];
    memset(strength, 0, sizeof(strength));
    CHECK_EQ(XgLineBreak_AskBreakStrength(lf, 3, strength), static_cast<long long>(XG_OK));
    CHECK_EQ(strength[1], static_cast<long long>(XG_BREAK_STRONG));  /* LF 所在字节 */
    CHECK_EQ(strength[2], static_cast<long long>(XG_BREAK_STRONG));  /* LF 之后 */
    /* 裸 CR 同样是强断点。 */
    const char* cr = "a\rb";
    memset(strength, 0, sizeof(strength));
    CHECK_EQ(XgLineBreak_AskBreakStrength(cr, 3, strength), static_cast<long long>(XG_OK));
    CHECK_EQ(strength[1], static_cast<long long>(XG_BREAK_STRONG));
    /* CRLF 是**一个**断行序列：CR、LF 两处都是强断点。 */
    const char* crlf = "a\r\nb";
    uint8_t crlfStrength[4];
    memset(crlfStrength, 0, sizeof(crlfStrength));
    CHECK_EQ(XgLineBreak_AskBreakStrength(crlf, 4, crlfStrength),
             static_cast<long long>(XG_OK));
    CHECK_EQ(crlfStrength[1], static_cast<long long>(XG_BREAK_STRONG));
    CHECK_EQ(crlfStrength[2], static_cast<long long>(XG_BREAK_STRONG));
    CHECK_EQ(crlfStrength[3], static_cast<long long>(XG_BREAK_STRONG));
}

XG_TEST(TextLineBreak, SplitBreaksAtWordBoundary) {
    const char* text = "ab cd ef gh";
    XgBidiRun run;
    const XgBidiPara para = makePara(&run, 11);
    MeasureCtx ctx;
    ctx.text = text;
    ctx.bytes = 11;
    ctx.perChar = 10.0f;

    XgLineBreakParams params;
    memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgLineBreakParams));
    params.maxWidth = 50;  /* 每行 5 字节 ⇒ "ab cd" 正好一行 */
    params.minWidth = 0;
    params.measure = measureFn;
    params.measureUser = &ctx;
    params.direction = XG_TEXT_DIR_LTR;

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgLineBox lines[8];
    memset(lines, 0, sizeof(lines));
    int32_t count = -1;
    CHECK_EQ(XgLineBreak_Split(&para, &params, arena, lines, 8, &count),
             static_cast<long long>(XG_OK));
    CHECK(count >= 2);  /* 11 字节 / 每行 5 字节 ⇒ 至少两行（结果确实变了） */
    CHECK_EQ(lines[0].logicalBegin, 0);
    CHECK_EQ(lines[count - 1].logicalEnd, 11);
    /* 相邻行首尾相接、无缝覆盖输入区间。 */
    for (int32_t i = 1; i < count; ++i) {
        CHECK_EQ(lines[i].logicalBegin, lines[i - 1].logicalEnd);
        CHECK(lines[i].logicalBegin > lines[i - 1].logicalBegin);
    }
    /* 断点必须落在字符边界上（回调拒绝非边界）。 */
    for (int32_t i = 0; i < count; ++i) {
        CHECK(xguitest::isCharBoundary(text, 11, lines[i].logicalBegin));
        CHECK(xguitest::isCharBoundary(text, 11, lines[i].logicalEnd));
    }
    XgArena_Destroy(arena);
}

XG_TEST(TextLineBreak, SplitHonoursWidthChange) {
    /* 同样的文本，更窄的行宽 ⇒ 行数变多（**结果确实变了**）。 */
    const char* text = "ab cd ef gh";
    XgBidiRun run;
    const XgBidiPara para = makePara(&run, 11);
    MeasureCtx ctx;
    ctx.text = text;
    ctx.bytes = 11;
    ctx.perChar = 10.0f;

    XgLineBreakParams params;
    memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgLineBreakParams));
    params.measure = measureFn;
    params.measureUser = &ctx;
    params.direction = XG_TEXT_DIR_LTR;

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgLineBox wide[8];
    XgLineBox narrow[8];
    memset(wide, 0, sizeof(wide));
    memset(narrow, 0, sizeof(narrow));
    int32_t wideCount = -1;
    int32_t narrowCount = -1;
    params.maxWidth = 100;
    CHECK_EQ(XgLineBreak_Split(&para, &params, arena, wide, 8, &wideCount),
             static_cast<long long>(XG_OK));
    params.maxWidth = 30;
    CHECK_EQ(XgLineBreak_Split(&para, &params, arena, narrow, 8, &narrowCount),
             static_cast<long long>(XG_OK));
    CHECK(narrowCount > wideCount);
    XgArena_Destroy(arena);
}

XG_TEST(TextLineBreak, SplitReportsOverflowWhenCapacityTooSmall) {
    const char* text = "ab cd ef gh";
    XgBidiRun run;
    const XgBidiPara para = makePara(&run, 11);
    MeasureCtx ctx;
    ctx.text = text;
    ctx.bytes = 11;
    ctx.perChar = 10.0f;

    XgLineBreakParams params;
    memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgLineBreakParams));
    params.maxWidth = 30;
    params.measure = measureFn;
    params.measureUser = &ctx;
    params.direction = XG_TEXT_DIR_LTR;

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgLineBox lines[1];
    int32_t count = -1;
    /* 容量不足 ⇒ XG_OVERFLOW 且写入需求数（两段式契约）。 */
    CHECK_EQ(XgLineBreak_Split(&para, &params, arena, lines, 1, &count),
             static_cast<long long>(XG_OVERFLOW));
    CHECK(count >= 2);
    XgArena_Destroy(arena);
}

XG_TEST(TextLineBreak, SplitRejectsBadParameters) {
    XgBidiRun run;
    const XgBidiPara para = makePara(&run, 3);
    XgLineBreakParams params;
    memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgLineBreakParams));
    params.maxWidth = 100;
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgLineBox lines[2];
    int32_t count = -1;
    CHECK_EQ(XgLineBreak_Split(nullptr, &params, arena, lines, 2, &count),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgLineBreak_Split(&para, nullptr, arena, lines, 2, &count),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgLineBreak_Split(&para, &params, nullptr, lines, 2, &count),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgLineBreak_Split(&para, &params, arena, nullptr, 2, &count),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgLineBreak_Split(&para, &params, arena, lines, 2, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    /* 缺度量回调 */
    params.measure = nullptr;
    CHECK_EQ(XgLineBreak_Split(&para, &params, arena, lines, 2, &count),
             static_cast<long long>(XG_BAD_PARAM));
    /* 结构体大小不符 */
    params.measure = measureFn;
    params.structSize = 7;
    CHECK_EQ(XgLineBreak_Split(&para, &params, arena, lines, 2, &count),
             static_cast<long long>(XG_BAD_PARAM));
    XgArena_Destroy(arena);
}
