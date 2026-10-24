/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Tabs.cpp
 *  模块:   widget（L7 控件与样式） / tabs（标签页：页签集合、当前页、页签栏布局与关闭）
 *  职责:   标签页控件的页签集合维护、当前页状态机、页签栏布局求解与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **页签与页面是"索引 + 控件"的一对**（09 篇 §2.1）：本实现用**一条记录**
 *      同时携带标题、页面句柄与标志位，故"页签号"是唯一索引——插入/删除页签时
 *      不存在"标题数组与页面数组失步"的可能（那正是两个平行列表的经典缺陷）。
 *      **当前页驱动状态位**：当前页签对应的页面控件被置位 `XG_STATE_SELECTED`
 *      与 `XG_STATE_EXPANDED`（"这一页是开着的"），旧当前页的两个位被清除；
 *      标签页控件自身置位 `XG_STATE_SELECTED`（"我有当前页"）。转移一律走
 *      `InteractionState.h` 的既有入口（`InteractionSetSelected` /
 *      `InteractionSetExpanded`），**不另立一套状态语义**（09 篇 §4.2）。
 *
 *      **关闭与移除是两件事**（冻结头说明）：`XgTabs_CloseTab()` 先查
 *      `XG_TAB_FLAG_CLOSABLE`——未置位即 `XG_READONLY`，置位才执行移除。宿主
 *      若要拦截（如"有未保存修改"），只需**不调用** `XgTabs_CloseTab()` 而改调
 *      `XgTabs_RemoveTab()` 或自行处理——冻结面没有回调口，拦截只能落在宿主
 *      侧（契约缺口，已登记）。
 *      **页签栏布局必须可查询**：页签栏矩形与单个页签矩形都按"控件局部坐标"
 *      给出，宿主据此放置浮动控件（角标、下拉箭头）不会失准。页签宽度按
 *      "字号 × 每字平均 advance"估算——L3 排版未接线，字形批不由 L7 自行排版
 *      （与 Separator 同款纪律），估算系数写在此处以便 L3 接线后替换。
 *
 *      **画刷随控件存活**：`XgPaintCmdFillRect.brush` 是 borrowed 指针，须在
 *      命令流生命周期内有效，故画刷建在**控件自有 Arena**里；样式色变化时
 *      另建一把，旧画刷留在 Arena 中随控件整体释放（arena 语义的正确用法）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、render/paintcmd、render/paintsink、
 *          layout/layout、widget/a11y、widget/interaction、widget/style、
 *          widget/tabs、widget/widget、widget/internal/interactionstate、
 *          widget/internal/tabsimpl
 *  导出:   XgTabs_AddTab、XgTabs_RemoveTab、XgTabs_CloseTab、XgTabs_AskTabCount、
 *          XgTabs_SetCurrentIndex、XgTabs_AskCurrentIndex、XgTabs_SetTabLabel、
 *          XgTabs_AskTabLabel、XgTabs_SetPlacement、XgTabs_AskPlacement、
 *          XgTabs_AskTabBarRect、XgTabs_AskTabRect、
 *          XgITabs_DefaultPaint、XgITabs_Measure、XgITabs_AskRole、
 *          XgITabs_ResetRegistry
 *  不变量: 页签数非负；当前页号恒在 [-1, 页签数-1] 内；同一页面控件不被两个
 *          页签占用；页签栏矩形恒包含于控件矩形；页签矩形恒包含于页签栏矩形
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 选项卡控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *      2026-10-24  rev4  **注释订正**（批次 9a 议题四连带项）：`ensureSemantics`
 *                      的文档注释**逐字**改写为——
 *                      「**默认角色宏已补齐**：`XG_ROLE_TABS_DEFAULT` **曾**缺失
 *                      （契约缺陷已登记），现由冻结头 `Tabs.h` 以该宏表达 ⇒ 此处
 *                      直接取枚举值 `XG_A11Y_ROLE_TAB_LIST` 与取宏**等价**
 *                      （宏体即该枚举值）。」
 *                      同理订正 `XgITabs_AskRole` 的行内注释为——
 *                      「≡ XG_ROLE_TABS_DEFAULT（该宏曾缺失，现已补齐）」
 *                      （**只改注释、逻辑不动**：取值仍是 `XG_A11Y_ROLE_TAB_LIST`）。
 *============================================================================*/
