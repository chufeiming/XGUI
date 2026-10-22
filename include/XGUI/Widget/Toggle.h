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
 *      管理器"全选/半选"必须表达的状态。故本头用显式枚举表达勾选态。
 *
 *      **勾选态与交互状态位是"一个事实、两个视图"**：状态位是唯一存储，
 *      勾选态是它的读侧视图（09 篇 §7.3）。`XG_STATE_CHECKED` /
 *      `XG_STATE_INDETERMINATE` 属交互层白名单里可外部设置的语义位；
 *      若控件另存一份勾选态，就会出现两个事实源，二者可能分叉（状态位已置
 *      而控件值未置 ⇒ "到底勾没勾"没有答案）。故控件不缓存第二份：读勾选态
 *      即读状态位，设勾选态即写状态位（并保证 CHECKED 与 INDETERMINATE 互斥）。
 *      外部直写状态位是"低层入口"：`XgInteraction_SetState()` 能置
 *      `XG_STATE_CHECKED`，此时勾选态随之改变（单一存储的必然结果），但
 *      不触发 RADIO 同父互斥、不触发变更回调——那两项是控件层语义。
 *      需要互斥与回调的宿主请走 `XgToggle_SetCheckState()`。
 *
 *      **单选互斥按"同父 + RADIO 角色"判定，不另设组对象**：单选按钮天然
 *      属于一个表单面板，同一父控件下的单选按钮互斥（GTK 语义）。若另开
 *      一个"组"对象，就要在公共面引入第二套容器概念，而它并不带来新能力。
 *      本头的取舍需要负责人裁定（见交付报告的开放问题）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgToggle、XG_ROLE_TOGGLE_DEFAULT、XG_ROLE_RADIO_DEFAULT、
 *          XgToggleCheckState、XgToggleToggledFn、XgToggle_*
 *  不变量: 勾选态恒为 未勾选/已勾选/未定 之一；XG_STATE_CHECKED 与
 *          XG_STATE_INDETERMINATE 互斥；勾选态与两状态位**恒同步**
 *          （状态位为唯一存储 ⇒ 同步恒成立，不依赖"同步动作"）
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：开关/复选/单选值模型骨架）
 *      2026-10-21  rev2  追加标签与变更回调（补齐交互层）
 *      2026-10-21  rev3  勾选态改为「状态位唯一存储」（消除第二事实源）
 *      2026-10-23  rev4  「说明」4→3 段：合并「勾选态与状态位单一存储」与「外部直写状态位是低层入口」（wD14p：D-14 公共头盒式头「说明」段收敛）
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
 * @brief 勾选态变更回调类型（用户激活后触发）。[STABLE]
 * @param[in] toggle 开关/复选/单选控件句柄。
 * @param[in] state  变更后的勾选态。
 * @param[in] user   注册时传入的用户数据。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_OK 回调正常完成。
 * @note 回调在控件的亲和线程上、事件派发栈内被调用。
 * @note 回调**仅在用户交互**引发时触发；`XgToggle_SetCheckState()` 不触发。
 * @see XgToggle_SetToggledHandler()
 */
typedef XgStatus (*XgToggleToggledFn)(XgToggle toggle, XgToggleCheckState state, void* user);

/**
 * @brief 设置勾选态。[STABLE]
 * @param[in] toggle 开关/复选/单选控件句柄。
 * @param[in] state  新的勾选态。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toggle 无效或 state 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 同步置/清 `XG_STATE_CHECKED` 与 `XG_STATE_INDETERMINATE`（二者互斥）。
 * @note 状态位是勾选态的**唯一存储**：本函数是**受控入口**（附带 RADIO 同父
 *       互斥）；经 `XgInteraction_SetState()` 直写状态位同样会改变
 *       勾选态，但**不**触发互斥。
 * @note **本函数不触发变更回调**（回调仅由**用户交互**引发，见
 *       `XgToggleToggledFn`）——程序化改值若也触发回调，会让宿主在设置初值时
 *       收到"用户操作"事件 ⇒ 回环与假事件。
 * @note 角色为 RADIO 且本控件被置为已勾选时，同一父控件下其它 RADIO 角色
 *       控件的勾选态被**自动取消**（单选互斥）。
 * @note ⚠ **RADIO 角色的登记顺序**：可访问角色**创建后不可变** ⇒ 若本控件要按
 *       RADIO 语义互斥，宿主须在**首次调用任何 `XgToggle_*` 之前**用
 *       `XgA11y_Register()` 显式登记 RADIO 角色；否则控件按默认角色工作，
 *       互斥判定不成立。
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
 * @note 勾选态由状态位**推导**（单一存储），故本读值不会与交互层状态分叉。
 * @see XgToggle_SetCheckState()
 */
XgStatus XgToggle_AskCheckState(XgToggle toggle, XgToggleCheckState* out);

/**
 * @brief 设置开关旁的标签文本。[STABLE]
 * @param[in] toggle 开关/复选/单选控件句柄。
 * @param[in] text   标签文本（UTF-8；NUL 结尾；调用方保证在调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toggle 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 控件**复制**文本（调用方可在返回后复用其缓冲区）。
 * @note 标签文本同时充当可访问名称的来源之一（显式设置的可访问名称优先）。
 * @see XgToggle_AskLabel()
 */
XgStatus XgToggle_SetLabel(XgToggle toggle, const char* text);

/**
 * @brief 查询开关旁的标签文本。[STABLE]
 * @param[in]  toggle 开关/复选/单选控件句柄。
 * @param[out] out    标签文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len    文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toggle 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgToggle_SetLabel()
 */
XgStatus XgToggle_AskLabel(XgToggle toggle, const char** out, int32_t* len);

/**
 * @brief 注册勾选态变更回调。[STABLE]
 * @param[in] toggle 开关/复选/单选控件句柄。
 * @param[in] fn     变更回调（可空 ⇒ 清除回调并丢弃 user）。
 * @param[in] user   用户数据（回调时原样回传；控件**不拥有**它）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toggle 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **生命周期**：控件持有 fn 与 user 的**借用**副本；控件销毁时**不调用**
 *       回调、**不释放** user。
 * @warning 回调在事件派发栈内被调用 ⇒ 回调内**不得**销毁或摘除该控件。
 * @see XgToggleToggledFn
 */
XgStatus XgToggle_SetToggledHandler(XgToggle toggle, XgToggleToggledFn fn, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_TOGGLE_H */
