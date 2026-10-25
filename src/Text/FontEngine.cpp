/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FontEngine.cpp
 *  模块:   text（L3 文本与字体） / fontengine（TrueType 解析与字形轮廓提取）
 *  职责:   TrueType 解析器：表目录、head/hhea/maxp/cmap/hmtx、glyf+loca 轮廓、
 *          彩色表 COLR/CPAL/CBDT/CBLC
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **实现严格对应 06 篇 §2 的解析状态机**：START（校验 sfnt 版本）→
 *      READ_HEADER（numTables 先查限额再分配）→ SCAN_TABLES（登记关心的表）→
 *      VALIDATE_OFFSETS（每张表先查后用）→ PARSE_HEAD_HHEA_MAXP → PARSE_CMAP
 *      →（惰性）PARSE_OUTLINES。状态机里每一步的失败都带**文件绝对字节偏移**。
 *
 *      **限额检查一律在分配之前**：表数在分配表目录数组之前查，字节数在建立
 *      表视图之前查，字形数在分配字形索引之前查（12 篇 §2.3 的纪律）。区间
 *      校验用 `offset <= size && length <= size - offset` 写法，**不用加法**
 *      （防加法溢出被构造成绕过）。
 *
 *      **复合字形用显式栈展开，全程无递归**：栈深度上限
 *      `XG_FONT_MAX_COMPOSITE_DEPTH`，轮廓点数上限 `XG_FONT_MAX_OUTLINE_POINTS`
 *      —— 深度闸门挡不住"宽度爆炸"，两者缺一不可（06 篇 §2.4 要点 3）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、text/font
 *  导出:   xgui::text::TrueTypeFace（内部）
 *  不变量: 解析失败时不写出参；复合展开的每一层只向父层交付"本层坐标系的点"
 *  线程:   ctx-confined
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（W-F 字体引擎组：TrueType 解析与字形轮廓提取）
 *      2026-10-25  rev2  **彩色字体（COLR/CPAL/CBDT/CBLC）内部解析**：新增
 *                彩色表惰性解析（`ensureColor`）、图层/调色板/位图三条查询路径。
 *                ★ 规范订正：位图**数据块内没有格式字节**（格式在 CBLC 的
 *                IndexSubtable 头）⇒ 格式号由子表头传入；COLR/CPAL 的 tag 是
 *                **大写**（CBDT/CBLC 同）。
 *      2026-10-25  rev3  **负责人整改轮**：越界字形号是**调用方参数错** ⇒
 *                `clearColorError` 清空错误记录（原记"字形损坏"⇒ 会让
 *                `AskErrorInfo` 把调用方的错报成字体问题）；错误码 `XG_RANGE`
 *                由包装层**原样透传**（原被吞掉并混报 `XG_TEXT_FONT_PARSE`）。
 *============================================================================*/
#include "XGUI/Core/Status.h"
#include "XGUI/Text/Font.h"

#include <string.h>

#include <map>
#include <string>
#include <vector>

#include "Text/Internal/FontEngine.h"

namespace xgui {
namespace text {
namespace {

// ── 表 tag（4 字节 tag 按大端打包成 u32）───────────────────────────────────
constexpr uint32_t kTagHead = 0x68656164u;  // 'head'
constexpr uint32_t kTagHhea = 0x68686561u;  // 'hhea'
constexpr uint32_t kTagMaxp = 0x6D617870u;  // 'maxp'
constexpr uint32_t kTagCmap = 0x636D6170u;  // 'cmap'
constexpr uint32_t kTagHmtx = 0x686D7478u;  // 'hmtx'
constexpr uint32_t kTagGlyf = 0x676C7966u;  // 'glyf'
constexpr uint32_t kTagLoca = 0x6C6F6361u;  // 'loca'
constexpr uint32_t kTagName = 0x6E616D65u;  // 'name'
constexpr uint32_t kTagPost = 0x706F7374u;  // 'post'
constexpr uint32_t kTagOs2  = 0x4F532F32u;  // 'OS/2'

// ── sfnt 版本号 ────────────────────────────────────────────────────────────
constexpr uint32_t kSfntTrueType   = 0x00010000u;  // 0x00010000
constexpr uint32_t kSfntTrue       = 0x74727565u;  // 'true'
constexpr uint32_t kSfntCff        = 0x4F54544Fu;  // 'OTTO'（CFF/CFF2 ⇒ 本波不支持）
constexpr uint32_t kSfntCollection = 0x74746366u;  // 'ttcf'
constexpr uint32_t kHeadMagic      = 0x5F0F3CF5u;  // head.magicNumber

// ── 简单字形的点标志位 ──────────────────────────────────────────────────────
constexpr uint8_t kFlagOnCurve = 0x01u;
constexpr uint8_t kFlagXShort  = 0x02u;
constexpr uint8_t kFlagYShort  = 0x04u;
constexpr uint8_t kFlagRepeat  = 0x08u;
constexpr uint8_t kFlagXSame   = 0x10u;
constexpr uint8_t kFlagYSame   = 0x20u;

// ── 复合字形的分量标志位 ────────────────────────────────────────────────────
constexpr uint16_t kArgWords       = 0x0001u;  // ARG_1_AND_2_ARE_WORDS
constexpr uint16_t kArgsAreXy      = 0x0002u;  // ARGS_ARE_XY_VALUES
constexpr uint16_t kHaveScale      = 0x0008u;  // WE_HAVE_A_SCALE
constexpr uint16_t kMoreComponents = 0x0020u;  // MORE_COMPONENTS
constexpr uint16_t kHaveXyScale    = 0x0040u;  // WE_HAVE_AN_X_AND_Y_SCALE
constexpr uint16_t kHaveTwoByTwo   = 0x0080u;  // WE_HAVE_A_TWO_BY_TWO
constexpr uint16_t kHaveInstr      = 0x0100u;  // WE_HAVE_INSTRUCTIONS
constexpr uint16_t kScaledOffset   = 0x0800u;  // SCALED_COMPONENT_OFFSET

/// cmap 子表的映射条目上限（防"一个段覆盖整个 BMP"式膨胀）。
constexpr uint32_t kMaxCmapEntries = XG_FONT_MAX_GLYPHS;

/// 单个 cmap 子表的**码点遍历预算**（防"段跨度大但映射为空"的空转 DoS）。
constexpr uint64_t kMaxCmapScan = 1u << 20;

/// 大端读取器（字体数据一律大端；**每次读取都做区间检查**）。
class Cursor {
public:
    Cursor(const uint8_t* data, size_t size, size_t pos)
        : data_(data), size_(size), pos_(pos) {}

    bool u8(uint8_t& out) {
        if (!has(1)) {
            return false;
        }
        out = data_[pos_];
        pos_ += 1;
        return true;
    }

    bool u16(uint16_t& out) {
        if (!has(2)) {
            return false;
        }
        out = static_cast<uint16_t>((static_cast<uint16_t>(data_[pos_]) << 8) |
                                    static_cast<uint16_t>(data_[pos_ + 1]));
        pos_ += 2;
        return true;
    }

    bool i16(int16_t& out) {
        uint16_t v = 0;
        if (!u16(v)) {
            return false;
        }
        out = static_cast<int16_t>(v);
        return true;
    }

    bool u32(uint32_t& out) {
        if (!has(4)) {
            return false;
        }
        out = (static_cast<uint32_t>(data_[pos_]) << 24) |
              (static_cast<uint32_t>(data_[pos_ + 1]) << 16) |
              (static_cast<uint32_t>(data_[pos_ + 2]) << 8) |
              static_cast<uint32_t>(data_[pos_ + 3]);
        pos_ += 4;
        return true;
    }

    bool i32(int32_t& out) {
        uint32_t v = 0;
        if (!u32(v)) {
            return false;
        }
        out = static_cast<int32_t>(v);
        return true;
    }

    bool skip(size_t n) {
        if (!has(n)) {
            return false;
        }
        pos_ += n;
        return true;
    }

    /// 剩余字节是否够（**不用加法**，防溢出）。
    bool has(size_t n) const { return pos_ <= size_ && n <= size_ - pos_; }

    size_t pos() const { return pos_; }
    void   setPos(size_t p) { pos_ = p; }

private:
    const uint8_t* data_;
    size_t size_;
    size_t pos_;
};

/// 错误类别 → 公共状态码。
///
/// 说明：公共面**尚无** `XG_TEXT_FONT_PARSE` / `XG_TEXT_FONT_LIMIT` /
/// `XG_TEXT_FONT_UNSUPPORTED`（06 篇 §11 只是"错误码请求"，尚未进
/// `Status.h`）⇒ 本波用既有公共码承载，**类别细节由 `FontEngineError::kind`
/// 承载**（BAD_HEADER / TABLE_RANGE / TABLE_MISSING / LIMIT_EXCEEDED /
/// GLYPH_CORRUPT 互不混淆）。批次 6 把三个新码追加进公共面后，此映射退化为
/// 一一对应。
XgStatus statusForKind(uint32_t kind) {
    switch (kind) {
        case XG_TEXT_ERROR_LIMIT_EXCEEDED:
            return XG_TEXT_TOO_LONG;
        case XG_TEXT_ERROR_GLYPH_CORRUPT:
            return XG_TEXT_ENCODING;
        case XG_TEXT_ERROR_NONE:
            return XG_OK;
        default:
            return XG_TEXT_NO_FONT;
    }
}

/// 记录错误并返回状态码（**失败不写出参**：调用方的输出缓冲保持原样）。
XgStatus failWith(FontEngineError* out, uint32_t kind, int32_t offset, const char* tag) {
    if (out) {
        out->kind = kind;
        out->byteOffset = offset;
        out->codepoint = -1;
        out->unsupported = false;
        out->tableTag[0] = '\0';
        if (tag) {
            for (int i = 0; i < 4 && tag[i] != '\0'; ++i) {
                out->tableTag[i] = tag[i];
            }
            out->tableTag[4] = '\0';
        }
    }
    return statusForKind(kind);
}

/// 记录"格式/特性不受支持"（MILD：降级而非损坏）。
XgStatus failUnsupported(FontEngineError* out, int32_t offset) {
    if (out) {
        out->kind = XG_TEXT_ERROR_NONE;
        out->byteOffset = offset;
        out->codepoint = -1;
        out->unsupported = true;
        out->tableTag[0] = '\0';
    }
    return XG_UNSUPPORTED;
}

/// 2×2 仿射矩阵（作用于字体单位坐标）。
///
/// 说明：约定 `x' = a*x + b*y`、`y' = c*x + d*y`。复合字形的两行矩阵按
/// **OpenType 规范**装配：文件里的四个 F2Dot14 依次是 xscale、scale01、
/// scale10、yscale，而 `x' = xscale*x + scale10*y`、`y' = scale01*x +
/// yscale*y` ⇒ `a = xscale`、`b = scale10`、`c = scale01`、`d = yscale`。
/// **装配顺序写反会让斜体复合字形错位**（06 篇 §2.4 要点 2）。
struct Matrix {
    double a = 1.0;
    double b = 0.0;
    double c = 0.0;
    double d = 1.0;
};

/// 四舍五入到整数字体单位（**半值远离零**，保证确定性，与栅格化取整无关）。
int32_t roundToInt(double v) {
    return static_cast<int32_t>(v >= 0.0 ? v + 0.5 : v - 0.5);
}

/// 用矩阵变换一个点。
void applyMatrix(const Matrix& m, int32_t x, int32_t y, int32_t* outX, int32_t* outY) {
    const double px = static_cast<double>(x);
    const double py = static_cast<double>(y);
    *outX = roundToInt(m.a * px + m.b * py);
    *outY = roundToInt(m.c * px + m.d * py);
}

/// UTF-16BE → UTF-8（name 表用；**只处理 BMP**，代理项按无效丢弃）。
std::string decodeUtf16Be(const uint8_t* data, size_t bytes) {
    std::string out;
    const size_t units = bytes / 2;
    out.reserve(units);
    for (size_t i = 0; i < units; ++i) {
        const uint32_t unit = (static_cast<uint32_t>(data[i * 2]) << 8) |
                              static_cast<uint32_t>(data[i * 2 + 1]);
        if (unit >= 0xD800u && unit <= 0xDFFFu) {
            continue;  // 代理项：不解释，直接跳过
        }
        if (unit < 0x80u) {
            out.push_back(static_cast<char>(unit));
        } else if (unit < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (unit >> 6)));
            out.push_back(static_cast<char>(0x80u | (unit & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xE0u | (unit >> 12)));
            out.push_back(static_cast<char>(0x80u | ((unit >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (unit & 0x3Fu)));
        }
    }
    return out;
}

/// Latin-1 → UTF-8（Mac 平台 name 记录的近似解码）。
std::string decodeLatin1(const uint8_t* data, size_t bytes) {
    std::string out;
    out.reserve(bytes);
    for (size_t i = 0; i < bytes; ++i) {
        const uint8_t ch = data[i];
        if (ch < 0x80u) {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back(static_cast<char>(0xC0u | (ch >> 6)));
            out.push_back(static_cast<char>(0x80u | (ch & 0x3Fu)));
        }
    }
    return out;
}

/// 字形数据访问上下文（glyf 表 + loca 偏移表）。
struct GlyfContext {
    const uint8_t* bytes = nullptr;             ///< 文件字节
    size_t size = 0;                            ///< 文件字节数
    uint32_t glyfOffset = 0;                    ///< glyf 表在文件中的偏移
    uint32_t glyfLength = 0;                    ///< glyf 表长度
    const std::vector<uint32_t>* loca = nullptr; ///< 字形偏移（相对 glyf 表）
};

/// 复合字形的分量记录。
struct ComponentSpec {
    uint16_t flags = 0;      ///< 分量标志位
    uint16_t glyphIndex = 0; ///< 被引用的字形号
    int32_t  arg1 = 0;       ///< 参数 1（偏移 x 或父点号）
    int32_t  arg2 = 0;       ///< 参数 2（偏移 y 或子点号）
    Matrix   matrix;         ///< 分量变换（默认单位阵）
};

/// 复合字形展开的栈帧（一层嵌套 = 一帧）。
///
/// 说明：帧内 `points`/`contours` 是**本字形自身坐标系**下的点；子字形的
/// 点在并入前会先被父帧的分量矩阵变换、再按分量偏移平移 ⇒ 逐层叠加，
/// 天然等价于"M_component × M_accum"的连乘，且**不用递归**。
struct ExpandFrame {
    uint32_t glyphId = 0;         ///< 本帧展开的字形号
    uint32_t dataStart = 0;       ///< 本字形数据在文件中的起点
    uint32_t dataEnd = 0;         ///< 本字形数据在文件中的终点
    uint32_t cursor = 0;          ///< 分量记录解析游标
    bool     componentsDone = false;  ///< 分量是否已读完
    ComponentSpec ownSpec;        ///< 父层为本帧准备的分量记录（回填用）
    bool     hasPending = false;  ///< 是否有待吸收的子结果
    ComponentSpec pendingSpec;    ///< 待吸收子结果对应的分量记录
    std::vector<OutlinePoint>   points;        ///< 本字形的点
    std::vector<OutlineContour> contours;      ///< 本字形的轮廓
    std::vector<OutlinePoint>   childPoints;   ///< 子字形的点（子坐标系）
    std::vector<OutlineContour> childContours; ///< 子字形的轮廓
};

/// 读一个简单字形的点与轮廓。
///
/// @param[in]  ctx          字形数据上下文。
/// @param[in]  dataStart    字形数据起点（文件绝对偏移）。
/// @param[in]  dataEnd      字形数据终点（文件绝对偏移）。
/// @param[in]  numContours  轮廓数（>= 0）。
/// @param[out] outPoints    轮廓点。
/// @param[out] outContours  轮廓索引。
/// @param[out] outErr       错误记录。
/// @return XG_OK 成功；其余为失败（错误已填入 outErr）。
XgStatus readSimpleGlyph(const GlyfContext& ctx, uint32_t dataStart, uint32_t dataEnd,
                          int16_t numContours, std::vector<OutlinePoint>* outPoints,
                          std::vector<OutlineContour>* outContours,
                          FontEngineError* outErr) {
    Cursor cur(ctx.bytes, ctx.size, dataStart);
    cur.setPos(static_cast<size_t>(dataStart) + 10u);  // 跳过字形头（10 字节）

    std::vector<uint16_t> endPts;
    endPts.reserve(static_cast<size_t>(numContours));
    for (int32_t i = 0; i < numContours; ++i) {
        uint16_t v = 0;
        if (!cur.u16(v)) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(cur.pos()), "glyf");
        }
        endPts.push_back(v);
    }
    for (size_t i = 1; i < endPts.size(); ++i) {
        if (endPts[i] <= endPts[i - 1]) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(cur.pos()), "glyf");
        }
    }

