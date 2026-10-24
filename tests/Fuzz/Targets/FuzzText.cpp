/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzText.cpp
 *  模块:   tests（模糊测试） / targets（文本整形器靶子）
 *  职责:   文本整形器的模糊靶子：种子·变异·不变量判定·合成对照
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **种子**：UTF-8 文本（`Seeds/text/ 下的 .txt`），含 ASCII、CJK、组合记号、
 *      表情符号与换行。合法种子 ⇒ 变异后既有"仍合法"也有"变非法"的样本。
 *
 *      **变异**：字节级 ＋ **十进制数字 +1**（ASCII 文本里的数字多，改数字
 *      不会破坏 UTF-8 结构 ⇒ 大量样本仍是合法 UTF-8 ⇒ 整形路径被走到）。
 *      **不变量（可观测）**：
 *        T1 状态码必须在公共面登记过；
 *        T2 `XgText_Validate` 判定合法 ⇒ 错误偏移必须是 -1（无错误位置）；
 *        T3 判定非法 ⇒ 错误偏移必须落在 [0, length)（可定位）；
 *        T4 **错误偏移必须是"首个非法字节"**：本靶子带一份**独立的参照
 *           UTF-8 校验器**（不依赖引擎实现）⇒ 引擎报的偏移必须与参照器
 *           算出的首个非法位置**逐字节相等**（这是"失败可定位"的最强形式）；
 *        T5 引擎判合法 ⇒ 参照器也必须判合法（两侧不得有分歧）；
 *        T6 排版成功 ⇒ 行数 ≥ 1、字形数 ≥ 0、run 数 ≥ 0；
 *        T7 排版成功 ⇒ **行盒的 logicalBegin 严格递增**，且首尾覆盖输入
 *           区间（文本层的公开不变量，见 LineBreak.h）；
 *        T8 排版成功 ⇒ 归一化后的字节数 ≤ 输入字节数（归一化只缩不涨）。
 *      **字体解析靶子缺席**（重要）：`include/XGUI/Text/` 下**没有**字体的
 *      装载/解析公共入口 ⇒ "字体解析器"这一靶子**无法用公共 API 覆盖**，
 *      本靶子只覆盖**文本整形与 UTF-8 校验**这条公共链路（详见 README）。
 *
 *      **环境口径**：本机容器**无系统字体** ⇒ 排版只有**内建字体**可用 ⇒
 *      非拉丁字符（如 CJK）会得到 `XG_TEXT_NO_FONT`（回退链耗尽）⇒ 这是
 *      合法判定，不是缺陷；行盒类不变量只在排版成功时生效。
 *------------------------------------------------------------------------------
 *  依赖:   Targets/FuzzTarget.h、xgui（公共头）
 *  导出:   TextTarget()
 *  不变量: 见上（T1–T8）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *      2026-10-24  rev2  加**回归语料钉子**＋**跨机器口径**（期望码集合 ＋
 *                      字体探测）：`textLayoutOnce`（与 `textRun` 共用同一排版
 *                      口径）＋ `probeFontCovers`（与排版管线同一条路）＋
 *                      `textCorpusCheck`（按字体可用性**收窄**期望码集合）＋
 *                      `textCjkScenario`（注入位图字体 ⇒ **"有字体"情形可复现**）。
 *============================================================================*/
#include "Targets/FuzzTarget.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "Common/FuzzCorpus.h"
#include "Text/Internal/FontStore.h"
#include "XGUI/Text/Font.h"
#include "XGUI/Text/LineBreak.h"
#include "XGUI/Text/TextLayout.h"

