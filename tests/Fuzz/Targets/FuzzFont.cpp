/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzFont.cpp
 *  模块:   tests（模糊测试） / targets（字体解析器靶子）
 *  职责:   TrueType 解析器的模糊靶子：种子·变异·不变量判定·合成对照·引擎级正负例
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **白盒调用层内入口**：`include/XGUI/Text/` 下**没有**字体的字节级装载
 *      公共入口（`XgFontDb_Open` 只扫宿主已登记的字体源）⇒ 唯一可 fuzz 的
 *      注入点是层内 `xgui::text::TrueTypeFace::open()`（本靶子直引
 *      `src/Text/Internal/FontEngine.h`）。
 *
 *      **不变量（可观测）**：
 *        F1 状态码必须在公共面登记过；
 *        F2 成功 ⇒ 错误类别必须是 NONE（"成功却带着错误"是伪成功）；
 *        F3 成功 ⇒ numGlyphs ≥ 1、unitsPerEm ∈ [1, 上限]；
 *        F4 成功 ⇒ **轮廓表与度量表都还没解析**（惰性边界：打开不付重活）；
 *        F5 失败 ⇒ 错误类别必须是已登记类别，且**状态码与类别一一对应**
 *           （NO_FONT / TOO_LONG / ENCODING / UNSUPPORTED 各归各类）；
 *        F6 失败 ⇒ **必须能定位到字节偏移**（偏移落在文件内；仅"表缺失"
 *           允许 -1）；
 *        F7 轮廓成功 ⇒ 点数 ≤ 上限、轮廓索引落在点数组内；
 *        F8 **失败不写出参**（轮廓/推进量在失败后必须保持调用前的值）；
 *        F9 字形号越界 ⇒ 必须是 XG_RANGE（调用方错误，不是字体损坏）。
 *
 *      **限额真的生效**（不是"没崩就算过"）：复合字形的**展开深度**与
 *      **累计点数**两道闸门各有一份"必须被拒"的样本 ⇒ 自证模式里断言
 *      引擎返回 `XG_TEXT_TOO_LONG` 且错误类别是 `LIMIT_EXCEEDED`。
 *------------------------------------------------------------------------------
 *  依赖:   Targets/FuzzTarget.h、Common/FuzzCorpus.h、层内 FontEngine.h
 *  导出:   FontTarget()
 *  不变量: 见上（F1–F9）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（TrueType 解析器靶子 + 深度/点数限额自证）
 *      2026-10-23  rev2  加**回归语料钉子**（逐样本期望判定）⇒ 语料同时防回归。
 *                      ⚠ 口径是"**逐字形全探**"：字体解析器是**惰性**的 ⇒
 *                        `font_loca_short` / `font_composite_selfref` /
 *                        `font_points_over_limit` **都能打开**，对抗点在**轮廓
 *                        展开**这一步；且 `font_points_over_limit` 的对抗点在
 *                        **字形 0**（字形 1 的轮廓是成功的）⇒ 用固定字形号探
 *                        会误判 ⇒ 必须遍历全部字形。
 *============================================================================*/
#include "Targets/FuzzTarget.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "Common/FuzzCorpus.h"
#include "Text/Internal/FontEngine.h"
#include "XGUI/Text/Font.h"

