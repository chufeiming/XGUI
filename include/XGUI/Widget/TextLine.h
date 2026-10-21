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
 *      **密码态是"显示策略"而不是"另一种值"**：密码输入的**值仍是明文**
 *      （否则剪贴板、输入法、无障碍朗读都拿不到真值），只是绘制期以掩码
 *      呈现。这与 `XG_STYLE_PROP_CARET_COLOR` 属同一层——显示归显示，值归值。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgTextLine、XG_ROLE_TEXTLINE_DEFAULT、XgTextLine_*
 *  不变量: 文本恒为 NUL 结尾的 UTF-8；超长写入被拒（返回 XG_RANGE）而不截断；
 *          XG_STATE_READONLY 置位时编辑接口返回 XG_READONLY
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：单行输入值模型骨架）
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

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_TEXTLINE_H */
