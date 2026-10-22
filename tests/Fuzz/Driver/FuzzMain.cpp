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
 *============================================================================*/
#include "Targets/FuzzTarget.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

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

/// 五个靶子（顺序固定 ⇒ 报告顺序固定）。
const fuzz::TargetApi* const kTargets[] = {
    fuzz::StyleTarget(), fuzz::ImageTarget(), fuzz::TextTarget(),
    fuzz::LayoutTarget(), fuzz::EventTarget(),
};
constexpr int32_t kTargetCount = static_cast<int32_t>(sizeof(kTargets) / sizeof(kTargets[0]));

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

/// 变异自证：每种变异的"已应用"模式必须**变异后命中、变异前不命中**。
bool proveMutations(char* report, size_t reportCap) {
    const uint8_t sample[] = {'a', '1', 'b', '2', 'c', '3', 'd', '4'};
    bool ok = true;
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
    }
    (void)std::snprintf(report, reportCap, "kinds=%d allBiDirectional=1",
                        static_cast<int32_t>(fuzz::Mutation::kKindCount));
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
    int64_t totalSemantic = 0;
    int64_t totalViolations = 0;
    int64_t totalDecodeFail = 0;
    int64_t totalUnexpected = 0;

    for (int32_t t = 0; t < kTargetCount; ++t) {
        const fuzz::TargetApi* target = kTargets[t];
        const std::string dir = seedRoot + "/" + target->seedDir;
        std::vector<fuzz::Seed> seeds;
        std::string err;
        if (!fuzz::LoadSeeds(dir, target->seedSuffix, &seeds, &err)) {
            (void)std::printf("%s target=%s ERROR corpus=%s\n", kTag, target->name, err.c_str());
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
                if (!applied || !fuzz::MarkDetects(payload, mutated, mark)) {
                    (void)std::printf(
                        "%s MUTATION_NOT_APPLIED target=%s seed=%s iter=%d kind=%s\n", kTag,
                        target->name, seed.name.c_str(), static_cast<int>(i), mutationName(kind));
                    failures += 1;
                    continue;
                }
                seedStats.appliedVerified += 1;
                uint64_t fingerprint = 0u;
                fuzz::Violation mutatedViolation;
                target->run(ctx, mutated.data(), mutated.size(), &seedStats, &mutatedViolation,
                            &fingerprint);
                if (mutatedViolation.hit) {
                    (void)std::printf("%s VIOLATION target=%s seed=%s iter=%d code=%s note=%s\n",
                                      kTag, target->name, seed.name.c_str(), static_cast<int>(i),
                                      mutatedViolation.code, mutatedViolation.note);
                    failures += 1;
                }
                if (fingerprint != baseFingerprint) {
                    seedStats.semanticChanged += 1;
                }
            }
            (void)std::printf(
                "%s target=%s seed=%s cases=%lld mutations=%lld applied=%lld semantic=%lld "
                "violations=%lld decodeFail=%lld unexpected=%lld\n",
                kTag, target->name, seed.name.c_str(), (long long)seedStats.cases,
                (long long)seedStats.mutations, (long long)seedStats.appliedVerified,
                (long long)seedStats.semanticChanged, (long long)seedStats.violations,
                (long long)seedStats.decodeRejected, (long long)seedStats.unexpectedStatus);
            total.cases += seedStats.cases;
            total.mutations += seedStats.mutations;
            total.appliedVerified += seedStats.appliedVerified;
            total.semanticChanged += seedStats.semanticChanged;
            total.violations += seedStats.violations;
            total.decodeRejected += seedStats.decodeRejected;
            total.unexpectedStatus += seedStats.unexpectedStatus;
            total.engineOk += seedStats.engineOk;
            total.engineFail += seedStats.engineFail;
        }
        (void)std::printf(
            "%s target=%s TOTAL seeds=%lld cases=%lld mutations=%lld applied=%lld semantic=%lld "
            "violations=%lld decodeFail=%lld unexpected=%lld\n",
            kTag, target->name, (long long)seeds.size(), (long long)total.cases,
            (long long)total.mutations, (long long)total.appliedVerified,
            (long long)total.semanticChanged, (long long)total.violations,
            (long long)total.decodeRejected, (long long)total.unexpectedStatus);
        totalSeeds += static_cast<int64_t>(seeds.size());
        totalCases += total.cases;
        totalMutations += total.mutations;
        totalApplied += total.appliedVerified;
        totalSemantic += total.semanticChanged;
        totalViolations += total.violations;
        totalDecodeFail += total.decodeRejected;
        totalUnexpected += total.unexpectedStatus;
    }
    (void)std::printf(
        "%s TOTAL targets=%d seeds=%lld cases=%lld mutations=%lld applied=%lld semantic=%lld "
        "violations=%lld decodeFail=%lld unexpected=%lld failures=%lld\n",
        kTag, static_cast<int>(kTargetCount), (long long)totalSeeds, (long long)totalCases,
        (long long)totalMutations, (long long)totalApplied, (long long)totalSemantic,
        (long long)totalViolations, (long long)totalDecodeFail, (long long)totalUnexpected,
        (long long)failures);
    return (failures == 0) ? 0 : 1;
}

/// 判据自证模式：合成对照 + 引擎级正负例 + 变异自证。
int runSelfCheck(fuzz::FuzzContext* ctx) {
    int64_t failures = 0;
    for (int32_t t = 0; t < kTargetCount; ++t) {
        const fuzz::TargetApi* target = kTargets[t];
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
    int32_t iterations = kIterations;
    uint64_t baseSeed = kBaseSeed;
    bool selfCheck = false;

    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strncmp(arg, "--seeds=", 8) == 0) {
            seedRoot = arg + 8;
        } else if (std::strncmp(arg, "--iterations=", 13) == 0) {
            iterations = static_cast<int32_t>(std::atoi(arg + 13));
            if (iterations < 0) {
                iterations = 0;
            }
        } else if (std::strncmp(arg, "--seed=", 7) == 0) {
            baseSeed = static_cast<uint64_t>(std::strtoull(arg + 7, nullptr, 0));
        } else if (std::strcmp(arg, "--selfcheck") == 0) {
            selfCheck = true;
        } else if (std::strcmp(arg, "--help") == 0 || std::strcmp(arg, "-h") == 0) {
            std::printf("用法: %s [--selfcheck] [--seeds=<dir>] [--iterations=<n>] [--seed=<n>]\n",
                        argv[0]);
            return 0;
        } else {
            std::printf("未知参数：%s\n", arg);
            return 2;
        }
    }

    fuzz::FuzzContext ctx;
    if (!fuzz::CreateFuzzContext(&ctx)) {
        std::printf("%s ERROR cannotCreateContext\n", kTag);
        return 1;
    }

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