namespace fuzz {
namespace {

/// 排版结果的观测上限（行数上限是 4096；这里只观测前若干行）。
constexpr int32_t kMaxObservedLines = 64;

/// 文本靶子的观测（引擎读回的事实）。
struct TextObservation {
    XgStatus validateStatus = XG_OK;      ///< UTF-8 校验返回码
    int32_t  errorOffset = -1;            ///< 引擎报的非法字节偏移
    int32_t  referenceOffset = -1;        ///< 参照器算出的首个非法字节偏移
    bool     referenceValid = true;       ///< 参照器的判定（合法 = true）
    XgStatus layoutStatus = XG_OK;        ///< 排版返回码
    int32_t  lineCount = 0;               ///< 排版行数
    int32_t  runCount = 0;                ///< 字形 run 数
    int32_t  glyphCount = 0;              ///< 字形总数
    int32_t  textBytes = 0;               ///< 归一化后的字节数
    int32_t  inputBytes = 0;              ///< 输入字节数
    float    layoutWidth = 0.0f;           ///< 排版结果的最宽行宽度
    bool     lineOrderOk = true;          ///< 行盒 logicalBegin 是否严格递增
    bool     lineCoverageOk = true;       ///< 行盒是否首尾覆盖输入区间
};

/// 填违规记录。
void report(Violation* v, const char* code, const char* note, int64_t detail) {
    if (v == nullptr) {
        return;
    }
    v->hit = true;
    (void)std::snprintf(v->code, sizeof(v->code), "%s", code);
    (void)std::snprintf(v->note, sizeof(v->note), "%s", note);
    v->detail = detail;
}

/// **独立的参照 UTF-8 校验器**（不依赖引擎实现 ⇒ 可当"第三方裁判"）。
///
/// @param[in]  data     字节。
/// @param[in]  size     字节数。
/// @param[out] outFirst 首个非法字节偏移（合法时为 -1）。
/// @return true 表示文本是合法 UTF-8。
///
/// @note 判定口径与 Unicode 的一致性要求对齐：拒绝过长编码（C0/C1）、
///       拒绝代理区（ED A0..BF）、拒绝 > U+10FFFF（F4 90..）、拒绝落单续字节。
bool referenceValidateUtf8(const uint8_t* data, size_t size, int32_t* outFirst) {
    if (outFirst != nullptr) {
        *outFirst = -1;
    }
    size_t i = 0u;
    while (i < size) {
        const uint8_t b0 = data[i];
        size_t need = 0u;
        uint32_t cp = 0u;
        uint8_t lo = 0x80u;
        uint8_t hi = 0xBFu;
        if (b0 <= 0x7Fu) {
            ++i;
            continue;
        }
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            need = 1u;
            cp = static_cast<uint32_t>(b0 & 0x1Fu);
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            need = 2u;
            cp = static_cast<uint32_t>(b0 & 0x0Fu);
            if (b0 == 0xE0u) {
                lo = 0xA0u;
            } else if (b0 == 0xEDu) {
                hi = 0x9Fu;
            }
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            need = 3u;
            cp = static_cast<uint32_t>(b0 & 0x07u);
            if (b0 == 0xF0u) {
                lo = 0x90u;
            } else if (b0 == 0xF4u) {
                hi = 0x8Fu;
            }
        } else {
            if (outFirst != nullptr) {
                *outFirst = static_cast<int32_t>(i);
            }
            return false;
        }
        for (size_t k = 1u; k <= need; ++k) {
            if (i + k >= size) {
                if (outFirst != nullptr) {
                    *outFirst = static_cast<int32_t>(i);
                }
                return false;  /* 截断的多字节序列 */
            }
            const uint8_t bk = data[i + k];
            const uint8_t klo = (k == 1u) ? lo : 0x80u;
            const uint8_t khi = (k == 1u) ? hi : 0xBFu;
            if (bk < klo || bk > khi) {
                if (outFirst != nullptr) {
                    *outFirst = static_cast<int32_t>(i);
                }
                return false;
            }
            cp = (cp << 6) | static_cast<uint32_t>(bk & 0x3Fu);
        }
        if (cp > 0x10FFFFu) {
            if (outFirst != nullptr) {
                *outFirst = static_cast<int32_t>(i);
            }
            return false;
        }
        i += need + 1u;
    }
    return true;
}

/// 判定：文本整形的不变量（**纯函数** ⇒ 可被伪造观测证伪）。
bool textCheck(const TextObservation& o, Violation* v) {
    if (!IsKnownStatus(o.validateStatus)) {
        report(v, "TEXT_UNKNOWN_VALIDATE_STATUS", "UTF-8 校验返回了未登记的状态码",
               static_cast<int64_t>(o.validateStatus));
        return false;
    }
    if (o.validateStatus == XG_OK) {
        if (o.errorOffset != -1) {
            report(v, "TEXT_OFFSET_ON_VALID", "文本合法却报了错误偏移",
                   static_cast<int64_t>(o.errorOffset));
            return false;
        }
        if (!o.referenceValid) {
            report(v, "TEXT_ENGINE_REFERENCE_DISAGREE", "引擎判合法但参照器判非法（两侧有分歧）",
                   static_cast<int64_t>(o.referenceOffset));
            return false;
        }
    } else if (o.validateStatus == XG_TEXT_ENCODING) {
        if (o.errorOffset < 0 || o.errorOffset >= o.inputBytes) {
            report(v, "TEXT_OFFSET_OUT_OF_RANGE", "非法文本报的偏移落在缓冲区之外",
                   static_cast<int64_t>(o.errorOffset));
            return false;
        }
        if (o.referenceValid) {
            report(v, "TEXT_REFERENCE_DISAGREE", "引擎判非法但参照器判合法（两侧有分歧）", 0);
            return false;
        }
        if (o.errorOffset != o.referenceOffset) {
            report(v, "TEXT_OFFSET_NOT_FIRST_INVALID", "引擎报的偏移不是首个非法字节",
                   static_cast<int64_t>(o.errorOffset) * 1000000ll +
                       static_cast<int64_t>(o.referenceOffset));
            return false;
        }
    }
    if (!IsKnownStatus(o.layoutStatus)) {
        report(v, "TEXT_UNKNOWN_LAYOUT_STATUS", "排版返回了未登记的状态码",
               static_cast<int64_t>(o.layoutStatus));
        return false;
    }
    if (o.layoutStatus == XG_OK) {
        if (o.lineCount < 1) {
            report(v, "TEXT_NO_LINE", "排版成功但行数为 0", static_cast<int64_t>(o.lineCount));
            return false;
        }
        if (o.glyphCount < 0 || o.runCount < 0) {
            report(v, "TEXT_NEGATIVE_COUNT", "排版成功但字形/run 计数为负",
                   static_cast<int64_t>(o.glyphCount));
            return false;
        }
        if (o.textBytes > o.inputBytes) {
            report(v, "TEXT_BYTES_GREW", "归一化后的字节数大于输入字节数",
                   static_cast<int64_t>(o.textBytes));
            return false;
        }
        if (!o.lineOrderOk) {
            report(v, "TEXT_LINE_ORDER", "行盒的 logicalBegin 未严格递增", 0);
            return false;
        }
        if (!o.lineCoverageOk) {
            report(v, "TEXT_LINE_COVERAGE", "行盒未覆盖输入区间", 0);
            return false;
        }
    }
    return true;
}

/// 种子解码：文本载荷就是文件字节本身。
bool textDecodeSeed(const uint8_t* fileBytes, size_t fileSize, std::vector<uint8_t>* payload) {
    if (fileBytes == nullptr || payload == nullptr) {
        return false;
    }
    payload->assign(fileBytes, fileBytes + fileSize);
    return true;
}

/// 排版一次（**真实引擎路径**；`textRun` 与语料钉子共用 ⇒ 钉子验的是真实行为）。
///
/// @param[in]  ctx     共享夹具。
/// @param[in]  payload 文本字节。
/// @param[in]  size    字节数。
/// @param[out] result  排版结果。
/// @return 排版返回码（无排版器 ⇒ `XG_NOT_IMPLEMENTED`）。
XgStatus textLayoutOnce(FuzzContext* ctx, const uint8_t* payload, size_t size,
                         XgTextLayoutResult* result) {
    if (ctx == nullptr || ctx->textLayout == nullptr || result == nullptr) {
        return XG_NOT_IMPLEMENTED;
    }
    XgTextLayoutParams params;
    memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(params));
    params.font = &ctx->fontDesc;
    params.maxWidth = 200.0f;
    params.stretchScale = 1.0f;
    params.direction = 0xFFu;
    params.clusterLevel = 0u;
    params.normalize = 1u;
    params.normalizeNewlines = 1u;
    memset(result, 0, sizeof(*result));
    return XgTextLayout_Layout(ctx->textLayout, reinterpret_cast<const char*>(payload),
                               static_cast<int32_t>(size), &params, result);
}

