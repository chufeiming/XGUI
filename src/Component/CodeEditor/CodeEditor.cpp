/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   CodeEditor.cpp
 *  模块:   component（可选高级控件库） / codeeditor（代码编辑器机制实现）
 *  职责:   行模型与行索引、选区、缩进调整、token 着色回调与折叠可见行
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **文本与行索引都是定长池**：文本缓冲 256 KiB、行索引 4096 行，都是
 *      一次性 `XgMem_Alloc` 分配 ⇒ 无动态扩容、无泄漏、无碎片；容量上限是
 *      显式契约（超限返回 XG_OVERFLOW，不静默丢内容）。
 *      行索引是排版的基础：每个行首在文本缓冲中的偏移。缩进调整后索引
 *      就地增量更新（受影响行的偏移重算、其后各行偏移按总增量平移），
 *      不做整篇重扫。
 *
 *      **着色按行进行**：token 回调只对一行工作 ⇒ 宿主可缓存每行的 token，
 *      文本改动后只需重算被改动的行（增量排版的落点）。着色规则是数据
 *      （26 篇 §0.1）：类别含义由宿主定义，组件只搬运。
 *      折叠即"隐藏区间"：折叠区间 [start, end] 表示 start 行可见、end 行
 *      及其之前被隐藏；可见行列表由区间并集算出。
 *
 *      **不引用任何层的 Internal 私有头**：只用 L0–L7 的公共头。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、core/thread、draw/brush、draw/color、
 *          draw/rect、render/paintcmd、render/paintsink、widget/widget、
 *          component/internal/componentutil
 *  导出:   XgCodeEditor_*（见 CodeEditor.h）
 *  不变量: 行索引与文本内容一致；折叠区间合法且互不重复；可见行列表不含被
 *          折叠隐藏的行；选区行列在合法范围内
 *  线程:   thread-affine（实例绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-23  rev2  「说明」段数收敛：5→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *      2026-10-24  rev3  E0 族失败契约清扫（w_e0_2a）：① `XgCodeEditor_Create` 失败
 *                       路径**不写出参**（局部建实例 → 成功才一次性交出）；②
 *                       `XgCodeEditor_TokenizeLine` 的 `XG_NOT_IMPLEMENTED` 路径不写
 *                       `*count`（`XG_OVERFLOW` 的"已写入需求数"档保留）；规则出处：
 *                       01 篇 §6 与 AGENTS §3.2
 *============================================================================*/
#include "Component/CodeEditor/CodeEditor.h"

#include <string.h>

#include "Component/Internal/ComponentUtil.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"

/// 绘制用画刷槽位数（底色 / 行号槽 / token 带）。
constexpr int32_t kBrushSlotCount = 3;

/// 画刷 Arena 配额（字节）。
constexpr size_t kBrushArenaCapacity = 65536u;

/// 单行高（逻辑像素）。
constexpr float kLineHeight = 16.0f;

/// 行号槽宽（逻辑像素）。
constexpr float kGutterWidth = 32.0f;

/// 折叠区间上限。
constexpr int32_t kMaxFolds = 256;

/// 单次缩进调整的最大行数（超限返回 XG_OVERFLOW）。
constexpr int32_t kMaxIndentLines = 256;

/// 折叠区间。
struct FoldRegion {
    int32_t startLine;  ///< 起始行（可见）
    int32_t endLine;    ///< 结束行（被隐藏）
};

