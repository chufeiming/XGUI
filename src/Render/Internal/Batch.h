/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Batch.h
 *  模块:   render（L4 渲染与合成） / internal（内部批处理阶段）
 *  职责:   层次 1「命令批」——相邻同状态绘制命令的合批与不可合并边界
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1），
 *      且只在本层（Render）内可见——门禁 depscan 会把跨层引用判红。
 *      **合批判据是本模块的状态等价谓词**：`sameDrawState` ＋ `sameMaterial`
 *      ＋ 命令类型三者全同才算可合并。公共面的 `XG_PAINT_FLAG_SAME_STATE`
 *      （PaintCmd.h:192「与上一条命令状态相同（批处理可合并）」）是本模块
 *      **生产**并写进条目的**结果**，**不是**合并判据的输入 ⇒ 录制方写的
 *      那一位**不被采信**（本模块抹掉后按自己的结论重写）⇒ 后端接线
 *      **不得**把该位当作合并判据的来源。
 *
 *      **合批边界是本模块的硬承诺**：合并**不得**跨越状态栈操作、合成层/裁剪
 *      切换、几何类型切换、材质（资源引用）切换与世代校验失败五处边界
 *      （07 篇 §3.2「每层裁剪 = 一个批处理边界」、§6.2 层次 1 与层次 2 之分、
 *      §2.4 世代与版本校验）⇒ 每处边界都记进批的 `boundary` 字段 ⇒ **边界是
 *      可观测的事实**，而不是藏在代码里的隐含前提。
 *
 *      **世代校验失败 ⇒ 跳过而非失败**（07 篇 §2.4）：失效的命令**独立成批**
 *      （`skip == 1`，该批 `boundary == GENERATION`）⇒ 既不会被裹进别批
 *      （不会把"必须拒绝"的一条混进去），也不会拖累同批的其它命令；它的
 *      **后继批**记 `GENERATION_SPLIT` ⇒ 「按 boundary == GENERATION 整批
 *      丢弃」的消费者只丢失效批，**不会误丢合法批**。
 *------------------------------------------------------------------------------
 *  依赖:   core/mem、core/status、render/paintcmd、render/scenegraph（仅允许向下依赖）
 *  导出:   XgBatchBoundary、XgBatchItem、XgBatch、XgBatchList、XgBatchScratch、
 *          XgBatchResourceCheck、XgBatchScratch_Init/Release、XgBatch_Build
 *          （内部符号；仅本层与白盒测试可见）
 *  不变量: 批内条目数 >= 1；**只有首批**可能为 NONE（无前批可比；枚举注释
 *          同义），**其后每批**必有边界原因（boundary != NONE）；
 *          被合并的条目其 flags 含 XG_PAINT_FLAG_SAME_STATE；
 *          世代校验失败的条目 skip == 1 且独居一批（该批 boundary ==
 *          GENERATION ⇒ 该批可整批丢弃；其继批 boundary == GENERATION_SPLIT
 *          ⇒ 自身不含失效条目）
 *  线程:   ctx-confined（scratch 与结果视图由调用方持有，同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（层次 1：同状态合并 ＋ 五处不可合并边界）
 *      2026-10-24  rev2  世代失效条目独居一批（其继批记 GENERATION_SPLIT）
 *                    ＋ 机制自述改实情（合批判据是层内谓词；标志位是产物）
 *      2026-10-24  rev3  失败契约：`XgBatch_Build` 失败时**不写** `*out`
 *                    （出参只在成功路径交出）＋ 不变量措辞订正（**只有首批**
 *                    可能为 NONE）
 *============================================================================*/
#ifndef XGUI_RENDER_INTERNAL_BATCH_H
#define XGUI_RENDER_INTERNAL_BATCH_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/SceneGraph.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 合批边界（07 篇） ────────────────────────────────────────────────────── */

/// 合批边界：一批**为什么**不能与前一批合并（可观测 ⇒ 可断言）。
typedef enum XgBatchBoundary {
    XG_BATCH_BOUNDARY_NONE       = 0,  ///< 无边界（首批：前面没有可比较的前批）
    XG_BATCH_BOUNDARY_STATE       = 1,  ///< 绘制状态不同（transform/brush/pen/blend/clip 等）
    XG_BATCH_BOUNDARY_STATE_CMD   = 2,  ///< 中间夹了状态栈操作（PUSH/POP_STATE、SET_*）
    XG_BATCH_BOUNDARY_LAYER       = 3,  ///< 中间夹了合成层/裁剪切换（PUSH/POP_LAYER）
    XG_BATCH_BOUNDARY_GEOMETRY    = 4,  ///< 几何类型不同（顶点格式不同 ⇒ 无法合批）
    XG_BATCH_BOUNDARY_MATERIAL    = 5,  ///< 材质/目标切换（资源引用不同）
    XG_BATCH_BOUNDARY_GENERATION  = 6,  ///< 世代校验失败（资源已失效 ⇒ 该命令被跳过，独居一批）
    XG_BATCH_BOUNDARY_GENERATION_SPLIT = 7  ///< 上一批因世代校验失败被切断 ⇒ 本批另起（自身**无**失效条目）
} XgBatchBoundary;

