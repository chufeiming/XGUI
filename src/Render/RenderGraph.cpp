/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   RenderGraph.cpp
 *  模块:   render（L4 渲染与合成） / rendergraph（资源状态推导与 pass 划分）
 *  职责:   由命令流划分 pass、推导资源状态转换并生成屏障序列
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **屏障由图的拓扑自动推导，不要求上层显式声明资源状态**：手写资源状态
 *      是 GPU 崩溃与画面错误的头号来源（07 篇 §4.1）。本实现收集每个资源在
 *      各 pass 中的"使用方式"，按 pass 顺序推导状态转移：同一资源在相邻
 *      使用之间出现"读写方式改变"即为一次状态转移，需一道屏障。
 *      **状态由「用法」而非「资源」决定**：同一资源在不同 pass 里可能是
 *      "被采样"（读）也可能是"被写入"，故推导的粒度是 (资源, 使用序列)，
 *      而不是"一个纹理一个状态"。
 *
 *      **pass 划分只认合成层边界**：07 篇 §4.2 的划分算法是"遇到 PUSH_LAYER
 *      ⇒ 开启离屏 pass；遇到 POP_LAYER ⇒ 关闭离屏 pass 并开启合成 pass"。
 *      离屏目标（层）被写、随后被合成读 ⇒ 这一对使用之间必然产生一道屏障，
 *      屏障计数因此是可断言的（而不是"生成若干个对象"的黑箱）。
 *
 *      **成环即失败，而不是"尽力而为"**：若某资源在 pass p 被读、却在更早的
 *      pass q 被写，则这条依赖要求屏障"从未来回到过去"⇒ 依赖成环 ⇒ 返回
 *      XG_RENDER_GRAPH_CYCLE（SERIOUS），由上层修正场景，而不是让后端去猜。
 *------------------------------------------------------------------------------
 *  依赖:   core/mem、core/status、render/paintcmd、render/rendergraph
 *  导出:   XgRenderGraph_Create/Build/ResolveBarriers/AskPassCount/AskPass、
 *          XgRender_AskGraphCommandCount
 *  不变量: pass 的依赖关系无环；同一资源在同一 pass 内不被"先写后读"；
 *          屏障序列与 pass 顺序一致；pass 数 <= XG_PAINT_MAX_LAYERS*2+1；
 *          构帧的命令总数恒等于命令流的条数（cmdTotal）
 *  线程:   ctx-confined（一个渲染图同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L4 渲染层真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-25  rev3  记录构帧的**命令总数**并增补层内读点
 *                      XgRender_AskGraphCommandCount（帧调度判"本帧有无内容"；
 *                      pass 数恒 >= 1 ⇒ 不能当"有无内容"的判据，W-VSYNC）
 *============================================================================*/
#include "XGUI/Render/RenderGraph.h"

#include <string.h>

/* ⚠ **必须包含声明头**：`XgRender_AskGraphCommandCount` 在层内头里带
 *   `extern "C"` ⇒ 定义处若看不到该声明 ⇒ 定义拿到 **C++ 链接名** ⇒ 调用方
 *   按 C 链接名找 ⇒ **链接期 undefined reference**（符号在、名字对不上）。 */
#include "Render/Internal/Rasterizer.h"

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Handle.h"

