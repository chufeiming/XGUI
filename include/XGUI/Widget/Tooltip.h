/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Tooltip.h
 *  模块:   widget（L7 控件与样式） / tooltip（工具提示：内容、延迟、锚点与时长）
 *  职责:   工具提示控件的内容、显示延迟、锚点定位与自动消失时长
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **延迟与时长是两种不同的"时间"**：延迟（delay）指"悬停多久才出现"，
 *      时长（duration）指"出现后停留多久自动消失"。把二者合成一个参数，
 *      就无法表达"常驻提示"（时长为 0 表示不自动消失）与"快速闪过"
 *      （延迟 0 + 时长 500ms）这两类真实需求。
 *
 *      **锚点是"控件 + 偏移"，不是绝对坐标**：工具提示跟随被悬停的控件，
 *      控件移动时提示必须跟着移动。若把锚点表达成绝对坐标，宿主就得在每次
 *      布局变动后同步提示位置——这正是"提示飘在旧位置"的经典成因。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（提示本身不接收输入；其
 *      可见性由宿主按悬停事件驱动）、默认绘制（kind 默认实现，可经
 *      XgWidget_SetHooks 覆盖）、a11y 角色（ALERT——当前角色表**没有
 *      TOOLTIP 角色**，已登记为契约问题）、样式属性（经 XgStyle_AskDefault
 *      按 kind 取默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgTooltip、XgTooltipPlacement、XG_ROLE_TOOLTIP_DEFAULT、XgTooltip_*
 *  不变量: 延迟与时长均 >= 0；时长为 0 表示不自动消失；同一时刻至多一个
 *          工具提示可见
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *      2026-10-20  rev2  负责人冻结 E2-4 头；默认 a11y 角色改取 TOOLTIP
 *============================================================================*/
#ifndef XGUI_WIDGET_TOOLTIP_H
#define XGUI_WIDGET_TOOLTIP_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 工具提示控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：工具提示**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_TOOLTIP, parent, &w)` 创建后直接当作
/// `XgTooltip` 使用。不另设一套创建路径。
typedef XgHandle XgTooltip;

/// 工具提示相对锚点的摆放方位（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgTooltipPlacement {
    XG_TOOLTIP_PLACEMENT_RIGHT  = 0,  ///< 锚点右侧（默认）
    XG_TOOLTIP_PLACEMENT_LEFT   = 1,  ///< 锚点左侧
    XG_TOOLTIP_PLACEMENT_ABOVE  = 2,  ///< 锚点上方
    XG_TOOLTIP_PLACEMENT_BELOW  = 3   ///< 锚点下方
} XgTooltipPlacement;

/// 工具提示控件的默认可访问角色 [STABLE]
///
/// 工具提示取 TOOLTIP（对应 AT-SPI 的 TOOL_TIP）。
#define XG_ROLE_TOOLTIP_DEFAULT XG_A11Y_ROLE_TOOLTIP

/**
 * @brief 设置提示内容。[STABLE]
 * @param[in] tooltip 工具提示控件句柄。
 * @param[in] text    提示文本（UTF-8；NUL 结尾；调用方保证调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tooltip 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 内容变化会触发重排（提示尺寸随文本变化）。
 * @see XgTooltip_AskContent()
 */
XgStatus XgTooltip_SetContent(XgTooltip tooltip, const char* text);

/**
 * @brief 查询提示内容。[STABLE]
 * @param[in]  tooltip 工具提示控件句柄。
 * @param[out] out     提示文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len     文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tooltip 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTooltip_SetContent()
 */
XgStatus XgTooltip_AskContent(XgTooltip tooltip, const char** out, int32_t* len);

/**
 * @brief 设置显示延迟。[STABLE]
 * @param[in] tooltip 工具提示控件句柄。
 * @param[in] delayMs 延迟毫秒数（>= 0；0 表示立即显示）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tooltip 无效或 delayMs 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTooltip_AskDelay()
 */
XgStatus XgTooltip_SetDelay(XgTooltip tooltip, int32_t delayMs);

/**
 * @brief 查询显示延迟。[STABLE]
 * @param[in]  tooltip 工具提示控件句柄。
 * @param[out] out     延迟毫秒数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tooltip 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTooltip_SetDelay()
 */
XgStatus XgTooltip_AskDelay(XgTooltip tooltip, int32_t* out);

/**
 * @brief 设置自动消失时长。[STABLE]
 * @param[in] tooltip    工具提示控件句柄。
 * @param[in] durationMs 停留毫秒数（>= 0；0 表示不自动消失）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tooltip 无效或 durationMs 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTooltip_AskDuration()
 */
XgStatus XgTooltip_SetDuration(XgTooltip tooltip, int32_t durationMs);

/**
 * @brief 查询自动消失时长。[STABLE]
 * @param[in]  tooltip 工具提示控件句柄。
 * @param[out] out     停留毫秒数（0 表示不自动消失；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tooltip 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTooltip_SetDuration()
 */
XgStatus XgTooltip_AskDuration(XgTooltip tooltip, int32_t* out);

/**
 * @brief 设置摆放方位。[STABLE]
 * @param[in] tooltip   工具提示控件句柄。
 * @param[in] placement 摆放方位。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tooltip 无效或 placement 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTooltip_AskPlacement()
 */
XgStatus XgTooltip_SetPlacement(XgTooltip tooltip, XgTooltipPlacement placement);

/**
 * @brief 查询摆放方位。[STABLE]
 * @param[in]  tooltip 工具提示控件句柄。
 * @param[out] out     摆放方位（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tooltip 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTooltip_SetPlacement()
 */
XgStatus XgTooltip_AskPlacement(XgTooltip tooltip, XgTooltipPlacement* out);

/**
 * @brief 在锚点处显示提示。[STABLE]
 * @param[in] tooltip 工具提示控件句柄。
 * @param[in] anchor  锚点控件句柄（提示跟随它移动）。
 * @param[in] x       相对锚点的偏移 X（逻辑像素）。
 * @param[in] y       相对锚点的偏移 Y（逻辑像素）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tooltip 或 anchor 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 提示在锚点坐标系中定位，锚点移动时提示跟随（不会"飘在旧位置"）。
 * @see XgTooltip_Hide()
 */
XgStatus XgTooltip_ShowAt(XgTooltip tooltip, XgWidget anchor, float x, float y);

/**
 * @brief 隐藏提示。[STABLE]
 * @param[in] tooltip 工具提示控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tooltip 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 幂等：未显示时返回 XG_OK。
 * @see XgTooltip_ShowAt()
 */
XgStatus XgTooltip_Hide(XgTooltip tooltip);

/**
 * @brief 查询提示是否可见。[STABLE]
 * @param[in]  tooltip 工具提示控件句柄。
 * @param[out] out     是否可见（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tooltip 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTooltip_ShowAt()
 */
XgStatus XgTooltip_AskVisible(XgTooltip tooltip, bool* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_TOOLTIP_H */
