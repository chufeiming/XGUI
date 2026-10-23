/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Scroll.cpp
 *  模块:   widget（L7 控件与样式） / scroll（滚动容器：视口、滚动条与内容尺寸）
 *  职责:   滚动容器控件的内容尺寸/视口/轴使能/滚动条可见性的值模型与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **偏移只有一处真源**：本控件**不存偏移**。偏移的读写一律走 L6 的
 *      `XgScroll_AskOffset()` / `XgScroll_SetOffset()`（传入本控件句柄）。
 *      本文件只做一件事：把"内容尺寸 − 视口尺寸"换算成 L6 的滚动范围。
 *      **内容尺寸是几何事实**：由 `SetContentSize()` 给定；范围随之推出并写入
 *      L6（`XgScroll_SetRange()`），偏移不在本接口设置。
 *
 *      **关轴 ⇒ 该轴范围压 0、偏移归零**：范围压 0 由 L6 顺带把偏移夹回 0
 *      （L6 的范围语义：范围变化把偏移夹到新范围内）⇒ 不需要本控件另存偏移
 *      就能得到"归零"的结果。
 *      **隐藏滚动条不改变视口尺寸**（防内容跳动）：视口的计算**不看滚动条的
 *      可见性**，只看"轴是否可用 + 内容是否溢出"——溢出时占位始终存在，滚动条
 *      的出现与消失只影响画不画，不影响内容的位置。
 *
 *      **默认绘制只画几何**：滚动条轨道 + 滑块；容器**不接收指针事件**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、draw/brush、draw/color、
 *          draw/rect、layout/scroll、render/paintcmd、render/paintsink,
 *          widget/a11y、widget/scroll、widget/style、widget/widget,
 *          widget/internal/controls/basic/scrollimpl
 *  导出:   XgScrollWidget_SetContentSize、XgScrollWidget_AskViewport、
 *          XgScrollWidget_SetAxisEnabled、XgScrollWidget_AskAxisEnabled、
 *          XgScrollWidget_SetBarVisible、XgScrollWidget_AskBarVisible、
 *          XgIScroll_DefaultPaint、XgIScroll_ResetRegistry、XgIScroll_HitTest
 *  不变量: 视口恒包含于控件矩形内；内容尺寸非负；偏移恒存于 L6（控件不另存）；
 *          关轴 ⇒ 该轴范围为 0 且偏移为 0；隐藏滚动条 ⇒ 视口尺寸不变
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：滚动容器控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Widget/Internal/Controls/Basic/ScrollImpl.h"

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
#include "XGUI/Widget/Scroll.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（轨道 / 滑块）。
constexpr int32_t kBrushSlotCount = 2;

/// 画刷槽位：滚动条轨道。
constexpr int32_t kSlotTrack = 0;

/// 画刷槽位：滚动条滑块。
constexpr int32_t kSlotThumb = 1;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 滚动条厚度（逻辑像素）。样式属性里暂无"滚动条粗细"，取常量。
constexpr float kBarThickness = 12.0f;

/// 滑块的最小长度（逻辑像素）——太短就点不中了。
constexpr float kMinThumbLength = 8.0f;

/// 轴数（水平 / 垂直）。
constexpr int32_t kAxisCount = 2;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                        ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr};             ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                        ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false};                  ///< 颜色是否已记录
};

/// 滚动容器控件状态（每个控件一份；由其亲和线程独占访问）。
///
/// ⚠ **这里没有偏移字段**：偏移的真源是 L6 的滚动状态表（按句柄索引）。
///   本控件一旦另存一份偏移，两处就会分叉——"滚动条动了但内容没动"。
struct ScrollState {
    XgWidget widget = XG_HANDLE_NULL;  ///< 控件句柄
    float    contentWidth = 0.0f;       ///< 内容宽（几何事实；逻辑像素）
    float    contentHeight = 0.0f;      ///< 内容高（几何事实；逻辑像素）
    bool     axisEnabled[kAxisCount] = {true, true};  ///< 各轴是否参与滚动
    bool     barVisible[kAxisCount] = {true, true};   ///< 各轴滚动条是否可见
    BrushSet brushes;                  ///< 绘制用画刷
};

/// 滚动容器状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
struct ScrollRegistry {
    ~ScrollRegistry();  ///< 进程退出时的兜底清扫（画刷 Arena 必须显式释放）
    std::mutex mutex;                                    ///< 保护 states
    std::unordered_map<XgHandle, ScrollState> states;    ///< 控件句柄 → 状态
};

