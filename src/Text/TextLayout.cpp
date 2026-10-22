/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TextLayout.cpp
 *  模块:   text（L3 文本与字体） / textlayout（段落排版与行盒）
 *  职责:   排版器的创建/销毁/排版/行盒与 run 查询/位置互转/度量/字符串视图
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **排版是不可变快照**：一次排版产出的行盒与字形 run 在下次排版前不变
 *      （行盒不可变，06 篇 §7.1）；偏移单位只有一种——内部一律用 UTF-8 字节
 *      偏移；换行符归一由开关控制——`XgTextLayoutParams.normalizeNewlines`
 *      非 0 时才把 `CRLF` 与裸 `CR` 折成 `LF`（表见 06 篇 §8.1），默认关
 *      （归一应在 L7 边界由调用方做，见 D-18）：归一会改文本长度，故开关打开时
 *      本层暴露的偏移才是归一后的偏移。
 *
 *      **排版管线（与 06 篇 §1.1 一致）**：强制断行先切段（UAX #14 LB4/LB5：
 *      `LF`/`CR` 各算一次断行、`CRLF` 只算一次——BiDi 是段落级分析，断行
 *      符必须在 BiDi 之前切段）→ 每段各自 BiDi（方向 run）→ 断行（UAX #14 +
 *      最优组合）→ 分段（按方向 run × 脚本切分）→ 整形（字符 → 字形）；各段的
 *      行盒顺序拼接 ⇒ 多行文本不再被排成一行。分段是双向 + 脚本的交集：同一行
 *      里不同脚本用不同字体（回退链按脚本分链，06 篇 §3.3）。run 内的簇是整
 *      段输入文本的绝对偏移：run 覆盖输入文本的一个区间（`logicalBegin`..
 *      `logicalEnd`），故其 `clusters` 是该区间的字节偏移（整形层的 `clusters`
 *      是片段内偏移——两层口径不同，各按自己的契约）；断行字节不参与整形（不
 *      产生字形），但计入前一段末行的逻辑区间（行盒首尾相接、覆盖整段输入
 *      区间）。
 *
 *      **RTL 的覆盖范围**：本层把 RTL 行的 run 从右往左摆放；但 run 内的字形仍
 *      保持逻辑序（`clusters` 非递减是整形层的硬不变量）⇒ run 内的视觉顺序由
 *      渲染期按行方向翻转（字符级镜像同理，06 篇 §6.3）。线程亲和：排版器绑定
 *      创建线程，跨线程访问返回 `XG_WRONG_THREAD`；快照本身是 immutable 数据，
 *      但入口按亲和性把守。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、core/diag、
 *          text/textlayout、text/fontdb、text/bidi、text/shaping,
 *          text/linebreak、text/internal/fontstore、text/internal/unicode
 *  导出:   XgTextLayout_Create/Close/Layout/AskLine/AskRun/IndexToPosition/
 *          PositionToIndex/Measure、XgText_AppendRun/AskMetricVersion/Validate/
 *          AskStretchScale、XgString_Assign/Copy/AskLength
 *  不变量: 行盒的 logicalBegin 严格递增；返回的 run 数与结果中的 runCount 一致；
 *          位置反查返回的偏移落在文本范围内且位于字素簇边界
 *  线程:   thread-affine（排版器绑定创建线程；结果快照为 immutable 数据）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架落盘（L3 文本层真实实现批次）
 *      2026-10-21  rev2  真实实现（BiDi→断行→分段→整形管线 + 位置互转）
 *      2026-10-23  rev3  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *      2026-10-23  rev4  换行归一改为开关口径（Measure 默认关）+ 盒式头订正（D-18）
 *      2026-10-23  rev5  强制断行落地：按 LF/CR/CRLF 切段后逐段排版（D-19）
 *============================================================================*/
#include "XGUI/Text/TextLayout.h"

#include <string.h>

#include <string>
#include <vector>

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

#include "Text/Internal/FontStore.h"
#include "Text/Internal/Unicode.h"

/// 排版器对象（公共头以 `typedef struct XgTextLayout XgTextLayout` 声明了
/// 不透明类型 ⇒ 此处补全它；由 XgMem 分配，**owned** 所有权）。
/// ⚠ **全为 POD**：故可用 `XgMem_Alloc` + `memset` 起生命周期。
/// ⚠ **必须定义在全局作用域**（不能放匿名命名空间）：否则与公共头的
///   `::XgTextLayout` 别名同名 ⇒ 歧义（编译器报 "reference is ambiguous"）。
struct XgTextLayout {
    XgThreadId  owner;         ///< 亲和线程
    XgFontDb*   db;            ///< 字体库（**不持有**所有权：宿主保证其生命周期）
    XgArena*    arena;         ///< 快照 arena（行盒/run 数组在此）
    XgLineBox*  lines;         ///< arena-scoped：行盒快照
    int32_t     lineCount;     ///< 行数
    XgGlyphRun* runs;          ///< arena-scoped：字形 run 快照
    int32_t     runCount;      ///< run 数
    float*      runOriginX;    ///< arena-scoped：每个 run 的行内 x 原点
    int32_t*    runLine;       ///< arena-scoped：每个 run 所属的行下标
    int32_t     textBytes;     ///< 归一化后的文本字节数
    bool        hasSnapshot;   ///< 是否已排版
};

