/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PaintCmd.h
 *  模块:   render（L4 渲染与合成） / paintcmd（绘制命令类型与载荷）
 *  职责:   统一绘制命令的判别值、载荷结构与不可变命令流表示
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 L2 几何 / L3 文本 / L4 渲染 / L7 控件的共同契约**：控件只向
 *      命令流提交语义化绘制命令，不直接触碰任何图形 API（07 篇 §1）。同一控件
 *      因此可在 CPU 光栅与 GPU 后端间切换，批处理与图集策略对两者一致——
 *      这正是 Qt Widgets（CPU）与 Quick（GPU）两套体系做不到的事（22 篇 §2.2）。
 *
 *      **命令类型值即 ABI，只追加不复用**：值分段占用（基础图元 0x0001 起、
 *      文本 0x0100 起、状态 0x0200 起、合成 0x0300 起、扩展 0xF000 起），
 *      段内只追加到段尾。新增类型必须同时补载荷结构与 switch 分支
 *      （lint L009 强制枚举 switch 全覆盖）。**0x0F00–0x0FFF 永久保留**，
 *      不得用于任何新类型。
 *
 *      **命令流是不可变快照**：录制完成后只读，可跨线程只读共享——这是多线程
 *     渲染"全分离"模式的前置条件（10 篇 §3.1 条件 1）。载荷中的路径/画刷/
 *      画笔指针是**借用视图**，必须与命令流同生命周期；资源以**句柄 + 版本**
 *      引用，重放时逐个校验世代与版本，不匹配者跳过该命令（而非整帧失败）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/rect、draw/path、draw/brush、
 *          draw/pen（仅允许向下依赖）
 *  导出:   XgPaintCmdType、XgPaintState、XgPaintRef、XgPaintResourceKind、
 *          XgPaintGlyph、XgPaintCmdFillRect、XgPaintCmdFillPath、
 *          XgPaintCmdStrokePath、XgPaintCmdDrawImage、XgPaintCmdDrawGlyphs、
 *          XgPaintLayer、XgPaintCmdPayload、XgPaintCmd、XgPaintCmdStream、
 *          XG_PAINT_FLAG_*、XG_PAINT_MAX_*
 *  不变量: 命令流只读；载荷中的 borrowed 指针与流同生命周期；
 *          资源引用须校验句柄世代与版本；命令条目数 <= XG_PAINT_MAX_COMMANDS
 *  线程:   immutable（命令流冻结后可跨线程只读共享）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L4 渲染与合成）
 *============================================================================*/
#ifndef XGUI_RENDER_PAINTCMD_H
#define XGUI_RENDER_PAINTCMD_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Pen.h"
#include "XGUI/Draw/Path.h"
#include "XGUI/Draw/Rect.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 绘制命令判别值。枚举即 ABI，只追加不复用；段内只追加到段尾。[STABLE]
typedef enum XgPaintCmdType {
    XG_PAINT_CMD_NONE          = 0x0000,  ///< 零值哨兵（保留）
    /* 0x0001–0x00FF 基础图元 */
    XG_PAINT_CMD_FILL_RECT     = 0x0001,  ///< 填充矩形（轴对齐，已变换）
    XG_PAINT_CMD_FILL_PATH     = 0x0002,  ///< 填充路径
    XG_PAINT_CMD_STROKE_PATH   = 0x0003,  ///< 描边路径
    XG_PAINT_CMD_DRAW_IMAGE    = 0x0004,  ///< 绘制图像
    XG_PAINT_CMD_DRAW_IMAGE_N  = 0x0005,  ///< 绘制图像（九宫格拉伸）
    /* 0x0100–0x01FF 文本 */
    XG_PAINT_CMD_DRAW_GLYPHS   = 0x0100,  ///< 绘制字形批
    /* 0x0200–0x02FF 状态 */
    XG_PAINT_CMD_PUSH_STATE    = 0x0200,  ///< 压入绘制状态
    XG_PAINT_CMD_POP_STATE     = 0x0201,  ///< 弹出绘制状态
    XG_PAINT_CMD_SET_BLEND     = 0x0202,  ///< 设置混合模式
    XG_PAINT_CMD_SET_CLIP      = 0x0203,  ///< 设置裁剪
    XG_PAINT_CMD_SET_TRANSFORM = 0x0204,  ///< 设置变换（增量）
    /* 0x0300–0x03FF 合成 */
    XG_PAINT_CMD_PUSH_LAYER    = 0x0300,  ///< 开启合成层
    XG_PAINT_CMD_POP_LAYER     = 0x0301,  ///< 结束合成层
    /* 0x0F00–0x0FFF 永久保留，不得分配 */
    /* 0xF000–0xFFFF 扩展段（插件自定义，须经 XgPlugin_RegisterExtension） */
} XgPaintCmdType;

