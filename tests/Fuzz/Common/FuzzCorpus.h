/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzCorpus.h
 *  模块:   tests（模糊测试） / common（对抗语料现造器）
 *  职责:   字节级现造 TrueType / PNG / 资源包的对抗语料，并提供十六进制种子编解码
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **语料在代码里现造，不依赖任何外部资产**：本仓曾因"黄金快照基线是
 *      Git LFS 指针"导致门禁恒 SKIPPED ⇒ 二进制资产一律不依赖，改由代码
 *      按字节拼装（本机无 git-lfs ⇒ 落盘的语料用十六进制**文本**存）。
 *
 *      **PNG 侧的 CRC32 与 zlib stored 块是独立实现**（不调用被测引擎的
 *      编码器）⇒ 语料是**独立判据**：引擎解不出我们造的合法 PNG ⇒ 是引擎
 *      坏了，不是语料坏了。
 *
 *      **字体侧按 sfnt 规范逐字节拼装**（表目录 + head/hhea/maxp/cmap/hmtx/
 *      loca/glyf）⇒ 每个对抗样本都能说清"它坏在哪一条"；**资源包侧按
 *      `XGUIBUNDLE1` 文本格式逐字节拼装** ⇒ 限额越界与结构损坏各自成样本
 *      （限额样本刻意**不带载荷** ⇒ 证明限额是在"读载荷之前"判的）。
 *      **样本自带期望判定**（`Sample::expect`）⇒ 语料同时是**回归语料**：
 *      钉住"这个畸形输入必须被拒、这个合法输入必须被接受"⇒ 将来引擎改了
 *      拒绝行为，回归语料当场报红，而不是等"下次 fuzz 恰好抽到它"。
 *------------------------------------------------------------------------------
 *  依赖:   无（仅标准库）
 *  导出:   fuzz::corpus::{Expect, Sample, DecodeHexText, EncodeHexText,
 *                          FontSamples, PngSamples, BundleSamples}
 *  不变量: 同一输入恒得同一组字节（无随机源、无时钟、无环境变量）
 *  线程:   reentrant（纯函数；只读入参、返回新容器）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（TrueType / PNG 对抗语料现造器 + hex 种子编解码）
 *      2026-10-23  rev2  加**资源包**（`XGUIBUNDLE1`）对抗语料 + `Expect`
 *                      期望判定 ⇒ 语料同时充当**回归语料**。
 *============================================================================*/
#ifndef XGUI_TESTS_FUZZ_COMMON_FUZZCORPUS_H
#define XGUI_TESTS_FUZZ_COMMON_FUZZCORPUS_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fuzz {
namespace corpus {

/// 样本的**期望判定**（回归语料的钉子）。
///
/// 说明：**"合法输入必须被接受"与"畸形输入必须被拒"是两向** ⇒ 只钉一向
/// （例如只钉"必须被拒"）会让"一律报错"的实现蒙混过关 ⇒ 这里两向都钉。
enum class Expect : int32_t {
    kAccept = 0,  ///< 合法输入 ⇒ 引擎**必须接受**
    kReject = 1,  ///< 畸形输入 ⇒ 引擎**必须拒绝**
};

/// 一条对抗语料（名字 + 字节 + 期望判定）。
///
/// 说明：名字是**稳定的短标识**（进报告、进台账、进复核清单）⇒ 不含绝对
/// 路径、不含时间戳 ⇒ 报告可逐字节比对。
struct Sample {
    std::string name;             ///< 样本名（稳定标识）
    std::vector<uint8_t> bytes;   ///< 样本字节
    Expect expect = Expect::kReject;  ///< 期望判定（回归语料的钉子）
};

/// 十六进制文本 → 原始字节。
///
/// @param[in]  fileBytes 文本字节。
/// @param[in]  fileSize  文本字节数。
/// @param[out] out       原始字节（失败时清空）。
/// @return true 表示解码成功（十六进制数字必须成对）。
/// @note `#` 起注释；空白（空格/换行/制表）忽略；其它字符 ⇒ 解码失败。
bool DecodeHexText(const uint8_t* fileBytes, size_t fileSize, std::vector<uint8_t>* out);

/// 原始字节 → 十六进制文本（每行 16 字节；与 DecodeHexText 互逆）。
///
/// @param[in] bytes 原始字节。
/// @return 十六进制文本（末尾带换行）。
std::string EncodeHexText(const std::vector<uint8_t>& bytes);

/// 字体（TrueType）对抗语料集。
///
/// @return 样本列表（顺序固定 ⇒ 报告可逐字节比对）。
/// @note 覆盖：合法最小 TTF、截断表目录、越界表区间、非法 cmap 子表、
///       loca 与 numGlyphs 不一致、复合字形自引用、深度超限、点数超限、
///       版本号非法、必需表缺失、head 魔数非法。
std::vector<Sample> FontSamples();

/// 图像（PNG）对抗语料集。
///
/// @return 样本列表（顺序固定）。
/// @note 覆盖：合法最小 PNG、各类截断、CRC 错、声明尺寸爆炸、行滤波索引
///       越界、隔行参数非法、签名非法、缺 IEND。
std::vector<Sample> PngSamples();

/// 资源包（`XGUIBUNDLE1` 文本格式）对抗语料集。
///
/// @return 样本列表（顺序固定）。
/// @note 覆盖：合法单条目 / 合法多条目 / 合法空包；魔数不符、空文件、
///       条目数非十进制、条目数越限（4097）、条目数**恰好等于**上限（4096 ⇒
///       越限检查不触发、落进"内容损坏"）、种类越界、单条目字节数越限、
///       单条目字节数**恰好等于**上限、载荷被截断、路径为空、路径超长、
///       载荷后缺换行、末行无换行。
/// @note ⚠ **限额样本刻意不带载荷** ⇒ 引擎必须**在读载荷之前**就拒绝 ⇒
///       若引擎改成"先按声明尺寸分配/校验载荷、再判限额"，这些样本的
///       判定就会从"限额码"变成"内容损坏码" ⇒ 回归语料当场报红。
std::vector<Sample> BundleSamples();

}  // namespace corpus
}  // namespace fuzz

#endif /* XGUI_TESTS_FUZZ_COMMON_FUZZCORPUS_H */
