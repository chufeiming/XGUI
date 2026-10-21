/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Button.h
 *  模块:   widget（L7 控件与样式） / button（按钮：文本、图标与点击回调）
 *  职责:   按钮控件的文本、图标与点击回调
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **按钮是最小可交互控件，也是交互契约的第一块样板**（09 篇 §7.1）：
 *      它的全部可见状态只有三态（normal / hover / pressed），而这三态**不是
 *      三个 API**，而是由 `XG_STATE_HOVERED` / `XG_STATE_ACTIVE` /
 *      `XG_STATE_PRESSED` 三个**外部不可设置**的瞬时视觉位推导出来的。
 *      若给按钮开 `XgButton_SetHovered()` 这类接口，等于把状态机的推导结果
 *      暴露成可写状态 ⇒ 悬停态会与真实指针位置脱节。
 *
 *      **点击回调的持有方是控件，`user` 的持有方是宿主**（见 @note）：控件持有
 *      一份函数指针与 `user` 的**借用**副本；控件销毁时**不调用**回调、也
 *      **不释放** `user`。把回调生命周期写死在这层，是为了不让每个上层框架
 *      各自发明一套（Qt 的父子析构序、GTK 的 signal 引用计数，在纯 C ABI 下
 *      都无处安放）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgButton、XG_ROLE_BUTTON_DEFAULT、XgButton_*
 *  不变量: 按钮文本恒为 NUL 结尾的 UTF-8；点击回调至多一个；XG_STATE_DISABLED
 *          置位时不触发点击回调
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：按钮值模型骨架）
 *============================================================================*/
#ifndef XGUI_WIDGET_BUTTON_H
#define XGUI_WIDGET_BUTTON_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 按钮控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：按钮**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_BUTTON, parent, &w)` 创建后直接当作
/// `XgButton` 使用。不另设一套创建路径。
typedef XgHandle XgButton;

/// 按钮控件的默认可访问角色 [STABLE]
#define XG_ROLE_BUTTON_DEFAULT XG_A11Y_ROLE_BUTTON

/**
 * @brief 设置按钮文本。[STABLE]
 * @param[in] button 按钮控件句柄。
 * @param[in] text   按钮文本（UTF-8；NUL 结尾；调用方保证在调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   button 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 控件**复制**文本（调用方可在返回后复用其缓冲区）。
 * @see XgButton_AskText()
 */
XgStatus XgButton_SetText(XgButton button, const char* text);

/**
 * @brief 查询按钮文本。[STABLE]
 * @param[in]  button 按钮控件句柄。
 * @param[out] out    按钮文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len    文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   button 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgButton_SetText()
 */
XgStatus XgButton_AskText(XgButton button, const char** out, int32_t* len);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_BUTTON_H */
