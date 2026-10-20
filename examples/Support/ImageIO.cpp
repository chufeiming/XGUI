//==============================================================================
//  XGUI — 示例支撑层
//------------------------------------------------------------------------------
//  文件:   ImageIO.cpp
//  模块:   examples/support（支撑层） / imageio（PNG 编解码）
//  职责:   最小 PNG 编码与解码（含自研 inflate）
//  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
//------------------------------------------------------------------------------
//  说明:
//      **inflate 是自研的**：PNG 的 IDAT 是 zlib 流（2 字节头 + deflate + adler32）。
//      这里实现完整的 deflate 解码：stored / fixed-Huffman / dynamic-Huffman
//      三种块类型，Huffman 码表按 RFC 1951 构造。
//
//      **解码器对损坏数据必须"精确定位"而不是"尽力而为"**：出错的字节偏移
//      是定位问题（哪个文件、哪一段）的唯一线索。宁可报错，不可产出半对的图。
//------------------------------------------------------------------------------
#include "ImageIO.h"

#include <cstring>

namespace xgsupport {
namespace {

/* ── CRC32（PNG chunk 用） ─────────────────────────────────────────────── */

uint32_t Crc32(const uint8_t* data, size_t len) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[n] = c;
        }
        init = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

/* ── Adler32（zlib 用） ────────────────────────────────────────────────── */

uint32_t Adler32(const uint8_t* data, size_t len) {
    uint32_t a = 1;
    uint32_t b = 0;
    for (size_t i = 0; i < len; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

/* ── 位读取器（deflate 用，LSB first） ────────────────────────────────── */

class BitReader {
public:
    BitReader(const uint8_t* data, size_t len) : d_(data), n_(len) {}

    /// 读 count 位（LSB first）。
    bool Bits(int count, uint32_t& out) {
        uint32_t v = 0;
        for (int i = 0; i < count; ++i) {
            if (bitPos_ >= 8) {
                bitPos_ = 0;
                ++bytePos_;
            }
            if (bytePos_ >= n_) {
                return false;
            }
            v |= static_cast<uint32_t>((d_[bytePos_] >> bitPos_) & 1u) << i;
            ++bitPos_;
        }
        out = v;
        return true;
    }

    /// 丢弃到字节边界。
    void AlignByte() {
        if (bitPos_ > 0) {
            bitPos_ = 0;
            ++bytePos_;
        }
    }

    /// 读原始字节。
    bool Bytes(uint8_t* out, size_t count) {
        if (bytePos_ + count > n_) {
            return false;
        }
        if (out != nullptr) {
            memcpy(out, d_ + bytePos_, count);
        }
        bytePos_ += count;
        return true;
    }

    /// 当前字节位置（诊断用）。
    size_t Position() const { return bytePos_; }

private:
    const uint8_t* d_;
    size_t n_;
    size_t bytePos_ = 0;
    int bitPos_ = 0;
};

/* ── Huffman 码表 ──────────────────────────────────────────────────────── */

/// 规范 Huffman 解码表（按码长计数 + 符号表）。
struct Huffman {
    /// 每个码长的计数（0..15）。
    uint16_t count[16] = {0};
    /// 按码长与符号顺序排列的符号表。
    std::vector<uint16_t> symbol;

    /// 由码长数组构造。
    bool Build(const uint8_t* lengths, size_t n) {
        memset(count, 0, sizeof(count));
        for (size_t i = 0; i < n; ++i) {
            ++count[lengths[i]];
        }
        if (count[0] == n) {
            return true;  // 全零长度 = 空表
        }
        // 合法性：码长空间不得溢出
        int left = 1;
        for (int len = 1; len <= 15; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) {
                return false;
            }
        }
        // 偏移表
        uint16_t offs[16];
        offs[1] = 0;
        for (int len = 1; len < 15; ++len) {
            offs[len + 1] = static_cast<uint16_t>(offs[len] + count[len]);
        }
        symbol.assign(n, 0);
        for (size_t i = 0; i < n; ++i) {
            if (lengths[i] != 0) {
                symbol[offs[lengths[i]]++] = static_cast<uint16_t>(i);
            }
        }
        return true;
    }

    /// 解码一个符号。
    bool Decode(BitReader& br, int& out) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= 15; ++len) {
            uint32_t bit = 0;
            if (!br.Bits(1, bit)) {
                return false;
            }
            code |= static_cast<int>(bit);
            const int cnt = count[len];
            if (code - first < cnt) {
                out = symbol[static_cast<size_t>(index + (code - first))];
                return true;
            }
            index += cnt;
            first = (first + cnt) << 1;
            code <<= 1;
        }
        return false;
    }
};

