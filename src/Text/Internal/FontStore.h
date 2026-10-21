/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FontStore.h
 *  模块:   text（L3 文本与字体） / internal（内部数据模型）
 *  职责:   字体 face 模型、L3 字体句柄注册表、XGBF1 字体字节格式与解析器
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **L3 自持字体句柄表**：Core 的对象表是 Core 私有头（depscan 明文规定
 *      "Internal 私有头只在本层内可见"），L0 也没有公开的"创建对象"入口
 *      ⇒ L3 维护自己的槽位表，句柄位布局仍遵 `XgHandle_Make`
 *      （partition|slot|gen），世代号语义与 L0 一致（ABA 防护）。
 *
 *      **分区号取 0x0000F0**：L0 对象表占 0、L7 控件表占 1、L6 布局表占 2、
 *      平台对象自 1 起、样式/主题占 20/21、菜单/树/视图占 0xFD/0xFE ⇒ 字体
 *      取一个未被占用的高位分区，跨层误用必被分区检查拦下。
 *
 *      **全局可变状态的唯一例外**：字体注册表是"按句柄索引的对象状态"，
 *      与 Core 对象表同类——句柄必须全局可解析（字体句柄要交给渲染层与
 *      控件层），故此处以**函数内 static** 持有（`fontRegistry()`），
 *      不使用可写的全局变量。
 *
 *      **字体字节来源由宿主提供，内核不读文件系统**：12 篇 §2「内核最小权限，
 *      不做文件系统 IO」。本层的字体字节有两条来路：
 *        ① **宿主注册**（`addFontSource`）：宿主把字体字节交给内核，内核解析
 *           并登记为 face。**公共 API 缺此注入点**（FontDb.h 冻结面只有
 *           `XgFontDb_Open`），故此处是**内部入口**，待负责人裁定公共形态。
 *        ② **内建兜底字体**：内核自带一份自研的位图字体（`BuiltinFont.h`），
 *           保证零配置下也有可用字体（否则 13 个控件永远没有字）。
 *      两条来路走**同一套解析器**，字节格式见下。
 *
 *      **XGBF1 字体字节格式**（小端；XGUI 自研，许可干净、无第三方二进制）：
 *        偏移  长度  字段
 *        0     4    magic = 'X','G','B','F'
 *        4     2    version = 1
 *        6     2    headerSize = 48
 *        8     2    unitsPerEm（1..16384）
 *        10    4    glyphCount（u32；**必须用 u32**：用 u16 时"65536 > 65535"
 *                     恒成立 ⇒ 限额检查形同虚设，且编译器会判"恒假比较"）
 *        14    2    ascent（字体单位，正值向上）
 *        16    2    descent（字体单位，正值向下）
 *        18    2    lineGap
 *        20    2    underlinePosition
 *        22    2    underlineThickness
 *        24    2    strikeoutPosition
 *        26    2    strikeoutThickness
 *        28    2    fsType（嵌入权限位）
 *        30    2    familyNameLen（字节数，UTF-8，不含 NUL）
 *        32    1    style（0 正体 / 1 斜体 / 2 倾斜）
 *        33    1    weight（usWeightClass / 100）
 *        34    1    stretch（usWidthClass / 100）
 *        35    1    flags（bit0 = 有 kern 段；bit1 = 有 lig 段）
 *        36    2    reserved（必须为 0）
 *        38    2    kernCount
 *        40    2    ligCount
 *        42    2    reserved2（必须为 0）
 *        44    4    bitmapBytes（位图段长度）
 *        48    …    家族名（familyNameLen 字节）
 *        …     …    字形表（glyphCount × 24 字节）
 *        …     …    位图段（bitmapBytes 字节：每字形 designWidth×designHeight）
 *        …     …    kern 段（kernCount × 12 字节：left/right/adjust）
 *        …     …    lig 段（ligCount × 10 字节：first/second/glyphIndex）
 *
 *      **字形表项（24 字节）**：
 *        0   4  codepoint（0xFFFFFFFF = 无直接码点映射，如 .notdef 与连字结果）
 *        4   4  advance（字体单位）
 *        8   4  bitmapOffset（相对位图段起点）
 *        12  2  inkWidth（字体单位）
 *        14  2  inkHeight（字体单位）
 *        16  2  left（墨迹左偏移，字体单位）
 *        18  2  top（墨迹上偏移，字体单位，正值向上）
 *        20  1  designWidth（位图像素宽）
 *        21  1  designHeight（位图像素高）
 *        22  2  reserved（必须为 0）
 *
 *      **解析必须先查后用**：每一段的区间都用"offset <= size && len <= size -
 *      offset"校验（防加法溢出），**限额检查全部发生在分配之前**
 *      （12 篇 §2.3）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、text/font
 *  导出:   xgui::text 的字体内部模型与解析器（内部）
 *  不变量: 句柄分区恒为 kFontPartition；face 的 glyphs 按 codepoint 升序
 *  线程:   ctx-confined（注册表由创建线程独占访问；度量数据只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L3 文本层真实实现）
 *============================================================================*/