namespace {

/// 排版器的字符切分表（内部模型：脚本分段用）。
struct CharSlice {
    int32_t offset;    ///< 字符起始字节偏移
    int32_t length;    ///< 字符字节长度
    uint32_t codepoint;///< 码点（判硬换行用）
    uint8_t script;    ///< XgShapingScript
};

/// 排版产物（内部模型：本次排版的全部结果）。
struct LayoutOutput {
    std::vector<XgLineBox> lines;    ///< 行盒
    std::vector<XgGlyphRun> runs;    ///< 字形 run
    std::vector<float>    runOriginX;///< 每个 run 在行内的 x 原点
    std::vector<int32_t>  runLine;   ///< 每个 run 所属的行下标
    float width = 0.0f;              ///< 最宽行的宽度
    float ascent = 0.0f;             ///< 全段最大 ascent
    float descent = 0.0f;            ///< 全段最大 descent
    int32_t glyphCount = 0;          ///< 字形总数
};

/// 度量回调的上下文（断行模块的宽度来源）。
struct MeasureContext {
    const char* text;
    int32_t bytes;
    const xgui::text::FontFace* face;
    float pixelSize;
};

/// 断行用的宽度测量回调：区间不在字符边界上 ⇒ 返回非 0（"此处不可断"）。
int32_t measureCallback(void* user, int32_t logicalBegin, int32_t logicalEnd,
                        float* outWidth) {
    const MeasureContext* ctx = static_cast<const MeasureContext*>(user);
    if (ctx == nullptr || outWidth == nullptr) {
        return 1;
    }
    if (!xgui::text::measureRange(ctx->face, ctx->text, ctx->bytes, logicalBegin, logicalEnd,
                                  ctx->pixelSize, outWidth)) {
        return 1;
    }
    return 0;
}

/// 换行符归一：`CRLF` 与裸 `CR` 折成 `LF`。
std::string normalizeNewlines(const char* text, int32_t bytes) {
    std::string out;
    out.reserve(static_cast<size_t>(bytes));
    for (int32_t i = 0; i < bytes; ++i) {
        const char c = text[i];
        if (c == '\r') {
            if (i + 1 < bytes && text[i + 1] == '\n') {
                ++i;  /* CRLF ⇒ 一个 LF */
            }
            out.push_back('\n');
            continue;
        }
        out.push_back(c);
    }
    return out;
}

/// 段落（强制断行切出的文本段；内部模型）。
struct Paragraph {
    int32_t begin;     ///< 内容起始字节偏移（相对整段输入文本）
    int32_t end;       ///< 内容结束字节偏移（不含其后的断行序列）
    int32_t breakLen;  ///< 其后断行序列的字节数（LF=1 / CR=1 / CRLF=2；无则 0）
};

/// 按强制断行切段（UAX #14 LB4/LB5）：`LF` / `CR` 各算一次断行，`CRLF` 只算
/// 一次（LB5：CRLF 是一个断行序列，不是两个）。
/// @note 断行字节恒为 ASCII ⇒ 按字节扫描不会切进多字节序列内部。
/// @note 段数 = 断行数 + 1 ⇒ 文本末尾的断行会多切出一个**空段**（⇒ 一行）。
void splitParagraphs(const char* text, int32_t bytes, std::vector<Paragraph>* out) {
    out->clear();
    int32_t contentBegin = 0;
    int32_t pos = 0;
    while (pos < bytes) {
        const char c = text[pos];
        int32_t breakLen = 0;
        if (c == '\r') {
            breakLen = 1;
            if (pos + 1 < bytes && text[pos + 1] == '\n') {
                breakLen = 2;  /* CRLF ⇒ 一次断行 */
            }
        } else if (c == '\n') {
            breakLen = 1;
        }
        if (breakLen > 0) {
            Paragraph para;
            para.begin = contentBegin;
            para.end = pos;
            para.breakLen = breakLen;
            out->push_back(para);
            pos += breakLen;
            contentBegin = pos;
            continue;
        }
        ++pos;
    }
    Paragraph tail;
    tail.begin = contentBegin;
    tail.end = bytes;
    tail.breakLen = 0;
    out->push_back(tail);
}

/// 把文本切成字符表（脚本分段用）。
bool sliceChars(const char* text, int32_t bytes, std::vector<CharSlice>* out) {
    int32_t pos = 0;
    while (pos < bytes) {
        xgui::text::DecodedChar ch;
        if (!xgui::text::decodeUtf8(text, bytes, pos, &ch)) {
            return false;
        }
        CharSlice slice;
        slice.offset = ch.offset;
        slice.length = ch.length;
        slice.codepoint = ch.codepoint;
        slice.script = xgui::text::scriptOf(ch.codepoint);
        out->push_back(slice);
        pos += ch.length;
    }
    return true;
}

/// 字体是否覆盖整个区间（逐字符查覆盖率）。
bool fontCovers(const xgui::text::FontFace* face, const char* text, int32_t bytes,
                int32_t begin, int32_t end) {
    if (face == nullptr) {
        return false;
    }
    int32_t pos = begin;
    while (pos < end) {
        xgui::text::DecodedChar ch;
        if (!xgui::text::decodeUtf8(text, bytes, pos, &ch)) {
            return false;
        }
        if (xgui::text::findGlyph(face, ch.codepoint) == nullptr) {
            return false;
        }
        pos += ch.length;
    }
    return true;
}

/// 为一个区间选字体：主字体优先，不覆盖则沿回退链下探。
/// @return XG_OK 成功；XG_TEXT_NO_FONT 回退链耗尽（无字体覆盖该区间）。
XgStatus pickFontForRange(const XgFontFallbackChain* chain, XgHandle primary,
                           const char* text, int32_t bytes, int32_t begin, int32_t end,
                           XgHandle* outFont) {
    xgui::text::FontFace* primaryFace = xgui::text::fontRegistry().resolve(primary);
    if (fontCovers(primaryFace, text, bytes, begin, end)) {
        *outFont = primary;
        return XG_OK;
    }
    for (uint32_t i = 0; i < chain->fontCount; ++i) {
        xgui::text::FontFace* face = xgui::text::fontRegistry().resolve(chain->fonts[i]);
        if (face == nullptr) {
            continue;
        }
        if (fontCovers(face, text, bytes, begin, end)) {
            *outFont = chain->fonts[i];
            return XG_OK;
        }
    }
    return XG_TEXT_NO_FONT;  /* 回退链耗尽 */
}

/// 排版管线（**单个段落**）：BiDi → 断行 → 分段 → 整形。
/// @param[in]     db        字体库。
/// @param[in]     paraText  段落内容（UTF-8；**不含**其后的断行序列）。
/// @param[in]     paraBytes 段落内容字节数（0 = 空段落）。
/// @param[in]     params    排版参数。
/// @param[in]     arena     分配域（整形结果数组在此）。
/// @param[in]     absBegin  段落内容在**整段输入文本**中的起始偏移。
/// @param[in]     breakLen  段后断行序列字节数（并入本段末行的逻辑区间）。
/// @param[in]     lineBase  本段首行在全局行序中的下标。
/// @param[in,out] yCursor   本段首行的 y 原点（出参 = 本段末行之后的 y）。
/// @param[out]    out       排版产物（行盒与 run **追加**到其中）。
/// @return XG_OK 成功；XG_TEXT_ENCODING/XG_TEXT_TOO_LONG/XG_TEXT_NO_FONT/
///         XG_TEXT_GLYPH_MISSING/XG_OOM/XG_TEXT_LAYOUT_LIMIT 等。
XgStatus layoutOneParagraph(XgFontDb* db, const char* paraText, int32_t paraBytes,
                             const XgTextLayoutParams* params, XgArena* arena,
                             int32_t absBegin, int32_t breakLen, int32_t lineBase,
                             float* yCursor, LayoutOutput* out) {
    /* ── ① 方向分析（UAX #9；**段落级**——空段落无方向可言） ───────────────── */
    XgBidiPara para;
    memset(&para, 0, sizeof(para));
    if (paraBytes > 0) {
        XgBidiParams bidiParams;
        memset(&bidiParams, 0, sizeof(bidiParams));
        bidiParams.structSize = static_cast<int32_t>(sizeof(XgBidiParams));
        bidiParams.explicitLevel = -1;
        if (params->direction != 0xFFu) {
            bidiParams.explicitLevel = (params->direction == XG_TEXT_DIR_RTL) ? 1 : 0;
        }
        XG_PROPAGATE(XgBidi_Analyze(paraText, paraBytes, &bidiParams, &para, arena));
    }

    /* ── ② 主字体 + 回退链 ───────────────────────────────────────────────── */
    XgHandle primary = XG_HANDLE_NULL;
    const XgStatus matched = XgFontDb_Match(db, params->font, &primary);
    if (matched != XG_OK) {
        return (matched == XG_TEXT_NO_FONT) ? XG_TEXT_NO_FONT : matched;
    }
    xgui::text::FontFace* primaryFace = xgui::text::fontRegistry().resolve(primary);
    if (primaryFace == nullptr) {
        return XG_TEXT_NO_FONT;
    }
    const char* language = (params->language != nullptr) ? params->language : "";
    const uint32_t localeHash = xgui::text::hashBytes(
        reinterpret_cast<const uint8_t*>(language), strlen(language));
    XgFontFallbackChain chain;
    memset(&chain, 0, sizeof(chain));
    XG_PROPAGATE(XgFontDb_BuildFallbackChain(db, localeHash, params->font, arena, &chain));

    float y = *yCursor;

    /* ── ②' 空段落 ⇒ 一个**空行**（强制断行之间的空段不丢行） ─────────────── */
    if (paraBytes <= 0) {
        /* 行高取**主字体的度量**（与整形层同一算法 ⇒ 空行与文本行等高）。 */
        XgFontMetrics metrics;
        memset(&metrics, 0, sizeof(metrics));
        xgui::text::metricsAt(primaryFace, primaryFace->sizePx, &metrics);
        const float emptyAscent = metrics.ascent;
        const float emptyDescent = metrics.descent;
        XgLineBox box;
        memset(&box, 0, sizeof(box));
        box.logicalBegin = absBegin;
        box.logicalEnd = absBegin + breakLen;  /* 断行字节计入本行（行盒首尾相接） */
        box.width = 0.0f;
        box.ascent = emptyAscent;
        box.descent = emptyDescent;
        box.leading = 0.0f;
        box.baseline = emptyAscent;
        box.minX = 0.0f;
        box.minY = y;
        box.maxX = 0.0f;
        box.maxY = y + emptyAscent + emptyDescent;
        box.runCount = 0;
        box.direction = (params->direction == XG_TEXT_DIR_RTL)
                            ? static_cast<uint8_t>(XG_TEXT_DIR_RTL)
                            : static_cast<uint8_t>(XG_TEXT_DIR_LTR);
        out->lines.push_back(box);
        if (emptyAscent > out->ascent) {
            out->ascent = emptyAscent;
        }
        if (emptyDescent > out->descent) {
            out->descent = emptyDescent;
        }
        *yCursor = y + emptyAscent + emptyDescent;
        return XG_OK;
    }

    /* ── ③ 断行（UAX #14 + 最优组合） ─────────────────────────────────────── */
    MeasureContext measureCtx;
    measureCtx.text = paraText;
    measureCtx.bytes = paraBytes;
    measureCtx.face = primaryFace;
    measureCtx.pixelSize = params->font->sizePx;
    XgLineBreakParams lbParams;
    memset(&lbParams, 0, sizeof(lbParams));
    lbParams.structSize = static_cast<int32_t>(sizeof(XgLineBreakParams));
    lbParams.maxWidth = static_cast<int32_t>(params->maxWidth);
    lbParams.minWidth = 0;
    lbParams.measure = measureCallback;
    lbParams.measureUser = &measureCtx;
    lbParams.direction = static_cast<uint8_t>(para.paraLevel & 1u);
    /* 两段式：先问需要多少行，再按容量取（避免按上限预分配）。 */
    XgLineBox probe;
    memset(&probe, 0, sizeof(probe));
    int32_t lineCount = 0;
    XgStatus split = XgLineBreak_Split(&para, &lbParams, arena, &probe, 0, &lineCount);
    if (split != XG_OK && split != XG_OVERFLOW) {
        return split;
    }
    if (lineCount <= 0) {
        return XG_TEXT_LAYOUT_LIMIT;
    }
    if (lineCount > XG_TEXT_MAX_LINES) {
        return XG_TEXT_LAYOUT_LIMIT;
    }
    std::vector<XgLineBox> lineBuf(static_cast<size_t>(lineCount));
    split = XgLineBreak_Split(&para, &lbParams, arena, lineBuf.data(), lineCount, &lineCount);
    if (split != XG_OK) {
        return split;
    }

    /* ── ④ 分段（方向 run × 脚本） ───────────────────────────────────────── */
    std::vector<CharSlice> slices;
    if (!sliceChars(paraText, paraBytes, &slices)) {
        return XG_TEXT_ENCODING;
    }
    const bool rtl = (para.paraLevel & 1u) != 0u;

    XgShapingParams shapeParams;
    memset(&shapeParams, 0, sizeof(shapeParams));
    shapeParams.structSize = static_cast<int32_t>(sizeof(XgShapingParams));
    shapeParams.featureCount = params->featureCount;
    shapeParams.features = params->features;
    shapeParams.language = params->language;
    shapeParams.clusterLevel = params->clusterLevel;
    shapeParams.normalize = params->normalize;
    shapeParams.stretchScale = (params->stretchScale > 0.0f) ? params->stretchScale : 1.0f;

    /* 整形一个分段：选字体 → 整形 → 落成一个 run（簇偏移转成整段输入文本绝对）。 */
    const auto emitSegment = [&](int32_t begin, int32_t end, uint8_t script, uint8_t direction,
                                 int32_t lineIndex, float* outWidth, float* outAscent,
                                 float* outDescent) -> XgStatus {
        if (end <= begin) {
            return XG_OK;
        }
        XgHandle segFont = XG_HANDLE_NULL;
        XG_PROPAGATE(pickFontForRange(&chain, primary, paraText, paraBytes, begin, end, &segFont));
        shapeParams.script = script;
        shapeParams.direction = direction;
        XgGlyphRun shaped;
        memset(&shaped, 0, sizeof(shaped));
        XG_PROPAGATE(XgShaping_Shape(segFont, paraText + begin, end - begin, &shapeParams, &shaped,
                                     arena));
        /* 簇偏移：片段内 ⇒ 段落内 ⇒ 整段输入文本绝对。 */
        XgGlyphRun run = shaped;
        if (shaped.glyphCount > 0 && shaped.clusters != nullptr) {
            void* mem = nullptr;
            XG_PROPAGATE(XgArena_Alloc(
                arena, static_cast<size_t>(shaped.glyphCount) * sizeof(int32_t), &mem));
            int32_t* clusters = static_cast<int32_t*>(mem);
            for (int32_t i = 0; i < shaped.glyphCount; ++i) {
                clusters[i] = shaped.clusters[i] + begin + absBegin;
            }
            run.clusters = clusters;
        }
        run.logicalBegin = begin + absBegin;
        run.logicalEnd = end + absBegin;
        out->runs.push_back(run);
        out->runOriginX.push_back(0.0f);
        out->runLine.push_back(lineBase + lineIndex);
        *outWidth += run.advance;
        if (run.ascent > *outAscent) {
            *outAscent = run.ascent;
        }
        if (run.descent > *outDescent) {
            *outDescent = run.descent;
        }
        out->glyphCount += run.glyphCount;
        return XG_OK;
    };

    for (int32_t lineIndex = 0; lineIndex < lineCount; ++lineIndex) {
        const XgLineBox& line = lineBuf[static_cast<size_t>(lineIndex)];
        const size_t firstRun = out->runs.size();
        float lineAscent = 0.0f;
        float lineDescent = 0.0f;
        float lineWidth = 0.0f;

        int32_t pos = line.logicalBegin;
        while (pos < line.logicalEnd) {
            /* 找到 pos 所在的方向 run */
            int32_t dirIndex = -1;
            for (int32_t r = 0; r < para.runCount; ++r) {
                if (pos >= para.runs[r].logicalBegin && pos < para.runs[r].logicalEnd) {
                    dirIndex = r;
                    break;
                }
            }
            if (dirIndex < 0) {
                break;
            }
            int32_t dirEnd = para.runs[dirIndex].logicalEnd;
            if (dirEnd > line.logicalEnd) {
                dirEnd = line.logicalEnd;
            }
            const uint8_t level = para.runs[dirIndex].level;
            const uint8_t direction = static_cast<uint8_t>(level & 1u);
            /* 方向 run 内再按脚本切分（COMMON 归入当前分段；硬换行不参与整形）。 */
            int32_t segBegin = -1;
            uint8_t segScript = XG_SCRIPT_COMMON;
            int32_t scan = pos;
            while (scan < dirEnd) {
                size_t sliceIndex = 0;
                while (sliceIndex < slices.size() && slices[sliceIndex].offset < scan) {
                    ++sliceIndex;
                }
                if (sliceIndex >= slices.size()) {
                    break;
                }
                const CharSlice& slice = slices[sliceIndex];
                if (slice.codepoint == 0x0Au || slice.codepoint == 0x0Du) {
                    /* 硬换行：结束当前分段，换行符本身**不整形**（字体也不覆盖它）。 */
                    if (segBegin >= 0) {
                        XG_PROPAGATE(emitSegment(segBegin, scan, segScript, direction, lineIndex,
                                                 &lineWidth, &lineAscent, &lineDescent));
                        segBegin = -1;
                    }
                    scan += slice.length;
                    continue;
                }
                if (segBegin < 0) {
                    segBegin = scan;
                    segScript = slice.script;
                } else if (slice.script != segScript) {
                    const bool commonJoins = (slice.script == XG_SCRIPT_COMMON);
                    const bool commonLeaves = (segScript == XG_SCRIPT_COMMON);
                    if (!commonJoins || commonLeaves) {
                        XG_PROPAGATE(emitSegment(segBegin, scan, segScript, direction, lineIndex,
                                                 &lineWidth, &lineAscent, &lineDescent));
                        segBegin = scan;
                        segScript = slice.script;
                    }
                }
                scan += slice.length;
            }
            if (segBegin >= 0) {
                XG_PROPAGATE(emitSegment(segBegin, scan, segScript, direction, lineIndex,
                                         &lineWidth, &lineAscent, &lineDescent));
            }
            pos = dirEnd;
        }

        /* 行内 run 的摆放：LTR 从左往右，RTL 从右往左 */
        const size_t runCount = out->runs.size() - firstRun;
        float cursor = 0.0f;
        for (size_t k = 0; k < runCount; ++k) {
            const size_t index = firstRun + k;
            if (rtl) {
                out->runOriginX[index] = lineWidth - cursor - out->runs[index].advance;
            } else {
                out->runOriginX[index] = cursor;
            }
            cursor += out->runs[index].advance;
        }

        XgLineBox box = line;
        /* 偏移：段内相对 ⇒ 整段输入文本绝对；本段末行并入断行序列（行盒首尾
         * 相接、覆盖整段输入区间）。 */
        box.logicalBegin = line.logicalBegin + absBegin;
        box.logicalEnd = line.logicalEnd + absBegin;
        if (lineIndex + 1 == lineCount) {
            box.logicalEnd += breakLen;
        }
        box.ascent = lineAscent;
        box.descent = lineDescent;
        box.leading = 0.0f;
        box.baseline = lineAscent;
        box.width = lineWidth;
        box.minX = 0.0f;
        box.minY = y;
        box.maxX = lineWidth;
        box.maxY = y + lineAscent + lineDescent;
        box.runCount = static_cast<int32_t>(runCount);
        box.direction = static_cast<uint8_t>(para.paraLevel & 1u);
        out->lines.push_back(box);

        if (lineWidth > out->width) {
            out->width = lineWidth;
        }
        if (lineAscent > out->ascent) {
            out->ascent = lineAscent;
        }
        if (lineDescent > out->descent) {
            out->descent = lineDescent;
        }
        y += lineAscent + lineDescent;
    }
    *yCursor = y;
    return XG_OK;
}

/// 排版管线入口：**强制断行切段** → 每段各自 BiDi → 断行 → 分段 → 整形。
/// @param[in]  db      字体库。
/// @param[in]  text    整段输入文本（UTF-8；可含强制断行字节）。
/// @param[in]  bytes   字节数。
/// @param[in]  params  排版参数。
/// @param[in]  arena   分配域（整形结果数组在此）。
/// @param[out] out     排版产物（**整体覆盖**）。
/// @return XG_OK 成功；XG_TEXT_NO_FONT/XG_TEXT_GLYPH_MISSING/XG_OOM/
///         XG_TEXT_LAYOUT_LIMIT 等。
XgStatus layoutText(XgFontDb* db, const char* text, int32_t bytes,
                     const XgTextLayoutParams* params, XgArena* arena, LayoutOutput* out) {
    out->lines.clear();
    out->runs.clear();
    out->runOriginX.clear();
    out->runLine.clear();
    out->width = 0.0f;
    out->ascent = 0.0f;
    out->descent = 0.0f;
    out->glyphCount = 0;

    std::vector<Paragraph> paragraphs;
    splitParagraphs(text, bytes, &paragraphs);
    float y = 0.0f;
    for (size_t i = 0; i < paragraphs.size(); ++i) {
        const Paragraph& para = paragraphs[i];
        const int32_t paraBytes = para.end - para.begin;
        XG_PROPAGATE(layoutOneParagraph(db, text + para.begin, paraBytes, params, arena,
                                        para.begin, para.breakLen,
                                        static_cast<int32_t>(out->lines.size()), &y, out));
        /* 行数上限（防 DoS：切段后行数可被断行数放大）。 */
        if (static_cast<int32_t>(out->lines.size()) > XG_TEXT_MAX_LINES) {
            return XG_TEXT_LAYOUT_LIMIT;
        }
    }
    return XG_OK;
}

/// 排版器对象已在文件头部（全局作用域）定义。

/// 断言排版器的线程亲和。
XgStatus checkLayoutAffinity(const XgTextLayout* layout) {
    if (layout == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgThread_Current() != layout->owner) {
        return XG_WRONG_THREAD;
    }
    return XG_OK;
}

/// 把排版产物拷进排版器的快照 arena。
/// ⚠ **不得在此 Reset arena**：整形结果数组已经在该 arena 里（Reset 会让它们
///   全部失效 ⇒ 快照里的指针变野指针）。Reset 必须在排版**开始前**做。
XgStatus storeSnapshot(XgTextLayout* layout, const LayoutOutput& produced) {
    layout->lines = nullptr;
    layout->lineCount = 0;
    layout->runs = nullptr;
    layout->runCount = 0;
    layout->runOriginX = nullptr;
    layout->runLine = nullptr;
    layout->hasSnapshot = false;
    if (produced.lines.empty()) {
        return XG_OK;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(layout->arena,
                               produced.lines.size() * sizeof(XgLineBox), &mem));
    layout->lines = static_cast<XgLineBox*>(mem);
    memcpy(layout->lines, produced.lines.data(), produced.lines.size() * sizeof(XgLineBox));
    layout->lineCount = static_cast<int32_t>(produced.lines.size());

    XG_PROPAGATE(XgArena_Alloc(layout->arena,
                               produced.runs.size() * sizeof(XgGlyphRun), &mem));
    layout->runs = static_cast<XgGlyphRun*>(mem);
    memcpy(layout->runs, produced.runs.data(), produced.runs.size() * sizeof(XgGlyphRun));
    layout->runCount = static_cast<int32_t>(produced.runs.size());

    XG_PROPAGATE(XgArena_Alloc(layout->arena,
                               produced.runOriginX.size() * sizeof(float), &mem));
    layout->runOriginX = static_cast<float*>(mem);
    memcpy(layout->runOriginX, produced.runOriginX.data(),
           produced.runOriginX.size() * sizeof(float));

    XG_PROPAGATE(XgArena_Alloc(layout->arena,
                               produced.runLine.size() * sizeof(int32_t), &mem));
    layout->runLine = static_cast<int32_t*>(mem);
    memcpy(layout->runLine, produced.runLine.data(),
           produced.runLine.size() * sizeof(int32_t));
    layout->hasSnapshot = true;
    return XG_OK;
}

/// 找出包含给定偏移的簇（返回簇起点；无则返回 -1）。
int32_t clusterStartAt(const XgTextLayout* layout, int32_t offset) {
    int32_t best = -1;
    for (int32_t r = 0; r < layout->runCount; ++r) {
        const XgGlyphRun& run = layout->runs[r];
        if (run.clusters == nullptr) {
            continue;
        }
        for (int32_t i = 0; i < run.glyphCount; ++i) {
            const int32_t start = run.clusters[i];
            if (start > offset) {
                break;  /* 簇偏移非递减 ⇒ 后面的更大 */
            }
            if (start > best) {
                best = start;
            }
        }
    }
    return best;
}

/// 偏移是否恰好落在簇边界上。
bool isClusterBoundary(const XgTextLayout* layout, int32_t offset) {
    for (int32_t r = 0; r < layout->runCount; ++r) {
        const XgGlyphRun& run = layout->runs[r];
        if (run.clusters == nullptr) {
            continue;
        }
        for (int32_t i = 0; i < run.glyphCount; ++i) {
            if (run.clusters[i] == offset) {
                return true;
            }
        }
    }
    return offset == layout->textBytes;  /* 文本末尾也是簇边界 */
}

}  // namespace

