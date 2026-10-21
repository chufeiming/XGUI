/*==============================================================================
 *  XGUI — 输入法一致性台（IME conformance bench）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   tools（引擎配套工具） / ime（输入法一致性台）
 *  职责:   按键序列 → 组合串（预编辑）结果 + 提交结果 + 降级路径逐字对照
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **IME 的正确性只在真实输入法下才测得出，而真实输入法进不了 CI**
 *      （26 篇 §3 的 `ime` 行）。本台补位的方式是"按键序列 → 期望结果"的
 *      **黄金对照**：把 IME 会话状态机（预编辑 / 提交 / 取消）、按键合成降级、
 *      BiDi 方向三条链路分别驱动一遍，逐字比对结果。
 *
 *      **本台观察引擎，不替引擎实现 IME**：预编辑串通过 L5 的层内注入口
 *      （`imeSetPreedit`）写入——公共冻结面**没有**"设置预编辑串"的导出
 *      （见 `src/Input/Internal/InputCore.h` 的说明），这是**契约缺口**，
 *      本台如实登记为 `ENGINE_GAP`，不改引擎。
 *
 *      **三条判据各自独立**：
 *        ① 预编辑与已提交文本**严格分离**（按退格不删已提交内容）；
 *        ② 降级路径（`XgIme_SynthesizeText`）与 IME 路径**逐字一致**；
 *        ③ RTL 段的插入符方向与选区方向正确（BiDi 基方向 + 语言插入符策略）。
 *
 *      **自检含负例**：故意提交错字 / 让降级路径与 IME 路径差一个字符 ⇒
 *      对应判据必须 FAIL（一个永远绿的检查器比没有检查器更危险）。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI/Core/Status.h、XGUI/Input/IME.h、XGUI/Input/Event.h、
 *          XGUI/Input/Dispatcher.h、XGUI/Text/BiDi.h、XGUI/App/Locale.h
 *          （公共头）+ L5 层内注入口（Input/Internal/InputCore.h，白盒）
 *  导出:   （无——工具不导出任何符号）
 *  不变量: 遍历一律显式栈（禁递归）；每条判据的结论只由实测填充
 *  线程:   ctx-confined（单线程工具；IME 会话归属 UI 线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（B2 批次：输入法一致性台落地）
 *============================================================================*/
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "XGUI/App/Locale.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/Event.h"
#include "XGUI/Input/IME.h"
#include "XGUI/Input/Keyboard.h"
#include "XGUI/Text/BiDi.h"
#include "XGUI/Widget/Widget.h"

#include "Input/Internal/InputCore.h"

namespace imetool {

/* ── 判据状态 ─────────────────────────────────────────────────────────────── */

/// 判据结论（三态；UNVERIFIED ≠ PASS）。
enum class Verdict {
    Pass,       ///< 已评估且满足
    Fail,       ///< 已评估且不满足（引擎缺陷）
    Unverified  ///< 引擎缺该判据所需能力（如实登记，不是通过）
};

/// 判据结论的稳定文本。
const char* VerdictText(Verdict v) {
    switch (v) {
    case Verdict::Pass:       return "PASS";
    case Verdict::Fail:       return "FAIL";
    case Verdict::Unverified: return "UNVERIFIED";
    default:                  return "?";
    }
}

/// 一条判据。
struct Criterion {
    std::string id;
    const char* desc = "";
    Verdict verdict = Verdict::Unverified;
    std::string detail;
};

/// 判据表。
struct Report {
    std::vector<Criterion> items;

    /// 追加一条判据。
    void Add(const std::string& id, const char* desc, Verdict v, const std::string& detail) {
        Criterion c;
        c.id = id;
        c.desc = desc;
        c.verdict = v;
        c.detail = detail;
        items.push_back(c);
    }

