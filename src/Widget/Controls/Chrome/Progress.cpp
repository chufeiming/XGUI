/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Progress.cpp
 *  模块:   widget（L7 控件与样式） / progress（进度条：值、范围与不确定态）
 *  职责:   进度条控件的范围/取值/不确定态、默认绘制与无障碍语义
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **值用 int64_t，比例由内核换算**（冻结头说明）：进度值常来自"已传输
 *      字节数 / 总字节数"这类整数量；比例只在**绘制与朗读**时出现，且换算
 *      集中在 `XgProgress_AskFraction()` 一处——避免各处各算一遍、算出不同
 *      的比例。
 *      **不确定态是独立状态**：`indeterminate` 为真时"当前值"无意义（保留
 *      上次值但不参与绘制），完成比例恒为 0.0。把它映射到 `XG_STATE_BUSY`
 *      （09 篇 §4.2 的 T17）后，样式与无障碍状态都能看到"忙碌"。
 *
 *      **范围变化夹值而不报错**（冻结头说明）：`XgProgress_SetRange()` 把
 *      当前值夹到新范围内（不返回错误）——范围收窄是常见操作，报错会让上层
 *      不得不先读旧值再算，徒增竞态。
 *      **越界写入报错而不截断**（冻结头说明）：`XgProgress_SetValue()` 越界
 *      返回 `XG_RANGE`。范围收窄会夹值、写入越界却报错——两者看似矛盾，实则
 *      区分的是"**系统替你改**"与"**你的数据错了**"。
 *
 *      **默认绘制只画几何**：轨道 + 已填充段（确定态）或游走带（不确定态）。
 *      颜色取自 `XgStyle_AskDefault(PROGRESS, ...)` 的优先级 0 默认值。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、render/paintcmd、render/paintsink、
 *          widget/a11y、widget/interaction、widget/style、widget/widget、
 *          widget/internal/progressimpl
 *  导出:   XgProgress_SetRange、XgProgress_AskRange、XgProgress_SetValue、
 *          XgProgress_AskValue、XgProgress_SetIndeterminate、
 *          XgProgress_AskIndeterminate、XgProgress_AskFraction、
 *          XgIProgress_DefaultPaint
 *  不变量: 最大值 >= 最小值；当前值恒在 [最小值, 最大值] 内；完成比例恒在
 *          [0.0, 1.0] 内；不确定态下比例恒为 0.0
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 进度条控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Widget/Internal/Controls/Chrome/ProgressImpl.h"

#include "Widget/Internal/Controls/ResetRegistry.h"
#include <stdio.h>
#include <string.h>

#include <cmath>
#include <mutex>
#include <unordered_map>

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
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（轨道/填充/边框/强调）。
constexpr int32_t kBrushSlotCount = 4;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 默认取值范围（0 .. 100）。
constexpr int64_t kDefaultMinimum = 0;
constexpr int64_t kDefaultMaximum = 100;

/// 不确定态游走带的宽度占控件宽的比例（1/4）。
constexpr float kIndeterminateBandRatio = 0.25f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                        ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr, nullptr, nullptr}; ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                        ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false, false, false};    ///< 颜色是否已记录
};

/// 进度条控件状态（每个控件一份；由其亲和线程独占访问）。
struct ProgressState {
    XgWidget widget = XG_HANDLE_NULL;   ///< 控件句柄
    int64_t minimum = kDefaultMinimum;  ///< 最小值
    int64_t maximum = kDefaultMaximum;  ///< 最大值
    int64_t value = kDefaultMinimum;    ///< 当前值
    bool indeterminate = false;         ///< 不确定态（总量未知）
    int32_t phase = 0;                  ///< 游走带相位（绘制计数）
    BrushSet brushes;                   ///< 绘制用画刷
};

