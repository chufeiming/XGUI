/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   StatusBar.cpp
 *  模块:   widget（L7 控件与样式） / statusbar（状态栏：分区、文本与伸缩比）
 *  职责:   状态栏控件的分区集合、伸缩比分配、分区矩形求解与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **分区是"带伸缩比的一段"**（冻结头说明）：状态栏的典型形态是"左：提示
 *      文本……右：时间"。每个分区带自己的文本、对齐方式与伸缩比。
 *      **伸缩比是相对权重，不是绝对宽度**：2:1 表示两分区按 2:1 分配**多余
 *      空间**。本实现把它落成"按伸缩比分配控件宽度"——因为状态栏没有布局引擎
 *      替它摆放分区，而分区文本的自然宽度需要 L3 文本度量（尚未落地）。
 *      **伸缩比为 0 的分区不参与分配**（宽度为 0）；**全部分区伸缩比都为 0
 *      时等分**（否则分区矩形并起来就不等于控件宽，违反头注释的不变量）。
 *
 *      **状态栏无交互状态机**（冻结头说明）：它不接收指针事件，鼠标穿透语义
 *      由宿主保证。故本控件**不驱动任何 XG_STATE_\* 位**——这是"四件套"在
 *      无交互控件上的正确形态：无状态机 ≠ 造假状态。
 *
 *      **默认绘制只画几何**：分区底色 + 分区分隔竖线。文本由上层经
 *      `XgWidget_SetHooks()` 绘制（字形批需要 L3 排版结果）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、render/paintcmd、render/paintsink、
 *          widget/a11y、widget/style、widget/widget、
 *          widget/internal/statusbarimpl
 *  导出:   XgStatusBar_AddSection、XgStatusBar_RemoveSection、
 *          XgStatusBar_AskSectionCount、XgStatusBar_SetText、
 *          XgStatusBar_AskText、XgStatusBar_SetStretch、
 *          XgStatusBar_AskStretch、XgStatusBar_AskSectionRect、
 *          XgIStatusBar_DefaultPaint
 *  不变量: 分区数非负；伸缩比 >= 0；分区矩形恒互不重叠且横向并起来等于控件宽；
 *          文本与伸缩比的修改不改变分区数
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 状态栏控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Widget/Internal/Controls/Chrome/StatusBarImpl.h"

#include "Widget/Internal/Controls/ResetRegistry.h"
#include <string.h>

#include <cmath>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（底色/边框/高亮/强调）。
constexpr int32_t kBrushSlotCount = 4;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 分区数上限（防止误用导致的巨量分配）。
constexpr int32_t kMaxSectionCount = 4096;

/// 分隔竖线宽度（逻辑像素）。
constexpr float kSeparatorWidth = 1.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 一个状态栏分区。
struct Section {
    std::string   text;    ///< 分区文本
    float         stretch = 0.0f; ///< 伸缩比（>= 0）
    XgStatusAlign align = XG_STATUS_ALIGN_LEFT; ///< 文本对齐方式
};

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                        ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr, nullptr, nullptr}; ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                        ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false, false, false};    ///< 颜色是否已记录
};

/// 状态栏控件状态（每个控件一份；由其亲和线程独占访问）。
struct StatusBarState {
    XgWidget widget = XG_HANDLE_NULL;  ///< 控件句柄
    std::vector<Section> sections;     ///< 分区集合
    BrushSet brushes;                  ///< 绘制用画刷
};

/// 状态栏状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
///
/// **状态按值存放**（不是指针）：`std::unordered_map` 的元素引用在插入/删除
/// 其它元素时**保持有效**，故取出的状态指针在整个调用期间有效；同时免去
/// 手工分配与释放（内核的一切分配走 XgMem/Arena，17 篇 §4）。
struct StatusBarRegistry {
    ~StatusBarRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex mutex;                                       ///< 保护 states
    std::unordered_map<XgHandle, StatusBarState> states;     ///< 控件句柄 → 状态
};

StatusBarRegistry& registry() {
    static StatusBarRegistry reg;
    return reg;
}

