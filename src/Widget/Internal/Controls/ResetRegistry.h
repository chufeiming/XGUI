/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ResetRegistry.h
 *  模块:   widget（L7 控件与样式） / internal（控件注册表清扫）
 *  职责:   声明 7 个行为型控件的注册表清扫钩子与统一的清扫入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1），
 *      只在本层（Widget）内可见。
 *
 *      **为什么需要**：13 个控件各自维护一张按句柄索引的注册表（树节点、标签页、
 *      工具栏项、菜单项、分割面板、浮层内容…）。这些表在**进程退出**时必须被
 *      清扫，否则 ASan 报泄漏（实测 165 处分配 / 1.26 MB）。
 *      ⇒ 控件层提供 `XgWidget_Shutdown()` 公开入口，宿主在退出前调用它；
 *      它经本头声明的统一入口把 13 个控件的注册表一次清空。
 *
 *      **已有的 6 个钩子不由本头声明**（Menu/Tabs/Toolbar/Splitter/Popup/Tooltip
 *      各有自己的 Impl.h）——**不制造第二个载体**，避免声明漂移。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgITree_ResetRegistry、XgITable_ResetRegistry、XgIList_ResetRegistry、
 *          XgICombo_ResetRegistry、XgIStatusBar_ResetRegistry、
 *          XgIProgress_ResetRegistry、XgISeparator_ResetRegistry、
 *          XgIButton/XgILabel/XgITextLine/XgIEdit/XgIToggle/XgISlider/
 *          XgIImage/XgIPanel/XgIScroll/XgIDataView_ResetRegistry、
 *          XgIWidget_ResetControlRegistries
 *  不变量: 清扫后各控件的注册表为空；既有控件句柄一律失效
 *  线程:   ctx-confined（无控件在用时调用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（E2 集成：清偿 ASan 抓到的控件注册表泄漏）
 *      2026-10-21  rev2  补 10 个基础控件的清扫钩子（E3 批次）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_RESETREGISTRY_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_RESETREGISTRY_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

XgStatus XgITree_ResetRegistry(void);
XgStatus XgITable_ResetRegistry(void);
XgStatus XgIList_ResetRegistry(void);
XgStatus XgICombo_ResetRegistry(void);
XgStatus XgIStatusBar_ResetRegistry(void);
XgStatus XgIProgress_ResetRegistry(void);
XgStatus XgISeparator_ResetRegistry(void);

/* ── 10 个基础控件（E3 批次） ── */
XgStatus XgIButton_ResetRegistry(void);
XgStatus XgILabel_ResetRegistry(void);
XgStatus XgITextLine_ResetRegistry(void);
XgStatus XgIEdit_ResetRegistry(void);
XgStatus XgIToggle_ResetRegistry(void);
XgStatus XgISlider_ResetRegistry(void);
XgStatus XgIImage_ResetRegistry(void);
XgStatus XgIPanel_ResetRegistry(void);
XgStatus XgIScroll_ResetRegistry(void);
XgStatus XgIDataView_ResetRegistry(void);

/**
 * @brief 清扫**全部**行为型控件的注册表（退出时调用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 幂等；调用后各控件的既有句柄一律失效。
 */
XgStatus XgIWidget_ResetControlRegistries(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_RESETREGISTRY_H */
