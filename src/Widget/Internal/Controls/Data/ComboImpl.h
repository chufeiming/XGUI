/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ComboImpl.h
 *  模块:   widget（L7 控件与样式） / internal（组合框控件内部实现）
 *  职责:   组合框控件的默认绘制与内部查询入口（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgCombo_*` 十三个冻结导出。
 *
 *      **"当前项"与"编辑文本"是两个状态**（冻结头说明）：可编辑的组合框里，
 *      用户输入的文本可以与任何选项都不匹配——此时是"编辑态"而非"选中态"。
 *      故二者分开存：当前项索引在 [-1, 选项数-1] 内，编辑文本恒为字符串。
 *
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调
 *      又无钩子表时**什么都不画**——kind 默认绘制需要核心在派发处补一次按
 *      kind 的分派。本头提供 `XgCombo_DefaultPaint()`，形状与
 *      `XgWidgetPaintFn` 一致，可直接挂在该分派上。**接线由主智能体完成**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/combo、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgICombo_DefaultPaint
 *  不变量: 当前项索引在 [-1, 选项数-1] 内；编辑文本与选项不一致时当前项为 -1；
 *          不可编辑时编辑文本恒等于当前项文本
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 组合框控件真实实现）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_DATA_COMBOIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_DATA_COMBOIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Combo.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 组合框的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**边框盒**（整条控件矩形，样式默认边框色）+ **下拉按钮**
 *       （右端一条固定宽的竖条，样式默认背景色）+ **弹出指示**（弹出态下在
 *       按钮下方画一条高亮横条）。
 * @note 绘制**不含文字**（字形批需要 L3 排版结果，L7 控件层不自行排版）；
 *       需要文字的宿主请经 `XgWidget_SetHooks()` 覆盖本实现。
 */
XgStatus XgICombo_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_DATA_COMBOIMPL_H */
