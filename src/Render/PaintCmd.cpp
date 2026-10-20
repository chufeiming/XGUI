/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PaintCmd.cpp
 *  模块:   render（L4 渲染与合成） / paintcmd（绘制命令类型与载荷）
 *  职责:   绘制命令类型的稳定文本名与不可变命令流的只读访问
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **命令流是只读快照，访问器只做拷贝不做解释**：XgPaintCmdStream_Ask 把
 *      定长命令记录原样拷给调用方，**不解释载荷**——载荷的解释权在后端
 *      （CPU 光栅与 GPU 后端对同一份载荷做不同的事，但看到的数据完全相同，
 *      这正是"同一控件可在两个后端间切换"的机制基础，07 篇 §2.3）。
 *
 *      **越界返回哨兵串而不是 NULL**：诊断代码里 `const char*` 直接打印是
 *      常态，返回 NULL 会让"打印一个非法枚举值"变成崩溃而不是一行日志。
 *      故未知类型恒返回字面量 "Unknown"。
 *
 *      **本文件零分配**：它是渲染期最热的只读路径（每帧每命令一次访问），
 *      任何分配都会成为热路径上的堆竞争点（13 篇 §8）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、render/paintcmd
 *  导出:   XgPaintCmd_Text、XgPaintCmdStream_AskCount、XgPaintCmdStream_Ask
 *  不变量: 命令流只读；Ask 返回的记录与流内记录逐字节相同；越界访问返回
 *          XG_RANGE 且不写出参
 *  线程:   immutable（纯读，无共享可变状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L4 渲染层真实实现）
 *============================================================================*/
#include "XGUI/Render/PaintCmd.h"

#include <string.h>

const char* XgPaintCmd_Text(XgPaintCmdType type) {
    switch (type) {
    case XG_PAINT_CMD_NONE:
        return "None";
    case XG_PAINT_CMD_FILL_RECT:
        return "FillRect";
    case XG_PAINT_CMD_FILL_PATH:
        return "FillPath";
    case XG_PAINT_CMD_STROKE_PATH:
        return "StrokePath";
    case XG_PAINT_CMD_DRAW_IMAGE:
        return "DrawImage";
    case XG_PAINT_CMD_DRAW_IMAGE_N:
        return "DrawImageN";
    case XG_PAINT_CMD_DRAW_GLYPHS:
        return "DrawGlyphs";
    case XG_PAINT_CMD_PUSH_STATE:
        return "PushState";
    case XG_PAINT_CMD_POP_STATE:
        return "PopState";
    case XG_PAINT_CMD_SET_BLEND:
        return "SetBlend";
    case XG_PAINT_CMD_SET_CLIP:
        return "SetClip";
    case XG_PAINT_CMD_SET_TRANSFORM:
        return "SetTransform";
    case XG_PAINT_CMD_PUSH_LAYER:
        return "PushLayer";
    case XG_PAINT_CMD_POP_LAYER:
        return "PopLayer";
    default:
        break;
    }
    /* 未知类型（含 0x0F00–0x0FFF 保留段与插件扩展段）⇒ 哨兵串。 */
    return "Unknown";
}

XgStatus XgPaintCmdStream_AskCount(const XgPaintCmdStream* stream, uint32_t* n) {
    if (stream == nullptr || n == nullptr) {
        return XG_BAD_PARAM;
    }
    *n = stream->count;
    return XG_OK;
}

XgStatus XgPaintCmdStream_Ask(const XgPaintCmdStream* stream, uint32_t index, XgPaintCmd* cmd) {
    if (stream == nullptr || cmd == nullptr) {
        return XG_BAD_PARAM;
    }
    if (index >= stream->count || stream->cmds == nullptr) {
        /* 越界：**不写出参**（出参保持调用方的原值，避免"读到半个命令"）。 */
        return XG_RANGE;
    }
    *cmd = stream->cmds[index];
    return XG_OK;
}
