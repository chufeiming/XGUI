/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzStyle.cpp
 *  模块:   tests（模糊测试） / targets（样式表解析器靶子）
 *  职责:   样式表解析器的模糊靶子：种子·变异·不变量判定·合成对照
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **种子**：合法 QSS 文本（`Seeds/style/ 下的 .qss`）。合法种子 ⇒ 变异后
 *      既有"仍合法"也有"变非法"的样本 ⇒ 两条路径都被覆盖。
 *
 *      **变异**：字节级（比特翻转 / 改字节 / 插入 / 删除 / 片段重复）＋
 *      **十进制数字 +1**（结构化变异：把 `#ff0000` 改成 `#ff0001`、把
 *      `12px` 改成 `13px` ⇒ 结构不变但**语义变了** ⇒ 编译产物的属性值
 *      会变 ⇒ "语义变化真的发生"这条自检有真实抓手）。
 *      **不变量（可观测）**：
 *        S1 引擎返回的状态码必须在公共面登记过（不许冒出契约外的码）；
 *        S2 解析成功 ⇒ 必有非空样式表句柄（"真成功"不许是空壳）；
 *        S3 解析成功 ⇒ Arena 用量必须增长（不许"成功但不落产物"）；
 *        S4 解析失败 ⇒ 样式表句柄必须为空（**拒绝而非截断**，12 篇 §3）；
 *        S5 解析失败 ⇒ Arena 用量必须**零增长**（**拒绝发生在分配之前**，
 *           12 篇 §2.2；这是"不超限"的可观测形式）；
 *        S6 编译产物：条目数不超过**真正能进属性表的属性数**
 *           （`XG_STYLE_PROP_COUNT - 1` = 19；`XG_STYLE_PROP_NONE` 是零值哨兵、
 *           不是属性），且 prop 严格升序。
 *      **深度限额（不成环 / 深度受限）**：选择器段数超过 64 必须被
 *      `XG_RANGE` 拒绝（实测：64 段通过、65 段被拒）⇒ 自检里做成
 *      "同形正负例"（64 段接受 / 65 段拒绝）。
 *
 *      **负例（合成对照）**：判定函数对"伪造的违规观测"必须报红，且对
 *      "合法观测"必须不报红 ⇒ 证明判据有判别力（不是恒真断言）。
 *------------------------------------------------------------------------------
 *  依赖:   Targets/FuzzTarget.h、xgui（公共头）
 *  导出:   StyleTarget()
 *  不变量: 见上（S1–S6）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *      2026-10-22  rev2  条目数上界改用**公共属性总数**（原先 32 > 20 ⇒
 *                      `TABLE_COUNT_OUT_OF_RANGE` 是永远不触发的死分支）。
 *      2026-10-24  rev3  加**回归语料钉子**（对抗语料 ＋ **具体期望码**）：
 *                      抽出 `styleObserve`（观测与判定分离 ⇒ 钉子与常规变异跑
 *                      **同一条路径**）＋ `styleCorpusCheck`（逐条核对期望码
 *                      ＋ 落盘一致性）。
 *============================================================================*/
#include "Targets/FuzzTarget.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "XGUI/Core/Mem.h"
#include "XGUI/Widget/Style.h"

#include "Common/FuzzCorpus.h"

