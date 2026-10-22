/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PaintSink.h
 *  模块:   render（L4 渲染与合成） / paintsink（绘制命令接收端）
 *  职责:   控件向渲染层提交绘制命令的接收端（录制、状态栈与层标记）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **控件只提交语义化命令，不直接画**：PaintSink 是 L7 控件与 L4 渲染之间
 *      的唯一通道。控件把"我要画一个圆角矩形"表达为命令，而不是调用绘图 API
 *      ——这样同一控件才能在 CPU 光栅与 GPU 后端间切换（07 篇 §1）。
 *
 *      **录制期即定死几何**：命令里存的是**设备空间**的几何（变换已烘焙），
 *      而非"路径 + 变换"。这让重放无需再解释变换，CPU/GPU 后端拿到同一份数据；
 *      代价是变换变化时命令流失效——由命令缓存的键覆盖（07 篇 §8.3）。
 *
 *      **冻结是发布的唯一出口**：Freeze 之后命令流只读，才可跨线程只读共享
 *      （10 篇 §3.1 条件 1）。在此之前，Sink 仍是 ctx-confined 的可变对象。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/rect、render/paintcmd（仅允许向下依赖）
 *  导出:   XgPaintSink、XgPaintSink_*
 *  不变量: 命令条目数 <= XG_PAINT_MAX_COMMANDS；状态栈深度与层深度成对
 *          （每次 Push 对应一次 Pop）；冻结后不可再提交命令
 *  线程:   ctx-confined（一个 Sink 同一时刻仅一个线程使用）；
 *          冻结产出的命令流为 immutable，可跨线程只读共享
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L4 渲染与合成）
 *      2026-10-22  rev2  追加 `XgPaintSink_AskArena`（批次 2 公共面冻结 B2-2）：
 *                      追加**新导出**、不改任何既有签名 ⇒ 既有 ABI 零破坏。
 *============================================================================*/
#ifndef XGUI_RENDER_PAINTSINK_H
#define XGUI_RENDER_PAINTSINK_H

#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/Damage.h"
#include "XGUI/Render/PaintCmd.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 绘制命令接收端（不透明类型）
/// 布局私有（src/Render/PaintSink.cpp）；由 Arena 承载，**arena-scoped** 所有权
typedef struct XgPaintSink XgPaintSink;

/**
 * @brief 创建绘制命令接收端。[STABLE]
 * @param[in]  arena 作用域分配器（命令与状态栈由它承载；**arena-scoped** 所有权）。
 * @param[out] out   新建的接收端。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/out 为空。
 * @retval XG_OOM       超出 arena 配额。
 */
XgStatus XgPaintSink_Create(XgArena* arena, XgPaintSink** out);

/**
 * @brief 提交一条绘制命令到命令流。[STABLE]
 * @param[in,out] sink 命令接收端。
 * @param[in]     cmd  命令记录（载荷中的路径/画刷/画笔指针为 borrowed）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM             sink 为空或 cmd.type 越界。
 * @retval XG_RENDER_COMMAND_LIMIT  命令流超出条目限额。
 * @note 载荷中的 borrowed 指针须在命令流生命周期内有效；违反将导致渲染期
 *       跳过该命令（记诊断），不构成内存安全问题。
 */
XgStatus XgPaintSink_Emit(XgPaintSink* sink, const XgPaintCmd* cmd);

/**
 * @brief 压入绘制状态快照。[STABLE]
 * @param[in,out] sink  命令接收端。
 * @param[in]     state 状态快照（内容被拷贝进命令流）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM sink 为空。
 */
XgStatus XgPaintSink_PushState(XgPaintSink* sink, const XgPaintState* state);

/**
 * @brief 弹出绘制状态。[STABLE]
 * @param[in,out] sink 命令接收端。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM sink 为空。
 * @retval XG_RANGE     状态栈为空。
 */
XgStatus XgPaintSink_PopState(XgPaintSink* sink);

/**
 * @brief 标记合成层边界。[STABLE]
 * @param[in,out] sink   命令接收端。
 * @param[in]     bounds 层的设备空间包围盒（宽高为 0 表示不限）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            sink 为空。
 * @retval XG_RENDER_COMMAND_LIMIT 层数超出 XG_PAINT_MAX_LAYERS。
 * @note 开启层时后端必须为其分配离屏目标（07 篇 §3.5）。
 */
XgStatus XgPaintSink_BeginLayer(XgPaintSink* sink, const XgDamageRect* bounds);

/**
 * @brief 结束当前合成层。[STABLE]
 * @param[in,out] sink 命令接收端。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM sink 为空。
 * @retval XG_RANGE     无已开启的层。
 */
XgStatus XgPaintSink_EndLayer(XgPaintSink* sink);

/**
 * @brief 冻结命令流（录制结束）。[STABLE]
 * @param[in]  sink   命令接收端。
 * @param[out] out    冻结后的不可变命令流（borrowed；生命周期同 sink 的 arena）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM sink/out 为空。
 * @note 冻结后命令流只读；跨线程只读共享的前提（10 篇 §3.1 条件 1）由此成立。
 */
XgStatus XgPaintSink_Freeze(XgPaintSink* sink, XgPaintCmdStream* out);

/**
 * @brief 查询已录制的命令条目数。[STABLE]
 * @param[in]  sink 命令接收端。
 * @param[out] n    条目数。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM sink/n 为空。
 */
XgStatus XgPaintSink_AskCount(const XgPaintSink* sink, uint32_t* n);

/**
 * @brief 重置接收端（清空命令与状态栈）。[STABLE]
 * @param[in,out] sink 命令接收端。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM sink 为空。
 * @note 用于"重录一帧"的场景；重置后状态栈与层栈一并清空。
 */
XgStatus XgPaintSink_Reset(XgPaintSink* sink);

/**
 * @brief 查询命令接收端**所属的作用域分配器**。[STABLE]
 * @param[in]  sink 命令接收端。
 * @param[out] out  接收端所属的分配器（borrowed；**不得**释放、**不得**销毁）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM sink/out 为空。
 * @note **为什么需要它**（批次 2 公共面冻结 B2-2，09 篇 §3.1.2）：命令里的
 *       **路径/字形实例**是 borrowed 指针，其寿命必须覆盖**命令流的寿命**。
 *       控件层在**录制期平移**几何时会重写路径/字形（`src/Widget/Internal/
 *       PaintSpace.h`）⇒ 那份重写产物若落在**临时 arena**里，而宿主又**跨帧**
 *       保留命令流（10 篇 §3.1 条件 1 的"全分离"模式）⇒ 命令流会指向已释放的内存。
 *       ⇒ 宿主用本 API 取到**命令流所属的 arena**，把这类资源落进它 ⇒ 寿命自动对齐。
 * @note 返回的是**借用**指针：调用方**不得**销毁该 arena，也不得假设它与
 *       `XgPaintSink_Create` 传入的 arena 是同一个（实现可换绑，但**必须**保证
 *       资源落在**该 sink 所属**的分配器上）。
 * @see XgPaintSink_Create()
 */
XgStatus XgPaintSink_AskArena(const XgPaintSink* sink, XgArena** out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_PAINTSINK_H */
