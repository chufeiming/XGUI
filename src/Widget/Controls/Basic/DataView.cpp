/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   DataView.cpp
 *  模块:   widget（L7 控件与样式） / dataview（数据视图：表格/卡片投影与取文）
 *  职责:   数据视图控件的数据源/呈现形态/列定义/单元格取文值模型与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **DataView 消费 View，不重复实现虚拟化**：数据源（`XgView`）负责行数、
 *      虚拟化窗口与节点回收；本控件只做**投影**（列、宽度、单元格取文）。
 *      **单元格文本的唯一来源是 cell provider**：本控件在绘制阶段向 provider
 *      取文；视图的行委托**不得**重复产出文本。
 *
 *      **列标题由控件复制持有**：`AskColumn()` 返回的 title 是 **borrowed**
 *      （仅调用内有效）；列宽 0 表示按内容自适应。
 *      **形态切换不改写角色**：GRID/CARD 可运行时切换，但已注册的 a11y 角色
 *      不可变 ⇒ 默认角色在**绘制时**才登记（给宿主留出"可见前注册 GROUP"的
 *      窗口）；`SetPresentation()` **绝不**触碰角色。
 *
 *      **取文回调内禁止改状态**：provider 被调用期间，控件的任何值模型写入
 *      一律以 `XG_WIDGET_STATE_MUTATED` 拒绝（修改不生效）。
 *      **v1 不做单元格选择模型**：本控件对指针而言是纯呈现对象。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、draw/brush、draw/color,
 *          draw/rect、layout/scroll、render/paintcmd、render/paintsink,
 *          widget/a11y、widget/dataview、widget/style、widget/view,
 *          widget/widget、widget/internal/controls/basic/dataviewimpl
 *  导出:   XgDataView_SetSource、XgDataView_AskSource、XgDataView_SetPresentation、
 *          XgDataView_AskPresentation、XgDataView_AddColumn、
 *          XgDataView_RemoveColumn、XgDataView_AskColumnCount、
 *          XgDataView_SetColumn、XgDataView_AskColumn、
 *          XgDataView_SetCellProvider、XgIDataView_DefaultPaint、
 *          XgIDataView_ResetRegistry、XgIDataView_HitTest
 *  不变量: 列数非负且 <= kMaxColumns；列索引落在 [0, 列数)；数据源至多一个；
 *          单元格文本只来自 cell provider；取文回调内改状态被拒；角色不被
 *          形态切换改写
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：数据视图控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Widget/Internal/Controls/Basic/DataViewImpl.h"

#include <string.h>

#include <cmath>
#include <mutex>
#include <unordered_map>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Layout/Scroll.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/DataView.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/View.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（底色 / 表头与分隔线）。
constexpr int32_t kBrushSlotCount = 2;

/// 画刷槽位：底色。
constexpr int32_t kSlotBackground = 0;

/// 画刷槽位：表头带与分隔线。
constexpr int32_t kSlotLine = 1;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 列数上限（内存自限；越界以 XG_RANGE 拒绝）。
constexpr int32_t kMaxColumns = 128;

/// 默认行高（逻辑像素）——样式未给行高时的兜底。
constexpr float kDefaultRowHeight = 24.0f;

/// 卡片形态下的卡片内缩（逻辑像素）。
constexpr float kCardInset = 4.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 一列的描述（标题由控件复制持有）。
struct DataViewColumn {
    char* title = nullptr;  ///< 列标题副本（XgMem_Alloc；NUL 结尾）
    float width = 0.0f;     ///< 列宽（0 = 按内容自适应）
};

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                        ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr};             ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                        ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false};                  ///< 颜色是否已记录
};

/// 数据视图控件状态（每个控件一份；由其亲和线程独占访问）。
struct DataViewState {
    XgWidget             widget = XG_HANDLE_NULL;                        ///< 控件句柄
    XgView               source = XG_HANDLE_NULL;                       ///< 数据源（**借用**）
    XgDataViewPresentation presentation = XG_DATAVIEW_PRESENTATION_GRID; ///< 呈现形态
    DataViewColumn      columns[kMaxColumns];                           ///< 列定义
    int32_t             columnCount = 0;                                ///< 列数
    XgDataViewCellFn    provider = nullptr;                             ///< 单元格取文回调
    void*               providerUser = nullptr;                         ///< 回调用户数据
    bool                inProvider = false;                             ///< 取文回调进行中
    BrushSet            brushes;                                        ///< 绘制用画刷
};

