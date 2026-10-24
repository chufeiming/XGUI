/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   CommandPalette.cpp
 *  模块:   component（可选高级控件库） / commandpalette（命令面板机制实现）
 *  职责:   命令条目池、模糊匹配排序、异步取数窗口与焦点令牌记账
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **模糊匹配是"子序列 + 词边界加权"**：查询的每个字符按顺序在标题（或
 *      关键词）里找下一个出现位置；命中位置越靠后、间隔越大，得分越低；
 *      命中在词边界（行首或空格/连字符之后）得分更高。匹配失败即淘汰，
 *      不是"排到最后"——面板要在几十项里给出可预期的答案。
 *      取数窗口 = PENDING 态：装了提供者时，`SetQuery()` 开一个取数窗口
 *      并把状态置为 PENDING；提供者可在回调内同步推入候选项，也可在窗口内
 *      异步推入（事件循环里拿到结果后调用 `PushEntry`）；宿主在取数完成后
 *      调 `Complete()`，面板才算排名并转入 READY。取数失败不是"空结果"
 *      ——失败码会被记下来并回传给调用方（`AskProviderStatus` 可查）。
 *
 *      **焦点是令牌不是系统焦点**：L7 无焦点管理 API，本组件只记账"焦点现在
 *      在谁那里、关闭时归还给谁"，由宿主裁决按键路由。不假装自己能设置
 *      系统焦点。
 *
 *      **定长池 + 无动态内存**：实例是 POD 结构体，一次 `XgMem_Alloc` 分配、
 *      `memset` 初始化 ⇒ 无析构、无泄漏、无碎片；容量上限是显式契约。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、core/thread、draw/brush、draw/color、
 *          draw/rect、render/paintcmd、render/paintsink、widget/widget、
 *          component/internal/componentutil
 *  导出:   XgCommandPalette_*（见 CommandPalette.h）
 *  不变量: 条目 id 全局唯一；PENDING 态结果数恒为 0；排名按得分降序、
 *          同分保持注册顺序（确定性）；焦点归还目标恒为打开时记录的控件
 *  线程:   thread-affine（实例绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-23  rev2  「说明」段数收敛：4→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *      2026-10-24  rev3  E0 族失败契约清扫（w_e0_2a）：`XgCommandPalette_Create` 失败
 *                       路径**不写出参**（局部建实例 → 成功才一次性交出）；规则出处：
 *                       01 篇 §6 与 AGENTS §3.2（E0 通则）
 *============================================================================*/
#include "Component/CommandPalette/CommandPalette.h"

#include <string.h>

#include <algorithm>

#include "Component/Internal/ComponentUtil.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"

/// 排名项（得分 + 条目下标）。
struct RankItem {
    int32_t score;  ///< 匹配得分
    int32_t index;  ///< 条目在统一索引空间中的下标
};

/// 条目（注册项与异步推入项共用同一形状）。
struct PaletteEntry {
    char   id[XG_COMMAND_PALETTE_ID_MAX];             ///< 命令 id
    char   title[XG_COMMAND_PALETTE_TITLE_MAX];       ///< 标题
    char   keywords[XG_COMMAND_PALETTE_KEYWORD_MAX];  ///< 关键词
    int32_t score;                                    ///< 最近一次匹配的得分
};

/// 绘制用画刷槽位数（背景 / 选中行 / 普通行）。
constexpr int32_t kBrushSlotCount = 3;

/// 画刷 Arena 配额（字节）。
constexpr size_t kBrushArenaCapacity = 65536u;

/// 命令面板实例（不透明类型的真实定义；POD ⇒ 可 memset 初始化）。
struct XgCommandPalette {
    XgThreadId owner;                                    ///< 亲和线程
    PaletteEntry entries[XG_COMMAND_PALETTE_MAX_ENTRIES]; ///< 注册命令池
    int32_t entryCount;                                  ///< 注册命令数
    PaletteEntry pushed[XG_COMMAND_PALETTE_MAX_PUSHED];   ///< 异步推入候选池
    int32_t pushedCount;                                 ///< 推入候选数
    RankItem ranked[XG_COMMAND_PALETTE_MAX_ENTRIES + XG_COMMAND_PALETTE_MAX_PUSHED];
    int32_t rankedCount;                                 ///< 排名条数
    char query[XG_COMMAND_PALETTE_TITLE_MAX];            ///< 当前查询
    XgCommandPaletteState state;                         ///< 面板状态
    bool inProvider;                                     ///< 是否在提供者回调内
    XgStatus providerStatus;                             ///< 最近一次取数的结果码
    XgCommandPaletteProviderFn provider;                 ///< 异步结果提供者
    void* providerUser;                                  ///< 提供者用户数据（借用）
    XgCommandPaletteCommandFn commandFn;                 ///< 命令执行回调
    void* commandUser;                                   ///< 命令回调用户数据（借用）
    XgWidget focusOwner;                                 ///< 焦点令牌持有者
    XgWidget focusRestore;                               ///< 焦点归还目标
    bool opened;                                         ///< 面板是否打开
    XgWidget host;                                       ///< 宿主控件
    XgArena* brushArena;                                 ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount];                     ///< 画刷
};

