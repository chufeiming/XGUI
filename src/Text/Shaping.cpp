/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Shaping.cpp
 *  模块:   text（L3 文本与字体） / shaping（整形管线）
 *  职责:   文本整形（字符 → 字形 + 簇映射）、整形统计与字形→字符反查
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **整形只做"字符 → 字形"，不做段落**：入口是**一个同属性片段**。
 *      **簇值不可当字符下标用**：整形会改写簇值，故本层同时输出
 *      **字形 → 字符区间**的反查表（`XgGlyphRun::clusters`）。簇值一律以
 *      **片段内的字节偏移**给出（归一化会改字符数，但簇仍指向**原片段**）。
 *
 *      **整形缓存是两级**（`XgShapingStats` 的字段即按此定义）：
 *        · **计划**（plan）= 字体 + 脚本 + 方向 + 簇级别 + 特性集 + 语言 +
 *          拉伸系数 —— 整形参数解析结果（"这段文本用哪套规则整形"）。
 *        · **结果**（result）= 某个计划下**一段具体文本**的字形序列。
 *      查缓存先查计划（planHits），再查结果（resultHits）；未命中记
 *      missCount；超预算淘汰最久未用者（evictedCount）。
 *      **缓存是进程级共享状态**（公共头 `XgShaping_AskStats` 的契约是
 *      "进程级累计值"，而冻结面**没有整形器对象**可承载它）⇒ 本层以
 *      **函数内 static** 持有缓存表（与 `fontRegistry()` 同类例外），
 *      并用**自旋锁**保护表结构、用 `std::atomic` 承载计数（读取不加锁，
 *      与 Core 的计数口径一致）。
 *
 *      **覆盖范围（实现后如实声明）**：本层的字体格式无 OpenType 布局表
 *      ⇒ 连字与字偶调整来自字体自带的简化表（`liga`/`kern` 特性有效），
 *      其余 OpenType 特性（`mark`/`mkmk`/`curs` 等）**不生效**；
 *      标记定位（y 偏移）恒为 0；`language` 只参与缓存键，不改变规则。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、text/shaping、
 *          text/internal/fontstore、text/internal/unicode
 *  导出:   XgShaping_Shape、XgShaping_AskStats、XgShaping_AskClusterMap
 *  不变量: clusters 数组与字形一一对应；MONOTONE 级别下 clusters 非递减
 *  线程:   ctx-confined（整形缓存驻留在本层，由其亲和线程独占）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架落盘（L3 文本层真实实现批次）
 *      2026-10-21  rev2  真实实现（两级整形缓存 + 簇映射 + 连字/字偶）
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "XGUI/Text/Shaping.h"

#include <string.h>

#include <atomic>
#include <cstddef>
#include <vector>

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Mem.h"

#include "Text/Internal/FontStore.h"
#include "Text/Internal/Unicode.h"

namespace xgui {
namespace text {

/// 整形计划键（内部模型：整形参数的解析结果）。
struct ShapingPlanKey {
    XgHandle font;          ///< 字体句柄
    uint8_t  script;        ///< XgShapingScript
    uint8_t  direction;     ///< XgTextDirection
    uint8_t  clusterLevel;  ///< XgClusterLevel
    uint8_t  normalize;     ///< 非 0 = 先做 Unicode 归一化
    uint32_t stretchBits;   ///< 拉伸系数的位模式（比较用位模式 ⇒ 严格相等）
    uint32_t featureHash;   ///< 用户特性集的哈希
    uint32_t languageHash;  ///< 语言标签的哈希
};

/// 整形结果（内部模型：**拥有**数组副本 ⇒ 可跨 Arena 存活）。
struct ShapingResult {
    uint32_t textHash;      ///< 文本内容哈希
    int32_t  textBytes;     ///< 文本字节数
    float    advance;       ///< 总推进量
    float    ascent;        ///< 本 run 的 ascent
    float    descent;       ///< 本 run 的 descent
    uint64_t lastUse;       ///< LRU 序
    std::vector<uint32_t> glyphIds;
    std::vector<float>    xOffsets;
    std::vector<float>    yOffsets;
    std::vector<int32_t>  clusters;
};

/// 整形缓存条目（计划 + 结果）。
struct ShapingCacheEntry {
    ShapingPlanKey plan;
    ShapingResult  result;
};

}  // namespace text
}  // namespace xgui

