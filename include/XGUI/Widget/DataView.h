/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   DataView.h
 *  模块:   widget（L7 控件与样式） / dataview（数据视图控件：表格/卡片投影与单元格取文）
 *  职责:   数据视图控件的数据源绑定、呈现形态、列定义与单元格取文
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **`View.h` 与本头是"数据源"与"显示"的两件事，名字相近但职责相反**：
 *      `XgView`（Widget/View.h）是**数据源 + 行委托**——它按索引产出一个
 *      行节点，并管住虚拟化窗口、节点回收与复用池（09 篇 §8.1）；本头的
 *      `XgDataView` 是**把数据画成表格/卡片的控件**——它决定数据以什么形态
 *      呈现（网格还是卡片）、有哪些列、每格写什么字。故 DataView **消费**
 *      一个 View，而不是取代它：虚拟化、节点回收、委托工厂一律经 `XgView_*`
 *      走，本头不重复实现。
 *
 *      **列与单元格文本是"呈现层的事实"，因此由本头持有**：数据源只回答
 *      "第 i 行是什么"，不回答"第 i 行第 j 列显示成什么样"。列标题、列宽与
 *      单元格取文都属于投影，必须与数据源解耦——同一个数据源要在表格视图与
 *      卡片视图里各画一次。
 *
 *      **角色在创建后不可变，故网格与卡片的 a11y 角色不同**：本头默认取
 *      `XG_A11Y_ROLE_TABLE`；若宿主以卡片形态呈现，应在控件**可见之前**
 *      调 `XgA11y_Register()` 改注册为 GROUP（角色不可后改，见 A11y.h）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/view、widget/widget
 *          （仅允许向下依赖）
 *  导出:   XgDataView、XG_ROLE_DATAVIEW_DEFAULT、XgDataView*
 *  不变量: 列数非负；列索引落在 [0, 列数)；数据源至多一个且恒有效
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：数据视图值模型骨架）
 *============================================================================*/
#ifndef XGUI_WIDGET_DATAVIEW_H
#define XGUI_WIDGET_DATAVIEW_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/View.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 数据视图控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：由 `XgWidget_Create(XG_WIDGET_KIND_VIEW, parent, &w)`
/// 创建后直接当作 `XgDataView` 使用。不另设一套创建路径。
typedef XgHandle XgDataView;

/// 数据视图控件的默认可访问角色 [STABLE]
#define XG_ROLE_DATAVIEW_DEFAULT XG_A11Y_ROLE_TABLE

/**
 * @brief 绑定数据源。[STABLE]
 * @param[in] view  数据视图控件句柄。
 * @param[in] source 数据源（`XgView`；XG_HANDLE_NULL 表示解除绑定）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 数据源是**借用**：控件不取得数据源的所有权（数据源本身是控件树中的
 *       一员，其寿命由控件树决定），控件只持有引用。
 * @see XgDataView_AskSource()
 */
XgStatus XgDataView_SetSource(XgDataView view, XgView source);

/**
 * @brief 查询数据源。[STABLE]
 * @param[in]  view  数据视图控件句柄。
 * @param[out] out   数据源句柄（未绑定时为 XG_HANDLE_NULL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgDataView_SetSource()
 */
XgStatus XgDataView_AskSource(XgDataView view, XgView* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_DATAVIEW_H */
