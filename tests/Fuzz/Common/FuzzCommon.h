/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzCommon.h
 *  模块:   tests（模糊测试） / common（确定性 PRNG · 语料装载 · 变异原语）
 *  职责:   模糊测试层的公共设施：确定性随机源、语料装载、变异器与"已应用"自检
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **确定性是第一纪律**（16 篇 §4）：ctest 里的模糊测试必须是
 *      「固定种子 + 固定迭代数 + 有界时间」⇒ 同一份语料每次跑结果完全一致。
 *      本文件的一切随机性都来自 `Rng`（splitmix64，种子由驱动层显式传入），
 *      **不读时钟、不读 /dev/urandom、不依赖环境变量**。
 *
 *      **变异必须自证"生效了"**：光跑 mutated 样本不能证明变异真的改变了输入
 *      （一个写错的变异器会让整个模糊层退化成"重复跑种子"）。
 *      ⇒ 每种变异都留 `MutationMark`（位置 + 改前 + 改后 + 长度），
 *        `MarkDetects()` 用**变异后独有、变异前不命中**的模式判定它是否生效；
 *        驱动层对**未变异**的同一份字节再判一次 ⇒ 必须是 false（双向）。
 *      ⚠ **双向判定在两条模式里都做**（语料模式 + `--selfcheck`）：反向命中
 *        说明**量具坏了**（不是被测行为坏了）⇒ 必须响亮地红，不能吞掉。
 *
 *      **无静态可变状态**：所有需要跨用例复用的引擎对象由驱动层创建并通过
 *      `FuzzContext` 显式传入（禁静态全局可变状态，见 17 篇）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头，仅 Status.h）
 *  导出:   namespace fuzz { Rng, Seed, Mutation, MutationMark, Violation,
 *                          CaseStats, LoadSeeds, Mutate, MarkDetects, Hash64,
 *                          IsKnownStatus, FormatHex }
 *  不变量: Rng 的输出只由种子决定；MarkDetects 对未变异字节恒为 false
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（模糊测试层落地：确定性 PRNG / 语料装载 / 变异器）
 *      2026-10-22  rev2  同步 `MarkDetects` 的契约：**核对位置与内容**，不再只看
 *                      长度差（否则「删错位置也判已应用」⇒ 整个模糊层退化成重跑种子）。
 *============================================================================*/
#ifndef XGUI_TESTS_FUZZ_COMMON_FUZZCOMMON_H
#define XGUI_TESTS_FUZZ_COMMON_FUZZCOMMON_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "XGUI/Core/Status.h"

namespace fuzz {

/// 确定性 PRNG（splitmix64）。
///
/// @note **为什么不用 `<random>`**：`std::default_random_engine` 的实现由标准库
///       决定，跨 libstdc++ 版本**不保证**同种子同序列 ⇒ 确定性承诺会随工具链
///       漂移。splitmix64 是**写死在本文件里**的位运算序列 ⇒ 同种子恒同序列。
class Rng {
public:
    explicit Rng(uint64_t seed) : state_(seed) {}

    /// 取下一个 64 位随机数。
    uint64_t next();