/// 代码编辑器实例（不透明类型的真实定义；POD ⇒ 可 memset 初始化）。
struct XgCodeEditor {
    XgThreadId owner;                                  ///< 亲和线程
    char*      text;                                   ///< 文本缓冲（自有）
    char*      scratch;                                ///< 缩进用的暂存缓冲（自有，按需分配）
    size_t     textLength;                             ///< 文本长度
    int32_t*   lineOffset;                             ///< 行首偏移索引（自有）
    int32_t    lineCount;                              ///< 行数（>= 1）
    XgCodeSelection selection;                         ///< 选区
    int32_t    tabWidth;                               ///< 缩进宽度（列）
    bool       insertSpaces;                           ///< 是否用空格缩进
    XgCodeTokenizerFn tokenizer;                       ///< token 着色回调
    void*      tokenizerUser;                          ///< 着色回调用户数据（借用）
    FoldRegion folds[kMaxFolds];                       ///< 折叠区间
    int32_t    foldCount;                              ///< 折叠区间数
    XgWidget   host;                                   ///< 宿主控件
    XgArena*   brushArena;                             ///< 画刷 Arena
    XgBrush*   brush[kBrushSlotCount];                 ///< 画刷
};

namespace {

/* ── 查找helper ───────────────────────────────────────────────────────── */

/// 校验并取实例（线程亲和 + 空指针）。
XgStatus checkEditor(const XgCodeEditor* ed) {
    if (ed == nullptr) {
        return XG_BAD_PARAM;
    }
    return xgcomp::CheckAffinity(ed->owner);
}

/// 取一行的长度（不含行尾换行）。
int32_t lineLengthOf(const XgCodeEditor* ed, int32_t line) {
    if (line < 0 || line >= ed->lineCount) {
        return 0;
    }
    const int32_t start = ed->lineOffset[line];
    int32_t end = (line + 1 < ed->lineCount) ? ed->lineOffset[line + 1] - 1
                                              : static_cast<int32_t>(ed->textLength);
    if (end < start) {
        end = start;
    }
    if (end > static_cast<int32_t>(ed->textLength)) {
        end = static_cast<int32_t>(ed->textLength);
    }
    /* 去掉行尾的 '\r'（兼容 CRLF 文本） */
    if (end > start && ed->text[end - 1] == '\r') {
        --end;
    }
    return end - start;
}

/// 取一行的起始偏移与长度。
bool lineRange(const XgCodeEditor* ed, int32_t line, int32_t* outStart, int32_t* outLength) {
    if (line < 0 || line >= ed->lineCount) {
        return false;
    }
    *outStart = ed->lineOffset[line];
    *outLength = lineLengthOf(ed, line);
    return true;
}

/// 行的前导空白列数（制表符按制表宽度计）。
int32_t indentColumnsOf(const XgCodeEditor* ed, int32_t line) {
    int32_t start = 0;
    int32_t length = 0;
    if (!lineRange(ed, line, &start, &length)) {
        return 0;
    }
    int32_t columns = 0;
    for (int32_t i = 0; i < length; ++i) {
        const char c = ed->text[start + i];
        if (c == ' ') {
            ++columns;
        } else if (c == '\t') {
            columns += ed->tabWidth - (columns % ed->tabWidth);
        } else {
            break;
        }
    }
    return columns;
}

/// 行是否被某个折叠区间隐藏。
bool isHiddenByFold(const XgCodeEditor* ed, int32_t line) {
    for (int32_t i = 0; i < ed->foldCount; ++i) {
        if (line > ed->folds[i].startLine && line <= ed->folds[i].endLine) {
            return true;
        }
    }
    return false;
}

/* ── 绘制辅助 ─────────────────────────────────────────────────────────── */

/// 逻辑像素矩形 → 设备像素矩形（按缩放折算；边界取整）。
XgRectI toDeviceRect(const XgRectF& local, float scale) {
    const float s = (scale > 0.0f) ? scale : 1.0f;
    const float x0 = static_cast<float>(static_cast<int32_t>(local.origin.x * s));
    const float y0 = static_cast<float>(static_cast<int32_t>(local.origin.y * s));
    const float x1 = static_cast<float>(
        static_cast<int32_t>((local.origin.x + local.size.width) * s));
    const float y1 = static_cast<float>(
        static_cast<int32_t>((local.origin.y + local.size.height) * s));
    return XgRectI_Make(static_cast<int32_t>(x0), static_cast<int32_t>(y0),
                         static_cast<int32_t>(x1 - x0), static_cast<int32_t>(y1 - y0));
}

/// 发射一条填充矩形命令（设备空间）。
XgStatus emitFillRect(XgPaintCtx* ctx, const XgRectF& local, const XgBrush* brush) {
    if (ctx == nullptr || ctx->cmdSink == nullptr) {
        return XG_BAD_PARAM;
    }
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = toDeviceRect(local, ctx->scale);
    cmd.payload.fillRect.brush = brush;
    return XgPaintSink_Emit(static_cast<XgPaintSink*>(ctx->cmdSink), &cmd);
}

/// 取（必要时创建）某槽位的实色画刷。
XgStatus brushFor(XgCodeEditor* ed, int32_t slot, uint8_t r, uint8_t g, uint8_t b,
                  const XgBrush** out) {
    if (ed == nullptr || out == nullptr || slot < 0 || slot >= kBrushSlotCount) {
        return XG_BAD_PARAM;
    }
    if (ed->brushArena == nullptr) {
        XgStatus st = XgArena_Create(kBrushArenaCapacity, &ed->brushArena);
        if (st != XG_OK) {
            return st;
        }
    }
    if (ed->brush[slot] == nullptr) {
        const XgColor color = XgColor_FromRgba(r, g, b, 255);
        XgBrush* brush = nullptr;
        XgStatus st = XgBrush_CreateSolid(ed->brushArena, &color, &brush);
        if (st != XG_OK) {
            return st;
        }
        ed->brush[slot] = brush;
    }
    *out = ed->brush[slot];
    return XG_OK;
}

/// 代码编辑器绘制回调（user = 实例）。
XgStatus editorPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    XgCodeEditor* ed = static_cast<XgCodeEditor*>(user);
    if (ed == nullptr || ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = xgcomp::CheckAffinity(ed->owner);
    if (st != XG_OK) {
        return st;
    }
    if (ctx->cmdSink == nullptr) {
        return XG_OK;
    }
    XgRectF bounds;
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f
        || bounds.size.height <= 0.0f) {
        return XG_OK;
    }
    const XgBrush* background = nullptr;
    st = brushFor(ed, 0, 0xFF, 0xFF, 0xFF, &background);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* gutter = nullptr;
    st = brushFor(ed, 1, 0xF0, 0xF0, 0xF0, &gutter);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* token = nullptr;
    st = brushFor(ed, 2, 0xDD, 0xE8, 0xF5, &token);
    if (st != XG_OK) {
        return st;
    }

