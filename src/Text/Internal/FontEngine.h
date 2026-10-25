/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FontEngine.h
 *  模块:   text（L3 文本与字体） / fontengine（TrueType 解析与字形轮廓提取）
 *  职责:   TrueType（glyf+loca）字体引擎的内部模型与入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **轮廓表与彩色表必须惰性解析**：字体文件是外部不可信输入，"打开字体"要在
 *      分配之前把限额查清（12 篇 §2.3），而"读一个字形的轮廓"才是重活。故本模块
 *      把解析切成两段：`open()` 只做 sfnt 头 + 表目录 + head/hhea/maxp/cmap
 *      （+ 可选 name/post/OS2），`outlineOf()` 首次被调用时才解析 loca+glyf
 *      （06 篇 §2.3 的边界）。**彩色表（COLR/CPAL/CBDT/CBLC）同样惰性**——彩色是
 *      **渲染期**能力（06 篇 §3.5），不查彩色的字体不该为它付费。
 *      `outlinesParsed()` / `metricsParsed()` / `colorParsed()` 把这条边界做成
 *      **可观测**的事实，测试据此断言"打开时确实没付轮廓的代价"。
 *
 *      **错误必须可定位**：解析失败要报出**文件绝对字节偏移**（不是表内相对
 *      偏移），宿主据此能直接跳到损坏处。公共面 `XgTextErrorInfo` 已有
 *      kind/byteOffset/tableTag 三件套，故内部沿用其类别枚举
 *      （`XgTextErrorKind`），但**另加 `unsupported` 标志**：CFF2/OTTO 这类
 *      "格式合法但本波不实现"是 MILD 降级而非文件损坏，必须与"解析失败"
 *      分开，否则调用方会把"不支持"当成"文件坏了"而丢弃字体。
 *
 *      **复合字形用显式栈展开**：复合字形可嵌套，恶意字体能让嵌套指数级
 *      展开。展开器用固定深度栈（`XG_FONT_MAX_COMPOSITE_DEPTH`）+ 轮廓点
 *      上限双重闸门，**全程无递归**（12 篇 §3 / 06 篇 §2.4）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、text/font
 *  导出:   xgui::text 的字体引擎内部模型（内部）
 *  不变量: face **借用**调用方的字节缓冲（不拷贝）⇒ 调用方须保证字节在
 *          face 存活期间有效；解析失败时 face 不被提交（调用方拿不到半写状态）
 *  线程:   ctx-confined（face 由创建线程独占；打开后只读，惰性解析结果缓存在
 *          face 内，不跨线程共享）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（W-F 字体引擎组：TrueType 解析与字形轮廓提取）
 *      2026-10-25  rev2  **彩色字体（COLR/CPAL/CBDT/CBLC）内部模型**：新增
 *                      `ColorLayer` / `PaletteColor` / `ColorBitmap` 三个结构体
 *                      与 `colorSourceOf` / `colorLayersOf` / `colorPaletteOf` /
 *                      `colorBitmapOf` 四个入口（**惰性**解析，与轮廓表同一边界）。
 *============================================================================*/
#ifndef XGUI_TEXT_INTERNAL_FONTENGINE_H
#define XGUI_TEXT_INTERNAL_FONTENGINE_H

#include <stddef.h>
#include <stdint.h>

#include <map>
#include <string>
#include <vector>

#include "XGUI/Core/Status.h"
#include "XGUI/Text/Font.h"