namespace {

/// pass 记录（布局私有）。
struct XgRenderGraphPass {
    XgPassKind kind;      ///< pass 种类
    XgRectI    bounds;    ///< 目标区域（设备空间）
    uint32_t   firstCmd;  ///< 首个命令下标
    uint32_t   cmdCount;  ///< 命令数
};

/// 资源使用记录（布局私有）。
struct XgGraphUse {
    XgHandle handle;      ///< 资源句柄
    uint32_t version;     ///< 资源版本
    uint32_t passIndex;   ///< 所在 pass
    uint8_t  isWrite;     ///< 1 = 写（渲染目标），0 = 读（采样）
};

/// 合成层目标的伪句柄基址：层目标不是命令流里的资源引用，故用独立区间标识。
constexpr uint64_t kLayerTargetBase = 0x8000000000000000ull;

/// 渲染图（布局私有；由 Arena 承载）。
struct XgRenderGraphImpl {
    XgArena*            arena;
    XgRenderGraphPass*  passes;
    uint32_t            passCount;
    uint32_t            passCap;
    XgGraphUse*         uses;
    uint32_t            useCount;
    uint32_t            useCap;
    uint32_t            barrierCount;
    uint32_t            cmdTotal;   ///< 构帧时的**命令总数**（"本帧有无内容"的判据）
    bool                built;
};

/// 扩容 pass 数组。
XgStatus growPasses(XgRenderGraphImpl* impl, uint32_t need) {
    uint32_t newCap = (impl->passCap == 0u) ? 8u : impl->passCap;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(impl->arena, sizeof(XgRenderGraphPass) * static_cast<size_t>(newCap), &mem));
    XgRenderGraphPass* dst = static_cast<XgRenderGraphPass*>(mem);
    if (impl->passCount > 0u && impl->passes != nullptr) {
        memcpy(dst, impl->passes, sizeof(XgRenderGraphPass) * static_cast<size_t>(impl->passCount));
    }
    impl->passes = dst;
    impl->passCap = newCap;
    return XG_OK;
}

/// 扩容资源使用数组。
XgStatus growUses(XgRenderGraphImpl* impl, uint32_t need) {
    uint32_t newCap = (impl->useCap == 0u) ? 16u : impl->useCap;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(impl->arena, sizeof(XgGraphUse) * static_cast<size_t>(newCap), &mem));
    XgGraphUse* dst = static_cast<XgGraphUse*>(mem);
    if (impl->useCount > 0u && impl->uses != nullptr) {
        memcpy(dst, impl->uses, sizeof(XgGraphUse) * static_cast<size_t>(impl->useCount));
    }
    impl->uses = dst;
    impl->useCap = newCap;
    return XG_OK;
}

/// 追加一条资源使用记录。
XgStatus pushUse(XgRenderGraphImpl* impl, XgHandle handle, uint32_t version,
                 uint32_t passIndex, bool isWrite) {
    if (impl->useCount >= impl->useCap) {
        XG_PROPAGATE(growUses(impl, impl->useCount + 1u));
    }
    XgGraphUse* use = &impl->uses[impl->useCount];
    use->handle = handle;
    use->version = version;
    use->passIndex = passIndex;
    use->isWrite = isWrite ? 1u : 0u;
    ++impl->useCount;
    return XG_OK;
}

/// 两条使用记录是否指向同一资源（句柄 + 版本）。
bool sameResource(const XgGraphUse* a, const XgGraphUse* b) {
    return a->handle == b->handle && a->version == b->version;
}

/// 打开一个新 pass。
XgStatus openPass(XgRenderGraphImpl* impl, XgPassKind kind, const XgRectI* bounds,
                   uint32_t firstCmd) {
    XG_PROPAGATE(growPasses(impl, impl->passCount + 1u));
    XgRenderGraphPass* pass = &impl->passes[impl->passCount];
    pass->kind = kind;
    pass->bounds = (bounds != nullptr) ? *bounds : XgRectI_Make(0, 0, 0, 0);
    pass->firstCmd = firstCmd;
    pass->cmdCount = 0u;
    ++impl->passCount;
    return XG_OK;
}

/// 当前 pass（无 pass 时返回空指针）。
XgRenderGraphPass* currentPass(XgRenderGraphImpl* impl) {
    if (impl->passCount == 0u) {
        return nullptr;
    }
    return &impl->passes[impl->passCount - 1u];
}