/// 数据视图状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
struct DataViewRegistry {
    ~DataViewRegistry();  ///< 进程退出时的兜底清扫（标题副本与画刷 Arena）
    std::mutex mutex;                                     ///< 保护 states
    std::unordered_map<XgHandle, DataViewState> states;    ///< 控件句柄 → 状态
};

DataViewRegistry& registry() {
    static DataViewRegistry reg;
    return reg;
}

/* ── 文本与样式辅助 ───────────────────────────────────────────────────── */

/// 复制一段文本（控件持有副本；调用方可复用其缓冲区）。
XgStatus copyText(const char* src, char** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (src == nullptr) {
        src = "";
    }
    const size_t bytes = strlen(src);
    void* raw = nullptr;
    XgStatus st = XgMem_Alloc(bytes + 1u, &raw);
    if (st != XG_OK) {
        return st;
    }
    char* buffer = static_cast<char*>(raw);
    memcpy(buffer, src, bytes + 1u);  /* 含结尾 NUL */
    *out = buffer;
    return XG_OK;
}

/// 释放一段文本副本（幂等）。
void releaseText(char** text) {
    if (text == nullptr || *text == nullptr) {
        return;
    }
    XgMem_Free(*text);
    *text = nullptr;
}

/// 两个样式色是否相同。
bool sameColor(const XgStyleColor& a, const XgStyleColor& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

/// 分量钳位到 [0,1]。
float clamp01(float v) {
    if (!(v > 0.0f)) {
        return 0.0f;
    }
    if (v > 1.0f) {
        return 1.0f;
    }
    return v;
}

/// 归一化分量 → 8 位通道（四舍五入）。
uint8_t toChannel(float v) {
    return static_cast<uint8_t>(clamp01(v) * 255.0f + 0.5f);
}

/// 取样式默认色（该种类无此属性时用兜底色）。
XgStyleColor defaultColor(XgWidgetKind kind, XgStylePropId prop, const XgStyleColor& fallback) {
    XgStyleValue value;
    if (XgStyle_AskDefault(kind, prop, &value) == XG_OK && value.type == XG_STYLE_VALUE_COLOR) {
        return value.color;
    }
    return fallback;
}

/// 取（必要时重建）某绘制槽位的实色画刷。
XgStatus brushFor(BrushSet* set, int32_t slot, const XgStyleColor& color, const XgBrush** out) {
    if (set == nullptr || out == nullptr || slot < 0 || slot >= kBrushSlotCount) {
        return XG_BAD_PARAM;
    }
    if (set->arena == nullptr) {
        XgStatus st = XgArena_Create(kPaintArenaCapacity, &set->arena);
        if (st != XG_OK) {
            return st;
        }
    }
    if (set->brush[slot] != nullptr && set->hasColor[slot] && sameColor(set->color[slot], color)) {
        *out = set->brush[slot];
        return XG_OK;
    }
    XgColor solid = XgColor_FromRgba(toChannel(color.r), toChannel(color.g), toChannel(color.b),
                                     toChannel(color.a));
    XgBrush* brush = nullptr;
    XgStatus st = XgBrush_CreateSolid(set->arena, &solid, &brush);
    if (st != XG_OK) {
        return st;
    }
    set->brush[slot] = brush;
    set->color[slot] = color;
    set->hasColor[slot] = true;
    *out = brush;
    return XG_OK;
}

/// 非负值。
float nonNegative(float v) {
    return (v > 0.0f) ? v : 0.0f;
}

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
XgStatus checkDataView(XgWidget w, XgWidgetKind* kind) {
    if (w == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgWidget_AskKind(w, kind);
    if (st == XG_WRONG_PARTITION) {
        return XG_BAD_PARAM;  /* 不是控件句柄（分区不符）⇒ 视作无效句柄 */
    }
    if (st != XG_OK) {
        return st;
    }
    if (*kind != XG_WIDGET_KIND_VIEW) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupDataView(XgWidget w, DataViewState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkDataView(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    DataViewRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(DataViewRegistry& reg) {
    if (reg.states.size() <= kPurgeThreshold) {
        return;
    }
    for (auto it = reg.states.begin(); it != reg.states.end(); ) {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        if (XgWidget_AskState(it->first, &state) == XG_STALE_HANDLE) {
            for (int32_t i = 0; i < it->second.columnCount; ++i) {
                releaseText(&it->second.columns[i].title);
            }
            XgArena_Destroy(it->second.brushes.arena);
            it = reg.states.erase(it);
        } else {
            ++it;
        }
    }
}

/// 取（必要时创建）控件状态。
XgStatus acquireDataView(XgWidget w, DataViewState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkDataView(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    DataViewRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        DataViewState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态；**取文回调进行中则拒绝写入**（修改不生效）。
XgStatus acquireMutable(XgWidget w, DataViewState** out) {
    XgStatus st = acquireDataView(w, out, nullptr);
    if (st != XG_OK) {
        return st;
    }
    if ((*out)->inProvider) {
        return XG_WIDGET_STATE_MUTATED;  /* 绘制回调内尝试修改状态（修改未生效） */
    }
    return XG_OK;
}

/* ── 绘制辅助 ─────────────────────────────────────────────────────────── */

/// 逻辑像素矩形 → 设备像素矩形（按缩放折算；边界外扩取整）。
XgRectI toDeviceRect(const XgRectF& local, float scale) {
    const float s = (scale > 0.0f) ? scale : 1.0f;
    const float x0 = std::floor(local.origin.x * s);
    const float y0 = std::floor(local.origin.y * s);
    const float x1 = std::ceil((local.origin.x + local.size.width) * s);
    const float y1 = std::ceil((local.origin.y + local.size.height) * s);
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

/// 算列边界（各列的左边界与宽度；自适应列平分剩余空间）。
///
/// @param[in]  state   控件状态。
/// @param[in]  width   可用宽度（逻辑像素）。
/// @param[out] outLeft 各列左边界（长度 = 列数）。
/// @param[out] outWidth 各列宽度（长度 = 列数）。
void columnLayout(const DataViewState* state, float width,
                  float* outLeft, float* outWidth) {
    float fixedTotal = 0.0f;
    int32_t adaptive = 0;
    for (int32_t i = 0; i < state->columnCount; ++i) {
        if (state->columns[i].width > 0.0f) {
            fixedTotal += state->columns[i].width;
        } else {
            ++adaptive;
        }
    }
    const float remaining = nonNegative(width - fixedTotal);
    const float adaptiveWidth = (adaptive > 0) ? (remaining / static_cast<float>(adaptive)) : 0.0f;
    float x = 0.0f;
    for (int32_t i = 0; i < state->columnCount; ++i) {
        const float w = (state->columns[i].width > 0.0f) ? state->columns[i].width : adaptiveWidth;
        outLeft[i] = x;
        outWidth[i] = w;
        x += w;
    }
}

}  // namespace

extern "C" {

/* ── 冻结的十个公开导出 ───────────────────────────────────────────────── */

XgStatus XgDataView_SetSource(XgDataView view, XgView source) {
    DataViewState* state = nullptr;
    XgStatus st = acquireMutable(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (source != XG_HANDLE_NULL) {
        /* 校验数据源确实是活着的视图（借用；不取得所有权）。 */
        int64_t itemCount = 0;
        st = XgView_AskItemCount(source, &itemCount);
        if (st != XG_OK) {
            return (st == XG_STALE_HANDLE) ? XG_STALE_HANDLE : XG_BAD_PARAM;
        }
    }
    state->source = source;
    (void)XgWidget_QueueRelayout(view);
    return XG_OK;
}

XgStatus XgDataView_AskSource(XgDataView view, XgView* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = XG_HANDLE_NULL;
    DataViewState* state = nullptr;
    XgStatus st = lookupDataView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state != nullptr) {
        *out = state->source;
    }
    return XG_OK;
}

XgStatus XgDataView_SetPresentation(XgDataView view, XgDataViewPresentation presentation) {
    if (presentation != XG_DATAVIEW_PRESENTATION_GRID &&
        presentation != XG_DATAVIEW_PRESENTATION_CARD) {
        return XG_BAD_PARAM;
    }
    DataViewState* state = nullptr;
    XgStatus st = acquireMutable(view, &state);
    if (st != XG_OK) {
        return st;
    }
    state->presentation = presentation;
    /* ⚠ **不触碰无障碍角色**：角色创建后不可变，卡片形态由宿主在可见前注册
     *   GROUP；形态切换只改布局。 */
    (void)XgWidget_QueueRelayout(view);
    return XG_OK;
}

XgStatus XgDataView_AskPresentation(XgDataView view, XgDataViewPresentation* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = XG_DATAVIEW_PRESENTATION_GRID;
    DataViewState* state = nullptr;
    XgStatus st = lookupDataView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state != nullptr) {
        *out = state->presentation;
    }
    return XG_OK;
}

XgStatus XgDataView_AddColumn(XgDataView view, const XgDataViewColumnOpts* spec, int32_t* outIndex) {
    if (spec == nullptr || outIndex == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 版本守卫：按旧头编译的调用方会被**大声拒绝**，而不是静默越界读。 */
    if (spec->structSize != static_cast<int32_t>(sizeof(XgDataViewColumnOpts))) {
        return XG_BAD_PARAM;
    }
    if (spec->width < 0.0f) {
        return XG_RANGE;
    }
    DataViewState* state = nullptr;
    XgStatus st = acquireMutable(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state->columnCount >= kMaxColumns) {
        return XG_RANGE;
    }
    char* title = nullptr;
    st = copyText(spec->title, &title);
    if (st != XG_OK) {
        return st;
    }
    const int32_t index = state->columnCount;
    state->columns[index].title = title;
    state->columns[index].width = spec->width;
    state->columnCount = index + 1;
    *outIndex = index;
    (void)XgWidget_QueueRelayout(view);
    return XG_OK;
}

XgStatus XgDataView_RemoveColumn(XgDataView view, int32_t index) {
    DataViewState* state = nullptr;
    XgStatus st = acquireMutable(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= state->columnCount) {
        return XG_RANGE;
    }
    releaseText(&state->columns[index].title);
    for (int32_t i = index; i + 1 < state->columnCount; ++i) {
        state->columns[i] = state->columns[i + 1];
    }
    state->columnCount -= 1;
    state->columns[state->columnCount].title = nullptr;
    state->columns[state->columnCount].width = 0.0f;
    (void)XgWidget_QueueRelayout(view);
    return XG_OK;
}

XgStatus XgDataView_AskColumnCount(XgDataView view, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = 0;
    DataViewState* state = nullptr;
    XgStatus st = lookupDataView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state != nullptr) {
        *out = state->columnCount;
    }
    return XG_OK;
}

XgStatus XgDataView_SetColumn(XgDataView view, int32_t index, const XgDataViewColumnOpts* spec) {
    if (spec == nullptr) {
        return XG_BAD_PARAM;
    }
    if (spec->structSize != static_cast<int32_t>(sizeof(XgDataViewColumnOpts))) {
        return XG_BAD_PARAM;
    }
    if (spec->width < 0.0f) {
        return XG_RANGE;
    }
    DataViewState* state = nullptr;
    XgStatus st = acquireMutable(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= state->columnCount) {
        return XG_RANGE;
    }
    char* title = nullptr;
    st = copyText(spec->title, &title);
    if (st != XG_OK) {
        return st;
    }
    releaseText(&state->columns[index].title);
    state->columns[index].title = title;
    state->columns[index].width = spec->width;
    (void)XgWidget_QueueRelayout(view);
    return XG_OK;
}

XgStatus XgDataView_AskColumn(XgDataView view, int32_t index, XgDataViewColumnOpts* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (out->structSize != static_cast<int32_t>(sizeof(XgDataViewColumnOpts))) {
        return XG_BAD_PARAM;  /* 版本守卫：调用方须先置 structSize */
    }
    DataViewState* state = nullptr;
    XgStatus st = lookupDataView(view, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || index < 0 || index >= state->columnCount) {
        return XG_RANGE;
    }
    /* ⚠ **逐字段写**（不做整结构体赋值）：公共结构体日后在末尾追加字段时，
     *   整结构体赋值会按库侧 sizeof 写满调用方的缓冲区。 */
    out->title = state->columns[index].title;  /* borrowed（仅调用内有效） */
    out->width = state->columns[index].width;
    return XG_OK;
}

XgStatus XgDataView_SetCellProvider(XgDataView view, XgDataViewCellFn fn, void* user) {
    DataViewState* state = nullptr;
    XgStatus st = acquireMutable(view, &state);
    if (st != XG_OK) {
        return st;
    }
    /* 借用副本：控件不拥有 user，销毁时不调用回调、不释放 user。 */
    state->provider = fn;
    state->providerUser = user;
    (void)XgWidget_QueueRepaint(view);
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIDataView_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    DataViewState* state = nullptr;
    XgStatus st = lookupDataView(w, &state);
    if (st != XG_OK) {
        return st;
    }
    /* ⚠ **默认角色在绘制时才登记**：卡片形态要求宿主在可见前注册 GROUP，
     *   而角色创建后不可变 ⇒ 不能在更早的时刻抢下 TABLE。 */
    (void)XgA11y_Register(w, XG_ROLE_DATAVIEW_DEFAULT);
    if (state == nullptr) {
        return XG_OK;  /* 未配置过：没有可画的内容 */
    }
    if (ctx->cmdSink == nullptr) {
        return XG_OK;  /* 无命令接收器：无可提交的内容（不是错误） */
    }
    XgRectF bounds;
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f ||
        bounds.size.height <= 0.0f) {
        return XG_OK;  /* 未完成布局：没有可画的矩形 */
    }

    /* 数据源的概念行数（虚拟化由 View 负责，本控件只消费）。 */
    int64_t itemCount = 0;
    if (state->source != XG_HANDLE_NULL) {
        if (XgView_AskItemCount(state->source, &itemCount) != XG_OK) {
            itemCount = 0;
        }
    }
    if (itemCount < 0) {
        itemCount = 0;
    }

    const float rowHeight = kDefaultRowHeight;
    const XgStyleColor backgroundColor = defaultColor(XG_WIDGET_KIND_VIEW,
                                                       XG_STYLE_PROP_BACKGROUND_COLOR,
                                                       XgStyleColor{0.16f, 0.16f, 0.16f, 1.0f});
    const XgStyleColor lineColor = defaultColor(XG_WIDGET_KIND_VIEW, XG_STYLE_PROP_BORDER,
                                                 XgStyleColor{0.4f, 0.4f, 0.4f, 1.0f});
    const XgBrush* backgroundBrush = nullptr;
    st = brushFor(&state->brushes, kSlotBackground, backgroundColor, &backgroundBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* lineBrush = nullptr;
    st = brushFor(&state->brushes, kSlotLine, lineColor, &lineBrush);
    if (st != XG_OK) {
        return st;
    }

    XgRectF box;
    box.origin.x = 0.0f;
    box.origin.y = 0.0f;
    box.size.width = bounds.size.width;
    box.size.height = bounds.size.height;
    st = emitFillRect(ctx, box, backgroundBrush);
    if (st != XG_OK) {
        return st;
    }

    /* 可见行区间：滚动偏移走 L6（本控件不另存偏移）。 */
    float offset = 0.0f;
    if (XgScroll_AskOffset(w, XG_SCROLL_AXIS_V, &offset) != XG_OK) {
        offset = 0.0f;
    }
    if (offset < 0.0f) {
        offset = 0.0f;
    }
    const int64_t firstRow = static_cast<int64_t>(offset / rowHeight);
    const int32_t visibleRows =
        static_cast<int32_t>(bounds.size.height / rowHeight) + 1;

    /* 列边界（自适应列平分剩余空间）。 */
    float left[kMaxColumns];
    float width[kMaxColumns];
    columnLayout(state, bounds.size.width, left, width);

    const bool card = (state->presentation == XG_DATAVIEW_PRESENTATION_CARD);
    const int32_t visitColumns = card ? 1 : state->columnCount;

    for (int32_t i = 0; i < visibleRows; ++i) {
        const int64_t row = firstRow + static_cast<int64_t>(i);
        if (row >= itemCount) {
            break;  /* 越过数据源行数：没有更多内容 */
        }
        if (row < 0) {
            return XG_WIDGET_VIEW_RANGE_INVALID;  /* 行越界（防御性） */
        }
        if (!card && (state->columnCount == 0)) {
            break;  /* 没有列定义：没有单元格 */
        }
        /* 网格：行分隔线 + 列分隔线；卡片：卡片底。 */
        if (card) {
            XgRectF cardRect;
            cardRect.origin.x = kCardInset;
            cardRect.origin.y = static_cast<float>(row) * rowHeight + kCardInset;
            cardRect.size.width = nonNegative(bounds.size.width - kCardInset * 2.0f);
            cardRect.size.height = nonNegative(rowHeight - kCardInset * 2.0f);
            st = emitFillRect(ctx, cardRect, lineBrush);
            if (st != XG_OK) {
                return st;
            }
        } else {
            XgRectF separator;
            separator.origin.x = 0.0f;
            separator.origin.y = static_cast<float>(row) * rowHeight;
            separator.size.width = bounds.size.width;
            separator.size.height = 1.0f;
            st = emitFillRect(ctx, separator, lineBrush);
            if (st != XG_OK) {
                return st;
            }
            for (int32_t column = 0; column < state->columnCount; ++column) {
                if (width[column] <= 0.0f) {
                    continue;
                }
                XgRectF divider;
                divider.origin.x = left[column] + width[column];
                divider.origin.y = 0.0f;
                divider.size.width = 1.0f;
                divider.size.height = bounds.size.height;
                st = emitFillRect(ctx, divider, lineBrush);
                if (st != XG_OK) {
                    return st;
                }
            }
        }

        /* 取文：单元格文本的**唯一来源**是 cell provider。 */
        for (int32_t column = 0; column < visitColumns; ++column) {
            if (!card && (column < 0 || column >= state->columnCount)) {
                return XG_WIDGET_VIEW_RANGE_INVALID;  /* 列越界 */
            }
            if (state->provider == nullptr) {
                continue;  /* 未注册取文回调：没有文本可取 */
            }
            const char* text = nullptr;
            state->inProvider = true;
            const XgStatus pst = state->provider(w, row, static_cast<int32_t>(column), &text,
                                                 state->providerUser);
            state->inProvider = false;
            if (pst != XG_OK) {
                return pst;  /* 提供者的错误码原样上抛（含越界） */
            }
            /* ⚠ 文本本身**不在本实现内画出**：字形批需要 L3 排版结果，
             *   控件层不自行排版（与既有 13 个控件同约定）。 */
            (void)text;
        }
    }
    return XG_OK;
}

bool XgIDataView_HitTest(XgWidget w, float x, float y) {
    (void)w;
    (void)x;
    (void)y;
    /* 数据视图**不接收指针事件**（不进命中链）：v1 不做单元格选择模型。 */
    return false;
}

}  // extern "C"

/* ── 注册表清扫（退出时由 L7 关闭流程调用） ──────────────────────────── */

XgStatus XgIDataView_ResetRegistry(void) {
    DataViewRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    for (auto& kv : reg.states) {
        for (int32_t i = 0; i < kv.second.columnCount; ++i) {
            releaseText(&kv.second.columns[i].title);
        }
        XgArena_Destroy(kv.second.brushes.arena);
    }
    reg.states.clear();
    return XG_OK;
}

/* ── 注册表的兜底清扫（进程退出时） ──────────────────────────────────────
 *
 * ⚠ **不能在这里调用本控件的 ResetRegistry**：那会经 registry() 重新取到
 *   **正在析构**的静态对象 ⇒ 未定义行为。静态析构与清扫必须是同一件事。
 */
DataViewRegistry::~DataViewRegistry() {
    for (auto& kv : states) {
        for (int32_t i = 0; i < kv.second.columnCount; ++i) {
            releaseText(&kv.second.columns[i].title);
        }
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
