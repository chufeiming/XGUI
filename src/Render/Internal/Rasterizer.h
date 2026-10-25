/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Rasterizer.h
 *  模块:   render（L4 渲染与合成） / internal（内部光栅内核与扩展入口）
 *  职责:   CPU 光栅内核（路径展平、覆盖率、混合、渐变）与 L4 内部扩展入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1），
 *      且只在本层（Render）内可见——门禁 depscan 会把跨层引用判红。
 *      **为什么路径展平归渲染层而不是 L2**：L2 拥有路径的**表示**（verb 流 +
 *      平行点数组）与度量；L4 拥有**如何把设备空间路径变成覆盖率**。07 篇
 *      §5.2 把活动边表 `XgEdge` 定义在渲染篇里，正是这个分工的体现：
 *      展平策略（细分段数、描边轮廓生成）是**光栅策略**，不同后端可以有不同
 *      的展平密度，但必须产出同一张图。
 *
 *      **覆盖率算法固定为"Y 4× 超采样 + X 解析"**：AA.h 规定灰度 AA 是默认
 *      档位，5 条的设计是"灰度 AA（默认：Y 4× 超采样 + X 解析）"。X 解析给出
 *      水平边的**精确**覆盖率（0.5 的边界就是 128），Y 4× 超采样把斜边误差
 *      压到 1/8 像素以内。两条合成规则：非零环绕（默认）或奇偶。
 *      **整数累加保证逐位可复现**：覆盖率以 1/256 为单位累加（4 条子扫描线
 *      合计上限 1024），最终 alpha = catchOverflow(cov >> 2)。全程整数 ⇒
 *      同一输入两次光栅产出**逐位相同**的字节（黄金快照的前提，01 篇 §9）。
 *      **热路径零分配**：光栅的工作缓冲（边表、交点、覆盖率、游程）由调用方
 *      持有并复用；公共入口 `XgCpuRaster_Rasterize` 用**线程局部**缓冲，
 *      首次分配后不再分配（13 篇 §8）。
 *
 *      **不变量里的缓存失效条款**：
 *        · 覆盖缓冲（XgAlphaRuns）：失效触发 = 目标尺寸变化 / 复用同一缓冲
 *          绘制不同行 ⇒ 每次使用前必须 Reset（行内编码随行失效）；
 *        · 字形图集（TextCache.cpp）：失效触发 = 字形内容变化 / 缩放级别变化
 *          / 纹理缓存超限 / **后端设备丢失（整个图集失效，需重建）**；
 *        · 命令缓存（PaintSink.cpp）：失效触发 = 控件内容变化 / 变换变化 /
 *          裁剪变化 / 样式字体主题变化 / **DPI 变化** / 渲染目标尺寸变化 /
 *          AA 模式变化（07 篇 §8.3）。
 *------------------------------------------------------------------------------
 *  依赖:   core/mem、core/status、draw/blend、draw/image、render/cpuraster、
 *          render/rendergraph
 *  导出:   XgRaster*（内部符号；仅本层与白盒测试可见）、XgRenderBackend_Create/
 *          Destroy、XgRender_AskGraphCommandCount
 *  不变量: 路径视图不可变；覆盖率缓冲的游程与间隙长度之和恒等于**本行覆盖范围
 *          宽度**（**不含行首空隙**——故混合必须从首个覆盖像素起步，见
 *          CPURaster.cpp 的 blitRow）；混合后像素满足 C <= A（预乘不变量）；
 *          同一输入两次光栅逐位相同；`XgRasterPathBuilder_Init` 失败后构建器
 *          **不可用**（视为未初始化，须重新 Init）
 *  线程:   ctx-confined（工作缓冲与目标位图同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L4 渲染层真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  失败契约：`XgRasterPathBuilder_Init` 明写「init 型出参」
 *                    ——失败时该对象视为**未初始化/不可用**，调用方不得使用
 *      2026-10-25  rev4  增补层内入口 `XgRender_AskGraphCommandCount`（读构帧命令
 *                    总数 ⇒ 帧调度判"本帧有无内容"；公共面零新增，W-VSYNC）
 *============================================================================*/
#ifndef XGUI_RENDER_INTERNAL_RASTERIZER_H
#define XGUI_RENDER_INTERNAL_RASTERIZER_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Blend.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/RenderGraph.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 颜色与填充源 ─────────────────────────────────────────────────────────── */