/// 进度条状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
///
/// **状态按值存放**（不是指针）：`std::unordered_map` 的元素引用在插入/删除
/// 其它元素时**保持有效**，故取出的状态指针在整个调用期间有效；同时免去
/// 手工分配与释放（内核的一切分配走 XgMem/Arena，17 篇 §4）。
struct ProgressRegistry {
    ~ProgressRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex mutex;                                     ///< 保护 states
    std::unordered_map<XgHandle, ProgressState> states;   ///< 控件句柄 → 状态
};

ProgressRegistry& registry() {
    static ProgressRegistry reg;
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
XgStatus checkProgress(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_PROGRESS) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupProgress(XgWidget w, ProgressState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkProgress(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ProgressRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(ProgressRegistry& reg) {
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
    XgStatus st = XgA11y_Register(w, XG_ROLE_PROGRESS_DEFAULT);
    (void)st;
}

/// 取（必要时创建）控件状态。
XgStatus acquireProgress(XgWidget w, ProgressState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkProgress(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ProgressRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        ProgressState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, ProgressState** out) {
    bool created = false;
    XgStatus st = acquireProgress(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/// 完成比例（0.0 .. 1.0；范围退化为单点时为 1.0；不确定态为 0.0）。
float fractionOf(const ProgressState* state) {
    if (state == nullptr || state->indeterminate) {
        return 0.0f;
    }
    const int64_t span = state->maximum - state->minimum;
    if (span <= 0) {
        return 1.0f;  /* 范围退化为单点 ⇒ 视为已完成 */
    }
    const int64_t done = state->value - state->minimum;
    if (done <= 0) {
        return 0.0f;
    }
    if (done >= span) {
        return 1.0f;
    }
    return static_cast<float>(done) / static_cast<float>(span);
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

/// 把完成比例写进无障碍值（朗读用；不确定态写"indeterminate"）。
void publishA11yValue(XgWidget w, const ProgressState* state) {
    char buf[32];
    if (state == nullptr) {
        return;
    }
    if (state->indeterminate) {
        (void)snprintf(buf, sizeof(buf), "indeterminate");
    } else {
        const float fraction = fractionOf(state);
        const int percent = static_cast<int>(fraction * 100.0f + 0.5f);
        (void)snprintf(buf, sizeof(buf), "%d%%", percent);
    }
    XgStatus st = XgA11y_SetValue(w, buf);
    (void)st;
}

}  // namespace

extern "C" {

/* ── 冻结的七个公开导出 ───────────────────────────────────────────────── */

XgStatus XgProgress_SetRange(XgProgress progress, int64_t minimum, int64_t maximum) {
    if (maximum < minimum) {
        return XG_BAD_PARAM;
    }
    ProgressState* state = nullptr;
    XgStatus st = acquireWithSemantics(progress, &state);
    if (st != XG_OK) {
        return st;
    }
    state->minimum = minimum;
    state->maximum = maximum;
    /* 范围变化把当前值夹到新范围内（不报错） */
    if (state->value < minimum) {
        state->value = minimum;
    }
    if (state->value > maximum) {
        state->value = maximum;
    }
    publishA11yValue(progress, state);
    (void)XgWidget_QueueRepaint(progress);
    return XG_OK;
}

XgStatus XgProgress_AskRange(XgProgress progress, int64_t* outMin, int64_t* outMax) {
    if (outMin == nullptr || outMax == nullptr) {
        return XG_BAD_PARAM;
    }
    ProgressState* state = nullptr;
    XgStatus st = lookupProgress(progress, &state);
    if (st != XG_OK) {
        return st;
    }
    *outMin = (state != nullptr) ? state->minimum : kDefaultMinimum;
    *outMax = (state != nullptr) ? state->maximum : kDefaultMaximum;
    return XG_OK;
}

XgStatus XgProgress_SetValue(XgProgress progress, int64_t value) {
    ProgressState* state = nullptr;
    XgStatus st = acquireWithSemantics(progress, &state);
    if (st != XG_OK) {
        return st;
    }
    if (value < state->minimum || value > state->maximum) {
        return XG_RANGE;  /* 越界写入报错，不静默截断 */
    }
    state->value = value;
    publishA11yValue(progress, state);
    (void)XgWidget_QueueRepaint(progress);
    return XG_OK;
}

XgStatus XgProgress_AskValue(XgProgress progress, int64_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ProgressState* state = nullptr;
    XgStatus st = lookupProgress(progress, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->value : kDefaultMinimum;
    return XG_OK;
}

XgStatus XgProgress_SetIndeterminate(XgProgress progress, bool indeterminate) {
    ProgressState* state = nullptr;
    XgStatus st = acquireWithSemantics(progress, &state);
    if (st != XG_OK) {
        return st;
    }
    state->indeterminate = indeterminate;
    /* T17：不确定态 ⇔ XG_STATE_BUSY（样式与无障碍状态都能看到"忙碌"） */
    st = XgInteraction_SetState(progress, XG_STATE_BUSY, indeterminate);
    if (st != XG_OK) {
        return st;
    }
    publishA11yValue(progress, state);
    (void)XgWidget_QueueRepaint(progress);
    return XG_OK;
}

XgStatus XgProgress_AskIndeterminate(XgProgress progress, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ProgressState* state = nullptr;
    XgStatus st = lookupProgress(progress, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) && state->indeterminate;
    return XG_OK;
}

XgStatus XgProgress_AskFraction(XgProgress progress, float* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ProgressState* state = nullptr;
    XgStatus st = lookupProgress(progress, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = fractionOf(state);
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIProgress_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    ProgressState* state = nullptr;
    XgStatus st = acquireProgress(w, &state, nullptr);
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

    const XgStyleColor trackColor = defaultColor(XG_WIDGET_KIND_PROGRESS,
                                                 XG_STYLE_PROP_BACKGROUND_COLOR,
                                                 XgStyleColor{0.2f, 0.5f, 0.2f, 1.0f});
    const XgStyleColor fillColor = defaultColor(XG_WIDGET_KIND_PROGRESS, XG_STYLE_PROP_COLOR,
                                                XgStyleColor{0.35f, 0.75f, 0.35f, 1.0f});
    const XgBrush* trackBrush = nullptr;
    st = brushFor(&state->brushes, 0, trackColor, &trackBrush);
    if (st != XG_OK) {
        return st;
    }

    XgRectF track;
    track.origin.x = 0.0f;
    track.origin.y = 0.0f;
    track.size.width = bounds.size.width;
    track.size.height = bounds.size.height;
    st = emitFillRect(ctx, track, trackBrush);
    if (st != XG_OK) {
        return st;
    }

    const XgBrush* fillBrush = nullptr;
    st = brushFor(&state->brushes, 1, fillColor, &fillBrush);
    if (st != XG_OK) {
        return st;
    }
    XgRectF fill;
    fill.origin.x = 0.0f;
    fill.origin.y = 0.0f;
    fill.size.height = bounds.size.height;
    if (state->indeterminate) {
        /* 不确定态：游走带（宽度 = 控件宽的 1/4，位置随相位前进并回绕） */
        const float bandWidth = bounds.size.width * kIndeterminateBandRatio;
        const float span = bounds.size.width - bandWidth;
        const float step = (span > 0.0f) ? (span / 8.0f) : 0.0f;
        float offset = step * static_cast<float>(state->phase % 9);
        if (span > 0.0f && offset > span) {
            offset = span;
        }
        fill.origin.x = offset;
        fill.size.width = bandWidth;
    } else {
        fill.origin.x = 0.0f;
        fill.size.width = bounds.size.width * fractionOf(state);
    }
    if (fill.size.width <= 0.0f) {
        return XG_OK;  /* 没有可画的填充段 */
    }
    state->phase = (state->phase + 1) % 9;
    return emitFillRect(ctx, fill, fillBrush);
}

}  // extern "C"

/* ── 注册表清扫（退出时由 L7 关闭流程调用） ──────────────────────────── */

XgStatus XgIProgress_ResetRegistry(void) {
    ProgressRegistry& reg = registry();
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
ProgressRegistry::~ProgressRegistry() {
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
