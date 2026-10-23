/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestTextPipeline.cpp
 *  模块:   tests（集成测试） / integration（L4 链路③ 文本→整形→断行→行盒）
 *  职责:   L3 文本层的跨阶段链路集成测试（编码校验 → 双向分析 → 断行 → 行盒）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **跨了哪几层**：L3 Text 内部的三个阶段——编码校验（`XgText_Validate`）
 *      → 双向分析（`XgBidi_Analyze`，UAX #9）→ 断行（`XgLineBreak_Split`，
 *      UAX #14 + 动态规划）→ 行盒（交给 L6 布局层的度量产物）。
 *      这三段是**串行**的：编码错了方向分析必错，方向错了断行必错。
 *      **断行的宽度由调用方提供**（`XgTextMeasureFn`）——这正是"断行模块不
 *      持有字体"的设计：它只管"在哪断、断成几行"，不管"多宽"。本文件用一
 *      个**合成度量**（每字节 10px）驱动它，于是断行结果可以**手算**：
 *      22 字节 × 10px = 220px，行宽上限 100 ⇒ 100 + 100 + 20 三行。
 *
 *      ⚠ **度量回调的返回约定**：返回 0 表示"这是一个合法的字符边界"（并把
 *        宽度写进 outWidth），非 0 表示"不是字符边界"。把约定搞反 ⇒ 全部
 *        候选断点被判非法 ⇒ 整段落成一行（宽度还是 0）。本文件的用例因此
 *        显式断言"行数 = 3、每行宽度 = 手算值"，约定搞反就会红。
 *
 *      ⚠ **字形级链路在本构建不可验**：无字体时 `XgFontDb_Match` 返回
 *        `XG_TEXT_NO_FONT`（MILD）⇒ 整形（`XgShaping_Shape`）与绘制字形批
 *        无法端到端验证。本文件覆盖到"行盒"为止，字形级部分见交付报告的
 *        "仍未验证的事项"。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、tests/integration/integrationharness
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（16 篇 §2 L4 集成测试层落地）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cstring>

#include "IntegrationHarness.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Text/BiDi.h"
#include "XGUI/Text/LineBreak.h"
#include "XGUI/Text/TextLayout.h"

namespace {

/// 合成度量：每个 UTF-8 字节 10px。
constexpr float kPerByteWidth = 10.0f;

/// 行宽上限（逻辑像素）。
constexpr int32_t kMaxWidth = 100;

/// 度量回调：**返回 0 表示"这是合法的字符边界"**，并把宽度写进 outWidth。
///
/// ⚠ 约定见文件头：返回非 0 会被断行器判为"不可在此断开" ⇒ 候选断点全被
///   否决 ⇒ 整段落成一行。
int32_t measureSynthetic(void* user, int32_t logicalBegin, int32_t logicalEnd, float* outWidth) {
    (void)user;
    if (outWidth == nullptr) {
        return 1;
    }
    *outWidth = static_cast<float>(logicalEnd - logicalBegin) * kPerByteWidth;
    return 0;
}

/// 混合方向样例："abc " + 阿拉伯文 + " def"（共 22 字节）。
constexpr const char* kMixedText = "abc \xD8\xA7\xD9\x84\xD8\xB9\xD8\xB1\xD8\xA8\xD9\x8A\xD8\xA9 def";
constexpr int32_t kMixedBytes = 22;

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、编码校验：链路的入口，错在这里后面全错
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationText, Utf8ValidationAcceptsWellFormedText) {
    int32_t errorOffset = -1;
    CHECK_EQ(XgText_Validate("abc", 3, &errorOffset), static_cast<long long>(XG_OK));
    CHECK_EQ(errorOffset, -1);

    /* 多字节序列（中文 3 字节 / emoji 4 字节）同样是合法 UTF-8。 */
    errorOffset = -1;
    const char* cjk = "\xE4\xB8\xAD\xE6\x96\x87";
    CHECK_EQ(XgText_Validate(cjk, 6, &errorOffset), static_cast<long long>(XG_OK));
    CHECK_EQ(errorOffset, -1);

    errorOffset = -1;
    const char* emoji = "\xF0\x9F\x98\x80";
    CHECK_EQ(XgText_Validate(emoji, 4, &errorOffset), static_cast<long long>(XG_OK));
    CHECK_EQ(errorOffset, -1);
}

