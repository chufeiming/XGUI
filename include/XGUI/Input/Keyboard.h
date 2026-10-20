/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Keyboard.h
 *  模块:   input（L5 输入与事件） / keyboard（逻辑键、物理键与按键状态）
 *  职责:   键位映射、按键状态查询与修饰键判定
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **物理键与逻辑键必须分离**：Wayland 客户端**不能自己读键盘**——必须先
 *      从 `wl_keyboard` 的 keymap 事件拿到键位映射，再自己把**物理键**翻译成
 *      **逻辑键**（20 篇坑位 20）。X11/Win32 由系统直接给出逻辑键，X11 后端
 *      则要自己补这层映射。故内核把两者显式分开：物理键 = 键位位置（与布局
 *      无关），逻辑键 = 按当前布局的字符语义。
 *
 *      **按键状态是每键独立的**：不是"键盘有一个状态"，而是"每个逻辑键有
 *      UP/DOWN/REPEAT 三态"。IME 激活时，未被 IME 消费的按键**照常推进状态**
 *      （03 篇 §8.3），否则切换输入法会漏掉 ShiftUp。
 *
 *      **键位映射表由平台后端提供**：Win32 用虚拟键码、X11 用 keysym、
 *      Cocoa 用硬件键位——三套编码互不相同（04 篇 §5 第 23 行）。内核只持有
 *      查表结果与状态机。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XgKey、XG_KEY_*、XgPhysicalKey、XG_PHYSICAL_KEY_*、XgModifier、
 *          XG_MODIFIER_*、XgKeyState、XG_KEY_STATE_*、XgKeyboard_MapKey/
 *          AskState/IsModifier/AskRepeat
 *  不变量: 同一逻辑键的状态至多一个；映射表对同一 nativeCode 恒定（除非布局切换）
 *  线程:   ctx-confined（按键状态表属 GUI 线程；查询为只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L5 输入与事件）
 *============================================================================*/