XgStatus XgTextLayout_Create(XgFontDb* db, XgTextLayout** out) {
    if (db == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgMem_Alloc(sizeof(XgTextLayout), &mem));
    XgTextLayout* layout = static_cast<XgTextLayout*>(mem);
    memset(layout, 0, sizeof(*layout));
    layout->owner = XgThread_Current();
    layout->db = db;
    XgArena* arena = nullptr;
    const XgStatus created = XgArena_Create(0u, &arena);
    if (created != XG_OK) {
        XgMem_Free(mem);
        return created;
    }
    layout->arena = arena;
    *out = layout;
    return XG_OK;
}

void XgTextLayout_Close(XgTextLayout* layout) {
    if (layout == nullptr) {
        return;
    }
    XgArena_Destroy(layout->arena);
    XgMem_Free(layout);
}

XgStatus XgTextLayout_Layout(XgTextLayout* layout, const char* text, int32_t bytes,
                              const XgTextLayoutParams* params, XgTextLayoutResult* out) {
    if (layout == nullptr || text == nullptr || params == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (bytes <= 0) {
        return XG_BAD_PARAM;
    }
    if (params->structSize != static_cast<int32_t>(sizeof(XgTextLayoutParams))) {
        return XG_BAD_PARAM;
    }
    if (params->font == nullptr || params->font->sizePx <= 0.0f) {
        return XG_BAD_PARAM;
    }
    if (params->maxWidth <= 0.0f) {
        return XG_BAD_PARAM;
    }
    if (params->featureCount < 0 || params->featureCount > XG_TEXT_MAX_FEATURES) {
        return XG_BAD_PARAM;
    }
    if (params->featureCount > 0 && params->features == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkLayoutAffinity(layout));
    /* 限额检查**前置于分配**。 */
    if (bytes > XG_TEXT_MAX_LAYOUT_BYTES) {
        return XG_TEXT_TOO_LONG;
    }
    XG_PROPAGATE(xgui::text::validateUtf8(text, bytes, nullptr));

    /* 换行符归一（归一后的偏移才是本层对外的偏移）。 */
    std::string normalized;
    const char* body = text;
    int32_t bodyBytes = bytes;
    if (params->normalizeNewlines != 0u) {
        normalized = normalizeNewlines(text, bytes);
        body = normalized.c_str();
        bodyBytes = static_cast<int32_t>(normalized.size());
    }
    if (bodyBytes <= 0) {
        return XG_BAD_PARAM;
    }

    /* **快照 arena 先 Reset**（上次排版的产物全部失效）⇒ 本次排版独占该 arena。 */
    layout->lines = nullptr;
    layout->lineCount = 0;
    layout->runs = nullptr;
    layout->runCount = 0;
    layout->runOriginX = nullptr;
    layout->runLine = nullptr;
    layout->hasSnapshot = false;
    XgArena_Reset(layout->arena);

    LayoutOutput produced;
    XG_PROPAGATE(layoutText(layout->db, body, bodyBytes, params, layout->arena, &produced));
    XG_PROPAGATE(storeSnapshot(layout, produced));
    layout->textBytes = bodyBytes;

    out->lineCount = layout->lineCount;
    out->runCount = layout->runCount;
    out->glyphCount = produced.glyphCount;
    out->textBytes = bodyBytes;
    out->width = produced.width;
    out->ascent = produced.ascent;
    out->descent = produced.descent;
    return XG_OK;
}

XgStatus XgTextLayout_AskLine(XgTextLayout* layout, int32_t lineIndex, XgLineBox* out) {
    if (layout == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkLayoutAffinity(layout));
    if (!layout->hasSnapshot || lineIndex < 0 || lineIndex >= layout->lineCount) {
        return XG_RANGE;
    }
    *out = layout->lines[lineIndex];
    return XG_OK;
}

XgStatus XgTextLayout_AskRun(XgTextLayout* layout, int32_t runIndex, XgGlyphRun* out) {
    if (layout == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkLayoutAffinity(layout));
    if (!layout->hasSnapshot || runIndex < 0 || runIndex >= layout->runCount) {
        return XG_RANGE;
    }
    *out = layout->runs[runIndex];
    return XG_OK;
}

XgStatus XgTextLayout_IndexToPosition(XgTextLayout* layout, int32_t byteOffset,
                                       XgTextPosition* out) {
    if (layout == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkLayoutAffinity(layout));
    if (!layout->hasSnapshot) {
        return XG_RANGE;  /* 尚未排版 ⇒ 无文本范围 */
    }
    if (byteOffset < 0 || byteOffset > layout->textBytes) {
        return XG_RANGE;
    }
    if (byteOffset == layout->textBytes) {
        /* 文本末尾：光标在最后一个字符之后（不是最后一个字符的簇首）。 */
        out->offset = layout->textBytes;
        out->affinity = static_cast<uint8_t>(XG_AFFINITY_DOWNSTREAM);
        return XG_OK;
    }
    const int32_t start = clusterStartAt(layout, byteOffset);
    if (start < 0) {
        return XG_RANGE;
    }
    out->offset = start;
    /* 簇边界上的偏移 ⇒ 光标归属下游簇；簇内部 ⇒ 归属上游簇。 */
    out->affinity = static_cast<uint8_t>(isClusterBoundary(layout, byteOffset)
                                             ? XG_AFFINITY_DOWNSTREAM
                                             : XG_AFFINITY_UPSTREAM);
    return XG_OK;
}

XgStatus XgTextLayout_PositionToIndex(XgTextLayout* layout, float x, float y,
                                       XgTextPosition* out) {
    if (layout == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkLayoutAffinity(layout));
    if (!layout->hasSnapshot || layout->lineCount <= 0) {
        return XG_RANGE;
    }
    /* ① 找行：y 落在行盒内则取该行，否则取最近的行（钳紧）。 */
    int32_t lineIndex = 0;
    for (int32_t i = 0; i < layout->lineCount; ++i) {
        const XgLineBox& line = layout->lines[i];
        if (y >= line.minY && y < line.maxY) {
            lineIndex = i;
            break;
        }
        if (y < line.minY) {
            lineIndex = i;  /* y 在本行之上 ⇒ 取本行（钳紧到首行） */
            break;
        }
        lineIndex = i;  /* y 在本行之下 ⇒ 继续往下找 */
    }
    const XgLineBox& line = layout->lines[lineIndex];

    /* ② 行内找字形：逐 run、逐字形比较笔位区间。 */
    int32_t hitCluster = -1;
    int32_t firstCluster = -1;
    float bestDistance = 1.0e30f;
    int32_t nearestCluster = line.logicalBegin;
    for (int32_t r = 0; r < layout->runCount; ++r) {
        if (layout->runLine[r] != lineIndex) {
            continue;
        }
        const XgGlyphRun& run = layout->runs[r];
        if (run.glyphCount <= 0 || run.clusters == nullptr) {
            continue;
        }
        if (firstCluster < 0) {
            firstCluster = run.clusters[0];
        }
        const float originX = layout->runOriginX[r];
        for (int32_t i = 0; i < run.glyphCount; ++i) {
            const float penX = originX + run.xOffsets[i];
            float advance = 0.0f;
            if (i + 1 < run.glyphCount) {
                advance = run.xOffsets[i + 1] - run.xOffsets[i];
            } else {
                advance = run.advance - run.xOffsets[i];
            }
            if (x >= penX && x < penX + advance) {
                hitCluster = run.clusters[i];
                break;
            }
            /* 未命中 ⇒ 记下"视觉上更近"的那个字形（落在簇内部时按更近一侧裁决）。 */
            const float distance = (x < penX) ? (penX - x) : (x - (penX + advance));
            if (distance < bestDistance) {
                bestDistance = distance;
                nearestCluster = run.clusters[i];
            }
        }
        if (hitCluster >= 0) {
            break;
        }
    }
    if (hitCluster < 0) {
        if (x <= line.minX) {
            /* 行左端之外 ⇒ 行首簇。 */
            hitCluster = (firstCluster >= 0) ? firstCluster : line.logicalBegin;
        } else if (x >= line.maxX) {
            /* 行右端之外 ⇒ 行尾（光标落在行末，不是最后一个字的簇首）。 */
            hitCluster = line.logicalEnd;
        } else {
            hitCluster = nearestCluster;
        }
    }
    out->offset = hitCluster;
    out->affinity = static_cast<uint8_t>(isClusterBoundary(layout, hitCluster)
                                             ? XG_AFFINITY_DOWNSTREAM
                                             : XG_AFFINITY_UPSTREAM);
    return XG_OK;
}

XgStatus XgTextLayout_Measure(XgTextLayout* layout, const char* text, int32_t bytes,
                               const XgFontDesc* desc, float maxWidth, XgTextMetrics* out) {
    if (layout == nullptr || text == nullptr || desc == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (bytes <= 0) {
        return XG_BAD_PARAM;
    }
    if (desc->sizePx <= 0.0f) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkLayoutAffinity(layout));
    XG_PROPAGATE(xgui::text::validateUtf8(text, bytes, nullptr));

    XgTextLayoutParams params;
    memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgTextLayoutParams));
    params.featureCount = 0;
    params.features = nullptr;
    params.language = nullptr;
    params.font = desc;
    params.maxWidth = (maxWidth > 0.0f) ? maxWidth : 1.0e6f;  /* 0 = 不限（按单行测量） */
    params.stretchScale = 1.0f;
    params.direction = 0xFFu;  /* 由内容推断 */
    params.clusterLevel = XG_CLUSTER_LEVEL_MONOTONE_GRAPHEMES;
    params.normalize = 0u;
    /* 换行归一**默认关**：与主入口 `XgTextLayout_Layout` 的零值 params 同口径
     * （D-18）⇒ 量出来的宽度 == 排出来的宽度。本入口无参，无法与调用方的
     * `normalizeNewlines` 对齐 ⇒ 公共面缺一个带参测量入口（登记在 D-18）。 */
    params.normalizeNewlines = 0u;

    /* 测量是**独立作用域**：用临时 Arena ⇒ 排版器的快照不受影响。 */
    XgArena* scratch = nullptr;
    const XgStatus created = XgArena_Create(0u, &scratch);
    if (created != XG_OK) {
        return created;
    }
    LayoutOutput produced;
    const XgStatus status = layoutText(layout->db, text, bytes, &params, scratch, &produced);
    XgArena_Destroy(scratch);
    XG_PROPAGATE(status);
    if (produced.lines.empty()) {
        return XG_TEXT_LAYOUT_LIMIT;
    }
    out->width = produced.width;
    out->ascent = produced.ascent;
    out->descent = produced.descent;
    out->leading = 0.0f;
    out->baseline = produced.ascent;
    out->lineCount = static_cast<int32_t>(produced.lines.size());
    out->glyphCount = produced.glyphCount;
    return XG_OK;
}