namespace xgui {
namespace text {

/// 字体引擎错误记录（内部模型）。
///
/// 说明：类别沿用公共面的 `XgTextErrorKind`（该枚举已含 BAD_HEADER /
/// TABLE_RANGE / TABLE_MISSING / LIMIT_EXCEEDED / GLYPH_CORRUPT），**字节
/// 偏移一律是字体文件内的绝对偏移**（不是表内相对偏移）。
struct FontEngineError {
    uint32_t kind = XG_TEXT_ERROR_NONE;  ///< XgTextErrorKind（类别）
    int32_t  byteOffset = -1;             ///< 失败处字节偏移（-1 = 不适用）
    char     tableTag[5] = {0};           ///< 出错表名（4 字符 + NUL）
    int32_t  codepoint = -1;              ///< 相关码点（-1 = 不适用）
    bool     unsupported = false;         ///< 格式/特性不受支持（MILD：降级非损坏）
};

/// 轮廓点（字体单位）。
/// 说明：`onCurve` 为 false 时该点是**控制点**（不在曲线上）。
struct OutlinePoint {
    int32_t x = 0;
    int32_t y = 0;
    bool    onCurve = true;
};

/// 一条轮廓（点链；首点与末点相接构成闭合段）。
struct OutlineContour {
    uint32_t firstPoint = 0;  ///< 首点在点数组中的下标
    uint32_t pointCount = 0;  ///< 本轮廓的点数
};

/// 字形轮廓（字体单位；未缩放）。
/// 说明：复合字形展开后是**多条轮廓的拼接**，不是一个轮廓（06 篇 §2.4）。
struct GlyphOutline {
    std::vector<OutlinePoint>   points;    ///< 轮廓点序列
    std::vector<OutlineContour> contours;  ///< 轮廓索引
    int32_t xMin = 0;   ///< 墨迹盒左（字体单位）
    int32_t yMin = 0;   ///< 墨迹盒下（字体单位）
    int32_t xMax = 0;   ///< 墨迹盒右（字体单位）
    int32_t yMax = 0;   ///< 墨迹盒上（字体单位）
};

/// 彩色字形的一个图层（COLR v0 的一层）。
///
/// 说明：COLR v0 的图层只有"字形号 + 调色板下标"两项（**没有**裁剪盒，也没有
/// Paint 形态）⇒ 模型只承载这两项；v1 的 Paint 子文法**本波不实现**。
struct ColorLayer {
    uint32_t glyphId = 0;       ///< 该层使用的字形号（单色轮廓）
    uint16_t paletteIndex = 0;  ///< CPAL 调色板下标
};

/// 调色板颜色项（CPAL；**BGRA** 字节序，与 OpenType 一致）。
struct PaletteColor {
    uint8_t blue = 0;
    uint8_t green = 0;
    uint8_t red = 0;
    uint8_t alpha = 0;
};

/// 彩色字形位图（CBDT/CBLC 里的一张字形位图）。
///
/// 说明：`data` **借用**字体字节（不拷贝）⇒ 随 face 存活期间有效。
struct ColorBitmap {
    const uint8_t* data = nullptr;  ///< borrowed：位图数据
    uint32_t dataSize = 0;          ///< 数据字节数
    int32_t  width = 0;             ///< 像素宽
    int32_t  height = 0;            ///< 像素高
    int32_t  bearingX = 0;          ///< 相对字形原点的左偏移（像素）
    int32_t  bearingY = 0;          ///< 相对字形原点的上偏移（像素）
    int32_t  advance = 0;           ///< 推进量（像素）
    XgGlyphBitmapFormat format = XG_GLYPH_BITMAP_NONE;  ///< 数据格式
    uint32_t ppem = 0;              ///< 所属 strike 的每 em 像素数
};

/// TrueType face（内部模型：一次解析的产物）。
///
/// 说明：只支持 TrueType 轮廓（glyf+loca）。CFF/CFF2（'OTTO' 头）本波
/// **明确不支持**（返回 `XG_UNSUPPORTED`），不返回伪成功（06 篇 §2.2）。
class TrueTypeFace {
public:
    TrueTypeFace() = default;

    /// 打开字体：解析 sfnt 头、表目录与元数据（head/hhea/maxp/cmap +
    /// 可选 name/post/OS2）。**轮廓表（glyf+loca）与 hmtx 不在此阶段解析**
    /// （惰性，见 06 篇 §2.3）。
    /// @param[in]  bytes   字体字节（**调用方持有**，face 借用不拷贝）。
    /// @param[in]  size    字节数。
    /// @param[out] outErr  错误记录（可为 nullptr；失败时填类别与字节偏移）。
    /// @return XG_OK 成功；XG_TEXT_NO_FONT 结构非法（该字体不可用）；
    ///         XG_TEXT_TOO_LONG 触及限额；XG_UNSUPPORTED 格式不支持（MILD）。
    /// @note 失败时 face 内容**未定义**，调用方不得继续使用。
    XgStatus open(const uint8_t* bytes, size_t size, FontEngineError* outErr);

    /// 码点 → 字形号。
    /// @param[in]  codepoint   Unicode 码点。
    /// @param[out] outGlyphId  字形号（未覆盖时**不改写**）。
    /// @return true 覆盖；false 未覆盖。
    bool glyphForCodepoint(uint32_t codepoint, uint32_t* outGlyphId) const;

