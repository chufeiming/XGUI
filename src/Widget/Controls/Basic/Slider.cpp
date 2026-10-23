/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Slider.cpp
 *  模块:   widget（L7 控件与样式） / basic（滑块：范围、步长、当前值与方向）
 *  职责:   滑块控件的范围/步长/值/方向值模型、默认绘制与无障碍语义
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **值是连续量，故用 double**（冻结头说明）：滑块的值天然是连续量（音量
 *      0.0–1.0、时间轴毫秒），把连续量塞进整数会逼调用方自行换算，换算比例
 *      一旦在两处不同就会出现"显示值与实际值差一档"。
 *      **范围变化夹值、步长吸附、两者都不静默**（冻结头说明）：范围收窄时当前
 *      值被**夹**到新范围内（不报错）；但显式写入越界值返回 `XG_RANGE`
 *      （**不静默截断**）。步长 > 0 时，**用户调整后**的值被吸附到"最小值 +
 *      n×步长"的最近点；程序化 `SetValue()` **不吸附**（宿主给的就是精确值）。
 *
 *      **"是否可拖动"是行为不是外观**（冻结头说明）：关闭拖动 ≠ 禁用——控件仍
 *      可聚焦并用键盘调整值；禁用态走共享的 `XG_STATE_DISABLED` 语义位，本控件
 *      **不另开开关**。
 *
 *      **方向改变测量结果** ⇒ 设置后触发该控件到根的路径上的**子树级失效**
 *      （几何类失效，与"重绘"是两条正交通路）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、draw/brush、draw/color、
 *          draw/rect、render/paintcmd、render/paintsink、widget/a11y、
 *          widget/interaction、widget/style、widget/widget、
 *          widget/internal/sliderimpl
 *  导出:   XgSlider_SetRange、XgSlider_AskRange、XgSlider_SetValue、
 *          XgSlider_AskValue、XgSlider_SetStep、XgSlider_AskStep、
 *          XgSlider_SetOrientation、XgSlider_AskOrientation、
 *          XgSlider_SetDraggable、XgSlider_AskDraggable、
 *          XgSlider_SetValueChangedHandler、XgISlider_DefaultPaint、
 *          XgISlider_AdjustValue、XgISlider_ResetRegistry
 *  不变量: 范围最小值 <= 最大值；步长 >= 0；当前值恒落在 [min, max] 内
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：滑块真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Widget/Internal/Controls/Basic/SliderImpl.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <cmath>
#include <mutex>
#include <string>
#include <unordered_map>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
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

/// 绘制用画刷槽位数（轨道/滑块）。
constexpr int32_t kBrushSlotCount = 2;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 默认取值范围（0 .. 100）。
constexpr double kDefaultMinimum = 0.0;
constexpr double kDefaultMaximum = 100.0;

/// 默认步长（0 = 连续取值、不吸附）。
constexpr double kDefaultStep = 0.0;

/// 轨道厚度（逻辑像素）。
constexpr float kTrackThickness = 4.0f;

/// 滑块方块边长（逻辑像素）。
constexpr float kThumbSize = 12.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                     ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr};          ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                      ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false};               ///< 颜色是否已记录
};

/// 滑块控件状态（每个控件一份；由其亲和线程独占访问）。
struct SliderState {
    XgWidget widget = XG_HANDLE_NULL;   ///< 控件句柄
    double minimum = kDefaultMinimum;   ///< 最小值
    double maximum = kDefaultMaximum;   ///< 最大值
    double value = kDefaultMinimum;     ///< 当前值
    double step = kDefaultStep;         ///< 步长（0 = 连续取值）
    XgSliderOrientation orientation = XG_SLIDER_ORIENT_HORIZONTAL; ///< 方向
    bool draggable = true;              ///< 是否允许指针拖动（≠ 禁用）
    XgSliderValueChangedFn changed = nullptr;  ///< 值变更回调（借用；不拥有 user）
    void* changedUser = nullptr;        ///< 回调的用户数据（借用）
    std::string publishedValue;         ///< 上次发布的可访问值（归属判定）
    BrushSet brushes;                   ///< 绘制用画刷
};

/// 滑块状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
struct SliderRegistry {
    ~SliderRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex mutex;                                  ///< 保护 states
    std::unordered_map<XgHandle, SliderState> states;  ///< 控件句柄 → 状态
};