namespace fuzz {
namespace {

/// 公共属性总数（`include/XGUI/Widget/Style.h` 的 `XG_STYLE_PROP_COUNT = 20`）。
/// ⚠ **上界用"真正能进属性表的属性数" = COUNT - 1**（`XG_STYLE_PROP_NONE = 0`
///   是零值哨兵、不是属性）——这与引擎自己的口径一致（`XgStyleTable_Get` 的
///   容量闸门：`count > XG_STYLE_PROP_COUNT - 1` 即拒收）。
///   ⇒ 用 20/32 这类"更大的数"当上界 ⇒ `TABLE_COUNT_OUT_OF_RANGE` **永不触发**
///   （空判据）；用 19 ⇒ 该分支才真正有意义。
constexpr int32_t kStylePropCount = 20;
constexpr int32_t kMaxStyleEntries = kStylePropCount - 1;

/// 样式表靶子的观测（引擎读回的事实）。
struct StyleObservation {
    XgStatus status = XG_OK;                        ///< 引擎返回码
    bool     sheetIsNull = true;                    ///< 产出的句柄是否为空
    size_t   arenaUsedBefore = 0u;                  ///< 解析前 Arena 用量
    size_t   arenaUsedAfter = 0u;                   ///< 解析后 Arena 用量
    int32_t  entryCount = 0;                        ///< 编译产物条目数
    int32_t  entryProps[kMaxStyleEntries] = {0};    ///< 编译产物的 prop 序列
    uint64_t entryHash = 0u;                        ///< 编译产物**逐字段**指纹（含值）
};

/// 填违规记录。
void report(Violation* v, const char* code, const char* note, int64_t detail) {
    if (v == nullptr) {
        return;
    }
    v->hit = true;
    (void)std::snprintf(v->code, sizeof(v->code), "%s", code);
    (void)std::snprintf(v->note, sizeof(v->note), "%s", note);
    v->detail = detail;
}

/// 判定：样式表解析的不变量（**纯函数** ⇒ 可被伪造观测证伪）。
bool styleCheck(const StyleObservation& o, Violation* v) {
    if (!IsKnownStatus(o.status)) {
        report(v, "STYLE_UNKNOWN_STATUS", "引擎返回了公共面未登记的状态码",
               static_cast<int64_t>(o.status));
        return false;
    }
    if (o.status == XG_OK) {
        if (o.sheetIsNull) {
            report(v, "STYLE_NO_SHEET_ON_OK", "解析成功却没有产出样式表句柄", 0);
            return false;
        }
        if (o.arenaUsedAfter <= o.arenaUsedBefore) {
            report(v, "STYLE_NO_ALLOCATION_ON_OK", "解析成功但 Arena 用量零增长（空壳成功）",
                   static_cast<int64_t>(o.arenaUsedAfter));
            return false;
        }
        /* S6：条目数有界 + prop 严格升序（无重复）。 */
        if (o.entryCount < 0 || o.entryCount > kMaxStyleEntries) {
            report(v, "STYLE_TABLE_COUNT_OUT_OF_RANGE", "编译产物条目数越界（属性表异常）",
                   static_cast<int64_t>(o.entryCount));
            return false;
        }
        for (int32_t i = 1; i < o.entryCount; ++i) {
            if (o.entryProps[i] <= o.entryProps[i - 1]) {
                report(v, "STYLE_TABLE_NOT_SORTED", "编译产物的 prop 未严格升序（有重复属性）",
                       static_cast<int64_t>(o.entryProps[i]));
                return false;
            }
        }
        return true;
    }
    /* 失败路径：拒绝而非截断（不留半成品、不消耗配额）。 */
    if (!o.sheetIsNull) {
        report(v, "STYLE_PARTIAL_SHEET", "解析失败却写出了非空句柄（半成品）", 0);
        return false;
    }
    if (o.arenaUsedAfter != o.arenaUsedBefore) {
        report(v, "STYLE_ARENA_GROWTH_ON_FAIL", "解析失败仍消耗了 Arena 配额（未在分配前拒绝）",
               static_cast<int64_t>(o.arenaUsedAfter - o.arenaUsedBefore));
        return false;
    }
    return true;
}

/// 读回观测（**纯观测**：跑一次引擎、读回事实；判定在别处）。
///
/// @param[in]  ctx  共享夹具（样式编译目标）。
/// @param[in]  data 样式表字节。
/// @param[in]  size 字节数。
/// @param[out] out  观测。
/// @return false 表示 Arena 创建失败（观测不可得）。
/// @note ⚠ **语料钉子与常规变异跑共用这一条路径** ⇒ 钉子验的就是真实行为，
///       不是"另一套模拟"。
bool styleObserve(FuzzContext* ctx, const uint8_t* data, size_t size, StyleObservation* out) {
    StyleObservation obs;
    XgArena* arena = nullptr;
    if (XgArena_Create(0, &arena) != XG_OK) {
        return false;
    }
    size_t usedBefore = 0u;
    size_t peakBefore = 0u;
    XgArena_AskUsage(arena, &usedBefore, &peakBefore);

    XgStyleSheet sheet = XG_HANDLE_NULL;
    XgStatus status = XG_OK;
    if (size > static_cast<size_t>(INT32_MAX)) {
        /* bytes 是 int32 ⇒ 超长输入按契约返回 BAD_PARAM（不送进引擎）。 */
        status = XG_BAD_PARAM;
    } else {
        status = XgStyleSheet_Parse(arena, reinterpret_cast<const char*>(data),
                                    static_cast<int32_t>(size), &sheet);
    }

    obs.status = status;
    obs.sheetIsNull = XgHandle_IsNull(sheet);
    obs.arenaUsedBefore = usedBefore;
    obs.arenaUsedAfter = usedBefore;
    obs.entryCount = 0;

    if (status == XG_OK && ctx != nullptr && !XgHandle_IsNull(ctx->widget)) {
        XgStyleTable table;
        table.structSize = 0;
        table.count = 0;
        table.entries = nullptr;
        if (XgStyleSheet_Compile(sheet, ctx->widget, &table) == XG_OK) {
            obs.entryCount = table.count;
            if (table.count > 0 && table.count <= kMaxStyleEntries && table.entries != nullptr) {
                for (int32_t i = 0; i < table.count; ++i) {
                    obs.entryProps[i] = static_cast<int32_t>(table.entries[i].prop);
                }
                /* 指纹含**值**（不只 prop）⇒ "改了一个颜色值"也算语义变化。 */
                obs.entryHash = Hash64(table.entries,
                                       sizeof(XgStyleEntry) * static_cast<size_t>(table.count),
                                       0x454E5452ull);
            }
        }
    }

    size_t usedAfter = 0u;
    size_t peakAfter = 0u;
    XgArena_AskUsage(arena, &usedAfter, &peakAfter);
    obs.arenaUsedAfter = usedAfter;
    XgArena_Destroy(arena);
    *out = obs;
    return true;
}

/// 执行一个样式表样本。
void styleRun(FuzzContext* ctx, const uint8_t* data, size_t size, CaseStats* st, Violation* v,
              uint64_t* fingerprint) {
    StyleObservation obs;
    if (!styleObserve(ctx, data, size, &obs)) {
        report(v, "STYLE_ARENA_CREATE_FAILED", "无法创建 Arena", 0);
        st->violations += 1;
        return;
    }

    /* 语义指纹：状态 + 产物规模 + 产物内容（属性序列与**值**）。 */
    uint64_t fp = Hash64(&obs.status, sizeof(obs.status), 0x5354594Cull);
    fp = Hash64(&obs.entryCount, sizeof(obs.entryCount), fp);
    fp = Hash64(obs.entryProps, sizeof(obs.entryProps), fp);
    fp = Hash64(&obs.entryHash, sizeof(obs.entryHash), fp);
    if (fingerprint != nullptr) {
        *fingerprint = fp;
    }

    st->cases += 1;
    if (obs.status == XG_OK) {
        st->engineOk += 1;
    } else {
        st->engineFail += 1;
    }
    if (!IsKnownStatus(obs.status)) {
        st->unexpectedStatus += 1;
    }
    if (!styleCheck(obs, v)) {
        st->violations += 1;
        if (v != nullptr) {
            char hex[64];
            FormatHex(data, size, 16u, hex, sizeof(hex));
            char extra[128];
            (void)std::snprintf(extra, sizeof(extra), " 字节=%s", hex);
            const size_t used = std::strlen(v->note);
            if (used + std::strlen(extra) + 1u < sizeof(v->note)) {
                (void)std::snprintf(v->note + used, sizeof(v->note) - used, "%s", extra);
            }
        }
    }
}

/// 负例（合成对照）：用伪造的违规观测证明判定函数**会红**。
bool styleNegativeControl(Violation* v) {
    /* 负例 A：解析失败却留下半成品句柄。 */
    StyleObservation badSheet;
    badSheet.status = XG_WIDGET_STYLE_INVALID;
    badSheet.sheetIsNull = false;
    Violation hitSheet;
    styleCheck(badSheet, &hitSheet);
    if (!hitSheet.hit) {
        return false;
    }
    /* 负例 B：解析失败却消耗了 Arena（未在分配前拒绝）。 */
    StyleObservation badArena;
    badArena.status = XG_RANGE;
    badArena.sheetIsNull = true;
    badArena.arenaUsedBefore = 0u;
    badArena.arenaUsedAfter = 4096u;
    Violation hitArena;
    styleCheck(badArena, &hitArena);
    if (!hitArena.hit) {
        return false;
    }
    /* 负例 C：解析成功却是空壳（无句柄 + 零分配）。 */
    StyleObservation badOk;
    badOk.status = XG_OK;
    badOk.sheetIsNull = true;
    badOk.arenaUsedBefore = 0u;
    badOk.arenaUsedAfter = 0u;
    Violation hitOk;
    styleCheck(badOk, &hitOk);
    if (!hitOk.hit) {
        return false;
    }
    /* 负例 D：编译产物的 prop 未严格升序。 */
    StyleObservation badTable;
    badTable.status = XG_OK;
    badTable.sheetIsNull = false;
    badTable.arenaUsedBefore = 0u;
    badTable.arenaUsedAfter = 65536u;
    badTable.entryCount = 2;
    badTable.entryProps[0] = 3;
    badTable.entryProps[1] = 1;
    Violation hitTable;
    styleCheck(badTable, &hitTable);
    if (!hitTable.hit) {
        return false;
    }
    /* 负例 E：编译产物条目数越界（上界 = 真正能进属性表的属性数 = COUNT - 1）。 */
    StyleObservation badCount;
    badCount.status = XG_OK;
    badCount.sheetIsNull = false;
    badCount.arenaUsedBefore = 0u;
    badCount.arenaUsedAfter = 65536u;
    badCount.entryCount = kMaxStyleEntries + 1;
    Violation hitCount;
    styleCheck(badCount, &hitCount);
    if (!hitCount.hit) {
        return false;
    }
    /* 正例：合法观测 ⇒ 判定不得报红（证明上面几条不是"恒红"）。 */
    StyleObservation good;
    good.status = XG_OK;
    good.sheetIsNull = false;
    good.arenaUsedBefore = 0u;
    good.arenaUsedAfter = 65536u;
    good.entryCount = 2;
    good.entryProps[0] = 1;
    good.entryProps[1] = 2;
    Violation hitGood;
    styleCheck(good, &hitGood);
    if (hitGood.hit) {
        return false;
    }
    if (v != nullptr) {
        *v = hitSheet;
    }
    return true;
}

/// 种子解码：样式表的载荷就是文件字节本身（文本种子 ⇒ 载荷 = 文本）。
bool styleDecodeSeed(const uint8_t* fileBytes, size_t fileSize, std::vector<uint8_t>* payload) {
    if (fileBytes == nullptr || payload == nullptr) {
        return false;
    }
    payload->assign(fileBytes, fileBytes + fileSize);
    return true;
}

/// 造一个"深度为 parts 段"的样式表文本。
std::string makeDeepSelector(int32_t parts) {
    std::string text;
    for (int32_t i = 0; i < parts; ++i) {
        text += "A ";
    }
    text += "{ color: #123456; }";
    return text;
}

/// **回归语料钉子**（2026-10-24）：对抗语料的期望判定必须**逐条兑现**。
///
/// @param[in]  ctx      共享夹具。
/// @param[out] note     人类可读的说明（失败时写明哪一条不符）。
/// @param[in]  noteCap  缓冲容量。
/// @return true 表示全部兑现。
/// @note ⚠ 判定是**对具体期望码**的断言（`Sample::expectCodes`）⇒ 不是"非 0
///       就算过"；**两向**都有：合法样本必须被接受（`XG_OK`）、畸形样本必须被
///       拒（`XG_WIDGET_STYLE_INVALID` / 深度越限的 `XG_RANGE`）。
bool styleCorpusCheck(FuzzContext* ctx, char* note, size_t noteCap) {
    const std::vector<corpus::Sample> samples = corpus::StyleSamples();
    corpus::ExpectReport rep;
    for (size_t i = 0u; i < samples.size(); ++i) {
        const corpus::Sample& s = samples[i];
        StyleObservation obs;
        if (!styleObserve(ctx, s.bytes.data(), s.bytes.size(), &obs)) {
            (void)std::snprintf(note, noteCap, "corpusObserveFailed=%s", s.name.c_str());
            return false;
        }
        (void)corpus::MatchExpect(s, obs.status, s.expectCodes, &rep);
    }
    if (rep.mismatched != 0) {
        (void)std::snprintf(note, noteCap, "corpusMismatch=%s got=%s want=%s",
                            rep.firstBadName.c_str(), corpus::StatusName(rep.firstGot).c_str(),
                            corpus::JoinCodes(rep.firstExpected).c_str());
        return false;
    }
    std::string bad;
    if (!corpus::CheckCorpusOnDisk(samples, "style", ".qss", false, &bad)) {
        (void)std::snprintf(note, noteCap, "corpusOnDisk=%s", bad.c_str());
        return false;
    }
    (void)std::snprintf(note, noteCap, "corpus=%d accept=%d reject=%d mismatch=0 disk=1",
                        static_cast<int>(rep.total), static_cast<int>(rep.accepted),
                        static_cast<int>(rep.rejected));
    return true;
}

/// 引擎级正负例：**真实引擎**上的"必须被拒 / 必须被接受"同形对。
bool styleSelfCheck(FuzzContext* ctx, char* report, size_t reportCap) {
    const std::string shallow = makeDeepSelector(64);
    const std::string deep = makeDeepSelector(65);

    XgArena* arena = nullptr;
    if (XgArena_Create(0, &arena) != XG_OK) {
        (void)std::snprintf(report, reportCap, "arenaCreateFailed");
        return false;
    }
    XgStyleSheet sheet = XG_HANDLE_NULL;
    const XgStatus shallowStatus =
        XgStyleSheet_Parse(arena, shallow.c_str(), static_cast<int32_t>(shallow.size()), &sheet);
    XgArena_Destroy(arena);
    if (shallowStatus != XG_OK) {
        (void)std::snprintf(report, reportCap, "depth64ExpectOk got=%d", static_cast<int>(shallowStatus));
        return false;
    }

    arena = nullptr;
    if (XgArena_Create(0, &arena) != XG_OK) {
        (void)std::snprintf(report, reportCap, "arenaCreateFailed");
        return false;
    }
    size_t usedBefore = 0u;
    size_t usedAfter = 0u;
    XgArena_AskUsage(arena, &usedBefore, nullptr);
    sheet = XG_HANDLE_NULL;
    const XgStatus deepStatus =
        XgStyleSheet_Parse(arena, deep.c_str(), static_cast<int32_t>(deep.size()), &sheet);
    XgArena_AskUsage(arena, &usedAfter, nullptr);
    const bool deepRejected = (deepStatus == XG_RANGE) && XgHandle_IsNull(sheet) &&
                              (usedAfter == usedBefore);
    XgArena_Destroy(arena);
    if (!deepRejected) {
        (void)std::snprintf(report, reportCap, "depth65ExpectRange got=%d sheetNull=%d used %zu->%zu",
                            static_cast<int>(deepStatus), XgHandle_IsNull(sheet) ? 1 : 0,
                            usedBefore, usedAfter);
        return false;
    }

    /* 非法语法 ⇒ 必须被拒且 Arena 零增长。 */
    const char* invalid = "* { color: ; }";
    arena = nullptr;
    if (XgArena_Create(0, &arena) != XG_OK) {
        (void)std::snprintf(report, reportCap, "arenaCreateFailed");
        return false;
    }
    usedBefore = 0u;
    usedAfter = 0u;
    XgArena_AskUsage(arena, &usedBefore, nullptr);
    sheet = XG_HANDLE_NULL;
    const XgStatus invalidStatus =
        XgStyleSheet_Parse(arena, invalid, static_cast<int32_t>(std::strlen(invalid)), &sheet);
    XgArena_AskUsage(arena, &usedAfter, nullptr);
    const bool invalidRejected = (invalidStatus == XG_WIDGET_STYLE_INVALID) &&
                                 XgHandle_IsNull(sheet) && (usedAfter == usedBefore);
    XgArena_Destroy(arena);
    if (!invalidRejected) {
        (void)std::snprintf(report, reportCap, "invalidExpectRejected got=%d sheetNull=%d",
                            static_cast<int>(invalidStatus), XgHandle_IsNull(sheet) ? 1 : 0);
        return false;
    }

    /* **回归语料钉子**（对抗语料的期望判定必须逐条兑现）。 */
    char note[96];
    note[0] = '\0';
    if (!styleCorpusCheck(ctx, note, sizeof(note))) {
        (void)std::snprintf(report, reportCap, "%s", note);
        return false;
    }
    (void)std::snprintf(report, reportCap,
                        "depth64=Ok depth65=Range invalid=StyleInvalid arenaUnchanged=1 %s", note);
    return true;
}

/// 靶子描述。
const TargetApi kStyleApi = {
    "style",                  /* name */
    "style",                  /* seedDir */
    ".qss",                   /* seedSuffix */
    &styleDecodeSeed,         /* decodeSeed */
    &styleRun,                /* run */
    nullptr,                  /* mutate（用通用变异） */
    &styleNegativeControl,    /* negativeControl */
    &styleSelfCheck,          /* selfCheck */
};

}  // namespace

const TargetApi* StyleTarget() {
    return &kStyleApi;
}

#if defined(XGUI_FUZZ_LIBFUZZER)
/* libFuzzer 入口（clang + -fsanitize=fuzzer 构建时生效）。
 * ⚠ 本机构无 clang ⇒ 该路径**只交付代码**，未经实跑验证。 */
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    FuzzContext& ctx = LibFuzzerContext();
    CaseStats stats;
    Violation violation;
    uint64_t fingerprint = 0u;
    styleRun(&ctx, data, size, &stats, &violation, &fingerprint);
    if (violation.hit) {
        std::fprintf(stderr, "[XGUI-FUZZ] violation code=%s note=%s\n", violation.code,
                     violation.note);
        std::abort();
    }
    return 0;
}
#endif

}  // namespace fuzz