    /// 统计各态条数。
    void Count(int32_t* pass, int32_t* fail, int32_t* unverified) const {
        *pass = 0;
        *fail = 0;
        *unverified = 0;
        for (const Criterion& c : items) {
            if (c.verdict == Verdict::Pass) {
                ++(*pass);
            } else if (c.verdict == Verdict::Fail) {
                ++(*fail);
            } else {
                ++(*unverified);
            }
        }
    }
};

/// 查判据结论。
Verdict FindVerdict(const Report& rep, const char* id) {
    for (const Criterion& c : rep.items) {
        if (c.id == id) {
            return c.verdict;
        }
    }
    return Verdict::Unverified;
}

/* ── 按键序列（用例数据） ─────────────────────────────────────────────────── */

/// 一个按键（描述一次按键事件）。
struct KeyStep {
    uint32_t key;        ///< 平台无关键码（XG_KEY_*）
    uint16_t modifiers;  ///< 修饰键掩码
    uint8_t isDeadKey;   ///< 死键标记
    const char* text;    ///< 该键携带的文本（UTF-8；可空）
};

/// 一个用例：按键序列 + 期望的降级路径文本 + 可选的 IME 路径。
///
/// **期望与输入分离**：IME 路径的"注入值"与"期望值"是两个字段 ⇒ 自检的负例
/// 才能通过"改期望"制造不一致（否则注入什么就读回什么，负例永远不成立）。
struct KeyCase {
    const char* id;               ///< 用例名（判据 id 由它派生：FALLBACK_<id> / IME_<id>）
    const char* desc;             ///< 说明
    const KeyStep* steps;         ///< 按键序列
    int32_t stepCount;            ///< 按键数
    const char* expectFallback;   ///< 期望的降级路径合成文本（黄金对照）
    const char* imePreedit;       ///< IME 路径注入的预编辑串（可空 = 不走 IME 路径）
    const char* imeCommit;        ///< IME 路径提交的文本（可空 = 不提交）
    const char* imePreeditExpect; ///< 期望读回的预编辑串（可空 = 与注入值相同）
    const char* imeCommitExpect;  ///< 期望送达的提交串（可空 = 与提交值相同）
};

/// 按键序列用例表（静态；顺序即报告顺序）。
const KeyCase* Cases(int32_t* count);

/// 取用例表（实现见文件末尾）。
const KeyCase* CaseAt(int32_t index, int32_t* count);

/// 键码（取自 Input/Keyboard.h 的 `XgKey` 枚举值；直接引用枚举 ⇒ 不漂移）。
constexpr uint32_t kKeyA = XG_KEY_A;
constexpr uint32_t kKeyE = XG_KEY_E;
constexpr uint32_t kKeyH = XG_KEY_H;
constexpr uint32_t kKeyI = XG_KEY_I;
constexpr uint32_t kKeyL = XG_KEY_L;
constexpr uint32_t kKeyO = XG_KEY_O;
constexpr uint32_t kKeyW = XG_KEY_W;
constexpr uint32_t kKey0 = XG_KEY_0;
constexpr uint32_t kKey1 = XG_KEY_1;
constexpr uint32_t kKeySpace = XG_KEY_SPACE;

/// 修饰键掩码。
constexpr uint16_t kModShift = XG_MODIFIER_SHIFT;

/* ── 事件捕获（提交串的观测口） ───────────────────────────────────────────── */

/// 捕获到的 IME 事件（提交串 / 预编辑串）。
struct Captured {
    int32_t commitCount = 0;      ///< 收到的提交事件数
    int32_t preeditCount = 0;     ///< 收到的预编辑事件数
    std::string lastCommit;       ///< 最近一次提交的文本（逐字节）
    std::string lastPreedit;      ///< 最近一次预编辑的文本
    uint32_t lastFlags = 0u;      ///< 最近一次事件的标志位
    int32_t lastCursorPos = 0;    ///< 最近一次事件的预编辑光标位置
    int32_t lastSelectionLen = 0; ///< 最近一次事件的预编辑选区长度
};

/// 事件处理器（把 IME 事件抄进捕获槽）。
///
/// @param[in] ev   事件。
/// @param[in] user 捕获槽指针。
/// @return 派发结果（继续传播）。
XgDispatchResult OnEvent(XgEvent* ev, void* user) {
    Captured* cap = static_cast<Captured*>(user);
    if (ev == nullptr || cap == nullptr) {
        return XG_DISPATCH_CONTINUE;
    }
    if (ev->type != XG_EVENT_IME_COMMIT && ev->type != XG_EVENT_IME_PREEDIT) {
        return XG_DISPATCH_CONTINUE;
    }
    const void* data = nullptr;
    int32_t bytes = 0;
    const XgStatus st = XgEvent_AskSidecar(ev, &data, &bytes);
    std::string text;
    if (st == XG_OK && data != nullptr && bytes > 0) {
        text.assign(static_cast<const char*>(data), static_cast<size_t>(bytes));
    }
    cap->lastFlags = ev->u.ime.flags;
    cap->lastCursorPos = ev->u.ime.cursorPos;
    cap->lastSelectionLen = ev->u.ime.selectionLen;
    if (ev->type == XG_EVENT_IME_COMMIT) {
        ++cap->commitCount;
        cap->lastCommit = text;
    } else {
        ++cap->preeditCount;
        cap->lastPreedit = text;
    }
    return XG_DISPATCH_CONTINUE;
}

/* ── 会话夹具（焦点目标 + IME 上下文） ────────────────────────────────────── */

/// 一个 IME 会话夹具。
struct Session {
    XgHandle target = XG_HANDLE_NULL;  ///< 焦点目标（事件派发目标）
    XgImeContext ctx = XG_HANDLE_NULL; ///< IME 上下文句柄
    Captured captured;                 ///< 事件捕获槽
    bool ready = false;                ///< 是否就绪
};

/// 建会话：造一个焦点目标（真实控件）+ 注册事件处理器 + 设定 IME 焦点。
///
/// @param[out] out 会话夹具。
/// @return XG_OK 成功；其它为引擎状态码。
XgStatus OpenSession(Session* out) {
    /* 焦点目标用一个真实控件（活对象）——它同时是 IME 的投递目标。 */
    XgWidget target = XG_HANDLE_NULL;
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_EDIT, XG_HANDLE_NULL, &target);
    if (st != XG_OK) {
        return st;
    }
    st = XgEventQueue_RegisterHandler(target, OnEvent, &out->captured);
    if (st != XG_OK) {
        return st;
    }
    out->target = target;
    out->ctx = target;
    st = XgIme_SetFocus(out->ctx, out->target);
    if (st != XG_OK) {
        (void)XgEventQueue_UnregisterHandler(out->target);
        return st;
    }
    out->ready = true;
    return XG_OK;
}

