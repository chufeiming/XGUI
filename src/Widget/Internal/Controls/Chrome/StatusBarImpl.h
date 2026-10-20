/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   StatusBarImpl.h
 *  模块:   widget（L7 控件与样式） / internal（状态栏控件内部实现）
 *  职责:   状态栏控件的默认绘制与内部查询入口（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgStatusBar_*` 八个冻结导出。
 *
 *      **分区矩形由控件自己算**：状态栏是**单行**控件——它没有子控件，也
 *      没有布局引擎替它摆放分区。分区矩形只能由状态栏依据"控件宽度 + 各分区
 *      伸缩比"自行求解（这正是 `XgStatusBar_AskSectionRect()` 的存在理由）。
 *
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调
 *      又无钩子表时**什么都不画**——kind 默认绘制需要核心在派发处补一次按
 *      kind 的分派。本头提供 `XgStatusBar_DefaultPaint()`，形状与
 *      `XgWidgetPaintFn` 一致，可直接挂在该分派上。**接线由主智能体完成**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/statusbar、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIStatusBar_DefaultPaint
 *  不变量: 分区数非负；伸缩比 >= 0；分区矩形恒互不重叠且横向并起来等于控件宽
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 状态栏控件真实实现）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_STATUSBARIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_STATUSBARIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/StatusBar.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 状态栏的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**分区底色**（整条控件矩形，样式默认背景色）+ **分区分隔
 *       竖线**（每个分区左边界处一条 1 逻辑像素宽的竖线，样式默认边框色）。
 * @note 绘制**不含文字**（字形批需要 L3 排版结果，L7 控件层不自行排版）；
 *       需要文字的宿主请经 `XgWidget_SetHooks()` 覆盖本实现。
 */
XgStatus XgIStatusBar_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_STATUSBARIMPL_H */
