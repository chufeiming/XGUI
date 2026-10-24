/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzCorpus.h
 *  模块:   tests（模糊测试） / common（对抗语料现造器）
 *  职责:   字节级现造 TrueType / PNG / 资源包 / 样式 / 图像 / 文本 / 布局 / 事件
 *          的对抗语料，并提供十六进制种子编解码与**期望判定**的公共口径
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
 *      **样本自带期望判定**（`Sample::expect` + `Sample::expectCodes`）⇒ 语料
 *      同时是**回归语料**：钉住"这个畸形输入必须被拒**且返回这个码**、这个合法
 *      输入必须被接受**且返回这个码**"⇒ 将来引擎改了拒绝行为，回归语料当场
 *      报红，而不是等"下次 fuzz 恰好抽到它"。⚠ `expectCodes` 为空 ⇒ 该样本
 *      **没有码级期望**（只判"接受 / 拒绝"）⇒ 新加的语料**必须**填它，否则
 *      判定会退化成"非 0 就算过"。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI/Core/Status.h（公共状态码）；其余仅标准库
 *  导出:   fuzz::corpus::{Expect, FontNeed, Sample, ExpectReport, DecodeHexText,
 *                          EncodeHexText, FontSamples, PngSamples, BundleSamples,
 *                          StyleSamples, ImageSamples, TextSamples, LayoutSamples,
 *                          EventSamples, CjkProbeFont, MatchExpect, CheckCorpusOnDisk}
 *  不变量: 同一输入恒得同一组字节（无随机源、无时钟、无环境变量）
 *  线程:   reentrant（纯函数；只读入参、返回新容器）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（TrueType / PNG 对抗语料现造器 + hex 种子编解码）
 *      2026-10-23  rev2  加**资源包**（`XGUIBUNDLE1`）对抗语料 + `Expect`
 *                      期望判定 ⇒ 语料同时充当**回归语料**。
 *      2026-10-24  rev3  加**五个老靶子**（样式 / 图像 / 文本 / 布局 / 事件）的
 *                      对抗语料；`Sample` 增 `expectCodes`（**具体期望码**）与
 *                      `fontNeed`（**字体需求**，供 text 靶子做跨机器口径）。
 *============================================================================*/
#ifndef XGUI_TESTS_FUZZ_COMMON_FUZZCORPUS_H
#define XGUI_TESTS_FUZZ_COMMON_FUZZCORPUS_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "XGUI/Core/Status.h"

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

/// 样本的**字体需求**（跨机器口径的唯一依据）。
///
/// 说明：**期望码按种子钉，不按机器钉** ⇒ 需要字体的样本必须声明"需要哪一类
/// 字形"⇒ 判定时**探测字体可用性**（有/无）⇒ 据此把期望码集合收窄到本机
/// 情形 ⇒ 同一份语料在"有字体"与"无字体"的机器上都给出**确定且可解释**的结果。
enum class FontNeed : int32_t {
    kNone = 0,   ///< 不需要字体（编码 / 语法层面即可判定 ⇒ 跨机器一致）
    kLatin = 1,  ///< 需要拉丁字形覆盖（内建字体即可 ⇒ 实际总是"有"）
    kCjk = 2,    ///< 需要 CJK 字形覆盖（**取决于机器上有没有相应字体**）
};

/// 一条对抗语料（名字 + 字节 + 期望判定）。
///
/// 说明：名字是**稳定的短标识**（进报告、进台账、进复核清单）⇒ 不含绝对
/// 路径、不含时间戳 ⇒ 报告可逐字节比对。
struct Sample {
    std::string name;             ///< 样本名（稳定标识）
    std::vector<uint8_t> bytes;   ///< 样本字节
    Expect expect = Expect::kReject;  ///< 期望判定（回归语料的钉子）
    /// **具体期望码集合**（判定＝引擎返回的码必须命中其一）。
    ///
    /// 说明：空 ⇒ 该样本**只判"接受 / 拒绝"**（弱判定）⇒ 新加的语料必须填它。
    /// ⚠ `kReject` 样本的集合里**不得**含 `XG_OK`（否则"畸形被接受"也算兑现）。
    std::vector<XgStatus> expectCodes;
    FontNeed fontNeed = FontNeed::kNone;  ///< 字体需求（仅 text 靶子关心）
};

/// 语料钉子的**核对结果**（供报告与台账引用）。
struct ExpectReport {
    int32_t total = 0;          ///< 样本总数
    int32_t accepted = 0;       ///< 判定为"合法输入被接受"的样本数
    int32_t rejected = 0;       ///< 判定为"畸形输入被拒"的样本数
    int32_t mismatched = 0;     ///< **期望未兑现**的样本数（必须为 0）
    std::string firstBadName;   ///< 第一个不兑现的样本名（空 = 全部兑现）
    XgStatus firstGot = XG_OK;  ///< 第一个不兑现样本的引擎实际返回码
    std::vector<XgStatus> firstExpected;  ///< 第一个不兑现样本的期望码集合
};

/// 状态码的可读写法（报告用）。
///
/// @param[in] st 状态码。
/// @return 码的名字（未登记的码 ⇒ `"XG_<十进制数值>"`）。
std::string StatusName(XgStatus st);

