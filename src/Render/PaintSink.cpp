/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PaintSink.cpp
 *  模块:   render（L4 渲染与合成） / paintsink（绘制命令接收端）
 *  职责:   绘制命令的录制、状态栈维护、层标记与命令流冻结
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **冻结是发布的唯一出口**：Freeze 之后命令流只读，才可跨线程只读共享
 *      （10 篇 §3.1 条件 1）。在此之前 Sink 仍是 ctx-confined 的可变对象，
 *      故冻结后的一切写入一律返回 XG_READONLY——**宁可明确拒绝，也不产生
 *      "半冻结"状态**（那会让渲染线程读到正在被改的数组）。
 *
 *      **命令数组只增不缩，扩容走 Arena**：命令流是定长记录数组（PaintCmd.h），
 *      追加时按 1.5 倍扩容并整体拷贝。Arena 只支持整体释放，故旧块留在
 *      Arena 里成为"一次性浪费"——1.5 倍的增长把这份浪费压在 50% 以内，
 *      而换来的是"重录一帧不必重新分配"的稳态（13 篇 §8 的热路径零分配）。
 *
 *      **状态栈深度与命令流成对**：PushState/PopState 既写命令流也维护内部
 *      深度计数，深度不匹配时立即报错。理由：状态栈失衡会让"pop 出一个
 *      不存在的状态"变成**读到未初始化内存**——在渲染期那是一帧乱码，
 *      在录制期它只是一个可判定的错误码。命令记录的 reserved 在拷贝时归零
 *      （PaintCmd.h 要求 reserved 恒为 0 ⇒ 记录可逐字节比较；调用方塞的脏
 *      值由 Sink 抹平——不变式属于**命令流**，不属于调用方的临时结构）。
 *------------------------------------------------------------------------------
 *  依赖:   core/mem、core/status、render/damage、render/paintcmd、render/paintsink
 *  导出:   XgPaintSink_Create/Emit/PushState/PopState/BeginLayer/EndLayer/
 *          Freeze/AskCount/AskArena/Reset（PaintSink.h 的 10 个导出）
 *  不变量: 命令条目数 <= XG_PAINT_MAX_COMMANDS；状态栈深度与层深度成对；
 *          冻结后不可再提交命令；命令记录的 reserved 恒为 0
 *  线程:   ctx-confined（一个 Sink 同一时刻仅一个线程使用）；冻结产出的
 *          命令流为 immutable，可跨线程只读共享
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L4 渲染层真实实现）
 *      2026-10-22  rev2  实现 `XgPaintSink_AskArena`（批次 2 公共面冻结 B2-2）：
 *                      追加**新导出**、不改任何既有行为 ⇒ 既有 ABI 零破坏。
 *============================================================================*/
#include "XGUI/Render/PaintSink.h"

#include <string.h>

#include "XGUI/Core/Diag.h"

/// 绘制命令接收端（布局私有；由 Arena 承载）。
struct XgPaintSink {
    XgArena*      arena;       ///< 作用域分配器（命令与状态栈由它承载）
    XgPaintCmd*   cmds;        ///< 命令数组（连续；冻结后只读）
    uint32_t      cmdCount;    ///< 已录制命令数
    uint32_t      cmdCap;      ///< 命令数组容量
    XgPaintState* states;      ///< 状态栈
    uint32_t      stateCount;  ///< 状态栈深度
    uint32_t      stateCap;    ///< 状态栈容量
    XgDamageRect  layerBounds[XG_PAINT_MAX_LAYERS];  ///< 层包围盒栈
    uint32_t      layerCount;  ///< 当前层深度
    bool          frozen;      ///< 冻结标志（冻结后只读）
};

