/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   IME.cpp
 *  模块:   input（L5 输入与事件） / ime（输入法会话）
 *  职责:   IME 会话状态机、预编辑串、提交注入、焦点切换与无 IME 的按键合成降级
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **预编辑串与已提交文本必须分离**：组合期间"预编辑"是尚未确定的文本，
 *      "已提交"才是确定内容。二者混在一个缓冲里 ⇒ 用户按退格时删掉了已提交的
 *      文本——这是中文输入最常见的缺陷来源。本层用两个独立缓冲杜绝此事。空预编辑
 *      ≠ 没有预编辑：预编辑串可为空串（表示"取消组合"），此时会话仍处于
 *      COMPOSING、`XgIme_AskPreedit` 返回 `XG_OK` 且 len=0；而"根本没有组合"
 *      （会话不在 COMPOSING）才返回 `XG_NOT_FOUND`。这两种语义必须区分。
 *
 *      **公共注入口不另写状态机**：`XgIme_SetPreedit`（平台 IME 后端 → 内核的
 *      唯一注入口）只是层内 `imeSetPreedit` 的公共封装——预编辑状态机仍然只有
 *      一份（两处状态机必然分叉 ⇒ 预编辑与提交不再分离）。能力位如实反映实际
 *      能力：本层没有候选列表 API（冻结面无候选口），也没有屏内候选窗 ⇒ 默认
 *      能力位不含 `XG_IME_CAP_CANDIDATE` 与 `XG_IME_CAP_ON_SCREEN`。上层据此
 *      隐藏对应入口，而不是等一个永远不会来的事件（03 篇 §10.4 的"降级必须
 *      显式"）。无 IME 时按合成降级：`XgIme_SynthesizeText` 用内核自带的
 *      键位-字符表把按键翻译成 UTF-8 文本——不依赖平台，跨平台行为一致且可测。
 *
 *      **死键要合成，不要"前缀 + 字母"**：平台（X11/Wayland/Windows）送来的是
 *      已合成的字符（é），降级路径拿到的只是前缀（´）⇒ 若不合成，用户看到的是
 *      "´e" 而不是 "é"。故死键键本次不产出字符，只把前缀挂起；下一个字符键到来
 *      时查表合成（´ + e ⇒ é）；查不到就原样补发前缀（不丢字符）。文本侧不碰
 *      L3：预编辑串与提交串以码点串（本层用 UTF-8 字节）表达，字形与排版是 L3
 *      的事；本层不调用 L3 的任何 API。返回值的所有权：`XgIme_AskPreedit` 与
 *      `XgIme_SynthesizeText` 返回的文本指针均为 borrowed（仅在当前调用栈内
 *      有效，调用方禁止释放）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、core/diag、input/ime、
 *          input/event、input/internal/inputcore（同层与向下）
 *  导出:   XgIme_AskState/AskPreedit/AskCaps/Commit/Cancel/SetFocus/SynthesizeText/
 *          SetPreedit
 *  不变量: 同一 IME 上下文至多一个会话；状态迁移只允许
 *          IDLE↔COMPOSING→COMMITTING→IDLE 与 →SUSPENDED→IDLE；
 *          预编辑串与已提交文本互不覆盖
 *  线程:   会话归属 UI 线程；状态表由互斥保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *      2026-10-21  rev2  死键合成：前缀挂起 + 下一个字符键查表合成（´+e ⇒ é）；
 *                       查不到则原样补发前缀（不丢字符）——修 tools/ime 的
 *                       DEAD_KEY_COMPOSITION 缺口（降级路径曾输出 "´e"）
 *      2026-10-22  rev3  新增公共导出 XgIme_SetPreedit（平台 IME 后端 → 内核的
 *                       注入口）：层内 imeSetPreedit 的公共封装（**不另写状态机**），
 *                       含空串 = 取消组合与焦点对象线程归属两条裁决
 *      2026-10-23  rev4  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *      2026-10-24  rev5  XgIme_AskPreedit / XgIme_SynthesizeText 的失败路径**不再
 *                      写出参**（AGENTS §3.2「失败不写出参」/ 01 篇 §6 出参语义表）
 *============================================================================*/
#include "Input/Internal/InputCore.h"

#include <string.h>

#include <mutex>
#include <string>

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