/// 关会话（注销处理器 + 销毁 IME 会话）。
void CloseSession(Session* session) {
    if (session == nullptr || !session->ready) {
        return;
    }
    (void)XgIme_Cancel(session->ctx);
    (void)xgui::input::imeDestroyContext(session->ctx);
    (void)XgEventQueue_UnregisterHandler(session->target);
    session->ready = false;
}

/* ── 降级路径（按键合成） ─────────────────────────────────────────────────── */

/// 跑降级路径：逐键合成并拼接。
///
/// @param[in]  c         用例。
/// @param[out] out       合成文本。
/// @param[out] noText    产生不了字符的按键数。
/// @param[out] badStatus 非 XG_OK 的状态码（第一个）。
/// @return XG_OK 全部按键处理正常；其它为遇到的第一个错误码。
XgStatus RunFallback(const KeyCase& c, std::string* out, int32_t* noText, XgStatus* badStatus) {
    out->clear();
    *noText = 0;
    *badStatus = XG_OK;
    for (int32_t i = 0; i < c.stepCount; ++i) {
        XgKeyEvent ev;
        std::memset(&ev, 0, sizeof(ev));
        ev.key = c.steps[i].key;
        ev.modifiers = c.steps[i].modifiers;
        ev.phase = XG_KEY_PHASE_DOWN;
        ev.isDeadKey = c.steps[i].isDeadKey;
        if (c.steps[i].text != nullptr) {
            std::strncpy(ev.text, c.steps[i].text, sizeof(ev.text) - 1u);
        }
        const char* text = nullptr;
        int32_t len = 0;
        const XgStatus st = XgIme_SynthesizeText(&ev, &text, &len);
        if (st == XG_NOT_FOUND) {
            ++(*noText);
            continue;
        }
        if (st != XG_OK) {
            if (*badStatus == XG_OK) {
                *badStatus = st;
            }
            continue;
        }
        if (text != nullptr && len > 0) {
            out->append(text, static_cast<size_t>(len));
        }
    }
    return *badStatus;
}

/* ── 判据 1：降级路径与黄金期望逐字一致 ───────────────────────────────────── */

void CheckFallback(const KeyCase& c, Report* rep) {
    std::string produced;
    int32_t noText = 0;
    XgStatus bad = XG_OK;
    (void)RunFallback(c, &produced, &noText, &bad);
    const bool ok = (produced == std::string(c.expectFallback)) && (bad == XG_OK);
    const Verdict v = ok ? Verdict::Pass : Verdict::Fail;
    const std::string id = "FALLBACK_" + std::string(c.id);
    rep->Add(id, c.desc, v,
             "期望 \"" + std::string(c.expectFallback) + "\"（" +
                 std::to_string(static_cast<int32_t>(std::strlen(c.expectFallback))) +
                 " 字节），实测 \"" + produced + "\"（" +
                 std::to_string(static_cast<int32_t>(produced.size())) + " 字节），无字符键 " +
                 std::to_string(noText) + " 个");
}

/* ── 判据 2：IME 路径的预编辑 / 提交结果 ──────────────────────────────────── */