#include "Widget/Internal/Controls/Chrome/TabsImpl.h"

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
#include "XGUI/Widget/Tabs.h"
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
/// 实际用量只有几把画刷（数百字节），配额只是**允许**首块落地。
constexpr size_t kPaintArenaCapacity = 64u * 1024u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 页签栏厚度兜底值（样式层无对应默认属性时；逻辑像素）。
constexpr float kFallbackBarThickness = 24.0f;

/// 字号兜底值（与 XgStyle_AskDefault 的通用 FONT_SIZE 默认一致；逻辑像素）。
constexpr float kFallbackFontSize = 13.0f;

/// 单字符平均 advance 占字号的比例（文本宽度估算系数；L3 排版未接线）。
constexpr float kCharAdvanceRatio = 0.55f;

/// 页签内边距（逻辑像素）。
constexpr float kTabPadding = 8.0f;

/// 页签最小宽度（逻辑像素）。
constexpr float kMinTabWidth = 48.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                     ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr, nullptr};  ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                      ///< 画刷对应的颜色
    bool hasColor[kBrushSlotCount] = {false, false, false};        ///< 颜色是否已记录
};

/// 单个页签的记录（标题与页面同处一条记录 ⇒ 索引不会失步）。
struct TabRecord {
    std::string label;                        ///< 页签标题（UTF-8）
    XgWidget    page = XG_HANDLE_NULL;         ///< 页面控件句柄（可空）
    uint32_t    flags = 0u;                    ///< 页签标志位（XG_TAB_FLAG_*）
};

/// 标签页控件状态（每个控件一份；由其亲和线程独占访问）。
struct TabsState {
    XgWidget                   widget = XG_HANDLE_NULL;  ///< 控件句柄
    std::vector<TabRecord>     tabs;                    ///< 页签集合（有序）
    int32_t                    current = -1;             ///< 当前页号（-1 = 无当前页）
    XgTabPlacement             placement = XG_TAB_PLACEMENT_TOP; ///< 页签栏位置
    BrushSet                   brushes;                  ///< 绘制用画刷
};

/// 标签页状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
///
/// ⚠ **状态用 XgMem_Alloc 分配（而不是按值存进 map）**：`unordered_map` 扩容时
/// 会**移动**元素，指向元素内部的指针随之失效——按值存放会让"取到状态指针"
/// 变成一颗定时炸弹（扩容瞬间静默丢状态）。独立分配 ⇒ 地址终身稳定。
struct TabsRegistry {
    ~TabsRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex                                mutex;  ///< 保护 states
    std::unordered_map<XgHandle, TabsState*>  states; ///< 控件句柄 → 状态
};

TabsRegistry& registry() {
    static TabsRegistry reg;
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
    if (XgStyle_AskDefault(XG_WIDGET_KIND_TABS, XG_STYLE_PROP_FONT_SIZE, &value) == XG_OK
        && value.type == XG_STYLE_VALUE_NUMBER && value.length > 0.0f) {
        return value.length;
    }
    return kFallbackFontSize;
}

