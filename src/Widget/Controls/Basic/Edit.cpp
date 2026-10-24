/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Edit.cpp
 *  模块:   widget（L7 控件与样式） / basic（多行文本编辑：文本、上限、换行策略）
 *  职责:   多行文本编辑的文本/上限/换行策略值模型、默认绘制与无障碍语义
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **与单行输入是"同一份值模型 + 一条换行策略"**（冻结头说明）：二者的值
 *      都只是文本、都有长度上限、都由 `XG_STATE_READONLY` 表达只读；差别只在
 *      "文本如何折行"。⇒ 本控件的口径与单行输入**逐条对齐**（只读被拒、超长
 *      被拒、程序化设置不触发回调、回调只在用户交互路径上派发），避免两套实现
 *      各自演化导致语义漂移。
 *      **只读态只有一个事实源**：`XG_STATE_READONLY`；本控件**不设**私有只读
 *      开关 ⇒ 不会出现"状态位已置而私有开关未置"的矛盾。
 *
 *      **超长写入被拒而不截断**（冻结头说明）：超过长度上限时返回 `XG_RANGE`
 *      且**不改**既有文本；上限收紧时**不截断**既有文本（不静默丢字）。
 *
 *      **换行策略是行为**：它决定测量结果（高度随宽度变化）⇒ 控件持有，且设置
 *      后触发该控件到根的路径上的**子树级失效**（几何类失效）。
 *      **v1 不做选区/光标 API**：选区属 L5 输入与 L3 文本的领域。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、draw/brush、draw/color、
 *          draw/rect、render/paintcmd、render/paintsink、widget/a11y、
 *          widget/interaction、widget/style、widget/widget、
 *          widget/internal/editimpl
 *  导出:   XgEdit_SetText、XgEdit_AskText、XgEdit_SetMaxLength、
 *          XgEdit_AskMaxLength、XgEdit_SetWrap、XgEdit_AskWrap、
 *          XgEdit_SetChangedHandler、XgIEdit_DefaultPaint、XgIEdit_CommitText、
 *          XgIEdit_ResetRegistry
 *  不变量: 文本恒为 NUL 结尾的 UTF-8；超长写入被拒（返回 XG_RANGE）而不截断；
 *          XG_STATE_READONLY 置位时编辑接口返回 XG_READONLY
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：多行文本编辑真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *============================================================================*/
#include "Widget/Internal/Controls/Basic/EditImpl.h"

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
#include "XGUI/Widget/Interaction.h"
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

/// 长度上限的"不限"哨兵（0 = 不限；冻结头说明）。
constexpr int32_t kNoLengthLimit = 0;

/// 边框厚度（逻辑像素）。
constexpr float kBorderThickness = 1.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                     ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr};          ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                      ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false};               ///< 颜色是否已记录
};

/// 多行文本编辑状态（每个控件一份；由其亲和线程独占访问）。
struct EditState {
    XgWidget widget = XG_HANDLE_NULL;    ///< 控件句柄
    std::string text;                    ///< 文本（复制持有）
    int32_t maxLength = kNoLengthLimit;  ///< 长度上限（字节数；0 = 不限）
    XgEditWrap wrap = XG_EDIT_WRAP_WORD; ///< 换行策略（**行为**；默认按词折行）
    XgEditChangedFn changed = nullptr;   ///< 变更回调（借用；控件不拥有 user）
    void* changedUser = nullptr;         ///< 变更回调的用户数据（借用）
    std::string publishedName;           ///< 上次发布的可访问名称（归属判定）
    std::string publishedValue;          ///< 上次发布的可访问值（归属判定）
    BrushSet brushes;                    ///< 绘制用画刷
};

/// 多行文本编辑状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
struct EditRegistry {
    ~EditRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex mutex;                                ///< 保护 states
    std::unordered_map<XgHandle, EditState> states;  ///< 控件句柄 → 状态
};