/// **字体可用性探测**（跨机器口径的**唯一**依据）。
///
/// @param[in] ctx  共享夹具。
/// @param[in] need 字体需求（`kNone` ⇒ 不需要字体 ⇒ 恒 true）。
/// @return true 表示字体库里**有**覆盖该需求的字体。
/// @note ⚠ **口径必须与排版管线一致**（`src/Text/TextLayout.cpp` 的
///       `pickFontForRange`）：主字体（`XgFontDb_Match`）＋ 回退链
///       （`XgFontDb_BuildFallbackChain`）里逐个查覆盖 ⇒ 与排版**同一条路**。
///       ⚠ `XgFont_AskCoverage` 只对**字体注册表**里的 face 成功 ⇒ 注入池里的
///       TrueType（排版管线用不上）**不会被误判成"有字体"** ⇒ 探测是可靠的。
bool probeFontCovers(FuzzContext* ctx, corpus::FontNeed need) {
    if (need == corpus::FontNeed::kNone) {
        return true;
    }
    if (ctx == nullptr || ctx->fontDb == nullptr) {
        return false;
    }
    uint32_t codepoint = 0x41u;  /* 'A'（拉丁） */
    if (need == corpus::FontNeed::kCjk) {
        codepoint = 0x4E2Du;  /* '中'（CJK） */
    }
    XgHandle primary = XG_HANDLE_NULL;
    const XgStatus matchStatus = XgFontDb_Match(ctx->fontDb, &ctx->fontDesc, &primary);
    if (matchStatus == XG_OK && !XgHandle_IsNull(primary)) {
        uint8_t covered = 0u;
        if (XgFont_AskCoverage(primary, &codepoint, 1, &covered) == XG_OK && covered != 0u) {
            return true;
        }
    }
    XgArena* arena = nullptr;
    if (XgArena_Create(0, &arena) != XG_OK) {
        return false;
    }
    XgFontFallbackChain chain;
    memset(&chain, 0, sizeof(chain));
    bool found = false;
    if (XgFontDb_BuildFallbackChain(ctx->fontDb, 0u, &ctx->fontDesc, arena, &chain) == XG_OK) {
        for (uint32_t i = 0u; i < chain.fontCount && !found; ++i) {
            uint8_t covered = 0u;
            if (XgFont_AskCoverage(chain.fonts[i], &codepoint, 1, &covered) == XG_OK &&
                covered != 0u) {
                found = true;
            }
        }
    }
    XgArena_Destroy(arena);
    return found;
}

