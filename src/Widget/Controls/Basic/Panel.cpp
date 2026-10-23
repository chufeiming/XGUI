/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Panel.cpp
 *  模块:   widget（L7 控件与样式） / panel（面板：内容区、子项裁剪与默认绘制）
 *  职责:   面板控件的内容区几何、子项裁剪开关、默认绘制与无障碍语义
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **公共面只有三个导出**（冻结头）：内容区矩形 + 裁剪开关的读写。背景、
 *      边框、圆角、内边距**一律走既有样式属性**，本文件不另造外观接口。
 *      **内容区 = 面板矩形 − 样式 PADDING**：PADDING 取自**控件编译后的样式
 *      属性表**（宿主在应用样式表里写的值必须真的生效），属性表取不到时回落到
 *      kind 默认值，再取不到则按 0 处理（内容区 = 面板矩形）。
 *      **裁剪只影响绘制，不改布局几何**：子项的分配矩形不变；"裁到内容区"的
 *      实际落点在核心画子树时的裁剪计算（核心可直读两个公共导出）。
 *
 *      **不接收指针事件是默认行为**：面板不进命中链，鼠标穿透到下层控件。
 *      **默认绘制只画几何**：边框框 + 框内背景（颜色取自样式属性）。圆角不在
 *      本实现内——绘制命令流没有圆角矩形命令。
 *
 *      **样式快照缓存（rev2）**：内容区与外观色都只依赖"面板尺寸"与"控件
 *      编译后的样式属性表"⇒ 是**同一次样式解析**的两个投影 ⇒ 一起缓存。
 *      旧实现每帧每面板走 3 次 `XgStyleSheet_Compile()`（内容区 1 次 + 默认
 *      绘制 2 次）⇒ 开裁剪的面板每帧一次样式编译 + 一次注册表查表；新实现
 *      走**一次批量查表**（`XgI_StyleAskProps`，一次加锁）⇒ **绘制期样式
 *      编译次数 = 0**（确定性计数器可核对）。
 *      **缓存的失效只有两条，且都不可能漏**：
 *        ① **样式变更** ⇒ 样式引擎重编译该绑定的属性表 ⇒ 产物代次 +1 ⇒
 *           代次不匹配 ⇒ 重算。代次**只在产物被替换时** +1（`recompileBinding`
 *           与 `XgI_StyleBindWidget` 是唯二替换点）⇒ 漏不掉。
 *        ② **几何变更** ⇒ 面板尺寸变了 ⇒ 内容区跟着变 ⇒ 宽高不匹配 ⇒ 重算。
 *           （面板**移动**不改内容区——内容区是局部坐标 ⇒ 不必看原点。）
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、draw/brush、draw/color、
 *          draw/rect、render/paintcmd、render/paintsink、widget/a11y,
 *          widget/panel、widget/style、widget/widget、
 *          widget/internal/styleengine、widget/internal/controls/basic/panelimpl
 *  导出:   XgPanel_AskContentRect、XgPanel_SetClipChildren、
 *          XgPanel_AskClipChildren、XgIPanel_DefaultPaint、
 *          XgIPanel_ResetRegistry、XgIPanel_HitTest、XgIPanel_AskCacheStats
 *  不变量: 内容区恒包含于面板矩形内（内边距为正时宽高非负）；裁剪开关只影响
 *          绘制；面板**不接收指针事件**；默认角色恒为 GROUP
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：面板控件真实实现）
 *      2026-10-22  rev2  **面板样式快照缓存**（内容区 + 外观色一次解析）：
 *                      绘制期样式编译次数 3 次/面板/帧 ⇒ **0**（确定性计数器
 *                      可核对）。失效只有两条：样式变更（产物代次 +1）与几何
 *                      变更（面板宽高）⇒ 两者都不可能漏。
 *                      附带修正：可访问角色的登记点原先挂在"状态是不是刚建的"
 *                      上 ⇒ 角色登记变成了**状态创建顺序**的函数 ⇒ 改为
 *                      幂等地每次都登记（`XgA11y_Register` 对已占用角色不覆盖）。
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Widget/Internal/Controls/Basic/PanelImpl.h"

#include "Widget/Internal/StyleEngine.h"

#include <string.h>

#include <atomic>
#include <cmath>
#include <mutex>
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
#include "XGUI/Widget/Panel.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（背景 / 边框）。
constexpr int32_t kBrushSlotCount = 2;

