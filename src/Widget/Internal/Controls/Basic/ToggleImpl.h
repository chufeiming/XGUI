/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ToggleImpl.h
 *  模块:   widget（L7 控件与样式） / internal（开关/复选/单选内部实现）
 *  职责:   开关控件的默认绘制、用户激活入口与内部注册表清扫入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgToggle_*` 七个冻结导出。
 *      **勾选态的"唯一存储"是交互状态位**（冻结头说明）：`XG_STATE_CHECKED` /
 *      `XG_STATE_INDETERMINATE` 是勾选态的**唯一存储**，控件**不得缓存第二份**
 *      ⇒ `XgToggle_AskCheckState()` 从状态位**推导**，不读缓存。外部经
 *      `XgInteraction_SetState()` 直写状态位时，勾选态**随之改变**（单一存储
 *      的必然结果），但**不**触发 RADIO 互斥、**不**触发回调——那两项是控件层
 *      语义。
 *
 *      **受控入口与低层入口的分工**：`XgToggle_SetCheckState()` 是**受控入口**
 *      （写状态位 + 同父同 RADIO 角色的自动互斥取消 + 变更回调）；外部直写
 *      状态位是**低层入口**（只改值，无互斥、无回调）。
 *
 *      **RADIO 角色必须先于第一次 `XgToggle_*` 调用登记**：角色创建后不可变，
 *      控件在首次使用时才登记默认角色 ⇒ 宿主若要单选按钮，应在创建控件后、
 *      调用任何 `XgToggle_*` 之前调 `XgA11y_Register(w, XG_ROLE_RADIO_DEFAULT)`。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/toggle、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIToggle_DefaultPaint、XgIToggle_Activate、XgIToggle_ResetRegistry
 *  不变量: 勾选态恒为 未勾选/已勾选/未定 之一；XG_STATE_CHECKED 与
 *          XG_STATE_INDETERMINATE 互斥；勾选态与两状态位**恒同步**
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：开关真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_TOGGLEIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_TOGGLEIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Toggle.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 开关/复选/单选的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**标记方块**（控件左侧的方形标记，边框色；勾选时填前景色）。
 *       **不含标签文字**——文字需 L3 排版，控件层不自行排版。
 */
XgStatus XgIToggle_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 用户激活开关（派发勾选态变更回调的层内入口）。[INTERNAL]
 * @param[in] w 开关控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   句柄无效或控件种类不是开关。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 语义：未勾选 ⇒ 已勾选；已勾选 ⇒ 未勾选；未定 ⇒ 已勾选。随后走**受控
 *       入口**的同一条路径（状态位 + RADIO 互斥 + 回调）。
 * @warning 回调在派发栈内被调用 ⇒ 回调内**不得**销毁或摘除该控件。
 */
XgStatus XgIToggle_Activate(XgWidget w);

/**
 * @brief 清扫开关控件的内部注册表（退出时调用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 幂等；清扫后既有控件句柄的**控件层状态**一律失效（须重新创建控件）。
 */
XgStatus XgIToggle_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_TOGGLEIMPL_H */
