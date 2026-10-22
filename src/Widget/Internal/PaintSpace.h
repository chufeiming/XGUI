/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PaintSpace.h
 *  模块:   widget（L7 控件与样式） / internal/paintspace（树的空间合成：录制期平移）
 *  职责:   把控件按**自身局部原点**录下的绘制命令，按树空间偏移平移后转发
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **这是"树的空间合成接入绘制"的落点**：控件的默认绘制器按**自己的局部
 *      原点**作画（`Panel.cpp` 的 `box.origin = (0,0)` 只取 `bounds.size`），
 *      而命令流里的几何是**设备空间**（变换已烘焙，07 篇 §2.3）⇒ 引擎必须
 *      在**录制期**把子控件提交的几何按"父累计偏移 + 子 bounds 原点"平移，
 *      否则子控件一律画在画布原点（09 篇 §3.1.1 登记的缺口）。
 *
 *      **为什么走"暂存接收器"而不是改控件层**：平移必须对**所有**提交者生效
 *      ——包括宿主自定义 painter（`XgWidgetPaintFn`）。若只在控件层改默认绘制
 *      器，自定义 painter 仍会画在原点 ⇒ 两条路径语义分裂。故本模块把控件
 *      提交的命令先录进**暂存接收器**，再逐条平移后转发到目标接收器。
 *
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1），
 *      只在本层（Widget）内可见。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、render/paintcmd、render/paintsink（仅允许向下依赖）
 *  导出:   XgI_PaintSpace_BeginFrame、XgI_PaintSpace_Begin、XgI_PaintSpace_Flush
 *  不变量: ① 暂存接收器是**线程局部**的（控件树 thread-affine ⇒ 无需加锁）；
 *          ② 转发后的命令与暂存里的命令**逐条同序**；③ 平移只改几何，
 *            不改命令类型、状态与 borrowed 指针（路径/字形除外：见下）
 *  线程:   线程局部（暂存接收器与暂存 Arena 均为 thread-local）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（E8 批次 1：L7 录制期平移 + 裁剪链归一）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_PAINTSPACE_H
#define XGUI_WIDGET_INTERNAL_PAINTSPACE_H

#include "XGUI/Core/Status.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 帧级重置：释放**上一帧**的平移资源（路径/字形实例）。[INTERNAL]
 * @return XG_OK 成功。
 * @note 每次"控件树 → 像素"开始前调用一次。
 * @see XgI_PaintSpace_Flush()
 */
XgStatus XgI_PaintSpace_BeginFrame(void);

/**
 * @brief 取线程局部的**暂存接收器**并复位为空（开始一次暂存录制）。[INTERNAL]
 * @param[out] out 暂存接收器（borrowed；线程局部；调用方**不得**释放）。
 * @return XG_OK 成功；XG_BAD_PARAM out 为空；XG_OOM 分配失败。
 * @note 暂存接收器**跨帧复用**（`XgPaintSink_Reset` 保留容量）⇒ 稳态零分配。
 */
XgStatus XgI_PaintSpace_Begin(XgPaintSink** out);

/**
 * @brief 把暂存接收器录到的命令按**设备空间**偏移平移后转发到目标接收器。[INTERNAL]
 * @param[in] scratch 暂存接收器（`XgI_PaintSpace_Begin` 取得）。
 * @param[in] dest    目标接收器（宿主给的命令流）。
 * @param[in] dx      设备空间 X 偏移（像素）。
 * @param[in] dy      设备空间 Y 偏移（像素）。
 * @return XG_OK 成功；XG_BAD_PARAM scratch/dest 为空；XG_OOM 平移资源分配失败。
 * @note 转发是**逐条同序**的 ⇒ 命令流里的 z 序与录制顺序一致。
 * @note ⚠ **路径/字形的生命周期边界**：平移后的路径与字形实例落在**帧级暂存
 *       Arena** 里，在下一次 `XgI_PaintSpace_BeginFrame()` 时释放 ⇒ 宿主若把
 *       命令流**跨帧**保留（10 篇 §3.1 条件 1 的"全分离"模式），必须在帧内
 *       完成光栅。**当前内置控件无一发出路径/字形命令**（实测：控件层只发
 *       `FILL_RECT` / `DRAW_IMAGE`）⇒ 该边界当前不可达；批次 2 建议把平移
 *       资源落到命令流所属 Arena（需公共面补 `XgPaintSink_AskArena`）。
 */
XgStatus XgI_PaintSpace_Flush(XgPaintSink* scratch, XgPaintSink* dest, int32_t dx, int32_t dy);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_PAINTSPACE_H */