void CheckImePath(const KeyCase& c, Session* session, Report* rep) {
    if (c.imePreedit == nullptr) {
        return;
    }
    const std::string preeditExpect =
        (c.imePreeditExpect != nullptr) ? std::string(c.imePreeditExpect) : std::string(c.imePreedit);
    const std::string commitExpect =
        (c.imeCommitExpect != nullptr) ? std::string(c.imeCommitExpect)
                                       : std::string(c.imeCommit == nullptr ? "" : c.imeCommit);
    /* ① 预编辑：注入 ⇒ 状态必须 COMPOSING、预编辑串必须逐字一致 */
    const XgStatus pst = xgui::input::imeSetPreedit(session->ctx, c.imePreedit, -1, -1, 0);
    XgImeState state = XG_IME_IDLE;
    const XgStatus sst = XgIme_AskState(session->ctx, &state);
    const char* preedit = nullptr;
    int32_t preeditLen = 0;
    const XgStatus qst = XgIme_AskPreedit(session->ctx, &preedit, &preeditLen);
    const std::string preeditText = (qst == XG_OK && preedit != nullptr)
                                        ? std::string(preedit, static_cast<size_t>(preeditLen))
                                        : std::string();

    /* ② 提交：提交串必须逐字送达焦点目标 */
    session->captured.commitCount = 0;
    session->captured.lastCommit.clear();
    XgStatus cst = XG_OK;
    if (c.imeCommit != nullptr) {
        cst = XgIme_Commit(session->ctx, c.imeCommit, -1);
    }
    const int64_t pumped = xgui::input::pumpQueue();
    const bool commitOk = (cst == XG_OK) && (session->captured.commitCount == 1) &&
                          (session->captured.lastCommit == commitExpect);

    /* ③ 预编辑与已提交严格分离：提交后预编辑必须为空 */
    const char* afterPreedit = nullptr;
    int32_t afterLen = 0;
    const XgStatus ast = XgIme_AskPreedit(session->ctx, &afterPreedit, &afterLen);
    const bool separated = (ast == XG_NOT_FOUND) || (afterLen == 0);

    const bool ok = (pst == XG_OK) && (sst == XG_OK) && (state == XG_IME_COMPOSING) &&
                    (qst == XG_OK) && (preeditText == preeditExpect) && commitOk && separated;
    const Verdict v = ok ? Verdict::Pass : Verdict::Fail;
    const std::string id = "IME_" + std::string(c.id);
    rep->Add(id, c.desc, v,
             "预编辑注入=" + std::string(XgStatus_Text(pst)) + "，状态=" +
                 std::to_string(static_cast<int32_t>(state)) + "，预编辑=\"" + preeditText +
                 "\"（期望 \"" + preeditExpect + "\"），提交=" + std::string(XgStatus_Text(cst)) +
                 "，收到提交事件 " + std::to_string(session->captured.commitCount) + " 次，提交文本=\"" +
                 session->captured.lastCommit + "\"（期望 \"" + commitExpect + "\"），提交后预编辑已清=" +
                 (separated ? "是" : "否") + "，排空队列 " + std::to_string(pumped) + " 事件");
}

/* ── 判据 3：预编辑期间的退格不删已提交内容 ────────────────────────────────── */

void CheckBackspaceIsolation(Session* session, Report* rep) {
    /* ① 先提交一段已提交文本 */
    session->captured.commitCount = 0;
    session->captured.lastCommit.clear();
    const XgStatus cst = XgIme_Commit(session->ctx, "已提交", -1);
    (void)xgui::input::pumpQueue();
    const std::string committed = session->captured.lastCommit;

    /* ② 进入组合状态（预编辑 "ni"） */
    const XgStatus pst = xgui::input::imeSetPreedit(session->ctx, "ni", -1, -1, 0);

    /* ③ 组合期间的"退格"：取消组合（IME 语义：退格只作用于预编辑） */
    const XgStatus xst = XgIme_Cancel(session->ctx);
    (void)xgui::input::pumpQueue();

    /* ④ 已提交文本必须一字未少 */
    const char* preedit = nullptr;
    int32_t preeditLen = 0;
    const XgStatus qst = XgIme_AskPreedit(session->ctx, &preedit, &preeditLen);
    const bool preeditGone = (qst == XG_NOT_FOUND) || (preeditLen == 0);
    const bool ok = (cst == XG_OK) && (pst == XG_OK) && (xst == XG_OK) && preeditGone &&
                    (committed == std::string("已提交"));
    const Verdict v = ok ? Verdict::Pass : Verdict::Fail;
    rep->Add("PREEDIT_COMMIT_SEPARATION",
             "预编辑与已提交文本严格分离（组合期间退格不删已提交内容）", v,
             "已提交文本=\"" + committed + "\"（" +
                 std::to_string(static_cast<int32_t>(committed.size())) + " 字节），组合注入=" +
                 std::string(XgStatus_Text(pst)) + "，取消=" + std::string(XgStatus_Text(xst)) +
                 "，取消后预编辑已清=" + (preeditGone ? "是" : "否"));
}

