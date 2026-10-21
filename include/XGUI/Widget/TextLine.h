/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TextLine.h
 *  模块:   widget（L7 控件与样式） / textline（单行文本输入：文本、长度上限与密码态）
 *  职责:   单行文本输入控件的文本、长度上限、密码态与变更回调
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **单行输入的值只有一段文本，选区与光标不是控件的"值"**：选区是输入
 *      交互（拖拽、Shift+方向键）的产物，属于 L5 输入与 L3 文本的领域；把它
 *      塞进控件公共头就等于引入第二套光标模型。本头因此只暴露"值"——文本、
 *      长度上限、密码态、只读态——其余交给输入层。
 *
 *      **只读态用共享状态位表达，不用控件私有开关**：`XG_STATE_READONLY` 是
 *      交互层白名单里**可外部设置**的语义位之一（09 篇 §4.1），语义是"可聚焦
 *      可复制不可编辑"。若本头再开一个 `XgTextLine_SetReadOnly()`，就会出现
 *      两个事实源，且二者可能不一致（状态位已置而私有开关未置 ⇒ 到底能不能
 *      打字没有答案）。故只读态**只**由状态位表达，编辑接口在被拒时返回
 *      `XG_READONLY`。
 *
 *      **密码态是"显示策略"而不是"另一种值"，但呈现面必须包含朗读**：密码输入
 *      的**值仍是明文**（否则剪贴板、输入法、宿主校验都拿不到真值），绘制期以
 *      掩码呈现。**无障碍朗读同样必须掩码**——屏幕阅读器会把控件文本念出来，
 *      在公共场合朗读明文密码是**信息泄漏**；故 a11y 的可访问名称、描述与朗读
 *      路径取**掩码值**而非明文。只有**程序化读取**（`XgTextLine_AskText`、
 *      宿主自办的剪贴板处理）才得明文。这与 `XG_STYLE_PROP_CARET_COLOR` 属
 *      同一层——显示归显示，值归值。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgTextLine、XG_ROLE_TEXTLINE_DEFAULT、XgTextLineChangedFn、
 *          XgTextLine_*
 *  不变量: 文本恒为 NUL 结尾的 UTF-8；超长写入被拒（返回 XG_RANGE）而不截断；
 *          XG_STATE_READONLY 置位时编辑接口返回 XG_READONLY；
 *          密码态下**绘制与无障碍朗读恒为掩码**（朗读明文即信息泄漏）
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：单行输入值模型骨架）
 *      2026-10-21  rev2  追加长度上限、密码态与变更回调（补齐行为层）
 *      2026-10-21  rev3  密码态补明「无障碍朗读亦须掩码」（防信息泄漏）
 *============================================================================*/
#ifndef XGUI_WIDGET_TEXTLINE_H
#define XGUI_WIDGET_TEXTLINE_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 单行文本输入控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：由 `XgWidget_Create(XG_WIDGET_KIND_TEXT, parent, &w)`
/// 创建后直接当作 `XgTextLine` 使用。不另设一套创建路径。
typedef XgHandle XgTextLine;

/// 单行文本输入控件的默认可访问角色 [STABLE]
#define XG_ROLE_TEXTLINE_DEFAULT XG_A11Y_ROLE_TEXT_BOX

/**
 * @brief 单行文本变更回调类型（用户编辑后触发）。[STABLE]
 * @param[in] line  单行文本输入控件句柄。
 * @param[in] text  变更后的文本（UTF-8；**borrowed**，仅回调内有效）。
 * @param[in] user  注册时传入的用户数据。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_OK 回调正常完成。
 * @note 回调在控件的亲和线程上、事件派发栈内被调用。
 * @note 回调**仅在用户交互**引发时触发；`XgTextLine_SetText()` 不触发。
 * @see XgTextLine_SetChangedHandler()
 */
typedef XgStatus (*XgTextLineChangedFn)(XgTextLine line, const char* text, void* user);

/**
 * @brief 设置单行输入的文本。[STABLE]
 * @param[in] line 单行文本输入控件句柄。
 * @param[in] text 文本内容（UTF-8；NUL 结尾；调用方保证在调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   line 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_READONLY     控件处于只读态（XG_STATE_READONLY 置位）。
 * @retval XG_RANGE        文本超过长度上限（**不静默截断**）。
 * @note 控件**复制**文本（调用方可在返回后复用其缓冲区）。
 * @see XgTextLine_AskText()
 */
XgStatus XgTextLine_SetText(XgTextLine line, const char* text);

/**
 * @brief 查询单行输入的文本。[STABLE]
 * @param[in]  line 单行文本输入控件句柄。
 * @param[out] out  文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len  文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   line 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 密码态下返回的仍是**明文**（见头说明）。
 * @see XgTextLine_SetText()
 */
XgStatus XgTextLine_AskText(XgTextLine line, const char** out, int32_t* len);

/**
 * @brief 设置文本长度上限。[STABLE]
 * @param[in] line      单行文本输入控件句柄。
 * @param[in] maxLength 长度上限（字节数；>= 0；0 表示不限）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   line 无效或 maxLength 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 上限收紧时不会截断既有文本——超长文本保留，后续编辑被拒并在提交时
 *       返回 `XG_RANGE`（**不静默丢字**）。
 * @see XgTextLine_AskMaxLength()
 */
XgStatus XgTextLine_SetMaxLength(XgTextLine line, int32_t maxLength);

/**
 * @brief 查询文本长度上限。[STABLE]
 * @param[in]  line 单行文本输入控件句柄。
 * @param[out] out  长度上限（字节数；0 表示不限）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   line 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTextLine_SetMaxLength()
 */
XgStatus XgTextLine_AskMaxLength(XgTextLine line, int32_t* out);

/**
 * @brief 设置密码态。[STABLE]
 * @param[in] line     单行文本输入控件句柄。
 * @param[in] password true 表示以掩码呈现，false 表示明文呈现。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   line 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 密码态**只影响呈现**：文本值仍是明文，程序化读取（`XgTextLine_AskText`）
 *       与宿主自办的剪贴板操作拿到的也是明文；**但绘制与无障碍朗读一律掩码**
 *       ——朗读明文密码是信息泄漏（负责人裁定，2026-10-21）。
 * @see XgTextLine_AskPassword()
 */
XgStatus XgTextLine_SetPassword(XgTextLine line, bool password);

/**
 * @brief 查询密码态。[STABLE]
 * @param[in]  line 单行文本输入控件句柄。
 * @param[out] out  是否处于密码态（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   line 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTextLine_SetPassword()
 */
XgStatus XgTextLine_AskPassword(XgTextLine line, bool* out);

/**
 * @brief 注册文本变更回调。[STABLE]
 * @param[in] line 单行文本输入控件句柄。
 * @param[in] fn   变更回调（可空 ⇒ 清除回调并丢弃 user）。
 * @param[in] user 用户数据（回调时原样回传；控件**不拥有**它）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   line 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **生命周期**：控件持有 fn 与 user 的**借用**副本；控件销毁时**不调用**
 *       回调、**不释放** user。
 * @warning 回调在事件派发栈内被调用 ⇒ 回调内**不得**销毁或摘除该控件。
 * @see XgTextLineChangedFn
 */
XgStatus XgTextLine_SetChangedHandler(XgTextLine line, XgTextLineChangedFn fn, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_TEXTLINE_H */
