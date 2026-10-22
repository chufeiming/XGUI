/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Keyboard.cpp
 *  模块:   input（L5 输入与事件） / keyboard（逻辑键、键位映射与按键状态）
 *  职责:   平台原生键码 → 逻辑键/修饰键的映射、每键独立状态机、修饰键判定与重复参数
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **物理键与逻辑键分离**：原生键码是"键位位置"，逻辑键是"当前布局下的字
 *      符语义"。冻结面只有一个 `XgKeyboard_MapKey(nativeCode, ...)` 入口，故
 *      本层内置一张规范映射表（以 Win32 虚拟键码为规范空间），保证"同一份代码
 *      在不同平台行为一致且可测"（03 篇 §10.5 的同源纪律）。映射表覆盖不了平台
 *      差异 ⇒ 响亮失败：查不到的原生键码返回 `XG_INPUT_KEY_UNMAPPED`（MILD 级），
 *      不写出参——上层据此知道"该键在当前布局下无对应逻辑键"，而不是拿到一个被
 *      悄悄填成 0 的假值。
 *
 *      **每键独立状态机**：不是"键盘有一个状态"，而是"每个逻辑键有 UP/DOWN/
 *      REPEAT 三态"。IME 消费掉的按键不推进状态这条规则需要"IME 是否消费该键"
 *      的信号，而冻结面没有该入口（契约缺口，见交付报告）⇒ 本层对所有经过派发
 *      的按键事件推进状态。
 *
 *      **修饰键掩码是实时快照**：`MapKey` 返回的 `modifiers` = 当前按下的修饰
 *      键掩码 ∪ 该键自身蕴含的修饰键（如按 Shift 时映射 'A' 得到 SHIFT|A）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、input/keyboard、
 *          input/internal/inputcore（同层与向下）
 *  导出:   XgKeyboard_MapKey/AskState/IsModifier/AskRepeat
 *  不变量: 每个逻辑键的状态至多一个；映射表对同一 nativeCode 恒定；
 *          修饰键掩码只含 XG_MODIFIER_* 位
 *  线程:   状态表由互斥保护；查询为只读
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *      2026-10-23  rev2  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *============================================================================*/
#include "Input/Internal/InputCore.h"