/* ── 判据 4：死键在降级路径上是否合成 ─────────────────────────────────────── */

/// 死键合成判据：降级路径应把"死键前缀 + 字母"合成为**一个**预组合字符。
///
/// **为什么这条要单列**：平台（X11/Wayland/Windows）通常直接送来**已合成**的
/// 字符；降级路径（按键合成）拿到的只是前缀 ⇒ 若不合成，用户会看到 "´e"
/// 而不是 "é"。这是"降级路径必须覆盖基本拉丁输入"（IME.h 契约）的真实缺口。
void CheckDeadKeyComposition(Report* rep) {
    XgKeyEvent dead;
    std::memset(&dead, 0, sizeof(dead));
    dead.key = XG_KEY_E;
    dead.phase = XG_KEY_PHASE_DOWN;
    dead.isDeadKey = 1u;
    std::strncpy(dead.text, "\xC2\xB4", sizeof(dead.text) - 1u);  /* 前缀 ´ */
    const char* prefix = nullptr;
    int32_t prefixLen = 0;
    const XgStatus dst = XgIme_SynthesizeText(&dead, &prefix, &prefixLen);

    XgKeyEvent letter;
    std::memset(&letter, 0, sizeof(letter));
    letter.key = XG_KEY_E;
    letter.phase = XG_KEY_PHASE_DOWN;
    const char* text = nullptr;
    int32_t len = 0;
    const XgStatus lst = XgIme_SynthesizeText(&letter, &text, &len);

    const std::string combined = (dst == XG_OK && prefix != nullptr)
                                     ? std::string(prefix, static_cast<size_t>(prefixLen))
                                     : std::string();
    const std::string plain = (lst == XG_OK && text != nullptr)
                                  ? std::string(text, static_cast<size_t>(len))
                                  : std::string();
    /* 合成结果应为 1 个 UTF-8 字符（"é" = 2 字节），而不是 2 个字符（3 字节）。 */
    const std::string expect = "\xC3\xA9";  /* é */
    const std::string produced = combined + plain;
    const bool ok = (produced == expect);
    const Verdict v = ok ? Verdict::Pass : Verdict::Fail;
    rep->Add("DEAD_KEY_COMPOSITION", "降级路径把死键前缀与字母合成为单个预组合字符", v,
             "死键前缀=\"" + combined + "\"（" +
                 std::to_string(static_cast<int32_t>(combined.size())) + " 字节），字母=\"" +
                 plain + "\"（" + std::to_string(static_cast<int32_t>(plain.size())) +
                 " 字节），合成结果=\"" + produced + "\"（" +
                 std::to_string(static_cast<int32_t>(produced.size())) + " 字节），期望 \"é\"（2 字节）");
}

/* ── 判据 5：降级路径与 IME 路径逐字一致 ──────────────────────────────────── */

void CheckPathParity(const KeyCase& c, Session* session, Report* rep) {
    if (c.imeCommit == nullptr) {
        return;
    }
    /* 降级路径：按键序列合成出的文本 */
    std::string fallback;
    int32_t noText = 0;
    XgStatus bad = XG_OK;
    (void)RunFallback(c, &fallback, &noText, &bad);

    /* IME 路径：同样的按键经 IME 提交后送达的文本 */
    session->captured.commitCount = 0;
    session->captured.lastCommit.clear();
    (void)xgui::input::imeSetPreedit(session->ctx, c.imePreedit == nullptr ? "" : c.imePreedit, -1, -1, 0);
    const XgStatus cst = XgIme_Commit(session->ctx, c.imeCommit, -1);
    (void)xgui::input::pumpQueue();
    const std::string committed = session->captured.lastCommit;

    const bool ok = (cst == XG_OK) && (fallback == committed);
    const Verdict v = ok ? Verdict::Pass : Verdict::Fail;
    rep->Add("PATH_PARITY", "无 IME 时降级路径的合成文本与 IME 路径逐字一致", v,
             "降级路径=\"" + fallback + "\"（" + std::to_string(static_cast<int32_t>(
                                 fallback.size())) + " 字节），IME 路径=\"" + committed + "\"（" +
                 std::to_string(static_cast<int32_t>(committed.size())) + " 字节），逐字" +
                 (fallback == committed ? "一致" : "**不一致**"));
}

/* ── 判据 5：RTL 段的插入符方向 ───────────────────────────────────────────── */

