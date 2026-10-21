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
 *      一次一个事件保证每派发一个都把控制权交回事件循环。
 *
 *      **退出是请求，不是强杀**：`XgLoop_Quit` 只设置"请求退出"标志；循环在
 *      **当前这一轮派发结束后**才检查该标志 ⇒ 正在处理的事件不会在半途被掐断。
 *
 *      **事件源在层内**（**依赖缺口**）：公共冻结面既没有"向循环投递事件"的
 *      导出，L5 公共面也没有"从队列取出一个事件"的导出（只有"排队/计数/同步
 *      派发"）⇒ 事件只能经层内入口 `XgI_Loop_Post` 注入。派发本身走 **L5 的
 *      公共三阶段派发**（`XgEventQueue_Dispatch`），是真派发而非模拟。
 *
 *      ⚠ **`XgI_Loop_Post` 是 L9 内部注入口，不替代 L5 的队列**：L5 的队列仍
 *      是输入事件的唯一归属；本入口只是"L1 缺事件源时"驱动 L9 循环的手段。
 *      它**不能**消费 L5 已排队的事件（L5 无公共取事件导出）⇒ 在 L5 补上该
 *      导出之前，这里客观上存在**第二真源**（已登记为后续批次需求，见交付
 *      报告 G2）。本入口**仅限层内**，宿主无法直接使用。
 *
 *      **未登记处理器的目标不丢事件**：派发返回 XG_BAD_PARAM 说明目标还没
 *      登记处理器 ⇒ 该事件**保留**在队列里，等目标登记后再派发（不丢弃）。
 *      其它错误（跨线程 / 派发深度超限）同样保留事件并报 XG_LOOP_ERROR。
 *
 *      **等待用切片轮询**：L1 平台层**没有**"等待事件"原语（平台后端只提供
 *      "取一批原始事件并翻译注入"的设计位，公共面尚未落地）⇒ 等待退化为
 *      固定切片（2 ms）的轮询，每个切片复查队列 ⇒ 新投递的事件最迟一个切片
 *      被看见。无限等待另设 30 s 看门狗上限，超限返回 XG_TIMEOUT（诊断用）。
 *
 *      **线程亲和**：循环绑定创建线程；其它线程调用其接口返回 XG_WRONG_THREAD。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/apptypes、app/loop、core/mem、core/thread、input/dispatcher
 *  导出:   XgLoop_Create/Destroy/Run/Quit/QuitRequested/ProcessOnce/ProcessEvents
 *  不变量: 队列长度 <= 容量；quitRequested 只增不减（幂等）；
 *          一次 ProcessOnce 至多派发一个事件
 *  线程:   ctx-confined（一个循环同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：事件循环）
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

/// 退出请求标志的原子访问（**不引入构造语义**：XgLoop 住在 XgMem 分配的裸内存里，
/// 放一个带构造函数的成员会让"清零 + 直接使用"变成未定义行为 ⇒ 用 C++20 的
/// `std::atomic_ref` 就地取得原子语义，XgLoop 保持 POD）。
inline std::atomic_ref<int32_t> quitFlagOf(XgLoop* loop) {
    return std::atomic_ref<int32_t>(loop->quitFlag);
}

/// 等待切片（毫秒）：每个切片复查一次队列。
constexpr int32_t kWaitSliceMs = 2;

/// 无限等待的看门狗上限（毫秒）：防止永久阻塞（返回 XG_TIMEOUT 供诊断）。
constexpr int32_t kInfiniteWatchdogMs = 30000;

/// 弹出并派发一个**可派发**事件（目标已登记处理器）。
///
/// @param[in]  loop      循环。
/// @param[out] dispatched 是否真的派发了一个事件。
/// @return XG_OK 正常（未派发也算正常）；其它为派发错误。
XgStatus dispatchOne(XgLoop* loop, bool* dispatched) {
    *dispatched = false;
    for (uint32_t scanned = 0; scanned < loop->queueCount; ++scanned) {
        const uint32_t index = (loop->queueHead + scanned) % loop->queueCapacity;
        XgEvent ev = loop->queue[index];
        const XgStatus st = XgEventQueue_Dispatch(ev.target, &ev);
        if (st == XG_OK) {
            /* 派发成功 ⇒ 摘除该事件（保持其余事件的相对顺序） */
            for (uint32_t i = scanned; i + 1u < loop->queueCount; ++i) {
                loop->queue[loop->queueHead + i] = loop->queue[loop->queueHead + i + 1u];
            }
            loop->queueCount -= 1u;
            *dispatched = true;
            return XG_OK;
        }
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
    loop->quitFlag = 0;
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
    loop->running = true;
    loop->started = true;
    while (!quitFlagOf(loop).load(std::memory_order_acquire)) {
        XgLoopResult result = XG_LOOP_IDLE;
        const XgStatus st = XgLoop_ProcessOnce(loop, XG_APP_LOOP_SLICE_MS, &result);
        if (st != XG_OK) {
            loop->running = false;
            return st;
        }
    }
    loop->running = false;
    return XG_OK;
}

XgStatus XgLoop_Quit(XgLoop* loop) {
    if (loop == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgThread_Current() != loop->affinity) {
        return XG_WRONG_THREAD;
    }
    quitFlagOf(loop).store(1, std::memory_order_release);
    return XG_OK;
}

bool XgLoop_QuitRequested(XgLoop* loop) {
    if (loop == nullptr) {
        return false;
    }
    return quitFlagOf(loop).load(std::memory_order_acquire);
}

XgStatus XgLoop_ProcessOnce(XgLoop* loop, int32_t timeoutMs, XgLoopResult* result) {
    if (loop == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgThread_Current() != loop->affinity) {
        return XG_WRONG_THREAD;
    }
    loop->rounds += 1u;

    if (quitFlagOf(loop).load(std::memory_order_acquire)) {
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
    if (timeoutMs == 0) {
        loop->idleRounds += 1;
        if (result != nullptr) {
            *result = XG_LOOP_IDLE;
        }
        return XG_OK;
    }
    const int32_t budget = (timeoutMs < 0) ? kInfiniteWatchdogMs : timeoutMs;
    int32_t waited = 0;
    while (waited < budget) {
        waitSlice();
        waited += kWaitSliceMs;
        if (quitFlagOf(loop).load(std::memory_order_acquire)) {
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
    loop->idleRounds += 1;
    if (result != nullptr) {
        *result = XG_LOOP_IDLE;
    }
    if (timeoutMs < 0) {
        /* 无限等待被看门狗打断：如实登记为 XG_TIMEOUT（不改变语义，仅作诊断） */
        return XG_TIMEOUT;
    }
    return XG_OK;
}

XgStatus XgLoop_ProcessEvents(XgLoop* loop, int32_t maxEvents, int32_t* processed) {
    if (loop == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgThread_Current() != loop->affinity) {
        return XG_WRONG_THREAD;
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
    return XG_OK;
}