    XgRectF bg;
    bg.origin.x = 0.0f;
    bg.origin.y = 0.0f;
    bg.size.width = bounds.size.width;
    bg.size.height = bounds.size.height;
    st = emitFillRect(ctx, bg, background);
    if (st != XG_OK) {
        return st;
    }

    XgRectF gutterRect;
    gutterRect.origin.x = 0.0f;
    gutterRect.origin.y = 0.0f;
    gutterRect.size.width = (kGutterWidth < bounds.size.width) ? kGutterWidth : bounds.size.width;
    gutterRect.size.height = bounds.size.height;
    st = emitFillRect(ctx, gutterRect, gutter);
    if (st != XG_OK) {
        return st;
    }

    /* 可见行逐行画出色带（token 色的占位；宿主可换成真实 token 矩形） */
    float y = 0.0f;
    for (int32_t line = 0; line < ed->lineCount; ++line) {
        if (y >= bounds.size.height) {
            break;
        }
        if (isHiddenByFold(ed, line)) {
            continue;  /* 折叠隐藏的行不画 */
        }
        XgRectF band;
        band.origin.x = kGutterWidth;
        band.origin.y = y;
        band.size.width = (bounds.size.width > kGutterWidth) ? (bounds.size.width - kGutterWidth)
                                                             : 0.0f;
        band.size.height = kLineHeight;
        st = emitFillRect(ctx, band, token);
        if (st != XG_OK) {
            return st;
        }
        y += kLineHeight;
    }
    return XG_OK;
}

}  // namespace