/// 画刷槽位：背景色。
constexpr int32_t kSlotBackground = 0;

/// 画刷槽位：边框色。
constexpr int32_t kSlotBorder = 1;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 边框厚度（逻辑像素）。样式属性 BORDER 只给颜色，未给厚度 ⇒ 取 1 像素。
constexpr float kBorderThickness = 1.0f;

/* ── 面板样式快照缓存 ─────────────────────────────────────────────────── */

/**
 * 面板的**样式快照**（内容区 + 外观色，一次解析）。
 *
 * ⚠ **为什么内容区与外观色要一起缓存**：两者都只依赖"面板尺寸"与"控件编译后
 *   的样式属性表"，是**同一次样式解析**的两个投影 ⇒ 一起缓存 ⇒ 一次解析同时
 *   服务两处消费点（子项裁剪的落点 = 核心的裁剪计算；外观色 = 默认绘制）
 *   ⇒ **绘制期样式编译次数 = 0**（旧路径：每帧每面板 3 次样式编译入口调用）。
 *
 * ⚠ **内容区只依赖"尺寸"不依赖"原点"**：内容区是**控件局部坐标**下的矩形
 *   （原点恒为 (padding, padding)）⇒ 面板**移动**不改内容区 ⇒ 失效判据只看
 *   宽高，不看原点（否则会白失效；反之漏看原点也不会错）。
 */
struct PanelStyleCache {
    XgRectF     contentRect;   ///< 内容区（控件局部坐标）
    float       padding;       ///< 生效的内边距（内容区 = 面板矩形 − 2×padding）
    float       width;         ///< 快照所依据的面板宽
    float       height;        ///< 快照所依据的面板高
    uint64_t    generation;    ///< 快照所依据的样式产物代次
    XgStyleColor background;   ///< 生效的背景色
    bool        hasBackground; ///< 背景色是否有效
    XgStyleColor border;       ///< 生效的边框色
    bool        hasBorder;     ///< 边框色是否有效
    bool        valid;         ///< 快照是否有效
};

/// 面板关心的样式属性下标（与 `kPanelStyleProps` 同序）。
enum PanelStyleProp {
    kPanelPropPadding = 0,    ///< 内边距
    kPanelPropBackground = 1, ///< 背景色
    kPanelPropBorder = 2,     ///< 边框色
    kPanelPropCount = 3       ///< 属性个数
};

/// 面板关心的样式属性标识序列（一次批量取回 ⇒ 一次加锁）。
const XgStylePropId kPanelStyleProps[kPanelPropCount] = {
    XG_STYLE_PROP_PADDING, XG_STYLE_PROP_BACKGROUND_COLOR, XG_STYLE_PROP_BORDER};

/// 样式快照缓存的命中计数（诊断；函数内静态 ⇒ 无文件作用域可变状态）。
std::atomic<int64_t>& cacheHitCounter() {
    static std::atomic<int64_t> counter{0};
    return counter;
}

/// 样式快照缓存的未命中计数（诊断；函数内静态 ⇒ 无文件作用域可变状态）。
std::atomic<int64_t>& cacheMissCounter() {
    static std::atomic<int64_t> counter{0};
    return counter;
}

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                        ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr};             ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                        ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false};                  ///< 颜色是否已记录
};

/// 面板控件状态（每个控件一份；由其亲和线程独占访问）。
struct PanelState {
    XgWidget widget = XG_HANDLE_NULL;  ///< 控件句柄
    bool    clipChildren = false;      ///< 是否裁剪超出的子项（只影响绘制）
    BrushSet brushes;                  ///< 绘制用画刷
    PanelStyleCache style;             ///< 样式快照缓存（内容区 + 外观色）
};

/// 面板状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
struct PanelRegistry {
    ~PanelRegistry();  ///< 进程退出时的兜底清扫（画刷 Arena 必须显式释放）
    std::mutex mutex;                                  ///< 保护 states
    std::unordered_map<XgHandle, PanelState> states;   ///< 控件句柄 → 状态
};

PanelRegistry& registry() {
    static PanelRegistry reg;
    return reg;
}

/* ── 样式与画刷辅助 ───────────────────────────────────────────────────── */

