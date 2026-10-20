/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ListImpl.h
 *  模块:   widget（L7 控件与样式） / internal（列表控件内部实现）
 *  职责:   列表控件的默认绘制与内部查询入口（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgList_*` 十三个冻结导出。
 *
 *      **条目即控件**：本引擎的 a11y 树是控件树的**剪枝投影**（09 篇 §7.1），
 *      而可访问影子只能挂在**控件**上（`XgA11y_Register()` 的入参是控件句柄）。
 *      故列表的每个条目都对应一个**子控件**（kind = LIST），挂到列表控件下，
 *      并注册 `XG_A11Y_ROLE_LIST_ITEM` 角色 + 条目文本作为可访问名——这样
 *      屏幕阅读器才能把"第 3 项是 XX"读出来，而列表控件自身取 LIST 角色。
 *      条目控件**只承载语义**：它不参与绘制（绘制由列表控件整体完成），也
 *      不参与布局（布局引擎未落地）。
 *
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调
 *      又无钩子表时**什么都不画**——kind 默认绘制需要核心在派发处补一次按
 *      kind 的分派。本头提供 `XgIList_DefaultPaint()`，形状与
 *      `XgWidgetPaintFn` 一致，可直接挂在该分派上。**接线由主智能体完成**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/list、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIList_DefaultPaint、XgIList_AskItemWidget
 *  不变量: 条目数非负；单选模式下至多一个条目处于选中态；可见区间恒在
 *          [0, 条目数-1] 内；条目控件数恒等于条目数
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 列表控件真实实现）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_DATA_LISTIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_DATA_LISTIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/List.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 列表的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**列表底色**（整条控件矩形，样式默认背景色）+ **选中条**
 *       （每个选中条目一条高亮横带，宽度 = 控件宽，高度 = 条目高，样式
 *       默认前景色）。条目高取 `XgListItemOpts.height`（<= 0 时用默认 24
 *       逻辑像素）。
 * @note 绘制**不含文字**（字形批需要 L3 排版结果，L7 控件层不自行排版）；
 *       需要文字的宿主请经 `XgWidget_SetHooks()` 覆盖本实现。
 * @note 条目控件本身**不画任何东西**：它们只承载无障碍语义。
 */
XgStatus XgIList_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 取条目对应的可访问影子控件句柄（白盒测试用）。[INTERNAL]
 * @param[in]  list  列表控件句柄。
 * @param[in]  index 条目号（0 .. 条目数-1）。
 * @param[out] out   条目控件句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM list 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目号越界。
 */
XgStatus XgIList_AskItemWidget(XgList list, int32_t index, XgWidget* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_DATA_LISTIMPL_H */