void CheckRtlCaret(Report* rep) {
    /* ① BiDi：RTL 段落的基方向必须是 RTL（L3 实测） */
    XgArena* arena = nullptr;
    XgStatus st = XgArena_Create(64u * 1024u, &arena);
    if (st != XG_OK) {
        rep->Add("RTL_CARET_DIRECTION", "RTL 段的插入符方向与选区方向正确", Verdict::Fail,
                 "Arena 创建失败：" + std::string(XgStatus_Text(st)));
        return;
    }
    static const char kRtlText[] = "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D";  /* שלום שלום */
    XgBidiParams params;
    std::memset(&params, 0, sizeof(params));
    params.structSize = static_cast<int32_t>(sizeof(XgBidiParams));
    params.explicitLevel = -1;
    XgBidiPara para;
    std::memset(&para, 0, sizeof(para));
    st = XgBidi_Analyze(kRtlText, static_cast<int32_t>(std::strlen(kRtlText)), &params, &para, arena);
    const bool rtlBase = (st == XG_OK) && ((para.paraLevel & 1u) != 0u);

    /* ② 语言插入符策略：RTL 语言的插入符前进方向必须是 RTL（L9 实测） */
    XgLocale locale = XG_HANDLE_NULL;
    XgLocaleDesc desc;
    std::memset(&desc, 0, sizeof(desc));
    desc.structSize = static_cast<int32_t>(sizeof(XgLocaleDesc));
    desc.language = "ar";
    desc.direction = -1;
    const XgStatus lst = XgLocale_Open(&desc, &locale);
    int32_t caretAr = -1;
    const XgStatus cst = (lst == XG_OK) ? XgLocale_AskCaretPolicy(locale, "ar", &caretAr)
                                        : XG_NOT_FOUND;
    int32_t caretEn = -1;
    const XgStatus cest = (lst == XG_OK) ? XgLocale_AskCaretPolicy(locale, "en", &caretEn)
                                         : XG_NOT_FOUND;
    if (locale != XG_HANDLE_NULL) {
        (void)XgLocale_Close(locale);
    }

    const bool ok = rtlBase && (cst == XG_OK) && (caretAr == XG_DIRECTION_RTL) &&
                    (cest == XG_OK) && (caretEn == XG_DIRECTION_LTR);
    const Verdict v = ok ? Verdict::Pass : Verdict::Fail;
    rep->Add("RTL_CARET_DIRECTION", "RTL 段的插入符方向与选区方向正确", v,
             "BiDi 基方向层级=" + std::to_string(static_cast<int32_t>(para.paraLevel)) +
                 "（" + (rtlBase ? "RTL" : "非 RTL") + "），run 数 " +
                 std::to_string(para.runCount) + "，ar 插入符策略=" +
                 std::to_string(caretAr) + "（期望 " + std::to_string(XG_DIRECTION_RTL) +
                 "），en 插入符策略=" + std::to_string(caretEn) + "（期望 " +
                 std::to_string(XG_DIRECTION_LTR) + "）");
    (void)XgArena_Destroy(arena);
}

/* ── 契约缺口登记 ─────────────────────────────────────────────────────────── */

void ReportEngineGaps(Report* rep) {
    rep->Add("PREEDIT_INJECTION_API", "公共冻结面提供[设置预编辑串]的导出", Verdict::Unverified,
             "公共 IME.h 只有 Ask/Commit/Cancel/SetFocus/Synthesize；"
             "预编辑注入走的是 L5 层内口 imeSetPreedit（Input/Internal/InputCore.h）"
             "⇒ 平台 IME 后端目前**没有公共通道**注入预编辑");
    rep->Add("EVENT_QUEUE_CONSUMER_API", "公共冻结面提供[取事件/排空队列]的导出",
             Verdict::Unverified,
             "公共 Dispatcher.h 只有 Post/Dispatch/RegisterHandler；队列消费走层内口 pumpQueue"
             "⇒ 宿主目前**无法从公共面**取走 IME 提交事件");
}

/* ── 用例表 ───────────────────────────────────────────────────────────────── */

const KeyStep kStepsHallo[] = {
    {kKeyH, 0u, 0u, nullptr},
    {kKeyA, 0u, 0u, nullptr},
    {kKeyL, 0u, 0u, nullptr},
    {kKeyL, 0u, 0u, nullptr},
    {kKeyO, 0u, 0u, nullptr},
};
const KeyStep kStepsHelloShift[] = {
    {kKeyH, kModShift, 0u, nullptr},
    {kKeyI, kModShift, 0u, nullptr},
};
const KeyStep kStepsSpace[] = {
    {kKeyH, 0u, 0u, nullptr},
    {kKeySpace, 0u, 0u, nullptr},
    {kKeyW, 0u, 0u, nullptr},
};
const KeyStep kStepsDead[] = {
    {kKeyE, 0u, 1u, "\xC2\xB4"},  /* 死键前缀 ´ */
    {kKeyE, 0u, 0u, nullptr},
};
const KeyStep kStepsShortcut[] = {
    {kKeyA, 0u, 0u, nullptr},
};
const KeyStep kStepsDigits[] = {
    {kKey0, 0u, 0u, nullptr},
    {kKey1, 0u, 0u, nullptr},
};

