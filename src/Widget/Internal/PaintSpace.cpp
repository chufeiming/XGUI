/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PaintSpace.cpp
 *  模块:   widget（L7 控件与样式） / internal/paintspace（树的空间合成：录制期平移）
 *  职责:   暂存接收器 + 绘制命令的设备空间平移
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **平移的对象是"控件提交的几何"**：控件在自己的局部坐标系里作画，命令
 *      里的几何是设备空间（变换已烘焙，07 篇 §2.3）⇒ 平移 = 几何整体加一个
 *      **设备空间**偏移。命令类型、绘制状态与 borrowed 指针一律**原样转发**。
 *
 *      **平移量是整数像素**：偏移 = 树空间偏移 × 缩放，**向下取整**（floor，与
 *      `Widget.cpp` 的 `deviceShift` 同口径）。整数偏移 + 整数缩放时**逐位精确**；
 *      分数缩放下最多 1 像素的取整差（09 篇 §3.1.1 第 6 条风险已登记）。
 *
 *      **热路径零分配**：暂存接收器是 thread-local 且**跨帧复用**
 *      （`XgPaintSink_Reset` 保留已分配的容量）⇒ 稳态下平移不产生任何堆分配。
 *      唯一的例外是路径/字形：平移它们必须**重建**资源（路径不可变、字形数组
 *      是 borrowed 只读视图）⇒ 落在帧级暂存 Arena 里（见 `PaintSpace.h` 的
 *      生命周期边界说明）。
 *------------------------------------------------------------------------------
 *  依赖:   widget/internal/paintspace、core/mem、core/status、draw/path、
 *          draw/rect、draw/transform、render/paintcmd、render/paintsink
 *  导出:   XgI_PaintSpace_BeginFrame、XgI_PaintSpace_Begin、XgI_PaintSpace_Flush
 *  不变量: 转发顺序与录制顺序一致；平移不改变命令类型与状态
 *  线程:   线程局部（无锁；控件树 thread-affine）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（E8 批次 1：L7 录制期平移 + 裁剪链归一）
 *============================================================================*/
#include "Widget/Internal/PaintSpace.h"

#include <string.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Draw/Path.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Draw/Transform.h"

namespace {

/// 暂存接收器的 Arena 配额（字节）。
constexpr size_t kScratchArenaCapacity = 65536u;

/// 帧级平移资源（路径/字形实例）的 Arena 配额（字节）。
constexpr size_t kResourceArenaCapacity = 65536u;

/**
 * 线程局部的暂存资源。
 *
 * ⚠ **为什么是线程局部而不是进程级**：控件树是 thread-affine 的（节点内容只由
 *   创建线程写）⇒ 绘制也在同一线程 ⇒ 暂存资源无需跨线程共享 ⇒ 线程局部即无
 *   锁、无进程级可变状态（与 `Widget.cpp` 的 `gPaintStack` 同一形态）。
 *
 * ⚠ **两块 Arena 的分工**：
 *   · `sinkArena`：**不重置** ⇒ 暂存接收器的命令数组容量跨帧保留 ⇒ 稳态零分配；
 *   · `resArena`：**每帧重置** ⇒ 平移出来的路径/字形实例不跨帧累积。
 */
struct Scratch {
    XgArena*      sinkArena = nullptr;  ///< 暂存接收器的 Arena（跨帧保留）
    XgArena*      resArena = nullptr;   ///< 帧级平移资源的 Arena（每帧重置）
    XgPaintSink*  sink = nullptr;       ///< 暂存接收器

