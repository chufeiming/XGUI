/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Toolbar.cpp
 *  模块:   widget（L7 控件与样式） / toolbar（工具栏：条目、方向与溢出折叠）
 *  职责:   工具栏控件的条目集合维护、溢出折叠求解、条目激活与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **溢出是布局结果而不是数据**（冻结头说明）：本实现**不**让调用方挑"哪几个
 *      进溢出菜单"，而是按"可见条目宽度之和 vs 可用宽度"求解出**被折叠的条目
 *      尾部**。于是"数据认为它在主栏、布局却画在溢出里"的双真相在结构上不可能
 *      ——折叠裁决只有一处：布局求解。
 *      **条目有三种形态**（冻结头说明）：按钮（图标/文字）、分隔线、自定义控件。
 *      自定义控件条目不参与均分计算（它有自己的宽度诉求），分隔线条目占一条
 *      细带且**不计入按钮计数**。本实现据此给出三种不同的宽度估算。
 *
 *      **条目不是控件**：条目是记录（文字 + 提示 + 种类 + 标志位），没有独立
 *      句柄，故交互状态位移到**工具栏控件**上承载（按下/勾选），默认绘制读它
 *      决定条目外观。条目激活的路由口是 `XgIToolbar_ActivateItem()`。
 *
 *      **画刷随控件存活**：`XgPaintCmdFillRect.brush` 是 borrowed 指针，须在
 *      命令流生命周期内有效，故画刷建在**控件自有 Arena**里；样式色变化时
 *      另建一把，旧画刷留在 Arena 中随控件整体释放（arena 语义的正确用法）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、render/paintcmd、render/paintsink、
 *          layout/layout、widget/a11y、widget/interaction、widget/style、
 *          widget/toolbar、widget/widget、widget/internal/interactionstate、
 *          widget/internal/toolbarimpl
 *  导出:   XgToolbar_AddItem、XgToolbar_RemoveItem、XgToolbar_AskItemCount、
 *          XgToolbar_SetItemText、XgToolbar_AskItemText、XgToolbar_SetOrientation、
 *          XgToolbar_AskOrientation、XgToolbar_SetItemVisible、XgToolbar_AskOverflow、
 *          XgToolbar_SetOverflowEnabled、XgIToolbar_DefaultPaint、
 *          XgIToolbar_Measure、XgIToolbar_ActivateItem、XgIToolbar_AskRole、
 *          XgIToolbar_ResetRegistry
 *  不变量: 条目数非负；分隔线条目不计入按钮计数；溢出数不大于条目数；
 *          隐藏条目不占位、不计入溢出候选集；同一控件不被两个条目占用
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 工具栏控件真实实现）
 *      2026-10-22  rev2  **背景改用本地盒**（(0,0,w,h)）：控件按**自己的局部
 *                      原点**作画是 L7 的绘制契约（bounds 的原点属于**父坐标系**
 *                      ）⇒ 此前把整块 bounds 当背景矩形，在引擎把控件平移到树
 *                      空间后会被**再叠一次**父偏移（双偏移，09 篇 §3.1.1）。
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev4  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *============================================================================*/
#include "Widget/Internal/Controls/Chrome/ToolbarImpl.h"

#include <string.h>

#include <cmath>
#include <mutex>
#include <new>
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
#include "XGUI/Layout/Layout.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Toolbar.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/InteractionState.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（背景/边框/强调）。
constexpr int32_t kBrushSlotCount = 3;

/// 控件自有 Arena 的配额（字节）。
///
/// ⚠ **不得调小**：Arena 的**首块下限是 64 KiB**（`arenaGrow` 的 1.5 倍增长
/// 从 64 KiB 起步），配额小于它 ⇒ 首块分配直接 `XG_OOM` ⇒ 一把画刷都建不出来。
constexpr size_t kPaintArenaCapacity = 64u * 1024u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 字号兜底值（与 XgStyle_AskDefault 的通用 FONT_SIZE 默认一致；逻辑像素）。
constexpr float kFallbackFontSize = 13.0f;

/// 单字符平均 advance 占字号的比例（文本宽度估算系数；L3 排版未接线）。
constexpr float kCharAdvanceRatio = 0.55f;

/// 条目内边距（逻辑像素）。
constexpr float kItemPadding = 6.0f;

/// 纯图标条目的最小宽度（逻辑像素）。
constexpr float kMinIconItemWidth = 24.0f;