/// 执行一个文本样本。
void textRun(FuzzContext* ctx, const uint8_t* payload, size_t size, CaseStats* st, Violation* v,
             uint64_t* fingerprint) {
    TextObservation obs;
    obs.inputBytes = static_cast<int32_t>(size);
    obs.validateStatus = XG_OK;
    obs.errorOffset = -1;
    obs.referenceOffset = -1;
    obs.referenceValid = true;

    /* ① UTF-8 校验（**不需要字体** ⇒ 任何环境都能跑）。 */
    int32_t engineOffset = -1;
    if (payload == nullptr) {
        obs.validateStatus = XG_BAD_PARAM;
    } else {
        obs.validateStatus = XgText_Validate(reinterpret_cast<const char*>(payload),
                                             static_cast<int32_t>(size), &engineOffset);
    }
    obs.errorOffset = engineOffset;
    obs.referenceValid = referenceValidateUtf8(payload, size, &obs.referenceOffset);

    /* ② 排版（需要排版器 ⇒ 字体库可用时才有）。 */
    obs.layoutStatus = XG_NOT_IMPLEMENTED;
    if (ctx->textLayout != nullptr) {
        XgTextLayoutResult result;
        obs.layoutStatus = textLayoutOnce(ctx, payload, size, &result);
        obs.lineCount = result.lineCount;
        obs.runCount = result.runCount;
        obs.glyphCount = result.glyphCount;
        obs.textBytes = result.textBytes;
        obs.layoutWidth = result.width;
        if (obs.layoutStatus == XG_OK) {
            int32_t previousBegin = -1;
            int32_t firstBegin = -1;
            int32_t lastEnd = -1;
            const int32_t lines = (result.lineCount < kMaxObservedLines) ? result.lineCount
                                                                         : kMaxObservedLines;
            for (int32_t i = 0; i < lines; ++i) {
                XgLineBox box;
                memset(&box, 0, sizeof(box));
                if (XgTextLayout_AskLine(ctx->textLayout, i, &box) != XG_OK) {
                    obs.lineCoverageOk = false;
                    break;
                }
                if (previousBegin >= 0 && box.logicalBegin <= previousBegin) {
                    obs.lineOrderOk = false;
                }
                previousBegin = box.logicalBegin;
                if (firstBegin < 0) {
                    firstBegin = box.logicalBegin;
                }
                lastEnd = box.logicalEnd;
            }
            if (firstBegin != 0) {
                obs.lineCoverageOk = false;
            }
            if (lastEnd > result.textBytes) {
                obs.lineCoverageOk = false;
            }
        }
    }

    uint64_t fp = Hash64(&obs.validateStatus, sizeof(obs.validateStatus), 0x54455854ull);
    fp = Hash64(&obs.errorOffset, sizeof(obs.errorOffset), fp);
    fp = Hash64(&obs.layoutStatus, sizeof(obs.layoutStatus), fp);
    fp = Hash64(&obs.lineCount, sizeof(obs.lineCount), fp);
    fp = Hash64(&obs.runCount, sizeof(obs.runCount), fp);
    fp = Hash64(&obs.glyphCount, sizeof(obs.glyphCount), fp);
    fp = Hash64(&obs.textBytes, sizeof(obs.textBytes), fp);
    fp = Hash64(&obs.layoutWidth, sizeof(obs.layoutWidth), fp);
    if (fingerprint != nullptr) {
        *fingerprint = fp;
    }

    st->cases += 1;
    if (obs.layoutStatus == XG_OK) {
        st->engineOk += 1;
    } else {
        st->engineFail += 1;
    }
    if (!IsKnownStatus(obs.validateStatus) || !IsKnownStatus(obs.layoutStatus)) {
        st->unexpectedStatus += 1;
    }
    if (!textCheck(obs, v)) {
        st->violations += 1;
        if (v != nullptr) {
            char hex[64];
            FormatHex(payload, size, 16u, hex, sizeof(hex));
            char extra[128];
            (void)std::snprintf(extra, sizeof(extra), " 字节=%s", hex);
            const size_t used = std::strlen(v->note);
            if (used + std::strlen(extra) + 1u < sizeof(v->note)) {
                (void)std::snprintf(v->note + used, sizeof(v->note) - used, "%s", extra);
            }
        }
    }
}