extern "C" {

/* ── 生命周期 ─────────────────────────────────────────────────────────── */

XgStatus XgCodeEditor_Create(XgCodeEditor** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败路径不写出参**（E0 档；CodeEditor.h 明写「失败时不写」）：实例只在
     *   **成功之后**一次性交出 ⇒ 调用方在失败时拿到的仍是自己的原值。 */
    void* memory = nullptr;
    XgStatus st = XgMem_Alloc(sizeof(XgCodeEditor), &memory);
    if (st != XG_OK) {
        return st;
    }
    XgCodeEditor* ed = static_cast<XgCodeEditor*>(memory);
    memset(ed, 0, sizeof(*ed));
    ed->owner = XgThread_Current();
    ed->tabWidth = 4;
    ed->insertSpaces = true;
    ed->host = XG_HANDLE_NULL;

    void* text = nullptr;
    st = XgMem_Alloc(static_cast<size_t>(XG_CODE_EDITOR_MAX_TEXT) + 1u, &text);
    if (st != XG_OK) {
        XgMem_Free(memory);
        return st;
    }
    ed->text = static_cast<char*>(text);
    ed->text[0] = '\0';

    void* offsets = nullptr;
    st = XgMem_Alloc(sizeof(int32_t) * static_cast<size_t>(XG_CODE_EDITOR_MAX_LINES), &offsets);
    if (st != XG_OK) {
        XgMem_Free(ed->text);
        XgMem_Free(memory);
        return st;
    }
    ed->lineOffset = static_cast<int32_t*>(offsets);
    ed->lineCount = 1;
    ed->lineOffset[0] = 0;
    *out = ed;  /* 成功才交出（失败路径一律不写） */
    return XG_OK;
}

void XgCodeEditor_Destroy(XgCodeEditor* ed) {
    if (ed == nullptr) {
        return;
    }
    XgArena_Destroy(ed->brushArena);
    XgMem_Free(ed->scratch);
    XgMem_Free(ed->lineOffset);
    XgMem_Free(ed->text);
    XgMem_Free(ed);
}

/* ── 文本与行 ─────────────────────────────────────────────────────────── */

XgStatus XgCodeEditor_SetText(XgCodeEditor* ed, const char* text) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    const char* src = (text != nullptr) ? text : "";
    const size_t length = strlen(src);
    if (length > static_cast<size_t>(XG_CODE_EDITOR_MAX_TEXT)) {
        return XG_OVERFLOW;
    }
    /* 先在临时缓冲里重建索引 ⇒ 失败时旧文本保持不变 */
    int32_t count = 0;
    int32_t offsets[XG_CODE_EDITOR_MAX_LINES];
    offsets[count] = 0;
    ++count;
    for (size_t i = 0; i < length; ++i) {
        if (src[i] == '\n') {
            if (count >= XG_CODE_EDITOR_MAX_LINES) {
                return XG_OVERFLOW;
            }
            offsets[count] = static_cast<int32_t>(i + 1);
            ++count;
        }
    }
    memcpy(ed->text, src, length);
    ed->text[length] = '\0';
    ed->textLength = length;
    for (int32_t i = 0; i < count; ++i) {
        ed->lineOffset[i] = offsets[i];
    }
    ed->lineCount = count;
    memset(&ed->selection, 0, sizeof(ed->selection));
    return XG_OK;
}

XgStatus XgCodeEditor_AskLineCount(XgCodeEditor* ed, int32_t* out) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = ed->lineCount;
    return XG_OK;
}

XgStatus XgCodeEditor_GetLine(XgCodeEditor* ed, int32_t line, char* buf, size_t cap,
                               int32_t* len) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    if (len == nullptr) {
        return XG_BAD_PARAM;
    }
    int32_t start = 0;
    int32_t length = 0;
    if (!lineRange(ed, line, &start, &length)) {
        return XG_RANGE;
    }
    if (buf != nullptr && cap < static_cast<size_t>(length) + 1u) {
        return XG_RANGE;
    }
    if (buf != nullptr) {
        memcpy(buf, ed->text + start, static_cast<size_t>(length));
        buf[length] = '\0';
    }
    *len = length;
    return XG_OK;
}