/// 预乘 RGBA（内部表示；不含颜色空间标注——光栅期不需要它）。
typedef struct XgRasterColor {
    uint8_t r;  ///< 红（预乘）
    uint8_t g;  ///< 绿（预乘）
    uint8_t b;  ///< 蓝（预乘）
    uint8_t a;  ///< 不透明度（0..255）
} XgRasterColor;

/// 线性渐变（设备空间）。
/// ⚠ 停靠点颜色为**直通（非预乘）**：预乘色直接插值会在 alpha 变化处产生暗边
/// （Color.h 的插值纪律），故求值时先插值再预乘。
typedef struct XgRasterGradient {
    float                x0;         ///< 渐变轴起点 X
    float                y0;         ///< 渐变轴起点 Y
    float                x1;         ///< 渐变轴终点 X
    float                y1;         ///< 渐变轴终点 Y
    uint32_t             stopCount;  ///< 停靠点数（>= 2）
    const float*         stopPos;    ///< 停靠点位置（0..1，单调不减）
    const XgRasterColor* stopColor;  ///< 停靠点颜色（直通）
} XgRasterGradient;

/// 填充源：实色或线性渐变（二选一，gradient 非空时优先）。
typedef struct XgRasterPaint {
    XgRasterColor          color;     ///< 实色（预乘）
    const XgRasterGradient* gradient;  ///< 线性渐变（可为空）
} XgRasterPaint;

/* ── 活动边与交点 ─────────────────────────────────────────────────────────── */

/// 活动边（Y 方向单调——这是扫描线算法能 O(1) 推进的根本，07 篇 §5.2）。
typedef struct XgRasterEdge {
    float   x;     ///< 在 yMin 处的 X
    float   dxdy;  ///< 斜率 dX/dY
    float   yMin;  ///< Y 下界（含）
    float   yMax;  ///< Y 上界（不含）
    int32_t dir;   ///< 方向：+1 = 向下，-1 = 向上（非零环绕规则用）
} XgRasterEdge;

/// 扫描线交点（按 X 升序排列）。
typedef struct XgRasterCrossing {
    float   x;    ///< 交点 X
    int32_t dir;  ///< 该边贡献的环绕方向
} XgRasterCrossing;

/* ── 工作缓冲（调用方持有 ⇒ 稳态零分配） ─────────────────────────────────── */

/// 光栅工作缓冲。所有数组按需增长并复用，稳态路径不产生堆分配。
typedef struct XgRasterScratch {
    XgRasterEdge*     edges;       ///< 边表
    uint32_t          edgeCount;   ///< 边表条目数
    uint32_t          edgeCap;     ///< 边表容量
    XgRasterCrossing* crossings;   ///< 交点表
    uint32_t          crossCap;    ///< 交点表容量
    uint32_t*         coverage;    ///< 覆盖率累加器（1/256 单位）
    uint32_t          coverageCap; ///< 累加器容量
    uint8_t*          alpha;       ///< 逐像素覆盖率（行内）
    uint32_t          alphaCap;    ///< 逐像素覆盖率容量
    uint16_t*         runs;        ///< 游程编码（覆盖长度, 间隙长度）对，0 终止
    uint32_t          runsCap;     ///< 游程容量
    float*            pathPts;     ///< 路径点列
    uint32_t          pathPtCap;   ///< 路径点容量
    uint32_t*         pathContour; ///< 子路径首点下标表
    uint32_t          pathContourCap; ///< 子路径表容量
    uint8_t*          pathClosed;  ///< 子路径闭合标记表
    uint32_t          pathClosedCap;  ///< 子路径闭合标记容量
    XgRasterGradient  gradient;    ///< 线性渐变（**设备空间**；消费画刷渐变时填充）
    float             gradStopPos[XG_GRADIENT_MAX_STOPS];  ///< 渐变停靠点位置
    XgRasterColor     gradStopColor[XG_GRADIENT_MAX_STOPS];///< 渐变停靠点色（**直通**）
} XgRasterScratch;

/* ── 路径（内部展平表示） ─────────────────────────────────────────────────── */