namespace {

/// 初始命令容量（足够覆盖一屏控件的典型命令数，避免首帧反复扩容）。
constexpr uint32_t kInitialCmdCap = 64u;

/// 初始状态栈深度。
constexpr uint32_t kInitialStateCap = 16u;

/// 判定命令类型是否在已知集合内（枚举即 ABI，未知值一律拒绝）。
bool isKnownCmdType(XgPaintCmdType type) {
    switch (type) {
    case XG_PAINT_CMD_NONE:
    case XG_PAINT_CMD_FILL_RECT:
    case XG_PAINT_CMD_FILL_PATH:
    case XG_PAINT_CMD_STROKE_PATH:
    case XG_PAINT_CMD_DRAW_IMAGE:
    case XG_PAINT_CMD_DRAW_IMAGE_N:
    case XG_PAINT_CMD_DRAW_GLYPHS:
    case XG_PAINT_CMD_PUSH_STATE:
    case XG_PAINT_CMD_POP_STATE:
    case XG_PAINT_CMD_SET_BLEND:
    case XG_PAINT_CMD_SET_CLIP:
    case XG_PAINT_CMD_SET_TRANSFORM:
    case XG_PAINT_CMD_PUSH_LAYER:
    case XG_PAINT_CMD_POP_LAYER:
        return true;
    default:
        break;
    }
    return false;
}

/// 扩容命令数组（1.5 倍增长，Arena 分配 + 整体拷贝）。
XgStatus growCmdArray(XgPaintSink* sink) {
    uint32_t newCap = (sink->cmdCap == 0u) ? kInitialCmdCap
                                            : sink->cmdCap + sink->cmdCap / 2u;
    if (newCap > XG_PAINT_MAX_COMMANDS) {
        newCap = XG_PAINT_MAX_COMMANDS;
    }
    if (newCap <= sink->cmdCount) {
        return XG_RENDER_COMMAND_LIMIT;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(sink->arena, sizeof(XgPaintCmd) * static_cast<size_t>(newCap), &mem));
    XgPaintCmd* dst = static_cast<XgPaintCmd*>(mem);
    if (sink->cmdCount > 0u && sink->cmds != nullptr) {
        memcpy(dst, sink->cmds, sizeof(XgPaintCmd) * static_cast<size_t>(sink->cmdCount));
    }
    sink->cmds = dst;
    sink->cmdCap = newCap;
    return XG_OK;
}

/// 扩容状态栈。
XgStatus growStateStack(XgPaintSink* sink) {
    const uint32_t newCap = (sink->stateCap == 0u) ? kInitialStateCap
                                                    : sink->stateCap + sink->stateCap / 2u;
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(sink->arena, sizeof(XgPaintState) * static_cast<size_t>(newCap), &mem));
    XgPaintState* dst = static_cast<XgPaintState*>(mem);
    if (sink->stateCount > 0u && sink->states != nullptr) {
        memcpy(dst, sink->states, sizeof(XgPaintState) * static_cast<size_t>(sink->stateCount));
    }
    sink->states = dst;
    sink->stateCap = newCap;
    return XG_OK;
}

} // namespace

XgStatus XgPaintSink_Create(XgArena* arena, XgPaintSink** out) {
    if (arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(arena, sizeof(XgPaintSink), &mem));
    XgPaintSink* sink = static_cast<XgPaintSink*>(mem);
    memset(sink, 0, sizeof(*sink));
    sink->arena = arena;
    *out = sink;
    return XG_OK;
}

XgStatus XgPaintSink_Emit(XgPaintSink* sink, const XgPaintCmd* cmd) {
    if (sink == nullptr || cmd == nullptr) {
        return XG_BAD_PARAM;
    }
    if (sink->frozen) {
        return XG_READONLY;
    }
    if (!isKnownCmdType(cmd->type)) {
        return XG_BAD_PARAM;
    }
    if (cmd->type == XG_PAINT_CMD_POP_STATE && sink->stateCount == 0u) {
        /* 状态栈失衡：立即报错，绝不让"弹出不存在的状态"变成读未初始化内存。 */
        return XG_RANGE;
    }
    if (cmd->type == XG_PAINT_CMD_POP_LAYER && sink->layerCount == 0u) {
        return XG_RANGE;
    }
    if (cmd->type == XG_PAINT_CMD_PUSH_LAYER &&
        sink->layerCount >= static_cast<uint32_t>(XG_PAINT_MAX_LAYERS)) {
        return XG_RENDER_COMMAND_LIMIT;
    }
    if (sink->cmdCount >= XG_PAINT_MAX_COMMANDS) {
        return XG_RENDER_COMMAND_LIMIT;
    }
    if (sink->cmdCount >= sink->cmdCap) {
        XG_PROPAGATE(growCmdArray(sink));
    }

    XgPaintCmd* slot = &sink->cmds[sink->cmdCount];
    *slot = *cmd;
    slot->reserved = 0u;  /* 不变式：命令流内的记录 reserved 恒为 0 */
    ++sink->cmdCount;

    /* 状态栈/层栈深度与命令流保持一致（Emit 也可提交 PUSH/POP 类命令）。 */
    if (cmd->type == XG_PAINT_CMD_PUSH_STATE) {
        if (sink->stateCount >= sink->stateCap) {
            XG_PROPAGATE(growStateStack(sink));
        }
        sink->states[sink->stateCount] = cmd->payload.state;
        sink->states[sink->stateCount].flags = 0u;  /* 保留字段恒为 0 */
        ++sink->stateCount;
    } else if (cmd->type == XG_PAINT_CMD_POP_STATE) {
        --sink->stateCount;
    } else if (cmd->type == XG_PAINT_CMD_PUSH_LAYER) {
        ++sink->layerCount;
    } else if (cmd->type == XG_PAINT_CMD_POP_LAYER) {
        --sink->layerCount;
    }
    return XG_OK;
}

XgStatus XgPaintSink_PushState(XgPaintSink* sink, const XgPaintState* state) {
    if (sink == nullptr || state == nullptr) {
        return XG_BAD_PARAM;
    }
    if (sink->frozen) {
        return XG_READONLY;
    }
    if (sink->cmdCount >= XG_PAINT_MAX_COMMANDS) {
        return XG_RENDER_COMMAND_LIMIT;
    }
    if (sink->cmdCount >= sink->cmdCap) {
        XG_PROPAGATE(growCmdArray(sink));
    }
    if (sink->stateCount >= sink->stateCap) {
        XG_PROPAGATE(growStateStack(sink));
    }
    XgPaintState copy = *state;
    copy.flags = 0u;  /* 保留字段恒为 0（保证记录可逐字节比较） */

    XgPaintCmd* slot = &sink->cmds[sink->cmdCount];
    memset(slot, 0, sizeof(*slot));
    slot->type = XG_PAINT_CMD_PUSH_STATE;
    slot->payload.state = copy;
    ++sink->cmdCount;

    sink->states[sink->stateCount] = copy;
    ++sink->stateCount;
    return XG_OK;
}