#ifndef XGUI_INPUT_KEYBOARD_H
#define XGUI_INPUT_KEYBOARD_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 逻辑键（值即 ABI，只追加不复用；按当前布局的字符语义）
typedef enum XgKey {
    XG_KEY_NONE         = 0x00,  ///< 无键
    XG_KEY_A            = 0x01,  ///< A
    XG_KEY_B            = 0x02,  ///< B
    XG_KEY_C            = 0x03,  ///< C
    XG_KEY_D            = 0x04,  ///< D
    XG_KEY_E            = 0x05,  ///< E
    XG_KEY_F            = 0x06,  ///< F
    XG_KEY_G            = 0x07,  ///< G
    XG_KEY_H            = 0x08,  ///< H
    XG_KEY_I            = 0x09,  ///< I
    XG_KEY_J            = 0x0A,  ///< J
    XG_KEY_K            = 0x0B,  ///< K
    XG_KEY_L            = 0x0C,  ///< L
    XG_KEY_M            = 0x0D,  ///< M
    XG_KEY_N            = 0x0E,  ///< N
    XG_KEY_O            = 0x0F,  ///< O
    XG_KEY_P            = 0x10,  ///< P
    XG_KEY_Q            = 0x11,  ///< Q
    XG_KEY_R            = 0x12,  ///< R
    XG_KEY_S            = 0x13,  ///< S
    XG_KEY_T            = 0x14,  ///< T
    XG_KEY_U            = 0x15,  ///< U
    XG_KEY_V            = 0x16,  ///< V
    XG_KEY_W            = 0x17,  ///< W
    XG_KEY_X            = 0x18,  ///< X
    XG_KEY_Y            = 0x19,  ///< Y
    XG_KEY_Z            = 0x1A,  ///< Z
    XG_KEY_0            = 0x20,  ///< 0
    XG_KEY_1            = 0x21,  ///< 1
    XG_KEY_2            = 0x22,  ///< 2
    XG_KEY_3            = 0x23,  ///< 3
    XG_KEY_4            = 0x24,  ///< 4
    XG_KEY_5            = 0x25,  ///< 5
    XG_KEY_6            = 0x26,  ///< 6
    XG_KEY_7            = 0x27,  ///< 7
    XG_KEY_8            = 0x28,  ///< 8
    XG_KEY_9            = 0x29,  ///< 9
    XG_KEY_F1           = 0x30,  ///< F1
    XG_KEY_F2           = 0x31,  ///< F2
    XG_KEY_F3           = 0x32,  ///< F3
    XG_KEY_F4           = 0x33,  ///< F4
    XG_KEY_F5           = 0x34,  ///< F5
    XG_KEY_F6           = 0x35,  ///< F6
    XG_KEY_F7           = 0x36,  ///< F7
    XG_KEY_F8           = 0x37,  ///< F8
    XG_KEY_F9           = 0x38,  ///< F9
    XG_KEY_F10          = 0x39,  ///< F10
    XG_KEY_F11          = 0x3A,  ///< F11
    XG_KEY_F12          = 0x3B,  ///< F12
    XG_KEY_ESCAPE       = 0x40,  ///< Esc
    XG_KEY_TAB          = 0x41,  ///< Tab
    XG_KEY_BACKSPACE    = 0x42,  ///< Backspace
    XG_KEY_ENTER        = 0x43,  ///< Enter
    XG_KEY_SPACE        = 0x44,  ///< 空格
    XG_KEY_DELETE       = 0x45,  ///< Delete
    XG_KEY_INSERT       = 0x46,  ///< Insert
    XG_KEY_HOME         = 0x47,  ///< Home
    XG_KEY_END          = 0x48,  ///< End
    XG_KEY_PAGE_UP      = 0x49,  ///< PageUp
    XG_KEY_PAGE_DOWN    = 0x4A,  ///< PageDown
    XG_KEY_LEFT         = 0x4B,  ///< 左箭头
    XG_KEY_RIGHT        = 0x4C,  ///< 右箭头
    XG_KEY_UP           = 0x4D,  ///< 上箭头
    XG_KEY_DOWN         = 0x4E,  ///< 下箭头
    XG_KEY_SHIFT        = 0x4F,  ///< Shift
    XG_KEY_CONTROL      = 0x50,  ///< Ctrl
    XG_KEY_ALT          = 0x51,  ///< Alt
    XG_KEY_META         = 0x52,  ///< Meta（Win/Super/Command）
    XG_KEY_CAPS_LOCK    = 0x53,  ///< CapsLock
    XG_KEY_NUM_LOCK     = 0x54,  ///< NumLock
    XG_KEY_SCROLL_LOCK  = 0x55,  ///< ScrollLock
    XG_KEY_PAUSE        = 0x56,  ///< Pause
    XG_KEY_PRINT_SCREEN = 0x57,  ///< PrintScreen
    XG_KEY_MENU         = 0x58,  ///< 主菜单键
    XG_KEY_CONTEXT_MENU = 0x59,  ///< 上下文菜单键
    XG_KEY_MINUS        = 0x60,  ///< 减号
    XG_KEY_EQUAL        = 0x61,  ///< 等号
    XG_KEY_BRACKET_LEFT = 0x62,  ///< 左方括号
    XG_KEY_BRACKET_RIGHT= 0x63,  ///< 右方括号
    XG_KEY_BACKSLASH    = 0x64,  ///< 反斜杠
    XG_KEY_SEMICOLON    = 0x65,  ///< 分号
    XG_KEY_APOSTROPHE   = 0x66,  ///< 单引号
    XG_KEY_GRAVE        = 0x67,  ///< 重音键
    XG_KEY_COMMA        = 0x68,  ///< 逗号
    XG_KEY_PERIOD       = 0x69,  ///< 句点
    XG_KEY_SLASH        = 0x6A   ///< 斜杠
} XgKey;