/// 绘制资源种类（命令流可引用的资源类型；与 L9 App 的资源分类相互独立）[STABLE]
typedef enum XgPaintResourceKind {
    XG_RESOURCE_NONE        = 0,  ///< 无资源
    XG_RESOURCE_IMAGE       = 1,  ///< 图像（解码后的位图，CPU 侧持有）
    XG_RESOURCE_TEXTURE     = 2,  ///< GPU 纹理（后端资源，可失效可重建）
    XG_RESOURCE_GLYPH_ATLAS = 3,  ///< 字形图集（GPU 纹理）
    XG_RESOURCE_PIPELINE    = 4   ///< 管线状态对象（构建期预建）
} XgPaintResourceKind;

/// 资源引用（句柄 + 版本）[STABLE]
typedef struct XgPaintRef {
    XgHandle      handle;   ///< 资源句柄
    uint32_t      version;  ///< 资源版本号（内容变化即递增）
    XgPaintResourceKind kind;    ///< 资源种类（决定重放期的重建策略）
} XgPaintRef;

/// 绘制用字形实例（L4 自有结构，**不依赖 L3 文本类型**）[STABLE]
typedef struct XgPaintGlyph {
    float    x;      ///< 字形原点 X（设备空间）
    float    y;      ///< 字形原点 Y（设备空间）
    uint16_t u;      ///< 图集内左边界（像素）
    uint16_t v;      ///< 图集内上边界（像素）
    uint16_t w;      ///< 图集内宽（像素）
    uint16_t h;      ///< 图集内高（像素）
    uint32_t color;  ///< 预乘颜色（r | g<<8 | b<<16 | a<<24）
} XgPaintGlyph;

/// 绘制状态快照（不可变）[STABLE]
typedef struct XgPaintState {
    XgMatrix3  transform;   ///< 变换矩阵（用户→设备）
    const XgBrush* brush;   ///< 画刷（borrowed；为空表示用默认实色）
    const XgPen*   pen;     ///< 画笔（borrowed；为空表示无描边）
    uint32_t      blend;     ///< 混合模式（XgBlendMode 的值）
    uint32_t      clipId;    ///< 裁剪标识（0 表示无裁剪）
    float         opacity;   ///< 全局不透明度（0..1）
    uint32_t      aaMode;    ///< 几何抗锯齿档位（XgGeometryAAMode 的值）
    uint32_t      flags;     ///< 保留（必须为 0）
} XgPaintState;

/// 填充矩形载荷 [STABLE]
typedef struct XgPaintCmdFillRect {
    XgRectI       rect;      ///< 设备空间矩形（已变换）
    const XgBrush* brush;    ///< 画刷（borrowed）
} XgPaintCmdFillRect;

/// 填充路径载荷 [STABLE]
typedef struct XgPaintCmdFillPath {
    const XgPath* path;     ///< 路径（borrowed）
    const XgBrush* brush;    ///< 画刷（borrowed）
    XgRectI       bounds;    ///< 设备空间包围盒（快速剔除用）
} XgPaintCmdFillPath;

/// 描边路径载荷 [STABLE]
typedef struct XgPaintCmdStrokePath {
    const XgPath*   path;   ///< 路径（borrowed）
    const XgPen*     pen;   ///< 画笔（borrowed）
    const XgBrush*  brush;  ///< 描边填充画刷（borrowed）
    XgRectI         bounds; ///< 设备空间包围盒（快速剔除用）
} XgPaintCmdStrokePath;

/// 绘制图像载荷 [STABLE]
typedef struct XgPaintCmdDrawImage {
    XgPaintRef      ref;     ///< 图像/纹理引用
    XgRectI         dst;     ///< 目标矩形（设备空间）
    XgRectI         src;     ///< 源矩形（图像像素坐标）
    const XgBrush*  brush;   ///< 可选的整体调制画刷（borrowed；可为空）
} XgPaintCmdDrawImage;