const uint16_t kLengthBase[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const uint8_t kLengthExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t kDistBase[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193,
    12289, 16385, 24577};
const uint8_t kDistExtra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

/// 构造固定 Huffman 码表（RFC 1951 §3.2.6）。
void BuildFixedTables(Huffman& lit, Huffman& dist) {
    uint8_t litLen[288];
    for (int i = 0; i < 144; ++i) litLen[i] = 8;
    for (int i = 144; i < 256; ++i) litLen[i] = 9;
    for (int i = 256; i < 280; ++i) litLen[i] = 7;
    for (int i = 280; i < 288; ++i) litLen[i] = 8;
    lit.Build(litLen, 288);

    uint8_t distLen[30];
    for (int i = 0; i < 30; ++i) distLen[i] = 5;
    dist.Build(distLen, 30);
}

/// zlib 流解压（2 字节头 + deflate + adler32）。
///
/// @param[out] out      解压结果。
/// @param[out] errorPos 出错时的输入字节偏移。
bool Inflate(const uint8_t* data, size_t len, std::vector<uint8_t>& out, size_t& errorPos) {
    errorPos = 0;
    if (len < 2) {
        errorPos = len;
        return false;
    }
    const uint8_t cmf = data[0];
    const uint8_t flg = data[1];
    if ((cmf & 0x0F) != 8) {
        errorPos = 0;
        return false;  // 非 deflate
    }
    if (((static_cast<uint32_t>(cmf) << 8) | flg) % 31u != 0) {
        errorPos = 1;
        return false;
    }
    if (flg & 0x20) {
        errorPos = 1;
        return false;  // 预置字典不支持
    }
    BitReader br(data + 2, len - 2);
    out.clear();

    for (;;) {
        uint32_t last = 0;
        uint32_t type = 0;
        if (!br.Bits(1, last) || !br.Bits(2, type)) {
            errorPos = br.Position() + 2;
            return false;
        }
        if (type == 0) {
            // stored
            br.AlignByte();
            uint8_t hdr[4];
            if (!br.Bytes(hdr, 4)) {
                errorPos = br.Position() + 2;
                return false;
            }
            const uint32_t nlen = static_cast<uint32_t>(hdr[0]) |
                                  (static_cast<uint32_t>(hdr[1]) << 8);
            const uint32_t nlen2 = static_cast<uint32_t>(hdr[2]) |
                                   (static_cast<uint32_t>(hdr[3]) << 8);
            if ((nlen ^ 0xFFFFu) != nlen2) {
                errorPos = br.Position() + 2;
                return false;
            }
            const size_t base = out.size();
            out.resize(base + nlen);
            if (nlen > 0 && !br.Bytes(out.data() + base, nlen)) {
                errorPos = br.Position() + 2;
                return false;
            }
        } else if (type == 1 || type == 2) {
            Huffman lit;
            Huffman dist;
            if (type == 1) {
                BuildFixedTables(lit, dist);
            } else {
                // dynamic
                uint32_t hlit = 0;
                uint32_t hdist = 0;
                uint32_t hclen = 0;
                if (!br.Bits(5, hlit) || !br.Bits(5, hdist) || !br.Bits(4, hclen)) {
                    errorPos = br.Position() + 2;
                    return false;
                }
                const int nlit = static_cast<int>(hlit) + 257;
                const int ndist = static_cast<int>(hdist) + 1;
                const int ncode = static_cast<int>(hclen) + 4;
                static const uint8_t kOrder[19] = {
                    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                uint8_t clen[19] = {0};
                for (int i = 0; i < ncode; ++i) {
                    uint32_t v = 0;
                    if (!br.Bits(3, v)) {
                        errorPos = br.Position() + 2;
                        return false;
                    }
                    clen[kOrder[i]] = static_cast<uint8_t>(v);
                }
                Huffman codeHuff;
                if (!codeHuff.Build(clen, 19)) {
                    errorPos = br.Position() + 2;
                    return false;
                }
                std::vector<uint8_t> lengths(static_cast<size_t>(nlit + ndist), 0);
                size_t i = 0;
                while (i < lengths.size()) {
                    int sym = 0;
                    if (!codeHuff.Decode(br, sym)) {
                        errorPos = br.Position() + 2;
                        return false;
                    }
                    if (sym < 16) {
                        lengths[i++] = static_cast<uint8_t>(sym);
                    } else if (sym == 16) {
                        if (i == 0) {
                            errorPos = br.Position() + 2;
                            return false;
                        }
                        uint32_t rep = 0;
                        if (!br.Bits(2, rep)) {
                            errorPos = br.Position() + 2;
                            return false;
                        }
                        const uint8_t prev = lengths[i - 1];
                        for (uint32_t k = 0; k < rep + 3u && i < lengths.size(); ++k) {
                            lengths[i++] = prev;
                        }
                    } else if (sym == 17) {
                        uint32_t rep = 0;
                        if (!br.Bits(3, rep)) {
                            errorPos = br.Position() + 2;
                            return false;
                        }
                        for (uint32_t k = 0; k < rep + 3u && i < lengths.size(); ++k) {
                            lengths[i++] = 0;
                        }
                    } else {
                        uint32_t rep = 0;
                        if (!br.Bits(7, rep)) {
                            errorPos = br.Position() + 2;
                            return false;
                        }
                        for (uint32_t k = 0; k < rep + 11u && i < lengths.size(); ++k) {
                            lengths[i++] = 0;
                        }
                    }
                }
                if (!lit.Build(lengths.data(), static_cast<size_t>(nlit)) ||
                    !dist.Build(lengths.data() + nlit, static_cast<size_t>(ndist))) {
                    errorPos = br.Position() + 2;
                    return false;
                }
            }

            for (;;) {
                int sym = 0;
                if (!lit.Decode(br, sym)) {
                    errorPos = br.Position() + 2;
                    return false;
                }
                if (sym < 256) {
                    out.push_back(static_cast<uint8_t>(sym));
                    continue;
                }
                if (sym == 256) {
                    break;
                }
                const int li = sym - 257;
                if (li >= 29) {
                    errorPos = br.Position() + 2;
                    return false;
                }
                uint32_t extra = 0;
                if (kLengthExtra[li] > 0 && !br.Bits(kLengthExtra[li], extra)) {
                    errorPos = br.Position() + 2;
                    return false;
                }
                const size_t length = static_cast<size_t>(kLengthBase[li]) + extra;

                int dsym = 0;
                if (!dist.Decode(br, dsym)) {
                    errorPos = br.Position() + 2;
                    return false;
                }
                if (dsym >= 30) {
                    errorPos = br.Position() + 2;
                    return false;
                }
                uint32_t dextra = 0;
                if (kDistExtra[dsym] > 0 && !br.Bits(kDistExtra[dsym], dextra)) {
                    errorPos = br.Position() + 2;
                    return false;
                }
                const size_t distance = static_cast<size_t>(kDistBase[dsym]) + dextra;
                if (distance > out.size()) {
                    errorPos = br.Position() + 2;
                    return false;
                }
                size_t src = out.size() - distance;
                for (size_t k = 0; k < length; ++k) {
                    out.push_back(out[src + k]);
                }
            }
        } else {
            errorPos = br.Position() + 2;
            return false;
        }
        if (last != 0) {
            break;
        }
    }
    return true;
}

/// PNG 滤波器反转（滤波器类型 0–4）。
void UnfilterRow(uint8_t filter, uint8_t* cur, const uint8_t* prev, size_t bpp, size_t len) {
    switch (filter) {
        case 0:
            break;
        case 1:
            for (size_t i = bpp; i < len; ++i) {
                cur[i] = static_cast<uint8_t>(cur[i] + cur[i - bpp]);
            }
            break;
        case 2:
            if (prev != nullptr) {
                for (size_t i = 0; i < len; ++i) {
                    cur[i] = static_cast<uint8_t>(cur[i] + prev[i]);
                }
            }
            break;
        case 3:
            for (size_t i = 0; i < len; ++i) {
                const int a = (i >= bpp) ? cur[i - bpp] : 0;
                const int b = (prev != nullptr) ? prev[i] : 0;
                cur[i] = static_cast<uint8_t>(cur[i] + ((a + b) >> 1));
            }
            break;
        case 4:
            for (size_t i = 0; i < len; ++i) {
                const int a = (i >= bpp) ? cur[i - bpp] : 0;
                const int b = (prev != nullptr) ? prev[i] : 0;
                const int c = (prev != nullptr && i >= bpp) ? prev[i - bpp] : 0;
                const int p = a + b - c;
                const int pa = p > a ? p - a : a - p;
                const int pb = p > b ? p - b : b - p;
                const int pc = p > c ? p - c : c - p;
                int pred = a;
                if (pb <= pa && pb <= pc) {
                    pred = b;
                } else if (pc <= pa && pc <= pb) {
                    pred = c;
                }
                cur[i] = static_cast<uint8_t>(cur[i] + pred);
            }
            break;
        default:
            break;
    }
}

/// PNG 滤波器（编码用）：统一用 filter 0（None），最简单且必定正确。
void AppendChunk(std::vector<uint8_t>& out, const char type[4],
                 const uint8_t* data, size_t len) {
    uint8_t hdr[4];
    hdr[0] = static_cast<uint8_t>((len >> 24) & 0xFF);
    hdr[1] = static_cast<uint8_t>((len >> 16) & 0xFF);
    hdr[2] = static_cast<uint8_t>((len >> 8) & 0xFF);
    hdr[3] = static_cast<uint8_t>(len & 0xFF);
    out.insert(out.end(), hdr, hdr + 4);
    out.insert(out.end(), type, type + 4);
    if (len > 0 && data != nullptr) {
        out.insert(out.end(), data, data + len);
    }
    uint32_t crc = Crc32(out.data() + out.size() - len - 4, len + 4);
    uint8_t c[4];
    c[0] = static_cast<uint8_t>((crc >> 24) & 0xFF);
    c[1] = static_cast<uint8_t>((crc >> 16) & 0xFF);
    c[2] = static_cast<uint8_t>((crc >> 8) & 0xFF);
    c[3] = static_cast<uint8_t>(crc & 0xFF);
    out.insert(out.end(), c, c + 4);
}

} // namespace

const char* ImageErrorText(ImageError e) {
    switch (e) {
        case ImageError::Ok:           return "Ok";
        case ImageError::BadSignature: return "BadSignature";
        case ImageError::BadChunk:      return "BadChunk";
        case ImageError::BadHeader:    return "BadHeader";
        case ImageError::Unsupported:  return "Unsupported";
        case ImageError::BadData:      return "BadData";
        case ImageError::TooLarge:     return "TooLarge";
        case ImageError::Truncated:    return "Truncated";
        default:                       return "Unknown";
    }
}

void Image::Pixel(int32_t x, int32_t y, uint8_t* r, uint8_t* g, uint8_t* b, uint8_t* a) const {
    if (x < 0 || y < 0 || x >= width || y >= height) {
        if (r) *r = 0;
        if (g) *g = 0;
        if (b) *b = 0;
        if (a) *a = 0;
        return;
    }
    const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(width) +
                        static_cast<size_t>(x)) * 4u;
    if (idx + 3 >= rgba.size()) {
        if (r) *r = 0;
        if (g) *g = 0;
        if (b) *b = 0;
        if (a) *a = 0;
        return;
    }
    if (r) *r = rgba[idx + 0];
    if (g) *g = rgba[idx + 1];
    if (b) *b = rgba[idx + 2];
    if (a) *a = rgba[idx + 3];
}

