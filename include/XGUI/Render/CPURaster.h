/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   CPURaster.h
 *  模块:   render（L4 渲染与合成） / cpuraster（CPU 光栅后端契约）
 *  职责:   CPU 光栅的目标位图、稀疏覆盖缓冲与扫描线混合契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **CPU 光栅不是降级方案，而是三件事**：① 保底——无 GPU 环境（服务器、
 *      虚拟机、远程桌面、老旧设备）必须能画；② 基准——bench_raster_cpu 的对标
 *      对象是 Qt raster engine；③ 对照——GPU 后端的正确性验证需要 CPU 参考实现。
 *
 *      **覆盖缓冲用稀疏 RLE 游程编码**：稠密字节数组无法表达"这一行什么都没
 *      画"，因而**多路径无法在同一缓冲上独立合成**。稀疏 RLE 用游程长度 0 表示
 *      "覆盖终止"，使多条路径可以分别叠加到同一缓冲（05 篇 §7.3 的 AlphaRuns
 *      结构，源自 Skia/tiny-skia）。
 *
 *      **快路径是矩形裁剪**：Clip 操作上 Skia 比 tiny-skia 快 5.83 倍（实测，
 *      研究篇 §13.1），差距的主因是后者用"简单 alpha 蒙版裁剪"而前者有"非常
 *      复杂但快得多的算法"。XGUI 的矩形裁剪在场景图阶段就被特化（07 篇 §3.2），
 *      光栅期只做 bbox 裁剪与 span 端点裁剪。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/aa、draw/blend、draw/brush、draw/image、
 *          draw/rect、render/damage、render/paintcmd（仅允许向下依赖）
 *  导出:   XgPixmap、XgAlphaRuns、XgRasterStats、XgCpuRaster_*、XgAlphaRuns_*
 *  不变量: 覆盖缓冲的游程长度之和等于缓冲宽度；游程为 0 表示覆盖终止；
 *          混合后像素满足 C <= A（预乘不变量）
 *  线程:   ctx-confined（一个目标位图与覆盖缓冲同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L4 渲染与合成）
 *============================================================================*/
#ifndef XGUI_RENDER_CPURASTER_H
#define XGUI_RENDER_CPURASTER_H

#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/AA.h"
#include "XGUI/Draw/Blend.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/Damage.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/SceneGraph.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 目标位图（CPU 像素缓冲）[STABLE]
typedef struct XgPixmap {
    uint8_t*        pixels;  ///< 像素数据（owned；由宿主分配器提供）
    int32_t         width;   ///< 宽（设备像素）
    int32_t         height;  ///< 高（设备像素）
    int32_t         stride;  ///< 行跨度（字节，>= width×4）
    XgTextureFormat format;  ///< 像素格式（恒为预乘语义）
} XgPixmap;

/// 稀疏 RLE 覆盖缓冲 [STABLE]
/// 游程长度为 0 表示"覆盖终止"，使多条路径可独立合成到同一缓冲
typedef struct XgAlphaRuns {
    uint16_t* runs;  ///< 游程长度数组（owned；长度 = width + 1）
    uint8_t*  alpha; ///< 逐像素覆盖率数组（owned；长度 = width + 1）
    uint32_t  width; ///< 缓冲宽度（像素）
} XgAlphaRuns;

/// 光栅统计 [STABLE]
typedef struct XgRasterStats {
    int64_t pixelCount;   ///< 处理过的像素数
    int64_t spanCount;    ///< 产出的 span 数
    int64_t blendedPixels;///< 实际参与混合的像素数
} XgRasterStats;

/**
 * @brief 覆盖缓冲分配（稀疏 RLE）。[STABLE]
 * @param[in]  arena 作用域分配器（缓冲由它承载；**arena-scoped** 所有权）。
 * @param[in]  width 缓冲宽度（像素，> 0）。
 * @param[out] runs  覆盖缓冲。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/runs 为空或 width 为 0。
 * @retval XG_OOM       超出 arena 配额。
 */
XgStatus XgAlphaRuns_Init(XgArena* arena, uint32_t width, XgAlphaRuns* runs);

/**
 * @brief 重置覆盖缓冲（清空为新的扫描线）。[STABLE]
 * @param[in,out] runs  覆盖缓冲。
 * @param[in]     width 缓冲宽度（像素）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM runs 为空或 width 为 0。
 * @note 游程长度之和恒等于 width。
 */
XgStatus XgAlphaRuns_Reset(XgAlphaRuns* runs, uint32_t width);

/**
 * @brief 把命令流光栅化到目标位图。[STABLE]
 * @param[in]  stream 命令流（设备空间几何）。
 * @param[in]  target 目标位图（设备像素）。
 * @param[out] stats  统计（可为空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM stream/target 为空或尺寸不匹配。
 * @retval XG_RENDER_COMMAND_LIMIT 命令流超出限额。
 * @note 目标尺寸必须与命令流的设备空间范围一致。
 */
XgStatus XgCpuRaster_Rasterize(const XgPaintCmdStream* stream, XgPixmap* target,
                                XgRasterStats* stats);

/**
 * @brief 混合一次水平 span 到目标位图。[STABLE]
 * @param[in,out] target 目标位图。
 * @param[in]     x      起始 X（设备像素）。
 * @param[in]     y      行 Y（设备像素）。
 * @param[in]     width  span 宽度（像素）。
 * @param[in]     alpha  覆盖率缓冲（长度 >= width）。
 * @param[in]     brush  画刷（线性渐变时按 x 增量求值）。
 * @param[in]     blend  混合模式。
 * @param[in]     clip   裁剪（可为空表示无裁剪）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM target/alpha/brush 为空或参数越界。
 * @note 纯函数语义：只读 clip 与 brush，写 target。
 */
XgStatus XgCpuRaster_BlitSpan(XgPixmap* target, int32_t x, int32_t y, uint32_t width,
                               const uint8_t* alpha, const XgBrush* brush,
                               XgBlendMode blend, const XgClipEntry* clip);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_CPURASTER_H */