    /// 取 [0, bound) 内的均匀整数（拒绝采样法 ⇒ 无模偏差）。
    ///
    /// @param[in] bound 上界（> 0）。
    /// @return 落在 [0, bound) 的值。
    uint32_t below(uint32_t bound);

private:
    uint64_t state_;
};

/// 语料条目（一个种子文件）。
struct Seed {
    std::string name;             ///< 文件名（相对语料目录；报告里只出现它）
    std::vector<uint8_t> bytes;   ///< 文件原始字节
};

/// 载入语料目录下的种子文件。
///
/// @param[in]  dir    语料目录。
/// @param[in]  suffix 文件后缀（含点，如 ".txt"）。
/// @param[out] out    语料条目（按文件名**升序**⇒ 枚举顺序确定）。
/// @param[out] err    失败原因（可空）。
/// @return true 表示载入成功（目录不存在或无匹配文件亦算成功，条目为空）。
bool LoadSeeds(const std::string& dir, const char* suffix, std::vector<Seed>* out, std::string* err);

/// 变异种类。
enum class Mutation : int32_t {
    kBitFlip = 0,   ///< 翻转一个比特
    kByteSet,       ///< 改写一个字节为另一值
    kByteInsert,    ///< 插入一个字节
    kByteDelete,    ///< 删除一个字节
    kChunkRepeat,   ///< 重复一段字节（长度放大）
    kDigitShift,    ///< 十进制数字 +1（保持文本结构 ⇒ 语义仍可解析）
    kPayloadFlip,   ///< **靶子专属**：只翻转载荷区（保头 ⇒ 解码仍成功）
    kKindCount      ///< 种类数（**不是**合法种类）
};

/// 变异留痕（"已应用"自检与"语义变化"自证的依据）。
struct MutationMark {
    Mutation kind = Mutation::kBitFlip; ///< 变异种类
    size_t   offset = 0u;               ///< 受影响位置（插入/删除时为作用点）
    uint8_t  before = 0u;               ///< 改前字节（插入/删除时为被删字节）
    uint8_t  after = 0u;                ///< 改后字节
    size_t   length = 0u;               ///< 长度变化量（插入/重复时 > 0）
    bool     applied = false;           ///< 字节序列确实被改动了
};

/// 施加一次变异（就地；**种类随机**）。
///
/// @param[out] buf  待变异字节序列。
/// @param[in]  rng  随机源（种子由调用方决定 ⇒ 变异可复现）。
/// @param[out] kind 实际使用的变异种类。
/// @param[out] mark 变异留痕。
/// @return true 表示字节序列确实被改动。
bool Mutate(std::vector<uint8_t>* buf, Rng* rng, Mutation* kind, MutationMark* mark);

/// 施加一次**指定种类**的变异（就地）。
///
/// @param[out] buf  待变异字节序列。
/// @param[in]  rng  随机源。
/// @param[in]  kind 变异种类（`kPayloadFlip` 除外——它走 MutatePayloadFlip）。
/// @param[out] mark 变异留痕。
/// @return true 表示字节序列确实被改动。
bool MutateWithKind(std::vector<uint8_t>* buf, Rng* rng, Mutation kind, MutationMark* mark);

/// **靶子专属**变异：只翻转载荷区的一个比特（保头 ⇒ 格式仍合法 ⇒ 解码仍成功）。
///
/// @param[out] buf    待变异字节序列。
/// @param[in]  rng    随机源。
/// @param[in]  begin  载荷区起点（含）。
/// @param[out] mark   变异留痕。
/// @return true 表示字节序列确实被改动（载荷区为空时返回 false）。
bool MutatePayloadFlip(std::vector<uint8_t>* buf, Rng* rng, size_t begin, MutationMark* mark);

/// "已应用"自检：判据模式必须**变异后命中、变异前不命中**。
///
/// @param[in] before 变异前的字节序列。
/// @param[in] after  变异后的字节序列。
/// @param[in] mark   变异留痕。
/// @return true 表示"变异确实生效"这一事实可由字节序列本身证实。
/// @note **判据是"真校验"**（不只看长度差）：逐字节核对**被改的那一处**，
///       并核对**其余字节逐字节未变** ⇒ "删错位置 / 重复错内容"判不出来。
bool MarkDetects(const std::vector<uint8_t>& before, const std::vector<uint8_t>& after,
                 const MutationMark& mark);
/// 违规记录（判据咬人时的证据）。
struct Violation {
    bool    hit = false;                ///< 是否违例
    char    code[64] = {0};             ///< 稳定的违规码（便于机器比对）
    char    note[192] = {0};            ///< 人读说明（含字节偏移/数值）
    int64_t detail = 0;                 ///< 量化细节（如步数、字节数）
};

/// 统计（口径写明用）。
struct CaseStats {
    int64_t cases = 0;            ///< 执行的样本数（含种子本身）
    int64_t mutations = 0;        ///< 变异次数
    int64_t appliedVerified = 0;  ///< 通过"已应用"自检的变异数
    int64_t inputChanged = 0;     ///< **输入字节确实变了**的变异数（≠ 语义变化）
    int64_t semanticChanged = 0;  ///< 语义确实变化的变异数（**只由引擎观测量决定**）
    int64_t violations = 0;       ///< 判据报红次数
    int64_t unexpectedStatus = 0; ///< 引擎返回了白名单外状态码的次数
    int64_t decodeRejected = 0;   ///< 种子解码失败（未送入引擎）的次数
    int64_t engineOk = 0;         ///< 引擎判定"成功"的次数
    int64_t engineFail = 0;       ///< 引擎判定"失败"的次数
};

/// 64 位 FNV-1a 哈希（语义指纹用）。
///
/// @param[in] data 字节。
/// @param[in] size 字节数。
/// @param[in] seed 种子（不同用途用不同种子 ⇒ 指纹互不抵消）。
/// @return 哈希值。
uint64_t Hash64(const void* data, size_t size, uint64_t seed);

/// 状态码是否在公共面已登记的白名单内。
///
/// @param[in] st 状态码。
/// @return true 表示该码是引擎**可能**返回的合法码。
/// @note 白名单外的码 ⇒ 说明引擎返回了契约外的值（判据据此报红）。
bool IsKnownStatus(XgStatus st);

/// 把字节转成十六进制串（写进违规说明 ⇒ 可直接复现）。
///
/// @param[in]  data     字节。
/// @param[in]  size     字节数。
/// @param[in]  maxBytes 最多转储多少字节。
/// @param[out] out      接收缓冲（必须以 NUL 结尾）。
/// @param[in]  outCap   缓冲容量。
void FormatHex(const uint8_t* data, size_t size, size_t maxBytes, char* out, size_t outCap);

}  // namespace fuzz

#endif /* XGUI_TESTS_FUZZ_COMMON_FUZZCOMMON_H */
