/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FindReplace.cpp
 *  模块:   component（可选高级控件库） / findreplace（查找替换机制实现）
 *  职责:   文档快照、字面/正则匹配、匹配区间产出与替换执行
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **每次匹配前重读快照**：组件不缓存文档内容，而是每次匹配前经宿主回调
 *      重问长度、重读文本 ⇒ 宿主替换后不必通知组件，也不会出现"用旧快照匹配
 *      新文档"的错位。快照有 64 KiB 上限（防炸弹输入），超出报 XG_RANGE。
 *
 *      **两条匹配路径**：字面模式（自实现，区分大小写 / 全词）与正则模式
 *      （走内置 NFA 正则引擎）。两者产出同一种"匹配区间"⇒ 上层不关心内部
 *      用的是哪条路径。
 *      正则非法 ⇒ 保留旧模式：编译失败时不覆盖已编译的模式与查询串，
 *      并返回错误码 ⇒ 用户改正之前不会搜出"按错误模式得到的结果"。
 *
 *      **替换从后往前**：全部替换时按区间逆序执行 ⇒ 前面的区间偏移不受影响。
 *      不引用任何层的 Internal 私有头：只用 L0–L7 的公共头与本层的正则
 *      内部头。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、core/thread、draw/brush、draw/color、
 *          draw/rect、render/paintcmd、render/paintsink、widget/widget、
 *          component/internal/componentutil、component/findreplace/regex
 *  导出:   XgFindReplace_*（见 FindReplace.h）
 *  不变量: 查询串与已编译模式始终同源；匹配区间落在文档长度范围内；
 *          替换区间与匹配区间一致（不多写不少写）
 *  线程:   thread-affine（实例绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-23  rev2  「说明」段数收敛：5→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *      2026-10-24  rev3  E0 族失败契约清扫（w_e0_2a）：① `XgFindReplace_Create` 失败
 *                       路径**不写出参**（局部建实例 → 成功才一次性交出）；②
 *                       `XgFindReplace_FindAll` 的 `XG_NOT_FOUND` 路径不写 `*count`；
 *                       ③ `XgFindReplace_ReplaceAll` 的失败路径不写 `*outCount`
 *                       （`XG_OVERFLOW` 的"已写入需求数"档只属 `FindAll` 自身，
 *                       头已明写 ⇒ 保留）；规则出处：01 篇 §6 与 AGENTS §3.2
 *============================================================================*/
#include "Component/FindReplace/FindReplace.h"

#include <string.h>

#include "Component/FindReplace/Regex.h"
#include "Component/Internal/ComponentUtil.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"

/// 绘制用画刷槽位数（底色 / 命中块）。
constexpr int32_t kBrushSlotCount = 2;

/// 画刷 Arena 配额（字节）。
constexpr size_t kBrushArenaCapacity = 65536u;

/// 命中块高度（逻辑像素）。
constexpr float kHitHeight = 12.0f;

/// 查找替换实例（不透明类型的真实定义；POD ⇒ 可 memset 初始化）。
struct XgFindReplace {
    XgThreadId owner;                                ///< 亲和线程
    XgFindReplaceDocument doc;                       ///< 文档接口（user 为借用）
    XgFindReplaceOptions opts;                       ///< 查找选项
    char     query[XG_FIND_REPLACE_QUERY_MAX];       ///< 查询串
    char     replacement[XG_FIND_REPLACE_REPLACE_MAX]; ///< 替换串
    bool     hasDocument;                            ///< 是否已绑定文档
    bool     hasMatch;                               ///< 是否有当前命中
    XgFindReplaceMatch current;                      ///< 当前命中区间
    xgcomp::RegexProgram program;                    ///< 已编译的正则模式
    bool     regexReady;                             ///< 正则是否已编译
    char*    snapshot;                               ///< 文本快照缓冲
    size_t   snapshotLength;                         ///< 快照长度
    XgWidget host;                                   ///< 宿主控件
    XgArena* brushArena;                             ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount];                 ///< 画刷
};

