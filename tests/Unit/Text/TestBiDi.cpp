/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestBiDi.cpp
 *  模块:   tests（单元测试） / text（双向文本）
 *  职责:   XgBidi_Analyze / XgBidi_AskMirror 的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **负例配同形正例**：非法 UTF-8 ⇒ XG_TEXT_ENCODING；同入口同形状的合法
 *      文本 ⇒ XG_OK 且方向 run **真的**不同（不是"没报错"）。
 *
 *      **覆盖范围的边界**：本层实现 UAX #9 的子集（无 X9/X10 括号对算法），
 *      故测试**不**断言含成对括号的 RTL 段落与完整 UBA 一致。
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

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Text/BiDi.h"

namespace {

/// 分析一段文本（自建 arena，自行释放）。
XgStatus analyze(const char* text, int32_t bytes, int32_t explicitLevel,
                 XgBidiPara* out, XgArena** outArena) {
    XgArena* arena = nullptr;
    const XgStatus created = XgArena_Create(0u, &arena);
    if (created != XG_OK) {
        return created;
    }
    XgBidiParams params;
    memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgBidiParams));
    params.explicitLevel = explicitLevel;
    params.baseDirection = 0u;
    const XgStatus status = XgBidi_Analyze(text, bytes, &params, out, arena);
    if (status != XG_OK) {
        XgArena_Destroy(arena);
        return status;
    }
    *outArena = arena;
    return XG_OK;
}

}  // namespace

XG_TEST(TextBiDi, AnalyzeLtrTextYieldsSingleLtrRun) {
    XgBidiPara para;
    XgArena* arena = nullptr;
    CHECK_EQ(analyze("hello", 5, -1, &para, &arena), static_cast<long long>(XG_OK));
    CHECK_EQ(para.paraLevel, 0);
    CHECK_EQ(para.runCount, 1);
    CHECK_EQ(para.runs[0].level, 0);
    CHECK_EQ(para.runs[0].logicalBegin, 0);
    CHECK_EQ(para.runs[0].logicalEnd, 5);
    XgArena_Destroy(arena);
}

XG_TEST(TextBiDi, AnalyzeRtlTextInfersRtlBaseLevel) {
    /* 希伯来文 "אבג"（U+05D0..U+05D2）⇒ 首个强字符为 R ⇒ 基方向 RTL。 */
    const char* rtl = "\xD7\x90\xD7\x91\xD7\x92";
    XgBidiPara para;
    XgArena* arena = nullptr;
    CHECK_EQ(analyze(rtl, 6, -1, &para, &arena), static_cast<long long>(XG_OK));
    CHECK_EQ(para.paraLevel, 1);
    CHECK_EQ(para.runCount, 1);
    CHECK_EQ(para.runs[0].level, 1);
    XgArena_Destroy(arena);
}

XG_TEST(TextBiDi, AnalyzeSplitsMixedDirectionIntoRuns) {
    /* "ab אבג cd"：西文 + 希伯来文 + 西文 ⇒ 至少三段方向 run。 */
    const char* mixed = "ab \xD7\x90\xD7\x91\xD7\x92 cd";
    const int32_t bytes = 11;
    XgBidiPara para;
    XgArena* arena = nullptr;
    CHECK_EQ(analyze(mixed, bytes, -1, &para, &arena), static_cast<long long>(XG_OK));
    CHECK(para.runCount >= 3);
    bool sawRtl = false;
    bool sawLtr = false;
    for (int32_t i = 0; i < para.runCount; ++i) {
        if ((para.runs[i].level & 1u) != 0u) {
            sawRtl = true;
        } else {
            sawLtr = true;
        }
        if (i > 0) {
            CHECK(para.runs[i].logicalBegin >= para.runs[i - 1].logicalEnd);
        }
    }
    CHECK(sawRtl);
    CHECK(sawLtr);
    XgArena_Destroy(arena);
}

XG_TEST(TextBiDi, AnalyzeRejectsInvalidUtf8WithOffset) {
    /* 0xC3 起始但缺少续字节 ⇒ 非法（截断序列）。 */
    const char bad[] = "ab\xC3";
    XgBidiPara para;
    XgArena* arena = nullptr;
    const XgStatus status = analyze(bad, 3, -1, &para, &arena);
    CHECK_EQ(status, static_cast<long long>(XG_TEXT_ENCODING));
    XgArena_Destroy(arena);
}

XG_TEST(TextBiDi, AnalyzeRejectsNullArguments) {
    XgBidiPara para;
    XgArena* arena = nullptr;
    XgBidiParams params;
    memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgBidiParams));
    params.explicitLevel = -1;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    CHECK_EQ(XgBidi_Analyze(nullptr, 3, &params, &para, arena),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgBidi_Analyze("abc", 3, nullptr, &para, arena),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgBidi_Analyze("abc", 3, &params, nullptr, arena),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgBidi_Analyze("abc", 3, &params, &para, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgBidi_Analyze("abc", 0, &params, &para, arena),
             static_cast<long long>(XG_BAD_PARAM));
    XgArena_Destroy(arena);
}

XG_TEST(TextBiDi, AnalyzeRejectsWrongStructSize) {
    XgBidiPara para;
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgBidiParams params;
    memset(&params, 0, sizeof(params));
    params.structSize = 4;  /* 错误的前向兼容守卫值 */
    params.explicitLevel = -1;
    CHECK_EQ(XgBidi_Analyze("abc", 3, &params, &para, arena),
             static_cast<long long>(XG_BAD_PARAM));
    XgArena_Destroy(arena);
}

XG_TEST(TextBiDi, AnalyzeExplicitLevelOverridesContent) {
    /* 内容是希伯来文，但显式基方向为 LTR ⇒ paraLevel 必须为 0。 */
    const char* rtl = "\xD7\x90\xD7\x91\xD7\x92";
    XgBidiPara para;
    XgArena* arena = nullptr;
    CHECK_EQ(analyze(rtl, 6, 0, &para, &arena), static_cast<long long>(XG_OK));
    CHECK_EQ(para.paraLevel, 0);
    XgArena_Destroy(arena);
}

XG_TEST(TextBiDi, AskMirrorMapsBracketsAndReportsMissing) {
    uint32_t mirrored = 0u;
    CHECK_EQ(XgBidi_AskMirror('(', &mirrored), static_cast<long long>(XG_OK));
    CHECK_EQ(mirrored, static_cast<long long>(')'));
    CHECK_EQ(XgBidi_AskMirror('[', &mirrored), static_cast<long long>(XG_OK));
    CHECK_EQ(mirrored, static_cast<long long>(']'));
    /* 无镜像映射 ⇒ XG_NOT_FOUND（按原字符渲染），不是"假镜像"。 */
    CHECK_EQ(XgBidi_AskMirror('A', &mirrored), static_cast<long long>(XG_NOT_FOUND));
    CHECK_EQ(XgBidi_AskMirror('A', nullptr), static_cast<long long>(XG_BAD_PARAM));
}