SliderRegistry& registry() {
    static SliderRegistry reg;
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
    *out = set->brush[slot];
    return XG_OK;
}

/* ── 数值辅助 ─────────────────────────────────────────────────────────── */

/// 把值夹到 [min, max] 内。
double clampToRange(double value, double minimum, double maximum) {
    if (value < minimum) {
        return minimum;
    }
    if (value > maximum) {
        return maximum;
    }
    return value;
}

/// 数值是否为有限值（**拒绝 NaN 与 ±Inf**）。
///
/// ⚠ **为什么必须显式拒 NaN**：NaN 与任何数的比较恒为 false ⇒ "越界检查"
/// （`value < min || value > max`）对 NaN **不生效** ⇒ NaN 会被静默存入，
/// 控件随即进入"当前值恒落在 [min, max] 内"这条不变量被破坏的状态。头里
/// 没有 NaN 的语义（无对应错误码）⇒ 本实现用最接近的既有码 `XG_BAD_PARAM`
/// 拒绝它，并把该缺口登记在交付报告里。
bool isFiniteValue(double value) {
    return std::isfinite(value);
}

/// 按步长吸附：吸附到"最小值 + n×步长"的最近点（步长 <= 0 时不吸附）。
double snapToStep(double value, double minimum, double step) {
    if (!(step > 0.0)) {
        return value;
    }
    const double steps = std::round((value - minimum) / step);
    return minimum + steps * step;
}

