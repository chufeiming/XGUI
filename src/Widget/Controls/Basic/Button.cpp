/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Button.cpp
 *  模块:   widget（L7 控件与样式） / basic（按钮：文本、图标与点击回调）
 *  职责:   按钮控件的文本/图标/点击回调值模型、默认绘制与无障碍语义
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **文本"复制"持有、图标"借用"持有**（冻结头说明）：文本进控件自己的
 *      缓冲区 ⇒ 调用方可在 `XgButton_SetText()` 返回后立刻复用其内存；图标是
 *      `XgImage` **句柄**（L0 的类型化句柄，可跨 Arena 存活、可被多处共享）
 *      ⇒ 控件**只存句柄值、不解引用像素、不取得所有权**，宿主须在按钮可见期间
 *      保持图像有效。
 *      **图标源由 `const XgImageData*` 改回 `XgImage` 句柄**（公共头 rev4，
 *      负责人自我订正）：绘制管线的图像引用是"句柄 + 版本"（`XgPaintRef`），
 *      控件若只持有裸像素指针就**发不出可被渲染层解析的 DRAW_IMAGE 命令**；
 *      且 L2 的 `XgImageData` 是 **arena-scoped** 的解码产物，把它交给控件
 *      等于让控件的寿命被某个 Arena 绑架。
 *
 *      **图标句柄必须"活体校验"才收**（与图像控件 `XgImageWidget_SetImage()`
 *      同口径，负责人裁定）：写入前经 L2 的 `XgImage_AskData()` 确认句柄确实
 *      指向一张活着的图像 ⇒ 悬垂/非法句柄**当场被拒**（错误码原样上抛：
 *      悬垂 ⇒ `XG_STALE_HANDLE`、分区不符 ⇒ `XG_WRONG_PARTITION`），且**图标
 *      状态不变**。理由：收下悬垂句柄却报成功，等于把爆炸推迟到**绘制期**（UAF
 *      最坏的时机）；当场拒绝是唯一安全的选择。**空句柄 = 清空图标**（合法）。
 *      ⚠ 校验必须走 L2 的公开导出（**唯一真源**），本文件**不自造**句柄校验。
 *      **点击回调的持有方是控件，`user` 的持有方是宿主**（冻结头说明）：控件
 *      持有函数指针与 `user` 的**借用**副本；控件销毁时**不调用**回调、也
 *      **不释放** `user`。⇒ 本文件的状态结构里没有任何"析构时该做什么"的
 *      钩子——销毁即忘，是这条契约在代码里的样子。
 *
 *      **程序化设置不触发回调**（冻结头说明）：`XgButton_SetText()` /
 *      `SetIcon()` 只改值，不派发点击回调。派发只发生在**用户交互**路径上，
 *      即层内入口 `XgIButton_Activate()`（宿主/输入层在判定"用户激活了本按钮"
 *      后调用它）。这条纪律避免了"设置文本 ⇒ 触发点击 ⇒ 回调里又设置文本"的
 *      回环。
 *      **默认绘制只画几何**：底色矩形（样式默认背景色）。**不含文字与图标**
 *      ——文字需 L3 排版、图标需宿主提供像素，控件层不自行排版/解码；需要
 *      文字的宿主请经 `XgWidget_SetHooks()` 覆盖本实现。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、draw/brush、draw/color、
 *          draw/image、draw/rect、render/paintcmd、render/paintsink、
 *          widget/a11y、widget/interaction、widget/style、widget/widget、
 *          widget/internal/buttonimpl
 *  导出:   XgButton_SetText、XgButton_AskText、XgButton_SetIcon、
 *          XgButton_AskIcon、XgButton_SetClickedHandler、
 *          XgIButton_DefaultPaint、XgIButton_Activate、XgIButton_ResetRegistry
 *  不变量: 按钮文本恒为 NUL 结尾的 UTF-8；图标是借用的**活体**句柄（写入前经
 *          L2 校验，不拥有图像）；点击回调至多一个；XG_STATE_DISABLED 置位时
 *          不触发点击回调
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：按钮真实实现）
 *      2026-10-21  rev2  图标源随公共头 rev4 由 `const XgImageData*` 改为
 *                      `XgImage` 句柄（控件只存句柄值，不解引用）
 *      2026-10-21  rev3  图标句柄与图像控件统一为**活体校验**（经 L2 的
 *                      `XgImage_AskData()`，悬垂句柄当场被拒且状态不变）
 *      2026-10-23  rev4  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev5  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *============================================================================*/
#include "Widget/Internal/Controls/Basic/ButtonImpl.h"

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
#include "XGUI/Draw/Image.h"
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

/// 绘制用画刷槽位数（底色/边框）。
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

/// 按钮控件状态（每个控件一份；由其亲和线程独占访问）。
struct ButtonState {
    XgWidget widget = XG_HANDLE_NULL;   ///< 控件句柄
    std::string text;                    ///< 按钮文本（**复制**持有）
    XgImage icon = XG_HANDLE_NULL;       ///< 图标（**借用**句柄；控件不解引用图像）
    XgButtonClickedFn clicked = nullptr; ///< 点击回调（借用；控件不拥有 user）
    void* clickedUser = nullptr;         ///< 点击回调的用户数据（借用）
    std::string publishedName;           ///< 上次发布的可访问名称（用于归属判定）
    BrushSet brushes;                    ///< 绘制用画刷
};