/// 负例（合成对照）：伪造违规观测证明判定函数**会红**。
bool textNegativeControl(Violation* v) {
    /* 负例 A：非法文本却报了越界偏移。 */
    TextObservation badOffset;
    badOffset.validateStatus = XG_TEXT_ENCODING;
    badOffset.inputBytes = 4;
    badOffset.errorOffset = 99;
    badOffset.referenceValid = false;
    badOffset.referenceOffset = 2;
    Violation hitOffset;
    textCheck(badOffset, &hitOffset);
    if (!hitOffset.hit) {
        return false;
    }
    /* 负例 B：偏移不是首个非法字节。 */
    TextObservation badFirst;
    badFirst.validateStatus = XG_TEXT_ENCODING;
    badFirst.inputBytes = 8;
    badFirst.errorOffset = 5;
    badFirst.referenceValid = false;
    badFirst.referenceOffset = 2;
    Violation hitFirst;
    textCheck(badFirst, &hitFirst);
    if (!hitFirst.hit) {
        return false;
    }
    /* 负例 C：引擎判合法但参照器判非法（两侧分歧）。 */
    TextObservation badAgree;
    badAgree.validateStatus = XG_OK;
    badAgree.errorOffset = -1;
    badAgree.referenceValid = false;
    badAgree.referenceOffset = 3;
    Violation hitAgree;
    textCheck(badAgree, &hitAgree);
    if (!hitAgree.hit) {
        return false;
    }
    /* 负例 D：行盒未严格递增。 */
    TextObservation badLine;
    badLine.validateStatus = XG_OK;
    badLine.errorOffset = -1;
    badLine.referenceValid = true;
    badLine.layoutStatus = XG_OK;
    badLine.lineCount = 2;
    badLine.lineOrderOk = false;
    Violation hitLine;
    textCheck(badLine, &hitLine);
    if (!hitLine.hit) {
        return false;
    }
    /* 正例：合法观测 ⇒ 判定不得报红。 */
    TextObservation good;
    good.validateStatus = XG_TEXT_ENCODING;
    good.inputBytes = 8;
    good.errorOffset = 2;
    good.referenceValid = false;
    good.referenceOffset = 2;
    good.layoutStatus = XG_TEXT_NO_FONT;
    Violation hitGood;
    textCheck(good, &hitGood);
    if (hitGood.hit) {
        return false;
    }
    if (v != nullptr) {
        *v = hitOffset;
    }
    return true;
}