#ifndef XGUI_TEXT_INTERNAL_FONTSTORE_H
#define XGUI_TEXT_INTERNAL_FONTSTORE_H

#include <stdint.h>

#include <deque>
#include <string>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Text/Font.h"

namespace xgui {
namespace text {

/// L3 字体句柄的分区号（与 L0/L6/L7 的分区号互不相同）。
constexpr uint32_t kFontPartition = 0x0000F0u;

/// XGBF1 格式的魔数与版本。
constexpr uint8_t kFontMagic[4] = {'X', 'G', 'B', 'F'};
constexpr uint16_t kFontFormatVersion = 1;
constexpr uint16_t kFontHeaderSize = 48;
constexpr uint32_t kGlyphNoCodepoint = 0xFFFFFFFFu;

/// 字形表项（内部模型）。
struct GlyphEntry {
    uint32_t codepoint;      ///< 码点（kGlyphNoCodepoint = 无直接映射）
    int32_t  advance;        ///< 推进量（字体单位）
    uint32_t bitmapOffset;   ///< 位图在位图段中的偏移
    uint32_t inkWidth;       ///< 墨迹宽（字体单位）
    uint32_t inkHeight;      ///< 墨迹高（字体单位）
    int32_t  left;           ///< 墨迹左偏移（字体单位）
    int32_t  top;            ///< 墨迹上偏移（字体单位，正值向上）
    uint8_t  designWidth;    ///< 位图宽（设计格）
    uint8_t  designHeight;   ///< 位图高（设计格）
    uint32_t glyphIndex;     ///< 本字形在 FontFace::glyphs 中的下标（= 公开字形号）
};

/// 连字表项（两字符 ⇒ 结果字形下标）。
struct LigatureEntry {
    uint32_t first;
    uint32_t second;
    uint16_t glyphIndex;
};

/// 字偶表项（字符对 ⇒ 调整量，字体单位）。
struct KernEntry {
    uint32_t left;
    uint32_t right;
    int32_t  adjust;
};

/// 字体 face（内部模型；一次解析的产物）。
struct FontFace {
    XgHandle handle = XG_HANDLE_NULL;  ///< 本 face 的句柄
    uint8_t  gen = 0;                  ///< 世代号
    XgThreadId owner = XG_THREAD_INVALID;  ///< 亲和线程
    bool     alive = false;            ///< 是否存活

    XgFontFormat format = XG_FONT_FORMAT_UNKNOWN;  ///< 字体格式
    std::string family;                            ///< 家族名（UTF-8）
    XgFontStyle  style = XG_FONT_STYLE_NORMAL;     ///< 样式
    XgFontWeight weight = XG_FONT_WEIGHT_NORMAL;   ///< 权重度
    XgFontStretch stretch = XG_FONT_STRETCH_NORMAL; ///< 拉伸度

    uint32_t unitsPerEm = 1000u;  ///< 每 em 格数
    int32_t  ascent = 0;          ///< ascent（字体单位）
    int32_t  descent = 0;         ///< descent（字体单位，正值向下）
    int32_t  lineGap = 0;         ///< 行间距（字体单位）
    int32_t  underlinePosition = 0;   ///< 下划线基线偏移（字体单位）
    int32_t  underlineThickness = 0;  ///< 下划线厚度（字体单位）
    int32_t  strikeoutPosition = 0;   ///< 删除线基线偏移（字体单位）
    int32_t  strikeoutThickness = 0;  ///< 删除线厚度（字体单位）
    uint32_t fsType = 0u;              ///< 嵌入权限位
    XgGlyphColorSource colorSource = XG_GLYPH_COLOR_NONE;  ///< 彩色来源

    float sizePx = 16.0f;  ///< face 绑定的字号（整形按它换算；字体本身不携带字号）

    std::vector<GlyphEntry>    glyphs;     ///< 字形表（文件顺序；连字表按此下标引用）
    std::vector<GlyphEntry>    sorted;     ///< 有码点映射的字形（按 codepoint 升序，查找用）
    std::vector<uint8_t>        bitmaps;    ///< 位图段（覆盖率 0..255）
    std::vector<LigatureEntry>  ligatures;  ///< 连字表
    std::vector<KernEntry>      kerning;    ///< 字偶表

    int32_t  notdefIndex = -1;   ///< .notdef 字形在 glyphs 中的下标（无则 -1）

    bool     hasError = false;   ///< 是否有解析错误记录
    uint32_t errorKind = 0u;     ///< XgTextErrorKind
    int32_t  errorOffset = -1;   ///< 错误字节偏移
    char     errorTag[5] = {0};  ///< 出错表名（4 字符 + NUL）
    int32_t  errorCodepoint = -1;///< 相关码点

