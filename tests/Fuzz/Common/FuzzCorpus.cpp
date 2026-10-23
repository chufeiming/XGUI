/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzCorpus.cpp
 *  模块:   tests（模糊测试） / common（对抗语料现造器）
 *  职责:   逐字节拼装 TrueType / PNG 对抗语料，并实现 hex 种子编解码
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **PNG 侧自带 CRC32 与 zlib stored 块**（不借被测引擎的编码器）
 *      ⇒ 语料是独立判据：引擎解不出我们造的合法 PNG ⇒ 引擎坏了。
 *      **字体侧按 sfnt 规范拼装**，每个样本对应一条明确的对抗点（见
 *      `FontSamples()` 的逐条注释）⇒ 复核者能"按图索骥"地重放。
 *
 *      **点数超限样本用"重复标志位"压缩**（flags 的 REPEAT 位）⇒ 两个
 *      32769 点的子字形只占几百字节，却能把复合展开的点数推到 65538
 *      ⇒ 限额闸门真的被走到（不是"没崩就算过"）。
 *
 *      **资源包侧按 `XGUIBUNDLE1` 文本格式拼装** ⇒ 限额越界与结构损坏各自
 *      成样本；**限额样本刻意不带载荷** ⇒ 引擎必须**在读载荷之前**拒绝 ⇒
 *      证明限额闸门真的前置（12 篇 §2.2）。`Expect` 期望判定让语料同时是
 *      **回归语料**（合法输入必须被接受 **且** 畸形输入必须被拒 ⇒ 两向）。
 *------------------------------------------------------------------------------
 *  依赖:   Common/FuzzCorpus.h
 *  导出:   fuzz::corpus::{DecodeHexText, EncodeHexText, FontSamples, PngSamples,
 *                          BundleSamples}
 *  不变量: 同一输入恒得同一组字节；`FontSamples()`/`PngSamples()`/
 *          `BundleSamples()` 每次调用返回**完全相同**的字节序列
 *  线程:   reentrant（纯函数）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（TrueType / PNG 对抗语料现造器）
 *      2026-10-23  rev2  加**资源包**（`XGUIBUNDLE1`）对抗语料 + `Expect`
 *                      期望判定 ⇒ 语料同时充当**回归语料**。
 *============================================================================*/
#include "Common/FuzzCorpus.h"

#include <cstdio>
#include <cstring>