/// 死键合成表（死键前缀 + 基础字母 → 预组合字符）。
///
/// **为什么要有它**：平台（X11/Wayland/Windows）通常直接送来**已合成**的字符；
/// 降级路径（按键合成）拿到的只是**前缀**（如 ´）⇒ 不合成的话用户看到的是
/// "´e" 而不是 "é"（IME.h 契约："降级路径必须覆盖基本拉丁输入"）。
///
/// **覆盖范围**：常用拉丁死键（尖音符/重音符/抑扬符/波浪号/分音符/尾音符/车
/// 角符）× 西/法/德/北欧常用字母。**未登记的组合一律不合成**（退化为"前缀 +
/// 字母"原样输出 ⇒ 绝不吞字符）。
struct DeadKeyEntry {
    const char* prefix;   ///< 死键前缀（UTF-8）
    const char* base;     ///< 基础字母（UTF-8；单字节 ASCII）
    const char* composed; ///< 合成结果（UTF-8）
};

constexpr DeadKeyEntry kDeadKeys[] = {
    /* 尖音符 ´（U+00B4） */
    {"\xC2\xB4", "a", "\xC3\xA1"},  /* á */
    {"\xC2\xB4", "e", "\xC3\xA9"},  /* é */
    {"\xC2\xB4", "i", "\xC3\xAD"},  /* í */
    {"\xC2\xB4", "o", "\xC3\xB3"},  /* ó */
    {"\xC2\xB4", "u", "\xC3\xBA"},  /* ú */
    {"\xC2\xB4", "y", "\xC3\xBD"},  /* ý */
    {"\xC2\xB4", "c", "\xC3\xA7"},  /* ç */
    {"\xC2\xB4", "n", "\xC3\xB1"},  /* ñ */
    {"\xC2\xB4", "s", "\xC5\xA1"},  /* š */
    {"\xC2\xB4", "z", "\xC5\xBE"},  /* ž */
    /* 重音符 `（U+0060） */
    {"`", "a", "\xC3\xA0"},  /* à */
    {"`", "e", "\xC3\xA8"},  /* è */
    {"`", "i", "\xC3\xAC"},  /* ì */
    {"`", "o", "\xC3\xB2"},  /* ò */
    {"`", "u", "\xC3\xB9"},  /* ù */
    /* 抑扬符 ^（U+005E） */
    {"^", "a", "\xC3\xA2"},  /* â */
    {"^", "e", "\xC3\xAA"},  /* ê */
    {"^", "i", "\xC3\xAE"},  /* î */
    {"^", "o", "\xC3\xB4"},  /* ô */
    {"^", "u", "\xC3\xBB"},  /* û */
    /* 波浪号 ~（U+007E） */
    {"~", "a", "\xC3\xA3"},      /* ã */
    {"~", "e", "\xE1\xBA\xBD"},  /* ẽ */
    {"~", "i", "\xC4\xA9"},      /* ĩ */
    {"~", "o", "\xC3\xB5"},      /* õ */
    {"~", "u", "\xC5\xA9"},      /* ũ */
    {"~", "n", "\xC3\xB1"},      /* ñ */
    /* 分音符 ¨（U+00A8） */
    {"\xC2\xA8", "a", "\xC3\xA4"},  /* ä */
    {"\xC2\xA8", "e", "\xC3\xAB"},  /* ë */
    {"\xC2\xA8", "i", "\xC3\xAF"},  /* ï */
    {"\xC2\xA8", "o", "\xC3\xB6"},  /* ö */
    {"\xC2\xA8", "u", "\xC3\xBC"},  /* ü */
    {"\xC2\xA8", "y", "\xC3\xBF"},  /* ÿ */
    /* 尾音符 ¸（U+00B8） */
    {"\xC2\xB8", "c", "\xC3\xA7"},  /* ç */
    /* 车角符 ˇ（U+02C7） */
    {"\xC2\x87", "c", "\xC4\x8D"},  /* č */
    {"\xC2\x87", "d", "\xC4\x8F"},  /* ď */
    {"\xC2\x87", "e", "\xC4\x9B"},  /* ě */
    {"\xC2\x87", "n", "\xC5\x88"},  /* ň */
    {"\xC2\x87", "r", "\xC5\x99"},  /* ř */
    {"\xC2\x87", "s", "\xC5\xA1"},  /* š */
    {"\xC2\x87", "t", "\xC5\xA5"},  /* ť */
    {"\xC2\x87", "z", "\xC5\xBE"},  /* ž */
};