/**
 * @brief 取面板某个样式属性的**生效值**。
 *
 * **语义与旧的逐属性 `resolveStyle` 逐条一致**：
 *   ① 属性在生效属性表里有 ⇒ 用表里的值（**即使类型不符也不回落**）；
 *   ② 表里没有 ⇒ 回落 kind 默认值；kind 默认也没有 ⇒ 该属性**无生效值**。
 *
 * @param[in]  prop    属性标识。
 * @param[in]  present 该属性是否在生效属性表里有值。
 * @param[in]  value   表里的值（`present` 为 true 时有效）。
 * @param[out] out     生效值。
 * @return XG_OK 有生效值；XG_NOT_FOUND 该属性无生效值。
 */
XgStatus effectiveStyleValue(XgStylePropId prop, bool present, const XgStyleValue& value,
                             XgStyleValue* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (present) {
        *out = value;
        return XG_OK;
    }
    return XgStyle_AskDefault(XG_WIDGET_KIND_PANEL, prop, out);
}

/**
 * @brief 取面板的样式快照（内容区 + 外观色）。
 *
 * **失效条件（两条，缺一即错——漏了就会渲染出过期内容区）**：
 *   ① **样式变更**：样式引擎重编译该绑定的属性表 ⇒ 产物代次 +1 ⇒ 代次不匹配
 *      ⇒ 重算。代次**只在产物被替换时 +1**（`recompileBinding` 与
 *      `XgI_StyleBindWidget` 是唯二替换点）⇒ **不可能漏**。
 *   ② **几何变更**：面板尺寸变了 ⇒ 内容区跟着变 ⇒ 宽高不匹配 ⇒ 重算。
 *      （面板**移动**不改内容区——内容区是局部坐标 ⇒ 不必看原点。）
 *
 * @param[in]  w      面板控件句柄。
 * @param[in]  state  面板状态（**调用方必须已持有**）。
 * @param[in]  bounds 面板自身的分配矩形（父坐标系）。
 * @return 样式快照指针（**指向状态内的缓存**；调用方**不得**长期持有）。
 *
 * ⚠ **命中路径不拷贝任何属性值**：只问一次"产物代次变没变"（一个 uint64）
 *   ⇒ 命中路径的代价 = 一次加锁 + 一次绑定表查找 + 一次交互状态版本校准。
 */