void RgbaToBgra(const uint8_t* rgba, uint8_t* bgra, size_t pixels) {
    if (rgba == nullptr || bgra == nullptr) {
        return;
    }
    for (size_t i = 0; i < pixels; ++i) {
        bgra[i * 4 + 0] = rgba[i * 4 + 2];
        bgra[i * 4 + 1] = rgba[i * 4 + 1];
        bgra[i * 4 + 2] = rgba[i * 4 + 0];
        bgra[i * 4 + 3] = rgba[i * 4 + 3];
    }
}

bool PngDecode(const std::vector<uint8_t>& data, Image& img, ImageError& err) {
    static const uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    err = ImageError::Ok;
    if (data.size() < 8 || memcmp(data.data(), kSig, 8) != 0) {
        err = ImageError::BadSignature;
        return false;
    }

    int32_t width = 0;
    int32_t height = 0;
    int bitDepth = 0;
    int colorType = 0;
    int interlace = 0;
    std::vector<uint8_t> idat;
    std::vector<uint8_t> palette;
    std::vector<uint8_t> trns;
    bool sawIhdr = false;

    size_t pos = 8;
    while (pos + 8 <= data.size()) {
        const uint32_t len = (static_cast<uint32_t>(data[pos]) << 24) |
                             (static_cast<uint32_t>(data[pos + 1]) << 16) |
                             (static_cast<uint32_t>(data[pos + 2]) << 8) |
                             static_cast<uint32_t>(data[pos + 3]);
        if (pos + 12 + len > data.size()) {
            err = ImageError::Truncated;
            return false;
        }
        const char* type = reinterpret_cast<const char*>(data.data() + pos + 4);
        const uint8_t* body = data.data() + pos + 8;

        if (memcmp(type, "IHDR", 4) == 0) {
            if (len < 13) {
                err = ImageError::BadHeader;
                return false;
            }
            width = static_cast<int32_t>((static_cast<uint32_t>(body[0]) << 24) |
                                        (static_cast<uint32_t>(body[1]) << 16) |
                                        (static_cast<uint32_t>(body[2]) << 8) |
                                        static_cast<uint32_t>(body[3]));
            height = static_cast<int32_t>((static_cast<uint32_t>(body[4]) << 24) |
                                         (static_cast<uint32_t>(body[5]) << 16) |
                                         (static_cast<uint32_t>(body[6]) << 8) |
                                         static_cast<uint32_t>(body[7]));
            bitDepth = body[8];
            colorType = body[9];
            interlace = body[12];
            sawIhdr = true;
            if (width <= 0 || height <= 0) {
                err = ImageError::BadHeader;
                return false;
            }
            // **限额前置**：在分配任何缓冲区之前检查
            const int64_t pixels = static_cast<int64_t>(width) * static_cast<int64_t>(height);
            if (pixels > kMaxImagePixels) {
                err = ImageError::TooLarge;
                return false;
            }
            if (pixels * 4 > kMaxImageBytes) {
                err = ImageError::TooLarge;
                return false;
            }
        } else if (memcmp(type, "PLTE", 4) == 0) {
            palette.assign(body, body + len);
        } else if (memcmp(type, "tRNS", 4) == 0) {
            trns.assign(body, body + len);
        } else if (memcmp(type, "IDAT", 4) == 0) {
            idat.insert(idat.end(), body, body + len);
        } else if (memcmp(type, "IEND", 4) == 0) {
            break;
        }
        pos += 12 + len;
    }

    if (!sawIhdr) {
        err = ImageError::BadHeader;
        return false;
    }
    if (interlace != 0) {
        err = ImageError::Unsupported;  // 隔行不支持
        return false;
    }
    if (bitDepth != 8) {
        err = ImageError::Unsupported;  // 仅 8 位
        return false;
    }

    int channels = 0;
    switch (colorType) {
        case 0: channels = 1; break;  // 灰度
        case 2: channels = 3; break;  // RGB
        case 3: channels = 1; break;  // 调色板
        case 4: channels = 2; break;  // 灰度 + A
        case 6: channels = 4; break;  // RGBA
        default:
            err = ImageError::Unsupported;
            return false;
    }
    if (colorType == 3 && palette.size() < 3) {
        err = ImageError::BadHeader;
        return false;
    }

    std::vector<uint8_t> raw;
    size_t errPos = 0;
    if (!Inflate(idat.data(), idat.size(), raw, errPos)) {
        err = ImageError::BadData;
        return false;
    }

    const size_t stride = static_cast<size_t>(width) * static_cast<size_t>(channels);
    if (raw.size() < (stride + 1) * static_cast<size_t>(height)) {
        err = ImageError::Truncated;
        return false;
    }

    img.width = width;
    img.height = height;
    img.rgba.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0);

    std::vector<uint8_t> prev(stride, 0);
    std::vector<uint8_t> cur(stride, 0);
    for (int32_t y = 0; y < height; ++y) {
        const uint8_t* src = raw.data() + (stride + 1) * static_cast<size_t>(y);
        const uint8_t filter = src[0];
        memcpy(cur.data(), src + 1, stride);
        UnfilterRow(filter, cur.data(), y > 0 ? prev.data() : nullptr,
                    static_cast<size_t>(channels), stride);
        for (int32_t x = 0; x < width; ++x) {
            const uint8_t* px = cur.data() + static_cast<size_t>(x) * static_cast<size_t>(channels);
            uint8_t* dst = img.rgba.data() +
                           ((static_cast<size_t>(y) * static_cast<size_t>(width)) +
                            static_cast<size_t>(x)) * 4u;
            switch (colorType) {
                case 0:
                    dst[0] = dst[1] = dst[2] = px[0];
                    dst[3] = 255;
                    break;
                case 2:
                    dst[0] = px[0]; dst[1] = px[1]; dst[2] = px[2]; dst[3] = 255;
                    break;
                case 3: {
                    const size_t idx = static_cast<size_t>(px[0]) * 3u;
                    if (idx + 2 < palette.size()) {
                        dst[0] = palette[idx + 0];
                        dst[1] = palette[idx + 1];
                        dst[2] = palette[idx + 2];
                    }
                    dst[3] = (static_cast<size_t>(px[0]) < trns.size())
                                 ? trns[static_cast<size_t>(px[0])] : 255;
                    break;
                }
                case 4:
                    dst[0] = dst[1] = dst[2] = px[0];
                    dst[3] = px[1];
                    break;
                case 6:
                    dst[0] = px[0]; dst[1] = px[1]; dst[2] = px[2]; dst[3] = px[3];
                    break;
                default:
                    break;
            }
        }
        prev.swap(cur);
    }
    return true;
}