    /// 取字形推进量（字体单位；首次调用时解析 hmtx）。
    /// @param[in]  glyphId    字形号。
    /// @param[out] outAdvance 推进量（失败时不写）。
    /// @param[out] outErr     错误记录（可为 nullptr）。
    /// @return XG_OK 成功；XG_RANGE 字形号越界；XG_TEXT_ENCODING 度量表非法。
    XgStatus advanceOf(uint32_t glyphId, int32_t* outAdvance, FontEngineError* outErr);

    /// 取字形轮廓（**首次调用时解析 loca+glyf**）。
    /// @param[in]  glyphId    字形号。
    /// @param[out] outOutline 轮廓（失败时不写）。
    /// @param[out] outErr     错误记录（可为 nullptr）。
    /// @return XG_OK 成功（**空字形也是成功**：产出空轮廓）；XG_RANGE 字形号
    ///         越界；XG_TEXT_ENCODING 字形数据非法；XG_TEXT_TOO_LONG 触限额。
    XgStatus outlineOf(uint32_t glyphId, GlyphOutline* outOutline, FontEngineError* outErr);

    /// 是否含 glyf+loca（TrueType 轮廓表齐备）。
    bool hasOutlineTables() const;

    /// 字形的彩色来源（**首次调用时解析 COLR/CPAL/CBDT/CBLC**）。
    /// @param[in]  glyphId    字形号。
    /// @param[out] outSource  彩色来源（失败时不写）。
    /// @param[out] outErr     错误记录（可为 nullptr）。
    /// @return XG_OK 成功；XG_RANGE 字形号越界；XG_TEXT_FONT_PARSE 彩色表非法。
    /// @note 字体**没有**彩色表时返回成功且 *outSource == XG_GLYPH_COLOR_NONE。
    XgStatus colorSourceOf(uint32_t glyphId, XgGlyphColorSource* outSource,
                           FontEngineError* outErr);

    /// 取彩色字形的图层（COLR v0）。
    /// @param[in]  glyphId    字形号。
    /// @param[out] outLayers  图层列表（**自底向上**的 z 序；失败时不写）。
    /// @param[out] outErr     错误记录（可为 nullptr）。
    /// @return XG_OK 成功（该字形无图层时列表为空）；XG_RANGE 字形号越界；
    ///         XG_TEXT_FONT_PARSE 彩色表非法。
    XgStatus colorLayersOf(uint32_t glyphId, std::vector<ColorLayer>* outLayers,
                            FontEngineError* outErr);

    /// 取字体的调色板（CPAL）。
    /// @param[out] outColors  颜色列表（失败时不写）。
    /// @param[out] outErr     错误记录（可为 nullptr）。
    /// @return XG_OK 成功（无 CPAL 时列表为空）；XG_TEXT_FONT_PARSE 表非法。
    XgStatus colorPaletteOf(std::vector<PaletteColor>* outColors, FontEngineError* outErr);

    /// 取彩色字形的位图（CBDT/CBLC；按 ppem 最接近选 strike）。
    /// @param[in]  glyphId    字形号。
    /// @param[in]  pixelSize  期望的像素尺寸（设备像素；> 0）。
    /// @param[out] outBitmap  位图（失败时不写）。
    /// @param[out] outErr     错误记录（可为 nullptr）。
    /// @return XG_OK 成功；XG_RANGE 字形号越界；XG_NOT_FOUND 该字形无位图；
    ///         XG_TEXT_FONT_PARSE 位图表非法。
    XgStatus colorBitmapOf(uint32_t glyphId, uint32_t pixelSize, ColorBitmap* outBitmap,
                            FontEngineError* outErr);

    /// 轮廓表是否已解析（惰性边界的可观测证据）。
    bool outlinesParsed() const { return outlinesParsed_; }

    /// hmtx 是否已解析（惰性边界的可观测证据）。
    bool metricsParsed() const { return metricsParsed_; }

    /// 彩色表是否已解析（惰性边界的可观测证据）。
    bool colorParsed() const { return colorParsed_; }

    /// 最近一次**彩色表**解析失败的定位信息（内部模型）。
    ///
    /// 说明：彩色表是**惰性**解析的 ⇒ 打开字体时没有失败记录 ⇒ 失败发生在
    ///   第一次彩色查询时 ⇒ 这条记录是"那次失败"的证据（12 篇 §3「失败可定位」）。
    const FontEngineError& colorError() const { return colorError_; }

