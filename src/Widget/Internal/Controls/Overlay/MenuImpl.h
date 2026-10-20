/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   MenuImpl.h
 *  模块:   widget（L7 控件与样式） / internal（菜单控件内部实现）
 *  职责:   菜单控件的默认绘制、默认度量与有效 a11y 角色入口（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgMenuWidget_*` 十个冻结导出与 `XgMenuEntry` 句柄。
 *
 *      **菜单项不是控件**：菜单项在本实现里是**条目记录**（文本 + 种类 + 标志位
 *      + 快捷键 + 勾选态），由 `XgMenuEntry` 句柄标识，但没有控件句柄——故菜单项
 *      不进 a11y 树、不可单独获得焦点。菜单控件本身的角色是 MENU。
 *
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调又无
 *      钩子表时什么都不画——kind 默认绘制需要核心在派发处补一次按 kind 的分派。
 *      本头提供 `XgIMenu_DefaultPaint()`，签名与 `XgWidgetPaintFn` 一致。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、layout/layout、widget/a11y、widget/menu、
 *          widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIMenu_DefaultPaint、XgIMenu_Measure、XgIMenu_AskRole、
 *          XgIMenu_ResetRegistry
 *  不变量: 菜单项父子关系无环（深度 <= XG_WIDGET_TREE_DEPTH_MAX）；同一父下的
 *          兄弟按插入序排列；勾选态在未勾选/已勾选/部分勾选三者之一；默认绘制
 *          不越出控件矩形；有效角色恒为 XG_ROLE_MENU_DEFAULT
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 菜单控件真实实现）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_OVERLAY_MENUIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_OVERLAY_MENUIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Menu.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 菜单的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：①**菜单底板**（整条菜单矩形，背景色）；②**边框**（上下左右
 *       四条 1 逻辑像素的带，边框色）；③**勾选标记带**（已勾选根级项左侧一条
 *       强调色窄带——"哪些项是开的"的唯一视觉锚点）。
 * @note 颜色取自 `XgStyle_AskDefault(MENU, …)`；样式层当前没有 MENU 专有默认
 *       色时用内置兜底色（背景 0.18/0.18/0.20、边框 0.35/0.37/0.42、强调
 *       0.20/0.45/0.80）。
 * @note 绘制**不含文字**（字形批需要 L3 排版结果，L7 控件层不自行排版）。
 */
XgStatus XgIMenu_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 菜单的默认度量（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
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
 * @note 首选尺寸 = 根级项数 × 行高（行高按字号 × 1.6 估算）× 项宽（按最长文本
 *       估算）；最小尺寸 = 单行。
 */
XgStatus XgIMenu_Measure(XgWidget w, float availWidth, float availHeight, XgMeasureMode mode,
                          XgMeasureResult* out, void* user);

/**
 * @brief 查询菜单的有效可访问角色。[INTERNAL]
 * @param[in]  w   控件句柄。
 * @param[out] out 角色（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 恒返回 `XG_ROLE_MENU_DEFAULT`（= MENU）；菜单项的角色是 MENU_ITEM，但
 *       菜单项不是控件（无控件句柄），故不进 a11y 树（契约缺口，已登记）。
 */
XgStatus XgIMenu_AskRole(XgWidget w, XgA11yRole* out);

/**
 * @brief 清空菜单注册表与菜单项表（测试与退出清扫用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 释放全部菜单状态与菜单项；调用后既有菜单项句柄一律失效。
 */
XgStatus XgIMenu_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_OVERLAY_MENUIMPL_H */