/// 推导资源状态转换（屏障条数）并检测依赖成环。
XgStatus deriveBarriers(XgRenderGraphImpl* impl, uint32_t* outCount) {
    uint32_t barriers = 0u;
    for (uint32_t i = 0u; i < impl->useCount; ++i) {
        const XgGraphUse* cur = &impl->uses[i];
        bool hasPrev = false;
        XgGraphUse prev;
        memset(&prev, 0, sizeof(prev));
        bool hasLaterWrite = false;
        for (uint32_t j = 0u; j < impl->useCount; ++j) {
            if (j == i) {
                continue;
            }
            const XgGraphUse* other = &impl->uses[j];
            if (!sameResource(cur, other)) {
                continue;
            }
            if (other->passIndex < cur->passIndex) {
                /* 更早的同资源使用：若它是写、当前是读 ⇒ 正常（先写后读，
                 * 合成层即如此）；若它是读、当前是写 ⇒ 需要一道屏障。 */
                if (!hasPrev || other->passIndex >= prev.passIndex) {
                    prev = *other;
                    hasPrev = true;
                }
            } else if (other->passIndex > cur->passIndex) {
                /* 更晚的同资源使用：若当前是读、它是写 ⇒ 读依赖了"尚未写"的
                 * 数据 ⇒ 依赖成环（要求屏障从未来回到过去）。 */
                if (cur->isWrite == 0u && other->isWrite != 0u) {
                    hasLaterWrite = true;
                }
            }
        }
        if (hasLaterWrite) {
            return XG_RENDER_GRAPH_CYCLE;
        }
        if (hasPrev && prev.isWrite != cur->isWrite) {
            ++barriers;  /* 读写方式改变 ⇒ 一次状态转移 ⇒ 一道屏障 */
        }
    }
    impl->barrierCount = barriers;
    if (outCount != nullptr) {
        *outCount = barriers;
    }
    return XG_OK;
}

} // namespace

/// 渲染图（布局私有；由 Arena 承载，**arena-scoped** 所有权）。
struct XgRenderGraph {
    XgRenderGraphImpl impl;
};

XgStatus XgRenderGraph_Create(XgArena* arena, XgRenderGraph** out) {
    if (arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(arena, sizeof(XgRenderGraph), &mem));
    XgRenderGraph* graph = static_cast<XgRenderGraph*>(mem);
    memset(graph, 0, sizeof(*graph));
    graph->impl.arena = arena;
    *out = graph;
    return XG_OK;
}

