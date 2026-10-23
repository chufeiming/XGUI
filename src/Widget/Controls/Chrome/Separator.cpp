/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Separator.cpp
 *  模块:   widget（L7 控件与样式） / separator（分隔线：方向、厚度与可拖性）
 *  职责:   分隔线控件的方向/厚度/可拖状态、默认绘制与命中判定
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **分隔线的"可拖"是语义位而非绘制属性**（09 篇 §2.1）：不可拖的分隔线
 *      是**纯装饰**——它不进入指针命中链，因而不被拖动仲裁认领；可拖分隔线是
 *      splitter 的把手，要参与命中与拖动。故 `draggable` 记在控件状态里，
 *      命中测试读它，默认绘制读它**与交互状态**（HOVERED/DRAGGING）决定要不要
 *      画"把手"外观。
 *      **方向与厚度正交**（冻结头说明）：方向决定线画在哪个轴上，厚度决定线有
 *      多粗。二者分开存，分开查——"水平 1px / 垂直 2px"这种混法会让样式表
 *      无法独立调节。
 *
 *      **厚度 0 = 用样式默认**：`XgStyle_AskDefault(SEPARATOR, HEIGHT)` 的
 *      优先级 0 默认值是 1.0 逻辑像素。`XgSeparator_AskThickness()` 返回的是
 *      **有效厚度**（显式值；为 0 时取样式默认），而不是"0"这个哨兵值——
 *      调用方要的是几何量，不是"未设置"的记号。
 *
 *      **默认绘制只画几何，不画文字**：字形批需要 L3 排版结果，L7 控件层
 *      不自行排版（09 篇 §8 的委托机制：行内文本由视图委托产出）。需要文字
 *      的宿主经 `XgWidget_SetHooks()` 覆盖本实现。
 *      **画刷随控件存活**：`XgPaintCmdFillRect.brush` 是 borrowed 指针，须在
 *      命令流生命周期内有效，故画刷建在**控件自有 Arena**里；样式色变化时
 *      另建一把，旧画刷留在 Arena 中随控件整体释放（arena 语义的正确用法）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、render/paintcmd、render/paintsink、
 *          widget/a11y、widget/interaction、widget/style、widget/widget、
 *          widget/internal/interactionstate、widget/internal/separatorimpl
 *  导出:   XgSeparator_SetOrientation、XgSeparator_AskOrientation、
 *          XgSeparator_SetThickness、XgSeparator_AskThickness、
 *          XgSeparator_SetDraggable、XgSeparator_AskDraggable、
 *          XgISeparator_DefaultPaint、XgISeparator_HitTest
 *  不变量: 厚度 >= 0；方向恒为 HORIZONTAL/VERTICAL 之一；不可拖的分隔线
 *          恒不响应指针事件；分隔线矩形不越出控件矩形
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 分隔线控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Widget/Internal/Controls/Chrome/SeparatorImpl.h"

#include "Widget/Internal/Controls/ResetRegistry.h"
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

#include "Widget/Internal/InteractionState.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（背景/边框/高亮/强调）。
constexpr int32_t kBrushSlotCount = 4;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 分隔线默认厚度（样式默认不可得时的兜底，逻辑像素）。
constexpr float kFallbackThickness = 1.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                          ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr, nullptr, nullptr}; ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};          ///< 画刷对应的颜色
    bool hasColor[kBrushSlotCount] = {false, false, false, false}; ///< 颜色是否已记录
};

/// 分隔线控件状态（每个控件一份；由其亲和线程独占访问）。
struct SeparatorState {
    XgWidget widget = XG_HANDLE_NULL;              ///< 控件句柄
    XgSeparatorOrientation orientation = XG_SEPARATOR_ORIENTATION_HORIZONTAL; ///< 方向
    float thickness = 0.0f;                        ///< 厚度（0 = 用样式默认）
    bool draggable = false;                        ///< 是否可作拖拽把手
    BrushSet brushes;                              ///< 绘制用画刷
};

/// 分隔线状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
///
/// **状态按值存放**（不是指针）：`std::unordered_map` 的元素引用在插入/删除
/// 其它元素时**保持有效**，故取出的状态指针在整个调用期间有效；同时免去
/// 手工分配与释放（内核的一切分配走 XgMem/Arena，17 篇 §4）。
struct SeparatorRegistry {
    ~SeparatorRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex mutex;                                       ///< 保护 states
    std::unordered_map<XgHandle, SeparatorState> states;     ///< 控件句柄 → 状态
};

SeparatorRegistry& registry() {
    static SeparatorRegistry reg;
    return reg;
}

/* ── 样式与画刷辅助 ───────────────────────────────────────────────────── */