namespace fuzz {
namespace {

/// 语料根目录（构建期注入）。
#ifndef XGUI_FUZZ_SEED_ROOT
#define XGUI_FUZZ_SEED_ROOT "."
#endif

/// 轮廓点的哨兵值（用来验证"失败不写出参"）。
constexpr int32_t kOutlineSentinelX = 0x5A5A5A5A;

/// 轮廓轮廓索引的哨兵值。
constexpr uint32_t kContourSentinel = 0xDEADBEEFu;

/// 推进量的哨兵值。
constexpr int32_t kAdvanceSentinel = 324508264;

/// 字体靶子的观测（引擎读回的事实；**不含任何输入派生的量**）。
struct FontObservation {
    XgStatus openStatus = XG_OK;             ///< open() 返回码
    uint32_t errKind = XG_TEXT_ERROR_NONE;    ///< 错误类别（XgTextErrorKind）
    int32_t  errOffset = -1;                  ///< 错误字节偏移
    bool     errUnsupported = false;          ///< 是否"格式不受支持"（MILD）
    uint32_t numGlyphs = 0u;                  ///< 字形总数
    uint32_t unitsPerEm = 0u;                 ///< 每 em 格数
    bool     outlinesParsedAfterOpen = false; ///< open 后轮廓表是否已解析
    bool     metricsParsedAfterOpen = false;  ///< open 后度量表是否已解析
    XgStatus outlineStatus = XG_OK;           ///< outlineOf() 返回码
    uint32_t outlineErrKind = XG_TEXT_ERROR_NONE;  ///< outlineOf() 的错误类别
    uint32_t outlinePoints = 0u;              ///< 轮廓点数
    uint32_t outlineContours = 0u;            ///< 轮廓条数
    bool     outlineContoursInRange = true;   ///< 轮廓索引是否落在点数组内
    bool     outlineUntouchedOnFailure = true;///< 失败后轮廓出参是否未被改写
    XgStatus advanceStatus = XG_OK;           ///< advanceOf() 返回码
    bool     advanceUntouchedOnFailure = true;///< 失败后推进量出参是否未被改写
    bool     rangeProbed = false;              ///< 是否真的发起了越界探测
    XgStatus rangeStatus = XG_OK;             ///< 越界字形号的返回码
    bool     rangeUntouched = true;           ///< 越界时推进量出参是否未被改写
    bool     mappedOk = false;                ///< cmap 是否覆盖了 'A'
    uint32_t mappedGlyphId = 0u;              ///< 'A' 映射到的字形号
    bool     mappedOutOfRange = false;        ///< cmap 是否给出了越界字形号
    bool     mappedOutOfRangeRejected = false;///< 越界字形号取轮廓时是否被 XG_RANGE 拒绝
    size_t   inputSize = 0u;                  ///< 输入字节数（只用于偏移范围检查）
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

/// 错误类别是否已登记。
bool IsKnownErrorKind(uint32_t kind) {
    switch (kind) {
        case XG_TEXT_ERROR_NONE:
        case XG_TEXT_ERROR_BAD_HEADER:
        case XG_TEXT_ERROR_TABLE_RANGE:
        case XG_TEXT_ERROR_TABLE_MISSING:
        case XG_TEXT_ERROR_LIMIT_EXCEEDED:
        case XG_TEXT_ERROR_GLYPH_CORRUPT:
            return true;
        default:
            break;
    }
    return false;
}

/// 类别 → 期望的状态码（**一一对应**；供 F5 判定）。
///
/// @param[in] kind 错误类别。
/// @param[out] outStatus 期望的状态码。
/// @return true 表示该类别有确定的对应码。
bool ExpectedStatusForKind(uint32_t kind, XgStatus* outStatus) {
    switch (kind) {
        case XG_TEXT_ERROR_NONE:
            *outStatus = XG_OK;
            return true;
        case XG_TEXT_ERROR_BAD_HEADER:
        case XG_TEXT_ERROR_TABLE_RANGE:
        case XG_TEXT_ERROR_TABLE_MISSING:
            *outStatus = XG_TEXT_NO_FONT;
            return true;
        case XG_TEXT_ERROR_LIMIT_EXCEEDED:
            *outStatus = XG_TEXT_TOO_LONG;
            return true;
        case XG_TEXT_ERROR_GLYPH_CORRUPT:
            *outStatus = XG_TEXT_ENCODING;
            return true;
        default:
            break;
    }
    return false;
}

/// 判定：字体解析的不变量（**纯函数** ⇒ 可被伪造观测证伪）。
bool fontCheck(const FontObservation& o, Violation* v) {
    if (!IsKnownStatus(o.openStatus)) {
        report(v, "FONT_UNKNOWN_STATUS", "引擎返回了公共面未登记的状态码",
               static_cast<int64_t>(o.openStatus));
        return false;
    }
    if (!IsKnownErrorKind(o.errKind)) {
        report(v, "FONT_UNKNOWN_ERROR_KIND", "错误类别未登记", static_cast<int64_t>(o.errKind));
        return false;
    }
    if (o.openStatus == XG_OK) {
        /* F2：成功 ⇒ 不得带着错误类别。 */
        if (o.errKind != XG_TEXT_ERROR_NONE) {
            report(v, "FONT_OK_WITH_ERROR", "解析成功却带着错误类别",
                   static_cast<int64_t>(o.errKind));
            return false;
        }
        if (o.errUnsupported) {
            report(v, "FONT_OK_UNSUPPORTED", "解析成功却标成不受支持", 0);
            return false;
        }
        /* F3：字形数与 unitsPerEm 必须合法。 */
        if (o.numGlyphs == 0u || o.numGlyphs > 65535u) {
            report(v, "FONT_BAD_NUM_GLYPHS", "字形总数非法",
                   static_cast<int64_t>(o.numGlyphs));
            return false;
        }
        if (o.unitsPerEm == 0u || o.unitsPerEm > XG_FONT_MAX_UNITS_PER_EM) {
            report(v, "FONT_BAD_UNITS_PER_EM", "unitsPerEm 非法或超限",
                   static_cast<int64_t>(o.unitsPerEm));
            return false;
        }
        /* F4：惰性边界——open 之后不许已经解析了轮廓/度量。 */
        if (o.outlinesParsedAfterOpen) {
            report(v, "FONT_OUTLINE_PARSED_EAGERLY", "打开字体就解析了轮廓表（惰性边界被破）", 0);
            return false;
        }
        if (o.metricsParsedAfterOpen) {
            report(v, "FONT_METRICS_PARSED_EAGERLY", "打开字体就解析了度量表（惰性边界被破）", 0);
            return false;
        }
    } else {
        /* F5：失败 ⇒ 类别与状态码必须一一对应。 */
        if (o.errUnsupported) {
            if (o.openStatus != XG_UNSUPPORTED || o.errKind != XG_TEXT_ERROR_NONE) {
                report(v, "FONT_UNSUPPORTED_MISMATCH", "不受支持的标记与状态码/类别不一致",
                       static_cast<int64_t>(o.openStatus));
                return false;
            }
        } else {
            XgStatus expected = XG_OK;
            if (!ExpectedStatusForKind(o.errKind, &expected)) {
                report(v, "FONT_KIND_STATUS_MISMATCH", "错误类别没有对应的状态码",
                       static_cast<int64_t>(o.errKind));
                return false;
            }
            if (expected != o.openStatus) {
                report(v, "FONT_KIND_STATUS_MISMATCH", "状态码与错误类别不匹配",
                       static_cast<int64_t>(o.openStatus) * 1000ll +
                           static_cast<int64_t>(o.errKind));
                return false;
            }
        }
        /* F6：失败必须能定位到字节偏移（"表缺失"允许 -1）。 */
        const bool mayBeUnlocated = (o.errKind == XG_TEXT_ERROR_TABLE_MISSING);
        if (o.errOffset < 0 && !mayBeUnlocated) {
            report(v, "FONT_UNLOCATED_FAILURE", "解析失败却没有字节偏移",
                   static_cast<int64_t>(o.errOffset));
            return false;
        }
        if (o.errOffset >= 0 && static_cast<size_t>(o.errOffset) > o.inputSize) {
            report(v, "FONT_BAD_ERROR_OFFSET", "错误字节偏移落在文件之外",
                   static_cast<int64_t>(o.errOffset));
            return false;
        }
    }

    /* F7：轮廓成功 ⇒ 点数在限内、轮廓索引在点数组内。 */
    if (o.outlineStatus == XG_OK) {
        if (o.outlinePoints > XG_FONT_MAX_OUTLINE_POINTS) {
            report(v, "FONT_POINT_LIMIT_BREACHED", "轮廓点数超过上限",
                   static_cast<int64_t>(o.outlinePoints));
            return false;
        }
        if (!o.outlineContoursInRange) {
            report(v, "FONT_CONTOUR_OUT_OF_RANGE", "轮廓索引落在点数组之外", 0);
            return false;
        }
    } else {
        /* F8：失败不写出参。 */
        if (!o.outlineUntouchedOnFailure) {
            report(v, "FONT_FAILURE_WROTE_OUTPUT", "轮廓失败却改写了出参", 0);
            return false;
        }
        if (!IsKnownErrorKind(o.outlineErrKind)) {
            report(v, "FONT_UNKNOWN_ERROR_KIND", "轮廓错误类别未登记",
                   static_cast<int64_t>(o.outlineErrKind));
            return false;
        }
        XgStatus expected = XG_OK;
        if (ExpectedStatusForKind(o.outlineErrKind, &expected) && expected != o.outlineStatus) {
            report(v, "FONT_KIND_STATUS_MISMATCH", "轮廓状态码与错误类别不匹配",
                   static_cast<int64_t>(o.outlineStatus) * 1000ll +
                       static_cast<int64_t>(o.outlineErrKind));
            return false;
        }
    }

    /* F8：推进量失败不写出参。 */
    if (o.advanceStatus != XG_OK && !o.advanceUntouchedOnFailure) {
        report(v, "FONT_FAILURE_WROTE_OUTPUT", "推进量失败却改写了出参", 0);
        return false;
    }
    /* F9：字形号越界必须是 XG_RANGE。 */
    if (o.rangeProbed && o.rangeStatus != XG_RANGE) {
        report(v, "FONT_RANGE_NOT_ENFORCED", "越界字形号没有返回 XG_RANGE",
               static_cast<int64_t>(o.rangeStatus));
        return false;
    }
    if (o.rangeProbed && !o.rangeUntouched) {
        report(v, "FONT_FAILURE_WROTE_OUTPUT", "越界调用改写了出参", 0);
        return false;
    }
    /* 映射到的字形号：cmap **可以**给出越界字形号（06 篇 §2.3 的表只要求
     * "子表非法就跳过"，**没有**要求"字形号必须在 numGlyphs 内"）⇒ 判据
     * 断言的是**安全侧**的性质："越界字形号取轮廓时必须被 XG_RANGE 拒绝"
     * （而不是"解析器必须提前拒绝这种字体"）。 */
    if (o.mappedOk && o.mappedGlyphId >= o.numGlyphs) {
        if (!o.mappedOutOfRangeRejected) {
            report(v, "FONT_MAPPED_GID_NOT_REJECTED", "cmap 给出的越界字形号没有被 XG_RANGE 拒绝",
                   static_cast<int64_t>(o.mappedGlyphId));
            return false;
        }
    }
    return true;
}

/// 执行一个字体样本。
void fontRun(FuzzContext* ctx, const uint8_t* data, size_t size, CaseStats* st, Violation* v,
             uint64_t* fingerprint) {
    (void)ctx;
    FontObservation obs;
    obs.inputSize = size;

    xgui::text::TrueTypeFace face;
    xgui::text::FontEngineError err;
    const XgStatus openStatus = face.open(data, size, &err);
    obs.openStatus = openStatus;
    obs.errKind = err.kind;
    obs.errOffset = err.byteOffset;
    obs.errUnsupported = err.unsupported;
    obs.numGlyphs = face.numGlyphs();
    obs.unitsPerEm = face.unitsPerEm();
    obs.outlinesParsedAfterOpen = face.outlinesParsed();
    obs.metricsParsedAfterOpen = face.metricsParsed();

    if (openStatus == XG_OK) {
        /* 轮廓：字形 0（可能是空字形）与字形 1。 */
        for (uint32_t gid = 0u; gid < 2u; ++gid) {
            if (gid >= face.numGlyphs()) {
                break;
            }
            xgui::text::GlyphOutline outline;
            outline.points.assign(2u, xgui::text::OutlinePoint{kOutlineSentinelX, 0, true});
            outline.contours.assign(1u, xgui::text::OutlineContour{kContourSentinel, 7u});
            xgui::text::FontEngineError outlineErr;
            const XgStatus outlineStatus = face.outlineOf(gid, &outline, &outlineErr);
            if (gid == 0u) {
                obs.outlineStatus = outlineStatus;
                obs.outlineErrKind = outlineErr.kind;
                obs.outlinePoints = static_cast<uint32_t>(outline.points.size());
                obs.outlineContours = static_cast<uint32_t>(outline.contours.size());
                if (outlineStatus != XG_OK) {
                    const bool untouched =
                        (outline.points.size() == 2u &&
                         outline.points[0].x == kOutlineSentinelX &&
                         outline.contours.size() == 1u &&
                         outline.contours[0].firstPoint == kContourSentinel);
                    obs.outlineUntouchedOnFailure = untouched;
                } else {
                    bool inRange = true;
                    for (size_t i = 0; i < outline.contours.size(); ++i) {
                        const xgui::text::OutlineContour& c = outline.contours[i];
                        if (c.firstPoint > outline.points.size() ||
                            c.pointCount > outline.points.size() - c.firstPoint) {
                            inRange = false;
                            break;
                        }
                    }
                    obs.outlineContoursInRange = inRange;
                }
            }
        }
        /* 推进量。 */
        int32_t advance = kAdvanceSentinel;
        xgui::text::FontEngineError advanceErr;
        const XgStatus advanceStatus = face.advanceOf(0u, &advance, &advanceErr);
        obs.advanceStatus = advanceStatus;
        if (advanceStatus != XG_OK) {
            obs.advanceUntouchedOnFailure = (advance == kAdvanceSentinel);
        }
        /* 越界字形号 ⇒ 必须 XG_RANGE 且不改写出参。 */
        int32_t rangeAdvance = kAdvanceSentinel;
        xgui::text::FontEngineError rangeErr;
        obs.rangeProbed = true;
        obs.rangeStatus = face.advanceOf(face.numGlyphs(), &rangeAdvance, &rangeErr);
        obs.rangeUntouched = (rangeAdvance == kAdvanceSentinel);
        /* cmap 覆盖检查。 */
        uint32_t glyphId = 0u;
        obs.mappedOk = face.glyphForCodepoint(0x41u, &glyphId);
        obs.mappedGlyphId = glyphId;
        if (obs.mappedOk && glyphId >= face.numGlyphs()) {
            /* 越界字形号 ⇒ 取轮廓必须被 XG_RANGE 拒绝（安全侧的性质）。 */
            obs.mappedOutOfRange = true;
            xgui::text::GlyphOutline mappedOutline;
            xgui::text::FontEngineError mappedErr;
            obs.mappedOutOfRangeRejected =
                (face.outlineOf(glyphId, &mappedOutline, &mappedErr) == XG_RANGE);
        }
    }

    uint64_t fp = Hash64(&obs.openStatus, sizeof(obs.openStatus), 0x464F4E54ull);
    fp = Hash64(&obs.errKind, sizeof(obs.errKind), fp);
    fp = Hash64(&obs.outlineStatus, sizeof(obs.outlineStatus), fp);
    fp = Hash64(&obs.outlinePoints, sizeof(obs.outlinePoints), fp);
    fp = Hash64(&obs.outlineContours, sizeof(obs.outlineContours), fp);
    fp = Hash64(&obs.advanceStatus, sizeof(obs.advanceStatus), fp);
    if (fingerprint != nullptr) {
        *fingerprint = fp;
    }

    st->cases += 1;
    if (openStatus == XG_OK) {
        st->engineOk += 1;
    } else {
        st->engineFail += 1;
    }
    if (!IsKnownStatus(openStatus)) {
        st->unexpectedStatus += 1;
    }
    if (!fontCheck(obs, v)) {
        st->violations += 1;
        if (v != nullptr) {
            char hex[64];
            FormatHex(data, size, 16u, hex, sizeof(hex));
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
bool fontNegativeControl(Violation* v) {
    FontObservation base;
    base.numGlyphs = 2u;
    base.unitsPerEm = 1000u;
    base.rangeProbed = true;
    base.rangeStatus = XG_RANGE;

    /* 负例 A：成功却带着错误类别。 */
    FontObservation a = base;
    a.openStatus = XG_OK;
    a.errKind = XG_TEXT_ERROR_BAD_HEADER;
    Violation hitA;
    fontCheck(a, &hitA);
    if (!hitA.hit) {
        return false;
    }
    /* 负例 B：惰性边界被破（打开就解析了轮廓）。 */
    FontObservation b = base;
    b.openStatus = XG_OK;
    b.outlinesParsedAfterOpen = true;
    Violation hitB;
    fontCheck(b, &hitB);
    if (!hitB.hit) {
        return false;
    }
    /* 负例 C：失败却没有字节偏移。 */
    FontObservation c = base;
    c.openStatus = XG_TEXT_NO_FONT;
    c.errKind = XG_TEXT_ERROR_BAD_HEADER;
    c.errOffset = -1;
    Violation hitC;
    fontCheck(c, &hitC);
    if (!hitC.hit) {
        return false;
    }
    /* 负例 D：状态码与错误类别不匹配。 */
    FontObservation d = base;
    d.openStatus = XG_TEXT_NO_FONT;
    d.errKind = XG_TEXT_ERROR_LIMIT_EXCEEDED;
    d.errOffset = 12;
    Violation hitD;
    fontCheck(d, &hitD);
    if (!hitD.hit) {
        return false;
    }
    /* 负例 E：轮廓点数超限。 */
    FontObservation e = base;
    e.outlineStatus = XG_OK;
    e.outlinePoints = XG_FONT_MAX_OUTLINE_POINTS + 1u;
    Violation hitE;
    fontCheck(e, &hitE);
    if (!hitE.hit) {
        return false;
    }
    /* 负例 F：轮廓失败却改写了出参。 */
    FontObservation f = base;
    f.outlineStatus = XG_TEXT_NO_FONT;
    f.outlineErrKind = XG_TEXT_ERROR_TABLE_MISSING;
    f.outlineUntouchedOnFailure = false;
    Violation hitF;
    fontCheck(f, &hitF);
    if (!hitF.hit) {
        return false;
    }
    /* 负例 G：越界字形号没有返回 XG_RANGE。 */
    FontObservation g = base;
    g.rangeStatus = XG_OK;
    Violation hitG;
    fontCheck(g, &hitG);
    if (!hitG.hit) {
        return false;
    }
    /* 负例 H：cmap 给出越界字形号却没被 XG_RANGE 拒绝。 */
    FontObservation h = base;
    h.mappedOk = true;
    h.mappedGlyphId = 99u;
    h.mappedOutOfRangeRejected = false;
    Violation hitH;
    fontCheck(h, &hitH);
    if (!hitH.hit) {
        return false;
    }
    /* 正例：合法观测 ⇒ 判定不得报红。 */
    FontObservation good = base;
    good.openStatus = XG_OK;
    good.outlineStatus = XG_OK;
    good.outlinePoints = 3u;
    good.outlineContours = 1u;
    good.advanceStatus = XG_OK;
    Violation hitGood;
    fontCheck(good, &hitGood);
    if (hitGood.hit) {
        return false;
    }
    if (v != nullptr) {
        *v = hitA;
    }
    return true;
}

/// 在语料样本表里按名字取样本。
const corpus::Sample* FindSample(const std::vector<corpus::Sample>& samples, const char* name) {
    for (size_t i = 0; i < samples.size(); ++i) {
        if (samples[i].name == name) {
            return &samples[i];
        }
    }
    return nullptr;
}

/// 读一个语料文件（十六进制文本）。
bool ReadCorpusFile(const std::string& path, std::vector<uint8_t>* out) {
    if (out == nullptr) {
        return false;
    }
    std::FILE* fp = std::fopen(path.c_str(), "rb");
    if (fp == nullptr) {
        return false;
    }
    out->clear();
    uint8_t buffer[512];
    while (true) {
        const size_t got = std::fread(buffer, 1u, sizeof(buffer), fp);
        if (got == 0u) {
            break;
        }
        out->insert(out->end(), buffer, buffer + got);
    }
    (void)std::fclose(fp);
    return true;
}

/// 语料一致性：代码里的样本必须与落盘的 `.hex` **逐字节相同**。
///
/// @param[in]  samples 代码里的样本表。
/// @param[in]  dirName 语料子目录名。
/// @param[out] report    失败说明。
/// @param[in]  reportCap 缓冲容量。
/// @return true 表示全部一致。
bool checkCorpusOnDisk(const std::vector<corpus::Sample>& samples, const char* dirName,
                       char* report, size_t reportCap) {
    for (size_t i = 0; i < samples.size(); ++i) {
        const std::string path = std::string(XGUI_FUZZ_SEED_ROOT) + "/" + dirName + "/" +
                                 samples[i].name + ".hex";
        std::vector<uint8_t> text;
        if (!ReadCorpusFile(path, &text)) {
            (void)std::snprintf(report, reportCap, "corpusFileMissing=%s", path.c_str());
            return false;
        }
        std::vector<uint8_t> decoded;
        if (!corpus::DecodeHexText(text.data(), text.size(), &decoded)) {
            (void)std::snprintf(report, reportCap, "corpusHexBroken=%s", path.c_str());
            return false;
        }
        if (decoded != samples[i].bytes) {
            (void)std::snprintf(report, reportCap, "corpusBytesDiffer=%s", path.c_str());
            return false;
        }
    }
    return true;
}

/// 引擎级正负例：**真实引擎**上的"必须被拒 / 必须被接受"同形对。
bool fontSelfCheck(FuzzContext* ctx, char* report, size_t reportCap) {
    (void)ctx;
    const std::vector<corpus::Sample> samples = corpus::FontSamples();

    /* ⓪ **回归语料钉子**：每个样本的期望判定都必须兑现。
     *   ⚠ **font 的口径与 bundle/png 不同**：字体解析器是**惰性**的 ⇒ 很多对抗点
     *     不在"打开"这一步，而在"**轮廓展开**"这一步 ⇒ 实测（逐样本探测）：
     *       · `font_loca_short`：**能打开**，但每个字形的轮廓都失败；
     *       · `font_points_over_limit`：**能打开**，且**字形 1 的轮廓成功**
     *         （对抗点在**字形 0** —— 65538 点那个）⇒ **用固定字形号去探是错的**；
     *       · `font_composite_selfref`：**能打开**，轮廓失败。
     *     ⇒ 故本靶子的口径是：**逐字形全探**——
     *       `kAccept` ⇒ 打开成功 **且** 每个字形的轮廓都成功（字体完全可用）；
     *       `kReject` ⇒ 打开失败 **或** 至少有一个字形的轮廓失败（不得完全可用）。
     */
    {
        int32_t accepted = 0;
        int32_t rejected = 0;
        for (size_t i = 0; i < samples.size(); ++i) {
            const corpus::Sample& s = samples[i];
            xgui::text::TrueTypeFace face;
            xgui::text::FontEngineError err;
            const XgStatus openStatus = face.open(s.bytes.data(), s.bytes.size(), &err);
            bool allGlyphsOk = (openStatus == XG_OK);
            if (allGlyphsOk) {
                const uint32_t glyphs = face.numGlyphs();
                for (uint32_t g = 0u; g < glyphs; ++g) {
                    xgui::text::GlyphOutline outline;
                    xgui::text::FontEngineError outlineErr;
                    if (face.outlineOf(g, &outline, &outlineErr) != XG_OK) {
                        allGlyphsOk = false;
                        break;
                    }
                }
            }
            if (allGlyphsOk) {
                accepted += 1;
                if (s.expect == corpus::Expect::kReject) {
                    (void)std::snprintf(report, reportCap, "malformedFullyAccepted=%s",
                                        s.name.c_str());
                    return false;
                }
            } else {
                rejected += 1;
                if (s.expect == corpus::Expect::kAccept) {
                    (void)std::snprintf(report, reportCap, "legalRejected=%s open=%d",
                                        s.name.c_str(), static_cast<int>(openStatus));
                    return false;
                }
            }
        }
        if (accepted < 1 || rejected < 1) {
            (void)std::snprintf(report, reportCap, "corpusExpectSplit accepted=%d rejected=%d",
                                static_cast<int>(accepted), static_cast<int>(rejected));
            return false;
        }
    }

    /* ① 合法最小 TTF ⇒ 必须打开成功，且字形 1 的轮廓是 3 个点。 */
    const corpus::Sample* ok = FindSample(samples, "font_minimal_ok");
    if (ok == nullptr) {
        (void)std::snprintf(report, reportCap, "sampleMissing=font_minimal_ok");
        return false;
    }
    {
        xgui::text::TrueTypeFace face;
        xgui::text::FontEngineError err;
        const XgStatus st = face.open(ok->bytes.data(), ok->bytes.size(), &err);
        if (st != XG_OK) {
            (void)std::snprintf(report, reportCap, "validFontExpectOk got=%d kind=%u off=%d",
                                static_cast<int>(st), err.kind, err.byteOffset);
            return false;
        }
        if (face.numGlyphs() != 2u || face.unitsPerEm() != 1000u) {
            (void)std::snprintf(report, reportCap, "validFontMeta glyphs=%u upem=%u",
                                face.numGlyphs(), face.unitsPerEm());
            return false;
        }
        if (face.outlinesParsed() || face.metricsParsed()) {
            (void)std::snprintf(report, reportCap, "validFontEagerParse outlines=%d metrics=%d",
                                face.outlinesParsed() ? 1 : 0, face.metricsParsed() ? 1 : 0);
            return false;
        }
        xgui::text::GlyphOutline outline;
        xgui::text::FontEngineError outlineErr;
        const XgStatus outlineStatus = face.outlineOf(1u, &outline, &outlineErr);
        if (outlineStatus != XG_OK || outline.points.size() != 3u || outline.contours.size() != 1u) {
            (void)std::snprintf(report, reportCap, "validOutlineExpect3 got=%d points=%zu",
                                static_cast<int>(outlineStatus), outline.points.size());
            return false;
        }
        /* 失败不写出参：换一个越界字形号，出参必须原样。 */
        xgui::text::GlyphOutline probe;
        probe.points.assign(1u, xgui::text::OutlinePoint{kOutlineSentinelX, 0, true});
        const XgStatus rangeStatus = face.outlineOf(face.numGlyphs(), &probe, &outlineErr);
        if (rangeStatus != XG_RANGE || probe.points.size() != 1u ||
            probe.points[0].x != kOutlineSentinelX) {
            (void)std::snprintf(report, reportCap, "outlineRangeContract got=%d points=%zu",
                                static_cast<int>(rangeStatus), probe.points.size());
            return false;
        }
    }

    /* ② 复合字形自引用 ⇒ 展开深度超限 ⇒ 必须 XG_TEXT_TOO_LONG + LIMIT_EXCEEDED。 */
    {
        const corpus::Sample* selfRef = FindSample(samples, "font_composite_selfref");
        if (selfRef == nullptr) {
            (void)std::snprintf(report, reportCap, "sampleMissing=font_composite_selfref");
            return false;
        }
        xgui::text::TrueTypeFace face;
        xgui::text::FontEngineError err;
        const XgStatus openStatus = face.open(selfRef->bytes.data(), selfRef->bytes.size(), &err);
        xgui::text::GlyphOutline outline;
        xgui::text::FontEngineError outlineErr;
        const XgStatus outlineStatus = face.outlineOf(0u, &outline, &outlineErr);
        if (openStatus != XG_OK || outlineStatus != XG_TEXT_TOO_LONG ||
            outlineErr.kind != XG_TEXT_ERROR_LIMIT_EXCEEDED) {
            (void)std::snprintf(report, reportCap,
                                "selfRefExpectDepthLimit open=%d outline=%d kind=%u",
                                static_cast<int>(openStatus), static_cast<int>(outlineStatus),
                                outlineErr.kind);
            return false;
        }
    }

    /* ③ 复合深度超限（9 层链）⇒ 同上。 */
    {
        const corpus::Sample* deep = FindSample(samples, "font_composite_depth_overflow");
        if (deep == nullptr) {
            (void)std::snprintf(report, reportCap, "sampleMissing=font_composite_depth_overflow");
            return false;
        }
        xgui::text::TrueTypeFace face;
        xgui::text::FontEngineError err;
        const XgStatus openStatus = face.open(deep->bytes.data(), deep->bytes.size(), &err);
        xgui::text::GlyphOutline outline;
        xgui::text::FontEngineError outlineErr;
        const XgStatus outlineStatus = face.outlineOf(0u, &outline, &outlineErr);
        if (openStatus != XG_OK || outlineStatus != XG_TEXT_TOO_LONG ||
            outlineErr.kind != XG_TEXT_ERROR_LIMIT_EXCEEDED) {
            (void)std::snprintf(report, reportCap,
                                "deepExpectDepthLimit open=%d outline=%d kind=%u",
                                static_cast<int>(openStatus), static_cast<int>(outlineStatus),
                                outlineErr.kind);
            return false;
        }
    }

    /* ④ 轮廓点数超限（累计 65538 点）⇒ 必须 XG_TEXT_TOO_LONG + LIMIT_EXCEEDED。 */
    {
        const corpus::Sample* pts = FindSample(samples, "font_points_over_limit");
        if (pts == nullptr) {
            (void)std::snprintf(report, reportCap, "sampleMissing=font_points_over_limit");
            return false;
        }
        xgui::text::TrueTypeFace face;
        xgui::text::FontEngineError err;
        const XgStatus openStatus = face.open(pts->bytes.data(), pts->bytes.size(), &err);
        xgui::text::GlyphOutline outline;
        xgui::text::FontEngineError outlineErr;
        const XgStatus outlineStatus = face.outlineOf(0u, &outline, &outlineErr);
        if (openStatus != XG_OK || outlineStatus != XG_TEXT_TOO_LONG ||
            outlineErr.kind != XG_TEXT_ERROR_LIMIT_EXCEEDED) {
            (void)std::snprintf(report, reportCap,
                                "pointsExpectLimit open=%d outline=%d kind=%u points=%zu",
                                static_cast<int>(openStatus), static_cast<int>(outlineStatus),
                                outlineErr.kind, outline.points.size());
            return false;
        }
    }

    /* ⑤ 版本号非法 ⇒ 必须 XG_TEXT_NO_FONT + BAD_HEADER，且偏移可定位。 */
    {
        const corpus::Sample* bad = FindSample(samples, "font_bad_version");
        if (bad == nullptr) {
            (void)std::snprintf(report, reportCap, "sampleMissing=font_bad_version");
            return false;
        }
        xgui::text::TrueTypeFace face;
        xgui::text::FontEngineError err;
        const XgStatus st = face.open(bad->bytes.data(), bad->bytes.size(), &err);
        if (st != XG_TEXT_NO_FONT || err.kind != XG_TEXT_ERROR_BAD_HEADER || err.byteOffset < 0) {
            (void)std::snprintf(report, reportCap, "badVersionExpectNoFont got=%d kind=%u off=%d",
                                static_cast<int>(st), err.kind, err.byteOffset);
            return false;
        }
    }

    /* ⑥ 缺 cmap ⇒ 必须 XG_TEXT_NO_FONT + TABLE_MISSING。 */
    {
        const corpus::Sample* miss = FindSample(samples, "font_missing_cmap");
        if (miss == nullptr) {
            (void)std::snprintf(report, reportCap, "sampleMissing=font_missing_cmap");
            return false;
        }
        xgui::text::TrueTypeFace face;
        xgui::text::FontEngineError err;
        const XgStatus st = face.open(miss->bytes.data(), miss->bytes.size(), &err);
        if (st != XG_TEXT_NO_FONT || err.kind != XG_TEXT_ERROR_TABLE_MISSING) {
            (void)std::snprintf(report, reportCap, "missingCmapExpectNoFont got=%d kind=%u",
                                static_cast<int>(st), err.kind);
            return false;
        }
    }

    /* ⑦ 语料与落盘文件必须逐字节一致（语料可复现）。 */
    if (!checkCorpusOnDisk(samples, "font", report, reportCap)) {
        return false;
    }

    (void)std::snprintf(report, reportCap,
                        "valid=Ok depthLimit=TooLong pointsLimit=TooLong badVer=NoFont "
                        "missingCmap=NoFont corpusOnDisk=1");
    return true;
}

/// 种子解码：hex 文本 → 原始字节。
bool fontDecodeSeed(const uint8_t* fileBytes, size_t fileSize, std::vector<uint8_t>* payload) {
    return corpus::DecodeHexText(fileBytes, fileSize, payload);
}

/// 靶子专属变异：一半概率只翻转载荷区（**表目录之后**）⇒ sfnt 头与表目录
/// 仍然合法 ⇒ 字体通常仍能打开 ⇒ 解析的"深水区"被真正走到。
bool fontMutate(std::vector<uint8_t>* payload, Rng* rng, Mutation* kind, MutationMark* mark) {
    if (payload == nullptr || rng == nullptr) {
        return false;
    }
    if (rng->below(2u) == 0u && payload->size() > 16u) {
        /* numTables 在 sfnt 头的 +4 处（大端 u16）。 */
        const size_t numTables =
            (static_cast<size_t>((*payload)[4]) << 8) | static_cast<size_t>((*payload)[5]);
        const size_t dirEnd = 12u + 16u * numTables;
        if (dirEnd < payload->size()) {
            if (MutatePayloadFlip(payload, rng, dirEnd, mark)) {
                if (kind != nullptr) {
                    *kind = mark->kind;
                }
                return true;
            }
        }
    }
    return Mutate(payload, rng, kind, mark);
}

/// 靶子描述。
const TargetApi kFontApi = {
    "font",                 /* name */
    "font",                 /* seedDir */
    ".hex",                 /* seedSuffix */
    &fontDecodeSeed,        /* decodeSeed */
    &fontRun,               /* run */
    &fontMutate,            /* mutate */
    &fontNegativeControl,   /* negativeControl */
    &fontSelfCheck,         /* selfCheck */
};

}  // namespace

const TargetApi* FontTarget() {
    return &kFontApi;
}

#if defined(XGUI_FUZZ_LIBFUZZER)
/* libFuzzer 入口（clang + -fsanitize=fuzzer 构建时生效）。
 * ⚠ 本机构无 clang ⇒ 该路径**只交付代码**，未经实跑验证。 */
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    FuzzContext& ctx = LibFuzzerContext();
    CaseStats stats;
    Violation violation;
    uint64_t fingerprint = 0u;
    fontRun(&ctx, data, size, &stats, &violation, &fingerprint);
    if (violation.hit) {
        std::fprintf(stderr, "[XGUI-FUZZ] violation code=%s note=%s\n", violation.code,
                     violation.note);
        std::abort();
    }
    return 0;
}
#endif

}  // namespace fuzz
