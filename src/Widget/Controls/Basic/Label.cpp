/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Label.cpp
 *  模块:   widget（L7 控件与样式） / basic（标签：静态文本与换行）
 *  职责:   标签控件的文本/换行值模型、默认绘制与无障碍语义
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **文本"复制"持有**（冻结头说明）：文本进控件自己的缓冲区 ⇒ 调用方可在
 *      `XgLabel_SetText()` 返回后立刻复用其内存；`XgLabel_AskText()` 返回的
 *      是**借用**指针（仅调用内有效，调用方禁止释放）。
 *      **对齐不是控件的属性**（冻结头说明）：对齐走样式属性
 *      `XG_STYLE_PROP_TEXT_ALIGN`，绘制期只做 O(1) 查表 ⇒ 本控件**不持有**
 *      对齐、也不提供对齐接口（另开一套就是在样式体系之外再造事实源）。
 *
 *      **换行是行为而不是外观**（冻结头说明）：换行决定测量结果 ⇒ 控件持有，
 *      且设置后触发该控件到根的路径上的**子树级失效**（`XgWidget_QueueRelayout`
 *      ——几何类失效，与"重绘"是两条正交通路）。
 *
 *      **标签必须能被屏幕阅读器读到**（09 篇 §7.5）：可见且可绘制的控件若没有
 *      可访问影子，开发构建下断言失败、CI 门禁判红。故本控件在首次使用时登记
 *      `XG_A11Y_ROLE_LABEL`，并把标签文本发布为可访问名称（宿主显式设置过
 *      名称时不被覆盖）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、draw/brush、draw/color、
 *          draw/rect、render/paintcmd、render/paintsink、widget/a11y、
 *          widget/style、widget/widget、widget/internal/labelimpl
 *  导出:   XgLabel_SetText、XgLabel_AskText、XgLabel_SetWrap、XgLabel_AskWrap、
 *          XgILabel_DefaultPaint、XgILabel_ResetRegistry
 *  不变量: 标签文本恒为 NUL 结尾的 UTF-8；换行关闭时标签高度恒为单行高
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：标签真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *============================================================================*/
#include "Widget/Internal/Controls/Basic/LabelImpl.h"

#include <stddef.h>
#include <string.h>

#include <cmath>
#include <mutex>
#include <string>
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
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（背景/边框）。
constexpr int32_t kBrushSlotCount = 2;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                     ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr};          ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                      ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false};               ///< 颜色是否已记录
};

/// 标签控件状态（每个控件一份；由其亲和线程独占访问）。
struct LabelState {
    XgWidget widget = XG_HANDLE_NULL;   ///< 控件句柄
    std::string text;                    ///< 标签文本（**复制**持有）
    bool wrap = false;                   ///< 是否按控件宽度折行（**行为**）
    std::string publishedName;           ///< 上次发布的可访问名称（用于归属判定）
    BrushSet brushes;                    ///< 绘制用画刷
};

/// 标签状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
///
/// **状态按值存放**（不是指针）：`std::unordered_map` 的元素引用在插入/删除
/// 其它元素时**保持有效**，故取出的状态指针在整个调用期间有效；同时免去
/// 手工分配与释放（内核的一切分配走 XgMem/Arena，17 篇 §4）。
struct LabelRegistry {
    ~LabelRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex mutex;                                  ///< 保护 states
    std::unordered_map<XgHandle, LabelState> states;   ///< 控件句柄 → 状态
};

