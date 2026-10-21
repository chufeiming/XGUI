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
 *
 *      **内容区 = 面板矩形 − 样式 PADDING**：PADDING 取自**控件编译后的样式
 *      属性表**（宿主在应用样式表里写的值必须真的生效），属性表取不到时回落到
 *      kind 默认值，再取不到则按 0 处理（内容区 = 面板矩形）。
 *
 *      **裁剪只影响绘制，不改布局几何**：子项的分配矩形不变；"裁到内容区"的
 *      实际落点在核心画子树时的裁剪计算（核心可直读两个公共导出）。
 *
 *      **不接收指针事件是默认行为**：面板不进命中链，鼠标穿透到下层控件。
 *
 *      **默认绘制只画几何**：边框框 + 框内背景（颜色取自样式属性）。圆角不在
 *      本实现内——绘制命令流没有圆角矩形命令。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、draw/brush、draw/color、
 *          draw/rect、render/paintcmd、render/paintsink、widget/a11y,
 *          widget/panel、widget/style、widget/widget、
 *          widget/internal/styleengine、widget/internal/controls/basic/panelimpl
 *  导出:   XgPanel_AskContentRect、XgPanel_SetClipChildren、
 *          XgPanel_AskClipChildren、XgIPanel_DefaultPaint、
 *          XgIPanel_ResetRegistry、XgIPanel_HitTest
 *  不变量: 内容区恒包含于面板矩形内（内边距为正时宽高非负）；裁剪开关只影响
 *          绘制；面板**不接收指针事件**；默认角色恒为 GROUP
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：面板控件真实实现）
 *============================================================================*/
#include "Widget/Internal/Controls/Basic/PanelImpl.h"

#include "Widget/Internal/StyleEngine.h"

#include <string.h>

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

/// 生效链的层数（应用 / 用户 / 主题）。
constexpr int32_t kStyleChainLevels = 3;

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

/**
 * @brief 取控件的样式属性值。
 *
 * **为什么读"编译后的属性表"而不是只看 kind 默认值**：面板的内容区与外观走
 * 样式属性，宿主在应用样式表里写的值必须真的生效。属性表由样式引擎在绑定期
 * 编译（09 篇 §5.4），经内部入口取生效链上的表 + 公共 `XgStyleSheet_Compile()`
 * 拿到该控件的扁平属性表；控件未绑定样式引擎时（游离控件）回落 kind 默认值。
 */
bool resolveStyle(XgWidget w, XgStylePropId prop, XgStyleValue* out) {
    if (out == nullptr) {
        return false;
    }
    XgStyleSheet sheet = XG_HANDLE_NULL;
    for (int32_t level = 0; level < kStyleChainLevels; ++level) {
        XgStyleSheet candidate = XG_HANDLE_NULL;
        if (xgui_style::XgI_StyleChainSheet(level, &candidate) == XG_OK &&
            candidate != XG_HANDLE_NULL) {
            sheet = candidate;
            break;
        }
    }
    if (sheet != XG_HANDLE_NULL) {
        XgStyleTable table;
        if (XgStyleSheet_Compile(sheet, w, &table) == XG_OK) {
            if (XgStyleTable_Get(&table, prop, out) == XG_OK) {
                return true;
            }
        }
    }
    return XgStyle_AskDefault(XG_WIDGET_KIND_PANEL, prop, out) == XG_OK;
}

/// 取样式属性里的颜色（属性不存在或类型不符时返回 false）。
bool resolveColor(XgWidget w, XgStylePropId prop, XgStyleColor* out) {
    XgStyleValue value;
    if (!resolveStyle(w, prop, &value) || value.type != XG_STYLE_VALUE_COLOR) {
        return false;
    }
    *out = value.color;
    return true;
}

/// 取样式属性里的长度（属性不存在或类型不符时返回 false）。
bool resolveLength(XgWidget w, XgStylePropId prop, float* out) {
    XgStyleValue value;
    if (!resolveStyle(w, prop, &value) || value.type != XG_STYLE_VALUE_LENGTH) {
        return false;
    }
    *out = value.length;
    return true;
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

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, PanelState** out) {
    bool created = false;
    XgStatus st = acquirePanel(w, out, &created);
    if (st == XG_OK && created) {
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
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkPanel(panel, &kind);
    if (st != XG_OK) {
        return st;
    }
    XgRectF bounds;
    st = XgWidget_AskBounds(panel, &bounds);
    if (st != XG_OK) {
        return st;
    }
    /* 内容区 = 面板矩形 − 四边内边距（控件局部坐标；宽高非负）。 */
    float padding = 0.0f;
    if (resolveLength(panel, XG_STYLE_PROP_PADDING, &padding) && padding > 0.0f) {
        const float width = bounds.size.width - padding * 2.0f;
        const float height = bounds.size.height - padding * 2.0f;
        *out = XgRectF_Make(padding, padding, (width > 0.0f) ? width : 0.0f,
                            (height > 0.0f) ? height : 0.0f);
        return XG_OK;
    }
    *out = XgRectF_Make(0.0f, 0.0f, bounds.size.width, bounds.size.height);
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
    const bool hasBackground = resolveColor(w, XG_STYLE_PROP_BACKGROUND_COLOR, &background);
    const bool hasBorder = resolveColor(w, XG_STYLE_PROP_BORDER, &border);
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
