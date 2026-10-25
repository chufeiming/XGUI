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
 *  依赖:   core/status、core/handle、core/mem、draw/path
 *  导出:   XgFontFormat、XgFontStyle、XgFontWeight、XgFontStretch、
 *          XgGlyphColorSource、XgGlyphBitmapFormat、XgTextErrorKind、
 *          XgFontDesc、XgFontMetrics、
 *          XgFontVariation、XgTextErrorInfo、XgFont_AskDesc/AskMetrics/
 *          AskGlyphId/AskCoverage/AskColorSource/AskVariations/
 *          AskEmbeddingRights/AskErrorInfo、XgFont_AskCapabilities/
 *          OpenMemory/AskLastOpenError/OpenPath/Close/AskOutline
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
 *      2026-10-23  rev3  **纯追加**（批次 6 议题一：宿主注入字体源）：
 *                      ① 能力位 `XG_FONT_CAP_*`（宿主能力探测）；
 *                      ② `XgFont_OpenMemory` / `XgFont_OpenPath` / `XgFont_Close`：
 *                         宿主把**自己的**字体字节交给引擎（独立实例，不经字体库）；
 *                      ③ `XgFont_AskOutline`：字形轮廓 → **L2 `XgPath`**（06 篇 §0
 *                         把"字形轮廓转路径"归 L2 ⇒ 复用 Path，**不另立平行点序列**）；
 *                      ④ 依赖增补 core/mem（arena）与 draw/path（轮廓载体）。
 *      2026-10-23  rev4  **注释级订正**（零 ABI 改动）：「内核不执行文件系统
 *                      IO」的出处由「12 篇 §7」（实为「隐私」章）改为
 *                      **01 篇 §8**（最小权限：内核不执行文件系统/网络操作）。
 *      2026-10-25  rev5  **纯追加**（W-COLOR 彩色字体 COLR/CBDT）：新增枚举
 *                      `XgGlyphBitmapFormat`（彩色位图的**数据格式**：PNG /
 *                      原始 BGRA ⇒ **无 JPEG**，OpenType 无该形态）⇒ 与既有
 *                      `XgGlyphColorSource`（来源）同族互补。
 *                      **不改任何既有签名 / 枚举值 / 结构体字段**。
 *============================================================================*/
#ifndef XGUI_TEXT_FONT_H
#define XGUI_TEXT_FONT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Path.h"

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

/// 彩色位图的数据格式 [STABLE]
/// 说明：与 `XgGlyphColorSource` 同族——彩色来源说"从哪来"，本枚举说"字节怎么解"
///       （解码属 L2 绘制层；L3 只交付**原始字节**与格式标签，不做图像解码）。
/// ⚠ **没有 JPEG**：OpenType 的 EBDT/CBDT 字形位图格式里**不存在** JPEG 形态
///       （现行规范只定义 PNG 形态 17/18/19 与原始点阵形态 1/2/5/6/7）。
typedef enum XgGlyphBitmapFormat {
    XG_GLYPH_BITMAP_NONE = 0,  ///< 无位图
    XG_GLYPH_BITMAP_PNG  = 1,  ///< PNG（OpenType CBDT 字形位图格式 17/18/19）
    XG_GLYPH_BITMAP_RAW  = 2   ///< 原始 BGRA（OpenType CBDT 字形位图格式 1/2/5/6/7，bitDepth=32）
} XgGlyphBitmapFormat;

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
 * @retval XG_UNSUPPORTED  字体含本层不支持的彩色格式（如 COLR v1 的 Paint 子文法）。
 * @retval XG_TEXT_FONT_PARSE 彩色表结构非法（字节偏移经 `XgFont_AskErrorInfo` 取回）。
 * @retval XG_TEXT_FONT_LIMIT 彩色表记录数触限额（限额在分配之前检查）。
 * @note 单色字形返回 `XG_GLYPH_COLOR_NONE`；彩色能力需渲染侧显式开启
 *       （06 篇 §3.3）。
 * @note **本接口是能力查询，不受 `XG_TEXT_FLAG_COLOR_GLYPH` 约束**（恒如实回答）；
 *       开关只作用于**取资源**的 `XgGlyph_AskColorLayers` / `AskColorPalette` /
 *       `AskColorBitmap` 三个导出（渲染层先问来源、再按开关取资源）。
 * @note 本层只认 **COLR v0 / CPAL / CBDT / CBLC**；含 `SVG ` / `sbix` 表的字体
 *       本层**不返回** `XG_GLYPH_COLOR_SVG`（该枚举值当前不可达）。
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
 * @note **彩色表是惰性解析的** ⇒ 打开字体时没有失败记录；失败发生在**第一次
 *       彩色查询**时 ⇒ 本接口会报出那次失败的类别、**字节偏移**与**表名**。
 * @see XgTextErrorInfo
 */
XgStatus XgFont_AskErrorInfo(XgFont font, XgTextErrorInfo* out);

