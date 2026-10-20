/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PopupImpl.h
 *  模块:   widget（L7 控件与样式） / internal（弹出层内部实现）
 *  职责:   弹出层控件的默认绘制、默认度量、模态拦截查询与有效 a11y 角色入口
 *          （仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgPopup_*` 九个冻结导出。
 *
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调又无
 *      钩子表时什么都不画——kind 默认绘制需要核心在派发处补一次按 kind 的分派。
 *      本头提供 `XgIPopup_DefaultPaint()`，签名与 `XgWidgetPaintFn` 一致。
 *
 *      **模态拦截的落点在输入层**：模态（modal）决定"弹出期间谁能被交互"，那是
 *      **输入路由**语义（L5 派发阶段拦截），不是控件内部的事。故本头只提供
 *      `XgIPopup_AskBlocking()`——供输入层问"当前有没有可见的模态弹出层在拦截
 *      输入"；**拦截动作本身由输入层接线**（本组不修改输入层）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、layout/layout、widget/a11y、widget/popup、
 *          widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIPopup_DefaultPaint、XgIPopup_Measure、XgIPopup_AskBlocking、
 *          XgIPopup_AskRole、XgIPopup_ResetRegistry
 *  不变量: 同一时刻至多一个**模态**弹出层可见；弹出层内容至多一个控件；
 *          默认绘制不越出控件矩形；有效角色恒为 XG_ROLE_POPUP_DEFAULT
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 弹出层控件真实实现）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_OVERLAY_POPUPIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_OVERLAY_POPUPIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Popup.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 弹出层的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：①**阴影**（向右下偏移 2 逻辑像素的半透明黑块——浮层"浮"在
 *       页面之上的视觉线索）；②**背景**（弹出层矩形，背景色）；③**边框**
 *       （上下左右四条 1 逻辑像素的带，边框色）。
 * @note 颜色取自 `XgStyle_AskDefault(POPUP, …)`；样式层当前没有 POPUP 专有默认
 *       色时用内置兜底色（背景 0.20/0.20/0.22、边框 0.40/0.42/0.48）。
 * @note 绘制**不含内容**（内容是子控件，由核心另行绘制）。
 */
XgStatus XgIPopup_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 弹出层的默认度量（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in]  w            被测量的控件句柄。
 * @param[in]  availWidth   可用宽度（逻辑像素；负值表示无界）。
 * @param[in]  availHeight  可用高度（逻辑像素；负值表示无界）。
 * @param[in]  mode         度量模式（首选 / 最小）。
 * @param[out] out          度量结果（失败时不写）。
 * @param[in]  user         用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 首选尺寸 = 内容控件的度量结果（内容为空时取 0）；最小尺寸同首选。
 */
XgStatus XgIPopup_Measure(XgWidget w, float availWidth, float availHeight, XgMeasureMode mode,
                          XgMeasureResult* out, void* user);

/**
 * @brief 查询弹出层是否正在拦截输入（输入层调用）。[INTERNAL]
 * @param[in]  w   弹出层控件句柄。
 * @param[out] out 是否拦截（可见且带 XG_POPUP_FLAG_MODAL；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 输入层据此在派发阶段拦截其余控件的输入——**拦截动作在输入层**，
 *       本接口只回答"有没有弹出层在拦"。
 */
XgStatus XgIPopup_AskBlocking(XgWidget w, bool* out);

/**
 * @brief 查询弹出层的有效可访问角色。[INTERNAL]
 * @param[in]  w   控件句柄。
 * @param[out] out 角色（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 恒返回 `XG_ROLE_POPUP_DEFAULT`（= POPUP）。
 */
XgStatus XgIPopup_AskRole(XgWidget w, XgA11yRole* out);

/**
 * @brief 清空弹出层注册表（测试与退出清扫用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 释放全部弹出层状态；调用后既有控件句柄的控件状态一律重建。
 */
XgStatus XgIPopup_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_OVERLAY_POPUPIMPL_H */
