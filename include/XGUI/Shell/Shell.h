/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Shell.h
 *  模块:   shell（L8 窗口外壳） / shell（外壳服务聚合）
 *  职责:   窗口外壳的公共入口：装饰模式、模态窗口、模态对话框
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **外壳层是"平台能力"与"宿主体验"之间的翻译层**：平台只提供
 *      原生窗口与装饰绘制能力，而"这个应用要不要用系统标题栏""对话框是
 *      模态还是非模态"是**产品决策**。外壳层把二者隔开，使控件层
 *      （L7）完全不需要知道平台差异。
 *
 *      **模态对话框必须禁用嵌套**：模态对话框会启动**嵌套事件循环**
 *      （10 篇 §4.2）。嵌套期间用户仍可与父窗口交互，状态可能失效
 *      （用户可能关掉了触发嵌套的窗口）。故：模态栈深度有上限，
 *      超限直接拒绝；且模态对话框**禁止再打开另一个模态**。
 *
 *      **装饰模式是可协商的，不是强制的**：部分平台（如 Wayland）
 *      不允许客户端自定义标题栏，此时外壳层必须能**降级**为
 *      "无装饰"并让上层知道（通过返回的实际模式），而不是静默忽略
 *      上层请求的装饰。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread
 *  导出:   XgShellDecor、XgShellMode、XgShell_AskActualDecor/
 *          PushModal/PopModal/QueryModalDepth
 *  不变量: 模态栈深度 <= 8；同一时刻至多一个顶层模态
 *  线程:   thread-affine（模态栈归属 UI 线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L8 窗口外壳）
 *============================================================================*/
#ifndef XGUI_SHELL_SHELL_H
#define XGUI_SHELL_SHELL_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#ifdef __cplusplus
extern "C" {
#endif

/// 窗口装饰模式（请求值）[STABLE]
typedef enum XgShellDecor {
    XG_SHELL_DECOR_DEFAULT  = 0,  ///< 由平台决定（默认）
    XG_SHELL_DECOR_NONE     = 1,  ///< 无装饰（自绘）
    XG_SHELL_DECOR_NATIVE   = 2,  ///< 强制系统装饰
    XG_SHELL_DECOR_DIALOG  = 3   ///< 对话框装饰
} XgShellDecor;

/// 窗口外壳模式 [STABLE]
typedef enum XgShellMode {
    XG_SHELL_MODE_NORMAL    = 0,  ///< 普通顶层窗口
    XG_SHELL_MODE_DIALOG    = 1,  ///< 对话框
    XG_SHELL_MODE_SPLASH    = 2,  ///< 启动画面
    XG_SHELL_MODE_TOOLTIP   = 3,  ///< 工具提示
    XG_SHELL_MODE_POPUP     = 4   ///< 弹出层
} XgShellMode;

/**
 * @brief 查询平台实际采用的装饰模式。[STABLE]
 * @param[in]  window 窗口句柄。
 * @param[out] out   实际装饰模式输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 与请求值**可能不同**：平台不支持某装饰时外壳层降级，上层必须
 *       读实际值而不是假设请求被满足（Wayland 不允许客户端自绘标题栏）。
 */
XgStatus XgShell_AskActualDecor(XgWindow window, XgShellDecor* out);

/**
 * @brief 推入一个模态作用域。[STABLE]
 * @param[in] window 模态所属窗口句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_OVERFLOW     模态栈已达上限（8）。
 * @note 模态作用域内**只允许该窗口接收输入**；其余窗口的输入被吞掉
 *       （不排队、不丢弃，避免关闭后补发一串过期事件）。
 */
XgStatus XgShell_PushModal(XgWindow window);

/**
 * @brief 弹出模态作用域。[STABLE]
 * @param[in] window 模态所属窗口句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_NOT_FOUND     当前栈顶不是该窗口（栈不匹配）。
 * @note 必须与 `XgShell_PushModal` 严格配对（后进先出）。
 */
XgStatus XgShell_PopModal(XgWindow window);

/**
 * @brief 查询当前模态栈深度。[STABLE]
 * @param[out] depth 深度输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM depth 为空。
 * @note 深度为 0 表示无模态。
 */
XgStatus XgShell_QueryModalDepth(int32_t* depth);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_SHELL_SHELL_H */