/// 两个样式色是否相同（逐字节比较：样式值是定长可比较的）。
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
///
/// @param[in] w 控件句柄。
/// @param[out] kind 控件种类（失败时不写）。
/// @return XG_OK 有效；XG_BAD_PARAM 句柄为空/不是控件/种类不符；
///         XG_STALE_HANDLE 悬空；XG_WRONG_THREAD 不属于当前线程。
XgStatus checkSeparator(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_SEPARATOR) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupSeparator(XgWidget w, SeparatorState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkSeparator(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    SeparatorRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理：控件销毁后其状态无人引用）。
void purgeStaleLocked(SeparatorRegistry& reg) {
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
    XgStatus st = XgA11y_Register(w, XG_ROLE_SEPARATOR_DEFAULT);
    (void)st;  /* 角色被占用（XG_A11Y_ROLE_LOCKED）或平台映射缺失时不覆盖 */
}

/// 取（必要时创建）控件状态。
///
/// @param[in]  w      控件句柄。
/// @param[out] out    控件状态（失败时不写）。
/// @param[out] created 是否本次新建（可为 NULL）。
XgStatus acquireSeparator(XgWidget w, SeparatorState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkSeparator(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    SeparatorRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        SeparatorState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, SeparatorState** out) {
    bool created = false;
    XgStatus st = acquireSeparator(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/// 取分隔线的有效厚度（显式值；为 0 时取样式默认）。
float effectiveThickness(const SeparatorState* state) {
    if (state != nullptr && state->thickness > 0.0f) {
        return state->thickness;
    }
    XgStyleValue value;
    if (XgStyle_AskDefault(XG_WIDGET_KIND_SEPARATOR, XG_STYLE_PROP_HEIGHT, &value) == XG_OK
        && value.type == XG_STYLE_VALUE_LENGTH && value.length > 0.0f) {
        return value.length;
    }
    return kFallbackThickness;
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

/* ── 冻结的六个公开导出 ───────────────────────────────────────────────── */

XgStatus XgSeparator_SetOrientation(XgSeparator separator, XgSeparatorOrientation orientation) {
    if (orientation != XG_SEPARATOR_ORIENTATION_HORIZONTAL
        && orientation != XG_SEPARATOR_ORIENTATION_VERTICAL) {
        return XG_BAD_PARAM;
    }
    SeparatorState* state = nullptr;
    XgStatus st = acquireWithSemantics(separator, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state->orientation == orientation) {
        return XG_OK;
    }
    state->orientation = orientation;
    (void)XgWidget_QueueRepaint(separator);
    return XG_OK;
}

XgStatus XgSeparator_AskOrientation(XgSeparator separator, XgSeparatorOrientation* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    SeparatorState* state = nullptr;
    XgStatus st = lookupSeparator(separator, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->orientation : XG_SEPARATOR_ORIENTATION_HORIZONTAL;
    return XG_OK;
}

XgStatus XgSeparator_SetThickness(XgSeparator separator, float thickness) {
    if (!(thickness >= 0.0f)) {
        return XG_BAD_PARAM;  /* 负厚度与 NaN 均非法 */
    }
    SeparatorState* state = nullptr;
    XgStatus st = acquireWithSemantics(separator, &state);
    if (st != XG_OK) {
        return st;
    }
    state->thickness = thickness;
    (void)XgWidget_QueueRepaint(separator);
    return XG_OK;
}

XgStatus XgSeparator_AskThickness(XgSeparator separator, float* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    SeparatorState* state = nullptr;
    XgStatus st = lookupSeparator(separator, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = effectiveThickness(state);
    return XG_OK;
}

XgStatus XgSeparator_SetDraggable(XgSeparator separator, bool draggable) {
    SeparatorState* state = nullptr;
    XgStatus st = acquireWithSemantics(separator, &state);
    if (st != XG_OK) {
        return st;
    }
    state->draggable = draggable;
    (void)XgWidget_QueueRepaint(separator);
    return XG_OK;
}

XgStatus XgSeparator_AskDraggable(XgSeparator separator, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    SeparatorState* state = nullptr;
    XgStatus st = lookupSeparator(separator, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) && state->draggable;
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgISeparator_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    SeparatorState* state = nullptr;
    XgStatus st = acquireSeparator(w, &state, nullptr);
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

    const XgSeparatorOrientation orientation = state->orientation;
    const uint32_t bits = xgui::widget::InteractionStateBits(w);
    const bool active = (bits & (XG_STATE_HOVERED | XG_STATE_DRAGGING)) != 0u;
    const bool draggable = state->draggable;

    float thickness = effectiveThickness(state);
    if (draggable && active) {
        thickness *= 2.0f;  /* 把手反馈：悬停/拖动时加粗 */
    }

    /* 控件局部坐标：原点取控件左上角。 */
    XgRectF line;
    if (orientation == XG_SEPARATOR_ORIENTATION_HORIZONTAL) {
        const float y = (bounds.size.height - thickness) * 0.5f;
        line.origin.x = 0.0f;
        line.origin.y = (y > 0.0f) ? y : 0.0f;
        line.size.width = bounds.size.width;
        line.size.height = thickness;
    } else {
        const float x = (bounds.size.width - thickness) * 0.5f;
        line.origin.x = (x > 0.0f) ? x : 0.0f;
        line.origin.y = 0.0f;
        line.size.width = thickness;
        line.size.height = bounds.size.height;
    }

    const XgStyleColor color = defaultColor(XG_WIDGET_KIND_SEPARATOR,
                                            XG_STYLE_PROP_BACKGROUND_COLOR,
                                            XgStyleColor{0.5f, 0.5f, 0.5f, 1.0f});
    const XgBrush* brush = nullptr;
    st = brushFor(&state->brushes, 0, color, &brush);
    if (st != XG_OK) {
        return st;
    }
    return emitFillRect(ctx, line, brush);
}

bool XgISeparator_HitTest(XgWidget w, float x, float y) {
    (void)x;
    (void)y;
    SeparatorState* state = nullptr;
    if (lookupSeparator(w, &state) != XG_OK) {
        return false;
    }
    return (state != nullptr) && state->draggable;
}

}  // extern "C"

/* ── 注册表清扫（退出时由 L7 关闭流程调用） ──────────────────────────── */

XgStatus XgISeparator_ResetRegistry(void) {
    SeparatorRegistry& reg = registry();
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
SeparatorRegistry::~SeparatorRegistry() {
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
