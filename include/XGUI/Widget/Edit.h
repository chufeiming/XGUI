/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Edit.h
 *  模块:   widget（L7 控件与样式） / edit（多行文本编辑：文本、长度上限与换行策略）
 *  职责:   多行文本编辑控件的文本、长度上限、换行策略与变更回调
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **多行编辑与单行输入是"同一份值模型 + 一条换行策略"**：二者的值都只
 *      是文本、都有长度上限、都由 `XG_STATE_READONLY` 表达只读；差别只在
 *      "文本如何折行"。把这层差别做成一个枚举（换行策略）而不是两套控件，
 *      可避免"单行版与多行版语义漂移"——它们会漂移，因为两套实现会各自演化。
 *
 *      **换行策略是行为不是外观**：折行与否决定高度测量结果（高度随宽度
 *      变化），无法由样式属性推出，只能由控件持有。样式侧只管颜色、字体、
 *      行高这些静态外观。
 *
 *      **只读态用共享状态位表达，不用控件私有开关**：`XG_STATE_READONLY` 是
 *      交互层白名单里**可外部设置**的语义位之一（09 篇 §4.1）。若本头再开
 *      一个 `XgEdit_SetReadOnly()`，就会出现两个事实源，且二者可能不一致。
 *      故只读态**只**由状态位表达，编辑接口在被拒时返回 `XG_READONLY`。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgEdit、XG_ROLE_EDIT_DEFAULT、XgEditWrap、XgEditChangedFn、XgEdit_*
 *  不变量: 文本恒为 NUL 结尾的 UTF-8；超长写入被拒（返回 XG_RANGE）而不截断；
 *          XG_STATE_READONLY 置位时编辑接口返回 XG_READONLY
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：多行编辑值模型骨架）
 *      2026-10-21  rev2  追加长度上限、换行策略与变更回调（补齐行为层）
 *============================================================================*/
#ifndef XGUI_WIDGET_EDIT_H
#define XGUI_WIDGET_EDIT_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 多行文本编辑控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：由 `XgWidget_Create(XG_WIDGET_KIND_EDIT, parent, &w)`
/// 创建后直接当作 `XgEdit` 使用。不另设一套创建路径。
typedef XgHandle XgEdit;

/// 多行文本编辑控件的默认可访问角色 [STABLE]
#define XG_ROLE_EDIT_DEFAULT XG_A11Y_ROLE_TEXT_BOX

/// 换行策略（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgEditWrap {
    XG_EDIT_WRAP_NONE = 0,  ///< 不折行：超宽部分由横向滚动查看
    XG_EDIT_WRAP_CHAR = 1,  ///< 按字符折行：可在任意字符间断开
    XG_EDIT_WRAP_WORD = 2   ///< 按词折行：词内不断开（默认）
} XgEditWrap;

/**
 * @brief 多行文本变更回调类型（用户编辑后触发）。[STABLE]
 * @param[in] edit 多行文本编辑控件句柄。
 * @param[in] text 变更后的文本（UTF-8；**borrowed**，仅回调内有效）。
 * @param[in] user 注册时传入的用户数据。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_OK 回调正常完成。
 * @note 回调在控件的亲和线程上、事件派发栈内被调用。
 * @note 回调**仅在用户交互**引发时触发；`XgEdit_SetText()` 不触发。
 * @see XgEdit_SetChangedHandler()
 */
typedef XgStatus (*XgEditChangedFn)(XgEdit edit, const char* text, void* user);

/**
 * @brief 设置多行编辑的文本。[STABLE]
 * @param[in] edit 多行文本编辑控件句柄。
 * @param[in] text 文本内容（UTF-8；NUL 结尾；调用方保证在调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   edit 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_READONLY     控件处于只读态（XG_STATE_READONLY 置位）。
 * @retval XG_RANGE        文本超过长度上限（**不静默截断**）。
 * @note 控件**复制**文本（调用方可在返回后复用其缓冲区）。
 * @see XgEdit_AskText()
 */
XgStatus XgEdit_SetText(XgEdit edit, const char* text);

/**
 * @brief 查询多行编辑的文本。[STABLE]
 * @param[in]  edit 多行文本编辑控件句柄。
 * @param[out] out  文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len  文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   edit 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgEdit_SetText()
 */
XgStatus XgEdit_AskText(XgEdit edit, const char** out, int32_t* len);

/**
 * @brief 设置文本长度上限。[STABLE]
 * @param[in] edit      多行文本编辑控件句柄。
 * @param[in] maxLength 长度上限（字节数；>= 0；0 表示不限）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   edit 无效或 maxLength 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 上限收紧时不会截断既有文本——超长文本保留，后续编辑被拒并在提交时
 *       返回 `XG_RANGE`（**不静默丢字**）。
 * @see XgEdit_AskMaxLength()
 */
XgStatus XgEdit_SetMaxLength(XgEdit edit, int32_t maxLength);

/**
 * @brief 查询文本长度上限。[STABLE]
 * @param[in]  edit 多行文本编辑控件句柄。
 * @param[out] out  长度上限（字节数；0 表示不限）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   edit 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgEdit_SetMaxLength()
 */
XgStatus XgEdit_AskMaxLength(XgEdit edit, int32_t* out);

/**
 * @brief 设置换行策略。[STABLE]
 * @param[in] edit 多行文本编辑控件句柄。
 * @param[in] wrap 换行策略。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   edit 无效或 wrap 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 换行策略改变测量结果 ⇒ 设置后触发该控件到根的路径上的子树级失效。
 * @see XgEdit_AskWrap()
 */
XgStatus XgEdit_SetWrap(XgEdit edit, XgEditWrap wrap);

/**
 * @brief 查询换行策略。[STABLE]
 * @param[in]  edit 多行文本编辑控件句柄。
 * @param[out] out  换行策略（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   edit 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgEdit_SetWrap()
 */
XgStatus XgEdit_AskWrap(XgEdit edit, XgEditWrap* out);

/**
 * @brief 注册文本变更回调。[STABLE]
 * @param[in] edit 多行文本编辑控件句柄。
 * @param[in] fn   变更回调（可空 ⇒ 清除回调并丢弃 user）。
 * @param[in] user 用户数据（回调时原样回传；控件**不拥有**它）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   edit 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **生命周期**：控件持有 fn 与 user 的**借用**副本；控件销毁时**不调用**
 *       回调、**不释放** user。
 * @warning 回调在事件派发栈内被调用 ⇒ 回调内**不得**销毁或摘除该控件。
 * @see XgEditChangedFn
 */
XgStatus XgEdit_SetChangedHandler(XgEdit edit, XgEditChangedFn fn, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_EDIT_H */
