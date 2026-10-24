/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   List.cpp
 *  模块:   widget（L7 控件与样式） / list（列表：条目、单/多选模型与可见区间）
 *  职责:   列表控件的条目集合、选择模型、可见区间与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **选择模型是列表的语义，不是通用选中位**（冻结头说明）：单选与多选的
 *      差异不只是"能不能按住 Ctrl"——它还决定了"清空选择"是清一个还是清一组、
 *      "当前项"是唯一值还是集合值。故本实现把**选择模式**作为显式状态，并让
 *      "查询选中项"走**两段式**（先取数量、再取列表），调用方不必为变长集合
 *      猜缓冲区大小。
 *      **条目即控件**（可访问树的剪枝投影）：每个条目对应一个子控件（kind =
 *      LIST），注册 `XG_A11Y_ROLE_LIST_ITEM` 角色并以条目文本作为可访问名。
 *      选中态写在**条目控件**上（`XG_STATE_SELECTED`，T12），故屏幕阅读器
 *      逐项朗读时能报出"已选中"；列表控件自身取 LIST 角色。
 *
 *      **单选语义是"设置即排他"**：`XgList_SetSelected()` 在单选模式下会先
 *      清除同列表的其它选中项——单选列表不该同时存在两个"当前项"。
 *      **可见区间与滚动位置必须一致**（冻结头说明）：滚动容器改变偏移时应
 *      同步本值。故 `XgList_SetVisibleRange()` 是显式入口，而
 *      `XgList_EnsureVisible()` 只做**最小位移**——已可见时不滚动。
 *
 *      **默认绘制只画几何**：列表底色 + 选中条。文本由上层经
 *      `XgWidget_SetHooks()` 绘制（字形批需要 L3 排版结果）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、render/paintcmd、render/paintsink、
 *          widget/a11y、widget/interaction、widget/style、widget/widget、
 *          widget/internal/interactionstate、widget/internal/listimpl
 *  导出:   XgList_SetItems、XgList_AskItemCount、XgList_SetItemText、
 *          XgList_AskItemText、XgList_SetSelectionMode、
 *          XgList_AskSelectionMode、XgList_SetSelected、XgList_AskSelected、
 *          XgList_AskSelectedItems、XgList_ClearSelection、
 *          XgList_SetVisibleRange、XgList_AskVisibleRange、XgList_EnsureVisible、
 *          XgIList_DefaultPaint、XgIList_AskItemWidget
 *  不变量: 条目数非负；单选模式下至多一个条目处于选中态；可见区间恒在
 *          [0, 条目数-1] 内；条目控件数恒等于条目数
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 列表控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  失败契约（E0 通则）：`XgIList_AskItemWidget` 的空句柄哨兵
 *                      写**下沉到成功路径** —— 解析失败与条目号越界不再写出参。
 *============================================================================*/
#include "Widget/Internal/Controls/Data/ListImpl.h"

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

#include "Widget/Internal/InteractionState.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（底色/高亮/边框/强调）。
constexpr int32_t kBrushSlotCount = 4;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 条目数上限（防止误用导致的巨量分配）。
constexpr int32_t kMaxItemCount = 1048576;

/// 默认条目高度（逻辑像素）。
constexpr float kDefaultItemHeight = 24.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 一个列表条目。
struct ListItem {
    std::string text;                              ///< 条目文本
    uint32_t    flags = XG_LIST_ITEM_FLAG_NONE;    ///< 条目标志位
    float       height = kDefaultItemHeight;       ///< 条目高度
    XgWidget    widget = XG_HANDLE_NULL;           ///< 条目控件（承载无障碍语义）
    bool        selected = false;                  ///< 是否处于选中态
};

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                        ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr, nullptr, nullptr}; ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                        ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false, false, false};    ///< 颜色是否已记录
};

/// 列表控件状态（每个控件一份；由其亲和线程独占访问）。
struct ListState {
    XgWidget widget = XG_HANDLE_NULL;          ///< 控件句柄
    std::vector<ListItem> items;               ///< 条目集合
    XgListSelectionMode mode = XG_LIST_SELECTION_SINGLE; ///< 选择模式
    int32_t visibleFirst = 0;                  ///< 可见区间首条目号
    int32_t visibleLast = -1;                  ///< 可见区间末条目号（含）
    BrushSet brushes;                          ///< 绘制用画刷
};

