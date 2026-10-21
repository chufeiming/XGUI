/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestIME.cpp
 *  模块:   tests（单元测试） / input（L5 输入与事件）
 *  职责:   IME 会话状态机、预编辑/提交、能力位、按键合成降级与公共注入口的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **预编辑与已提交严格分离**：预编辑挂在会话缓冲里，提交以事件（侧表）投递
 *      ——用例断言"提交后预编辑被清空、状态回到 IDLE"，且提交事件确实带着文本
 *      到达了焦点目标。
 *
 *      **空预编辑 ≠ 没有预编辑**：空预编辑时 `AskPreedit` 返回 `XG_OK` 且 len=0；
 *      会话不在 COMPOSING 时才返回 `XG_NOT_FOUND`。
 *
 *      **降级必须显式**：无 IME 能力（能力位为 0）时 `AskState` 报
 *      `XG_INPUT_NO_IME`、`Commit` 报 `XG_INPUT_IME_UNSUPPORTED`——不静默假装有 IME。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/input/ime（公共头）、input/internal/inputcore（白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *      2026-10-22  rev2  增公共注入口 XgIme_SetPreedit 的用例：写入/回读同一串、
 *                       空串 = 取消组合、非法 len 不改写预编辑、悬空句柄与跨线程
 *============================================================================*/
#include "InputFixtures.h"

#include <thread>

#include "XGUI/Input/IME.h"

using namespace xgui_input_test;

namespace {

/// 逐字比较预编辑串（**空指针安全**：读不到串时判失败，而不是崩在 memcmp 上）。
///
/// @param[in] text   待比较的串（可空）。
/// @param[in] expect 期望串。
/// @param[in] len    比较字节数。
/// @return true 表示两串逐字相同。
bool sameText(const char* text, const char* expect, int32_t len) {
    if (text == nullptr || expect == nullptr || len < 0) {
        return false;
    }
    return memcmp(text, expect, static_cast<size_t>(len)) == 0;
}

}  // namespace

XG_TEST(InputIme, StateAndCapsReflectSession) {
    resetInput();
    const XgImeContext ctx = makeTarget(70);
    XgImeState state = XG_IME_COMMITTING;
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_OK);
    CHECK_EQ(state, XG_IME_IDLE);

    uint32_t caps = 0u;
    CHECK_EQ(XgIme_AskCaps(ctx, &caps), XG_OK);
    /* 能力位如实反映实际能力：本层无候选列表、无屏内候选窗 */
    CHECK((caps & XG_IME_CAP_PREEDIT) != 0u);
    CHECK((caps & XG_IME_CAP_COMMIT) != 0u);
    CHECK((caps & XG_IME_CAP_CANDIDATE) == 0u);
    CHECK((caps & XG_IME_CAP_ON_SCREEN) == 0u);

    /* 负例：空出参 / 空上下文 */
    CHECK_EQ(XgIme_AskState(ctx, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgIme_AskState(XG_HANDLE_NULL, &state), XG_BAD_PARAM);
    CHECK_EQ(XgIme_AskCaps(ctx, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgIme_AskCaps(XG_HANDLE_NULL, &caps), XG_BAD_PARAM);
}

XG_TEST(InputIme, NoImeCapabilityIsReported) {
    resetInput();
    const XgImeContext ctx = makeTarget(71);
    CHECK_EQ(xgui::input::imeSetCaps(ctx, XG_IME_CAP_NONE), XG_OK);
    XgImeState state = XG_IME_IDLE;
    /* 负例：能力缺失必须显式报出，而不是返回伪成功 */
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_INPUT_NO_IME);
    CHECK_EQ(XgIme_Commit(ctx, "x", 1), XG_INPUT_IME_UNSUPPORTED);
    /* 正例：恢复能力后同一入口确实成功了 */
    CHECK_EQ(xgui::input::imeSetCaps(ctx, XG_IME_CAP_COMMIT), XG_OK);
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_OK);
    CHECK_EQ(state, XG_IME_IDLE);
}

