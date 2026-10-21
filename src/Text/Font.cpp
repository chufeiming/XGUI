/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Font.cpp
 *  模块:   text（L3 文本与字体） / font（字体描述、度量与可变轴）
 *  职责:   XgFont_* 八个只读查询导出的实现
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **字体是句柄不是结构**：本文件的所有入口都先解析句柄（分区 + 世代号
 *      + 存活标志），悬空即返回 `XG_STALE_HANDLE`，不指向已释放的轮廓数据。
 *
 *      **度量一律以逻辑像素给出，字号是入参**：字体本身不携带字号，度量在
 *      调用时按 `pixelSize` 换算（`unitsPerEm` 为基准）。
 *
 *      **覆盖范围（必须如实声明）**：
 *        · 本层的字体格式是 XGBF1（自研位图字体，见 FontStore.h），**不含
 *          OpenType 表** ⇒
 *          - 可变轴：无 `fvar` ⇒ `XgFont_AskVariations` 恒返回 0 条轴；
 *          - 彩色：无 COLR/CPAL/CBDT/sbix/SVG ⇒ `XgFont_AskColorSource`
 *            恒返回 `XG_GLYPH_COLOR_NONE`；
 *          - 嵌入权限：取自字体字节的 `fsType` 字段（缺失时按"禁止嵌入"的
 *            保守默认处理）。
 *        · `XgFont_AskDesc` 返回的 `sizePx` **恒为 0**：字体不携带字号，
 *          调用方必须自行填入目标字号再交给匹配/排版接口。
 *
 *      **线程亲和**：字体对象绑定创建线程；跨线程访问返回 `XG_WRONG_THREAD`
 *      （Font.h 文件头的"度量表可跨线程只读"指的是**数据不可变**，不是
 *       "允许跨线程调用本层 API"——该口径已列入待裁定清单）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、text/font、
 *          text/internal/fontstore
 *  导出:   XgFont_AskDesc/AskMetrics/AskGlyphId/AskCoverage/AskColorSource/
 *          AskVariations/AskEmbeddingRights/AskErrorInfo
 *  不变量: 覆盖率数组长度与入参 count 一致；失败时不改写 *out
 *  线程:   thread-affine（字体对象绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L3 文本层真实实现）
 *============================================================================*/
#include "XGUI/Text/Font.h"

#include <string.h>

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Thread.h"

#include "Text/Internal/FontStore.h"

namespace {

/// 解析字体句柄并校验线程亲和。
/// @return XG_OK 成功；XG_STALE_HANDLE 悬空；XG_WRONG_THREAD 跨线程。
XgStatus resolveFont(XgFont font, xgui::text::FontFace** outFace) {
    xgui::text::FontFace* face = xgui::text::fontRegistry().resolve(font);
    if (face == nullptr) {
        return XG_STALE_HANDLE;
    }
    if (XgThread_Current() != face->owner) {
        return XG_WRONG_THREAD;
    }
    *outFace = face;
    return XG_OK;
}

}  // namespace

XgStatus XgFont_AskDesc(XgFont font, XgFontDesc* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(resolveFont(font, &face));
    out->family = face->family.c_str();  /* borrowed：指向字体内部存储 */
    out->style = face->style;
    out->weight = face->weight;
    out->stretch = face->stretch;
    out->sizePx = 0.0f;  /* 字体不携带字号（见文件头说明） */
    out->featureBits = 0u;
    out->variationHash = 0u;
    return XG_OK;
}

XgStatus XgFont_AskMetrics(XgFont font, float pixelSize, XgFontMetrics* out) {
    if (out == nullptr || pixelSize <= 0.0f) {
        return XG_BAD_PARAM;
    }
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(resolveFont(font, &face));
    xgui::text::metricsAt(face, pixelSize, out);
    return XG_OK;
}

XgStatus XgFont_AskGlyphId(XgFont font, uint32_t codepoint, uint32_t* outGlyphId) {
    if (outGlyphId == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(resolveFont(font, &face));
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
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(resolveFont(font, &face));
    for (int32_t i = 0; i < count; ++i) {
        outCovered[i] = (xgui::text::findGlyph(face, codepoints[i]) != nullptr) ? 1u : 0u;
    }
    return XG_OK;
}

XgStatus XgFont_AskColorSource(XgFont font, uint32_t glyphId, XgGlyphColorSource* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(resolveFont(font, &face));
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
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(resolveFont(font, &face));
    /* 本层字体格式无 `fvar` 表 ⇒ 非可变字体：成功且 *outCount == 0。 */
    *outCount = 0;
    return XG_OK;
}

XgStatus XgFont_AskEmbeddingRights(XgFont font, uint32_t* outFlags) {
    if (outFlags == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(resolveFont(font, &face));
    *outFlags = face->fsType;
    return XG_OK;
}

XgStatus XgFont_AskErrorInfo(XgFont font, XgTextErrorInfo* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(resolveFont(font, &face));
    out->kind = face->hasError ? face->errorKind : static_cast<uint32_t>(XG_TEXT_ERROR_NONE);
    out->byteOffset = face->hasError ? face->errorOffset : -1;
    out->tableTag = face->hasError && face->errorTag[0] != '\0' ? face->errorTag : nullptr;
    out->codepoint = face->hasError ? face->errorCodepoint : -1;
    return XG_OK;
}
