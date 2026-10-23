/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzCorpus.h
 *  模块:   tests（模糊测试） / common（对抗语料现造器）
 *  职责:   字节级现造 TrueType 与 PNG 的对抗语料，并提供十六进制种子编解码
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
 *      loca/glyf）⇒ 每个对抗样本都能说清"它坏在哪一条"。
 *------------------------------------------------------------------------------
 *  依赖:   无（仅标准库）
 *  导出:   fuzz::corpus::{Sample, DecodeHexText, EncodeHexText, FontSamples,
 *                          PngSamples}
 *  不变量: 同一输入恒得同一组字节（无随机源、无时钟、无环境变量）
 *  线程:   reentrant（纯函数；只读入参、返回新容器）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（TrueType / PNG 对抗语料现造器 + hex 种子编解码）
 *============================================================================*/
#ifndef XGUI_TESTS_FUZZ_COMMON_FUZZCORPUS_H
#define XGUI_TESTS_FUZZ_COMMON_FUZZCORPUS_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fuzz {
namespace corpus {

/// 一条对抗语料（名字 + 字节）。
///
/// 说明：名字是**稳定的短标识**（进报告、进台账、进复核清单）⇒ 不含绝对
/// 路径、不含时间戳 ⇒ 报告可逐字节比对。
struct Sample {
    std::string name;             ///< 样本名（稳定标识）
    std::vector<uint8_t> bytes;   ///< 样本字节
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

}  // namespace corpus
}  // namespace fuzz

#endif /* XGUI_TESTS_FUZZ_COMMON_FUZZCORPUS_H */
