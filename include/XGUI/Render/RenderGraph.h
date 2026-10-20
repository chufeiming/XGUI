/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   RenderGraph.h
 *  模块:   render（L4 渲染与合成） / rendergraph（资源状态推导与 pass 划分）
 *  职责:   渲染图构建、pass 划分、资源状态自动推导与屏障生成
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **屏障由图的拓扑自动推导，不要求上层显式声明资源状态**：手写资源状态
 *      是 GPU 崩溃与画面错误的头号来源。RenderGraph 收集每个资源在各 pass
 *      中的"使用方式"，按 pass 顺序推导出进入该 pass 时的状态，再问后端
 *      "这个转移需要什么"，由后端给出原生表达（Vulkan 的 ImageMemoryBarrier、
 *      D3D12 的 ResourceState 转换、Metal/OpenGL 的隐式同步）（07 篇 §4.1）。
 *
 *      **状态由「用法」而非「资源」决定**：同一纹理的不同 mip 层/数组层可以
 *      有不同状态——故资源转换带子选择器（selector），而不是一纹理一状态。
 *
 *      **抽象层做能力协商而非最低公分母**：WebGPU 规范只暴露所有后端都支持
 *      的能力交集，代价是丢掉后端特性（D3D12 的原生状态转换零成本）。XGUI
 *      的抽象层表达"资源处于某状态"，由后端决定如何兑现。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/rect、render/paintcmd（仅允许向下依赖）
 *  导出:   XgPassKind、XgRenderGraph、XgRenderGraph_*
 *  不变量: pass 的依赖关系无环；同一资源在同一 pass 内不被"先写后读"；
 *          屏障序列与 pass 顺序一致
 *  线程:   ctx-confined（一个渲染图同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L4 渲染与合成）
 *============================================================================*/
#ifndef XGUI_RENDER_RENDERGRAPH_H
#define XGUI_RENDER_RENDERGRAPH_H

#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"

#ifdef __cplusplus
extern "C" {
#endif

/// Pass 种类（渲染图划分算法的产物）[STABLE]
typedef enum XgPassKind {
    XG_PASS_NONE      = 0,  ///< 空 pass（占位，不产生 GPU 工作）
    XG_PASS_SCENE     = 1,  ///< 场景直绘 pass（渲染到最终目标）
    XG_PASS_OFFSCREEN = 2,  ///< 离屏 pass（合成层的离屏目标）
    XG_PASS_COMPOSITE = 3,  ///< 合成 pass（把离屏层合成到父目标）
    XG_PASS_UPLOAD    = 4,  ///< 上传 pass（资源上传到 GPU）
    XG_PASS_COPY      = 5   ///< 拷贝 pass（资源别名 / 脏区回读）
} XgPassKind;

/// 渲染图（不透明类型）：pass 序列 + 资源状态与屏障
/// 布局私有（src/Render/RenderGraph.cpp）；由 Arena 承载，**arena-scoped** 所有权
typedef struct XgRenderGraph XgRenderGraph;

/**
 * @brief 创建渲染图。[STABLE]
 * @param[in]  arena 作用域分配器（**arena-scoped** 所有权）。
 * @param[out] out   新建的渲染图。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/out 为空。
 * @retval XG_OOM       超出 arena 配额。
 */
XgStatus XgRenderGraph_Create(XgArena* arena, XgRenderGraph** out);

/**
 * @brief 由命令流构建渲染图。[STABLE]
 * @param[in]  graph  渲染图。
 * @param[in]  stream 命令流（不可变）。
 * @param[in]  bounds 目标区域（设备空间）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM          graph/stream 为空。
 * @retval XG_RENDER_GRAPH_CYCLE 资源依赖成环，无法划分 pass。
 * @note 资源状态由本步**自动推导**；上层不需显式声明状态。
 */
XgStatus XgRenderGraph_Build(XgRenderGraph* graph, const XgPaintCmdStream* stream,
                              const XgRectI* bounds);

/**
 * @brief 求解并生成后端原生的资源屏障序列。[STABLE]
 * @param[in,out] graph 渲染图。
 * @param[out]    count 生成的屏障条数。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM          graph/count 为空。
 * @retval XG_RENDER_GRAPH_CYCLE 资源依赖成环。
 * @note 屏障由图的拓扑自动推导。D3D12 / Metal / OpenGL 后端此步骤不生成
 *       任何对象（仅更新内部状态机），此时 count 为 0。
 */
XgStatus XgRenderGraph_ResolveBarriers(XgRenderGraph* graph, uint32_t* count);

/**
 * @brief 查询 pass 数量。[STABLE]
 * @param[in]  graph 渲染图。
 * @param[out] count pass 数量。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM graph/count 为空。
 */
XgStatus XgRenderGraph_AskPassCount(const XgRenderGraph* graph, uint32_t* count);

/**
 * @brief 查询第 index 个 pass 的种类与目标区域。[STABLE]
 * @param[in]  graph 渲染图。
 * @param[in]  index pass 序号（从 0 起）。
 * @param[out] kind  pass 种类。
 * @param[out] bounds 目标区域（设备空间）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM graph/kind/bounds 为空。
 * @retval XG_RANGE     index 越界。
 */
XgStatus XgRenderGraph_AskPass(const XgRenderGraph* graph, uint32_t index,
                                XgPassKind* kind, XgRectI* bounds);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_RENDERGRAPH_H */