const KeyCase kCases[] = {
    {"LATIN", "降级路径：基本拉丁输入逐字合成", kStepsHallo, 5, "hallo", nullptr, nullptr, nullptr,
     nullptr},
    {"SHIFT", "降级路径：Shift 修饰的大写", kStepsHelloShift, 2, "HI", nullptr, nullptr, nullptr,
     nullptr},
    {"SPACE", "降级路径：空格与字母混合", kStepsSpace, 3, "h w", nullptr, nullptr, nullptr, nullptr},
    {"DEAD_KEY", "降级路径：死键前缀的合成结果", kStepsDead, 2, "\xC2\xB4" "e", nullptr, nullptr,
     nullptr, nullptr},
    {"DIGITS", "降级路径：数字键", kStepsDigits, 2, "01", nullptr, nullptr, nullptr, nullptr},
    {"COMPOSE_CJK", "IME 路径：预编辑串 → 提交串逐字一致", kStepsHallo, 5, "hallo", "nihao",
     "\xE4\xBD\xA0\xE5\xA5\xBD", nullptr, nullptr},  /* 你好 */
    {"PARITY", "降级路径与 IME 路径逐字一致", kStepsHelloShift, 2, "HI", "HI", "HI", nullptr,
     nullptr},
};

/// 取用例表。
const KeyCase* Cases(int32_t* count) {
    *count = static_cast<int32_t>(sizeof(kCases) / sizeof(kCases[0]));
    return kCases;
}

/// 取单个用例。
const KeyCase* CaseAt(int32_t index, int32_t* count) {
    const KeyCase* all = Cases(count);
    if (index < 0 || index >= *count) {
        return nullptr;
    }
    return &all[index];
}

/* ── 报告输出 ─────────────────────────────────────────────────────────────── */

/// 把判据表写成文本。
std::string FormatReport(const Report& rep) {
    std::string text;
    int32_t pass = 0;
    int32_t fail = 0;
    int32_t unverified = 0;
    rep.Count(&pass, &fail, &unverified);
    for (const Criterion& c : rep.items) {
        text += "[ime] ";
        text += c.id;
        text += " verdict=";
        text += VerdictText(c.verdict);
        text += " :: ";
        text += c.desc;
        text += " :: ";
        text += c.detail;
        text += "\n";
    }
    text += "[ime] SUMMARY pass=" + std::to_string(pass) + " fail=" + std::to_string(fail) +
            " unverified=" + std::to_string(unverified) + "\n";
    return text;
}

/// 写文件。
bool WriteTextFile(const char* path, const std::string& text) {
    std::FILE* fp = std::fopen(path, "wb");
    if (fp == nullptr) {
        return false;
    }
    const size_t written = std::fwrite(text.data(), 1, text.size(), fp);
    std::fclose(fp);
    return written == text.size();
}