LabelRegistry& registry() {
    static LabelRegistry reg;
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

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
XgStatus checkLabel(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_LABEL) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupLabel(XgWidget w, LabelState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkLabel(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    LabelRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(LabelRegistry& reg) {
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
        return;  /* 已有角色（宿主显式指定）⇒ 不覆盖 */
    }
    (void)XgA11y_Register(w, XG_ROLE_LABEL_DEFAULT);
}

/// 取（必要时创建）控件状态。
XgStatus acquireLabel(XgWidget w, LabelState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkLabel(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    LabelRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        LabelState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, LabelState** out) {
    bool created = false;
    XgStatus st = acquireLabel(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/// 把标签文本发布为可访问名称（**宿主显式设置过的名称不被覆盖**）。
///
/// 名称来源优先级（冻结头说明）：显式设置 > 关联标签 > 唯一子控件文本 >
/// 控件标识。标签文本属于"控件自己派生的"来源 ⇒ 宿主若已显式设置过名称，
/// 本控件**不得**覆盖它；反之若当前名称仍是我们上次发布的（或尚为空），
/// 则随文本变化同步更新。
void publishA11yName(LabelState* state) {
    if (state == nullptr) {
        return;
    }
    const char* current = nullptr;
    int32_t len = 0;
    if (XgA11y_AskName(state->widget, &current, &len) != XG_OK || current == nullptr) {
        return;  /* 未注册影子：等角色登记后再来 */
    }
    const std::string currentText(current);
    const bool ours = currentText.empty() || (currentText == state->publishedName);
    if (!ours) {
        state->publishedName.clear();  /* 宿主接管了名称 ⇒ 本控件不再管理 */
        return;
    }
    if (XgA11y_SetName(state->widget, state->text.c_str()) == XG_OK) {
        state->publishedName = state->text;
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

/* ── 冻结的四个公开导出 ───────────────────────────────────────────────── */

XgStatus XgLabel_SetText(XgLabel label, const char* text) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    LabelState* state = nullptr;
    XgStatus st = acquireWithSemantics(label, &state);
    if (st != XG_OK) {
        return st;
    }
    state->text.assign(text);  /* 复制持有：调用方可复用其缓冲区 */
    publishA11yName(state);
    (void)XgWidget_QueueRepaint(label);
    return XG_OK;
}

XgStatus XgLabel_AskText(XgLabel label, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    LabelState* state = nullptr;
    XgStatus st = lookupLabel(label, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr) {
        /* 尚未设置过文本 ⇒ 空串（**成功路径**才写；失败不写出参） */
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

XgStatus XgLabel_SetWrap(XgLabel label, bool wrap) {
    LabelState* state = nullptr;
    XgStatus st = acquireWithSemantics(label, &state);
    if (st != XG_OK) {
        return st;
    }
    state->wrap = wrap;
    /* 换行改变测量结果 ⇒ 触发该控件到根的路径上的子树级失效（几何类失效）。 */
    (void)XgWidget_QueueRelayout(label);
    return XG_OK;
}

XgStatus XgLabel_AskWrap(XgLabel label, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    LabelState* state = nullptr;
    XgStatus st = lookupLabel(label, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) && state->wrap;
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgILabel_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    LabelState* state = nullptr;
    XgStatus st = acquireLabel(w, &state, nullptr);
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

    /* 标签的默认背景是**透明**（样式层未给 LABEL 规定背景色）⇒ 透明即无内容
     * 可提交（不是画一块"看不见的方块"）。 */
    const XgStyleColor background = defaultColor(XG_WIDGET_KIND_LABEL,
                                                  XG_STYLE_PROP_BACKGROUND_COLOR,
                                                  XgStyleColor{0.0f, 0.0f, 0.0f, 0.0f});
    if (toChannel(background.a) == 0u) {
        return XG_OK;  /* 背景透明 ⇒ 本控件没有可绘制的内容（文字由宿主排版） */
    }
    const XgBrush* brush = nullptr;
    st = brushFor(&state->brushes, 0, background, &brush);
    if (st != XG_OK) {
        return st;
    }
    XgRectF fill;
    fill.origin.x = 0.0f;
    fill.origin.y = 0.0f;
    fill.size.width = bounds.size.width;
    fill.size.height = bounds.size.height;
    return emitFillRect(ctx, fill, brush);
}

XgStatus XgILabel_ResetRegistry(void) {
    LabelRegistry& reg = registry();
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
LabelRegistry::~LabelRegistry() {
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
