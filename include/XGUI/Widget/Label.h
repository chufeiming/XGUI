/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Label.h
 *  模块:   widget（L7 控件与样式） / label（标签：静态文本与换行）
 *  职责:   标签控件的静态文本、换行策略与可访问语义
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **标签是"纯显示"控件，但绝不是"无语义"的控件**（09 篇 §7.5）：可见且
 *      可绘制的控件若没有可访问影子，开发构建下**断言失败**、CI 门禁**判红**。
 *      故标签默认取 `XG_A11Y_ROLE_LABEL` 进入 a11y 树作为静态文本——它不可
 *      聚焦、不可交互，但**必须**能被屏幕阅读器读到。若某块标签只是装饰性
 *      占位，宿主应调 `XgA11y_MarkDecorative()` 把它移出 a11y 树。
 *
 *      **标签的对齐不是本头的 API，而是样式属性**（09 篇 §5.4）：对齐由
 *      `XG_STYLE_PROP_TEXT_ALIGN` 表达，样式在**绑定期**编译成扁平属性表，
 *      绘制期只做 O(1) 查表（零选择器匹配）。若在控件头另开一个
 *      `XgLabel_SetAlign()`，就等于在样式体系之外再造第二套外观事实源。
 *
 *      **换行是行为而不是外观，故必须显式建模**：换行与否决定控件的测量结果
 *      （多行文本的高度随宽度变化），它无法从样式属性推出，只能由控件持有。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgLabel、XG_ROLE_LABEL_DEFAULT、XgLabel_*
 *  不变量: 标签文本恒为 NUL 结尾的 UTF-8；换行关闭时标签高度恒为单行高
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：标签值模型骨架）
 *      2026-10-21  rev2  追加换行开关（补齐行为层）
 *============================================================================*/
#ifndef XGUI_WIDGET_LABEL_H
#define XGUI_WIDGET_LABEL_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 标签控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：标签**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &w)` 创建后直接当作
/// `XgLabel` 使用。不另设一套创建路径。
typedef XgHandle XgLabel;

/// 标签控件的默认可访问角色 [STABLE]
#define XG_ROLE_LABEL_DEFAULT XG_A11Y_ROLE_LABEL

/**
 * @brief 设置标签文本。[STABLE]
 * @param[in] label 标签控件句柄。
 * @param[in] text  标签文本（UTF-8；NUL 结尾；调用方保证在调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   label 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 控件**复制**文本（调用方可在返回后复用其缓冲区）。
 * @see XgLabel_AskText()
 */
XgStatus XgLabel_SetText(XgLabel label, const char* text);

/**
 * @brief 查询标签文本。[STABLE]
 * @param[in]  label 标签控件句柄。
 * @param[out] out   标签文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len   文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   label 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgLabel_SetText()
 */
XgStatus XgLabel_AskText(XgLabel label, const char** out, int32_t* len);

/**
 * @brief 设置是否换行。[STABLE]
 * @param[in] label 标签控件句柄。
 * @param[in] wrap  true 表示按控件宽度折行，false 表示单行显示。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   label 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 换行改变测量结果 ⇒ 设置后触发该控件到根的路径上的子树级失效。
 * @see XgLabel_AskWrap()
 */
XgStatus XgLabel_SetWrap(XgLabel label, bool wrap);

/**
 * @brief 查询是否换行。[STABLE]
 * @param[in]  label 标签控件句柄。
 * @param[out] out   是否换行（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   label 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgLabel_SetWrap()
 */
XgStatus XgLabel_AskWrap(XgLabel label, bool* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_LABEL_H */