/// 路径构建器：点列 + 子路径边界。
/// ⚠ 点列与子路径表存放在**工作缓冲**里（而非 Arena）：公共入口
///   `XgCpuRaster_Rasterize` 没有 Arena 参数，而路径数组在每帧都要重建——
///   放工作缓冲才能做到稳态零分配（13 篇 §8）。
typedef struct XgRasterPathBuilder {
    XgRasterScratch* scratch;  ///< 存储来源（工作缓冲）
    uint32_t         ptCount;  ///< 已有点数
    uint32_t         contourCount; ///< 已有子路径数
    bool             hasCurrent;    ///< 是否存在当前子路径
} XgRasterPathBuilder;

/// 路径视图（不可变；借用工作缓冲的存储）。
typedef struct XgRasterPathView {
    const float*    pts;           ///< 点列
    uint32_t        ptCount;       ///< 点数
    const uint32_t* contourFirst;  ///< 子路径首点下标
    const uint8_t*  contourClosed; ///< 子路径闭合标记
    uint32_t        contourCount;  ///< 子路径数
    bool            evenOdd;       ///< 填充规则：true = 奇偶，false = 非零环绕
} XgRasterPathView;

/* ── 路径构建 ─────────────────────────────────────────────────────────────── */

/**
 * @brief 初始化路径构建器。
 * @param[out] b      构建器（**init 型出参**，见下方 @note）。
 * @param[in]  scratch 存储来源（工作缓冲）。
 * @param[in]  pointCapacity 初始点容量（> 0）。
 * @retval XG_BAD_PARAM b/scratch 为空，或 pointCapacity == 0。
 * @retval XG_OOM      工作缓冲扩容失败（路径点列/子路径表分配失败）。
 * @note **init 型出参**（E0 通则的例外档，负责人裁定 2026-10-24）：出参是
 *       **待初始化的对象** ⇒ "失败时保持调用方原值"语义**不适用**（原值本无
 *       意义，可能是垃圾）⇒ 失败时**允许**写该对象的任意字段。
 * @note ★ **失败时该对象视为未初始化/不可用，调用方不得使用**（失败后不得
 *       读取或继续写入该构建器，须重新 `Init`）。
 */
XgStatus XgRasterPathBuilder_Init(XgRasterPathBuilder* b, XgRasterScratch* scratch,
                                   uint32_t pointCapacity);

/**
 * @brief 追加移动点（开始新子路径；自动关闭上一条未闭合的子路径）。
 */
XgStatus XgRasterPathBuilder_MoveTo(XgRasterPathBuilder* b, float x, float y);

/**
 * @brief 追加直线段。
 */
XgStatus XgRasterPathBuilder_LineTo(XgRasterPathBuilder* b, float x, float y);

/**
 * @brief 追加二次贝塞尔段（按固定段数展平为直线段）。
 */
XgStatus XgRasterPathBuilder_QuadTo(XgRasterPathBuilder* b, float cx, float cy, float x, float y);

/**
 * @brief 追加三次贝塞尔段（按固定段数展平为直线段）。
 */
XgStatus XgRasterPathBuilder_CubicTo(XgRasterPathBuilder* b, float c1x, float c1y,
                                      float c2x, float c2y, float x, float y);

/**
 * @brief 闭合当前子路径。
 */
XgStatus XgRasterPathBuilder_Close(XgRasterPathBuilder* b);

/**
 * @brief 追加轴对齐矩形子路径。
 */
XgStatus XgRasterPathBuilder_AddRect(XgRasterPathBuilder* b, float x, float y, float w, float h);

/**
 * @brief 追加圆角矩形子路径（圆角用三次贝塞尔逼近，固定段数）。
 */
XgStatus XgRasterPathBuilder_AddRoundedRect(XgRasterPathBuilder* b, float x, float y,
                                             float w, float h, float rx, float ry);

/**
 * @brief 生成路径视图（不可变）。
 */
XgStatus XgRasterPathBuilder_Finish(XgRasterPathBuilder* b, XgRasterPathView* out);

/* ── 工作缓冲管理 ─────────────────────────────────────────────────────────── */

/**
 * @brief 初始化工作缓冲（全部数组置空；首次使用时才分配）。
 */
XgStatus XgRasterScratch_Init(XgRasterScratch* s);

/**
 * @brief 释放工作缓冲（释放全部数组）。
 */
void XgRasterScratch_Release(XgRasterScratch* s);