    const uint32_t pointCount =
        endPts.empty() ? 0u : static_cast<uint32_t>(endPts.back()) + 1u;
    if (pointCount > XG_FONT_MAX_OUTLINE_POINTS) {
        return failWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED,
                        static_cast<int32_t>(cur.pos()), "glyf");
    }

    uint16_t instrLen = 0;
    if (!cur.u16(instrLen) || !cur.skip(instrLen)) {
        return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                        static_cast<int32_t>(cur.pos()), "glyf");
    }

    std::vector<uint8_t> flags(pointCount, 0u);
    for (uint32_t i = 0; i < pointCount;) {
        uint8_t f = 0;
        if (!cur.u8(f)) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(cur.pos()), "glyf");
        }
        flags[i++] = f;
        if ((f & kFlagRepeat) != 0u) {
            uint8_t repeat = 0;
            if (!cur.u8(repeat)) {
                return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                                static_cast<int32_t>(cur.pos()), "glyf");
            }
            for (uint32_t k = 0; k < repeat && i < pointCount; ++k) {
                flags[i++] = f;
            }
        }
    }

    std::vector<int32_t> xs(pointCount, 0);
    std::vector<int32_t> ys(pointCount, 0);
    int32_t x = 0;
    for (uint32_t i = 0; i < pointCount; ++i) {
        const uint8_t f = flags[i];
        int32_t delta = 0;
        if ((f & kFlagXShort) != 0u) {
            uint8_t v = 0;
            if (!cur.u8(v)) {
                return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                                static_cast<int32_t>(cur.pos()), "glyf");
            }
            delta = (f & kFlagXSame) != 0u ? static_cast<int32_t>(v)
                                           : -static_cast<int32_t>(v);
        } else if ((f & kFlagXSame) == 0u) {
            int16_t v = 0;
            if (!cur.i16(v)) {
                return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                                static_cast<int32_t>(cur.pos()), "glyf");
            }
            delta = static_cast<int32_t>(v);
        }
        x += delta;
        xs[i] = x;
    }
    int32_t y = 0;
    for (uint32_t i = 0; i < pointCount; ++i) {
        const uint8_t f = flags[i];
        int32_t delta = 0;
        if ((f & kFlagYShort) != 0u) {
            uint8_t v = 0;
            if (!cur.u8(v)) {
                return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                                static_cast<int32_t>(cur.pos()), "glyf");
            }
            delta = (f & kFlagYSame) != 0u ? static_cast<int32_t>(v)
                                           : -static_cast<int32_t>(v);
        } else if ((f & kFlagYSame) == 0u) {
            int16_t v = 0;
            if (!cur.i16(v)) {
                return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                                static_cast<int32_t>(cur.pos()), "glyf");
            }
            delta = static_cast<int32_t>(v);
        }
        y += delta;
        ys[i] = y;
    }

    // 字形数据不得越过自己的 loca 区间（越界 ⇒ 字形损坏）。
    if (cur.pos() > dataEnd) {
        return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                        static_cast<int32_t>(dataEnd), "glyf");
    }

    outPoints->clear();
    outPoints->reserve(pointCount);
    for (uint32_t i = 0; i < pointCount; ++i) {
        OutlinePoint p;
        p.x = xs[i];
        p.y = ys[i];
        p.onCurve = (flags[i] & kFlagOnCurve) != 0u;
        outPoints->push_back(p);
    }
    outContours->clear();
    uint32_t first = 0;
    for (size_t i = 0; i < endPts.size(); ++i) {
        const uint32_t end = endPts[i];
        OutlineContour c;
        c.firstPoint = first;
        c.pointCount = end - first + 1u;
        outContours->push_back(c);
        first = end + 1u;
    }
    return XG_OK;
}

/// 读复合字形的一个分量记录。
///
/// @param[in]     ctx    字形数据上下文。
/// @param[in,out] frame  当前帧（游标会被推进）。
/// @param[out]    spec   分量记录。
/// @param[out]    outErr 错误记录。
/// @return XG_OK 成功；其余为失败。
XgStatus readComponent(const GlyfContext& ctx, ExpandFrame& frame, ComponentSpec* spec,
                        FontEngineError* outErr) {
    Cursor cur(ctx.bytes, ctx.size, frame.cursor);
    uint16_t flags = 0;
    uint16_t glyphIndex = 0;
    if (!cur.u16(flags) || !cur.u16(glyphIndex)) {
        return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                        static_cast<int32_t>(cur.pos()), "glyf");
    }
    int32_t arg1 = 0;
    int32_t arg2 = 0;
    if ((flags & kArgWords) != 0u) {
        int16_t a = 0;
        int16_t b = 0;
        if (!cur.i16(a) || !cur.i16(b)) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(cur.pos()), "glyf");
        }
        arg1 = static_cast<int32_t>(a);
        arg2 = static_cast<int32_t>(b);
    } else {
        uint8_t a = 0;
        uint8_t b = 0;
        if (!cur.u8(a) || !cur.u8(b)) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(cur.pos()), "glyf");
        }
        arg1 = static_cast<int32_t>(static_cast<int8_t>(a));
        arg2 = static_cast<int32_t>(static_cast<int8_t>(b));
    }

    Matrix m;
    if ((flags & kHaveScale) != 0u) {
        int16_t s = 0;
        if (!cur.i16(s)) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(cur.pos()), "glyf");
        }
        const double v = static_cast<double>(s) / 16384.0;
        m.a = v;
        m.d = v;
    } else if ((flags & kHaveXyScale) != 0u) {
        int16_t xs = 0;
        int16_t ys = 0;
        if (!cur.i16(xs) || !cur.i16(ys)) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(cur.pos()), "glyf");
        }
        m.a = static_cast<double>(xs) / 16384.0;
        m.d = static_cast<double>(ys) / 16384.0;
    } else if ((flags & kHaveTwoByTwo) != 0u) {
        int16_t xscale = 0;
        int16_t scale01 = 0;
        int16_t scale10 = 0;
        int16_t yscale = 0;
        if (!cur.i16(xscale) || !cur.i16(scale01) || !cur.i16(scale10) ||
            !cur.i16(yscale)) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(cur.pos()), "glyf");
        }
        m.a = static_cast<double>(xscale) / 16384.0;
        m.b = static_cast<double>(scale10) / 16384.0;
        m.c = static_cast<double>(scale01) / 16384.0;
        m.d = static_cast<double>(yscale) / 16384.0;
    }

    spec->flags = flags;
    spec->glyphIndex = glyphIndex;
    spec->arg1 = arg1;
    spec->arg2 = arg2;
    spec->matrix = m;
    frame.cursor = static_cast<uint32_t>(cur.pos());
    return XG_OK;
}

/// 把子字形的点并入父帧（变换 + 偏移 + 轮廓重基）。
///
/// @param[in,out] frame 父帧（`pendingSpec` / `childPoints` 是待并入的量）。
/// @param[out]    outErr 错误记录。
/// @return XG_OK 成功；其余为失败。
XgStatus absorbChild(ExpandFrame& frame, FontEngineError* outErr) {
    const ComponentSpec& spec = frame.pendingSpec;

    for (size_t i = 0; i < frame.childPoints.size(); ++i) {
        int32_t nx = 0;
        int32_t ny = 0;
        applyMatrix(spec.matrix, frame.childPoints[i].x, frame.childPoints[i].y, &nx, &ny);
        frame.childPoints[i].x = nx;
        frame.childPoints[i].y = ny;
    }

    int32_t dx = 0;
    int32_t dy = 0;
    if ((spec.flags & kArgsAreXy) != 0u) {
        dx = spec.arg1;
        dy = spec.arg2;
        if ((spec.flags & kScaledOffset) != 0u) {
            // SCALED_COMPONENT_OFFSET：偏移在**分量坐标系**内 ⇒ 随变换缩放。
            applyMatrix(spec.matrix, dx, dy, &dx, &dy);
        }
        // 未置 SCALED（默认或 UNSCALED）：偏移在父坐标系内 ⇒ 不随变换缩放。
    } else {
        // 点对齐：父点 arg1 与子点 arg2 对齐（子点已按分量矩阵变换）。
        if (spec.arg1 < 0 || static_cast<size_t>(spec.arg1) >= frame.points.size() ||
            spec.arg2 < 0 || static_cast<size_t>(spec.arg2) >= frame.childPoints.size()) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(frame.cursor), "glyf");
        }
        dx = frame.points[static_cast<size_t>(spec.arg1)].x -
             frame.childPoints[static_cast<size_t>(spec.arg2)].x;
        dy = frame.points[static_cast<size_t>(spec.arg1)].y -
             frame.childPoints[static_cast<size_t>(spec.arg2)].y;
    }

    const uint64_t base = static_cast<uint64_t>(frame.points.size());
    if (base + frame.childPoints.size() > XG_FONT_MAX_OUTLINE_POINTS) {
        return failWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED,
                        static_cast<int32_t>(frame.cursor), "glyf");
    }
    const uint32_t baseIndex = static_cast<uint32_t>(base);
    for (size_t i = 0; i < frame.childPoints.size(); ++i) {
        OutlinePoint p = frame.childPoints[i];
        p.x += dx;
        p.y += dy;
        frame.points.push_back(p);
    }
    for (size_t i = 0; i < frame.childContours.size(); ++i) {
        OutlineContour c = frame.childContours[i];
        c.firstPoint += baseIndex;
        frame.contours.push_back(c);
    }
    return XG_OK;
}

