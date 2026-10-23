/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Font.h
 *  模块:   text（L3 文本与字体） / font（字体描述、度量与可变轴）
 *  职责:   字体对象的只读查询契约：描述、度量、码点覆盖、彩色来源、可变轴、嵌入权限
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **字体是句柄不是结构**：`XgFont` 已在 `Core/Handle.h` 定义为 `XgHandle`
 *      别名（对象类 `XG_CLASS_FONT`），本头只提供**只读查询**。理由是字体的
 *      生命周期必须与对象表一致——字体被卸载后，旧句柄必须能被判为悬空
 *      （`XG_STALE_HANDLE`）而不是指向已释放的轮廓数据（06 篇 §3.1）。
 *
 *      **度量一律以逻辑像素给出，字号是入参**：字体本身不携带字号。理由是同一
 *      字体在 12px 与 24px 下是两套度量，绑在字体对象上会让"改字号"变成
 *      "换字体"（缓存键膨胀、误失效）。度量在调用时按 `pixelSize` 换算
 *      （06 篇 §7.2）。
 *
 *      **字体是外部不可信输入**：解析失败必须**给出字节偏移**而不是一句
 *      "解析失败"——否则宿主无法定位到损坏的表。本头用 `XgTextErrorInfo` 承载
 *      偏移、错误类别与相关表名（12 篇 §3「失败可定位」）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XgFontFormat、XgFontStyle、XgFontWeight、XgFontStretch、
 *          XgGlyphColorSource、XgTextErrorKind、XgFontDesc、XgFontMetrics、
 *          XgFontVariation、XgTextErrorInfo、XgFont_AskDesc/AskMetrics/
 *          AskGlyphId/AskCoverage/AskColorSource/AskVariations/
 *          AskEmbeddingRights/AskErrorInfo
 *  不变量: 码点查询失败时不得改写 *outGlyphId；覆盖率数组长度与入参 count 一致；
 *          解析错误信息的 byteOffset 落在字体文件范围内
 *  线程:   thread-affine（字体对象绑定创建线程；度量表为 immutable 数据，
 *          可跨线程只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L3 文本与字体）
 *      2026-10-23  rev2  **注释级订正**（零 ABI 改动、**常量值不变**）：解析限额段补
 *                      "**限额的可达性由读取宽度决定，不由常量值决定**"——读
 *                      `numGlyphs` 必须用 u32（u16 路径上该闸门结构上不可达 ⇒
 *                      不得依赖它做防线，须另设等价且真实的闸门）。依据：06 篇 §2.3
 *                      同步订正（此前把 65536 改成 65535 的推理**不成立**，已撤回）。
 *============================================================================*/
#ifndef XGUI_TEXT_FONT_H
#define XGUI_TEXT_FONT_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ───────────────────────────────────────────────────────────────────────────
 * 解析限额（12 篇 §2.3 字体解析行；检查必须在分配之前）
 * 说明：这些是**硬上限**，宿主可调低、不可调高。
 *
 * ⚠ **限额的"可达性"由读取宽度决定，不由常量值决定**：`numGlyphs` 在格式里是
 *    u16，但**恶意字体可以声明超限值** ⇒ 读取它必须用 **u32**（`maxp` 字段
 *    按 u16 读会把超限值读成 0 ⇒ 闸门形同虚设）。于是同一道闸门在**不同读取
 *    路径上可达性不同**：u32 路径**有效**；u16 路径**结构上不可达** ⇒
 *    后者**不得**依赖它做防线，须另设等价且真实的闸门（cmap 条目数上限、
 *    `loca` 必须容纳 `numGlyphs+1` 个条目）。
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_FONT_MAX_TABLES          256       ///< 表目录条目上限
#define XG_FONT_MAX_FILE_BYTES      33554432  ///< 字体文件字节上限（32 MiB）
#define XG_FONT_MAX_GLYPHS          65536     ///< numGlyphs 上限（u16 字形号域的槽数：id 0..65535）
#define XG_FONT_MAX_UNITS_PER_EM    16384     ///< unitsPerEm 上限
#define XG_FONT_MAX_TABLE_DEPTH     16        ///< 表结构嵌套深度上限
#define XG_FONT_MAX_COMPOSITE_DEPTH 8         ///< 复合字形嵌套深度上限
#define XG_FONT_MAX_OUTLINE_POINTS  65536     ///< 单字形轮廓点数上限
#define XG_FONT_MAX_OUTLINE_BYTES   1048576   ///< 单字形轮廓字节上限（1 MiB）

