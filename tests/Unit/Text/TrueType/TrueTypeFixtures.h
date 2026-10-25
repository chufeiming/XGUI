/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TrueTypeFixtures.h
 *  模块:   tests（单元测试） / text（字体引擎）
 *  职责:   字节级自造的最小 TrueType 字体构件（零外部资产依赖）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **为什么必须自造字体**：仓内没有任何字体资产，且本仓有过"黄金基线是
 *      Git LFS 指针 ⇒ 门禁恒 SKIPPED"的教训 ⇒ 测试**不得依赖任何外部字体
 *      文件**。故本文件在内存里拼出一份结构合法的最小 TrueType 字体，
 *      正常路径与对抗路径共用同一份构件。
 *
 *      **构件可被逐字节变异**：对抗路径要造出"截断 / 越界 / 重叠 / 缺表 /
 *      非法 cmap / loca 不一致 / 自引用复合字形 / 点数爆炸"等坏字体 ⇒ 构件
 *      把各表在文件中的偏移一并暴露，测试可**按偏移精确打坏某个字段**，
 *      而不是"随机改几个字节"（随机变异判据无法定位 ⇒ 判红也没用）。
 *------------------------------------------------------------------------------
 *  依赖:   无（纯字节拼装）
 *  导出:   xguitest 的最小 TrueType 字体构件
 *  不变量: 构件产出的字体除显式变异外**结构合法**（可被真实解析器接受）
 *  线程:   无状态（纯函数式构件）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（W-F 字体引擎组：TrueType 解析测试资产）
 *      2026-10-25  rev2  **彩色表构件**（W-COLOR）：COLR v0 / CPAL / CBDT /
 *                      CBLC 的字节级构件与对抗旋钮（版本越界、调色板下标越界、
 *                      位图格式替换、ppem/位深替换）。
 *============================================================================*/
#ifndef XGUI_TESTS_UNIT_TEXT_TRUETYPE_FIXTURES_H
#define XGUI_TESTS_UNIT_TEXT_TRUETYPE_FIXTURES_H

#include <stdint.h>

#include <string>
#include <utility>
#include <vector>

