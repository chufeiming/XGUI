/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Tooltip.cpp
 *  模块:   widget（L7 控件与样式） / tooltip（工具提示：内容、延迟、锚点与时长）
 *  职责:   工具提示控件的内容、延迟与时长、锚点定位、可见性与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **延迟与时长是两种不同的"时间"**（冻结头说明）：延迟 = "悬停多久才出现"，
 *      时长 = "出现后停留多久自动消失"。二者分开存：时长为 0 表示**不自动消失**
 *      （常驻提示），延迟为 0 表示**立即显示**（快速闪过）。
 *      **锚点是"控件 + 偏移"，不是绝对坐标**（冻结头说明）：提示跟随被悬停的
 *      控件，控件移动时提示必须跟着移动。本实现存锚点句柄与偏移量，绝不存
 *      绝对坐标——绝对坐标正是"提示飘在旧位置"的经典成因。
 *
 *      **同一时刻至多一个提示可见**：显示一个提示会先收起其它可见提示（提示是
 *      "当前悬停项"的从属显示，多个同时可见没有语义）。实现上由进程级可见提示
 *      表保证。
 *      **提示不接收输入**：不注册命中回调、不申请焦点。可见性映射到
 *      `XG_STATE_SELECTED`（"这是当前唯一可见的提示"），供样式与 a11y 状态映射
 *      使用——但提示**不映射**为焦点态（它不该被 AT 播报成可聚焦控件）。
 *
 *      **画刷随控件存活**：`XgPaintCmdFillRect.brush` 是 borrowed 指针，须在
 *      命令流生命周期内有效，故画刷建在**控件自有 Arena**里；样式色变化时
 *      另建一把，旧画刷留在 Arena 中随控件整体释放（arena 语义的正确用法）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、render/paintcmd、render/paintsink、
 *          layout/layout、widget/a11y、widget/interaction、widget/style,
 *          widget/tooltip、widget/widget、widget/internal/interactionstate、
 *          widget/internal/tooltipimpl
 *  导出:   XgTooltip_SetContent、XgTooltip_AskContent、XgTooltip_SetDelay、
 *          XgTooltip_AskDelay、XgTooltip_SetDuration、XgTooltip_AskDuration、
 *          XgTooltip_SetPlacement、XgTooltip_AskPlacement、XgTooltip_ShowAt、
 *          XgTooltip_Hide、XgTooltip_AskVisible、XgITooltip_DefaultPaint、
 *          XgITooltip_Measure、XgITooltip_AskRole、XgITooltip_ResetRegistry
 *  不变量: 延迟与时长均 >= 0；时长为 0 表示不自动消失；同一时刻至多一个工具
 *          提示可见；可见性与 XG_STATE_SELECTED 同步
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 工具提示控件真实实现）
 *      2026-10-22  rev2  **背景改用本地盒**（(0,0,w,h)）：控件按**自己的局部
 *                      原点**作画是 L7 的绘制契约（bounds 的原点属于**父坐标系**
 *                      ）⇒ 此前把整块 bounds 当背景矩形，在引擎把控件平移到树
 *                      空间后会被**再叠一次**父偏移（双偏移，09 篇 §3.1.1）。
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev4  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *============================================================================*/
#include "Widget/Internal/Controls/Overlay/TooltipImpl.h"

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
#include "XGUI/Widget/Tooltip.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/InteractionState.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（背景/边框/阴影）。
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

/// 提示内边距（逻辑像素）。
constexpr float kTooltipPadding = 4.0f;

/// 提示行高系数（相对字号）。
constexpr float kLineHeightRatio = 1.4f;

/// 阴影偏移（逻辑像素；向右下）。
constexpr float kShadowOffset = 2.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                    ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr, nullptr}; ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                     ///< 画刷对应的颜色
    bool hasColor[kBrushSlotCount] = {false, false, false};       ///< 颜色是否已记录
};

/// 工具提示控件状态（每个控件一份；由其亲和线程独占访问）。
struct TooltipState {
    XgWidget            widget = XG_HANDLE_NULL;      ///< 控件句柄
    std::string         text;                         ///< 提示文本（UTF-8）
    int32_t             delayMs = 500;                ///< 显示延迟（毫秒；0 = 立即）
    int32_t             durationMs = 0;               ///< 停留时长（毫秒；0 = 不自动消失）
    XgTooltipPlacement  placement = XG_TOOLTIP_PLACEMENT_RIGHT; ///< 摆放方位
    bool                visible = false;              ///< 是否可见
    XgWidget            anchor = XG_HANDLE_NULL;      ///< 锚点控件
    float               offsetX = 0.0f;               ///< 相对锚点的偏移 X
    float               offsetY = 0.0f;               ///< 相对锚点的偏移 Y
    BrushSet            brushes;                      ///< 绘制用画刷
};