/// 把期望码集合拼成可读串（报告用；形如 `XG_TEXT_NO_FONT|XG_OK`）。
///
/// @param[in] codes 码集合。
/// @return 拼接结果（空集合 ⇒ 空串）。
std::string JoinCodes(const std::vector<XgStatus>& codes);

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

/// 样式表（QSS）对抗语料集（老靶子 `style`）。
///
/// @return 样本列表（顺序固定）。
/// @note 覆盖：合法基础规则 / 合法多规则 / 合法深度 64 段；未知属性、未知颜色名、
///       rgb() 分量越界、非法枚举值、未闭合声明块、无选择器、深度 65 段。
std::vector<Sample> StyleSamples();

/// 图像（BMP）对抗语料集（老靶子 `image`）。
///
/// @return 样本列表（顺序固定）。
/// @note 覆盖：合法 2×2 24 位 BMP；魔数错、头截断、8 位色深、RLE 压缩、宽高为零、
///       负宽度、像素区截断、像素炸弹（声明尺寸超限）、PNG 魔数。
/// @note ⚠ **样本字节是 BMP 本体**；落盘时写成十六进制文本（与 `image` 靶子的
///       种子解码口径一致）。
std::vector<Sample> ImageSamples();

/// 文本（UTF-8）对抗语料集（老靶子 `text`）。
///
/// @return 样本列表（顺序固定）。
/// @note 覆盖：合法 ASCII、合法 CJK；截断的多字节序列、落单续字节、非法首字节、
///       过长编码（C0/C1）、代理区码点、> U+10FFFF、E0 过长、F5 非法首字节。
/// @note ⚠ **CJK 样本的期望码是集合** `{XG_OK, XG_TEXT_NO_FONT}`（两种都是合法
///       判定）⇒ 由 `fontNeed = kCjk` 配合**字体探测**收窄到本机情形。
std::vector<Sample> TextSamples();

/// 布局（约束图）对抗语料集（老靶子 `layout`）。
///
/// @return 样本列表（顺序固定）。
/// @note 覆盖：合法单约束、合法链式、合法无环图；**成环**（`XG_LAYOUT_CYCLE`）。
/// @note ⚠ 种子格式**承载不了尺寸类约束** ⇒ "互斥（`XG_LAYOUT_INFEASIBLE`）"
///       这条路径**不可由语料到达**（实测：同形状样本一律 `XG_OK`）⇒ 不钉它。
std::vector<Sample> LayoutSamples();

/// 事件序列对抗语料集（老靶子 `event`）。
///
/// @return 样本列表（顺序固定）。
/// @note 覆盖：少量事件（必须全部投递成功）、指针移动洪水（**合并**路径）、
///       按键洪水（**队列限额拒绝**路径 ⇒ 必须返回 `XG_INPUT_QUEUE_OVERFLOW`）。
std::vector<Sample> EventSamples();

/// 造一份**覆盖 CJK 码点 U+4E2D 的位图字体**（XGBF1 格式，代码现造）。
///
/// @return 字体字节流（XGBF1）。
/// @note 用途：**复现"有字体"环境**。text 靶子的期望码集合依赖"机器上有没有
///       覆盖 CJK 的字体"⇒ 注入这份字体（宿主字体来源入口）后，回退链里就有了
///       覆盖 U+4E2D 的 face ⇒ 排版从 `XG_TEXT_NO_FONT` 变成 `XG_OK`
///       ⇒ **两种字体环境都能在本机复现**，不依赖宿主机恰好装了什么字体。
std::vector<uint8_t> CjkProbeFont();

/// 核对一个样本的期望判定（**对具体期望码**的断言）。
///
/// @param[in]  sample    样本（含期望码集合）。
/// @param[in]  got       引擎实际返回码。
/// @param[in]  expected  本次使用的期望码集合（**已按环境收窄**）。
/// @param[out] report    核对结果（累加计数；失败样本记名与实际码）。
/// @return true 表示该样本的期望兑现。
/// @note ⚠ `expected` 为空 ⇒ **判定是空的**（恒真）⇒ 记为不兑现（不许"静默绿"）。
/// ⚠ `kReject` 样本的期望集合含 `XG_OK` ⇒ 语料本身写错了 ⇒ 记为不兑现。
bool MatchExpect(const Sample& sample, XgStatus got, const std::vector<XgStatus>& expected,
                 ExpectReport* report);

/// 语料落盘一致性：落盘文件必须与**代码现造**的样本逐字节相同。
///
/// @param[in]  samples  样本表。
/// @param[in]  dirName  语料子目录名（相对语料根）。
/// @param[in]  suffix   文件后缀（含点）。
/// @param[in]  hexText  true = 落盘是十六进制文本（解码后比较）；false = 原始字节。
/// @param[out] outName  不一致时的样本名（空 = 全部一致）。
/// @return true 表示全部一致。
/// @note 语料与代码漂移会在这里**当场报红**（落盘文件不再由代码生成 ⇒ 不可复现）。
bool CheckCorpusOnDisk(const std::vector<Sample>& samples, const char* dirName, const char* suffix,
                       bool hexText, std::string* outName);

}  // namespace corpus
}  // namespace fuzz

#endif /* XGUI_TESTS_FUZZ_COMMON_FUZZCORPUS_H */