/* ── 选区 ─────────────────────────────────────────────────────────────── */

XgStatus XgCodeEditor_SetSelection(XgCodeEditor* ed, const XgCodeSelection* sel) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    if (sel == nullptr) {
        return XG_BAD_PARAM;
    }
    if (sel->startLine < 0 || sel->endLine < 0 || sel->startLine >= ed->lineCount
        || sel->endLine >= ed->lineCount) {
        return XG_RANGE;
    }
    int32_t start = 0;
    int32_t startLen = 0;
    int32_t end = 0;
    int32_t endLen = 0;
    if (!lineRange(ed, sel->startLine, &start, &startLen)
        || !lineRange(ed, sel->endLine, &end, &endLen)) {
        return XG_RANGE;
    }
    if (sel->startColumn < 0 || sel->startColumn > startLen || sel->endColumn < 0
        || sel->endColumn > endLen) {
        return XG_RANGE;
    }
    ed->selection = *sel;
    return XG_OK;
}

XgStatus XgCodeEditor_AskSelection(XgCodeEditor* ed, XgCodeSelection* out) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = ed->selection;
    return XG_OK;
}

/* ── 缩进 ─────────────────────────────────────────────────────────────── */

XgStatus XgCodeEditor_SetIndent(XgCodeEditor* ed, int32_t tabWidth, bool insertSpaces) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    if (tabWidth < 1 || tabWidth > 64) {
        return XG_RANGE;
    }
    ed->tabWidth = tabWidth;
    ed->insertSpaces = insertSpaces;
    return XG_OK;
}

