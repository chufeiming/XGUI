/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TableImpl.h
 *  模块:   widget（L7 控件与样式） / internal（表格控件内部实现）
 *  职责:   表格控件的默认绘制与内部查询入口（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgTable_*` 四个冻结导出。
 *
 *      **表头/行/单元格各有角色**（冻结头说明）：表格本体取 TABLE；表头、行、
 *      单元格分别取 HEADER / ROW / CELL。由于可访问影子只能挂在**控件**上，
 *      故表格的每个表头、每一行、每个单元格都对应一个**子控件**，挂在表格
 *      控件（表头、行）或行控件（单元格）之下。选中态写在**单元格控件**上
 *      （`XG_STATE_SELECTED`），屏幕阅读器逐格朗读时才能报出"已选中"。
 *
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调
 *      又无钩子表时**什么都不画**——kind 默认绘制需要核心在派发处补一次按
 *      kind 的分派。本头提供 `XgITable_DefaultPaint()`，形状与
 *      `XgWidgetPaintFn` 一致，可直接挂在该分派上。**接线由主智能体完成**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/table、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgITable_DefaultPaint、XgITable_AskCellWidget
 *  不变量: 行列数非负；单元格文本数恒等于 行数 × 列数；单元格控件数恒等于
 *          单元格文本数；选中区为空时 rowFirst > rowLast
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 表格控件真实实现）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_DATA_TABLEIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_DATA_TABLEIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Table.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 表格的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**表头带**（顶部一条固定高度横带，样式默认边框色）+
 *       **网格线**（每个单元格边界一条 1 逻辑像素宽的线）+ **选区高亮**
 *       （选中矩形区域，样式默认前景色）。列宽取 `XgTable_AskColumnWidth()`。
 * @note 绘制**不含文字**（字形批需要 L3 排版结果，L7 控件层不自行排版）；
 *       需要文字的宿主请经 `XgWidget_SetHooks()` 覆盖本实现。
 */
XgStatus XgITable_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 取单元格对应的可访问影子控件句柄（白盒测试用）。[INTERNAL]
 * @param[in]  table  表格控件句柄。
 * @param[in]  row    行号。
 * @param[in]  column 列号。
 * @param[out] out    单元格控件句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM table 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       行号或列号越界。
 */
XgStatus XgITable_AskCellWidget(XgTable table, int32_t row, int32_t column, XgWidget* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_DATA_TABLEIMPL_H */
