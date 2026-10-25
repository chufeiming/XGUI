/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Glyph.cpp
 *  模块:   text（L3 文本与字体） / glyph（字形度量、栅格化与字形缓存）
 *  职责:   字形位图缓存的打开/关闭/查询/预热/失效/统计与单字形栅格化
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **缓存键必须含全部影响位图的参数**：字体、字形、像素尺寸、抗锯齿模式、
 *      彩色来源、子像素相位、hinting 开关（06 篇 §9.2）。少任一项 ⇒ 同一键
 *      返回不同位图 ⇒ 屏幕上出现"某个字偶发发虚"。故键是完整的 `XgGlyphKey`，
 *      本层按**键的字典序**排序槽位 ⇒ 查找为二分（O(log n)），不是线性扫。
 *      **缓存条目是 borrowed 引用**：`XgGlyphRef::data` 指向缓存内部内存，
 *      逐出后立即失效（契约：命中返回的引用在缓存被逐出前有效）。淘汰用 LRU：
 *      每次命中刷新使用序；插入后超预算时淘汰最久未用者，直到装得下。
 *
 *      **本层负责 CPU 位图**：字形覆盖率位图由本层的字形缓存提供；**图集槽位
 *      分配属 L4**（`XgTextAtlas_*`），两者不得混为一谈（06 篇 Q7）。故
 *      `XG_GLYPH_CACHE_ATLAS` 形态在本层同样存 CPU 覆盖率位图，差别只在字节
 *      上限（64 MiB vs 32 MiB）；图集的 GPU 上传与槽位分配由 L4 负责。
 *      **覆盖范围（必须如实声明）**：
 *        · 本层字体格式是 XGBF1（自研位图字体，见 FontStore.h）⇒ 栅格化 =
 *          把**设计点阵**重采样到目标像素尺寸（缩小时面积平均、放大时双线性），
 *          **不做轮廓描边**（本层无 TrueType/CFF 曲线数据）。
 *        · 抗锯齿：源点阵是 0/255 覆盖率 ⇒ 缩小经面积平均得到灰度；
 *          `aaMode == 0`（无抗锯齿）时按 128 阈值二值化。LCD 子像素渲染
 *          （`aaMode == 2`）由 L4 依合成目标完成，本层只给灰度覆盖率。
 *        · hinting：把墨迹盒对齐到整数像素网格（基线不漂移）。
 *        · `colorSource` / `subpixelPhase` 参与**缓存键**（不同相位不得共用
 *          条目），但本层只产出灰度覆盖率 ⇒ 二者不改变位图内容。
 *      **彩色是渲染期能力**：缓存条目区分单色与彩色，但排版输出始终是单色
 *      字形序列；彩色只影响位图内容（06 篇 §3.3）。**取彩色资源**的三个查询
 *      （`XgGlyph_AskColorLayers` / `AskColorPalette` / `AskColorBitmap`）走
 *      **同一个闸门**：`XG_TEXT_FLAG_COLOR_GLYPH` 未置位 ⇒ `XG_UNSUPPORTED`
 *      （MILD ⇒ 调用方跳过彩色路径）⇒ "默认不渲染、需显式开启"是**可判的**
 *      行为，不是注释里的承诺。
 *
 *      **线程亲和**：缓存对象绑定创建线程；跨线程访问返回 `XG_WRONG_THREAD`。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、text/glyph、
 *          text/internal/fontstore、text/internal/fontsource
 *  导出:   XgGlyphCache_Open/Close/Get/Prefetch/Invalidate/AskStats、
 *          XgGlyph_Rasterize、XgGlyph_AskColorLayers/AskColorPalette/
 *          AskColorBitmap
 *  不变量: 缓存键的 pixelSize > 0；返回的位图宽度与高度为正且 stride >= width；
 *          命中返回的引用在缓存被逐出前有效；彩色位图的 `data` 借用字体字节
 *  线程:   thread-affine（缓存对象绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架落盘（L3 文本层真实实现批次）
 *      2026-10-21  rev2  真实实现（位图缓存 + LRU 淘汰 + 点阵重采样栅格化）
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-25  rev4  **彩色字体（COLR/CBDT）查询面**：新增
 *                      `XgGlyph_AskColorLayers` / `XgGlyph_AskColorPalette` /
 *                      `XgGlyph_AskColorBitmap` 三个导出（06 篇 §3.5 的
 *                      "glyph 模块提供查询接口"）；彩色**默认关闭**
 *                      （`XG_TEXT_FLAG_COLOR_GLYPH` 闸门 ⇒ `XG_UNSUPPORTED`）。
 *============================================================================*/