/// 工具提示注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
struct TooltipRegistry {
    ~TooltipRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex                                  mutex;        ///< 保护 states
    std::unordered_map<XgHandle, TooltipState*>states;       ///< 控件句柄 → 状态
    std::vector<XgWidget>                       visibleList; ///< 当前可见的提示
};

TooltipRegistry& registry() {
    static TooltipRegistry reg;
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
    if (XgStyle_AskDefault(XG_WIDGET_KIND_TOOLTIP, XG_STYLE_PROP_FONT_SIZE, &value) == XG_OK
        && value.type == XG_STYLE_VALUE_NUMBER && value.length > 0.0f) {
        return value.length;
    }
    return kFallbackFontSize;
}

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
///
/// @param[in]  w    控件句柄。
/// @param[out] kind 控件种类（失败时不写）。
/// @return XG_OK 有效；XG_BAD_PARAM 句柄为空/不是控件/种类不符；
///         XG_STALE_HANDLE 悬空；XG_WRONG_THREAD 不属于当前线程。
XgStatus checkTooltip(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_TOOLTIP) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupTooltip(XgWidget w, TooltipState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTooltip(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    TooltipRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理：控件销毁后其状态无人引用）。
void purgeStaleLocked(TooltipRegistry& reg) {
    if (reg.states.size() <= kPurgeThreshold) {
        return;
    }
    for (auto it = reg.states.begin(); it != reg.states.end(); ) {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        if (XgWidget_AskState(it->first, &state) == XG_STALE_HANDLE) {
            XgArena_Destroy(it->second->brushes.arena);
            it->second->~TooltipState();
            XgMem_Free(it->second);
            it = reg.states.erase(it);
        } else {
            ++it;
        }
    }
}

/// 注册控件的可访问影子（幂等；应用已显式指定角色时不覆盖）。
void ensureSemantics(XgWidget w) {
    XgStatus st = XgA11y_Register(w, XG_ROLE_TOOLTIP_DEFAULT);
    (void)st;  /* 角色被占用（XG_A11Y_ROLE_LOCKED）或平台映射缺失时不覆盖 */
}

/// 取（必要时创建）控件状态。
///
/// @param[in]  w      控件句柄。
/// @param[out] out    控件状态（失败时不写）。
/// @param[out] created 是否本次新建（可为 NULL）。
XgStatus acquireTooltip(XgWidget w, TooltipState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTooltip(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    TooltipRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        void* raw = nullptr;
        XgStatus allocSt = XgMem_Alloc(sizeof(TooltipState), &raw);
        if (allocSt != XG_OK) {
            return allocSt;
        }
        TooltipState* state = new (raw) TooltipState();  /* placement new：构造容器成员 */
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
XgStatus acquireWithSemantics(XgWidget w, TooltipState** out) {
    bool created = false;
    XgStatus st = acquireTooltip(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

}  // namespace

extern "C" {

/* ── 冻结的十一个公开导出 ─────────────────────────────────────────────── */

XgStatus XgTooltip_SetContent(XgTooltip tooltip, const char* text) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    TooltipState* state = nullptr;
    XgStatus st = acquireWithSemantics(tooltip, &state);
    if (st != XG_OK) {
        return st;
    }
    state->text = text;
    (void)XgWidget_QueueRelayout(tooltip);  /* 文本变 ⇒ 提示尺寸变 ⇒ 重排 */
    (void)XgWidget_QueueRepaint(tooltip);
    return XG_OK;
}

XgStatus XgTooltip_AskContent(XgTooltip tooltip, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TooltipState* state = nullptr;
    XgStatus st = lookupTooltip(tooltip, &state);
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
    *out = state->text.c_str();  /* borrowed：随控件状态存活，调用方禁止释放 */
    if (len != nullptr) {
        *len = static_cast<int32_t>(state->text.size());
    }
    return XG_OK;
}

XgStatus XgTooltip_SetDelay(XgTooltip tooltip, int32_t delayMs) {
    if (delayMs < 0) {
        return XG_BAD_PARAM;
    }
    TooltipState* state = nullptr;
    XgStatus st = acquireWithSemantics(tooltip, &state);
    if (st != XG_OK) {
        return st;
    }
    state->delayMs = delayMs;
    return XG_OK;
}

XgStatus XgTooltip_AskDelay(XgTooltip tooltip, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TooltipState* state = nullptr;
    XgStatus st = lookupTooltip(tooltip, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->delayMs : 500;
    return XG_OK;
}

XgStatus XgTooltip_SetDuration(XgTooltip tooltip, int32_t durationMs) {
    if (durationMs < 0) {
        return XG_BAD_PARAM;
    }
    TooltipState* state = nullptr;
    XgStatus st = acquireWithSemantics(tooltip, &state);
    if (st != XG_OK) {
        return st;
    }
    state->durationMs = durationMs;
    return XG_OK;
}

XgStatus XgTooltip_AskDuration(XgTooltip tooltip, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TooltipState* state = nullptr;
    XgStatus st = lookupTooltip(tooltip, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->durationMs : 0;
    return XG_OK;
}

XgStatus XgTooltip_SetPlacement(XgTooltip tooltip, XgTooltipPlacement placement) {
    if (placement != XG_TOOLTIP_PLACEMENT_RIGHT && placement != XG_TOOLTIP_PLACEMENT_LEFT
        && placement != XG_TOOLTIP_PLACEMENT_ABOVE && placement != XG_TOOLTIP_PLACEMENT_BELOW) {
        return XG_BAD_PARAM;
    }
    TooltipState* state = nullptr;
    XgStatus st = acquireWithSemantics(tooltip, &state);
    if (st != XG_OK) {
        return st;
    }
    state->placement = placement;
    (void)XgWidget_QueueRelayout(tooltip);
    (void)XgWidget_QueueRepaint(tooltip);
    return XG_OK;
}

XgStatus XgTooltip_AskPlacement(XgTooltip tooltip, XgTooltipPlacement* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TooltipState* state = nullptr;
    XgStatus st = lookupTooltip(tooltip, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->placement : XG_TOOLTIP_PLACEMENT_RIGHT;
    return XG_OK;
}

XgStatus XgTooltip_ShowAt(XgTooltip tooltip, XgWidget anchor, float x, float y) {
    if (anchor == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = XgWidget_AskKind(anchor, &kind);
    if (st == XG_WRONG_PARTITION) {
        return XG_BAD_PARAM;  /* 不是控件句柄 */
    }
    if (st != XG_OK) {
        return st;
    }
    TooltipState* state = nullptr;
    st = acquireWithSemantics(tooltip, &state);
    if (st != XG_OK) {
        return st;
    }
    TooltipRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        /* 同一时刻至多一个提示可见 ⇒ 先收起其它可见提示 */
        for (XgWidget other : reg.visibleList) {
            if (other == tooltip) {
                continue;
            }
            auto it = reg.states.find(other);
            if (it == reg.states.end()) {
                continue;
            }
            it->second->visible = false;
            (void)xgui::widget::InteractionSetSelected(other, false);
        }
        state->visible = true;
        state->anchor = anchor;
        state->offsetX = x;
        state->offsetY = y;
        bool listed = false;
        for (XgWidget other : reg.visibleList) {
            if (other == tooltip) {
                listed = true;
                break;
            }
        }
        if (!listed) {
            reg.visibleList.push_back(tooltip);
        }
        (void)xgui::widget::InteractionSetSelected(tooltip, true);
    }
    (void)XgWidget_QueueRelayout(tooltip);
    (void)XgWidget_QueueRepaint(tooltip);
    return XG_OK;
}

XgStatus XgTooltip_Hide(XgTooltip tooltip) {
    TooltipState* state = nullptr;
    XgStatus st = acquireWithSemantics(tooltip, &state);
    if (st != XG_OK) {
        return st;
    }
    TooltipRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        if (!state->visible) {
            return XG_OK;  /* 幂等：未显示时返回 XG_OK */
        }
        state->visible = false;
        state->anchor = XG_HANDLE_NULL;
        for (size_t i = 0; i < reg.visibleList.size(); ++i) {
            if (reg.visibleList[i] == tooltip) {
                reg.visibleList.erase(reg.visibleList.begin() + static_cast<long>(i));
                break;
            }
        }
        (void)xgui::widget::InteractionSetSelected(tooltip, false);
    }
    (void)XgWidget_QueueRepaint(tooltip);
    return XG_OK;
}

XgStatus XgTooltip_AskVisible(XgTooltip tooltip, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TooltipState* state = nullptr;
    XgStatus st = lookupTooltip(tooltip, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) && state->visible;
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgITooltip_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    TooltipState* state = nullptr;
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

    const XgStyleColor background = defaultColor(XG_WIDGET_KIND_TOOLTIP,
                                                 XG_STYLE_PROP_BACKGROUND_COLOR,
                                                 XgStyleColor{0.12f, 0.12f, 0.14f, 1.0f});
    const XgStyleColor border = defaultColor(XG_WIDGET_KIND_TOOLTIP, XG_STYLE_PROP_BORDER,
                                             XgStyleColor{0.45f, 0.47f, 0.52f, 1.0f});
    const XgStyleColor shadow = defaultColor(XG_WIDGET_KIND_TOOLTIP, XG_STYLE_PROP_OPACITY,
                                             XgStyleColor{0.0f, 0.0f, 0.0f, 0.35f});

    /* ① 阴影 */
    const XgBrush* shadowBrush = nullptr;
    st = brushFor(&state->brushes, 2, shadow, &shadowBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgRectF shadowRect = XgRectF_Make(kShadowOffset, kShadowOffset, bounds.size.width,
                                            bounds.size.height);
    st = emitFillRect(ctx, shadowRect, shadowBrush);
    if (st != XG_OK) {
        return st;
    }

    /* ② 背景 */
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

    /* ③ 边框 */
    const XgBrush* borderBrush = nullptr;
    st = brushFor(&state->brushes, 1, border, &borderBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgRectF top = XgRectF_Make(0.0f, 0.0f, bounds.size.width, 1.0f);
    const XgRectF bottom = XgRectF_Make(0.0f, bounds.size.height - 1.0f, bounds.size.width, 1.0f);
    const XgRectF left = XgRectF_Make(0.0f, 0.0f, 1.0f, bounds.size.height);
    const XgRectF right = XgRectF_Make(bounds.size.width - 1.0f, 0.0f, 1.0f, bounds.size.height);
    const XgRectF edges[4] = {top, bottom, left, right};
    for (int32_t i = 0; i < 4; ++i) {
        st = emitFillRect(ctx, edges[i], borderBrush);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

XgStatus XgITooltip_Measure(XgWidget w, float availWidth, float availHeight, XgMeasureMode mode,
                            XgMeasureResult* out, void* user) {
    (void)availWidth;
    (void)availHeight;
    (void)mode;
    (void)user;
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TooltipState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    const float fontSize = defaultFontSize();
    const float width = static_cast<float>(codePointCount(state->text.c_str())) * fontSize
                        * kCharAdvanceRatio;
    out->width = width + 2.0f * kTooltipPadding;
    out->height = fontSize * kLineHeightRatio + 2.0f * kTooltipPadding;
    out->baseline = -1.0f;
    return XG_OK;
}

XgStatus XgITooltip_AskRole(XgWidget w, XgA11yRole* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTooltip(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    *out = XG_ROLE_TOOLTIP_DEFAULT;
    return XG_OK;
}

XgStatus XgITooltip_ResetRegistry(void) {
    TooltipRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    for (auto& kv : reg.states) {
        XgArena_Destroy(kv.second->brushes.arena);
        kv.second->~TooltipState();
        XgMem_Free(kv.second);
    }
    reg.states.clear();
    reg.visibleList.clear();
    return XG_OK;
}

}  // extern "C"

/* ── 注册表的兜底清扫（进程退出时） ──────────────────────────────────────
 *
 * ⚠ **不能在这里调用本控件的 ResetRegistry**：那会经 registry() 重新取到
 *   **正在析构**的静态对象 ⇒ 未定义行为。静态析构与清扫必须是同一件事。
 */
TooltipRegistry::~TooltipRegistry() {
    /* 状态是**裸指针**（XgMem 分配）⇒ 必须逐个析构 + 释放；
     * 其画刷 Arena 是裸指针，不会随状态析构而释放 ⇒ 也要显式销毁。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second->brushes.arena);
        kv.second->~TooltipState();
        XgMem_Free(kv.second);
    }
    states.clear();
}