XgStatus XgPaintSink_PopState(XgPaintSink* sink) {
    if (sink == nullptr) {
        return XG_BAD_PARAM;
    }
    if (sink->frozen) {
        return XG_READONLY;
    }
    if (sink->stateCount == 0u) {
        return XG_RANGE;
    }
    if (sink->cmdCount >= XG_PAINT_MAX_COMMANDS) {
        return XG_RENDER_COMMAND_LIMIT;
    }
    if (sink->cmdCount >= sink->cmdCap) {
        XG_PROPAGATE(growCmdArray(sink));
    }
    XgPaintCmd* slot = &sink->cmds[sink->cmdCount];
    memset(slot, 0, sizeof(*slot));
    slot->type = XG_PAINT_CMD_POP_STATE;
    ++sink->cmdCount;

    --sink->stateCount;
    return XG_OK;
}

XgStatus XgPaintSink_BeginLayer(XgPaintSink* sink, const XgDamageRect* bounds) {
    if (sink == nullptr) {
        return XG_BAD_PARAM;
    }
    if (sink->frozen) {
        return XG_READONLY;
    }
    if (sink->layerCount >= static_cast<uint32_t>(XG_PAINT_MAX_LAYERS)) {
        return XG_RENDER_COMMAND_LIMIT;
    }
    if (sink->cmdCount >= XG_PAINT_MAX_COMMANDS) {
        return XG_RENDER_COMMAND_LIMIT;
    }
    if (sink->cmdCount >= sink->cmdCap) {
        XG_PROPAGATE(growCmdArray(sink));
    }
    XgPaintCmd* slot = &sink->cmds[sink->cmdCount];
    memset(slot, 0, sizeof(*slot));
    slot->type = XG_PAINT_CMD_PUSH_LAYER;
    slot->payload.layer.flags = 0u;
    if (bounds != nullptr) {
        slot->payload.layer.bounds.origin.x = bounds->x;
        slot->payload.layer.bounds.origin.y = bounds->y;
        slot->payload.layer.bounds.size.width = (bounds->w > 0) ? bounds->w : 0;
        slot->payload.layer.bounds.size.height = (bounds->h > 0) ? bounds->h : 0;
    }
    ++sink->cmdCount;

    sink->layerBounds[sink->layerCount] =
        (bounds != nullptr) ? *bounds : XgDamage_Make(0, 0, 0, 0);
    ++sink->layerCount;
    return XG_OK;
}

XgStatus XgPaintSink_EndLayer(XgPaintSink* sink) {
    if (sink == nullptr) {
        return XG_BAD_PARAM;
    }
    if (sink->frozen) {
        return XG_READONLY;
    }
    if (sink->layerCount == 0u) {
        return XG_RANGE;
    }
    if (sink->cmdCount >= XG_PAINT_MAX_COMMANDS) {
        return XG_RENDER_COMMAND_LIMIT;
    }
    if (sink->cmdCount >= sink->cmdCap) {
        XG_PROPAGATE(growCmdArray(sink));
    }
    XgPaintCmd* slot = &sink->cmds[sink->cmdCount];
    memset(slot, 0, sizeof(*slot));
    slot->type = XG_PAINT_CMD_POP_LAYER;
    ++sink->cmdCount;

    --sink->layerCount;
    return XG_OK;
}

XgStatus XgPaintSink_Freeze(XgPaintSink* sink, XgPaintCmdStream* out) {
    if (sink == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->cmds = sink->cmds;
    out->count = sink->cmdCount;
    sink->frozen = true;
    return XG_OK;
}

XgStatus XgPaintSink_AskCount(const XgPaintSink* sink, uint32_t* n) {
    if (sink == nullptr || n == nullptr) {
        return XG_BAD_PARAM;
    }
    *n = sink->cmdCount;
    return XG_OK;
}

XgStatus XgPaintSink_AskArena(const XgPaintSink* sink, XgArena** out) {
    if (sink == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **只借不还**：返回的是 sink 自己持有的那个 arena ⇒ 调用方不得释放它。
     *   它的作用是"让跨命令流存活期的资源（路径/字形实例）落到**命令流所属**的
     *   分配器上"（批次 2 公共面冻结 B2-2，09 篇 §3.1.2）⇒ 寿命自动对齐。 */
    *out = sink->arena;
    return XG_OK;
}

XgStatus XgPaintSink_Reset(XgPaintSink* sink) {
    if (sink == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 重置**保留已分配的容量**：重录一帧不必重新分配（热路径零分配）。 */
    sink->cmdCount = 0u;
    sink->stateCount = 0u;
    sink->layerCount = 0u;
    sink->frozen = false;
    return XG_OK;
}