/// 估算一段文本的像素宽度（字号 × 每字 advance × 码点数）。
float estimateTextWidth(const char* text, float fontSize) {
    const int32_t count = codePointCount(text);
    return static_cast<float>(count) * fontSize * kCharAdvanceRatio;
}

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
///
/// @param[in]  w    控件句柄。
/// @param[out] kind 控件种类（失败时不写）。
/// @return XG_OK 有效；XG_BAD_PARAM 句柄为空/不是控件/种类不符；
///         XG_STALE_HANDLE 悬空；XG_WRONG_THREAD 不属于当前线程。
XgStatus checkTabs(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_TABS) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupTabs(XgWidget w, TabsState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTabs(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    TabsRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理：控件销毁后其状态无人引用）。
void purgeStaleLocked(TabsRegistry& reg) {
    if (reg.states.size() <= kPurgeThreshold) {
        return;
    }
    for (auto it = reg.states.begin(); it != reg.states.end(); ) {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        if (XgWidget_AskState(it->first, &state) == XG_STALE_HANDLE) {
            XgArena_Destroy(it->second->brushes.arena);
            it->second->~TabsState();
            XgMem_Free(it->second);
            it = reg.states.erase(it);
        } else {
            ++it;
        }
    }
}

/// 注册控件的可访问影子（幂等；应用已显式指定角色时不覆盖）。
///
/// **默认角色宏已补齐**：`XG_ROLE_TABS_DEFAULT` **曾**缺失（契约缺陷已登记），
/// 现由冻结头 `Tabs.h` 以该宏表达 ⇒ 此处直接取枚举值 `XG_A11Y_ROLE_TAB_LIST`
/// 与取宏**等价**（宏体即该枚举值）。
void ensureSemantics(XgWidget w) {
    XgStatus st = XgA11y_Register(w, XG_A11Y_ROLE_TAB_LIST);
    (void)st;  /* 角色被占用（XG_A11Y_ROLE_LOCKED）或平台映射缺失时不覆盖 */
}

/// 取（必要时创建）控件状态。
///
/// @param[in]  w      控件句柄。
/// @param[out] out    控件状态（失败时不写）。
/// @param[out] created 是否本次新建（可为 NULL）。
XgStatus acquireTabs(XgWidget w, TabsState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTabs(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    TabsRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        void* raw = nullptr;
        XgStatus allocSt = XgMem_Alloc(sizeof(TabsState), &raw);
        if (allocSt != XG_OK) {
            return allocSt;
        }
        TabsState* state = new (raw) TabsState();  /* placement new：构造容器成员 */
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
XgStatus acquireWithSemantics(XgWidget w, TabsState** out) {
    bool created = false;
    XgStatus st = acquireTabs(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/* ── 布局求解 ─────────────────────────────────────────────────────────── */

/// 页签栏厚度（样式层无专有默认时用兜底值）。
float barThickness(const TabsState* state) {
    (void)state;
    XgStyleValue value;
    if (XgStyle_AskDefault(XG_WIDGET_KIND_TABS, XG_STYLE_PROP_HEIGHT, &value) == XG_OK
        && value.type == XG_STYLE_VALUE_LENGTH && value.length > 0.0f) {
        return value.length;
    }
    return kFallbackBarThickness;
}

/// 单个页签在排布轴上的长度（横向排布 = 宽，纵向排布 = 高）。
float tabExtent(const TabsState* state, int32_t index) {
    if (state == nullptr || index < 0 || index >= static_cast<int32_t>(state->tabs.size())) {
        return 0.0f;
    }
    const float text = estimateTextWidth(state->tabs[static_cast<size_t>(index)].label.c_str(),
                                         defaultFontSize());
    const float extent = text + 2.0f * kTabPadding;
    return (extent > kMinTabWidth) ? extent : kMinTabWidth;
}

/// 是否纵向排布（左/右页签栏）。
bool isVertical(const TabsState* state) {
    return state != nullptr
           && (state->placement == XG_TAB_PLACEMENT_LEFT
               || state->placement == XG_TAB_PLACEMENT_RIGHT);
}

/// 页签栏矩形（**控件局部坐标**；控件未布局时为空矩形）。
XgRectF tabBarRect(const TabsState* state, const XgRectF& bounds) {
    const float thickness = barThickness(state);
    switch (state->placement) {
        case XG_TAB_PLACEMENT_TOP:
            return XgRectF_Make(0.0f, 0.0f, bounds.size.width, thickness);
        case XG_TAB_PLACEMENT_BOTTOM: {
            const float height = bounds.size.height;
            const float y = (height > thickness) ? (height - thickness) : 0.0f;
            return XgRectF_Make(0.0f, y, bounds.size.width, thickness);
        }
        case XG_TAB_PLACEMENT_LEFT:
            return XgRectF_Make(0.0f, 0.0f, thickness, bounds.size.height);
        case XG_TAB_PLACEMENT_RIGHT: {
            const float width = bounds.size.width;
            const float x = (width > thickness) ? (width - thickness) : 0.0f;
            return XgRectF_Make(x, 0.0f, thickness, bounds.size.height);
        }
    }
    return XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
}

/// 单个页签的矩形（**控件局部坐标**；被挤出页签栏可视范围时为空矩形）。
XgRectF tabRect(const TabsState* state, int32_t index, const XgRectF& bounds) {
    const XgRectF bar = tabBarRect(state, bounds);
    if (state == nullptr || index < 0 || index >= static_cast<int32_t>(state->tabs.size())) {
        return XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    }
    float offset = 0.0f;
    for (int32_t i = 0; i < index; ++i) {
        offset += tabExtent(state, i);
    }
    const float extent = tabExtent(state, index);
    if (isVertical(state)) {
        if (offset + extent > bar.size.height) {
            return XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);  /* 挤出可视范围 */
        }
        return XgRectF_Make(bar.origin.x, offset, bar.size.width, extent);
    }
    if (offset + extent > bar.size.width) {
        return XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);  /* 挤出可视范围 */
    }
    return XgRectF_Make(offset, bar.origin.y, extent, bar.size.height);
}

/// 同步"当前页"相关的交互状态位（走既有状态机入口，不另立语义）。
void applySelection(TabsState* state) {
    if (state == nullptr) {
        return;
    }
    const bool hasCurrent = (state->current >= 0);
    (void)xgui::widget::InteractionSetSelected(state->widget, hasCurrent);
    for (size_t i = 0; i < state->tabs.size(); ++i) {
        const XgWidget page = state->tabs[i].page;
        if (page == XG_HANDLE_NULL) {
            continue;
        }
        const bool on = hasCurrent && (static_cast<int32_t>(i) == state->current);
        (void)xgui::widget::InteractionSetSelected(page, on);
        (void)xgui::widget::InteractionSetExpanded(page, on);
    }
}

/// 校验页面控件（存在 + 线程亲和 + 未被本控件其它页签占用）。
XgStatus checkPage(const TabsState* state, XgWidget page, bool* occupied) {
    if (occupied != nullptr) {
        *occupied = false;
    }
    if (page == XG_HANDLE_NULL) {
        return XG_OK;  /* 暂无页面是合法状态 */
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = XgWidget_AskKind(page, &kind);
    if (st == XG_WRONG_PARTITION) {
        return XG_BAD_PARAM;
    }
    if (st != XG_OK) {
        return st;
    }
    if (state != nullptr) {
        for (const TabRecord& record : state->tabs) {
            if (record.page == page) {
                if (occupied != nullptr) {
                    *occupied = true;
                }
                return XG_ALREADY_EXISTS;
            }
        }
    }
    return XG_OK;
}

}  // namespace

extern "C" {

/* ── 冻结的十二个公开导出 ─────────────────────────────────────────────── */

XgStatus XgTabs_AddTab(XgTabs tabs, const XgTabOpts* spec, int32_t* outIndex) {
    if (spec == nullptr || outIndex == nullptr) {
        return XG_BAD_PARAM;
    }
    if (spec->structSize != static_cast<int32_t>(sizeof(XgTabOpts))) {
        return XG_BAD_PARAM;  /* 版本化选项结构：尺寸不符即拒收 */
    }
    if (spec->label == nullptr) {
        return XG_BAD_PARAM;
    }
    TabsState* state = nullptr;
    XgStatus st = acquireWithSemantics(tabs, &state);
    if (st != XG_OK) {
        return st;
    }
    bool occupied = false;
    st = checkPage(state, spec->page, &occupied);
    if (st != XG_OK) {
        return st;
    }
    TabRecord record;
    record.label = spec->label;
    record.page = spec->page;
    record.flags = spec->flags;
    state->tabs.push_back(record);
    const int32_t index = static_cast<int32_t>(state->tabs.size()) - 1;
    *outIndex = index;
    if (state->current < 0) {
        state->current = index;  /* 追加后若此前无当前页，新页签成为当前页 */
        applySelection(state);
    }
    (void)XgWidget_QueueRelayout(tabs);
    (void)XgWidget_QueueRepaint(tabs);
    return XG_OK;
}

XgStatus XgTabs_RemoveTab(XgTabs tabs, int32_t index) {
    TabsState* state = nullptr;
    XgStatus st = acquireWithSemantics(tabs, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->tabs.size())) {
        return XG_RANGE;
    }
    const XgWidget removed = state->tabs[static_cast<size_t>(index)].page;
    state->tabs.erase(state->tabs.begin() + index);
    if (removed != XG_HANDLE_NULL) {
        (void)xgui::widget::InteractionSetSelected(removed, false);
        (void)xgui::widget::InteractionSetExpanded(removed, false);
    }
    if (state->current >= 0) {
        if (state->current == index) {
            /* 当前页被移除 ⇒ 顺延到相邻页（末页则退到新的末页） */
            const int32_t count = static_cast<int32_t>(state->tabs.size());
            state->current = (index < count) ? index : count - 1;
        } else if (state->current > index) {
            state->current -= 1;
        }
    }
    applySelection(state);
    (void)XgWidget_QueueRelayout(tabs);
    (void)XgWidget_QueueRepaint(tabs);
    return XG_OK;
}

XgStatus XgTabs_CloseTab(XgTabs tabs, int32_t index) {
    TabsState* state = nullptr;
    XgStatus st = acquireWithSemantics(tabs, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->tabs.size())) {
        return XG_RANGE;
    }
    if ((state->tabs[static_cast<size_t>(index)].flags & XG_TAB_FLAG_CLOSABLE) == 0u) {
        return XG_READONLY;  /* 未置可关闭标志 ⇒ 拒绝关闭 */
    }
    return XgTabs_RemoveTab(tabs, index);
}

XgStatus XgTabs_AskTabCount(XgTabs tabs, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TabsState* state = nullptr;
    XgStatus st = lookupTabs(tabs, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? static_cast<int32_t>(state->tabs.size()) : 0;
    return XG_OK;
}

XgStatus XgTabs_SetCurrentIndex(XgTabs tabs, int32_t index) {
    TabsState* state = nullptr;
    XgStatus st = acquireWithSemantics(tabs, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < -1 || index >= static_cast<int32_t>(state->tabs.size())) {
        return XG_RANGE;
    }
    if (index >= 0
        && (state->tabs[static_cast<size_t>(index)].flags & XG_TAB_FLAG_DISABLED) != 0u) {
        return XG_READONLY;  /* 目标页签被禁用 */
    }
    if (state->current == index) {
        return XG_OK;
    }
    state->current = index;
    applySelection(state);
    (void)XgWidget_QueueRelayout(tabs);
    (void)XgWidget_QueueRepaint(tabs);
    return XG_OK;
}

XgStatus XgTabs_AskCurrentIndex(XgTabs tabs, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TabsState* state = nullptr;
    XgStatus st = lookupTabs(tabs, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->current : -1;
    return XG_OK;
}

XgStatus XgTabs_SetTabLabel(XgTabs tabs, int32_t index, const char* label) {
    if (label == nullptr) {
        return XG_BAD_PARAM;
    }
    TabsState* state = nullptr;
    XgStatus st = acquireWithSemantics(tabs, &state);
    if (st != XG_OK) {
        return st;
    }
    if (index < 0 || index >= static_cast<int32_t>(state->tabs.size())) {
        return XG_RANGE;
    }
    state->tabs[static_cast<size_t>(index)].label = label;
    (void)XgWidget_QueueRelayout(tabs);  /* 标题变 ⇒ 页签宽度变 ⇒ 重排 */
    (void)XgWidget_QueueRepaint(tabs);
    return XG_OK;
}

XgStatus XgTabs_AskTabLabel(XgTabs tabs, int32_t index, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TabsState* state = nullptr;
    XgStatus st = lookupTabs(tabs, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || index < 0 || index >= static_cast<int32_t>(state->tabs.size())) {
        return XG_RANGE;
    }
    const std::string& label = state->tabs[static_cast<size_t>(index)].label;
    *out = label.c_str();  /* borrowed：随控件状态存活，调用方禁止释放 */
    if (len != nullptr) {
        *len = static_cast<int32_t>(label.size());
    }
    return XG_OK;
}

XgStatus XgTabs_SetPlacement(XgTabs tabs, XgTabPlacement placement) {
    if (placement != XG_TAB_PLACEMENT_TOP && placement != XG_TAB_PLACEMENT_BOTTOM
        && placement != XG_TAB_PLACEMENT_LEFT && placement != XG_TAB_PLACEMENT_RIGHT) {
        return XG_BAD_PARAM;
    }
    TabsState* state = nullptr;
    XgStatus st = acquireWithSemantics(tabs, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state->placement == placement) {
        return XG_OK;
    }
    state->placement = placement;
    (void)XgWidget_QueueRelayout(tabs);  /* 横向 ↔ 纵向 ⇒ 页面区域重排 */
    (void)XgWidget_QueueRepaint(tabs);
    return XG_OK;
}

XgStatus XgTabs_AskPlacement(XgTabs tabs, XgTabPlacement* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TabsState* state = nullptr;
    XgStatus st = lookupTabs(tabs, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->placement : XG_TAB_PLACEMENT_TOP;
    return XG_OK;
}

XgStatus XgTabs_AskTabBarRect(XgTabs tabs, XgRectF* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TabsState* state = nullptr;
    XgStatus st = lookupTabs(tabs, &state);
    if (st != XG_OK) {
        return st;
    }
    XgRectF bounds = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    if (state != nullptr) {
        (void)XgWidget_AskBounds(tabs, &bounds);
    }
    *out = (state != nullptr) ? tabBarRect(state, bounds) : XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    return XG_OK;
}

XgStatus XgTabs_AskTabRect(XgTabs tabs, int32_t index, XgRectF* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TabsState* state = nullptr;
    XgStatus st = lookupTabs(tabs, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || index < 0 || index >= static_cast<int32_t>(state->tabs.size())) {
        return XG_RANGE;
    }
    XgRectF bounds = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    (void)XgWidget_AskBounds(tabs, &bounds);
    *out = tabRect(state, index, bounds);
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgITabs_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    TabsState* state = nullptr;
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

    const XgRectF bar = tabBarRect(state, bounds);
    if (bar.size.width <= 0.0f || bar.size.height <= 0.0f) {
        return XG_OK;
    }

    const XgStyleColor background = defaultColor(XG_WIDGET_KIND_TABS,
                                                 XG_STYLE_PROP_BACKGROUND_COLOR,
                                                 XgStyleColor{0.16f, 0.17f, 0.20f, 1.0f});
    const XgStyleColor border = defaultColor(XG_WIDGET_KIND_TABS, XG_STYLE_PROP_BORDER,
                                             XgStyleColor{0.35f, 0.37f, 0.42f, 1.0f});
    const XgStyleColor accent = defaultColor(XG_WIDGET_KIND_TABS, XG_STYLE_PROP_COLOR,
                                             XgStyleColor{0.20f, 0.45f, 0.80f, 1.0f});

    const XgBrush* bgBrush = nullptr;
    st = brushFor(&state->brushes, 0, background, &bgBrush);
    if (st != XG_OK) {
        return st;
    }
    st = emitFillRect(ctx, bar, bgBrush);
    if (st != XG_OK) {
        return st;
    }

    /* 当前页签：强调色实底（"哪一页开着"的唯一视觉锚点） */
    if (state->current >= 0 && state->current < static_cast<int32_t>(state->tabs.size())) {
        const XgRectF current = tabRect(state, state->current, bounds);
        if (current.size.width > 0.0f && current.size.height > 0.0f) {
            const XgBrush* accentBrush = nullptr;
            st = brushFor(&state->brushes, 2, accent, &accentBrush);
            if (st != XG_OK) {
                return st;
            }
            st = emitFillRect(ctx, current, accentBrush);
            if (st != XG_OK) {
                return st;
            }
        }
    }

    /* 分隔线：页签栏朝向页面区域的那条边 */
    const XgBrush* borderBrush = nullptr;
    st = brushFor(&state->brushes, 1, border, &borderBrush);
    if (st != XG_OK) {
        return st;
    }
    XgRectF separator = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    switch (state->placement) {
        case XG_TAB_PLACEMENT_TOP:
            separator = XgRectF_Make(0.0f, bar.size.height - 1.0f, bar.size.width, 1.0f);
            break;
        case XG_TAB_PLACEMENT_BOTTOM:
            separator = XgRectF_Make(0.0f, bar.origin.y, bar.size.width, 1.0f);
            break;
        case XG_TAB_PLACEMENT_LEFT:
            separator = XgRectF_Make(bar.size.width - 1.0f, 0.0f, 1.0f, bar.size.height);
            break;
        case XG_TAB_PLACEMENT_RIGHT:
            separator = XgRectF_Make(bar.origin.x, 0.0f, 1.0f, bar.size.height);
            break;
    }
    if (separator.size.width > 0.0f && separator.size.height > 0.0f) {
        return emitFillRect(ctx, separator, borderBrush);
    }
    return XG_OK;
}

XgStatus XgITabs_Measure(XgWidget w, float availWidth, float availHeight, XgMeasureMode mode,
                          XgMeasureResult* out, void* user) {
    (void)availWidth;
    (void)availHeight;
    (void)user;
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TabsState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    const float thickness = barThickness(state);
    float along = 0.0f;
    for (int32_t i = 0; i < static_cast<int32_t>(state->tabs.size()); ++i) {
        along += tabExtent(state, i);
    }
    if (mode == XG_MEASURE_MINIMUM) {
        along = 0.0f;  /* 最小尺寸：页签可被裁剪 */
    }
    if (isVertical(state)) {
        out->width = thickness;
        out->height = along;
    } else {
        out->width = along;
        out->height = thickness;
    }
    out->baseline = -1.0f;
    return XG_OK;
}

XgStatus XgITabs_AskRole(XgWidget w, XgA11yRole* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTabs(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    *out = XG_A11Y_ROLE_TAB_LIST;  /* ≡ XG_ROLE_TABS_DEFAULT（该宏曾缺失，现已补齐） */
    return XG_OK;
}

XgStatus XgITabs_ResetRegistry(void) {
    TabsRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    for (auto& kv : reg.states) {
        XgArena_Destroy(kv.second->brushes.arena);
        kv.second->~TabsState();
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
TabsRegistry::~TabsRegistry() {
    /* 状态是**裸指针**（XgMem 分配）⇒ 必须逐个析构 + 释放；
     * 其画刷 Arena 是裸指针，不会随状态析构而释放 ⇒ 也要显式销毁。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second->brushes.arena);
        kv.second->~TabsState();
        XgMem_Free(kv.second);
    }
    states.clear();
}