/* ───────────────────────────────────────────────────────────────────────────
 * 嵌入权限位（OpenType OS/2 表 fsType；仅取与嵌入相关的三位）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_FONT_FSTYPE_NO_EMBEDDING       0x0002u  ///< 禁止嵌入
#define XG_FONT_FSTYPE_RESTRICTED_LICENSE 0x0004u  ///< 仅限可编辑文档内嵌入
#define XG_FONT_FSTYPE_PREVIEW_AND_PRINT  0x0008u  ///< 允许预览与打印

/// 字体格式 [STABLE]
typedef enum XgFontFormat {
    XG_FONT_FORMAT_UNKNOWN  = 0,  ///< 未知或待探测
    XG_FONT_FORMAT_TRUETYPE = 1,  ///< TrueType（glyf + loca）
    XG_FONT_FORMAT_CFF      = 2,  ///< OpenType CFF
    XG_FONT_FORMAT_CFF2     = 3,  ///< OpenType CFF2（可变字体）
    XG_FONT_FORMAT_BITMAP   = 4   ///< 内建位图字体
} XgFontFormat;

/// 字体样式 [STABLE]
typedef enum XgFontStyle {
    XG_FONT_STYLE_NORMAL  = 0,  ///< 正体
    XG_FONT_STYLE_ITALIC  = 1,  ///< 斜体
    XG_FONT_STYLE_OBLIQUE = 2   ///< 倾斜体（无真斜体轮廓时合成）
} XgFontStyle;

/// 字体权重度（对应 OpenType OS/2 usWeightClass）[STABLE]
typedef enum XgFontWeight {
    XG_FONT_WEIGHT_THIN        = 100,  ///< 极细
    XG_FONT_WEIGHT_EXTRA_LIGHT = 200,  ///< 特细
    XG_FONT_WEIGHT_LIGHT       = 300,  ///< 细
    XG_FONT_WEIGHT_NORMAL      = 400,  ///< 常规
    XG_FONT_WEIGHT_MEDIUM      = 500,  ///< 中等
    XG_FONT_WEIGHT_SEMI_BOLD   = 600,  ///< 半粗
    XG_FONT_WEIGHT_BOLD        = 700,  ///< 粗
    XG_FONT_WEIGHT_EXTRA_BOLD  = 800,  ///< 特粗
    XG_FONT_WEIGHT_BLACK       = 900   ///< 黑体
} XgFontWeight;

/// 字体拉伸度（对应 OpenType OS/2 usWidthClass）[STABLE]
typedef enum XgFontStretch {
    XG_FONT_STRETCH_ULTRA_CONDENSED = 50,  ///< 超窄
    XG_FONT_STRETCH_EXTRA_CONDENSED  = 62,  ///< 特窄
    XG_FONT_STRETCH_CONDENSED        = 75,  ///< 窄
    XG_FONT_STRETCH_SEMI_CONDENSED   = 87,  ///< 半窄
    XG_FONT_STRETCH_NORMAL           = 100, ///< 常规
    XG_FONT_STRETCH_SEMI_EXPANDED    = 112, ///< 半宽
    XG_FONT_STRETCH_EXPANDED         = 125, ///< 宽
    XG_FONT_STRETCH_EXTRA_EXPANDED   = 150, ///< 特宽
    XG_FONT_STRETCH_ULTRA_EXPANDED   = 200  ///< 超宽
} XgFontStretch;

/// 字形彩色来源 [STABLE]
/// 说明：彩色是**渲染期**能力，不影响排版（06 篇 §3.3）
typedef enum XgGlyphColorSource {
    XG_GLYPH_COLOR_NONE   = 0,  ///< 单色（默认）
    XG_GLYPH_COLOR_LAYERS = 1,  ///< COLR / CPAL 图层
    XG_GLYPH_COLOR_BITMAP = 2,  ///< CBDT / CBLC 或 sbix 位图
    XG_GLYPH_COLOR_SVG    = 3   ///< SVG 表
} XgGlyphColorSource;

/// 字体解析错误类别 [STABLE]
typedef enum XgTextErrorKind {
    XG_TEXT_ERROR_NONE           = 0,  ///< 无错误
    XG_TEXT_ERROR_BAD_HEADER     = 1,  ///< sfnt 头非法
    XG_TEXT_ERROR_TABLE_RANGE    = 2,  ///< 表区间越界
    XG_TEXT_ERROR_TABLE_MISSING  = 3,  ///< 必需表缺失
    XG_TEXT_ERROR_LIMIT_EXCEEDED = 4,  ///< 触及解析限额
    XG_TEXT_ERROR_GLYPH_CORRUPT  = 5,  ///< 字形数据非法
    XG_TEXT_ERROR_UNICODE        = 6   ///< Unicode 数据非法
} XgTextErrorKind;

/// 字体描述（不可变、可比较）[STABLE]
/// 说明：`family` 指向的字符串由**调用方持有**，内核只读取不缓存指针
typedef struct XgFontDesc {
    const char*  family;        ///< 家族名（UTF-8，NUL 结尾）；NULL = 无偏好
    XgFontStyle  style;         ///< 样式
    XgFontWeight weight;        ///< 权重度
    XgFontStretch stretch;      ///< 拉伸度
    float        sizePx;        ///< 字号（逻辑像素，> 0）
    uint32_t     featureBits;   ///< 启用的 OpenType 特性位掩码
    uint32_t     variationHash; ///< 可变轴快照哈希（0 = 无轴约束）
} XgFontDesc;

/// 字体度量（逻辑像素）[STABLE]
typedef struct XgFontMetrics {
    float    ascent;             ///< 基线以上高度
    float    descent;            ///< 基线以下深度（正值）
    float    lineGap;            ///< 建议行间距
    float    underlinePosition;  ///< 下划线基线偏移
    float    underlineThickness; ///< 下划线厚度
    float    strikeoutPosition;  ///< 删除线基线偏移
    float    strikeoutThickness; ///< 删除线厚度
    float    emSize;             ///< 1 em 的逻辑像素尺寸
    uint32_t unitsPerEm;         ///< 字体单位每 em 格数
    int32_t  glyphCount;         ///< 字形总数
} XgFontMetrics;

/// 可变字体轴项 [STABLE]
typedef struct XgFontVariation {
    uint32_t tag;   ///< 轴 tag（4 字节，如 'wght'）
    float    value; ///< 期望值（越界时由内核夹紧到合法区间）
} XgFontVariation;

/// 解析失败定位信息 [STABLE]
/// 说明：`byteOffset` 是**字体文件内的字节偏移**，是排障的第一手线索
typedef struct XgTextErrorInfo {
    uint32_t    kind;       ///< XgTextErrorKind
    int32_t     byteOffset; ///< 失败处字节偏移（-1 = 不适用）
    const char* tableTag;   ///< 出错表名（4 字符，NULL = 不适用）
    int32_t     codepoint;  ///< 相关码点（-1 = 不适用）
} XgTextErrorInfo;

/**
 * @brief 取字体描述（家族、样式、权重度、度量来源）。[STABLE]
 * @param[in]  font 字体句柄。
 * @param[out] out  字体描述（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 字体句柄悬空（世代号不匹配）。
 * @note 返回的 `family` 指向字体内部存储，**borrowed**：字体失效后立即失效，禁止释放。
 * @see XgFont_AskMetrics
 */