/* ───────────────────────────────────────────────────────────────────────────
 * 字体源能力位（宿主能力探测用；`XgFont_AskCapabilities` 返回当前值）
 * 说明：位为 0 ⇒ **该能力当前不可用**，调用方应**换一条路**而不是重试
 *       （与 MILD 级语义一致：能力缺失不是操作失败）。
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_FONT_CAP_MEMORY    0x0001u  ///< 支持从内存字节打开单个字体
#define XG_FONT_CAP_PATH      0x0002u  ///< 支持从路径打开单个字体（**本波不支持 ⇒ 恒 0**）
#define XG_FONT_CAP_TRUETYPE  0x0004u  ///< 支持 TrueType（glyf+loca）字体
#define XG_FONT_CAP_OUTLINE   0x0008u  ///< 支持字形轮廓提取（转 L2 路径）
#define XG_FONT_CAP_DB_SOURCE 0x0010u  ///< 字体库支持宿主注入字体源

/**
 * @brief 查询字体源相关能力位（宿主能力探测）。[STABLE]
 * @param[out] outCaps 能力位掩码（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM outCaps 为空。
 * @note 位为 0 表示该能力**当前不可用**（例如 `XG_FONT_CAP_PATH`）⇒ 调用方
 *       应改走别的路径，而不是把失败当成故障重试。
 * @see XG_FONT_CAP_MEMORY
 */
XgStatus XgFont_AskCapabilities(uint32_t* outCaps);

/**
 * @brief 从内存字节打开单个字体（宿主注入）。[STABLE]
 * @param[in]  bytes    字体字节（不可空；内核**拷贝持有**，调用方可立即释放）。
 * @param[in]  size     字节数（> 0 且不超过 `XG_FONT_MAX_FILE_BYTES`）。
 * @param[out] outFont  新建的字体句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM        bytes/outFont 为空，或 size == 0。
 * @retval XG_TEXT_FONT_PARSE  字节不是可解析的字体（结构非法/损坏/非字体）。
 * @retval XG_TEXT_FONT_LIMIT  触及解析限额（字节数/字形数/轮廓点数/坐标范围）。
 * @retval XG_TEXT_FONT_UNSUPPORTED 格式本波不支持（如 'OTTO' 即 CFF/CFF2）。
 * @note 打开的字体**独立于字体库**：宿主持有句柄，用 `XgFont_Close` 释放。
 * @note **内核不做文件系统 IO**（12 篇 §7）⇒ 宿主读出字节后调用本接口。
 * @note **失败不写出参**：失败时 *outFont **原样不动**；失败细节（字节偏移/
 *       表名）经 `XgFont_AskLastOpenError` 取回（12 篇 §3「失败可定位」）。
 * @see XgFont_Close
 * @see XgFont_AskLastOpenError
 */
XgStatus XgFont_OpenMemory(const uint8_t* bytes, size_t size, XgFont* outFont);

/**
 * @brief 取最近一次字体打开**失败**的定位信息。[STABLE]
 * @param[out] out 错误信息（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 记录的是**当前线程**最近一次失败的打开/注入尝试；本线程没有失败
 *       记录时 `kind` 为 `XG_TEXT_ERROR_NONE`、`byteOffset` 为 -1。
 * @note `tableTag` 是**借用**指针（指向内核内部存储，下次失败即被覆盖）。
 * @see XgTextErrorInfo
 */
XgStatus XgFont_AskLastOpenError(XgTextErrorInfo* out);

/**
 * @brief 从路径打开单个字体（**本波不支持**）。[STABLE]
 * @param[in]  path    字体文件路径（UTF-8；本波仅用于校验参数）。
 * @param[out] outFont 新建的字体句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   path/outFont 为空。
 * @retval XG_UNSUPPORTED 内核最小权限、**不做文件系统 IO**（01 篇 §8 最小权限）：
 *                      宿主读出字节后调用 `XgFont_OpenMemory`。
 * @note 该能力位 `XG_FONT_CAP_PATH` **恒为 0** ⇒ 宿主可先探测再调用。
 * @see XgFont_OpenMemory
 */
XgStatus XgFont_OpenPath(const char* path, XgFont* outFont);

/**
 * @brief 关闭注入字体（释放其资源）。[STABLE]
 * @param[in] font 字体句柄（由 `XgFont_OpenMemory` 取得）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    font 为空句柄。
 * @retval XG_STALE_HANDLE 句柄已失效（重复关闭）。
 * @retval XG_WRONG_THREAD 字体对象绑定创建线程（跨线程关闭被拒）。
 * @retval XG_UNSUPPORTED  该字体由**字体库**管理（应由 `XgFontDb_Close` 释放）。
 * @note 关闭后该句柄的一切访问返回 `XG_STALE_HANDLE`。
 * @see XgFont_OpenMemory
 */
XgStatus XgFont_Close(XgFont font);

/**
 * @brief 取字形轮廓（转换为 L2 路径）。[STABLE]
 * @param[in]  font    字体句柄。
 * @param[in]  glyphId 字形编号。
 * @param[in]  arena   路径的分配域（不可空；路径为 **arena-scoped**）。
 * @param[out] out     新建的路径（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM        arena/out 为空。
 * @retval XG_STALE_HANDLE     字体句柄悬空。
 * @retval XG_WRONG_THREAD     字体对象绑定创建线程（跨线程访问被拒）。
 * @retval XG_RANGE            字形编号越界。
 * @retval XG_TEXT_FONT_UNSUPPORTED 该字体无轮廓数据（位图字体）。
 * @retval XG_TEXT_FONT_LIMIT  轮廓超出限额（点数上限或坐标超出可表示范围）。
 * @note 坐标为**字体单位**（未按字号缩放）⇒ 调用方按目标字号自行缩放。
 * @note 轮廓表达为 L2 `XgPath`（二次贝塞尔段）——**不另立与 Path 平行的点序列
 *       格式**（06 篇 §0：字形轮廓转路径归 L2）。
 * @see XgPath
 */
XgStatus XgFont_AskOutline(XgFont font, uint32_t glyphId, XgArena* arena, XgPath** out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_TEXT_FONT_H */