XG_TEST(IntegrationText, Utf8ValidationRejectsTruncatedSequence) {
    int32_t errorOffset = -1;
    /* 截断的两字节序列 ⇒ 必须报编码错误并给出**字节偏移**。 */
    CHECK_EQ(XgText_Validate("\xC3", 1, &errorOffset),
             static_cast<long long>(XG_TEXT_ENCODING));
    CHECK_EQ(errorOffset, 0);

    /* 续接字节打头 ⇒ 同样非法。 */
    errorOffset = -1;
    CHECK_EQ(XgText_Validate("\x80\x80", 2, &errorOffset),
             static_cast<long long>(XG_TEXT_ENCODING));
    CHECK_EQ(errorOffset, 0);

    /* 空文本（0 字节）不是错误：它就是"没有内容"。 */
    int32_t ignored = 0;
    CHECK_EQ(XgText_Validate("", 0, &ignored), static_cast<long long>(XG_OK));
    /* 但空**指针**是参数错误。 */
    CHECK_EQ(XgText_Validate(nullptr, 3, &ignored), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgText_Validate("abc", 3, nullptr), static_cast<long long>(XG_BAD_PARAM));
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、双向分析：段落基方向 + 方向 run
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationText, BidiSplitsMixedDirectionIntoRuns) {
    XgBidiParams params;
    std::memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgBidiParams));
    params.explicitLevel = -1;   /* 由内容推断基方向 */

    XgBidiPara para;
    std::memset(&para, 0, sizeof(para));
    CHECK_EQ(XgBidi_Analyze(kMixedText, kMixedBytes, &params, &para, xguiint::arena()),
             static_cast<long long>(XG_OK));

    /* 首字符是拉丁字母 ⇒ 基方向为 LTR（层级 0）。 */
    CHECK_EQ(static_cast<long long>(para.paraLevel), 0);
    /* 三段：拉丁 / 阿拉伯 / 拉丁。 */
    CHECK_EQ(para.runCount, 3);

    CHECK_EQ(para.runs[0].logicalBegin, 0);
    CHECK_EQ(para.runs[0].logicalEnd, 4);
    CHECK_EQ(static_cast<long long>(para.runs[0].level), 0);

    CHECK_EQ(para.runs[1].logicalBegin, 4);
    CHECK_EQ(para.runs[1].logicalEnd, 18);
    CHECK_EQ(static_cast<long long>(para.runs[1].level), 1);

    CHECK_EQ(para.runs[2].logicalBegin, 18);
    CHECK_EQ(para.runs[2].logicalEnd, 22);
    CHECK_EQ(static_cast<long long>(para.runs[2].level), 0);

    /* run 的区间必须首尾相接、严格递增（覆盖整段输入）。 */
    CHECK_EQ(para.runs[0].logicalBegin, 0);
    CHECK_EQ(para.runs[para.runCount - 1].logicalEnd, kMixedBytes);
}

XG_TEST(IntegrationText, BidiRejectsInvalidUtf8) {
    XgBidiParams params;
    std::memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgBidiParams));
    params.explicitLevel = -1;

    XgBidiPara para;
    std::memset(&para, 0, sizeof(para));
    CHECK_EQ(XgBidi_Analyze("\xC3", 1, &params, &para, xguiint::arena()),
             static_cast<long long>(XG_TEXT_ENCODING));
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、断行 → 行盒：行数与每行宽度都必须与手算一致
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationText, LineBreakProducesHandCalculatedLineBoxes) {
    XgBidiParams params;
    std::memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgBidiParams));
    params.explicitLevel = -1;

    XgBidiPara para;
    std::memset(&para, 0, sizeof(para));
    CHECK_EQ(XgBidi_Analyze(kMixedText, kMixedBytes, &params, &para, xguiint::arena()),
             static_cast<long long>(XG_OK));

    XgLineBreakParams lbParams;
    std::memset(&lbParams, 0, sizeof(lbParams));
    lbParams.structSize = static_cast<int32_t>(sizeof(XgLineBreakParams));
    lbParams.maxWidth = kMaxWidth;
    lbParams.minWidth = 20;
    lbParams.measure = measureSynthetic;
    lbParams.direction = XG_TEXT_DIR_LTR;

    XgLineBox lines[8];
    std::memset(lines, 0, sizeof(lines));
    int32_t lineCount = 0;
    CHECK_EQ(XgLineBreak_Split(&para, &lbParams, xguiint::arena(), lines, 8, &lineCount),
             static_cast<long long>(XG_OK));

    /* 22 字节 × 10px = 220px；行宽 100 ⇒ 100 + 100 + 20 三行。 */
    CHECK_EQ(lineCount, 3);

    CHECK_EQ(lines[0].logicalBegin, 0);
    CHECK_EQ(lines[0].logicalEnd, 10);
    CHECK_NEAR(lines[0].width, 100.0, 1e-4);

    CHECK_EQ(lines[1].logicalBegin, 10);
    CHECK_EQ(lines[1].logicalEnd, 20);
    CHECK_NEAR(lines[1].width, 100.0, 1e-4);

    CHECK_EQ(lines[2].logicalBegin, 20);
    CHECK_EQ(lines[2].logicalEnd, 22);
    CHECK_NEAR(lines[2].width, 20.0, 1e-4);

    /* 行盒的纵向度量：**断行层不产出**（src/Text/LineBreak.cpp:358-361 把
     *   ascent / descent / leading / baseline 全部置 0，由上层 TextLayout 按
     *   "最大 ascent 对齐"填充）⇒ 这里断言**精确的 0**。
     *   ⚠ 原来的 `baseline == ascent` 是**恒真**关系（本层两者都是 0 ⇒ 0 == 0
     *   恒成立）——公共头里"baseline == ascent"说的是**上层最终行盒**的关系，
     *   不是本层的关系 ⇒ 不能拿它当判据。换成两条可证伪的断言：① 四个纵向
     *   量必须**恰好**是 0（引擎若在本层填了纵向量 ⇒ 契约变了，这条红）；
     *   ② 横向度量必须**非零**（证明这不是一个空行盒）。 */
    for (int32_t i = 0; i < lineCount; ++i) {
        CHECK(lines[i].ascent == 0.0f);
        CHECK(lines[i].descent == 0.0f);
        CHECK(lines[i].leading == 0.0f);
        CHECK(lines[i].baseline == 0.0f);
        CHECK(lines[i].width > 0.0f);
    }
    /* 相邻行的逻辑区间必须严格递增且首尾相接（覆盖整段输入）。 */
    CHECK_EQ(lines[0].logicalBegin, 0);
    CHECK_EQ(lines[lineCount - 1].logicalEnd, kMixedBytes);
    for (int32_t i = 1; i < lineCount; ++i) {
        CHECK(lines[i].logicalBegin >= lines[i - 1].logicalBegin);
        CHECK(lines[i].logicalEnd > lines[i - 1].logicalEnd);
    }
}