namespace fuzz {
namespace corpus {
namespace {

// ── 字节写入工具（字体侧一律大端）───────────────────────────────────────────

void putU8(std::vector<uint8_t>& v, uint8_t x) {
    v.push_back(x);
}

void putU16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
    v.push_back(static_cast<uint8_t>(x & 0xFFu));
}

void putU32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>((x >> 24) & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 16) & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
    v.push_back(static_cast<uint8_t>(x & 0xFFu));
}

void putI16(std::vector<uint8_t>& v, int16_t x) {
    putU16(v, static_cast<uint16_t>(x));
}

/// 追加**小端** u16（deflate stored 块的 LEN/NLEN 是小端；其余都是大端）。
void putU16le(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
}

/// 在既有缓冲的指定位置写大端 u16。
void putU16At(std::vector<uint8_t>& v, size_t at, uint16_t x) {
    v[at] = static_cast<uint8_t>((x >> 8) & 0xFFu);
    v[at + 1u] = static_cast<uint8_t>(x & 0xFFu);
}

/// 在既有缓冲的指定位置写大端 i16。
void putI16At(std::vector<uint8_t>& v, size_t at, int16_t x) {
    putU16At(v, at, static_cast<uint16_t>(x));
}

/// 在既有缓冲的指定位置写大端 u32。
void putU32At(std::vector<uint8_t>& v, size_t at, uint32_t x) {
    v[at] = static_cast<uint8_t>((x >> 24) & 0xFFu);
    v[at + 1u] = static_cast<uint8_t>((x >> 16) & 0xFFu);
    v[at + 2u] = static_cast<uint8_t>((x >> 8) & 0xFFu);
    v[at + 3u] = static_cast<uint8_t>(x & 0xFFu);
}

// ── sfnt（TrueType）拼装 ────────────────────────────────────────────────────

/// 一张待装配的表。
struct TtfTable {
    const char* tag;             ///< 4 字符 tag
    std::vector<uint8_t> data;   ///< 表内容
};

/// 表目录里第 `index` 张表的记录起点（相对文件起点）。
///
/// @param[in] index 表序号（0 = 第一张）。
/// @return 记录起点（字节偏移）。
size_t TableRecordAt(size_t index) {
    return 12u + 16u * index;
}

/// 装配一份 sfnt 文件（表目录 + 表数据）。
///
/// @param[in] tables  表列表（顺序固定 ⇒ 文件布局确定）。
/// @param[in] version sfnt 版本号（0x00010000 = TrueType；可故意传非法值）。
/// @return 文件字节。
/// @note 表数据按 4 字节对齐；**校验和不填**（解析器明确不验校验和：真字体
///       常带错校验和，验了会误杀）。
std::vector<uint8_t> BuildTtf(const std::vector<TtfTable>& tables, uint32_t version) {
    const size_t count = tables.size();
    const size_t dirBytes = 12u + 16u * count;
    std::vector<uint8_t> out(dirBytes, 0u);

    putU32At(out, 0u, version);
    putU16At(out, 4u, static_cast<uint16_t>(count));
    uint32_t maxPow2 = 1u;
    uint32_t entrySelector = 0u;
    while ((maxPow2 * 2u) <= count && maxPow2 < 0x8000u) {
        maxPow2 *= 2u;
        ++entrySelector;
    }
    putU16At(out, 6u, static_cast<uint16_t>(maxPow2 * 16u));
    putU16At(out, 8u, static_cast<uint16_t>(entrySelector));
    putU16At(out, 10u, static_cast<uint16_t>(count * 16u - maxPow2 * 16u));

    size_t offset = dirBytes;
    for (size_t i = 0; i < count; ++i) {
        while ((offset % 4u) != 0u) {
            out.push_back(0u);
            ++offset;
        }
        const size_t rec = TableRecordAt(i);
        for (size_t k = 0; k < 4u; ++k) {
            out[rec + k] = static_cast<uint8_t>(tables[i].tag[k]);
        }
        putU32At(out, rec + 8u, static_cast<uint32_t>(offset));
        putU32At(out, rec + 12u, static_cast<uint32_t>(tables[i].data.size()));
        out.insert(out.end(), tables[i].data.begin(), tables[i].data.end());
        offset += tables[i].data.size();
    }
    return out;
}

/// head 表（54 字节）。
std::vector<uint8_t> MakeHead(uint16_t unitsPerEm, int16_t indexToLocFormat, uint32_t magic) {
    std::vector<uint8_t> t(54u, 0u);
    putU32At(t, 0u, 0x00010000u);
    putU32At(t, 12u, magic);
    putU16At(t, 16u, 0x0003u);
    putU16At(t, 18u, unitsPerEm);
    putI16At(t, 50u, indexToLocFormat);
    return t;
}

/// maxp 表（6 字节：版本 + numGlyphs）。
std::vector<uint8_t> MakeMaxp(uint16_t numGlyphs) {
    std::vector<uint8_t> t(6u, 0u);
    putU32At(t, 0u, 0x00010000u);
    putU16At(t, 4u, numGlyphs);
    return t;
}

/// hhea 表（36 字节）。
std::vector<uint8_t> MakeHhea(int16_t ascender, int16_t descender, int16_t lineGap,
                               uint16_t numberOfHMetrics) {
    std::vector<uint8_t> t(36u, 0u);
    putU32At(t, 0u, 0x00010000u);
    putI16At(t, 4u, ascender);
    putI16At(t, 6u, descender);
    putI16At(t, 8u, lineGap);
    putU16At(t, 10u, 1000u);  /* advanceWidthMax */
    putI16At(t, 18u, 1);      /* caretSlopeRise */
    putU16At(t, 34u, numberOfHMetrics);
    return t;
}

/// hmtx 表（numberOfHMetrics 条 (advance, lsb) ＋ 尾段 lsb）。
std::vector<uint8_t> MakeHmtx(uint16_t numGlyphs, uint16_t numberOfHMetrics, uint16_t advance) {
    std::vector<uint8_t> t;
    for (uint16_t i = 0; i < numberOfHMetrics; ++i) {
        putU16(t, advance);
        putI16(t, 0);
    }
    for (uint16_t i = numberOfHMetrics; i < numGlyphs; ++i) {
        putI16(t, 0);
    }
    return t;
}

/// cmap 表（format 4 子表；把 [startCode, endCode] 映射到 gid）。
///
/// @note 子表布局按解析器口径：format(2) length(2) language(2) segCountX2(2)
///       searchRange(2) entrySelector(2) rangeShift(2) endCode[] reservedPad(2)
///       startCode[] idDelta[] idRangeOffset[]。
std::vector<uint8_t> MakeCmapFormat4(uint16_t startCode, uint16_t endCode, uint16_t gid) {
    std::vector<uint8_t> sub;
    putU16(sub, 4u);   /* format */
    putU16(sub, 32u);  /* length = 16 + 8 * segCount(2) */
    putU16(sub, 0u);   /* language */
    putU16(sub, 4u);   /* segCountX2 */
    putU16(sub, 4u);   /* searchRange */
    putU16(sub, 1u);   /* entrySelector */
    putU16(sub, 0u);   /* rangeShift */
    putU16(sub, endCode);
    putU16(sub, 0xFFFFu);
    putU16(sub, 0u);   /* reservedPad */
    putU16(sub, startCode);
    putU16(sub, 0xFFFFu);
    putU16(sub, static_cast<uint16_t>((static_cast<uint32_t>(gid) + 0x10000u -
                                       static_cast<uint32_t>(startCode)) & 0xFFFFu));
    putU16(sub, static_cast<uint16_t>((1u + 0x10000u - 0xFFFFu) & 0xFFFFu));
    putU16(sub, 0u);   /* idRangeOffset[0] */
    putU16(sub, 0u);   /* idRangeOffset[1] */

    std::vector<uint8_t> cmap;
    putU16(cmap, 0u);   /* version */
    putU16(cmap, 1u);   /* numTables */
    putU16(cmap, 3u);   /* platformID = Windows */
    putU16(cmap, 1u);   /* encodingID = Unicode BMP */
    putU32(cmap, 12u);  /* 子表在 cmap 表内的偏移 */
    cmap.insert(cmap.end(), sub.begin(), sub.end());
    return cmap;
}

/// cmap 表（format 4 子表但 **segCountX2 为奇数** ⇒ 子表非法 ⇒ 被跳过）。
std::vector<uint8_t> MakeCmapBrokenSegCount() {
    std::vector<uint8_t> cmap = MakeCmapFormat4(0x41u, 0x41u, 1u);
    putU16At(cmap, 12u + 6u, 3u);  /* 子表 +6 处是 segCountX2 */
    return cmap;
}

/// cmap 表（**唯一子表的格式是 5** ⇒ 解析器不认识 ⇒ 合法子表数 = 0）。
std::vector<uint8_t> MakeCmapUnknownFormat() {
    std::vector<uint8_t> cmap = MakeCmapFormat4(0x41u, 0x41u, 1u);
    putU16At(cmap, 12u, 5u);
    return cmap;
}

/// loca 表（短格式：每项是字节偏移的一半 ⇒ 偏移必须为偶数）。
std::vector<uint8_t> MakeLocaShort(const std::vector<uint32_t>& byteOffsets) {
    std::vector<uint8_t> t;
    for (size_t i = 0; i < byteOffsets.size(); ++i) {
        putU16(t, static_cast<uint16_t>(byteOffsets[i] / 2u));
    }
    return t;
}

/// 简单字形：1 条轮廓、3 个点（一个三角形）。
std::vector<uint8_t> MakeSimpleGlyphTriangle() {
    std::vector<uint8_t> g;
    putI16(g, 1);     /* numberOfContours */
    putI16(g, 0);     /* xMin */
    putI16(g, 0);     /* yMin */
    putI16(g, 100);   /* xMax */
    putI16(g, 100);   /* yMax */
    putU16(g, 2u);    /* endPtsOfContours[0] = 2 ⇒ 3 个点 */
    putU16(g, 0u);    /* instructionLength */
    putU8(g, 0x01u);  /* flags：on-curve，x/y 用 i16 增量 */
    putU8(g, 0x01u);
    putU8(g, 0x01u);
    putI16(g, 0);
    putI16(g, 100);
    putI16(g, 0);
    putI16(g, 0);
    putI16(g, 0);
    putI16(g, 100);
    return g;
}

/// 简单字形：**点数可调**（用 flags 的 REPEAT 位压缩 ⇒ 字节数与点数无关）。
///
/// @param[in] pointCount 点数（>= 1）。
/// @return 字形字节。
/// @note flags = ON_CURVE|REPEAT|X_SAME|Y_SAME ⇒ 坐标增量恒 0 且**不占字节**
///       ⇒ 每个点只花 1 个标志字节（REPEAT 组摊薄后更少）。
std::vector<uint8_t> MakeSimpleGlyphManyPoints(uint32_t pointCount) {
    std::vector<uint8_t> g;
    putI16(g, 1);                            /* numberOfContours */
    putI16(g, 0);
    putI16(g, 0);
    putI16(g, 0);
    putI16(g, 0);
    putU16(g, static_cast<uint16_t>(pointCount - 1u));  /* endPtsOfContours[0] */
    putU16(g, 0u);                           /* instructionLength */
    uint32_t done = 0u;
    while (done < pointCount) {
        const uint32_t left = pointCount - done;
        if (left > 256u) {
            putU8(g, 0x39u);  /* ON_CURVE|REPEAT|X_SAME|Y_SAME */
            putU8(g, 255u);   /* 追加 255 个 ⇒ 本组共 256 个点 */
            done += 256u;
        } else {
            putU8(g, 0x31u);  /* ON_CURVE|X_SAME|Y_SAME（无 REPEAT） */
            done += 1u;
        }
    }
    return g;
}

/// 复合字形：一个分量，引用 `childIndex`。
///
/// @param[in] childIndex 子字形号。
/// @param[in] more       true ⇒ 该分量后面还有分量（置 MORE_COMPONENTS）。
/// @return 字形字节。
/// @note flags = ARG_1_AND_2_ARE_WORDS | ARGS_ARE_XY_VALUES（0x0003）。
std::vector<uint8_t> MakeCompositeGlyph(uint16_t childIndex, bool more) {
    std::vector<uint8_t> g;
    putI16(g, -1);     /* numberOfContours = -1 ⇒ 复合字形 */
    putI16(g, 0);
    putI16(g, 0);
    putI16(g, 0);
    putI16(g, 0);
    putU16(g, more ? 0x0023u : 0x0003u);
    putU16(g, childIndex);
    putI16(g, 0);      /* arg1 = dx */
    putI16(g, 0);      /* arg2 = dy */
    return g;
}

/// 把字形数据补齐到偶数字节（短 loca 要求偏移为偶数）。
std::vector<uint8_t> PadEven(const std::vector<uint8_t>& g) {
    std::vector<uint8_t> out = g;
    while ((out.size() % 2u) != 0u) {
        out.push_back(0u);
    }
    return out;
}

/// 字体骨架：表内容齐备后交给 BuildTtf 装配。
///
/// 说明：表顺序固定为 [head, hhea, maxp, cmap, hmtx, loca, glyf] ⇒ 表目录
/// 记录下标可预测（复核者可直接按下标改字段）。
struct FontParts {
    std::vector<uint8_t> head;
    std::vector<uint8_t> hhea;
    std::vector<uint8_t> maxp;
    std::vector<uint8_t> cmap;
    std::vector<uint8_t> hmtx;
    std::vector<uint8_t> loca;
    std::vector<uint8_t> glyf;
    bool withCmap = true;
};

/// 按固定表顺序装配字体。
std::vector<uint8_t> AssembleFont(const FontParts& parts, uint32_t version) {
    std::vector<TtfTable> tables;
    tables.push_back(TtfTable{"head", parts.head});
    tables.push_back(TtfTable{"hhea", parts.hhea});
    tables.push_back(TtfTable{"maxp", parts.maxp});
    if (parts.withCmap) {
        tables.push_back(TtfTable{"cmap", parts.cmap});
    }
    tables.push_back(TtfTable{"hmtx", parts.hmtx});
    tables.push_back(TtfTable{"loca", parts.loca});
    tables.push_back(TtfTable{"glyf", parts.glyf});
    return BuildTtf(tables, version);
}

/// 一份"最小但合法"的 TrueType 字体（2 个字形：0 号空、1 号三角形）。
FontParts MakeValidFontParts() {
    FontParts parts;
    parts.head = MakeHead(1000u, 0, 0x5F0F3CF5u);
    parts.hhea = MakeHhea(800, -200, 0, 2u);
    parts.maxp = MakeMaxp(2u);
    parts.cmap = MakeCmapFormat4(0x41u, 0x41u, 1u);
    parts.hmtx = MakeHmtx(2u, 2u, 500u);
    const std::vector<uint8_t> glyf = PadEven(MakeSimpleGlyphTriangle());
    parts.glyf = glyf;
    parts.loca = MakeLocaShort({0u, 0u, static_cast<uint32_t>(glyf.size())});
    return parts;
}

// ── PNG 拼装 ────────────────────────────────────────────────────────────────

/// PNG 签名。
const uint8_t kPngSignature[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};

/// CRC32（IEEE 802.3，多项式 0xEDB88320，反射式）。
uint32_t Crc32(const uint8_t* data, size_t size) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int32_t bit = 0; bit < 8; ++bit) {
            const uint32_t mask = 0u - (crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

/// Adler-32（zlib 校验和）。
uint32_t Adler32(const std::vector<uint8_t>& data) {
    uint32_t a = 1u;
    uint32_t b = 0u;
    for (size_t i = 0; i < data.size(); ++i) {
        a = (a + static_cast<uint32_t>(data[i])) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

/// zlib 流（stored 块；**不压缩** ⇒ 字节可逐字节复算）。
std::vector<uint8_t> ZlibStored(const std::vector<uint8_t>& raw) {
    std::vector<uint8_t> out;
    out.push_back(0x78u);  /* CM = 8, CINFO = 7 */
    out.push_back(0x01u);  /* FCHECK ⇒ 0x7801 % 31 == 0 */
    size_t pos = 0u;
    while (true) {
        const size_t n = (raw.size() - pos > 65535u) ? 65535u : (raw.size() - pos);
        const bool final = (pos + n >= raw.size());
        out.push_back(final ? 0x01u : 0x00u);
        /* ⚠ **LEN/NLEN 是小端**（RFC 1951 §3.2.4）—— PNG 的 chunk 长度是大端，
         *   两者不能混用。 */
        putU16le(out, static_cast<uint16_t>(n));
        putU16le(out, static_cast<uint16_t>(~static_cast<uint16_t>(n)));
        out.insert(out.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos),
                   raw.begin() + static_cast<std::ptrdiff_t>(pos + n));
        pos += n;
        if (final) {
            break;
        }
    }
    putU32(out, Adler32(raw));
    return out;
}

/// 追加一个 PNG chunk（长度 + 类型 + 数据 + CRC32）。
void AppendChunk(std::vector<uint8_t>* out, const char* type, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> crcInput;
    for (size_t k = 0; k < 4u; ++k) {
        crcInput.push_back(static_cast<uint8_t>(type[k]));
    }
    crcInput.insert(crcInput.end(), data.begin(), data.end());
    putU32(*out, static_cast<uint32_t>(data.size()));
    out->insert(out->end(), crcInput.begin(), crcInput.end());
    /* ⚠ **CRC 必须用 push_back 追加**（不能按位置写）：零长度 chunk（IEND）
     *   的数据区为空 ⇒ 按位置写会越过缓冲末尾。 */
    const uint32_t crc = Crc32(crcInput.data(), crcInput.size());
    putU32(*out, crc);
}

/// 读大端 u32（PNG chunk 长度用）。
uint32_t ReadU32be(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

/// 重算某个 chunk 的 CRC32（type + data）并写回。
///
/// @param[in,out] png    PNG 字节。
/// @param[in]     typeAt chunk 类型字段的起点。
/// @param[in]     dataLen chunk 数据长度。
void FixChunkCrc(std::vector<uint8_t>* png, size_t typeAt, size_t dataLen) {
    const size_t crcAt = typeAt + 4u + dataLen;
    if (crcAt + 4u > png->size()) {
        return;
    }
    const uint32_t crc = Crc32(png->data() + typeAt, 4u + dataLen);
    putU32At(*png, crcAt, crc);
}

/// 构造 PNG 的原始扫描线数据（每行 1 字节滤波类型 + 像素字节）。
std::vector<uint8_t> MakeRawScanlines(uint32_t width, uint32_t height, uint32_t bytesPerPixel,
                                      uint8_t filterType) {
    std::vector<uint8_t> raw;
    const size_t rowBytes = static_cast<size_t>(width) * static_cast<size_t>(bytesPerPixel);
    for (uint32_t y = 0; y < height; ++y) {
        raw.push_back(filterType);
        for (size_t i = 0; i < rowBytes; ++i) {
            raw.push_back(static_cast<uint8_t>((y * 31u + i * 7u) & 0xFFu));
        }
    }
    return raw;
}

/// 拼一份 PNG（签名 + IHDR + IDAT [+ IEND]）。
std::vector<uint8_t> MakePng(uint32_t width, uint32_t height, uint8_t colorType, uint8_t bitDepth,
                             const std::vector<uint8_t>& raw, uint8_t interlace, bool withIend) {
    std::vector<uint8_t> out(kPngSignature, kPngSignature + 8u);
    std::vector<uint8_t> ihdr;
    putU32(ihdr, width);
    putU32(ihdr, height);
    putU8(ihdr, bitDepth);
    putU8(ihdr, colorType);
    putU8(ihdr, 0u);  /* compression */
    putU8(ihdr, 0u);  /* filter method */
    putU8(ihdr, interlace);
    AppendChunk(&out, "IHDR", ihdr);
    AppendChunk(&out, "IDAT", ZlibStored(raw));
    if (withIend) {
        AppendChunk(&out, "IEND", std::vector<uint8_t>());
    }
    return out;
}

}  // namespace

// ── hex 种子编解码 ──────────────────────────────────────────────────────────

bool DecodeHexText(const uint8_t* fileBytes, size_t fileSize, std::vector<uint8_t>* out) {
    if (out == nullptr) {
        return false;
    }
    out->clear();
    if (fileBytes == nullptr) {
        return false;
    }
    int32_t high = -1;
    bool inComment = false;
    for (size_t i = 0u; i < fileSize; ++i) {
        const uint8_t c = fileBytes[i];
        if (inComment) {
            if (c == static_cast<uint8_t>('\n')) {
                inComment = false;
            }
            continue;
        }
        if (c == static_cast<uint8_t>('#')) {
            inComment = true;
            continue;
        }
        if (c == static_cast<uint8_t>(' ') || c == static_cast<uint8_t>('\n') ||
            c == static_cast<uint8_t>('\r') || c == static_cast<uint8_t>('\t')) {
            continue;
        }
        int32_t digit = -1;
        if (c >= static_cast<uint8_t>('0') && c <= static_cast<uint8_t>('9')) {
            digit = static_cast<int32_t>(c - static_cast<uint8_t>('0'));
        } else if (c >= static_cast<uint8_t>('a') && c <= static_cast<uint8_t>('f')) {
            digit = static_cast<int32_t>(c - static_cast<uint8_t>('a')) + 10;
        } else if (c >= static_cast<uint8_t>('A') && c <= static_cast<uint8_t>('F')) {
            digit = static_cast<int32_t>(c - static_cast<uint8_t>('A')) + 10;
        } else {
            return false;  /* 非十六进制字符 ⇒ 种子不可用 */
        }
        if (high < 0) {
            high = digit;
        } else {
            out->push_back(static_cast<uint8_t>((high << 4) | digit));
            high = -1;
        }
    }
    return high < 0;  /* 十六进制数字必须成对 */
}

std::string EncodeHexText(const std::vector<uint8_t>& bytes) {
    std::string out;
    char cell[3];
    for (size_t i = 0; i < bytes.size(); ++i) {
        (void)std::snprintf(cell, sizeof(cell), "%02x", static_cast<unsigned>(bytes[i]));
        out.append(cell, 2u);
        if (((i + 1u) % 16u) == 0u) {
            out.push_back('\n');
        } else {
            out.push_back(' ');
        }
    }
    if (!bytes.empty() && ((bytes.size() % 16u) != 0u)) {
        out.push_back('\n');
    }
    return out;
}

// ── 字体对抗语料 ────────────────────────────────────────────────────────────

std::vector<Sample> FontSamples() {
    std::vector<Sample> out;

    /* ① 合法最小 TTF（2 字形：0 号空、1 号三角形；cmap 把 'A' 映到 gid 1）。 */
    {
        Sample s;
        s.name = "font_minimal_ok";
        s.expect = Expect::kAccept;  /* 唯一合法的字体样本（其余默认 kReject） */
        s.bytes = AssembleFont(MakeValidFontParts(), 0x00010000u);
        out.push_back(s);
    }

    /* ② 截断表目录（只留 sfnt 头 + 半个表目录）。 */
    {
        Sample s;
        s.name = "font_truncated_dir";
        const std::vector<uint8_t> full = AssembleFont(MakeValidFontParts(), 0x00010000u);
        s.bytes.assign(full.begin(), full.begin() + 20);
        out.push_back(s);
    }

    /* ③ 表区间越界（把 'glyf' 的 offset 改到文件尾之外 ⇒ TABLE_RANGE）。 */
    {
        Sample s;
        s.name = "font_table_range_overflow";
        s.bytes = AssembleFont(MakeValidFontParts(), 0x00010000u);
        const size_t glyfRec = TableRecordAt(6u);  /* 表序：[head hhea maxp cmap hmtx loca glyf] */
        putU32At(s.bytes, glyfRec + 8u, static_cast<uint32_t>(s.bytes.size() + 4096u));
        out.push_back(s);
    }

    /* ④ 非法 cmap 子表（segCountX2 为奇数 ⇒ 子表被跳过 ⇒ 无有效子表）。 */
    {
        Sample s;
        s.name = "font_cmap_invalid_subtable";
        FontParts parts = MakeValidFontParts();
        parts.cmap = MakeCmapBrokenSegCount();
        s.bytes = AssembleFont(parts, 0x00010000u);
        out.push_back(s);
    }

    /* ⑤ cmap 唯一子表格式未知（format 5 ⇒ 合法子表数 = 0）。 */
    {
        Sample s;
        s.name = "font_cmap_unknown_format";
        FontParts parts = MakeValidFontParts();
        parts.cmap = MakeCmapUnknownFormat();
        s.bytes = AssembleFont(parts, 0x00010000u);
        out.push_back(s);
    }

    /* ⑥ loca 与 numGlyphs 不一致（loca 只有 1 项 ⇒ 容不下 numGlyphs+1 项）。 */
    {
        Sample s;
        s.name = "font_loca_short";
        FontParts parts = MakeValidFontParts();
        parts.loca = MakeLocaShort({0u});
        s.bytes = AssembleFont(parts, 0x00010000u);
        out.push_back(s);
    }

    /* ⑦ 复合字形自引用（字形 0 引用自己 ⇒ 展开深度必然超限）。 */
    {
        Sample s;
        s.name = "font_composite_selfref";
        FontParts parts;
        parts.head = MakeHead(1000u, 0, 0x5F0F3CF5u);
        parts.hhea = MakeHhea(800, -200, 0, 1u);
        parts.maxp = MakeMaxp(1u);
        parts.cmap = MakeCmapFormat4(0x41u, 0x41u, 0u);
        parts.hmtx = MakeHmtx(1u, 1u, 500u);
        parts.glyf = PadEven(MakeCompositeGlyph(0u, false));
        parts.loca = MakeLocaShort({0u, static_cast<uint32_t>(parts.glyf.size())});
        s.bytes = AssembleFont(parts, 0x00010000u);
        out.push_back(s);
    }

    /* ⑧ 复合字形深度超限（9 层链 0→1→…→8→0 ⇒ 展开到第 9 层必被闸门拦下）。 */
    {
        Sample s;
        s.name = "font_composite_depth_overflow";
        const uint16_t depth = 9u;
        FontParts parts;
        parts.head = MakeHead(1000u, 0, 0x5F0F3CF5u);
        parts.hhea = MakeHhea(800, -200, 0, depth);
        parts.maxp = MakeMaxp(depth);
        parts.cmap = MakeCmapFormat4(0x41u, 0x41u, 1u);
        parts.hmtx = MakeHmtx(depth, depth, 500u);
        std::vector<uint32_t> offsets;
        offsets.push_back(0u);
        for (uint16_t i = 0; i < depth; ++i) {
            const uint16_t child = static_cast<uint16_t>((i + 1u) % depth);
            const std::vector<uint8_t> g = PadEven(MakeCompositeGlyph(child, false));
            parts.glyf.insert(parts.glyf.end(), g.begin(), g.end());
            offsets.push_back(static_cast<uint32_t>(parts.glyf.size()));
        }
        parts.loca = MakeLocaShort(offsets);
        s.bytes = AssembleFont(parts, 0x00010000u);
        out.push_back(s);
    }

    /* ⑨ 轮廓点数超限（复合字形挂两个 32769 点的子字形 ⇒ 累计 65538 > 65536）。 */
    {
        Sample s;
        s.name = "font_points_over_limit";
        const uint32_t childPoints = 32769u;
        FontParts parts;
        parts.head = MakeHead(1000u, 0, 0x5F0F3CF5u);
        parts.hhea = MakeHhea(800, -200, 0, 3u);
        parts.maxp = MakeMaxp(3u);
        parts.cmap = MakeCmapFormat4(0x41u, 0x41u, 1u);
        parts.hmtx = MakeHmtx(3u, 3u, 500u);
        /* 字形 0：复合（两个分量，分别引用字形 1、2）。 */
        std::vector<uint8_t> composite = MakeCompositeGlyph(1u, true);
        const std::vector<uint8_t> compositeTail = MakeCompositeGlyph(2u, false);
        composite.insert(composite.end(), compositeTail.begin() + 10u, compositeTail.end());
        parts.glyf = PadEven(composite);
        std::vector<uint32_t> offsets;
        offsets.push_back(0u);
        offsets.push_back(static_cast<uint32_t>(parts.glyf.size()));
        for (uint32_t i = 0; i < 2u; ++i) {
            const std::vector<uint8_t> child = PadEven(MakeSimpleGlyphManyPoints(childPoints));
            parts.glyf.insert(parts.glyf.end(), child.begin(), child.end());
            offsets.push_back(static_cast<uint32_t>(parts.glyf.size()));
        }
        parts.loca = MakeLocaShort(offsets);
        s.bytes = AssembleFont(parts, 0x00010000u);
        out.push_back(s);
    }

    /* ⑩ sfnt 版本号非法（0xDEADBEEF）。 */
    {
        Sample s;
        s.name = "font_bad_version";
        s.bytes = AssembleFont(MakeValidFontParts(), 0xDEADBEEFu);
        out.push_back(s);
    }

    /* ⑪ 必需表缺失（删掉 'cmap'）。 */
    {
        Sample s;
        s.name = "font_missing_cmap";
        FontParts parts = MakeValidFontParts();
        parts.withCmap = false;
        s.bytes = AssembleFont(parts, 0x00010000u);
        out.push_back(s);
    }

    /* ⑫ head 魔数非法（0x5F0F3CF5 被改掉）。 */
    {
        Sample s;
        s.name = "font_bad_head_magic";
        FontParts parts = MakeValidFontParts();
        parts.head = MakeHead(1000u, 0, 0x12345678u);
        s.bytes = AssembleFont(parts, 0x00010000u);
        out.push_back(s);
    }

    /* ⑬ unitsPerEm 超限（0 ⇒ 非法；这里用 65535 ⇒ 超过 16384 的上限）。 */
    {
        Sample s;
        s.name = "font_units_per_em_over_limit";
        FontParts parts = MakeValidFontParts();
        parts.head = MakeHead(65535u, 0, 0x5F0F3CF5u);
        s.bytes = AssembleFont(parts, 0x00010000u);
        out.push_back(s);
    }

    return out;
}

// ── PNG 对抗语料 ────────────────────────────────────────────────────────────

std::vector<Sample> PngSamples() {
    std::vector<Sample> out;

    /* ① 合法最小 PNG（2×2 RGBA8，滤波类型 0）。 */
    {
        Sample s;
        s.name = "png_minimal_ok";
        s.expect = Expect::kAccept;  /* 唯一合法的 PNG 样本（其余默认 kReject） */
        const std::vector<uint8_t> raw = MakeRawScanlines(2u, 2u, 4u, 0u);
        s.bytes = MakePng(2u, 2u, 6u, 8u, raw, 0u, true);
        out.push_back(s);
    }

    /* ② 声明尺寸爆炸（1e9 × 1e9 ⇒ 4 EiB ⇒ 必须在分配之前被拒）。 */
    {
        Sample s;
        s.name = "png_size_bomb_1e9";
        const std::vector<uint8_t> raw = MakeRawScanlines(1u, 1u, 4u, 0u);
        s.bytes = MakePng(1000000000u, 1000000000u, 6u, 8u, raw, 0u, true);
        out.push_back(s);
    }

    /* ③ 单边超长（1e9 × 1 ⇒ 像素总数不大，但单边超限）。 */
    {
        Sample s;
        s.name = "png_width_bomb_1e9";
        const std::vector<uint8_t> raw = MakeRawScanlines(1u, 1u, 4u, 0u);
        s.bytes = MakePng(1000000000u, 1u, 6u, 8u, raw, 0u, true);
        out.push_back(s);
    }

    /* ④ CRC 错（IHDR 的 CRC 被改掉）。 */
    {
        Sample s;
        s.name = "png_crc_mismatch";
        const std::vector<uint8_t> raw = MakeRawScanlines(2u, 2u, 4u, 0u);
        s.bytes = MakePng(2u, 2u, 6u, 8u, raw, 0u, true);
        const size_t ihdrCrcAt = 8u + 8u + 13u;  /* 签名 + 长度 + 类型 + 13 字节 IHDR */
        if (s.bytes.size() > ihdrCrcAt + 3u) {
            s.bytes[ihdrCrcAt] = static_cast<uint8_t>(s.bytes[ihdrCrcAt] ^ 0xFFu);
        }
        out.push_back(s);
    }

    /* ⑤ 行滤波索引越界（滤波类型 9 ⇒ 非法）。 */
    {
        Sample s;
        s.name = "png_bad_filter_index";
        const std::vector<uint8_t> raw = MakeRawScanlines(2u, 2u, 4u, 9u);
        s.bytes = MakePng(2u, 2u, 6u, 8u, raw, 0u, true);
        out.push_back(s);
    }

    /* ⑥ 隔行参数非法（interlace = 2）。 */
    {
        Sample s;
        s.name = "png_bad_interlace";
        const std::vector<uint8_t> raw = MakeRawScanlines(2u, 2u, 4u, 0u);
        s.bytes = MakePng(2u, 2u, 6u, 8u, raw, 2u, true);
        out.push_back(s);
    }

    /* ⑦ 缺 IEND（截断在 IDAT 之后）。 */
    {
        Sample s;
        s.name = "png_missing_iend";
        const std::vector<uint8_t> raw = MakeRawScanlines(2u, 2u, 4u, 0u);
        s.bytes = MakePng(2u, 2u, 6u, 8u, raw, 0u, false);
        out.push_back(s);
    }

    /* ⑧ 签名非法。 */
    {
        Sample s;
        s.name = "png_bad_signature";
        const std::vector<uint8_t> raw = MakeRawScanlines(2u, 2u, 4u, 0u);
        s.bytes = MakePng(2u, 2u, 6u, 8u, raw, 0u, true);
        s.bytes[1] = 0x51u;  /* 'P' → 'Q' */
        out.push_back(s);
    }

    /* ⑨ IDAT 中途截断。 */
    {
        Sample s;
        s.name = "png_truncated_idat";
        const std::vector<uint8_t> raw = MakeRawScanlines(2u, 2u, 4u, 0u);
        s.bytes = MakePng(2u, 2u, 6u, 8u, raw, 0u, true);
        if (s.bytes.size() > 20u) {
            s.bytes.resize(s.bytes.size() - 10u);
        }
        out.push_back(s);
    }

    /* ⑩ 只有签名（连 IHDR 都没有）。 */
    {
        Sample s;
        s.name = "png_truncated_header";
        s.bytes.assign(kPngSignature, kPngSignature + 8u);
        out.push_back(s);
    }

    /* ⑪ zlib 流损坏（IDAT 的块头被改成非法 BTYPE = 3，**并重算 CRC**）。
     *     ⚠ 必须重算 CRC ⇒ 否则解码器会**先**在 CRC 检查处停下
     *       ⇒ 压缩流损坏这条路径根本没被走到。 */
    {
        Sample s;
        s.name = "png_bad_zlib_stream";
        const std::vector<uint8_t> raw = MakeRawScanlines(2u, 2u, 4u, 0u);
        s.bytes = MakePng(2u, 2u, 6u, 8u, raw, 0u, true);
        const size_t idatLenAt = 8u + 25u;         /* IHDR chunk 之后 = IDAT 长度字段 */
        const size_t idatTypeAt = idatLenAt + 4u;  /* IDAT 类型字段 */
        const size_t idatDataAt = idatTypeAt + 4u; /* IDAT 数据起点 */
        const size_t idatDataLen = static_cast<size_t>(ReadU32be(s.bytes.data() + idatLenAt));
        if (idatDataLen >= 3u && s.bytes.size() > idatDataAt + 2u) {
            s.bytes[idatDataAt + 2u] = 0x07u;  /* 第三个字节是 deflate 块头 ⇒ BTYPE = 3 */
            FixChunkCrc(&s.bytes, idatTypeAt, idatDataLen);
        }
        out.push_back(s);
    }

    /* ⑫ 调色板索引越界（colorType 3，PLTE 只有 2 项，像素索引却是 200）。 */
    {
        Sample s;
        s.name = "png_palette_index_oob";
        std::vector<uint8_t> palette;
        putU8(palette, 0x10u);
        putU8(palette, 0x20u);
        putU8(palette, 0x30u);
        putU8(palette, 0x40u);
        putU8(palette, 0x50u);
        putU8(palette, 0x60u);
        std::vector<uint8_t> png(kPngSignature, kPngSignature + 8u);
        std::vector<uint8_t> ihdr;
        putU32(ihdr, 2u);
        putU32(ihdr, 2u);
        putU8(ihdr, 8u);  /* bit depth */
        putU8(ihdr, 3u);  /* color type = palette */
        putU8(ihdr, 0u);
        putU8(ihdr, 0u);
        putU8(ihdr, 0u);
        AppendChunk(&png, "IHDR", ihdr);
        AppendChunk(&png, "PLTE", palette);
        std::vector<uint8_t> raw;
        raw.push_back(0u);
        raw.push_back(200u);
        raw.push_back(201u);
        raw.push_back(0u);
        raw.push_back(200u);
        raw.push_back(0u);
        AppendChunk(&png, "IDAT", ZlibStored(raw));
        AppendChunk(&png, "IEND", std::vector<uint8_t>());
        s.bytes = png;
        out.push_back(s);
    }

    return out;
}

// ── 资源包（XGUIBUNDLE1 文本格式）对抗语料 ──────────────────────────────────

/// 资源包里的一条条目（**声明值与实际写入的字节可以不同** ⇒ 制造"截断/越限"）。
struct BundleEntry {
    std::string path;            ///< 资源路径（不得含换行）
    uint32_t kind = 0u;          ///< 种类（`XgResourceKind` 值）
    uint64_t declaredBytes = 0u; ///< **声明**的字节数（可与实际写入的不同）
    std::string payload;         ///< 实际写入的字节（**可以多于** declaredBytes）
};

/// 拼一个资源包文本（`XGUIBUNDLE1` 格式）。
///
/// @param[in] magic           魔数行（不含换行）。
/// @param[in] countLine       条目数行（不含换行；刻意允许非十进制）。
/// @param[in] entries         条目列表。
/// @param[in] trailingNewline 末条载荷后是否补换行（false ⇒ 制造"缺换行"）。
/// @return 包字节。
/// @note 载荷**不得含换行**（解析器要求载荷后紧跟一个 `\n`）⇒ 需要"缺换行"
///       的样本时，把多余字节塞进 `payload` 并让 `trailingNewline=false`。
std::vector<uint8_t> MakeBundle(const char* magic, const std::string& countLine,
                                 const std::vector<BundleEntry>& entries,
                                 bool trailingNewline = true) {
    std::string text;
    text += magic;
    text += "\n";
    text += countLine;
    text += "\n";
    for (size_t i = 0; i < entries.size(); ++i) {
        const BundleEntry& e = entries[i];
        text += e.path;
        text += "\n";
        text += std::to_string(e.kind);
        text += "\n";
        text += std::to_string(e.declaredBytes);
        text += "\n";
        text += e.payload;
        if (trailingNewline || (i + 1u) < entries.size()) {
            text += "\n";
        }
    }
    return std::vector<uint8_t>(text.begin(), text.end());
}

std::vector<Sample> BundleSamples() {
    std::vector<Sample> out;

    /* ① 合法：单条目。 */
    {
        Sample s;
        s.name = "bundle_minimal_ok";
        s.expect = Expect::kAccept;
        std::vector<BundleEntry> entries;
        BundleEntry e;
        e.path = "app.txt";
        e.kind = 6u;  /* XG_RESOURCE_TEXT */
        e.declaredBytes = 5u;
        e.payload = "hello";
        entries.push_back(e);
        s.bytes = MakeBundle("XGUIBUNDLE1", "1", entries);
        out.push_back(s);
    }

    /* ② 合法：多条目（不同种类）。 */
    {
        Sample s;
        s.name = "bundle_multi_ok";
        s.expect = Expect::kAccept;
        std::vector<BundleEntry> entries;
        BundleEntry a;
        a.path = "icons/logo.png";
        a.kind = 1u;  /* XG_RESOURCE_KIND_IMAGE */
        a.declaredBytes = 3u;
        a.payload = "PNG";
        entries.push_back(a);
        BundleEntry b;
        b.path = "theme/theme.qss";
        b.kind = 3u;  /* XG_RESOURCE_STYLE */
        b.declaredBytes = 4u;
        b.payload = "QSS!";
        entries.push_back(b);
        BundleEntry c;
        c.path = "locale/zh.txt";
        c.kind = 6u;
        c.declaredBytes = 2u;
        c.payload = "zh";
        entries.push_back(c);
        s.bytes = MakeBundle("XGUIBUNDLE1", "3", entries);
        out.push_back(s);
    }

    /* ③ 合法：空包（0 条目）——条目数为 0 不是错误。 */
    {
        Sample s;
        s.name = "bundle_empty_ok";
        s.expect = Expect::kAccept;
        s.bytes = MakeBundle("XGUIBUNDLE1", "0", std::vector<BundleEntry>());
        out.push_back(s);
    }

    /* ④ 合法：零字节载荷的条目（`bytes=0` 不是错误）。 */
    {
        Sample s;
        s.name = "bundle_zero_payload_ok";
        s.expect = Expect::kAccept;
        std::vector<BundleEntry> entries;
        BundleEntry e;
        e.path = "empty.bin";
        e.kind = 7u;  /* XG_RESOURCE_RAW */
        e.declaredBytes = 0u;
        e.payload = "";
        entries.push_back(e);
        s.bytes = MakeBundle("XGUIBUNDLE1", "1", entries);
        out.push_back(s);
    }

    /* ⑤ 魔数不符（版本号写错）。 */
    {
        Sample s;
        s.name = "bundle_bad_magic";
        s.bytes = MakeBundle("XGUIBUNDLE2", "0", std::vector<BundleEntry>());
        out.push_back(s);
    }

    /* ⑥ 末行没有换行（魔数行本身不完整）。
     * ⚠ **"空文件"这条不进语料**：0 字节的种子**没有任何字节可变异**
     *   ⇒ 驱动层会报 `MUTATION_NOT_APPLIED`（变异必须自证生效 ⇒ 这是**正确**
     *   的行为，不是缺陷）⇒ 该路径改由靶子的 `selfCheck` **现造空文件**覆盖
     *   （见 `FuzzBundle.cpp` 的 ⑦）。 */
    {
        Sample s;
        s.name = "bundle_magic_no_newline";
        const char* text = "XGUIBUNDLE1";
        s.bytes.assign(text, text + std::strlen(text));
        out.push_back(s);
    }

    /* ⑧ 条目数不是十进制。 */
    {
        Sample s;
        s.name = "bundle_bad_count";
        s.bytes = MakeBundle("XGUIBUNDLE1", "abc", std::vector<BundleEntry>());
        out.push_back(s);
    }

    /* ⑨ 条目数带负号（十进制解析器不接受符号）。 */
    {
        Sample s;
        s.name = "bundle_count_with_sign";
        s.bytes = MakeBundle("XGUIBUNDLE1", "-1", std::vector<BundleEntry>());
        out.push_back(s);
    }

    /* ⑩ 条目数溢出 uint64（20 位数字 ⇒ 解析器判"不是合法十进制"）。 */
    {
        Sample s;
        s.name = "bundle_count_decimal_overflow";
        s.bytes = MakeBundle("XGUIBUNDLE1", "99999999999999999999",
                             std::vector<BundleEntry>());
        out.push_back(s);
    }

    /* ⑪ 条目数越限（4097 > 4096）⇒ 必须是**限额码**，不是"内容损坏"。 */
    {
        Sample s;
        s.name = "bundle_count_over_limit";
        s.bytes = MakeBundle("XGUIBUNDLE1", "4097", std::vector<BundleEntry>());
        out.push_back(s);
    }

    /* ⑫ 条目数**恰好等于**上限（4096）⇒ 越限检查**不触发** ⇒ 落进
     *     "内容损坏"（没有条目数据）⇒ 与 ⑪ 构成**边界对**。 */
    {
        Sample s;
        s.name = "bundle_count_at_limit";
        s.bytes = MakeBundle("XGUIBUNDLE1", "4096", std::vector<BundleEntry>());
        out.push_back(s);
    }

    /* ⑬ 种类越界（8 > XG_RESOURCE_RAW=7）。 */
    {
        Sample s;
        s.name = "bundle_kind_out_of_range";
        std::vector<BundleEntry> entries;
        BundleEntry e;
        e.path = "a.txt";
        e.kind = 8u;
        e.declaredBytes = 1u;
        e.payload = "x";
        entries.push_back(e);
        s.bytes = MakeBundle("XGUIBUNDLE1", "1", entries);
        out.push_back(s);
    }

    /* ⑭ 单条目字节数越限（1 MiB + 1）⇒ 必须是**限额码**
     *     （且样本**不带载荷** ⇒ 证明限额在"读载荷之前"判）。 */
    {
        Sample s;
        s.name = "bundle_entry_bytes_over_limit";
        std::vector<BundleEntry> entries;
        BundleEntry e;
        e.path = "big.bin";
        e.kind = 7u;
        e.declaredBytes = 1024u * 1024u + 1u;
        e.payload = "";
        entries.push_back(e);
        s.bytes = MakeBundle("XGUIBUNDLE1", "1", entries);
        out.push_back(s);
    }

    /* ⑮ 单条目字节数**恰好等于**上限（1 MiB）⇒ 越限检查**不触发**
     *     ⇒ 落进"载荷缺失"⇒ 与 ⑭ 构成**边界对**。 */
    {
        Sample s;
        s.name = "bundle_entry_bytes_at_limit";
        std::vector<BundleEntry> entries;
        BundleEntry e;
        e.path = "big.bin";
        e.kind = 7u;
        e.declaredBytes = 1024u * 1024u;
        e.payload = "";
        entries.push_back(e);
        s.bytes = MakeBundle("XGUIBUNDLE1", "1", entries);
        out.push_back(s);
    }

    /* ⑯ 载荷被截断（声明 100 字节、只给 3 字节）。 */
    {
        Sample s;
        s.name = "bundle_truncated_payload";
        std::vector<BundleEntry> entries;
        BundleEntry e;
        e.path = "a.bin";
        e.kind = 7u;
        e.declaredBytes = 100u;
        e.payload = "hel";
        entries.push_back(e);
        s.bytes = MakeBundle("XGUIBUNDLE1", "1", entries);
        out.push_back(s);
    }

    /* ⑰ 路径为空。 */
    {
        Sample s;
        s.name = "bundle_path_empty";
        std::vector<BundleEntry> entries;
        BundleEntry e;
        e.path = "";
        e.kind = 7u;
        e.declaredBytes = 1u;
        e.payload = "x";
        entries.push_back(e);
        s.bytes = MakeBundle("XGUIBUNDLE1", "1", entries);
        out.push_back(s);
    }

    /* ⑱ 路径超长（1025 字节 > 1024）。 */
    {
        Sample s;
        s.name = "bundle_path_too_long";
        std::vector<BundleEntry> entries;
        BundleEntry e;
        e.path = std::string(1025u, 'a');
        e.kind = 7u;
        e.declaredBytes = 1u;
        e.payload = "x";
        entries.push_back(e);
        s.bytes = MakeBundle("XGUIBUNDLE1", "1", entries);
        out.push_back(s);
    }

    /* ⑲ 载荷后缺换行（末字节不是 `\n`）。 */
    {
        Sample s;
        s.name = "bundle_payload_no_newline";
        std::vector<BundleEntry> entries;
        BundleEntry e;
        e.path = "a.bin";
        e.kind = 7u;
        e.declaredBytes = 5u;
        e.payload = "helloX";  /* 载荷 5 字节 + 一个非换行的多余字节 */
        entries.push_back(e);
        s.bytes = MakeBundle("XGUIBUNDLE1", "1", entries, false);
        out.push_back(s);
    }

    return out;
}

}  // namespace corpus
}  // namespace fuzz
