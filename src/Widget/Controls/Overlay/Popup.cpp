/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Popup.cpp
 *  模块:   widget（L7 控件与样式） / popup（弹出层：内容、位置、模态与自动关闭）
 *  职责:   弹出层控件的内容承载、放置策略、模态可见性与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **模态与自动关闭是两件事**（冻结头说明）：模态决定"弹出期间谁能被交互"
 *      （**输入路由**语义），自动关闭决定"什么时候自己收起"（**生命周期**语义）。
 *      本实现把二者拆开：模态只落在"可见 + MODAL 标志"这一组合上，由
 *      `XgIPopup_AskBlocking()` 供输入层查询；自动关闭落在标志位上，由宿主在
 *      输入层收到"点到外部"事件时调用 `XgPopup_Hide()`。
 *      **位置用"放置策略 + 坐标"表达**：策略由本实现解释（POINTER / ABSOLUTE /
 *      RELATIVE / CENTER），坐标只在需要时给出——宿主不必自己算"控件下方"，
 *      控件移动时弹出层也会跟着重算。
 *
 *      **内容至多一个控件，且被弹出层收编**：内容控件被**改挂**到弹出层下
 *      （`XgWidget_SetParent`），这样它才会随弹出层一起绘制与命中；所有权仍属
 *      调用方——弹出层**不销毁**它，清空内容时只是把它摘回游离状态。
 *
 *      **画刷随控件存活**：`XgPaintCmdFillRect.brush` 是 borrowed 指针，须在
 *      命令流生命周期内有效，故画刷建在**控件自有 Arena**里；样式色变化时
 *      另建一把，旧画刷留在 Arena 中随控件整体释放（arena 语义的正确用法）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、render/paintcmd、render/paintsink、
 *          layout/layout、widget/a11y、widget/interaction、widget/popup,
 *          widget/style、widget/widget、widget/internal/interactionstate、
 *          widget/internal/popupimpl
 *  导出:   XgPopup_SetContent、XgPopup_AskContent、XgPopup_Show、XgPopup_Hide、
 *          XgPopup_AskVisible、XgPopup_SetFlags、XgPopup_AskFlags、XgPopup_MoveTo、
 *          XgPopup_AskPosition、XgIPopup_DefaultPaint、XgIPopup_Measure、
 *          XgIPopup_AskBlocking、XgIPopup_AskRole、XgIPopup_ResetRegistry
 *  不变量: 同一时刻至多一个**模态**弹出层可见；弹出层内容至多一个控件；
 *          位置坐标以宿主控件局部坐标表达；可见性与 XG_STATE_FOCUSED 同步
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 弹出层控件真实实现）
 *      2026-10-22  rev2  **背景改用本地盒**（(0,0,w,h)）：控件按**自己的局部
 *                      原点**作画是 L7 的绘制契约（bounds 的原点属于**父坐标系**
 *                      ）⇒ 此前把整块 bounds 当背景矩形，在引擎把控件平移到树
 *                      空间后会被**再叠一次**父偏移（双偏移，09 篇 §3.1.1）。
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev4  失败契约（E0 通则）：`XgIPopup_Measure` 的零尺寸写改落
 *                      **局部副本** —— 内容度量失败时出参保持调用方原值（此前已写
 *                      过的零尺寸留在出参上 ⇒ 调用方把"失败"读成"尺寸为零"）。
 *============================================================================*/
#include "Widget/Internal/Controls/Overlay/PopupImpl.h"

#include <string.h>

#include <cmath>
#include <mutex>
#include <new>
#include <type_traits>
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
#include "XGUI/Widget/Popup.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/InteractionState.h"
#include "Widget/Internal/WidgetCore.h"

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

/// 允许的标志位集合（未定义位一律拒绝，避免"打错位还生效"的静默降级）。
constexpr uint32_t kKnownFlags = XG_POPUP_FLAG_MODAL | XG_POPUP_FLAG_AUTO_CLOSE
                                 | XG_POPUP_FLAG_NO_GRAVITY;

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

/// 弹出层控件状态（每个控件一份；由其亲和线程独占访问）。
struct PopupState {
    XgWidget          widget = XG_HANDLE_NULL;   ///< 控件句柄
    XgWidget          content = XG_HANDLE_NULL;  ///< 内容控件句柄
    XgPopupPlacement  placement = XG_POPUP_PLACEMENT_POINTER; ///< 放置策略
    uint32_t          flags = 0u;                ///< 弹出层标志位
    float             x = 0.0f;                  ///< 坐标 X（宿主局部坐标）
    float             y = 0.0f;                  ///< 坐标 Y（宿主局部坐标）
    bool              visible = false;           ///< 是否可见
    BrushSet          brushes;                   ///< 绘制用画刷
};

