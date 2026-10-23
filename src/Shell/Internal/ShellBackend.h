/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ShellBackend.h
 *  模块:   shell（L8 窗口外壳） / internal（可选服务后端注册）
 *  职责:   托盘/通知/菜单呈现/装饰能力的内部后端注册表
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：只在本层（Shell）内可见。
 *      **托盘与通知是"可选服务"，不是核心能力**（25 篇 §5、20 篇 Q3）：内核
 *      只提供**模型 + 能力协商**，具体协议（StatusNotifier / Shell_NotifyIcon
 *      / Toast / libnotify）由可选后端实现。故本文件定义后端接口与注册表：
 *      **未注册后端 ⇒ 能力查询为 false、创建/发送返回 XG_UNSUPPORTED（MILD）**，
 *      宿主据此隐藏入口，而不是拿到"假成功"。
 *
 *      **菜单呈现与菜单模型分离**（Shell/Menu.h 文件头）：模型在内核，呈现由
 *      宿主决定（内核绘制的弹出窗口，或平台原生菜单）。呈现者由
 *      `XgI_Shell_SetMenuPresenter` 注册；未注册 ⇒ `XgMenu_ShowContext` 返回
 *      XG_UNSUPPORTED。
 *      **装饰能力提供者**：Wayland 等平台不允许客户端自绘标题栏。外壳层据此
 *      把"请求自绘"降级为"原生装饰"（Shell.h 的不变式：请求 ≠ 结果）。
 *      未注册提供者 ⇒ 视为"平台不反对自绘"（**契约缺口**，见交付报告）。
 *
 *      **后端指针是 borrowed**：注册方须保证结构体与 user 上下文在注销前有效。
 *------------------------------------------------------------------------------
 *  依赖:   shell/menu、shell/notify（仅本层可见）
 *  导出:   XgShellTrayBackend、XgShellNotifyBackend、XgShellMenuPresenterFn、
 *          XgShellDecorProviderFn、XgI_Shell_Set*、XgI_Shell_ResetBackends、
 *          XgI_Shell_Ask*Backend
 *  不变量: 同一时刻每类后端至多注册一个；注销后相关能力查询立即变为 false
 *  线程:   注册表加锁（进程级共享）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：可选服务后端注册）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_SHELL_INTERNAL_SHELLBACKEND_H
#define XGUI_SHELL_INTERNAL_SHELLBACKEND_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Menu.h"
#include "XGUI/Shell/Notify.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 托盘后端（可选组件实现）。[INTERNAL]
 *
 * 字段语义：
 *   · `create`  创建一个后端图标；`backendIcon` 由**后端拥有**，内核只持有
 *                借用视图（随 `destroy` 失效）。
 *   · `destroy` 销毁后端图标。
 *   · `setIcon` / `setTooltip` / `setMenu` 转发属性；返回码原样上抛
 *                （如 XG_DRAW_IMAGE_DECODE / XG_DRAW_IMAGE_LIMIT）。
 */
typedef struct XgShellTrayBackend {
    XgStatus (*create)(void* user, XgHandle icon, void** backendIcon);
    void     (*destroy)(void* user, void* backendIcon);
    XgStatus (*setIcon)(void* user, void* backendIcon, const char* imageRef);
    XgStatus (*setTooltip)(void* user, void* backendIcon, const char* tooltip);
    XgStatus (*setMenu)(void* user, void* backendIcon, XgMenu menu);
} XgShellTrayBackend;

/// 通知后端（可选组件实现）。[INTERNAL]
typedef struct XgShellNotifyBackend {
    XgStatus (*send)(void* user, XgHandle app, XgNotifyLevel level,
                     const char* title, const char* body);
} XgShellNotifyBackend;

/// 菜单呈现者（把菜单模型交给宿主呈现：内核弹出窗口或平台原生菜单）。[INTERNAL]
typedef XgStatus (*XgShellMenuPresenterFn)(void* user, XgMenu menu, XgWindow parent,
                                           int32_t x, int32_t y);

/// 装饰能力提供者：返回 true 表示平台允许客户端自绘标题栏。[INTERNAL]
typedef bool (*XgShellDecorProviderFn)(void* user);

/**
 * @brief 注册托盘后端（**borrowed**：结构体与 user 须在注销前有效）。[INTERNAL]
 * @param[in] backend 后端接口（NULL = 注销）。
 * @param[in] user    透传上下文（可空）。
 */
void XgI_Shell_SetTrayBackend(const XgShellTrayBackend* backend, void* user);

/**
 * @brief 注册通知后端（**borrowed**）。[INTERNAL]
 * @param[in] backend 后端接口（NULL = 注销）。
 * @param[in] user    透传上下文（可空）。
 */
void XgI_Shell_SetNotifyBackend(const XgShellNotifyBackend* backend, void* user);

/**
 * @brief 注册菜单呈现者（**borrowed**）。[INTERNAL]
 * @param[in] presenter 呈现回调（NULL = 注销）。
 * @param[in] user       透传上下文（可空）。
 */
void XgI_Shell_SetMenuPresenter(XgShellMenuPresenterFn presenter, void* user);

/**
 * @brief 注册装饰能力提供者（**borrowed**）。[INTERNAL]
 * @param[in] provider 能力查询回调（NULL = 注销）。
 * @param[in] user      透传上下文（可空）。
 */
void XgI_Shell_SetDecorProvider(XgShellDecorProviderFn provider, void* user);

/**
 * @brief 查询当前注册的托盘后端（**borrowed**）。[INTERNAL]
 * @param[out] out 后端指针（可空；未注册时为 NULL）。
 * @param[out] user 透传上下文（可空）。
 */
void XgI_Shell_AskTrayBackend(const XgShellTrayBackend** out, void** user);

/**
 * @brief 查询当前注册的通知后端（**borrowed**）。[INTERNAL]
 * @param[out] out 后端指针（可空；未注册时为 NULL）。
 * @param[out] user 透传上下文（可空）。
 */
void XgI_Shell_AskNotifyBackend(const XgShellNotifyBackend** out, void** user);

/**
 * @brief 查询当前注册的菜单呈现者（**borrowed**）。[INTERNAL]
 * @param[out] presenter 呈现回调（可空；未注册时为 NULL）。
 * @param[out] user       透传上下文（可空）。
 */
void XgI_Shell_AskMenuPresenter(XgShellMenuPresenterFn* presenter, void** user);

/**
 * @brief 查询当前注册的装饰能力提供者（**borrowed**）。[INTERNAL]
 * @param[out] provider 能力查询回调（可空；未注册时为 NULL）。
 * @param[out] user      透传上下文（可空）。
 */
void XgI_Shell_AskDecorProvider(XgShellDecorProviderFn* provider, void** user);

/**
 * @brief 注销全部后端（测试复位用）。[INTERNAL]
 */
void XgI_Shell_ResetBackends(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_SHELL_INTERNAL_SHELLBACKEND_H */