XG_TEST(InputIme, PreeditIsSeparateAndBorrowed) {
    resetInput();
    const XgImeContext ctx = makeTarget(72);
    const char* text = nullptr;
    int32_t len = 0;
    /* 没有组合 ⇒ 无预编辑 */
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_NOT_FOUND);

    CHECK_EQ(xgui::input::imeSetPreedit(ctx, "ni", 2, 2, 0), XG_OK);
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_OK);
    CHECK_EQ(len, 2);
    CHECK(text != nullptr);
    CHECK(sameText(text, "ni", 2));

    /* 空预编辑 = 取消组合（仍处于 COMPOSING，但长度为 0） */
    CHECK_EQ(xgui::input::imeSetPreedit(ctx, "", 0, 0, 0), XG_OK);
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_OK);
    CHECK_EQ(len, 0);

    /* 负例：空出参 / 空上下文 */
    CHECK_EQ(XgIme_AskPreedit(ctx, nullptr, &len), XG_BAD_PARAM);
    CHECK_EQ(XgIme_AskPreedit(XG_HANDLE_NULL, &text, &len), XG_BAD_PARAM);
}

XG_TEST(InputIme, CommitDeliversTextToFocusTarget) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(73);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    const XgImeContext ctx = makeTarget(74);
    CHECK_EQ(XgIme_SetFocus(ctx, target), XG_OK);

    CHECK_EQ(xgui::input::imeSetPreedit(ctx, "ni", 2, 2, 0), XG_OK);
    XgImeState state = XG_IME_IDLE;
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_OK);
    CHECK_EQ(state, XG_IME_COMPOSING);

    CHECK_EQ(XgIme_Commit(ctx, "nihao", 5), XG_OK);
    /* 提交后组合状态回到 IDLE，预编辑被清空（两者严格分离） */
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_OK);
    CHECK_EQ(state, XG_IME_IDLE);
    const char* preedit = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgIme_AskPreedit(ctx, &preedit, &len), XG_NOT_FOUND);

    /* 提交事件确实带着文本到达了焦点目标 */
    const int64_t pumped = xgui::input::pumpQueue();
    CHECK(pumped >= 1);
    CHECK(rec.calls >= 1);
    CHECK_EQ(rec.lastType, XG_EVENT_IME_COMMIT);
    CHECK_EQ(strcmp(rec.lastText, "nihao"), 0);
}

XG_TEST(InputIme, CommitWithoutFocusIsRejected) {
    resetInput();
    const XgImeContext ctx = makeTarget(75);
    /* 没有焦点 ⇒ 没有投递路径 ⇒ 响亮失败，不静默丢文本 */
    CHECK_EQ(XgIme_Commit(ctx, "abc", 3), XG_INPUT_IME_REJECTED);
    /* 负例：空文本 / 空上下文 */
    CHECK_EQ(XgIme_Commit(ctx, nullptr, 0), XG_BAD_PARAM);
    CHECK_EQ(XgIme_Commit(XG_HANDLE_NULL, "abc", 3), XG_BAD_PARAM);
    /* 正例：设了焦点之后同一入口确实成功了 */
    Recorder rec;
    const XgHandle target = makeTarget(76);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    CHECK_EQ(XgIme_SetFocus(ctx, target), XG_OK);
    CHECK_EQ(XgIme_Commit(ctx, "abc", 3), XG_OK);
}

XG_TEST(InputIme, CancelDropsPreeditOnly) {
    resetInput();
    const XgImeContext ctx = makeTarget(77);
    CHECK_EQ(xgui::input::imeSetPreedit(ctx, "abc", 3, 3, 0), XG_OK);
    const char* text = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_OK);
    CHECK_EQ(len, 3);

    CHECK_EQ(XgIme_Cancel(ctx), XG_OK);
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_NOT_FOUND);
    XgImeState state = XG_IME_COMPOSING;
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_OK);
    CHECK_EQ(state, XG_IME_IDLE);
    /* 负例：空上下文 */
    CHECK_EQ(XgIme_Cancel(XG_HANDLE_NULL), XG_BAD_PARAM);
}

XG_TEST(InputIme, SetFocusSuspendsAndResumes) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(78);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    const XgImeContext ctx = makeTarget(79);
    XgImeState state = XG_IME_IDLE;
    CHECK_EQ(XgIme_SetFocus(ctx, target), XG_OK);
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_OK);
    CHECK_EQ(state, XG_IME_IDLE);

    /* 焦点丢失 ⇒ 挂起 */
    CHECK_EQ(XgIme_SetFocus(ctx, XG_HANDLE_NULL), XG_OK);
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_OK);
    CHECK_EQ(state, XG_IME_SUSPENDED);

    /* 恢复焦点 ⇒ 回到 IDLE */
    CHECK_EQ(XgIme_SetFocus(ctx, target), XG_OK);
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_OK);
    CHECK_EQ(state, XG_IME_IDLE);

    /* 负例：未登记的目标 / 空上下文 */
    CHECK_EQ(XgIme_SetFocus(ctx, makeTarget(90)), XG_BAD_PARAM);
    CHECK_EQ(XgIme_SetFocus(XG_HANDLE_NULL, target), XG_BAD_PARAM);
}

