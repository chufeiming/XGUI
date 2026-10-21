/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Toggle.h
 *  模块:   widget（L7 控件与样式） / toggle（开关/复选/单选：勾选态与标签）
 *  职责:   开关、复选框与单选按钮的勾选态、标签与变更回调
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **三态是"勾选态"这一个值域，不是三个布尔**：未勾选 / 已勾选 / 未定，
 *      压成布尔会丢掉"部分选中"（父项下子项部分勾选时的半选）——这是文件
 *      管理器"全选/半选"必须表达的状态。故本头用**显式枚举**表达勾选态。
 *
 *      **勾选态与交互状态位是"一个事实、两个视图"**：勾选态是控件的值，
 *      `XG_STATE_CHECKED` / `XG_STATE_INDETERMINATE` 是它在交互层与 a11y
 *      层的投影（09 篇 §7.3）。二者必须**恒等**：设置勾选态即同步置/清对应
 *      状态位，反之不成立——状态位是**可外部设置**的，若允许只改状态位，
 *      控件的值与它的外观就会分叉。交互层的不变量已写明 CHECKED 与
 *      INDETERMINATE 互斥（09 篇 §4.1），本头沿用。
 *
 *      **单选互斥按"同父 + RADIO 角色"判定，不另设组对象**：单选按钮天然
 *      属于一个表单面板，同一父控件下的单选按钮互斥（GTK 语义）。若另开
 *      一个"组"对象，就要在公共面引入第二套容器概念，而它并不带来新能力。
 *      本头的取舍需要负责人裁定（见交付报告的开放问题）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgToggle、XG_ROLE_TOGGLE_DEFAULT、XG_ROLE_RADIO_DEFAULT、
 *          XgToggleCheckState、XgToggle_*
 *  不变量: 勾选态恒为 未勾选/已勾选/未定 之一；XG_STATE_CHECKED 与
 *          XG_STATE_INDETERMINATE 互斥；勾选态与两状态位恒同步
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：开关/复选/单选值模型骨架）
 *============================================================================*/
#ifndef XGUI_WIDGET_TOGGLE_H
#define XGUI_WIDGET_TOGGLE_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 开关/复选/单选控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：由 `XgWidget_Create(XG_WIDGET_KIND_TOGGLE, parent, &w)`
/// 创建后直接当作 `XgToggle` 使用。不另设一套创建路径。
typedef XgHandle XgToggle;

/// 开关/复选控件的默认可访问角色 [STABLE]
#define XG_ROLE_TOGGLE_DEFAULT XG_A11Y_ROLE_TOGGLE

/// 单选按钮的默认可访问角色 [STABLE]
///
/// 单选按钮的默认角色是 RADIO 而非 TOGGLE——AT 需要据此播报"单选按钮"
/// 而不是"开关"，二者的朗读语义与键盘行为不同。
#define XG_ROLE_RADIO_DEFAULT XG_A11Y_ROLE_RADIO

/// 勾选态（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgToggleCheckState {
    XG_TOGGLE_CHECK_UNCHECKED     = 0,  ///< 未勾选（默认）
    XG_TOGGLE_CHECK_CHECKED       = 1,  ///< 已勾选（对应 XG_STATE_CHECKED）
    XG_TOGGLE_CHECK_INDETERMINATE = 2   ///< 未定/半选（对应 XG_STATE_INDETERMINATE）
} XgToggleCheckState;

/**
 * @brief 设置勾选态。[STABLE]
 * @param[in] toggle 开关/复选/单选控件句柄。
 * @param[in] state  新的勾选态。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toggle 无效或 state 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 同步置/清 `XG_STATE_CHECKED` 与 `XG_STATE_INDETERMINATE`（二者互斥）。
 * @see XgToggle_AskCheckState()
 */
XgStatus XgToggle_SetCheckState(XgToggle toggle, XgToggleCheckState state);

/**
 * @brief 查询勾选态。[STABLE]
 * @param[in]  toggle 开关/复选/单选控件句柄。
 * @param[out] out    勾选态（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toggle 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgToggle_SetCheckState()
 */
XgStatus XgToggle_AskCheckState(XgToggle toggle, XgToggleCheckState* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_TOGGLE_H */
