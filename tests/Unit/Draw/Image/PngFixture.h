/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PngFixture.h
 *  模块:   tests（单元测试） / draw（L2 图像） / png（PNG 夹具构造器）
 *  职责:   字节级 PNG 夹具构造器（签名 / chunk / CRC32 / zlib stored / 行滤波）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **测试必须零外部资产依赖**：本仓没有任何图像资产，且黄金快照的基线是
 *      Git LFS 指针（⇒ 门禁恒 SKIPPED）⇒ 依赖外部图片文件等于依赖"跑不了"。
 *      故夹具在**字节层面**拼出 PNG：签名 + IHDR +（PLTE / tRNS / 辅助块）+
 *      IDAT + IEND，每块 chunk 自带 CRC32。
 *
 *      **这不是"第二份 PNG 实现"**：它只**拼字节**（不解析、不解码）；被测对象
 *      仍是层内那唯一一份解码器（src/Draw/Image/PngCodec.cpp）。zlib 封装只用
 *      **stored（未压缩）块** ⇒ 夹具侧不需要压缩器。
 *------------------------------------------------------------------------------
 *  依赖:   无（夹具自包含；只用标准库）
 *  导出:   namespace pngfix
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（L2 内置 PNG 解码器的单元测试夹具）
 *      2026-10-25  rev2  加 packSamples（亚字节位深 1/2/4 位的样本打包）
 *============================================================================*/
#ifndef XGUI_TESTS_UNIT_DRAW_IMAGE_PNGFIXTURE_H
#define XGUI_TESTS_UNIT_DRAW_IMAGE_PNGFIXTURE_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace pngfix {

/// PNG 签名（8 字节）。
inline const std::vector<uint8_t>& signature() {
    static const std::vector<uint8_t> sig = {0x89u, 0x50u, 0x4Eu, 0x47u,
                                              0x0Du, 0x0Au, 0x1Au, 0x0Au};
    return sig;
}

/// CRC32（PNG chunk 用；多项式 0xEDB88320）。
inline uint32_t crc32(const uint8_t* data, size_t len) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t n = 0u; n < 256u; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[n] = c;
        }
        init = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

