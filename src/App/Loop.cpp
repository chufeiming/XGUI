/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Loop.cpp
 *  模块:   app（L9 应用与扩展） / loop（事件循环）
 *  职责:   App/Loop.h 全部导出：事件循环的创建/销毁、单步执行、排空与退出语义
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **"一次至多派发一个事件"**：单次只派发一个事件（而非清空队列）——GUI 的
 *      事件洪水下清空队列会让渲染与定时器饿死（界面"卡住了但 CPU 很忙"）。
 *      一次一个事件保证每派发一个都把控制权交回事件循环。退出是请求，不是强杀：
 *      `XgLoop_Quit` 只设置"请求退出"标志；循环在当前这一轮派发结束后才检查
 *      该标志 ⇒ 正在处理的事件不会在半途被掐断。
 *      **事件源在层内**（依赖缺口）：公共冻结面既没有"向循环投递事件"的导出，
 *      L5 公共面也没有"从队列取出一个事件"的导出（只有"排队/计数/同步派发"）
 *      ⇒ 事件只能经层内入口 `XgI_Loop_Post` 注入。派发本身走 L5 的公共三阶段
 *      派发（`XgEventQueue_Dispatch`），是真派发而非模拟。⚠ `XgI_Loop_Post`
 *      是 L9 内部注入口，不替代 L5 的队列：L5 的队列仍是输入事件的唯一归属；
 *      本入口只是"L1 缺事件源时"驱动 L9 循环的手段。它不能消费 L5 已排队的
 *      事件（L5 无公共取事件导出）⇒ 在 L5 补上该导出之前，这里客观上存在第二
 *      真源（已登记为后续批次需求，见交付报告 G2）。本入口仅限层内，宿主无法
 *      直接使用。
 *
 *      **未登记处理器的目标不丢事件**：派发返回 XG_BAD_PARAM 说明目标还没
 *      登记处理器 ⇒ 该事件保留在队列里，等目标登记后再派发（不丢弃）。其它
 *      错误（跨线程 / 派发深度超限）同样保留事件并报 XG_LOOP_ERROR。等待用
 *      切片轮询：L1 平台层没有"等待事件"原语（平台后端只提供"取一批原始事件
 *      并翻译注入"的设计位，公共面尚未落地）⇒ 等待退化为固定切片（2 ms）的
 *      轮询，每个切片复查队列 ⇒ 新投递的事件最迟一个切片被看见。无限等待另设
 *      30 s 看门狗上限，超限返回 XG_TIMEOUT（诊断用）。线程亲和：循环绑定创建
 *      线程；其它线程调用其接口返回 XG_WRONG_THREAD。
 *
 *      **嵌套按「作用域」分层**（契约见 AppTypes.h 的 `XgLoop` 说明）：`Run` 自带
 *      退出作用域 ⇒ 内层 `Run` 的退出**不波及外层**；`ProcessOnce` / `ProcessEvents`
 *      沿用外层作用域 ⇒ 手工驱动时退出请求落在基础作用域（全局），不会被吞。
 *      深度上限 8 层 ⇒ 超限返回 XG_OVERFLOW（响亮失败）。队列在嵌套层之间**共享**
 *      ⇒ 事件不丢；**先摘后派**（见 dispatchOne）⇒ 在途事件不会被内层再派发一次。
 *      空闲时由层内帧钩子出帧（"求解 → 回写 → 绘制"的生产调用方，见 AppFrame.cpp）：
 *      帧失败**不改**循环的返回码（循环的公共契约只认 XG_OK / XG_TIMEOUT /
 *      XG_WRONG_THREAD），失败事实记在帧统计里，**不静默**。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/apptypes、app/loop、core/mem、core/thread、input/dispatcher
 *  导出:   XgLoop_Create/Destroy/Run/Quit/QuitRequested/ProcessOnce/ProcessEvents
 *  不变量: 队列长度 <= 容量；**基础作用域**的退出请求只增不减（幂等）；
 *          作用域位的清除**只**发生在该作用域弹出时；一次 ProcessOnce 至多
 *          派发一个事件；嵌套层数 <= 8
 *  线程:   ctx-confined（一个循环同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：事件循环）
 *      2026-10-23  rev2  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *      2026-10-23  rev3  **事件循环可重入**：退出请求改为按作用域分层（内层 Run
 *                      的退出不影响外层；外层退出收敛内层）；嵌套深度上限 8
 *                      （超限 XG_OVERFLOW）；空闲路径挂层内帧钩子（生产帧循环）；
 *                      **修嵌套派发错位摘除的缺陷**：原实现"派发成功后再按下标
 *                      摘除"，而派发回调里的嵌套循环会先摘走队列里的事件 ⇒ 外层
 *                      按旧下标摘除时队列已错位 ⇒ 越界写（实测段错误）⇒ 改为
 *                      **先摘后派**，失败时按原位插回（顺序不变、事件不丢）
 *      2026-10-23  rev4  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "App/Internal/AppTypes.h"

