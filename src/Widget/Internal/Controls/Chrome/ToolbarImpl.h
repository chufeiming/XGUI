/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ToolbarImpl.h
 *  模块:   widget（L7 控件与样式） / internal（工具栏内部实现）
 *  职责:   工具栏控件的默认绘制、默认度量、条目激活路由与有效 a11y 角色入口
 *          （仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgToolbar_*` 十个冻结导出。
 *      **条目不是控件**：工具栏条目在本实现里是**记录**（文字 + 提示 + 种类 +
 *      标志位），没有独立句柄，也没有独立 a11y 节点——这是与"每个条目都是控件"
 *      的实现最大的结构差异（条目若都是控件，工具栏就会有 N 个 a11y 节点与
 *      N 份焦点链，代价远大于收益）。
 *
 *      **条目的交互态落在工具栏控件上**：条目无句柄 ⇒ 无法承载交互状态位，
 *      故条目被按下/勾选时，状态位移到**工具栏控件**上（`XG_STATE_ACTIVE` /
 *      `XG_STATE_PRESSED` / `XG_STATE_CHECKED`），默认绘制读它决定条目的外观。
 *      这与"分隔线条目不计入按钮计数"同源：条目是数据，控件才是状态载体。
 *
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调又无
 *      钩子表时什么都不画——kind 默认绘制需要核心在派发处补一次按 kind 的分派。
 *      本头提供 `XgIToolbar_DefaultPaint()`，签名与 `XgWidgetPaintFn` 一致。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、layout/layout、widget/a11y、widget/toolbar、
 *          widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIToolbar_DefaultPaint、XgIToolbar_Measure、XgIToolbar_ActivateItem、
 *          XgIToolbar_AskRole、XgIToolbar_ResetRegistry
 *  不变量: 条目数非负；分隔线条目不计入按钮计数；溢出数不大于条目数；
 *          默认绘制不越出控件矩形；有效角色恒为 XG_ROLE_TOOLBAR_DEFAULT
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 工具栏控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_TOOLBARIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_TOOLBARIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Toolbar.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 工具栏的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：①**工具栏底板**（整条工具栏矩形，背景色）；②**条目块**
 *       （每个可见按钮条目一条矩形；按下态用边框色、勾选态用强调色、禁用态
 *       用边框色且不画强调）；③**分隔线条目**（一条 1 逻辑像素的竖线/横线）。
 * @note 颜色取自 `XgStyle_AskDefault(TOOLBAR, …)`；样式层当前没有 TOOLBAR
 *       专有默认色时用内置兜底色（背景 0.16/0.17/0.20、边框 0.35/0.37/0.42、
 *       强调 0.20/0.45/0.80）。
 * @note 绘制**不含文字与图标**（字形批需要 L3 排版结果，L7 控件层不自行排版）。
 */
XgStatus XgIToolbar_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 工具栏的默认度量（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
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
 * @note 首选尺寸 = 可见条目宽度之和（沿排布轴）× 条目高度；最小尺寸 = 单个
 *       条目的尺寸。
 */
XgStatus XgIToolbar_Measure(XgWidget w, float availWidth, float availHeight,
                             XgMeasureMode mode, XgMeasureResult* out, void* user);

/**
 * @brief 激活一个工具栏条目（输入层路由；条目被点击时调用）。[INTERNAL]
 * @param[in] w     工具栏控件句柄。
 * @param[in] index 条目号（0 .. 条目数-1）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM w 无效或条目号为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目号越界。
 * @note 转移语义与通用状态机一致（T3/T4）：按下置 `XG_STATE_ACTIVE` + 焦点，
 *       抬起置 `XG_STATE_PRESSED`；可勾选条目在此**翻转勾选态**并同步
 *       `XG_STATE_CHECKED` / `XG_STATE_INDETERMINATE`（部分勾选）。
 * @note 禁用条目（`XG_TOOLBAR_ITEM_FLAG_DISABLED`）不产生任何状态转移——
 *       这正是 09 篇 §4.2 的强制规则（DISABLED 下交互转移不生效）。
 */
XgStatus XgIToolbar_ActivateItem(XgWidget w, int32_t index);

/**
 * @brief 查询工具栏的有效可访问角色。[INTERNAL]
 * @param[in]  w   控件句柄。
 * @param[out] out 角色（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 恒返回 `XG_ROLE_TOOLBAR_DEFAULT`（= TOOLBAR）；条目不是控件，故没有
 *       独立的 a11y 节点（契约缺口，已登记）。
 */
XgStatus XgIToolbar_AskRole(XgWidget w, XgA11yRole* out);

/**
 * @brief 清空工具栏注册表（测试与退出清扫用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 释放全部工具栏状态；调用后既有控件句柄的控件状态一律重建。
 */
XgStatus XgIToolbar_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_TOOLBARIMPL_H */