XgStatus XgFont_AskDesc(XgFont font, XgFontDesc* out);

/**
 * @brief 取指定字号下的字体度量（逻辑像素）。[STABLE]
 * @param[in]  font      字体句柄。
 * @param[in]  pixelSize 字号（逻辑像素，> 0）。
 * @param[out] out       度量输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空或 pixelSize <= 0。
 * @retval XG_STALE_HANDLE 字体句柄悬空。
 * @note 度量随字号变化；可变字体的 `opsz` 轴会改变轮廓，故同一字体的不同字号
 *       度量不可互换（06 篇 §3.3.2）。
 * @see XgFont_AskDesc
 */
XgStatus XgFont_AskMetrics(XgFont font, float pixelSize, XgFontMetrics* out);

/**
 * @brief 码点 → 字形编号。[STABLE]
 * @param[in]  font      字体句柄。
 * @param[in]  codepoint Unicode 码点。
 * @param[out] outGlyphId 字形编号（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM         outGlyphId 为空。
 * @retval XG_STALE_HANDLE      字体句柄悬空。
 * @retval XG_TEXT_GLYPH_MISSING 该字体不覆盖该码点（调用方应沿回退链继续查找）。
 * @note 未覆盖时**不写** *outGlyphId，调用方据此决定是否回退（06 篇 §3.3）。
 * @see XgFont_AskCoverage
 */
