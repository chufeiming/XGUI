/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Gesture.h
 *  模块:   input（L5 输入与事件） / gesture（手势识别）
 *  职责:   手势识别器的注册、注销与状态查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **手势与指针事件分工明确**：指针事件是**原始输入**（位置、按钮），
 *      手势是**语义化派生**（拖动、缩放、旋转、长按）。二者并存而非互斥——
 *      应用层常需要原始位置来做自定义绘制，同时需要手势来做标准交互。
 *
 *      **识别器有优先级与认领仲裁**：多个识别器可能同时匹配同一串输入
 *      （双指拖动既像"平移"也像"缩放"）。故需**优先级**与**认领**
 *      机制：已认领的手势不再被其它识别器抢走；认领冲突时按优先级裁决，
 *      低优先级者收到 `XG_INPUT_GESTURE_REJECTED`（MILD 级）而非静默失败。
 *
 *      **平台手势不统一**：macOS 的 `NSGestureRecognizer`、Wayland 的
 *      指针手势、触控板手势三者的语义各不相同。故 XGUI **自带**识别器，
 *      平台手势只作为**额外信号**注入。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、input/event
 *  导出:   XgGestureKind、XgGestureRecognizerDesc、XgGesture_*
 *  不变量: 手势 id 全局唯一；同一手势同一时刻至多一个识别器持有认领
 *  线程:   ctx-confined（识别器表归属 UI 线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L5 输入与事件）
 *============================================================================*/
#ifndef XGUI_INPUT_GESTURE_H
#define XGUI_INPUT_GESTURE_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Input/Event.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 手势种类 [STABLE]
typedef enum XgGestureKind {
    XG_GESTURE_NONE         = 0,  ///< 无
    XG_GESTURE_DRAG         = 1,  ///< 拖动/平移
    XG_GESTURE_SCALE        = 2,  ///< 缩放（双指捏合）
    XG_GESTURE_ROTATE       = 3,  ///< 旋转（双指扭转）
    XG_GESTURE_LONG_PRESS   = 4,  ///< 长按
    XG_GESTURE_SWIPE        = 5,  ///< 滑动/轻扫
    XG_GESTURE_PAN         = 6   ///< 面板式平移（带边界橡皮筋）
} XgGestureKind;

/* ── 手势默认阈值（识别器可用自己的 threshold 覆盖；<= 0 时取本默认） ── */
#define XG_GESTURE_SLOP          4     ///< 触发跟踪的最小位移（逻辑像素）
#define XG_GESTURE_THRESHOLD     8     ///< 触发认领的最小位移（逻辑像素）
#define XG_GESTURE_LONG_PRESS_MS 500   ///< 长按判定时长（毫秒）
#define XG_GESTURE_MAX_DURATION  10000 ///< 单次手势最长时长（毫秒，超时强制取消）

/// 手势识别器描述 [STABLE]
typedef struct XgGestureRecognizerDesc {
    int32_t structSize;        ///< **必须** = sizeof(XgGestureRecognizerDesc)
    int32_t kind;              ///< 手势种类（XgGestureKind 值）
    uint32_t minPointers;      ///< 最少触点数；1 = 单指
    uint32_t maxPointers;      ///< 最多触点数；0 = 不限
    int32_t threshold;         ///< 触发阈值（像素或毫秒，取决于 kind）
    int32_t priority;          ///< 优先级；大者优先（认领仲裁用）
    uint32_t flags;            ///< 行为标志（见 XgGestureFlag）
    int32_t reserved;          ///< 保留字段（必须为 0）
} XgGestureRecognizerDesc;

/// 手势识别器行为标志 [STABLE]
typedef enum XgGestureFlag {
    XG_GESTURE_FLAG_NONE          = 0x00000000,  ///< 无标志
    XG_GESTURE_FLAG_EXCLUSIVE     = 0x00000001,  ///< 独占（认领后其它识别器不再匹配）
    XG_GESTURE_FLAG_REQUIRES_FAIL = 0x00000002,  ///< 需先失败才可成功（滑动类）
    XG_GESTURE_FLAG_ALLOW_COMBO  = 0x00000004   ///< 允许与其它手势并存
} XgGestureFlag;

/**
 * @brief 注册手势识别器。[STABLE]
 * @param[in] desc 识别器描述。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM desc 为空或 structSize 不匹配。
 * @retval XG_RANGE     kind 取值非法，或 threshold 为负。
 * @retval XG_OVERFLOW  识别器数量超限。
 * @note 成功时通过 `XgGesture_AskId` 取回分配到的手势 id。
 */
XgStatus XgGesture_Register(const XgGestureRecognizerDesc* desc);

/**
 * @brief 取最近一次注册成功的手势 id。[STABLE]
 * @param[out] out 手势 id 输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_NOT_FOUND 尚未注册过任何识别器。
 * @note 多次注册时返回**最近一次**的 id；批量注册场景请逐个注册并立即取 id。
 */
XgStatus XgGesture_AskId(uint32_t* out);

/**
 * @brief 注销手势识别器。[STABLE]
 * @param[in] gestureId 手势 id。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_NOT_FOUND 该 id 不存在。
 */
XgStatus XgGesture_Unregister(uint32_t gestureId);

/**
 * @brief 查询手势状态。[STABLE]
 * @param[in]  gestureId 手势 id。
 * @param[out] state    状态输出（XgGestureState 值；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM state 为空。
 * @retval XG_NOT_FOUND  该 id 不存在。
 */
XgStatus XgGesture_AskState(uint32_t gestureId, uint8_t* state);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_INPUT_GESTURE_H */