/// 列表状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
///
/// **状态按值存放**（不是指针）：`std::unordered_map` 的元素引用在插入/删除
/// 其它元素时**保持有效**，故取出的状态指针在整个调用期间有效；同时免去
/// 手工分配与释放（内核的一切分配走 XgMem/Arena，17 篇 §4）。
struct ListRegistry {
    ~ListRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex mutex;                                ///< 保护 states
    std::unordered_map<XgHandle, ListState> states;  ///< 控件句柄 → 状态
};

ListRegistry& registry() {
    static ListRegistry reg;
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
XgStatus checkList(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_LIST) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupList(XgWidget w, ListState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkList(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ListRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(ListRegistry& reg) {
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
    XgStatus st = XgA11y_Register(w, XG_ROLE_LIST_DEFAULT);
    (void)st;
}

/// 取（必要时创建）控件状态。
XgStatus acquireList(XgWidget w, ListState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkList(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ListRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        ListState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, ListState** out) {
    bool created = false;
    XgStatus st = acquireList(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/// 销毁条目控件（立即销毁优先；派发栈/绘制期内退化为延迟销毁）。
void destroyItemWidget(XgWidget w) {
    if (w == XG_HANDLE_NULL) {
        return;
    }
    if (XgWidget_DestroyNow(w) != XG_OK) {
        (void)XgWidget_RequestDestroy(w);
    }
}

/// 为一个条目创建可访问影子控件（kind = LIST；角色 = LIST_ITEM）。
XgStatus createItemWidget(XgWidget parent, const std::string& text, XgWidget* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = XG_HANDLE_NULL;
    XgWidget item = XG_HANDLE_NULL;
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_LIST, parent, &item);
    if (st != XG_OK) {
        return st;
    }
    st = XgA11y_Register(item, XG_A11Y_ROLE_LIST_ITEM);
    if (st != XG_OK && st != XG_A11Y_ROLE_LOCKED) {
        (void)XgWidget_DestroyNow(item);
        return st;
    }
    st = XgA11y_SetName(item, text.c_str());
    if (st != XG_OK && st != XG_A11Y_NOT_REGISTERED) {
        (void)XgWidget_DestroyNow(item);
        return st;
    }
    *out = item;
    return XG_OK;
}

/// 同步某条目的选中态（写条目控件的 SELECTED 位）。
void applySelected(XgWidget itemWidget, bool on) {
    if (itemWidget == XG_HANDLE_NULL) {
        return;
    }
    (void)xgui::widget::InteractionSetSelected(itemWidget, on);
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

XgStatus XgList_SetItems(XgList list, const XgListItemOpts* items, int32_t count) {
    if (count < 0) {
        return XG_BAD_PARAM;
    }
    if (items == nullptr && count != 0) {
        return XG_BAD_PARAM;
    }
    if (count > kMaxItemCount) {
        return XG_RANGE;
    }
    for (int32_t i = 0; i < count; ++i) {
        if (items[i].structSize != static_cast<int32_t>(sizeof(XgListItemOpts))) {
            return XG_BAD_PARAM;
        }
    }
    ListState* state = nullptr;
    XgStatus st = acquireWithSemantics(list, &state);
    if (st != XG_OK) {
        return st;
    }
    /* 旧条目控件随整体替换一起消失 */
    for (ListItem& item : state->items) {
        destroyItemWidget(item.widget);
    }
    std::vector<ListItem> fresh;
    fresh.reserve(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        const XgListItemOpts& spec = items[i];
        ListItem item;
        item.text = (spec.text != nullptr) ? std::string(spec.text) : std::string();
        item.flags = spec.flags;
        item.height = (spec.height > 0) ? static_cast<float>(spec.height) : kDefaultItemHeight;
        st = createItemWidget(list, item.text, &item.widget);
        if (st != XG_OK) {
            for (ListItem& created : fresh) {
                destroyItemWidget(created.widget);
            }
            return st;
        }
        fresh.push_back(item);
    }
    state->items = fresh;
    /* 整体替换 ⇒ 选中态与可见区间被重置 */
    state->visibleFirst = 0;
    state->visibleLast = (count > 0) ? (count - 1) : -1;
    (void)XgWidget_QueueRepaint(list);
    return XG_OK;
}

XgStatus XgList_AskItemCount(XgList list, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ListState* state = nullptr;
    XgStatus st = lookupList(list, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? static_cast<int32_t>(state->items.size()) : 0;
    return XG_OK;
}

XgStatus XgList_SetItemText(XgList list, int32_t index, const char* text) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    ListState* state = nullptr;
    XgStatus st = acquireWithSemantics(list, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    ListItem& item = state->items[static_cast<size_t>(index)];
    item.text = std::string(text);
    /* 可访问名跟随条目文本 */
    (void)XgA11y_SetName(item.widget, item.text.c_str());
    (void)XgWidget_QueueRepaint(list);
    return XG_OK;
}

XgStatus XgList_AskItemText(XgList list, int32_t index, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ListState* state = nullptr;
    XgStatus st = lookupList(list, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || index < 0 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    const ListItem& item = state->items[static_cast<size_t>(index)];
    *out = item.text.c_str();
    if (len != nullptr) {
        *len = static_cast<int32_t>(item.text.size());
    }
    return XG_OK;
}

XgStatus XgList_SetSelectionMode(XgList list, XgListSelectionMode mode) {
    if (mode != XG_LIST_SELECTION_NONE && mode != XG_LIST_SELECTION_SINGLE
        && mode != XG_LIST_SELECTION_MULTIPLE) {
        return XG_BAD_PARAM;
    }
    ListState* state = nullptr;
    XgStatus st = acquireWithSemantics(list, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state->mode == mode) {
        return XG_OK;
    }
    state->mode = mode;
    if (mode == XG_LIST_SELECTION_NONE) {
        for (ListItem& item : state->items) {
            item.selected = false;
            applySelected(item.widget, false);
        }
    } else if (mode == XG_LIST_SELECTION_SINGLE) {
        /* 切到单选 ⇒ 保留第一个选中项，清除其余 */
        bool kept = false;
        for (ListItem& item : state->items) {
            if (item.selected && !kept) {
                kept = true;
                continue;
            }
            if (item.selected) {
                item.selected = false;
                applySelected(item.widget, false);
            }
        }
    }
    (void)XgWidget_QueueRepaint(list);
    return XG_OK;
}

XgStatus XgList_AskSelectionMode(XgList list, XgListSelectionMode* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ListState* state = nullptr;
    XgStatus st = lookupList(list, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->mode : XG_LIST_SELECTION_SINGLE;
    return XG_OK;
}

XgStatus XgList_SetSelected(XgList list, int32_t index, bool on) {
    ListState* state = nullptr;
    XgStatus st = acquireWithSemantics(list, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    if (state->mode == XG_LIST_SELECTION_NONE) {
        return XG_READONLY;  /* 不可选（只读展示） */
    }
    ListItem& item = state->items[static_cast<size_t>(index)];
    if ((item.flags & XG_LIST_ITEM_FLAG_DISABLED) != 0u) {
        return XG_READONLY;  /* 禁用条目不可选中 */
    }
    if (on && state->mode == XG_LIST_SELECTION_SINGLE) {
        for (ListItem& other : state->items) {
            if (other.selected) {
                other.selected = false;
                applySelected(other.widget, false);
            }
        }
    }
    item.selected = on;
    applySelected(item.widget, on);
    (void)XgWidget_QueueRepaint(list);
    return XG_OK;
}

XgStatus XgList_AskSelected(XgList list, int32_t index, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ListState* state = nullptr;
    XgStatus st = lookupList(list, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || index < 0 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    *out = state->items[static_cast<size_t>(index)].selected;
    return XG_OK;
}

XgStatus XgList_AskSelectedItems(XgList list, int32_t* buf, int32_t cap, int32_t* count) {
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    ListState* state = nullptr;
    XgStatus st = lookupList(list, &state);
    if (st != XG_OK) {
        return st;
    }
    int32_t need = 0;
    if (state != nullptr) {
        for (const ListItem& item : state->items) {
            if (item.selected) {
                need += 1;
            }
        }
    }
    if (buf == nullptr || cap < need) {
        *count = need;  /* 溢出时写入需求数（两段式契约） */
        return (buf == nullptr && cap == 0) ? XG_OK : XG_OVERFLOW;
    }
    int32_t written = 0;
    if (state != nullptr) {
        for (size_t i = 0u; i < state->items.size(); ++i) {
            if (state->items[i].selected) {
                buf[written] = static_cast<int32_t>(i);
                written += 1;
            }
        }
    }
    *count = written;
    return XG_OK;
}

XgStatus XgList_ClearSelection(XgList list) {
    ListState* state = nullptr;
    XgStatus st = acquireWithSemantics(list, &state);
    if (st != XG_OK) {
        return st;
    }
    for (ListItem& item : state->items) {
        if (item.selected) {
            item.selected = false;
            applySelected(item.widget, false);
        }
    }
    (void)XgWidget_QueueRepaint(list);
    return XG_OK;
}

XgStatus XgList_SetVisibleRange(XgList list, int32_t first, int32_t last) {
    ListState* state = nullptr;
    XgStatus st = acquireWithSemantics(list, &state);
    if (st != XG_OK) {
        return st;
    }
    const int32_t count = static_cast<int32_t>(state->items.size());
    if (first < 0 || first >= count) {
        return XG_RANGE;  /* 区间超出条目数 */
    }
    if (last >= count) {
        return XG_RANGE;
    }
    state->visibleFirst = first;
    state->visibleLast = (last < first) ? (first - 1) : last;  /* 末位小于首位 ⇒ 空区间 */
    return XG_OK;
}

XgStatus XgList_AskVisibleRange(XgList list, int32_t* outFirst, int32_t* outLast) {
    if (outFirst == nullptr || outLast == nullptr) {
        return XG_BAD_PARAM;
    }
    ListState* state = nullptr;
    XgStatus st = lookupList(list, &state);
    if (st != XG_OK) {
        return st;
    }
    *outFirst = (state != nullptr) ? state->visibleFirst : 0;
    *outLast = (state != nullptr) ? state->visibleLast : -1;
    return XG_OK;
}

XgStatus XgList_EnsureVisible(XgList list, int32_t index) {
    ListState* state = nullptr;
    XgStatus st = acquireWithSemantics(list, &state);
    if (st != XG_OK) {
        return st;
    }
    const int32_t count = static_cast<int32_t>(state->items.size());
    if (index < 0 || index >= count) {
        return XG_RANGE;
    }
    if (state->visibleFirst <= index && index <= state->visibleLast) {
        return XG_OK;  /* 已可见 ⇒ 不滚动（幂等） */
    }
    int32_t window = state->visibleLast - state->visibleFirst;
    if (window < 0) {
        window = 0;
    }
    if (index < state->visibleFirst) {
        state->visibleFirst = index;
    } else {
        state->visibleFirst = index - window;
        if (state->visibleFirst < 0) {
            state->visibleFirst = 0;
        }
    }
    state->visibleLast = state->visibleFirst + window;
    if (state->visibleLast >= count) {
        state->visibleLast = count - 1;
    }
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIList_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    ListState* state = nullptr;
    XgStatus st = lookupList(w, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr) {
        return XG_OK;  /* 条目控件：只承载无障碍语义，不画任何东西 */
    }
    if (ctx->cmdSink == nullptr) {
        return XG_OK;
    }
    XgRectF bounds;
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f
        || bounds.size.height <= 0.0f) {
        return XG_OK;  /* 未完成布局：没有可画的矩形 */
    }

    const XgStyleColor backColor = defaultColor(XG_WIDGET_KIND_LIST,
                                                XG_STYLE_PROP_BACKGROUND_COLOR,
                                                XgStyleColor{0.18f, 0.18f, 0.18f, 1.0f});
    const XgStyleColor selectColor = defaultColor(XG_WIDGET_KIND_LIST, XG_STYLE_PROP_COLOR,
                                                  XgStyleColor{0.25f, 0.45f, 0.75f, 1.0f});
    const XgBrush* backBrush = nullptr;
    st = brushFor(&state->brushes, 0, backColor, &backBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* selectBrush = nullptr;
    st = brushFor(&state->brushes, 1, selectColor, &selectBrush);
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

    /* 选中条：按条目序号累加高度 */
    float y = 0.0f;
    for (const ListItem& item : state->items) {
        if (item.selected) {
            XgRectF band;
            band.origin.x = 0.0f;
            band.origin.y = y;
            band.size.width = bounds.size.width;
            band.size.height = item.height;
            st = emitFillRect(ctx, band, selectBrush);
            if (st != XG_OK) {
                return st;
            }
        }
        y += item.height;
    }
    return XG_OK;
}

XgStatus XgIList_AskItemWidget(XgList list, int32_t index, XgWidget* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败路径不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则；内部头
     *   `ListImpl.h` 的 `@param[out] out 条目控件句柄（失败时不写）`）：
     *   解析失败与条目号越界两条出口都不得先写空句柄 ⇒ 哨兵写只在**成功路径**。 */
    ListState* state = nullptr;
    XgStatus st = lookupList(list, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || index < 0 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    *out = state->items[static_cast<size_t>(index)].widget;
    return XG_OK;
}

}  // extern "C"

/* ── 注册表清扫（退出时由 L7 关闭流程调用） ──────────────────────────── */

XgStatus XgIList_ResetRegistry(void) {
    ListRegistry& reg = registry();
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
ListRegistry::~ListRegistry() {
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
