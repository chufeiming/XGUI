/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TooltipImpl.h
 *  模块:   widget（L7 控件与样式） / internal（工具提示内部实现）
 *  职责:   工具提示控件的默认绘制、默认度量与有效 a11y 角色入口（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgTooltip_*` 十一个冻结导出。
 *
 *      **提示不接收输入**：工具提示自身不可聚焦、不可命中——它的可见性完全由
 *      宿主按悬停事件驱动。故本实现**不注册命中回调**，也**不申请焦点**。
 *
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调又无
 *      钩子表时什么都不画——kind 默认绘制需要核心在派发处补一次按 kind 的分派。
 *      本头提供 `XgITooltip_DefaultPaint()`，签名与 `XgWidgetPaintFn` 一致。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、layout/layout、widget/a11y、widget/tooltip、
 *          widget/widget（仅允许向下或同层依赖）
 *  导出:   XgITooltip_DefaultPaint、XgITooltip_Measure、XgITooltip_AskRole、
 *          XgITooltip_ResetRegistry
 *  不变量: 延迟与时长均 >= 0；时长为 0 表示不自动消失；同一时刻至多一个工具
 *          提示可见；默认绘制不越出控件矩形；有效角色恒为 XG_ROLE_TOOLTIP_DEFAULT
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 工具提示控件真实实现）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_OVERLAY_TOOLTIPIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_OVERLAY_TOOLTIPIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Tooltip.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 工具提示的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：①**阴影**（向右下偏移 2 逻辑像素的半透明黑块）；②**背景**
 *       （提示矩形，背景色）；③**边框**（上下左右四条 1 逻辑像素的带，边框色）。
 *       提示是浮层 ⇒ 没有背景就没有"这是一块浮层"的视觉线索，故背景与边框
 *       缺一不可。
 * @note 颜色取自 `XgStyle_AskDefault(TOOLTIP, …)`；样式层当前没有 TOOLTIP
 *       专有默认色时用内置兜底色（背景 0.12/0.12/0.14、边框 0.45/0.47/0.52）。
 * @note 绘制**不含文字**（字形批需要 L3 排版结果，L7 控件层不自行排版）。
 */
XgStatus XgITooltip_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 工具提示的默认度量（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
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
 * @note 首选尺寸 = 提示文本估算宽度 + 2×内边距，高度 = 字号 × 1.4 + 2×内边距；
 *       最小尺寸同首选（提示不可压缩——压缩会让文字被裁掉）。
 */
XgStatus XgITooltip_Measure(XgWidget w, float availWidth, float availHeight, XgMeasureMode mode,
                            XgMeasureResult* out, void* user);

/**
 * @brief 查询工具提示的有效可访问角色。[INTERNAL]
 * @param[in]  w   控件句柄。
 * @param[out] out 角色（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 恒返回 `XG_ROLE_TOOLTIP_DEFAULT`（= TOOLTIP，对应 AT-SPI 的 TOOL_TIP）。
 */
XgStatus XgITooltip_AskRole(XgWidget w, XgA11yRole* out);

/**
 * @brief 清空工具提示注册表（测试与退出清扫用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 释放全部工具提示状态；调用后既有控件句柄的控件状态一律重建。
 */
XgStatus XgITooltip_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_OVERLAY_TOOLTIPIMPL_H */
