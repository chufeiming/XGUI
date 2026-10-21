/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Unicode.h
 *  模块:   text（L3 文本与字体） / internal（内部数据模型）
 *  职责:   UTF-8 编解码、字符分类（脚本/双向/组合标记）、字素簇边界、
 *          NFC 子集与双向镜像表的内部实现
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是零第三方依赖的 Unicode 子集**：项目不做第三方字体引擎
 *      （00 篇 §2），故不引入 ICU/HarfBuzz 的数据文件，只保留排版必需的
 *      规则与分类表。**覆盖范围必须如实声明**（见下方"覆盖范围"块）。
 *
 *      **覆盖范围（务必与实现一致）**：
 *        · UTF-8：完整校验（拒绝过长编码、代理区码点、> U+10FFFF），**不做
 *          "尽力替换"**（12 篇 §3）。
 *        · 脚本识别：按区间表判定 9 个槽位（COMMON/LATIN/ARABIC/HEBREW/
 *          DEVANAGARI/HAN/HANGUL/KATAKANA/THAI）。**希腊文与西里尔文无枚举
 *          槽位 ⇒ 归入 LATIN**（西文整形规则）。
 *        · 双向分类：UAX #9 的 L/R/AL/EN/AN/WS/ON/ES/CS/ET/BN/NSM/B/S 精简表
 *          ——**不做完整的 Unicode 派生类别表**。
 *        · 字素簇：基字符 + 组合标记 + ZWJ 序列 + 变体选择符 + 肤色修饰符 +
 *          CRLF + 区域指示符对 + 谚文 L/V/T 组合。**不做完整 GB 规则集**
 *          （缺 Prepend/SpacingMark 的全部边界案例）。
 *        · 归一化：**NFC 子集**——仅拉丁重音组合（约 40 条 base+mark ⇒ 预组合）
 *          可合成/可分解。**不含完整 Unicode 规范化数据**（NFC/ NFD 皆非完全）。
 *        · 镜像：内置约 40 条 Bidi_Mirroring 常用条目（括号/引号/数学符号）。
 *
 *      **所有判定都是纯函数**：不持状态、不分配内存、不递归。
 *------------------------------------------------------------------------------
 *  依赖:   core/status
 *  导出:   xgui::text 的 Unicode 子集函数（内部）
 *  不变量: decodeUtf8 成功时 length ∈ [1,4]；encodeUtf8 输出恒为合法 UTF-8
 *  线程:   immutable（纯函数，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L3 文本层真实实现）
 *============================================================================*/
#ifndef XGUI_TEXT_INTERNAL_UNICODE_H
#define XGUI_TEXT_INTERNAL_UNICODE_H

#include <stdint.h>

#include "XGUI/Core/Status.h"

/// 双向字符类型（UAX #9 类别；**值互不相同**，供跨文件比较）。
enum XgBidiClass : uint8_t {
    XG_BC_L = 0,    ///< 强左向
    XG_BC_R = 1,    ///< 强右向
    XG_BC_AL = 2,   ///< 强右向（阿拉伯字母）
    XG_BC_EN = 3,   ///< 欧洲数字
    XG_BC_AN = 4,   ///< 阿拉伯数字
    XG_BC_ES = 5,   ///< 欧洲分隔符
    XG_BC_CS = 6,   ///< 通用分隔符
    XG_BC_ET = 7,   ///< 欧洲终止符
    XG_BC_WS = 8,   ///< 空白
    XG_BC_ON = 9,   ///< 其他中性
    XG_BC_NSM = 10, ///< 非间隔标记
    XG_BC_BN = 11,  ///< 边界中性
    XG_BC_B = 12,   ///< 段落分隔
    XG_BC_S = 13    ///< 段分隔
};

namespace xgui {
namespace text {

/// 单个码点的解码结果。
struct DecodedChar {
    uint32_t codepoint;  ///< 码点
    int32_t  offset;     ///< 起始字节偏移（相对片段起点）
    int32_t  length;     ///< UTF-8 字节长度（1..4）
};

/// 校验 UTF-8 字节序列（拒绝过长编码、代理区、越界码点）。
/// @param[in]  text          字节（不可空）。
/// @param[in]  length        字节数（>= 0）。
/// @param[out] outErrorOffset 首个非法序列的字节偏移（可空）。
/// @return XG_OK 合法；XG_TEXT_ENCODING 非法；XG_BAD_PARAM text 为空。
XgStatus validateUtf8(const char* text, int32_t length, int32_t* outErrorOffset);

/// 解码 text[offset] 处的下一个字符。
/// @return true 表示成功推进（out 被写）；false 表示越界或非法序列。
bool decodeUtf8(const char* text, int32_t length, int32_t offset, DecodedChar* out);

/// 码点 → UTF-8 字节。
/// @param[out] buf 至少 4 字节的缓冲。
/// @return 写入字节数（1..4）；码点非法时返回 0。
int32_t encodeUtf8(uint32_t codepoint, char* buf);

/// 脚本识别（返回 XgShapingScript 的值）。
uint8_t scriptOf(uint32_t codepoint);

/// 是否组合标记（Mn/Me 类）。
bool isCombiningMark(uint32_t codepoint);

/// 是否空白（ASCII 空白 + U+00A0 + U+2000..U+200A + U+3000）。
bool isSpace(uint32_t codepoint);

/// 是否表意文字（Han/Kana/Hangul）。
bool isIdeographic(uint32_t codepoint);

/// 是否西文词内字符（字母或数字）——用于"词内不断行"判定。
bool isAlphabetic(uint32_t codepoint);

/// 双向字符类型（UAX #9 类别字母：L/R/AL/EN/AN/WS/ON/ES/CS/ET/BN/NSM/B/S）。
uint8_t bidiClassOf(uint32_t codepoint);

/// 镜像码点；无镜像映射时返回 0。
uint32_t mirrorCodepoint(uint32_t codepoint);

/// NFC 子集：base + mark ⇒ 预组合码点；无对应预组合时返回 0。
uint32_t composeCanonical(uint32_t base, uint32_t mark);

/// NFC 子集：预组合码点 ⇒ base + mark；不可分解时返回 false。
bool decomposeCanonical(uint32_t codepoint, uint32_t* outBase, uint32_t* outMark);

}  // namespace text
}  // namespace xgui

#endif /* XGUI_TEXT_INTERNAL_UNICODE_H */
