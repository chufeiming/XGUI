/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Separator.h
 *  模块:   widget（L7 控件与样式） / separator（分隔线：方向、厚度与可拖性）
 *  职责:   分隔线控件的排布方向、绘制厚度与是否可作为拖拽把手
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **分隔线默认是装饰，不是控件**（09 篇 §2.1）：GTK4 里画一条分隔线也
 *      必须造一个 GtkWidget，它自动进入无障碍树、自动参与焦点遍历——纯装饰
 *      被迫承担交互语义。故本引擎的纯绘制需求走 `XgItem`（不进 a11y 树、
 *      不进焦点链），而 `XgSeparator` 存在的意义是**可交互的分隔把手**：它
 *      允许被拖动（splitter 的把手、面板边缘的 resize 条）。这个区别决定
 *      了它有 a11y 角色（SEPARATOR）而不该被标记为装饰。
 *
 *      **方向与厚度是正交的两件事**：方向决定"线画在哪个轴上"，厚度决定
 *      "线有多粗"（以及可拖区域的宽度）。二者混为一谈（"水平 1px / 垂直
 *      2px"）会让样式表无法独立调节。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（可拖时置位 XG_STATE_DRAGGING、
 *      悬停置位 XG_STATE_HOVERED）、默认绘制（kind 默认实现，可经
 *      XgWidget_SetHooks 覆盖）、a11y 角色（SEPARATOR）、样式属性（经
 *      XgStyle_AskDefault 按 kind 取默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgSeparator、XgSeparatorOrientation、XG_ROLE_SEPARATOR_DEFAULT、
 *          XgSeparator_*
 *  不变量: 厚度 >= 0；不可拖的分隔线不响应指针事件
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *============================================================================*/
#ifndef XGUI_WIDGET_SEPARATOR_H
#define XGUI_WIDGET_SEPARATOR_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 分隔线控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：分隔线**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_SEPARATOR, parent, &w)` 创建后直接当作
/// `XgSeparator` 使用。不另设一套创建路径。
typedef XgHandle XgSeparator;

/// 分隔线方向（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgSeparatorOrientation {
    XG_SEPARATOR_ORIENTATION_HORIZONTAL = 0,  ///< 水平线（上下分隔，线沿 X 展开）
    XG_SEPARATOR_ORIENTATION_VERTICAL   = 1   ///< 垂直线（左右分隔，线沿 Y 展开）
} XgSeparatorOrientation;

/// 分隔线控件的默认可访问角色 [STABLE]
#define XG_ROLE_SEPARATOR_DEFAULT XG_A11Y_ROLE_SEPARATOR

/**
 * @brief 设置分隔线方向。[STABLE]
 * @param[in] separator  分隔线控件句柄。
 * @param[in] orientation 方向。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   separator 无效或 orientation 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 切换方向会改变占用空间的主轴（水平线占高度，垂直线占宽度）。
 * @see XgSeparator_AskOrientation()
 */
XgStatus XgSeparator_SetOrientation(XgSeparator separator, XgSeparatorOrientation orientation);

/**
 * @brief 查询分隔线方向。[STABLE]
 * @param[in]  separator 分隔线控件句柄。
 * @param[out] out       方向（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   separator 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSeparator_SetOrientation()
 */
XgStatus XgSeparator_AskOrientation(XgSeparator separator, XgSeparatorOrientation* out);

/**
 * @brief 设置分隔线厚度。[STABLE]
 * @param[in] separator 分隔线控件句柄。
 * @param[in] thickness 厚度（逻辑像素；>= 0；0 表示用默认）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   separator 无效或 thickness 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSeparator_AskThickness()
 */
XgStatus XgSeparator_SetThickness(XgSeparator separator, float thickness);

/**
 * @brief 查询分隔线厚度。[STABLE]
 * @param[in]  separator 分隔线控件句柄。
 * @param[out] out       厚度（逻辑像素；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   separator 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSeparator_SetThickness()
 */
XgStatus XgSeparator_AskThickness(XgSeparator separator, float* out);

/**
 * @brief 设置是否可作为拖拽把手。[STABLE]
 * @param[in] separator 分隔线控件句柄。
 * @param[in] draggable true 可拖动，false 仅作装饰。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   separator 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 不可拖时该控件**不响应指针事件**（纯装饰语义）。
 * @see XgSeparator_AskDraggable()
 */
XgStatus XgSeparator_SetDraggable(XgSeparator separator, bool draggable);

/**
 * @brief 查询是否可作为拖拽把手。[STABLE]
 * @param[in]  separator 分隔线控件句柄。
 * @param[out] out       是否可拖动（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   separator 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSeparator_SetDraggable()
 */
XgStatus XgSeparator_AskDraggable(XgSeparator separator, bool* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_SEPARATOR_H */
