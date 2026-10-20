/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Shaping.h
 *  模块:   text（L3 文本与字体） / shaping（整形管线）
 *  职责:   文本整形契约：脚本识别、OpenType 特性应用、簇形成与字形定位
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **整形只做"字符 → 字形"，不做段落**：HarfBuzz 官方原文明确它不处理
 *      BiDi、不做断行、不做两端对齐，且要求"同字体、同脚本、同语言、同方向"
 *      的连续片段单独整形（底本 §1.1）。故本层入口是**一个同属性片段**，
 *      不是一段文本。
 *
 *      **簇值不可当字符下标用**：整形会改写簇值，最终簇值才代表真实簇
 *      （底本 §1.3 第 4 条）。故本层同时输出**字形 → 字符区间**的反查表
 *      （`XgGlyphRun::clusters`），光标、选区与无障碍统一走这张表。
 *
 *      **默认特性集是契约的一部分**：全局 7 个 + 水平 7 个 + 竖直 `vert`
 *      + 分数斜线三件套，且有 Hangul/Indic/Khmer 的例外（底本 §1.3 第 1 条）。
 *      少一个特性就是一类字形错误，故特性 tag 在本头以常量固化。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、text/font、text/bidi
 *  导出:   XgShapingScript、XgClusterLevel、XgTextFeature、XgShapedItem、
 *          XgGlyphRun、XgShapingParams、XgShapingStats、
 *          XgShaping_Shape、AskStats、AskClusterMap
 *  不变量: 输出的 glyphCount >= 0 且 clusters 数组与之一一对应；
 *          clusters 在 MONOTONE 簇级别下非递减；整形失败不改写 *out
 *  线程:   immutable（纯计算；缓存驻留在整形器内部，由其亲和线程独占）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L3 文本与字体）
 *============================================================================*/
#ifndef XGUI_TEXT_SHAPING_H
#define XGUI_TEXT_SHAPING_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Text/BiDi.h"
#include "XGUI/Text/Font.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ───────────────────────────────────────────────────────────────────────────
 * 整形限额（防 DoS；检查在分配之前）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_TEXT_MAX_TEXT_BYTES 1048576 ///< 单次整形输入字节上限（1 MiB）
#define XG_TEXT_MAX_GLYPHS      65536   ///< 单次整形输出字形数上限
#define XG_TEXT_MAX_FEATURES    64      ///< 单次整形的用户特性条数上限
#define XG_TEXT_MAX_SCRIPTS     32      ///< 单段落内出现的脚本数上限

