/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TitleBar.h
 *  模块:   shell（L8 窗口外壳） / titlebar（标题栏）
 *  职责:   标题栏布局描述与自绘标题栏的扩展点
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **自绘标题栏必须同时提供原生替代**：部分平台（Wayland、macOS
 *      部分场景）不允许客户端自绘标题栏，或用户偏好原生外观。外壳层
 *      因此提供两条路径：原生标题栏（平台绘制）与自绘标题栏（宿主提供
 *      布局与内容）。宿主**必须**能降级到原生路径。
 *
 *      **标题栏按钮语义由平台定，视觉由宿主定**：最小化/最大化/关闭的
 *      **行为与可用性**由平台决定（如某些平台不允许无边框窗口有最小化），
 *      宿主只能**定制外观**，不能改变行为——否则用户会遇到
 *      "点关闭没反应"这类平台不一致故障。
 *
 *      **无障碍**：标题栏按钮是**可访问对象**（09 篇 a11y 树），
 *      自绘标题栏若未声明语义，会被 a11y 门禁判红。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread
 *  导出:   XgTitleBarButton、XgTitleBarLayout、XgTitleBar_SetLayout/
 *          AskLayout/SetButtonVisible
 *  不变量: 按钮集合固定（最小化/最大化/关闭）；自绘标题栏的按钮数与
 *          平台支持的能力一致
 *  线程:   thread-affine（对象绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L8 窗口外壳）
 *============================================================================*/
#ifndef XGUI_SHELL_TITLEBAR_H
#define XGUI_SHELL_TITLEBAR_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 标题栏按钮标识 [STABLE]
typedef enum XgTitleBarButton {
    XG_TITLEBAR_MINIMIZE = 0,  ///< 最小化
    XG_TITLEBAR_MAXIMIZE = 1,  ///< 最大化/还原
    XG_TITLEBAR_CLOSE    = 2   ///< 关闭
} XgTitleBarButton;

/// 自绘标题栏布局描述 [STABLE]
typedef struct XgTitleBarLayout {
    int32_t structSize;         ///< **必须** = sizeof(XgTitleBarLayout)
    int32_t buttonOrder[3];     ///< 按钮排列顺序（XgTitleBarButton 值，-1 = 不显示）
    int32_t buttonSize;         ///< 按钮边长（逻辑像素）
    int32_t reserved;           ///< 保留字段（必须为 0）
} XgTitleBarLayout;

/**
 * @brief 设置窗口的自绘标题栏布局。[STABLE]
 * @param[in] window 窗口句柄。
 * @param[in] layout 布局描述。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    window 无效、layout 为空或 structSize 不匹配。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_UNSUPPORTED  平台不支持自绘标题栏（**降级到原生**，不报错）。
 * @note `buttonOrder` 的元素必须是合法的按钮标识或 -1。
 */
XgStatus XgTitleBar_SetLayout(XgWindow window, const XgTitleBarLayout* layout);

/**
 * @brief 取窗口的自绘标题栏布局。[STABLE]
 * @param[in]  window 窗口句柄。
 * @param[out] out    布局输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_UNSUPPORTED  平台使用原生标题栏（无自绘布局）。
 */
XgStatus XgTitleBar_AskLayout(XgWindow window, XgTitleBarLayout* out);

/**
 * @brief 设置某个标题栏按钮是否可见。[STABLE]
 * @param[in] window  窗口句柄。
 * @param[in] button  按钮标识。
 * @param[in] visible 是否可见。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    button 取值非法。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_UNSUPPORTED  平台使用原生标题栏（该设置无效）。
 * @note 隐藏按钮**不改变平台行为**，只影响自绘外观；平台不支持某按钮时
 *       隐藏请求会被忽略（实际可见性以平台为准）。
 */
XgStatus XgTitleBar_SetButtonVisible(XgWindow window, XgTitleBarButton button, bool visible);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_SHELL_TITLEBAR_H */