/// 物理键位（值即 ABI，只追加不复用；键位位置，与键盘布局无关）
typedef enum XgPhysicalKey {
    XG_PHYSICAL_KEY_NONE        = 0x00,  ///< 无键位
    XG_PHYSICAL_KEY_A           = 0x01,  ///< 物理 A 键位
    XG_PHYSICAL_KEY_B           = 0x02,  ///< 物理 B 键位
    XG_PHYSICAL_KEY_C           = 0x03,  ///< 物理 C 键位
    XG_PHYSICAL_KEY_D           = 0x04,  ///< 物理 D 键位
    XG_PHYSICAL_KEY_E           = 0x05,  ///< 物理 E 键位
    XG_PHYSICAL_KEY_F           = 0x06,  ///< 物理 F 键位
    XG_PHYSICAL_KEY_G           = 0x07,  ///< 物理 G 键位
    XG_PHYSICAL_KEY_H           = 0x08,  ///< 物理 H 键位
    XG_PHYSICAL_KEY_I           = 0x09,  ///< 物理 I 键位
    XG_PHYSICAL_KEY_J           = 0x0A,  ///< 物理 J 键位
    XG_PHYSICAL_KEY_K           = 0x0B,  ///< 物理 K 键位
    XG_PHYSICAL_KEY_L           = 0x0C,  ///< 物理 L 键位
    XG_PHYSICAL_KEY_M           = 0x0D,  ///< 物理 M 键位
    XG_PHYSICAL_KEY_N           = 0x0E,  ///< 物理 N 键位
    XG_PHYSICAL_KEY_O           = 0x0F,  ///< 物理 O 键位
    XG_PHYSICAL_KEY_P           = 0x10,  ///< 物理 P 键位
    XG_PHYSICAL_KEY_Q           = 0x11,  ///< 物理 Q 键位
    XG_PHYSICAL_KEY_R           = 0x12,  ///< 物理 R 键位
    XG_PHYSICAL_KEY_S           = 0x13,  ///< 物理 S 键位
    XG_PHYSICAL_KEY_T           = 0x14,  ///< 物理 T 键位
    XG_PHYSICAL_KEY_U           = 0x15,  ///< 物理 U 键位
    XG_PHYSICAL_KEY_V           = 0x16,  ///< 物理 V 键位
    XG_PHYSICAL_KEY_W           = 0x17,  ///< 物理 W 键位
    XG_PHYSICAL_KEY_X           = 0x18,  ///< 物理 X 键位
    XG_PHYSICAL_KEY_Y           = 0x19,  ///< 物理 Y 键位
    XG_PHYSICAL_KEY_Z           = 0x1A,  ///< 物理 Z 键位
    XG_PHYSICAL_KEY_1           = 0x20,  ///< 物理数字行 1 键位
    XG_PHYSICAL_KEY_2           = 0x21,  ///< 物理数字行 2 键位
    XG_PHYSICAL_KEY_3           = 0x22,  ///< 物理数字行 3 键位
    XG_PHYSICAL_KEY_4           = 0x23,  ///< 物理数字行 4 键位
    XG_PHYSICAL_KEY_5           = 0x24,  ///< 物理数字行 5 键位
    XG_PHYSICAL_KEY_6           = 0x25,  ///< 物理数字行 6 键位
    XG_PHYSICAL_KEY_7           = 0x26,  ///< 物理数字行 7 键位
    XG_PHYSICAL_KEY_8           = 0x27,  ///< 物理数字行 8 键位
    XG_PHYSICAL_KEY_9           = 0x28,  ///< 物理数字行 9 键位
    XG_PHYSICAL_KEY_0           = 0x29,  ///< 物理数字行 0 键位
    XG_PHYSICAL_KEY_ESCAPE      = 0x40,  ///< 物理 Esc 键位
    XG_PHYSICAL_KEY_TAB         = 0x41,  ///< 物理 Tab 键位
    XG_PHYSICAL_KEY_BACKSPACE   = 0x42,  ///< 物理 Backspace 键位
    XG_PHYSICAL_KEY_ENTER       = 0x43,  ///< 物理 Enter 键位
    XG_PHYSICAL_KEY_SPACE       = 0x44,  ///< 物理空格键位
    XG_PHYSICAL_KEY_LEFT        = 0x4B,  ///< 物理左箭头键位
    XG_PHYSICAL_KEY_RIGHT       = 0x4C,  ///< 物理右箭头键位
    XG_PHYSICAL_KEY_UP          = 0x4D,  ///< 物理上箭头键位
    XG_PHYSICAL_KEY_DOWN        = 0x4E,  ///< 物理下箭头键位
    XG_PHYSICAL_KEY_LEFT_SHIFT  = 0x4F,  ///< 物理左 Shift 键位
    XG_PHYSICAL_KEY_RIGHT_SHIFT = 0x50,  ///< 物理右 Shift 键位
    XG_PHYSICAL_KEY_LEFT_CTRL   = 0x51,  ///< 物理左 Ctrl 键位
    XG_PHYSICAL_KEY_RIGHT_CTRL  = 0x52,  ///< 物理右 Ctrl 键位
    XG_PHYSICAL_KEY_LEFT_ALT    = 0x53,  ///< 物理左 Alt 键位
    XG_PHYSICAL_KEY_RIGHT_ALT   = 0x54,  ///< 物理右 Alt 键位
    XG_PHYSICAL_KEY_LEFT_META   = 0x55,  ///< 物理左 Meta 键位
    XG_PHYSICAL_KEY_RIGHT_META  = 0x56   ///< 物理右 Meta 键位
} XgPhysicalKey;

