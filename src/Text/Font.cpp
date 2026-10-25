/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Font.cpp
 *  模块:   text（L3 文本与字体） / font（字体描述、度量与可变轴）
 *  职责:   XgFont_* 只读查询导出的实现
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **字体是句柄不是结构**：本文件的所有入口都先解析句柄（分区 + 世代号
 *      + 存活标志），悬空即返回 `XG_STALE_HANDLE`，不指向已释放的轮廓数据。
 *      **度量一律以逻辑像素给出，字号是入参**：字体本身不携带字号，度量在
 *      调用时按 `pixelSize` 换算（`unitsPerEm` 为基准）。
 *      **两种字体实现，一个公共查询面**：① 库内位图字体（XGBF1，字体库
 *      派生）；② 宿主注入的 TrueType 字体（独立实例，见 FontSource.h）。
 *      两者**槽位空间不相交** ⇒ 句柄不会互相假命中；本文件按句柄分流，
 *      对上层是同一套 `XgFont_Ask*` 语义。
 *
 *      **覆盖范围（必须如实声明）**：
 *        · 库内字体格式是 XGBF1（自研位图字体，见 FontStore.h），**不含
 *          OpenType 表** ⇒
 *          - 可变轴：无 `fvar` ⇒ `XgFont_AskVariations` 恒返回 0 条轴；
 *          - 彩色：无 COLR/CPAL/CBDT/CBLC ⇒ `XgFont_AskColorSource`
 *            恒返回 `XG_GLYPH_COLOR_NONE`；
 *          - 嵌入权限：取自字体字节的 `fsType` 字段（缺失时按"禁止嵌入"的
 *            保守默认处理）。
 *        · 注入的 TrueType 字体：可变轴仍无 `fvar` 解析 ⇒ 0 条轴；
 *          **下划线/删除线位置未解析** ⇒ 度量里恒为 0；**彩色已解析**
 *          （COLR v0 / CPAL / CBDT+CBLC）⇒ `XgFont_AskColorSource` 如实回答
 *          `LAYERS` / `BITMAP` / `NONE`（彩色资源的**取用**在
 *          `XgGlyph_AskColor*` 那组接口上，见 Glyph.h）。
 *        · `XgFont_AskDesc` 返回的 `sizePx` **恒为 0**：字体不携带字号，
 *          调用方必须自行填入目标字号再交给匹配/排版接口。
 *
 *      **线程亲和**：字体对象绑定创建线程；跨线程访问返回 `XG_WRONG_THREAD`
 *      （Font.h 文件头的"度量表可跨线程只读"指的是**数据不可变**，不是
 *       "允许跨线程调用本层 API"——该口径已列入待裁定清单）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、text/font、
 *          text/internal/fontstore、text/internal/fontsource
 *  导出:   XgFont_AskDesc/AskMetrics/AskGlyphId/AskCoverage/AskColorSource/
 *          AskVariations/AskEmbeddingRights/AskErrorInfo
 *  不变量: 覆盖率数组长度与入参 count 一致；失败时不改写 *out
 *  线程:   thread-affine（字体对象绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L3 文本层真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-23  rev3  **宿主注入字体（TrueType）接入公共查询面**（批次 6
 *                      议题一）：句柄解析按"注入字体 / 库内字体"分流 ⇒ 同一套
 *                      `XgFont_Ask*` 对两者都可用；度量/字形号/覆盖/彩色/
 *                      可变轴/嵌入权限/错误信息按各自数据源如实给出。
 *      2026-10-25  rev4  **彩色字体（COLR/CBDT）**：`XgFont_AskColorSource`
 *                      对注入的 TrueType 字体**如实回答**彩色来源
 *                      （`LAYERS` / `BITMAP` / `NONE`）；彩色表结构非法 ⇒
 *                      **响亮失败**（`XG_TEXT_FONT_PARSE` / `XG_TEXT_FONT_LIMIT`）
 *                      且**不写出参**；COLR v1（Paint 子文法，本波未实现）⇒
 *                      MILD 的 `XG_UNSUPPORTED`。
 *============================================================================*/