/* ── 资源引用校验（世代/版本） ─────────────────────────────────────────────── */

/**
 * @brief 资源引用校验回调（世代与版本）。
 * @param[in] ref  命令携带的资源引用。
 * @param[in] user 调用方上下文。
 * @return XG_OK 表示引用仍然有效；非 OK 表示**资源已失效**（世代不匹配或
 *         版本过期）⇒ 该命令在重放期**跳过**（07 篇 §2.4「跳过而非失败」）。
 * @note 回调就是**拒绝该命令的那一层** ⇒ 失效诊断由它记录（批处理阶段只
 *       负责结构：标记 `skip` 与边界原因，不重复记诊断）。
 */
typedef XgStatus (*XgBatchResourceCheck)(const XgPaintRef* ref, void* user);

/* ── 批（draw call） ──────────────────────────────────────────────────────── */

/// 批条目（一条绘制命令 + 它的合批标记）。
typedef struct XgBatchItem {
    XgPaintCmd cmd;         ///< 命令副本（flags 已按公共面标志位标注）
    uint32_t   streamIndex; ///< 原命令流下标（载荷仍以副本为准）
    uint8_t    skip;        ///< 1 = 世代校验失败 ⇒ 重放期跳过（07 篇 §2.4）
} XgBatchItem;

/// 一个 draw call（批）：共享一份绘制状态 + N 条绘制命令。
typedef struct XgBatch {
    XgPaintState state;     ///< 该批生效的绘制状态（transform/blend/clip/opacity/aaMode）
    XgRectI     clipRect;   ///< 有效裁剪矩形（合成层栈求交结果）
    uint32_t    boundary;   ///< 本批的起始原因（XgBatchBoundary）
    uint32_t    firstItem;  ///< 批内首条目下标
    uint32_t    itemCount;  ///< 批内条目数
    uint8_t     hasClip;    ///< 是否存在有效裁剪
} XgBatch;

/// 批列表（一次批处理的结果视图；数组借用 scratch）。
typedef struct XgBatchList {
    const XgBatch*     batches;      ///< 批数组（= draw call 序列）
    uint32_t           batchCount;   ///< **draw call 数**
    const XgBatchItem* items;        ///< 条目数组
    uint32_t           itemCount;    ///< 条目总数
    uint32_t           mergedCount;  ///< 被合并进已有批的命令数
    uint32_t           skippedCount; ///< 世代校验失败、须跳过的命令数
} XgBatchList;

/// 批处理工作缓冲（调用方持有 ⇒ 稳态零分配）。
typedef struct XgBatchScratch {
    XgBatch*     batches;   ///< 批数组
    uint32_t     batchCap;  ///< 批数组容量
    XgBatchItem* items;     ///< 条目数组
    uint32_t     itemCap;   ///< 条目数组容量
    uint32_t     batchCount;///< 已用批数
    uint32_t     itemCount; ///< 已用条目数
} XgBatchScratch;

/**
 * @brief 初始化工作缓冲（不分配；首次使用时才增长）。
 */
XgStatus XgBatchScratch_Init(XgBatchScratch* s);

/**
 * @brief 释放工作缓冲（释放全部数组）。
 */
void XgBatchScratch_Release(XgBatchScratch* s);

/**
 * @brief 构建批列表（层次 1：相邻同状态命令合并为一次 draw call）。
 * @param[in]  stream    命令流（设备空间几何；只读）。
 * @param[in]  scratch   工作缓冲（承载结果数组）。
 * @param[in]  check     资源引用校验回调（可为空 ⇒ 不做世代校验）。
 * @param[in]  checkUser 校验回调上下文。
 * @param[out] out       批列表视图（借用 scratch 的数组）。
 * @return XGStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM stream/scratch/out 为空。
 * @retval XG_RENDER_COMMAND_LIMIT 命令流超出限额，或状态栈/层栈越界。
 * @retval XG_RANGE 状态栈失衡（POP_STATE 时栈为空）。
 * @note 合并与否由**本模块**的状态等价谓词判定（`sameDrawState` ＋
 *       `sameMaterial` ＋ 命令类型）⇒ 命令的 `XG_PAINT_FLAG_SAME_STATE` 位是
 *       本模块**生产**的结果（录制方写的该位不被采信），见文件头说明。
 * @note **失败时不写 `*out`**（E0 通则：AGENTS §3.2 / 01 篇 §6）——失败时
 *       `*out` 逐字节保持调用方传入的原样；`scratch` 是**工作缓冲**（失败时
 *       其内部计数可能是半成品），不是结果出参，不受该约束。
 */
XgStatus XgBatch_Build(const XgPaintCmdStream* stream, XgBatchScratch* scratch,
                       XgBatchResourceCheck check, void* checkUser, XgBatchList* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_INTERNAL_BATCH_H */