namespace xguitest {

/// 最小字体里的字形布局（**固定编号**，测试按编号取字形）。
enum MiniGlyph : uint16_t {
    kGlyphNotdef = 0,  ///< 简单字形：方框
    kGlyphA      = 1,  ///< 简单字形：三角形（含一个控制点）
    kGlyphComp   = 2,  ///< 复合字形：引用 kGlyphA 并平移
    kGlyphEmpty  = 3,  ///< 空字形（loca 两端相等）
    kGlyphB      = 4,  ///< 简单字形：小方框（落在 hmtx 尾段里）
};

/// 最小字体的字形总数。
constexpr uint16_t kMiniGlyphCount = 5;

/// 简单字形的一个点（字体单位）。
struct GlyphPoint {
    int32_t x = 0;
    int32_t y = 0;
    bool    onCurve = true;
};

/// 复合字形的一个分量。
struct GlyphComponent {
    uint16_t glyphIndex = 0;  ///< 被引用的字形号
    int32_t  dx = 0;          ///< 偏移 x（父坐标系）
    int32_t  dy = 0;          ///< 偏移 y（父坐标系）
    int16_t  scale = 0x4000;  ///< 统一缩放（F2Dot14；0x4000 = 1.0）
    bool     useScale = false;///< 是否带缩放变换
    bool     pointAligned = false;  ///< 不置 ARGS_ARE_XY_VALUES ⇒ 点对齐
    int32_t  parentPoint = 0;       ///< 点对齐时的父点号
    int32_t  childPoint = 0;        ///< 点对齐时的子点号
};

/// COLR 的一层（构件用）。
struct ColorLayerSpec {
    uint16_t glyphId = 0;       ///< 该层使用的字形号
    uint16_t paletteIndex = 0;  ///< CPAL 调色板下标
};

/// COLR 的一个基字形（构件用）。
struct ColorBaseSpec {
    uint16_t glyphId = 0;                    ///< 基字形号
    std::vector<ColorLayerSpec> layers;      ///< 该基字形的图层（自底向上）
};

/// 调色板颜色（构件用；**BGRA** 字节序，与 OpenType 一致）。
struct PaletteColorSpec {
    uint8_t blue = 0;
    uint8_t green = 0;
    uint8_t red = 0;
    uint8_t alpha = 0;
};

/// CBDT 的一张字形位图（构件用）。
struct ColorBitmapSpec {
    uint16_t glyphId = 0;      ///< 字形号
    uint16_t imageFormat = 17u;///< 17 = 小度量 + PNG；1 = 小度量 + 原始点阵
    uint8_t width = 0;         ///< 像素宽
    uint8_t height = 0;        ///< 像素高
    int8_t bearingX = 0;       ///< 左边距（像素）
    int8_t bearingY = 0;       ///< 上边距（像素，正值向上）
    uint8_t advance = 0;       ///< 推进量（像素）
    std::vector<uint8_t> payload;  ///< PNG 字节或原始点阵字节
};

/// 大端写入辅助。
void putU8(std::vector<uint8_t>* out, uint8_t value);
void putU16(std::vector<uint8_t>* out, uint16_t value);
void putU32(std::vector<uint8_t>* out, uint32_t value);
void putI16(std::vector<uint8_t>* out, int16_t value);
void putI32(std::vector<uint8_t>* out, int32_t value);
/// 就地改写大端 u16（对抗路径按偏移打坏字段）。
void patchU16(std::vector<uint8_t>* bytes, size_t offset, uint16_t value);

/// 就地改写大端 u32（对抗路径按偏移打坏字段）。
void patchU32(std::vector<uint8_t>* bytes, size_t offset, uint32_t value);

/// 构造简单字形数据（字形头 + 轮廓 + 指令 + 标志 + 坐标）。
std::vector<uint8_t> buildSimpleGlyph(const std::vector<std::vector<GlyphPoint>>& contours,
                                      int32_t xMin, int32_t yMin, int32_t xMax, int32_t yMax);

/// 构造复合字形数据（字形头 + 分量记录）。
std::vector<uint8_t> buildCompositeGlyph(const std::vector<GlyphComponent>& components,
                                          int32_t xMin, int32_t yMin, int32_t xMax, int32_t yMax);

/// 拼好的最小字体（字节 + 各表在文件中的偏移）。
struct MiniFont {
    std::vector<uint8_t> bytes;
    uint32_t headOffset = 0;
    uint32_t hheaOffset = 0;
    uint32_t maxpOffset = 0;
    uint32_t hmtxOffset = 0;
    uint32_t cmapOffset = 0;
    uint32_t locaOffset = 0;
    uint32_t glyfOffset = 0;
    uint32_t glyfLength = 0;
    uint32_t nameOffset = 0;
    uint32_t colrOffset = 0;   ///< COLR 表偏移（0 = 无该表）
    uint32_t cpalOffset = 0;   ///< CPAL 表偏移（0 = 无该表）
    uint32_t cbdtOffset = 0;   ///< CBDT 表偏移（0 = 无该表）
    uint32_t cblcOffset = 0;   ///< CBLC 表偏移（0 = 无该表）
    uint16_t numGlyphs = 0;              ///< 字形总数
    uint16_t chainFirstGlyph = 0;        ///< 复合链的首个字形号（0 = 无链）
    uint16_t chainLength = 0;            ///< 复合链长度
    uint16_t explodeSimpleGlyph = 0;     ///< 点数爆炸用的简单字形号（0 = 无）
    uint16_t explodeCompositeGlyph = 0;  ///< 点数爆炸用的复合字形号（0 = 无）
};

/// 最小 TrueType 字体构件。
///
/// 说明：每个旋钮对应一条对抗路径；默认状态下的产物是**结构合法**的字体。
class MiniFontBuilder {
public:
    MiniFontBuilder();

    /// sfnt 版本号（改成非法值 ⇒ BAD_HEADER）。
    MiniFontBuilder& withSfntVersion(uint32_t value);
    /// loca 格式（0 = 短，1 = 长）。
    MiniFontBuilder& withIndexToLocFormat(int16_t value);
    /// 每 em 格数（0 ⇒ 非法；> 16384 ⇒ 触限额）。
    MiniFontBuilder& withUnitsPerEm(uint16_t value);
    /// hmtx 中独立度量的条数（其后共享最后一条推进量）。
    MiniFontBuilder& withNumberOfHMetrics(uint16_t value);
    /// cmap 主子表格式（4 / 6 / 12）。
    MiniFontBuilder& withCmapFormat(uint16_t value);
    /// 删掉某张表（必需表缺失）。
    MiniFontBuilder& withoutTable(const std::string& tag);
    /// 表的物理排布顺序（tag 字符串列表；缺省用默认顺序）。
    MiniFontBuilder& withTableOrder(const std::vector<std::string>& order);
    /// 追加一个**非法**的 cmap 子表（偏移越界 ⇒ 该子表被跳过）。
    MiniFontBuilder& withBrokenCmapSubtable();
    /// 追加一个**内容损坏**的 cmap 子表（偏移合法但 length 非法 ⇒ 解析失败被跳过）。
    MiniFontBuilder& withCorruptCmapSubtable();
    /// 让 cmap **只**含非法子表（⇒ 全部非法，整体失败）。
    MiniFontBuilder& withOnlyBrokenCmapSubtable();
    /// 让复合字形引用自身（⇒ 展开深度爆表）。
    MiniFontBuilder& withSelfReferencingComposite();
    /// 追加一段复合字形链（每层引用上一层，链长 > 深度上限 ⇒ 触限额）。
    MiniFontBuilder& withCompositeChain(uint16_t chainLength);
    /// 追加"点数爆炸"的复合字形（触发轮廓点上限）。
    MiniFontBuilder& withPointExplosion(uint16_t components, uint16_t pointsPerComponent);
    /// 让复合字形带缩放变换（WE_HAVE_A_SCALE）。
    MiniFontBuilder& withScaledComposite(int16_t scale);
    /// 让复合字形带**点对齐**分量（第二个分量按点号对齐）。
    MiniFontBuilder& withPointAlignedComposite();
    /// 追加哑表（把 numTables 顶过上限）。
    MiniFontBuilder& withDummyTables(uint16_t count);
    /// 让某张表的 offset+length 越界。
    MiniFontBuilder& withOutOfRangeTable(const std::string& tag);
    /// 让两张表的区间重叠。
    MiniFontBuilder& withOverlappingTables();
    /// 让 loca 比 numGlyphs 少一个条目。
    MiniFontBuilder& withShortLoca();
    /// 截断到指定字节数。
    MiniFontBuilder& truncatedTo(size_t bytes);