XG_TEST(IntegrationText, LineBreakReportsRequiredCountWhenCapacityIsShort) {
    XgBidiParams params;
    std::memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgBidiParams));
    params.explicitLevel = -1;

    XgBidiPara para;
    std::memset(&para, 0, sizeof(para));
    CHECK_EQ(XgBidi_Analyze(kMixedText, kMixedBytes, &params, &para, xguiint::arena()),
             static_cast<long long>(XG_OK));

    XgLineBreakParams lbParams;
    std::memset(&lbParams, 0, sizeof(lbParams));
    lbParams.structSize = static_cast<int32_t>(sizeof(XgLineBreakParams));
    lbParams.maxWidth = kMaxWidth;
    lbParams.minWidth = 20;
    lbParams.measure = measureSynthetic;
    lbParams.direction = XG_TEXT_DIR_LTR;

    /* 容量只有 1 行 ⇒ 必须报溢出并**写入需求行数**（两段式契约）。 */
    XgLineBox lines[1];
    std::memset(lines, 0, sizeof(lines));
    int32_t lineCount = 0;
    CHECK_EQ(XgLineBreak_Split(&para, &lbParams, xguiint::arena(), lines, 1, &lineCount),
             static_cast<long long>(XG_OVERFLOW));
    CHECK_EQ(lineCount, 3);

    /* 对照组：容量充足时成功。 */
    XgLineBox enough[8];
    std::memset(enough, 0, sizeof(enough));
    int32_t enoughCount = 0;
    CHECK_EQ(XgLineBreak_Split(&para, &lbParams, xguiint::arena(), enough, 8, &enoughCount),
             static_cast<long long>(XG_OK));
    CHECK_EQ(enoughCount, 3);
}

XG_TEST(IntegrationText, BreakStrengthIsReportedPerByte) {
    /* "中文 abc"：中(3B) 文(3B) 空格(1B) a b c */
    const char* text = "\xE4\xB8\xAD\xE6\x96\x87 abc";
    const int32_t bytes = 10;

    uint8_t strength[16];
    std::memset(strength, 0, sizeof(strength));
    CHECK_EQ(XgLineBreak_AskBreakStrength(text, bytes, strength),
             static_cast<long long>(XG_OK));

    /* 汉字之间可断（NORMAL），空格之后是弱断点（WEAK），词内不可断
     * （UAX #14 LB28：字母之间禁止断行 ⇒ FORBIDDEN）。 */
    CHECK_EQ(static_cast<long long>(strength[3]),
             static_cast<long long>(XG_BREAK_NORMAL));
    CHECK_EQ(static_cast<long long>(strength[7]),
             static_cast<long long>(XG_BREAK_WEAK));
    CHECK_EQ(static_cast<long long>(strength[8]),
             static_cast<long long>(XG_BREAK_FORBIDDEN));
    /* 多字节字符的各字节取同一强度值（"文" 占 3 个字节）。 */
    CHECK_EQ(static_cast<long long>(strength[4]),
             static_cast<long long>(XG_BREAK_NORMAL));
    CHECK_EQ(static_cast<long long>(strength[5]),
             static_cast<long long>(XG_BREAK_NORMAL));
    /* 位置 0 是段首 ⇒ 不可在此断开。 */
    CHECK_EQ(static_cast<long long>(strength[0]),
             static_cast<long long>(XG_BREAK_FORBIDDEN));

    /* 非法 UTF-8 ⇒ 编码错误（与方向分析同口径）。 */
    uint8_t bad[4];
    std::memset(bad, 0, sizeof(bad));
    CHECK_EQ(XgLineBreak_AskBreakStrength("\xC3", 1, bad),
             static_cast<long long>(XG_TEXT_ENCODING));
}
