/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Dispatcher.h
 *  模块:   input（L5 输入与事件） / dispatcher（队列与派发）
 *  职责:   事件队列、合并策略、三阶段派发与处理器注册
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **三阶段派发（捕获/目标/冒泡）**：捕获自根至叶、目标一次、冒泡自叶
 *      至根。相比 Qt 的"事件过滤器链 + 虚函数 event()"，三阶段的顺序可预测
 *      且阶段完整性可静态校验（lint 可查"某阶段是否被跳过"）。
 *
 *      **合并策略必须显式登记**：GUI 的指针移动在 120Hz 屏上每帧可达 4–8 条，
 *      若逐条派发会引发"拖拽抖动"（前一帧与后一帧位置分别触发命中判定，
 *      控件进入/退出状态翻转）。但合并是有代价的——合并会丢掉中间位置，
 *      所以必须保留"本帧发生过移动"这一帧级事实，否则按下不动再松开时
 *      控件无法区分"点击"与"拖拽"。故：合并策略集中在一张显式的策略表里，
 *      新增事件类型必须登记，默认保守（不合并）。
 *      队列有硬上限：超出返回 `XG_INPUT_QUEUE_OVERFLOW` 而非无限增长
 *      ——事件洪水（X11 客户端消息风暴、触摸采样过密）是 DoS 面。
 *
 *      **同步派发只用于同线程**：跨线程变更必须走投递。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、input/event
 *  导出:   XgPostFlags、XgEventHandlerFn、XgMergeStats、XgEventQueue_*
 *  不变量: 队列长度 <= 限额；合并策略表中每个事件类型恰有一条记录；
 *          派发深度 <= XG_DISPATCH_DEPTH_MAX
 *  线程:   ctx-confined（一个队列同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L5 输入与事件）
 *      2026-10-23  rev2  「说明」4→3 段：合并「合并策略必须显式登记」与「队列有硬上限」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *============================================================================*/
#ifndef XGUI_INPUT_DISPATCHER_H
#define XGUI_INPUT_DISPATCHER_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Input/Event.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 投递标志 [STABLE]
typedef enum XgPostFlags {
    XG_POST_DEFAULT   = 0x00000000,  ///< 按默认策略（合并 + INPUT 优先级桶）
    XG_POST_NO_MERGE  = 0x00000001,  ///< 禁止合并，逐条入队
    XG_POST_HIGH      = 0x00000002,  ///< 提升到 CRITICAL 桶
    XG_POST_LOW       = 0x00000004,  ///< 降到 DEFERRED 桶
    XG_POST_REPLACE   = 0x00000008   ///< 强制 REPLACE 语义（忽略策略表）
} XgPostFlags;

/// 事件处理器（宿主注册）[STABLE]
typedef XgDispatchResult (*XgEventHandlerFn)(XgEvent* ev, void* user);

/// 合并统计 [STABLE]
typedef struct XgMergeStats {
    int64_t postedCount;    ///< 累计投递条数
    int64_t dispatchedCount; ///< 累计实际派发条数
    int64_t mergedCount;    ///< 累计被合并掉的条数
    int64_t rejectedCount;  ///< 累计因超限被拒的条数
    int64_t queuePeak;      ///< 队列长度峰值
} XgMergeStats;

/// 派发深度上限（祖先链栈深度；与控件树深度上限是两回事）
#define XG_DISPATCH_DEPTH_MAX 64

/// 事件队列长度默认上限（超限即拒绝，防事件洪水）
#define XG_EVENT_QUEUE_LIMIT 4096

/**
 * @brief 投递一个事件到指定目标。[STABLE]
 * @param[in] target 目标对象句柄。
 * @param[in] event  事件对象（**所有权转移给队列**；失败时仍归调用方）。
 * @param[in] flags  投递标志。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM             target 无效或 event 为空。
 * @retval XG_INPUT_QUEUE_OVERFLOW  队列已达上限，事件**未入队**。
 * @retval XG_WRONG_THREAD          目标属于其它线程且未使用投递到线程的接口。
 * @note 投递为**异步**：函数返回时事件尚未派发。
 * @warning 调用方在投递成功后**不得**再访问 event（所有权已转移）。
 */
XgStatus XgEventQueue_Post(XgHandle target, XgEvent* event, XgPostFlags flags);

/**
 * @brief 投递一个事件到指定线程的队列。[STABLE]
 * @param[in] tid   目标线程标识。
 * @param[in] event 事件对象（所有权转移给队列）。
 * @param[in] flags 投递标志。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM             event 为空或 tid 无效。
 * @retval XG_INPUT_QUEUE_OVERFLOW  队列已达上限，事件**未入队**。
 * @note **跨线程变更的唯一合法路径**。同线程队列之间不保证全局顺序，
 *       但同一队列内严格 FIFO。
 */
