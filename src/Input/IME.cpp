/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   IME.cpp
 *  模块:   input（L5 输入与事件） / ime（输入法会话）
 *  职责:   IME 会话状态机、预编辑串、提交注入、焦点切换与无 IME 的按键合成降级
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **预编辑串与已提交文本必须分离**：组合期间"预编辑"是**尚未确定**的文本，
 *      "已提交"才是确定内容。二者混在一个缓冲里 ⇒ 用户按退格时删掉了已提交的
 *      文本——这是中文输入最常见的缺陷来源。本层用**两个独立缓冲**杜绝此事。
 *
 *      **空预编辑 ≠ 没有预编辑**：预编辑串可为空串（表示"取消组合"），此时会话
 *      仍处于 COMPOSING、`XgIme_AskPreedit` 返回 `XG_OK` 且 len=0；而"根本没有
 *      组合"（会话不在 COMPOSING）才返回 `XG_NOT_FOUND`。这两种语义必须区分。
 *
 *      **能力位如实反映实际能力**：本层**没有**候选列表 API（冻结面无候选口），
 *      也**没有**屏内候选窗 ⇒ 默认能力位不含 `XG_IME_CAP_CANDIDATE` 与
 *      `XG_IME_CAP_ON_SCREEN`。上层据此隐藏对应入口，而不是等一个永远不会来的
 *      事件（03 篇 §10.4 的"降级必须显式"）。
 *
 *      **无 IME 时按合成降级**：`XgIme_SynthesizeText` 用内核自带的键位-字符表
 *      把按键翻译成 UTF-8 文本——不依赖平台，跨平台行为一致且可测。
 *
 *      **文本侧不碰 L3**：预编辑串与提交串以**码点串**（本层用 UTF-8 字节）表达，
 *      字形与排版是 L3 的事；本层不调用 L3 的任何 API。
 *
 *      **返回值的所有权**：`XgIme_AskPreedit` 与 `XgIme_SynthesizeText` 返回的
 *      文本指针均为 **borrowed**（仅在当前调用栈内有效，调用方禁止释放）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、core/diag、input/ime、
 *          input/event、input/internal/inputcore（同层与向下）
 *  导出:   XgIme_AskState/AskPreedit/AskCaps/Commit/Cancel/SetFocus/SynthesizeText
 *  不变量: 同一 IME 上下文至多一个会话；状态迁移只允许
 *          IDLE↔COMPOSING→COMMITTING→IDLE 与 →SUSPENDED→IDLE；
 *          预编辑串与已提交文本互不覆盖
 *  线程:   会话归属 UI 线程；状态表由互斥保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *============================================================================*/
#include "Input/Internal/InputCore.h"

#include <string.h>

#include "XGUI/Core/Diag.h"