#include "XGUI/Text/Font.h"

#include <math.h>
#include <string.h>

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Thread.h"

#include "Text/Internal/FontSource.h"
#include "Text/Internal/FontStore.h"

XgStatus XgFont_AskDesc(XgFont font, XgFontDesc* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = nullptr;
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(xgui::text::resolveFontAny(font, &injected, &face));
    if (injected != nullptr) {
        out->family = injected->face.familyName().c_str();  /* borrowed */
        out->style = (injected->face.italicAngle() != 0.0) ? XG_FONT_STYLE_ITALIC
                                                           : XG_FONT_STYLE_NORMAL;
        out->weight = xgui::text::weightFromClass(injected->face.weightClass());
        out->stretch = XG_FONT_STRETCH_NORMAL;  /* TrueType 宽度类未解析 */
    } else {
        out->family = face->family.c_str();  /* borrowed：指向字体内部存储 */
        out->style = face->style;
        out->weight = face->weight;
        out->stretch = face->stretch;
    }
    out->sizePx = 0.0f;  /* 字体不携带字号（见文件头说明） */
    out->featureBits = 0u;
    out->variationHash = 0u;
    return XG_OK;
}

XgStatus XgFont_AskMetrics(XgFont font, float pixelSize, XgFontMetrics* out) {
    if (out == nullptr || pixelSize <= 0.0f) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = nullptr;
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(xgui::text::resolveFontAny(font, &injected, &face));
    if (injected != nullptr) {
        const uint32_t unitsPerEm = injected->face.unitsPerEm();
        const float scale = pixelSize / static_cast<float>(unitsPerEm);
        /* 度量契约要求 ascent/descent 为**正值幅度**（hhea 里 descent 是负数）
           ⇒ 取绝对值，不把畸形字体的符号直接传给上层。 */
        out->ascent = fabsf(static_cast<float>(injected->face.ascender())) * scale;
        out->descent = fabsf(static_cast<float>(injected->face.descender())) * scale;
        out->lineGap = fabsf(static_cast<float>(injected->face.lineGap())) * scale;
        out->underlinePosition = 0.0f;   /* TrueType 的 post 表未解析 */
        out->underlineThickness = 0.0f;
        out->strikeoutPosition = 0.0f;
        out->strikeoutThickness = 0.0f;
        out->emSize = pixelSize;
        out->unitsPerEm = unitsPerEm;
        out->glyphCount = static_cast<int32_t>(injected->face.numGlyphs());
        return XG_OK;
    }
    xgui::text::metricsAt(face, pixelSize, out);
    return XG_OK;
}