EditRegistry& registry() {
    static EditRegistry reg;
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

/// 控件是否处于只读态（**唯一事实源** = XG_STATE_READONLY）。
bool isReadOnly(XgWidget w) {
    uint32_t bits = XG_STATE_NONE;
    if (XgInteraction_AskState(w, &bits) != XG_OK) {
        return false;
    }
    return (bits & XG_STATE_READONLY) != 0u;
}

/// 换行策略是否合法（枚举值即 ABI：只承认三个已定义值）。
bool isValidWrap(XgEditWrap wrap) {
    return wrap == XG_EDIT_WRAP_NONE || wrap == XG_EDIT_WRAP_CHAR || wrap == XG_EDIT_WRAP_WORD;
}

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
XgStatus checkEdit(XgWidget w, XgWidgetKind* kind) {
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
    if (*kind != XG_WIDGET_KIND_EDIT) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupEdit(XgWidget w, EditState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkEdit(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    EditRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(EditRegistry& reg) {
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
    (void)XgA11y_Register(w, XG_ROLE_EDIT_DEFAULT);
}

/// 取（必要时创建）控件状态。
XgStatus acquireEdit(XgWidget w, EditState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkEdit(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    EditRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        EditState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, EditState** out) {
    bool created = false;
    XgStatus st = acquireEdit(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/// 名称/值的归属判定：当前值尚为空（无人设置）或仍是我们上次发布的 ⇒ 归我们管。
bool stillOurs(const char* current, const std::string& published) {
    if (current == nullptr) {
        return false;
    }
    const std::string currentText(current);
    return currentText.empty() || (currentText == published);
}

/// 发布可访问名称与可访问值（**宿主显式设置过的不会被覆盖**）。
void publishA11y(EditState* state) {
    if (state == nullptr) {
        return;
    }
    const char* name = nullptr;
    int32_t nameLen = 0;
    if (XgA11y_AskName(state->widget, &name, &nameLen) == XG_OK) {
        if (stillOurs(name, state->publishedName)) {
            if (XgA11y_SetName(state->widget, state->text.c_str()) == XG_OK) {
                state->publishedName = state->text;
            }
        } else {
            state->publishedName.clear();
        }
    }
    const char* value = nullptr;
    int32_t valueLen = 0;
    if (XgA11y_AskValue(state->widget, &value, &valueLen) == XG_OK) {
        if (stillOurs(value, state->publishedValue)) {
            if (XgA11y_SetValue(state->widget, state->text.c_str()) == XG_OK) {
                state->publishedValue = state->text;
            }
        } else {
            state->publishedValue.clear();
        }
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

/// 发射一条边框环（上下左右四条细矩形；厚度按逻辑像素取整）。
XgStatus emitBorder(XgPaintCtx* ctx, const XgRectF& bounds, float thickness,
                    const XgBrush* brush) {
    const float t = (thickness > 0.0f) ? thickness : 1.0f;
    XgRectF top;
    top.origin.x = 0.0f;
    top.origin.y = 0.0f;
    top.size.width = bounds.size.width;
    top.size.height = t;
    XgStatus st = emitFillRect(ctx, top, brush);
    if (st != XG_OK) {
        return st;
    }
    XgRectF bottom;
    bottom.origin.x = 0.0f;
    bottom.origin.y = bounds.size.height - t;
    bottom.size.width = bounds.size.width;
    bottom.size.height = t;
    st = emitFillRect(ctx, bottom, brush);
    if (st != XG_OK) {
        return st;
    }
    XgRectF left;
    left.origin.x = 0.0f;
    left.origin.y = t;
    left.size.width = t;
    left.size.height = bounds.size.height - 2.0f * t;
    st = emitFillRect(ctx, left, brush);
    if (st != XG_OK) {
        return st;
    }
    XgRectF right;
    right.origin.x = bounds.size.width - t;
    right.origin.y = t;
    right.size.width = t;
    right.size.height = bounds.size.height - 2.0f * t;
    return emitFillRect(ctx, right, brush);
}

}  // namespace

extern "C" {

/* ── 冻结的九个公开导出 ───────────────────────────────────────────────── */

XgStatus XgEdit_SetText(XgEdit edit, const char* text) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    EditState* state = nullptr;
    XgStatus st = acquireWithSemantics(edit, &state);
    if (st != XG_OK) {
        return st;
    }
    if (isReadOnly(edit)) {
        return XG_READONLY;  /* 只读态：编辑接口被拒（唯一事实源 = 状态位） */
    }
    const int32_t length = static_cast<int32_t>(strlen(text));
    if (state->maxLength > kNoLengthLimit && length > state->maxLength) {
        return XG_RANGE;  /* 超长写入被拒，不静默截断 */
    }
    state->text.assign(text);  /* 复制持有：调用方可复用其缓冲区 */
    publishA11y(state);
    (void)XgWidget_QueueRepaint(edit);
    return XG_OK;
}

XgStatus XgEdit_AskText(XgEdit edit, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    EditState* state = nullptr;
    XgStatus st = lookupEdit(edit, &state);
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

XgStatus XgEdit_SetMaxLength(XgEdit edit, int32_t maxLength) {
    if (maxLength < 0) {
        return XG_BAD_PARAM;
    }
    EditState* state = nullptr;
    XgStatus st = acquireWithSemantics(edit, &state);
    if (st != XG_OK) {
        return st;
    }
    /* 上限收紧**不截断**既有文本**（不静默丢字）。 */
    state->maxLength = maxLength;
    return XG_OK;
}

XgStatus XgEdit_AskMaxLength(XgEdit edit, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    EditState* state = nullptr;
    XgStatus st = lookupEdit(edit, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->maxLength : kNoLengthLimit;
    return XG_OK;
}

XgStatus XgEdit_SetWrap(XgEdit edit, XgEditWrap wrap) {
    if (!isValidWrap(wrap)) {
        return XG_BAD_PARAM;
    }
    EditState* state = nullptr;
    XgStatus st = acquireWithSemantics(edit, &state);
    if (st != XG_OK) {
        return st;
    }
    state->wrap = wrap;
    /* 换行策略改变测量结果 ⇒ 触发该控件到根的路径上的子树级失效。 */
    (void)XgWidget_QueueRelayout(edit);
    return XG_OK;
}

XgStatus XgEdit_AskWrap(XgEdit edit, XgEditWrap* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    EditState* state = nullptr;
    XgStatus st = lookupEdit(edit, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->wrap : XG_EDIT_WRAP_WORD;
    return XG_OK;
}

XgStatus XgEdit_SetChangedHandler(XgEdit edit, XgEditChangedFn fn, void* user) {
    EditState* state = nullptr;
    XgStatus st = acquireWithSemantics(edit, &state);
    if (st != XG_OK) {
        return st;
    }
    /* fn 为空 ⇒ 清除回调并丢弃 user（冻结头说明）；user 始终是**借用**副本。 */
    state->changed = fn;
    state->changedUser = (fn != nullptr) ? user : nullptr;
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIEdit_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    EditState* state = nullptr;
    XgStatus st = acquireEdit(w, &state, nullptr);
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
    const XgStyleColor border = defaultColor(XG_WIDGET_KIND_EDIT, XG_STYLE_PROP_BORDER,
                                             XgStyleColor{0.4f, 0.4f, 0.4f, 1.0f});
    const XgBrush* brush = nullptr;
    st = brushFor(&state->brushes, 0, border, &brush);
    if (st != XG_OK) {
        return st;
    }
    return emitBorder(ctx, bounds, kBorderThickness, brush);
}

XgStatus XgIEdit_CommitText(XgWidget w, const char* text) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    EditState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    if (isReadOnly(w)) {
        return XG_READONLY;
    }
    const int32_t length = static_cast<int32_t>(strlen(text));
    if (state->maxLength > kNoLengthLimit && length > state->maxLength) {
        return XG_RANGE;  /* 超长提交被拒，不静默截断 */
    }
    const bool changed = (state->text != text);
    state->text.assign(text);
    publishA11y(state);
    (void)XgWidget_QueueRepaint(w);
    if (!changed || state->changed == nullptr) {
        return XG_OK;  /* 文本没变（或未注册回调）⇒ 无事发生 */
    }
    /* 回调在派发栈内被调用 ⇒ 回调内不得销毁/摘除本控件（冻结头告警）。 */
    return state->changed(w, state->text.c_str(), state->changedUser);
}

XgStatus XgIEdit_ResetRegistry(void) {
    EditRegistry& reg = registry();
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
EditRegistry::~EditRegistry() {
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