    ~Scratch() {
        if (sinkArena != nullptr) {
            XgArena_Destroy(sinkArena);
            sinkArena = nullptr;
        }
        if (resArena != nullptr) {
            XgArena_Destroy(resArena);
            resArena = nullptr;
        }
    }
};

/// 线程局部的暂存资源（首次使用时惰性创建；线程退出时随析构释放）。
thread_local Scratch gScratch;

/// 设备空间矩形平移（原点加偏移；尺寸不变）。
XgRectI shiftRectI(const XgRectI& rect, int32_t dx, int32_t dy) {
    return XgRectI_Make(rect.origin.x + dx, rect.origin.y + dy, rect.size.width, rect.size.height);
}

/// 路径平移（**重建**：路径内容不可变）。
///
/// @param[in]  src 源路径（borrowed；可为空）。
/// @param[in]  dx  设备空间 X 偏移。
/// @param[in]  dy  设备空间 Y 偏移。
/// @param[out] out 平移后的路径（borrowed；落在帧级暂存 Arena 里）。
/// @return XG_OK 成功；XG_OOM 分配失败。
XgStatus shiftPath(const XgPath* src, int32_t dx, int32_t dy, const XgPath** out) {
    *out = src;
    if (src == nullptr || (dx == 0 && dy == 0)) {
        return XG_OK;
    }
    XgPath* shifted = nullptr;
    XgStatus st = XgPath_Create(gScratch.resArena, &shifted);
    if (st != XG_OK) {
        return st;
    }
    XgMatrix3 matrix;
    (void)XgMatrix3_MakeTranslate(static_cast<float>(dx), static_cast<float>(dy), &matrix);
    st = XgPath_Transform(src, &matrix, shifted);
    if (st != XG_OK) {
        return st;
    }
    *out = shifted;
    return XG_OK;
}

/// 字形实例平移（**重建数组**：载荷里的数组是 borrowed 只读视图）。
///
/// @param[in]  src   源字形数组（borrowed）。
/// @param[in]  count 字形个数。
/// @param[in]  dx    设备空间 X 偏移。
/// @param[in]  dy    设备空间 Y 偏移。
/// @param[out] out   平移后的数组（borrowed；落在帧级暂存 Arena 里）。
/// @return XG_OK 成功；XG_OOM 分配失败。
XgStatus shiftGlyphs(const XgPaintGlyph* src, uint32_t count, int32_t dx, int32_t dy,
                     const XgPaintGlyph** out) {
    *out = src;
    if (src == nullptr || count == 0u || (dx == 0 && dy == 0)) {
        return XG_OK;
    }
    void* mem = nullptr;
    XgStatus st = XgArena_Alloc(gScratch.resArena, sizeof(XgPaintGlyph) * static_cast<size_t>(count),
                                &mem);
    if (st != XG_OK) {
        return st;
    }
    XgPaintGlyph* shifted = static_cast<XgPaintGlyph*>(mem);
    for (uint32_t i = 0u; i < count; ++i) {
        shifted[i] = src[i];
        shifted[i].x = src[i].x + static_cast<float>(dx);
        shifted[i].y = src[i].y + static_cast<float>(dy);
    }
    *out = shifted;
    return XG_OK;
}

/// 单条命令的平移（几何整体加设备空间偏移）。
///
/// @param[in]  src 源命令。
/// @param[in]  dx  设备空间 X 偏移。
/// @param[in]  dy  设备空间 Y 偏移。
/// @param[out] dst 平移后的命令（调用方提供）。
/// @return XG_OK 成功；XG_OOM 平移资源分配失败。
XgStatus shiftCommand(const XgPaintCmd& src, int32_t dx, int32_t dy, XgPaintCmd* dst) {
    *dst = src;
    switch (src.type) {
    case XG_PAINT_CMD_FILL_RECT:
        dst->payload.fillRect.rect = shiftRectI(src.payload.fillRect.rect, dx, dy);
        break;
    case XG_PAINT_CMD_FILL_PATH:
        dst->payload.fillPath.bounds = shiftRectI(src.payload.fillPath.bounds, dx, dy);
        return shiftPath(src.payload.fillPath.path, dx, dy, &dst->payload.fillPath.path);
    case XG_PAINT_CMD_STROKE_PATH:
        dst->payload.strokePath.bounds = shiftRectI(src.payload.strokePath.bounds, dx, dy);
        return shiftPath(src.payload.strokePath.path, dx, dy, &dst->payload.strokePath.path);
    case XG_PAINT_CMD_DRAW_IMAGE:
    case XG_PAINT_CMD_DRAW_IMAGE_N:
        /* 只平移目标矩形；源矩形是**图像像素坐标**，与屏幕位置无关。 */
        dst->payload.drawImage.dst = shiftRectI(src.payload.drawImage.dst, dx, dy);
        break;
    case XG_PAINT_CMD_DRAW_GLYPHS:
        dst->payload.drawGlyphs.bounds = shiftRectI(src.payload.drawGlyphs.bounds, dx, dy);
        return shiftGlyphs(src.payload.drawGlyphs.glyphs, src.payload.drawGlyphs.glyphCount, dx, dy,
                           &dst->payload.drawGlyphs.glyphs);
    case XG_PAINT_CMD_PUSH_LAYER:
        /* 层包围盒是**设备空间**的裁剪矩形 ⇒ 与几何同空间 ⇒ 一起平移。 */
        dst->payload.layer.bounds = shiftRectI(src.payload.layer.bounds, dx, dy);
        break;
    case XG_PAINT_CMD_NONE:
    case XG_PAINT_CMD_PUSH_STATE:
    case XG_PAINT_CMD_POP_STATE:
    case XG_PAINT_CMD_SET_BLEND:
    case XG_PAINT_CMD_SET_CLIP:
    case XG_PAINT_CMD_SET_TRANSFORM:
    case XG_PAINT_CMD_POP_LAYER:
        /* 状态类命令没有几何 ⇒ 原样转发。 */
        break;
    default:
        /* 未知类型：原样转发（接收端会按自己的规则拒绝，**不静默丢弃**）。 */
        break;
    }
    return XG_OK;
}

}  // namespace

