/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Toggle.cpp
 *  模块:   widget（L7 控件与样式） / basic（开关/复选/单选：勾选态与标签）
 *  职责:   开关控件的勾选态/标签值模型、默认绘制与无障碍语义
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **勾选态的"唯一存储"是交互状态位**（冻结头说明）：`XG_STATE_CHECKED` /
 *      `XG_STATE_INDETERMINATE` 是勾选态的**唯一存储**，控件**不得缓存第二份**
 *      ——若控件另存一份，就会出现"状态位已置而控件值未置 ⇒ 到底勾没勾没有
 *      答案"的分叉。故本文件的状态结构里**没有任何勾选态字段**：
 *      `XgToggle_AskCheckState()` 从状态位**推导**。
 *      **受控入口 vs 低层入口**：`XgToggle_SetCheckState()` 是**受控入口**
 *      （写状态位 + 同父同 RADIO 角色的自动互斥取消 + 变更回调）；外部经
 *      `XgInteraction_SetState()` 直写状态位是**低层入口**（只改值，**不**触发
 *      互斥、**不**触发回调）。⇒ 两条路径的差别只在**控件层语义**，值本身始终
 *      只有一个事实源。
 *
 *      **互斥按"同父 + RADIO 角色"判定**（冻结头说明）：单选按钮天然属于一个
 *      表单面板，同一父控件下的单选按钮互斥（GTK 语义）⇒ 取消的是**兄弟控件
 *      的状态位**（不是它们的缓存），它们的勾选态因此**真的**被取消了。
 *
 *      **标签文本是可访问名称的来源之一**（冻结头说明）：显式设置的可访问名称
 *      优先 ⇒ 宿主显式设置过名称时，本控件不覆盖它。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、draw/brush、draw/color、
 *          draw/rect、render/paintcmd、render/paintsink、widget/a11y、
 *          widget/interaction、widget/style、widget/widget、
 *          widget/internal/toggleimpl
 *  导出:   XgToggle_SetCheckState、XgToggle_AskCheckState、XgToggle_SetLabel、
 *          XgToggle_AskLabel、XgToggle_SetToggledHandler、
 *          XgIToggle_DefaultPaint、XgIToggle_Activate、XgIToggle_ResetRegistry
 *  不变量: 勾选态恒为 未勾选/已勾选/未定 之一；XG_STATE_CHECKED 与
 *          XG_STATE_INDETERMINATE 互斥；勾选态与两状态位**恒同步**
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：开关真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *============================================================================*/
#include "Widget/Internal/Controls/Basic/ToggleImpl.h"

#include <stddef.h>
#include <string.h>

#include <cmath>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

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

#include "Widget/Internal/InteractionState.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（标记边框/标记填充）。
constexpr int32_t kBrushSlotCount = 2;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 标记方块的边长（逻辑像素；与控件高度取小）。
constexpr float kMarkSize = 14.0f;

/// 标记方块与控件左边缘的间距（逻辑像素）。
constexpr float kMarkGap = 4.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                     ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr};          ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                      ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false};               ///< 颜色是否已记录
};

/// 开关控件状态（每个控件一份；由其亲和线程独占访问）。
///
/// ⚠ **这里没有勾选态字段**：勾选态的**唯一存储**是交互状态位
/// （`XG_STATE_CHECKED` / `XG_STATE_INDETERMINATE`）⇒ 控件不缓存第二份。
struct ToggleState {
    XgWidget widget = XG_HANDLE_NULL;    ///< 控件句柄
    std::string label;                   ///< 标签文本（复制持有）
    XgToggleToggledFn toggled = nullptr; ///< 勾选态变更回调（借用；不拥有 user）
    void* toggledUser = nullptr;         ///< 回调的用户数据（借用）
    std::string publishedName;           ///< 上次发布的可访问名称（归属判定）
    BrushSet brushes;                    ///< 绘制用画刷
};