/// 展开一个字形（简单或复合；复合走**显式栈**，全程无递归）。
///
/// @param[in]  ctx         字形数据上下文。
/// @param[in]  glyphId     字形号。
/// @param[out] outPoints   轮廓点。
/// @param[out] outContours 轮廓索引。
/// @param[out] outErr      错误记录。
/// @return XG_OK 成功；其余为失败。
XgStatus expandGlyph(const GlyfContext& ctx, uint32_t glyphId,
                      std::vector<OutlinePoint>* outPoints,
                      std::vector<OutlineContour>* outContours,
                      FontEngineError* outErr) {
    if (glyphId + 1u >= ctx.loca->size()) {
        return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT, -1, "loca");
    }
    const uint32_t start = ctx.glyfOffset + (*ctx.loca)[glyphId];
    const uint32_t end = ctx.glyfOffset + (*ctx.loca)[glyphId + 1u];
    if (end < start || end > ctx.glyfOffset + ctx.glyfLength) {
        return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                        static_cast<int32_t>(start), "glyf");
    }
    if (start == end) {
        return XG_OK;  // 空字形：合法，产出空轮廓
    }

    Cursor head(ctx.bytes, ctx.size, start);
    int16_t numContours = 0;
    if (!head.i16(numContours)) {
        return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                        static_cast<int32_t>(start), "glyf");
    }
    if (numContours >= 0) {
        return readSimpleGlyph(ctx, start, end, numContours, outPoints, outContours, outErr);
    }

    // ── 复合字形：显式栈展开（**无递归**）─────────────────────────────────
    std::vector<ExpandFrame> stack;
    stack.reserve(XG_FONT_MAX_COMPOSITE_DEPTH);

    ExpandFrame root;
    root.glyphId = glyphId;
    root.dataStart = start;
    root.dataEnd = end;
    root.cursor = start + 10u;  // 跳过字形头
    stack.push_back(root);

    while (!stack.empty()) {
        ExpandFrame& frame = stack.back();

        if (frame.hasPending) {
            // 子结果已就绪 ⇒ 并入本层。
            const XgStatus st = absorbChild(frame, outErr);
            if (st != XG_OK) {
                return st;
            }
            frame.hasPending = false;
            continue;
        }

        if (frame.componentsDone) {
            // 本层完成：弹出并交回父层（根层则落地为结果）。
            ExpandFrame done = std::move(stack.back());
            stack.pop_back();
            if (stack.empty()) {
                *outPoints = std::move(done.points);
                *outContours = std::move(done.contours);
                return XG_OK;
            }
            ExpandFrame& parent = stack.back();
            parent.pendingSpec = done.ownSpec;
            parent.childPoints = std::move(done.points);
            parent.childContours = std::move(done.contours);
            parent.hasPending = true;
            continue;
        }

        // 解析下一个分量。
        ComponentSpec spec;
        const XgStatus st = readComponent(ctx, frame, &spec, outErr);
        if (st != XG_OK) {
            return st;
        }
        if ((spec.flags & kMoreComponents) == 0u) {
            frame.componentsDone = true;
            if ((spec.flags & kHaveInstr) != 0u) {
                // 末尾的 hinting 指令：内核不执行，但长度必须合法（防越界读）。
                Cursor instr(ctx.bytes, ctx.size, frame.cursor);
                uint16_t instrLen = 0;
                if (!instr.u16(instrLen) || !instr.skip(instrLen)) {
                    return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                                    static_cast<int32_t>(instr.pos()), "glyf");
                }
            }
        }
        if (spec.glyphIndex + 1u >= ctx.loca->size()) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(frame.cursor), "glyf");
        }
        const uint32_t childStart = ctx.glyfOffset + (*ctx.loca)[spec.glyphIndex];
        const uint32_t childEnd = ctx.glyfOffset + (*ctx.loca)[spec.glyphIndex + 1u];
        if (childEnd < childStart || childEnd > ctx.glyfOffset + ctx.glyfLength) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(childStart), "glyf");
        }
        if (childStart == childEnd) {
            // 子字形为空：合法（不贡献点）。
            frame.pendingSpec = spec;
            frame.childPoints.clear();
            frame.childContours.clear();
            frame.hasPending = true;
            continue;
        }
        Cursor childHead(ctx.bytes, ctx.size, childStart);
        int16_t childContours = 0;
        if (!childHead.i16(childContours)) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(childStart), "glyf");
        }
        if (childContours >= 0) {
            // 子字形是简单字形：就地解析，随后并入本层。
            frame.pendingSpec = spec;
            const XgStatus childStatus =
                readSimpleGlyph(ctx, childStart, childEnd, childContours, &frame.childPoints,
                                &frame.childContours, outErr);
            if (childStatus != XG_OK) {
                return childStatus;
            }
            frame.hasPending = true;
            continue;
        }
        // 子字形是复合字形：压栈（**深度闸门在此生效**）。
        if (stack.size() >= XG_FONT_MAX_COMPOSITE_DEPTH) {
            return failWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED,
                            static_cast<int32_t>(childStart), "glyf");
        }
        ExpandFrame child;
        child.glyphId = spec.glyphIndex;
        child.dataStart = childStart;
        child.dataEnd = childEnd;
        child.cursor = childStart + 10u;
        child.ownSpec = spec;
        stack.push_back(child);
    }
    return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT, -1, "glyf");
}

}  // namespace

const TrueTypeFace::TableEntry* TrueTypeFace::findTable(uint32_t tag) const {
    for (size_t i = 0; i < tables_.size(); ++i) {
        if (tables_[i].tag == tag) {
            return &tables_[i];
        }
    }
    return nullptr;
}

XgStatus TrueTypeFace::open(const uint8_t* bytes, size_t size, FontEngineError* outErr) {
    if (outErr) {
        outErr->kind = XG_TEXT_ERROR_NONE;
        outErr->byteOffset = -1;
        outErr->codepoint = -1;
        outErr->unsupported = false;
        outErr->tableTag[0] = '\0';
    }
    bytes_ = bytes;
    size_ = size;
    tables_.clear();
    cmap_.clear();

    if (bytes == nullptr || size < 12u) {
        return failWith(outErr, XG_TEXT_ERROR_BAD_HEADER, 0, nullptr);
    }
    if (size > XG_FONT_MAX_FILE_BYTES) {
        return failWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED, 0, nullptr);
    }

    // ── START：校验 sfnt 版本 ───────────────────────────────────────────────
    Cursor top(bytes, size, 0);
    uint32_t version = 0;
    top.u32(version);
    uint32_t dirOffset = 0;
    if (version == kSfntTrueType || version == kSfntTrue) {
        dirOffset = 0;
    } else if (version == kSfntCff) {
        // 'OTTO' = OpenType/CFF（CFF2 为变体）⇒ 本波**明确不支持**。
        return failUnsupported(outErr, 0);
    } else if (version == kSfntCollection) {
        // 'ttcf' = TrueType 集合：取第 0 号字体。
        Cursor coll(bytes, size, 4);
        uint32_t numFonts = 0;
        if (!coll.u32(numFonts) || numFonts == 0u || numFonts > 4096u) {
            return failWith(outErr, XG_TEXT_ERROR_BAD_HEADER, 4, nullptr);
        }
        if (!coll.u32(dirOffset)) {
            return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE, 8, nullptr);
        }
        if (dirOffset > size || 12u > size - dirOffset) {
            return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(dirOffset), nullptr);
        }
    } else {
        return failWith(outErr, XG_TEXT_ERROR_BAD_HEADER, 0, nullptr);
    }

    // ── READ_HEADER：numTables 先查限额再分配 ──────────────────────────────
    Cursor dir(bytes, size, dirOffset);
    uint32_t sfntVersion = 0;
    uint16_t numTables = 0;
    if (!dir.u32(sfntVersion) || !dir.u16(numTables)) {
        return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                        static_cast<int32_t>(dirOffset), nullptr);
    }
    if (dirOffset != 0u && sfntVersion != kSfntTrueType && sfntVersion != kSfntTrue) {
        return failWith(outErr, XG_TEXT_ERROR_BAD_HEADER,
                        static_cast<int32_t>(dirOffset), nullptr);
    }
    if (numTables > XG_FONT_MAX_TABLES) {
        return failWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED,
                        static_cast<int32_t>(dirOffset + 4), nullptr);
    }
    const size_t dirBytes = 12u + static_cast<size_t>(numTables) * 16u;
    if (dirOffset > size || dirBytes > size - dirOffset) {
        return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                        static_cast<int32_t>(dirOffset), nullptr);
    }

    // ── SCAN_TABLES + VALIDATE_OFFSETS：登记关心的表并逐张校验区间 ─────────
    for (uint16_t i = 0; i < numTables; ++i) {
        const size_t rec = dirOffset + 12u + static_cast<size_t>(i) * 16u;
        Cursor cur(bytes, size, rec);
        uint32_t tag = 0;
        uint32_t checkSum = 0;
        uint32_t offset = 0;
        uint32_t length = 0;
        if (!cur.u32(tag) || !cur.u32(checkSum) || !cur.u32(offset) || !cur.u32(length)) {
            return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE, static_cast<int32_t>(rec),
                            nullptr);
        }
        (void)checkSum;  // 校验和**不验**：真字体常带错校验和，验了会误杀
        if (offset > size || length > size - offset) {
            return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(rec + 8), nullptr);
        }
        TableEntry entry;
        entry.tag = tag;
        entry.offset = offset;
        entry.length = length;
        tables_.push_back(entry);
    }

    // 表区间重叠检查（**零长表不参与**：空表与任何区间都不"重叠"）。
    for (size_t i = 0; i < tables_.size(); ++i) {
        if (tables_[i].length == 0u) {
            continue;
        }
        for (size_t j = i + 1; j < tables_.size(); ++j) {
            if (tables_[j].length == 0u) {
                continue;
            }
            const uint32_t aOff = tables_[i].offset;
            const uint32_t bOff = tables_[j].offset;
            const bool overlap = (aOff < bOff) ? (tables_[i].length > bOff - aOff)
                                                : (tables_[j].length > aOff - bOff);
            if (overlap) {
                const size_t rec = dirOffset + 12u + static_cast<size_t>(j) * 16u;
                return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                static_cast<int32_t>(rec + 8), nullptr);
            }
        }
    }

    // ── 必需表 ──────────────────────────────────────────────────────────────
    static const struct { uint32_t tag; const char* name; } kRequired[] = {
        {kTagMaxp, "maxp"}, {kTagHead, "head"}, {kTagHhea, "hhea"}, {kTagCmap, "cmap"},
    };
    for (size_t i = 0; i < sizeof(kRequired) / sizeof(kRequired[0]); ++i) {
        if (findTable(kRequired[i].tag) == nullptr) {
            return failWith(outErr, XG_TEXT_ERROR_TABLE_MISSING, -1, kRequired[i].name);
        }
    }

    // ── maxp：numGlyphs ────────────────────────────────────────────────────
    {
        const TableEntry* maxp = findTable(kTagMaxp);
        Cursor cur(bytes, size, maxp->offset);
        uint32_t maxpVersion = 0;
        uint16_t numGlyphs = 0;
        if (!cur.u32(maxpVersion) || !cur.u16(numGlyphs)) {
            return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(maxp->offset), "maxp");
        }
        if (numGlyphs == 0u) {
            return failWith(outErr, XG_TEXT_ERROR_BAD_HEADER,
                            static_cast<int32_t>(maxp->offset + 4), "maxp");
        }
        // ⚠ **XG_FONT_MAX_GLYPHS 这道闸门在 u16 numGlyphs 下结构上不可达**
        //   （格式上限 65535 < 限额 65536）⇒ 写出来就是"恒假比较"，编译器
        //   （-Werror=type-limits）也会判红——同 FontStore.h 的 u32 纪律：
        //   **恒假的限额检查要么改宽字段，要么删掉**。这里删掉它，改由**等价
        //   且真实**的两道闸门承担：① cmap 映射条目数上限（kMaxCmapEntries，
        //   在分配映射表之前检查）；② loca 表必须容纳 numGlyphs+1 个条目
        //   （ensureOutlines 里检查 ⇒ 字形索引的分配量有界）。
        numGlyphs_ = numGlyphs;
    }

    // ── head：unitsPerEm / indexToLocFormat ────────────────────────────────
    {
        const TableEntry* head = findTable(kTagHead);
        if (head->length < 54u) {
            return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(head->offset), "head");
        }
        Cursor cur(bytes, size, head->offset);
        uint32_t headVersion = 0;
        uint32_t magic = 0;
        uint16_t unitsPerEm = 0;
        int16_t indexToLocFormat = 0;
        cur.u32(headVersion);
        cur.skip(4);   // fontRevision
        cur.skip(4);   // checkSumAdjustment
        if (!cur.u32(magic) || !cur.skip(2) || !cur.u16(unitsPerEm) || !cur.skip(30) ||
            !cur.i16(indexToLocFormat)) {
            return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(head->offset), "head");
        }
        if (magic != kHeadMagic) {
            return failWith(outErr, XG_TEXT_ERROR_BAD_HEADER,
                            static_cast<int32_t>(head->offset + 12), "head");
        }
        if (unitsPerEm == 0u) {
            return failWith(outErr, XG_TEXT_ERROR_BAD_HEADER,
                            static_cast<int32_t>(head->offset + 18), "head");
        }
        if (unitsPerEm > XG_FONT_MAX_UNITS_PER_EM) {
            return failWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED,
                            static_cast<int32_t>(head->offset + 18), "head");
        }
        if (indexToLocFormat != 0 && indexToLocFormat != 1) {
            return failWith(outErr, XG_TEXT_ERROR_BAD_HEADER,
                            static_cast<int32_t>(head->offset + 50), "head");
        }
        unitsPerEm_ = unitsPerEm;
        indexToLocFormat_ = indexToLocFormat;
    }

    // ── hhea：ascender / descender / lineGap / numberOfHMetrics ────────────
    {
        const TableEntry* hhea = findTable(kTagHhea);
        if (hhea->length < 36u) {
            return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(hhea->offset), "hhea");
        }
        Cursor cur(bytes, size, hhea->offset);
        uint32_t hheaVersion = 0;
        int16_t ascender = 0;
        int16_t descender = 0;
        int16_t lineGap = 0;
        uint16_t numberOfHMetrics = 0;
        if (!cur.u32(hheaVersion) || !cur.i16(ascender) || !cur.i16(descender) ||
            !cur.i16(lineGap) || !cur.skip(22) || !cur.skip(2) ||
            !cur.u16(numberOfHMetrics)) {
            return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(hhea->offset), "hhea");
        }
        if (numberOfHMetrics == 0u) {
            return failWith(outErr, XG_TEXT_ERROR_BAD_HEADER,
                            static_cast<int32_t>(hhea->offset + 34), "hhea");
        }
        if (numberOfHMetrics > numGlyphs_) {
            return failWith(outErr, XG_TEXT_ERROR_BAD_HEADER,
                            static_cast<int32_t>(hhea->offset + 34), "hhea");
        }
        ascender_ = static_cast<int32_t>(ascender);
        descender_ = static_cast<int32_t>(descender);
        lineGap_ = static_cast<int32_t>(lineGap);
        numberOfHMetrics_ = numberOfHMetrics;
    }

    // ── PARSE_CMAP ─────────────────────────────────────────────────────────
    const XgStatus cmapStatus = parseCmap(outErr);
    if (cmapStatus != XG_OK) {
        return cmapStatus;
    }

    parseOptionalTables();
    return XG_OK;
}