/* ───────────────────────────────────────────────────────────────────────────
 * OpenType 特性 tag（4 字节大端序常量；与 GSUB/GPOS 中的 tag 一一对应）
 * 说明：默认启用的集合来自 HarfBuzz 官方文档（底本 §1.3 第 1 条）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_FEATURE_TAG_ABVM 0x6162766Du  ///< abvm（基线垂直居中）
#define XG_FEATURE_TAG_BLWM 0x626C776Du  ///< blwm（基线水平居中）
#define XG_FEATURE_TAG_CCMP 0x63636D70u  ///< ccmp（字形合成/分解）
#define XG_FEATURE_TAG_LOCL 0x6C6F636Cu  ///< locl（本地化字形）
#define XG_FEATURE_TAG_MARK 0x6D61726Bu  ///< mark（标记定位）
#define XG_FEATURE_TAG_MKMK 0x6D6B6D6Bu  ///< mkmk（标记对标记定位）
#define XG_FEATURE_TAG_RLIG 0x726C6967u  ///< rlig（必需连字）
#define XG_FEATURE_TAG_CALT 0x63616C74u  ///< calt（上下文替换）
#define XG_FEATURE_TAG_CLIG 0x636C6967u  ///< clig（上下文连字）
#define XG_FEATURE_TAG_CURS 0x63757273u  ///< curs（游标连接）
#define XG_FEATURE_TAG_DIST 0x64697374u  ///< dist（字距调整）
#define XG_FEATURE_TAG_KERN 0x6B65726Eu  ///< kern（字偶调整）
#define XG_FEATURE_TAG_LIGA 0x6C696761u  ///< liga（标准连字）
#define XG_FEATURE_TAG_RCLT 0x72636C74u  ///< rclt（必需上下文替换）
#define XG_FEATURE_TAG_VERT 0x76657274u  ///< vert（竖排替换）
#define XG_FEATURE_TAG_NUMR 0x6E756D72u  ///< numr（分子）
#define XG_FEATURE_TAG_DNOM 0x646E6F6Du  ///< dnom（分母）
#define XG_FEATURE_TAG_FRAC 0x66726163u  ///< frac（分数）
#define XG_FEATURE_TAG_INIT 0x696E6974u  ///< init（连接起始形，阿拉伯系）
#define XG_FEATURE_TAG_MEDI 0x6D656469u  ///< medi（连接中间形，阿拉伯系）
#define XG_FEATURE_TAG_FINA 0x66696E61u  ///< fina（连接终止形，阿拉伯系）
#define XG_FEATURE_TAG_ISOL 0x69736F6Cu  ///< isol（孤立形，阿拉伯系）

/// 书写系统（用于特性集与回退链分叉）[STABLE]
typedef enum XgShapingScript {
    XG_SCRIPT_COMMON    = 0,  ///< 通用（符号、数字、标点）
    XG_SCRIPT_LATIN     = 1,  ///< 拉丁
    XG_SCRIPT_ARABIC    = 2,  ///< 阿拉伯
    XG_SCRIPT_HEBREW    = 3,  ///< 希伯来
    XG_SCRIPT_DEVANAGARI= 4,  ///< 天城文（印度语系）
    XG_SCRIPT_HAN       = 5,  ///< 汉字
    XG_SCRIPT_HANGUL    = 6,  ///< 谚文
    XG_SCRIPT_KATAKANA  = 7,  ///< 片假名
    XG_SCRIPT_THAI      = 8,  ///< 泰文
    XG_SCRIPT_UNKNOWN   = 9   ///< 未知（按 COMMON 处理）
} XgShapingScript;

/// 簇级别（簇的合并粒度与单调性）[STABLE]
typedef enum XgClusterLevel {
    XG_CLUSTER_LEVEL_MONOTONE_GRAPHEMES = 0,  ///< 按扩展字素簇合并且单调（默认）
    XG_CLUSTER_LEVEL_MONOTONE_CHARACTERS = 1,  ///< 按字符合并且单调
    XG_CLUSTER_LEVEL_GRAPHEMES         = 2,  ///< 按字素簇合并不保证单调
    XG_CLUSTER_LEVEL_CHARACTERS         = 3   ///< 按字符合并不保证单调
} XgClusterLevel;

/// OpenType 特性请求 [STABLE]
typedef struct XgTextFeature {
    uint32_t tag;   ///< 特性 tag（`XG_FEATURE_TAG_*`）
    uint16_t value; ///< 0 关闭 / 1 开启 / 2..32768 附加值
    int32_t  start; ///< 作用区间起点（字符索引）；-1 = 全局
    int32_t  end;   ///< 作用区间终点（字符索引）；-1 = 全局
} XgTextFeature;

/// 整形输入片段（同一属性的连续文本）[STABLE]
typedef struct XgShapedItem {
    const char* text;        ///< arena-scoped：片段 UTF-8
    int32_t     textBytes;   ///< 片段字节数
    int32_t     logicalBegin;///< 在原段落中的逻辑起始偏移
    int32_t     logicalEnd;  ///< 在原段落中的逻辑结束偏移
    XgHandle    font;        ///< 实际命中的字体（已含回退）
    uint8_t     script;      ///< XgShapingScript
    uint8_t     direction;   ///< XgTextDirection
    uint16_t    clusterLevel;///< XgClusterLevel
} XgShapedItem;

/// 整形输出：字形序列与簇映射 [STABLE]
/// 说明：四个数组均为 **arena-scoped**（随 Arena 整体释放）
typedef struct XgGlyphRun {
    XgHandle         font;        ///< 产出该 run 的字体
    int32_t          glyphCount;  ///< 字形数
    int32_t          logicalBegin;///< 本 run 覆盖的逻辑区间起点
    int32_t          logicalEnd;  ///< 本 run 覆盖的逻辑区间终点
    float            advance;     ///< 总推进量（逻辑像素）
    float            ascent;      ///< 本 run 的 ascent（行盒用）
    float            descent;     ///< 本 run 的 descent（行盒用）
    const uint32_t*  glyphIds;    ///< arena-scoped：字形编号
    const float*     xOffsets;    ///< arena-scoped：字形相对 run 起点的 x 偏移
    const float*     yOffsets;    ///< arena-scoped：字形相对基线的 y 偏移
    const int32_t*   clusters;    ///< arena-scoped：每字形对应的字符起始偏移
} XgGlyphRun;

/// 整形参数 [STABLE]
typedef struct XgShapingParams {
    int32_t             structSize;  ///< **必须** = sizeof(XgShapingParams)
    int32_t             featureCount;///< 用户特性条数（<= XG_TEXT_MAX_FEATURES）
    const XgTextFeature* features;   ///< 用户特性数组（可空）
    const char*         language;    ///< BCP 47 语言标签（可空 = 用上次值）
    uint8_t             script;      ///< XgShapingScript
    uint8_t             direction;   ///< XgTextDirection
    uint8_t             clusterLevel;///< XgClusterLevel
    uint8_t             normalize;   ///< 非 0 = 先做 Unicode 归一化
    float               stretchScale;///< 横向拉伸系数（1.0 = 不拉伸）
} XgShapingParams;

/// 整形缓存统计 [STABLE]
typedef struct XgShapingStats {
    int64_t planCount;   ///< 整形计划条目数
    int64_t resultCount; ///< 整形结果条目数
    int64_t planHits;    ///< 计划命中次数
    int64_t resultHits;  ///< 结果命中次数
    int64_t missCount;   ///< 未命中次数
    int64_t evictedCount;///< 淘汰次数
    int64_t liveBytes;   ///< 当前占用字节（近似值）
} XgShapingStats;

/**
 * @brief 整形一个同属性文本片段。[STABLE]
 * @param[in]  font   字体句柄（已由回退链选定）。
 * @param[in]  text   片段 UTF-8（不可空）。
 * @param[in]  bytes  片段字节数（> 0）。
 * @param[in]  params 整形参数（不可空；`structSize` 必须正确）。
 * @param[out] out    整形结果（失败时不写）。
 * @param[in]  arena  结果数组的分配域（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM font/text/params/out/arena 为空，或 bytes <= 0。
 * @retval XG_TEXT_ENCODING 片段不是合法 UTF-8。
 * @retval XG_TEXT_TOO_LONG 片段字节数超过 `XG_TEXT_MAX_TEXT_BYTES`。
 * @retval XG_TEXT_GLYPH_MISSING 字体不覆盖片段中的字符且无回退可用。
 * @retval XG_OOM           Arena 配额不足。
 * @note 归一化开启时，归一化会改变字符数；此时 `clusters` 仍按**原片段**的
 *       字节偏移给出，调用方无需再做映射。
 * @warning 输出中的所有数组为 **arena-scoped**，Arena 释放后即失效。
 * @see XgShaping_AskClusterMap
 */