XgStatus XgEventQueue_PostToThread(XgThreadId tid, XgEvent* event, XgPostFlags flags);

/**
 * @brief 同步派发一个事件（当前线程内完成三阶段）。[STABLE]
 * @param[in] target 目标对象句柄。
 * @param[in] event  事件对象（调用方保留所有权）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM           target 无效或 event 为空。
 * @retval XG_INPUT_EVENT_REJECTED 目标明确拒绝该事件。
 * @retval XG_INPUT_PHASE_INVALID 派发深度超限。
 * @note 同步派发会**重入**调用者的上下文（处理器里可能再次派发）。
 *       需要"等结果"时用投递 + 回调，**不要**用同步派发跨线程。
 */
XgStatus XgEventQueue_Dispatch(XgHandle target, XgEvent* event);

/**
 * @brief 只派发指定阶段。[STABLE]
 * @param[in] target 目标对象句柄。
 * @param[in] event  事件对象（调用方保留所有权）。
 * @param[in] phase  派发阶段。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            target 无效或 event 为空。
 * @retval XG_INPUT_PHASE_INVALID  phase 越界。
 * @note 供测试与"只想在冒泡阶段处理"的高级用法；常规用 `XgEventQueue_Dispatch`。
 */
XgStatus XgEventQueue_DispatchPhase(XgHandle target, XgEvent* event, XgDispatchPhase phase);

/**
 * @brief 为对象注册事件处理器。[STABLE]
 * @param[in] target 目标对象句柄。
 * @param[in] fn     处理器函数。
 * @param[in] user   透传上下文。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM target 无效或 fn 为空。
 * @note 每个对象至多一个处理器；重复注册**覆盖**旧处理器
 *       （这与"扩展点冲突即报错"不同——处理器是对象自身的，不是全局槽位）。
 */
XgStatus XgEventQueue_RegisterHandler(XgHandle target, XgEventHandlerFn fn, void* user);

/**
 * @brief 注销对象的事件处理器。[STABLE]
 * @param[in] target 目标对象句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    target 无效。
 * @retval XG_NOT_FOUND    该对象没有注册处理器。
 */
XgStatus XgEventQueue_UnregisterHandler(XgHandle target);

/**
 * @brief 查询队列长度。[STABLE]
 * @return 当前排队事件数。
 */
int64_t XgEventQueue_AskCount(void);

/**
 * @brief 设置队列限额与事件池容量。[STABLE]
 * @param[in] queueLimit   队列长度上限；<= 0 表示用默认值。
 * @param[in] poolCapacity 事件池容量（字节）；<= 0 表示用默认值。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_RANGE queueLimit 为负且非 0，或 poolCapacity 为负且非 0。
 * @note 下调 queueLimit 到低于当前队列长度是**允许**的——超限的新投递将被拒绝，
 *       已排队的仍会派发（不丢弃，避免半途丢事件）。
 */
XgStatus XgEventQueue_SetLimits(int64_t queueLimit, int64_t poolCapacity);

/**
 * @brief 取合并统计。[STABLE]
 * @param[out] out 统计输出（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note `mergedCount` 与 `dispatchedCount` 的差即"被合并掉的事件数"——
 *       这是衡量合并策略是否生效的直接指标。
 */
XgStatus XgEventQueue_AskMergeStats(XgMergeStats* out);

/**
 * @brief 开关派发轨迹记录。[STABLE]
 * @param[in] enabled 是否记录。
 * @return XgStatus 成功返回 XG_OK。
 * @note 轨迹用于诊断"事件去哪了"；开启后有性能开销，**仅调试期开启**。
 */
XgStatus XgEventQueue_SetTrace(bool enabled);

/**
 * @brief 从队列**取出**（并移除）至多 max 个已排队事件。[STABLE]
 * @param[out] out   事件数组（由**调用方**提供；长度至少 max）。
 * @param[in]  max   最多取出几个（> 0）。
 * @param[out] taken 实际取出数（可空；队列为空时为 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空或 max <= 0。
 * @note **取出即移除**（FIFO 序），事件归调用方所有 ⇒ 调用方**不得**再把它们
 *       交回队列（重复投递会得到重复事件）。
 * @note 这是"**消费**队列"的唯一公共出口：此前只有 Post（投递）与 Dispatch（同步派发
 *       给某个目标）⇒ **事件循环无法把队列里的事件取出来消费**
 *       （`tools/ime` 的 `EVENT_QUEUE_CONSUMER_API` 判据因此长期 UNVERIFIED；
 *        L9 的事件循环也因而无公共通道可用）。
 * @note 两段式查询：`out == NULL && max == 0` ⇒ 只把**当前队列长度**写入 taken。
 * @see XgEventQueue_Post()
 * @see XgEventQueue_Dispatch()
 */
XgStatus XgEventQueue_Take(XgEvent* out, int32_t max, int32_t* taken);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_INPUT_DISPATCHER_H */
