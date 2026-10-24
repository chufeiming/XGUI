/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzMain.cpp
 *  模块:   tests（模糊测试） / driver（确定性驱动）
 *  职责:   模糊测试的确定性驱动器：语料→变异→靶子→判定，并输出可复现的报告
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **确定性是硬要求**（16 篇 §4）：ctest 里的模糊测试必须
 *      「固定种子 + 固定迭代数 + 有界时间」⇒ 同一份语料每次跑**逐字节一致**。
 *      本驱动因此：
 *        · 不读时钟、不读 /dev/urandom、不读环境变量；
 *        · 语料按**文件名升序**枚举（`directory_iterator` 的顺序是实现定义的）；
 *        · 每个用例的随机种子由 `(靶子名, 种子名, 迭代号, 基种子)` **导出**
 *          ⇒ 与遍历顺序、与别的靶子的执行**完全解耦**；
 *        · 报告里只出现**相对名**与**计数**（不出现路径、不出现耗时）
 *          ⇒ 输出可逐字节比对（耗时只在 `--timing` 时另行打印）。
 *
 *      **两种模式**：
 *        · `--selfcheck`：**判据自证**模式——对每个靶子跑
 *          ① 合成对照（伪造违规观测 ⇒ 判定必须报红）；
 *          ② 引擎级正负例（"必须被拒"的样本真的被拒 + "必须被接受"的同形样本
 *             真的被接受 ⇒ 证明判据在**真实引擎**上会咬，且不是"一律报错"）；
 *          ③ 变异自证（每种变异的"已应用"模式在变异后命中、变异前不命中）。
 *        · 默认：**语料模式**——跑种子集 + 固定迭代数的确定性变异。
 *      **语料模式也做双向变异自证**：每轮变异除"变异后必须命中"外，还对
 *      **未变异**的同一份字节再判一次 ⇒ 必须是 false（命中即**量具坏了**
 *      ⇒ 响亮地红，不是被测行为坏了）。
 *      **"输入变了"与"语义变了"是两件事**：`input` 数的是**输入字节**的变化，
 *      `semantic` 数的是**引擎观测量**的变化（靶子的语义指纹里**不含**任何
 *      输入派生的量）⇒ 否则 `semantic` 会退化成"变异次数"，证明不了引擎行为
 *      变过。**样本没进引擎（解码失败）⇒ 不参与语义比较**（另有 `decodeFail` 计数）。
 *
 *      **退出码即门禁依据**：0 = 全绿；非 0 = 有失败（与本仓其它测试一致）。
 *------------------------------------------------------------------------------
 *  依赖:   Targets/FuzzTarget.h、Common/FuzzCommon.h
 *  导出:   main
 *  不变量: 同一命令连跑两次 ⇒ stdout 逐字节一致
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *      2026-10-22  rev2  **自证补强 + 口径拆分**（F-3 / F-7 / F-9 / F-10）：
 *                      · 语料模式补**反向**自证（未变异的字节必须判 false）。
 *                      · 新增 `buildTampered`：造「改错地方」的样本 ⇒ 证明「已应用」
 *                        判据咬的是**位置与内容**（只比长度差 ⇒ 量具是坏的）。
 *                      · `semanticChanged` 只由**引擎观测量**决定；输入派生的
 *                        `payloadHash` 另计 `inputChanged`；解码失败不参与语义比较。
 *                      · 语料装载失败时只输出**目录 basename**（绝对路径跨机器不一致）。
 *      2026-10-24  rev3  语料落盘扩展到**五个老靶子**（样式 / 图像 / 文本 /
 *                      布局 / 事件）⇒ `--dump-corpus` 现在覆盖全部语料组。
 *============================================================================*/
#include "Targets/FuzzTarget.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "Common/FuzzCorpus.h"

