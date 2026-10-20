/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Keyboard.h
 *  模块:   input（L5 输入与事件） / keyboard（键位与按键状态）
 *  职责:   平台无关键码、按键状态机与按键重复参数
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **物理键与逻辑键必须分离**：物理键是"键盘上第几个位置"（与布局无关），
 *      逻辑键是"这个位置在当前布局下产生什么字符"（与布局有关）。Qt 的
 *      `QKeyEvent::key()` 是**逻辑**键，`nativeVirtualKey()` 是**物理**键——
 *      二者混用是"换输入法后快捷键失效"这类 bug 的根源。
 *      XGUI 的 `key` 字段是**逻辑**键，`nativeCode` 字段保留物理位置（仅诊断）。
 *
 *      **修饰键是"按下时的快照"**，不是实时查询——否则一次按键事件被处理时
 *      若用户已松开 Ctrl，快捷键判定就会错。
 *
 *      **IME 状态下的按键语义不同**：组合进行中时，按键属于 IME 而非应用。
 *      故键盘层必须能回答"当前是否有 IME 在组合"（`XgEvent_FLAG_IME_ACTIVE`）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、input/event
 *  导出:   XgKey、XgModifier、XgKeyboard_*
 *  不变量: 键码值与平台无关且只追加；物理键映射表在布局切换时整体替换
 *  线程:   ctx-confined（键盘状态归属 UI 线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L5 输入与事件）
 *============================================================================*/
#ifndef XGUI_INPUT_KEYBOARD_H
#define XGUI_INPUT_KEYBOARD_H

#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Input/Event.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 平台无关键码（逻辑键；值只追加）[STABLE]
typedef enum XgKey {
    XG_KEY_NONE            = 0x0000,  ///< 无键
    XG_KEY_BACKSPACE       = 0x0008,  ///< 退格
    XG_KEY_TAB             = 0x0009,  ///< 制表
    XG_KEY_RETURN          = 0x000D,  ///< 回车
    XG_KEY_ESCAPE          = 0x001B,  ///< 退出
    XG_KEY_SPACE           = 0x0020,  ///< 空格
    XG_KEY_DELETE          = 0x007F,  ///< 删除
    /* 可打印 ASCII 区 0x0020–0x007E 保留给字符键 */
    XG_KEY_UP              = 0x0100,  ///< 上
    XG_KEY_DOWN            = 0x0101,  ///< 下
    XG_KEY_LEFT            = 0x0102,  ///< 左
    XG_KEY_RIGHT           = 0x0103,  ///< 右
    XG_KEY_HOME            = 0x0110,  ///< 行首
    XG_KEY_END             = 0x0111,  ///< 行尾
    XG_KEY_PAGE_UP         = 0x0112,  ///< 上翻页
    XG_KEY_PAGE_DOWN       = 0x0113,  ///< 下翻页
    XG_KEY_INSERT          = 0x0114,  ///< 插入
    XG_KEY_F1              = 0x0120,  ///< F1
    XG_KEY_F2              = 0x0121,  ///< F2
    XG_KEY_F3              = 0x0122,  ///< F3
    XG_KEY_F4              = 0x0123,  ///< F4
    XG_KEY_SHIFT           = 0x0200,  ///< Shift（修饰键）
    XG_KEY_CONTROL         = 0x0201,  ///< Ctrl（修饰键）
    XG_KEY_ALT             = 0x0202,  ///< Alt（修饰键）
    XG_KEY_META            = 0x0203,  ///< Meta/Super（修饰键）
    XG_KEY_CAPS_LOCK       = 0x0204,  ///< 大写锁定
    XG_KEY_NUM_LOCK        = 0x0205,  ///< 数字锁定
    XG_KEY_SCROLL_LOCK     = 0x0206   ///< 滚动锁定
} XgKey;

/// 修饰键掩码 [STABLE]
typedef enum XgModifier {
    XG_MODIFIER_NONE     = 0x0000,  ///< 无修饰键
    XG_MODIFIER_SHIFT    = 0x0001,  ///< Shift
    XG_MODIFIER_CONTROL  = 0x0002,  ///< Ctrl
    XG_MODIFIER_ALT      = 0x0004,  ///< Alt
    XG_MODIFIER_META     = 0x0008,  ///< Meta/Super
    XG_MODIFIER_CAPS     = 0x0010,  ///< 大写锁定生效
    XG_MODIFIER_NUM      = 0x0020   ///< 数字锁定生效
} XgModifier;

/**
 * @brief 把平台原生键码映射为平台无关键码。[STABLE]
 * @param[in]  nativeCode 平台原生码（Win32 虚拟键码 / XKB 键码 / macOS 键码）。
 * @param[out] key        平台无关键码输出（失败时不写）。
 * @param[out] modifiers  该键的修饰键状态（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM          key 为空。
 * @retval XG_INPUT_KEY_UNMAPPED 该原生码在当前布局下无映射（MILD 级）。
 * @note 映射依赖**当前键盘布局**；布局切换时整表替换。
 *       物理位置信息保留在事件的 `nativeCode` 字段（仅诊断用）。
 */
XgStatus XgKeyboard_MapKey(uint32_t nativeCode, uint32_t* key, uint32_t* modifiers);

/**
 * @brief 查询按键的当前状态。[STABLE]
 * @param[in]  key   平台无关键码。
 * @param[out] state 状态位（0 = 未按下；1 = 已按下；2 = 正在重复）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM state 为空。
 * @note 状态是**实时**的；事件里的修饰键是**按下时的快照**（见文件头说明）。
 */
XgStatus XgKeyboard_AskState(uint32_t key, uint8_t* state);

/**
 * @brief 判定是否为修饰键。[STABLE]
 * @param[in] key 平台无关键码。
 * @return true 表示是修饰键。
 */
bool XgKeyboard_IsModifier(uint32_t key);

/**
 * @brief 查询按键重复参数。[STABLE]
 * @param[out] delayMs 首次重复前的延迟毫秒数（可空）。
 * @param[out] rateHz  重复频率（次/秒；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @note 缺省值取自平台用户设置；平台不支持时返回内核默认值。
 */
XgStatus XgKeyboard_AskRepeat(int32_t* delayMs, int32_t* rateHz);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_INPUT_KEYBOARD_H */