extern "C" {

XgStatus XgI_PaintSpace_BeginFrame(void) {
    if (gScratch.resArena == nullptr) {
        return XgArena_Create(kResourceArenaCapacity, &gScratch.resArena);
    }
    /* 重置：释放上一帧的平移资源（路径/字形实例）；首块保留 ⇒ 不抖动。 */
    XgArena_Reset(gScratch.resArena);
    return XG_OK;
}

XgStatus XgI_PaintSpace_Begin(XgPaintSink** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (gScratch.sink == nullptr) {
        XgStatus st = XgArena_Create(kScratchArenaCapacity, &gScratch.sinkArena);
        if (st != XG_OK) {
            return st;
        }
        st = XgPaintSink_Create(gScratch.sinkArena, &gScratch.sink);
        if (st != XG_OK) {
            return st;
        }
    }
    /* 复位（保留容量）⇒ 稳态零分配。 */
    const XgStatus st = XgPaintSink_Reset(gScratch.sink);
    if (st != XG_OK) {
        return st;
    }
    *out = gScratch.sink;
    return XG_OK;
}

XgStatus XgI_PaintSpace_Flush(XgPaintSink* scratch, XgPaintSink* dest, int32_t dx, int32_t dy) {
    if (scratch == nullptr || dest == nullptr) {
        return XG_BAD_PARAM;
    }
    XgPaintCmdStream stream;
    memset(&stream, 0, sizeof(stream));
    XgStatus st = XgPaintSink_Freeze(scratch, &stream);
    if (st != XG_OK) {
        return st;
    }
    for (uint32_t i = 0u; i < stream.count; ++i) {
        XgPaintCmd shifted;
        memset(&shifted, 0, sizeof(shifted));
        st = shiftCommand(stream.cmds[i], dx, dy, &shifted);
        if (st != XG_OK) {
            return st;
        }
        st = XgPaintSink_Emit(dest, &shifted);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

}  // extern "C"
