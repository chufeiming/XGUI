/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   MemDash.h
 *  模块:   tools（引擎配套工具） / memdash（内存看板）
 *  职责:   内存看板的核心逻辑：采样、JSON 序列化、口径自检（可判红）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **看板只报公共面的真数字**：采样只经 `XgMem_Stats` / `XgArena_AskUsage`
 *      两个公共导出 ⇒ 看板展示的就是宿主能拿到的同一组数（不另造一套口径，
 *      否则"看板与公共面打架"时没人知道该信谁）。
 *
 *      **输出是机器可解析的 JSON（每行一个对象）**：看板要被别的门禁/脚本消费
 *      ⇒ 必须是稳定的键名 + 稳定的数值类型；人读的部分靠键名自解释。
 *
 *      **自检判据必须能判红**：`checkLiveBytesDelta` 等判据拿的是**确切增量**
 *      （不是"大于 0"）⇒ 统计口径坏掉（释放不减、重分配只增不减）时必红。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/core/mem（公共头）
 *  导出:   namespace memdash { Sample, Check, takeSample, toJson, readIntField,
 *          checkLiveBytesDelta, checkArenaUsage, runSelfCheck }
 *  不变量: 采样不修改引擎状态（除自检模式的有意分配/释放）
 *  线程:   单线程（采样与自检皆单线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（W-B 组：内存看板可运行形态）
 *============================================================================*/
#ifndef XGUI_TOOLS_MEMDASH_MEMDASH_H
#define XGUI_TOOLS_MEMDASH_MEMDASH_H

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include "XGUI/Core/Mem.h"

namespace memdash {

/// 一次采样的读数（**全部来自公共面**）。
struct Sample {
    int64_t   tsMs = 0;        ///< 距进程启动的毫秒数（单调钟，不读墙钟）
    XgMemStats stats = {};     ///< `XgMem_Stats` 的原始快照
    bool      hasArena = false;///< 是否附带 Arena 用量
    size_t    arenaUsed = 0;   ///< `XgArena_AskUsage.used`
    size_t    arenaPeak = 0;   ///< `XgArena_AskUsage.peak`
};

/// 一条自检判据的结论。
struct Check {
    bool        ok = false;
    std::string name;
    std::string detail;
};

/// 距进程启动的毫秒数（单调钟 ⇒ 不受墙钟跳变影响）。
inline int64_t nowMs() {
    const auto since = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(since).count());
}

/// 取一次采样（arena 可空 ⇒ 不带 Arena 字段）。
inline Sample takeSample(const XgArena* arena) {
    Sample s;
    s.tsMs = nowMs();
    XgMem_Stats(&s.stats);
    if (arena != nullptr) {
        s.hasArena = true;
        XgArena_AskUsage(arena, &s.arenaUsed, &s.arenaPeak);
    }
    return s;
}

/// 采样 → 单行 JSON 对象（键名稳定；arena 字段仅在附带 Arena 时出现）。
inline std::string toJson(const Sample& s) {
    std::string out = "{";
    out += "\"ts_ms\":";
    out += std::to_string(s.tsMs);
    out += ",\"alloc_count\":";
    out += std::to_string(s.stats.allocCount);
    out += ",\"free_count\":";
    out += std::to_string(s.stats.freeCount);
    out += ",\"live_bytes\":";
    out += std::to_string(s.stats.liveBytes);
    out += ",\"peak_bytes\":";
    out += std::to_string(s.stats.peakBytes);
    out += ",\"arena_count\":";
    out += std::to_string(s.stats.arenaCount);
    out += ",\"arena_live_bytes\":";
    out += std::to_string(s.stats.arenaLiveBytes);
    out += ",\"over_limit_count\":";
    out += std::to_string(s.stats.overLimitCount);
    if (s.hasArena) {
        out += ",\"arena_used\":";
        out += std::to_string(static_cast<int64_t>(s.arenaUsed));
        out += ",\"arena_peak\":";
        out += std::to_string(static_cast<int64_t>(s.arenaPeak));
    }
    out += "}";
    return out;
}