namespace {

/// 语料根目录（构建期注入；可用 `--seeds=` 覆盖）。
#ifndef XGUI_FUZZ_SEED_ROOT
#define XGUI_FUZZ_SEED_ROOT "."
#endif

/// 基种子（**固定** ⇒ 结果可复现）。
constexpr uint64_t kBaseSeed = 0x5846555A5A5A1234ull;

/// 每个种子的迭代次数（**固定** ⇒ 有界时间）。
constexpr int32_t kIterations = 48;

/// 单个载荷的字节上限（防止"变异把载荷撑爆"）。
constexpr size_t kMaxPayloadBytes = 1u << 20;

/// 报告行的前缀（便于机器抓取）。
constexpr const char* kTag = "[XGUI-FUZZ]";

/// 八个靶子（顺序固定 ⇒ 报告顺序固定）。
const fuzz::TargetApi* const kTargets[] = {
    fuzz::StyleTarget(), fuzz::ImageTarget(), fuzz::TextTarget(),
    fuzz::LayoutTarget(), fuzz::EventTarget(), fuzz::FontTarget(), fuzz::PngTarget(),
    fuzz::BundleTarget(),
};
constexpr int32_t kTargetCount = static_cast<int32_t>(sizeof(kTargets) / sizeof(kTargets[0]));

/// 靶子过滤器（`--target=<name>` ⇒ 只跑该靶子；为空 = 全跑）。
///
/// 说明：**过滤只影响"跑哪些靶子"**，不改变任何判据 ⇒ 单靶子条目与全量条目
/// 的证据强度相同（全量条目额外提供"一次跑完所有靶子"的覆盖证明）。
const char* g_targetFilter = nullptr;

/// 某个靶子是否被选中。
bool TargetSelected(const fuzz::TargetApi* target) {
    if (g_targetFilter == nullptr) {
        return true;
    }
    return std::strcmp(g_targetFilter, target->name) == 0;
}

/// 派生某个用例的随机种子（与遍历顺序无关 ⇒ 增删语料不影响其它用例）。
uint64_t deriveSeed(const char* targetName, const std::string& seedName, int32_t iteration,
                     uint64_t base) {
    uint64_t hash = fuzz::Hash64(targetName, std::strlen(targetName), base);
    hash = fuzz::Hash64(seedName.data(), seedName.size(), hash);
    hash = fuzz::Hash64(&iteration, sizeof(iteration), hash);
    return hash;
}

/// 变异种类的可读名（报告用）。
const char* mutationName(fuzz::Mutation kind) {
    switch (kind) {
        case fuzz::Mutation::kBitFlip:
            return "bitflip";
        case fuzz::Mutation::kByteSet:
            return "byteset";
        case fuzz::Mutation::kByteInsert:
            return "insert";
        case fuzz::Mutation::kByteDelete:
            return "delete";
        case fuzz::Mutation::kChunkRepeat:
            return "chunkrepeat";
        case fuzz::Mutation::kDigitShift:
            return "digitshift";
        case fuzz::Mutation::kPayloadFlip:
            return "payloadflip";
        default:
            break;
    }
    return "unknown";
}

/// 造一份"**改错了地方**"的字节序列（长度变化与 mark 一致，但**位置/内容**不同）。
///
/// @param[in]  before 变异前的字节序列。
/// @param[in]  after  正确变异后的字节序列。
/// @param[in]  mark   变异留痕。
/// @param[out] out    造出来的"错误变异"字节序列。
/// @return true 表示造得出这样的样本。
/// @note 用途：证明"已应用"判据咬的是**位置与内容**，不是"长度差"
///       （只比长度差 ⇒ 删错位置、重复错内容都判 true ⇒ 量具是坏的）。
bool buildTampered(const std::vector<uint8_t>& before, const std::vector<uint8_t>& after,
                   const fuzz::MutationMark& mark, std::vector<uint8_t>* out) {
    if (out == nullptr || before.empty()) {
        return false;
    }
    switch (mark.kind) {
        case fuzz::Mutation::kBitFlip:
        case fuzz::Mutation::kByteSet:
        case fuzz::Mutation::kDigitShift:
        case fuzz::Mutation::kPayloadFlip: {
            *out = after;
            if (before.size() > 1u) {
                /* 改**别的**位置 ⇒ 被改的那一处仍"看着对"，但其余字节变了。 */
                for (size_t i = 0u; i < out->size(); ++i) {
                    if (i != mark.offset) {
                        (*out)[i] = static_cast<uint8_t>((*out)[i] ^ 0xFFu);
                        return true;
                    }
                }
            }
            /* 只有一个字节 ⇒ 改"值"（位置对、内容错）。 */
            if (!out->empty()) {
                (*out)[0] = static_cast<uint8_t>((*out)[0] ^ 0xFFu);
                return true;
            }
            return false;
        }
        case fuzz::Mutation::kByteInsert: {
            *out = after;
            if (mark.offset < out->size()) {
                /* 插入的**内容**错（长度对、内容错）。 */
                (*out)[mark.offset] = static_cast<uint8_t>((*out)[mark.offset] ^ 0xFFu);
                return true;
            }
            if (out->size() > 1u) {
                /* 插入点在末尾 ⇒ 改"其余字节"（位置错）。 */
                (*out)[0] = static_cast<uint8_t>((*out)[0] ^ 0xFFu);
                return true;
            }
            return false;
        }
        case fuzz::Mutation::kByteDelete: {
            /* 删**别的**位置（且那一字节与被删的不同 ⇒ 删出来的序列真的不同）。 */
            for (size_t p = 0u; p < before.size(); ++p) {
                if (p == mark.offset || before[p] == before[mark.offset]) {
                    continue;
                }
                out->assign(before.begin(), before.end());
                out->erase(out->begin() + static_cast<std::ptrdiff_t>(p));
                return true;
            }
            /* 所有字节都一样 ⇒ 换个方式：改"其余字节"。 */
            *out = after;
            if (!out->empty()) {
                (*out)[0] = static_cast<uint8_t>((*out)[0] ^ 0xFFu);
                return true;
            }
            return false;
        }
        case fuzz::Mutation::kChunkRepeat: {
            *out = after;
            /* 破坏**被重复的那一份**（长度对、内容错）。 */
            const size_t at = mark.offset + mark.length;
            if (at < out->size()) {
                (*out)[at] = static_cast<uint8_t>((*out)[at] ^ 0xFFu);
                return true;
            }
            if (!out->empty()) {
                (*out)[0] = static_cast<uint8_t>((*out)[0] ^ 0xFFu);
                return true;
            }
            return false;
        }
        default:
            break;
    }
    return false;
}

/// 变异自证：每种变异的"已应用"模式必须**变异后命中、变异前不命中**，
/// 且**改错了地方**的样本必须**判 false**（证明判据咬的是位置与内容）。
bool proveMutations(char* report, size_t reportCap) {
    const uint8_t sample[] = {'a', '1', 'b', '2', 'c', '3', 'd', '4'};
    bool ok = true;
    int32_t tamperedRejected = 0;
    for (int32_t k = 0; k < static_cast<int32_t>(fuzz::Mutation::kKindCount); ++k) {
        const fuzz::Mutation kind = static_cast<fuzz::Mutation>(k);
        std::vector<uint8_t> before(sample, sample + sizeof(sample));
        std::vector<uint8_t> after = before;
        fuzz::Rng rng(static_cast<uint64_t>(0xA5A5A5A5ull) + static_cast<uint64_t>(k));
        fuzz::MutationMark mark;
        bool applied = false;
        if (kind == fuzz::Mutation::kPayloadFlip) {
            applied = fuzz::MutatePayloadFlip(&after, &rng, 4u, &mark);
        } else {
            applied = fuzz::MutateWithKind(&after, &rng, kind, &mark);
        }
        const bool detects = fuzz::MarkDetects(before, after, mark);
        const bool falsePositive = fuzz::MarkDetects(before, before, mark);
        if (!applied || !detects || falsePositive) {
            ok = false;
            (void)std::snprintf(report, reportCap,
                                "kind=%s applied=%d detects=%d preHit=%d", mutationName(kind),
                                applied ? 1 : 0, detects ? 1 : 0, falsePositive ? 1 : 0);
            return ok;
        }
        /* **"改错了地方"的样本必须判 false**（判据的位置/内容核对会咬）。 */
        std::vector<uint8_t> tampered;
        if (buildTampered(before, after, mark, &tampered)) {
            if (fuzz::MarkDetects(before, tampered, mark)) {
                ok = false;
                (void)std::snprintf(report, reportCap,
                                    "kind=%s tamperedStillDetected=1（判据只看长度差 ⇒ 量具是坏的）",
                                    mutationName(kind));
                return ok;
            }
            tamperedRejected += 1;
        }
    }
    (void)std::snprintf(report, reportCap, "kinds=%d allBiDirectional=1 tamperedRejected=%d",
                        static_cast<int32_t>(fuzz::Mutation::kKindCount), tamperedRejected);
    return ok;
}

/// 语料模式：跑种子集 + 确定性变异。
int runCorpus(fuzz::FuzzContext* ctx, const std::string& seedRoot, int32_t iterations,
              uint64_t baseSeed) {
    int64_t failures = 0;
    int64_t totalSeeds = 0;
    int64_t totalCases = 0;
    int64_t totalMutations = 0;
    int64_t totalApplied = 0;
    int64_t totalInput = 0;
    int64_t totalSemantic = 0;
    int64_t totalViolations = 0;
    int64_t totalDecodeFail = 0;
    int64_t totalUnexpected = 0;
    int32_t selectedTargets = 0;

    for (int32_t t = 0; t < kTargetCount; ++t) {
        const fuzz::TargetApi* target = kTargets[t];
        if (!TargetSelected(target)) {
            continue;
        }
        selectedTargets += 1;
        const std::string dir = seedRoot + "/" + target->seedDir;
        std::vector<fuzz::Seed> seeds;
        std::string err;
        if (!fuzz::LoadSeeds(dir, target->seedSuffix, &seeds, &err)) {
            /* ⚠ **只打印目录 basename**：绝对路径进输出 ⇒ 失败输出跨机器不一致
             *   （与 README「确定性的口径」承诺的"输出里不含绝对路径"相悖）。 */
            const std::string base = std::filesystem::path(dir).filename().string();
            (void)std::printf("%s target=%s ERROR corpus=%s reason=%s\n", kTag, target->name,
                              base.c_str(), err.c_str());
            failures += 1;
            continue;
        }
        fuzz::CaseStats total;
        for (size_t s = 0u; s < seeds.size(); ++s) {
            const fuzz::Seed& seed = seeds[s];
            std::vector<uint8_t> payload;
            if (!target->decodeSeed(seed.bytes.data(), seed.bytes.size(), &payload)) {
                (void)std::printf("%s target=%s seed=%s ERROR seedDecodeFailed\n", kTag,
                                  target->name, seed.name.c_str());
                failures += 1;
                continue;
            }
            if (payload.size() > kMaxPayloadBytes) {
                (void)std::printf("%s target=%s seed=%s ERROR payloadTooLarge\n", kTag,
                                  target->name, seed.name.c_str());
                failures += 1;
                continue;
            }
            /* ① 基线：未变异的种子本身也是一个样本。 */
            fuzz::CaseStats seedStats;
            uint64_t baseFingerprint = 0u;
            fuzz::Violation violation;
            target->run(ctx, payload.data(), payload.size(), &seedStats, &violation,
                        &baseFingerprint);
            if (violation.hit) {
                (void)std::printf("%s VIOLATION target=%s seed=%s iter=0 code=%s note=%s\n", kTag,
                                  target->name, seed.name.c_str(), violation.code, violation.note);
                failures += 1;
            }
            /* 基线**有没有进引擎**：没进 ⇒ 语义比较无从谈起（没有可比的基线）。 */
            const bool baseReachedEngine = (seedStats.decodeRejected == 0);
            /* ② 固定迭代数的确定性变异。 */
            for (int32_t i = 1; i <= iterations; ++i) {
                std::vector<uint8_t> mutated = payload;
                fuzz::Rng rng(deriveSeed(target->name, seed.name, i, baseSeed));
                fuzz::Mutation kind = fuzz::Mutation::kBitFlip;
                fuzz::MutationMark mark;
                bool applied = false;
                if (target->mutate != nullptr) {
                    applied = target->mutate(&mutated, &rng, &kind, &mark);
                } else {
                    applied = fuzz::Mutate(&mutated, &rng, &kind, &mark);
                }
                seedStats.mutations += 1;
                /* **反向自证（双向）**：同一份**未变异**的字节再判一次 ⇒ 必须
                 * 是 false。⚠ 命中即说明**量具坏了**（不是被测行为坏了）⇒ 必须
                 * 响亮地红（原先这条反向只在 `--selfcheck` 里做 ⇒ 语料模式的
                 * "已应用"只是**单向**的）。 */
                if (fuzz::MarkDetects(payload, payload, mark)) {
                    (void)std::printf(
                        "%s MARK_FALSE_POSITIVE target=%s seed=%s iter=%d kind=%s "
                        "(未变异的字节竟被判为'已变异' ⇒ 量具坏了)\n",
                        kTag, target->name, seed.name.c_str(), static_cast<int>(i),
                        mutationName(kind));
                    failures += 1;
                }
                if (!applied || !fuzz::MarkDetects(payload, mutated, mark)) {
                    (void)std::printf(
                        "%s MUTATION_NOT_APPLIED target=%s seed=%s iter=%d kind=%s\n", kTag,
                        target->name, seed.name.c_str(), static_cast<int>(i), mutationName(kind));
                    failures += 1;
                    continue;
                }
                seedStats.appliedVerified += 1;
                /* **输入变了**（与"引擎行为变了"是两件事 ⇒ 分开计）。 */
                if (mutated != payload) {
                    seedStats.inputChanged += 1;
                }
                uint64_t fingerprint = 0u;
                fuzz::Violation mutatedViolation;
                const int64_t decodeBefore = seedStats.decodeRejected;
                target->run(ctx, mutated.data(), mutated.size(), &seedStats, &mutatedViolation,
                            &fingerprint);
                if (mutatedViolation.hit) {
                    (void)std::printf("%s VIOLATION target=%s seed=%s iter=%d code=%s note=%s\n",
                                      kTag, target->name, seed.name.c_str(), static_cast<int>(i),
                                      mutatedViolation.code, mutatedViolation.note);
                    failures += 1;
                }
                /* **语义比较**：只由**引擎观测量**决定（指纹里没有输入派生的量），
                 * 且**只在基线与变异样本都进了引擎时**才做
                 * （解码失败 ⇒ 样本没进引擎 ⇒ 不是"语义变化"，F-7）。 */
                const bool reachedEngine = (seedStats.decodeRejected == decodeBefore);
                if (baseReachedEngine && reachedEngine && fingerprint != baseFingerprint) {
                    seedStats.semanticChanged += 1;
                }
            }
            (void)std::printf(
                "%s target=%s seed=%s cases=%lld mutations=%lld applied=%lld input=%lld "
                "semantic=%lld violations=%lld decodeFail=%lld unexpected=%lld\n",
                kTag, target->name, seed.name.c_str(), (long long)seedStats.cases,
                (long long)seedStats.mutations, (long long)seedStats.appliedVerified,
                (long long)seedStats.inputChanged, (long long)seedStats.semanticChanged,
                (long long)seedStats.violations, (long long)seedStats.decodeRejected,
                (long long)seedStats.unexpectedStatus);
            total.cases += seedStats.cases;
            total.mutations += seedStats.mutations;
            total.appliedVerified += seedStats.appliedVerified;
            total.inputChanged += seedStats.inputChanged;
            total.semanticChanged += seedStats.semanticChanged;
            total.violations += seedStats.violations;
            total.decodeRejected += seedStats.decodeRejected;
            total.unexpectedStatus += seedStats.unexpectedStatus;
            total.engineOk += seedStats.engineOk;
            total.engineFail += seedStats.engineFail;
        }
        (void)std::printf(
            "%s target=%s TOTAL seeds=%lld cases=%lld mutations=%lld applied=%lld input=%lld "
            "semantic=%lld violations=%lld decodeFail=%lld unexpected=%lld\n",
            kTag, target->name, (long long)seeds.size(), (long long)total.cases,
            (long long)total.mutations, (long long)total.appliedVerified,
            (long long)total.inputChanged, (long long)total.semanticChanged,
            (long long)total.violations, (long long)total.decodeRejected,
            (long long)total.unexpectedStatus);
        totalSeeds += static_cast<int64_t>(seeds.size());
        totalCases += total.cases;
        totalMutations += total.mutations;
        totalApplied += total.appliedVerified;
        totalInput += total.inputChanged;
        totalSemantic += total.semanticChanged;
        totalViolations += total.violations;
        totalDecodeFail += total.decodeRejected;
        totalUnexpected += total.unexpectedStatus;
    }
    (void)std::printf(
        "%s TOTAL targets=%d seeds=%lld cases=%lld mutations=%lld applied=%lld input=%lld "
        "semantic=%lld violations=%lld decodeFail=%lld unexpected=%lld failures=%lld\n",
        kTag, static_cast<int>(selectedTargets), (long long)totalSeeds, (long long)totalCases,
        (long long)totalMutations, (long long)totalApplied, (long long)totalInput,
        (long long)totalSemantic, (long long)totalViolations, (long long)totalDecodeFail,
        (long long)totalUnexpected, (long long)failures);
    return (failures == 0) ? 0 : 1;
}

/// 语料落盘：把**代码里现造**的对抗样本写成十六进制文本。
///
/// @param[in] root     目标根目录（将建出 `font/` 与 `png/` 两个子目录）。
/// @return true 表示全部写成功。
/// @note 语料**由代码生成**（`Common/FuzzCorpus.cpp`）⇒ 可复现、可复核；
///       落盘用十六进制文本是因为本机无 git-lfs（二进制入库会变指针）。
int dumpCorpus(const char* root) {
    struct Group {
        const char* dir;
        const char* suffix;
        bool hex;  ///< true = 十六进制文本（可带注释头）；false = 原始字节（**不得**加头）
        std::vector<fuzz::corpus::Sample> samples;
    };
    std::vector<Group> groups;
    groups.push_back(Group{"font", ".hex", true, fuzz::corpus::FontSamples()});
    groups.push_back(Group{"png", ".hex", true, fuzz::corpus::PngSamples()});
    /* ⚠ 资源包是**文本格式**（`XGUIBUNDLE1`）⇒ 语料落盘为**原始文本**、
     *   **不得**加注释头（引擎会把头当成格式错误）⇒ `hex=false`。 */
    groups.push_back(Group{"bundle", ".txt", false, fuzz::corpus::BundleSamples()});
    /* ⚠ 五个老靶子的语料（2026-10-24）：样式与文本 / 布局 / 事件是**原始文本**
     *   （`hex=false`）；图像是 **BMP 二进制** ⇒ 必须走 hex 文本（`hex=true`，
     *   与 `image` 靶子的种子解码口径一致 ⇒ 驱动装载时解回同样的字节）。 */
    groups.push_back(Group{"style", ".qss", false, fuzz::corpus::StyleSamples()});
    groups.push_back(Group{"image", ".hex", true, fuzz::corpus::ImageSamples()});
    groups.push_back(Group{"text", ".txt", false, fuzz::corpus::TextSamples()});
    groups.push_back(Group{"layout", ".txt", false, fuzz::corpus::LayoutSamples()});
    groups.push_back(Group{"event", ".txt", false, fuzz::corpus::EventSamples()});

    for (size_t g = 0; g < groups.size(); ++g) {
        std::error_code ec;
        const std::string dir = std::string(root) + "/" + groups[g].dir;
        std::filesystem::create_directories(dir, ec);
        if (ec) {
            (void)std::printf("%s ERROR corpusMkdirFailed dir=%s\n", kTag, groups[g].dir);
            return 1;
        }
        for (size_t i = 0; i < groups[g].samples.size(); ++i) {
            const fuzz::corpus::Sample& s = groups[g].samples[i];
            const std::string path = dir + "/" + s.name + groups[g].suffix;
            std::FILE* fp = std::fopen(path.c_str(), "wb");
            if (fp == nullptr) {
                (void)std::printf("%s ERROR corpusWriteFailed name=%s\n", kTag, s.name.c_str());
                return 1;
            }
            if (groups[g].hex) {
                const std::string header =
                    "# XGUI 模糊测试对抗语料（由 tests/Fuzz/Common/FuzzCorpus.cpp 现造）\n"
                    "# 十六进制文本：本机无 git-lfs ⇒ 二进制种子不入库\n";
                (void)std::fwrite(header.data(), 1u, header.size(), fp);
                const std::string body = fuzz::corpus::EncodeHexText(s.bytes);
                (void)std::fwrite(body.data(), 1u, body.size(), fp);
            } else {
                (void)std::fwrite(s.bytes.data(), 1u, s.bytes.size(), fp);
            }
            (void)std::fclose(fp);
            (void)std::printf("%s corpus target=%s name=%s bytes=%zu\n", kTag, groups[g].dir,
                              s.name.c_str(), s.bytes.size());
        }
    }
    return 0;
}

/// 判据自证模式：合成对照 + 引擎级正负例 + 变异自证。
int runSelfCheck(fuzz::FuzzContext* ctx) {    int64_t failures = 0;
    for (int32_t t = 0; t < kTargetCount; ++t) {
        const fuzz::TargetApi* target = kTargets[t];
        if (!TargetSelected(target)) {
            continue;
        }
        bool negativeOk = false;
        bool engineOk = false;
        fuzz::Violation violation;
        if (target->negativeControl != nullptr) {
            negativeOk = target->negativeControl(&violation);
        }
        char engineReport[192];
        engineReport[0] = '\0';
        if (target->selfCheck != nullptr) {
            engineOk = target->selfCheck(ctx, engineReport, sizeof(engineReport));
        }
        (void)std::printf("%s selfcheck target=%s negative=%s enginePairs=%s report=%s\n", kTag,
                          target->name, negativeOk ? "PASS" : "FAIL", engineOk ? "PASS" : "FAIL",
                          engineReport);
        if (!negativeOk || !engineOk) {
            failures += 1;
        }
    }
    char mutationReport[192];
    mutationReport[0] = '\0';
    const bool mutationOk = proveMutations(mutationReport, sizeof(mutationReport));
    (void)std::printf("%s selfcheck mutationProof=%s report=%s\n", kTag,
                      mutationOk ? "PASS" : "FAIL", mutationReport);
    if (!mutationOk) {
        failures += 1;
    }
    (void)std::printf("%s RESULT %s\n", kTag, (failures == 0) ? "PASS" : "FAIL");
    return (failures == 0) ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    std::string seedRoot = XGUI_FUZZ_SEED_ROOT;
    std::string workDir = ".";
    int32_t iterations = kIterations;
    uint64_t baseSeed = kBaseSeed;
    bool selfCheck = false;

    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strncmp(arg, "--seeds=", 8) == 0) {
            seedRoot = arg + 8;
        } else if (std::strncmp(arg, "--work-dir=", 11) == 0) {
            /* ⚠ 资源包靶子要把载荷**落成文件**再按路径打开（公共面只有
             *   `XgResource_Open(path, out)`）⇒ 需要一个可写目录。
             *   ⚠ 报告里**只出现 basename** ⇒ 绝对路径不破坏确定性承诺。 */
            workDir = arg + 11;
        } else if (std::strncmp(arg, "--iterations=", 13) == 0) {
            iterations = static_cast<int32_t>(std::atoi(arg + 13));
            if (iterations < 0) {
                iterations = 0;
            }
        } else if (std::strncmp(arg, "--seed=", 7) == 0) {
            baseSeed = static_cast<uint64_t>(std::strtoull(arg + 7, nullptr, 0));
        } else if (std::strncmp(arg, "--target=", 9) == 0) {
            g_targetFilter = arg + 9;
        } else if (std::strncmp(arg, "--dump-corpus=", 14) == 0) {
            return dumpCorpus(arg + 14);
        } else if (std::strcmp(arg, "--selfcheck") == 0) {
            selfCheck = true;
        } else if (std::strcmp(arg, "--help") == 0 || std::strcmp(arg, "-h") == 0) {
            std::printf("用法: %s [--selfcheck] [--target=<name>] [--seeds=<dir>] "
                        "[--work-dir=<dir>] [--iterations=<n>] [--seed=<n>]\n",
                        argv[0]);
            return 0;
        } else {
            std::printf("未知参数：%s\n", arg);
            return 2;
        }
    }

    /* ⚠ **过滤器必须命中至少一个靶子**：否则"跑 0 个靶子"会被报成 PASS
     *   ⇒ 那是一条**静默缺口**（拼错名字 ⇒ 门禁看起来在跑，实际什么都没跑）。 */
    if (g_targetFilter != nullptr) {
        bool matched = false;
        for (int32_t t = 0; t < kTargetCount; ++t) {
            if (std::strcmp(g_targetFilter, kTargets[t]->name) == 0) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            std::printf("未知靶子：%s（可用：style image text layout event font png bundle）\n",
                        g_targetFilter);
            return 2;
        }
    }

    fuzz::FuzzContext ctx;
    if (!fuzz::CreateFuzzContext(&ctx)) {
        std::printf("%s ERROR cannotCreateContext\n", kTag);
        return 1;
    }
    ctx.workDir = workDir;

    int rc = 0;
    if (selfCheck) {
        (void)std::printf("%s mode=selfcheck\n", kTag);
        rc = runSelfCheck(&ctx);
    } else {
        (void)std::printf("%s mode=corpus baseSeed=0x%llX iterations=%d\n", kTag,
                          (unsigned long long)baseSeed, static_cast<int>(iterations));
        rc = runCorpus(&ctx, seedRoot, iterations, baseSeed);
        if (rc == 0) {
            (void)std::printf("%s RESULT PASS\n", kTag);
        } else {
            (void)std::printf("%s RESULT FAIL\n", kTag);
        }
    }

    fuzz::DestroyFuzzContext(&ctx);
    (void)XgWidget_Shutdown();
    return rc;
}