/// 修饰键掩码（位掩码；值即 ABI，只追加不复用）
typedef enum XgModifier {
    XG_MODIFIER_NONE      = 0x00000000,  ///< 无修饰键
    XG_MODIFIER_SHIFT     = 0x00000001,  ///< Shift
    XG_MODIFIER_CONTROL   = 0x00000002,  ///< Ctrl
    XG_MODIFIER_ALT       = 0x00000004,  ///< Alt
    XG_MODIFIER_META      = 0x00000008,  ///< Meta（Win/Super/Command）
    XG_MODIFIER_CAPS_LOCK = 0x00000010,  ///< CapsLock 开启
    XG_MODIFIER_NUM_LOCK  = 0x00000020   ///< NumLock 开启
} XgModifier;

/// 按键状态（值即 ABI，只追加不复用）
typedef enum XgKeyState {
    XG_KEY_STATE_UP     = 0,  ///< 抬起
    XG_KEY_STATE_DOWN   = 1,  ///< 按下
    XG_KEY_STATE_REPEAT = 2   ///< 自动重复
} XgKeyState;

/**
 * @brief 把平台原生键码映射为逻辑键与修饰键。[STABLE]
 * @param[in]  nativeCode 平台原生键码（Win32 虚拟键码 / X11 keysym / Cocoa 硬件键位）。
 * @param[out] key        逻辑键（XG_KEY_* 之一；失败时不写）。
 * @param[out] modifiers  修饰键掩码（XG_MODIFIER_* 的组合；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM          key 或 modifiers 为空。
 * @retval XG_INPUT_KEY_UNMAPPED 该原生键码在当前布局下无对应逻辑键（MILD 级）。
 * @note 映射表由平台后端提供；X11 布局切换后映射结果会变。
 */
XgStatus XgKeyboard_MapKey(uint32_t nativeCode, uint32_t* key, uint32_t* modifiers);

/**
 * @brief 查询逻辑键的当前状态。[STABLE]
 * @param[in]  key   逻辑键（XG_KEY_* 之一）。
 * @param[out] state 状态（XG_KEY_STATE_* 之一；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM state 为空。
 * @retval XG_RANGE     key 越界。
 * @note IME 消费掉的按键**不推进状态**，避免切换输入法时漏掉 ShiftUp。
 */
XgStatus XgKeyboard_AskState(uint32_t key, uint8_t* state);

/**
 * @brief 判断逻辑键是否为修饰键。[STABLE]
 * @param[in] key 逻辑键（XG_KEY_* 之一）。
 * @return true 表示该键是修饰键。
 * @note 修饰键不产生文本；判定为修饰键者可参与快捷键匹配而不进文本流。
 */
bool XgKeyboard_IsModifier(uint32_t key);

/**
 * @brief 查询按键自动重复参数。[STABLE]
 * @param[out] delayMs 首次重复延迟（毫秒；失败时不写）。
 * @param[out] rateHz  重复速率（次/秒；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM delayMs 或 rateHz 为空。
 * @note 平台差异较大（Wayland 无标准重复参数）；内核取统一值并允许后端覆盖。
 */
XgStatus XgKeyboard_AskRepeat(int32_t* delayMs, int32_t* rateHz);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_INPUT_KEYBOARD_H */
