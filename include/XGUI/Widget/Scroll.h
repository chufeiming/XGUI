/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Scroll.h
 *  模块:   widget（L7 控件与样式） / scroll（滚动容器控件：视口、滚动条与内容尺寸）
 *  职责:   滚动容器控件的视口几何、内容尺寸与滚动条呈现策略
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **L6 管状态、L7 管控件，是同一件东西的两层**（08 篇 §7.1）：L6 的
 *      `XgScroll_*` 持有滚动**状态**（轴、范围、偏移、锚点、虚拟化估算策略），
 *      状态按句柄索引存放、与控件对象表无关；L7 的滚动容器控件持有**控件**
 *      （子树、视口矩形、滚动条的呈现与交互）。两者不是两个功能重叠的容器，
 *      而是"状态"与"载体"的分离。
 *
 *      **本头不重复定义滚动状态**：滚动偏移的读写**一律**走 L6 的
 *      `XgScroll_AskOffset()` / `XgScroll_SetOffset()`（传入本控件句柄即可），
 *      L7 不再提供第二套偏移接口。若两头各有一套偏移，宿主就必须猜"哪一套
 *      才是真的"，而滚动位置一旦分叉，表现就是"滚动条动了但内容没动"。
 *
 *      **内容尺寸是几何事实，不是滚动状态**：内容尺寸由控件的子树测量得出，
 *      滚动范围则由"内容尺寸 − 视口尺寸"推出。把这层换算放在 L7，是因为
 *      只有 L7 知道视口与滚动条占了多少——L6 看不到控件。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/rect、layout/scroll、widget/a11y、
 *          widget/widget（仅允许向下依赖）
 *  导出:   XgScrollWidget、XG_ROLE_SCROLL_DEFAULT、XG_ROLE_SCROLLBAR_DEFAULT、
 *          XgScrollWidget_*
 *  不变量: 视口恒包含于控件矩形内；内容尺寸非负
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：滚动容器值模型骨架）
 *      2026-10-21  rev2  追加轴使能与滚动条可见性（补齐呈现层）
 *============================================================================*/
#ifndef XGUI_WIDGET_SCROLL_H
#define XGUI_WIDGET_SCROLL_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Layout/Scroll.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 滚动容器控件句柄 [STABLE]
///
/// ⚠ **不叫 `XgScroll`**：L6 的 `XgScroll_*` 函数族已占用 `XgScroll` 前缀
/// （Core 的 C ABI 是**单一命名空间** ⇒ 同名函数 = 链接期重复定义）。故滚动
/// 容器控件用 `XgScrollWidget`，函数前缀用 `XgScrollWidget_`——与 L7 菜单
/// 控件用 `XgMenuWidget`（避开 L8 的 `XgMenu`）同一处置。
typedef XgHandle XgScrollWidget;

/// 滚动容器控件的默认可访问角色 [STABLE]
#define XG_ROLE_SCROLL_DEFAULT XG_A11Y_ROLE_GROUP

/// 滚动条（容器内的滚动条对象）的默认可访问角色 [STABLE]
#define XG_ROLE_SCROLLBAR_DEFAULT XG_A11Y_ROLE_SCROLL_BAR

/**
 * @brief 设置滚动内容区的尺寸。[STABLE]
 * @param[in] scroll 滚动容器控件句柄。
 * @param[in] width  内容宽度（逻辑像素；>= 0）。
 * @param[in] height 内容高度（逻辑像素；>= 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll 无效，或宽高为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 内容尺寸是**几何事实**：滚动范围由"内容尺寸 − 视口尺寸"推出并写入
 *       L6 的滚动状态（`XgScroll_SetRange()`），偏移不在本接口设置。
 * @see XgScrollWidget_AskViewport()
 */
XgStatus XgScrollWidget_SetContentSize(XgScrollWidget scroll, float width, float height);

/**
 * @brief 查询滚动容器的视口矩形。[STABLE]
 * @param[in]  scroll 滚动容器控件句柄。
 * @param[out] out    视口矩形（控件局部坐标；已扣除滚动条占位）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 未完成布局时宽或高为 0；滚动**偏移**不在本接口，读写走 L6 的
 *       `XgScroll_AskOffset()` / `XgScroll_SetOffset()`。
 * @see XgScrollWidget_SetContentSize()
 */
XgStatus XgScrollWidget_AskViewport(XgScrollWidget scroll, XgRectF* out);

/**
 * @brief 设置某轴是否参与滚动。[STABLE]
 * @param[in] scroll  滚动容器控件句柄。
 * @param[in] axis    滚动轴。
 * @param[in] enabled true 表示该轴可滚动，false 表示该轴被钉住。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll 无效或 axis 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 关闭某轴会把该轴的范围压为 0（`XgScroll_SetRange()` 语义），偏移随之
 *       归零；滚动**状态**仍归 L6，本接口只表达"该轴是否可用"。
 * @see XgScrollWidget_AskAxisEnabled()
 */
XgStatus XgScrollWidget_SetAxisEnabled(XgScrollWidget scroll, XgScrollAxis axis, bool enabled);

/**
 * @brief 查询某轴是否参与滚动。[STABLE]
 * @param[in]  scroll 滚动容器控件句柄。
 * @param[in]  axis   滚动轴。
 * @param[out] out    该轴是否可滚动（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll、axis 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgScrollWidget_SetAxisEnabled()
 */
XgStatus XgScrollWidget_AskAxisEnabled(XgScrollWidget scroll, XgScrollAxis axis, bool* out);

/**
 * @brief 设置某轴的滚动条是否可见。[STABLE]
 * @param[in] scroll  滚动容器控件句柄。
 * @param[in] axis    滚动轴。
 * @param[in] visible true 表示显示滚动条，false 表示隐藏（内容仍可滚动）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll 无效或 axis 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 隐藏滚动条不改变视口尺寸（视口仍扣除其占位），以免滚动条的出现与
 *       消失引起内容跳动。
 * @see XgScrollWidget_AskBarVisible()
 */
XgStatus XgScrollWidget_SetBarVisible(XgScrollWidget scroll, XgScrollAxis axis, bool visible);

/**
 * @brief 查询某轴的滚动条是否可见。[STABLE]
 * @param[in]  scroll 滚动容器控件句柄。
 * @param[in]  axis   滚动轴。
 * @param[out] out    滚动条是否可见（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll、axis 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgScrollWidget_SetBarVisible()
 */
XgStatus XgScrollWidget_AskBarVisible(XgScrollWidget scroll, XgScrollAxis axis, bool* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_SCROLL_H */