XgStatus TrueTypeFace::parseCmap(FontEngineError* outErr) {
    const TableEntry* table = findTable(kTagCmap);
    const uint32_t base = table->offset;
    const uint32_t length = table->length;
    if (length < 4u) {
        return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE, static_cast<int32_t>(base), "cmap");
    }
    Cursor head(bytes_, size_, base);
    uint16_t version = 0;
    uint16_t numSubTables = 0;
    if (!head.u16(version) || !head.u16(numSubTables)) {
        return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE, static_cast<int32_t>(base), "cmap");
    }
    if (version != 0u) {
        return failWith(outErr, XG_TEXT_ERROR_BAD_HEADER, static_cast<int32_t>(base), "cmap");
    }
    if (static_cast<uint32_t>(numSubTables) * 8u > length - 4u) {
        return failWith(outErr, XG_TEXT_ERROR_TABLE_RANGE, static_cast<int32_t>(base + 2), "cmap");
    }

    struct SubTable {
        uint16_t platform = 0;
        uint16_t encoding = 0;
        uint32_t offset = 0;
        int32_t  priority = 0;
    };
    std::vector<SubTable> subs;
    subs.reserve(numSubTables);
    for (uint16_t i = 0; i < numSubTables; ++i) {
        Cursor cur(bytes_, size_, base + 4u + static_cast<size_t>(i) * 8u);
        SubTable sub;
        uint32_t subOffset = 0;
        if (!cur.u16(sub.platform) || !cur.u16(sub.encoding) || !cur.u32(subOffset)) {
            continue;  // 记录本身损坏 ⇒ 跳过该子表
        }
        if (static_cast<uint64_t>(subOffset) + 2u > length) {
            continue;  // 子表越界 ⇒ 跳过该子表（不整体失败）
        }
        Cursor fmt(bytes_, size_, base + subOffset);
        uint16_t format = 0;
        if (!fmt.u16(format)) {
            continue;
        }
        sub.offset = subOffset;
        // 平台/编码优先级（高者覆盖低者）。
        int32_t score = 10;
        if (sub.platform == 3u && sub.encoding == 10u) {
            score = 100;
        } else if (sub.platform == 0u && sub.encoding >= 4u) {
            score = 95;
        } else if (sub.platform == 3u && sub.encoding == 1u) {
            score = 90;
        } else if (sub.platform == 0u) {
            score = 85;
        } else if (sub.platform == 3u && sub.encoding == 0u) {
            score = 50;
        } else if (sub.platform == 1u && sub.encoding == 0u) {
            score = 40;
        }
        if (format == 12u) {
            score += 2;
        } else if (format == 4u) {
            score += 1;
        }
        sub.priority = score;
        subs.push_back(sub);
    }

    // 按优先级降序（同分保持文件顺序 ⇒ **先到先得**）。
    for (size_t i = 1; i < subs.size(); ++i) {
        const SubTable key = subs[i];
        size_t j = i;
        while (j > 0 && subs[j - 1].priority < key.priority) {
            subs[j] = subs[j - 1];
            --j;
        }
        subs[j] = key;
    }

    int validCount = 0;
    for (size_t i = 0; i < subs.size(); ++i) {
        const SubTable& sub = subs[i];
        std::map<uint32_t, uint32_t> mapping;
        Cursor fmt(bytes_, size_, base + sub.offset);
        uint16_t format = 0;
        fmt.u16(format);
        const int parsed = parseCmapSubtable(base, length, sub.platform, sub.encoding, format,
                                             sub.offset, &mapping, outErr);
        if (parsed < 0) {
            return failWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED,
                            static_cast<int32_t>(base + sub.offset), "cmap");
        }
        if (parsed == 0) {
            continue;  // 非法子表 ⇒ 跳过（不整体失败）
        }
        ++validCount;
        for (std::map<uint32_t, uint32_t>::const_iterator it = mapping.begin();
             it != mapping.end(); ++it) {
            if (cmap_.find(it->first) == cmap_.end()) {
                cmap_.insert(*it);
            }
        }
    }
    if (validCount == 0) {
        return failWith(outErr, XG_TEXT_ERROR_TABLE_MISSING, static_cast<int32_t>(base), "cmap");
    }
    return XG_OK;
}

int TrueTypeFace::parseCmapSubtable(uint32_t base, uint32_t length, uint16_t platform,
                                     uint16_t encoding, uint16_t format, uint32_t subOffset,
                                     std::map<uint32_t, uint32_t>* out,
                                     FontEngineError* outErr) {
    (void)outErr;
    Cursor cur(bytes_, size_, base + subOffset);
    cur.u16(format);
    const bool symbol = (platform == 3u && encoding == 0u);
    uint64_t budget = kMaxCmapScan;

    if (format == 4u) {
        uint16_t subLen = 0;
        if (!cur.u16(subLen) || subLen < 16u ||
            static_cast<uint64_t>(subOffset) + subLen > length) {
            return 0;
        }
        uint16_t segCountX2 = 0;
        if (!cur.skip(2) || !cur.u16(segCountX2)) {
            return 0;
        }
        if (segCountX2 < 2u || (segCountX2 % 2u) != 0u) {
            return 0;
        }
        const uint32_t segCount = segCountX2 / 2u;
        const uint32_t need = 16u + 8u * segCount;
        if (need > subLen) {
            return 0;
        }
        const uint32_t glyphArrayCount = (subLen - need) / 2u;

        const size_t endBase = base + subOffset + 14u;
        const size_t startBase = endBase + 2u * segCount + 2u;
        const size_t deltaBase = startBase + 2u * segCount;
        const size_t rangeBase = deltaBase + 2u * segCount;
        const size_t arrayBase = rangeBase + 2u * segCount;

        for (uint32_t s = 0; s < segCount; ++s) {
            Cursor e(bytes_, size_, endBase + 2u * s);
            uint16_t endCode = 0;
            e.u16(endCode);
            Cursor sc(bytes_, size_, startBase + 2u * s);
            uint16_t startCode = 0;
            sc.u16(startCode);
            Cursor dc(bytes_, size_, deltaBase + 2u * s);
            uint16_t idDelta = 0;
            dc.u16(idDelta);
            Cursor rc(bytes_, size_, rangeBase + 2u * s);
            uint16_t idRangeOffset = 0;
            rc.u16(idRangeOffset);
            if (startCode > endCode) {
                return 0;
            }
            for (uint32_t code = startCode; code <= endCode; ++code) {
                if (budget == 0u) {
                    return -1;  // 遍历预算耗尽 ⇒ 限额（不整体跳过）
                }
                --budget;
                uint32_t gid = 0;
                if (idRangeOffset == 0u) {
                    gid = (code + idDelta) & 0xFFFFu;
                } else {
                    const uint32_t index = idRangeOffset / 2u + (code - startCode);
                    if (index >= glyphArrayCount) {
                        return 0;  // 子表自相矛盾 ⇒ 跳过该子表
                    }
                    Cursor gc(bytes_, size_, arrayBase + 2u * index);
                    uint16_t raw = 0;
                    if (!gc.u16(raw)) {
                        return 0;
                    }
                    if (raw != 0u) {
                        gid = (raw + idDelta) & 0xFFFFu;
                    }
                }
                if (gid == 0u) {
                    continue;
                }
                uint32_t key = code;
                if (symbol && key >= 0xF000u && key <= 0xF0FFu) {
                    key -= 0xF000u;
                }
                if (out->size() >= kMaxCmapEntries) {
                    return -1;
                }
                (*out)[key] = gid;
            }
        }
        return 1;
    }

    if (format == 6u) {
        uint16_t subLen = 0;
        if (!cur.u16(subLen) || subLen < 10u ||
            static_cast<uint64_t>(subOffset) + subLen > length) {
            return 0;
        }
        uint16_t firstCode = 0;
        uint16_t entryCount = 0;
        if (!cur.skip(2) || !cur.u16(firstCode) || !cur.u16(entryCount)) {
            return 0;
        }
        if (10u + 2u * static_cast<uint32_t>(entryCount) > subLen) {
            return 0;
        }
        for (uint32_t i = 0; i < entryCount; ++i) {
            Cursor gc(bytes_, size_, base + subOffset + 10u + 2u * i);
            uint16_t gid = 0;
            if (!gc.u16(gid) || gid == 0u) {
                continue;
            }
            const uint32_t key = firstCode + i;
            if (symbol && key >= 0xF000u && key <= 0xF0FFu) {
                (*out)[key - 0xF000u] = gid;
            } else {
                (*out)[key] = gid;
            }
            if (out->size() >= kMaxCmapEntries) {
                return -1;
            }
        }
        return 1;
    }

    if (format == 12u) {
        uint32_t subLen = 0;
        if (!cur.skip(2) || !cur.u32(subLen) || subLen < 16u ||
            static_cast<uint64_t>(subOffset) + subLen > length) {
            return 0;
        }
        uint32_t numGroups = 0;
        if (!cur.skip(4) || !cur.u32(numGroups)) {
            return 0;
        }
        if (16ull + 12ull * numGroups > subLen) {
            return 0;
        }
        for (uint32_t g = 0; g < numGroups; ++g) {
            Cursor gc(bytes_, size_, base + subOffset + 16u + 12u * g);
            uint32_t startChar = 0;
            uint32_t endChar = 0;
            uint32_t startGid = 0;
            if (!gc.u32(startChar) || !gc.u32(endChar) || !gc.u32(startGid)) {
                return 0;
            }
            if (startChar > endChar) {
                return 0;
            }
            for (uint64_t code = startChar; code <= endChar; ++code) {
                if (budget == 0u) {
                    return -1;
                }
                --budget;
                const uint64_t gid = static_cast<uint64_t>(startGid) + (code - startChar);
                if (gid == 0u || gid > 0xFFFFu) {
                    continue;
                }
                uint32_t key = static_cast<uint32_t>(code);
                if (symbol && key >= 0xF000u && key <= 0xF0FFu) {
                    key -= 0xF000u;
                }
                if (out->size() >= kMaxCmapEntries) {
                    return -1;
                }
                (*out)[key] = static_cast<uint32_t>(gid);
            }
        }
        return 1;
    }
    return 0;  // 不支持的格式（0/2/8/10/13/14）⇒ 跳过该子表
}