/// 追加一个 chunk（长度 + 类型 + 数据 + CRC32）。
inline void appendChunk(std::vector<uint8_t>& out, const char* type, const uint8_t* data,
                         size_t len) {
    const uint32_t length = static_cast<uint32_t>(len);
    out.push_back(static_cast<uint8_t>((length >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((length >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((length >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(length & 0xFFu));
    out.insert(out.end(), type, type + 4);
    if (len > 0u && data != nullptr) {
        out.insert(out.end(), data, data + len);
    }
    const uint32_t crc = crc32(out.data() + out.size() - len - 4u, len + 4u);
    out.push_back(static_cast<uint8_t>((crc >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((crc >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((crc >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(crc & 0xFFu));
}

/// 追加一个 chunk（数据用 vector 承载）。
///
/// ⚠ **名字不叫 `appendChunk`**：lint 的 L018（递归检出）按"函数体里出现同名
///   调用"判 ⇒ 重载同名会被误判成递归 ⇒ 这里用独立名字（不改判据迁就代码）。
inline void appendChunkData(std::vector<uint8_t>& out, const char* type,
                             const std::vector<uint8_t>& data) {
    appendChunk(out, type, data.empty() ? nullptr : data.data(), data.size());
}

/// zlib 封装（stored / 未压缩 deflate 块 + adler32）。
inline std::vector<uint8_t> zlibStored(const std::vector<uint8_t>& raw) {
    std::vector<uint8_t> z;
    z.push_back(0x78u);  /* CM=8, CINFO=7 */
    z.push_back(0x01u);  /* FCHECK 使 (0x78<<8|0x01) % 31 == 0 */
    size_t off = 0u;
    while (off < raw.size()) {
        const size_t n = (raw.size() - off > 65535u) ? 65535u : (raw.size() - off);
        const bool last = (off + n == raw.size());
        z.push_back(static_cast<uint8_t>(last ? 1u : 0u));
        z.push_back(static_cast<uint8_t>(n & 0xFFu));
        z.push_back(static_cast<uint8_t>((n >> 8) & 0xFFu));
        const uint16_t nlen = static_cast<uint16_t>(~static_cast<uint16_t>(n));
        z.push_back(static_cast<uint8_t>(nlen & 0xFFu));
        z.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFFu));
        z.insert(z.end(), raw.begin() + static_cast<ptrdiff_t>(off),
                 raw.begin() + static_cast<ptrdiff_t>(off + n));
        off += n;
    }
    uint32_t a = 1u;
    uint32_t b = 0u;
    for (size_t i = 0u; i < raw.size(); ++i) {
        a = (a + raw[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    const uint32_t adler = (b << 16) | a;
    z.push_back(static_cast<uint8_t>((adler >> 24) & 0xFFu));
    z.push_back(static_cast<uint8_t>((adler >> 16) & 0xFFu));
    z.push_back(static_cast<uint8_t>((adler >> 8) & 0xFFu));
    z.push_back(static_cast<uint8_t>(adler & 0xFFu));
    return z;
}

/// 行滤波（编码侧）：按 PNG 的五种滤波器之一编码一行。
///
/// @param[in]  filter 滤波器类型（0=None 1=Sub 2=Up 3=Average 4=Paeth）。
/// @param[in]  raw    该行的原始字节。
/// @param[in]  prev   上一行的原始字节（首行传 nullptr）。
/// @param[in]  bpp    每像素字节数（滤波单位）。
/// @param[out] out    追加滤波后的字节。
inline void filterRow(uint8_t filter, const uint8_t* raw, const uint8_t* prev, uint32_t bpp,
                       size_t len, std::vector<uint8_t>& out) {
    for (size_t i = 0u; i < len; ++i) {
        const int32_t a = (i >= bpp) ? raw[i - bpp] : 0;
        const int32_t b = (prev != nullptr) ? prev[i] : 0;
        const int32_t c = (prev != nullptr && i >= bpp) ? prev[i - bpp] : 0;
        int32_t pred = 0;
        switch (filter) {
            case 0u:
                pred = 0;
                break;
            case 1u:
                pred = a;
                break;
            case 2u:
                pred = b;
                break;
            case 3u:
                pred = (a + b) / 2;
                break;
            default: {
                const int32_t p = a + b - c;
                const int32_t pa = (p > a) ? (p - a) : (a - p);
                const int32_t pb = (p > b) ? (p - b) : (b - p);
                const int32_t pc = (p > c) ? (p - c) : (c - p);
                pred = a;
                if (pb <= pa && pb <= pc) {
                    pred = b;
                } else if (pc <= pa && pc <= pb) {
                    pred = c;
                }
                break;
            }
        }
        out.push_back(static_cast<uint8_t>((static_cast<int32_t>(raw[i]) - pred) & 0xFF));
    }
}

/// 扫描线组（一趟隔行 = 一个组；非隔行 = 一个组）。
using RowGroup = std::vector<std::vector<uint8_t>>;

/// PNG 规格（夹具）。
struct Spec {
    uint32_t width = 0u;      ///< 宽（像素）
    uint32_t height = 0u;     ///< 高（像素）
    uint8_t  bitDepth = 8u;   ///< 位深
    uint8_t  colorType = 6u;  ///< 色彩类型
    uint8_t  interlace = 0u;  ///< 隔行方式（0 / 1 = Adam7）
    uint32_t channels = 4u;   ///< 每像素字节数（夹具只做字节对齐的位深）
    uint8_t  filter = 0u;     ///< 行滤波类型（0..4）
    std::vector<uint8_t> palette;  ///< PLTE 内容
    std::vector<uint8_t> trns;      ///< tRNS 内容
    std::vector<std::pair<std::string, std::vector<uint8_t>>> extra;  ///< 辅助 chunk
    bool splitIdat = false;         ///< 把 IDAT 拆成两片（测多 IDAT 分片）
    size_t ihdrLength = 13u;        ///< IHDR 声明长度（测非法长度）
    bool omitIend = false;          ///< 不写 IEND（测缺失 IEND）
};

/// 生成已滤波的原始扫描线流（**组内**滤波 ⇒ 隔行时"上一行"不跨趟）。
inline std::vector<uint8_t> filteredStream(const Spec& spec,
                                           const std::vector<RowGroup>& groups) {
    std::vector<uint8_t> raw;
    for (const RowGroup& group : groups) {
        std::vector<uint8_t> prev;
        bool hasPrev = false;
        for (const std::vector<uint8_t>& row : group) {
            raw.push_back(spec.filter);
            filterRow(spec.filter, row.data(), hasPrev ? prev.data() : nullptr, spec.channels,
                      row.size(), raw);
            prev = row;
            hasPrev = true;
        }
    }
    return raw;
}

/// Adam7：把整幅图拆成七趟（每趟一个组）。
inline std::vector<RowGroup> adam7Groups(const Spec& spec,
                                          const std::vector<std::vector<uint8_t>>& rows) {
    static const uint32_t kStart[7][2] = {{0u, 0u}, {4u, 0u}, {0u, 4u}, {2u, 0u},
                                           {0u, 2u}, {1u, 0u}, {0u, 1u}};
    static const uint32_t kStep[7][2] = {{8u, 8u}, {8u, 8u}, {4u, 8u}, {4u, 4u},
                                          {2u, 4u}, {2u, 2u}, {1u, 2u}};
    std::vector<RowGroup> groups;
    for (uint32_t pass = 0u; pass < 7u; ++pass) {
        RowGroup group;
        for (uint32_t y = kStart[pass][1]; y < spec.height; y += kStep[pass][1]) {
            std::vector<uint8_t> row;
            for (uint32_t x = kStart[pass][0]; x < spec.width; x += kStep[pass][0]) {
                const size_t off = static_cast<size_t>(x) * spec.channels;
                if (off + spec.channels <= rows[y].size()) {
                    row.insert(row.end(), rows[y].begin() + static_cast<ptrdiff_t>(off),
                               rows[y].begin() + static_cast<ptrdiff_t>(off + spec.channels));
                }
            }
            if (!row.empty()) {
                group.push_back(row);
            }
        }
        if (!group.empty()) {
            groups.push_back(group);
        }
    }
    return groups;
}

/// 按规格拼出完整 PNG 文件字节。
inline std::vector<uint8_t> build(const Spec& spec,
                                  const std::vector<std::vector<uint8_t>>& rows) {
    std::vector<RowGroup> groups;
    if (spec.interlace == 1u) {
        groups = adam7Groups(spec, rows);
    } else {
        groups.push_back(rows);
    }
    const std::vector<uint8_t> raw = filteredStream(spec, groups);

    std::vector<uint8_t> out = signature();
    std::vector<uint8_t> ihdr(13, 0u);
    ihdr[0] = static_cast<uint8_t>((spec.width >> 24) & 0xFFu);
    ihdr[1] = static_cast<uint8_t>((spec.width >> 16) & 0xFFu);
    ihdr[2] = static_cast<uint8_t>((spec.width >> 8) & 0xFFu);
    ihdr[3] = static_cast<uint8_t>(spec.width & 0xFFu);
    ihdr[4] = static_cast<uint8_t>((spec.height >> 24) & 0xFFu);
    ihdr[5] = static_cast<uint8_t>((spec.height >> 16) & 0xFFu);
    ihdr[6] = static_cast<uint8_t>((spec.height >> 8) & 0xFFu);
    ihdr[7] = static_cast<uint8_t>(spec.height & 0xFFu);
    ihdr[8] = spec.bitDepth;
    ihdr[9] = spec.colorType;
    ihdr[10] = 0u;
    ihdr[11] = 0u;
    ihdr[12] = spec.interlace;
    appendChunk(out, "IHDR", ihdr.data(), spec.ihdrLength);
    if (!spec.palette.empty()) {
        appendChunkData(out, "PLTE", spec.palette);
    }
    if (!spec.trns.empty()) {
        appendChunkData(out, "tRNS", spec.trns);
    }
    for (const auto& item : spec.extra) {
        appendChunkData(out, item.first.c_str(), item.second);
    }
    const std::vector<uint8_t> z = zlibStored(raw);
    if (spec.splitIdat && z.size() > 2u) {
        const size_t half = z.size() / 2u;
        appendChunk(out, "IDAT", z.data(), half);
        appendChunk(out, "IDAT", z.data() + half, z.size() - half);
    } else {
        appendChunkData(out, "IDAT", z);
    }
    if (!spec.omitIend) {
        appendChunk(out, "IEND", nullptr, 0u);
    }
    return out;
}

/// 把样本按位深**打包**成一行字节（亚字节位深：1/2/4 位 ⇒ 每字节 8/4/2 个样本）。
///
/// @param[in] samples  样本值（1/2/4/8 位时取低 bitDepth 位；16 位取全 16 位）。
/// @param[in] bitDepth 位深（1/2/4/8/16）。
/// @return 打包后的行字节（长度 = ceil(样本数 × bitDepth / 8)）。
///
/// ⚠ **打包顺序必须与解码器一致**：PNG 的亚字节样本是**高位在前**
///   （每字节从最高位开始放），本函数与层内解码器的取样位序严格对应。
inline std::vector<uint8_t> packSamples(const std::vector<uint32_t>& samples, uint8_t bitDepth) {
    std::vector<uint8_t> out;
    if (bitDepth == 16u) {
        for (uint32_t s : samples) {
            out.push_back(static_cast<uint8_t>((s >> 8) & 0xFFu));
            out.push_back(static_cast<uint8_t>(s & 0xFFu));
        }
        return out;
    }
    if (bitDepth == 8u) {
        for (uint32_t s : samples) {
            out.push_back(static_cast<uint8_t>(s & 0xFFu));
        }
        return out;
    }
    const uint32_t perByte = 8u / static_cast<uint32_t>(bitDepth);
    const uint32_t mask = (1u << static_cast<uint32_t>(bitDepth)) - 1u;
    uint8_t acc = 0u;
    uint32_t filled = 0u;
    for (uint32_t s : samples) {
        const uint32_t shift = 8u - static_cast<uint32_t>(bitDepth) * (filled + 1u);
        acc = static_cast<uint8_t>(acc | static_cast<uint8_t>((s & mask) << shift));
        filled += 1u;
        if (filled == perByte) {
            out.push_back(acc);
            acc = 0u;
            filled = 0u;
        }
    }
    if (filled != 0u) {
        out.push_back(acc);
    }
    return out;
}

/// 找到 chunk 的起始偏移（找不到返回 static_cast<size_t>(-1)）。
inline size_t findChunk(const std::vector<uint8_t>& png, const char* type) {
    size_t pos = 8u;
    while (pos + 12u <= png.size()) {
        const uint32_t len = (static_cast<uint32_t>(png[pos]) << 24) |
                             (static_cast<uint32_t>(png[pos + 1u]) << 16) |
                             (static_cast<uint32_t>(png[pos + 2u]) << 8) |
                             static_cast<uint32_t>(png[pos + 3u]);
        if (std::memcmp(png.data() + pos + 4u, type, 4u) == 0) {
            return pos;
        }
        pos += 12u + static_cast<size_t>(len);
    }
    return static_cast<size_t>(-1);
}

/// 取 chunk 的长度（找不到返回 0）。
inline uint32_t chunkLength(const std::vector<uint8_t>& png, const char* type) {
    const size_t pos = findChunk(png, type);
    if (pos == static_cast<size_t>(-1)) {
        return 0u;
    }
    return (static_cast<uint32_t>(png[pos]) << 24) | (static_cast<uint32_t>(png[pos + 1u]) << 16) |
           (static_cast<uint32_t>(png[pos + 2u]) << 8) | static_cast<uint32_t>(png[pos + 3u]);
}

}  // namespace pngfix

#endif  // XGUI_TESTS_UNIT_DRAW_IMAGE_PNGFIXTURE_H
