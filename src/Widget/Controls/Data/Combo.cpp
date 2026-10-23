/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Combo.cpp
 *  模块:   widget（L7 控件与样式） / combo（下拉组合框：选项、当前项、可编辑与弹出）
 *  职责:   组合框控件的选项集合、当前项/编辑文本双状态、弹出态与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **"当前项"与"编辑文本"是两个状态，不是一个**（冻结头说明）：可编辑的
 *      组合框里，用户输入的文本可以与任何选项都不匹配——此时是"编辑态"而非
 *      "选中态"。若把二者压成一个"当前值"，上层就无法表达"输入了但没匹配"
 *      这一最常见的可编辑组合框场景。故本实现分别存 `currentIndex` 与
 *      `editText`，并维持一条**互推规则**：
 *        · 设当前项 ⇒ 编辑文本同步为该选项文本；
 *        · 设编辑文本 ⇒ 当前项重算为"文本完全相同的选项"，无则 -1。
 *
 *      **可编辑性映射到 XG_STATE_READONLY**（09 篇 §4.2 的 T18）：不可编辑的
 *      组合框，其文本"可聚焦可复制不可编辑"——正是 READONLY 的定义。故
 *      `editable == false` ⇒ 控件置 READONLY 位；改为可编辑 ⇒ 清该位。
 *      这是本控件**唯一**驱动的状态位（弹出态按冻结头说明由
 *      `XgCombo_AskPopupOpen()` 暴露，不另立状态语义）。
 *      **弹出态不新造状态位**：冻结头明确"弹出态由本控件的
 *      `XgCombo_AskPopupOpen()` 暴露"——故不借用 EXPANDED（其语义是"折叠
 *      面板或树节点"的展开），避免一个状态位承载两种语义。
 *
 *      **禁用 ⇒ 不可弹出**（冻结头说明）：`XgCombo_ShowPopup()` 在控件被
 *      禁用时返回 `XG_READONLY`。
 *      **默认绘制只画几何**：边框盒 + 下拉按钮 + 弹出指示。文本由上层经
 *      `XgWidget_SetHooks()` 绘制（字形批需要 L3 排版结果）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、render/paintcmd、render/paintsink、
 *          widget/a11y、widget/interaction、widget/style、widget/widget、
 *          widget/internal/comboimpl
 *  导出:   XgCombo_SetItems、XgCombo_AskItemCount、XgCombo_SetItemText、
 *          XgCombo_AskItemText、XgCombo_SetCurrentIndex、XgCombo_AskCurrentIndex、
 *          XgCombo_SetEditable、XgCombo_AskEditable、XgCombo_SetEditText、
 *          XgCombo_AskEditText、XgCombo_ShowPopup、XgCombo_HidePopup、
 *          XgCombo_AskPopupOpen、XgICombo_DefaultPaint
 *  不变量: 选项数非负；当前项索引在 [-1, 选项数-1] 内；编辑文本与任何选项都
 *          不匹配时当前项为 -1；不可编辑时编辑文本恒等于当前项文本
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 组合框控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Widget/Internal/Controls/Data/ComboImpl.h"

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
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（边框/底色/高亮/强调）。
constexpr int32_t kBrushSlotCount = 4;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 选项数上限（防止误用导致的巨量分配）。
constexpr int32_t kMaxItemCount = 1048576;

/// 下拉按钮宽度（逻辑像素）。
constexpr float kDropButtonWidth = 16.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 一个组合框选项。
struct ComboItem {
    std::string text;  ///< 选项文本
    uint32_t    flags = XG_COMBO_ITEM_FLAG_NONE; ///< 选项标志位
};

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                        ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr, nullptr, nullptr}; ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                        ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false, false, false};    ///< 颜色是否已记录
};

/// 组合框控件状态（每个控件一份；由其亲和线程独占访问）。
struct ComboState {
    XgWidget widget = XG_HANDLE_NULL;         ///< 控件句柄
    std::vector<ComboItem> items;              ///< 选项集合
    int32_t currentIndex = -1;                 ///< 当前项（-1 = 无）
    bool editable = false;                     ///< 是否可编辑
    std::string editText;                      ///< 编辑文本
    bool popupOpen = false;                    ///< 弹出态
    BrushSet brushes;                          ///< 绘制用画刷
};