XgStatus XgShaping_Shape(XgFont font, const char* text, int32_t bytes,
                          const XgShapingParams* params, XgGlyphRun* out, XgArena* arena);

/**
 * @brief 取整形缓存统计。[STABLE]
 * @param[out] out 统计输出（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 计数为进程级累计值，读取本身不加锁（近似值）。
 * @see XgShapingStats
 */
XgStatus XgShaping_AskStats(XgShapingStats* out);

/**
 * @brief 字形 → 字符区间反查。[STABLE]
 * @param[in]  run         整形结果（不可空）。
 * @param[in]  glyphIndex  字形下标（0 <= < run->glyphCount）。
 * @param[out] outCharBegin 字符区间起点（失败时不写）。
 * @param[out] outCharEnd   字符区间终点（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM run/outCharBegin/outCharEnd 为空。
 * @retval XG_RANGE        glyphIndex 越界。
 * @note 字符区间以**片段内的字节偏移**给出；光标与选区必须经此表换算，
 *       不得直接使用字形下标（06 篇 §4.2）。
 * @see XgGlyphRun
 */
XgStatus XgShaping_AskClusterMap(const XgGlyphRun* run, int32_t glyphIndex,
                                  int32_t* outCharBegin, int32_t* outCharEnd);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_TEXT_SHAPING_H */
