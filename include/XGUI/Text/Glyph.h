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
 *          Get/Prefetch/Invalidate/AskStats、XgGlyph_Rasterize、
 *          XG_TEXT_FLAG_COLOR_GLYPH、XgColorLayer、XgColorPaletteEntry、
 *          XgColorBitmap、XgGlyph_AskColorLayers/AskColorPalette/AskColorBitmap
 *  不变量: 缓存键的 pixelSize > 0；返回的位图宽度与高度为正且 stride >= width；
 *          命中返回的引用在缓存被逐出前有效；彩色资源的 `data` 借用字体字节
 *          （随字体句柄有效）
 *  线程:   thread-affine（缓存对象绑定创建线程；命中返回的位图为 borrowed，
 *          可在同线程内跨帧持有）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L3 文本与字体）
 *      2026-10-25  rev2  **纯追加**（W-COLOR 彩色字体 COLR/CBDT）：彩色字形
 *                      查询面——`XG_TEXT_FLAG_COLOR_GLYPH`（默认关闭的显式
 *                      开关）、`XgColorLayer` / `XgColorPaletteEntry` /
 *                      `XgColorBitmap` 三个结构体，以及
 *                      `XgGlyph_AskColorLayers` / `XgGlyph_AskColorPalette` /
 *                      `XgGlyph_AskColorBitmap` 三个导出（06 篇 §3.5：
 *                      "渲染层在着色阶段按 `XgGlyphColorSource` 取彩色资源
 *                      （glyph 模块提供查询接口）"）。
 *                      **不改任何既有签名 / 枚举值 / 结构体字段**。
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

/* ───────────────────────────────────────────────────────────────────────────
 * 彩色字形（渲染期能力；**默认关闭**）
 *
 * 说明：彩色**不影响排版**——排版输出仍是单色字形 ID 序列，彩色只是"把单色
 *       字形 run 翻译成彩色字形 run"（06 篇 §3.5）⇒ 本组接口只在**着色阶段**
 *       被调用。
 * ⚠ **默认关闭**：取彩色资源必须显式带上 `XG_TEXT_FLAG_COLOR_GLYPH`；未开启时
 *   内核**不交付**彩色资源（返回 `XG_UNSUPPORTED`，MILD 级 ⇒ 调用方应**跳过
 *   彩色路径**而不是重试），与 Direct2D 的
 *   `D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT` 同义。
 * ⚠ **本层不做图像解码**：位图以**原始字节**交付并附格式标签（`XgGlyphBitmapFormat`）
 *   ⇒ 解码（PNG / 原始 BGRA）属 L2 绘制层（12 篇 §2.3 的图像解码限额在那里）。
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_TEXT_FLAG_COLOR_GLYPH  0x00000001u  ///< 允许彩色字形（默认关闭）

/// 彩色字形的一个图层（COLR v0 + CPAL）[STABLE]
/// 说明：图层按**自底向上**的 z 序排列（COLR 规范：下标 0 是最底层）。
/// ⚠ **只覆盖 COLR v0**（图层 = 字形号 + 调色板下标）：v1 的 Paint 形态
///   （渐变 / 变换 / 合成 / 裁剪盒）**本波未实现** ⇒ 见 `XgGlyph_AskColorLayers`
///   的失败契约。
typedef struct XgColorLayer {
    uint32_t glyphId;      ///< 该层使用的字形号（单色轮廓，由 L2 取轮廓）
    uint16_t paletteIndex; ///< CPAL 调色板下标
    uint16_t _pad;         ///< 保留（必须为 0）
} XgColorLayer;

/// 调色板颜色项（CPAL；**BGRA** 字节序，与 OpenType 一致）[STABLE]
typedef struct XgColorPaletteEntry {
    uint8_t blue;   ///< 蓝
    uint8_t green;  ///< 绿
    uint8_t red;    ///< 红
    uint8_t alpha;  ///< 不透明度（0 = 全透明，255 = 不透明）
} XgColorPaletteEntry;

/// 彩色字形位图（CBDT / CBLC）[STABLE]
/// 说明：`data` 为 **borrowed**：指向字体文件字节 ⇒ 随字体句柄有效，
///       字体关闭后立即失效（禁止释放）。
typedef struct XgColorBitmap {
    const uint8_t* data;    ///< borrowed：位图数据（PNG / 原始 BGRA）
    int32_t        dataSize;///< 数据字节数
    int32_t        width;   ///< 像素宽
    int32_t        height;  ///< 像素高
    int32_t        left;    ///< 相对字形原点的左偏移（像素）
    int32_t        top;     ///< 相对字形原点的上偏移（像素）
    int32_t        advance; ///< 推进量（像素）
    uint32_t       format;  ///< XgGlyphBitmapFormat
    uint32_t       ppem;    ///< 命中 strike 的每 em 像素数
} XgColorBitmap;

/**
 * @brief 取彩色字形的图层（COLR v0 + CPAL；两段式）。[STABLE]
 * @param[in]  font     字体句柄。
 * @param[in]  glyphId  字形编号。
 * @param[in]  flags    渲染开关；**必须**含 `XG_TEXT_FLAG_COLOR_GLYPH`。
 * @param[out] out      图层数组（可为空 ⇒ 只问数量；失败时不写）。
 * @param[in]  max      数组容量（元素个数；>= 0）。
 * @param[out] outCount 实际层数（失败时不写；容量不足时写入需求数）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM outCount 为空，或 max < 0。
 * @retval XG_STALE_HANDLE 字体句柄悬空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @retval XG_RANGE        glyphId 超出该字体的字形范围（**调用方参数错**，非字体损坏）。
 * @retval XG_UNSUPPORTED  未开启彩色（`flags` 缺 `XG_TEXT_FLAG_COLOR_GLYPH`）。
 * @retval XG_OVERFLOW     容量不足（*outCount 写入需求数；out 内容不可依赖）。
 * @retval XG_TEXT_FONT_PARSE 彩色表结构非法（字节偏移经 `XgFont_AskErrorInfo` 取回）。
 * @retval XG_TEXT_FONT_LIMIT 彩色表记录数触限额（限额在分配之前检查）。
 * @note 该字形**没有**彩色图层时返回成功且 *outCount == 0（不是错误）。
 * @note 图层按**自底向上**的 z 序排列；颜色由 `paletteIndex` 指向
 *       `XgGlyph_AskColorPalette` 的调色板项。
 * @see XgGlyph_AskColorPalette
 */