void TrueTypeFace::parseOptionalTables() {
    // ── OS/2：权重度与嵌入权限（缺失 ⇒ 400 / 禁止嵌入，06 篇 §3.6）────────
    const TableEntry* os2 = findTable(kTagOs2);
    if (os2 != nullptr && os2->length >= 10u) {
        Cursor cur(bytes_, size_, os2->offset);
        uint16_t version = 0;
        uint16_t weight = 0;
        uint16_t fsType = 0;
        if (cur.u16(version) && cur.skip(2) && cur.u16(weight) && cur.skip(2) &&
            cur.u16(fsType)) {
            weightClass_ = weight;
            fsType_ = fsType;
        }
    }

    // ── post：倾斜角（缺失 ⇒ 0）───────────────────────────────────────────
    const TableEntry* post = findTable(kTagPost);
    if (post != nullptr && post->length >= 8u) {
        Cursor cur(bytes_, size_, post->offset);
        uint32_t version = 0;
        int32_t angle = 0;
        if (cur.u32(version) && cur.i32(angle)) {
            italicAngle_ = static_cast<double>(angle) / 65536.0;
        }
    }

    // ── name：家族名（缺失 ⇒ 空串，由文件名兜底）──────────────────────────
    const TableEntry* name = findTable(kTagName);
    if (name == nullptr || name->length < 6u) {
        return;
    }
    Cursor head(bytes_, size_, name->offset);
    uint16_t format = 0;
    uint16_t count = 0;
    uint16_t stringOffset = 0;
    if (!head.u16(format) || !head.u16(count) || !head.u16(stringOffset)) {
        return;
    }
    if (6u + static_cast<size_t>(count) * 12u > name->length) {
        return;
    }
    int32_t bestScore = -1;
    std::string best;
    for (uint16_t i = 0; i < count; ++i) {
        Cursor rec(bytes_, size_, name->offset + 6u + static_cast<size_t>(i) * 12u);
        uint16_t platform = 0;
        uint16_t encoding = 0;
        uint16_t language = 0;
        uint16_t nameId = 0;
        uint16_t strLen = 0;
        uint16_t strOffset = 0;
        if (!rec.u16(platform) || !rec.u16(encoding) || !rec.u16(language) ||
            !rec.u16(nameId) || !rec.u16(strLen) || !rec.u16(strOffset)) {
            continue;
        }
        if (nameId != 1u && nameId != 4u && nameId != 6u) {
            continue;
        }
        const size_t abs = name->offset + stringOffset + strOffset;
        if (abs > name->offset + name->length ||
            strLen > name->offset + name->length - abs) {
            continue;
        }
        int32_t score = 0;
        if (nameId == 1u) {
            score = 30;
        } else if (nameId == 4u) {
            score = 20;
        } else {
            score = 10;
        }
        if (platform == 3u) {
            score += 5;
        } else if (platform == 0u) {
            score += 4;
        }
        std::string text;
        if (platform == 1u) {
            text = decodeLatin1(bytes_ + abs, strLen);
        } else {
            text = decodeUtf16Be(bytes_ + abs, strLen);
        }
        if (text.empty()) {
            continue;
        }
        if (score > bestScore) {
            bestScore = score;
            best = text;
        }
    }
    family_ = best;
}

bool TrueTypeFace::hasOutlineTables() const {
    return findTable(kTagGlyf) != nullptr && findTable(kTagLoca) != nullptr;
}

XgStatus TrueTypeFace::ensureOutlines(FontEngineError* outErr) {
    if (outlinesParsed_) {
        return XG_OK;
    }
    const TableEntry* glyf = findTable(kTagGlyf);
    const TableEntry* loca = findTable(kTagLoca);
    if (glyf == nullptr || loca == nullptr) {
        return failWith(outErr, XG_TEXT_ERROR_TABLE_MISSING, -1,
                        glyf == nullptr ? "glyf" : "loca");
    }
    const uint32_t entries = numGlyphs_ + 1u;
    const uint32_t need = (indexToLocFormat_ == 0) ? entries * 2u : entries * 4u;
    if (loca->length < need) {
        return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                        static_cast<int32_t>(loca->offset), "loca");
    }
    std::vector<uint32_t> offsets;
    offsets.reserve(entries);
    Cursor cur(bytes_, size_, loca->offset);
    for (uint32_t i = 0; i < entries; ++i) {
        uint32_t value = 0;
        if (indexToLocFormat_ == 0) {
            uint16_t shortValue = 0;
            if (!cur.u16(shortValue)) {
                return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                                static_cast<int32_t>(cur.pos()), "loca");
            }
            value = static_cast<uint32_t>(shortValue) * 2u;
        } else {
            uint32_t longValue = 0;
            if (!cur.u32(longValue)) {
                return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                                static_cast<int32_t>(cur.pos()), "loca");
            }
            value = longValue;
        }
        offsets.push_back(value);
    }
    for (uint32_t i = 0; i < entries; ++i) {
        const int32_t entryPos = static_cast<int32_t>(
            loca->offset + (indexToLocFormat_ == 0 ? 2u * i : 4u * i));
        if (offsets[i] > glyf->length) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT, entryPos, "loca");
        }
        if (i > 0 && offsets[i] < offsets[i - 1]) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT, entryPos, "loca");
        }
    }
    loca_ = offsets;
    outlinesParsed_ = true;
    return XG_OK;
}

XgStatus TrueTypeFace::ensureMetrics(FontEngineError* outErr) {
    if (metricsParsed_) {
        return XG_OK;
    }
    const TableEntry* hmtx = findTable(kTagHmtx);
    if (hmtx == nullptr) {
        return failWith(outErr, XG_TEXT_ERROR_TABLE_MISSING, -1, "hmtx");
    }
    const uint32_t need = static_cast<uint32_t>(numberOfHMetrics_) * 4u;
    if (hmtx->length < need) {
        return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                        static_cast<int32_t>(hmtx->offset), "hmtx");
    }
    advances_.assign(numGlyphs_, 0);
    lsbs_.assign(numGlyphs_, 0);
    Cursor cur(bytes_, size_, hmtx->offset);
    for (uint32_t i = 0; i < numberOfHMetrics_; ++i) {
        uint16_t advance = 0;
        int16_t lsb = 0;
        if (!cur.u16(advance) || !cur.i16(lsb)) {
            return failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT,
                            static_cast<int32_t>(cur.pos()), "hmtx");
        }
        advances_[i] = static_cast<int32_t>(advance);
        lsbs_[i] = static_cast<int32_t>(lsb);
    }
    // 尾段（numberOfHMetrics 之后）只带左边距，**共享最后一条推进量**。
    for (uint32_t i = numberOfHMetrics_; i < numGlyphs_; ++i) {
        advances_[i] = advances_[numberOfHMetrics_ - 1u];
    }
    for (uint32_t i = numberOfHMetrics_; i < numGlyphs_; ++i) {
        int16_t lsb = 0;
        if (!cur.i16(lsb)) {
            break;  // 尾段缺失 ⇒ 左边距记 0（推进量已由上一条共享）
        }
        lsbs_[i] = static_cast<int32_t>(lsb);
    }
    metricsParsed_ = true;
    return XG_OK;
}

bool TrueTypeFace::glyphForCodepoint(uint32_t codepoint, uint32_t* outGlyphId) const {
    const std::map<uint32_t, uint32_t>::const_iterator it = cmap_.find(codepoint);
    if (it == cmap_.end()) {
        return false;
    }
    if (outGlyphId != nullptr) {
        *outGlyphId = it->second;
    }
    return true;
}

XgStatus TrueTypeFace::advanceOf(uint32_t glyphId, int32_t* outAdvance,
                                 FontEngineError* outErr) {
    if (glyphId >= numGlyphs_) {
        failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT, -1, "hmtx");
        return XG_RANGE;  // 字形号越界是**调用方**错误，不是字体损坏
    }
    const XgStatus st = ensureMetrics(outErr);
    if (st != XG_OK) {
        return st;
    }
    if (outAdvance != nullptr) {
        *outAdvance = advances_[glyphId];
    }
    return XG_OK;
}

XgStatus TrueTypeFace::outlineOf(uint32_t glyphId, GlyphOutline* outOutline,
                                  FontEngineError* outErr) {
    if (glyphId >= numGlyphs_) {
        failWith(outErr, XG_TEXT_ERROR_GLYPH_CORRUPT, -1, "glyf");
        return XG_RANGE;
    }
    const XgStatus st = ensureOutlines(outErr);
    if (st != XG_OK) {
        return st;
    }
    const TableEntry* glyf = findTable(kTagGlyf);
    GlyfContext ctx;
    ctx.bytes = bytes_;
    ctx.size = size_;
    ctx.glyfOffset = glyf->offset;
    ctx.glyfLength = glyf->length;
    ctx.loca = &loca_;

    std::vector<OutlinePoint> points;
    std::vector<OutlineContour> contours;
    const XgStatus expandStatus = expandGlyph(ctx, glyphId, &points, &contours, outErr);
    if (expandStatus != XG_OK) {
        return expandStatus;  // **失败不写出参**
    }

    GlyphOutline result;
    result.points = points;
    result.contours = contours;
    if (!result.points.empty()) {
        int32_t xMin = result.points[0].x;
        int32_t yMin = result.points[0].y;
        int32_t xMax = result.points[0].x;
        int32_t yMax = result.points[0].y;
        for (size_t i = 1; i < result.points.size(); ++i) {
            const OutlinePoint& p = result.points[i];
            if (p.x < xMin) {
                xMin = p.x;
            }
            if (p.y < yMin) {
                yMin = p.y;
            }
            if (p.x > xMax) {
                xMax = p.x;
            }
            if (p.y > yMax) {
                yMax = p.y;
            }
        }
        result.xMin = xMin;
        result.yMin = yMin;
        result.xMax = xMax;
        result.yMax = yMax;
    }
    if (outOutline != nullptr) {
        *outOutline = result;
    }
    return XG_OK;
}

