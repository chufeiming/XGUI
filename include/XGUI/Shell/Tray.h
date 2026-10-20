/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Tray.h
 *  模块:   shell（L8 窗口外壳） / tray（系统托盘）
 *  职责:   托盘图标的存在、图标更新与菜单挂接
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **托盘在各平台差异极大**：Windows 托盘是 Shell_NotifyIcon（Win32），
 *      Linux 桌面环境有 StatusNotifier/AppIndicator 等**互不兼容**的协议，
 *      macOS 至今**没有真正的系统托盘**。故托盘能力必须**能力协商**
 *      （04 篇 §3）——不可用时上层得到 `XG_UNSUPPORTED` 而不是静默失败。
 *
 *      **托盘是"可选服务"而非核心能力**：托盘在 Linux 上依赖外部守护进程
 *      （可能未运行），在 macOS 上不存在。故内核只提供**接口与状态查询**，
 *      具体协议由可选后端实现（20 篇 Q3 的裁定：托盘/通知移出内核，
 *      做成可选组件）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread
 *  导出:   XgTrayIcon、XgTray_Create/Destroy/SetIcon/SetTooltip/SetMenu/
 *          AskSupported
 *  不变量: 一个托盘图标在同一时刻至多挂一个菜单
 *  线程:   thread-affine（对象绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L8 窗口外壳）
 *============================================================================*/
#ifndef XGUI_SHELL_TRAY_H
#define XGUI_SHELL_TRAY_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Menu.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 托盘图标句柄
typedef XgHandle XgTrayIcon;

/**
 * @brief 查询当前平台是否支持系统托盘。[STABLE]
 * @param[out] supported 是否支持（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM supported 为空。
 * @note macOS 恒为 false；Linux 取决于宿主桌面环境与守护进程是否运行。
 */
XgStatus XgTray_AskSupported(bool* supported);

/**
 * @brief 创建托盘图标。[STABLE]
 * @param[in]  out 新建的托盘图标句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   out 为空。
 * @retval XG_UNSUPPORTED 当前平台无系统托盘能力。
 * @retval XG_OOM         分配失败。
 */
XgStatus XgTray_Create(XgTrayIcon* out);

/**
 * @brief 销毁托盘图标。[STABLE]
 * @param[in] icon 托盘图标句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 */
XgStatus XgTray_Destroy(XgTrayIcon icon);

/**
 * @brief 设置托盘图标图像。[STABLE]
 * @param[in] icon     托盘图标句柄。
 * @param[in] imageRef 图像资源路径（UTF-8）或内建图标标识。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    icon 无效。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_DRAW_IMAGE_DECODE 图像解码失败。
 * @retval XG_DRAW_IMAGE_LIMIT  图像超出限额。
 */
XgStatus XgTray_SetIcon(XgTrayIcon icon, const char* imageRef);

/**
 * @brief 设置托盘提示文本。[STABLE]
 * @param[in] icon  托盘图标句柄。
 * @param[in] tooltip 提示文本（UTF-8）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    icon 无效。
 * @retval XG_STALE_HANDLE 句柄悬空。
 */
XgStatus XgTray_SetTooltip(XgTrayIcon icon, const char* tooltip);

/**
 * @brief 挂接托盘右键菜单。[STABLE]
 * @param[in] icon 托盘图标句柄。
 * @param[in] menu 菜单句柄（挂接期间由托盘持有借用引用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    icon 或 menu 无效。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 菜单对象在托盘图标存活期间**必须**保持有效；先销毁菜单会留下
 *       悬空引用（宿主应先销毁托盘图标）。
 */
XgStatus XgTray_SetMenu(XgTrayIcon icon, XgMenu menu);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_SHELL_TRAY_H */