/* ── 样式与画刷辅助 ───────────────────────────────────────────────────── */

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

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
XgStatus checkStatusBar(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_STATUSBAR) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupStatusBar(XgWidget w, StatusBarState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkStatusBar(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    StatusBarRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(StatusBarRegistry& reg) {
    if (reg.states.size() <= kPurgeThreshold) {
        return;
    }
    for (auto it = reg.states.begin(); it != reg.states.end(); ) {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        if (XgWidget_AskState(it->first, &state) == XG_STALE_HANDLE) {
            XgArena_Destroy(it->second.brushes.arena);
            it = reg.states.erase(it);
        } else {
            ++it;
        }
    }
}

/// 注册控件的可访问影子（幂等；应用已显式指定角色时不覆盖）。
void ensureSemantics(XgWidget w) {
    XgStatus st = XgA11y_Register(w, XG_ROLE_STATUSBAR_DEFAULT);
    (void)st;
}

/// 取（必要时创建）控件状态。
XgStatus acquireStatusBar(XgWidget w, StatusBarState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkStatusBar(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    StatusBarRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        StatusBarState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, StatusBarState** out) {
    bool created = false;
    XgStatus st = acquireStatusBar(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/// 发布无障碍值（把各分区文本拼成一行，供屏幕阅读器朗读）。
void publishA11yValue(XgWidget w, const StatusBarState* state) {
    if (state == nullptr) {
        return;
    }
    std::string joined;
    for (const Section& section : state->sections) {
        if (!joined.empty()) {
            joined += " | ";
        }
        joined += section.text;
    }
    XgStatus st = XgA11y_SetValue(w, joined.c_str());
    (void)st;
}

/// 求解分区矩形（控件局部坐标；控件宽为 0 时返回空矩形）。
///
/// @param[in]  state  控件状态。
/// @param[in]  width  控件宽度（逻辑像素）。
/// @param[out] out    分区矩形数组（长度 = 分区数）。
void layoutSections(const StatusBarState* state, float width, std::vector<XgRectF>* out) {
    out->clear();
    const size_t count = state->sections.size();
    if (count == 0u) {
        return;
    }
    out->resize(count);
    float totalStretch = 0.0f;
    for (const Section& section : state->sections) {
        totalStretch += section.stretch;
    }
    float x = 0.0f;
    for (size_t i = 0; i < count; ++i) {
        const Section& section = state->sections[i];
        float w = 0.0f;
        if (totalStretch > 0.0f) {
            w = (section.stretch > 0.0f)
                    ? (width * section.stretch / totalStretch)
                    : 0.0f;
        } else {
            /* 全部伸缩比为 0 ⇒ 等分（保证并起来等于控件宽） */
            w = width / static_cast<float>(count);
        }
        XgRectF rect;
        rect.origin.x = x;
        rect.origin.y = 0.0f;
        rect.size.width = w;
        rect.size.height = 0.0f;
        (*out)[i] = rect;
        x += w;
    }
    /* 末位补齐浮点残差，保证并起来恰好等于控件宽 */
    if (!out->empty() && width > 0.0f) {
        XgRectF& last = out->back();
        const float tail = width - (last.origin.x + last.size.width);
        if (tail > 0.0f) {
            last.size.width += tail;
        }
    }
}

/// 逻辑像素矩形 → 设备像素矩形（按缩放折算；边界取整）。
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

}  // namespace

extern "C" {

/* ── 冻结的八个公开导出 ───────────────────────────────────────────────── */

XgStatus XgStatusBar_AddSection(XgStatusBar bar, const XgStatusSectionOpts* spec,
                                 int32_t* outIndex) {
    if (spec == nullptr || outIndex == nullptr) {
        return XG_BAD_PARAM;
    }
    if (spec->structSize != static_cast<int32_t>(sizeof(XgStatusSectionOpts))) {
        return XG_BAD_PARAM;
    }
    if (spec->align != XG_STATUS_ALIGN_LEFT && spec->align != XG_STATUS_ALIGN_CENTER
        && spec->align != XG_STATUS_ALIGN_RIGHT) {
        return XG_BAD_PARAM;
    }
    if (!(spec->stretch >= 0.0f)) {
        return XG_BAD_PARAM;  /* 负伸缩比与 NaN 均非法 */
    }
    StatusBarState* state = nullptr;
    XgStatus st = acquireWithSemantics(bar, &state);
    if (st != XG_OK) {
        return st;
    }
    if (static_cast<int32_t>(state->sections.size()) >= kMaxSectionCount) {
        return XG_RANGE;
    }
    Section section;
    section.text = (spec->text != nullptr) ? std::string(spec->text) : std::string();
    section.stretch = spec->stretch;
    section.align = spec->align;
    state->sections.push_back(section);
    *outIndex = static_cast<int32_t>(state->sections.size()) - 1;
    publishA11yValue(bar, state);
    (void)XgWidget_QueueRepaint(bar);
    return XG_OK;
}

XgStatus XgStatusBar_RemoveSection(XgStatusBar bar, int32_t index) {
    StatusBarState* state = nullptr;
    XgStatus st = acquireWithSemantics(bar, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->sections.size())) {
        return XG_RANGE;
    }
    state->sections.erase(state->sections.begin() + index);
    publishA11yValue(bar, state);
    (void)XgWidget_QueueRepaint(bar);
    return XG_OK;
}

XgStatus XgStatusBar_AskSectionCount(XgStatusBar bar, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    StatusBarState* state = nullptr;
    XgStatus st = lookupStatusBar(bar, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? static_cast<int32_t>(state->sections.size()) : 0;
    return XG_OK;
}

XgStatus XgStatusBar_SetText(XgStatusBar bar, int32_t index, const char* text) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    StatusBarState* state = nullptr;
    XgStatus st = acquireWithSemantics(bar, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->sections.size())) {
        return XG_RANGE;
    }
    state->sections[static_cast<size_t>(index)].text = std::string(text);
    publishA11yValue(bar, state);
    (void)XgWidget_QueueRepaint(bar);
    return XG_OK;
}

XgStatus XgStatusBar_AskText(XgStatusBar bar, int32_t index, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    StatusBarState* state = nullptr;
    XgStatus st = lookupStatusBar(bar, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || index < 0 || index >= static_cast<int32_t>(state->sections.size())) {
        return XG_RANGE;
    }
    const Section& section = state->sections[static_cast<size_t>(index)];
    *out = section.text.c_str();
    if (len != nullptr) {
        *len = static_cast<int32_t>(section.text.size());
    }
    return XG_OK;
}

XgStatus XgStatusBar_SetStretch(XgStatusBar bar, int32_t index, float stretch) {
    if (!(stretch >= 0.0f)) {
        return XG_BAD_PARAM;
    }
    StatusBarState* state = nullptr;
    XgStatus st = acquireWithSemantics(bar, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->sections.size())) {
        return XG_RANGE;
    }
    state->sections[static_cast<size_t>(index)].stretch = stretch;
    (void)XgWidget_QueueRepaint(bar);
    return XG_OK;
}

XgStatus XgStatusBar_AskStretch(XgStatusBar bar, int32_t index, float* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    StatusBarState* state = nullptr;
    XgStatus st = lookupStatusBar(bar, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || index < 0 || index >= static_cast<int32_t>(state->sections.size())) {
        return XG_RANGE;
    }
    *out = state->sections[static_cast<size_t>(index)].stretch;
    return XG_OK;
}

XgStatus XgStatusBar_AskSectionRect(XgStatusBar bar, int32_t index, XgRectF* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    StatusBarState* state = nullptr;
    XgStatus st = lookupStatusBar(bar, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || index < 0 || index >= static_cast<int32_t>(state->sections.size())) {
        return XG_RANGE;
    }
    XgRectF bounds;
    float width = 0.0f;
    if (XgWidget_AskBounds(bar, &bounds) == XG_OK) {
        width = bounds.size.width;
    }
    std::vector<XgRectF> rects;
    layoutSections(state, width, &rects);
    if (rects.empty()) {
        out->origin.x = 0.0f;
        out->origin.y = 0.0f;
        out->size.width = 0.0f;
        out->size.height = 0.0f;
        return XG_OK;
    }
    *out = rects[static_cast<size_t>(index)];
    /* 未完成布局（控件宽为 0）⇒ 空矩形 */
    if (width <= 0.0f) {
        out->size.width = 0.0f;
        out->size.height = 0.0f;
    }
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIStatusBar_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    StatusBarState* state = nullptr;
    XgStatus st = acquireStatusBar(w, &state, nullptr);
    if (st != XG_OK) {
        return st;
    }
    if (ctx->cmdSink == nullptr) {
        return XG_OK;  /* 无命令接收器：无可提交的内容（不是错误） */
    }
    XgRectF bounds;
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f
        || bounds.size.height <= 0.0f) {
        return XG_OK;  /* 未完成布局：没有可画的矩形 */
    }

    const XgStyleColor backColor = defaultColor(XG_WIDGET_KIND_STATUSBAR,
                                                XG_STYLE_PROP_BACKGROUND_COLOR,
                                                XgStyleColor{0.15f, 0.15f, 0.15f, 1.0f});
    const XgStyleColor lineColor = defaultColor(XG_WIDGET_KIND_STATUSBAR,
                                                XG_STYLE_PROP_BORDER,
                                                XgStyleColor{0.4f, 0.4f, 0.4f, 1.0f});
    const XgBrush* backBrush = nullptr;
    st = brushFor(&state->brushes, 0, backColor, &backBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* lineBrush = nullptr;
    st = brushFor(&state->brushes, 1, lineColor, &lineBrush);
    if (st != XG_OK) {
        return st;
    }

    XgRectF back;
    back.origin.x = 0.0f;
    back.origin.y = 0.0f;
    back.size.width = bounds.size.width;
    back.size.height = bounds.size.height;
    st = emitFillRect(ctx, back, backBrush);
    if (st != XG_OK) {
        return st;
    }

    std::vector<XgRectF> rects;
    layoutSections(state, bounds.size.width, &rects);
    for (size_t i = 1u; i < rects.size(); ++i) {
        XgRectF line;
        line.origin.x = rects[i].origin.x - kSeparatorWidth;
        line.origin.y = 0.0f;
        line.size.width = kSeparatorWidth;
        line.size.height = bounds.size.height;
        st = emitFillRect(ctx, line, lineBrush);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

}  // extern "C"

/* ── 注册表清扫（退出时由 L7 关闭流程调用） ──────────────────────────── */

XgStatus XgIStatusBar_ResetRegistry(void) {
    StatusBarRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : reg.states) {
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
StatusBarRegistry::~StatusBarRegistry() {
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
