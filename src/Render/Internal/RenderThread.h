/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   RenderThread.h
 *  模块:   render（L4 渲染与合成） / internal（内部帧交接）
 *  职责:   sync/render 分离的帧交接：双缓冲命令流、槽位状态机与背压策略
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **交接用两个槽（双缓冲）而不是无锁队列**：07 篇 §9.3 定的同步原语是
 *      「单槽交换 ＋ 完成通知」且明令「不引入复杂无锁队列——渲染是单生产者单
 *      消费者」⇒ 本模块用**两个槽 ＋ 互斥量 ＋ 条件变量**：sync 侧录进 back
 *      槽、Freeze 成不可变快照后发布；render 侧取 front 槽、消费完归还。发布
 *      与取用都在互斥量内完成 ⇒ 互斥量的 unlock/lock 天然给出 release/acquire
 *      边 ⇒ 命令数组的写与读之间**存在 happens-before**（10 篇 §3.1 条件 1
 *      的落地：跨线程只读的必须是不可变快照）。
 *
 *      **sync 与 render 的职责边界是单向的**：sync 侧只做「记录变更 ⇒ 生成
 *      绘制命令」（经 PaintSink 录制、Freeze 成不可变快照）；render 侧只做
 *      「消费命令 ⇒ 批处理/渲染图 ⇒ 摘要」。**render 侧拿不到场景图句柄**
 *      ⇒ 它在结构上就**写不回场景图**（那会产生数据竞争）⇒ 场景图仍严格
 *      线程亲和（SceneGraph.h：跨线程访问返回 XG_WRONG_THREAD）。
 *
 *      **背压＝丢弃中间帧、只保留最新**：07 篇 §9.3「若渲染线程落后超过 N 帧
 *      （默认 2），丢弃中间帧（只保留最新），并记诊断。**绝不无限排队**」⇒
 *      back 槽写满时**不排队、不阻塞**：sync 侧直接**顶掉**那个还没被消费的
 *      READY 槽（该帧作废、计数 +1、记诊断）⇒ 在途帧数恒 ≤ 2（**队列有界**）
 *      且"追帧"优先于"逐帧补画"（迟到的帧没有价值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/mem、core/status、render/damage、render/paintcmd、render/paintsink
 *          （仅允许向下依赖；**不依赖任何更高层**）
 *  导出:   XgFrameSlotState、XgRenderHandoffMode、XgRenderFrameResult、
 *          XgRenderFrameObserver、XgRenderThreadStats、XgRenderThread、
 *          XgRenderThread_Create/Destroy/BeginFrame/CommitFrame/RenderOne/
 *          Start/Stop/AskStats/SetHandoffMode、XgRenderFrame_Digest
 *  不变量: 在途帧数 ≤ 2（1 帧被消费中 ＋ 1 帧待消费）⇒ 队列**有界**；
 *          帧序号单调递增；渲染顺序 = 发布顺序的**子序列**；被顶掉的帧**必被
 *          计数**（绝不静默丢弃）；交接点可观测（published/rendered/dropped
 *          ＋ 观察者回调）⇒ 交接**可测**
 *  线程:   thread-safe（交接对象可被 sync/render 两线程并发访问）；其持有的
 *          PaintSink/Arena 归 sync 侧、批处理与渲染图缓冲归 render 侧
 *          （二者皆 ctx-confined ⇒ 互不共享可变状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：sync/render 分离的帧交接 ＋ 背压丢弃中间帧）
 *============================================================================*/
#ifndef XGUI_RENDER_INTERNAL_RENDERTHREAD_H
#define XGUI_RENDER_INTERNAL_RENDERTHREAD_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/Damage.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 槽位状态机 ─────────────────────────────────────────────────────────────── */

/// 帧槽状态（槽 = 命令流缓冲；本模块用**两个**槽做双缓冲）。
typedef enum XgFrameSlotState {
    XG_FRAME_SLOT_FREE      = 0,  ///< 空闲（可被 sync 侧取用）
    XG_FRAME_SLOT_WRITING   = 1,  ///< sync 侧正在录制（**独占**）
    XG_FRAME_SLOT_READY     = 2,  ///< 已发布（等待 render 侧取用）
    XG_FRAME_SLOT_RENDERING = 3   ///< render 侧正在消费（**独占**）
} XgFrameSlotState;

/// 单帧可携带的脏区条目数上限（超限 ⇒ 提交失败，该帧**不发布**）。
#define XG_RENDER_THREAD_MAX_DAMAGE 64

/* ── 交接模式 ──────────────────────────────────────────────────────────────── */