/// 绘制字形批载荷 [STABLE]
typedef struct XgPaintCmdDrawGlyphs {
    XgPaintRef        ref;        ///< 字形图集引用
    const XgPaintGlyph* glyphs;     ///< 字形实例数组（borrowed）
    uint32_t          glyphCount; ///< 字形个数
    XgRectI           bounds;     ///< 设备空间包围盒
} XgPaintCmdDrawGlyphs;

/// 合成层载荷 [STABLE]
typedef struct XgPaintLayer {
    XgRectI  bounds;  ///< 层的设备空间包围盒（宽高为 0 表示不限）
    uint32_t flags;   ///< 层标志位（预留，当前必须为 0）
} XgPaintLayer;

/// 绘制命令载荷（联合体，按 type 解释）[STABLE]
typedef union XgPaintCmdPayload {
    XgPaintCmdFillRect   fillRect;   ///< type 为 FILL_RECT 时有效
    XgPaintCmdFillPath   fillPath;   ///< type 为 FILL_PATH 时有效
    XgPaintCmdStrokePath strokePath; ///< type 为 STROKE_PATH 时有效
    XgPaintCmdDrawImage  drawImage;  ///< type 为 DRAW_IMAGE* 时有效
    XgPaintCmdDrawGlyphs drawGlyphs; ///< type 为 DRAW_GLYPHS 时有效
    XgPaintState         state;      ///< type 为 PUSH_STATE / SET_* 时有效
    XgPaintLayer         layer;      ///< type 为 PUSH_LAYER / POP_LAYER 时有效
} XgPaintCmdPayload;

/// 绘制命令记录（定长，便于数组化与并行遍历）[STABLE]
typedef struct XgPaintCmd {
    XgPaintCmdType    type;     ///< 判别值
    uint16_t          flags;    ///< 行为标志位（见 XG_PAINT_FLAG_*）
    uint32_t          reserved; ///< 保留（必须为 0，保证记录可逐字节比较）
    XgPaintCmdPayload payload;  ///< 载荷
} XgPaintCmd;

/// 绘制命令流（不可变快照）[STABLE]
typedef struct XgPaintCmdStream {
    const XgPaintCmd* cmds;  ///< 命令数组（borrowed，随流失效）
    uint32_t         count;  ///< 条目数
} XgPaintCmdStream;

/// 命令内容不透明（可提前 Z 排序、跳过混合）
#define XG_PAINT_FLAG_OPAQUE (1u << 0)
/// 命令受裁剪约束
#define XG_PAINT_FLAG_HAS_CLIP (1u << 1)
/// 与上一条命令状态相同（批处理可合并）
#define XG_PAINT_FLAG_SAME_STATE (1u << 2)
/// 裁剪矩形为不透明（可整块跳过重绘）
#define XG_PAINT_FLAG_OPAQUE_CLR (1u << 3)

/// 单帧命令流的最大条目数（防递归绘制失控，12 篇 §2）
#define XG_PAINT_MAX_COMMANDS 65536
/// 单帧最大合成层数
#define XG_PAINT_MAX_LAYERS 64

/**
 * @brief 查询命令类型的稳定文本名（诊断用）。[STABLE]
 * @param[in] type 命令类型。
 * @return 静态字符串指针（如 "FillPath"），调用方禁止释放。
 * @note type 越界时返回哨兵串 "Unknown"（**是字面量、不是符号**，恒非 NULL）。
 */
const char* XgPaintCmd_Text(XgPaintCmdType type);

/**
 * @brief 查询命令流条目数。[STABLE]
 * @param[in]  stream 命令流。
 * @param[out] n      条目数。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM stream/n 为空。
 * @note 纯读，无分配。
 */
XgStatus XgPaintCmdStream_AskCount(const XgPaintCmdStream* stream, uint32_t* n);

/**
 * @brief 取命令流中第 index 条命令。[STABLE]
 * @param[in]  stream 命令流。
 * @param[in]  index  条目序号（从 0 起）。
 * @param[out] cmd    命令记录（borrowed 视图，指向流内数组）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM stream/cmd 为空。
 * @retval XG_RANGE     index 越界。
 */
XgStatus XgPaintCmdStream_Ask(const XgPaintCmdStream* stream, uint32_t index, XgPaintCmd* cmd);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_PAINTCMD_H */