#include <string.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "XGUI/App/Loop.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Input/Dispatcher.h"

namespace {

/// 退出请求掩码的原子访问（**不引入构造语义**：XgLoop 住在 XgMem 分配的裸内存里，
/// 放一个带构造函数的成员会让"清零 + 直接使用"变成未定义行为 ⇒ 用 C++20 的
/// `std::atomic_ref` 就地取得原子语义，XgLoop 保持 POD）。
inline std::atomic_ref<int32_t> quitMaskOf(XgLoop* loop) {
    return std::atomic_ref<int32_t>(loop->quitMask);
}

/// 等待切片（毫秒）：每个切片复查一次队列。
constexpr int32_t kWaitSliceMs = 2;

/// 无限等待的看门狗上限（毫秒）：防止永久阻塞（返回 XG_TIMEOUT 供诊断）。
constexpr int32_t kInfiniteWatchdogMs = 30000;

/// 压入一层循环层。
///
/// @param[in] loop      循环。
/// @param[in] ownsScope 该层是否**自有退出作用域**（只有 `Run` 自有）。
/// @return XG_OK 成功；XG_OVERFLOW 嵌套深度超限（**响亮失败，不静默截断**）。
XgStatus pushLevel(XgLoop* loop, bool ownsScope) {
    if (loop->depth >= XG_APP_LOOP_MAX_NEST_DEPTH) {
        return XG_OVERFLOW;
    }
    loop->depth = static_cast<uint8_t>(loop->depth + 1u);
    if (ownsScope) {
        loop->scopeDepth = loop->depth;
    }
    return XG_OK;
}

/// 弹出一层循环层（恢复外层作用域，并**清掉本作用域的退出标志**）。
///
/// ⚠ 清位是必需的：作用域的退出请求只在该作用域**存活期间**有意义；不清掉的话，
///   同一个位会被后来的嵌套层"继承"⇒ 上一次内层 Run 的退出请求会让**下一个**
///   嵌套 Run 立刻退出（陈旧位污染）。
void popLevel(XgLoop* loop, bool ownsScope) {
    if (ownsScope) {
        const uint32_t bit = static_cast<uint32_t>(loop->depth);
        const int32_t mask = quitMaskOf(loop).load(std::memory_order_relaxed);
        quitMaskOf(loop).store(mask & ~static_cast<int32_t>(1u << bit), std::memory_order_release);
        loop->scopeDepth = static_cast<uint8_t>(loop->depth - 1u);
    }
    loop->depth = static_cast<uint8_t>(loop->depth - 1u);
}

/// 当前作用域**或任一外层**是否已请求退出。
///
/// 语义（AppTypes.h 盒式头「事件循环的嵌套契约」③）：外层退出后，内层必须
/// 收敛 ⇒ 内层 `Run` / `ProcessOnce` 立即返回 XG_LOOP_QUIT，不在外层已死时空转。
bool quitRequestedAt(XgLoop* loop) {
    const int32_t mask = quitMaskOf(loop).load(std::memory_order_acquire);
    const uint32_t bits = static_cast<uint32_t>(loop->scopeDepth) + 1u;
    const int32_t scopeMask = static_cast<int32_t>((1u << bits) - 1u);
    return (mask & scopeMask) != 0;
}

/// 空闲时出帧（层内帧钩子）；只在**最外层**触发（嵌套层不该在事件回调里画）。
///
/// 帧失败**不改**循环的返回码（循环的公共契约只认 XG_OK / XG_TIMEOUT /
/// XG_WRONG_THREAD）⇒ 失败事实记在循环的帧计数器与帧统计里，**不静默**。
void runFrameHook(XgLoop* loop) {
    if (loop->frameHook == nullptr || loop->depth != 1u) {
        return;
    }
    const XgStatus st = loop->frameHook(loop->frameUser);
    if (st != XG_OK) {
        loop->frameErrors += 1u;
        loop->lastFrameStatus = st;
    }
}

/// 摘除队列第 i 项（保持其余事件的相对顺序）。
///
/// ⚠ 前提：`queueHead` **恒为 0**（摘除用搬移实现，从不推进头指针）⇒ 搬移式摘除
///   与"头指针推进"不能混用；若将来改成环形缓冲，这里的搬移必须换成环内删除。
void removeAt(XgLoop* loop, uint32_t i) {
    for (uint32_t j = i; j + 1u < loop->queueCount; ++j) {
        loop->queue[(loop->queueHead + j) % loop->queueCapacity] =
            loop->queue[(loop->queueHead + j + 1u) % loop->queueCapacity];
    }
    loop->queueCount -= 1u;
}

/// 把事件插回队列第 i 项的位置（保持相对顺序）。
///
/// ⚠ 队列已满时**放不回去**：此时该事件会丢。正常路径上不可能发生——摘除时队列
///   腾出了一个位置 ⇒ 插回时必有空间（限额检查见 XgI_Loop_Post）。
void insertAt(XgLoop* loop, uint32_t i, const XgEvent* ev) {
    if (loop->queueCount >= loop->queueCapacity) {
        return;
    }
    for (uint32_t j = loop->queueCount; j > i; --j) {
        loop->queue[(loop->queueHead + j) % loop->queueCapacity] =
            loop->queue[(loop->queueHead + j - 1u) % loop->queueCapacity];
    }
    loop->queue[(loop->queueHead + i) % loop->queueCapacity] = *ev;
    loop->queueCount += 1u;
}

/// 弹出并派发一个**可派发**事件（目标已登记处理器）。
///
/// @param[in]  loop      循环。
/// @param[out] dispatched 是否真的派发了一个事件。
/// @return XG_OK 正常（未派发也算正常）；其它为派发错误。
///
/// ⚠ **先摘后派**（嵌套安全的必要条件）：队列在嵌套层之间**共享** ⇒ 派发回调
///   里可能再跑一层循环，那一层会**摘走队列里的事件**。若"派发成功后再按下标
///   摘除"，外层按下标摘除时队列已被内层改动 ⇒ **错位摘除**（实测：越界写 ⇒
///   段错误）。故本实现**先把候选事件摘出队列**再派发：
///   ① 内层循环看不到"在途"的事件 ⇒ 同一事件**不会被派发两次**；
///   ② 派发失败时按**原位**插回 ⇒ 相对顺序不变（"未登记处理器的目标不丢事件"）。
XgStatus dispatchOne(XgLoop* loop, bool* dispatched) {
    *dispatched = false;
    for (uint32_t scanned = 0; scanned < loop->queueCount; ++scanned) {
        const uint32_t index = (loop->queueHead + scanned) % loop->queueCapacity;
        XgEvent ev = loop->queue[index];
        removeAt(loop, scanned);  /* 先摘：派发期间队列可以被内层改动 */
        const XgStatus st = XgEventQueue_Dispatch(ev.target, &ev);
        if (st == XG_OK) {
            *dispatched = true;
            return XG_OK;
        }
        /* 派发失败 ⇒ 事件**不丢**：按原位插回（保持其余事件的相对顺序）。 */
        insertAt(loop, scanned, &ev);
        if (st == XG_BAD_PARAM) {
            /* 目标未登记处理器 ⇒ 保留该事件，继续看下一个 */
            continue;
        }
        return st;  /* 跨线程 / 深度超限 ⇒ 保留事件并报错 */
    }
    return XG_OK;
}

/// 等待一个切片。
void waitSlice(void) {
    std::this_thread::sleep_for(std::chrono::milliseconds(kWaitSliceMs));
}

/// 一轮事件循环的**内层实现**（**不压层**：层由调用方压）。
///
/// @param[in]  loop      循环。
/// @param[in]  timeoutMs 等待超时毫秒数。
/// @param[out] result    本轮结果（可空）。
/// @return XG_OK 正常；XG_TIMEOUT 无限等待被看门狗打断。
XgStatus processOnceImpl(XgLoop* loop, int32_t timeoutMs, XgLoopResult* result) {
    loop->rounds += 1u;

    if (quitRequestedAt(loop)) {
        if (result != nullptr) {
            *result = XG_LOOP_QUIT;
        }
        return XG_OK;
    }

    bool dispatched = false;
    XgStatus st = dispatchOne(loop, &dispatched);
    if (st != XG_OK) {
        loop->errors += 1;
        if (result != nullptr) {
            *result = XG_LOOP_ERROR;
        }
        return XG_OK;
    }
    if (dispatched) {
        loop->dispatched += 1;
        if (result != nullptr) {
            *result = XG_LOOP_EVENT;
        }
        return XG_OK;
    }

    /* 无可派发事件 ⇒ 等待（等待只发生在本函数内：单层等待语义） */
    if (timeoutMs != 0) {
        const int32_t budget = (timeoutMs < 0) ? kInfiniteWatchdogMs : timeoutMs;
        int32_t waited = 0;
        while (waited < budget) {
            waitSlice();
            waited += kWaitSliceMs;
            if (quitRequestedAt(loop)) {
                if (result != nullptr) {
                    *result = XG_LOOP_QUIT;
                }
                return XG_OK;
            }
            st = dispatchOne(loop, &dispatched);
            if (st != XG_OK) {
                loop->errors += 1;
                if (result != nullptr) {
                    *result = XG_LOOP_ERROR;
                }
                return XG_OK;
            }
            if (dispatched) {
                loop->dispatched += 1;
                if (result != nullptr) {
                    *result = XG_LOOP_EVENT;
                }
                return XG_OK;
            }
        }
    }

    /* 空闲 ⇒ 出帧（层内帧钩子；生产帧循环在这里被驱动） */
    loop->idleRounds += 1;
    if (result != nullptr) {
        *result = XG_LOOP_IDLE;
    }
    runFrameHook(loop);
    if (timeoutMs < 0) {
        /* 无限等待被看门狗打断：如实登记为 XG_TIMEOUT（不改变语义，仅作诊断） */
        return XG_TIMEOUT;
    }
    return XG_OK;
}

}  // namespace

