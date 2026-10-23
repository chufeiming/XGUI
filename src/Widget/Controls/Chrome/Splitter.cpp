/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Splitter.cpp
 *  模块:   widget（L7 控件与样式） / splitter（分割器：分隔条、方向、拖拽与比例）
 *  职责:   分割器控件的面板集合维护、分隔条布局求解、拖拽三段式与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **拖拽是三段式的**（09 篇 §4.2 的状态机纪律，冻结头说明亦复述）：本实现
 *      把"开始—移动—结束"拆成三个冻结导出，移动期间每次都重新求解面板尺寸并
 *      请求重排。这样"用户拖到一半时布局重算把比例重置"这类缺陷在结构上就不可能
 *      ——**比例的权威来源只有一处**：分隔条两侧面板的期望尺寸数组。
 *      **尺寸是"期望值"而非"实际值"**：布局求解器在总空间约束下裁定实际分配。
 *      故 `XgSplitter_AskPaneSizes()` 返回的是**期望尺寸**，而默认绘制里的分隔条
 *      位置用的是**求解后的布局**——两者刻意不同，前者是意图，后者是结果。
 *
 *      **拖拽态只有一个真相**：`XG_STATE_DRAGGING`（走既有状态机入口
 *      `InteractionDragClaim` / `InteractionDragEnd`），默认绘制只读它来决定分隔条
 *      用不用强调色。控件自身不再另存一份"正在拖"的布尔值——那会造出双真相。
 *
 *      **画刷随控件存活**：`XgPaintCmdFillRect.brush` 是 borrowed 指针，须在
 *      命令流生命周期内有效，故画刷建在**控件自有 Arena**里；样式色变化时
 *      另建一把，旧画刷留在 Arena 中随控件整体释放（arena 语义的正确用法）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、render/paintcmd、render/paintsink、
 *          layout/layout、widget/a11y、widget/interaction、widget/style、
 *          widget/splitter、widget/widget、widget/internal/interactionstate、
 *          widget/internal/splitterimpl
 *  导出:   XgSplitter_AddPane、XgSplitter_AskPaneCount、XgSplitter_SetOrientation、
 *          XgSplitter_AskOrientation、XgSplitter_SetPaneSizes、
 *          XgSplitter_AskPaneSizes、XgSplitter_SetHandleWidth、
 *          XgSplitter_AskHandleWidth、XgSplitter_BeginDrag、XgSplitter_DragTo、
 *          XgSplitter_EndDrag、XgSplitter_AskDragging、
 *          XgISplitter_DefaultPaint、XgISplitter_Measure、XgISplitter_AskRole、
 *          XgISplitter_ResetRegistry
 *  不变量: 面板数非负；尺寸数组长度恒等于面板数；拖拽中至多一个分隔条被激活；
 *          同一控件不被本分割器的两个面板占用；期望尺寸均 >= 0
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 分割器控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Widget/Internal/Controls/Chrome/SplitterImpl.h"

#include <string.h>

#include <cmath>
#include <mutex>
#include <new>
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
#include "XGUI/Widget/Splitter.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/InteractionState.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（边框/强调）。
constexpr int32_t kBrushSlotCount = 2;

/// 控件自有 Arena 的配额（字节）。
///
/// ⚠ **不得调小**：Arena 的**首块下限是 64 KiB**（`arenaGrow` 的 1.5 倍增长
/// 从 64 KiB 起步），配额小于它 ⇒ 首块分配直接 `XG_OOM` ⇒ 一把画刷都建不出来。
constexpr size_t kPaintArenaCapacity = 64u * 1024u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 分隔条厚度兜底值（样式层无对应默认属性时；逻辑像素）。
constexpr float kFallbackHandleWidth = 6.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                    ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr};         ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                     ///< 画刷对应的颜色
    bool hasColor[kBrushSlotCount] = {false, false};              ///< 颜色是否已记录
};