namespace {

/* ── 文本工具 ─────────────────────────────────────────────────────────── */

/// 字符转小写（ASCII）。
char lowerAscii(char c) {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

/// 是否词字符（字母数字或下划线）。
bool isWordChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
           || c == '_';
}

/// 两个字符是否相等（可选大小写折叠）。
bool charEqual(char a, char b, bool fold) {
    if (a == b) {
        return true;
    }
    if (!fold) {
        return false;
    }
    return lowerAscii(a) == lowerAscii(b);
}

/// 校验并取实例（线程亲和 + 空指针）。
XgStatus checkInstance(const XgFindReplace* fr) {
    if (fr == nullptr) {
        return XG_BAD_PARAM;
    }
    return xgcomp::CheckAffinity(fr->owner);
}

/// 重读文档快照（成功返回 XG_OK）。
XgStatus refreshSnapshot(XgFindReplace* fr) {
    if (!fr->hasDocument) {
        return XG_NOT_FOUND;
    }
    size_t length = 0;
    XgStatus st = fr->doc.askLength(fr->doc.user, &length);
    if (st != XG_OK) {
        return st;
    }
    if (length > static_cast<size_t>(XG_FIND_REPLACE_MAX_TEXT)) {
        return XG_RANGE;  /* 文档过大 ⇒ 明确拒绝，不做部分匹配 */
    }
    if (length > 0) {
        st = fr->doc.readText(fr->doc.user, 0, length, fr->snapshot);
        if (st != XG_OK) {
            return st;
        }
    }
    fr->snapshot[length] = '\0';
    fr->snapshotLength = length;
    return XG_OK;
}

/// 全词边界检查（匹配两侧不得是词字符）。
bool isWholeWord(const char* text, size_t length, size_t offset, size_t matchLength) {
    if (offset > 0 && isWordChar(text[offset - 1])) {
        return false;
    }
    const size_t after = offset + matchLength;
    if (after < length && isWordChar(text[after])) {
        return false;
    }
    return true;
}

/// 字面模式查找（返回 true 表示找到）。
bool findLiteral(const XgFindReplace* fr, size_t from, size_t* outOffset, size_t* outLength) {
    const size_t qlen = strlen(fr->query);
    const size_t tlen = fr->snapshotLength;
    if (qlen == 0) {
        if (from > tlen) {
            return false;
        }
        *outOffset = from;
        *outLength = 0;
        return true;
    }
    if (qlen > tlen) {
        return false;
    }
    for (size_t i = from; i + qlen <= tlen; ++i) {
        size_t k = 0;
        while (k < qlen && charEqual(fr->snapshot[i + k], fr->query[k], !fr->opts.matchCase)) {
            ++k;
        }
        if (k != qlen) {
            continue;
        }
        if (fr->opts.wholeWord
            && !isWholeWord(fr->snapshot, tlen, i, qlen)) {
            continue;
        }
        *outOffset = i;
        *outLength = qlen;
        return true;
    }
    return false;
}

/// 正则模式查找（返回 true 表示找到；全词不符时继续往后找）。
bool findRegex(const XgFindReplace* fr, size_t from, size_t* outOffset, size_t* outLength) {
    if (!fr->regexReady) {
        return false;
    }
    size_t cursor = from;
    while (cursor <= fr->snapshotLength) {
        size_t start = 0;
        size_t end = 0;
        if (!xgcomp::regexSearch(&fr->program, fr->snapshot, fr->snapshotLength, cursor, &start,
                                 &end)) {
            return false;
        }
        if (!fr->opts.wholeWord || isWholeWord(fr->snapshot, fr->snapshotLength, start, end - start)) {
            *outOffset = start;
            *outLength = end - start;
            return true;
        }
        ++cursor;  /* 全词不符 ⇒ 往后继续找 */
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
XgStatus brushFor(XgFindReplace* fr, int32_t slot, uint8_t r, uint8_t g, uint8_t b,
                  const XgBrush** out) {
    if (fr == nullptr || out == nullptr || slot < 0 || slot >= kBrushSlotCount) {
        return XG_BAD_PARAM;
    }
    if (fr->brushArena == nullptr) {
        XgStatus st = XgArena_Create(kBrushArenaCapacity, &fr->brushArena);
        if (st != XG_OK) {
            return st;
        }
    }
    if (fr->brush[slot] == nullptr) {
        const XgColor color = XgColor_FromRgba(r, g, b, 255);
        XgBrush* brush = nullptr;
        XgStatus st = XgBrush_CreateSolid(fr->brushArena, &color, &brush);
        if (st != XG_OK) {
            return st;
        }
        fr->brush[slot] = brush;
    }
    *out = fr->brush[slot];
    return XG_OK;
}

/// 查找替换绘制回调（user = 实例）。
XgStatus findReplacePaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    XgFindReplace* fr = static_cast<XgFindReplace*>(user);
    if (fr == nullptr || ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = xgcomp::CheckAffinity(fr->owner);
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
    st = brushFor(fr, 0, 0xFF, 0xFF, 0xFF, &background);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* hit = nullptr;
    st = brushFor(fr, 1, 0xFF, 0xE5, 0x8A, &hit);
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
    if (!fr->hasMatch) {
        return XG_OK;
    }
    /* 命中区间的色块（宽度按字节数估算：宿主可用真实字体度量替换本估算） */
    const float width = static_cast<float>(fr->current.length) * 8.0f;
    XgRectF mark;
    mark.origin.x = 0.0f;
    mark.origin.y = 0.0f;
    mark.size.width = (width > bounds.size.width) ? bounds.size.width : width;
    mark.size.height = (kHitHeight < bounds.size.height) ? kHitHeight : bounds.size.height;
    return emitFillRect(ctx, mark, hit);
}

}  // namespace

extern "C" {

/* ── 生命周期 ─────────────────────────────────────────────────────────── */

XgStatus XgFindReplace_Create(XgFindReplace** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败路径不写出参**（E0 档；FindReplace.h 明写「失败时不写」）：实例只在
     *   **成功之后**一次性交出 ⇒ 调用方在失败时拿到的仍是自己的原值。 */
    void* memory = nullptr;
    XgStatus st = XgMem_Alloc(sizeof(XgFindReplace), &memory);
    if (st != XG_OK) {
        return st;
    }
    XgFindReplace* fr = static_cast<XgFindReplace*>(memory);
    memset(fr, 0, sizeof(*fr));
    fr->owner = XgThread_Current();
    fr->host = XG_HANDLE_NULL;

    void* buffer = nullptr;
    st = XgMem_Alloc(static_cast<size_t>(XG_FIND_REPLACE_MAX_TEXT) + 1u, &buffer);
    if (st != XG_OK) {
        XgMem_Free(memory);
        return st;
    }
    fr->snapshot = static_cast<char*>(buffer);
    fr->snapshot[0] = '\0';
    *out = fr;  /* 成功才交出（失败路径一律不写） */
    return XG_OK;
}

void XgFindReplace_Destroy(XgFindReplace* fr) {
    if (fr == nullptr) {
        return;
    }
    XgArena_Destroy(fr->brushArena);
    XgMem_Free(fr->snapshot);
    XgMem_Free(fr);
}

/* ── 绑定与选项 ───────────────────────────────────────────────────────── */

XgStatus XgFindReplace_SetDocument(XgFindReplace* fr, const XgFindReplaceDocument* doc) {
    XgStatus st = checkInstance(fr);
    if (st != XG_OK) {
        return st;
    }
    if (doc == nullptr || doc->askLength == nullptr || doc->readText == nullptr
        || doc->writeText == nullptr) {
        return XG_BAD_PARAM;
    }
    fr->doc = *doc;
    fr->hasDocument = true;
    fr->hasMatch = false;
    return XG_OK;
}

XgStatus XgFindReplace_SetOptions(XgFindReplace* fr, const XgFindReplaceOptions* opts) {
    XgStatus st = checkInstance(fr);
    if (st != XG_OK) {
        return st;
    }
    if (opts == nullptr) {
        return XG_BAD_PARAM;
    }
    fr->opts = *opts;
    fr->hasMatch = false;
    if (fr->opts.useRegex) {
        /* 正则开关变化 ⇒ 重新编译模式（失败 ⇒ 保留旧模式并报错） */
        xgcomp::RegexProgram program;
        const XgStatus cst = xgcomp::regexCompile(fr->query, !fr->opts.matchCase, &program);
        if (cst != XG_OK) {
            return cst;
        }
        fr->program = program;
        fr->regexReady = true;
    } else {
        fr->regexReady = false;
    }
    return XG_OK;
}

/* ── 查询 ─────────────────────────────────────────────────────────────── */

XgStatus XgFindReplace_SetQuery(XgFindReplace* fr, const char* findText,
                                 const char* replaceText) {
    XgStatus st = checkInstance(fr);
    if (st != XG_OK) {
        return st;
    }
    const char* find = (findText != nullptr) ? findText : "";
    const char* replace = (replaceText != nullptr) ? replaceText : "";
    if (strlen(find) + 1 > sizeof(fr->query)
        || strlen(replace) + 1 > sizeof(fr->replacement)) {
        return XG_RANGE;
    }
    if (fr->opts.useRegex) {
        xgcomp::RegexProgram program;
        const XgStatus cst = xgcomp::regexCompile(find, !fr->opts.matchCase, &program);
        if (cst != XG_OK) {
            return cst;  /* 模式非法 ⇒ 旧查询与旧模式保持不变 */
        }
        fr->program = program;
        fr->regexReady = true;
    }
    memset(fr->query, 0, sizeof(fr->query));
    memset(fr->replacement, 0, sizeof(fr->replacement));
    st = xgcomp::CopyText(find, fr->query, sizeof(fr->query));
    if (st != XG_OK) {
        return st;
    }
    st = xgcomp::CopyText(replace, fr->replacement, sizeof(fr->replacement));
    if (st != XG_OK) {
        return st;
    }
    fr->hasMatch = false;
    return XG_OK;
}

XgStatus XgFindReplace_AskQuery(XgFindReplace* fr, char* findBuf, size_t findCap,
                                char* replaceBuf, size_t replaceCap) {
    XgStatus st = checkInstance(fr);
    if (st != XG_OK) {
        return st;
    }
    if (findBuf != nullptr && findCap < sizeof(fr->query)) {
        return XG_RANGE;
    }
    if (replaceBuf != nullptr && replaceCap < sizeof(fr->replacement)) {
        return XG_RANGE;
    }
    if (findBuf != nullptr) {
        memcpy(findBuf, fr->query, sizeof(fr->query));
    }
    if (replaceBuf != nullptr) {
        memcpy(replaceBuf, fr->replacement, sizeof(fr->replacement));
    }
    return XG_OK;
}

/* ── 匹配 ─────────────────────────────────────────────────────────────── */

XgStatus XgFindReplace_FindNext(XgFindReplace* fr, size_t from, XgFindReplaceMatch* out) {
    XgStatus st = checkInstance(fr);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!fr->hasDocument) {
        return XG_NOT_FOUND;
    }
    st = refreshSnapshot(fr);
    if (st != XG_OK) {
        return st;
    }
    size_t offset = 0;
    size_t length = 0;
    const bool found = fr->opts.useRegex ? findRegex(fr, from, &offset, &length)
                                          : findLiteral(fr, from, &offset, &length);
    if (!found) {
        fr->hasMatch = false;
        return XG_NOT_FOUND;
    }
    out->offset = offset;
    out->length = length;
    fr->current = *out;
    fr->hasMatch = true;
    return XG_OK;
}

XgStatus XgFindReplace_FindAll(XgFindReplace* fr, XgFindReplaceMatch* buf, int32_t cap,
                                int32_t* count) {
    XgStatus st = checkInstance(fr);
    if (st != XG_OK) {
        return st;
    }
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!fr->hasDocument) {
        /* ⚠ **失败路径不写出参**（E0 档）：`XG_NOT_FOUND` 不是容量档（E1）也不是
         *   诊断载荷档（E2）⇒ `*count` 保持调用方原值。 */
        return XG_NOT_FOUND;
    }
    st = refreshSnapshot(fr);
    if (st != XG_OK) {
        return st;
    }
    /* 先数一遍（两段式查询的"需求数"） */
    int32_t total = 0;
    size_t cursor = 0;
    XgFindReplaceMatch match;
    while (cursor <= fr->snapshotLength) {
        bool found = false;
        if (fr->opts.useRegex) {
            size_t offset = 0;
            size_t length = 0;
            found = findRegex(fr, cursor, &offset, &length);
            if (found) {
                match.offset = offset;
                match.length = length;
            }
        } else {
            size_t offset = 0;
            size_t length = 0;
            found = findLiteral(fr, cursor, &offset, &length);
            if (found) {
                match.offset = offset;
                match.length = length;
            }
        }
        if (!found) {
            break;
        }
        ++total;
        const size_t next = (match.length > 0) ? (match.offset + match.length)
                                                : (match.offset + 1);
        if (next <= cursor) {
            break;  /* 空匹配且不前进 ⇒ 防死循环 */
        }
        cursor = next;
    }
    if (cap < total) {
        *count = total;
        return XG_OVERFLOW;
    }
    int32_t written = 0;
    cursor = 0;
    while (cursor <= fr->snapshotLength && written < total) {
        bool found = false;
        if (fr->opts.useRegex) {
            size_t offset = 0;
            size_t length = 0;
            found = findRegex(fr, cursor, &offset, &length);
            if (found) {
                match.offset = offset;
                match.length = length;
            }
        } else {
            size_t offset = 0;
            size_t length = 0;
            found = findLiteral(fr, cursor, &offset, &length);
            if (found) {
                match.offset = offset;
                match.length = length;
            }
        }
        if (!found) {
            break;
        }
        if (buf != nullptr) {
            buf[written] = match;
        }
        ++written;
        const size_t next = (match.length > 0) ? (match.offset + match.length)
                                                : (match.offset + 1);
        if (next <= cursor) {
            break;
        }
        cursor = next;
    }
    *count = written;
    return XG_OK;
}

/* ── 替换 ─────────────────────────────────────────────────────────────── */

XgStatus XgFindReplace_Replace(XgFindReplace* fr, const XgFindReplaceMatch* match,
                                const char* replacement) {
    XgStatus st = checkInstance(fr);
    if (st != XG_OK) {
        return st;
    }
    if (match == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!fr->hasDocument) {
        return XG_NOT_FOUND;
    }
    const char* text = (replacement != nullptr) ? replacement : "";
    if (strlen(text) + 1 > sizeof(fr->replacement)) {
        return XG_RANGE;
    }
    size_t length = 0;
    st = fr->doc.askLength(fr->doc.user, &length);
    if (st != XG_OK) {
        return st;
    }
    if (match->offset > length || match->length > length - match->offset) {
        return XG_RANGE;  /* 区间越界 ⇒ 文档未被修改 */
    }
    st = fr->doc.writeText(fr->doc.user, match->offset, match->length, text);
    if (st != XG_OK) {
        return st;
    }
    fr->hasMatch = false;
    return XG_OK;
}

XgStatus XgFindReplace_ReplaceAll(XgFindReplace* fr, const char* replacement,
                                   int32_t* outCount) {
    XgStatus st = checkInstance(fr);
    if (st != XG_OK) {
        return st;
    }
    if (outCount == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败路径不写出参**（E0 档）：`XG_NOT_FOUND` / `XG_RANGE` 不属任何档位；
     *   `XG_OVERFLOW` 虽是容量码，但这里的溢出发生在**内部分配的固定缓冲**上
     *   （"要多少"指的是本函数内部的 64 条槽位，**不是**调用方的缓冲）⇒ 对本出参
     *   不成立 E1 ⇒ `*outCount` 保持调用方原值；成功路径才写真实替换次数。 */
    if (!fr->hasDocument) {
        return XG_NOT_FOUND;
    }
    const char* text = (replacement != nullptr) ? replacement : "";
    if (strlen(text) + 1 > sizeof(fr->replacement)) {
        return XG_RANGE;
    }
    XgFindReplaceMatch matches[64];
    int32_t count = 0;
    st = XgFindReplace_FindAll(fr, matches, 64, &count);
    if (st == XG_OVERFLOW) {
        return XG_OVERFLOW;  /* 匹配太多 ⇒ 明确拒绝，不做部分替换 */
    }
    if (st != XG_OK) {
        return st;
    }
    for (int32_t i = count - 1; i >= 0; --i) {
        st = XgFindReplace_Replace(fr, &matches[i], text);
        if (st != XG_OK) {
            return st;
        }
    }
    *outCount = count;  /* 成功路径：写真实替换次数 */
    return XG_OK;
}

XgStatus XgFindReplace_AskCurrentMatch(XgFindReplace* fr, XgFindReplaceMatch* out) {
    XgStatus st = checkInstance(fr);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!fr->hasMatch) {
        return XG_NOT_FOUND;
    }
    *out = fr->current;
    return XG_OK;
}

/* ── 宿主控件挂载 ─────────────────────────────────────────────────────── */

XgStatus XgFindReplace_Attach(XgFindReplace* fr, XgWidget host) {
    XgStatus st = checkInstance(fr);
    if (st != XG_OK) {
        return st;
    }
    if (host == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (fr->host != XG_HANDLE_NULL) {
        return XG_BUSY;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    st = XgWidget_AskKind(host, &kind);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_SetPaintHandler(host, &findReplacePaint, fr);
    if (st != XG_OK) {
        return st;
    }
    fr->host = host;
    return XG_OK;
}

XgStatus XgFindReplace_Detach(XgFindReplace* fr) {
    XgStatus st = checkInstance(fr);
    if (st != XG_OK) {
        return st;
    }
    if (fr->host == XG_HANDLE_NULL) {
        return XG_OK;
    }
    XgWidget host = fr->host;
    fr->host = XG_HANDLE_NULL;
    return XgWidget_SetPaintHandler(host, nullptr, nullptr);
}

}  // extern "C"