XgStatus XgText_AppendRun(XgTextSink* sink, const XgGlyphRun* run, float x, float y,
                           uint32_t rgba) {
    if (sink == nullptr || run == nullptr) {
        return XG_BAD_PARAM;
    }
    if (sink->appendRun == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t rc = sink->appendRun(sink->user, run, x, y, rgba);
    if (rc != 0) {
        return rc;  /* 回调的错误码原样返回 */
    }
    return XG_OK;
}

XgStatus XgText_AskMetricVersion(uint64_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = xgui::text::fontRegistry().metricVersion();
    return XG_OK;
}

XgStatus XgText_Validate(const char* text, int32_t length, int32_t* outErrorOffset) {
    if (text == nullptr || outErrorOffset == nullptr) {
        return XG_BAD_PARAM;
    }
    if (length < 0) {
        return XG_BAD_PARAM;
    }
    int32_t errorOffset = -1;
    const XgStatus status = xgui::text::validateUtf8(text, length, &errorOffset);
    if (status != XG_OK) {
        *outErrorOffset = errorOffset;  /* 首个非法序列的字节偏移 */
        return status;
    }
    *outErrorOffset = -1;  /* 合法：无错误位置 */
    return XG_OK;
}

XgStatus XgText_AskStretchScale(XgFont font, float targetEmSizePx, float* outScale) {
    if (font == XG_HANDLE_NULL || outScale == nullptr) {
        return XG_BAD_PARAM;
    }
    if (targetEmSizePx <= 0.0f) {
        return XG_BAD_PARAM;
    }
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(xgui::text::resolveFontFace(font, &face));
    /* 参考文本 = 拉丁字母表（52 字母）；系数 = 目标宽 / 参考文本的自然宽，
       夹紧在 1.00–1.12（超过 12% 的横向拉伸会破坏字形比例，21 篇 §3.2）。 */
    static const char kLatinSample[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    const int32_t sampleBytes = static_cast<int32_t>(strlen(kLatinSample));
    float naturalWidth = 0.0f;
    int32_t pos = 0;
    while (pos < sampleBytes) {
        xgui::text::DecodedChar ch;
        if (!xgui::text::decodeUtf8(kLatinSample, sampleBytes, pos, &ch)) {
            return XG_TEXT_ENCODING;
        }
        const xgui::text::GlyphEntry* entry = xgui::text::findGlyph(face, ch.codepoint);
        if (entry == nullptr) {
            return XG_TEXT_GLYPH_MISSING;  /* 字体不覆盖参考文本 */
        }
        naturalWidth += xgui::text::advanceOf(face, ch.codepoint, face->sizePx);
        pos += ch.length;
    }
    if (naturalWidth <= 0.0f) {
        return XG_TEXT_GLYPH_MISSING;
    }
    float scale = targetEmSizePx / naturalWidth;
    if (scale < 1.0f) {
        scale = 1.0f;  /* 目标比自然宽还窄 ⇒ 无需拉伸 */
    }
    if (scale > 1.12f) {
        scale = 1.12f;  /* 夹紧上限 */
    }
    *outScale = scale;
    return XG_OK;
}

XgStatus XgString_Assign(XgString* dst, const char* bytes, int32_t length) {
    if (dst == nullptr) {
        return XG_BAD_PARAM;
    }
    if (length < 0) {
        return XG_BAD_PARAM;
    }
    if (bytes == nullptr) {
        /* 空串视图：`bytes` 永不为 NULL（公共头约定）。 */
        static const char kEmpty[] = "";
        dst->bytes = kEmpty;
        dst->length = 0;
        return XG_OK;
    }
    dst->bytes = bytes;  /* borrowed：生命周期由调用方负责 */
    dst->length = length;
    return XG_OK;
}

XgStatus XgString_Copy(XgArena* arena, const char* bytes, int32_t length, XgString* out) {
    if (arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (length < 0) {
        return XG_BAD_PARAM;
    }
    if (bytes == nullptr) {
        if (length > 0) {
            return XG_BAD_PARAM;  /* 空指针却给了长度 ⇒ 自相矛盾 */
        }
        static const char kEmpty[] = "";
        out->bytes = kEmpty;
        out->length = 0;
        return XG_OK;
    }
    /* 复制到 Arena（arena-scoped）：多一个字节给 NUL 终止符。 */
    const size_t total = static_cast<size_t>(length) + 1u;
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(arena, total, &mem));
    char* copy = static_cast<char*>(mem);
    memcpy(copy, bytes, static_cast<size_t>(length));
    copy[length] = '\0';
    out->bytes = copy;
    out->length = length;
    return XG_OK;
}

XgStatus XgString_AskLength(const XgString* s, int32_t* out) {
    if (s == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = s->length;
    return XG_OK;
}
