/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   DefaultPaint.h
 *  模块:   widget（L7 控件与样式） / internal（按控件种类的默认绘制分派）
 *  职责:   由控件种类查出该种类的默认绘制器（无则返回空）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1），
 *      只在本层（Widget）内可见。
 *
 *      **为什么需要**：控件在既无绘制回调、又无钩子表时**什么都不画**
 *      ——那不是"默认外观"，是"没画"。13 个行为型控件各自实现了默认绘制
 *      （`XgI<Name>_DefaultPaint`），但核心需要一个**按 kind 的分派**
 *      才能用上它们。
 *
 *      **为什么返回函数指针而不是直接调用**：绘制期记账（`gPaintDepth`）
 *      在**核心**里——默认绘制也必须走同一条路径，否则"绘制期内禁止修改状态"
 *      这条纪律对默认绘制失效。⇒ 核心取到绘制器后，由核心统一调用。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIWidget_DefaultPaint
 *  不变量: 返回的绘制器签名与 `XgWidgetPaintFn` 一致；无默认绘制的 kind 返回空
 *  线程:   ctx-confined（无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（E2 集成：接上 13 个控件的 kind 默认绘制）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_DEFAULTPAINT_H
#define XGUI_WIDGET_INTERNAL_DEFAULTPAINT_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 查某控件种类的默认绘制器。[INTERNAL]
 * @param[in] kind 控件种类。
 * @return 该种类的默认绘制器；**该种类无默认绘制时返回 NULL**（调用方据此
 *         走"不画"的路径，而不是画一个空壳）。
 * @note 返回的绘制器**由核心调用**（绘制期记账在核心，见文件头说明）。
 */
XgWidgetPaintFn XgIWidget_DefaultPaint(XgWidgetKind kind);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_DEFAULTPAINT_H */