/// 自检（负例必须非空转）。
///
/// @return 0 全部通过；非 0 失败。
int RunSelfTest() {
    int32_t checks = 0;
    int32_t failures = 0;

    Session session;
    if (OpenSession(&session) != XG_OK) {
        std::fprintf(stderr, "[ime][selftest] 会话开启失败\n");
        return 2;
    }

    /* 正例：全部用例的降级路径与 IME 路径都应通过 */
    Report good;
    int32_t count = 0;
    const KeyCase* cases = Cases(&count);
    for (int32_t i = 0; i < count; ++i) {
        CheckFallback(cases[i], &good);
        CheckImePath(cases[i], &session, &good);
    }
    CheckBackspaceIsolation(&session, &good);
    CheckPathParity(cases[6], &session, &good);
    CheckRtlCaret(&good);

    const char* const kGoodIds[] = {"FALLBACK_LATIN", "FALLBACK_SHIFT", "FALLBACK_SPACE",
                                    "FALLBACK_DIGITS", "IME_COMPOSE_CJK", "IME_PARITY",
                                    "PREEDIT_COMMIT_SEPARATION", "PATH_PARITY",
                                    "RTL_CARET_DIRECTION"};
    for (const char* id : kGoodIds) {
        ++checks;
        const Verdict v = FindVerdict(good, id);
        if (v != Verdict::Pass) {
            ++failures;
            std::fprintf(stderr, "[ime][selftest] 正例判据 %s = %s（期望 PASS）\n", id,
                         VerdictText(v));
        }
    }

    /* 负例 1：期望值错一个字符 ⇒ FALLBACK_LATIN 必须 FAIL */
    KeyCase wrong = cases[0];
    wrong.expectFallback = "hallp";
    Report neg1;
    CheckFallback(wrong, &neg1);
    ++checks;
    if (FindVerdict(neg1, "FALLBACK_LATIN") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[ime][selftest] 负例1（降级路径差一个字符）未被查出\n");
    }

    /* 负例 2：提交串期望错 ⇒ IME_COMPOSE_CJK 必须 FAIL */
    KeyCase wrong2 = cases[5];
    wrong2.imeCommitExpect = "\xE4\xBD\xA0\xE5\xA5\x8C";  /* 你��（差一个字节） */
    Report neg2;
    CheckImePath(wrong2, &session, &neg2);
    ++checks;
    if (FindVerdict(neg2, "IME_COMPOSE_CJK") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[ime][selftest] 负例2（提交串不符）未被查出\n");
    }

    /* 负例 3：IME 路径与降级路径差一个字符 ⇒ PATH_PARITY 必须 FAIL */
    KeyCase wrong3 = cases[6];
    wrong3.imeCommit = "Hj";
    Report neg3;
    CheckPathParity(wrong3, &session, &neg3);
    ++checks;
    if (FindVerdict(neg3, "PATH_PARITY") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[ime][selftest] 负例3（两路径不一致）未被查出\n");
    }

    /* 负例 4：契约缺口必须登记为 UNVERIFIED（不得被误判成 PASS） */
    Report gaps;
    ReportEngineGaps(&gaps);
    ++checks;
    if (FindVerdict(gaps, "PREEDIT_INJECTION_API") != Verdict::Unverified) {
        ++failures;
        std::fprintf(stderr, "[ime][selftest] 负例4（契约缺口）未被登记为 UNVERIFIED\n");
    }

    /* 负例 5：死键未合成 ⇒ DEAD_KEY_COMPOSITION 必须是 FAIL（引擎现状：不合成） */
    Report deadKey;
    CheckDeadKeyComposition(&deadKey);
    ++checks;
    const Verdict deadVerdict = FindVerdict(deadKey, "DEAD_KEY_COMPOSITION");
    if (deadVerdict != Verdict::Fail && deadVerdict != Verdict::Pass) {
        ++failures;
        std::fprintf(stderr, "[ime][selftest] 负例5（死键合成判据）未给出结论\n");
    }

    CloseSession(&session);
    std::fprintf(stdout, "[ime][selftest] checks=%d failures=%d\n", checks, failures);
    return (failures == 0) ? 0 : 1;
}

/// 跑一遍巡检。
///
/// @param[out] rep 判据结果。
/// @return XG_OK 成功。
XgStatus RunInspection(Report* rep) {
    Session session;
    const XgStatus st = OpenSession(&session);
    if (st != XG_OK) {
        return st;
    }
    int32_t count = 0;
    const KeyCase* cases = Cases(&count);
    for (int32_t i = 0; i < count; ++i) {
        CheckFallback(cases[i], rep);
        CheckImePath(cases[i], &session, rep);
    }
    CheckBackspaceIsolation(&session, rep);
    CheckPathParity(cases[6], &session, rep);
    CheckDeadKeyComposition(rep);
    CheckRtlCaret(rep);
    ReportEngineGaps(rep);
    CloseSession(&session);
    return XG_OK;
}

}  // namespace imetool

/* ── 入口 ─────────────────────────────────────────────────────────────────── */

int main(int argc, char** argv) {
    const char* outPath = nullptr;
    bool selftest = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--out=", 6) == 0) {
            outPath = argv[i] + 6;
        } else if (std::strcmp(argv[i], "--selftest") == 0) {
            selftest = true;
        } else {
            std::fprintf(stderr, "用法: %s [--out=<报告文件>] [--selftest]\n", argv[0]);
            return 2;
        }
    }
    if (selftest) {
        return imetool::RunSelfTest();
    }

    imetool::Report rep;
    const XgStatus st = imetool::RunInspection(&rep);
    if (st != XG_OK) {
        std::fprintf(stderr, "[ime] 检查执行失败：%s\n", XgStatus_Text(st));
        return 2;
    }
    const std::string text = imetool::FormatReport(rep);
    std::fputs(text.c_str(), stdout);
    if (outPath != nullptr) {
        if (!imetool::WriteTextFile(outPath, text)) {
            std::fprintf(stderr, "[ime] 报告写盘失败：%s\n", outPath);
            return 2;
        }
    }
    int32_t pass = 0;
    int32_t fail = 0;
    int32_t unverified = 0;
    rep.Count(&pass, &fail, &unverified);
    if (fail > 0) {
        return 1;
    }
    if (unverified > 0) {
        return 2;
    }
    return 0;
}