/* ── 层内：事件注入 ─────────────────────────────────────────────────────── */
XgStatus XgI_Loop_Post(XgLoop* loop, const XgEvent* ev) {
    if (loop == nullptr || ev == nullptr) {
        return XG_BAD_PARAM;
    }
    if (ev->target == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (XgThread_Current() != loop->affinity) {
        return XG_WRONG_THREAD;
    }
    if (loop->queueCount >= loop->queueCapacity) {
        return XG_QUEUE_FULL;
    }
    const uint32_t index = (loop->queueHead + loop->queueCount) % loop->queueCapacity;
    loop->queue[index] = *ev;
    loop->queueCount += 1u;
    return XG_OK;
}

uint32_t XgI_Loop_AskPending(const XgLoop* loop) {
    if (loop == nullptr) {
        return 0u;
    }
    return loop->queueCount;
}

/* ── 公共导出 ───────────────────────────────────────────────────────────── */
XgStatus XgLoop_Create(XgLoop** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(sizeof(XgLoop), &mem);
    if (st != XG_OK) {
        return st;
    }
    XgLoop* loop = static_cast<XgLoop*>(mem);
    memset(loop, 0, sizeof(*loop));
    void* qmem = nullptr;
    const XgStatus qst =
        XgMem_Alloc(static_cast<size_t>(XG_APP_MAX_LOOP_QUEUE) * sizeof(XgEvent), &qmem);
    if (qst != XG_OK) {
        XgMem_Free(mem);
        return qst;
    }
    memset(qmem, 0, static_cast<size_t>(XG_APP_MAX_LOOP_QUEUE) * sizeof(XgEvent));
    loop->queue = static_cast<XgEvent*>(qmem);
    loop->queueCapacity = XG_APP_MAX_LOOP_QUEUE;
    loop->affinity = XgThread_Current();
    loop->quitMask = 0;
    *out = loop;
    return XG_OK;
}

void XgLoop_Destroy(XgLoop* loop) {
    if (loop == nullptr) {
        return;
    }
    XgMem_Free(loop->queue);
    loop->queue = nullptr;
    XgMem_Free(loop);
}

XgStatus XgLoop_Run(XgLoop* loop) {
    if (loop == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgThread_Current() != loop->affinity) {
        return XG_WRONG_THREAD;
    }
    /* `Run` **自有退出作用域** ⇒ 内层 Run 的退出请求不波及外层（见 AppTypes.h
     * 盒式头「事件循环的嵌套契约」②）。深度超限 ⇒ 响亮失败。 */
    const XgStatus pushSt = pushLevel(loop, true);
    if (pushSt != XG_OK) {
        return pushSt;
    }
    loop->running = true;
    loop->started = true;
    XgStatus st = XG_OK;
    while (!quitRequestedAt(loop)) {
        XgLoopResult result = XG_LOOP_IDLE;
        st = processOnceImpl(loop, XG_APP_LOOP_SLICE_MS, &result);
        if (st != XG_OK) {
            break;
        }
    }
    popLevel(loop, true);
    loop->running = (loop->scopeDepth != 0u);  /* 外层 Run 仍在跑 ⇒ 仍算 running */
    return st;
}

XgStatus XgLoop_Quit(XgLoop* loop) {
    if (loop == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgThread_Current() != loop->affinity) {
        return XG_WRONG_THREAD;
    }
    /* 退出请求落在**最内层自有作用域**（无 Run 在跑 ⇒ 基础作用域 = 全局）。
     * ⚠ 最外层作用域（scopeDepth <= 1）的退出请求**同时**置基础作用域的位 ⇒
     *   "整个应用要退出"这件事在循环结束后依然可查（与旧的单一全局标志同口径）；
     *   内层作用域（scopeDepth > 1）的退出请求**只**落在自己这一层 ⇒ 内层退出
     *   **不波及外层**（这正是"可重入"的价值，见 AppTypes.h 盒式头）。 */
    const uint32_t bit = static_cast<uint32_t>(loop->scopeDepth);
    const uint32_t globalBit = (bit <= 1u) ? 0u : bit;
    const int32_t mask = quitMaskOf(loop).load(std::memory_order_relaxed);
    const int32_t bits = static_cast<int32_t>((1u << bit) | (1u << globalBit));
    quitMaskOf(loop).store(mask | bits, std::memory_order_release);
    return XG_OK;
}

bool XgLoop_QuitRequested(XgLoop* loop) {
    if (loop == nullptr) {
        return false;
    }
    return quitRequestedAt(loop);
}

XgStatus XgLoop_ProcessOnce(XgLoop* loop, int32_t timeoutMs, XgLoopResult* result) {
    if (loop == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgThread_Current() != loop->affinity) {
        return XG_WRONG_THREAD;
    }
    /* `ProcessOnce` **不自有退出作用域** ⇒ 手工驱动时的退出请求落在外层作用域
     * （无 Run ⇒ 基础作用域 = 全局）⇒ 不会被吞。 */
    const XgStatus pushSt = pushLevel(loop, false);
    if (pushSt != XG_OK) {
        return pushSt;
    }
    const XgStatus st = processOnceImpl(loop, timeoutMs, result);
    popLevel(loop, false);
    return st;
}

XgStatus XgLoop_ProcessEvents(XgLoop* loop, int32_t maxEvents, int32_t* processed) {
    if (loop == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgThread_Current() != loop->affinity) {
        return XG_WRONG_THREAD;
    }
    const XgStatus pushSt = pushLevel(loop, false);
    if (pushSt != XG_OK) {
        return pushSt;
    }
    int32_t count = 0;
    while (maxEvents <= 0 || count < maxEvents) {
        bool dispatched = false;
        const XgStatus st = dispatchOne(loop, &dispatched);
        if (st != XG_OK) {
            loop->errors += 1;
            if (processed != nullptr) {
                *processed = count;
            }
            popLevel(loop, false);
            return XG_OK;
        }
        if (!dispatched) {
            break;  /* 队列里没有可派发的事件 ⇒ 排空结束 */
        }
        count += 1;
    }
    if (processed != nullptr) {
        *processed = count;
    }
    popLevel(loop, false);
    return XG_OK;
}