namespace {

using xgui::text::ShapingCacheEntry;
using xgui::text::ShapingPlanKey;
using xgui::text::ShapingResult;

/// 整形缓存的条目上限。
constexpr size_t kMaxShapingEntries = 64u;

/// 整形缓存的字节上限（4 MiB）。
constexpr int64_t kMaxShapingBytes = 4 * 1024 * 1024;

/// 进程级计数（**std::atomic**：与 Core 的计数同一口径；读取不加锁）。
std::atomic<int64_t> gPlanCount{0};
std::atomic<int64_t> gResultCount{0};
std::atomic<int64_t> gPlanHits{0};
std::atomic<int64_t> gResultHits{0};
std::atomic<int64_t> gMissCount{0};
std::atomic<int64_t> gEvictedCount{0};
std::atomic<int64_t> gLiveBytes{0};

/// LRU 序计数器（每次访问/写入递增 ⇒ 越大越新）。
std::atomic<uint64_t> gUseCounter{0};

/// 缓存表的自旋锁（临界区只有几个指针操作 ⇒ 自旋优于阻塞）。
std::atomic_flag gCacheLock;

/// 自旋锁守卫。
class CacheGuard {
public:
    CacheGuard() {
        while (gCacheLock.test_and_set(std::memory_order_acquire)) {
            /* 自旋 */
        }
    }
    ~CacheGuard() { gCacheLock.clear(std::memory_order_release); }
    CacheGuard(const CacheGuard&) = delete;
    CacheGuard& operator=(const CacheGuard&) = delete;
};

/// 整形计划表（**函数内 static**：进程级共享状态，见文件头说明）。
std::vector<ShapingPlanKey>& shapingPlans() {
    static std::vector<ShapingPlanKey> plans;
    return plans;
}

/// 整形结果表（**函数内 static**：进程级共享状态，见文件头说明）。
std::vector<ShapingCacheEntry>& shapingResults() {
    static std::vector<ShapingCacheEntry> entries;
    return entries;
}

/// 计划键是否相等。
bool planEqual(const ShapingPlanKey& a, const ShapingPlanKey& b) {
    return a.font == b.font && a.script == b.script && a.direction == b.direction &&
           a.clusterLevel == b.clusterLevel && a.normalize == b.normalize &&
           a.stretchBits == b.stretchBits && a.featureHash == b.featureHash &&
           a.languageHash == b.languageHash;
}

/// 用户特性集的哈希。
uint32_t hashFeatures(const XgTextFeature* features, int32_t count) {
    uint32_t hash = 2166136261u;
    for (int32_t i = 0; i < count; ++i) {
        hash ^= features[i].tag;
        hash *= 16777619u;
        hash ^= static_cast<uint32_t>(features[i].value);
        hash *= 16777619u;
        hash ^= static_cast<uint32_t>(features[i].start);
        hash *= 16777619u;
        hash ^= static_cast<uint32_t>(features[i].end);
        hash *= 16777619u;
    }
    return hash;
}

/// 语言标签的哈希（空标签 ⇒ 0）。
uint32_t hashLanguage(const char* language) {
    if (language == nullptr) {
        return 0u;
    }
    return xgui::text::hashBytes(reinterpret_cast<const uint8_t*>(language),
                                 strlen(language));
}

/// 查/建整形计划（命中计数 planHits）。
void touchPlan(const ShapingPlanKey& key) {
    const CacheGuard guard;
    std::vector<ShapingPlanKey>& plans = shapingPlans();
    for (const ShapingPlanKey& plan : plans) {
        if (planEqual(plan, key)) {
            gPlanHits.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    plans.push_back(key);
    gPlanCount.store(static_cast<int64_t>(plans.size()), std::memory_order_relaxed);
}

/// 查整形结果（命中则拷出并计数 resultHits）。
bool takeCachedResult(const ShapingPlanKey& key, uint32_t textHash, int32_t textBytes,
                      ShapingResult* out) {
    const CacheGuard guard;
    std::vector<ShapingCacheEntry>& entries = shapingResults();
    for (ShapingCacheEntry& entry : entries) {
        if (entry.result.textHash != textHash || entry.result.textBytes != textBytes) {
            continue;
        }
        if (!planEqual(entry.plan, key)) {
            continue;
        }
        entry.result.lastUse = gUseCounter.fetch_add(1u, std::memory_order_relaxed);
        *out = entry.result;
        gResultHits.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

/// 存整形结果（超预算则淘汰最久未用者）。
void storeResult(const ShapingPlanKey& key, const ShapingResult& result) {
    const CacheGuard guard;
    std::vector<ShapingCacheEntry>& entries = shapingResults();
    int64_t live = gLiveBytes.load(std::memory_order_relaxed);
    const int64_t bytes = static_cast<int64_t>(result.glyphIds.size() * sizeof(uint32_t) +
                                                result.xOffsets.size() * sizeof(float) +
                                                result.yOffsets.size() * sizeof(float) +
                                                result.clusters.size() * sizeof(int32_t));
    /* 同键同文本 ⇒ 覆盖旧条目。 */
    for (ShapingCacheEntry& entry : entries) {
        if (entry.result.textHash == result.textHash &&
            entry.result.textBytes == result.textBytes && planEqual(entry.plan, key)) {
            live -= static_cast<int64_t>(entry.result.glyphIds.size() * sizeof(uint32_t) +
                                         entry.result.xOffsets.size() * sizeof(float) +
                                         entry.result.yOffsets.size() * sizeof(float) +
                                         entry.result.clusters.size() * sizeof(int32_t));
            entry.result = result;
            live += bytes;
            gLiveBytes.store(live, std::memory_order_relaxed);
            gResultCount.store(static_cast<int64_t>(entries.size()), std::memory_order_relaxed);
            return;
        }
    }
    while (!entries.empty() &&
           (entries.size() >= kMaxShapingEntries || live + bytes > kMaxShapingBytes)) {
        size_t oldest = 0;
        for (size_t i = 1; i < entries.size(); ++i) {
            if (entries[i].result.lastUse < entries[oldest].result.lastUse) {
                oldest = i;
            }
        }
        live -= static_cast<int64_t>(entries[oldest].result.glyphIds.size() * sizeof(uint32_t) +
                                     entries[oldest].result.xOffsets.size() * sizeof(float) +
                                     entries[oldest].result.yOffsets.size() * sizeof(float) +
                                     entries[oldest].result.clusters.size() * sizeof(int32_t));
        entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(oldest));
        gEvictedCount.fetch_add(1, std::memory_order_relaxed);
    }
    ShapingCacheEntry entry;
    entry.plan = key;
    entry.result = result;
    entry.result.lastUse = gUseCounter.fetch_add(1u, std::memory_order_relaxed);
    entries.push_back(entry);
    live += bytes;
    gLiveBytes.store(live, std::memory_order_relaxed);
    gResultCount.store(static_cast<int64_t>(entries.size()), std::memory_order_relaxed);
}

/// 整形簇（内部模型）：一个簇覆盖 1..2 个字符。
struct ShapeCluster {
    uint32_t codepoint;   ///< 簇的主码点
    int32_t  offset;      ///< 簇起始字节偏移（相对原片段）
    int32_t  end;         ///< 簇结束字节偏移
    uint32_t glyphId;     ///< 字形编号
    uint32_t secondCp;    ///< 连字的第二个字符码点（0 = 非连字）
    bool     isLigature;  ///< 是否为连字
};

/// 特性是否开启（用户特性里显式关闭 ⇒ 关闭；未提及 ⇒ 用默认）。
bool featureEnabled(const XgShapingParams* params, uint32_t tag, bool defaultOn) {
    for (int32_t i = 0; i < params->featureCount; ++i) {
        if (params->features[i].tag == tag) {
            return params->features[i].value != 0u;
        }
    }
    return defaultOn;
}

/// 把片段整形为字形序列。
/// @return XG_OK 成功；XG_TEXT_GLYPH_MISSING 字体不覆盖且无回退；
///         XG_TEXT_ENCODING 片段不是合法 UTF-8。
XgStatus shapeFragment(const xgui::text::FontFace* face, const char* text, int32_t bytes,
                       const XgShapingParams* params, ShapingResult* out) {
    /* ① 解码 */
    std::vector<xgui::text::DecodedChar> chars;
    chars.reserve(static_cast<size_t>(bytes));
    int32_t pos = 0;
    while (pos < bytes) {
        xgui::text::DecodedChar ch;
        if (!xgui::text::decodeUtf8(text, bytes, pos, &ch)) {
            return XG_TEXT_ENCODING;
        }
        chars.push_back(ch);
        pos += ch.length;
    }
    if (chars.empty()) {
        return XG_TEXT_ENCODING;
    }

    /* ② 归一化（NFC 子集）：合成后的字符仍占**原片段**的起始偏移 */
    if (params->normalize != 0u) {
        size_t i = 1;
        while (i < chars.size()) {
            if (xgui::text::isCombiningMark(chars[i].codepoint) &&
                !xgui::text::isCombiningMark(chars[i - 1u].codepoint)) {
                const uint32_t composed =
                    xgui::text::composeCanonical(chars[i - 1u].codepoint, chars[i].codepoint);
                if (composed != 0u) {
                    chars[i - 1u].codepoint = composed;
                    chars.erase(chars.begin() + static_cast<std::ptrdiff_t>(i));
                    continue;  /* 继续尝试与下一个标记合成 */
                }
            }
            ++i;
        }
    }

    /* ③ 分簇（字素簇子集：基字符 + 组合标记 + ZWJ 序列 + 变体选择符） */
    std::vector<ShapeCluster> clusters;
    clusters.reserve(chars.size());
    bool joinNext = false;
    for (const xgui::text::DecodedChar& ch : chars) {
        const bool isMark = xgui::text::isCombiningMark(ch.codepoint);
        const bool isZwj = (ch.codepoint == 0x200Du);
        const bool isVariant = (ch.codepoint >= 0xFE00u && ch.codepoint <= 0xFE0Fu);
        if (!clusters.empty() && (isMark || isZwj || isVariant || joinNext)) {
            clusters.back().end = ch.offset + ch.length;
            joinNext = isZwj;
            continue;
        }
        ShapeCluster cluster;
        cluster.codepoint = ch.codepoint;
        cluster.offset = ch.offset;
        cluster.end = ch.offset + ch.length;
        cluster.glyphId = 0u;
        cluster.secondCp = 0u;
        cluster.isLigature = false;
        clusters.push_back(cluster);
        joinNext = false;
    }

    /* ④ 取字形（先看两字符连字：连字**替换**基字形，与 OpenType 的 liga 语义一致） */
    const bool ligaOn = featureEnabled(params, XG_FEATURE_TAG_LIGA, true);
    for (size_t i = 0; i < clusters.size(); ++i) {
        ShapeCluster& cluster = clusters[i];
        if (ligaOn && i + 1u < clusters.size()) {
            const xgui::text::LigatureEntry* lig =
                xgui::text::findLigature(face, cluster.codepoint, clusters[i + 1u].codepoint);
            if (lig != nullptr) {
                /* ⚠ **必须把两个簇合并成一个**（不合并 ⇒ 簇数与字形数不等 ⇒
                 *   第二个簇的 glyphId 悬空 ⇒ 渲染出 .notdef）。 */
                cluster.glyphId = lig->glyphIndex;
                cluster.secondCp = clusters[i + 1u].codepoint;
                cluster.isLigature = true;
                cluster.end = clusters[i + 1u].end;
                clusters.erase(clusters.begin() + static_cast<std::ptrdiff_t>(i + 1u));
                continue;  /* 合并后的簇仍在 i 处 ⇒ 由循环自增推进 */
            }
        }
        const xgui::text::GlyphEntry* entry = xgui::text::findGlyph(face, cluster.codepoint);
        if (entry == nullptr) {
            return XG_TEXT_GLYPH_MISSING;  /* 字体不覆盖该字符且无连字可用 */
        }
        cluster.glyphId = entry->glyphIndex;
    }

    /* ⑤ 推进量与偏移（xOffsets[i] = 画第 i 个字形**之前**的笔位） */
    const bool kernOn = featureEnabled(params, XG_FEATURE_TAG_KERN, true);
    const float scale = (face->sizePx / static_cast<float>(face->unitsPerEm)) *
                        params->stretchScale;
    const size_t count = clusters.size();
    out->glyphIds.resize(count);
    out->xOffsets.resize(count);
    out->yOffsets.resize(count);
    out->clusters.resize(count);
    float pen = 0.0f;
    for (size_t i = 0; i < count; ++i) {
        const xgui::text::GlyphEntry* entry =
            xgui::text::glyphByIndex(face, clusters[i].glyphId);
        out->glyphIds[i] = clusters[i].glyphId;
        out->xOffsets[i] = pen;
        out->yOffsets[i] = 0.0f;  /* 本层无标记定位（OpenType mark 特性不生效） */
        out->clusters[i] = clusters[i].offset;
        if (entry != nullptr) {
            pen += static_cast<float>(entry->advance) * scale;
        }
        if (kernOn && i + 1u < count) {
            pen += static_cast<float>(
                       xgui::text::findKern(face, clusters[i].codepoint,
                                             clusters[i + 1u].codepoint)) * scale;
        }
    }
    out->advance = pen;

    /* ⑥ 垂直度量（行盒用） */
    XgFontMetrics metrics;
    xgui::text::metricsAt(face, face->sizePx, &metrics);
    out->ascent = metrics.ascent;
    out->descent = metrics.descent;
    return XG_OK;
}

}  // namespace

XgStatus XgShaping_Shape(XgFont font, const char* text, int32_t bytes,
                          const XgShapingParams* params, XgGlyphRun* out, XgArena* arena) {
    if (font == XG_HANDLE_NULL || text == nullptr || params == nullptr || out == nullptr ||
        arena == nullptr) {
        return XG_BAD_PARAM;
    }
    if (bytes <= 0) {
        return XG_BAD_PARAM;
    }
    if (params->structSize != static_cast<int32_t>(sizeof(XgShapingParams))) {
        return XG_BAD_PARAM;
    }
    if (params->featureCount < 0 || params->featureCount > XG_TEXT_MAX_FEATURES) {
        return XG_BAD_PARAM;
    }
    if (params->featureCount > 0 && params->features == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 限额检查**前置于分配**（防 DoS）。 */
    if (bytes > XG_TEXT_MAX_TEXT_BYTES) {
        return XG_TEXT_TOO_LONG;
    }
    XG_PROPAGATE(xgui::text::validateUtf8(text, bytes, nullptr));
    xgui::text::FontFace* face = nullptr;
    XG_PROPAGATE(xgui::text::resolveFontFace(font, &face));

    /* ── 缓存键（计划级） ────────────────────────────────────────────────── */
    ShapingPlanKey plan;
    plan.font = font;
    plan.script = params->script;
    plan.direction = params->direction;
    plan.clusterLevel = params->clusterLevel;
    plan.normalize = params->normalize;
    float stretch = params->stretchScale;
    if (stretch <= 0.0f) {
        stretch = 1.0f;  /* 非法拉伸系数按"不拉伸"处理 */
    }
    memcpy(&plan.stretchBits, &stretch, sizeof(plan.stretchBits));
    plan.featureHash = hashFeatures(params->features, params->featureCount);
    plan.languageHash = hashLanguage(params->language);
    touchPlan(plan);

    /* ── 查缓存 ───────────────────────────────────────────────────────────── */
    const uint32_t textHash = xgui::text::hashBytes(reinterpret_cast<const uint8_t*>(text),
                                                     static_cast<size_t>(bytes));
    ShapingResult result;
    if (!takeCachedResult(plan, textHash, bytes, &result)) {
        gMissCount.fetch_add(1, std::memory_order_relaxed);
        result.textHash = textHash;
        result.textBytes = bytes;
        XG_PROPAGATE(shapeFragment(face, text, bytes, params, &result));
        storeResult(plan, result);
    }

    /* ── 拷进调用方的 Arena（arena-scoped） ──────────────────────────────── */
    const int32_t count = static_cast<int32_t>(result.glyphIds.size());
    void* memIds = nullptr;
    void* memX = nullptr;
    void* memY = nullptr;
    void* memClusters = nullptr;
    XG_PROPAGATE(XgArena_Alloc(arena, static_cast<size_t>(count) * sizeof(uint32_t), &memIds));
    XG_PROPAGATE(XgArena_Alloc(arena, static_cast<size_t>(count) * sizeof(float), &memX));
    XG_PROPAGATE(XgArena_Alloc(arena, static_cast<size_t>(count) * sizeof(float), &memY));
    XG_PROPAGATE(XgArena_Alloc(arena, static_cast<size_t>(count) * sizeof(int32_t), &memClusters));
    if (count > 0) {
        memcpy(memIds, result.glyphIds.data(), static_cast<size_t>(count) * sizeof(uint32_t));
        memcpy(memX, result.xOffsets.data(), static_cast<size_t>(count) * sizeof(float));
        memcpy(memY, result.yOffsets.data(), static_cast<size_t>(count) * sizeof(float));
        memcpy(memClusters, result.clusters.data(), static_cast<size_t>(count) * sizeof(int32_t));
    }
    out->font = font;
    out->glyphCount = count;
    out->logicalBegin = 0;
    out->logicalEnd = bytes;
    out->advance = result.advance;
    out->ascent = result.ascent;
    out->descent = result.descent;
    out->glyphIds = static_cast<const uint32_t*>(memIds);
    out->xOffsets = static_cast<const float*>(memX);
    out->yOffsets = static_cast<const float*>(memY);
    out->clusters = static_cast<const int32_t*>(memClusters);
    return XG_OK;
}

XgStatus XgShaping_AskStats(XgShapingStats* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 进程级累计值；读取不加锁（近似值，与契约一致）。 */
    out->planCount = gPlanCount.load(std::memory_order_relaxed);
    out->resultCount = gResultCount.load(std::memory_order_relaxed);
    out->planHits = gPlanHits.load(std::memory_order_relaxed);
    out->resultHits = gResultHits.load(std::memory_order_relaxed);
    out->missCount = gMissCount.load(std::memory_order_relaxed);
    out->evictedCount = gEvictedCount.load(std::memory_order_relaxed);
    out->liveBytes = gLiveBytes.load(std::memory_order_relaxed);
    return XG_OK;
}

XgStatus XgShaping_AskClusterMap(const XgGlyphRun* run, int32_t glyphIndex,
                                  int32_t* outCharBegin, int32_t* outCharEnd) {
    if (run == nullptr || outCharBegin == nullptr || outCharEnd == nullptr) {
        return XG_BAD_PARAM;
    }
    if (glyphIndex < 0 || glyphIndex >= run->glyphCount) {
        return XG_RANGE;
    }
    if (run->clusters == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t begin = run->clusters[glyphIndex];
    /* 簇的终点 = 下一个**不同**簇的起点（簇内多字形共享同一簇）。 */
    int32_t end = run->logicalEnd;
    for (int32_t i = glyphIndex + 1; i < run->glyphCount; ++i) {
        if (run->clusters[i] != begin) {
            end = run->clusters[i];
            break;
        }
    }
    *outCharBegin = begin;
    *outCharEnd = end;
    return XG_OK;
}