namespace {

/* ── 绘制参数 ─────────────────────────────────────────────────────────── */

/// 单条结果行高（逻辑像素）。
constexpr float kRowHeight = 20.0f;

/// 匹配得分基线（命中一个字符的最低得分）。
constexpr int32_t kScoreBase = 4;

/// 连续命中的得分（无间隔）。
constexpr int32_t kScoreContiguous = 10;

/// 词边界命中的加成。
constexpr int32_t kScoreBoundary = 4;

/// 字符转小写（仅 ASCII；面板的匹配是 ASCII 折叠语义，不做 Unicode 归一）。
char lowerAscii(char c) {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

/// 是否词边界（文本开头，或前一字符是分隔符）。
bool isBoundary(const char* text, size_t pos) {
    if (pos == 0) {
        return true;
    }
    const char prev = text[pos - 1];
    return prev == ' ' || prev == '\t' || prev == '-' || prev == '_' || prev == '/' || prev == '.';
}

/// 模糊匹配得分（-1 ⇒ 不匹配）。
int32_t fuzzyScore(const char* query, const char* text) {
    if (query == nullptr || text == nullptr) {
        return -1;
    }
    if (query[0] == '\0') {
        return 0;  /* 空查询匹配一切 */
    }
    size_t q = 0;
    size_t t = 0;
    int32_t score = 0;
    while (query[q] != '\0') {
        size_t found = t;
        bool hit = false;
        for (size_t i = t; text[i] != '\0'; ++i) {
            if (lowerAscii(text[i]) == lowerAscii(query[q])) {
                found = i;
                hit = true;
                break;
            }
        }
        if (!hit) {
            return -1;  /* 子序列断裂 ⇒ 淘汰 */
        }
        const size_t gap = found - t;
        int32_t gain = kScoreBase;
        if (gap == 0) {
            gain = kScoreContiguous;
        } else if (gap > 4) {
            gain = 1;
        }
        if (isBoundary(text, found)) {
            gain += kScoreBoundary;
        }
        score += gain;
        t = found + 1;
        ++q;
    }
    return score;
}

/// 得分降序比较（**稳定排序** ⇒ 同分保持注册顺序）。
bool rankGreater(const RankItem& a, const RankItem& b) {
    return a.score > b.score;
}

/// 取统一索引空间中的条目（0 .. entryCount-1 ⇒ 注册项；其后 ⇒ 推入项）。
const PaletteEntry* entryAt(const XgCommandPalette* palette, int32_t index) {
    if (palette == nullptr || index < 0) {
        return nullptr;
    }
    if (index < palette->entryCount) {
        return &palette->entries[index];
    }
    const int32_t pi = index - palette->entryCount;
    if (pi >= palette->pushedCount) {
        return nullptr;
    }
    return &palette->pushed[pi];
}

/// 校验并取实例（线程亲和 + 空指针）。
XgStatus checkPalette(const XgCommandPalette* palette) {
    if (palette == nullptr) {
        return XG_BAD_PARAM;
    }
    return xgcomp::CheckAffinity(palette->owner);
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
XgStatus brushFor(XgCommandPalette* palette, int32_t slot, uint8_t r, uint8_t g, uint8_t b,
                  const XgBrush** out) {
    if (palette == nullptr || out == nullptr || slot < 0 || slot >= kBrushSlotCount) {
        return XG_BAD_PARAM;
    }
    if (palette->brushArena == nullptr) {
        XgStatus st = XgArena_Create(kBrushArenaCapacity, &palette->brushArena);
        if (st != XG_OK) {
            return st;
        }
    }
    if (palette->brush[slot] == nullptr) {
        const XgColor color = XgColor_FromRgba(r, g, b, 255);
        XgBrush* brush = nullptr;
        XgStatus st = XgBrush_CreateSolid(palette->brushArena, &color, &brush);
        if (st != XG_OK) {
            return st;
        }
        palette->brush[slot] = brush;
    }
    *out = palette->brush[slot];
    return XG_OK;
}

/// 命令面板绘制回调（user = 面板实例）。
XgStatus palettePaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    XgCommandPalette* palette = static_cast<XgCommandPalette*>(user);
    if (palette == nullptr || ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = xgcomp::CheckAffinity(palette->owner);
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
    st = brushFor(palette, 0, 0xFA, 0xFA, 0xFA, &background);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* selected = nullptr;
    st = brushFor(palette, 1, 0xCF, 0xE4, 0xF6, &selected);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* row = nullptr;
    st = brushFor(palette, 2, 0xF0, 0xF0, 0xF0, &row);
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

    for (int32_t i = 0; i < palette->rankedCount; ++i) {
        const float top = static_cast<float>(i) * kRowHeight;
        if (top >= bounds.size.height) {
            break;
        }
        XgRectF line;
        line.origin.x = 0.0f;
        line.origin.y = top;
        line.size.width = bounds.size.width;
        line.size.height = kRowHeight;
        st = emitFillRect(ctx, line, (i == 0) ? selected : row);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

/// 重算排名（按当前查询过滤与打分；结果写回 ranked）。
void recompute(XgCommandPalette* palette) {
    palette->rankedCount = 0;
    const int32_t total = palette->entryCount + palette->pushedCount;
    for (int32_t i = 0; i < total; ++i) {
        const PaletteEntry* entry = entryAt(palette, i);
        if (entry == nullptr) {
            continue;
        }
        int32_t score = fuzzyScore(palette->query, entry->title);
        const int32_t kw = fuzzyScore(palette->query, entry->keywords);
        if (kw > score) {
            score = kw;
        }
        if (score < 0) {
            continue;  /* 不匹配 ⇒ 淘汰 */
        }
        const int32_t slot = palette->rankedCount;
        if (slot >= static_cast<int32_t>(sizeof(palette->ranked) / sizeof(palette->ranked[0]))) {
            break;
        }
        palette->ranked[slot].score = score;
        palette->ranked[slot].index = i;
        ++palette->rankedCount;
    }
    std::stable_sort(palette->ranked, palette->ranked + palette->rankedCount, rankGreater);
    /* 排名项的得分回写到条目（供 AskResult 展示） */
    for (int32_t i = 0; i < palette->rankedCount; ++i) {
        PaletteEntry* entry = nullptr;
        const int32_t idx = palette->ranked[i].index;
        if (idx < palette->entryCount) {
            entry = &palette->entries[idx];
        } else {
            const int32_t pi = idx - palette->entryCount;
            if (pi < palette->pushedCount) {
                entry = &palette->pushed[pi];
            }
        }
        if (entry != nullptr) {
            entry->score = palette->ranked[i].score;
        }
    }
}

}  // namespace

extern "C" {

/* ── 生命周期 ─────────────────────────────────────────────────────────── */

XgStatus XgCommandPalette_Create(XgCommandPalette** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败路径不写出参**（E0 档；CommandPalette.h 明写「失败时不写」）：实例只在
     *   **成功之后**一次性交出 ⇒ 调用方在失败时拿到的仍是自己的原值。 */
    void* memory = nullptr;
    XgStatus st = XgMem_Alloc(sizeof(XgCommandPalette), &memory);
    if (st != XG_OK) {
        return st;
    }
    XgCommandPalette* palette = static_cast<XgCommandPalette*>(memory);
    memset(palette, 0, sizeof(*palette));
    palette->owner = XgThread_Current();
    palette->state = XG_COMMAND_PALETTE_STATE_IDLE;
    palette->providerStatus = XG_OK;
    palette->focusOwner = XG_HANDLE_NULL;
    palette->focusRestore = XG_HANDLE_NULL;
    palette->host = XG_HANDLE_NULL;
    *out = palette;  /* 成功才交出（失败路径一律不写） */
    return XG_OK;
}

void XgCommandPalette_Destroy(XgCommandPalette* palette) {
    if (palette == nullptr) {
        return;
    }
    XgArena_Destroy(palette->brushArena);
    XgMem_Free(palette);
}

/* ── 命令注册 ─────────────────────────────────────────────────────────── */

XgStatus XgCommandPalette_AddCommand(XgCommandPalette* palette, const char* id,
                                      const char* title, const char* keywords) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(id) || !xgcomp::IsText(title)) {
        return XG_BAD_PARAM;
    }
    for (int32_t i = 0; i < palette->entryCount; ++i) {
        if (xgcomp::TextEquals(palette->entries[i].id, id)) {
            return XG_ALREADY_EXISTS;
        }
    }
    if (palette->entryCount >= XG_COMMAND_PALETTE_MAX_ENTRIES) {
        return XG_OVERFLOW;
    }
    PaletteEntry& entry = palette->entries[palette->entryCount];
    memset(&entry, 0, sizeof(entry));
    st = xgcomp::CopyText(id, entry.id, sizeof(entry.id));
    if (st != XG_OK) {
        return st;
    }
    st = xgcomp::CopyText(title, entry.title, sizeof(entry.title));
    if (st != XG_OK) {
        return st;
    }
    if (xgcomp::IsText(keywords)) {
        st = xgcomp::CopyText(keywords, entry.keywords, sizeof(entry.keywords));
        if (st != XG_OK) {
            return st;
        }
    }
    ++palette->entryCount;
    return XG_OK;
}

/* ── 查询与取数 ───────────────────────────────────────────────────────── */

XgStatus XgCommandPalette_SetQuery(XgCommandPalette* palette, const char* query) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    const char* text = (query != nullptr) ? query : "";
    if (strlen(text) + 1 > sizeof(palette->query)) {
        return XG_RANGE;
    }
    memset(palette->query, 0, sizeof(palette->query));
    st = xgcomp::CopyText(text, palette->query, sizeof(palette->query));
    if (st != XG_OK) {
        return st;
    }
    /* 新查询作废上一轮的异步候选与排名 */
    palette->pushedCount = 0;
    palette->rankedCount = 0;

    if (palette->provider == nullptr) {
        palette->state = XG_COMMAND_PALETTE_STATE_READY;
        recompute(palette);
        return XG_OK;
    }
    palette->state = XG_COMMAND_PALETTE_STATE_PENDING;
    palette->inProvider = true;
    const XgStatus providerStatus = palette->provider(palette->query, palette->providerUser);
    palette->inProvider = false;
    palette->providerStatus = providerStatus;
    if (providerStatus != XG_OK) {
        /* 取数失败 ≠ 空结果：失败码回传，状态转 READY（无结果） */
        palette->state = XG_COMMAND_PALETTE_STATE_READY;
        recompute(palette);
        return providerStatus;
    }
    return XG_OK;
}

XgStatus XgCommandPalette_Complete(XgCommandPalette* palette) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    palette->state = XG_COMMAND_PALETTE_STATE_READY;
    recompute(palette);
    return XG_OK;
}

XgStatus XgCommandPalette_PushEntry(XgCommandPalette* palette, const char* id,
                                     const char* title, const char* keywords) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(id) || !xgcomp::IsText(title)) {
        return XG_BAD_PARAM;
    }
    const bool inWindow = palette->inProvider
                          || palette->state == XG_COMMAND_PALETTE_STATE_PENDING;
    if (!inWindow) {
        return XG_BUSY;  /* 没有取数窗口 */
    }
    const int32_t total = palette->entryCount + palette->pushedCount;
    for (int32_t i = 0; i < total; ++i) {
        const PaletteEntry* entry = entryAt(palette, i);
        if (entry != nullptr && xgcomp::TextEquals(entry->id, id)) {
            return XG_ALREADY_EXISTS;
        }
    }
    if (palette->pushedCount >= XG_COMMAND_PALETTE_MAX_PUSHED) {
        return XG_OVERFLOW;
    }
    PaletteEntry& entry = palette->pushed[palette->pushedCount];
    memset(&entry, 0, sizeof(entry));
    st = xgcomp::CopyText(id, entry.id, sizeof(entry.id));
    if (st != XG_OK) {
        return st;
    }
    st = xgcomp::CopyText(title, entry.title, sizeof(entry.title));
    if (st != XG_OK) {
        return st;
    }
    if (xgcomp::IsText(keywords)) {
        st = xgcomp::CopyText(keywords, entry.keywords, sizeof(entry.keywords));
        if (st != XG_OK) {
            return st;
        }
    }
    ++palette->pushedCount;
    return XG_OK;
}