XG_TEST(InputIme, SynthesizeTextFallsBackToKeyTable) {
    resetInput();
    XgKeyEvent key;
    memset(&key, 0, sizeof(key));
    key.phase = XG_KEY_PHASE_DOWN;
    const char* text = nullptr;
    int32_t len = 0;

    key.key = XG_KEY_A;
    CHECK_EQ(XgIme_SynthesizeText(&key, &text, &len), XG_OK);
    CHECK_EQ(len, 1);
    CHECK_EQ(text[0], 'a');

    key.modifiers = XG_MODIFIER_SHIFT;
    CHECK_EQ(XgIme_SynthesizeText(&key, &text, &len), XG_OK);
    CHECK_EQ(text[0], 'A');

    key.modifiers = XG_MODIFIER_NONE;
    key.key = XG_KEY_SPACE;
    CHECK_EQ(XgIme_SynthesizeText(&key, &text, &len), XG_OK);
    CHECK_EQ(text[0], ' ');

    /* 负例：功能键不产生字符；带 Ctrl/Alt/Meta 的组合键是快捷键不是文本 */
    key.key = XG_KEY_F1;
    CHECK_EQ(XgIme_SynthesizeText(&key, &text, &len), XG_NOT_FOUND);
    key.key = XG_KEY_C;
    key.modifiers = XG_MODIFIER_CONTROL;
    CHECK_EQ(XgIme_SynthesizeText(&key, &text, &len), XG_NOT_FOUND);
    /* 负例：空指针 */
    CHECK_EQ(XgIme_SynthesizeText(nullptr, &text, &len), XG_BAD_PARAM);
    CHECK_EQ(XgIme_SynthesizeText(&key, nullptr, &len), XG_BAD_PARAM);
}

XG_TEST(InputIme, DestroyedContextBecomesStale) {
    resetInput();
    const XgImeContext ctx = makeTarget(80);
    XgImeState state = XG_IME_IDLE;
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_OK);
    CHECK_EQ(xgui::input::imeDestroyContext(ctx), XG_OK);
    /* 负例：上下文已销毁 ⇒ 句柄悬空 */
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_STALE_HANDLE);
    /* 负例：销毁不存在的上下文 */
    CHECK_EQ(xgui::input::imeDestroyContext(makeTarget(81)), XG_NOT_FOUND);
}

XG_TEST(InputIme, SetPreeditIsThePublicInjectionPath) {
    resetInput();
    const XgImeContext ctx = makeTarget(82);
    const char* text = nullptr;
    int32_t len = 0;

    /* 没有组合 ⇒ 无预编辑 */
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_NOT_FOUND);

    /* 正例：公共注入口写入 ⇒ 回读得到**同一串**（同一份事实的两个方向） */
    CHECK_EQ(XgIme_SetPreedit(ctx, "ni", 2), XG_OK);
    XgImeState state = XG_IME_IDLE;
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_OK);
    CHECK_EQ(state, XG_IME_COMPOSING);
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_OK);
    CHECK_EQ(len, 2);
    CHECK(text != nullptr);
    CHECK(sameText(text, "ni", 2));

    /* 正例：改写 ⇒ 回读得到**新串**（状态机确实被驱动了） */
    CHECK_EQ(XgIme_SetPreedit(ctx, "nihao", 5), XG_OK);
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_OK);
    CHECK_EQ(len, 5);
    CHECK(sameText(text, "nihao", 5));

    /* 正例：空串 ⇒ 等价**取消组合**（IME.h 顶部的平台契约） */
    CHECK_EQ(XgIme_SetPreedit(ctx, "", 0), XG_OK);
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_NOT_FOUND);
    CHECK_EQ(XgIme_AskState(ctx, &state), XG_OK);
    CHECK_EQ(state, XG_IME_IDLE);

    /* 正例：空指针 ⇒ 同样等价取消组合 */
    CHECK_EQ(XgIme_SetPreedit(ctx, "abc", 3), XG_OK);
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_OK);
    CHECK_EQ(len, 3);
    CHECK_EQ(XgIme_SetPreedit(ctx, nullptr, 0), XG_OK);
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_NOT_FOUND);

    /* **预编辑与已提交严格分离**：注入预编辑只产生"预编辑"事件，绝不产生提交事件 */
    Recorder rec;
    const XgHandle target = makeTarget(83);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    CHECK_EQ(XgIme_SetFocus(ctx, target), XG_OK);
    CHECK_EQ(XgIme_SetPreedit(ctx, "ni", 2), XG_OK);
    /* 排空后：焦点变更 1 条 + 预编辑 1 条（**没有**提交事件） */
    CHECK_EQ(xgui::input::pumpQueue(), 2);
    CHECK_EQ(rec.calls, 2);
    CHECK_EQ(rec.lastType, XG_EVENT_IME_PREEDIT);  /* 不是 IME_COMMIT */
    CHECK_EQ(strcmp(rec.lastText, "ni"), 0);       /* 预编辑内容逐字一致 */
}