#include "XGUI/Text/Glyph.h"

#include <string.h>

#include <vector>

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

#include "Text/Internal/FontSource.h"
#include "Text/Internal/FontStore.h"

namespace xgui {
namespace text {

/// 缓存槽位（键 + 位图 + LRU 序）。
/// ⚠ 放在具名命名空间（非匿名）：`XgGlyphCache` 是外部链接的全局类型，
///   成员类型若用匿名命名空间会触发 -Wsubobject-linkage。
struct GlyphSlot {
    XgGlyphKey key;     ///< 缓存键
    uint8_t*  data;     ///< 覆盖率位图（owned；XgMem_Alloc）
    int32_t   width;    ///< 像素宽
    int32_t   height;   ///< 像素高
    int32_t   stride;   ///< 每行字节数
    int32_t   left;     ///< 左偏移
    int32_t   top;      ///< 上偏移
    uint32_t  bytes;    ///< 位图字节数（计入 liveBytes）
    uint64_t  lastUse;  ///< LRU 序（越大越新）
};

}  // namespace text
}  // namespace xgui

namespace {

/// 抗锯齿模式（与 05 篇的 `XgTextAAMode` 取值一致：NONE=0/GRAY=1/LCD=2）。
/// ⚠ **不 include L2 的公共头**：本层只按数值判定，避免跨层头依赖。
constexpr uint8_t kAaNone = 0u;

/// 槽位表的最大条目数（条目数上限 ⇒ 槽位数组的内存有硬上界）。
constexpr int32_t kMaxGlyphCacheSlots = 65536;

/// 槽位表的初始容量（按需翻倍）。
constexpr int32_t kInitialGlyphCacheSlots = 64;

/// 位图行字节对齐（4 字节 ⇒ 渲染侧可按 32 位读取覆盖率）。
constexpr int32_t kGlyphStrideAlign = 4;

/// 栅格化后的位图尺寸与偏移（内部模型）。
struct RasterDims {
    int32_t width;   ///< 像素宽
    int32_t height;  ///< 像素高
    int32_t stride;  ///< 每行字节数（>= width）
    int32_t left;    ///< 相对原点的左偏移
    int32_t top;     ///< 相对原点的上偏移
};

/// 缓存键的字典序比较（返回 -1 / 0 / 1）。
int32_t compareKeys(const XgGlyphKey& a, const XgGlyphKey& b) {
    if (a.font != b.font) {
        return (a.font < b.font) ? -1 : 1;
    }
    if (a.glyphId != b.glyphId) {
        return (a.glyphId < b.glyphId) ? -1 : 1;
    }
    if (a.pixelSize != b.pixelSize) {
        return (a.pixelSize < b.pixelSize) ? -1 : 1;
    }
    if (a.aaMode != b.aaMode) {
        return (a.aaMode < b.aaMode) ? -1 : 1;
    }
    if (a.colorSource != b.colorSource) {
        return (a.colorSource < b.colorSource) ? -1 : 1;
    }
    if (a.subpixelPhase != b.subpixelPhase) {
        return (a.subpixelPhase < b.subpixelPhase) ? -1 : 1;
    }
    if (a.hinting != b.hinting) {
        return (a.hinting < b.hinting) ? -1 : 1;
    }
    return 0;
}

/// 向负无穷取整（不用 <cmath>：避免 double 提升与 -Wdouble-promotion）。
int32_t floorToInt(float value) {
    const int32_t truncated = static_cast<int32_t>(value);
    return (static_cast<float>(truncated) > value) ? (truncated - 1) : truncated;
}

/// 钳紧浮点到区间。
float clampFloat(float value, float low, float high) {
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

/// 面积平均取样（缩小时用：把源矩形内的覆盖率求平均 ⇒ 细笔画不丢）。
uint8_t sampleAreaAverage(const uint8_t* src, int32_t srcW, int32_t srcH,
                           int32_t dstX, int32_t dstY, int32_t dstW, int32_t dstH) {
    const int32_t x0 = (dstX * srcW) / dstW;
    const int32_t x1 = ((dstX + 1) * srcW) / dstW;
    const int32_t y0 = (dstY * srcH) / dstH;
    const int32_t y1 = ((dstY + 1) * srcH) / dstH;
    const int32_t xEnd = (x1 > x0) ? x1 : (x0 + 1);
    const int32_t yEnd = (y1 > y0) ? y1 : (y0 + 1);
    int32_t sum = 0;
    int32_t count = 0;
    for (int32_t y = y0; y < yEnd && y < srcH; ++y) {
        for (int32_t x = x0; x < xEnd && x < srcW; ++x) {
            sum += src[y * srcW + x];
            ++count;
        }
    }
    if (count <= 0) {
        return 0u;
    }
    return static_cast<uint8_t>((sum + count / 2) / count);
}

/// 双线性取样（放大时用：避免点阵放大后的锯齿）。
uint8_t sampleBilinear(const uint8_t* src, int32_t srcW, int32_t srcH, float fx, float fy) {
    const float cx = clampFloat(fx, 0.0f, static_cast<float>(srcW - 1));
    const float cy = clampFloat(fy, 0.0f, static_cast<float>(srcH - 1));
    const int32_t x0 = static_cast<int32_t>(cx);
    const int32_t y0 = static_cast<int32_t>(cy);
    const int32_t x1 = (x0 + 1 < srcW) ? (x0 + 1) : x0;
    const int32_t y1 = (y0 + 1 < srcH) ? (y0 + 1) : y0;
    const float tx = cx - static_cast<float>(x0);
    const float ty = cy - static_cast<float>(y0);
    const float v00 = static_cast<float>(src[y0 * srcW + x0]);
    const float v10 = static_cast<float>(src[y0 * srcW + x1]);
    const float v01 = static_cast<float>(src[y1 * srcW + x0]);
    const float v11 = static_cast<float>(src[y1 * srcW + x1]);
    const float top = v00 + (v10 - v00) * tx;
    const float bottom = v01 + (v11 - v01) * tx;
    return static_cast<uint8_t>(top + (bottom - top) * ty + 0.5f);
}

/// 计算栅格化后的尺寸与偏移。
/// @return XG_OK 成功；XG_TEXT_ENCODING 该字形的点阵数据非法（字体损坏）。
XgStatus computeRasterDims(const xgui::text::FontFace* face,
                            const xgui::text::GlyphEntry* glyph, float pixelSize,
                            bool hinting, RasterDims* outDims) {
    if (face == nullptr || glyph == nullptr || outDims == nullptr) {
        return XG_BAD_PARAM;
    }
    if (glyph->designWidth == 0u || glyph->designHeight == 0u) {
        return XG_TEXT_ENCODING;  /* 字形轮廓数据非法（字体损坏） */
    }
    const float scale = pixelSize / static_cast<float>(face->unitsPerEm);
    int32_t width = static_cast<int32_t>(static_cast<float>(glyph->inkWidth) * scale + 0.5f);
    int32_t height = static_cast<int32_t>(static_cast<float>(glyph->inkHeight) * scale + 0.5f);
    if (width < 1) {
        width = 1;  /* 不变量：位图宽高为正 */
    }
    if (height < 1) {
        height = 1;
    }
    int32_t left = static_cast<int32_t>(static_cast<float>(glyph->left) * scale + 0.5f);
    int32_t top = static_cast<int32_t>(static_cast<float>(glyph->top) * scale + 0.5f);
    if (hinting) {
        /* hinting：墨迹盒对齐到整数像素网格（基线不漂移）。 */
        left = floorToInt(static_cast<float>(left));
        top = floorToInt(static_cast<float>(top));
    }
    int32_t stride = width;
    if (stride % kGlyphStrideAlign != 0) {
        stride += kGlyphStrideAlign - (stride % kGlyphStrideAlign);
    }
    outDims->width = width;
    outDims->height = height;
    outDims->stride = stride;
    outDims->left = left;
    outDims->top = top;
    return XG_OK;
}

/// 按尺寸把设计点阵重采样进目标缓冲区。
void fillRasterPixels(const xgui::text::FontFace* face, const xgui::text::GlyphEntry* glyph,
                      uint8_t aaMode, const RasterDims& dims, uint8_t* outPixels) {
    const int32_t srcW = static_cast<int32_t>(glyph->designWidth);
    const int32_t srcH = static_cast<int32_t>(glyph->designHeight);
    const uint8_t* src = face->bitmaps.data() + glyph->bitmapOffset;
    const bool magnify = (dims.width > srcW) && (dims.height > srcH);
    for (int32_t ty = 0; ty < dims.height; ++ty) {
        uint8_t* row = outPixels + static_cast<size_t>(ty) * static_cast<size_t>(dims.stride);
        for (int32_t tx = 0; tx < dims.width; ++tx) {
            uint8_t value = 0u;
            if (magnify) {
                const float fx = (static_cast<float>(tx) + 0.5f) * static_cast<float>(srcW) /
                                     static_cast<float>(dims.width) - 0.5f;
                const float fy = (static_cast<float>(ty) + 0.5f) * static_cast<float>(srcH) /
                                     static_cast<float>(dims.height) - 0.5f;
                value = sampleBilinear(src, srcW, srcH, fx, fy);
            } else {
                value = sampleAreaAverage(src, srcW, srcH, tx, ty, dims.width, dims.height);
            }
            row[tx] = static_cast<uint8_t>(
                (aaMode == kAaNone) ? ((value >= 128u) ? 255u : 0u) : value);
        }
        for (int32_t x = dims.width; x < dims.stride; ++x) {
            row[x] = 0u;  /* 行尾对齐填充清零 */
        }
    }
}

}  // namespace

/// 字形缓存对象（公共头以 `typedef struct XgGlyphCache XgGlyphCache` 声明了
/// 不透明类型 ⇒ 此处补全它；由 XgMem 分配，**owned** 所有权）。
/// ⚠ **全为 POD**：故可用 `XgMem_Alloc` + `memset` 起生命周期，无需 placement
///   new（内核的分配纪律：内存只走 XgMem/Arena 通道）。
struct XgGlyphCache {
    XgThreadId      owner;          ///< 亲和线程
    XgGlyphCacheKind kind;          ///< 缓存形态
    uint32_t        maxBytes;       ///< 字节上限
    int64_t         liveBytes;      ///< 当前占用字节
    int64_t         hits;           ///< 命中次数
    int64_t         misses;         ///< 未命中次数
    int64_t         evictions;      ///< 淘汰次数
    int64_t         atlasRebuilds;  ///< 图集重建次数（本层恒 0：GPU 上传属 L4）
    int64_t         rasterFailures; ///< 栅格化失败次数
    uint64_t        useCounter;     ///< LRU 计数
    xgui::text::GlyphSlot* slots;   ///< 槽位表（按键排序；owned）
    int32_t         slotCount;      ///< 槽位数
    int32_t         slotCapacity;   ///< 槽位容量
};

namespace {

/// 断言缓存的线程亲和。
XgStatus checkCacheAffinity(const XgGlyphCache* cache) {
    if (cache == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgThread_Current() != cache->owner) {
        return XG_WRONG_THREAD;
    }
    return XG_OK;
}

/// 在槽位表中二分查找键。
/// @param[out] outFound 命中与否。
/// @return 命中时的下标；未命中时为**插入位置**（保持键有序）。
int32_t findSlot(const XgGlyphCache* cache, const XgGlyphKey& key, bool* outFound) {
    int32_t lo = 0;
    int32_t hi = cache->slotCount;
    while (lo < hi) {
        const int32_t mid = lo + (hi - lo) / 2;
        const int32_t cmp = compareKeys(cache->slots[mid].key, key);
        if (cmp == 0) {
            *outFound = true;
            return mid;
        }
        if (cmp < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    *outFound = false;
    return lo;
}

/// 扩容槽位表（翻倍；容量有硬上限）。
XgStatus growSlots(XgGlyphCache* cache, int32_t needed) {
    if (cache->slotCount + needed > kMaxGlyphCacheSlots) {
        return XG_TEXT_TOO_LONG;
    }
    int32_t capacity = (cache->slotCapacity > 0) ? cache->slotCapacity
                                                  : kInitialGlyphCacheSlots;
    while (capacity < cache->slotCount + needed) {
        capacity *= 2;
        if (capacity > kMaxGlyphCacheSlots) {
            capacity = kMaxGlyphCacheSlots;
            break;
        }
    }
    if (capacity == cache->slotCapacity) {
        return XG_TEXT_TOO_LONG;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgMem_Realloc(cache->slots,
                                static_cast<size_t>(capacity) * sizeof(xgui::text::GlyphSlot),
                                &mem));
    cache->slots = static_cast<xgui::text::GlyphSlot*>(mem);
    cache->slotCapacity = capacity;
    return XG_OK;
}

/// 移除一个槽位（**不**释放位图：调用方负责）并保持键有序。
void removeSlotAt(XgGlyphCache* cache, int32_t index) {
    if (index < 0 || index >= cache->slotCount) {
        return;
    }
    cache->liveBytes -= static_cast<int64_t>(cache->slots[index].bytes);
    const int32_t tail = cache->slotCount - index - 1;
    if (tail > 0) {
        memmove(&cache->slots[index], &cache->slots[index + 1],
                static_cast<size_t>(tail) * sizeof(xgui::text::GlyphSlot));
    }
    --cache->slotCount;
}

/// 淘汰最久未用的槽位，直到能装下 needBytes 字节。
/// @return true 已腾出空间；false 腾不出（预算小于单条目）。
bool evictFor(XgGlyphCache* cache, int64_t needBytes) {
    while (cache->liveBytes + needBytes > static_cast<int64_t>(cache->maxBytes)) {
        if (cache->slotCount <= 0) {
            return false;
        }
        int32_t oldest = 0;
        for (int32_t i = 1; i < cache->slotCount; ++i) {
            if (cache->slots[i].lastUse < cache->slots[oldest].lastUse) {
                oldest = i;
            }
        }
        XgMem_Free(cache->slots[oldest].data);
        removeSlotAt(cache, oldest);
        ++cache->evictions;
    }
    return true;
}

/// 往缓存里放一个字形位图（键不存在则插入；存在则覆盖）。
/// @return XG_OK 成功；XG_OOM 内存不足；XG_TEXT_TOO_LONG 超出槽位/字节上限。
XgStatus putGlyph(XgGlyphCache* cache, const XgGlyphKey& key, uint8_t* data,
                   const RasterDims& dims, uint32_t bytes) {
    bool found = false;
    int32_t index = findSlot(cache, key, &found);
    if (found) {
        /* 覆盖：先摘掉旧条目（避免淘汰时索引失效）再按新尺寸腾空间。 */
        XgMem_Free(cache->slots[index].data);
        removeSlotAt(cache, index);
        found = false;
    }
    if (!evictFor(cache, static_cast<int64_t>(bytes))) {
        return XG_TEXT_TOO_LONG;  /* 单条目已超预算 ⇒ 装不下 */
    }
    index = findSlot(cache, key, &found);
    if (cache->slotCount >= cache->slotCapacity) {
        XG_PROPAGATE(growSlots(cache, 1));
        index = findSlot(cache, key, &found);
    }
    if (index < cache->slotCount) {
        memmove(&cache->slots[index + 1], &cache->slots[index],
                static_cast<size_t>(cache->slotCount - index) * sizeof(xgui::text::GlyphSlot));
    }
    xgui::text::GlyphSlot& slot = cache->slots[index];
    memset(&slot, 0, sizeof(slot));
    slot.key = key;
    slot.data = data;
    slot.width = dims.width;
    slot.height = dims.height;
    slot.stride = dims.stride;
    slot.left = dims.left;
    slot.top = dims.top;
    slot.bytes = bytes;
    slot.lastUse = ++cache->useCounter;
    ++cache->slotCount;
    cache->liveBytes += static_cast<int64_t>(bytes);
    return XG_OK;
}

/// 栅格化一个字形并放进缓存（键已存在则覆盖）。
/// @return XG_OK 成功；其余为失败原因（调用方据此计 rasterFailures）。
XgStatus rasterizeIntoCache(XgGlyphCache* cache, const XgGlyphKey& key) {
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(xgui::text::resolveFontFace(key.font, &face));
    if (key.glyphId >= face->glyphs.size()) {
        return XG_RANGE;
    }
    const xgui::text::GlyphEntry& glyph = face->glyphs[key.glyphId];
    RasterDims dims;
    XG_PROPAGATE(computeRasterDims(face, &glyph, key.pixelSize, key.hinting != 0u, &dims));
    const size_t bytes = static_cast<size_t>(dims.height) * static_cast<size_t>(dims.stride);
    void* mem = nullptr;
    XG_PROPAGATE(XgMem_Alloc(bytes, &mem));
    uint8_t* pixels = static_cast<uint8_t*>(mem);
    fillRasterPixels(face, &glyph, key.aaMode, dims, pixels);
    const XgStatus put = putGlyph(cache, key, pixels, dims, static_cast<uint32_t>(bytes));
    if (put != XG_OK) {
        XgMem_Free(pixels);
        return put;
    }
    return XG_OK;
}

}  // namespace

XgStatus XgGlyphCache_Open(XgGlyphCacheKind kind, uint32_t maxBytes, XgGlyphCache** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (kind != XG_GLYPH_CACHE_BITMAP && kind != XG_GLYPH_CACHE_ATLAS) {
        return XG_BAD_PARAM;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgMem_Alloc(sizeof(XgGlyphCache), &mem));
    XgGlyphCache* cache = static_cast<XgGlyphCache*>(mem);
    memset(cache, 0, sizeof(*cache));
    cache->owner = XgThread_Current();
    cache->kind = kind;
    cache->maxBytes = (maxBytes != 0u)
                          ? maxBytes
                          : (kind == XG_GLYPH_CACHE_ATLAS ? XG_GLYPH_ATLAS_MAX_BYTES
                                                         : XG_GLYPH_CACHE_MAX_BYTES);
    *out = cache;
    return XG_OK;
}

void XgGlyphCache_Close(XgGlyphCache* cache) {
    if (cache == nullptr) {
        return;
    }
    for (int32_t i = 0; i < cache->slotCount; ++i) {
        XgMem_Free(cache->slots[i].data);
    }
    XgMem_Free(cache->slots);
    XgMem_Free(cache);
}

XgStatus XgGlyphCache_Get(XgGlyphCache* cache, const XgGlyphKey* key, XgGlyphRef* out) {
    if (cache == nullptr || key == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (key->pixelSize <= 0.0f) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkCacheAffinity(cache));
    bool found = false;
    const int32_t index = findSlot(cache, *key, &found);
    if (!found) {
        ++cache->misses;
        return XG_NOT_FOUND;  /* 尚未栅格化（调用方可转调 XgGlyph_Rasterize） */
    }
    xgui::text::GlyphSlot& slot = cache->slots[index];
    slot.lastUse = ++cache->useCounter;
    ++cache->hits;
    out->data = slot.data;  /* borrowed：逐出后失效 */
    out->width = slot.width;
    out->height = slot.height;
    out->stride = slot.stride;
    out->left = slot.left;
    out->top = slot.top;
    /* 代次 = 缓存的累计淘汰次数（命中时的快照）：调用方与 AskStats 的
       evictions 比对即可判定"本引用是否可能已失效"。 */
    out->generation = static_cast<uint32_t>(cache->evictions);
    return XG_OK;
}

XgStatus XgGlyphCache_Prefetch(XgGlyphCache* cache, const XgGlyphKey* base,
                                const uint32_t* glyphIds, int32_t count) {
    if (cache == nullptr || base == nullptr || glyphIds == nullptr) {
        return XG_BAD_PARAM;
    }
    if (count <= 0 || base->pixelSize <= 0.0f) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkCacheAffinity(cache));
    for (int32_t i = 0; i < count; ++i) {
        XgGlyphKey key = *base;
        key.glyphId = glyphIds[i];
        bool found = false;
        findSlot(cache, key, &found);
        if (found) {
            continue;  /* 已缓存 */
        }
        const XgStatus st = rasterizeIntoCache(cache, key);
        if (st != XG_OK) {
            ++cache->rasterFailures;
            /* 预热是**建议**而非承诺：预算不足/字形非法时只处理前缀，不报错。 */
            break;
        }
    }
    return XG_OK;
}

XgStatus XgGlyphCache_Invalidate(XgGlyphCache* cache, XgFont font) {
    if (cache == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkCacheAffinity(cache));
    const bool all = XgHandle_IsNull(font);
    for (int32_t i = cache->slotCount - 1; i >= 0; --i) {
        if (!all && cache->slots[i].key.font != font) {
            continue;
        }
        XgMem_Free(cache->slots[i].data);
        removeSlotAt(cache, i);
    }
    return XG_OK;
}

XgStatus XgGlyphCache_AskStats(XgGlyphCache* cache, XgGlyphCacheStats* out) {
    if (cache == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkCacheAffinity(cache));
    out->entryCount = cache->slotCount;
    out->liveBytes = cache->liveBytes;
    out->hits = cache->hits;
    out->misses = cache->misses;
    out->evictions = cache->evictions;
    out->atlasRebuilds = cache->atlasRebuilds;  /* 本层恒 0：GPU 上传属 L4 */
    out->rasterFailures = cache->rasterFailures;
    return XG_OK;
}

XgStatus XgGlyph_Rasterize(XgFont font, uint32_t glyphId, const XgGlyphRasterParams* params,
                            XgGlyphBitmap* out, XgArena* arena) {
    if (params == nullptr || out == nullptr || arena == nullptr) {
        return XG_BAD_PARAM;
    }
    if (params->structSize != static_cast<int32_t>(sizeof(XgGlyphRasterParams))) {
        return XG_BAD_PARAM;
    }
    if (params->pixelSize <= 0.0f) {
        return XG_BAD_PARAM;
    }
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(xgui::text::resolveFontFace(font, &face));
    if (glyphId >= face->glyphs.size()) {
        return XG_RANGE;  /* 字形编号超出该字体的字形范围 */
    }
    const xgui::text::GlyphEntry& glyph = face->glyphs[glyphId];
    RasterDims dims;
    XG_PROPAGATE(computeRasterDims(face, &glyph, params->pixelSize, params->hinting != 0u,
                                   &dims));
    /* 限额检查前置于分配：位图字节数由尺寸算出，超过 Arena 配额即失败。 */
    const size_t bytes = static_cast<size_t>(dims.height) * static_cast<size_t>(dims.stride);
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(arena, bytes, &mem));
    uint8_t* pixels = static_cast<uint8_t*>(mem);
    fillRasterPixels(face, &glyph, params->aaMode, dims, pixels);
    out->coverage = pixels;  /* arena-scoped */
    out->width = dims.width;
    out->height = dims.height;
    out->stride = dims.stride;
    out->left = dims.left;
    out->top = dims.top;
    return XG_OK;
}

// ═════════════════════════════════════════════════════════════════════════════
//  彩色字形查询（06 篇 §3.5：渲染层在**着色阶段**按 XgGlyphColorSource 取彩色资源）
//
//  三条纪律：
//  ① **默认关闭**：未带 `XG_TEXT_FLAG_COLOR_GLYPH` ⇒ `XG_UNSUPPORTED`（MILD）
//     ⇒ 调用方跳过彩色路径，而不是重试。
//  ② **失败不写出参**（E0 档）：位图/图层/调色板在失败时**原样不动**。
//  ③ **两段式容量档**（E1 档）：容量不足 ⇒ `XG_OVERFLOW` ＋ *outCount 写需求数，
//     内容**不可依赖**（不写）。
// ═════════════════════════════════════════════════════════════════════════════

namespace {

/// 彩色表的失败 → **精确**公共状态码。
///
/// 说明：真失败优先于 MILD ⇒ 调用方先看到"表坏了"，而不是"能力没开"。
XgStatus colorStatusFor(const xgui::text::FontEngineError& err) {
    if (err.unsupported) {
        return XG_UNSUPPORTED;  /* COLR v1 等"能力缺失"（MILD） */
    }
    if (err.kind == XG_TEXT_ERROR_LIMIT_EXCEEDED) {
        return XG_TEXT_FONT_LIMIT;
    }
    return XG_TEXT_FONT_PARSE;
}

/// 解析字体句柄（两种字体实现统一入口）并做**彩色开关**闸门。
///
/// @param[in]  font     字体句柄。
/// @param[in]  flags    渲染开关。
/// @param[out] outInjected 注入的 TrueType 字体（可为 nullptr ⇒ 库内位图字体）。
/// @return XG_OK 成功；XG_STALE_HANDLE 悬空；XG_WRONG_THREAD 跨线程；
///         XG_UNSUPPORTED 未开启彩色。
XgStatus resolveColorFont(XgFont font, uint32_t flags,
                           xgui::text::InjectedFont** outInjected) {
    XG_PROPAGATE(xgui::text::resolveFontAny(font, outInjected, nullptr));
    if ((flags & XG_TEXT_FLAG_COLOR_GLYPH) == 0u) {
        return XG_UNSUPPORTED;  /* 彩色默认关闭（06 篇 §3.5） */
    }
    return XG_OK;
}

}  // namespace

XgStatus XgGlyph_AskColorLayers(XgFont font, uint32_t glyphId, uint32_t flags,
                                XgColorLayer* out, int32_t max, int32_t* outCount) {
    if (outCount == nullptr || max < 0) {
        return XG_BAD_PARAM;
    }
    if (max > 0 && out == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = nullptr;
    XG_PROPAGATE(resolveColorFont(font, flags, &injected));
    if (injected == nullptr) {
        /* 库内位图字体（XGBF1）不含 OpenType 表 ⇒ 没有彩色图层。 */
        *outCount = 0;
        return XG_OK;
    }
    std::vector<xgui::text::ColorLayer> layers;
    xgui::text::FontEngineError err;
    const XgStatus st = injected->face.colorLayersOf(glyphId, &layers, &err);
    if (st != XG_OK) {
        if (st == XG_RANGE) {
            /* ★ 调用方传了越界字形号 ⇒ 原样透传 `XG_RANGE`（**不是**字体损坏）。 */
            return XG_RANGE;
        }
        return colorStatusFor(err);  /* 失败不写出参：*outCount 保持原样 */
    }
    const int32_t count = static_cast<int32_t>(layers.size());
    if (max < count) {
        *outCount = count;  /* E1 档：只写需求数，内容不可依赖 */
        return XG_OVERFLOW;
    }
    for (int32_t i = 0; i < count; ++i) {
        out[i].glyphId = layers[static_cast<size_t>(i)].glyphId;
        out[i].paletteIndex = layers[static_cast<size_t>(i)].paletteIndex;
        out[i]._pad = 0;
    }
    *outCount = count;
    return XG_OK;
}

XgStatus XgGlyph_AskColorPalette(XgFont font, uint32_t flags,
                                 XgColorPaletteEntry* out, int32_t max, int32_t* outCount) {
    if (outCount == nullptr || max < 0) {
        return XG_BAD_PARAM;
    }
    if (max > 0 && out == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = nullptr;
    XG_PROPAGATE(resolveColorFont(font, flags, &injected));
    if (injected == nullptr) {
        *outCount = 0;  /* 库内位图字体没有调色板 */
        return XG_OK;
    }
    std::vector<xgui::text::PaletteColor> colors;
    xgui::text::FontEngineError err;
    const XgStatus st = injected->face.colorPaletteOf(&colors, &err);
    if (st != XG_OK) {
        return colorStatusFor(err);
    }
    const int32_t count = static_cast<int32_t>(colors.size());
    if (max < count) {
        *outCount = count;
        return XG_OVERFLOW;
    }
    for (int32_t i = 0; i < count; ++i) {
        out[i].blue = colors[static_cast<size_t>(i)].blue;
        out[i].green = colors[static_cast<size_t>(i)].green;
        out[i].red = colors[static_cast<size_t>(i)].red;
        out[i].alpha = colors[static_cast<size_t>(i)].alpha;
    }
    *outCount = count;
    return XG_OK;
}

XgStatus XgGlyph_AskColorBitmap(XgFont font, uint32_t glyphId, float pixelSize,
                                uint32_t flags, XgColorBitmap* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (pixelSize <= 0.0f) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = nullptr;
    XG_PROPAGATE(resolveColorFont(font, flags, &injected));
    if (injected == nullptr) {
        return XG_NOT_FOUND;  /* 库内位图字体没有彩色位图 */
    }
    xgui::text::ColorBitmap bitmap;
    xgui::text::FontEngineError err;
    const XgStatus st = injected->face.colorBitmapOf(
        glyphId, static_cast<uint32_t>(pixelSize + 0.5f), &bitmap, &err);
    if (st != XG_OK) {
        if (st == XG_RANGE) {
            /* ★ 调用方传了越界字形号 ⇒ 原样透传 `XG_RANGE`（**不是**字体损坏）。 */
            return XG_RANGE;
        }
        if (st == XG_NOT_FOUND) {
            return XG_NOT_FOUND;
        }
        return colorStatusFor(err);  /* 失败不写出参：*out 保持原样 */
    }
    out->data = bitmap.data;  /* borrowed：指向字体字节 */
    out->dataSize = static_cast<int32_t>(bitmap.dataSize);
    out->width = bitmap.width;
    out->height = bitmap.height;
    out->left = bitmap.bearingX;
    out->top = bitmap.bearingY;
    out->advance = bitmap.advance;
    out->format = static_cast<uint32_t>(bitmap.format);
    out->ppem = bitmap.ppem;
    return XG_OK;
}