/// 开关状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
struct ToggleRegistry {
    ~ToggleRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex mutex;                                 ///< 保护 states
    std::unordered_map<XgHandle, ToggleState> states; ///< 控件句柄 → 状态
};

ToggleRegistry& registry() {
    static ToggleRegistry reg;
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

/* ── 勾选态：从状态位推导（唯一存储） ─────────────────────────────────── */

/// 从交互状态位**推导**勾选态（**不读任何缓存**）。
XgToggleCheckState deriveCheckState(XgWidget w) {
    uint32_t bits = XG_STATE_NONE;
    if (XgInteraction_AskState(w, &bits) != XG_OK) {
        return XG_TOGGLE_CHECK_UNCHECKED;
    }
    if ((bits & XG_STATE_INDETERMINATE) != 0u) {
        return XG_TOGGLE_CHECK_INDETERMINATE;
    }
    if ((bits & XG_STATE_CHECKED) != 0u) {
        return XG_TOGGLE_CHECK_CHECKED;
    }
    return XG_TOGGLE_CHECK_UNCHECKED;
}

/// 控件是否扮演单选按钮（可访问角色为 RADIO）。
bool isRadio(XgWidget w) {
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    if (XgA11y_AskRole(w, &role) != XG_OK) {
        return false;
    }
    return role == XG_A11Y_ROLE_RADIO;
}

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
XgStatus checkToggle(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_TOGGLE) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupToggle(XgWidget w, ToggleState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkToggle(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ToggleRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(ToggleRegistry& reg) {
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
        return;  /* 已有角色（宿主显式指定，如单选按钮的 RADIO）⇒ 不覆盖 */
    }
    (void)XgA11y_Register(w, XG_ROLE_TOGGLE_DEFAULT);
}

/// 取（必要时创建）控件状态。
XgStatus acquireToggle(XgWidget w, ToggleState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkToggle(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ToggleRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        ToggleState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, ToggleState** out) {
    bool created = false;
    XgStatus st = acquireToggle(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/// 派发勾选态变更回调（若该控件注册了回调）。
void notifyToggled(XgWidget w, XgToggleCheckState state) {
    ToggleState* sibling = nullptr;
    if (lookupToggle(w, &sibling) != XG_OK || sibling == nullptr) {
        return;  /* 该控件尚未被使用过 ⇒ 没有回调可派发 */
    }
    if (sibling->toggled == nullptr) {
        return;
    }
    (void)sibling->toggled(w, state, sibling->toggledUser);
}

/// 取消同父同 RADIO 角色的兄弟控件的勾选态（单选互斥）。
///
/// ⚠ 取消的是兄弟控件的**状态位**（唯一存储）⇒ 它们的勾选态**真的**被取消，
/// 并按"变更"语义派发它们自己的回调。
void uncheckRadioSiblings(XgWidget w) {
    XgHandle parent = XG_HANDLE_NULL;
    if (XgWidget_AskParent(w, &parent) != XG_OK || parent == XG_HANDLE_NULL) {
        return;  /* 游离控件：无兄弟可互斥 */
    }
    int32_t count = 0;
    if (XgWidget_AskChildren(parent, nullptr, 0, &count) != XG_OK || count <= 0) {
        return;
    }
    std::vector<XgHandle> siblings(static_cast<size_t>(count), XG_HANDLE_NULL);
    if (XgWidget_AskChildren(parent, siblings.data(), count, &count) != XG_OK) {
        return;
    }
    for (int32_t i = 0; i < count; ++i) {
        const XgWidget sibling = siblings[static_cast<size_t>(i)];
        if (sibling == w || !isRadio(sibling)) {
            continue;
        }
        if (deriveCheckState(sibling) == XG_TOGGLE_CHECK_UNCHECKED) {
            continue;  /* 本来就没勾选：无事发生 */
        }
        (void)XgInteraction_SetState(sibling, XG_STATE_CHECKED, false);
        (void)XgInteraction_SetState(sibling, XG_STATE_INDETERMINATE, false);
        notifyToggled(sibling, XG_TOGGLE_CHECK_UNCHECKED);
        (void)XgWidget_QueueRepaint(sibling);
    }
}

/// 受控入口的内部实现：写状态位 + RADIO 互斥 + 派发变更回调。
XgStatus applyCheckState(XgWidget w, XgToggleCheckState target) {
    ToggleState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    const XgToggleCheckState before = deriveCheckState(w);
    /* 写状态位：CHECKED 与 INDETERMINATE **互斥**（核心的白名单转移已保证，
     * 这里再显式清一次 ⇒ 不依赖"核心恰好也这么实现"）。 */
    switch (target) {
    case XG_TOGGLE_CHECK_CHECKED:
        (void)XgInteraction_SetState(w, XG_STATE_INDETERMINATE, false);
        (void)XgInteraction_SetState(w, XG_STATE_CHECKED, true);
        break;
    case XG_TOGGLE_CHECK_INDETERMINATE:
        (void)XgInteraction_SetState(w, XG_STATE_CHECKED, false);
        (void)XgInteraction_SetState(w, XG_STATE_INDETERMINATE, true);
        break;
    default:
        (void)XgInteraction_SetState(w, XG_STATE_CHECKED, false);
        (void)XgInteraction_SetState(w, XG_STATE_INDETERMINATE, false);
        break;
    }
    /* RADIO 同父互斥：本控件被置为已勾选时，取消同父其它 RADIO 控件的勾选。 */
    if (target == XG_TOGGLE_CHECK_CHECKED && isRadio(w)) {
        uncheckRadioSiblings(w);
    }
    (void)XgWidget_QueueRepaint(w);
    const XgToggleCheckState after = deriveCheckState(w);
    if (after == before || state->toggled == nullptr) {
        return XG_OK;  /* 勾选态没变（或未注册回调）⇒ 无事发生 */
    }
    /* 回调在派发栈内被调用 ⇒ 回调内不得销毁/摘除本控件（冻结头告警）。 */
    return state->toggled(w, after, state->toggledUser);
}

/// 把标签文本发布为可访问名称（**宿主显式设置过的名称不被覆盖**）。
void publishA11yName(ToggleState* state) {
    if (state == nullptr) {
        return;
    }
    const char* current = nullptr;
    int32_t len = 0;
    if (XgA11y_AskName(state->widget, &current, &len) != XG_OK || current == nullptr) {
        return;
    }
    const std::string currentText(current);
    const bool ours = currentText.empty() || (currentText == state->publishedName);
    if (!ours) {
        state->publishedName.clear();  /* 宿主接管了名称 ⇒ 本控件不再管理 */
        return;
    }
    if (XgA11y_SetName(state->widget, state->label.c_str()) == XG_OK) {
        state->publishedName = state->label;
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

/* ── 冻结的七个公开导出 ───────────────────────────────────────────────── */

XgStatus XgToggle_SetCheckState(XgToggle toggle, XgToggleCheckState state) {
    if (state != XG_TOGGLE_CHECK_UNCHECKED && state != XG_TOGGLE_CHECK_CHECKED
        && state != XG_TOGGLE_CHECK_INDETERMINATE) {
        return XG_BAD_PARAM;
    }
    return applyCheckState(toggle, state);
}

XgStatus XgToggle_AskCheckState(XgToggle toggle, XgToggleCheckState* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkToggle(toggle, &kind);
    if (st != XG_OK) {
        return st;
    }
    /* 从状态位**推导**（唯一存储 ⇒ 不会与交互层状态分叉）。 */
    *out = deriveCheckState(toggle);
    return XG_OK;
}

XgStatus XgToggle_SetLabel(XgToggle toggle, const char* text) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    ToggleState* state = nullptr;
    XgStatus st = acquireWithSemantics(toggle, &state);
    if (st != XG_OK) {
        return st;
    }
    state->label.assign(text);  /* 复制持有：调用方可复用其缓冲区 */
    publishA11yName(state);
    (void)XgWidget_QueueRepaint(toggle);
    return XG_OK;
}

XgStatus XgToggle_AskLabel(XgToggle toggle, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ToggleState* state = nullptr;
    XgStatus st = lookupToggle(toggle, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr) {
        /* 尚未设置过标签 ⇒ 空串（**成功路径**才写；失败不写出参） */
        *out = "";
        if (len != nullptr) {
            *len = 0;
        }
        return XG_OK;
    }
    *out = state->label.c_str();  /* borrowed：随控件状态存活，调用方禁止释放 */
    if (len != nullptr) {
        *len = static_cast<int32_t>(state->label.size());
    }
    return XG_OK;
}

XgStatus XgToggle_SetToggledHandler(XgToggle toggle, XgToggleToggledFn fn, void* user) {
    ToggleState* state = nullptr;
    XgStatus st = acquireWithSemantics(toggle, &state);
    if (st != XG_OK) {
        return st;
    }
    /* fn 为空 ⇒ 清除回调并丢弃 user（冻结头说明）；user 始终是**借用**副本。 */
    state->toggled = fn;
    state->toggledUser = (fn != nullptr) ? user : nullptr;
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIToggle_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    ToggleState* state = nullptr;
    XgStatus st = acquireToggle(w, &state, nullptr);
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

    /* 标记方块：边长取 min(控件高, 固定边长)；勾选时填前景色（勾选的视觉表达）。 */
    float size = kMarkSize;
    if (bounds.size.height < size) {
        size = bounds.size.height;
    }
    if (size <= 0.0f) {
        return XG_OK;
    }
    XgRectF mark;
    mark.origin.x = kMarkGap;
    mark.origin.y = (bounds.size.height - size) * 0.5f;
    mark.size.width = size;
    mark.size.height = size;

    const XgToggleCheckState check = deriveCheckState(w);
    if (check == XG_TOGGLE_CHECK_UNCHECKED) {
        const XgStyleColor border = defaultColor(XG_WIDGET_KIND_TOGGLE, XG_STYLE_PROP_BORDER,
                                                 XgStyleColor{0.4f, 0.4f, 0.4f, 1.0f});
        const XgBrush* brush = nullptr;
        st = brushFor(&state->brushes, 0, border, &brush);
        if (st != XG_OK) {
            return st;
        }
        return emitFillRect(ctx, mark, brush);
    }
    const XgStyleColor fill = defaultColor(XG_WIDGET_KIND_TOGGLE, XG_STYLE_PROP_COLOR,
                                            XgStyleColor{0.2f, 0.5f, 0.2f, 1.0f});
    const XgBrush* brush = nullptr;
    st = brushFor(&state->brushes, 1, fill, &brush);
    if (st != XG_OK) {
        return st;
    }
    return emitFillRect(ctx, mark, brush);
}

XgStatus XgIToggle_Activate(XgWidget w) {
    ToggleState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    const uint32_t bits = xgui::widget::InteractionStateBits(w);
    if ((bits & XG_STATE_DISABLED) != 0u) {
        return XG_OK;  /* 强制规则：禁用态下交互转移不生效 */
    }
    const XgToggleCheckState current = deriveCheckState(w);
    XgToggleCheckState target = XG_TOGGLE_CHECK_CHECKED;
    if (current == XG_TOGGLE_CHECK_CHECKED) {
        target = XG_TOGGLE_CHECK_UNCHECKED;
    }
    return applyCheckState(w, target);
}

XgStatus XgIToggle_ResetRegistry(void) {
    ToggleRegistry& reg = registry();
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
ToggleRegistry::~ToggleRegistry() {
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