/// 组合框状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
///
/// **状态按值存放**（不是指针）：`std::unordered_map` 的元素引用在插入/删除
/// 其它元素时**保持有效**，故取出的状态指针在整个调用期间有效；同时免去
/// 手工分配与释放（内核的一切分配走 XgMem/Arena，17 篇 §4）。
struct ComboRegistry {
    ~ComboRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex mutex;                                    ///< 保护 states
    std::unordered_map<XgHandle, ComboState> states;      ///< 控件句柄 → 状态
};

ComboRegistry& registry() {
    static ComboRegistry reg;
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
XgStatus checkCombo(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_COMBO) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(ComboRegistry& reg) {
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
    XgStatus st = XgA11y_Register(w, XG_ROLE_COMBO_DEFAULT);
    (void)st;
}

/// 取（必要时创建）控件状态。
XgStatus acquireCombo(XgWidget w, ComboState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkCombo(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ComboRegistry& reg = registry();
    bool made = false;
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        ComboState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        made = true;
        if (created != nullptr) {
            *created = true;
        }
    }
    /* 组合框默认**不可编辑** ⇒ 置 READONLY 位（T18：只读不阻止聚焦）。
       这一步在**建状态**时完成，故"控件一被使用"其状态语义即已就位。 */
    if (made) {
        (void)XgInteraction_SetState(w, XG_STATE_READONLY, true);
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子并同步只读位。
XgStatus acquireWithSemantics(XgWidget w, ComboState** out) {
    bool created = false;
    XgStatus st = acquireCombo(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/// 取当前项文本（无当前项时为空串）。
const char* currentTextOf(const ComboState* state) {
    if (state == nullptr || state->currentIndex < 0
        || state->currentIndex >= static_cast<int32_t>(state->items.size())) {
        return "";
    }
    return state->items[static_cast<size_t>(state->currentIndex)].text.c_str();
}

/// 重算当前项（按编辑文本匹配选项；无匹配 ⇒ -1）。
void recomputeCurrent(ComboState* state) {
    state->currentIndex = -1;
    for (size_t i = 0u; i < state->items.size(); ++i) {
        if (state->items[i].text == state->editText) {
            state->currentIndex = static_cast<int32_t>(i);
            return;
        }
    }
}

/// 发布无障碍值（当前项文本；编辑态下为编辑文本）。
void publishA11yValue(XgWidget w, const ComboState* state) {
    if (state == nullptr) {
        return;
    }
    const char* value = state->editable ? state->editText.c_str() : currentTextOf(state);
    XgStatus st = XgA11y_SetValue(w, value);
    (void)st;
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

/* ── 冻结的十三个公开导出 ─────────────────────────────────────────────── */

XgStatus XgCombo_SetItems(XgCombo combo, const XgComboItemOpts* items, int32_t count) {
    if (count < 0) {
        return XG_BAD_PARAM;
    }
    if (items == nullptr && count != 0) {
        return XG_BAD_PARAM;
    }
    if (count > kMaxItemCount) {
        return XG_RANGE;
    }
    ComboState* state = nullptr;
    XgStatus st = acquireWithSemantics(combo, &state);
    if (st != XG_OK) {
        return st;
    }
    std::vector<ComboItem> fresh;
    fresh.reserve(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        const XgComboItemOpts& spec = items[i];
        if (spec.structSize != static_cast<int32_t>(sizeof(XgComboItemOpts))) {
            return XG_BAD_PARAM;
        }
        ComboItem item;
        item.text = (spec.text != nullptr) ? std::string(spec.text) : std::string();
        item.flags = spec.flags;
        fresh.push_back(item);
    }
    state->items = fresh;
    /* 整体替换 ⇒ 当前项归 -1、编辑文本清空 */
    state->currentIndex = -1;
    state->editText.clear();
    publishA11yValue(combo, state);
    (void)XgWidget_QueueRepaint(combo);
    return XG_OK;
}

XgStatus XgCombo_AskItemCount(XgCombo combo, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ComboState* state = nullptr;
    XgStatus st = acquireCombo(combo, &state, nullptr);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? static_cast<int32_t>(state->items.size()) : 0;
    return XG_OK;
}

XgStatus XgCombo_SetItemText(XgCombo combo, int32_t index, const char* text) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    ComboState* state = nullptr;
    XgStatus st = acquireWithSemantics(combo, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    state->items[static_cast<size_t>(index)].text = std::string(text);
    /* 选项文本变了 ⇒ 当前项/编辑文本的一致性要重算 */
    if (state->currentIndex == index) {
        state->editText = state->items[static_cast<size_t>(index)].text;
    } else {
        recomputeCurrent(state);
    }
    publishA11yValue(combo, state);
    (void)XgWidget_QueueRepaint(combo);
    return XG_OK;
}

XgStatus XgCombo_AskItemText(XgCombo combo, int32_t index, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ComboState* state = nullptr;
    XgStatus st = acquireCombo(combo, &state, nullptr);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || index < 0 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    const ComboItem& item = state->items[static_cast<size_t>(index)];
    *out = item.text.c_str();
    if (len != nullptr) {
        *len = static_cast<int32_t>(item.text.size());
    }
    return XG_OK;
}

XgStatus XgCombo_SetCurrentIndex(XgCombo combo, int32_t index) {
    ComboState* state = nullptr;
    XgStatus st = acquireWithSemantics(combo, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < -1 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    state->currentIndex = index;
    /* 设当前项 ⇒ 编辑文本同步为该选项文本（-1 ⇒ 清空） */
    state->editText = (index >= 0) ? state->items[static_cast<size_t>(index)].text : std::string();
    publishA11yValue(combo, state);
    (void)XgWidget_QueueRepaint(combo);
    return XG_OK;
}

XgStatus XgCombo_AskCurrentIndex(XgCombo combo, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ComboState* state = nullptr;
    XgStatus st = acquireCombo(combo, &state, nullptr);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->currentIndex : -1;
    return XG_OK;
}

XgStatus XgCombo_SetEditable(XgCombo combo, bool editable) {
    ComboState* state = nullptr;
    XgStatus st = acquireWithSemantics(combo, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state->editable == editable) {
        return XG_OK;
    }
    state->editable = editable;
    if (!editable) {
        /* 转为不可编辑 ⇒ 丢弃编辑文本并回填当前项文本 */
        state->editText = std::string(currentTextOf(state));
    } else {
        /* 转为可编辑 ⇒ 编辑文本从当前项文本起步 */
        state->editText = std::string(currentTextOf(state));
    }
    /* T18：不可编辑 ⇔ XG_STATE_READONLY */
    st = XgInteraction_SetState(combo, XG_STATE_READONLY, !editable);
    if (st != XG_OK) {
        return st;
    }
    publishA11yValue(combo, state);
    (void)XgWidget_QueueRepaint(combo);
    return XG_OK;
}

XgStatus XgCombo_AskEditable(XgCombo combo, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ComboState* state = nullptr;
    XgStatus st = acquireCombo(combo, &state, nullptr);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) && state->editable;
    return XG_OK;
}

XgStatus XgCombo_SetEditText(XgCombo combo, const char* text) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    ComboState* state = nullptr;
    XgStatus st = acquireWithSemantics(combo, &state);
    if (st != XG_OK) {
        return st;
    }
    if (!state->editable) {
        return XG_READONLY;  /* 控件不可编辑 */
    }
    state->editText = std::string(text);
    /* 编辑文本与选项不匹配 ⇒ 当前项归 -1（"编辑态"） */
    recomputeCurrent(state);
    publishA11yValue(combo, state);
    (void)XgWidget_QueueRepaint(combo);
    return XG_OK;
}

XgStatus XgCombo_AskEditText(XgCombo combo, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ComboState* state = nullptr;
    XgStatus st = acquireCombo(combo, &state, nullptr);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr) {
        *out = "";
        if (len != nullptr) {
            *len = 0;
        }
        return XG_OK;
    }
    if (state->editable) {
        *out = state->editText.c_str();
        if (len != nullptr) {
            *len = static_cast<int32_t>(state->editText.size());
        }
        return XG_OK;
    }
    /* 不可编辑 ⇒ 返回当前项文本 */
    const char* text = currentTextOf(state);
    *out = text;
    if (len != nullptr) {
        *len = static_cast<int32_t>(strlen(text));
    }
    return XG_OK;
}

XgStatus XgCombo_ShowPopup(XgCombo combo) {
    ComboState* state = nullptr;
    XgStatus st = acquireWithSemantics(combo, &state);
    if (st != XG_OK) {
        return st;
    }
    uint32_t bits = XG_STATE_NONE;
    st = XgInteraction_AskState(combo, &bits);
    if (st != XG_OK) {
        return st;
    }
    if ((bits & XG_STATE_DISABLED) != 0u) {
        return XG_READONLY;  /* 控件被禁用 */
    }
    state->popupOpen = true;  /* 幂等：已弹出时重复调用仍返回 XG_OK */
    (void)XgWidget_QueueRepaint(combo);
    return XG_OK;
}

XgStatus XgCombo_HidePopup(XgCombo combo) {
    ComboState* state = nullptr;
    XgStatus st = acquireWithSemantics(combo, &state);
    if (st != XG_OK) {
        return st;
    }
    state->popupOpen = false;  /* 幂等：未弹出时重复调用仍返回 XG_OK */
    (void)XgWidget_QueueRepaint(combo);
    return XG_OK;
}

XgStatus XgCombo_AskPopupOpen(XgCombo combo, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ComboState* state = nullptr;
    XgStatus st = acquireCombo(combo, &state, nullptr);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) && state->popupOpen;
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgICombo_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    ComboState* state = nullptr;
    XgStatus st = acquireCombo(w, &state, nullptr);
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

    const XgStyleColor borderColor = defaultColor(XG_WIDGET_KIND_COMBO, XG_STYLE_PROP_BORDER,
                                                  XgStyleColor{0.4f, 0.4f, 0.4f, 1.0f});
    const XgStyleColor backColor = defaultColor(XG_WIDGET_KIND_COMBO,
                                                XG_STYLE_PROP_BACKGROUND_COLOR,
                                                XgStyleColor{0.2f, 0.2f, 0.2f, 1.0f});
    const XgBrush* borderBrush = nullptr;
    st = brushFor(&state->brushes, 0, borderColor, &borderBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* backBrush = nullptr;
    st = brushFor(&state->brushes, 1, backColor, &backBrush);
    if (st != XG_OK) {
        return st;
    }

    /* 边框盒：整条控件矩形 */
    XgRectF box;
    box.origin.x = 0.0f;
    box.origin.y = 0.0f;
    box.size.width = bounds.size.width;
    box.size.height = bounds.size.height;
    st = emitFillRect(ctx, box, borderBrush);
    if (st != XG_OK) {
        return st;
    }

    /* 下拉按钮：右端固定宽的竖条 */
    float buttonWidth = kDropButtonWidth;
    if (buttonWidth > bounds.size.width * 0.5f) {
        buttonWidth = bounds.size.width * 0.5f;
    }
    XgRectF button;
    button.origin.x = bounds.size.width - buttonWidth;
    button.origin.y = 0.0f;
    button.size.width = buttonWidth;
    button.size.height = bounds.size.height;
    st = emitFillRect(ctx, button, backBrush);
    if (st != XG_OK) {
        return st;
    }

    /* 弹出指示：按钮下方一条高亮横条 */
    if (state->popupOpen) {
        const XgStyleColor accentColor = defaultColor(XG_WIDGET_KIND_COMBO, XG_STYLE_PROP_COLOR,
                                                      XgStyleColor{0.4f, 0.7f, 1.0f, 1.0f});
        const XgBrush* accentBrush = nullptr;
        st = brushFor(&state->brushes, 2, accentColor, &accentBrush);
        if (st != XG_OK) {
            return st;
        }
        XgRectF marker;
        marker.origin.x = button.origin.x;
        marker.origin.y = bounds.size.height - 2.0f;
        marker.size.width = buttonWidth;
        marker.size.height = 2.0f;
        st = emitFillRect(ctx, marker, accentBrush);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

}  // extern "C"

/* ── 注册表清扫（退出时由 L7 关闭流程调用） ──────────────────────────── */

XgStatus XgICombo_ResetRegistry(void) {
    ComboRegistry& reg = registry();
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
ComboRegistry::~ComboRegistry() {
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