/* ── 光栅入口 ─────────────────────────────────────────────────────────────── */

/**
 * @brief 填充路径（内部核心）。
 */
XgStatus XgRaster_FillPath(XgPixmap* target, const XgRasterPathView* path,
                            const XgRasterPaint* paint, XgBlendMode blend,
                            const XgClipEntry* clip, XgRasterScratch* scratch,
                            XgRasterStats* stats);

/**
 * @brief 描边路径（内部核心；轮廓由路径展平生成）。
 */
XgStatus XgRaster_StrokePath(XgPixmap* target, const XgRasterPathView* path, float width,
                              const XgRasterPaint* paint, XgBlendMode blend,
                              const XgClipEntry* clip, XgRasterScratch* scratch,
                              XgRasterStats* stats);

/**
 * @brief 填充整数矩形（内部核心；无抗锯齿，边界像素精确）。
 */
XgStatus XgRaster_FillRect(XgPixmap* target, const XgRectI* rect, const XgRasterPaint* paint,
                            XgBlendMode blend, const XgClipEntry* clip,
                            XgRasterScratch* scratch, XgRasterStats* stats);

/**
 * @brief 混合一次水平 span（内部核心；画刷用内部填充源表示）。
 */
XgStatus XgRaster_BlitSpanColor(XgPixmap* target, int32_t x, int32_t y, uint32_t width,
                                 const uint8_t* alpha, const XgRasterPaint* paint,
                                 XgBlendMode blend, const XgClipEntry* clip,
                                 XgRasterScratch* scratch);

/**
 * @brief 求线性渐变在给定点处的颜色（直通→预乘）。
 */
XgStatus XgRaster_GradientColor(const XgRasterGradient* g, float x, float y, XgRasterColor* out);

/**
 * @brief 混合两个预乘像素（供测试对拍）。
 * @note 不可分离混合（Hue/Saturation/Color/Luminosity）当前返回 XG_UNSUPPORTED
 *       （MILD），上层应据此能力探测跳过该路径，而不是静默降级（05 篇 §6.5）。
 */
XgStatus XgRaster_BlendPixel(XgBlendMode mode, XgRasterColor src, XgRasterColor dst,
                             XgRasterColor* out);

/**
 * @brief 覆盖率钳位（256 → 255），与 AA.h 的 XgAlpha_CatchOverflow 同式。
 * @note 本层自持一份的原因是：覆盖率累加在**内联热路径**上，逐像素调用跨
 *       模块函数会让编译器无法内联；两式相同且都有单元测试守着。
 */
uint8_t XgRaster_CatchOverflow(uint16_t a);

/* ── L4 内部扩展入口 ──────────────────────────────────────────────────────── */

/**
 * @brief 创建渲染后端（**内部入口**）。
 * @param[out] out 新建的后端句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @note **契约缺口**：公共头 Backend.h 未提供后端创建入口，上层因此拿不到
 *       XgHandle 后端句柄。本入口先在内部层补齐，待主智能体裁定是否补公共
 *       API（见交付报告的「契约问题」清单第 3 条）。
 */
XgStatus XgRenderBackend_Create(XgHandle* out);

/**
 * @brief 销毁渲染后端（**内部入口**）。
 */
XgStatus XgRenderBackend_Destroy(XgHandle backend);

/**
 * @brief 读渲染图的**命令总数**（**内部入口**；帧调度用它判"本帧有无内容"）。
 * @param[in]  graph 渲染图。
 * @param[out] out   命令总数（**失败时不写**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM graph/out 为空。
 * @note **为什么不能用 pass 数**：XgRenderGraph_Build 总会开一个 SCENE pass ⇒
 *       pass 数恒 >= 1 ⇒ 用它判"有无内容"**恒为有内容**（判据无牙）⇒ 事实源是
 *       **构帧时的命令条数**（空命令流 ⇒ 0）。
 * @note **公共面零新增**：公共头 RenderGraph.h 只暴露 AskPassCount/AskPass ⇒
 *       外部拿不到"这一帧画了多少命令"⇒ 公共面缺口（见交付报告「提请裁定」）。
 */
XgStatus XgRender_AskGraphCommandCount(const XgRenderGraph* graph, uint32_t* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_INTERNAL_RASTERIZER_H */