XgStatus XgRenderGraph_Build(XgRenderGraph* graph, const XgPaintCmdStream* stream,
                              const XgRectI* bounds) {
    if (graph == nullptr || stream == nullptr || bounds == nullptr) {
        return XG_BAD_PARAM;
    }
    if (stream->count > XG_PAINT_MAX_COMMANDS) {
        return XG_RENDER_COMMAND_LIMIT;
    }
    XgRenderGraphImpl* impl = &graph->impl;
    impl->passCount = 0u;
    impl->useCount = 0u;
    impl->barrierCount = 0u;
    impl->cmdTotal = 0u;
    impl->built = false;

    /* ⚠ **命令总数**（不是 pass 数）：pass 数恒 >= 1（Build 总会开一个 SCENE
     *   pass）⇒ 用 pass 数判"本帧有无内容"**恒为有内容** ⇒ 判据无牙；而
     *   `stream->count` 才是"这一帧画了多少条命令"的事实源 ⇒ 记下来供帧调度
     *   读（XgRender_AskGraphCommandCount，层内入口）。 */
    impl->cmdTotal = stream->count;

    /* 层栈：合成层的包围盒（设备空间）。层深度上限由命令流自身保证。 */
    XgRectI layerStack[XG_PAINT_MAX_LAYERS];
    uint32_t layerDepth = 0u;

    XG_PROPAGATE(openPass(impl, XG_PASS_SCENE, bounds, 0u));

    for (uint32_t i = 0u; i < stream->count; ++i) {
        const XgPaintCmd* cmd = &stream->cmds[i];
        switch (cmd->type) {
        case XG_PAINT_CMD_PUSH_LAYER: {
            XgRectI layerBounds = cmd->payload.layer.bounds;
            /* 关闭当前 pass，开启离屏 pass（层内容写进离屏目标）。 */
            XG_PROPAGATE(openPass(impl, XG_PASS_OFFSCREEN, &layerBounds, i + 1u));
            if (layerDepth < static_cast<uint32_t>(XG_PAINT_MAX_LAYERS)) {
                layerStack[layerDepth] = layerBounds;
                ++layerDepth;
                /* 层目标被"写"——它随后要在合成 pass 里被"读"。 */
                const XgHandle target =
                    XgHandle_Make(layerDepth - 1u, 1u,
                                  static_cast<uint32_t>(kLayerTargetBase >> 40));
                XG_PROPAGATE(pushUse(impl, target, 0u, impl->passCount - 1u, true));
            }
            break;
        }
        case XG_PAINT_CMD_POP_LAYER: {
            XgRectI layerBounds = XgRectI_Make(0, 0, 0, 0);
            if (layerDepth > 0u) {
                --layerDepth;
                layerBounds = layerStack[layerDepth];
                const XgHandle target =
                    XgHandle_Make(layerDepth, 1u,
                                  static_cast<uint32_t>(kLayerTargetBase >> 40));
                XG_PROPAGATE(openPass(impl, XG_PASS_COMPOSITE, &layerBounds, i + 1u));
                XG_PROPAGATE(pushUse(impl, target, 0u, impl->passCount - 1u, false));
                XG_PROPAGATE(openPass(impl, XG_PASS_SCENE, bounds, i + 1u));
            } else {
                /* 层级失衡（无对应 PUSH_LAYER）⇒ 视为普通场景命令。 */
                XG_PROPAGATE(openPass(impl, XG_PASS_SCENE, bounds, i + 1u));
            }
            break;
        }
        case XG_PAINT_CMD_DRAW_IMAGE:
        case XG_PAINT_CMD_DRAW_IMAGE_N: {
            XgRenderGraphPass* pass = currentPass(impl);
            if (pass != nullptr) {
                ++pass->cmdCount;
            }
            XG_PROPAGATE(pushUse(impl, cmd->payload.drawImage.ref.handle,
                                 cmd->payload.drawImage.ref.version,
                                 impl->passCount - 1u, false));
            break;
        }
        case XG_PAINT_CMD_DRAW_GLYPHS: {
            XgRenderGraphPass* pass = currentPass(impl);
            if (pass != nullptr) {
                ++pass->cmdCount;
            }
            XG_PROPAGATE(pushUse(impl, cmd->payload.drawGlyphs.ref.handle,
                                 cmd->payload.drawGlyphs.ref.version,
                                 impl->passCount - 1u, false));
            break;
        }
        default:
            break;
        }
    }

    impl->built = true;
    return deriveBarriers(impl, nullptr);
}

XgStatus XgRenderGraph_ResolveBarriers(XgRenderGraph* graph, uint32_t* count) {
    if (graph == nullptr || count == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!graph->impl.built) {
        return XG_RENDER_NO_TARGET;
    }
    XG_PROPAGATE(deriveBarriers(&graph->impl, count));
    return XG_OK;
}

XgStatus XgRenderGraph_AskPassCount(const XgRenderGraph* graph, uint32_t* count) {
    if (graph == nullptr || count == nullptr) {
        return XG_BAD_PARAM;
    }
    *count = graph->impl.passCount;
    return XG_OK;
}

XgStatus XgRender_AskGraphCommandCount(const XgRenderGraph* graph, uint32_t* out) {
    if (graph == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ 失败不写出参：上面的 BAD_PARAM 在写 *out 之前返回（E0 通则）。 */
    *out = graph->impl.cmdTotal;
    return XG_OK;
}

XgStatus XgRenderGraph_AskPass(const XgRenderGraph* graph, uint32_t index,
                                XgPassKind* kind, XgRectI* bounds) {
    if (graph == nullptr || kind == nullptr || bounds == nullptr) {
        return XG_BAD_PARAM;
    }
    if (index >= graph->impl.passCount) {
        return XG_RANGE;
    }
    *kind = graph->impl.passes[index].kind;
    *bounds = graph->impl.passes[index].bounds;
    return XG_OK;
}