/// 弹出层注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
struct PopupRegistry {
    ~PopupRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex                                mutex;         ///< 保护 states
    std::unordered_map<XgHandle, PopupState*> states;        ///< 控件句柄 → 状态
    std::vector<XgWidget>                     visibleList;  ///< 当前可见的弹出层
};

PopupRegistry& registry() {
    static PopupRegistry reg;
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
XgStatus checkPopup(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_POPUP) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupPopup(XgWidget w, PopupState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkPopup(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    PopupRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理：控件销毁后其状态无人引用）。
void purgeStaleLocked(PopupRegistry& reg) {
    if (reg.states.size() <= kPurgeThreshold) {
        return;
    }
    for (auto it = reg.states.begin(); it != reg.states.end(); ) {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        if (XgWidget_AskState(it->first, &state) == XG_STALE_HANDLE) {
            XgArena_Destroy(it->second->brushes.arena);
            it->second->~PopupState();
            XgMem_Free(it->second);
            it = reg.states.erase(it);
        } else {
            ++it;
        }
    }
}

/// 注册控件的可访问影子（幂等；应用已显式指定角色时不覆盖）。
void ensureSemantics(XgWidget w) {
    XgStatus st = XgA11y_Register(w, XG_ROLE_POPUP_DEFAULT);
    (void)st;  /* 角色被占用（XG_A11Y_ROLE_LOCKED）或平台映射缺失时不覆盖 */
}

/// 取（必要时创建）控件状态。
///
/// @param[in]  w      控件句柄。
/// @param[out] out    控件状态（失败时不写）。
/// @param[out] created 是否本次新建（可为 NULL）。
XgStatus acquirePopup(XgWidget w, PopupState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkPopup(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    PopupRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        void* raw = nullptr;
        XgStatus allocSt = XgMem_Alloc(sizeof(PopupState), &raw);
        if (allocSt != XG_OK) {
            return allocSt;
        }
        PopupState* state = new (raw) PopupState();  /* placement new：构造容器成员 */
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
XgStatus acquireWithSemantics(XgWidget w, PopupState** out) {
    bool created = false;
    XgStatus st = acquirePopup(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/// 把内容控件改挂到弹出层下（弹出层收编内容，但**不销毁**它）。
///
/// @param[in] popup   弹出层控件句柄。
/// @param[in] content 内容控件句柄（XG_HANDLE_NULL 表示清空）。
/// @return XG_OK 成功。
XgStatus attachContent(XgWidget popup, XgWidget content) {
    if (content == XG_HANDLE_NULL) {
        return XG_OK;
    }
    XgWidget parent = XG_HANDLE_NULL;
    XgStatus st = XgWidget_AskParent(content, &parent);
    if (st != XG_OK) {
        return st;
    }
    if (parent != XG_HANDLE_NULL && parent != popup) {
        return XG_WIDGET_REPARENTED;  /* 内容已属于其它父节点 */
    }
    if (parent == popup) {
        return XG_OK;  /* 已是本弹出层的内容 */
    }
    return XgWidget_SetParent(content, popup);
}

/// 把内容控件摘回游离状态（清空内容时调用；不销毁它）。
void detachContent(XgWidget content) {
    if (content == XG_HANDLE_NULL) {
        return;
    }
    XgWidget parent = XG_HANDLE_NULL;
    if (XgWidget_AskParent(content, &parent) == XG_OK && parent != XG_HANDLE_NULL) {
        (void)XgWidget_SetParent(content, XG_HANDLE_NULL);
    }
}

}  // namespace

extern "C" {

/* ── 冻结的九个公开导出 ───────────────────────────────────────────────── */

XgStatus XgPopup_SetContent(XgPopup popup, XgWidget content) {
    if (content != XG_HANDLE_NULL) {
        XgWidgetKind kind = XG_WIDGET_KIND_NONE;
        XgStatus st = XgWidget_AskKind(content, &kind);
        if (st == XG_WRONG_PARTITION) {
            return XG_BAD_PARAM;  /* 不是控件句柄 */
        }
        if (st != XG_OK) {
            return st;
        }
    }
    PopupState* state = nullptr;
    XgStatus st = acquireWithSemantics(popup, &state);
    if (st != XG_OK) {
        return st;
    }
    st = attachContent(popup, content);
    if (st != XG_OK) {
        return st;
    }
    if (state->content != XG_HANDLE_NULL && state->content != content) {
        detachContent(state->content);
    }
    state->content = content;
    (void)XgWidget_QueueRelayout(popup);
    (void)XgWidget_QueueRepaint(popup);
    return XG_OK;
}

XgStatus XgPopup_AskContent(XgPopup popup, XgWidget* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    PopupState* state = nullptr;
    XgStatus st = lookupPopup(popup, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->content : XG_HANDLE_NULL;
    return XG_OK;
}

XgStatus XgPopup_Show(XgPopup popup, const XgPopupOpts* spec) {
    if (spec != nullptr && spec->structSize != static_cast<int32_t>(sizeof(XgPopupOpts))) {
        return XG_BAD_PARAM;  /* 版本化选项结构：尺寸不符即拒收 */
    }
    if (spec != nullptr && (spec->flags & ~kKnownFlags) != 0u) {
        return XG_BAD_PARAM;  /* 含未定义标志位 */
    }
    /* ⚠ **按位**读出放置策略再**比数值**（全程不做"枚举左值转换"）：
     *   `placement` 是**枚举结构体成员** ⇒ 它的每一次 load 都会被 UBSan 的
     *   enum 检查插桩（"load of value N, which is not a valid value for type"）。
     *   而本函数必须能**拒收越界取值**（公共面是纯 C ABI ⇒ C 侧可传任意整数）
     *   ⇒ 越界值恰恰是本函数的**输入** ⇒ 不能把它当枚举读。
     *   故按位拷进该枚举的**底层类型**再比数值：零 ABI、不加编译属性、
     *   引擎其余代码仍受 UBSan 全量保护。 */
    XgPopupPlacement placement = XG_POPUP_PLACEMENT_POINTER;
    if (spec != nullptr) {
        using PlacementRaw = std::underlying_type_t<XgPopupPlacement>;
        PlacementRaw raw = static_cast<PlacementRaw>(0);
        memcpy(&raw, &spec->placement, sizeof(raw));
        if (raw != static_cast<PlacementRaw>(XG_POPUP_PLACEMENT_POINTER)
            && raw != static_cast<PlacementRaw>(XG_POPUP_PLACEMENT_ABSOLUTE)
            && raw != static_cast<PlacementRaw>(XG_POPUP_PLACEMENT_RELATIVE)
            && raw != static_cast<PlacementRaw>(XG_POPUP_PLACEMENT_CENTER)) {
            return XG_BAD_PARAM;  /* 越界的放置策略 */
        }
        placement = static_cast<XgPopupPlacement>(raw);
    }
    PopupState* state = nullptr;
    XgStatus st = acquireWithSemantics(popup, &state);
    if (st != XG_OK) {
        return st;
    }
    if (spec != nullptr && spec->content != XG_HANDLE_NULL) {
        st = attachContent(popup, spec->content);
        if (st != XG_OK) {
            return st;
        }
        if (state->content != XG_HANDLE_NULL && state->content != spec->content) {
            detachContent(state->content);
        }
        state->content = spec->content;
    }
    PopupRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        /* 已有模态弹出层可见 ⇒ 拒绝（模态独占输入） */
        for (XgWidget other : reg.visibleList) {
            if (other == popup) {
                continue;
            }
            auto it = reg.states.find(other);
            if (it == reg.states.end()) {
                continue;
            }
            if ((it->second->flags & XG_POPUP_FLAG_MODAL) != 0u) {
                return XG_IN_USE;
            }
        }
        if (spec != nullptr) {
            state->placement = placement;
            state->flags = spec->flags;
            state->x = spec->x;
            state->y = spec->y;
        }
        state->visible = true;
        bool listed = false;
        for (XgWidget other : reg.visibleList) {
            if (other == popup) {
                listed = true;
                break;
            }
        }
        if (!listed) {
            reg.visibleList.push_back(popup);
        }
        (void)xgui::widget::InteractionFocusIn(popup, false);
    }
    (void)XgWidget_QueueRelayout(popup);
    (void)XgWidget_QueueRepaint(popup);
    return XG_OK;
}

XgStatus XgPopup_Hide(XgPopup popup) {
    PopupState* state = nullptr;
    XgStatus st = acquireWithSemantics(popup, &state);
    if (st != XG_OK) {
        return st;
    }
    PopupRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        if (!state->visible) {
            return XG_OK;  /* 幂等：未可见时返回 XG_OK */
        }
        state->visible = false;
        for (size_t i = 0; i < reg.visibleList.size(); ++i) {
            if (reg.visibleList[i] == popup) {
                reg.visibleList.erase(reg.visibleList.begin() + static_cast<long>(i));
                break;
            }
        }
        (void)xgui::widget::InteractionFocusOut(popup);
    }
    (void)XgWidget_QueueRepaint(popup);
    return XG_OK;
}

XgStatus XgPopup_AskVisible(XgPopup popup, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    PopupState* state = nullptr;
    XgStatus st = lookupPopup(popup, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) && state->visible;
    return XG_OK;
}

XgStatus XgPopup_SetFlags(XgPopup popup, uint32_t flags) {
    if ((flags & ~kKnownFlags) != 0u) {
        return XG_BAD_PARAM;  /* 含未定义标志位 */
    }
    PopupState* state = nullptr;
    XgStatus st = acquireWithSemantics(popup, &state);
    if (st != XG_OK) {
        return st;
    }
    state->flags = flags;
    (void)XgWidget_QueueRepaint(popup);
    return XG_OK;
}

XgStatus XgPopup_AskFlags(XgPopup popup, uint32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    PopupState* state = nullptr;
    XgStatus st = lookupPopup(popup, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->flags : 0u;
    return XG_OK;
}

XgStatus XgPopup_MoveTo(XgPopup popup, float x, float y) {
    PopupState* state = nullptr;
    XgStatus st = acquireWithSemantics(popup, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state->placement != XG_POPUP_PLACEMENT_ABSOLUTE
        && state->placement != XG_POPUP_PLACEMENT_RELATIVE) {
        return XG_OK;  /* 仅对 ABSOLUTE / RELATIVE 有效；其余策略忽略 */
    }
    state->x = x;
    state->y = y;
    (void)XgWidget_QueueRelayout(popup);
    (void)XgWidget_QueueRepaint(popup);
    return XG_OK;
}

XgStatus XgPopup_AskPosition(XgPopup popup, float* outX, float* outY) {
    PopupState* state = nullptr;
    XgStatus st = lookupPopup(popup, &state);
    if (st != XG_OK) {
        return st;
    }
    if (outX != nullptr) {
        *outX = (state != nullptr) ? state->x : 0.0f;
    }
    if (outY != nullptr) {
        *outY = (state != nullptr) ? state->y : 0.0f;
    }
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIPopup_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    PopupState* state = nullptr;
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

    const XgStyleColor background = defaultColor(XG_WIDGET_KIND_POPUP,
                                                 XG_STYLE_PROP_BACKGROUND_COLOR,
                                                 XgStyleColor{0.20f, 0.20f, 0.22f, 1.0f});
    const XgStyleColor border = defaultColor(XG_WIDGET_KIND_POPUP, XG_STYLE_PROP_BORDER,
                                             XgStyleColor{0.40f, 0.42f, 0.48f, 1.0f});
    const XgStyleColor shadow = defaultColor(XG_WIDGET_KIND_POPUP, XG_STYLE_PROP_OPACITY,
                                             XgStyleColor{0.0f, 0.0f, 0.0f, 0.35f});

    /* ① 阴影：向右下偏移的半透明块 */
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

    /* ③ 边框：上下左右四条 1 逻辑像素的带 */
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

XgStatus XgIPopup_Measure(XgWidget w, float availWidth, float availHeight, XgMeasureMode mode,
                          XgMeasureResult* out, void* user) {
    (void)mode;
    (void)user;
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    PopupState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    /* ⚠ **失败路径不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则；内部头
     *   `PopupImpl.h` 的 `@param[out] out 度量结果（失败时不写）`）：
     *   内容度量失败时**不得**留下已写过的零尺寸（那会让调用方把"失败"读成
     *   "弹出层尺寸为零"）⇒ 度量结果先落**局部副本**，成功后再整体拷贝给调用方
     *   （失败 ⇒ 出参逐字节保持调用方的原值）。 */
    XgMeasureResult result = {};   /* 全字段零初始化（将来加字段也不会漏初始化） */
    result.baseline = -1.0f;        /* 无基线；宽度/高度由零初始化给出 */
    if (state != nullptr && state->content != XG_HANDLE_NULL) {
        st = XgWidgetCore_Measure(state->content, availWidth, availHeight,
                                  XG_MEASURE_PREFERRED, &result);
        if (st != XG_OK) {
            return st;
        }
    }
    *out = result;
    return XG_OK;
}

XgStatus XgIPopup_AskBlocking(XgWidget w, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    PopupState* state = nullptr;
    XgStatus st = lookupPopup(w, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) && state->visible
           && (state->flags & XG_POPUP_FLAG_MODAL) != 0u;
    return XG_OK;
}

XgStatus XgIPopup_AskRole(XgWidget w, XgA11yRole* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkPopup(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    *out = XG_ROLE_POPUP_DEFAULT;
    return XG_OK;
}

XgStatus XgIPopup_ResetRegistry(void) {
    PopupRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    for (auto& kv : reg.states) {
        XgArena_Destroy(kv.second->brushes.arena);
        kv.second->~PopupState();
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
PopupRegistry::~PopupRegistry() {
    /* 状态是**裸指针**（XgMem 分配）⇒ 必须逐个析构 + 释放；
     * 其画刷 Arena 是裸指针，不会随状态析构而释放 ⇒ 也要显式销毁。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second->brushes.arena);
        kv.second->~PopupState();
        XgMem_Free(kv.second);
    }
    states.clear();
}