/// **回归语料钉子**（2026-10-24）：对抗语料的期望判定必须**逐条兑现**。
///
/// @param[in]  ctx      共享夹具。
/// @param[out] note     人类可读的说明（失败时写明哪一条不符）。
/// @param[in]  noteCap  缓冲容量。
/// @return true 表示全部兑现。
/// @note ⚠ **跨机器口径**：合法样本的期望码是**集合**（如 CJK 样本：
///       `{XG_OK, XG_TEXT_NO_FONT}`——两种都是合法判定）⇒ 由
///       `probeFontCovers()` **探测字体是否可用** ⇒ 把集合**收窄**到本机情形
///       （无字体 ⇒ 只可能是 `XG_TEXT_NO_FONT`；有字体 ⇒ 只可能是 `XG_OK`）
///       ⇒ 同一份语料在两类机器上都给出**确定**结果。
/// @note ⚠ 畸形样本判的是 **UTF-8 校验码**（不需要字体 ⇒ 跨机器一致）。
bool textCorpusCheck(FuzzContext* ctx, char* note, size_t noteCap) {
    const std::vector<corpus::Sample> samples = corpus::TextSamples();
    corpus::ExpectReport rep;
    bool cjkProbed = false;
    bool cjkPresent = false;
    for (size_t i = 0u; i < samples.size(); ++i) {
        const corpus::Sample& s = samples[i];
        int32_t offset = -1;
        const XgStatus validateStatus =
            XgText_Validate(reinterpret_cast<const char*>(s.bytes.data()),
                            static_cast<int32_t>(s.bytes.size()), &offset);
        if (s.expect == corpus::Expect::kReject) {
            /* 畸形 ⇒ 必须是"编码非法"码（且偏移可定位 ⇒ 偏移落在缓冲区内）。 */
            (void)corpus::MatchExpect(s, validateStatus, s.expectCodes, &rep);
            if (validateStatus == XG_TEXT_ENCODING && (offset < 0 || offset >= (int32_t)s.bytes.size())) {
                (void)std::snprintf(note, noteCap, "corpusOffset=%s off=%d", s.name.c_str(),
                                    static_cast<int>(offset));
                return false;
            }
            continue;
        }
        /* 合法样本 ⇒ 校验必须通过（否则语料本身坏了）⇒ 再判排版码。 */
        if (validateStatus != XG_OK) {
            (void)corpus::MatchExpect(s, validateStatus, s.expectCodes, &rep);
            continue;
        }
        std::vector<XgStatus> expected = s.expectCodes;
        if (s.fontNeed != corpus::FontNeed::kNone) {
            const bool present = probeFontCovers(ctx, s.fontNeed);
            if (s.fontNeed == corpus::FontNeed::kCjk) {
                cjkProbed = true;
                cjkPresent = present;
            }
            expected.clear();
            expected.push_back(present ? XG_OK : XG_TEXT_NO_FONT);
        }
        XgTextLayoutResult result;
        const XgStatus layoutStatus = textLayoutOnce(ctx, s.bytes.data(), s.bytes.size(), &result);
        (void)corpus::MatchExpect(s, layoutStatus, expected, &rep);
    }
    if (rep.mismatched != 0) {
        (void)std::snprintf(note, noteCap, "corpusMismatch=%s got=%s want=%s",
                            rep.firstBadName.c_str(), corpus::StatusName(rep.firstGot).c_str(),
                            corpus::JoinCodes(rep.firstExpected).c_str());
        return false;
    }
    std::string bad;
    if (!corpus::CheckCorpusOnDisk(samples, "text", ".txt", false, &bad)) {
        (void)std::snprintf(note, noteCap, "corpusOnDisk=%s", bad.c_str());
        return false;
    }
    (void)std::snprintf(note, noteCap,
                        "corpus=%d accept=%d reject=%d mismatch=0 disk=1 fontProbe=cjk:%s",
                        static_cast<int>(rep.total), static_cast<int>(rep.accepted),
                        static_cast<int>(rep.rejected), cjkProbed ? (cjkPresent ? "present" : "absent")
                                                                : "n/a");
    return true;
}

