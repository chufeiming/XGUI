/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Panel.h
 *  模块:   widget（L7 控件与样式） / panel（面板：纯容器、内容区与裁剪）
 *  职责:   面板控件的内容区几何与子项裁剪策略
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **面板是"只做布局、不产生交互事件"的纯容器**（`XG_WIDGET_KIND_PANEL`
 *      的既定义义）：它的语义几乎全部由 L6 布局与 L7 样式承担——子项如何摆
 *      走 `XgLayoutMgr_SetLayout()`，背景、边框、圆角、内边距走既有样式属性
 *      `XG_STYLE_PROP_BACKGROUND_COLOR` / `XG_STYLE_PROP_BORDER` /
 *      `XG_STYLE_PROP_BORDER_RADIUS` / `XG_STYLE_PROP_PADDING`。故本头**不另造
 *      外观接口**，公共面刻意保持最小。
 *
 *      **不接收指针事件是默认行为，不是能力缺失**：面板不进入命中链，鼠标
 *      穿透到下层控件。若宿主确需面板接收事件（例如"卡片"整体可点），走
 *      `XgWidget_SetHooks()` 的 hitTest 扩展点即可——那是控件层的通用扩展
 *      口，不该为面板单开一条。
 *
 *      **内容区是"减去内边距后的可用矩形"**：它由面板矩形与样式属性 PADDING
 *      共同决定，宿主手工摆放子项时需要它，故作为可查询事实给出。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/rect、widget/a11y、widget/widget
 *          （仅允许向下依赖）
 *  导出:   XgPanel、XG_ROLE_PANEL_DEFAULT、XgPanel_*
 *  不变量: 内容区恒包含于面板矩形内（内边距为正时宽高非负）
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：面板值模型骨架）
 *      2026-10-21  rev2  追加子项裁剪开关（补齐行为层）
 *============================================================================*/
#ifndef XGUI_WIDGET_PANEL_H
#define XGUI_WIDGET_PANEL_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 面板控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：面板**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_PANEL, parent, &w)` 创建后直接当作
/// `XgPanel` 使用。不另设一套创建路径。
typedef XgHandle XgPanel;

/// 面板控件的默认可访问角色 [STABLE]
#define XG_ROLE_PANEL_DEFAULT XG_A11Y_ROLE_GROUP

/**
 * @brief 查询面板的内容区矩形。[STABLE]
 * @param[in]  panel 面板控件句柄。
 * @param[out] out   内容区矩形（控件局部坐标；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   panel 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 内容区 = 面板矩形扣除样式属性 PADDING 后的矩形；未完成布局时宽或高为 0。
 * @see XgPanel_SetClipChildren()
 */
XgStatus XgPanel_AskContentRect(XgPanel panel, XgRectF* out);

/**
 * @brief 设置是否裁剪超出的子项。[STABLE]
 * @param[in] panel 面板控件句柄。
 * @param[in] clip  true 表示子项超出面板范围时被裁剪，false 表示允许溢出。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   panel 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 裁剪只影响**绘制**；子项的布局几何不变（溢出部分仍占据其分配矩形）。
 * @see XgPanel_AskClipChildren()
 */
XgStatus XgPanel_SetClipChildren(XgPanel panel, bool clip);

/**
 * @brief 查询是否裁剪超出的子项。[STABLE]
 * @param[in]  panel 面板控件句柄。
 * @param[out] out   是否裁剪（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   panel 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgPanel_SetClipChildren()
 */
XgStatus XgPanel_AskClipChildren(XgPanel panel, bool* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_PANEL_H */