XgStatus XgCodeEditor_Indent(XgCodeEditor* ed, int32_t firstLine, int32_t lineCount,
                              int32_t levels) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    if (lineCount <= 0) {
        return XG_BAD_PARAM;
    }
    if (firstLine < 0 || firstLine >= ed->lineCount
        || firstLine + lineCount > ed->lineCount) {
        return XG_RANGE;
    }
    if (levels == 0) {
        return XG_OK;
    }
    if (lineCount > kMaxIndentLines) {
        return XG_OVERFLOW;
    }
    /* 暂存缓冲（按需分配；避免把大缓冲压在栈上） */
    if (ed->scratch == nullptr) {
        void* buffer = nullptr;
        st = XgMem_Alloc(static_cast<size_t>(XG_CODE_EDITOR_MAX_TEXT) + 1u, &buffer);
        if (st != XG_OK) {
            return st;
        }
        ed->scratch = static_cast<char*>(buffer);
    }
    /* 先算出每行的旧缩进与新缩进（列） */
    int32_t oldIndent[kMaxIndentLines];
    int32_t newIndent[kMaxIndentLines];
    int32_t newLen[kMaxIndentLines];
    int32_t termLen[kMaxIndentLines];
    const int32_t rows = lineCount;
    for (int32_t i = 0; i < rows; ++i) {
        oldIndent[i] = indentColumnsOf(ed, firstLine + i);
        int32_t target = oldIndent[i] + levels * ed->tabWidth;
        if (target < 0) {
            target = 0;  /* 不会缩到负缩进 */
        }
        newIndent[i] = target;
        newLen[i] = 0;
        termLen[i] = 0;
    }
    /* 构造新文本（受影响行；含行尾换行） */
    size_t bufferLength = 0;
    for (int32_t i = 0; i < rows; ++i) {
        int32_t start = 0;
        int32_t length = 0;
        if (!lineRange(ed, firstLine + i, &start, &length)) {
            return XG_RANGE;
        }
        const int32_t oldCols = oldIndent[i];
        const int32_t newCols = newIndent[i];
        /* 去掉旧缩进（按字节数），再写入新缩进 */
        int32_t oldBytes = 0;
        int32_t cols = 0;
        while (oldBytes < length && cols < oldCols) {
            const char c = ed->text[start + oldBytes];
            if (c == ' ') {
                ++oldBytes;
                ++cols;
            } else if (c == '\t') {
                ++oldBytes;
                cols += ed->tabWidth - (cols % ed->tabWidth);
            } else {
                break;
            }
        }
        const size_t bodyLength = static_cast<size_t>(length - oldBytes);
        if (bufferLength + static_cast<size_t>(newCols) + bodyLength + 1u
            > static_cast<size_t>(XG_CODE_EDITOR_MAX_TEXT)) {
            return XG_OVERFLOW;
        }
        /* 写入新缩进：能用制表符就用制表符，剩余列用空格 */
        int32_t writtenCols = 0;
        while (writtenCols < newCols) {
            if (!ed->insertSpaces && (newCols - writtenCols) >= ed->tabWidth) {
                ed->scratch[bufferLength] = '\t';
                ++bufferLength;
                writtenCols += ed->tabWidth - (writtenCols % ed->tabWidth);
            } else {
                ed->scratch[bufferLength] = ' ';
                ++bufferLength;
                ++writtenCols;
            }
        }
        memcpy(ed->scratch + bufferLength, ed->text + start + oldBytes, bodyLength);
        bufferLength += bodyLength;
        newLen[i] = static_cast<int32_t>(newCols) + static_cast<int32_t>(bodyLength);
        /* 行尾：若有下一行则保留换行符 */
        const int32_t rawEnd = (firstLine + i + 1 < ed->lineCount)
                                    ? ed->lineOffset[firstLine + i + 1]
                                    : static_cast<int32_t>(ed->textLength);
        if (rawEnd > start + length) {
            const size_t term = static_cast<size_t>(rawEnd - (start + length));
            memcpy(ed->scratch + bufferLength, ed->text + start + length, term);
            bufferLength += term;
            termLen[i] = static_cast<int32_t>(term);
        }
    }
    /* 拼回：受影响行之前 + 新内容 + 受影响行之后 */
    const int32_t regionStart = ed->lineOffset[firstLine];
    int32_t regionEnd = 0;
    if (firstLine + rows < ed->lineCount) {
        regionEnd = ed->lineOffset[firstLine + rows];
    } else {
        regionEnd = static_cast<int32_t>(ed->textLength);
    }
    const int32_t oldRegionLength = regionEnd - regionStart;
    const int32_t newRegionLength = static_cast<int32_t>(bufferLength);
    if (ed->textLength - static_cast<size_t>(oldRegionLength) + bufferLength
        > static_cast<size_t>(XG_CODE_EDITOR_MAX_TEXT)) {
        return XG_OVERFLOW;
    }
    memmove(ed->text + regionStart + newRegionLength, ed->text + regionEnd,
            ed->textLength - static_cast<size_t>(regionEnd));
    memcpy(ed->text + regionStart, ed->scratch, bufferLength);
    ed->textLength = ed->textLength - static_cast<size_t>(oldRegionLength) + bufferLength;
    ed->text[ed->textLength] = '\0';
    /* 增量更新行索引：受影响行按**新行长**重算，其后各行按总增量平移
     * （不能用改写后的文本反推行尾——那时的行索引还是旧的）。 */
    const int32_t shift = newRegionLength - oldRegionLength;
    int32_t cursor = regionStart;
    for (int32_t i = 0; i < rows; ++i) {
        ed->lineOffset[firstLine + i] = cursor;
        cursor += newLen[i] + termLen[i];
    }
    for (int32_t i = firstLine + rows; i < ed->lineCount; ++i) {
        ed->lineOffset[i] += shift;
    }
    return XG_OK;
}

/* ── token 着色 ───────────────────────────────────────────────────────── */

XgStatus XgCodeEditor_SetTokenizer(XgCodeEditor* ed, XgCodeTokenizerFn fn, void* user) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    ed->tokenizer = fn;
    ed->tokenizerUser = user;
    return XG_OK;
}