    /// ★ 加入**彩色表**（COLR v0 + CPAL + CBDT + CBLC）。
    ///
    /// 说明：默认构造出"教科书式"的彩色字体 —— 基字形 `kGlyphA` 有两层
    ///       （下层 = `kGlyphNotdef`/调色板 0，上层 = `kGlyphA`/调色板 1），
    ///       调色板两项，`kGlyphB` 在 ppem=16 的 strike 里有一张 PNG 位图。
    MiniFontBuilder& withColorTables();

    /// 只加入 COLR + CPAL（**不含**位图彩色）。
    MiniFontBuilder& withColorLayersOnly();

    /// 自定义 COLR 的基字形（须先调 `withColorLayersOnly` 或 `withColorTables`）。
    MiniFontBuilder& withColorBases(const std::vector<ColorBaseSpec>& bases);

    /// 自定义 CPAL 调色板（须先调 `withColorLayersOnly` 或 `withColorTables`）。
    MiniFontBuilder& withPaletteColors(const std::vector<PaletteColorSpec>& colors);

    /// 自定义 CBDT 位图（须先调 `withColorTables`）。
    MiniFontBuilder& withColorBitmaps(const std::vector<ColorBitmapSpec>& bitmaps);

    /// COLR 的版本号（1 ⇒ v1 的 Paint 子文法 ⇒ 本波**不支持**）。
    MiniFontBuilder& withColrVersion(uint16_t version);

    /// 把某个图层的调色板下标改成**越界**值（对抗路径）。
    MiniFontBuilder& withBadPaletteIndex();

    /// CBDT 字形位图的数据格式（17 = 小度量 + PNG；1 = 小度量 + 原始点阵）。
    MiniFontBuilder& withBitmapImageFormat(uint16_t imageFormat);

    /// CBLC strike 的每 em 像素数。
    MiniFontBuilder& withBitmapPpem(uint8_t ppem);

    /// CBLC strike 的位深（32 ⇒ BGRA 原始点阵）。
    MiniFontBuilder& withBitmapBitDepth(uint8_t bitDepth);

    /// 拼装字体。
    MiniFont build() const;

private:
    uint32_t sfntVersion_ = 0x00010000u;
    int16_t  locFormat_ = 0;
    uint16_t unitsPerEm_ = 1000u;
    uint16_t hMetricCount_ = 2u;
    uint16_t cmapFormat_ = 4u;
    std::vector<std::string> omitted_;
    std::vector<std::string> order_;
    bool brokenCmap_ = false;
    bool corruptCmap_ = false;
    bool onlyBrokenCmap_ = false;
    bool selfRef_ = false;
    uint16_t chainLength_ = 0u;
    uint16_t explodeComponents_ = 0u;
    uint16_t explodePoints_ = 0u;
    int16_t  compositeScale_ = 0;
    bool     scaledComposite_ = false;
    bool     pointAlignedComposite_ = false;
    uint16_t dummyTables_ = 0u;
    std::string outOfRangeTag_;
    bool overlap_ = false;
    bool shortLoca_ = false;
    size_t truncateTo_ = 0u;
    bool colorTables_ = false;      ///< 加入彩色表（COLR/CPAL/CBDT/CBLC）
    bool colorLayersOnly_ = false;  ///< 只加入 COLR + CPAL（无位图彩色）
    uint16_t colrVersion_ = 0u;     ///< COLR 版本号
    bool badPaletteIndex_ = false;  ///< 调色板下标越界（对抗路径）
    uint16_t bitmapImageFormat_ = 17u;  ///< CBDT 字形位图格式
    uint8_t bitmapPpem_ = 16u;      ///< CBLC strike 的 ppem
    uint8_t bitmapBitDepth_ = 32u;  ///< CBLC strike 的位深
    std::vector<ColorBaseSpec> colorBases_;
    std::vector<PaletteColorSpec> paletteColors_;
    std::vector<ColorBitmapSpec> colorBitmaps_;
};

}  // namespace xguitest

#endif /* XGUI_TESTS_UNIT_TEXT_TRUETYPE_FIXTURES_H */