/// 单个面板的记录（控件 + 期望尺寸 + 分隔条标志）。
struct PaneRecord {
    XgWidget widget = XG_HANDLE_NULL;  ///< 面板控件句柄
    float    size = 0.0f;              ///< 期望尺寸（逻辑像素；<= 0 = 由布局裁定）
    uint32_t flags = 0u;               ///< 分隔条标志位（XG_SPLITTER_HANDLE_FLAG_*）
};

/// 分割器控件状态（每个控件一份；由其亲和线程独占访问）。
struct SplitterState {
    XgWidget                   widget = XG_HANDLE_NULL;        ///< 控件句柄
    std::vector<PaneRecord>    panes;                         ///< 面板集合（有序）
    XgSplitterOrientation      orientation = XG_SPLITTER_ORIENTATION_HORIZONTAL; ///< 方向
    float                      handleWidth = 0.0f;             ///< 分隔条厚度（0 = 用样式默认）
    bool                       dragging = false;               ///< 是否处于拖拽中
    int32_t                    dragHandle = -1;                ///< 拖拽中的分隔条号
    float                      dragStartPos = 0.0f;            ///< 拖拽起始位置（沿排布轴）
    float                      dragStartPrimary = 0.0f;        ///< 起始时前侧面板尺寸
    float                      dragStartSecondary = 0.0f;      ///< 起始时后侧面板尺寸
    BrushSet                   brushes;                        ///< 绘制用画刷
};

/// 分割器状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
struct SplitterRegistry {
    ~SplitterRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex                                  mutex;  ///< 保护 states
    std::unordered_map<XgHandle, SplitterState*>states; ///< 控件句柄 → 状态
};