/// 从 JSON 文本里取一个整数字段（最小实现：找 `"key":` 后的十进制整数）。
///
/// @param[in]  json JSON 文本。
/// @param[in]  key  键名（不含引号）。
/// @param[out] out  取到的值（失败时不写）。
/// @return true 表示取到了。
/// @note 只支持**无小数点**的整数字段（本看板的字段全是整型）⇒ 不引入 JSON 库。
inline bool readIntField(const std::string& json, const char* key, int64_t* out) {
    if (key == nullptr) {
        return false;
    }
    const std::string needle = std::string("\"") + key + "\":";
    const size_t at = json.find(needle);
    if (at == std::string::npos) {
        return false;
    }
    size_t i = at + needle.size();
    bool negative = false;
    if (i < json.size() && json[i] == '-') {
        negative = true;
        ++i;
    }
    if (i >= json.size() || json[i] < '0' || json[i] > '9') {
        return false;
    }
    int64_t value = 0;
    while (i < json.size() && json[i] >= '0' && json[i] <= '9') {
        value = value * 10 + static_cast<int64_t>(json[i] - '0');
        ++i;
    }
    if (out != nullptr) {
        *out = negative ? -value : value;
    }
    return true;
}

/// 判据：`liveBytes` 的增量必须**恰好**等于期望值（口径坏掉即红）。
inline Check checkLiveBytesDelta(const XgMemStats& before, const XgMemStats& after,
                                  int64_t expected, const char* name) {
    Check c;
    c.name = (name != nullptr) ? name : "live_bytes_delta";
    const int64_t delta = after.liveBytes - before.liveBytes;
    c.ok = (delta == expected);
    c.detail = "delta=" + std::to_string(delta) + " expected=" + std::to_string(expected);
    return c;
}

/// 判据：Arena 的 `used` / `peak` 必须自洽（peak 是 used 的历史峰值 ⇒ peak >= used）。
inline Check checkArenaUsage(size_t used, size_t peak, size_t expectedUsed,
                             const char* name) {
    Check c;
    c.name = (name != nullptr) ? name : "arena_usage";
    const bool usedOk = (used == expectedUsed);
    const bool peakOk = (peak >= used);
    c.ok = usedOk && peakOk;
    c.detail = "used=" + std::to_string(static_cast<int64_t>(used)) +
               " expectedUsed=" + std::to_string(static_cast<int64_t>(expectedUsed)) +
               " peak=" + std::to_string(static_cast<int64_t>(peak));
    return c;
}

/// 判据：某个累计计数在两次快照之间必须**恰好**增加指定条数。
inline Check checkCounterDelta(int64_t beforeValue, int64_t afterValue, int64_t expected,
                               const char* name) {
    Check c;
    c.name = (name != nullptr) ? name : "counter_delta";
    const int64_t delta = afterValue - beforeValue;
    c.ok = (delta == expected);
    c.detail = "delta=" + std::to_string(delta) + " expected=" + std::to_string(expected) +
               " (" + std::to_string(beforeValue) + " → " + std::to_string(afterValue) + ")";
    return c;
}