/// 分隔线条目的宽度（逻辑像素）。
constexpr float kSeparatorWidth = 6.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                    ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr, nullptr}; ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                     ///< 画刷对应的颜色
    bool hasColor[kBrushSlotCount] = {false, false, false};       ///< 颜色是否已记录
};

/// 单个工具栏条目的记录（条目是数据，不是控件）。
struct ItemRecord {
    std::string     text;                 ///< 条目文字（可空 ⇒ 纯图标）
    std::string     tooltip;              ///< 悬停提示（可空）
    XgToolbarItemKind kind = XG_TOOLBAR_ITEM_KIND_BUTTON; ///< 条目种类
    uint32_t        flags = 0u;           ///< 条目标志位（XG_TOOLBAR_ITEM_FLAG_*）
    bool            checked = false;      ///< 勾选态（可勾选条目）
    bool            visible = true;       ///< 是否可见（隐藏不占位）
};

/// 工具栏控件状态（每个控件一份；由其亲和线程独占访问）。
struct ToolbarState {
    XgWidget                    widget = XG_HANDLE_NULL; ///< 控件句柄
    std::vector<ItemRecord>     items;                    ///< 条目集合（有序）
    XgToolbarOrientation        orientation = XG_TOOLBAR_ORIENTATION_HORIZONTAL; ///< 排布方向
    bool                        overflowEnabled = true;   ///< 是否允许折叠成"更多"
    BrushSet                    brushes;                  ///< 绘制用画刷
};

/// 工具栏状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
struct ToolbarRegistry {
    ~ToolbarRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex                                  mutex;  ///< 保护 states
    std::unordered_map<XgHandle, ToolbarState*>states; ///< 控件句柄 → 状态
};

ToolbarRegistry& registry() {
    static ToolbarRegistry reg;
    return reg;
}

/* ── 样式与画刷辅助 ───────────────────────────────────────────────────── */

/// 两个样式色是否相同（逐分量比较：样式值是定长可比较的）。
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

/* ── 文本宽度估算 ─────────────────────────────────────────────────────── */

/// 统计 UTF-8 码点数（跳过续接字节；非法字节按 1 个字符计）。
int32_t codePointCount(const char* text) {
    if (text == nullptr) {
        return 0;
    }
    int32_t count = 0;
    for (const char* p = text; *p != '\0'; ++p) {
        if ((static_cast<unsigned char>(*p) & 0xC0u) != 0x80u) {
            count += 1;
        }
    }
    return count;
}

/// 取控件的默认字号（样式层通用默认；无则用兜底值）。
float defaultFontSize() {
    XgStyleValue value;
    if (XgStyle_AskDefault(XG_WIDGET_KIND_TOOLBAR, XG_STYLE_PROP_FONT_SIZE, &value) == XG_OK
        && value.type == XG_STYLE_VALUE_NUMBER && value.length > 0.0f) {
        return value.length;
    }
    return kFallbackFontSize;
}

/// 单个条目沿排布轴的宽度（分隔线与自定义控件各有自己的诉求）。
float itemWidth(const ItemRecord& item) {
    if (item.kind == XG_TOOLBAR_ITEM_KIND_SEPARATOR) {
        return kSeparatorWidth;
    }
    if (item.kind == XG_TOOLBAR_ITEM_KIND_WIDGET) {
        return kMinIconItemWidth * 2.0f;  /* 自定义控件不参与均分 ⇒ 固定诉求 */
    }
    const float text = static_cast<float>(codePointCount(item.text.c_str())) * defaultFontSize()
                       * kCharAdvanceRatio;
    const float width = text + 2.0f * kItemPadding;
    return (width > kMinIconItemWidth) ? width : kMinIconItemWidth;
}

