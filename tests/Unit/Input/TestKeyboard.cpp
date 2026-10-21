/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestKeyboard.cpp
 *  模块:   tests（单元测试） / input（L5 输入与事件）
 *  职责:   键位映射、每键状态机、修饰键判定与自动重复参数的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **映射失败不写出参**：查不到原生键码时返回 `XG_INPUT_KEY_UNMAPPED`，
 *      且 `key`/`modifiers` 保持调用前的值——上层据此知道"无对应逻辑键"，而不是
 *      拿到一个被悄悄填成 0 的假值。用例以"哨兵值未被改写"作为负例证据。
 *
 *      **按键状态由事件推进**：状态机不是独立 API，而是"派发 KEY_DOWN 之后
 *      `AskState` 报告 DOWN"——这条链正是上层看到的语义。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/input/keyboard（公共头）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *============================================================================*/
#include "InputFixtures.h"

#include "XGUI/Input/Keyboard.h"

using namespace xgui_input_test;

XG_TEST(InputKeyboard, MapKeyResolvesLettersAndDigits) {
    resetInput();
    uint32_t key = 0xFFFFFFFFu;
    uint32_t mods = 0xFFFFFFFFu;
    CHECK_EQ(XgKeyboard_MapKey(0x41u, &key, &mods), XG_OK);
    CHECK_EQ(key, XG_KEY_A);
    CHECK_EQ(mods, XG_MODIFIER_NONE);

    CHECK_EQ(XgKeyboard_MapKey(0x30u, &key, &mods), XG_OK);
    CHECK_EQ(key, XG_KEY_0);
    CHECK_EQ(XgKeyboard_MapKey(0x70u, &key, &mods), XG_OK);
    CHECK_EQ(key, XG_KEY_F1);
    CHECK_EQ(XgKeyboard_MapKey(0x10u, &key, &mods), XG_OK);
    CHECK_EQ(key, XG_KEY_SHIFT);
    CHECK_EQ(mods, XG_MODIFIER_SHIFT);
}

XG_TEST(InputKeyboard, MapKeyRejectsUnknownAndNull) {
    resetInput();
    uint32_t key = 0xABCDEFEFu;
    uint32_t mods = 0xABCDEFEFu;
    /* 负例：未登记的原生键码 */
    CHECK_EQ(XgKeyboard_MapKey(0x9999u, &key, &mods), XG_INPUT_KEY_UNMAPPED);
    /* 出参未被改写（不是被悄悄填 0） */
    CHECK_EQ(key, 0xABCDEFEFu);
    CHECK_EQ(mods, 0xABCDEFEFu);
    /* 负例：空出参 */
    CHECK_EQ(XgKeyboard_MapKey(0x41u, nullptr, &mods), XG_BAD_PARAM);
    CHECK_EQ(XgKeyboard_MapKey(0x41u, &key, nullptr), XG_BAD_PARAM);
    /* 正例：同一入口，合法键码确实映射成功并改写出参 */
    CHECK_EQ(XgKeyboard_MapKey(0x42u, &key, &mods), XG_OK);
    CHECK_EQ(key, XG_KEY_B);
}

XG_TEST(InputKeyboard, MapKeyReportsLiveModifiers) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(30);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    /* 按下 Shift（派发 KEY_DOWN） */
    XgEvent shift = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_SHIFT);
    CHECK_EQ(XgEventQueue_Dispatch(target, &shift), XG_OK);

    uint32_t key = 0u;
    uint32_t mods = 0u;
    CHECK_EQ(XgKeyboard_MapKey(0x41u, &key, &mods), XG_OK);
    CHECK_EQ(key, XG_KEY_A);
    CHECK_EQ(mods, XG_MODIFIER_SHIFT);
}

XG_TEST(InputKeyboard, AskStateFollowsDispatchedEvents) {
    resetInput();
    Recorder rec;
    const XgHandle target = makeTarget(31);
    CHECK_EQ(registerRecorder(target, &rec), XG_OK);

    uint8_t state = 0xFFu;
    CHECK_EQ(XgKeyboard_AskState(XG_KEY_A, &state), XG_OK);
    CHECK_EQ(state, XG_KEY_STATE_UP);

    XgEvent down = makeKeyEvent(XG_EVENT_KEY_DOWN, target, XG_KEY_A);
    CHECK_EQ(XgEventQueue_Dispatch(target, &down), XG_OK);
    CHECK_EQ(XgKeyboard_AskState(XG_KEY_A, &state), XG_OK);
    CHECK_EQ(state, XG_KEY_STATE_DOWN);

    XgEvent up = makeKeyEvent(XG_EVENT_KEY_UP, target, XG_KEY_A);
    CHECK_EQ(XgEventQueue_Dispatch(target, &up), XG_OK);
    CHECK_EQ(XgKeyboard_AskState(XG_KEY_A, &state), XG_OK);
    CHECK_EQ(state, XG_KEY_STATE_UP);

    /* 负例：越界键码 / 空出参 */
    CHECK_EQ(XgKeyboard_AskState(0xFFFFu, &state), XG_RANGE);
    CHECK_EQ(XgKeyboard_AskState(XG_KEY_A, nullptr), XG_BAD_PARAM);
}

XG_TEST(InputKeyboard, IsModifierClassification) {
    resetInput();
    CHECK(XgKeyboard_IsModifier(XG_KEY_SHIFT));
    CHECK(XgKeyboard_IsModifier(XG_KEY_CONTROL));
    CHECK(XgKeyboard_IsModifier(XG_KEY_ALT));
    CHECK(XgKeyboard_IsModifier(XG_KEY_META));
    CHECK(!XgKeyboard_IsModifier(XG_KEY_A));
    CHECK(!XgKeyboard_IsModifier(XG_KEY_F1));
}

XG_TEST(InputKeyboard, AskRepeatReturnsDefaults) {
    resetInput();
    int32_t delayMs = 0;
    int32_t rateHz = 0;
    CHECK_EQ(XgKeyboard_AskRepeat(&delayMs, &rateHz), XG_OK);
    CHECK(delayMs > 0);
    CHECK(rateHz > 0);
    /* 负例：空出参 */
    CHECK_EQ(XgKeyboard_AskRepeat(nullptr, &rateHz), XG_BAD_PARAM);
    CHECK_EQ(XgKeyboard_AskRepeat(&delayMs, nullptr), XG_BAD_PARAM);
}