/// 按钮状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
///
/// **状态按值存放**（不是指针）：`std::unordered_map` 的元素引用在插入/删除
/// 其它元素时**保持有效**，故取出的状态指针在整个调用期间有效；同时免去
/// 手工分配与释放（内核的一切分配走 XgMem/Arena，17 篇 §4）。
struct ButtonRegistry {
    ~ButtonRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex mutex;                                   ///< 保护 states
    std::unordered_map<XgHandle, ButtonState> states;   ///< 控件句柄 → 状态
};

ButtonRegistry& registry() {
    static ButtonRegistry reg;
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
XgStatus checkButton(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_BUTTON) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupButton(XgWidget w, ButtonState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkButton(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ButtonRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(ButtonRegistry& reg) {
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
    (void)XgA11y_Register(w, XG_ROLE_BUTTON_DEFAULT);
}

/// 取（必要时创建）控件状态。
XgStatus acquireButton(XgWidget w, ButtonState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkButton(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ButtonRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        ButtonState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, ButtonState** out) {
    bool created = false;
    XgStatus st = acquireButton(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/// 把按钮文本发布为可访问名称（**宿主显式设置过的名称不被覆盖**）。
///
/// 名称来源优先级（冻结头说明）：显式设置 > 关联标签 > 唯一子控件文本 >
/// 控件标识。按钮文本属于"控件自己派生的"来源 ⇒ 宿主若已显式设置过名称，
/// 本控件**不得**覆盖它；反之若当前名称仍是我们上次发布的（或尚为空），
/// 则随文本变化同步更新。
void publishA11yName(ButtonState* state) {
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

/* ── 冻结的七个公开导出 ───────────────────────────────────────────────── */

XgStatus XgButton_SetText(XgButton button, const char* text) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    ButtonState* state = nullptr;
    XgStatus st = acquireWithSemantics(button, &state);
    if (st != XG_OK) {
        return st;
    }
    state->text.assign(text);  /* 复制持有：调用方可复用其缓冲区 */
    publishA11yName(state);
    (void)XgWidget_QueueRepaint(button);
    return XG_OK;
}

XgStatus XgButton_AskText(XgButton button, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ButtonState* state = nullptr;
    XgStatus st = lookupButton(button, &state);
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

XgStatus XgButton_SetIcon(XgButton button, XgImage icon) {
    ButtonState* state = nullptr;
    XgStatus st = acquireWithSemantics(button, &state);
    if (st != XG_OK) {
        return st;
    }
    if (XgHandle_IsNull(icon)) {
        /* 无图标：清空图标源（合法，不是错误）。 */
        state->icon = XG_HANDLE_NULL;
        (void)XgWidget_QueueRepaint(button);
        return XG_OK;
    }
    /* 借用：只存句柄值，不取得所有权、不复制像素。但**必须确认句柄是活的**——
     * 否则控件会拿着一枚解析不了的句柄去发绘制命令（渲染层解析失败，命令被跳
     * 过），而悬空要到**绘制期**才爆（UAF 最坏的时机）。生产者的错误码原样上抛
     * （悬空 ⇒ XG_STALE_HANDLE、分区不符 ⇒ XG_WRONG_PARTITION、跨线程 ⇒
     * XG_WRONG_THREAD），且**状态不变**（原来的图标源仍在）。 */
    const XgImageData* data = nullptr;
    st = XgImage_AskData(icon, &data, nullptr);
    if (st != XG_OK) {
        return st;
    }
    state->icon = icon;  /* 借用：控件只存句柄值，不解引用图像、也不取得所有权 */
    (void)XgWidget_QueueRepaint(button);
    return XG_OK;
}

XgStatus XgButton_AskIcon(XgButton button, XgImage* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ButtonState* state = nullptr;
    XgStatus st = lookupButton(button, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->icon : XG_HANDLE_NULL;
    return XG_OK;
}

XgStatus XgButton_SetClickedHandler(XgButton button, XgButtonClickedFn fn, void* user) {
    ButtonState* state = nullptr;
    XgStatus st = acquireWithSemantics(button, &state);
    if (st != XG_OK) {
        return st;
    }
    /* fn 为空 ⇒ 清除回调并丢弃 user（冻结头说明）；user 始终是**借用**副本。 */
    state->clicked = fn;
    state->clickedUser = (fn != nullptr) ? user : nullptr;
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIButton_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    ButtonState* state = nullptr;
    XgStatus st = acquireButton(w, &state, nullptr);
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

    const XgStyleColor background = defaultColor(XG_WIDGET_KIND_BUTTON,
                                                  XG_STYLE_PROP_BACKGROUND_COLOR,
                                                  XgStyleColor{0.25f, 0.25f, 0.25f, 1.0f});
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

XgStatus XgIButton_Activate(XgWidget w) {
    ButtonState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    const uint32_t bits = xgui::widget::InteractionStateBits(w);
    if ((bits & XG_STATE_DISABLED) != 0u) {
        return XG_OK;  /* 强制规则：DISABLED 下不派发点击回调 */
    }
    /* T3 按下 / T4 抬起（与通用状态机一致 ⇒ 按钮有"短暂高亮"）。 */
    (void)xgui::widget::InteractionPointerDown(w, 0u);
    (void)xgui::widget::InteractionPointerUp(w, true, 0u);
    (void)XgWidget_QueueRepaint(w);
    if (state->clicked == nullptr) {
        return XG_OK;  /* 未注册回调：无事发生（不是错误） */
    }
    /* 回调在派发栈内被调用 ⇒ 回调内不得销毁/摘除本按钮（冻结头告警）。 */
    return state->clicked(w, state->clickedUser);
}

XgStatus XgIButton_ResetRegistry(void) {
    ButtonRegistry& reg = registry();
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
ButtonRegistry::~ButtonRegistry() {
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