XgStatus XgCommandPalette_AskState(XgCommandPalette* palette, XgCommandPaletteState* out) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = palette->state;
    return XG_OK;
}

XgStatus XgCommandPalette_AskResultCount(XgCommandPalette* palette, int32_t* count) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    *count = (palette->state == XG_COMMAND_PALETTE_STATE_READY) ? palette->rankedCount : 0;
    return XG_OK;
}

XgStatus XgCommandPalette_AskProviderStatus(XgCommandPalette* palette, XgStatus* out) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = palette->providerStatus;
    return XG_OK;
}

XgStatus XgCommandPalette_AskResult(XgCommandPalette* palette, int32_t index,
                                     XgCommandPaletteEntry* out) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (palette->state != XG_COMMAND_PALETTE_STATE_READY) {
        return XG_RANGE;  /* 结果尚未就绪 */
    }
    if (index < 0 || index >= palette->rankedCount) {
        return XG_RANGE;
    }
    const PaletteEntry* entry = entryAt(palette, palette->ranked[index].index);
    if (entry == nullptr) {
        return XG_NOT_FOUND;
    }
    memset(out, 0, sizeof(*out));
    memcpy(out->id, entry->id, sizeof(out->id));
    memcpy(out->title, entry->title, sizeof(out->title));
    memcpy(out->keywords, entry->keywords, sizeof(out->keywords));
    out->score = palette->ranked[index].score;
    return XG_OK;
}