/// 端到端自检：做一次"已知规模的分配→重分配→释放"与一次 Arena 用量检查。
///
/// @param[out] out 每条判据的结论（可空）。
/// @return 失败条数（0 = 全绿）。
/// @note 这就是看板的"**能判红**"能力：统计口径坏掉（释放不减、重分配只增
///       不减、Arena 用量跨块漏报）时，本函数必返回非 0 ⇒ 门禁可据此判红。
inline int runSelfCheck(std::vector<Check>* out) {
    std::vector<Check> checks;

    XgMemStats before = {};
    XgMem_Stats(&before);

    void* p = nullptr;
    const XgStatus allocStatus = XgMem_Alloc(4096, &p);
    XgMemStats afterAlloc = {};
    XgMem_Stats(&afterAlloc);
    Check c1;
    c1.name = "alloc_status";
    c1.ok = (allocStatus == XG_OK) && (p != nullptr);
    c1.detail = "status=" + std::to_string(static_cast<int64_t>(allocStatus));
    checks.push_back(c1);
    checks.push_back(checkLiveBytesDelta(before, afterAlloc, 4096, "alloc_live_bytes"));
    checks.push_back(checkCounterDelta(before.allocCount, afterAlloc.allocCount, 1, "alloc_count"));

    void* q = nullptr;
    const XgStatus reallocStatus = XgMem_Realloc(p, 8192, &q);
    XgMemStats afterRealloc = {};
    XgMem_Stats(&afterRealloc);
    Check c2;
    c2.name = "realloc_status";
    c2.ok = (reallocStatus == XG_OK) && (q != nullptr);
    c2.detail = "status=" + std::to_string(static_cast<int64_t>(reallocStatus));
    checks.push_back(c2);
    /* 差额 +4096（不是 +8192，也不是 +0） */
    checks.push_back(checkLiveBytesDelta(afterAlloc, afterRealloc, 4096, "realloc_live_bytes"));
    checks.push_back(checkCounterDelta(afterAlloc.allocCount, afterRealloc.allocCount, 1,
                                       "realloc_alloc_count"));
    checks.push_back(checkCounterDelta(afterAlloc.freeCount, afterRealloc.freeCount, 0,
                                       "realloc_free_count"));

    XgMem_Free(q);
    XgMemStats afterFree = {};
    XgMem_Stats(&afterFree);
    /* 释放的是 8192 字节的块 ⇒ 增量 -8192（不是 -4096） */
    checks.push_back(checkLiveBytesDelta(afterRealloc, afterFree, -8192, "free_live_bytes"));

    /* Arena：用量必须按"已交出字节"计，且峰值是它的历史峰值。 */
    XgArena* arena = nullptr;
    const XgStatus arenaStatus = XgArena_Create(0, &arena);
    Check c3;
    c3.name = "arena_create_status";
    c3.ok = (arenaStatus == XG_OK) && (arena != nullptr);
    c3.detail = "status=" + std::to_string(static_cast<int64_t>(arenaStatus));
    checks.push_back(c3);
    if (arena != nullptr) {
        void* ap = nullptr;
        const XgStatus arenaAlloc = XgArena_Alloc(arena, 1000, &ap);
        Check c4;
        c4.name = "arena_alloc_status";
        c4.ok = (arenaAlloc == XG_OK) && (ap != nullptr);
        c4.detail = "status=" + std::to_string(static_cast<int64_t>(arenaAlloc));
        checks.push_back(c4);
        size_t used = 0;
        size_t peak = 0;
        XgArena_AskUsage(arena, &used, &peak);
        /* 1000 字节按 8 对齐 ⇒ 1000（1000 = 125×8 ✔） */
        checks.push_back(checkArenaUsage(used, peak, 1000u, "arena_used"));
        XgMemStats arenaStats = {};
        XgMem_Stats(&arenaStats);
        Check c5;
        c5.name = "arena_live_bytes";
        /* Arena 的真实占用（含块头与控制块）必须大于首块数据区 64 KiB */
        c5.ok = arenaStats.arenaLiveBytes > 64 * 1024;
        c5.detail = "arenaLiveBytes=" + std::to_string(arenaStats.arenaLiveBytes);
        checks.push_back(c5);
        XgArena_Destroy(arena);
        XgMemStats afterDestroy = {};
        XgMem_Stats(&afterDestroy);
        checks.push_back(checkCounterDelta(arenaStats.arenaCount, afterDestroy.arenaCount, -1,
                                           "arena_count"));
    }

    int failures = 0;
    for (const Check& c : checks) {
        if (!c.ok) {
            failures += 1;
        }
    }
    if (out != nullptr) {
        *out = checks;
    }
    return failures;
}

} // namespace memdash

#endif /* XGUI_TOOLS_MEMDASH_MEMDASH_H */