SplitterRegistry& registry() {
    static SplitterRegistry reg;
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

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
///
/// @param[in]  w    控件句柄。
/// @param[out] kind 控件种类（失败时不写）。
/// @return XG_OK 有效；XG_BAD_PARAM 句柄为空/不是控件/种类不符；
///         XG_STALE_HANDLE 悬空；XG_WRONG_THREAD 不属于当前线程。
XgStatus checkSplitter(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_SPLITTER) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupSplitter(XgWidget w, SplitterState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkSplitter(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    SplitterRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理：控件销毁后其状态无人引用）。
void purgeStaleLocked(SplitterRegistry& reg) {
    if (reg.states.size() <= kPurgeThreshold) {
        return;
    }
    for (auto it = reg.states.begin(); it != reg.states.end(); ) {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        if (XgWidget_AskState(it->first, &state) == XG_STALE_HANDLE) {
            XgArena_Destroy(it->second->brushes.arena);
            it->second->~SplitterState();
            XgMem_Free(it->second);
            it = reg.states.erase(it);
        } else {
            ++it;
        }
    }
}

/// 注册控件的可访问影子（幂等；应用已显式指定角色时不覆盖）。
void ensureSemantics(XgWidget w) {
    XgStatus st = XgA11y_Register(w, XG_ROLE_SPLITTER_DEFAULT);
    (void)st;  /* 角色被占用（XG_A11Y_ROLE_LOCKED）或平台映射缺失时不覆盖 */
}

/// 取（必要时创建）控件状态。
///
/// @param[in]  w      控件句柄。
/// @param[out] out    控件状态（失败时不写）。
/// @param[out] created 是否本次新建（可为 NULL）。
XgStatus acquireSplitter(XgWidget w, SplitterState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkSplitter(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    SplitterRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        void* raw = nullptr;
        XgStatus allocSt = XgMem_Alloc(sizeof(SplitterState), &raw);
        if (allocSt != XG_OK) {
            return allocSt;
        }
        SplitterState* state = new (raw) SplitterState();  /* placement new：构造容器成员 */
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
XgStatus acquireWithSemantics(XgWidget w, SplitterState** out) {
    bool created = false;
    XgStatus st = acquireSplitter(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/* ── 布局求解 ─────────────────────────────────────────────────────────── */

/// 分隔条的有效厚度（显式值；为 0 时取样式默认）。
float effectiveHandleWidth(const SplitterState* state) {
    if (state != nullptr && state->handleWidth > 0.0f) {
        return state->handleWidth;
    }
    XgStyleValue value;
    if (XgStyle_AskDefault(XG_WIDGET_KIND_SPLITTER, XG_STYLE_PROP_WIDTH, &value) == XG_OK
        && value.type == XG_STYLE_VALUE_LENGTH && value.length > 0.0f) {
        return value.length;
    }
    return kFallbackHandleWidth;
}

/// 沿排布轴的方向（水平排列 ⇒ X 轴，垂直排列 ⇒ Y 轴）。
bool flowIsHorizontal(const SplitterState* state) {
    return state != nullptr && state->orientation == XG_SPLITTER_ORIENTATION_HORIZONTAL;
}

/// 求解面板与分隔条的布局（控件局部坐标）。
///
/// @param[in]  state   控件状态。
/// @param[in]  bounds  控件矩形（局部坐标）。
/// @param[out] panes   面板矩形数组（大小 = 面板数）。
/// @param[out] handles 分隔条矩形数组（大小 = 面板数-1；无面板时为空）。
void solveLayout(const SplitterState* state, const XgRectF& bounds, std::vector<XgRectF>* panes,
                 std::vector<XgRectF>* handles) {
    if (panes == nullptr || handles == nullptr) {
        return;
    }
    panes->clear();
    handles->clear();
    if (state == nullptr) {
        return;
    }
    const int32_t count = static_cast<int32_t>(state->panes.size());
    if (count <= 0) {
        return;
    }
    const bool horizontal = flowIsHorizontal(state);
    const float flowLength = horizontal ? bounds.size.width : bounds.size.height;
    const float crossLength = horizontal ? bounds.size.height : bounds.size.width;
    const float handle = effectiveHandleWidth(state);

    float desiredSum = 0.0f;
    for (const PaneRecord& pane : state->panes) {
        desiredSum += (pane.size > 0.0f) ? pane.size : 0.0f;
    }
    const float handleTotal = static_cast<float>(count - 1) * handle;
    float free = flowLength - handleTotal;
    if (free < 0.0f) {
        free = 0.0f;
    }

    float offset = 0.0f;
    for (int32_t i = 0; i < count; ++i) {
        float extent = 0.0f;
        if (desiredSum > 0.0f) {
            const float wanted = (state->panes[static_cast<size_t>(i)].size > 0.0f)
                                    ? state->panes[static_cast<size_t>(i)].size
                                    : 0.0f;
            extent = free * (wanted / desiredSum);
        } else {
            extent = free / static_cast<float>(count);  /* 无期望值 ⇒ 等分 */
        }
        if (i == count - 1) {
            /* 末面板吃掉余量：避免逐项比例累加的舍入漂移 */
            const float consumed = offset - static_cast<float>(count - 1) * handle;
            extent = free - consumed;
            if (extent < 0.0f) {
                extent = 0.0f;
            }
        }
        XgRectF rect = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
        if (horizontal) {
            rect = XgRectF_Make(offset, 0.0f, extent, crossLength);
        } else {
            rect = XgRectF_Make(0.0f, offset, crossLength, extent);
        }
        panes->push_back(rect);
        offset += extent;
        if (i < count - 1) {
            XgRectF bar = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
            if (horizontal) {
                bar = XgRectF_Make(offset, 0.0f, handle, crossLength);
            } else {
                bar = XgRectF_Make(0.0f, offset, crossLength, handle);
            }
            handles->push_back(bar);
            offset += handle;
        }
    }
}

}  // namespace

extern "C" {

/* ── 冻结的十二个公开导出 ─────────────────────────────────────────────── */

XgStatus XgSplitter_AddPane(XgSplitter splitter, XgWidget widget, float size, int32_t* outIndex) {
    if (outIndex == nullptr) {
        return XG_BAD_PARAM;
    }
    if (widget == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind pageKind = XG_WIDGET_KIND_NONE;
    XgStatus st = XgWidget_AskKind(widget, &pageKind);
    if (st == XG_WRONG_PARTITION) {
        return XG_BAD_PARAM;  /* 不是控件句柄 */
    }
    if (st != XG_OK) {
        return st;
    }
    SplitterState* state = nullptr;
    st = acquireWithSemantics(splitter, &state);
    if (st != XG_OK) {
        return st;
    }
    for (const PaneRecord& pane : state->panes) {
        if (pane.widget == widget) {
            return XG_ALREADY_EXISTS;  /* 同一控件已被本分割器占用 */
        }
    }
    PaneRecord record;
    record.widget = widget;
    record.size = (size > 0.0f) ? size : 0.0f;  /* <= 0 ⇒ 由布局裁定 */
    record.flags = XG_SPLITTER_HANDLE_FLAG_RESIZABLE;
    state->panes.push_back(record);
    *outIndex = static_cast<int32_t>(state->panes.size()) - 1;
    (void)XgWidget_QueueRelayout(splitter);  /* 追加面板 ⇒ 重解分隔条位置 */
    (void)XgWidget_QueueRepaint(splitter);
    return XG_OK;
}

XgStatus XgSplitter_AskPaneCount(XgSplitter splitter, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    SplitterState* state = nullptr;
    XgStatus st = lookupSplitter(splitter, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? static_cast<int32_t>(state->panes.size()) : 0;
    return XG_OK;
}

XgStatus XgSplitter_SetOrientation(XgSplitter splitter, XgSplitterOrientation orientation) {
    if (orientation != XG_SPLITTER_ORIENTATION_HORIZONTAL
        && orientation != XG_SPLITTER_ORIENTATION_VERTICAL) {
        return XG_BAD_PARAM;
    }
    SplitterState* state = nullptr;
    XgStatus st = acquireWithSemantics(splitter, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state->orientation == orientation) {
        return XG_OK;
    }
    /* 切换方向 = 同一组数字改按另一条轴解释（宽度 ↔ 高度），数值本身不变 */
    state->orientation = orientation;
    (void)XgWidget_QueueRelayout(splitter);
    (void)XgWidget_QueueRepaint(splitter);
    return XG_OK;
}

XgStatus XgSplitter_AskOrientation(XgSplitter splitter, XgSplitterOrientation* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    SplitterState* state = nullptr;
    XgStatus st = lookupSplitter(splitter, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->orientation : XG_SPLITTER_ORIENTATION_HORIZONTAL;
    return XG_OK;
}

XgStatus XgSplitter_SetPaneSizes(XgSplitter splitter, const float* sizes, int32_t count) {
    SplitterState* state = nullptr;
    XgStatus st = acquireWithSemantics(splitter, &state);
    if (st != XG_OK) {
        return st;
    }
    const int32_t paneCount = static_cast<int32_t>(state->panes.size());
    if (count != paneCount) {
        return XG_BAD_PARAM;  /* 尺寸数组长度须等于面板数 */
    }
    if (sizes == nullptr) {
        /* 可空 ⇒ 按等分重置（期望值清零，布局求解器自然等分） */
        for (PaneRecord& pane : state->panes) {
            pane.size = 0.0f;
        }
    } else {
        for (int32_t i = 0; i < count; ++i) {
            const float value = sizes[i];
            state->panes[static_cast<size_t>(i)].size = (value > 0.0f) ? value : 0.0f;
        }
    }
    (void)XgWidget_QueueRelayout(splitter);
    (void)XgWidget_QueueRepaint(splitter);
    return XG_OK;
}

XgStatus XgSplitter_AskPaneSizes(XgSplitter splitter, float* buf, int32_t cap, int32_t* count) {
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    SplitterState* state = nullptr;
    XgStatus st = lookupSplitter(splitter, &state);
    if (st != XG_OK) {
        return st;
    }
    const int32_t paneCount = (state != nullptr) ? static_cast<int32_t>(state->panes.size()) : 0;
    *count = paneCount;
    if (buf == nullptr) {
        return XG_OK;  /* 两段式：只取数量 */
    }
    if (cap < paneCount) {
        return XG_OVERFLOW;  /* 容量不足（已写入需求数） */
    }
    for (int32_t i = 0; i < paneCount; ++i) {
        buf[i] = state->panes[static_cast<size_t>(i)].size;
    }
    return XG_OK;
}

XgStatus XgSplitter_SetHandleWidth(XgSplitter splitter, float width) {
    if (!(width >= 0.0f)) {
        return XG_BAD_PARAM;  /* 负厚度与 NaN 均非法 */
    }
    SplitterState* state = nullptr;
    XgStatus st = acquireWithSemantics(splitter, &state);
    if (st != XG_OK) {
        return st;
    }
    state->handleWidth = width;
    (void)XgWidget_QueueRelayout(splitter);
    (void)XgWidget_QueueRepaint(splitter);
    return XG_OK;
}

XgStatus XgSplitter_AskHandleWidth(XgSplitter splitter, float* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    SplitterState* state = nullptr;
    XgStatus st = lookupSplitter(splitter, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = effectiveHandleWidth(state);  /* 有效厚度（显式值；为 0 时取样式默认） */
    return XG_OK;
}

XgStatus XgSplitter_BeginDrag(XgSplitter splitter, int32_t handleIndex, float pos) {
    SplitterState* state = nullptr;
    XgStatus st = acquireWithSemantics(splitter, &state);
    if (st != XG_OK) {
        return st;
    }
    const int32_t paneCount = static_cast<int32_t>(state->panes.size());
    if (handleIndex < 0 || handleIndex > paneCount - 2) {
        return XG_RANGE;  /* 分隔条号 0 .. 面板数-2 */
    }
    if (state->dragging) {
        return XG_WIDGET_BUSY;  /* 已有分隔条处于拖拽中 */
    }
    state->dragging = true;
    state->dragHandle = handleIndex;
    state->dragStartPos = pos;
    state->dragStartPrimary = state->panes[static_cast<size_t>(handleIndex)].size;
    state->dragStartSecondary = state->panes[static_cast<size_t>(handleIndex + 1)].size;
    (void)xgui::widget::InteractionDragClaim(splitter);  /* 置位 XG_STATE_DRAGGING */
    (void)XgWidget_QueueRepaint(splitter);
    return XG_OK;
}

XgStatus XgSplitter_DragTo(XgSplitter splitter, float pos) {
    SplitterState* state = nullptr;
    XgStatus st = acquireWithSemantics(splitter, &state);
    if (st != XG_OK) {
        return st;
    }
    if (!state->dragging) {
        return XG_WIDGET_BUSY;  /* 当前不处于拖拽中（未 BeginDrag） */
    }
    const int32_t handleIndex = state->dragHandle;
    if (handleIndex < 0 || handleIndex + 1 >= static_cast<int32_t>(state->panes.size())) {
        return XG_RANGE;
    }
    float delta = pos - state->dragStartPos;
    if (state->dragStartPrimary + delta < 0.0f) {
        delta = -state->dragStartPrimary;  /* 前侧面板不得为负 */
    }
    if (state->dragStartSecondary - delta < 0.0f) {
        delta = state->dragStartSecondary;  /* 后侧面板不得为负 */
    }
    state->panes[static_cast<size_t>(handleIndex)].size = state->dragStartPrimary + delta;
    state->panes[static_cast<size_t>(handleIndex + 1)].size = state->dragStartSecondary - delta;
    (void)XgWidget_QueueRelayout(splitter);  /* 每次移动都重新求解面板尺寸 */
    (void)XgWidget_QueueRepaint(splitter);
    return XG_OK;
}

XgStatus XgSplitter_EndDrag(XgSplitter splitter) {
    SplitterState* state = nullptr;
    XgStatus st = acquireWithSemantics(splitter, &state);
    if (st != XG_OK) {
        return st;
    }
    if (!state->dragging) {
        return XG_OK;  /* 幂等：未在拖拽中时返回 XG_OK */
    }
    state->dragging = false;
    state->dragHandle = -1;
    (void)xgui::widget::InteractionDragEnd(splitter);  /* 清位 XG_STATE_DRAGGING */
    (void)XgWidget_QueueRepaint(splitter);
    return XG_OK;
}

XgStatus XgSplitter_AskDragging(XgSplitter splitter, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    SplitterState* state = nullptr;
    XgStatus st = lookupSplitter(splitter, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) && state->dragging;
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgISplitter_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    SplitterState* state = nullptr;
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
    std::vector<XgRectF> panes;
    std::vector<XgRectF> handles;
    solveLayout(state, bounds, &panes, &handles);
    if (handles.empty()) {
        return XG_OK;  /* 不足两个面板 ⇒ 没有分隔条 */
    }

    const XgStyleColor border = defaultColor(XG_WIDGET_KIND_SPLITTER, XG_STYLE_PROP_BORDER,
                                             XgStyleColor{0.35f, 0.37f, 0.42f, 1.0f});
    const XgStyleColor accent = defaultColor(XG_WIDGET_KIND_SPLITTER, XG_STYLE_PROP_COLOR,
                                             XgStyleColor{0.20f, 0.45f, 0.80f, 1.0f});
    const XgBrush* borderBrush = nullptr;
    st = brushFor(&state->brushes, 0, border, &borderBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* accentBrush = nullptr;
    st = brushFor(&state->brushes, 1, accent, &accentBrush);
    if (st != XG_OK) {
        return st;
    }

    const uint32_t bits = xgui::widget::InteractionStateBits(w);
    const bool dragging = (bits & XG_STATE_DRAGGING) != 0u;
    for (size_t i = 0; i < handles.size(); ++i) {
        const bool active = dragging && state->dragging
                            && static_cast<int32_t>(i) == state->dragHandle;
        const XgBrush* brush = active ? accentBrush : borderBrush;
        st = emitFillRect(ctx, handles[i], brush);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

XgStatus XgISplitter_Measure(XgWidget w, float availWidth, float availHeight,
                              XgMeasureMode mode, XgMeasureResult* out, void* user) {
    (void)availWidth;
    (void)availHeight;
    (void)user;
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    SplitterState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    const float handle = effectiveHandleWidth(state);
    float along = 0.0f;
    for (const PaneRecord& pane : state->panes) {
        along += (pane.size > 0.0f) ? pane.size : 0.0f;
    }
    const float handleTotal = static_cast<float>(state->panes.size() > 0
                                                    ? state->panes.size() - 1u
                                                    : 0u)
                              * handle;
    if (mode == XG_MEASURE_MINIMUM) {
        along = 0.0f;  /* 最小尺寸：面板可被压缩 */
    }
    if (flowIsHorizontal(state)) {
        out->width = along + handleTotal;
        out->height = handle;
    } else {
        out->width = handle;
        out->height = along + handleTotal;
    }
    out->baseline = -1.0f;
    return XG_OK;
}

XgStatus XgISplitter_AskRole(XgWidget w, XgA11yRole* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkSplitter(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    *out = XG_ROLE_SPLITTER_DEFAULT;
    return XG_OK;
}

XgStatus XgISplitter_ResetRegistry(void) {
    SplitterRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    for (auto& kv : reg.states) {
        XgArena_Destroy(kv.second->brushes.arena);
        kv.second->~SplitterState();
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
SplitterRegistry::~SplitterRegistry() {
    /* 状态是**裸指针**（XgMem 分配）⇒ 必须逐个析构 + 释放；
     * 其画刷 Arena 是裸指针，不会随状态析构而释放 ⇒ 也要显式销毁。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second->brushes.arena);
        kv.second->~SplitterState();
        XgMem_Free(kv.second);
    }
    states.clear();
}