/// 当前值在区间中的比例（0 .. 1；区间退化为单点时取 0）。
double fractionOf(const SliderState* state) {
    if (state == nullptr) {
        return 0.0;
    }
    const double span = state->maximum - state->minimum;
    if (!(span > 0.0)) {
        return 0.0;
    }
    return clampToRange((state->value - state->minimum) / span, 0.0, 1.0);
}

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
XgStatus checkSlider(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_SLIDER) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupSlider(XgWidget w, SliderState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkSlider(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    SliderRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(SliderRegistry& reg) {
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
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    if (XgA11y_AskRole(w, &role) != XG_OK || role != XG_A11Y_ROLE_NONE) {
        return;  /* 已有角色（宿主显式指定）⇒ 不覆盖 */
    }
    (void)XgA11y_Register(w, XG_ROLE_SLIDER_DEFAULT);
}

/// 取（必要时创建）控件状态。
XgStatus acquireSlider(XgWidget w, SliderState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkSlider(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    SliderRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        SliderState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, SliderState** out) {
    bool created = false;
    XgStatus st = acquireSlider(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/// 把当前值发布为可访问值（**宿主显式设置过的值不被覆盖**）。
void publishA11yValue(SliderState* state) {
    if (state == nullptr) {
        return;
    }
    const char* current = nullptr;
    int32_t len = 0;
    if (XgA11y_AskValue(state->widget, &current, &len) != XG_OK || current == nullptr) {
        return;
    }
    char buf[32];
    (void)snprintf(buf, sizeof(buf), "%g", state->value);
    const std::string text(buf);
    const std::string currentText(current);
    const bool ours = currentText.empty() || (currentText == state->publishedValue);
    if (!ours) {
        state->publishedValue.clear();  /* 宿主接管了值 ⇒ 本控件不再管理 */
        return;
    }
    if (XgA11y_SetValue(state->widget, text.c_str()) == XG_OK) {
        state->publishedValue = text;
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

/* ── 冻结的十二个公开导出 ─────────────────────────────────────────────── */

XgStatus XgSlider_SetRange(XgSlider slider, double min, double max) {
    if (!isFiniteValue(min) || !isFiniteValue(max)) {
        return XG_BAD_PARAM;  /* NaN/Inf 的区间无意义（头里无对应错误码 ⇒ 用最接近的） */
    }
    if (max < min) {
        return XG_BAD_PARAM;
    }
    SliderState* state = nullptr;
    XgStatus st = acquireWithSemantics(slider, &state);
    if (st != XG_OK) {
        return st;
    }
    state->minimum = min;
    state->maximum = max;
    /* 范围变化把当前值**夹**到新范围内（不报错）。 */
    state->value = clampToRange(state->value, min, max);
    publishA11yValue(state);
    (void)XgWidget_QueueRepaint(slider);
    return XG_OK;
}

XgStatus XgSlider_AskRange(XgSlider slider, double* outMin, double* outMax) {
    if (outMin == nullptr || outMax == nullptr) {
        return XG_BAD_PARAM;
    }
    *outMin = kDefaultMinimum;
    *outMax = kDefaultMaximum;
    SliderState* state = nullptr;
    XgStatus st = lookupSlider(slider, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state != nullptr) {
        *outMin = state->minimum;
        *outMax = state->maximum;
    }
    return XG_OK;
}

XgStatus XgSlider_SetValue(XgSlider slider, double value) {
    SliderState* state = nullptr;
    XgStatus st = acquireWithSemantics(slider, &state);
    if (st != XG_OK) {
        return st;
    }
    if (!isFiniteValue(value)) {
        return XG_BAD_PARAM;  /* NaN/Inf 不是合法取值（见 isFiniteValue 的说明） */
    }
    if (value < state->minimum || value > state->maximum) {
        return XG_RANGE;  /* 越界写入报错，不静默截断 */
    }
    state->value = value;  /* 程序化写入**不吸附**（宿主给的是精确值） */
    publishA11yValue(state);
    (void)XgWidget_QueueRepaint(slider);
    return XG_OK;
}

XgStatus XgSlider_AskValue(XgSlider slider, double* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = kDefaultMinimum;
    SliderState* state = nullptr;
    XgStatus st = lookupSlider(slider, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state != nullptr) {
        *out = state->value;
    }
    return XG_OK;
}

XgStatus XgSlider_SetStep(XgSlider slider, double step) {
    if (!isFiniteValue(step) || step < 0.0) {
        return XG_BAD_PARAM;
    }
    SliderState* state = nullptr;
    XgStatus st = acquireWithSemantics(slider, &state);
    if (st != XG_OK) {
        return st;
    }
    state->step = step;
    return XG_OK;
}

XgStatus XgSlider_AskStep(XgSlider slider, double* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = kDefaultStep;
    SliderState* state = nullptr;
    XgStatus st = lookupSlider(slider, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state != nullptr) {
        *out = state->step;
    }
    return XG_OK;
}

XgStatus XgSlider_SetOrientation(XgSlider slider, XgSliderOrientation orientation) {
    if (orientation != XG_SLIDER_ORIENT_HORIZONTAL && orientation != XG_SLIDER_ORIENT_VERTICAL) {
        return XG_BAD_PARAM;
    }
    SliderState* state = nullptr;
    XgStatus st = acquireWithSemantics(slider, &state);
    if (st != XG_OK) {
        return st;
    }
    state->orientation = orientation;
    /* 方向改变测量结果 ⇒ 触发该控件到根的路径上的子树级失效。 */
    (void)XgWidget_QueueRelayout(slider);
    (void)XgWidget_QueueRepaint(slider);
    return XG_OK;
}

XgStatus XgSlider_AskOrientation(XgSlider slider, XgSliderOrientation* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = XG_SLIDER_ORIENT_HORIZONTAL;
    SliderState* state = nullptr;
    XgStatus st = lookupSlider(slider, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state != nullptr) {
        *out = state->orientation;
    }
    return XG_OK;
}

XgStatus XgSlider_SetDraggable(XgSlider slider, bool draggable) {
    SliderState* state = nullptr;
    XgStatus st = acquireWithSemantics(slider, &state);
    if (st != XG_OK) {
        return st;
    }
    /* 关闭拖动 ≠ 禁用：控件仍可聚焦并用键盘调整值。 */
    state->draggable = draggable;
    return XG_OK;
}

XgStatus XgSlider_AskDraggable(XgSlider slider, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = true;
    SliderState* state = nullptr;
    XgStatus st = lookupSlider(slider, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state != nullptr) {
        *out = state->draggable;
    }
    return XG_OK;
}

XgStatus XgSlider_SetValueChangedHandler(XgSlider slider, XgSliderValueChangedFn fn, void* user) {
    SliderState* state = nullptr;
    XgStatus st = acquireWithSemantics(slider, &state);
    if (st != XG_OK) {
        return st;
    }
    /* fn 为空 ⇒ 清除回调并丢弃 user（冻结头说明）；user 始终是**借用**副本。 */
    state->changed = fn;
    state->changedUser = (fn != nullptr) ? user : nullptr;
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgISlider_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    SliderState* state = nullptr;
    XgStatus st = acquireSlider(w, &state, nullptr);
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

    const bool vertical = (state->orientation == XG_SLIDER_ORIENT_VERTICAL);
    const double fraction = fractionOf(state);

    /* 轨道：沿排布轴的一条细条（居中）。 */
    XgRectF track;
    if (vertical) {
        track.origin.x = (bounds.size.width - kTrackThickness) * 0.5f;
        track.origin.y = 0.0f;
        track.size.width = kTrackThickness;
        track.size.height = bounds.size.height;
    } else {
        track.origin.x = 0.0f;
        track.origin.y = (bounds.size.height - kTrackThickness) * 0.5f;
        track.size.width = bounds.size.width;
        track.size.height = kTrackThickness;
    }
    const XgStyleColor trackColor = defaultColor(XG_WIDGET_KIND_SLIDER,
                                                 XG_STYLE_PROP_BACKGROUND_COLOR,
                                                 XgStyleColor{0.4f, 0.4f, 0.4f, 1.0f});
    const XgBrush* trackBrush = nullptr;
    st = brushFor(&state->brushes, 0, trackColor, &trackBrush);
    if (st != XG_OK) {
        return st;
    }
    st = emitFillRect(ctx, track, trackBrush);
    if (st != XG_OK) {
        return st;
    }

    /* 滑块方块：按值在轨道上定位（垂直方向：最小值在下、最大值在上）。 */
    XgRectF thumb;
    const float size = kThumbSize;
    if (vertical) {
        const float travel = bounds.size.height - size;
        thumb.origin.x = (bounds.size.width - size) * 0.5f;
        thumb.origin.y = travel * static_cast<float>(1.0 - fraction);
        thumb.size.width = size;
        thumb.size.height = size;
    } else {
        const float travel = bounds.size.width - size;
        thumb.origin.x = travel * static_cast<float>(fraction);
        thumb.origin.y = (bounds.size.height - size) * 0.5f;
        thumb.size.width = size;
        thumb.size.height = size;
    }
    const XgStyleColor thumbColor = defaultColor(XG_WIDGET_KIND_SLIDER, XG_STYLE_PROP_COLOR,
                                                 XgStyleColor{0.2f, 0.5f, 0.8f, 1.0f});
    const XgBrush* thumbBrush = nullptr;
    st = brushFor(&state->brushes, 1, thumbColor, &thumbBrush);
    if (st != XG_OK) {
        return st;
    }
    return emitFillRect(ctx, thumb, thumbBrush);
}

XgStatus XgISlider_AdjustValue(XgWidget w, double value) {
    if (!isFiniteValue(value)) {
        return XG_BAD_PARAM;  /* NaN/Inf 不是合法取值（见 isFiniteValue 的说明） */
    }
    SliderState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    /* 夹值 → 吸附（步长 > 0 时）→ 落值。 */
    double target = clampToRange(value, state->minimum, state->maximum);
    target = snapToStep(target, state->minimum, state->step);
    target = clampToRange(target, state->minimum, state->maximum);
    const bool changed = (state->value != target);
    state->value = target;
    publishA11yValue(state);
    (void)XgWidget_QueueRepaint(w);
    if (!changed || state->changed == nullptr) {
        return XG_OK;  /* 值没变（或未注册回调）⇒ 无事发生 */
    }
    /* 回调在派发栈内被调用 ⇒ 回调内不得销毁/摘除本控件（冻结头告警）。 */
    return state->changed(w, state->value, state->changedUser);
}

XgStatus XgISlider_ResetRegistry(void) {
    SliderRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : reg.states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    reg.states.clear();
    return XG_OK;
}

}  // extern "C"

/* ── 注册表的兜底清扫（进程退出时） ──────────────────────────────────────
 *
 * ⚠ **不能在这里调用本控件的 ResetRegistry**：那会经 registry() 重新取到
 *   **正在析构**的静态对象 ⇒ 未定义行为。静态析构与清扫必须是同一件事。
 */
SliderRegistry::~SliderRegistry() {
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