/// **"有字体"情形复现**（跨机器口径的第二半）。
///
/// @param[in]  ctx      共享夹具。
/// @param[out] note     人类可读的说明。
/// @param[in]  noteCap  缓冲容量。
/// @return true 表示该情形被复现且结果确定。
/// @note ⚠ **注入是进程级且不可逆**（字体注册表是全局单例）⇒ 本函数**必须在
///       `textCorpusCheck()` 之后**调用（否则"默认环境"的读数被污染）。
/// @note 做法：注入一份覆盖 U+4E2D 的**位图字体**（宿主字体来源入口，代码现造）
///       ⇒ 回退链里有了覆盖 CJK 的 face ⇒ 排版从 `XG_TEXT_NO_FONT` 变成 `XG_OK`
///       ⇒ **"有字体"这一情形在本机可复现**，不依赖宿主机恰好装了什么字体。
bool textCjkScenario(FuzzContext* ctx, char* note, size_t noteCap) {
    if (ctx == nullptr || ctx->fontDb == nullptr) {
        (void)std::snprintf(note, noteCap, "cjkScenario=noFontDb");
        return false;
    }
    const std::vector<uint8_t> blob = corpus::CjkProbeFont();
    const XgStatus addStatus = xgui::text::fontRegistry().addSource(blob.data(), blob.size());
    if (addStatus != XG_OK) {
        (void)std::snprintf(note, noteCap, "cjkScenario=addSourceFailed:%s",
                            corpus::StatusName(addStatus).c_str());
        return false;
    }
    uint32_t generation = 0u;
    const XgStatus scanStatus = XgFontDb_Scan(ctx->fontDb, &generation);
    if (scanStatus != XG_OK) {
        (void)std::snprintf(note, noteCap, "cjkScenario=scanFailed:%s",
                            corpus::StatusName(scanStatus).c_str());
        return false;
    }
    if (!probeFontCovers(ctx, corpus::FontNeed::kCjk)) {
        (void)std::snprintf(note, noteCap, "cjkScenario=probeStillAbsent");
        return false;
    }
    /* 同一份语料的 CJK 样本重跑 ⇒ 必须是 `XG_OK`（"有字体"情形的确定结果）。 */
    const std::vector<corpus::Sample> samples = corpus::TextSamples();
    const corpus::Sample* cjk = nullptr;
    for (size_t i = 0u; i < samples.size(); ++i) {
        if (samples[i].name == "text_ok_cjk") {
            cjk = &samples[i];
            break;
        }
    }
    if (cjk == nullptr) {
        (void)std::snprintf(note, noteCap, "cjkScenario=sampleMissing");
        return false;
    }
    XgTextLayoutResult result;
    const XgStatus layoutStatus =
        textLayoutOnce(ctx, cjk->bytes.data(), cjk->bytes.size(), &result);
    if (layoutStatus != XG_OK) {
        (void)std::snprintf(note, noteCap, "cjkScenario=expectXG_OK got=%s",
                            corpus::StatusName(layoutStatus).c_str());
        return false;
    }
    (void)std::snprintf(note, noteCap, "cjkScenario=present expect=XG_OK got=XG_OK");
    return true;
}