namespace {

using xgui::input::InputState;
using xgui::input::ImeSession;

/// L5 内建的 IME 能力集：**无候选列表、无屏内候选窗**（本层没有对应实现）。
constexpr uint32_t kDefaultImeCaps = XG_IME_CAP_PREEDIT | XG_IME_CAP_COMMIT |
                                     XG_IME_CAP_DEAD_KEY | XG_IME_CAP_HOTKEY_BYPASS;

/// 小写字母表（borrowed 视图；不可变常量，非可变全局状态）。
const char kLower[26][2] = {
    "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m",
    "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z"
};

/// 大写字母表。
const char kUpper[26][2] = {
    "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
    "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z"
};

/// 数字表。
const char kDigit[10][2] = {
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9"
};

/// Shift + 数字（美式键盘布局的符号位）。
const char kShiftDigit[10][2] = {
    ")", "!", "@", "#", "$", "%", "^", "&", "*", "("
};

/// 查会话（**调用方须已持锁**）；不存在则惰性创建。
///
/// @param[in]  st    输入状态。
/// @param[in]  ctx   IME 上下文句柄。
/// @param[out] out   会话指针（失败时不写）。
/// @return XG_OK 成功；XG_STALE_HANDLE 上下文已销毁；XG_OVERFLOW 会话数超限。
XgStatus findOrCreateSession(InputState& st, XgImeContext ctx, ImeSession** out) {
    for (ImeSession& session : st.imeSessions) {
        if (session.ctx == ctx) {
            if (session.destroyed) {
                return XG_STALE_HANDLE;
            }
            *out = &session;
            return XG_OK;
        }
    }
    if (st.imeSessions.size() >= xgui::input::kMaxImeSessionCount) {
        return XG_OVERFLOW;
    }
    ImeSession fresh;
    fresh.ctx = ctx;
    fresh.state = XG_IME_IDLE;
    fresh.caps = kDefaultImeCaps;
    fresh.focus = XG_HANDLE_NULL;
    st.imeSessions.push_back(fresh);
    *out = &st.imeSessions.back();
    return XG_OK;
}

/// 查已存在的会话（**调用方须已持锁**；不创建）。
ImeSession* findSession(InputState& st, XgImeContext ctx) {
    for (ImeSession& session : st.imeSessions) {
        if (session.ctx == ctx && !session.destroyed) {
            return &session;
        }
    }
    return nullptr;
}

/// 按键 → 文本（内核自带映射表，不依赖平台）。
///
/// @param[in]  keyEv 按键事件。
/// @param[out] out   文本指针（borrowed；失败时不写）。
/// @param[out] len   字节数（可空）。
/// @return XG_OK 成功；XG_BAD_PARAM 参数非法；XG_NOT_FOUND 该键不产生字符。
XgStatus synthesize(const XgKeyEvent* keyEv, const char** out, int32_t* len) {
    if (keyEv == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (keyEv->phase == XG_KEY_PHASE_UP) {
        return XG_NOT_FOUND;  /* 抬起不产生文本 */
    }
    const uint16_t mods = keyEv->modifiers;
    if ((mods & (XG_MODIFIER_CONTROL | XG_MODIFIER_ALT | XG_MODIFIER_META)) != 0u) {
        return XG_NOT_FOUND;  /* 组合键是快捷键，不是文本 */
    }
    if (keyEv->isDeadKey != 0u) {
        /* 死键：文本区携带的是组合前缀（重音符号） */
        if (keyEv->text[0] == '\0') {
            return XG_NOT_FOUND;
        }
        *out = keyEv->text;
        if (len != nullptr) {
            *len = static_cast<int32_t>(strlen(keyEv->text));
        }
        return XG_OK;
    }
    const bool shifted = (mods & (XG_MODIFIER_SHIFT | XG_MODIFIER_CAPS_LOCK)) != 0u;
    const uint32_t key = keyEv->key;
    if (key >= static_cast<uint32_t>(XG_KEY_A) && key <= static_cast<uint32_t>(XG_KEY_Z)) {
        const uint32_t index = key - static_cast<uint32_t>(XG_KEY_A);
        *out = shifted ? kUpper[index] : kLower[index];
        if (len != nullptr) {
            *len = 1;
        }
        return XG_OK;
    }
    if (key >= static_cast<uint32_t>(XG_KEY_0) && key <= static_cast<uint32_t>(XG_KEY_9)) {
        const uint32_t index = key - static_cast<uint32_t>(XG_KEY_0);
        *out = (shifted && (mods & XG_MODIFIER_SHIFT) != 0u) ? kShiftDigit[index] : kDigit[index];
        if (len != nullptr) {
            *len = 1;
        }
        return XG_OK;
    }
    switch (key) {
        case XG_KEY_SPACE:
            *out = " ";
            break;
        case XG_KEY_ENTER:
            *out = "\r";
            break;
        case XG_KEY_TAB:
            *out = "\t";
            break;
        case XG_KEY_BACKSPACE:
            *out = "\b";
            break;
        default:
            return XG_NOT_FOUND;
    }
    if (len != nullptr) {
        *len = 1;
    }
    return XG_OK;
}

}  // namespace

XgStatus XgIme_AskState(XgImeContext ctx, XgImeState* out) {
    if (ctx == XG_HANDLE_NULL || out == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    ImeSession* session = nullptr;
    XG_PROPAGATE(findOrCreateSession(st, ctx, &session));
    if (session->caps == XG_IME_CAP_NONE) {
        return XG_INPUT_NO_IME;
    }
    *out = session->state;
    return XG_OK;
}

XgStatus XgIme_AskPreedit(XgImeContext ctx, const char** out, int32_t* len) {
    if (ctx == XG_HANDLE_NULL || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (len != nullptr) {
        *len = 0;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    ImeSession* session = nullptr;
    XG_PROPAGATE(findOrCreateSession(st, ctx, &session));
    if (session->state != XG_IME_COMPOSING) {
        return XG_NOT_FOUND;  /* 当前没有组合 */
    }
    *out = session->preedit.empty() ? "" : session->preedit.data();
    if (len != nullptr) {
        *len = static_cast<int32_t>(session->preedit.size());
    }
    return XG_OK;
}

XgStatus XgIme_AskCaps(XgImeContext ctx, uint32_t* caps) {
    if (ctx == XG_HANDLE_NULL || caps == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    ImeSession* session = nullptr;
    XG_PROPAGATE(findOrCreateSession(st, ctx, &session));
    *caps = session->caps;
    return XG_OK;
}

XgStatus XgIme_Commit(XgImeContext ctx, const char* text, int32_t len) {
    if (ctx == XG_HANDLE_NULL || text == nullptr) {
        return XG_BAD_PARAM;
    }
    if (len < 0) {
        len = static_cast<int32_t>(strlen(text));
    }
    XgHandle focus = XG_HANDLE_NULL;
    XgImeState before = XG_IME_IDLE;
    {
        InputState& st = xgui::input::inputState();
        std::lock_guard<std::mutex> lock(st.mutex);
        ImeSession* session = nullptr;
        XG_PROPAGATE(findOrCreateSession(st, ctx, &session));
        if (session->caps == XG_IME_CAP_NONE) {
            return XG_INPUT_IME_UNSUPPORTED;
        }
        focus = session->focus;
        if (focus == XG_HANDLE_NULL) {
            return XG_INPUT_IME_REJECTED;  /* 无投递路径 ⇒ 拒绝，不静默丢文本 */
        }
        before = session->state;
        if (session->state == XG_IME_COMPOSING) {
            session->state = XG_IME_COMMITTING;
        }
    }

    XgEvent ev;
    XG_PROPAGATE(XgEvent_Init(&ev, XG_EVENT_IME_COMMIT, focus));
    ev.u.ime.flags = XG_IME_FLAG_HAS_TEXT | XG_IME_FLAG_COMMITTING;
    ev.u.ime.textBytes = static_cast<uint32_t>(len);
    ev.u.ime.composingBytes = 0u;
    XG_PROPAGATE(xgui::input::attachSidecar(&ev, text, static_cast<uint32_t>(len)));
    const XgStatus posted = xgui::input::postEvent(focus, &ev, XG_POST_DEFAULT);
    if (posted != XG_OK) {
        xgui::input::releaseSidecar(&ev);
        /* 投递失败 ⇒ 回滚状态（不留在"即将提交"的半截态） */
        InputState& st = xgui::input::inputState();
        std::lock_guard<std::mutex> lock(st.mutex);
        ImeSession* session = findSession(st, ctx);
        if (session != nullptr) {
            session->state = before;
        }
        return posted;
    }
    {
        InputState& st = xgui::input::inputState();
        std::lock_guard<std::mutex> lock(st.mutex);
        ImeSession* session = findSession(st, ctx);
        if (session != nullptr) {
            session->state = XG_IME_IDLE;  /* 提交后组合状态回到 IDLE */
            session->preedit.clear();
        }
    }
    return XG_OK;
}

XgStatus XgIme_Cancel(XgImeContext ctx) {
    if (ctx == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    XgHandle focus = XG_HANDLE_NULL;
    bool wasComposing = false;
    {
        InputState& st = xgui::input::inputState();
        std::lock_guard<std::mutex> lock(st.mutex);
        ImeSession* session = nullptr;
        XG_PROPAGATE(findOrCreateSession(st, ctx, &session));
        wasComposing = (session->state == XG_IME_COMPOSING);
        session->preedit.clear();
        session->cursorPos = 0;
        session->selectionLen = 0;
        if (session->state != XG_IME_SUSPENDED) {
            session->state = XG_IME_IDLE;
        }
        focus = session->focus;
    }
    if (wasComposing && focus != XG_HANDLE_NULL) {
        /* 从 COMPOSING 离开时必发一次空预编辑（否则上层残留预编辑幽灵文本） */
        XgEvent ev;
        if (XgEvent_Init(&ev, XG_EVENT_IME_PREEDIT, focus) == XG_OK) {
            ev.u.ime.flags = XG_IME_FLAG_HAS_PREEDIT;
            ev.u.ime.textBytes = 0u;
            ev.u.ime.composingBytes = 0u;
            (void)xgui::input::postEvent(focus, &ev, XG_POST_DEFAULT);
        }
    }
    return XG_OK;
}

XgStatus XgIme_SetFocus(XgImeContext ctx, XgHandle target) {
    if (ctx == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (target != XG_HANDLE_NULL && !xgui::input::isRegisteredTarget(target)) {
        return XG_BAD_PARAM;
    }
    XgHandle oldFocus = XG_HANDLE_NULL;
    {
        InputState& st = xgui::input::inputState();
        std::lock_guard<std::mutex> lock(st.mutex);
        ImeSession* session = nullptr;
        XG_PROPAGATE(findOrCreateSession(st, ctx, &session));
        oldFocus = session->focus;
        session->focus = target;
        if (target == XG_HANDLE_NULL) {
            /* 焦点丢失 ⇒ 挂起会话 */
            if (session->state != XG_IME_SUSPENDED) {
                session->state = XG_IME_SUSPENDED;
            }
        } else if (session->state == XG_IME_SUSPENDED) {
            session->state = XG_IME_IDLE;  /* 恢复 */
        }
    }
    if (oldFocus != target && target != XG_HANDLE_NULL) {
        XgEvent ev;
        if (XgEvent_Init(&ev, XG_EVENT_IME_CONTEXT_CHANGED, target) == XG_OK) {
            (void)xgui::input::postEvent(target, &ev, XG_POST_DEFAULT);
        }
    }
    return XG_OK;
}

XgStatus XgIme_SynthesizeText(const XgKeyEvent* keyEv, const char** out, int32_t* len) {
    if (keyEv == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (len != nullptr) {
        *len = 0;
    }
    return synthesize(keyEv, out, len);
}

/* ── 层内扩展点 ──────────────────────────────────────────────────────────── */

namespace xgui {
namespace input {

XgStatus imeSetPreedit(XgImeContext ctx, const char* text, int32_t len,
                       int32_t cursorPos, int32_t selectionLen) {
    if (ctx == XG_HANDLE_NULL || text == nullptr) {
        return XG_BAD_PARAM;
    }
    if (len < 0) {
        len = static_cast<int32_t>(strlen(text));
    }
    XgHandle focus = XG_HANDLE_NULL;
    {
        InputState& st = inputState();
        std::lock_guard<std::mutex> lock(st.mutex);
        ImeSession* session = nullptr;
        XG_PROPAGATE(findOrCreateSession(st, ctx, &session));
        session->preedit.assign(text, text + len);
        session->cursorPos = cursorPos;
        session->selectionLen = selectionLen;
        if (session->state != XG_IME_SUSPENDED) {
            session->state = XG_IME_COMPOSING;
        }
        focus = session->focus;
    }
    if (focus != XG_HANDLE_NULL) {
        XgEvent ev;
        XG_PROPAGATE(XgEvent_Init(&ev, XG_EVENT_IME_PREEDIT, focus));
        ev.u.ime.flags = XG_IME_FLAG_HAS_PREEDIT;
        ev.u.ime.textBytes = 0u;
        ev.u.ime.composingBytes = static_cast<uint32_t>(len);
        ev.u.ime.cursorPos = cursorPos;
        ev.u.ime.selectionLen = selectionLen;
        XG_PROPAGATE(attachSidecar(&ev, text, static_cast<uint32_t>(len)));
        const XgStatus posted = postEvent(focus, &ev, XG_POST_DEFAULT);
        if (posted != XG_OK) {
            releaseSidecar(&ev);
            return posted;
        }
    }
    return XG_OK;
}

XgStatus imeSetCaps(XgImeContext ctx, uint32_t caps) {
    if (ctx == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    InputState& st = inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    ImeSession* session = nullptr;
    XG_PROPAGATE(findOrCreateSession(st, ctx, &session));
    session->caps = caps;
    return XG_OK;
}

XgStatus imeDestroyContext(XgImeContext ctx) {
    if (ctx == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    InputState& st = inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    for (ImeSession& session : st.imeSessions) {
        if (session.ctx == ctx) {
            session.destroyed = true;
            session.preedit.clear();
            session.focus = XG_HANDLE_NULL;
            return XG_OK;
        }
    }
    return XG_NOT_FOUND;
}

}  // namespace input
}  // namespace xgui
