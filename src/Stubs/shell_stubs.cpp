/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   shell_stubs.cpp
 *  模块:   shell（L8 窗口外壳） / stubs（骨架期桩实现）
 *  职责:   L8 窗口外壳 层公共头的**骨架期桩实现**（自动生成，勿手改）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件由 `tools/gen_stubs.py` 自动生成，请勿手工编辑。**
 *
 *      存在的理由：接口先行冻结了公共头，而实现按工作流批次推进。在实现
 *      落地之前，每个导出函数都必须**有符号**——否则它就是"幽灵 API"
 *      （公共头有声明、src 无实现，链接期才暴露）。本仓的纪律是：
 *      **骨架期的未实现 API 返回 `XG_NOT_IMPLEMENTED`（MILD 级），绝不返回
 *      伪成功**——否则并行开发期会出现"编译过、行为错"的假绿灯。
 *
 *      **出参写零值**：失败路径也必须把出参写成确定值，避免调用方在错误
 *      处理里打印到未初始化内存（01 篇 §6 的两段式失败契约精神）。
 *
 *      真实实现落地后**重新运行生成器**即可自动摘掉对应桩。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   本文件实现的全部 L8 窗口外壳 层公共头导出函数
 *  不变量: 所有桩恒返回 XG_NOT_IMPLEMENTED（MILD）或等价的零值
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  自动生成（骨架期桩）
 *============================================================================*/

#include "XGUI/Shell/Menu.h"
#include "XGUI/Shell/Notify.h"
#include "XGUI/Shell/Shell.h"
#include "XGUI/Shell/TitleBar.h"
#include "XGUI/Shell/Tray.h"

#include "XGUI/Core/Status.h"


#include <string.h>


#ifdef __cplusplus
extern "C" {
#endif

/* XGUI/Shell/Menu.h */
XgStatus XgMenu_AddItem(XgMenu menu, XgMenuItem parent, XgMenuItemId id, const char* label, XgMenuItem* item) {
    if (item != NULL) { *item = 0; }
    (void)menu;
    (void)parent;
    (void)id;
    (void)label;
    (void)item;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Menu.h */
XgStatus XgMenu_Create(XgMenu* out) {
    if (out != NULL) { *out = 0; }
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Menu.h */
XgStatus XgMenu_Destroy(XgMenu menu) {
    (void)menu;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Menu.h */
XgStatus XgMenu_FindById(XgMenu menu, XgMenuItemId id, XgMenuItem* item) {
    if (item != NULL) { *item = 0; }
    (void)menu;
    (void)id;
    (void)item;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Menu.h */
XgStatus XgMenu_SetLabel(XgMenuItem item, const char* label) {
    (void)item;
    (void)label;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Menu.h */
XgStatus XgMenu_SetShortcut(XgMenuItem item, uint32_t keyCode, uint32_t mods) {
    (void)item;
    (void)keyCode;
    (void)mods;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Menu.h */
XgStatus XgMenu_SetStateCallback(XgMenuItem item, XgMenuStateFn fn, void* user) {
    (void)item;
    (void)fn;
    (void)user;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Menu.h */
XgStatus XgMenu_ShowContext(XgMenu menu, XgWindow parent, int32_t x, int32_t y) {
    (void)menu;
    (void)parent;
    (void)x;
    (void)y;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Notify.h */
XgStatus XgNotify_AskSupported(bool* supported) {
    if (supported != NULL) { *supported = 0; }
    (void)supported;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Notify.h */
XgStatus XgNotify_Send(XgApplication app, XgNotifyLevel level, const char* title, const char* body) {
    (void)app;
    (void)level;
    (void)title;
    (void)body;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Shell.h */
XgStatus XgShell_AskActualDecor(XgWindow window, XgShellDecor* out) {
    if (out != NULL) { *out = static_cast<XgShellDecor>(0); }
    (void)window;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Shell.h */
XgStatus XgShell_PopModal(XgWindow window) {
    (void)window;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Shell.h */
XgStatus XgShell_PushModal(XgWindow window) {
    (void)window;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Shell.h */
XgStatus XgShell_QueryModalDepth(int32_t* depth) {
    if (depth != NULL) { *depth = 0; }
    (void)depth;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/TitleBar.h */
XgStatus XgTitleBar_AskLayout(XgWindow window, XgTitleBarLayout* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)window;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/TitleBar.h */
XgStatus XgTitleBar_SetButtonVisible(XgWindow window, XgTitleBarButton button, bool visible) {
    (void)window;
    (void)button;
    (void)visible;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/TitleBar.h */
XgStatus XgTitleBar_SetLayout(XgWindow window, const XgTitleBarLayout* layout) {
    (void)window;
    (void)layout;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Tray.h */
XgStatus XgTray_AskSupported(bool* supported) {
    if (supported != NULL) { *supported = 0; }
    (void)supported;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Tray.h */
XgStatus XgTray_Create(XgTrayIcon* out) {
    if (out != NULL) { *out = 0; }
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Tray.h */
XgStatus XgTray_Destroy(XgTrayIcon icon) {
    (void)icon;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Tray.h */
XgStatus XgTray_SetIcon(XgTrayIcon icon, const char* imageRef) {
    (void)icon;
    (void)imageRef;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Tray.h */
XgStatus XgTray_SetMenu(XgTrayIcon icon, XgMenu menu) {
    (void)icon;
    (void)menu;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Shell/Tray.h */
XgStatus XgTray_SetTooltip(XgTrayIcon icon, const char* tooltip) {
    (void)icon;
    (void)tooltip;
    return XG_NOT_IMPLEMENTED;
}

#ifdef __cplusplus
} /* extern "C" */
#endif