// ═════════════════════════════════════════════════════════════════════════════
//  彩色字体：COLR / CPAL / CBDT / CBLC
//
//  规范依据（OpenType 1.9.1，Microsoft 官方原文）：
//    · COLR —— Color Table：v0 = 基字形记录 + 图层记录（字形号 + 调色板下标）；
//      v1 引入 Paint 子文法（渐变/变换/合成）⇒ **本波不实现**。
//    · CPAL —— Color Palette Table：版本 0，调色板项为 **BGRA** 字节序。
//    · CBLC —— Color Bitmap Location Table：版本 3.0，strike = BitmapSize 记录。
//    · CBDT —— Color Bitmap Data Table：版本 3.0；字形位图格式 17/18/19 = PNG，
//      1/2/5/6/7 = 原始点阵（bitDepth=32 ⇒ BGRA）。
//  ⇒ 参考：https://learn.microsoft.com/en-us/typography/opentype/spec/colr
//          https://learn.microsoft.com/en-us/typography/opentype/spec/cpal
//          https://learn.microsoft.com/en-us/typography/opentype/spec/cblc
//          https://learn.microsoft.com/en-us/typography/opentype/spec/cbdt
// ═════════════════════════════════════════════════════════════════════════════

namespace {

/// 记录彩色表的错误并返回**精确**公共状态码。
///
/// 说明：`failWith` 的状态映射是**粗粒度**的历史遗留（`statusForKind` 把
///       TABLE_RANGE 映到 `XG_TEXT_NO_FONT`）⇒ 彩色表的失败类别是明确的
///       （结构非法 / 触限额），这里直接给出精确码：
///       结构非法 ⇒ `XG_TEXT_FONT_PARSE`；触限额 ⇒ `XG_TEXT_FONT_LIMIT`。
///       错误**类别**仍由 `FontEngineError::kind` 承载（与既有惯例一致）。
/// 清空错误记录。
/// 说明：**越界这类"调用方参数错"不记字体错误** ⇒ 否则 `XgFont_AskErrorInfo`
///       会把调用方的错报成"字形损坏"（两类完全不同的失败）。
void clearColorError(FontEngineError* out) {
    if (out == nullptr) {
        return;
    }
    out->kind = XG_TEXT_ERROR_NONE;
    out->byteOffset = -1;
    out->tableTag[0] = '\0';
}

XgStatus failColorWith(FontEngineError* out, uint32_t kind, int32_t offset, const char* tag) {
    failWith(out, kind, offset, tag);
    if (kind == XG_TEXT_ERROR_LIMIT_EXCEEDED) {
        return XG_TEXT_FONT_LIMIT;
    }
    return XG_TEXT_FONT_PARSE;
}

// ── 彩色表 tag（4 字节 tag 按大端打包成 u32）────────────────────────────────
// ⚠ **COLR/CPAL/CBDT/CBLC 在规范里是**大写** tag（与 'head'/'cmap' 等小写 tag 不同）
constexpr uint32_t kTagColr = 0x434F4C52u;  // 'COLR'
constexpr uint32_t kTagCpal = 0x4350414Cu;  // 'CPAL'
constexpr uint32_t kTagCbdt = 0x43424454u;  // 'CBDT'
constexpr uint32_t kTagCblc = 0x43424C43u;  // 'CBLC'

// ── 限额（12 篇 §2.3：限额必须在分配之前检查）───────────────────────────────
/// CBLC 的 strike 数上限。
constexpr uint32_t kMaxBitmapStrikes = 256u;
/// CPAL 的颜色记录数上限（每条 4 字节）。
constexpr uint32_t kMaxPaletteRecords = 65536u;
/// COLR 的图层记录数上限（每条 4 字节）。
constexpr uint32_t kMaxColorLayers = 65536u;
/// COLR 的基字形记录数上限（每条 6 字节）。
constexpr uint32_t kMaxColorBaseRecords = 65536u;

// ── 记录尺寸（OpenType 规范）─────────────────────────────────────────────────
constexpr uint32_t kColrBaseRecordSize = 6u;   ///< BaseGlyphRecord：u16 × 3
constexpr uint32_t kColrLayerRecordSize = 4u;  ///< LayerRecord：u16 × 2
constexpr uint32_t kCpalHeaderSize = 16u;      ///< CPAL 头：u16 × 4 + u32 × 2 = 16 字节
constexpr uint32_t kCblcHeaderSize = 8u;       ///< CBLC 头：u16 × 2 + u32
constexpr uint32_t kCblcBitmapSizeSize = 48u;  ///< BitmapSize：48 字节
constexpr uint32_t kIndexRecordSize = 8u;      ///< IndexSubtableRecord：u16 × 2 + u32
constexpr uint32_t kSmallMetricsSize = 5u;     ///< SmallGlyphMetrics
constexpr uint32_t kBigMetricsSize = 8u;       ///< BigGlyphMetrics

/// 读一个有符号字节（Cursor 只有 u8；这里取 int8 语义）。
int32_t readI8(const uint8_t* p) {
    return static_cast<int32_t>(static_cast<int8_t>(*p));
}

/// 小字形度量（5 字节）。
struct SmallMetrics {
    int32_t width = 0;
    int32_t height = 0;
    int32_t bearingX = 0;
    int32_t bearingY = 0;
    int32_t advance = 0;
};

/// 读小字形度量。
void readSmallMetrics(const uint8_t* p, SmallMetrics* out) {
    out->height = static_cast<int32_t>(p[0]);
    out->width = static_cast<int32_t>(p[1]);
    out->bearingX = readI8(p + 2);
    out->bearingY = readI8(p + 3);
    out->advance = static_cast<int32_t>(p[4]);
}

/// 大字形度量（8 字节；只用横向四项）。
void readBigMetrics(const uint8_t* p, SmallMetrics* out) {
    out->height = static_cast<int32_t>(p[0]);
    out->width = static_cast<int32_t>(p[1]);
    out->bearingX = readI8(p + 2);
    out->bearingY = readI8(p + 3);
    out->advance = static_cast<int32_t>(p[4]);
}

/// 读一个大端 u32（CBDT 字形位图数据块里的 `dataLen`）。
uint32_t readU32BE(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

/// 解析 COLR（**仅 v0**）。
///
/// @param[in]  table        COLR 表字节。
/// @param[in]  length       COLR 表长度。
/// @param[in]  paletteCount CPAL 颜色项数（用于校验调色板下标）。
/// @param[out] outLayers    基字形 → 图层（**自底向上**的 z 序）。
/// @param[out] outErr       错误记录。
/// @return XG_OK 成功；XG_UNSUPPORTED COLR 版本 ≥ 1（MILD：能力缺失）；
///         XG_TEXT_FONT_PARSE 表结构非法。
XgStatus parseColrV0(const uint8_t* table, uint32_t length, uint32_t baseOffset,
                     uint32_t paletteCount,
                     std::map<uint32_t, std::vector<ColorLayer>>* outLayers,
                     FontEngineError* outErr) {
    Cursor cur(table, length, 0);
    uint16_t version = 0;
    uint16_t numBaseGlyphRecords = 0;
    uint32_t baseGlyphRecordsOffset = 0;
    uint32_t layerRecordsOffset = 0;
    uint16_t numLayerRecords = 0;
    if (!cur.u16(version) || !cur.u16(numBaseGlyphRecords) || !cur.u32(baseGlyphRecordsOffset) ||
        !cur.u32(layerRecordsOffset) || !cur.u16(numLayerRecords)) {
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                              static_cast<int32_t>(baseOffset), "COLR");
    }
    if (version != 0u) {
        /* COLR v1 的图层用 Paint 表（渐变/变换/合成/裁剪盒）⇒ 本波**不实现**
           ⇒ MILD 降级（"能力缺失"），**不是**"字体损坏"（12 篇 §2.2）。 */
        return failUnsupported(outErr, static_cast<int32_t>(baseOffset));
    }
    if (numBaseGlyphRecords > kMaxColorBaseRecords || numLayerRecords > kMaxColorLayers) {
        return failColorWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED,
                              static_cast<int32_t>(baseOffset), "COLR");
    }
    const size_t baseBytes = static_cast<size_t>(numBaseGlyphRecords) * kColrBaseRecordSize;
    const size_t layerBytes = static_cast<size_t>(numLayerRecords) * kColrLayerRecordSize;
    if (static_cast<size_t>(baseGlyphRecordsOffset) + baseBytes > length ||
        static_cast<size_t>(layerRecordsOffset) + layerBytes > length) {
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                              static_cast<int32_t>(baseOffset), "COLR");
    }

    /* 图层记录先解析（基字形记录按 firstLayerIndex 指向它们）。 */
    std::vector<ColorLayer> layers;
    layers.reserve(numLayerRecords);
    Cursor layerCur(table, length, layerRecordsOffset);
    for (uint32_t i = 0; i < numLayerRecords; ++i) {
        uint16_t glyphId = 0;
        uint16_t paletteIndex = 0;
        if (!layerCur.u16(glyphId) || !layerCur.u16(paletteIndex)) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(baseOffset + layerCur.pos()), "COLR");
        }
        if (paletteCount != 0u && paletteIndex >= paletteCount) {
            /* 调色板下标越界 ⇒ 响亮失败（不静默画错颜色）。 */
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(baseOffset + layerCur.pos()), "COLR");
        }
        ColorLayer layer;
        layer.glyphId = glyphId;
        layer.paletteIndex = paletteIndex;
        layers.push_back(layer);
    }

    Cursor baseCur(table, length, baseGlyphRecordsOffset);
    for (uint32_t i = 0; i < numBaseGlyphRecords; ++i) {
        uint16_t glyphId = 0;
        uint16_t firstLayerIndex = 0;
        uint16_t numLayers = 0;
        if (!baseCur.u16(glyphId) || !baseCur.u16(firstLayerIndex) || !baseCur.u16(numLayers)) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(baseOffset + baseCur.pos()), "COLR");
        }
        if (static_cast<uint32_t>(firstLayerIndex) + numLayers > numLayerRecords) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(baseOffset + baseCur.pos()), "COLR");
        }
        std::vector<ColorLayer> baseLayers;
        baseLayers.reserve(numLayers);
        for (uint16_t k = 0; k < numLayers; ++k) {
            baseLayers.push_back(
                layers[static_cast<size_t>(firstLayerIndex) + static_cast<size_t>(k)]);
        }
        (*outLayers)[glyphId] = baseLayers;
    }
    return XG_OK;
}

/// 解析 CPAL（版本 0）。
///
/// @param[in]  table     CPAL 表字节。
/// @param[in]  length    CPAL 表长度。
/// @param[out] outColors **第 0 号调色板**的颜色项（失败时不写）。
/// @param[out] outErr    错误记录。
/// @return XG_OK 成功；XG_TEXT_FONT_PARSE 表结构非法。
XgStatus parseCpalV0(const uint8_t* table, uint32_t length, uint32_t baseOffset,
                     std::vector<PaletteColor>* outColors, FontEngineError* outErr) {
    if (length < kCpalHeaderSize) {
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CPAL");
    }
    Cursor cur(table, length, 0);
    uint16_t version = 0;
    uint16_t numPaletteEntries = 0;
    uint16_t numPalettes = 0;
    uint16_t numColorRecords = 0;
    uint32_t colorRecordsArrayOffset = 0;
    uint32_t paletteRecordsArrayOffset = 0;
    if (!cur.u16(version) || !cur.u16(numPaletteEntries) || !cur.u16(numPalettes) ||
        !cur.u16(numColorRecords) || !cur.u32(colorRecordsArrayOffset) ||
        !cur.u32(paletteRecordsArrayOffset)) {
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CPAL");
    }
    if (version != 0u) {
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CPAL");
    }
    if (numColorRecords > kMaxPaletteRecords) {
        return failColorWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED,
                                  static_cast<int32_t>(baseOffset), "CPAL");
    }
    if (numPalettes == 0u || numPaletteEntries == 0u) {
        return XG_OK;  /* 空调色板：合法，只是没有颜色 */
    }
    const size_t colorBytes = static_cast<size_t>(numColorRecords) * 4u;
    const size_t paletteBytes = static_cast<size_t>(numPalettes) * 2u;
    if (static_cast<size_t>(colorRecordsArrayOffset) + colorBytes > length ||
        static_cast<size_t>(paletteRecordsArrayOffset) + paletteBytes > length) {
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CPAL");
    }
    /* 第 0 号调色板的起始颜色记录下标（在 paletteRecordsArrayOffset 处）。 */
    uint16_t startIndex = 0;
    cur.setPos(paletteRecordsArrayOffset);
    if (!cur.u16(startIndex)) {
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CPAL");
    }
    if (static_cast<uint32_t>(startIndex) + numPaletteEntries > numColorRecords) {
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CPAL");
    }
    outColors->reserve(numPaletteEntries);
    for (uint16_t i = 0; i < numPaletteEntries; ++i) {
        const size_t at = static_cast<size_t>(colorRecordsArrayOffset) +
                          static_cast<size_t>(startIndex + i) * 4u;
        if (at + 4u > length) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CPAL");
        }
        PaletteColor color;
        color.blue = table[at];
        color.green = table[at + 1];
        color.red = table[at + 2];
        color.alpha = table[at + 3];
        outColors->push_back(color);
    }
    return XG_OK;
}

