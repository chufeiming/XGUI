/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ResetRegistry.cpp
 *  模块:   widget（L7 控件与样式） / controls（控件注册表清扫派发）
 *  职责:   把 13 个行为型控件 + 视图的注册表清扫钩子收到一处
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **一个文件集中"谁要清扫"**——它是唯一需要同时认识全部控件的地方
 *      （核心 `Widget.cpp` 只依赖一个单函数的内部头，不认识 13 个具体控件）。
 *
 *      **为什么需要**：ASan 实测 165 处分配 / 1.26 MB 泄漏——13 个控件的注册表
 *      在进程退出时从不清扫。⇒ 控件层的关闭流程（`XgWidget_Shutdown()`）经
 *      本入口把它们一次清空。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIWidget_ResetControlRegistries
 *  不变量: 返回后各控件注册表为空；既有控件句柄一律失效
 *  线程:   ctx-confined（无控件在用时调用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（E2 集成：清偿 ASan 抓到的控件注册表泄漏）
 *============================================================================*/
#include "Widget/Internal/Controls/ResetRegistry.h"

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
#include "Widget/Internal/Controls/Chrome/SplitterImpl.h"
#include "Widget/Internal/Controls/Chrome/TabsImpl.h"
#include "Widget/Internal/Controls/Chrome/ToolbarImpl.h"
#include "Widget/Internal/Controls/Overlay/MenuImpl.h"
#include "Widget/Internal/Controls/Overlay/PopupImpl.h"
#include "Widget/Internal/Controls/Overlay/TooltipImpl.h"
#include "Widget/Internal/ViewImpl.h"

XgStatus XgIWidget_ResetControlRegistries(void) {
    /* ── 已有清扫钩子的 6 个控件 + 视图 ── */
    (void)XgIMenu_ResetRegistry();
    (void)XgITabs_ResetRegistry();
    (void)XgIToolbar_ResetRegistry();
    (void)XgISplitter_ResetRegistry();
    (void)XgIPopup_ResetRegistry();
    (void)XgITooltip_ResetRegistry();
    (void)XgIView_ResetRegistry();
    /* ── 本批新增清扫钩子的 7 个控件 ── */
    (void)XgITree_ResetRegistry();
    (void)XgITable_ResetRegistry();
    (void)XgIList_ResetRegistry();
    (void)XgICombo_ResetRegistry();
    (void)XgIStatusBar_ResetRegistry();
    (void)XgIProgress_ResetRegistry();
    (void)XgISeparator_ResetRegistry();
    /* ── 10 个基础控件（E3 批次落地） ── */
    (void)XgIButton_ResetRegistry();
    (void)XgILabel_ResetRegistry();
    (void)XgITextLine_ResetRegistry();
    (void)XgIEdit_ResetRegistry();
    (void)XgIToggle_ResetRegistry();
    (void)XgISlider_ResetRegistry();
    (void)XgIImage_ResetRegistry();
    (void)XgIPanel_ResetRegistry();
    (void)XgIScroll_ResetRegistry();
    (void)XgIDataView_ResetRegistry();
    return XG_OK;
}
