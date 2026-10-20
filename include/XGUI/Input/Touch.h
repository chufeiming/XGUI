/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Touch.h
 *  模块:   input（L5 输入与事件） / touch（多点触控与笔）
 *  职责:   触摸点状态、触点上限与笔压/倾斜查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **触点数有上限**：触摸采样是设备驱动的，恶意或异常设备可以上报
 *      大量触点。`XG_TOUCH_MAX_POINTS` 是**限额闸门**——超出部分被丢弃
 *      并计数，而不是让数组越界或让分配无界增长。
 *
 *      **触点 id 跨帧稳定**：触控板/触屏的触点 id 在按下到抬起的整个
 *      序列中保持不变，应用层才能追踪"第几根手指"。
 *
 *      **笔与触摸共用载荷但语义不同**：笔有压感与倾斜，触摸恒为压力 1.0、
 *      倾斜 0。合并处理可简化上层，但**语义差异必须由字段自身表达**，
 *      不能靠事件类型推断（笔的移动与触摸的移动在合并策略上不同）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、input/event
 *  导出:   XgTouch_*
 *  不变量: 触点数 <= XG_TOUCH_MAX_POINTS；同一 id 在存活期内唯一
 *  线程:   ctx-confined（触摸状态归属 UI 线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L5 输入与事件）
 *============================================================================*/
#ifndef XGUI_INPUT_TOUCH_H
#define XGUI_INPUT_TOUCH_H

#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Input/Event.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 查询当前活跃触点数。[STABLE]
 * @param[out] out 触点数输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 */
XgStatus XgTouch_AskPointCount(int32_t* out);

/**
 * @brief 查询指定索引的触点。[STABLE]
 * @param[in]  index 触点索引（0 起）。
 * @param[out] out   触点输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_RANGE      index 越界。
 * @note 索引是**本帧内**的顺序索引；跨帧追踪请用 `XgTouchPoint::id`。
 */
XgStatus XgTouch_AskPoint(int32_t index, XgTouchPoint* out);

/**
 * @brief 设置触点数上限（限额闸门）。[STABLE]
 * @param[in] max 上限；<= 0 表示恢复默认（`XG_TOUCH_MAX_POINTS`）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_RANGE max 超过内核硬上限。
 * @note 超出上限的触点被**丢弃并计数**（`XG_INPUT_TOUCH_LIMIT`），
 *       不会让数组越界，也不会让分配无界增长。
 */
XgStatus XgTouch_SetMaxPoints(int32_t max);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_INPUT_TOUCH_H */
