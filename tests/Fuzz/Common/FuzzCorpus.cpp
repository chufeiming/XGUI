/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzCorpus.cpp
 *  模块:   tests（模糊测试） / common（对抗语料现造器）
 *  职责:   逐字节拼装 TrueType / PNG / 资源包 / 样式 / 图像 / 文本 / 布局 /
 *          事件 对抗语料，并实现 hex 种子编解码与期望判定口径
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
 *      **回归语料**（合法输入必须被接受 **且** 畸形输入必须被拒 ⇒ 两向）；
 *      **五个老靶子（样式 / 图像 / 文本 / 布局 / 事件）的语料同样带
 *      `expectCodes`（具体期望码）** ⇒ 判定不是"非 0 就算过"。
 *------------------------------------------------------------------------------
 *  依赖:   Common/FuzzCorpus.h
 *  导出:   fuzz::corpus::{DecodeHexText, EncodeHexText, FontSamples, PngSamples,
 *                          BundleSamples, StyleSamples, ImageSamples, TextSamples,
 *                          LayoutSamples, EventSamples, CjkProbeFont, MatchExpect,
 *                          CheckCorpusOnDisk}
 *  不变量: 同一输入恒得同一组字节；各 `*Samples()` 每次调用返回**完全相同**的
 *          字节序列
 *  线程:   reentrant（纯函数）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（TrueType / PNG 对抗语料现造器）
 *      2026-10-23  rev2  加**资源包**（`XGUIBUNDLE1`）对抗语料 + `Expect`
 *                      期望判定 ⇒ 语料同时充当**回归语料**。
 *      2026-10-24  rev3  加**五个老靶子**的对抗语料 ＋ `expectCodes` 口径
 *                      ＋ `CjkProbeFont()`（复现"有字体"环境）。
 *      2026-10-24  rev4  **修 Release 构型编译失败**（真缺陷）：`MakeRawScanlines`
 *                      的 `push_back` 循环在 GCC 15 `-O3` 下触发
 *                      `-Wstringop-overflow` **误报**（容器增长路径被误判成
 *                      "写入 0 字节区域"）⇒ 全局 `-Werror` ⇒ 构建失败。
 *                      **修法＝改写法**（一次性 `resize` 后按索引写入），
 *                      **不是**加 `-Wno-` 或动全局 `-Werror` 策略。
 *============================================================================*/
#include "Common/FuzzCorpus.h"

#include <cstdio>
#include <cstring>