ScrollRegistry& registry() {
    static ScrollRegistry reg;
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

/* ── 几何辅助 ─────────────────────────────────────────────────────────── */

/// 轴 → 下标。
int32_t axisIndex(XgScrollAxis axis) {
    return (axis == XG_SCROLL_AXIS_V) ? 1 : 0;
}

/// 校验轴是否合法。
bool axisValid(XgScrollAxis axis) {
    return axis == XG_SCROLL_AXIS_H || axis == XG_SCROLL_AXIS_V;
}

/// 非负值。
float nonNegative(float v) {
    return (v > 0.0f) ? v : 0.0f;
}

/// 某轴的"条是否占位"（轴可用 + 内容溢出）。
///
/// ⚠ **不看滚动条的可见性**：隐藏滚动条不改变视口尺寸（防内容跳动）⇒ 占位
///   只由"轴是否可用"与"内容是否溢出"决定。
bool barOccupies(const ScrollState* state, int32_t index, float available) {
    const float content = (index == 0) ? state->contentWidth : state->contentHeight;
    return state->axisEnabled[index] && content > available;
}

/// 算视口矩形（控件局部坐标；已扣除滚动条占位）。
///
/// **固定点迭代**：竖条占位会改变可用宽，横向条占位会改变可用高，二者互相
/// 影响 ⇒ 迭代到稳定（两个布尔量，最多两轮即收敛；此处留 4 轮上限兜底）。
XgRectF viewportRect(const ScrollState* state, const XgSizeF& box) {
    bool vertical = false;
    bool horizontal = false;
    for (int32_t pass = 0; pass < 4; ++pass) {
        const float width = nonNegative(box.width - (vertical ? kBarThickness : 0.0f));
        const float height = nonNegative(box.height - (horizontal ? kBarThickness : 0.0f));
        const bool nextVertical = barOccupies(state, 1, height);
        const bool nextHorizontal = barOccupies(state, 0, width);
        if (nextVertical == vertical && nextHorizontal == horizontal) {
            break;
        }
        vertical = nextVertical;
        horizontal = nextHorizontal;
    }
    const float width = nonNegative(box.width - (vertical ? kBarThickness : 0.0f));
    const float height = nonNegative(box.height - (horizontal ? kBarThickness : 0.0f));
    return XgRectF_Make(0.0f, 0.0f, width, height);
}

/// 把"内容尺寸 − 视口尺寸"换算成 L6 的滚动范围并写入 L6。
///
/// ⚠ **这是本控件与 L6 的唯一接口**：范围写入 L6 后，L6 顺带把偏移夹进新范围
///   （关轴 ⇒ 范围 0 ⇒ 偏移归零），本控件因此**不需要**另存偏移。
XgStatus syncRange(XgWidget w, const ScrollState* state, const XgSizeF& box) {
    const XgRectF viewport = viewportRect(state, box);
    const float rangeH = nonNegative(state->contentWidth - viewport.size.width);
    const float rangeV = nonNegative(state->contentHeight - viewport.size.height);
    const float maxH = state->axisEnabled[0] ? rangeH : 0.0f;
    const float maxV = state->axisEnabled[1] ? rangeV : 0.0f;
    XgStatus st = XgScroll_SetRange(w, XG_SCROLL_AXIS_H, 0.0f, maxH);
    if (st != XG_OK) {
        return st;
    }
    return XgScroll_SetRange(w, XG_SCROLL_AXIS_V, 0.0f, maxV);
}

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
XgStatus checkScroll(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_SCROLL) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupScroll(XgWidget w, ScrollState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkScroll(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ScrollRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(ScrollRegistry& reg) {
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
    XgStatus st = XgA11y_Register(w, XG_ROLE_SCROLL_DEFAULT);
    (void)st;  /* 角色被占用（XG_A11Y_ROLE_LOCKED）或平台映射缺失时不覆盖 */
}

/// 取（必要时创建）控件状态。
XgStatus acquireScroll(XgWidget w, ScrollState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkScroll(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ScrollRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        ScrollState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子 + 建立 L6 滚动状态。
XgStatus acquireWithSemantics(XgWidget w, ScrollState** out) {
    bool created = false;
    XgStatus st = acquireScroll(w, out, &created);
    if (st != XG_OK) {
        return st;
    }
    if (created) {
        ensureSemantics(w);
        /* 建立 L6 的滚动状态（范围 0）⇒ 宿主随时可问偏移，不会拿到
         * "该句柄不是滚动容器"（L6 的语义）。 */
        (void)XgScroll_SetRange(w, XG_SCROLL_AXIS_H, 0.0f, 0.0f);
        (void)XgScroll_SetRange(w, XG_SCROLL_AXIS_V, 0.0f, 0.0f);
    }
    return st;
}

/// 取控件的本地尺寸（未完成布局时宽高为 0）。
XgStatus askBox(XgWidget w, XgSizeF* out) {
    XgRectF bounds;
    XgStatus st = XgWidget_AskBounds(w, &bounds);
    if (st != XG_OK) {
        return st;
    }
    *out = bounds.size;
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

}  // namespace

extern "C" {

/* ── 冻结的六个公开导出 ───────────────────────────────────────────────── */

XgStatus XgScrollWidget_SetContentSize(XgScrollWidget scroll, float width, float height) {
    if (width < 0.0f || height < 0.0f) {
        return XG_BAD_PARAM;
    }
    ScrollState* state = nullptr;
    XgStatus st = acquireWithSemantics(scroll, &state);
    if (st != XG_OK) {
        return st;
    }
    state->contentWidth = width;
    state->contentHeight = height;
    XgSizeF box = {0.0f, 0.0f};
    st = askBox(scroll, &box);
    if (st != XG_OK) {
        return st;
    }
    /* 内容尺寸变了 ⇒ 范围重算（写入 L6）⇒ 子树级失效。 */
    st = syncRange(scroll, state, box);
    if (st != XG_OK) {
        return st;
    }
    (void)XgWidget_QueueRelayout(scroll);
    return XG_OK;
}

XgStatus XgScrollWidget_AskViewport(XgScrollWidget scroll, XgRectF* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkScroll(scroll, &kind);
    if (st != XG_OK) {
        return st;
    }
    XgSizeF box = {0.0f, 0.0f};
    st = askBox(scroll, &box);
    if (st != XG_OK) {
        return st;
    }
    /* 视口只依赖"轴是否可用 + 内容尺寸"——与滚动条的可见性无关。 */
    ScrollState* state = nullptr;
    st = lookupScroll(scroll, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr) {
        /* 尚未配置过内容尺寸：视口 = 控件矩形（无占位）。 */
        *out = XgRectF_Make(0.0f, 0.0f, box.width, box.height);
        return XG_OK;
    }
    *out = viewportRect(state, box);
    return XG_OK;
}

XgStatus XgScrollWidget_SetAxisEnabled(XgScrollWidget scroll, XgScrollAxis axis, bool enabled) {
    if (!axisValid(axis)) {
        return XG_BAD_PARAM;
    }
    ScrollState* state = nullptr;
    XgStatus st = acquireWithSemantics(scroll, &state);
    if (st != XG_OK) {
        return st;
    }
    state->axisEnabled[axisIndex(axis)] = enabled;
    XgSizeF box = {0.0f, 0.0f};
    st = askBox(scroll, &box);
    if (st != XG_OK) {
        return st;
    }
    /* 范围重算：关轴 ⇒ 该轴范围压 0 ⇒ L6 顺带把该轴偏移夹回 0（归零）。 */
    st = syncRange(scroll, state, box);
    if (st != XG_OK) {
        return st;
    }
    (void)XgWidget_QueueRelayout(scroll);
    return XG_OK;
}

XgStatus XgScrollWidget_AskAxisEnabled(XgScrollWidget scroll, XgScrollAxis axis, bool* out) {
    if (!axisValid(axis) || out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = true;
    ScrollState* state = nullptr;
    XgStatus st = lookupScroll(scroll, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state != nullptr) {
        *out = state->axisEnabled[axisIndex(axis)];
    }
    return XG_OK;
}

XgStatus XgScrollWidget_SetBarVisible(XgScrollWidget scroll, XgScrollAxis axis, bool visible) {
    if (!axisValid(axis)) {
        return XG_BAD_PARAM;
    }
    ScrollState* state = nullptr;
    XgStatus st = acquireWithSemantics(scroll, &state);
    if (st != XG_OK) {
        return st;
    }
    state->barVisible[axisIndex(axis)] = visible;
    /* ⚠ **视口尺寸不变**（隐藏滚动条不改变视口尺寸）⇒ 只触发重绘，不重排。 */
    (void)XgWidget_QueueRepaint(scroll);
    return XG_OK;
}

XgStatus XgScrollWidget_AskBarVisible(XgScrollWidget scroll, XgScrollAxis axis, bool* out) {
    if (!axisValid(axis) || out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = true;
    ScrollState* state = nullptr;
    XgStatus st = lookupScroll(scroll, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state != nullptr) {
        *out = state->barVisible[axisIndex(axis)];
    }
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIScroll_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    ScrollState* state = nullptr;
    XgStatus st = lookupScroll(w, &state);
    if (st != XG_OK) {
        return st;
    }
    /* 默认可访问角色：**首次交互**时登记（`acquireWithSemantics`），绘制时再兜底
     * 登记一次（幂等）——宿主若从未配置过本控件，绘制是它唯一被引擎看见的时刻。 */
    ensureSemantics(w);
    if (state == nullptr) {
        return XG_OK;  /* 未配置过内容尺寸：没有可画的滚动条 */
    }
    if (ctx->cmdSink == nullptr) {
        return XG_OK;  /* 无命令接收器：无可提交的内容（不是错误） */
    }
    XgRectF bounds;
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f ||
        bounds.size.height <= 0.0f) {
        return XG_OK;  /* 未完成布局：没有可画的矩形 */
    }

    const XgRectF viewport = viewportRect(state, bounds.size);
    const XgStyleColor trackColor = defaultColor(XG_WIDGET_KIND_SCROLL,
                                                 XG_STYLE_PROP_BACKGROUND_COLOR,
                                                 XgStyleColor{0.25f, 0.25f, 0.25f, 1.0f});
    const XgStyleColor thumbColor = defaultColor(XG_WIDGET_KIND_SCROLL, XG_STYLE_PROP_COLOR,
                                                 XgStyleColor{0.6f, 0.6f, 0.6f, 1.0f});
    const XgBrush* trackBrush = nullptr;
    st = brushFor(&state->brushes, kSlotTrack, trackColor, &trackBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* thumbBrush = nullptr;
    st = brushFor(&state->brushes, kSlotThumb, thumbColor, &thumbBrush);
    if (st != XG_OK) {
        return st;
    }

    /* 竖条：轨道贴右缘；滑块长度按"视口高 / 内容高"比例。 */
    if (state->barVisible[1] && barOccupies(state, 1, viewport.size.height)) {
        XgRectF track;
        track.origin.x = bounds.size.width - kBarThickness;
        track.origin.y = 0.0f;
        track.size.width = kBarThickness;
        track.size.height = bounds.size.height;
        st = emitFillRect(ctx, track, trackBrush);
        if (st != XG_OK) {
            return st;
        }
        float thumb = bounds.size.height;
        if (state->contentHeight > 0.0f) {
            thumb = bounds.size.height * (viewport.size.height / state->contentHeight);
        }
        if (thumb < kMinThumbLength) {
            thumb = kMinThumbLength;
        }
        if (thumb > bounds.size.height) {
            thumb = bounds.size.height;
        }
        XgRectF slider;
        slider.origin.x = track.origin.x;
        slider.origin.y = 0.0f;
        slider.size.width = kBarThickness;
        slider.size.height = thumb;
        st = emitFillRect(ctx, slider, thumbBrush);
        if (st != XG_OK) {
            return st;
        }
    }

    /* 横条：轨道贴下缘；滑块长度按"视口宽 / 内容宽"比例。 */
    if (state->barVisible[0] && barOccupies(state, 0, viewport.size.width)) {
        XgRectF track;
        track.origin.x = 0.0f;
        track.origin.y = bounds.size.height - kBarThickness;
        track.size.width = bounds.size.width;
        track.size.height = kBarThickness;
        st = emitFillRect(ctx, track, trackBrush);
        if (st != XG_OK) {
            return st;
        }
        float thumb = bounds.size.width;
        if (state->contentWidth > 0.0f) {
            thumb = bounds.size.width * (viewport.size.width / state->contentWidth);
        }
        if (thumb < kMinThumbLength) {
            thumb = kMinThumbLength;
        }
        if (thumb > bounds.size.width) {
            thumb = bounds.size.width;
        }
        XgRectF slider;
        slider.origin.x = 0.0f;
        slider.origin.y = track.origin.y;
        slider.size.width = thumb;
        slider.size.height = kBarThickness;
        st = emitFillRect(ctx, slider, thumbBrush);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

bool XgIScroll_HitTest(XgWidget w, float x, float y) {
    (void)w;
    (void)x;
    (void)y;
    /* 滚动容器**不接收指针事件**（不进命中链）：鼠标穿透到下层控件。 */
    return false;
}

}  // extern "C"

/* ── 注册表清扫（退出时由 L7 关闭流程调用） ──────────────────────────── */

XgStatus XgIScroll_ResetRegistry(void) {
    ScrollRegistry& reg = registry();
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
ScrollRegistry::~ScrollRegistry() {
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