/// 交接同步模式。
typedef enum XgRenderHandoffMode {
    XG_RENDER_HANDOFF_STRICT         = 0,  ///< 默认：互斥量 ＋ 条件变量（release/acquire 边）
    XG_RENDER_HANDOFF_UNSYNCHRONIZED = 1   ///< **仅阳性对照**：去掉互斥 ⇒ TSan 必须报出竞争
} XgRenderHandoffMode;

/* ── 帧产物与统计 ──────────────────────────────────────────────────────────── */

/// 一帧的渲染侧产物（**确定性**：同样的命令流 ⇒ 同样的产物）。
typedef struct XgRenderFrameResult {
    uint64_t seq;          ///< 帧序号（发布序；单调递增）
    uint32_t cmdCount;     ///< 命令流条目数
    uint32_t batchCount;   ///< draw call 数（批处理产物，层次 1）
    uint32_t passCount;    ///< pass 数（渲染图产物）
    uint32_t damageCount;  ///< 脏区条目数
    uint64_t digest;       ///< 帧内容摘要（值字段摘要，见 XgRenderFrame_Digest）
} XgRenderFrameResult;

/// 帧观察者（**在 render 侧被调用** ⇒ 回调体须自行保证线程安全）。
typedef void (*XgRenderFrameObserver)(const XgRenderFrameResult* result, void* user);

/// 交接统计（**交接点的可观测事实**：发布/消费/丢弃各自计数）。
typedef struct XgRenderThreadStats {
    uint64_t published;   ///< 已发布帧数
    uint64_t rendered;    ///< 已消费帧数
    uint64_t dropped;     ///< 被顶掉（丢弃）的中间帧数（背压）
    uint64_t maxPending;  ///< 观测到的最大在途帧数（**结构上 ≤ 槽数** ⇒ 队列有界）
    uint32_t slotCount;   ///< 槽位数（双缓冲 = 2）
    uint32_t pending;     ///< 当前在途帧数（**由槽位状态推导**：待消费 ＋ 消费中）
} XgRenderThreadStats;

/// 帧交接对象（不透明类型；布局私有 src/Render/Internal/RenderThread.cpp）。
typedef struct XgRenderThread XgRenderThread;

/* ── 生命周期 ──────────────────────────────────────────────────────────────── */

/**
 * @brief 创建帧交接对象（两个帧槽 ＋ 观察者）。[INTERNAL]
 * @param[in]  observer    帧观察者（可为空 ⇒ 不回调）。
 * @param[in]  observerUser 观察者上下文。
 * @param[out] out         新建的交接对象。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM      内存不足或超出 arena 配额。
 * @note 对象本身**线程安全**；其内部的录制端（PaintSink/Arena）归 sync 侧、
 *       批处理与渲染图缓冲归 render 侧 ⇒ 二者不共享可变状态。
 */
XgStatus XgRenderThread_Create(XgRenderFrameObserver observer, void* observerUser,
                                XgRenderThread** out);

/**
 * @brief 销毁帧交接对象。[INTERNAL]
 * @param[in] rt 交接对象；为空时无操作。
 * @note 若渲染线程仍在运行，**先调用 XgRenderThread_Stop()**。
 */
void XgRenderThread_Destroy(XgRenderThread* rt);

/* ── sync 侧：录制与发布 ───────────────────────────────────────────────────── */

/**
 * @brief 取一个帧槽的录制端（sync 侧调用）。[INTERNAL]
 * @param[in]  rt       交接对象。
 * @param[out] outSink  该帧的绘制命令接收端（borrowed；归 sync 侧独占）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM rt/outSink 为空。
 * @retval XG_BUSY      上一帧尚未提交（同一时刻只允许持有一个帧槽）。
 * @note **背压在此发生**：若没有空槽可取，则**顶掉**一个尚未被消费的 READY
 *       槽（该帧作废、计数 +1、记诊断）⇒ 最新的帧总能拿到槽，队列深度恒 ≤ 2。
 * @note 返回的接收端已被 `XgPaintSink_Reset` 重置 ⇒ 可直接开始录制。
 */
XgStatus XgRenderThread_BeginFrame(XgRenderThread* rt, XgPaintSink** outSink);