/// 把一段 CBDT 字形位图数据解析成 `ColorBitmap`（追加到索引）。
///
/// @param[in]  glyphId            字形号。
/// @param[in]  imageFormat        位图数据格式（**来自 CBLC 的 IndexSubtable 头**；
///                                数据块里**没有**格式字节 —— OpenType 1.9.1 CBDT）。
/// @param[in]  data               字形位图数据在 CBDT 表内的区间起点（绝对下标）。
/// @param[in]  dataSize           区间长度。
/// @param[in]  ppem               所属 strike 的每 em 像素数。
/// @param[in]  bitDepth           strike 的位深（32 ⇒ BGRA 原始点阵）。
/// @param[in]  subtableMetrics    IndexSubtable 里的度量（可为空 ⇒ 度量在
///                                字形位图数据里）。
/// @param[out] outIndex           字形号 → 位图索引。
/// @param[out] outErr             错误记录。
/// @return XG_OK 成功；XG_TEXT_FONT_PARSE 数据非法；XG_UNSUPPORTED 位图格式不支持。
XgStatus addBitmapEntry(uint32_t glyphId, uint16_t imageFormat, const uint8_t* data,
                         uint32_t dataSize, uint32_t ppem, uint32_t bitDepth,
                         uint32_t baseOffset, const SmallMetrics* subtableMetrics,
                         std::map<uint32_t, std::vector<ColorBitmap>>* outIndex,
                         FontEngineError* outErr) {
    if (dataSize == 0u) {
        return XG_OK;  /* 空区间 ⇒ 该字形在该 strike 里没有位图 */
    }
    SmallMetrics metrics;
    uint32_t payloadAt = 0u;
    uint32_t payloadSize = 0u;
    XgGlyphBitmapFormat format = XG_GLYPH_BITMAP_NONE;
    switch (imageFormat) {
        case 17u:  /* 小度量 + PNG */
        case 18u:  /* 大度量 + PNG */
        {
            const uint32_t metricsSize = (imageFormat == 17u) ? kSmallMetricsSize
                                                             : kBigMetricsSize;
            if (dataSize < metricsSize + 4u) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CBDT");
            }
            if (imageFormat == 17u) {
                readSmallMetrics(data, &metrics);
            } else {
                readBigMetrics(data, &metrics);
            }
            const uint32_t len = readU32BE(data + metricsSize);
            if (len > dataSize - metricsSize - 4u) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CBDT");
            }
            payloadAt = metricsSize + 4u;
            payloadSize = len;
            format = XG_GLYPH_BITMAP_PNG;
            break;
        }
        case 19u:  /* 度量在 IndexSubtable + PNG */
            if (dataSize < 4u) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CBDT");
            }
            {
                const uint32_t len = readU32BE(data);
                if (len > dataSize - 4u) {
                    return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                      static_cast<int32_t>(baseOffset), "CBDT");
                }
                payloadSize = len;
            }
            payloadAt = 4u;
            if (subtableMetrics == nullptr) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CBDT");
            }
            metrics = *subtableMetrics;
            format = XG_GLYPH_BITMAP_PNG;
            break;
        case 1u:   /* 小度量 + 字节对齐原始点阵 */
        case 2u:   /* 小度量 + 位对齐原始点阵 */
        case 6u:   /* 大度量 + 字节对齐原始点阵 */
        case 7u:   /* 大度量 + 位对齐原始点阵 */
        {
            const uint32_t metricsSize = (imageFormat == 1u || imageFormat == 2u)
                                             ? kSmallMetricsSize
                                             : kBigMetricsSize;
            if (dataSize < metricsSize) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CBDT");
            }
            if (imageFormat == 1u || imageFormat == 2u) {
                readSmallMetrics(data, &metrics);
            } else {
                readBigMetrics(data, &metrics);
            }
            payloadAt = metricsSize;
            payloadSize = dataSize - metricsSize;
            format = XG_GLYPH_BITMAP_RAW;
            break;
        }
        case 5u:   /* 度量在 IndexSubtable + 原始点阵 */
            if (subtableMetrics == nullptr) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                  static_cast<int32_t>(baseOffset), "CBDT");
            }
            metrics = *subtableMetrics;
            payloadAt = 0u;
            payloadSize = dataSize;
            format = XG_GLYPH_BITMAP_RAW;
            break;
        default:
            /* 格式 3/4（已废弃）、8/9（组件位图）以及任何未知格式号 ⇒
               **能力缺失**（MILD `XG_UNSUPPORTED`，不是"字体损坏"）；
               但也**不**当成"没有位图"（那会把"不支持"读成"没有"）。 */
            return failUnsupported(outErr, static_cast<int32_t>(baseOffset));
    }
    if (format == XG_GLYPH_BITMAP_RAW && bitDepth != 32u) {
        /* 原始点阵只交付 bitDepth=32（BGRA）；1/2/4/8 位的灰度点阵不是彩色。 */
        return failUnsupported(outErr, static_cast<int32_t>(baseOffset));
    }
    ColorBitmap bitmap;
    bitmap.data = data + payloadAt;
    bitmap.dataSize = payloadSize;
    bitmap.width = metrics.width;
    bitmap.height = metrics.height;
    bitmap.bearingX = metrics.bearingX;
    bitmap.bearingY = metrics.bearingY;
    bitmap.advance = metrics.advance;
    bitmap.format = format;
    bitmap.ppem = ppem;
    (*outIndex)[glyphId].push_back(bitmap);
    return XG_OK;
}

/// 解析一个 IndexSubtable（格式 1..5）。
///
/// @param[in]  subAt             IndexSubtable 在 CBLC 表内的绝对下标。
/// @param[in]  firstGlyphIndex   该子表覆盖的首个字形号。
/// @param[in]  lastGlyphIndex    该子表覆盖的末个字形号。
/// @param[in]  ppem              所属 strike 的每 em 像素数。
/// @param[in]  bitDepth          所属 strike 的位深。
/// @param[in]  cblcBytes         CBLC 表字节。
/// @param[in]  cblcLength        CBLC 表长度。
/// @param[in]  cbdtBytes         CBDT 表字节。
/// @param[in]  cbdtLength        CBDT 表长度。
/// @param[out] outIndex          字形号 → 位图索引。
/// @param[out] outErr            错误记录。
/// @return XG_OK 成功；XG_TEXT_FONT_PARSE 结构非法；XG_UNSUPPORTED 位图格式不支持。
XgStatus parseIndexSubtable(size_t subAt, uint16_t firstGlyphIndex, uint16_t lastGlyphIndex,
                             uint32_t ppem, uint32_t bitDepth, const uint8_t* cblcBytes,
                             uint32_t cblcLength, uint32_t cblcBase, const uint8_t* cbdtBytes,
                             uint32_t cbdtLength, uint32_t cbdtBase,
                             std::map<uint32_t, std::vector<ColorBitmap>>* outIndex,
                             FontEngineError* outErr) {
    Cursor sub(cblcBytes, cblcLength, subAt);
    uint16_t indexFormat = 0;
    uint16_t imageFormat = 0;
    uint32_t imageDataOffset = 0;
    if (!sub.u16(indexFormat) || !sub.u16(imageFormat) || !sub.u32(imageDataOffset)) {
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                        static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
    }
    if (static_cast<size_t>(imageDataOffset) > cbdtLength) {
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                        static_cast<int32_t>(cbdtBase + sub.pos()), "CBDT");
    }
    const uint32_t glyphCount = static_cast<uint32_t>(lastGlyphIndex) -
                                static_cast<uint32_t>(firstGlyphIndex) + 1u;
    /* 度量在 IndexSubtable 里（格式 2/5 携带 BigGlyphMetrics）。 */
    SmallMetrics subtableMetrics;
    const size_t dataAt = static_cast<size_t>(imageDataOffset);
    if (indexFormat == 2u) {
        uint32_t imageSize = 0;
        if (!sub.u32(imageSize)) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
        }
        const size_t metricsAt = sub.pos();
        if (!sub.skip(kBigMetricsSize)) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
        }
        readBigMetrics(cblcBytes + metricsAt, &subtableMetrics);
        if (dataAt + imageSize > cbdtLength) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(cbdtBase + sub.pos()), "CBDT");
        }
        /* 格式 2：区间内**所有**字形共用同一张位图。 */
        for (uint32_t g = 0; g < glyphCount; ++g) {
            const XgStatus st = addBitmapEntry(static_cast<uint32_t>(firstGlyphIndex) + g,
                                                imageFormat, cbdtBytes + dataAt, imageSize,
                                                ppem, bitDepth, cbdtBase, &subtableMetrics,
                                                outIndex, outErr);
            if (st != XG_OK) {
                return st;
            }
        }
        return XG_OK;
    }
    if (indexFormat == 5u) {
        uint32_t imageSize = 0;
        if (!sub.u32(imageSize)) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
        }
        const size_t metricsAt = sub.pos();
        if (!sub.skip(kBigMetricsSize)) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
        }
        readBigMetrics(cblcBytes + metricsAt, &subtableMetrics);
        uint32_t numGlyphs = 0;
        if (!sub.u32(numGlyphs)) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
        }
        if (numGlyphs > kMaxBitmapStrikes * 64u) {
            return failColorWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED,
                            static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
        }
        if (dataAt + imageSize > cbdtLength) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(cbdtBase + sub.pos()), "CBDT");
        }
        /* 格式 5：字形号**稀疏**（数组显式列出）⇒ 只给列出的字形挂位图。 */
        for (uint32_t i = 0; i < numGlyphs; ++i) {
            uint16_t glyphId = 0;
            if (!sub.u16(glyphId)) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
            }
            const XgStatus st = addBitmapEntry(glyphId, imageFormat, cbdtBytes + dataAt,
                                                imageSize, ppem, bitDepth, cbdtBase,
                                                &subtableMetrics, outIndex, outErr);
            if (st != XG_OK) {
                return st;
            }
        }
        return XG_OK;
    }
    if (indexFormat == 1u || indexFormat == 3u) {
        const uint32_t numOffsets = glyphCount + 1u;
        std::vector<uint32_t> offsets(numOffsets, 0u);
        for (uint32_t i = 0; i < numOffsets; ++i) {
            uint32_t value = 0;
            if (indexFormat == 1u) {
                if (!sub.u32(value)) {
                    return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                    static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
                }
            } else {
                uint16_t narrow = 0;
                if (!sub.u16(narrow)) {
                    return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                    static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
                }
                value = narrow;
            }
            offsets[i] = value;
        }
        for (uint32_t g = 0; g < glyphCount; ++g) {
            const uint32_t from = offsets[g];
            const uint32_t to = offsets[g + 1u];
            if (to <= from) {
                continue;  /* 空区间 ⇒ 该字形在该 strike 里没有位图 */
            }
            const size_t glyphDataAt = dataAt + from;
            if (glyphDataAt + (to - from) > cbdtLength) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                static_cast<int32_t>(cbdtBase + sub.pos()), "CBDT");
            }
            const XgStatus st = addBitmapEntry(static_cast<uint32_t>(firstGlyphIndex) + g,
                                                imageFormat, cbdtBytes + glyphDataAt,
                                                to - from, ppem, bitDepth, cbdtBase, nullptr,
                                                outIndex, outErr);
            if (st != XG_OK) {
                return st;
            }
        }
        return XG_OK;
    }
    if (indexFormat == 4u) {
        uint32_t numGlyphs = 0;
        if (!sub.u32(numGlyphs)) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
        }
        if (numGlyphs > kMaxBitmapStrikes * 64u) {
            return failColorWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED,
                            static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
        }
        /* GlyphIdOffsetPair[numGlyphs + 1]：第 i 对覆盖 [offset_i, offset_{i+1})。 */
        std::vector<uint16_t> glyphIds(numGlyphs + 1u, 0u);
        std::vector<uint32_t> offsets(numGlyphs + 1u, 0u);
        for (uint32_t i = 0; i <= numGlyphs; ++i) {
            uint16_t narrow = 0;
            if (!sub.u16(glyphIds[i]) || !sub.u16(narrow)) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
            }
            offsets[i] = narrow;
        }
        for (uint32_t i = 0; i < numGlyphs; ++i) {
            const uint32_t from = offsets[i];
            const uint32_t to = offsets[i + 1u];
            if (to <= from) {
                continue;  /* 空区间 ⇒ 该字形在该 strike 里没有位图 */
            }
            const size_t glyphDataAt = dataAt + from;
            if (glyphDataAt + (to - from) > cbdtLength) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                static_cast<int32_t>(cbdtBase + sub.pos()), "CBDT");
            }
            const XgStatus st = addBitmapEntry(glyphIds[i], imageFormat,
                                                cbdtBytes + glyphDataAt, to - from,
                                                ppem, bitDepth, cbdtBase, nullptr, outIndex,
                                                outErr);
            if (st != XG_OK) {
                return st;
            }
        }
        return XG_OK;
    }
    return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE, static_cast<int32_t>(cblcBase + sub.pos()), "CBLC");
}

