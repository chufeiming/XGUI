/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Glyph.h
 *  模块:   text（L3 文本与字体） / glyph（字形度量、栅格化与字形缓存）
 *  职责:   字形标识、栅格化参数与位图/图集字形缓存的契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **缓存键必须含全部影响位图的参数**：字体、字形、像素尺寸、抗锯齿模式、
 *      彩色来源、子像素相位、hinting 开关。少任一项 ⇒ 同一键返回不同位图 ⇒
 *      屏幕上出现"某个字偶发发虚"（06 篇 §9.2）。故本头把键显式化为结构体，
 *      而不是若干散参数。
 *
 *      **键里没有语言**：语言切换不改变字形位图（字体文件没变）⇒ 切语言
 *      **不得**清空字形缓存，否则一次切语言会引发全屏重新栅格化的可见卡顿
 *      （21 篇 §7.3）。
 *
 *      **彩色是渲染期能力**：缓存条目区分单色与彩色，但排版输出始终是单色
 *      字形序列；彩色只影响位图内容（06 篇 §3.3）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、text/font、text/shaping
 *  导出:   XgGlyphCacheKind、XgGlyphKey、XgGlyphRef、XgGlyphBitmap、
 *          XgGlyphRasterParams、XgGlyphCacheStats、XgGlyphCache_Open/Close/
 *          Get/Prefetch/Invalidate/AskStats、XgGlyph_Rasterize
 *  不变量: 缓存键的 pixelSize > 0；返回的位图宽度与高度为正且 stride >= width；
 *          命中返回的引用在缓存被逐出前有效
 *  线程:   thread-affine（缓存对象绑定创建线程；命中返回的位图为 borrowed，
 *          可在同线程内跨帧持有）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L3 文本与字体）
 *============================================================================*/
#ifndef XGUI_TEXT_GLYPH_H
#define XGUI_TEXT_GLYPH_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Text/Font.h"
#include "XGUI/Text/Shaping.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ───────────────────────────────────────────────────────────────────────────
 * 字形缓存限额
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_GLYPH_CACHE_MAX_BYTES 33554432  ///< 位图缓存字节上限（32 MiB）
#define XG_GLYPH_ATLAS_MAX_BYTES  67108864  ///< 图集缓存字节上限（64 MiB）
#define XG_GLYPH_ATLAS_DIM        2048      ///< 图集边长（设备像素）

/// 字形缓存形态 [STABLE]
typedef enum XgGlyphCacheKind {
    XG_GLYPH_CACHE_BITMAP = 0,  ///< CPU 位图缓存
    XG_GLYPH_CACHE_ATLAS  = 1   ///< 图集缓存（条目的 GPU 上传由渲染层负责）
} XgGlyphCacheKind;

/// 字形缓存键 [STABLE]
/// 说明：每个成分都直接影响位图内容，缺一即错（06 篇 §9.2）
typedef struct XgGlyphKey {
    XgHandle font;         ///< 字体句柄
    uint32_t glyphId;      ///< 字形编号
    float    pixelSize;    ///< 像素尺寸（设备像素，> 0）
    uint8_t  aaMode;       ///< 抗锯齿模式（值域见 05 篇的 XgTextAAMode）
    uint8_t  colorSource;  ///< XgGlyphColorSource
    uint8_t  subpixelPhase;///< 子像素相位（LCD 抗锯齿用；灰度时为 0）
    uint8_t  hinting;      ///< 非 0 = 启用 hinting
    uint32_t _pad;         ///< 保留（必须为 0）
} XgGlyphKey;

/// 字形资源引用 [STABLE]
/// 说明：`data` 为 **borrowed**：缓存逐出后立即失效，禁止释放
typedef struct XgGlyphRef {
    const void* data;   ///< borrowed：位图数据（覆盖率或彩色像素）
    int32_t     width;  ///< 像素宽
    int32_t     height; ///< 像素高
    int32_t     stride; ///< 每行字节数（>= width）
    int32_t     left;   ///< 相对于字形原点的左偏移（像素）
    int32_t     top;    ///< 相对于字形原点的上偏移（像素）
    uint32_t    generation;///< 缓存代次（逐出计数，用于判定引用是否已失效）
} XgGlyphRef;

/// 字形位图（栅格化输出）[STABLE]
/// 说明：`coverage` 为 **arena-scoped**
typedef struct XgGlyphBitmap {
    const uint8_t* coverage; ///< arena-scoped：8 位覆盖率（单通道）
    int32_t        width;    ///< 像素宽
    int32_t        height;   ///< 像素高
    int32_t        stride;   ///< 每行字节数
    int32_t        left;     ///< 相对字形原点的左偏移
    int32_t        top;      ///< 相对字形原点的上偏移
} XgGlyphBitmap;

/// 栅格化参数 [STABLE]
typedef struct XgGlyphRasterParams {
    int32_t structSize; ///< **必须** = sizeof(XgGlyphRasterParams)
    float   pixelSize;  ///< 像素尺寸（> 0）
    uint8_t aaMode;     ///< 抗锯齿模式（值域见 05 篇的 XgTextAAMode）
    uint8_t hinting;    ///< 非 0 = 启用 hinting
    uint8_t _pad[2];
} XgGlyphRasterParams;