/// 死键的挂起状态（**进程级**：降级路径的死键没有会话上下文可挂靠）。
///
/// **为什么进程级**：`XgIme_SynthesizeText` 的签名里没有 IME 上下文 ⇒ 死键前缀
/// 只能挂在进程级的输入状态上（与 `InputState` 同级）。
struct DeadKeyState {
    std::mutex mutex;      ///< 保护下列字段
    std::string prefix;    ///< 待合成的死键前缀（空 = 无挂起）
    std::string composed;  ///< 产出缓冲（**借出指针的持有者**；借用期 = 本次调用栈）
};

/// 取进程级死键状态（函数内静态 ⇒ 无文件作用域可变状态）。
DeadKeyState& deadKeyState() {
    static DeadKeyState instance;
    return instance;
}

/// 查死键合成表（死键前缀 + 基础字母 → 预组合字符）。
///
/// @param[in]  prefix   死键前缀（UTF-8）。
/// @param[in]  base     基础字符（UTF-8）。
/// @param[out] out      合成结果（UTF-8；未命中时不写）。
/// @return true = 命中合成表。
bool composeDeadKey(const char* prefix, const char* base, std::string* out) {
    for (const DeadKeyEntry& entry : kDeadKeys) {
        if (strcmp(entry.prefix, prefix) == 0 && strcmp(entry.base, base) == 0) {
            out->assign(entry.composed);
            return true;
        }
    }
    return false;
}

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

/// 校验 IME 调用方所在线程（**调用方须未持锁**）。
///
/// **为什么以"焦点对象的亲和线程"为准**：IME 会话本身没有归属线程字段，而预编辑
/// 事件最终要投递给**焦点对象**——调用方若不在焦点对象的线程上，事件会被挂到
/// 错误的线程桶（`pumpQueue` 按归属线程过滤 ⇒ UI 线程永远收不到）⇒ 必须**响亮
/// 拒绝**（XG_WRONG_THREAD），而不是"投递成功但没人收"的静默丢失。
///
/// @param[in] ctx IME 上下文句柄。
/// @return XG_OK 线程合法（无焦点 / 焦点未登记处理器 ⇒ 无线程约束）；
///         XG_WRONG_THREAD 调用方不在焦点对象的线程上。
XgStatus checkImeThread(XgImeContext ctx) {
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    ImeSession* session = findSession(st, ctx);
    if (session == nullptr || session->focus == XG_HANDLE_NULL) {
        return XG_OK;
    }
    auto it = st.handlers.find(session->focus);
    if (it == st.handlers.end()) {
        return XG_OK;  /* 焦点未登记处理器 ⇒ 无亲和信息 */
    }
    return (it->second.affinity == XgThread_Current()) ? XG_OK : XG_WRONG_THREAD;
}