    uint32_t unitsPerEm() const { return unitsPerEm_; }   ///< 每 em 格数
    int32_t  ascender() const { return ascender_; }       ///< ascent（字体单位）
    int32_t  descender() const { return descender_; }     ///< descent（字体单位）
    int32_t  lineGap() const { return lineGap_; }         ///< 行间距（字体单位）
    uint32_t numGlyphs() const { return numGlyphs_; }     ///< 字形总数
    uint32_t weightClass() const { return weightClass_; } ///< usWeightClass
    uint32_t fsType() const { return fsType_; }           ///< 嵌入权限位
    double   italicAngle() const { return italicAngle_; } ///< 倾斜角（度）
    const std::string& familyName() const { return family_; }  ///< 家族名

private:
    /// 表目录项。
    struct TableEntry {
        uint32_t tag = 0;      ///< 4 字节 tag（打包成 u32）
        uint32_t offset = 0;   ///< 表数据在文件中的绝对偏移
        uint32_t length = 0;   ///< 表数据长度
    };

    const TableEntry* findTable(uint32_t tag) const;

    /// 惰性解析 loca+glyf。
    XgStatus ensureOutlines(FontEngineError* outErr);

    /// 惰性解析 hmtx。
    XgStatus ensureMetrics(FontEngineError* outErr);

    /// 惰性解析彩色表（COLR/CPAL/CBDT/CBLC）。
    XgStatus ensureColor(FontEngineError* outErr);

    /// 解析 cmap（格式 4/6/12；部分子表非法 ⇒ 跳过该子表）。
    XgStatus parseCmap(FontEngineError* outErr);

    /// 解析一个 cmap 子表。
    /// @param[in]  base      cmap 表在文件中的偏移。
    /// @param[in]  length    cmap 表长度。
    /// @param[in]  platform  平台 ID。
    /// @param[in]  encoding  编码 ID。
    /// @param[in]  format    子表格式（4/6/12）。
    /// @param[in]  subOffset 子表在 cmap 表内的偏移。
    /// @param[out] out       码点 → 字形号映射。
    /// @param[out] outErr    错误记录（限额类失败时填 LIMIT_EXCEEDED）。
    /// @return 1 解析成功；0 子表非法（跳过）；-1 触及限额（整体失败）。
    int parseCmapSubtable(uint32_t base, uint32_t length, uint16_t platform,
                          uint16_t encoding, uint16_t format, uint32_t subOffset,
                          std::map<uint32_t, uint32_t>* out, FontEngineError* outErr);

    /// 解析可选表（name/post/OS2；失败即忽略，不影响可用性）。
    void parseOptionalTables();

    const uint8_t* bytes_ = nullptr;  ///< 借用的字体字节
    size_t         size_ = 0;          ///< 字节数
    std::vector<TableEntry> tables_;   ///< 表目录
    std::map<uint32_t, uint32_t> cmap_;///< 码点 → 字形号
    std::vector<uint32_t> loca_;       ///< 惰性：字形在 glyf 内的偏移
    std::vector<int32_t>  advances_;   ///< 惰性：各字形推进量
    std::vector<int32_t>  lsbs_;       ///< 惰性：各字形左边距
    std::string family_;               ///< 家族名（name 表）
    std::map<uint32_t, std::vector<ColorLayer>> colrLayers_;  ///< 惰性：基字形 → 图层
    std::vector<PaletteColor> cpal_;    ///< 惰性：CPAL 调色板
    std::map<uint32_t, std::vector<ColorBitmap>> cbdtIndex_;  ///< 惰性：字形号 → 各 strike 的位图
    uint32_t unitsPerEm_ = 1000u;
    uint32_t numGlyphs_ = 0u;
    uint32_t weightClass_ = 400u;
    uint32_t fsType_ = XG_FONT_FSTYPE_NO_EMBEDDING;
    double   italicAngle_ = 0.0;
    int32_t  ascender_ = 0;
    int32_t  descender_ = 0;
    int32_t  lineGap_ = 0;
    uint16_t numberOfHMetrics_ = 0u;
    int16_t  indexToLocFormat_ = 0;
    bool     outlinesParsed_ = false;
    bool     metricsParsed_ = false;
    bool     colorParsed_ = false;
    FontEngineError colorError_;  ///< 最近一次彩色表解析失败（惰性 ⇒ 可能为空）
};

}  // namespace text
}  // namespace xgui

#endif /* XGUI_TEXT_INTERNAL_FONTENGINE_H */