/// 字形缓存统计 [STABLE]
typedef struct XgGlyphCacheStats {
    int64_t entryCount;     ///< 当前条目数
    int64_t liveBytes;      ///< 当前占用字节
    int64_t hits;           ///< 命中次数
    int64_t misses;         ///< 未命中次数
    int64_t evictions;      ///< 淘汰次数
    int64_t atlasRebuilds;  ///< 图集重建次数
    int64_t rasterFailures; ///< 栅格化失败次数
} XgGlyphCacheStats;

/// 字形缓存（不透明类型）
typedef struct XgGlyphCache XgGlyphCache;

/**
 * @brief 打开字形缓存。[STABLE]
 * @param[in]  kind     缓存形态（位图或图集）。
 * @param[in]  maxBytes 字节上限（0 = 用默认上限）。
 * @param[out] out      缓存对象（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       无法分配控制结构。
 * @note 打开时不预分配位图；容量按需增长，上限触发后按 LRU 淘汰。
 * @warning 缓存对象绑定创建线程；跨线程访问返回 `XG_WRONG_THREAD`。
 * @see XgGlyphCache_Close
 */
XgStatus XgGlyphCache_Open(XgGlyphCacheKind kind, uint32_t maxBytes, XgGlyphCache** out);

/**
 * @brief 关闭字形缓存并释放全部条目。[STABLE]
 * @param[in] cache 缓存对象；NULL 时无操作。
 * @note 关闭后此前取得的 `XgGlyphRef` 全部失效。
 * @see XgGlyphCache_Open
 */
void XgGlyphCache_Close(XgGlyphCache* cache);

/**
 * @brief 取字形位图（命中则直接返回）。[STABLE]
 * @param[in]  cache 缓存对象（不可空）。
 * @param[in]  key   缓存键（不可空；`pixelSize` 必须 > 0）。
 * @param[out] out   字形引用（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM cache/key/out 为空，或 key->pixelSize <= 0。
 * @retval XG_NOT_FOUND 该键尚未栅格化（调用方可转调 XgGlyph_Rasterize）。
 * @note 返回的 `data` 为 **borrowed**，缓存逐出后立即失效；需跨帧持有者应自行复制。
 * @see XgGlyph_Rasterize
 */
XgStatus XgGlyphCache_Get(XgGlyphCache* cache, const XgGlyphKey* key, XgGlyphRef* out);

/**
 * @brief 预热一批字形（低优先级，不阻塞当前帧）。[STABLE]
 * @param[in] cache    缓存对象（不可空）。
 * @param[in] base     基础键（提供字体、尺寸、抗锯齿等；不可空）。
 * @param[in] glyphIds 字形编号数组（不可空）。
 * @param[in] count    字形个数（> 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM cache/base/glyphIds 为空，或 count <= 0。
 * @note 预热是**建议**而非承诺：预算不足时只处理前缀，不报错。
 * @see XgGlyphCache_Get
 */
XgStatus XgGlyphCache_Prefetch(XgGlyphCache* cache, const XgGlyphKey* base,
                                const uint32_t* glyphIds, int32_t count);

/**
 * @brief 按字体定向失效（字体被替换/热更新时调用）。[STABLE]
 * @param[in] cache 缓存对象（不可空）。
 * @param[in] font  目标字体；`XG_HANDLE_NULL` 表示全部失效。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM cache 为空。
 * @note DPI 或抗锯齿模式变化时由内核**整表失效**（键含尺寸与 AA 模式）。
 * @see XgGlyphCache_Get
 */
XgStatus XgGlyphCache_Invalidate(XgGlyphCache* cache, XgFont font);

/**
 * @brief 取字形缓存统计。[STABLE]
 * @param[in]  cache 缓存对象（不可空）。
 * @param[out] out   统计输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM cache 或 out 为空。
 * @note 命中率的突然下降通常意味着键的成分设计有遗漏（06 篇 §9.2）。
 * @see XgGlyphCacheStats
 */
XgStatus XgGlyphCache_AskStats(XgGlyphCache* cache, XgGlyphCacheStats* out);

/**
 * @brief 栅格化单个字形。[STABLE]
 * @param[in]  font   字体句柄（不可空）。
 * @param[in]  glyphId 字形编号。
 * @param[in]  params 栅格化参数（不可空；`structSize` 必须正确）。
 * @param[out] out    位图输出（失败时不写）。
 * @param[in]  arena  位图数据的分配域（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM font/params/out/arena 为空，或 params->pixelSize <= 0。
 * @retval XG_RANGE        glyphId 超出该字体的字形范围。
 * @retval XG_TEXT_ENCODING 字形轮廓数据非法（字体损坏）。
 * @retval XG_OOM          Arena 配额不足。
 * @warning 输出位图为 **arena-scoped**，Arena 释放后即失效。
 * @see XgGlyphCache_Get
 */
XgStatus XgGlyph_Rasterize(XgFont font, uint32_t glyphId,
                            const XgGlyphRasterParams* params, XgGlyphBitmap* out,
                            XgArena* arena);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_TEXT_GLYPH_H */
