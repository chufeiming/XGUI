/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Item.h
 *  模块:   widget（L7 控件与样式） / item（纯绘制项）
 *  职责:   无交互、无焦点的视觉绘制项的创建与绘制契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **绘制项不是"次等控件"，而是"明确不是控件"**（09 篇 §2.1）：它无交互、
 *      无焦点、默认**不进入 a11y 树**。GTK4 里画一条分隔线也必须造一个
 *      `GtkWidget`，而它会自动进入无障碍树、自动参与焦点遍历、自动参与
 *      布局——**纯装饰被迫承担交互语义**。本引擎用独立的绘制项表达"这只是一块
 *      像素"，让 a11y 门禁的判定面从"全部绘制节点"缩到"交互节点"。
 *
 *      **绘制项仍然参与布局与绘制**：它有矩形、有绘制回调、有样式类，
 *      唯一没有的是交互语义。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/class、draw/rect、widget/widget
 *          （仅允许向下依赖）
 *  导出:   XgItem、XgItemPaintFn、XgItem_*
 *  不变量: 绘制项不可注册事件处理器、不可获得焦点、不出现在焦点链中
 *  线程:   thread-affine（绘制项绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *============================================================================*/
#ifndef XGUI_WIDGET_ITEM_H
#define XGUI_WIDGET_ITEM_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Class.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 绘制项句柄（纯视觉元素；无交互语义）[STABLE]
typedef XgHandle XgItem;

/**
 * @brief 绘制项绘制回调类型。[STABLE]
 * @param[in]  item 被绘制的绘制项句柄。
 * @param[out] ctx  绘制上下文（只读视图 + 追加能力）。
 * @param[in]  user 注册时传入的用户数据。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_WIDGET_STATE_MUTATED 绘制回调内尝试修改状态（修改未生效）。
 * @note 回调在渲染层的绘制阶段被调用；它**不得**修改控件状态。
 * @see XgItem_SetPaintHandler()
 */
typedef XgStatus (*XgItemPaintFn)(XgItem item, XgPaintCtx* ctx, void* user);

/**
 * @brief 创建一个绘制项。[STABLE]
 * @param[in]  parent 父控件句柄（XG_HANDLE_NULL 表示先创建为游离绘制项）。
 * @param[out] out    新建绘制项句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   out 为空。
 * @retval XG_OOM         内存不足或超出 Arena 配额。
 * @retval XG_STALE_HANDLE 父句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 父控件不属于当前线程。
 * @note 绘制项**不注册事件处理器、不可聚焦、默认不进 a11y 树**。
 * @see XgItem_SetPaintHandler()
 */
XgStatus XgItem_Create(XgHandle parent, XgItem* out);

/**
 * @brief 注册绘制项的绘制回调。[STABLE]
 * @param[in] item  绘制项句柄。
 * @param[in] fn    绘制回调（可空 ⇒ 清除回调，绘制项不产生内容）。
 * @param[in] user  用户数据（回调时原样回传）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   item 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制回调内禁止修改状态（返回 XG_WIDGET_STATE_MUTATED）。
 * @see XgItem_Create()
 */
XgStatus XgItem_SetPaintHandler(XgItem item, XgItemPaintFn fn, void* user);

/**
 * @brief 查询绘制项的分配矩形。[STABLE]
 * @param[in]  item 绘制项句柄。
 * @param[out] out  分配矩形（父坐标系；未分配时为空矩形）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   item 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgItem_SetParent()
 */
XgStatus XgItem_AskBounds(XgItem item, XgRectF* out);

/**
 * @brief 设置绘制项的父控件。[STABLE]
 * @param[in] item   绘制项句柄。
 * @param[in] parent 新的父控件句柄（XG_HANDLE_NULL 表示摘除为游离状态）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   item 无效或 parent 与 item 构成环。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 换父触发旧父与新父的子树级失效。
 * @see XgItem_AskBounds()
 */
XgStatus XgItem_SetParent(XgItem item, XgHandle parent);

/**
 * @brief 请求重绘绘制项。[STABLE]
 * @param[in] item 绘制项句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   item 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgWidget_QueueRepaint()
 */
XgStatus XgItem_QueueRepaint(XgItem item);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_ITEM_H */