namespace {

using xgui::input::InputState;

/// 规范映射表项：原生键码（Win32 虚拟键码空间） → 逻辑键 + 该键蕴含的修饰键。
struct KeyMapEntry {
    uint32_t native;      ///< 原生键码
    uint32_t key;         ///< 逻辑键（XG_KEY_*）
    uint32_t modifier;    ///< 该键蕴含的修饰键位
};

/// 规范映射表（字母与数字按连续区间在查询时算术展开，不进表）。
constexpr KeyMapEntry kKeyMap[] = {
    {0x08u, XG_KEY_BACKSPACE, XG_MODIFIER_NONE},
    {0x09u, XG_KEY_TAB,       XG_MODIFIER_NONE},
    {0x0Du, XG_KEY_ENTER,     XG_MODIFIER_NONE},
    {0x13u, XG_KEY_PAUSE,     XG_MODIFIER_NONE},
    {0x14u, XG_KEY_CAPS_LOCK, XG_MODIFIER_CAPS_LOCK},
    {0x20u, XG_KEY_SPACE,     XG_MODIFIER_NONE},
    {0x21u, XG_KEY_PAGE_UP,   XG_MODIFIER_NONE},
    {0x22u, XG_KEY_PAGE_DOWN, XG_MODIFIER_NONE},
    {0x23u, XG_KEY_END,       XG_MODIFIER_NONE},
    {0x24u, XG_KEY_HOME,      XG_MODIFIER_NONE},
    {0x25u, XG_KEY_LEFT,      XG_MODIFIER_NONE},
    {0x26u, XG_KEY_UP,        XG_MODIFIER_NONE},
    {0x27u, XG_KEY_RIGHT,     XG_MODIFIER_NONE},
    {0x28u, XG_KEY_DOWN,      XG_MODIFIER_NONE},
    {0x2Cu, XG_KEY_PRINT_SCREEN, XG_MODIFIER_NONE},
    {0x2Du, XG_KEY_INSERT,    XG_MODIFIER_NONE},
    {0x2Eu, XG_KEY_DELETE,    XG_MODIFIER_NONE},
    {0x5Bu, XG_KEY_META,      XG_MODIFIER_META},
    {0x5Cu, XG_KEY_META,      XG_MODIFIER_META},
    {0x5Du, XG_KEY_MENU,      XG_MODIFIER_NONE},
    {0x90u, XG_KEY_NUM_LOCK,  XG_MODIFIER_NUM_LOCK},
    {0x91u, XG_KEY_SCROLL_LOCK, XG_MODIFIER_NONE},
    {0xBau, XG_KEY_SEMICOLON, XG_MODIFIER_NONE},
    {0xBBu, XG_KEY_EQUAL,     XG_MODIFIER_NONE},
    {0xBCu, XG_KEY_COMMA,     XG_MODIFIER_NONE},
    {0xBDu, XG_KEY_MINUS,     XG_MODIFIER_NONE},
    {0xBEu, XG_KEY_PERIOD,    XG_MODIFIER_NONE},
    {0xBFu, XG_KEY_SLASH,     XG_MODIFIER_NONE},
    {0xC0u, XG_KEY_GRAVE,     XG_MODIFIER_NONE},
    {0xDBu, XG_KEY_BRACKET_LEFT,  XG_MODIFIER_NONE},
    {0xDCu, XG_KEY_BACKSLASH, XG_MODIFIER_NONE},
    {0xDDu, XG_KEY_BRACKET_RIGHT, XG_MODIFIER_NONE},
    {0xDEu, XG_KEY_APOSTROPHE, XG_MODIFIER_NONE},
    {0x10u, XG_KEY_SHIFT,     XG_MODIFIER_SHIFT},
    {0x11u, XG_KEY_CONTROL,   XG_MODIFIER_CONTROL},
    {0x12u, XG_KEY_ALT,       XG_MODIFIER_ALT},
};

/// 查表（字母/数字走连续区间）。
bool lookupNative(uint32_t native, uint32_t* key, uint32_t* modifier) {
    /* 字母 A..Z（Win32 虚拟键码 0x41..0x5A，与 ASCII 大写一致） */
    if (native >= 0x41u && native <= 0x5Au) {
        *key = static_cast<uint32_t>(XG_KEY_A) + (native - 0x41u);
        *modifier = XG_MODIFIER_NONE;
        return true;
    }
    /* 数字 0..9（0x30..0x39） */
    if (native >= 0x30u && native <= 0x39u) {
        *key = static_cast<uint32_t>(XG_KEY_0) + (native - 0x30u);
        *modifier = XG_MODIFIER_NONE;
        return true;
    }
    /* 功能键 F1..F12（0x70..0x7B） */
    if (native >= 0x70u && native <= 0x7Bu) {
        *key = static_cast<uint32_t>(XG_KEY_F1) + (native - 0x70u);
        *modifier = XG_MODIFIER_NONE;
        return true;
    }
    for (const KeyMapEntry& entry : kKeyMap) {
        if (entry.native == native) {
            *key = entry.key;
            *modifier = entry.modifier;
            return true;
        }
    }
    return false;
}

/// 当前按下的修饰键掩码（**调用方须已持锁**）。
uint32_t currentModifiers(const InputState& st) {
    uint32_t mask = XG_MODIFIER_NONE;
    const uint8_t* states = st.keyboard.keyStates;
    if (states[XG_KEY_SHIFT] == XG_KEY_STATE_DOWN ||
        states[XG_KEY_SHIFT] == XG_KEY_STATE_REPEAT) {
        mask |= XG_MODIFIER_SHIFT;
    }
    if (states[XG_KEY_CONTROL] == XG_KEY_STATE_DOWN ||
        states[XG_KEY_CONTROL] == XG_KEY_STATE_REPEAT) {
        mask |= XG_MODIFIER_CONTROL;
    }
    if (states[XG_KEY_ALT] == XG_KEY_STATE_DOWN ||
        states[XG_KEY_ALT] == XG_KEY_STATE_REPEAT) {
        mask |= XG_MODIFIER_ALT;
    }
    if (states[XG_KEY_META] == XG_KEY_STATE_DOWN ||
        states[XG_KEY_META] == XG_KEY_STATE_REPEAT) {
        mask |= XG_MODIFIER_META;
    }
    if (states[XG_KEY_CAPS_LOCK] == XG_KEY_STATE_DOWN ||
        states[XG_KEY_CAPS_LOCK] == XG_KEY_STATE_REPEAT) {
        mask |= XG_MODIFIER_CAPS_LOCK;
    }
    if (states[XG_KEY_NUM_LOCK] == XG_KEY_STATE_DOWN ||
        states[XG_KEY_NUM_LOCK] == XG_KEY_STATE_REPEAT) {
        mask |= XG_MODIFIER_NUM_LOCK;
    }
    return mask;
}

}  // namespace

XgStatus XgKeyboard_MapKey(uint32_t nativeCode, uint32_t* key, uint32_t* modifiers) {
    if (key == nullptr || modifiers == nullptr) {
        return XG_BAD_PARAM;
    }
    uint32_t mappedKey = XG_KEY_NONE;
    uint32_t implied = XG_MODIFIER_NONE;
    if (!lookupNative(nativeCode, &mappedKey, &implied)) {
        return XG_INPUT_KEY_UNMAPPED;  /* 出参不写：上层据此知道"无对应逻辑键" */
    }
    InputState& st = xgui::input::inputState();
    uint32_t live = XG_MODIFIER_NONE;
    {
        std::lock_guard<std::mutex> lock(st.mutex);
        live = currentModifiers(st);
    }
    *key = mappedKey;
    *modifiers = live | implied;
    return XG_OK;
}

XgStatus XgKeyboard_AskState(uint32_t key, uint8_t* state) {
    if (state == nullptr) {
        return XG_BAD_PARAM;
    }
    if (key >= xgui::input::kKeySlotCount) {
        return XG_RANGE;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    *state = st.keyboard.keyStates[key];
    return XG_OK;
}

bool XgKeyboard_IsModifier(uint32_t key) {
    return key == XG_KEY_SHIFT || key == XG_KEY_CONTROL || key == XG_KEY_ALT ||
           key == XG_KEY_META || key == XG_KEY_CAPS_LOCK || key == XG_KEY_NUM_LOCK ||
           key == XG_KEY_SCROLL_LOCK;
}

XgStatus XgKeyboard_AskRepeat(int32_t* delayMs, int32_t* rateHz) {
    if (delayMs == nullptr || rateHz == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    *delayMs = st.keyboard.repeatDelayMs;
    *rateHz = st.keyboard.repeatRateHz;
    return XG_OK;
}
