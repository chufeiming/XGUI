/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ProgressImpl.h
 *  模块:   widget（L7 控件与样式） / internal（进度条控件内部实现）
 *  职责:   进度条控件的默认绘制与内部查询入口（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgProgress_*` 七个冻结导出。
 *
 *      **不确定态是独立状态，不是"特殊值"**（冻结头说明）：总量未知时"当前
 *      进度"根本不存在——把它表达成 value == 0 或 value == max 会让上层无法
 *      区分"刚开始"与"总量未知"。故本实现用**显式布尔** `indeterminate`，
 *      并把它映射到 `XG_STATE_BUSY`（09 篇 §4.2 的 T17）。
 *
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调
 *      又无钩子表时**什么都不画**——kind 默认绘制需要核心在派发处补一次按
 *      kind 的分派。本头提供 `XgIProgress_DefaultPaint()`，形状与
 *      `XgWidgetPaintFn` 一致，可直接挂在该分派上。**接线由主智能体完成**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/progress、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIProgress_DefaultPaint
 *  不变量: 最大值 >= 最小值；完成比例恒在 [0.0, 1.0] 内；不确定态下当前值
 *          保留但不参与绘制
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 进度条控件真实实现）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_PROGRESSIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_PROGRESSIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Progress.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 进度条的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**轨道**（整条控件矩形，样式默认背景色）+ **已填充段**
 *       （宽度 = 控件宽 × 完成比例，样式默认前景色）。不确定态下不画已
 *       填充段，改画一条**游走带**（宽度 = 控件宽的 1/4，位置随绘制次数
 *       前进并回绕）——这是"总量未知"的视觉表达。
 * @note 绘制**不含文字**（百分比文本需 L3 排版，控件层不自行排版）；需要
 *       文字的宿主请经 `XgWidget_SetHooks()` 覆盖本实现。
 */
XgStatus XgIProgress_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_PROGRESSIMPL_H */