/// 条目沿排布轴的**厚度**（垂直于排布方向）。
float itemThickness(const ToolbarState* state) {
    (void)state;
    return defaultFontSize() + 2.0f * kItemPadding;
}

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
///
/// @param[in]  w    控件句柄。
/// @param[out] kind 控件种类（失败时不写）。
/// @return XG_OK 有效；XG_BAD_PARAM 句柄为空/不是控件/种类不符；
///         XG_STALE_HANDLE 悬空；XG_WRONG_THREAD 不属于当前线程。
XgStatus checkToolbar(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_TOOLBAR) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupToolbar(XgWidget w, ToolbarState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkToolbar(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ToolbarRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理：控件销毁后其状态无人引用）。
void purgeStaleLocked(ToolbarRegistry& reg) {
    if (reg.states.size() <= kPurgeThreshold) {
        return;
    }
    for (auto it = reg.states.begin(); it != reg.states.end(); ) {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        if (XgWidget_AskState(it->first, &state) == XG_STALE_HANDLE) {
            XgArena_Destroy(it->second->brushes.arena);
            it->second->~ToolbarState();
            XgMem_Free(it->second);
            it = reg.states.erase(it);
        } else {
            ++it;
        }
    }
}

/// 注册控件的可访问影子（幂等；应用已显式指定角色时不覆盖）。
void ensureSemantics(XgWidget w) {
    XgStatus st = XgA11y_Register(w, XG_ROLE_TOOLBAR_DEFAULT);
    (void)st;  /* 角色被占用（XG_A11Y_ROLE_LOCKED）或平台映射缺失时不覆盖 */
}

/// 取（必要时创建）控件状态。
///
/// @param[in]  w      控件句柄。
/// @param[out] out    控件状态（失败时不写）。
/// @param[out] created 是否本次新建（可为 NULL）。
XgStatus acquireToolbar(XgWidget w, ToolbarState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkToolbar(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ToolbarRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        void* raw = nullptr;
        XgStatus allocSt = XgMem_Alloc(sizeof(ToolbarState), &raw);
        if (allocSt != XG_OK) {
            return allocSt;
        }
        ToolbarState* state = new (raw) ToolbarState();  /* placement new：构造容器成员 */
        state->widget = w;
        reg.states.emplace(w, state);
        *out = state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, ToolbarState** out) {
    bool created = false;
    XgStatus st = acquireToolbar(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/* ── 溢出求解 ─────────────────────────────────────────────────────────── */

/// 求解溢出折叠结果（**布局结果**：由可用宽度与条目宽度之和裁定）。
///
/// @param[in]  state    控件状态。
/// @param[in]  capacity 可用长度（沿排布轴；负值 = 无界 ⇒ 不折叠）。
/// @param[out] overflow 是否存在被折叠的条目。
/// @param[out] count    被折叠的条目数。
void solveOverflow(const ToolbarState* state, float capacity, bool* overflow, int32_t* count) {
    if (overflow != nullptr) {
        *overflow = false;
    }
    if (count != nullptr) {
        *count = 0;
    }
    if (state == nullptr) {
        return;
    }
    if (!state->overflowEnabled || capacity < 0.0f) {
        return;  /* 禁用溢出 ⇒ 始终平铺（宽度不足时条目被裁剪） */
    }
    float used = 0.0f;
    int32_t visibleIndex = 0;
    int32_t folded = 0;
    for (const ItemRecord& item : state->items) {
        if (!item.visible) {
            continue;  /* 隐藏条目不占位、不计入溢出候选集 */
        }
        const float width = itemWidth(item);
        if (used + width > capacity) {
            folded += 1;
        } else {
            used += width;
        }
        visibleIndex += 1;
    }
    (void)visibleIndex;
    if (folded > 0) {
        if (overflow != nullptr) {
            *overflow = true;
        }
        if (count != nullptr) {
            *count = folded;
        }
    }
}

/// 同步"条目勾选聚合"的状态位（部分勾选 ⇒ INDETERMINATE）。
void applyCheckAggregate(ToolbarState* state) {
    if (state == nullptr) {
        return;
    }
    int32_t checkable = 0;
    int32_t checked = 0;
    for (const ItemRecord& item : state->items) {
        if (!item.visible || (item.flags & XG_TOOLBAR_ITEM_FLAG_CHECKABLE) == 0u) {
            continue;
        }
        checkable += 1;
        if (item.checked) {
            checked += 1;
        }
    }
    if (checkable > 0 && checked == checkable) {
        (void)xgui::widget::InteractionSetChecked(state->widget, true);
        (void)xgui::widget::InteractionSetIndeterminate(state->widget, false);
    } else if (checkable > 0 && checked > 0) {
        (void)xgui::widget::InteractionSetIndeterminate(state->widget, true);
        (void)xgui::widget::InteractionSetChecked(state->widget, false);
    } else {
        (void)xgui::widget::InteractionSetChecked(state->widget, false);
        (void)xgui::widget::InteractionSetIndeterminate(state->widget, false);
    }
}

}  // namespace

extern "C" {

/* ── 冻结的十个公开导出 ───────────────────────────────────────────────── */

XgStatus XgToolbar_AddItem(XgToolbar toolbar, const XgToolbarItemOpts* spec, int32_t* outIndex) {
    if (spec == nullptr || outIndex == nullptr) {
        return XG_BAD_PARAM;
    }
    if (spec->structSize != static_cast<int32_t>(sizeof(XgToolbarItemOpts))) {
        return XG_BAD_PARAM;  /* 版本化选项结构：尺寸不符即拒收 */
    }
    if (spec->kind != XG_TOOLBAR_ITEM_KIND_BUTTON && spec->kind != XG_TOOLBAR_ITEM_KIND_SEPARATOR
        && spec->kind != XG_TOOLBAR_ITEM_KIND_WIDGET) {
        return XG_BAD_PARAM;
    }
    ToolbarState* state = nullptr;
    XgStatus st = acquireWithSemantics(toolbar, &state);
    if (st != XG_OK) {
        return st;
    }
    ItemRecord record;
    if (spec->text != nullptr) {
        record.text = spec->text;
    }
    if (spec->tooltip != nullptr) {
        record.tooltip = spec->tooltip;
    }
    record.kind = spec->kind;
    record.flags = spec->flags;
    record.visible = (spec->flags & XG_TOOLBAR_ITEM_FLAG_HIDDEN) == 0u;
    state->items.push_back(record);
    *outIndex = static_cast<int32_t>(state->items.size()) - 1;
    applyCheckAggregate(state);
    (void)XgWidget_QueueRelayout(toolbar);  /* 追加条目 ⇒ 宽度诉求变化 ⇒ 可能改变溢出 */
    (void)XgWidget_QueueRepaint(toolbar);
    return XG_OK;
}

XgStatus XgToolbar_RemoveItem(XgToolbar toolbar, int32_t index) {
    ToolbarState* state = nullptr;
    XgStatus st = acquireWithSemantics(toolbar, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    state->items.erase(state->items.begin() + index);
    applyCheckAggregate(state);
    (void)XgWidget_QueueRelayout(toolbar);
    (void)XgWidget_QueueRepaint(toolbar);
    return XG_OK;
}

XgStatus XgToolbar_AskItemCount(XgToolbar toolbar, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ToolbarState* state = nullptr;
    XgStatus st = lookupToolbar(toolbar, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? static_cast<int32_t>(state->items.size()) : 0;
    return XG_OK;
}

XgStatus XgToolbar_SetItemText(XgToolbar toolbar, int32_t index, const char* text) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    ToolbarState* state = nullptr;
    XgStatus st = acquireWithSemantics(toolbar, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    state->items[static_cast<size_t>(index)].text = text;
    (void)XgWidget_QueueRelayout(toolbar);  /* 文字变 ⇒ 宽度诉求变 ⇒ 可能改变溢出 */
    (void)XgWidget_QueueRepaint(toolbar);
    return XG_OK;
}

XgStatus XgToolbar_AskItemText(XgToolbar toolbar, int32_t index, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ToolbarState* state = nullptr;
    XgStatus st = lookupToolbar(toolbar, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || index < 0 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    const std::string& text = state->items[static_cast<size_t>(index)].text;
    *out = text.c_str();  /* borrowed：随控件状态存活，调用方禁止释放 */
    if (len != nullptr) {
        *len = static_cast<int32_t>(text.size());
    }
    return XG_OK;
}

XgStatus XgToolbar_SetOrientation(XgToolbar toolbar, XgToolbarOrientation orientation) {
    if (orientation != XG_TOOLBAR_ORIENTATION_HORIZONTAL
        && orientation != XG_TOOLBAR_ORIENTATION_VERTICAL) {
        return XG_BAD_PARAM;
    }
    ToolbarState* state = nullptr;
    XgStatus st = acquireWithSemantics(toolbar, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state->orientation == orientation) {
        return XG_OK;
    }
    state->orientation = orientation;
    (void)XgWidget_QueueRelayout(toolbar);  /* 换轴 ⇒ 溢出结果可能改变 */
    (void)XgWidget_QueueRepaint(toolbar);
    return XG_OK;
}

XgStatus XgToolbar_AskOrientation(XgToolbar toolbar, XgToolbarOrientation* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ToolbarState* state = nullptr;
    XgStatus st = lookupToolbar(toolbar, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->orientation : XG_TOOLBAR_ORIENTATION_HORIZONTAL;
    return XG_OK;
}

XgStatus XgToolbar_SetItemVisible(XgToolbar toolbar, int32_t index, bool visible) {
    ToolbarState* state = nullptr;
    XgStatus st = acquireWithSemantics(toolbar, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    state->items[static_cast<size_t>(index)].visible = visible;
    applyCheckAggregate(state);
    (void)XgWidget_QueueRelayout(toolbar);  /* 可见性变 ⇒ 占位与溢出结果变 */
    (void)XgWidget_QueueRepaint(toolbar);
    return XG_OK;
}

XgStatus XgToolbar_AskOverflow(XgToolbar toolbar, bool* outOverflowing, int32_t* outCount) {
    if (outOverflowing == nullptr) {
        return XG_BAD_PARAM;
    }
    ToolbarState* state = nullptr;
    XgStatus st = lookupToolbar(toolbar, &state);
    if (st != XG_OK) {
        return st;
    }
    float capacity = -1.0f;  /* 未完成布局 ⇒ 无界 ⇒ 不折叠 */
    if (state != nullptr) {
        XgRectF bounds = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
        if (XgWidget_AskBounds(toolbar, &bounds) == XG_OK) {
            capacity = (state->orientation == XG_TOOLBAR_ORIENTATION_HORIZONTAL)
                           ? bounds.size.width
                           : bounds.size.height;
            if (capacity <= 0.0f) {
                capacity = -1.0f;
            }
        }
    }
    bool overflow = false;
    int32_t count = 0;
    solveOverflow(state, capacity, &overflow, &count);
    *outOverflowing = overflow;
    if (outCount != nullptr) {
        *outCount = count;
    }
    return XG_OK;
}

XgStatus XgToolbar_SetOverflowEnabled(XgToolbar toolbar, bool allowOverflow) {
    ToolbarState* state = nullptr;
    XgStatus st = acquireWithSemantics(toolbar, &state);
    if (st != XG_OK) {
        return st;
    }
    state->overflowEnabled = allowOverflow;
    (void)XgWidget_QueueRelayout(toolbar);
    (void)XgWidget_QueueRepaint(toolbar);
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIToolbar_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    ToolbarState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    if (ctx->cmdSink == nullptr) {
        return XG_OK;  /* 无命令接收器：无可提交的内容（不是错误） */
    }
    XgRectF bounds = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f
        || bounds.size.height <= 0.0f) {
        return XG_OK;  /* 未完成布局：没有可画的矩形 */
    }

    const XgStyleColor background = defaultColor(XG_WIDGET_KIND_TOOLBAR,
                                                 XG_STYLE_PROP_BACKGROUND_COLOR,
                                                 XgStyleColor{0.16f, 0.17f, 0.20f, 1.0f});
    const XgStyleColor border = defaultColor(XG_WIDGET_KIND_TOOLBAR, XG_STYLE_PROP_BORDER,
                                             XgStyleColor{0.35f, 0.37f, 0.42f, 1.0f});
    const XgStyleColor accent = defaultColor(XG_WIDGET_KIND_TOOLBAR, XG_STYLE_PROP_COLOR,
                                             XgStyleColor{0.20f, 0.45f, 0.80f, 1.0f});
    const XgBrush* bgBrush = nullptr;
    st = brushFor(&state->brushes, 0, background, &bgBrush);
    if (st != XG_OK) {
        return st;
    }
    /* ⚠ **本地盒**：控件在**自己的局部原点**作画（bounds 的原点是**父坐标系**
     * 下的位置，不属于本地几何）⇒ 背景必须用 (0,0,w,h)，否则引擎的"树的空间
     * 合成"把它平移到树空间时会**再叠一次**父偏移（双偏移）。 */
    const XgRectF local = XgRectF_Make(0.0f, 0.0f, bounds.size.width, bounds.size.height);
    st = emitFillRect(ctx, local, bgBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* borderBrush = nullptr;
    st = brushFor(&state->brushes, 1, border, &borderBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* accentBrush = nullptr;
    st = brushFor(&state->brushes, 2, accent, &accentBrush);
    if (st != XG_OK) {
        return st;
    }

    const bool horizontal = (state->orientation == XG_TOOLBAR_ORIENTATION_HORIZONTAL);
    const uint32_t bits = xgui::widget::InteractionStateBits(w);
    const bool pressed = (bits & (XG_STATE_ACTIVE | XG_STATE_PRESSED)) != 0u;

    float offset = 0.0f;
    for (const ItemRecord& item : state->items) {
        if (!item.visible) {
            continue;  /* 隐藏条目不占位 */
        }
        const float width = itemWidth(item);
        const float thickness = itemThickness(state);
        XgRectF rect = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
        if (horizontal) {
            rect = XgRectF_Make(offset, 0.0f, width, thickness);
        } else {
            rect = XgRectF_Make(0.0f, offset, thickness, width);
        }
        offset += width;
        if (item.kind == XG_TOOLBAR_ITEM_KIND_SEPARATOR) {
            XgRectF line = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
            if (horizontal) {
                line = XgRectF_Make(rect.origin.x, rect.origin.y, 1.0f, rect.size.height);
            } else {
                line = XgRectF_Make(rect.origin.x, rect.origin.y, rect.size.width, 1.0f);
            }
            st = emitFillRect(ctx, line, borderBrush);
            if (st != XG_OK) {
                return st;
            }
            continue;
        }
        const bool disabled = (item.flags & XG_TOOLBAR_ITEM_FLAG_DISABLED) != 0u;
        const XgBrush* brush = borderBrush;
        if (!disabled) {
            if (item.checked) {
                brush = accentBrush;
            } else if (pressed) {
                brush = accentBrush;
            }
        }
        st = emitFillRect(ctx, rect, brush);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

XgStatus XgIToolbar_Measure(XgWidget w, float availWidth, float availHeight, XgMeasureMode mode,
                             XgMeasureResult* out, void* user) {
    (void)availWidth;
    (void)availHeight;
    (void)user;
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ToolbarState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    float along = 0.0f;
    for (const ItemRecord& item : state->items) {
        if (item.visible) {
            along += itemWidth(item);
        }
    }
    const float thickness = itemThickness(state);
    if (mode == XG_MEASURE_MINIMUM) {
        along = (state->items.empty()) ? 0.0f : itemWidth(state->items.front());
    }
    if (state->orientation == XG_TOOLBAR_ORIENTATION_HORIZONTAL) {
        out->width = along;
        out->height = thickness;
    } else {
        out->width = thickness;
        out->height = along;
    }
    out->baseline = -1.0f;
    return XG_OK;
}

XgStatus XgIToolbar_ActivateItem(XgWidget w, int32_t index) {
    ToolbarState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->items.size())) {
        return XG_RANGE;
    }
    ItemRecord& item = state->items[static_cast<size_t>(index)];
    if ((item.flags & XG_TOOLBAR_ITEM_FLAG_DISABLED) != 0u) {
        return XG_OK;  /* 强制规则：DISABLED 下交互转移不生效 */
    }
    /* 转移语义与通用状态机一致（T3 按下 / T4 抬起）：条目无句柄 ⇒ 状态位移到
       工具栏控件上承载。 */
    (void)xgui::widget::InteractionPointerDown(w, 0u);
    (void)xgui::widget::InteractionPointerUp(w, true, 0u);
    if ((item.flags & XG_TOOLBAR_ITEM_FLAG_CHECKABLE) != 0u) {
        item.checked = !item.checked;
        applyCheckAggregate(state);
    }
    (void)XgWidget_QueueRepaint(w);
    return XG_OK;
}

XgStatus XgIToolbar_AskRole(XgWidget w, XgA11yRole* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkToolbar(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    *out = XG_ROLE_TOOLBAR_DEFAULT;
    return XG_OK;
}

XgStatus XgIToolbar_ResetRegistry(void) {
    ToolbarRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    for (auto& kv : reg.states) {
        XgArena_Destroy(kv.second->brushes.arena);
        kv.second->~ToolbarState();
        XgMem_Free(kv.second);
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
ToolbarRegistry::~ToolbarRegistry() {
    /* 状态是**裸指针**（XgMem 分配）⇒ 必须逐个析构 + 释放；
     * 其画刷 Arena 是裸指针，不会随状态析构而释放 ⇒ 也要显式销毁。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second->brushes.arena);
        kv.second->~ToolbarState();
        XgMem_Free(kv.second);
    }
    states.clear();
}
