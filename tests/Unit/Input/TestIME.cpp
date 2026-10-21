/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestIME.cpp
 *  模块:   tests（单元测试） / input（L5 输入与事件）
 *  职责:   IME 会话状态机、预编辑/提交、能力位与按键合成降级的单元测试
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
 *============================================================================*/
#include "InputFixtures.h"

#include "XGUI/Input/IME.h"

using namespace xgui_input_test;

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
    CHECK_EQ(memcmp(text, "ni", 2), 0);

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