/// 语料根目录（构建期注入；缺省为当前目录 ⇒ 仅影响"落盘一致性"核对）。
#ifndef XGUI_FUZZ_SEED_ROOT
#define XGUI_FUZZ_SEED_ROOT "."
#endif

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
///
/// @note ⚠ **一次性 `resize` 后按索引写入**（不是 `push_back` 循环）：
///       GCC 15 在 `-O3`（Release 构型）下对 `push_back` 的容器增长路径给出
///       `-Wstringop-overflow` **误报**（"writing 1 byte into a region of size 0"
///       ——它把 `emplace_back` 的重分配路径误当成"写入 0 字节区域"）
///       ⇒ 本仓全局 `-Werror` ⇒ **Release 构型编译失败**（真缺陷：Release
///       产不出 `xgui_bench` ⇒ 性能基线门禁恒 SKIPPED(77)）。
///       **修法＝改写法**（改容器用法 ⇒ 告警不再触发 ⇒ 告警**没有被整体关掉**，
///       真的越界仍会报红）；**不是**加 `-Wno-stringop-overflow`，也**不是**动
///       全局 `-Werror` 策略。产出的字节与改写前**逐字节相同**（同一份语料）。
std::vector<uint8_t> MakeRawScanlines(uint32_t width, uint32_t height, uint32_t bytesPerPixel,
                                      uint8_t filterType) {
    const size_t rowBytes = static_cast<size_t>(width) * static_cast<size_t>(bytesPerPixel);
    const size_t rowStride = rowBytes + 1u;  /* 滤波类型字节 + 像素字节 */
    std::vector<uint8_t> raw(static_cast<size_t>(height) * rowStride, 0u);
    for (size_t y = 0u; y < static_cast<size_t>(height); ++y) {
        const size_t rowStart = y * rowStride;
        raw[rowStart] = filterType;
        for (size_t i = 0u; i < rowBytes; ++i) {
            raw[rowStart + 1u + i] =
                static_cast<uint8_t>((static_cast<uint32_t>(y) * 31u +
                                      static_cast<uint32_t>(i) * 7u) & 0xFFu);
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

std::string StatusName(XgStatus st) {
    switch (st) {
        case XG_OK: return "XG_OK";
        case XG_BAD_PARAM: return "XG_BAD_PARAM";
        case XG_OOM: return "XG_OOM";
        case XG_STALE_HANDLE: return "XG_STALE_HANDLE";
        case XG_WRONG_PARTITION: return "XG_WRONG_PARTITION";
        case XG_NOT_IMPLEMENTED: return "XG_NOT_IMPLEMENTED";
        case XG_OVERFLOW: return "XG_OVERFLOW";
        case XG_IN_USE: return "XG_IN_USE";
        case XG_UNSUPPORTED: return "XG_UNSUPPORTED";
        case XG_QUEUE_FULL: return "XG_QUEUE_FULL";
        case XG_NOT_FOUND: return "XG_NOT_FOUND";
        case XG_RANGE: return "XG_RANGE";
        case XG_DRAW_IMAGE_DECODE: return "XG_DRAW_IMAGE_DECODE";
        case XG_DRAW_IMAGE_LIMIT: return "XG_DRAW_IMAGE_LIMIT";
        case XG_TEXT_NO_FONT: return "XG_TEXT_NO_FONT";
        case XG_TEXT_ENCODING: return "XG_TEXT_ENCODING";
        case XG_TEXT_TOO_LONG: return "XG_TEXT_TOO_LONG";
        case XG_TEXT_LAYOUT_LIMIT: return "XG_TEXT_LAYOUT_LIMIT";
        case XG_TEXT_GLYPH_MISSING: return "XG_TEXT_GLYPH_MISSING";
        case XG_INPUT_QUEUE_OVERFLOW: return "XG_INPUT_QUEUE_OVERFLOW";
        case XG_INPUT_PHASE_INVALID: return "XG_INPUT_PHASE_INVALID";
        case XG_INPUT_EVENT_REJECTED: return "XG_INPUT_EVENT_REJECTED";
        case XG_LAYOUT_CYCLE: return "XG_LAYOUT_CYCLE";
        case XG_LAYOUT_INFEASIBLE: return "XG_LAYOUT_INFEASIBLE";
        case XG_LAYOUT_DEPTH_LIMIT: return "XG_LAYOUT_DEPTH_LIMIT";
        case XG_WIDGET_STYLE_INVALID: return "XG_WIDGET_STYLE_INVALID";
        case XG_APP_IO_OPEN_FAILED: return "XG_APP_IO_OPEN_FAILED";
        default: break;
    }
    return "XG_" + std::to_string(static_cast<int32_t>(st));
}

std::string JoinCodes(const std::vector<XgStatus>& codes) {
    std::string out;
    for (size_t i = 0u; i < codes.size(); ++i) {
        if (i != 0u) {
            out += "|";
        }
        out += StatusName(codes[i]);
    }
    return out;
}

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

// ── 五个老靶子的对抗语料（2026-10-24）────────────────────────────────────────

/// 把 ASCII 文本变成样本字节。
std::vector<uint8_t> AsciiBytes(const std::string& text) {
    return std::vector<uint8_t>(text.begin(), text.end());
}

/// 造一个 BMP（可故意做坏：改魔数 / 色深 / 压缩方式 / 宽高 / 截断像素区）。
///
/// @param[in] width          宽（像素）。
/// @param[in] height         高（像素；用 u32 传负数 ⇒ 写成补码）。
/// @param[in] bits           位深（24 / 32 / 8 …）。
/// @param[in] compression    压缩方式（0 = 未压缩）。
/// @param[in] magic          文件头魔数（'BM' = 0x4D42）。
/// @param[in] payloadBytes   像素区字节数。
/// @param[in] truncateTail   true ⇒ 像素区尾部被截掉 3 字节。
/// @return BMP 字节。
std::vector<uint8_t> MakeBmp(uint32_t width, uint32_t height, uint16_t bits, uint32_t compression,
                             uint32_t magic, size_t payloadBytes, bool truncateTail) {
    /* BMP 是**小端**；文件头 14 字节 + 信息头 40 字节 + 像素区。 */
    auto putLe16 = [](std::vector<uint8_t>& v, uint16_t x) {
        v.push_back(static_cast<uint8_t>(x & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
    };
    auto putLe32 = [](std::vector<uint8_t>& v, uint32_t x) {
        v.push_back(static_cast<uint8_t>(x & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 16) & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 24) & 0xFFu));
    };
    std::vector<uint8_t> v;
    v.push_back(static_cast<uint8_t>(magic & 0xFFu));
    v.push_back(static_cast<uint8_t>((magic >> 8) & 0xFFu));
    putLe32(v, 54u + static_cast<uint32_t>(payloadBytes));  /* 文件大小 */
    putLe32(v, 0u);                                        /* 保留 */
    putLe32(v, 54u);                                       /* 像素区偏移 */
    putLe32(v, 40u);                                       /* 信息头长度 */
    putLe32(v, width);
    putLe32(v, height);
    putLe16(v, 1u);                                        /* planes */
    putLe16(v, bits);
    putLe32(v, compression);
    putLe32(v, 0u);   /* 图像大小 */
    putLe32(v, 2835u);/* X 每米 */
    putLe32(v, 2835u);/* Y 每米 */
    putLe32(v, 0u);   /* 调色板数量 */
    putLe32(v, 0u);   /* 重要调色板数量 */
    for (size_t i = 0u; i < payloadBytes; ++i) {
        v.push_back(static_cast<uint8_t>(0x40u + (i & 0x3Fu)));
    }
    if (truncateTail && v.size() > 40u) {
        v.resize(v.size() - 3u);
    }
    return v;
}

/// 造一个"深度为 parts 段"的 QSS 选择器（深度限额 64 段的边界对）。
std::string MakeDeepSelectorText(int32_t parts) {
    std::string text;
    for (int32_t i = 0; i < parts; ++i) {
        text += "A ";
    }
    text += "{ color: #123456; }\n";
    return text;
}

/// 造一条布局边（种子格式：`<from> <to> <axis> <fromEdge> <toEdge> <kind>
/// <deltaQ> <strengthQ> <flags>`）。
std::string LayoutEdgeLine(int32_t from, int32_t to, int32_t axis, int32_t fromEdge, int32_t toEdge,
                            int32_t kind, int32_t deltaQ, int32_t strengthQ, int32_t flags) {
    std::string line;
    line += std::to_string(from);
    line += " ";
    line += std::to_string(to);
    line += " ";
    line += std::to_string(axis);
    line += " ";
    line += std::to_string(fromEdge);
    line += " ";
    line += std::to_string(toEdge);
    line += " ";
    line += std::to_string(kind);
    line += " ";
    line += std::to_string(deltaQ);
    line += " ";
    line += std::to_string(strengthQ);
    line += " ";
    line += std::to_string(flags);
    line += "\n";
    return line;
}

/// 造一条事件（种子格式：`<typeIndex> <phase> <xQ> <yQ> <key> <flags>`）。
std::string EventLine(int32_t typeIndex, int32_t phase, int32_t xQ, int32_t yQ, int32_t key,
                      int32_t flags) {
    std::string line;
    line += std::to_string(typeIndex);
    line += " ";
    line += std::to_string(phase);
    line += " ";
    line += std::to_string(xQ);
    line += " ";
    line += std::to_string(yQ);
    line += " ";
    line += std::to_string(key);
    line += " ";
    line += std::to_string(flags);
    line += "\n";
    return line;
}

/// 往样本里塞期望码（**必须非空** ⇒ 判定不是"非 0 就算过"）。
void SetExpected(Sample* s, Expect expect, std::vector<XgStatus> codes) {
    s->expect = expect;
    s->expectCodes = codes;
}

std::vector<Sample> StyleSamples() {
    std::vector<Sample> out;

    /* ① 合法：基础规则集。 */
    {
        Sample s;
        s.name = "style_ok_basic";
        s.bytes = AsciiBytes("A { color: #123456; }\n");
        SetExpected(&s, Expect::kAccept, {XG_OK});
        out.push_back(s);
    }
    /* ② 合法：多条规则。 */
    {
        Sample s;
        s.name = "style_ok_multi";
        s.bytes = AsciiBytes("A { color: #123456; }\nB { color: #654321; }\n");
        SetExpected(&s, Expect::kAccept, {XG_OK});
        out.push_back(s);
    }
    /* ③ 合法：深度**恰好等于**限额 64 段（边界对的合法一侧）。 */
    {
        Sample s;
        s.name = "style_ok_depth64";
        s.bytes = AsciiBytes(MakeDeepSelectorText(64));
        SetExpected(&s, Expect::kAccept, {XG_OK});
        out.push_back(s);
    }
    /* ④ 畸形：未知样式属性。 */
    {
        Sample s;
        s.name = "style_bad_unknown_prop";
        s.bytes = AsciiBytes("A { nosuchprop: 1px; }\n");
        SetExpected(&s, Expect::kReject, {XG_WIDGET_STYLE_INVALID});
        out.push_back(s);
    }
    /* ⑤ 畸形：未知颜色名。 */
    {
        Sample s;
        s.name = "style_bad_unknown_color";
        s.bytes = AsciiBytes("A { color: notacolor; }\n");
        SetExpected(&s, Expect::kReject, {XG_WIDGET_STYLE_INVALID});
        out.push_back(s);
    }
    /* ⑥ 畸形：rgb() 分量越界。 */
    {
        Sample s;
        s.name = "style_bad_rgb_range";
        s.bytes = AsciiBytes("A { color: rgb(300,0,0); }\n");
        SetExpected(&s, Expect::kReject, {XG_WIDGET_STYLE_INVALID});
        out.push_back(s);
    }
    /* ⑦ 畸形：非法枚举取值。 */
    {
        Sample s;
        s.name = "style_bad_enum";
        s.bytes = AsciiBytes("A { text-align: middle; }\n");
        SetExpected(&s, Expect::kReject, {XG_WIDGET_STYLE_INVALID});
        out.push_back(s);
    }
    /* ⑧ 畸形：声明块未闭合。 */
    {
        Sample s;
        s.name = "style_bad_unterminated";
        s.bytes = AsciiBytes("A { color: #123456\n");
        SetExpected(&s, Expect::kReject, {XG_WIDGET_STYLE_INVALID});
        out.push_back(s);
    }
    /* ⑨ 畸形：没有选择器。 */
    {
        Sample s;
        s.name = "style_bad_no_selector";
        s.bytes = AsciiBytes("{ color: #123456; }\n");
        SetExpected(&s, Expect::kReject, {XG_WIDGET_STYLE_INVALID});
        out.push_back(s);
    }
    /* ⑩ 畸形：选择器深度 65 段（**越限** ⇒ 必须是限额码 `XG_RANGE`，
     *     不是语法码 ⇒ 与 ③ 构成边界对）。 */
    {
        Sample s;
        s.name = "style_bad_depth65";
        s.bytes = AsciiBytes(MakeDeepSelectorText(65));
        SetExpected(&s, Expect::kReject, {XG_RANGE});
        out.push_back(s);
    }
    return out;
}

std::vector<Sample> ImageSamples() {
    std::vector<Sample> out;

    /* ① 合法：2×2 24 位真彩色 BMP。 */
    {
        Sample s;
        s.name = "image_ok_2x2_24";
        s.bytes = MakeBmp(2u, 2u, 24u, 0u, 0x4D42u, 16u, false);
        SetExpected(&s, Expect::kAccept, {XG_OK});
        out.push_back(s);
    }
    /* ② 畸形：魔数错（不是 'BM'）。 */
    {
        Sample s;
        s.name = "image_bad_magic";
        s.bytes = MakeBmp(2u, 2u, 24u, 0u, 0x4141u, 16u, false);
        SetExpected(&s, Expect::kReject, {XG_DRAW_IMAGE_DECODE});
        out.push_back(s);
    }
    /* ③ 畸形：文件头被截断（不足一个 BMP 头）。 */
    {
        Sample s;
        s.name = "image_bad_header_truncated";
        s.bytes = AsciiBytes("BM");
        SetExpected(&s, Expect::kReject, {XG_DRAW_IMAGE_DECODE});
        out.push_back(s);
    }
    /* ④ 畸形：8 位色深（内建解码器只支持 24 / 32 位未压缩真彩色）。 */
    {
        Sample s;
        s.name = "image_bad_bits8";
        s.bytes = MakeBmp(2u, 2u, 8u, 0u, 0x4D42u, 16u, false);
        SetExpected(&s, Expect::kReject, {XG_DRAW_IMAGE_DECODE});
        out.push_back(s);
    }
    /* ⑤ 畸形：RLE 压缩（未实现 ⇒ 干净地报解码失败）。 */
    {
        Sample s;
        s.name = "image_bad_rle";
        s.bytes = MakeBmp(2u, 2u, 24u, 1u, 0x4D42u, 16u, false);
        SetExpected(&s, Expect::kReject, {XG_DRAW_IMAGE_DECODE});
        out.push_back(s);
    }
    /* ⑥ 畸形：宽为零。 */
    {
        Sample s;
        s.name = "image_bad_zero_width";
        s.bytes = MakeBmp(0u, 2u, 24u, 0u, 0x4D42u, 16u, false);
        SetExpected(&s, Expect::kReject, {XG_DRAW_IMAGE_DECODE});
        out.push_back(s);
    }
    /* ⑦ 畸形：高为零。 */
    {
        Sample s;
        s.name = "image_bad_zero_height";
        s.bytes = MakeBmp(2u, 0u, 24u, 0u, 0x4D42u, 16u, false);
        SetExpected(&s, Expect::kReject, {XG_DRAW_IMAGE_DECODE});
        out.push_back(s);
    }
    /* ⑧ 畸形：负宽度（写成补码）。 */
    {
        Sample s;
        s.name = "image_bad_negative_width";
        s.bytes = MakeBmp(static_cast<uint32_t>(-2), 2u, 24u, 0u, 0x4D42u, 16u, false);
        SetExpected(&s, Expect::kReject, {XG_DRAW_IMAGE_DECODE});
        out.push_back(s);
    }
    /* ⑨ 畸形：像素区被截断（声明的尺寸大于实际载荷）。 */
    {
        Sample s;
        s.name = "image_bad_truncated_pixels";
        s.bytes = MakeBmp(2u, 2u, 24u, 0u, 0x4D42u, 16u, true);
        SetExpected(&s, Expect::kReject, {XG_DRAW_IMAGE_DECODE});
        out.push_back(s);
    }
    /* ⑩ 畸形：像素炸弹（声明 100000×100000 ⇒ 必须是**限额码**，
     *     不是解码失败码 ⇒ 与 ⑪ 构成"尺寸 vs 像素数"的边界对）。 */
    {
        Sample s;
        s.name = "image_bad_bomb_pixels";
        s.bytes = MakeBmp(100000u, 100000u, 24u, 0u, 0x4D42u, 16u, false);
        SetExpected(&s, Expect::kReject, {XG_DRAW_IMAGE_LIMIT});
        out.push_back(s);
    }
    /* ⑪ 畸形：单边超限（100000×1 ⇒ 像素数不大但单边超限 ⇒ 仍是限额码）。 */
    {
        Sample s;
        s.name = "image_bad_bomb_dimension";
        s.bytes = MakeBmp(100000u, 1u, 24u, 0u, 0x4D42u, 16u, false);
        SetExpected(&s, Expect::kReject, {XG_DRAW_IMAGE_LIMIT});
        out.push_back(s);
    }
    /* ⑫ 畸形：PNG 魔数（格式探测路径 ⇒ 解码器表里没有 PNG ⇒ 干净地拒绝）。 */
    {
        Sample s;
        s.name = "image_bad_png_magic";
        s.bytes = AsciiBytes("\x89PNG\r\n\x1a\n\x00\x01");
        SetExpected(&s, Expect::kReject, {XG_DRAW_IMAGE_DECODE});
        out.push_back(s);
    }
    return out;
}

std::vector<Sample> TextSamples() {
    std::vector<Sample> out;

    /* ① 合法：ASCII（内建字体覆盖 ⇒ 排版必然成功）。 */
    {
        Sample s;
        s.name = "text_ok_ascii";
        s.bytes = AsciiBytes("Hello XGUI\n");
        s.fontNeed = FontNeed::kLatin;
        SetExpected(&s, Expect::kAccept, {XG_OK});
        out.push_back(s);
    }
    /* ② 合法：CJK（**期望码是集合** ⇒ 由字体探测收窄到本机情形）。
     *    ⚠ 文本只含 U+4E2D（"中"）⇒ 与 `CjkProbeFont()` 覆盖的码点一致。 */
    {
        Sample s;
        s.name = "text_ok_cjk";
        s.bytes = AsciiBytes("\xE4\xB8\xAD");
        s.fontNeed = FontNeed::kCjk;
        SetExpected(&s, Expect::kAccept, {XG_OK, XG_TEXT_NO_FONT});
        out.push_back(s);
    }
    /* ③ 畸形：多字节序列被截断。 */
    {
        Sample s;
        s.name = "text_bad_truncated";
        s.bytes = AsciiBytes("ab\xC3");
        SetExpected(&s, Expect::kReject, {XG_TEXT_ENCODING});
        out.push_back(s);
    }
    /* ④ 畸形：落单续字节。 */
    {
        Sample s;
        s.name = "text_bad_lone_continuation";
        s.bytes = AsciiBytes("\x80");
        SetExpected(&s, Expect::kReject, {XG_TEXT_ENCODING});
        out.push_back(s);
    }
    /* ⑤ 畸形：非法首字节 0xFF。 */
    {
        Sample s;
        s.name = "text_bad_invalid_lead";
        s.bytes = AsciiBytes("\xFF");
        SetExpected(&s, Expect::kReject, {XG_TEXT_ENCODING});
        out.push_back(s);
    }
    /* ⑥ 畸形：过长编码（C0 80）。 */
    {
        Sample s;
        s.name = "text_bad_overlong";
        s.bytes = AsciiBytes("\xC0\x80");
        SetExpected(&s, Expect::kReject, {XG_TEXT_ENCODING});
        out.push_back(s);
    }
    /* ⑦ 畸形：E0 过长编码（E0 80 80）。 */
    {
        Sample s;
        s.name = "text_bad_e0_overlong";
        s.bytes = AsciiBytes("\xE0\x80\x80");
        SetExpected(&s, Expect::kReject, {XG_TEXT_ENCODING});
        out.push_back(s);
    }
    /* ⑧ 畸形：代理区码点（ED A0 80）。 */
    {
        Sample s;
        s.name = "text_bad_surrogate";
        s.bytes = AsciiBytes("\xED\xA0\x80");
        SetExpected(&s, Expect::kReject, {XG_TEXT_ENCODING});
        out.push_back(s);
    }
    /* ⑨ 畸形：超出 U+10FFFF（F4 90 80 80）。 */
    {
        Sample s;
        s.name = "text_bad_too_large";
        s.bytes = AsciiBytes("\xF4\x90\x80\x80");
        SetExpected(&s, Expect::kReject, {XG_TEXT_ENCODING});
        out.push_back(s);
    }
    /* ⑩ 畸形：非法首字节 F5（超出 UTF-8 可编码范围）。 */
    {
        Sample s;
        s.name = "text_bad_f5_lead";
        s.bytes = AsciiBytes("\xF5\x80\x80\x80");
        SetExpected(&s, Expect::kReject, {XG_TEXT_ENCODING});
        out.push_back(s);
    }
    return out;
}

std::vector<Sample> LayoutSamples() {
    std::vector<Sample> out;

    /* ① 合法：单条"父容器对齐"约束。 */
    {
        Sample s;
        s.name = "layout_ok_single";
        std::string text = "1 1\n";
        text += LayoutEdgeLine(1, 0, 0, 0, 0, 0, 0, 1000, 1);
        s.bytes = AsciiBytes(text);
        SetExpected(&s, Expect::kAccept, {XG_OK});
        out.push_back(s);
    }
    /* ② 合法：链式（两个子项各自对齐父容器）。 */
    {
        Sample s;
        s.name = "layout_ok_chain";
        std::string text = "3 2\n";
        text += LayoutEdgeLine(1, 0, 0, 0, 0, 0, 0, 1000, 1);
        text += LayoutEdgeLine(2, 0, 0, 0, 0, 0, 0, 1000, 1);
        s.bytes = AsciiBytes(text);
        SetExpected(&s, Expect::kAccept, {XG_OK});
        out.push_back(s);
    }
    /* ③ 合法：无环图（两个子项 + 一条兄弟约束）——与 ④ 构成边界对。 */
    {
        Sample s;
        s.name = "layout_ok_acyclic";
        std::string text = "2 3\n";
        text += LayoutEdgeLine(1, 0, 0, 0, 0, 0, 0, 1000, 1);
        text += LayoutEdgeLine(2, 0, 0, 0, 0, 0, 0, 1000, 1);
        text += LayoutEdgeLine(1, 2, 0, 0, 0, 0, 0, 1000, 1);
        s.bytes = AsciiBytes(text);
        SetExpected(&s, Expect::kAccept, {XG_OK});
        out.push_back(s);
    }
    /* ④ 畸形：约束图成环（1→2 与 2→1 同时存在）⇒ 必须是 `XG_LAYOUT_CYCLE`。 */
    {
        Sample s;
        s.name = "layout_bad_cycle";
        std::string text = "2 4\n";
        text += LayoutEdgeLine(1, 0, 0, 0, 0, 0, 0, 1000, 1);
        text += LayoutEdgeLine(2, 0, 0, 0, 0, 0, 0, 1000, 1);
        text += LayoutEdgeLine(1, 2, 0, 0, 0, 0, 0, 1000, 1);
        text += LayoutEdgeLine(2, 1, 0, 0, 0, 0, 0, 1000, 1);
        s.bytes = AsciiBytes(text);
        SetExpected(&s, Expect::kReject, {XG_LAYOUT_CYCLE});
        out.push_back(s);
    }
    return out;
}

std::vector<Sample> EventSamples() {
    std::vector<Sample> out;

    /* ① 合法：少量按键事件（必须全部投递成功 ⇒ 末次投递码是 `XG_OK`）。 */
    {
        Sample s;
        s.name = "event_ok_few";
        std::string text = "3\n";
        text += EventLine(3, 1, 0, 0, 65, 0);
        text += EventLine(3, 1, 0, 0, 66, 0);
        text += EventLine(3, 1, 0, 0, 67, 0);
        s.bytes = AsciiBytes(text);
        SetExpected(&s, Expect::kAccept, {XG_OK});
        out.push_back(s);
    }
    /* ② 合法：指针移动洪水（**合并**路径 ⇒ 队列不增长 ⇒ 末次投递仍是 `XG_OK`）。 */
    {
        Sample s;
        s.name = "event_ok_pointer_merge";
        std::string text = "40\n";
        for (int32_t i = 0; i < 40; ++i) {
            text += EventLine(0, 1, i * 10, 20, 0, 0);
        }
        s.bytes = AsciiBytes(text);
        SetExpected(&s, Expect::kAccept, {XG_OK});
        out.push_back(s);
    }
    /* ③ 畸形：按键洪水 40 条（队列限额 32）⇒ 超出部分**必须被拒**
     *     （`XG_INPUT_QUEUE_OVERFLOW`）⇒ 不许"静默丢弃"。 */
    {
        Sample s;
        s.name = "event_bad_overflow";
        std::string text = "40\n";
        for (int32_t i = 0; i < 40; ++i) {
            text += EventLine(3, 1, 0, 0, 65 + (i % 26), 0);
        }
        s.bytes = AsciiBytes(text);
        SetExpected(&s, Expect::kReject, {XG_INPUT_QUEUE_OVERFLOW});
        out.push_back(s);
    }
    return out;
}

std::vector<uint8_t> CjkProbeFont() {
    /* XGBF1（**小端**）：头 48 字节 + 家族名 + 字形表（24 字节/条）+ 位图段。 */
    const char kFamily[] = "XGUI CJK Probe";
    const uint16_t familyLen = static_cast<uint16_t>(sizeof(kFamily) - 1u);
    const uint32_t glyphCount = 3u;          /* .notdef + U+4E2D + U+65E5 */
    const uint8_t designWidth = 5u;
    const uint8_t designHeight = 7u;
    const uint32_t glyphPixels = static_cast<uint32_t>(designWidth) *
                                 static_cast<uint32_t>(designHeight);
    const uint32_t bitmapBytes = glyphPixels * 3u;

    /* XGBF1 是**小端** ⇒ 与字体侧的 putU16（大端）不是同一套 ⇒ 单独两个小工具。 */
    auto putLe16 = [](std::vector<uint8_t>& v, uint16_t x) {
        v.push_back(static_cast<uint8_t>(x & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
    };
    auto putLe32 = [](std::vector<uint8_t>& v, uint32_t x) {
        v.push_back(static_cast<uint8_t>(x & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 16) & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 24) & 0xFFu));
    };

    std::vector<uint8_t> out;
    out.reserve(48u + familyLen + glyphCount * 24u + bitmapBytes);
    out.push_back('X');
    out.push_back('G');
    out.push_back('B');
    out.push_back('F');
    putLe16(out, 1u);      /* version */
    putLe16(out, 48u);     /* headerSize */
    putLe16(out, 1000u);   /* unitsPerEm */
    putLe32(out, glyphCount);
    putLe16(out, 800u);    /* ascent */
    putLe16(out, static_cast<uint16_t>(-200));  /* descent（负值：补码） */
    putLe16(out, 0u);      /* lineGap */
    putLe16(out, 100u);    /* underlinePosition */
    putLe16(out, 50u);     /* underlineThickness */
    putLe16(out, 250u);    /* strikeoutPosition */
    putLe16(out, 50u);     /* strikeoutThickness */
    putLe16(out, 0u);      /* fsType */
    putLe16(out, familyLen);
    out.push_back(0u);     /* style = 正体 */
    out.push_back(4u);     /* weight = 400 */
    out.push_back(1u);     /* stretch = 100 */
    out.push_back(0u);     /* flags */
    putLe16(out, 0u);      /* reserved */
    putLe16(out, 0u);      /* kernCount */
    putLe16(out, 0u);      /* ligCount */
    putLe16(out, 0u);      /* reserved2 */
    putLe32(out, bitmapBytes);
    for (uint16_t i = 0u; i < familyLen; ++i) {
        out.push_back(static_cast<uint8_t>(kFamily[i]));
    }
    /* 字形表：.notdef（无码点映射）+ U+4E2D。 */
    auto putGlyph = [&putLe16, &putLe32](std::vector<uint8_t>& v, uint32_t codepoint,
                                         int32_t advance, uint32_t bitmapOffset,
                                         uint16_t inkWidth, uint16_t inkHeight, int16_t left,
                                         int16_t top, uint8_t dw, uint8_t dh) {
        putLe32(v, codepoint);
        putLe32(v, static_cast<uint32_t>(advance));
        putLe32(v, bitmapOffset);
        putLe16(v, inkWidth);
        putLe16(v, inkHeight);
        putLe16(v, static_cast<uint16_t>(left));
        putLe16(v, static_cast<uint16_t>(top));
        v.push_back(dw);
        v.push_back(dh);
        putLe16(v, 0u);  /* reserved */
    };
    putGlyph(out, 0xFFFFFFFFu, 500, 0u, 625u, 875u, 0, 875, designWidth, designHeight);
    putGlyph(out, 0x4E2Du, 1000, glyphPixels, 1000u, 1000u, 0, 1000, designWidth,
             designHeight);
    /* ⚠ **必须再覆盖一个"CJK 脚本取样码点"**（`src/Text/FontDb.cpp` 的
     *   `kScriptSamples` 第 5 组含 U+65E5「日」）：回退链的 CJK 链只收
     *   "对该脚本取样有覆盖"的 face ⇒ 只覆盖 U+4E2D 的字体**进不了链**
     *   ⇒ 排版与探测都会判"无字体" ⇒ 两种情形分不开。 */
    putGlyph(out, 0x65E5u, 1000, glyphPixels * 2u, 1000u, 1000u, 0, 1000, designWidth,
             designHeight);
    /* 位图段：两个字形各 designWidth×designHeight 字节。 */
    for (uint32_t i = 0u; i < bitmapBytes; ++i) {
        out.push_back(static_cast<uint8_t>((i % 5u) == 0u ? 0xFFu : 0x00u));
    }
    return out;
}

bool MatchExpect(const Sample& sample, XgStatus got, const std::vector<XgStatus>& expected,
                 ExpectReport* report) {
    if (report != nullptr) {
        report->total += 1;
    }
    bool ok = true;
    if (expected.empty()) {
        /* ⚠ **期望码集合为空 ⇒ 判定是空的**（恒真）⇒ 记为不兑现：
         *   不许"静默绿"（否则新加的语料忘了填码，钉子就是空的）。 */
        ok = false;
    } else if (sample.expect == Expect::kReject) {
        for (size_t i = 0u; i < expected.size(); ++i) {
            if (expected[i] == XG_OK) {
                ok = false;  /* 语料本身写错了：畸形样本的期望集合不得含 XG_OK */
                break;
            }
        }
        if (ok) {
            ok = false;
            for (size_t i = 0u; i < expected.size(); ++i) {
                if (expected[i] == got) {
                    ok = true;
                    break;
                }
            }
        }
    } else {
        ok = false;
        for (size_t i = 0u; i < expected.size(); ++i) {
            if (expected[i] == got) {
                ok = true;
                break;
            }
        }
    }
    if (report != nullptr) {
        if (ok) {
            if (sample.expect == Expect::kAccept) {
                report->accepted += 1;
            } else {
                report->rejected += 1;
            }
        } else {
            report->mismatched += 1;
            if (report->firstBadName.empty()) {
                report->firstBadName = sample.name;
                report->firstGot = got;
                report->firstExpected = expected;
            }
        }
    }
    return ok;
}

bool CheckCorpusOnDisk(const std::vector<Sample>& samples, const char* dirName, const char* suffix,
                       bool hexText, std::string* outName) {
    for (size_t i = 0u; i < samples.size(); ++i) {
        const std::string path = std::string(XGUI_FUZZ_SEED_ROOT) + "/" + dirName + "/" +
                                 samples[i].name + suffix;
        std::FILE* fp = std::fopen(path.c_str(), "rb");
        if (fp == nullptr) {
            if (outName != nullptr) {
                *outName = samples[i].name + "(missing)";
            }
            return false;
        }
        std::vector<uint8_t> text;
        uint8_t buffer[512];
        while (true) {
            const size_t got = std::fread(buffer, 1u, sizeof(buffer), fp);
            if (got == 0u) {
                break;
            }
            text.insert(text.end(), buffer, buffer + got);
        }
        (void)std::fclose(fp);
        if (hexText) {
            std::vector<uint8_t> decoded;
            if (!DecodeHexText(text.data(), text.size(), &decoded) || decoded != samples[i].bytes) {
                if (outName != nullptr) {
                    *outName = samples[i].name + "(hexDiffer)";
                }
                return false;
            }
        } else if (text != samples[i].bytes) {
            if (outName != nullptr) {
                *outName = samples[i].name + "(bytesDiffer)";
            }
            return false;
        }
    }
    return true;
}

}  // namespace corpus
}  // namespace fuzz