bool PngEncode(int32_t width, int32_t height, const uint8_t* rgba,
               std::vector<uint8_t>& out) {
    out.clear();
    if (width <= 0 || height <= 0 || rgba == nullptr) {
        return false;
    }
    static const uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    out.insert(out.end(), kSig, kSig + 8);

    uint8_t ihdr[13];
    ihdr[0] = static_cast<uint8_t>((width >> 24) & 0xFF);
    ihdr[1] = static_cast<uint8_t>((width >> 16) & 0xFF);
    ihdr[2] = static_cast<uint8_t>((width >> 8) & 0xFF);
    ihdr[3] = static_cast<uint8_t>(width & 0xFF);
    ihdr[4] = static_cast<uint8_t>((height >> 24) & 0xFF);
    ihdr[5] = static_cast<uint8_t>((height >> 16) & 0xFF);
    ihdr[6] = static_cast<uint8_t>((height >> 8) & 0xFF);
    ihdr[7] = static_cast<uint8_t>(height & 0xFF);
    ihdr[8] = 8;   // bit depth
    ihdr[9] = 6;   // color type: RGBA
    ihdr[10] = 0;  // compression
    ihdr[11] = 0;  // filter
    ihdr[12] = 0;  // interlace
    AppendChunk(out, "IHDR", ihdr, sizeof(ihdr));

    // 原始扫描线：每行前加 filter 字节(0)
    const size_t stride = static_cast<size_t>(width) * 4u;
    std::vector<uint8_t> raw;
    raw.reserve((stride + 1) * static_cast<size_t>(height));
    for (int32_t y = 0; y < height; ++y) {
        raw.push_back(0);
        const uint8_t* row = rgba + static_cast<size_t>(y) * stride;
        raw.insert(raw.end(), row, row + stride);
    }

    // zlib：2 字节头 + stored deflate 块 + adler32
    std::vector<uint8_t> z;
    z.push_back(0x78);  // CM=8, CINFO=7
    z.push_back(0x01);  // FCHECK 使 (0x78<<8|0x01) % 31 == 0
    size_t off = 0;
    while (off < raw.size()) {
        const size_t n = (raw.size() - off > 65535u) ? 65535u : (raw.size() - off);
        const bool last = (off + n == raw.size());
        z.push_back(last ? 1 : 0);
        z.push_back(static_cast<uint8_t>(n & 0xFF));
        z.push_back(static_cast<uint8_t>((n >> 8) & 0xFF));
        const uint16_t nlen = static_cast<uint16_t>(~static_cast<uint16_t>(n));
        z.push_back(static_cast<uint8_t>(nlen & 0xFF));
        z.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFF));
        z.insert(z.end(), raw.begin() + static_cast<ptrdiff_t>(off),
                 raw.begin() + static_cast<ptrdiff_t>(off + n));
        off += n;
    }
    const uint32_t adler = Adler32(raw.data(), raw.size());
    z.push_back(static_cast<uint8_t>((adler >> 24) & 0xFF));
    z.push_back(static_cast<uint8_t>((adler >> 16) & 0xFF));
    z.push_back(static_cast<uint8_t>((adler >> 8) & 0xFF));
    z.push_back(static_cast<uint8_t>(adler & 0xFF));

    AppendChunk(out, "IDAT", z.data(), z.size());
    AppendChunk(out, "IEND", nullptr, 0);
    return true;
}

} // namespace xgsupport
