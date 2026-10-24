/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Loop.h
 *  模块:   app（L9 应用与扩展） / loop（事件循环）
 *  职责:   事件循环对象、单步执行与退出语义
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **单次只派发一个事件**（而非清空队列）：GUI 的事件洪水（X11 客户端
 *      消息风暴、触摸采样过密）下，清空队列会让渲染与定时器饿死——界面
 *      "卡住了但 CPU 很忙"。一次一个事件保证每派发一个都把控制权交回
 *      事件循环，从而可以处理"退出"这类高优先级请求。代价是洪水时单帧
 *      耗时变长，由事件合并（03 篇 §4）缓解。
 *
 *      **等待语义单一化**：等待只发生在 `XgLoop_ProcessOnce` 内。平台后端
 *      **只提供"取一批原始事件并翻译注入"的原语**（04 篇 Q7），**不得**
 *      自行等待——否则会出现"平台层等一次 + 事件循环等一次"的双层等待，
 *      表现为事件延迟一帧甚至丢失唤醒。
 *
 *      **退出是请求，不是强杀**：`XgLoop_Quit` 只设置"请求退出"标志；
 *      循环在**当前这一轮派发结束后**才检查该标志。这保证"正在处理的
 *      事件不会在半途被掐断"——Qt 的 `exit()` 立即返回会让嵌套循环里的
 *      栈状态不一致。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread
 *  导出:   XgLoop、XgLoopResult、XgLoop_Create/Destroy、
 *          Run/Quit/QuitRequested/ProcessOnce/ProcessEvents
 *  不变量: 每个循环归属唯一线程；Quit 后至多再执行一轮派发；
 *          ProcessOnce 的 timeoutMs < 0 表示无限等待
 *  线程:   ctx-confined（一个循环同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L9 应用与扩展）
 *      2026-10-24  rev2  「导出」字段订正：删除不存在的 `PostQuit`（真实出口是
 *                      `XgLoop_Quit`；退出是请求，循环在当前这轮派发结束后才退出）
 *      2026-10-24  rev3  「导出」字段**补列**本头真实提供的 `XgLoopResult`
 *                      （「导出」字段失真有**两个方向**：列了没有／有而没列）
 *============================================================================*/
#ifndef XGUI_APP_LOOP_H
#define XGUI_APP_LOOP_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 事件循环对象（不透明类型）：布局与实现细节私有
typedef struct XgLoop XgLoop;

/// 事件循环的单步处理结果 [STABLE]
typedef enum XgLoopResult {
    XG_LOOP_IDLE       = 0,  ///< 本轮无事件（超时或队列空）
    XG_LOOP_EVENT      = 1,  ///< 本轮派发了至少一个事件
    XG_LOOP_QUIT       = 2,  ///< 检测到退出请求（退出前最后一轮）
    XG_LOOP_ERROR      = 3   ///< 派发过程中发生错误
} XgLoopResult;

/**
 * @brief 创建事件循环。[STABLE]
 * @param[out] out 新建的循环对象（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       分配失败。
 * @note 循环绑定**当前线程**；在其它线程调用其接口返回 XG_WRONG_THREAD。
 * @see XgLoop_Destroy()
 */
XgStatus XgLoop_Create(XgLoop** out);

/**
 * @brief 销毁事件循环。[STABLE]
 * @param[in] loop 目标循环；NULL 时无操作。
 * @return 无。
 * @warning 循环仍在运行时销毁是未定义行为；须先 `XgLoop_Quit` 并等待其退出。
 */
void XgLoop_Destroy(XgLoop* loop);

/**
 * @brief 运行事件循环直到收到退出请求。[STABLE]
 * @param[in] loop 目标循环。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_WRONG_THREAD 当前线程不是该循环的归属线程。
 * @note 阻塞。退出请求由 `XgLoop_Quit` 发起；`XgLoop_ProcessOnce` 亦可用于手动驱动。
 * @see XgLoop_Quit()
 */
XgStatus XgLoop_Run(XgLoop* loop);

/**
 * @brief 请求事件循环退出。[STABLE]
 * @param[in] loop 目标循环。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_WRONG_THREAD 当前线程不是该循环的归属线程。
 * @note **只设置请求标志**：循环在当前这一轮派发**结束后**才退出，
 *       保证正在处理的事件不被掐断。幂等。
 * @see XgLoop_QuitRequested()
 */
XgStatus XgLoop_Quit(XgLoop* loop);

/**
 * @brief 查询是否已收到退出请求。[STABLE]
 * @param[in] loop 目标循环。
 * @return true 表示已请求退出。
 * @note 供嵌套循环判断"外层是否已要求退出"，以避免嵌套过深。
 */
bool XgLoop_QuitRequested(XgLoop* loop);

/**
 * @brief 执行一轮事件循环（等待 + 派发）。[STABLE]
 * @param[in]  loop      目标循环。
 * @param[in]  timeoutMs 等待超时毫秒数；负值表示无限等待，0 表示不等待。
 * @param[out] result    本轮结果（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_WRONG_THREAD 当前线程不是该循环的归属线程。
 * @retval XG_TIMEOUT      无限等待期间被外部打断（不改变语义，仅作诊断）。
 * @note 一次至多派发**一个**事件；这既是饿死防护，也是可预测的时序保证。
 * @see XgLoop_Run()
 */
XgStatus XgLoop_ProcessOnce(XgLoop* loop, int32_t timeoutMs, XgLoopResult* result);

/**
 * @brief 处理当前已排队的全部事件（不等待）。[STABLE]
 * @param[in] loop 目标循环。
 * @param[in] maxEvents 本轮最多处理的事件数；<= 0 表示不限。
 * @param[out] processed 实际处理的事件数（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_WRONG_THREAD 当前线程不是该循环的归属线程。
 * @warning **可能饿死渲染与定时器**：排空队列时若事件持续到来，本调用可能
 *          长时间不返回。仅在明确知道"事件洪水已停止"时使用；
 *          常规交互用 `XgLoop_ProcessOnce`。
 */
XgStatus XgLoop_ProcessEvents(XgLoop* loop, int32_t maxEvents, int32_t* processed);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_LOOP_H */