/* ── 命令执行 ─────────────────────────────────────────────────────────── */

XgStatus XgCommandPalette_SetCommandHandler(XgCommandPalette* palette,
                                             XgCommandPaletteCommandFn fn, void* user) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    palette->commandFn = fn;
    palette->commandUser = user;
    return XG_OK;
}

XgStatus XgCommandPalette_Activate(XgCommandPalette* palette, int32_t index) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    if (palette->state != XG_COMMAND_PALETTE_STATE_READY) {
        return XG_RANGE;
    }
    if (index < 0 || index >= palette->rankedCount) {
        return XG_RANGE;
    }
    if (palette->commandFn == nullptr) {
        return XG_NOT_IMPLEMENTED;
    }
    const PaletteEntry* entry = entryAt(palette, palette->ranked[index].index);
    if (entry == nullptr) {
        return XG_NOT_FOUND;
    }
    return palette->commandFn(entry->id, palette->commandUser);
}

XgStatus XgCommandPalette_SetProvider(XgCommandPalette* palette,
                                       XgCommandPaletteProviderFn fn, void* user) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    palette->provider = fn;
    palette->providerUser = user;
    return XG_OK;
}

/* ── 焦点令牌 ─────────────────────────────────────────────────────────── */

XgStatus XgCommandPalette_Open(XgCommandPalette* palette, XgWidget inputWidget,
                                XgWidget previousFocus) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    if (inputWidget == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (palette->opened) {
        return XG_BUSY;  /* 已打开：焦点令牌不变 */
    }
    palette->opened = true;
    palette->focusOwner = inputWidget;
    palette->focusRestore = previousFocus;
    return XG_OK;
}