XgStatus XgCodeEditor_TokenizeLine(XgCodeEditor* ed, int32_t line, XgCodeToken* buf,
                                    int32_t cap, int32_t* count) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    int32_t start = 0;
    int32_t length = 0;
    if (!lineRange(ed, line, &start, &length)) {
        return XG_RANGE;
    }
    if (ed->tokenizer == nullptr) {
        /* ⚠ **失败路径不写出参**（E0 档）：`XG_NOT_IMPLEMENTED` 不是容量档（E1）
         *   也不是诊断载荷档（E2）⇒ `*count` 保持调用方原值。 */
        return XG_NOT_IMPLEMENTED;
    }
    return ed->tokenizer(ed->tokenizerUser, ed->text + start, length, buf, cap, count);
}

/* ── 折叠 ─────────────────────────────────────────────────────────────── */

XgStatus XgCodeEditor_AddFold(XgCodeEditor* ed, int32_t startLine, int32_t endLine) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    if (startLine < 0 || endLine < 0 || startLine >= ed->lineCount || endLine >= ed->lineCount
        || startLine > endLine) {
        return XG_RANGE;
    }
    for (int32_t i = 0; i < ed->foldCount; ++i) {
        if (ed->folds[i].startLine == startLine && ed->folds[i].endLine == endLine) {
            return XG_ALREADY_EXISTS;
        }
    }
    if (ed->foldCount >= kMaxFolds) {
        return XG_OVERFLOW;
    }
    ed->folds[ed->foldCount].startLine = startLine;
    ed->folds[ed->foldCount].endLine = endLine;
    ++ed->foldCount;
    return XG_OK;
}

XgStatus XgCodeEditor_RemoveFold(XgCodeEditor* ed, int32_t startLine, int32_t endLine) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    for (int32_t i = 0; i < ed->foldCount; ++i) {
        if (ed->folds[i].startLine == startLine && ed->folds[i].endLine == endLine) {
            for (int32_t k = i; k + 1 < ed->foldCount; ++k) {
                ed->folds[k] = ed->folds[k + 1];
            }
            --ed->foldCount;
            return XG_OK;
        }
    }
    return XG_NOT_FOUND;
}

XgStatus XgCodeEditor_AskFoldCount(XgCodeEditor* ed, int32_t* out) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = ed->foldCount;
    return XG_OK;
}

XgStatus XgCodeEditor_AskVisibleLines(XgCodeEditor* ed, int32_t* buf, int32_t cap,
                                       int32_t* count) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    int32_t visible = 0;
    for (int32_t line = 0; line < ed->lineCount; ++line) {
        if (!isHiddenByFold(ed, line)) {
            ++visible;
        }
    }
    if (cap < visible) {
        *count = visible;
        return XG_OVERFLOW;
    }
    int32_t written = 0;
    for (int32_t line = 0; line < ed->lineCount; ++line) {
        if (isHiddenByFold(ed, line)) {
            continue;
        }
        if (buf != nullptr) {
            buf[written] = line;
        }
        ++written;
    }
    *count = written;
    return XG_OK;
}

/* ── 宿主控件挂载 ─────────────────────────────────────────────────────── */

XgStatus XgCodeEditor_Attach(XgCodeEditor* ed, XgWidget host) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    if (host == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (ed->host != XG_HANDLE_NULL) {
        return XG_BUSY;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    st = XgWidget_AskKind(host, &kind);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_SetPaintHandler(host, &editorPaint, ed);
    if (st != XG_OK) {
        return st;
    }
    ed->host = host;
    return XG_OK;
}

XgStatus XgCodeEditor_Detach(XgCodeEditor* ed) {
    XgStatus st = checkEditor(ed);
    if (st != XG_OK) {
        return st;
    }
    if (ed->host == XG_HANDLE_NULL) {
        return XG_OK;
    }
    XgWidget host = ed->host;
    ed->host = XG_HANDLE_NULL;
    return XgWidget_SetPaintHandler(host, nullptr, nullptr);
}

}  // extern "C"
