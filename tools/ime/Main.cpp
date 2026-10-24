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
 *      （`imeSetPreedit`）或公共导出（`XgIme_SetPreedit`）写入。
 *
 *      **判据 6/7 查的是"公共面能力"，且一律实测求值**：
 *        2026-10-22 之前，公共冻结面**没有**"设置预编辑串 / 取事件"的导出
 *        （只有层内口 `imeSetPreedit` / `pumpQueue`），本台把这两条**硬编码**
 *        登记为 `UNVERIFIED`——那是"契约缺口"，引擎补齐后判据却永远翻不了
 *        ⇒ **判据在骗人**。L5 当日补齐 `XgIme_SetPreedit` 与
 *        `XgEventQueue_Take` 两个公共导出 ⇒ 这两条改为**实测求值**：
 *        真调导出、真核对行为（含负例），而不是"符号存在即 PASS"。
 *
 *      **三条判据各自独立**：
 *        ① 预编辑与已提交文本**严格分离**（按退格不删已提交内容）；
 *        ② 降级路径（`XgIme_SynthesizeText`）与 IME 路径**逐字一致**；
 *        ③ RTL 段的插入符方向与选区方向正确（BiDi 基方向 + 语言插入符策略）。
 *
 *      **自检含负例**：故意提交错字 / 让降级路径与 IME 路径差一个字符 /
 *      **把公共导出换成"缺失"或"会失败的替身"** / **喂一个过期的死键期望** ⇒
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
 *      2026-10-22  rev2  判据 6/7（PREEDIT_INJECTION_API / EVENT_QUEUE_CONSUMER_API）
 *                       由**硬编码 UNVERIFIED** 改为**实测求值**：L5 当日补齐公共导出
 *                       `XgIme_SetPreedit` 与 `XgEventQueue_Take` ⇒ 判据真调导出并
 *                       核对行为（含负例）；自检负例 4 同步改述为"导出缺失/不可用
 *                       ⇒ 不得判 PASS"（旧表述与动态求值互斥 ⇒ 负例失效）。
 *      2026-10-22  rev3  **修量具（假红）**：`FALLBACK_DEAD_KEY` 的黄金期望由
 *                       rev1 时代的 "´e"（3 字节）订正为**契约规定的正确值**
 *                       "é"（2 字节）——L5 rev2 起死键**已正确合成**（前缀挂起 +
 *                       下一个字母查表合成），旧期望没跟上 ⇒ **量具拿过期期望比
 *                       正确行为** ⇒ 假红。判据仍是**逐字节严格比对**（不放宽）。
 *                       同批：自检正例清单补入 `FALLBACK_DEAD_KEY` 与
 *                       `DEAD_KEY_COMPOSITION`（此前因假红而被排除在正例外 ⇒
 *                       等于绕过了判据）；自检负例 5 由"FAIL 或 PASS 都算过"的
 *                       **空转断言**改为**可执行**的负例（喂过期期望 ⇒ 必须判红）
 *                       ⇒ 证明死键合成判据**能红**。
 *      2026-10-24  rev4  删掉 `kStepsShortcut`（**死常量**，clang 报
 *                       `-Wunused-const-variable` ⇒ gcc 构型**看不见** ⇒
 *                       clang 构型编不过）。**先查清意图再删**：
 *                       ① `git log -S` 显示该表**自本台初版提交（59a06c7）起
 *                          从未被任何提交引用过**（初版遗留 ⇒ 非"实现漏了调用"）；
 *                       ② `tools/ime/README.md` 的用例清单是 **7 个**
 *                          （基本拉丁 / Shift / 空格 / 死键 / 数字 / 中文组合 /
 *                          双路径对照），**不含 shortcut** ⇒ 无对应判据；
 *                       ③ 表内容只有 `{kKeyA, 0u, 0u, nullptr}`——**无修饰键**
 *                          的普通 'A' 键（与 `LATIN` 用例首步同义），且本台**只
 *                          定义了 `kModShift`、没有 Ctrl/Alt 修饰键常量**
 *                          ⇒ 它从一开始就**不是**"快捷键"序列。
 *                       ⇒ 属"确实无意义"的初版遗留 ⇒ 删除（工具层私有符号 ⇒
 *                          无 ABI 影响）。**判据与用例数零变化**（7 个用例不变）。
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