/// 产出文本：若有挂起的死键前缀 ⇒ 先尝试合成。
///
/// **合成成功** ⇒ 输出预组合字符（"é" 2 字节，而不是 "´e" 3 字节）；
/// **合成不成** ⇒ **原样补发前缀**再输出基础字符（绝不吞字符 ⇒ 未登记的组合
/// 仍然可见，只是没被合成）。
///
/// @param[in]  base    基础字符（UTF-8）。
/// @param[in]  baseLen 基础字符字节数。
/// @param[out] out     产出文本（**borrowed**：仅在本次调用栈内有效）。
/// @param[out] len     产出字节数（可空）。
/// @return XG_OK 成功。
XgStatus emitText(const char* base, int32_t baseLen, const char** out, int32_t* len) {
    DeadKeyState& state = deadKeyState();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (state.prefix.empty()) {
        state.composed.assign(base, static_cast<size_t>(baseLen));
    } else {
        std::string composed;
        if (composeDeadKey(state.prefix.c_str(), base, &composed)) {
            state.composed = composed;
        } else {
            state.composed.assign(state.prefix);
            state.composed.append(base, static_cast<size_t>(baseLen));
        }
        state.prefix.clear();
    }
    *out = state.composed.c_str();
    if (len != nullptr) {
        *len = static_cast<int32_t>(state.composed.size());
    }
    return XG_OK;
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
        /* 死键：文本区携带的是组合前缀（重音符号）。
         * ⚠ **本次不产出字符**：死键的正确行为是"**前缀挂起 + 与下一个字母合成**"
         *   （平台送来的是已合成字符，降级路径拿到的只是前缀 ⇒ 不合成的话用户看到
         *   的是 "´e" 而不是 "é"）。前缀挂起到下一个字符键：合成成功则输出预组合
         *   字符，合成不成则原样补发前缀（不丢字符）。 */
        if (keyEv->text[0] == '\0') {
            return XG_NOT_FOUND;
        }
        DeadKeyState& state = deadKeyState();
        std::lock_guard<std::mutex> lock(state.mutex);
        state.prefix.assign(keyEv->text);
        state.composed.clear();
        *out = state.composed.c_str();  /* 借出：本次不产出字符（len = 0） */
        if (len != nullptr) {
            *len = 0;
        }
        return XG_OK;
    }
    const bool shifted = (mods & (XG_MODIFIER_SHIFT | XG_MODIFIER_CAPS_LOCK)) != 0u;
    const uint32_t key = keyEv->key;
    char base[8] = {0};
    int32_t baseLen = 0;
    if (key >= static_cast<uint32_t>(XG_KEY_A) && key <= static_cast<uint32_t>(XG_KEY_Z)) {
        const uint32_t index = key - static_cast<uint32_t>(XG_KEY_A);
        base[0] = shifted ? kUpper[index][0] : kLower[index][0];
        baseLen = 1;
    } else if (key >= static_cast<uint32_t>(XG_KEY_0) && key <= static_cast<uint32_t>(XG_KEY_9)) {
        const uint32_t index = key - static_cast<uint32_t>(XG_KEY_0);
        base[0] = (shifted && (mods & XG_MODIFIER_SHIFT) != 0u) ? kShiftDigit[index][0]
                                                              : kDigit[index][0];
        baseLen = 1;
    } else {
        switch (key) {
            case XG_KEY_SPACE:
                base[0] = ' ';
                break;
            case XG_KEY_ENTER:
                base[0] = '\r';
                break;
            case XG_KEY_TAB:
                base[0] = '\t';
                break;
            case XG_KEY_BACKSPACE:
                base[0] = '\b';
                break;
            default:
                return XG_NOT_FOUND;
        }
        baseLen = 1;
    }
    return emitText(base, baseLen, out, len);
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
    /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6）：不预置 *len = 0
     *   ⇒ XG_NOT_FOUND（当前无组合）路径上 len 保持调用方原值。
     *   注：**成功**路径上 len=0 仍合法（空串表示"取消组合"，见公共面 @note）。 */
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
    /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6）：不预置 *len = 0
     *   ⇒ synthesize() 失败（XG_BAD_PARAM / XG_NOT_FOUND）时 len 保持调用方原值。 */
    return synthesize(keyEv, out, len);
}

/* ── 公共注入口：预编辑串 ────────────────────────────────────────────────── */

XgStatus XgIme_SetPreedit(XgImeContext ctx, const char* text, int32_t len) {
    /* ① 参数校验：len 是**字节数**（不含结尾 NUL）⇒ < 0 非法（层内口那套
     *    "按 NUL 结尾推算长度"的语义**不在公共面暴露**——公共面要显式长度）。 */
    if (ctx == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (len < 0) {
        return XG_BAD_PARAM;
    }
    if (text == nullptr && len != 0) {
        return XG_BAD_PARAM;
    }

    /* ② 线程裁决：预编辑事件要投递给焦点对象 ⇒ 调用方必须在它的线程上。 */
    XG_PROPAGATE(checkImeThread(ctx));

    /* ③ 空串 / 空指针 ⇒ **取消组合**（IME.h 顶部的平台契约："传空串表示取消
     *    预编辑"，不是"预编辑为空文本"——两种语义必须区分）。 */
    if (text == nullptr || len == 0) {
        return XgIme_Cancel(ctx);
    }

    /* ④ 注入：复用**层内唯一的状态机入口**（本导出只是它的公共封装，**不另写
     *    一份状态机**）。公共面没有光标参数 ⇒ 光标落在预编辑串末尾（字节偏移
     *    = len）、选区为空——这是平台不报光标时的通行默认值。 */
    return xgui::input::imeSetPreedit(ctx, text, len, len, 0);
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