/**
 * @brief 冻结并发布一帧（sync 侧调用）。[INTERNAL]
 * @param[in] rt          交接对象。
 * @param[in] seq         帧序号（调用方给；须单调递增）。
 * @param[in] damages     本帧脏区（可为空）。
 * @param[in] damageCount 脏区条目数（须 <= XG_RENDER_THREAD_MAX_DAMAGE）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM rt 为空；或当前没有持有帧槽。
 * @retval XG_OVERFLOW  脏区条目数超出上限（本帧**不发布**，槽位归还）。
 * @note 成功后该帧的命令流进入 **immutable** 状态 ⇒ 可跨线程只读共享
 *       （10 篇 §3.1 条件 1）。
 */
XgStatus XgRenderThread_CommitFrame(XgRenderThread* rt, uint64_t seq,
                                     const XgDamageRect* damages, uint32_t damageCount);

/* ── render 侧：消费 ───────────────────────────────────────────────────────── */

/**
 * @brief 消费一帧（render 侧调用）。[INTERNAL]
 * @param[in]  rt        交接对象。
 * @param[in]  timeoutMs 等待帧的时限（毫秒；< 0 表示无限等待）。
 * @param[out] out       本帧产物（可为空 ⇒ 不取产物）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM rt 为空。
 * @retval XG_TIMEOUT   时限内没有可消费的帧。
 * @retval XG_CANCELLED 交接对象正在停止。
 * @note **同一时刻只能有一个消费方**：要么由 `XgRenderThread_Start()` 起的
 *       渲染线程消费，要么由调用方在本线程上驱动（单测用的确定性驱动）。
 * @note 消费期间**不持锁** ⇒ 光栅/提交的重活不阻塞 sync 侧的发布。
 */
XgStatus XgRenderThread_RenderOne(XgRenderThread* rt, int32_t timeoutMs,
                                   XgRenderFrameResult* out);

/**
 * @brief 启动渲染线程（render 侧线程）。[INTERNAL]
 * @param[in] rt 交接对象。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM rt 为空。
 * @retval XG_BUSY      渲染线程已在运行。
 * @note 渲染线程**只读**已发布的命令流，不回调 sync 侧（10 篇 §3.1 条件 2）。
 */
XgStatus XgRenderThread_Start(XgRenderThread* rt);

/**
 * @brief 停止并等待渲染线程退出。[INTERNAL]
 * @param[in] rt 交接对象。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM rt 为空。
 * @note 幂等：未启动时无操作即返回成功。
 */
XgStatus XgRenderThread_Stop(XgRenderThread* rt);

/* ── 观测 ──────────────────────────────────────────────────────────────────── */

/**
 * @brief 查询交接统计（交接点的可观测事实）。[INTERNAL]
 * @param[in]  rt  交接对象。
 * @param[out] out 统计（可为空 ⇒ 不写）。
 * @note 纯读，可与发布/消费并发调用。
 */
void XgRenderThread_AskStats(XgRenderThread* rt, XgRenderThreadStats* out);

/**
 * @brief 设置交接同步模式（**仅供阳性对照**）。[INTERNAL]
 * @param[in] rt   交接对象。
 * @param[in] mode 模式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM rt 为空或 mode 越界。
 * @note `XG_RENDER_HANDOFF_UNSYNCHRONIZED` 会**故意去掉互斥量** ⇒ 命令流的
 *       交接不再有 happens-before ⇒ **TSan 必须报出数据竞争** ⇒ 它是"判据能
 *       判红"的阳性对照，**禁止**在生产路径使用。
 */
XgStatus XgRenderThread_SetHandoffMode(XgRenderThread* rt, XgRenderHandoffMode mode);

/**
 * @brief 查询交接同步模式。[INTERNAL]
 * @param[in]  rt   交接对象。
 * @param[out] mode 当前模式（默认 XG_RENDER_HANDOFF_STRICT）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM rt/mode 为空。
 * @note 纯读，可与发布/消费并发调用。
 */
XgStatus XgRenderThread_AskHandoffMode(const XgRenderThread* rt, XgRenderHandoffMode* mode);

/**
 * @brief 计算命令流的**内容摘要**（纯函数、确定性）。[INTERNAL]
 * @param[in]  stream 命令流（不可变）。
 * @param[out] out    摘要。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM stream/out 为空。
 * @retval XG_RENDER_COMMAND_LIMIT 命令条目数越界。
 * @note 摘要只覆盖命令的**值字段**（几何、状态、资源句柄与版本、字形实例），
 *       **不覆盖 borrowed 指针的身份**（画刷/画笔/路径的地址随运行变化 ⇒ 纳入
 *       摘要会让摘要不可复现 ⇒ 摘要就不再是"确定性的事实"）。
 */
XgStatus XgRenderFrame_Digest(const XgPaintCmdStream* stream, uint64_t* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_INTERNAL_RENDERTHREAD_H */