XgStatus XgCommandPalette_Close(XgCommandPalette* palette) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    if (!palette->opened) {
        return XG_OK;  /* 幂等 */
    }
    palette->opened = false;
    palette->focusOwner = XG_HANDLE_NULL;
    return XG_OK;
}

XgStatus XgCommandPalette_AskFocus(XgCommandPalette* palette, XgWidget* outOwner,
                                    XgWidget* outRestore) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    if (outOwner == nullptr) {
        return XG_BAD_PARAM;
    }
    *outOwner = palette->opened ? palette->focusOwner : XG_HANDLE_NULL;
    if (outRestore != nullptr) {
        *outRestore = palette->focusRestore;
    }
    return XG_OK;
}

/* ── 宿主控件挂载 ─────────────────────────────────────────────────────── */

XgStatus XgCommandPalette_Attach(XgCommandPalette* palette, XgWidget host) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    if (host == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (palette->host != XG_HANDLE_NULL) {
        return XG_BUSY;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    st = XgWidget_AskKind(host, &kind);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_SetPaintHandler(host, &palettePaint, palette);
    if (st != XG_OK) {
        return st;
    }
    palette->host = host;
    return XG_OK;
}

XgStatus XgCommandPalette_Detach(XgCommandPalette* palette) {
    XgStatus st = checkPalette(palette);
    if (st != XG_OK) {
        return st;
    }
    if (palette->host == XG_HANDLE_NULL) {
        return XG_OK;
    }
    XgWidget host = palette->host;
    palette->host = XG_HANDLE_NULL;
    return XgWidget_SetPaintHandler(host, nullptr, nullptr);
}

}  // extern "C"