/// 查判据的详情文本（找不到时返回空串）。
///
/// **为什么需要它**：自检负例要验证的不只是"判据变红"，还包括"**红得 intelligible**"
/// ——变红时必须**指出缺的是哪个导出**，否则宿主拿到一个红判据也不知道该补什么。
std::string DetailOf(const Report& rep, const char* id) {
    for (const Criterion& c : rep.items) {
        if (c.id == id) {
            return c.detail;
        }
    }
    return std::string();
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

/// 死键合成的**契约期望**："´"（U+00B4）+ "e" ⇒ "é"（U+00E9，**2 字节**）。
///
/// **依据**：公共头 `XGUI/Input/IME.h`（"降级路径必须覆盖基本拉丁输入"）+
/// 设计篇 `03_事件与输入子系统设计.md`（"含死键组合表"）+ L5 实现
/// `src/Input/IME.cpp` 的 `kDeadKeys`（`{"\xC2\xB4", "e", "\xC3\xA9"}`）。
constexpr char kDeadKeyComposed[] = "\xC3\xA9";  /* é */

/// 死键合成判据：降级路径应把"死键前缀 + 字母"合成为**一个**预组合字符。
///
/// **为什么这条要单列**：平台（X11/Wayland/Windows）通常直接送来**已合成**的
/// 字符；降级路径（按键合成）拿到的只是前缀 ⇒ 若不合成，用户会看到 "´e"
/// 而不是 "é"。这是"降级路径必须覆盖基本拉丁输入"（IME.h 契约）的真实缺口。
///
/// @param[in]  expect 期望的合成结果（**逐字节比对**；自检负例喂"过期的 rev1
///                    期望"以证明本判据**能红**——见 `RunSelfTest` 负例 5）。
/// @param[out] rep   判据结果。
void CheckDeadKeyComposition(const char* expect, Report* rep) {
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
    const std::string expected = (expect != nullptr) ? std::string(expect) : std::string();
    const std::string produced = combined + plain;
    const bool ok = (produced == expected);
    const Verdict v = ok ? Verdict::Pass : Verdict::Fail;
    rep->Add("DEAD_KEY_COMPOSITION", "降级路径把死键前缀与字母合成为单个预组合字符", v,
             "死键前缀=\"" + combined + "\"（" +
                 std::to_string(static_cast<int32_t>(combined.size())) + " 字节），字母=\"" +
                 plain + "\"（" + std::to_string(static_cast<int32_t>(plain.size())) +
                 " 字节），合成结果=\"" + produced + "\"（" +
                 std::to_string(static_cast<int32_t>(produced.size())) + " 字节），期望 \"" +
                 expected + "\"（" + std::to_string(static_cast<int32_t>(expected.size())) +
                 " 字节）");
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

/* ── 判据 6/7：公共面能力（实测求值，不硬编码） ────────────────────────────── */

/**
 * @brief 判据 6/7 所依赖的**公共导出**（可替换 ⇒ 自检能造出"导出缺失/不可用"）。
 *
 * ⚠ **这不是弱化版**：判据仍然**真调**导出并核对行为——"符号存在即 PASS"会把
 *   "导出在但不可用"也算成通过（那又是一台骗人的检查器）。这里只是把"调哪个
 *   符号"做成**可替换的槽位**，好让自检能造出"导出缺失"与"导出存在但不可用"
 *   两种场景：负例必须**真的能红**，否则检查器自己就坏了。
 */
struct PublicProbe {
    XgStatus (*setPreedit)(XgImeContext ctx, const char* text, int32_t len);
    XgStatus (*take)(XgEvent* out, int32_t max, int32_t* taken);
    const char* setPreeditName;
    const char* takeName;
};

/// 真实公共导出的薄封装（把 C 链接的函数收进 C++ 函数指针槽，避免链接性挑剔）。
XgStatus CallSetPreedit(XgImeContext ctx, const char* text, int32_t len) {
    return XgIme_SetPreedit(ctx, text, len);
}

/// 真实公共导出的薄封装（取事件）。
XgStatus CallTake(XgEvent* out, int32_t max, int32_t* taken) {
    return XgEventQueue_Take(out, max, taken);
}

/// 默认探针：指向公共冻结面的真实导出。
const PublicProbe kDefaultProbe = {&CallSetPreedit, &CallTake, "XgIme_SetPreedit",
                                   "XgEventQueue_Take"};

/// 自检临时替换的探针（nullptr = 用默认）。
const PublicProbe* g_probeOverride = nullptr;

/// 取当前探针。
const PublicProbe& Probe() {
    return (g_probeOverride != nullptr) ? *g_probeOverride : kDefaultProbe;
}

/// 负例替身：模拟"导出存在但不可用"（返回失败 ⇒ 判据必须判红）。
XgStatus FailingSetPreedit(XgImeContext, const char*, int32_t) {
    return XG_NOT_FOUND;
}

/// 负例替身：模拟"导出存在但不可用"（返回失败 ⇒ 判据必须判红）。
XgStatus FailingTake(XgEvent*, int32_t, int32_t*) {
    return XG_NOT_FOUND;
}

/// 预编辑注入判据的黄金串（"nihao"，5 字节）。
constexpr char kPreeditGolden[] = "nihao";
constexpr int32_t kPreeditGoldenLen = static_cast<int32_t>(sizeof(kPreeditGolden) - 1u);

/* ── 判据 6：公共面提供[设置预编辑串]的导出 ────────────────────────────────── */

/**
 * @brief 判据：公共冻结面提供**可用的**[设置预编辑串]导出（**实测求值**）。
 *
 * **怎么测（三步全过才 PASS）**：
 *   ① 注入：`XgIme_SetPreedit(ctx, "nihao", 5)` 必须返回 XG_OK；
 *   ② 回读：`XgIme_AskPreedit` 必须**逐字节**等于 "nihao"（5 字节）；
 *   ③ 负例：`XgIme_SetPreedit(ctx, "X", -1)`（长度非法）必须返回 XG_BAD_PARAM
 *      **且预编辑未被改写**（回读仍是 "nihao"）——负例保证"导出在但形同虚设"
 *      也会判红。
 *
 * **为什么必须实测**：2026-10-22 之前这条判据是**硬编码 UNVERIFIED**（公共面
 * 没有该导出）——引擎补齐后判据却永远翻不了 ⇒ 门禁说"契约缺口"而缺口已不存在
 * ⇒ **判据在骗人**。判据的**意图不变**（"公共面提供了设置预编辑串的导出"），
 * 变的只是**求值方式**：从硬编码换成实测。
 */
void CheckPreeditInjectionApi(Session* session, Report* rep) {
    const PublicProbe& probe = Probe();
    const char* const desc =
        "公共冻结面提供[设置预编辑串]的导出（实测：注入→逐字节回读 + 负例不改写）";

    /* ① 导出本身是否可用（缺失 ⇒ 判红并点名，不许当成通过） */
    if (probe.setPreedit == nullptr) {
        rep->Add("PREEDIT_INJECTION_API", desc, Verdict::Fail,
                 std::string("步骤①失败：公共导出 ") + probe.setPreeditName +
                     " 缺失 ⇒ 平台 IME 后端没有公共通道注入预编辑"
                     "（判红：导出不存在不得当成通过）");
        return;
    }

    /* ② 注入："nihao"（5 字节） */
    const XgStatus pst = probe.setPreedit(session->ctx, kPreeditGolden, kPreeditGoldenLen);
    if (pst != XG_OK) {
        rep->Add("PREEDIT_INJECTION_API", desc, Verdict::Fail,
                 std::string("步骤②失败：") + probe.setPreeditName + "(ctx, \"nihao\", 5) = " +
                     XgStatus_Text(pst) + "（期望 OK）");
        return;
    }

    /* ③ 回读：必须逐字节等于 "nihao" */
    const char* out = nullptr;
    int32_t len = 0;
    const XgStatus qst = XgIme_AskPreedit(session->ctx, &out, &len);
    const std::string got =
        (qst == XG_OK && out != nullptr) ? std::string(out, static_cast<size_t>(len))
                                         : std::string();
    if (qst != XG_OK || got != kPreeditGolden) {
        rep->Add("PREEDIT_INJECTION_API", desc, Verdict::Fail,
                 std::string("步骤③失败：回读预编辑 = ") + XgStatus_Text(qst) + "，内容=\"" + got +
                     "\"（" + std::to_string(static_cast<int32_t>(got.size())) +
                     " 字节），期望 \"nihao\"（5 字节，逐字节一致）");
        return;
    }

    /* ④ 负例：len < 0 ⇒ 必须 XG_BAD_PARAM 且预编辑未被改写 */
    const XgStatus nst = probe.setPreedit(session->ctx, "X", -1);
    const char* out2 = nullptr;
    int32_t len2 = 0;
    const XgStatus qst2 = XgIme_AskPreedit(session->ctx, &out2, &len2);
    const std::string got2 = (qst2 == XG_OK && out2 != nullptr)
                                 ? std::string(out2, static_cast<size_t>(len2))
                                 : std::string();
    if (nst != XG_BAD_PARAM || got2 != kPreeditGolden) {
        rep->Add("PREEDIT_INJECTION_API", desc, Verdict::Fail,
                 std::string("步骤④失败：负例 ") + probe.setPreeditName + "(ctx, \"X\", -1) = " +
                     XgStatus_Text(nst) + "（期望 BAD_PARAM），负例后预编辑=\"" + got2 +
                     "\"（期望仍是 \"nihao\" ⇒ 非法调用不得改写状态）");
        return;
    }

    rep->Add("PREEDIT_INJECTION_API", desc, Verdict::Pass,
             std::string("① ") + probe.setPreeditName + "(ctx, \"nihao\", 5) = OK；"
             "② 回读逐字节 = \"nihao\"（5 字节，与期望一致）；"
             "③ 负例 " + probe.setPreeditName + "(ctx, \"X\", -1) = BAD_PARAM 且预编辑未被改写"
             "（回读仍是 \"nihao\"）");
}

/* ── 判据 7：公共面提供[取事件/排空队列]的导出 ─────────────────────────────── */

/**
 * @brief 判据：公共冻结面提供**可用的**[取事件/排空队列]导出（**实测求值**）。
 *
 * **怎么测（四步全过才 PASS）**：
 *   ① 投递一个事件 ⇒ `XgEventQueue_AskCount` 长度 **+1**；
 *   ② 两段式查询 `Take(NULL, 0, &len)` ⇒ `len` == 实际队列长度（只问长度、不动队列）；
 *   ③ `Take(&ev, 1, &taken)` ⇒ `taken == 1` **且**队列长度**真的减 1**（取出即移除）；
 *   ④ 负例 `Take(NULL, 1, &taken)` ⇒ 必须 XG_BAD_PARAM **且队列未被改动**。
 *
 * **为什么必须实测**：与判据 6 同理——2026-10-22 之前这条判据是**硬编码
 * UNVERIFIED**（公共面没有"取事件"的导出，只有层内口 `pumpQueue`）；引擎补齐
 * `XgEventQueue_Take` 后判据却永远翻不了 ⇒ 判据在骗人。**意图不变**，只换取值方式。
 */
void CheckEventQueueConsumerApi(Session* session, Report* rep) {
    const PublicProbe& probe = Probe();
    const char* const desc =
        "公共冻结面提供[取事件/排空队列]的导出"
        "（实测：两段式查询 + 取出即移除 + 负例不改队列）";

    /* ① 导出本身是否可用（缺失 ⇒ 判红并点名，不许当成通过） */
    if (probe.take == nullptr) {
        rep->Add("EVENT_QUEUE_CONSUMER_API", desc, Verdict::Fail,
                 std::string("步骤①失败：公共导出 ") + probe.takeName +
                     " 缺失 ⇒ 宿主无法从公共面取走队列里的事件"
                     "（判红：导出不存在不得当成通过）");
        return;
    }

    /* ② 投一个事件 ⇒ 队列长度 +1（用相对量测 ⇒ 不受队列里既有事件干扰） */
    const int64_t before = XgEventQueue_AskCount();
    XgEvent ev;
    std::memset(&ev, 0, sizeof(ev));
    (void)XgEvent_Init(&ev, XG_EVENT_IME_COMMIT, session->target);
    const XgStatus postSt = XgEventQueue_Post(session->target, &ev, XG_POST_NO_MERGE);
    const int64_t after = XgEventQueue_AskCount();
    if (postSt != XG_OK || after != before + 1) {
        rep->Add("EVENT_QUEUE_CONSUMER_API", desc, Verdict::Fail,
                 std::string("步骤②失败：投递 = ") + XgStatus_Text(postSt) + "，队列长度 " +
                     std::to_string(before) + " → " + std::to_string(after) +
                     "（期望 +1；投递用 XG_POST_NO_MERGE ⇒ 不受合并策略影响）");
        return;
    }

    /* ③ 两段式查询：只报长度，不动队列 */
    int32_t reported = -1;
    const XgStatus qst = probe.take(nullptr, 0, &reported);
    const int64_t reportedCount = static_cast<int64_t>(reported);
    if (qst != XG_OK || reportedCount != after) {
        rep->Add("EVENT_QUEUE_CONSUMER_API", desc, Verdict::Fail,
                 std::string("步骤③失败：两段式查询 ") + probe.takeName + "(NULL, 0, &len) = " +
                     XgStatus_Text(qst) + "，报长度 " + std::to_string(reportedCount) +
                     "（期望 " + std::to_string(after) + "，即真实队列长度）");
        return;
    }

    /* ④ 取出一个：taken == 1 且队列长度真的减 1 */
    XgEvent got;
    std::memset(&got, 0, sizeof(got));
    int32_t taken = 0;
    const XgStatus tst = probe.take(&got, 1, &taken);
    const int64_t afterTake = XgEventQueue_AskCount();
    if (tst != XG_OK || taken != 1 || afterTake != after - 1) {
        rep->Add("EVENT_QUEUE_CONSUMER_API", desc, Verdict::Fail,
                 std::string("步骤④失败：") + probe.takeName + "(&ev, 1, &taken) = " +
                     XgStatus_Text(tst) + "，taken = " + std::to_string(taken) +
                     "（期望 1），队列长度 " + std::to_string(after) + " → " +
                     std::to_string(afterTake) + "（期望 -1）");
        return;
    }

    /* 取出的事件**交还派发器**：侧表随之失效——"取而弃"会让侧表占住池预算直到
     * 进程退出（不漏内存，但预算被占）。派发出去＝侧表按既有的一条路径回收。 */
    (void)XgEventQueue_Dispatch(session->target, &got);

    /* ⑤ 负例：out == NULL 且 max > 0 ⇒ 必须 XG_BAD_PARAM 且队列未被改动 */
    int32_t badTaken = -1;
    const XgStatus bst = probe.take(nullptr, 1, &badTaken);
    const int64_t afterBad = XgEventQueue_AskCount();
    if (bst != XG_BAD_PARAM || afterBad != afterTake) {
        rep->Add("EVENT_QUEUE_CONSUMER_API", desc, Verdict::Fail,
                 std::string("步骤⑤失败：负例 ") + probe.takeName + "(NULL, 1, &taken) = " +
                     XgStatus_Text(bst) + "（期望 BAD_PARAM），队列长度 " +
                     std::to_string(afterTake) + " → " + std::to_string(afterBad) +
                     "（期望不变 ⇒ 非法调用不得改动队列）");
        return;
    }

    rep->Add("EVENT_QUEUE_CONSUMER_API", desc, Verdict::Pass,
             std::string("① 投递后队列长度 ") + std::to_string(before) + " → " +
                 std::to_string(after) + "（+1）；② 两段式查询 " + probe.takeName +
                 "(NULL, 0, &len) 报长度 " + std::to_string(reportedCount) + "（等于实际长度）；"
                 "③ " + probe.takeName + "(&ev, 1, &taken) = OK，taken = 1，队列长度 " +
                 std::to_string(after) + " → " + std::to_string(afterTake) + "（-1）；"
                 "④ 负例 " + probe.takeName + "(NULL, 1, &taken) = BAD_PARAM 且队列未被改动");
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
    /* ⚠ 死键用例的期望值（2026-10-22 订正）：**契约规定的正确值** "é"（2 字节）。
     *
     *   **依据（三处，互相印证）**：
     *   ① 公共头 `XGUI/Input/IME.h` 对 `XgIme_SynthesizeText` 的注记：降级路径
     *      "必须覆盖**基本拉丁输入**"⇒ 死键前缀 + 字母必须产出**一个**字符。
     *   ② 设计篇 `03_事件与输入子系统设计.md` §降级合成：走"内核自带的
     *      **键位-字符映射表**（含**死键组合表**）"⇒ 死键**有**组合表、应当合成。
     *   ③ L5 实现 `src/Input/IME.cpp`（rev2 起）：死键"**前缀挂起 + 与下一个字母
     *      合成**"，其 `kDeadKeys` 表首行即 `{"\xC2\xB4", "e", "\xC3\xA9"}`
     *      ⇒ "´" + "e" ⇒ **"é"（U+00E9，2 字节）**。
     *
     *   **旧期望 "´e"（3 字节）是 rev1 时代的值**：那时引擎"降级路径不合成死键"
     *   （审计台账缺陷 #6，已修）。期望值没跟上引擎的改进 ⇒ **量具拿过期期望去比
     *   一个已经正确的行为** ⇒ 假红。故此处订正为**契约值**（不是"放宽到能过"：
     *   期望仍然逐字节严格比对，引擎一旦退回不合成，本判据照样判红）。 */
    {"DEAD_KEY", "降级路径：死键前缀的合成结果", kStepsDead, 2, "\xC3\xA9", nullptr, nullptr,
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
    CheckDeadKeyComposition(kDeadKeyComposed, &good);
    CheckRtlCaret(&good);
    CheckPreeditInjectionApi(&session, &good);
    CheckEventQueueConsumerApi(&session, &good);

    const char* const kGoodIds[] = {"FALLBACK_LATIN", "FALLBACK_SHIFT", "FALLBACK_SPACE",
                                    "FALLBACK_DEAD_KEY", "FALLBACK_DIGITS", "IME_COMPOSE_CJK",
                                    "IME_PARITY", "PREEDIT_COMMIT_SEPARATION", "PATH_PARITY",
                                    "DEAD_KEY_COMPOSITION", "RTL_CARET_DIRECTION",
                                    "PREEDIT_INJECTION_API", "EVENT_QUEUE_CONSUMER_API"};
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
    wrong2.imeCommitExpect = "\xE4\xBD\xA0\xE5\xA5\x8C";  /* 你好（差一个字节） */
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

    /* 负例 4：公共导出**缺失/不可用** ⇒ 判据不得判 PASS（必须变红并点名缺的导出）。
     *
     * ⚠ 这条负例的**本来意图**一直是"缺口不得被误判成通过"，而不是"缺口必须登记为
     *   UNVERIFIED"——2026-10-22 引擎补齐两个公共导出后，后者的表述与动态求值
     *   **互斥**（动态求值下它必然 PASS ⇒ 负例失效 ⇒ **检查器自己就坏了**）。
     *   故改述为**可执行**的形式：把导出槽位换成"缺失"（置空）或"会失败的替身"，
     *   判据必须**变红**并**指出缺的是哪个导出**。
     */
    ++checks;
    {
        /* 场景 A：导出"缺失"（槽位置空）⇒ 判红 + 点名 XgIme_SetPreedit */
        PublicProbe missing = kDefaultProbe;
        missing.setPreedit = nullptr;
        g_probeOverride = &missing;
        Report neg4a;
        CheckPreeditInjectionApi(&session, &neg4a);
        const Verdict va = FindVerdict(neg4a, "PREEDIT_INJECTION_API");
        const std::string da = DetailOf(neg4a, "PREEDIT_INJECTION_API");
        g_probeOverride = nullptr;
        if (va != Verdict::Fail || da.find("XgIme_SetPreedit") == std::string::npos) {
            ++failures;
            std::fprintf(stderr,
                         "[ime][selftest] 负例4a（公共导出缺失）未被判红或未点名导出：%s\n",
                         da.c_str());
        }

        /* 场景 B：导出"存在但不可用"（会失败的替身）⇒ 判红 */
        PublicProbe broken = kDefaultProbe;
        broken.setPreedit = &FailingSetPreedit;
        g_probeOverride = &broken;
        Report neg4b;
        CheckPreeditInjectionApi(&session, &neg4b);
        const Verdict vb = FindVerdict(neg4b, "PREEDIT_INJECTION_API");
        g_probeOverride = nullptr;
        if (vb != Verdict::Fail) {
            ++failures;
            std::fprintf(stderr, "[ime][selftest] 负例4b（导出存在但不可用）未被判红\n");
        }

        /* 场景 C：队列消费导出"缺失" ⇒ 判红 + 点名 XgEventQueue_Take */
        PublicProbe missing2 = kDefaultProbe;
        missing2.take = nullptr;
        g_probeOverride = &missing2;
        Report neg4c;
        CheckEventQueueConsumerApi(&session, &neg4c);
        const Verdict vc = FindVerdict(neg4c, "EVENT_QUEUE_CONSUMER_API");
        const std::string dc = DetailOf(neg4c, "EVENT_QUEUE_CONSUMER_API");
        g_probeOverride = nullptr;
        if (vc != Verdict::Fail || dc.find("XgEventQueue_Take") == std::string::npos) {
            ++failures;
            std::fprintf(stderr,
                         "[ime][selftest] 负例4c（公共导出缺失）未被判红或未点名导出：%s\n",
                         dc.c_str());
        }

        /* 场景 D：队列消费导出"存在但不可用"（会失败的替身）⇒ 判红 */
        PublicProbe broken2 = kDefaultProbe;
        broken2.take = &FailingTake;
        g_probeOverride = &broken2;
        Report neg4d;
        CheckEventQueueConsumerApi(&session, &neg4d);
        const Verdict vd = FindVerdict(neg4d, "EVENT_QUEUE_CONSUMER_API");
        g_probeOverride = nullptr;
        if (vd != Verdict::Fail) {
            ++failures;
            std::fprintf(stderr, "[ime][selftest] 负例4d（导出存在但不可用）未被判红\n");
        }
    }

    /* 负例 5：死键合成判据**必须能红** ⇒ 喂一个**过期的 rev1 期望**（"´e"，3 字节），
     * 判据 4 必须判 FAIL。
     *
     * ⚠ **为什么改述**（2026-10-22）：这条负例原本写的是"死键未合成 ⇒
     *   DEAD_KEY_COMPOSITION 必须是 FAIL（引擎现状：不合成）"——那是**对引擎缺陷的
     *   快照**，不是**对检查器的检验**：断言退化成了"FAIL 或 PASS 都算过"的**空转
     *   断言** ⇒ 引擎修好后（rev2 已合成）它永远绿 ⇒ **检查器自己坏了却看不出来**
     *   （本台自己的头注就写着"一个永远绿的检查器比没有检查器更危险"）。
     *   故改为**可执行**的形式（与负例 1/2/3 同源）：喂一个**错误的期望**，
     *   判据必须**变红** ⇒ 证明"比较是活的"。
     *   （本次期望订正恰好把用例表的旧值 "´e" 留了下来 ⇒ 正好用作负例输入。） */
    Report deadKey;
    CheckDeadKeyComposition("\xC2\xB4" "e", &deadKey);  /* rev1 旧期望（故意错误） */
    ++checks;
    if (FindVerdict(deadKey, "DEAD_KEY_COMPOSITION") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr,
                     "[ime][selftest] 负例5（死键合成判据）未变红 ⇒ 判据未对着期望逐字节比对\n");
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
    CheckDeadKeyComposition(kDeadKeyComposed, rep);
    CheckRtlCaret(rep);
    /* 判据 6/7：公共面能力（**实测求值**——不再硬编码 UNVERIFIED）。 */
    CheckPreeditInjectionApi(&session, rep);
    CheckEventQueueConsumerApi(&session, rep);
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