XgStatus XgFont_AskGlyphId(XgFont font, uint32_t codepoint, uint32_t* outGlyphId) {
    if (outGlyphId == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = nullptr;
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(xgui::text::resolveFontAny(font, &injected, &face));
    if (injected != nullptr) {
        uint32_t glyphId = 0u;
        if (!injected->face.glyphForCodepoint(codepoint, &glyphId)) {
            return XG_TEXT_GLYPH_MISSING;  /* 不写 *outGlyphId：调用方据此回退 */
        }
        *outGlyphId = glyphId;
        return XG_OK;
    }
    const xgui::text::GlyphEntry* entry = xgui::text::findGlyph(face, codepoint);
    if (entry == nullptr) {
        return XG_TEXT_GLYPH_MISSING;  /* 不写 *outGlyphId：调用方据此回退 */
    }
    *outGlyphId = entry->glyphIndex;
    return XG_OK;
}

XgStatus XgFont_AskCoverage(XgFont font, const uint32_t* codepoints, int32_t count,
                             uint8_t* outCovered) {
    if (codepoints == nullptr || outCovered == nullptr || count <= 0) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = nullptr;
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(xgui::text::resolveFontAny(font, &injected, &face));
    for (int32_t i = 0; i < count; ++i) {
        if (injected != nullptr) {
            uint32_t glyphId = 0u;
            outCovered[i] = injected->face.glyphForCodepoint(codepoints[i], &glyphId) ? 1u : 0u;
        } else {
            outCovered[i] = (xgui::text::findGlyph(face, codepoints[i]) != nullptr) ? 1u : 0u;
        }
    }
    return XG_OK;
}

XgStatus XgFont_AskColorSource(XgFont font, uint32_t glyphId, XgGlyphColorSource* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = nullptr;
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(xgui::text::resolveFontAny(font, &injected, &face));
    if (injected != nullptr) {
        /* 注入的 TrueType 字体：按 COLR/CPAL/CBDT/CBLC 的实际内容如实回答。 */
        XgGlyphColorSource source = XG_GLYPH_COLOR_NONE;
        xgui::text::FontEngineError err;
        const XgStatus st = injected->face.colorSourceOf(glyphId, &source, &err);
        if (st != XG_OK) {
            /* 失败不写出参：*out 保持调用方原值。 */
            if (st == XG_RANGE) {
                /* ★ 调用方传了越界字形号 ⇒ 原样透传 `XG_RANGE`（**不是**字体损坏）。
                   混报 `XG_TEXT_FONT_PARSE` 会让调用方以为"重试也没用"。 */
                return XG_RANGE;
            }
            if (err.unsupported) {
                return XG_UNSUPPORTED;  /* COLR v1 等"能力缺失"（MILD） */
            }
            return (err.kind == XG_TEXT_ERROR_LIMIT_EXCEEDED) ? XG_TEXT_FONT_LIMIT
                                                             : XG_TEXT_FONT_PARSE;
        }
        *out = source;
        return XG_OK;
    }
    if (static_cast<size_t>(glyphId) >= face->glyphs.size()) {
        return XG_RANGE;
    }
    *out = face->colorSource;  /* 本层字体格式无彩色表 ⇒ 恒为 NONE */
    return XG_OK;
}

XgStatus XgFont_AskVariations(XgFont font, XgFontVariation* out, int32_t max,
                               int32_t* outCount) {
    if (out == nullptr || outCount == nullptr || max < 0) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = nullptr;
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(xgui::text::resolveFontAny(font, &injected, &face));
    /* 本层字体格式无 `fvar` 表（库内位图字体与注入的 TrueType 都一样）
       ⇒ 非可变字体：成功且 *outCount == 0。 */
    *outCount = 0;
    return XG_OK;
}

XgStatus XgFont_AskEmbeddingRights(XgFont font, uint32_t* outFlags) {
    if (outFlags == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = nullptr;
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(xgui::text::resolveFontAny(font, &injected, &face));
    if (injected != nullptr) {
        *outFlags = injected->face.fsType();
        return XG_OK;
    }
    *outFlags = face->fsType;
    return XG_OK;
}

XgStatus XgFont_AskErrorInfo(XgFont font, XgTextErrorInfo* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = nullptr;
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(xgui::text::resolveFontAny(font, &injected, &face));
    if (injected != nullptr) {
        /* 注入字体**打开成功**才被登记 ⇒ 打开阶段没有失败记录；
           但**彩色表是惰性解析**的 ⇒ 失败可能发生在第一次彩色查询时 ⇒
           这里把"最近一次彩色表失败"如实报出（12 篇 §3「失败可定位」）。 */
        const xgui::text::FontEngineError& cerr = injected->face.colorError();
        const bool locatable = !cerr.unsupported && cerr.kind != XG_TEXT_ERROR_NONE;
        out->kind = locatable ? cerr.kind : static_cast<uint32_t>(XG_TEXT_ERROR_NONE);
        out->byteOffset = locatable ? cerr.byteOffset : -1;
        out->tableTag =
            (locatable && cerr.tableTag[0] != '\0') ? cerr.tableTag : nullptr;
        out->codepoint = -1;
        return XG_OK;
    }
    out->kind = face->hasError ? face->errorKind : static_cast<uint32_t>(XG_TEXT_ERROR_NONE);
    out->byteOffset = face->hasError ? face->errorOffset : -1;
    out->tableTag = face->hasError && face->errorTag[0] != '\0' ? face->errorTag : nullptr;
    out->codepoint = face->hasError ? face->errorCodepoint : -1;
    return XG_OK;
}