XgStatus XgGlyph_AskColorLayers(XgFont font, uint32_t glyphId, uint32_t flags,
                                XgColorLayer* out, int32_t max, int32_t* outCount);

/**
 * @brief 取字体的调色板（CPAL；两段式）。[STABLE]
 * @param[in]  font     字体句柄。
 * @param[in]  flags    渲染开关；**必须**含 `XG_TEXT_FLAG_COLOR_GLYPH`。
 * @param[out] out      调色板项数组（可为空 ⇒ 只问数量；失败时不写）。
 * @param[in]  max      数组容量（元素个数；>= 0）。
 * @param[out] outCount 实际项数（失败时不写；容量不足时写入需求数）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM outCount 为空，或 max < 0。
 * @retval XG_STALE_HANDLE 字体句柄悬空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @retval XG_UNSUPPORTED  未开启彩色（`flags` 缺 `XG_TEXT_FLAG_COLOR_GLYPH`）。
 * @retval XG_OVERFLOW     容量不足（*outCount 写入需求数；out 内容不可依赖）。
 * @retval XG_TEXT_FONT_PARSE 调色板表结构非法。
 * @retval XG_TEXT_FONT_LIMIT 调色板记录数触限额（限额在分配之前检查）。
 * @note 该字体**没有**调色板时返回成功且 *outCount == 0（不是错误）。
 * @see XgGlyph_AskColorLayers
 */
XgStatus XgGlyph_AskColorPalette(XgFont font, uint32_t flags,
                                 XgColorPaletteEntry* out, int32_t max, int32_t* outCount);

/**
 * @brief 取彩色字形的位图（CBDT / CBLC）。[STABLE]
 * @param[in]  font      字体句柄。
 * @param[in]  glyphId   字形编号。
 * @param[in]  pixelSize 期望的像素尺寸（设备像素；> 0）⇒ 用于挑选 strike。
 * @param[in]  flags     渲染开关；**必须**含 `XG_TEXT_FLAG_COLOR_GLYPH`。
 * @param[out] out       位图输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空，或 pixelSize <= 0。
 * @retval XG_STALE_HANDLE 字体句柄悬空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @retval XG_RANGE        glyphId 超出该字体的字形范围（**调用方参数错**，非字体损坏）。
 * @retval XG_UNSUPPORTED  未开启彩色（`flags` 缺 `XG_TEXT_FLAG_COLOR_GLYPH`）。
 * @retval XG_NOT_FOUND    该字形在**任何** strike 里都没有位图。
 * @retval XG_TEXT_FONT_PARSE 位图表结构非法（字节偏移经 `XgFont_AskErrorInfo` 取回）。
 * @retval XG_TEXT_FONT_LIMIT 彩色表记录数触限额（限额在分配之前检查）。
 * @note strike 的挑选规则：**ppem 与 pixelSize 最接近**者（距离相同时取 ppem 较大者）。
 * @note `out->data` 为 **borrowed**（指向字体字节）：字体关闭后即失效，禁止释放。
 * @note 本层**不解码**位图：调用方按 `out->format` 交给 L2 绘制层解码。
 * @see XgGlyph_AskColorLayers
 */
XgStatus XgGlyph_AskColorBitmap(XgFont font, uint32_t glyphId, float pixelSize,
                                uint32_t flags, XgColorBitmap* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_TEXT_GLYPH_H */