/// 解析 CBLC + CBDT ⇒ 字形号 → 各 strike 的位图索引。
XgStatus parseBitmapTables(const uint8_t* cblcBytes, uint32_t cblcLength, uint32_t cblcBase,
                           const uint8_t* cbdtBytes, uint32_t cbdtLength, uint32_t cbdtBase,
                           std::map<uint32_t, std::vector<ColorBitmap>>* outIndex,
                           FontEngineError* outErr) {
    Cursor cblcCur(cblcBytes, cblcLength, 0);
    uint16_t majorVersion = 0;
    uint16_t minorVersion = 0;
    uint32_t numSizes = 0;
    if (!cblcCur.u16(majorVersion) || !cblcCur.u16(minorVersion) || !cblcCur.u32(numSizes)) {
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                              static_cast<int32_t>(cblcBase), "CBLC");
    }
    if (majorVersion != 3u) {
        /* CBLC 现行版本是 3.0；其它版本结构未定义 ⇒ 响亮失败（不猜）。 */
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                              static_cast<int32_t>(cblcBase), "CBLC");
    }
    if (numSizes > kMaxBitmapStrikes) {
        return failColorWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED,
                              static_cast<int32_t>(cblcBase), "CBLC");
    }
    if (static_cast<size_t>(kCblcHeaderSize) +
            static_cast<size_t>(numSizes) * kCblcBitmapSizeSize > cblcLength) {
        return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                              static_cast<int32_t>(cblcBase), "CBLC");
    }
    for (uint32_t strikeIndex = 0; strikeIndex < numSizes; ++strikeIndex) {
        const size_t sizeAt = kCblcHeaderSize +
                              static_cast<size_t>(strikeIndex) * kCblcBitmapSizeSize;
        Cursor sizeCur(cblcBytes, cblcLength, sizeAt);
        uint32_t indexSubtableListOffset = 0;
        uint32_t indexSubtableListSize = 0;
        uint32_t numberOfIndexSubtables = 0;
        uint32_t colorRef = 0;
        if (!sizeCur.u32(indexSubtableListOffset) || !sizeCur.u32(indexSubtableListSize) ||
            !sizeCur.u32(numberOfIndexSubtables) || !sizeCur.u32(colorRef)) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(cblcBase + sizeCur.pos()), "CBLC");
        }
        /* 跳过两段 SbitLineMetrics（各 12 字节）。 */
        if (!sizeCur.skip(24u)) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(cblcBase + sizeCur.pos()), "CBLC");
        }
        uint16_t startGlyphIndex = 0;
        uint16_t endGlyphIndex = 0;
        uint8_t ppemX = 0;
        uint8_t ppemY = 0;
        uint8_t bitDepth = 0;
        if (!sizeCur.u16(startGlyphIndex) || !sizeCur.u16(endGlyphIndex) ||
            !sizeCur.u8(ppemX) || !sizeCur.u8(ppemY) || !sizeCur.u8(bitDepth)) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                            static_cast<int32_t>(cblcBase + sizeCur.pos()), "CBLC");
        }
        if (numberOfIndexSubtables > kMaxBitmapStrikes) {
            return failColorWith(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED,
                              static_cast<int32_t>(cblcBase), "CBLC");
        }
        const size_t listAt = static_cast<size_t>(indexSubtableListOffset);
        if (listAt + indexSubtableListSize > cblcLength ||
            static_cast<size_t>(numberOfIndexSubtables) * kIndexRecordSize > indexSubtableListSize) {
            return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                              static_cast<int32_t>(cblcBase), "CBLC");
        }
        for (uint32_t subIndex = 0; subIndex < numberOfIndexSubtables; ++subIndex) {
            Cursor recCur(cblcBytes, cblcLength, listAt + subIndex * kIndexRecordSize);
            uint16_t firstGlyphIndex = 0;
            uint16_t lastGlyphIndex = 0;
            uint32_t indexSubtableOffset = 0;
            if (!recCur.u16(firstGlyphIndex) || !recCur.u16(lastGlyphIndex) ||
                !recCur.u32(indexSubtableOffset)) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                static_cast<int32_t>(cblcBase + recCur.pos()), "CBLC");
            }
            if (lastGlyphIndex < firstGlyphIndex) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                static_cast<int32_t>(cblcBase + recCur.pos()), "CBLC");
            }
            const size_t subAt = listAt + static_cast<size_t>(indexSubtableOffset);
            if (subAt >= cblcLength) {
                return failColorWith(outErr, XG_TEXT_ERROR_TABLE_RANGE,
                                static_cast<int32_t>(cblcBase + recCur.pos()), "CBLC");
            }
            const XgStatus st = parseIndexSubtable(subAt, firstGlyphIndex, lastGlyphIndex,
                                                    ppemX, bitDepth, cblcBytes, cblcLength,
                                                    cblcBase, cbdtBytes, cbdtLength, cbdtBase,
                                                    outIndex, outErr);
            if (st != XG_OK) {
                return st;
            }
        }
    }
    return XG_OK;
}

}  // namespace

XgStatus TrueTypeFace::ensureColor(FontEngineError* outErr) {
    if (colorParsed_) {
        return XG_OK;
    }
    /* ★ **原子提交**：先解析到**局部**容器，全部成功才写进成员 ⇒ 失败时
       成员保持"未解析"（重试安全，且**不留半写状态**）。 */
    std::map<uint32_t, std::vector<ColorLayer>> layers;
    std::vector<PaletteColor> colors;
    std::map<uint32_t, std::vector<ColorBitmap>> bitmaps;

    /* 失败记录**先落本地**再回填调用方 ⇒ 失败信息**不丢**（12 篇 §3）。 */
    FontEngineError local;
    const TableEntry* cpal = findTable(kTagCpal);
    const TableEntry* colr = findTable(kTagColr);
    /* 规范：COLR 存在但 CPAL 缺失 ⇒ **COLR 被忽略**（颜色无处可取）。 */
    if (cpal != nullptr) {
        const XgStatus st = parseCpalV0(bytes_ + cpal->offset, cpal->length, cpal->offset,
                                        &colors, &local);
        if (st != XG_OK) {
            colorError_ = local;
            if (outErr != nullptr) {
                *outErr = local;
            }
            return st;
        }
    }
    if (colr != nullptr && cpal != nullptr) {
        const XgStatus st = parseColrV0(bytes_ + colr->offset, colr->length, colr->offset,
                                        static_cast<uint32_t>(colors.size()), &layers, &local);
        if (st != XG_OK) {
            colorError_ = local;
            if (outErr != nullptr) {
                *outErr = local;
            }
            return st;
        }
    }
    const TableEntry* cblc = findTable(kTagCblc);
    const TableEntry* cbdt = findTable(kTagCbdt);
    if (cblc != nullptr && cbdt != nullptr) {
        const XgStatus st = parseBitmapTables(bytes_ + cblc->offset, cblc->length,
                                              cblc->offset, bytes_ + cbdt->offset,
                                              cbdt->length, cbdt->offset, &bitmaps, &local);
        if (st != XG_OK) {
            colorError_ = local;
            if (outErr != nullptr) {
                *outErr = local;
            }
            return st;
        }
    }
    cpal_ = colors;
    colrLayers_ = layers;
    cbdtIndex_ = bitmaps;
    colorParsed_ = true;
    return XG_OK;
}


XgStatus TrueTypeFace::colorSourceOf(uint32_t glyphId, XgGlyphColorSource* outSource,
                                      FontEngineError* outErr) {
    if (glyphId >= numGlyphs_) {
        /* ★ 越界是**调用方参数错**，不是字体损坏 ⇒ **不记错误**（否则 AskErrorInfo
           会把调用方的错报成"字形损坏"）⇒ 只返回 XG_RANGE。 */
        clearColorError(outErr);
        return XG_RANGE;
    }
    const XgStatus st = ensureColor(outErr);
    if (st != XG_OK) {
        return st;
    }
    XgGlyphColorSource source = XG_GLYPH_COLOR_NONE;
    const std::map<uint32_t, std::vector<ColorLayer>>::const_iterator layerIt =
        colrLayers_.find(glyphId);
    if (layerIt != colrLayers_.end() && !layerIt->second.empty()) {
        source = XG_GLYPH_COLOR_LAYERS;
    } else {
        const std::map<uint32_t, std::vector<ColorBitmap>>::const_iterator bitmapIt =
            cbdtIndex_.find(glyphId);
        if (bitmapIt != cbdtIndex_.end() && !bitmapIt->second.empty()) {
            source = XG_GLYPH_COLOR_BITMAP;
        }
    }
    if (outSource != nullptr) {
        *outSource = source;
    }
    return XG_OK;
}

XgStatus TrueTypeFace::colorLayersOf(uint32_t glyphId, std::vector<ColorLayer>* outLayers,
                                      FontEngineError* outErr) {
    if (glyphId >= numGlyphs_) {
        /* ★ 越界是**调用方参数错**，不是字体损坏 ⇒ **不记错误**（否则 AskErrorInfo
           会把调用方的错报成"字形损坏"）⇒ 只返回 XG_RANGE。 */
        clearColorError(outErr);
        return XG_RANGE;
    }
    const XgStatus st = ensureColor(outErr);
    if (st != XG_OK) {
        return st;
    }
    std::vector<ColorLayer> result;
    const std::map<uint32_t, std::vector<ColorLayer>>::const_iterator it =
        colrLayers_.find(glyphId);
    if (it != colrLayers_.end()) {
        result = it->second;
    }
    if (outLayers != nullptr) {
        *outLayers = result;
    }
    return XG_OK;
}

XgStatus TrueTypeFace::colorPaletteOf(std::vector<PaletteColor>* outColors,
                                       FontEngineError* outErr) {
    const XgStatus st = ensureColor(outErr);
    if (st != XG_OK) {
        return st;
    }
    if (outColors != nullptr) {
        *outColors = cpal_;
    }
    return XG_OK;
}

XgStatus TrueTypeFace::colorBitmapOf(uint32_t glyphId, uint32_t pixelSize,
                                      ColorBitmap* outBitmap, FontEngineError* outErr) {
    if (glyphId >= numGlyphs_) {
        /* ★ 越界是**调用方参数错**，不是字体损坏 ⇒ **不记错误**（否则 AskErrorInfo
           会把调用方的错报成"字形损坏"）⇒ 只返回 XG_RANGE。 */
        clearColorError(outErr);
        return XG_RANGE;
    }
    const XgStatus st = ensureColor(outErr);
    if (st != XG_OK) {
        return st;
    }
    const std::map<uint32_t, std::vector<ColorBitmap>>::const_iterator it =
        cbdtIndex_.find(glyphId);
    if (it == cbdtIndex_.end() || it->second.empty()) {
        return XG_NOT_FOUND;  /* 该字形在**任何** strike 里都没有位图 */
    }
    /* strike 挑选：ppem 与请求尺寸最接近者（距离相同时取 ppem 较大者）。 */
    const ColorBitmap* best = nullptr;
    uint32_t bestDistance = 0u;
    for (size_t i = 0; i < it->second.size(); ++i) {
        const ColorBitmap& candidate = it->second[i];
        const uint32_t ppem = candidate.ppem;
        const uint32_t distance = (ppem > pixelSize) ? (ppem - pixelSize) : (pixelSize - ppem);
        if (best == nullptr || distance < bestDistance ||
            (distance == bestDistance && ppem > best->ppem)) {
            best = &candidate;
            bestDistance = distance;
        }
    }
    if (best == nullptr) {
        return XG_NOT_FOUND;
    }
    if (outBitmap != nullptr) {
        *outBitmap = *best;
    }
    return XG_OK;
}

}  // namespace text
}  // namespace xgui
