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
 *          - 彩色：无 COLR/CPAL/CBDT/sbix/SVG ⇒ `XgFont_AskColorSource`
 *            恒返回 `XG_GLYPH_COLOR_NONE`；
 *          - 嵌入权限：取自字体字节的 `fsType` 字段（缺失时按"禁止嵌入"的
 *            保守默认处理）。
 *        · 注入的 TrueType 字体：无 `fvar`/COLR 解析 ⇒ 同样返回 0 条轴与
 *          单色；**下划线/删除线位置未解析** ⇒ 度量里恒为 0。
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
 *============================================================================*/
#include "XGUI/Text/Font.h"

#include <math.h>
#include <string.h>

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Thread.h"

#include "Text/Internal/FontSource.h"
#include "Text/Internal/FontStore.h"

namespace {

/// 解析字体句柄并校验线程亲和（内部公共实现见 FontStore.h）。
/// @return XG_OK 成功；XG_STALE_HANDLE 悬空；XG_WRONG_THREAD 跨线程。
XgStatus resolveFont(XgFont font, xgui::text::FontFace** outFace) {
    return xgui::text::resolveFontFace(font, outFace);
}

/// 解析字体句柄（**两种字体实现统一入口**）。
///
/// 说明：注入字体与库内字体的**槽位空间不相交** ⇒ `resolve` 互不命中 ⇒
/// 这里按"先注入表、后库表"的顺序分流即可，不会出现"两处都能解析"的歧义。
/// @param[in]  font        字体句柄。
/// @param[out] outInjected 注入的 TrueType 字体（可为 nullptr ⇒ 未命中）。
/// @param[out] outFace     库内位图字体（可为 nullptr ⇒ 未命中）。
/// @return XG_OK 成功；XG_STALE_HANDLE 悬空；XG_WRONG_THREAD 跨线程。
XgStatus resolveFontAny(XgFont font, xgui::text::InjectedFont** outInjected,
                        xgui::text::FontFace** outFace) {
    if (outInjected != nullptr) {
        *outInjected = nullptr;
    }
    if (outFace != nullptr) {
        *outFace = nullptr;
    }
    xgui::text::InjectedFont* injected = xgui::text::injectedFonts().resolve(font);
    if (injected != nullptr) {
        if (XgThread_Current() != injected->owner) {
            return XG_WRONG_THREAD;  /* 字体对象绑定创建线程 */
        }
        if (outInjected != nullptr) {
            *outInjected = injected;
        }
        return XG_OK;
    }
    return resolveFont(font, outFace);
}

}  // namespace

XgStatus XgFont_AskDesc(XgFont font, XgFontDesc* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = nullptr;
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(resolveFontAny(font, &injected, &face));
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
    XG_PROPAGATE(resolveFontAny(font, &injected, &face));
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
    XG_PROPAGATE(resolveFontAny(font, &injected, &face));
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
    XG_PROPAGATE(resolveFontAny(font, &injected, &face));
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
    XG_PROPAGATE(resolveFontAny(font, &injected, &face));
    if (injected != nullptr) {
        if (glyphId >= injected->face.numGlyphs()) {
            return XG_RANGE;
        }
        *out = XG_GLYPH_COLOR_NONE;  /* 引擎未解析 COLR/CPAL/CBDT/sbix/SVG */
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
    XG_PROPAGATE(resolveFontAny(font, &injected, &face));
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
    XG_PROPAGATE(resolveFontAny(font, &injected, &face));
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
    XG_PROPAGATE(resolveFontAny(font, &injected, &face));
    if (injected != nullptr) {
        /* 注入字体**打开成功**才被登记 ⇒ 无失败记录。 */
        out->kind = XG_TEXT_ERROR_NONE;
        out->byteOffset = -1;
        out->tableTag = nullptr;
        out->codepoint = -1;
        return XG_OK;
    }
    out->kind = face->hasError ? face->errorKind : static_cast<uint32_t>(XG_TEXT_ERROR_NONE);
    out->byteOffset = face->hasError ? face->errorOffset : -1;
    out->tableTag = face->hasError && face->errorTag[0] != '\0' ? face->errorTag : nullptr;
    out->codepoint = face->hasError ? face->errorCodepoint : -1;
    return XG_OK;
}
