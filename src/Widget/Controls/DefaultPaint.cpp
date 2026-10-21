/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   DefaultPaint.cpp
 *  模块:   widget（L7 控件与样式） / controls（按 kind 的默认绘制分派）
 *  职责:   把 23 个控件的默认绘制器按控件种类分派给核心（13 行为型 + 10 基础型）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **一个文件集中全部控件的默认绘制器**——它是唯一需要"同时认识全部
 *      控件"的地方（其它文件各自只认识自己那一个）。
 *
 *      **为什么分派在核心之外**：核心（`Widget.cpp`）是 L7 的底座，不该
 *      认识全部具体控件；让它 include 每个控件的内部头会把"控件数量"
 *      变成核心的耦合面。⇒ 本文件承担这层耦合，核心只依赖一个**单函数**
 *      的内部头（`Internal/DefaultPaint.h`）。
 *
 *      **绘制器由核心调用**（不是本文件调用）：绘制期的"禁止修改状态"记账
 *      在核心，默认绘制必须走同一条路径。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/widget、widget/internal/defaultpaint
 *          （同层依赖；各控件内部头为同层依赖）
 *  导出:   XgIWidget_DefaultPaint
 *  不变量: 返回的绘制器签名与 `XgWidgetPaintFn` 一致；无默认绘制的 kind 返回空
 *  线程:   ctx-confined（无状态；纯查表）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（E2 集成：接上 13 个控件的 kind 默认绘制）
 *      2026-10-21  rev2  接上 10 个基础控件的默认绘制（E3 批次：值模型落地）
 *============================================================================*/
#include "Widget/Internal/DefaultPaint.h"

#include "Widget/Internal/Controls/Basic/ButtonImpl.h"
#include "Widget/Internal/Controls/Basic/DataViewImpl.h"
#include "Widget/Internal/Controls/Basic/EditImpl.h"
#include "Widget/Internal/Controls/Basic/ImageImpl.h"
#include "Widget/Internal/Controls/Basic/LabelImpl.h"
#include "Widget/Internal/Controls/Basic/PanelImpl.h"
#include "Widget/Internal/Controls/Basic/ScrollImpl.h"
#include "Widget/Internal/Controls/Basic/SliderImpl.h"
#include "Widget/Internal/Controls/Basic/TextLineImpl.h"
#include "Widget/Internal/Controls/Basic/ToggleImpl.h"
#include "Widget/Internal/Controls/Chrome/ProgressImpl.h"
#include "Widget/Internal/Controls/Chrome/SeparatorImpl.h"
#include "Widget/Internal/Controls/Chrome/SplitterImpl.h"
#include "Widget/Internal/Controls/Chrome/StatusBarImpl.h"
#include "Widget/Internal/Controls/Chrome/TabsImpl.h"
#include "Widget/Internal/Controls/Chrome/ToolbarImpl.h"
#include "Widget/Internal/Controls/Data/ComboImpl.h"
#include "Widget/Internal/Controls/Data/ListImpl.h"
#include "Widget/Internal/Controls/Data/TableImpl.h"
#include "Widget/Internal/Controls/Data/TreeImpl.h"
#include "Widget/Internal/Controls/Overlay/MenuImpl.h"
#include "Widget/Internal/Controls/Overlay/PopupImpl.h"
#include "Widget/Internal/Controls/Overlay/TooltipImpl.h"

XgWidgetPaintFn XgIWidget_DefaultPaint(XgWidgetKind kind) {
    switch (kind) {
    /* ── 数据展示 ── */
    case XG_WIDGET_KIND_TREE:   return &XgITree_DefaultPaint;
    case XG_WIDGET_KIND_TABLE:  return &XgITable_DefaultPaint;
    case XG_WIDGET_KIND_LIST:   return &XgIList_DefaultPaint;
    case XG_WIDGET_KIND_COMBO:  return &XgICombo_DefaultPaint;
    /* ── 结构与状态 ── */
    case XG_WIDGET_KIND_TABS:      return &XgITabs_DefaultPaint;
    case XG_WIDGET_KIND_SPLITTER:  return &XgISplitter_DefaultPaint;
    case XG_WIDGET_KIND_TOOLBAR:   return &XgIToolbar_DefaultPaint;
    case XG_WIDGET_KIND_STATUSBAR: return &XgIStatusBar_DefaultPaint;
    case XG_WIDGET_KIND_PROGRESS:  return &XgIProgress_DefaultPaint;
    case XG_WIDGET_KIND_SEPARATOR: return &XgISeparator_DefaultPaint;
    /* ── 浮层与瞬态 ── */
    case XG_WIDGET_KIND_MENU:    return &XgIMenu_DefaultPaint;
    case XG_WIDGET_KIND_TOOLTIP: return &XgITooltip_DefaultPaint;
    case XG_WIDGET_KIND_POPUP:   return &XgIPopup_DefaultPaint;
    /* ── 基础控件（E3 批次落地：值模型 + 默认绘制） ── */
    case XG_WIDGET_KIND_BUTTON:  return &XgIButton_DefaultPaint;
    case XG_WIDGET_KIND_LABEL:   return &XgILabel_DefaultPaint;
    case XG_WIDGET_KIND_TEXT:    return &XgITextLine_DefaultPaint;
    case XG_WIDGET_KIND_EDIT:    return &XgIEdit_DefaultPaint;
    case XG_WIDGET_KIND_TOGGLE:  return &XgIToggle_DefaultPaint;
    case XG_WIDGET_KIND_SLIDER:  return &XgISlider_DefaultPaint;
    case XG_WIDGET_KIND_IMAGE:   return &XgIImage_DefaultPaint;
    case XG_WIDGET_KIND_PANEL:   return &XgIPanel_DefaultPaint;
    case XG_WIDGET_KIND_SCROLL:  return &XgIScroll_DefaultPaint;
    case XG_WIDGET_KIND_VIEW:    return &XgIDataView_DefaultPaint;
    /* ── 其余种类无默认绘制 ⇒ 调用方走"不画"路径（不是画空壳） ── */
    default: return nullptr;
    }
}