/// 引擎级正负例：**真实引擎**上的"必须被拒 / 必须被接受"同形对。
bool textSelfCheck(FuzzContext* ctx, char* report, size_t reportCap) {
    /* ① 合法 UTF-8 ⇒ 必须判合法且错误偏移为 -1。 */
    int32_t offset = 12345;
    const XgStatus goodStatus = XgText_Validate("abc", 3, &offset);
    if (goodStatus != XG_OK || offset != -1) {
        (void)std::snprintf(report, reportCap, "validExpectOk got=%d offset=%d",
                            static_cast<int>(goodStatus), static_cast<int>(offset));
        return false;
    }
    /* ② 截断的多字节序列 ⇒ 必须判非法，且偏移落在缓冲区内。 */
    const char truncated[3] = {'a', 'b', static_cast<char>(0xC3)};
    int32_t badOffset = 12345;
    const XgStatus badStatus = XgText_Validate(truncated, 3, &badOffset);
    int32_t reference = -1;
    const bool referenceValid = referenceValidateUtf8(
        reinterpret_cast<const uint8_t*>(truncated), 3u, &reference);
    if (badStatus != XG_TEXT_ENCODING || referenceValid) {
        (void)std::snprintf(report, reportCap, "truncatedExpectEncoding got=%d referenceValid=%d",
                            static_cast<int>(badStatus), referenceValid ? 1 : 0);
        return false;
    }
    if (badOffset < 0 || badOffset >= 3 || badOffset != reference) {
        (void)std::snprintf(report, reportCap,
                            "offsetExpectFirstInvalid got=%d reference=%d",
                            static_cast<int>(badOffset), static_cast<int>(reference));
        return false;
    }
    /* ③ 空串 ⇒ 恒合法。 */
    offset = 12345;
    const XgStatus emptyStatus = XgText_Validate("", 0, &offset);
    if (emptyStatus != XG_OK || offset != -1) {
        (void)std::snprintf(report, reportCap, "emptyExpectOk got=%d offset=%d",
                            static_cast<int>(emptyStatus), static_cast<int>(offset));
        return false;
    }
    (void)std::snprintf(report, reportCap, "valid=Ok truncated=Encoding offset=%d empty=Ok",
                        static_cast<int>(badOffset));
    /* **回归语料钉子**（对抗语料的期望判定必须逐条兑现；跨机器口径）。 */
    char note[112];
    note[0] = '\0';
    if (!textCorpusCheck(ctx, note, sizeof(note))) {
        (void)std::snprintf(report, reportCap, "%s", note);
        return false;
    }
    /* **"有字体"情形复现**（必须在默认环境的语料钉子之后 ⇒ 顺序敏感）。 */
    char scenario[64];
    scenario[0] = '\0';
    if (!textCjkScenario(ctx, scenario, sizeof(scenario))) {
        (void)std::snprintf(report, reportCap, "%s %s", note, scenario);
        return false;
    }
    (void)std::snprintf(report, reportCap, "valid=Ok truncated=Encoding offset=%d empty=Ok %s %s",
                        static_cast<int>(badOffset), note, scenario);
    return true;
}

/// 靶子描述。
const TargetApi kTextApi = {
    "text",                 /* name */
    "text",                 /* seedDir */
    ".txt",                 /* seedSuffix */
    &textDecodeSeed,        /* decodeSeed */
    &textRun,               /* run */
    nullptr,                /* mutate（用通用变异） */
    &textNegativeControl,   /* negativeControl */
    &textSelfCheck,         /* selfCheck */
};

}  // namespace

const TargetApi* TextTarget() {
    return &kTextApi;
}

#if defined(XGUI_FUZZ_LIBFUZZER)
/* libFuzzer 入口（clang + -fsanitize=fuzzer 构建时生效）。
 * ⚠ 本机构无 clang ⇒ 该路径**只交付代码**，未经实跑验证。 */
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    FuzzContext& ctx = LibFuzzerContext();
    CaseStats stats;
    Violation violation;
    uint64_t fingerprint = 0u;
    textRun(&ctx, data, size, &stats, &violation, &fingerprint);
    if (violation.hit) {
        std::fprintf(stderr, "[XGUI-FUZZ] violation code=%s note=%s\n", violation.code,
                     violation.note);
        std::abort();
    }
    return 0;
}
#endif

}  // namespace fuzz