const PanelStyleCache* panelStyleSnapshot(XgWidget w, PanelState* state,
                                           const XgRectF& bounds) {
    if (state == nullptr) {
        return nullptr;
    }
    /* ① 问"样式产物变没变"（**不取属性值** ⇒ 命中路径零拷贝）。 */
    uint64_t generation = 0u;
    (void)xgui_style::XgI_StyleAskGeneration(w, &generation);
    /* ② 快路径：代次（样式变没变）+ 面板宽高（几何变没变）都没变 ⇒ 命中。 */
    if (state->style.valid && state->style.generation == generation &&
        state->style.width == bounds.size.width &&
        state->style.height == bounds.size.height) {
        cacheHitCounter().fetch_add(1, std::memory_order_relaxed);
        return &state->style;
    }
    cacheMissCounter().fetch_add(1, std::memory_order_relaxed);
    /* ③ 慢路径：取回属性值（一次加锁）⇒ 重算内容区与外观色 ⇒ 回填缓存。 */
    /* ⚠ **零初始化**（兜底）：`XgI_StyleAskProps` 的契约是"写满两个出参"，但它
     *   在**参数非法**时会直接返回 `XG_BAD_PARAM` 而**不写**出参 ⇒ 调用方若照样
     *   读缓冲就会读到未初始化内存。故本处零初始化（契约修在 `Style.cpp`，
     *   这里只做兜底）。 */
    XgStyleValue values[kPanelPropCount] = {};
    bool present[kPanelPropCount] = {};
    uint64_t freshGeneration = 0u;
    (void)xgui_style::XgI_StyleAskProps(w, kPanelStyleProps, kPanelPropCount, values, present,
                                        &freshGeneration);
    PanelStyleCache fresh;
    fresh.valid = true;
    fresh.generation = freshGeneration;
    fresh.width = bounds.size.width;
    fresh.height = bounds.size.height;

    XgStyleValue value;
    /* 内边距：类型不符 ⇒ 视作 0（与旧的 resolveLength 同口径）。 */
    fresh.padding = 0.0f;
    if (effectiveStyleValue(XG_STYLE_PROP_PADDING, present[kPanelPropPadding],
                            values[kPanelPropPadding], &value) == XG_OK &&
        value.type == XG_STYLE_VALUE_LENGTH) {
        fresh.padding = value.length;
    }
    /* 背景色 / 边框色：类型不符 ⇒ 该外观不存在（与旧的 resolveColor 同口径）。 */
    fresh.hasBackground = false;
    fresh.background = XgStyleColor{};
    if (effectiveStyleValue(XG_STYLE_PROP_BACKGROUND_COLOR, present[kPanelPropBackground],
                            values[kPanelPropBackground], &value) == XG_OK &&
        value.type == XG_STYLE_VALUE_COLOR) {
        fresh.background = value.color;
        fresh.hasBackground = true;
    }
    fresh.hasBorder = false;
    fresh.border = XgStyleColor{};
    if (effectiveStyleValue(XG_STYLE_PROP_BORDER, present[kPanelPropBorder],
                            values[kPanelPropBorder], &value) == XG_OK &&
        value.type == XG_STYLE_VALUE_COLOR) {
        fresh.border = value.color;
        fresh.hasBorder = true;
    }
    /* 内容区 = 面板矩形 − 四边内边距（控件局部坐标；宽高非负）。 */
    if (fresh.padding > 0.0f) {
        const float width = bounds.size.width - fresh.padding * 2.0f;
        const float height = bounds.size.height - fresh.padding * 2.0f;
        fresh.contentRect = XgRectF_Make(fresh.padding, fresh.padding,
                                        (width > 0.0f) ? width : 0.0f,
                                        (height > 0.0f) ? height : 0.0f);
    } else {
        fresh.contentRect = XgRectF_Make(0.0f, 0.0f, bounds.size.width, bounds.size.height);
    }
    state->style = fresh;
    return &state->style;
}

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
XgStatus checkPanel(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_PANEL) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupPanel(XgWidget w, PanelState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkPanel(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    PanelRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(PanelRegistry& reg) {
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
    XgStatus st = XgA11y_Register(w, XG_ROLE_PANEL_DEFAULT);
    (void)st;  /* 角色被占用（XG_A11Y_ROLE_LOCKED）或平台映射缺失时不覆盖 */
}

/// 取（必要时创建）控件状态。
XgStatus acquirePanel(XgWidget w, PanelState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkPanel(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    PanelRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        PanelState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并登记可访问影子。
///
/// ⚠ **为什么"每次都登记"而不是"只在新建时登记"**（rev3 修正）：登记点原先挂在
///   "状态是不是刚建的"上 ⇒ 角色登记变成了**状态创建顺序**的函数：面板状态若
///   先被别的路径创建（默认绘制 / 内容区查询），随后的交互就**不再**登记角色
///   ⇒ 面板永远拿不到默认角色（实测：`Panel.DefaultsMatchFrozenContract`
///   判红）。⇒ 登记改为**幂等地每次都做**（`XgA11y_Register` 对已占用角色
///   返回 `XG_A11Y_ROLE_LOCKED` 且不覆盖 ⇒ 重复登记无副作用）。
XgStatus acquireWithSemantics(XgWidget w, PanelState** out) {
    XgStatus st = acquirePanel(w, out, nullptr);
    if (st == XG_OK) {
        ensureSemantics(w);
    }
    return st;
}

/* ── 绘制辅助 ─────────────────────────────────────────────────────────── */

/// 逻辑像素矩形 → 设备像素矩形（按缩放折算；边界外扩取整）。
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

/* ── 冻结的三个公开导出 ───────────────────────────────────────────────── */

XgStatus XgPanel_AskContentRect(XgPanel panel, XgRectF* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    /* ⚠ **只校验一次**：`acquirePanel` 内部已经做了"句柄 + 线程亲和 + 种类"
     *   校验（`checkPanel`）⇒ 这里再单独调一次就是**重复的控件表加锁**。 */
    PanelState* state = nullptr;
    XgStatus st = acquirePanel(panel, &state, nullptr);
    if (st != XG_OK) {
        return st;
    }
    XgRectF bounds;
    st = XgWidget_AskBounds(panel, &bounds);
    if (st != XG_OK) {
        return st;
    }
    /* 样式快照（内容区 + 外观色）：命中缓存 ⇒ **零样式编译**。 */
    const PanelStyleCache* snapshot = panelStyleSnapshot(panel, state, bounds);
    if (snapshot == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = snapshot->contentRect;
    return XG_OK;
}

XgStatus XgPanel_SetClipChildren(XgPanel panel, bool clip) {
    PanelState* state = nullptr;
    XgStatus st = acquireWithSemantics(panel, &state);
    if (st != XG_OK) {
        return st;
    }
    state->clipChildren = clip;
    /* 只影响绘制 ⇒ 外观类失效（不改布局几何）。 */
    (void)XgWidget_QueueRepaint(panel);
    return XG_OK;
}

XgStatus XgPanel_AskClipChildren(XgPanel panel, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = false;
    PanelState* state = nullptr;
    XgStatus st = lookupPanel(panel, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state != nullptr) {
        *out = state->clipChildren;
    }
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIPanel_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    PanelState* state = nullptr;
    XgStatus st = acquirePanel(w, &state, nullptr);
    if (st != XG_OK) {
        return st;
    }
    /* 默认可访问角色：**首次交互**时登记（`acquireWithSemantics`），绘制时再兜底
     * 登记一次（幂等）——宿主若从未配置过本控件，绘制是它唯一被引擎看见的时刻。 */
    ensureSemantics(w);
    if (ctx->cmdSink == nullptr) {
        return XG_OK;  /* 无命令接收器：无可提交的内容（不是错误） */
    }
    XgRectF bounds;
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f ||
        bounds.size.height <= 0.0f) {
        return XG_OK;  /* 未完成布局：没有可画的矩形 */
    }

    XgStyleColor background = {0.0f, 0.0f, 0.0f, 0.0f};
    XgStyleColor border = {0.0f, 0.0f, 0.0f, 0.0f};
    /* 样式快照（背景色 + 边框色 + 内容区一次解析）：命中缓存 ⇒ **零样式编译**。 */
    const PanelStyleCache* snapshot = panelStyleSnapshot(w, state, bounds);
    if (snapshot == nullptr) {
        return XG_BAD_PARAM;
    }
    const bool hasBackground = snapshot->hasBackground;
    const bool hasBorder = snapshot->hasBorder;
    background = snapshot->background;
    border = snapshot->border;
    const bool drawBackground = hasBackground && background.a > 0.0f;
    const bool drawBorder = hasBorder && border.a > 0.0f;
    if (!drawBackground && !drawBorder) {
        return XG_OK;  /* 背景与边框都透明：不画（不是画一个空壳） */
    }

    XgRectF box;
    box.origin.x = 0.0f;
    box.origin.y = 0.0f;
    box.size.width = bounds.size.width;
    box.size.height = bounds.size.height;

    if (drawBorder) {
        const XgBrush* borderBrush = nullptr;
        st = brushFor(&state->brushes, kSlotBorder, border, &borderBrush);
        if (st != XG_OK) {
            return st;
        }
        /* 边框盒：整条控件矩形 */
        st = emitFillRect(ctx, box, borderBrush);
        if (st != XG_OK) {
            return st;
        }
    }
    if (drawBackground) {
        const XgBrush* backgroundBrush = nullptr;
        st = brushFor(&state->brushes, kSlotBackground, background, &backgroundBrush);
        if (st != XG_OK) {
            return st;
        }
        XgRectF inner = box;
        if (drawBorder) {
            /* 背景画在边框内侧（边框厚度 1 逻辑像素）。 */
            inner.origin.x = box.origin.x + kBorderThickness;
            inner.origin.y = box.origin.y + kBorderThickness;
            inner.size.width = box.size.width - kBorderThickness * 2.0f;
            inner.size.height = box.size.height - kBorderThickness * 2.0f;
            if (inner.size.width <= 0.0f || inner.size.height <= 0.0f) {
                return XG_OK;
            }
        }
        st = emitFillRect(ctx, inner, backgroundBrush);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

bool XgIPanel_HitTest(XgWidget w, float x, float y) {
    (void)w;
    (void)x;
    (void)y;
    /* 面板**不接收指针事件**（不进命中链）：鼠标穿透到下层控件。 */
    return false;
}

XgStatus XgIPanel_AskCacheStats(int64_t* hits, int64_t* misses) {
    if (hits != nullptr) {
        *hits = cacheHitCounter().load(std::memory_order_relaxed);
    }
    if (misses != nullptr) {
        *misses = cacheMissCounter().load(std::memory_order_relaxed);
    }
    return XG_OK;
}

}  // extern "C"

/* ── 注册表清扫（退出时由 L7 关闭流程调用） ──────────────────────────── */

XgStatus XgIPanel_ResetRegistry(void) {
    PanelRegistry& reg = registry();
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
PanelRegistry::~PanelRegistry() {
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