    uint32_t sourceHash = 0u;    ///< 来源内容哈希（重扫时判定是否仍有效）
};

/// L3 字体注册表（**按句柄索引的对象状态**：函数内 static，全局唯一例外）。
class FontRegistry {
public:
    /// 登记一个 face（复制入表）并返回其句柄。
    XgHandle addFace(const FontFace& face);

    /// 解析句柄：分区/世代号/存活状态全部不符时返回 nullptr。
    FontFace* resolve(XgHandle handle);

    /// 失效一个句柄（世代号不变、存活标志清零 ⇒ 后续解析判悬空）。
    void invalidate(XgHandle handle);

    /// 当前度量版本号（字体集变化时递增）。
    uint64_t metricVersion() const { return metricVersion_; }

    /// 递增度量版本号。
    void bumpMetricVersion() { ++metricVersion_; }

    /// 追加一份宿主提供的字体字节（**拷贝持有**，调用方可立即释放）。
    XgStatus addSource(const uint8_t* bytes, size_t size);

    /// 清空宿主字体来源（测试用）。
    void clearSources() { sources_.clear(); }

    /// 宿主字体来源列表（只读）。
    const std::vector<std::vector<uint8_t>>& sources() const { return sources_; }

private:
    std::deque<FontFace>         faces_;       ///< 槽位表（deque ⇒ 引用稳定）
    std::vector<uint32_t>        freeSlots_;   ///< 空闲槽位（后进先出）
    std::vector<uint8_t>         gens_;        ///< 各槽位的世代号
    uint64_t                     metricVersion_ = 1u;
    std::vector<std::vector<uint8_t>> sources_; ///< 宿主字体字节来源
};

/// 取全局字体注册表（**函数内 static**：按句柄索引的对象状态，全局唯一例外）。
FontRegistry& fontRegistry();

/// 解析字体句柄并校验线程亲和。
/// @param[in]  font     字体句柄。
/// @param[out] outFace  face（失败时不写）。
/// @return XG_OK 成功；XG_STALE_HANDLE 句柄悬空；XG_WRONG_THREAD 跨线程访问。
XgStatus resolveFontFace(XgFont font, FontFace** outFace);

/// 取码点的推进量（逻辑像素）。
/// @return 推进量；该字体不覆盖该码点时返回 0（调用方据此判定"缺字"）。
float advanceOf(const FontFace* face, uint32_t codepoint, float pixelSize);

/// 测量逻辑区间的宽度（逻辑像素；含字偶调整）。
/// @param[in]  face      字体 face。
/// @param[in]  text      片段 UTF-8。
/// @param[in]  bytes     片段字节数。
/// @param[in]  begin     区间起点（UTF-8 字节）。
/// @param[in]  end       区间终点（UTF-8 字节）。
/// @param[in]  pixelSize 字号（逻辑像素，> 0）。
/// @param[out] outWidth  宽度（失败时不写）。
/// @return true 区间合法且两端落在字符边界上；false 区间非法或不在字符边界上。
/// @note 断行模块以"回调失败"表达"此处不是合法断点"⇒ 边界判定是本函数的
///       契约之一（06 篇 §13.4 第 6 条）。
bool measureRange(const FontFace* face, const char* text, int32_t bytes,
                  int32_t begin, int32_t end, float pixelSize, float* outWidth);

/// 解析 XGBF1 字体字节。
/// @param[in]  bytes       字体字节。
/// @param[in]  size        字节数。
/// @param[out] outFace     解析产物（失败时可能已写入部分元数据与错误信息）。
/// @return XG_OK 成功；XG_TEXT_TOO_LONG 触及限额；XG_TEXT_ENCODING 家族名非法；
///         XG_TEXT_NO_FONT 结构非法（该字体不可用）。
XgStatus parseFontBlob(const uint8_t* bytes, size_t size, FontFace* outFace);

/// 按码点查字形（未覆盖返回 nullptr）。
const GlyphEntry* findGlyph(const FontFace* face, uint32_t codepoint);

/// 按字形编号取字形表项（**公开字形号** = FontFace::glyphs 的下标）。
/// @return 字形表项；编号越界时返回 nullptr。
const GlyphEntry* glyphByIndex(const FontFace* face, uint32_t glyphIndex);

/// 取两字符连字（无则返回 nullptr）。
const LigatureEntry* findLigature(const FontFace* face, uint32_t first, uint32_t second);

/// 取字偶调整（无则返回 0）。
int32_t findKern(const FontFace* face, uint32_t left, uint32_t right);

/// 按字号换算字体度量（逻辑像素）。
void metricsAt(const FontFace* face, float pixelSize, XgFontMetrics* out);

/// 内容哈希（FNV-1a；用于判定字体来源是否变化）。
uint32_t hashBytes(const uint8_t* bytes, size_t size);

}  // namespace text
}  // namespace xgui

#endif /* XGUI_TEXT_INTERNAL_FONTSTORE_H */