XG_TEST(InputIme, SetPreeditRejectsBadInputWithoutRewritingPreedit) {
    resetInput();
    const XgImeContext ctx = makeTarget(84);
    const char* text = nullptr;
    int32_t len = 0;

    /* 正例：先注入一个可辨认的预编辑（负例要证明"它没被改写"） */
    CHECK_EQ(XgIme_SetPreedit(ctx, "keep", 4), XG_OK);
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_OK);
    CHECK_EQ(len, 4);
    CHECK(sameText(text, "keep", 4));

    /* 负例 1：空上下文 */
    CHECK_EQ(XgIme_SetPreedit(XG_HANDLE_NULL, "x", 1), XG_BAD_PARAM);
    /* 负例 2：len < 0（公共面要显式字节数，"按 NUL 结尾"不在此暴露） */
    CHECK_EQ(XgIme_SetPreedit(ctx, "x", -1), XG_BAD_PARAM);
    /* 负例 3：text 为空而 len 非 0 */
    CHECK_EQ(XgIme_SetPreedit(ctx, nullptr, 3), XG_BAD_PARAM);
    /* 三条负例都没有改写预编辑（正例确实改写了：4 字节 "keep"） */
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_OK);
    CHECK_EQ(len, 4);
    CHECK(sameText(text, "keep", 4));

    /* 正例：同一入口、同一形状 ⇒ 成功，且预编辑**真的被改写** */
    CHECK_EQ(XgIme_SetPreedit(ctx, "xy", 2), XG_OK);
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_OK);
    CHECK_EQ(len, 2);
    CHECK(sameText(text, "xy", 2));
}

XG_TEST(InputIme, SetPreeditReportsStaleHandleAndWrongThread) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(85);
    /* 处理器登记在主线程 ⇒ 焦点对象属于主线程 */
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);
    const XgImeContext ctx = makeTarget(86);
    CHECK_EQ(XgIme_SetFocus(ctx, target), XG_OK);

    /* 正例：同线程注入成功，预编辑可回读 */
    CHECK_EQ(XgIme_SetPreedit(ctx, "ok", 2), XG_OK);
    const char* text = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_OK);
    CHECK_EQ(len, 2);
    CHECK(sameText(text, "ok", 2));

    /* 负例：跨线程注入 ⇒ XG_WRONG_THREAD（预编辑事件本该投递给别的线程的焦点） */
    XgStatus fromOther = XG_OK;
    std::thread worker([&fromOther, ctx]() {
        fromOther = XgIme_SetPreedit(ctx, "no", 2);
    });
    worker.join();
    CHECK_EQ(fromOther, XG_WRONG_THREAD);
    /* 负例没有改写预编辑（正例确实改写了："ok" 2 字节） */
    CHECK_EQ(XgIme_AskPreedit(ctx, &text, &len), XG_OK);
    CHECK_EQ(len, 2);
    CHECK(sameText(text, "ok", 2));

    /* 负例：已销毁的上下文 ⇒ 句柄悬空 */
    const XgImeContext dead = makeTarget(87);
    CHECK_EQ(XgIme_SetPreedit(dead, "x", 1), XG_OK);  /* 建立会话（正例） */
    CHECK_EQ(xgui::input::imeDestroyContext(dead), XG_OK);
    CHECK_EQ(XgIme_SetPreedit(dead, "x", 1), XG_STALE_HANDLE);
}