XgStatus XgFont_AskGlyphId(XgFont font, uint32_t codepoint, uint32_t* outGlyphId);

/**
 * @brief 批量判定码点覆盖情况。[STABLE]
 * @param[in]  font       字体句柄。
 * @param[in]  codepoints 码点数组（不可空）。
 * @param[in]  count      码点个数（> 0）。
 * @param[out] outCovered 覆盖标志数组，每码点一字节（1 = 覆盖）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    codepoints 或 outCovered 为空，或 count <= 0。
 * @retval XG_STALE_HANDLE 字体句柄悬空。
 * @note 数组长度必须与 count 一致；写坏长度是调用方责任（无长度参数可校验）。
 * @see XgFont_AskGlyphId
 */
XgStatus XgFont_AskCoverage(XgFont font, const uint32_t* codepoints, int32_t count,
                             uint8_t* outCovered);

/**
 * @brief 取字形的彩色来源（渲染期用）。[STABLE]
 * @param[in]  font     字体句柄。
 * @param[in]  glyphId  字形编号。
 * @param[out] out      彩色来源（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 字体句柄悬空。
 * @retval XG_RANGE        glyphId 超出该字体的字形范围。
 * @note 单色字形返回 `XG_GLYPH_COLOR_NONE`；彩色能力需渲染侧显式开启
 *       （06 篇 §3.3）。
 */
XgStatus XgFont_AskColorSource(XgFont font, uint32_t glyphId, XgGlyphColorSource* out);

/**
 * @brief 取可变字体轴清单（两段式）。[STABLE]
 * @param[in]  font     字体句柄。
 * @param[out] out      轴项数组（失败时不写）。
 * @param[in]  max      数组容量（元素个数）。
 * @param[out] outCount 实际轴数（失败时不写；容量不足时写入需求数）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 或 outCount 为空。
 * @retval XG_OVERFLOW   容量不足（*outCount 写入需求数；out 内容不可依赖）。
 * @retval XG_STALE_HANDLE 字体句柄悬空。
 * @note 非可变字体返回成功且 *outCount == 0。
 * @see XgFontVariation
 */
XgStatus XgFont_AskVariations(XgFont font, XgFontVariation* out, int32_t max,
                               int32_t* outCount);

/**
 * @brief 取字体的嵌入权限位。[STABLE]
 * @param[in]  font      字体句柄。
 * @param[out] outFlags  权限位掩码（`XG_FONT_FSTYPE_*` 的按位或；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    outFlags 为空。
 * @retval XG_STALE_HANDLE 字体句柄悬空。
 * @note 读取不到 OS/2 表时按**禁止嵌入**处理（保守默认，06 篇 §3.6）。
 */
XgStatus XgFont_AskEmbeddingRights(XgFont font, uint32_t* outFlags);

/**
 * @brief 取最近一次解析失败的定位信息。[STABLE]
 * @param[in]  font 字体句柄。
 * @param[out] out  错误信息（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 字体句柄悬空。
 * @note 无失败记录时 `kind` 为 `XG_TEXT_ERROR_NONE`、`byteOffset` 为 -1。
 * @see XgTextErrorInfo
 */
XgStatus XgFont_AskErrorInfo(XgFont font, XgTextErrorInfo* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_TEXT_FONT_H */
