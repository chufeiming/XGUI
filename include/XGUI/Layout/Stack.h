/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Stack.h
 *  模块:   layout（L6 布局） / stack（叠放布局管理器）
 *  职责:   Stack 布局管理器的子项对齐、当前页与切换动画钩子
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **Stack 是约束图里最简单的一种形状**：所有子节点四边钉到容器
 *      （08 篇 §4.1），因此它在约束图上的表达只有 4 条边——这正是它被列为
 *      "内置管理器"而非"特例代码"的原因：页面/弹层的叠放不需要第二套语义。
 *
 *      **"当前页"是语义而非几何**：叠放的子节点几何完全相同，区别只在
 *      哪一个可见/可获焦。Stack 因此只维护一个**当前索引**，不参与布局
 *      求解——可见性由控件层（09 篇）决定，Stack 只提供索引供上层查询。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/layoutmgr（仅允许向下依赖）
 *  导出:   XgStack_*
 *  不变量: 当前索引 ∈ [-1, 子节点数-1]；-1 表示无当前页
 *  线程:   thread-affine（Stack 管理器绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *============================================================================*/
#ifndef XGUI_LAYOUT_STACK_H
#define XGUI_LAYOUT_STACK_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 设置叠放子项在容器内的对齐方式。[STABLE]
 * @param[in] layout Stack 布局管理器句柄。
 * @param[in] align  对齐方式（主轴/交叉轴组合语义见实现）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效或 align 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 默认所有子项四边钉到容器（完全叠放）；设置对齐后子项按对齐定位。
 * @see XgStack_SetCurrent()
 */
XgStatus XgStack_SetAlignment(XgLayout layout, int32_t align);

/**
 * @brief 设置当前页索引。[STABLE]
 * @param[in] layout Stack 布局管理器句柄。
 * @param[in] index  当前页索引（-1 表示无当前页）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   索引越界。
 * @note 本接口**不改变可见性**——可见性由控件层管理，Stack 只提供索引语义。
 * @see XgStack_AskCurrent()
 */
XgStatus XgStack_SetCurrent(XgLayout layout, int32_t index);

/**
 * @brief 查询当前页索引。[STABLE]
 * @param[in]  layout Stack 布局管理器句柄。
 * @param[out] out    当前页索引（无当前页时为 -1）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgStack_SetCurrent()
 */
XgStatus XgStack_AskCurrent(XgLayout layout, int32_t* out);

/**
 * @brief 查询叠放子项数量。[STABLE]
 * @param[in]  layout Stack 布局管理器句柄。
 * @param[out] out    子项数量。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgStack_SetCurrent()
 */
XgStatus XgStack_AskCount(XgLayout layout, int32_t* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_LAYOUT_STACK_H */
