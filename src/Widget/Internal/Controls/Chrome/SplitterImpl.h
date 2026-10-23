/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   SplitterImpl.h
 *  模块:   widget（L7 控件与样式） / internal（分割器内部实现）
 *  职责:   分割器控件的默认绘制、默认度量与有效 a11y 角色入口（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgSplitter_*` 十二个冻结导出。
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调又无
 *      钩子表时**什么都不画**——kind 默认绘制需要核心在派发处补一次按 kind 的
 *      分派。本头提供 `XgISplitter_DefaultPaint()`，签名与 `XgWidgetPaintFn`
 *      一致，可直接挂在该分派上；宿主亦可经 `XgWidget_SetHooks()` 覆盖它。
 *
 *      **拖拽三段式在公共面上，绘制只看状态**：分隔条"按下—移动—松开"三段由
 *      `XgSplitter_BeginDrag()` / `XgSplitter_DragTo()` / `XgSplitter_EndDrag()`
 *      驱动；默认绘制只读控件的交互状态位（`XG_STATE_DRAGGING`）决定分隔条
 *      用不用强调色——**拖拽态只有一个真相**：状态机里的那一位。
 *
 *      **有效 a11y 角色可查**：`XgA11y_Register()` 在平台映射缺失时返回
 *      `XG_A11Y_MAPPING_MISSING` 并**不建立影子**。故本头另给
 *      `XgISplitter_AskRole()`：它返回本控件**应当承担**的角色（取自
 *      `XG_ROLE_SPLITTER_DEFAULT`），使"角色选对了没有"可被白盒测试直接断言。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、layout/layout、widget/a11y、widget/splitter、
 *          widget/widget（仅允许向下或同层依赖）
 *  导出:   XgISplitter_DefaultPaint、XgISplitter_Measure、XgISplitter_AskRole、
 *          XgISplitter_ResetRegistry
 *  不变量: 面板数非负；尺寸数组长度恒等于面板数；拖拽中至多一个分隔条被激活；
 *          默认绘制不越出控件矩形；有效角色恒为 XG_ROLE_SPLITTER_DEFAULT
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 分割器控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_SPLITTERIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_SPLITTERIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Splitter.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 分割器的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：①**分隔条**（每个分隔条一条厚度为 `XgSplitter_AskHandleWidth()`
 *       的实心带，边框色）；②拖动中的那条分隔条改用强调色（`XG_STATE_DRAGGING`
 *       置位时）——这是"正在拖哪一条"的唯一视觉提示。
 * @note 面板区域**不画**（面板是子控件，由核心另行绘制）。
 * @note 颜色取自 `XgStyle_AskDefault(SPLITTER, …)`；样式层当前没有 SPLITTER
 *       专有默认色时用内置兜底色（边框 0.35/0.37/0.42、强调 0.20/0.45/0.80）。
 */
XgStatus XgISplitter_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 分割器的默认度量（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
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
 * @note 首选尺寸 = 各面板期望尺寸之和 + (面板数-1) × 分隔条厚度（沿排布轴）；
 *       最小尺寸 = (面板数-1) × 分隔条厚度。
 */
XgStatus XgISplitter_Measure(XgWidget w, float availWidth, float availHeight,
                              XgMeasureMode mode, XgMeasureResult* out, void* user);

/**
 * @brief 查询分割器的有效可访问角色。[INTERNAL]
 * @param[in]  w   控件句柄。
 * @param[out] out 角色（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 恒返回 `XG_ROLE_SPLITTER_DEFAULT`（= SPLITTER）；分隔条本身取
 *       SEPARATOR，但分隔条在本实现里不是控件（无独立句柄），故不进 a11y 树
 *       （契约缺口，已登记）。
 */
XgStatus XgISplitter_AskRole(XgWidget w, XgA11yRole* out);

/**
 * @brief 清空分割器注册表（测试与退出清扫用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 释放全部分割器状态；调用后既有控件句柄的控件状态一律重建。
 */
XgStatus XgISplitter_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_SPLITTERIMPL_H */
