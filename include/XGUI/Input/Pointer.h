/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Pointer.h
 *  模块:   input（L5 输入与事件） / pointer（指针状态与捕获）
 *  职责:   指针按钮状态、位置、指针捕获与悬停对象
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **指针捕获是拖拽的命脉**：按下时命中目标，抬起时可能已在目标之外。
 *      没有捕获，拖拽会在指针移出控件的瞬间"丢失按住状态"——这是 GUI 里
 *      最烦人的交互缺陷之一。捕获是**显式状态**，可查询、可撤销。
 *
 *      **悬停对象是"最近命中"**：指针移动时若命中了新对象，需先给旧对象发
 *      LEAVE 再给新对象发 ENTER——顺序反了会让控件的悬停态闪烁。
 *      内核维护悬停对象，使"发送顺序"由内核裁决而非由调用方自觉。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、input/event
 *  导出:   XgPointerButton、XgPointer_*
 *  不变量: 同一时刻至多一个捕获目标；同一时刻至多一个悬停对象
 *  线程:   ctx-confined（指针状态归属 UI 线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L5 输入与事件）
 *============================================================================*/
#ifndef XGUI_INPUT_POINTER_H
#define XGUI_INPUT_POINTER_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Input/Event.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 指针按钮掩码位 [STABLE]
typedef enum XgPointerButton {
    XG_POINTER_BUTTON_NONE   = 0x00000000,  ///< 无按钮
    XG_POINTER_BUTTON_LEFT   = 0x00000001,  ///< 左键
    XG_POINTER_BUTTON_RIGHT  = 0x00000002,  ///< 右键
    XG_POINTER_BUTTON_MIDDLE = 0x00000004,  ///< 中键
    XG_POINTER_BUTTON_BACK   = 0x00000008,  ///< 后退键
    XG_POINTER_BUTTON_FORWARD= 0x00000010   ///< 前进键
} XgPointerButton;

/**
 * @brief 查询当前按下的按钮掩码。[STABLE]
 * @param[out] mask 按钮掩码（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM mask 为空。
 * @note 掩码是**实时**状态；事件里的 `buttons` 是按下时的快照。
 */
XgStatus XgPointer_AskButtons(uint32_t* mask);

/**
 * @brief 查询指针当前位置。[STABLE]
 * @param[out] outX 位置 x（逻辑像素；失败时不写）。
 * @param[out] outY 位置 y（逻辑像素；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM 任一出参为空。
 * @note 坐标为**逻辑像素**（已按窗口缩放折算），不是物理像素。
 */
XgStatus XgPointer_AskPosition(float* outX, float* outY);

/**
 * @brief 设置指针捕获目标。[STABLE]
 * @param[in] target 捕获目标；0 表示解除捕获。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM target 无效。
 * @note 捕获期间，按钮的按下与抬起**都发往捕获目标**，即使指针已移出。
 */
XgStatus XgPointer_SetCapture(XgHandle target);

/**
 * @brief 查询当前指针捕获目标。[STABLE]
 * @param[out] out 捕获目标（无捕获时为 0；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 */
XgStatus XgPointer_AskCapture(XgHandle* out);

/**
 * @brief 查询当前悬停对象。[STABLE]
 * @param[out] out 悬停对象（无悬停时为 0；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 悬停对象的切换由内核裁决顺序：**先发 LEAVE 给旧对象，再发 ENTER 给新对象**。
 */
XgStatus XgPointer_AskHovered(XgHandle* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_INPUT_POINTER_H */
