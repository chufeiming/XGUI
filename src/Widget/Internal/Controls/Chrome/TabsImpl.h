/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TabsImpl.h
 *  模块:   widget（L7 控件与样式） / internal（选项卡控件内部实现）
 *  职责:   选项卡控件的默认绘制、默认度量与有效 a11y 角色入口（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgTabs_*` 十二个冻结导出。
 *      **默认绘制的接线点**：冻结的 `Tabs.h` 十二个导出里**没有**"绘制"入口，
 *      而 `XgWidgetCore_PaintTree()` 在控件既无绘制回调又无钩子表时**什么都不画**
 *      ——kind 默认绘制需要核心在派发处补一次按 kind 的分派。本头提供
 *      `XgITabs_DefaultPaint()`，签名与 `XgWidgetPaintFn` 一致，可直接挂在该
 *      分派上；宿主亦可经 `XgWidget_SetHooks()` 覆盖它。
 *
 *      **默认度量同理**：`XgWidgetCore_Measure()` 无钩子时返回零尺寸，故
 *      `XgITabs_Measure()` 给出"页签栏厚度 + 页签宽度之和"的确定性度量，
 *      避免未接线的选项卡在布局里塌成 0×0。
 *
 *      **有效 a11y 角色可查**：`XgA11y_Register()` 在平台映射缺失时返回
 *      `XG_A11Y_MAPPING_MISSING` 并**不建立影子**（角色表与平台映射表不同步
 *      时的既有行为，见交付报告）。故本头另给 `XgITabs_AskRole()`：它返回
 *      **本控件应当承担的角色**（取自头里的 `XG_ROLE_TABS_DEFAULT`），使
 *      "角色选对了没有"可被白盒测试直接断言，而不依赖平台映射表是否已补齐。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、layout/layout、widget/a11y、widget/tabs、
 *          widget/widget（仅允许向下或同层依赖）
 *  导出:   XgITabs_DefaultPaint、XgITabs_Measure、XgITabs_AskRole、
 *          XgITabs_ResetRegistry
 *  不变量: 默认绘制不越出控件矩形；度量结果宽高均 >= 0；有效角色恒为
 *          XG_ROLE_TABS_DEFAULT；重置注册表后既有控件句柄一律失效
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 选项卡控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  **注释订正**（批次 9a 议题四连带项）：`XgITabs_AskRole`
 *                      的 @note **逐字**改写为——
 *                      「恒返回 `XG_A11Y_ROLE_TAB_LIST`（≡ 页签栏的 TAB_LIST 角色）
 *                      ——该宏 `XG_ROLE_TABS_DEFAULT` **曾**缺失（契约缺陷已登记），
 *                      现由冻结头 `Tabs.h` 以该宏表达 ⇒ 此处直接取枚举值与取宏
 *                      **等价**（宏体即该枚举值）。」
 *                      （**只改注释、逻辑不动**：返回值仍是 `XG_A11Y_ROLE_TAB_LIST`）。
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_TABSIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_TABSIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Tabs.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 选项卡的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：①**页签栏底板**（整条页签栏矩形，背景色）；②**当前页签**
 *       （当前页签的矩形，强调色 —— 它是"哪一页开着"的唯一视觉锚点）；
 *       ③**分隔线**（页签栏朝向页面区域的那条边，边框色，1 逻辑像素）。
 *       页面区域**不画**（页面是子控件，由核心另行绘制）。
 * @note 颜色取自 `XgStyle_AskDefault(TABS, …)`；样式层当前没有 TABS 专有默认
 *       色时用内置兜底色（背景 0.16/0.17/0.20、边框 0.35/0.37/0.42、强调
 *       0.20/0.45/0.80），兜底值写在此处以便主题接线后自然被覆盖。
 * @note 绘制**不含文字**（字形批需要 L3 排版结果，L7 控件层不自行排版）。
 */
XgStatus XgITabs_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 选项卡的默认度量（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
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
 * @note 首选宽度 = 各页签宽度之和 + 页签栏厚度（页签栏在左/右时为厚度之和）；
 *       最小宽度 = 页签栏厚度（页签可被裁剪）。
 */
XgStatus XgITabs_Measure(XgWidget w, float availWidth, float availHeight,
                          XgMeasureMode mode, XgMeasureResult* out, void* user);

/**
 * @brief 查询选项卡的有效可访问角色。[INTERNAL]
 * @param[in]  w   控件句柄。
 * @param[out] out 角色（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 恒返回 `XG_A11Y_ROLE_TAB_LIST`（≡ 页签栏的 TAB_LIST 角色）——该宏
 *       `XG_ROLE_TABS_DEFAULT` **曾**缺失（契约缺陷已登记），现由冻结头
 *       `Tabs.h` 以该宏表达 ⇒ 此处直接取枚举值与取宏**等价**（宏体即该枚举值）。
 * @note 单个页签的角色是 TAB，但页签在本实现里不是控件（无独立句柄），
 *       故不进 a11y 树（契约缺口，已登记）。
 */
XgStatus XgITabs_AskRole(XgWidget w, XgA11yRole* out);

/**
 * @brief 清空选项卡注册表（测试与退出清扫用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 释放全部选项卡状态；调用后既有控件句柄的控件状态一律重建。
 */
XgStatus XgITabs_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_TABSIMPL_H */
