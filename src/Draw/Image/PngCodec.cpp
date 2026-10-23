/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PngCodec.cpp
 *  模块:   draw（L2 绘制与几何） / image（PNG 编解码实现）
 *  职责:   L2 内置 PNG 编解码器的**唯一实现**（自研 inflate + CRC32 + 行滤波 + Adam7）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **全仓只有这一份 PNG 实现**：自研 inflate（RFC 1951 的 stored / fixed /
 *      dynamic 三种块）、CRC32、PNG 五种行滤波与 Adam7 隔行全部在此；**零第三方
 *      依赖**（禁 zlib/libpng——核心层"零第三方运行时依赖"是 01 篇 §1 的硬约束）。
 *
 *      **收敛来源**：本文件由 examples/Support/ImageIO.cpp 的实现**搬运并整理**
 *      （算法未重写）：inflate / Huffman 表 / 行滤波原样保留；新增 CRC 校验、
 *      16 位与隔行支持、**限额前置**与**字节偏移诊断**、解压炸弹上限。示例侧的
 *      ImageIO 已改为薄转发器 ⇒ 仓内不再有第二份 inflate/PNG 实现（写两套必然漂移）。
 *
 *      **限额前置**：解码路径固定为 字节数 → IHDR 声明尺寸 → 像素总数 → 单边长度
 *      → 才分配；"声明 1e9×1e9"（几十 KB 文件）必须被头部闸门拦下且**零分配**
 *      （12 篇 §2.2）。inflate 的输出另有**独立上限**（= 声明尺寸算出的原始字节
 *      数）⇒ 小体积 IDAT 撑出巨大数据（解压炸弹）也会被拒。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/image、draw/internal/pngcodec
 *  导出:   XgI_DrawPng_*（层内）
 *  不变量: 输出恒为直通（非预乘）RGBA8；超限路径零分配；失败不写主出参
 *  线程:   reentrant（无共享可变状态；缓冲由调用方持有）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（收敛 examples/Support/ImageIO.cpp 的 PNG 实现进 L2）
 *============================================================================*/
#include "Draw/Internal/PngCodec.h"

#include <string.h>

#include "XGUI/Core/Mem.h"

namespace {

/* ── CRC32（PNG chunk 校验） ─────────────────────────────────────────────── */

/// CRC32 表（构造期一次算好；运行期只做查表 ⇒ 跨平台逐位一致）。
struct Crc32Table {
    uint32_t v[256];
    Crc32Table() {
        for (uint32_t n = 0u; n < 256u; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            v[n] = c;
        }
    }
};

const Crc32Table kCrc32Table;

/// CRC32（PNG chunk 用；多项式 0xEDB88320）。
uint32_t crc32(const uint8_t* data, size_t len) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        c = kCrc32Table.v[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

/// Adler32 增量更新（zlib 校验；逐字节取模 ⇒ 与 zlib 逐位一致）。
void adler32Update(uint32_t& a, uint32_t& b, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
}

/* ── 层内字节缓冲（走 XgMem ⇒ 计入内存统计、可被宿主分配器接管） ─────────── */

/// 一次性分配的字节缓冲（构造/析构自动释放；**禁止拷贝**）。
class ByteBuffer {
public:
    ByteBuffer() = default;
    ~ByteBuffer() { Reset(); }
    ByteBuffer(const ByteBuffer&) = delete;
    ByteBuffer& operator=(const ByteBuffer&) = delete;

    /// 分配 capacity 字节（失败返回 false；不清空已有内容）。
    bool Alloc(size_t capacity) {
        Reset();
        if (capacity == 0u) {
            return true;
        }
        void* raw = nullptr;
        if (XgMem_Alloc(capacity, &raw) != XG_OK) {
            return false;
        }
        data_ = static_cast<uint8_t*>(raw);
        capacity_ = capacity;
        return true;
    }

    /// 释放（可重复调用）。
    void Reset() {
        if (data_ != nullptr) {
            XgMem_Free(data_);
            data_ = nullptr;
        }
        capacity_ = 0u;
    }

    uint8_t* data() { return data_; }
    size_t capacity() const { return capacity_; }

private:
    uint8_t* data_ = nullptr;
    size_t capacity_ = 0u;
};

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
        if (count > n_ - bytePos_) {
            return false;
        }
        if (out != nullptr) {
            memcpy(out, d_ + bytePos_, count);
        }
        bytePos_ += count;
        return true;
    }

    /// 当前字节位置（诊断用；相对 deflate 数据起点）。
    size_t Position() const { return bytePos_; }

private:
    const uint8_t* d_;
    size_t n_;
    size_t bytePos_ = 0u;
    int bitPos_ = 0;
};

/* ── Huffman 码表 ──────────────────────────────────────────────────────── */

/// 规范 Huffman 解码表（按码长计数 + 符号表；定长 ⇒ 零堆分配）。
struct Huffman {
    uint16_t count[16] = {0};    ///< 每个码长的计数（0..15）
    uint16_t symbol[288] = {0};  ///< 按码长与符号顺序排列的符号表
    uint32_t symbolCount = 0u;   ///< 符号表有效长度

    /// 由码长数组构造（n <= 288）。
    bool Build(const uint8_t* lengths, uint32_t n) {
        if (n > 288u) {
            return false;
        }
        for (uint32_t i = 0u; i < 16u; ++i) {
            count[i] = 0u;
        }
        for (uint32_t i = 0u; i < n; ++i) {
            const uint8_t len = lengths[i];
            if (len > 15u) {
                return false;
            }
            count[len] = static_cast<uint16_t>(count[len] + 1u);
        }
        if (static_cast<uint32_t>(count[0]) == n) {
            symbolCount = 0u;
            return true;  /* 全零长度 = 空表 */
        }
        /* 合法性：码长空间不得溢出 */
        int left = 1;
        for (int len = 1; len <= 15; ++len) {
            left <<= 1;
            left -= static_cast<int>(count[len]);
            if (left < 0) {
                return false;
            }
        }
        uint16_t offs[16] = {0};
        offs[1] = 0u;
        for (int len = 1; len < 15; ++len) {
            offs[len + 1] = static_cast<uint16_t>(offs[len] + count[len]);
        }
        symbolCount = n;
        for (uint32_t i = 0u; i < n; ++i) {
            const uint8_t len = lengths[i];
            if (len != 0u) {
                symbol[offs[len]] = static_cast<uint16_t>(i);
                offs[len] = static_cast<uint16_t>(offs[len] + 1u);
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
            const int cnt = static_cast<int>(count[len]);
            if (code - first < cnt) {
                out = static_cast<int>(symbol[static_cast<size_t>(index + (code - first))]);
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
void buildFixedTables(Huffman& lit, Huffman& dist) {
    uint8_t litLen[288];
    for (int i = 0; i < 144; ++i) litLen[i] = 8u;
    for (int i = 144; i < 256; ++i) litLen[i] = 9u;
    for (int i = 256; i < 280; ++i) litLen[i] = 7u;
    for (int i = 280; i < 288; ++i) litLen[i] = 8u;
    (void)lit.Build(litLen, 288u);

    uint8_t distLen[30];
    for (int i = 0; i < 30; ++i) distLen[i] = 5u;
    (void)dist.Build(distLen, 30u);
}

/// zlib 流解压（2 字节头 + deflate + adler32）。
///
/// @param[in]  maxOut   输出上限（防解压炸弹：超出即失败，绝不无限增长）。
/// @param[out] out      解压结果（调用方预分配 maxOut 字节）。
/// @param[out] outSize  实际解压长度。
/// @param[out] errorPos 出错时的**压缩流内**字节偏移（相对 zlib 流起点）。
/// @return true 表示成功。
bool inflateZlib(const uint8_t* data, size_t len, size_t maxOut, uint8_t* out, size_t& outSize,
                 size_t& errorPos) {
    errorPos = 0u;
    outSize = 0u;
    if (len < 2u) {
        errorPos = len;
        return false;
    }
    const uint8_t cmf = data[0];
    const uint8_t flg = data[1];
    if ((cmf & 0x0Fu) != 8u) {
        errorPos = 0u;
        return false;  /* 非 deflate */
    }
    if (((static_cast<uint32_t>(cmf) << 8) | flg) % 31u != 0u) {
        errorPos = 1u;
        return false;
    }
    if ((flg & 0x20u) != 0u) {
        errorPos = 1u;
        return false;  /* 预置字典不支持 */
    }
    BitReader br(data + 2u, len - 2u);
    size_t written = 0u;

    for (;;) {
        uint32_t last = 0u;
        uint32_t type = 0u;
        if (!br.Bits(1, last) || !br.Bits(2, type)) {
            errorPos = br.Position() + 2u;
            return false;
        }
        if (type == 0u) {
            /* stored */
            br.AlignByte();
            uint8_t hdr[4];
            if (!br.Bytes(hdr, 4u)) {
                errorPos = br.Position() + 2u;
                return false;
            }
            const uint32_t nlen = static_cast<uint32_t>(hdr[0]) | (static_cast<uint32_t>(hdr[1]) << 8);
            const uint32_t nlen2 = static_cast<uint32_t>(hdr[2]) | (static_cast<uint32_t>(hdr[3]) << 8);
            if ((nlen ^ 0xFFFFu) != nlen2) {
                errorPos = br.Position() + 2u;
                return false;
            }
            if (static_cast<size_t>(nlen) > maxOut - written) {
                errorPos = br.Position() + 2u;
                return false;  /* 超出声明尺寸算出的上限 ⇒ 解压炸弹 */
            }
            if (!br.Bytes(out + written, nlen)) {
                errorPos = br.Position() + 2u;
                return false;
            }
            written += nlen;
        } else if (type == 1u || type == 2u) {
            Huffman lit;
            Huffman dist;
            if (type == 1u) {
                buildFixedTables(lit, dist);
            } else {
                /* dynamic */
                uint32_t hlit = 0u;
                uint32_t hdist = 0u;
                uint32_t hclen = 0u;
                if (!br.Bits(5, hlit) || !br.Bits(5, hdist) || !br.Bits(4, hclen)) {
                    errorPos = br.Position() + 2u;
                    return false;
                }
                const uint32_t nlit = hlit + 257u;
                const uint32_t ndist = hdist + 1u;
                const uint32_t ncode = hclen + 4u;
                static const uint8_t kOrder[19] = {
                    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                uint8_t clen[19] = {0};
                for (uint32_t i = 0u; i < ncode; ++i) {
                    uint32_t v = 0u;
                    if (!br.Bits(3, v)) {
                        errorPos = br.Position() + 2u;
                        return false;
                    }
                    clen[kOrder[i]] = static_cast<uint8_t>(v);
                }
                Huffman codeHuff;
                if (!codeHuff.Build(clen, 19u)) {
                    errorPos = br.Position() + 2u;
                    return false;
                }
                uint8_t lengths[320] = {0};
                uint32_t i = 0u;
                const uint32_t total = nlit + ndist;
                while (i < total) {
                    int sym = 0;
                    if (!codeHuff.Decode(br, sym)) {
                        errorPos = br.Position() + 2u;
                        return false;
                    }
                    if (sym < 16) {
                        lengths[i++] = static_cast<uint8_t>(sym);
                    } else if (sym == 16) {
                        if (i == 0u) {
                            errorPos = br.Position() + 2u;
                            return false;
                        }
                        uint32_t rep = 0u;
                        if (!br.Bits(2, rep)) {
                            errorPos = br.Position() + 2u;
                            return false;
                        }
                        const uint8_t prev = lengths[i - 1u];
                        for (uint32_t k = 0u; k < rep + 3u && i < total; ++k) {
                            lengths[i++] = prev;
                        }
                    } else if (sym == 17) {
                        uint32_t rep = 0u;
                        if (!br.Bits(3, rep)) {
                            errorPos = br.Position() + 2u;
                            return false;
                        }
                        for (uint32_t k = 0u; k < rep + 3u && i < total; ++k) {
                            lengths[i++] = 0u;
                        }
                    } else {
                        uint32_t rep = 0u;
                        if (!br.Bits(7, rep)) {
                            errorPos = br.Position() + 2u;
                            return false;
                        }
                        for (uint32_t k = 0u; k < rep + 11u && i < total; ++k) {
                            lengths[i++] = 0u;
                        }
                    }
                }
                if (!lit.Build(lengths, nlit) || !dist.Build(lengths + nlit, ndist)) {
                    errorPos = br.Position() + 2u;
                    return false;
                }
            }

            for (;;) {
                int sym = 0;
                if (!lit.Decode(br, sym)) {
                    errorPos = br.Position() + 2u;
                    return false;
                }
                if (sym < 256) {
                    if (written >= maxOut) {
                        errorPos = br.Position() + 2u;
                        return false;  /* 超出上限 ⇒ 解压炸弹 */
                    }
                    out[written++] = static_cast<uint8_t>(sym);
                    continue;
                }
                if (sym == 256) {
                    break;
                }
                const int li = sym - 257;
                if (li >= 29) {
                    errorPos = br.Position() + 2u;
                    return false;
                }
                uint32_t extra = 0u;
                if (kLengthExtra[li] > 0u && !br.Bits(kLengthExtra[li], extra)) {
                    errorPos = br.Position() + 2u;
                    return false;
                }
                const size_t length = static_cast<size_t>(kLengthBase[li]) + extra;

                int dsym = 0;
                if (!dist.Decode(br, dsym)) {
                    errorPos = br.Position() + 2u;
                    return false;
                }
                if (dsym >= 30) {
                    errorPos = br.Position() + 2u;
                    return false;
                }
                uint32_t dextra = 0u;
                if (kDistExtra[dsym] > 0u && !br.Bits(kDistExtra[dsym], dextra)) {
                    errorPos = br.Position() + 2u;
                    return false;
                }
                const size_t distance = static_cast<size_t>(kDistBase[dsym]) + dextra;
                if (distance > written) {
                    errorPos = br.Position() + 2u;
                    return false;
                }
                if (length > maxOut - written) {
                    errorPos = br.Position() + 2u;
                    return false;  /* 超出上限 ⇒ 解压炸弹 */
                }
                size_t src = written - distance;
                for (size_t k = 0u; k < length; ++k) {
                    out[written++] = out[src + k];
                }
            }
        } else {
            errorPos = br.Position() + 2u;
            return false;
        }
        if (last != 0u) {
            break;
        }
    }

    /* zlib 尾部：adler32（4 字节，大端）⇒ 校验数据完整性 */
    br.AlignByte();
    const size_t adlerPos = br.Position();
    if (adlerPos + 4u > len) {
        errorPos = adlerPos;
        return false;
    }
    const uint32_t expect = (static_cast<uint32_t>(data[2u + adlerPos]) << 24) |
                            (static_cast<uint32_t>(data[3u + adlerPos]) << 16) |
                            (static_cast<uint32_t>(data[4u + adlerPos]) << 8) |
                            static_cast<uint32_t>(data[5u + adlerPos]);
    uint32_t a = 1u;
    uint32_t b = 0u;
    adler32Update(a, b, out, written);
    if (((b << 16) | a) != expect) {
        errorPos = adlerPos;
        return false;
    }
    outSize = written;
    return true;
}

/* ── PNG 容器 ──────────────────────────────────────────────────────────── */

/// PNG 签名（8 字节）。
const uint8_t kPngSignature[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};

/// 色彩类型。
constexpr uint8_t kColorGray = 0u;
constexpr uint8_t kColorRgb = 2u;
constexpr uint8_t kColorPalette = 3u;
constexpr uint8_t kColorGrayAlpha = 4u;
constexpr uint8_t kColorRgba = 6u;

/// Adam7 隔行的七趟（起始 x / 起始 y / 步长 x / 步长 y）。
const uint32_t kAdam7[7][4] = {
    {0u, 0u, 8u, 8u}, {4u, 0u, 8u, 8u}, {0u, 4u, 4u, 8u}, {2u, 0u, 4u, 4u},
    {0u, 2u, 2u, 4u}, {1u, 0u, 2u, 2u}, {0u, 1u, 1u, 2u},
};

/// 大端读 32 位。
uint32_t readU32be(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

/// PNG 头部（IHDR）解析结果。
struct PngHeader {
    uint32_t width = 0u;         ///< 宽（像素）
    uint32_t height = 0u;        ///< 高（像素）
    uint8_t  bitDepth = 0u;      ///< 位深
    uint8_t  colorType = 0u;     ///< 色彩类型
    uint8_t  compression = 0u;   ///< 压缩方式（必须为 0）
    uint8_t  filterMethod = 0u;  ///< 滤波方式（必须为 0）
    uint8_t  interlace = 0u;     ///< 隔行方式（0 = 无，1 = Adam7）
    uint32_t channels = 0u;      ///< 每像素通道数
    uint32_t bitsPerPixel = 0u;  ///< 每像素位数
};

/// PNG 容器解析结果（第一遍：只读，零分配）。
struct PngContainer {
    PngHeader header;
    size_t    idatBytes = 0u;    ///< 全部 IDAT 数据总长
    size_t    idatDataStart = 0u;///< 首个 IDAT 数据区在文件内的偏移
    bool      sawIend = false;   ///< 是否见到 IEND
    bool      hasPalette = false;///< 是否见到 PLTE
    bool      hasTrns = false;   ///< 是否见到 tRNS
    uint8_t   palette[768] = {0};///< PLTE 内容（RGB 三元组）
    uint32_t  paletteCount = 0u; ///< 调色板条目数
    uint8_t   trns[256] = {0};   ///< tRNS 内容（调色板 alpha）
    uint32_t  trnsCount = 0u;    ///< tRNS 有效长度
    uint16_t  trnsGray = 0u;     ///< 灰度透明色键（16 位样本值）
    uint16_t  trnsRgb[3] = {0u, 0u, 0u};  ///< 真彩透明色键（3 个 16 位样本值）
};

/// 记录失败诊断（chunk 级：文件内绝对偏移）。
XgStatus failAt(XgI_DrawPngDiag* diag, XgI_DrawPngError error, size_t fileOffset,
                 XgStatus status) {
    if (diag != nullptr) {
        diag->error = error;
        diag->fileOffset = fileOffset;
        diag->streamOffset = 0u;
        diag->inStream = false;
    }
    return status;
}

/// 记录失败诊断（压缩流级：流内偏移 + 换算出的文件内位置）。
XgStatus failInStream(XgI_DrawPngDiag* diag, XgI_DrawPngError error, size_t idatDataStart,
                      size_t streamOffset, XgStatus status) {
    if (diag != nullptr) {
        diag->error = error;
        diag->fileOffset = idatDataStart + streamOffset;
        diag->streamOffset = streamOffset;
        diag->inStream = true;
    }
    return status;
}

/// 校验色彩类型与位深的组合，并填出通道数与每像素位数。
///
/// @return true 表示支持；false 表示**不支持**（调用方回 XG_UNSUPPORTED）。
bool describeColorType(PngHeader& header) {
    switch (header.colorType) {
        case kColorGray:
            if (header.bitDepth != 1u && header.bitDepth != 2u && header.bitDepth != 4u &&
                header.bitDepth != 8u && header.bitDepth != 16u) {
                return false;
            }
            header.channels = 1u;
            break;
        case kColorRgb:
            if (header.bitDepth != 8u && header.bitDepth != 16u) {
                return false;
            }
            header.channels = 3u;
            break;
        case kColorPalette:
            if (header.bitDepth != 1u && header.bitDepth != 2u && header.bitDepth != 4u &&
                header.bitDepth != 8u) {
                return false;  /* 调色板最多 8 位（16 位调色板不是合法 PNG） */
            }
            header.channels = 1u;
            break;
        case kColorGrayAlpha:
            if (header.bitDepth != 8u && header.bitDepth != 16u) {
                return false;
            }
            header.channels = 2u;
            break;
        case kColorRgba:
            if (header.bitDepth != 8u && header.bitDepth != 16u) {
                return false;
            }
            header.channels = 4u;
            break;
        default:
            return false;  /* 未知色彩类型 */
    }
    header.bitsPerPixel = header.channels * header.bitDepth;
    return true;
}

/// 遍历 chunk：校验结构与 CRC32；解析 IHDR/PLTE/tRNS（可选），拷贝 IDAT（可选）。
///
/// @param[in]  data       输入字节。
/// @param[in]  size       输入字节数。
/// @param[out] container  容器解析结果（可为 NULL ⇒ 只做结构校验与 IDAT 拷贝）。
/// @param[out] idatOut    IDAT 数据缓冲（可为 NULL ⇒ 不拷贝）。
/// @param[in]  idatCap    idatOut 的容量。
/// @param[out] idatWritten 已拷贝的 IDAT 字节数。
/// @param[out] outDiag    失败诊断。
/// @return XgStatus 成功返回 XG_OK。
XgStatus walkChunks(const uint8_t* data, size_t size, PngContainer* container, uint8_t* idatOut,
                    size_t idatCap, size_t* idatWritten, XgI_DrawPngDiag* outDiag) {
    size_t pos = 8u;
    size_t written = 0u;
    bool sawIhdr = false;

    while (pos < size) {
        if (size - pos < 12u) {
            return failAt(outDiag, XG_I_DRAW_PNG_TRUNCATED, pos, XG_DRAW_IMAGE_DECODE);
        }
        const uint32_t length = readU32be(data + pos);
        const size_t total = 12u + static_cast<size_t>(length);
        if (size - pos < total) {
            return failAt(outDiag, XG_I_DRAW_PNG_TRUNCATED, pos, XG_DRAW_IMAGE_DECODE);
        }
        const uint8_t* type = data + pos + 4u;
        const uint8_t* body = data + pos + 8u;
        const uint32_t crcStored = readU32be(data + pos + 8u + length);
        if (crc32(type, 4u + static_cast<size_t>(length)) != crcStored) {
            return failAt(outDiag, XG_I_DRAW_PNG_CRC_MISMATCH, pos + 8u + length,
                          XG_DRAW_IMAGE_DECODE);
        }

        if (memcmp(type, "IHDR", 4u) == 0) {
            if (!sawIhdr && pos != 8u) {
                return failAt(outDiag, XG_I_DRAW_PNG_BAD_HEADER, pos, XG_DRAW_IMAGE_DECODE);
            }
            if (length != 13u) {
                return failAt(outDiag, XG_I_DRAW_PNG_BAD_HEADER, pos, XG_DRAW_IMAGE_DECODE);
            }
            if (sawIhdr) {
                return failAt(outDiag, XG_I_DRAW_PNG_BAD_HEADER, pos, XG_DRAW_IMAGE_DECODE);
            }
            sawIhdr = true;
            if (container != nullptr) {
                container->header.width = readU32be(body);
                container->header.height = readU32be(body + 4u);
                container->header.bitDepth = body[8];
                container->header.colorType = body[9];
                container->header.compression = body[10];
                container->header.filterMethod = body[11];
                container->header.interlace = body[12];
            }
        } else if (memcmp(type, "PLTE", 4u) == 0) {
            if (length % 3u != 0u || length > 768u) {
                return failAt(outDiag, XG_I_DRAW_PNG_BAD_CHUNK, pos, XG_DRAW_IMAGE_DECODE);
            }
            if (container != nullptr) {
                container->hasPalette = true;
                container->paletteCount = length / 3u;
                memcpy(container->palette, body, length);
            }
        } else if (memcmp(type, "tRNS", 4u) == 0) {
            if (container != nullptr) {
                const uint8_t colorType = container->header.colorType;
                if (colorType == kColorPalette) {
                    if (length > 256u) {
                        return failAt(outDiag, XG_I_DRAW_PNG_BAD_CHUNK, pos, XG_DRAW_IMAGE_DECODE);
                    }
                    container->hasTrns = true;
                    container->trnsCount = length;
                    memcpy(container->trns, body, length);
                } else if (colorType == kColorGray) {
                    if (length != 2u) {
                        return failAt(outDiag, XG_I_DRAW_PNG_BAD_CHUNK, pos, XG_DRAW_IMAGE_DECODE);
                    }
                    container->hasTrns = true;
                    container->trnsGray = static_cast<uint16_t>((static_cast<uint32_t>(body[0]) << 8) |
                                                               body[1]);
                } else if (colorType == kColorRgb) {
                    if (length != 6u) {
                        return failAt(outDiag, XG_I_DRAW_PNG_BAD_CHUNK, pos, XG_DRAW_IMAGE_DECODE);
                    }
                    container->hasTrns = true;
                    for (uint32_t i = 0u; i < 3u; ++i) {
                        container->trnsRgb[i] = static_cast<uint16_t>(
                            (static_cast<uint32_t>(body[i * 2u]) << 8) | body[i * 2u + 1u]);
                    }
                }
                /* 色彩类型 4/6 不允许 tRNS ⇒ 忽略 */
            }
        } else if (memcmp(type, "IDAT", 4u) == 0) {
            if (idatOut != nullptr) {
                if (written > idatCap || static_cast<size_t>(length) > idatCap - written) {
                    return failAt(outDiag, XG_I_DRAW_PNG_BAD_CHUNK, pos, XG_DRAW_IMAGE_DECODE);
                }
                memcpy(idatOut + written, body, length);
                written += length;
                if (idatWritten != nullptr) {
                    *idatWritten = written;
                }
            }
            if (container != nullptr) {
                if (container->idatBytes == 0u) {
                    container->idatDataStart = pos + 8u;
                }
                container->idatBytes += length;
            }
        } else if (memcmp(type, "acTL", 4u) == 0) {
            /* APNG：明确不支持（不猜、不近似） */
            return failAt(outDiag, XG_I_DRAW_PNG_UNSUPPORTED, pos, XG_UNSUPPORTED);
        } else if (memcmp(type, "IEND", 4u) == 0) {
            if (length != 0u) {
                return failAt(outDiag, XG_I_DRAW_PNG_BAD_CHUNK, pos, XG_DRAW_IMAGE_DECODE);
            }
            if (container != nullptr) {
                container->sawIend = true;
            }
            return XG_OK;
        }
        /* 其它 chunk（gAMA/sRGB/iCCP/tEXt/…）⇒ 识别并忽略（但 CRC 仍校验） */
        pos += total;
    }
    return failAt(outDiag, XG_I_DRAW_PNG_TRUNCATED, pos, XG_DRAW_IMAGE_DECODE);
}

/// PNG 容器解析（签名 + chunk 结构 + CRC + 头部合法性）。**零分配**。
XgStatus parseContainer(const uint8_t* data, size_t size, PngContainer& container,
                        XgI_DrawPngDiag* diag) {
    if (size < 8u) {
        return failAt(diag, XG_I_DRAW_PNG_TRUNCATED, size, XG_DRAW_IMAGE_DECODE);
    }
    if (memcmp(data, kPngSignature, 8u) != 0) {
        if (memcmp(data, "CgBI", 4u) == 0) {
            return failAt(diag, XG_I_DRAW_PNG_UNSUPPORTED, 0u, XG_UNSUPPORTED);
        }
        return failAt(diag, XG_I_DRAW_PNG_BAD_SIGNATURE, 0u, XG_DRAW_IMAGE_DECODE);
    }
    const XgStatus st = walkChunks(data, size, &container, nullptr, 0u, nullptr, diag);
    if (st != XG_OK) {
        return st;
    }
    if (!container.sawIend) {
        return failAt(diag, XG_I_DRAW_PNG_TRUNCATED, size, XG_DRAW_IMAGE_DECODE);
    }
    if (container.header.width == 0u || container.header.height == 0u) {
        return failAt(diag, XG_I_DRAW_PNG_BAD_HEADER, 8u, XG_DRAW_IMAGE_DECODE);
    }
    if (container.header.compression != 0u || container.header.filterMethod != 0u) {
        return failAt(diag, XG_I_DRAW_PNG_UNSUPPORTED, 8u, XG_UNSUPPORTED);
    }
    if (container.header.interlace > 1u) {
        return failAt(diag, XG_I_DRAW_PNG_UNSUPPORTED, 8u, XG_UNSUPPORTED);
    }
    if (!describeColorType(container.header)) {
        return failAt(diag, XG_I_DRAW_PNG_UNSUPPORTED, 8u, XG_UNSUPPORTED);
    }
    if (container.header.colorType == kColorPalette && !container.hasPalette) {
        return failAt(diag, XG_I_DRAW_PNG_BAD_HEADER, 8u, XG_DRAW_IMAGE_DECODE);
    }
    return XG_OK;
}

/// 图像是否有 alpha 通道（源格式层面）。
bool containerHasAlpha(const PngContainer& container) {
    if (container.header.colorType == kColorPalette) {
        return container.hasTrns;
    }
    if (container.header.colorType == kColorGrayAlpha || container.header.colorType == kColorRgba) {
        return true;
    }
    return container.hasTrns;  /* 灰度/真彩的透明色键 */
}

/// 一行的像素数据字节数（滤波前）。
uint64_t rowByteCount(uint32_t width, uint32_t bitsPerPixel) {
    return (static_cast<uint64_t>(width) * static_cast<uint64_t>(bitsPerPixel) + 7u) / 8u;
}

/// 原始字节数（隔行与非隔行）；**溢出返回 false**（尺寸被声明得极大时必须拒）。
///
/// @param[in]  header PNG 头部。
/// @param[out] out    原始字节数。
/// @return true 表示可算（未溢出）。
bool computeRawSize(const PngHeader& header, uint64_t& out) {
    uint64_t total = 0u;
    const uint32_t passes = (header.interlace == 0u) ? 1u : 7u;
    for (uint32_t pass = 0u; pass < passes; ++pass) {
        uint32_t passWidth = header.width;
        uint32_t passHeight = header.height;
        if (header.interlace != 0u) {
            const uint32_t xStart = kAdam7[pass][0];
            const uint32_t yStart = kAdam7[pass][1];
            const uint32_t xStep = kAdam7[pass][2];
            const uint32_t yStep = kAdam7[pass][3];
            passWidth = (header.width > xStart) ? ((header.width - xStart + xStep - 1u) / xStep) : 0u;
            passHeight = (header.height > yStart) ? ((header.height - yStart + yStep - 1u) / yStep) : 0u;
        }
        if (passWidth == 0u || passHeight == 0u) {
            continue;
        }
        const uint64_t rb = rowByteCount(passWidth, header.bitsPerPixel);
        const uint64_t ph = static_cast<uint64_t>(passHeight);
        if (rb > (UINT64_MAX - ph) / ph) {
            return false;  /* 尺寸声明极大 ⇒ 溢出 */
        }
        const uint64_t add = (rb + 1u) * ph;
        if (total > UINT64_MAX - add) {
            return false;
        }
        total += add;
    }
    out = total;
    return true;
}

/// 取一行中第 index 个样本的原始值（0..65535；未做 8 bit 缩放）。
uint32_t readSample(const uint8_t* row, uint32_t index, uint8_t bitDepth) {
    if (bitDepth == 16u) {
        return (static_cast<uint32_t>(row[index * 2u]) << 8) | row[index * 2u + 1u];
    }
    if (bitDepth == 8u) {
        return row[index];
    }
    const uint32_t perByte = 8u / static_cast<uint32_t>(bitDepth);
    const uint32_t byteIndex = index / perByte;
    const uint32_t shift = 8u - static_cast<uint32_t>(bitDepth) * (index % perByte + 1u);
    const uint32_t mask = (1u << static_cast<uint32_t>(bitDepth)) - 1u;
    return (static_cast<uint32_t>(row[byteIndex]) >> shift) & mask;
}

/// 样本值 → 8 bit（16 位取高字节；1/2/4 位按满量程缩放）。
uint8_t scaleTo8(uint32_t value, uint8_t bitDepth) {
    if (bitDepth == 16u) {
        return static_cast<uint8_t>(value >> 8);
    }
    if (bitDepth == 8u) {
        return static_cast<uint8_t>(value);
    }
    const uint32_t maxValue = (1u << static_cast<uint32_t>(bitDepth)) - 1u;
    return static_cast<uint8_t>((value * 255u + maxValue / 2u) / maxValue);
}

/// PNG 滤波器反转（就地）：None / Sub / Up / Average / Paeth。
void unfilterRow(uint8_t filter, uint8_t* cur, const uint8_t* prev, uint32_t bpp, size_t len) {
    switch (filter) {
        case 0u:
            break;
        case 1u:
            for (size_t i = bpp; i < len; ++i) {
                cur[i] = static_cast<uint8_t>(cur[i] + cur[i - bpp]);
            }
            break;
        case 2u:
            if (prev != nullptr) {
                for (size_t i = 0u; i < len; ++i) {
                    cur[i] = static_cast<uint8_t>(cur[i] + prev[i]);
                }
            }
            break;
        case 3u:
            for (size_t i = 0u; i < len; ++i) {
                const uint32_t a = (i >= bpp) ? cur[i - bpp] : 0u;
                const uint32_t b = (prev != nullptr) ? prev[i] : 0u;
                cur[i] = static_cast<uint8_t>(cur[i] + ((a + b) >> 1));
            }
            break;
        case 4u:
            for (size_t i = 0u; i < len; ++i) {
                const int32_t a = (i >= bpp) ? cur[i - bpp] : 0;
                const int32_t b = (prev != nullptr) ? prev[i] : 0;
                const int32_t c = (prev != nullptr && i >= bpp) ? prev[i - bpp] : 0;
                const int32_t p = a + b - c;
                const int32_t pa = (p > a) ? (p - a) : (a - p);
                const int32_t pb = (p > b) ? (p - b) : (b - p);
                const int32_t pc = (p > c) ? (p - c) : (c - p);
                int32_t pred = a;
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

/// 把一行样本转成直通 RGBA8。
///
/// @param[in]  container PNG 容器（调色板 / 透明色键）。
/// @param[in]  header   PNG 头部。
/// @param[in]  samples  该行的样本数据。
/// @param[in]  count    该行的像素数。
/// @param[in]  destX    目标起始 x。
/// @param[in]  destY    目标行 y。
/// @param[in]  xStep    目标 x 步长（隔行用；非隔行为 1）。
/// @param[out] outPixels 目标像素缓冲。
/// @param[in]  stride   目标行跨度（字节）。
/// @return XgStatus 成功返回 XG_OK；调色板索引越界返回 XG_DRAW_IMAGE_DECODE。
XgStatus convertSamples(const PngContainer& container, const PngHeader& header,
                        const uint8_t* samples, uint32_t count, uint32_t destX, uint32_t destY,
                        uint32_t xStep, uint8_t* outPixels, int32_t stride) {
    for (uint32_t i = 0u; i < count; ++i) {
        const uint32_t x = destX + i * xStep;
        uint8_t* px = outPixels + static_cast<ptrdiff_t>(destY) * stride +
                      static_cast<ptrdiff_t>(x) * 4;
        uint8_t r = static_cast<uint8_t>(0u);
        uint8_t g = static_cast<uint8_t>(0u);
        uint8_t b = static_cast<uint8_t>(0u);
        uint8_t a = static_cast<uint8_t>(255u);
        switch (header.colorType) {
            case kColorGray: {
                const uint32_t raw = readSample(samples, i, header.bitDepth);
                const uint8_t v = scaleTo8(raw, header.bitDepth);
                r = v;
                g = v;
                b = v;
                if (container.hasTrns) {
                    const uint32_t mask = (header.bitDepth >= 16u)
                                              ? 0xFFFFu
                                              : ((1u << static_cast<uint32_t>(header.bitDepth)) - 1u);
                    if (raw == (static_cast<uint32_t>(container.trnsGray) & mask)) {
                        a = 0u;
                    }
                }
                break;
            }
            case kColorRgb: {
                const uint32_t rawR = readSample(samples, i * 3u, header.bitDepth);
                const uint32_t rawG = readSample(samples, i * 3u + 1u, header.bitDepth);
                const uint32_t rawB = readSample(samples, i * 3u + 2u, header.bitDepth);
                r = scaleTo8(rawR, header.bitDepth);
                g = scaleTo8(rawG, header.bitDepth);
                b = scaleTo8(rawB, header.bitDepth);
                if (container.hasTrns) {
                    const uint32_t mask = (header.bitDepth >= 16u)
                                              ? 0xFFFFu
                                              : ((1u << static_cast<uint32_t>(header.bitDepth)) - 1u);
                    if (rawR == (static_cast<uint32_t>(container.trnsRgb[0]) & mask) &&
                        rawG == (static_cast<uint32_t>(container.trnsRgb[1]) & mask) &&
                        rawB == (static_cast<uint32_t>(container.trnsRgb[2]) & mask)) {
                        a = 0u;
                    }
                }
                break;
            }
            case kColorPalette: {
                const uint32_t index = readSample(samples, i, header.bitDepth);
                if (index >= container.paletteCount) {
                    return XG_DRAW_IMAGE_DECODE;  /* 索引越界 ⇒ 拒绝而非截断 */
                }
                r = container.palette[index * 3u];
                g = container.palette[index * 3u + 1u];
                b = container.palette[index * 3u + 2u];
                a = (index < container.trnsCount)
                        ? container.trns[index]
                        : static_cast<uint8_t>(255u);
                break;
            }
            case kColorGrayAlpha: {
                const uint32_t raw = readSample(samples, i * 2u, header.bitDepth);
                const uint32_t rawA = readSample(samples, i * 2u + 1u, header.bitDepth);
                const uint8_t v = scaleTo8(raw, header.bitDepth);
                r = v;
                g = v;
                b = v;
                a = scaleTo8(rawA, header.bitDepth);
                break;
            }
            case kColorRgba: {
                r = scaleTo8(readSample(samples, i * 4u, header.bitDepth), header.bitDepth);
                g = scaleTo8(readSample(samples, i * 4u + 1u, header.bitDepth), header.bitDepth);
                b = scaleTo8(readSample(samples, i * 4u + 2u, header.bitDepth), header.bitDepth);
                a = scaleTo8(readSample(samples, i * 4u + 3u, header.bitDepth), header.bitDepth);
                break;
            }
            default:
                return XG_UNSUPPORTED;
        }
        px[0] = r;
        px[1] = g;
        px[2] = b;
        px[3] = a;
    }
    return XG_OK;
}

/// 把解滤波后的原始数据转成直通 RGBA8（非隔行 / Adam7 两种）。
///
/// @param[in]  raw       原始数据（含每行的滤波字节）。
/// @param[in]  rawSize   原始数据长度。
/// @param[out] outPixels 目标像素缓冲。
/// @param[in]  stride    目标行跨度（字节）。
/// @return XgStatus 成功返回 XG_OK。
XgStatus rawToPixels(const PngContainer& container, const uint8_t* raw, size_t rawSize,
                      uint8_t* outPixels, int32_t stride) {
    const PngHeader& header = container.header;
    const uint32_t bpp = (header.bitsPerPixel + 7u) / 8u;
    size_t offset = 0u;

    if (header.interlace == 0u) {
        const size_t rowBytes = static_cast<size_t>(rowByteCount(header.width, header.bitsPerPixel));
        for (uint32_t y = 0u; y < header.height; ++y) {
            if (offset + 1u + rowBytes > rawSize) {
                return XG_DRAW_IMAGE_DECODE;
            }
            const uint8_t filter = raw[offset];
            if (filter > 4u) {
                return XG_DRAW_IMAGE_DECODE;
            }
            uint8_t* cur = const_cast<uint8_t*>(raw) + offset + 1u;
            const uint8_t* prev = (y > 0u) ? (raw + offset - rowBytes) : nullptr;
            unfilterRow(filter, cur, prev, bpp, rowBytes);
            const XgStatus st = convertSamples(container, header, cur, header.width, 0u, y, 1u,
                                               outPixels, stride);
            if (st != XG_OK) {
                return st;
            }
            offset += 1u + rowBytes;
        }
        return XG_OK;
    }

    for (uint32_t pass = 0u; pass < 7u; ++pass) {
        const uint32_t xStart = kAdam7[pass][0];
        const uint32_t yStart = kAdam7[pass][1];
        const uint32_t xStep = kAdam7[pass][2];
        const uint32_t yStep = kAdam7[pass][3];
        const uint32_t passWidth = (header.width > xStart) ? ((header.width - xStart + xStep - 1u) / xStep)
                                                           : 0u;
        const uint32_t passHeight = (header.height > yStart)
                                        ? ((header.height - yStart + yStep - 1u) / yStep)
                                        : 0u;
        if (passWidth == 0u || passHeight == 0u) {
            continue;
        }
        const size_t rowBytes = static_cast<size_t>(rowByteCount(passWidth, header.bitsPerPixel));
        for (uint32_t row = 0u; row < passHeight; ++row) {
            if (offset + 1u + rowBytes > rawSize) {
                return XG_DRAW_IMAGE_DECODE;
            }
            const uint8_t filter = raw[offset];
            if (filter > 4u) {
                return XG_DRAW_IMAGE_DECODE;
            }
            uint8_t* cur = const_cast<uint8_t*>(raw) + offset + 1u;
            const uint8_t* prev = (row > 0u) ? (raw + offset - rowBytes) : nullptr;
            unfilterRow(filter, cur, prev, bpp, rowBytes);
            const XgStatus st = convertSamples(container, header, cur, passWidth, xStart,
                                               yStart + row * yStep, xStep, outPixels, stride);
            if (st != XG_OK) {
                return st;
            }
            offset += 1u + rowBytes;
        }
    }
    return XG_OK;
}

}  // namespace

/* ── 层内导出 ──────────────────────────────────────────────────────────── */

extern "C" {

XgStatus XgI_DrawPng_Probe(const void* data, size_t size, XgImageFormat* outFormat) {
    if (data == nullptr || outFormat == nullptr) {
        return XG_BAD_PARAM;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    if (size < 8u) {
        return XG_DRAW_IMAGE_DECODE;
    }
    if (memcmp(p, kPngSignature, 8u) != 0) {
        if (memcmp(p, "CgBI", 4u) == 0) {
            return XG_UNSUPPORTED;  /* 明确不支持（Apple 变体） */
        }
        return XG_DRAW_IMAGE_DECODE;
    }
    *outFormat = XG_IMAGE_FORMAT_PNG;
    return XG_OK;
}

XgStatus XgI_DrawPng_DecodeHeader(const void* data, size_t size, XgImageInfo* outInfo,
                                   XgI_DrawPngDiag* outDiag) {
    if (data == nullptr || outInfo == nullptr) {
        return XG_BAD_PARAM;
    }
    PngContainer container;
    const XgStatus st = parseContainer(static_cast<const uint8_t*>(data), size, container, outDiag);
    if (st != XG_OK) {
        return st;
    }
    outInfo->width = container.header.width;
    outInfo->height = container.header.height;
    outInfo->format = XG_IMAGE_FORMAT_PNG;
    outInfo->space = XG_COLORSPACE_SRGB;
    outInfo->hasAlpha = containerHasAlpha(container);
    return XG_OK;
}

XgStatus XgI_DrawPng_Decode(const void* data, size_t size, const XgDecodeLimits* limits,
                             uint8_t* outPixels, int32_t stride, uint32_t width, uint32_t height,
                             XgI_DrawPngDiag* outDiag) {
    if (data == nullptr || outPixels == nullptr) {
        return XG_BAD_PARAM;
    }
    XgDecodeLimits lim;
    if (limits != nullptr) {
        lim = *limits;
    } else {
        (void)XgImage_AskDefaultLimits(&lim);
    }
    const uint64_t rowBytesNeeded = static_cast<uint64_t>(width) * 4u;
    if (stride < 0 || static_cast<uint64_t>(stride) < rowBytesNeeded) {
        return XG_BAD_PARAM;
    }
    if (width == 0u || height == 0u) {
        return XG_BAD_PARAM;
    }

    /* ── 闸门 1：输入字节数（任何分配之前） ── */
    if (static_cast<uint64_t>(size) > lim.maxBytes) {
        return failAt(outDiag, XG_I_DRAW_PNG_LIMIT, 0u, XG_DRAW_IMAGE_LIMIT);
    }

    /* ── 闸门 2：头部声明尺寸（先读 IHDR，不按实际数据分配） ── */
    PngContainer container;
    XgStatus st = parseContainer(static_cast<const uint8_t*>(data), size, container, outDiag);
    if (st != XG_OK) {
        return st;
    }

    /* ── 闸门 3：像素总数（64 位算，防溢出；取**文件声明**的尺寸） ── */
    const uint64_t declaredPixels =
        static_cast<uint64_t>(container.header.width) * static_cast<uint64_t>(container.header.height);
    if (declaredPixels > lim.maxPixels) {
        return failAt(outDiag, XG_I_DRAW_PNG_LIMIT, 8u, XG_DRAW_IMAGE_LIMIT);
    }

    /* ── 闸门 4：单边长度 ── */
    if (container.header.width > lim.maxDimension ||
        container.header.height > lim.maxDimension) {
        return failAt(outDiag, XG_I_DRAW_PNG_LIMIT, 8u, XG_DRAW_IMAGE_LIMIT);
    }

    /* ── 限额全部通过 ⇒ 才检查"调用方缓冲与文件声明一致"（契约检查，不是限额） ── */
    if (container.header.width != width || container.header.height != height) {
        return XG_BAD_PARAM;  /* 调用方给的缓冲与文件声明不一致 */
    }

    /* ── 全部通过 ⇒ 现在才分配 ── */
    uint64_t rawSize = 0u;
    if (!computeRawSize(container.header, rawSize)) {
        return failAt(outDiag, XG_I_DRAW_PNG_LIMIT, 8u, XG_DRAW_IMAGE_LIMIT);
    }

    ByteBuffer idat;
    ByteBuffer raw;
    if (!idat.Alloc(container.idatBytes)) {
        return XG_OOM;
    }
    if (!raw.Alloc(static_cast<size_t>(rawSize))) {
        return XG_OOM;
    }
    size_t idatWritten = 0u;
    st = walkChunks(static_cast<const uint8_t*>(data), size, nullptr, idat.data(), idat.capacity(),
                    &idatWritten, outDiag);
    if (st != XG_OK) {
        return st;
    }
    if (idatWritten != container.idatBytes) {
        return failAt(outDiag, XG_I_DRAW_PNG_BAD_CHUNK, container.idatDataStart,
                      XG_DRAW_IMAGE_DECODE);
    }

    size_t inflated = 0u;
    size_t errorPos = 0u;
    if (!inflateZlib(idat.data(), idat.capacity(), raw.capacity(), raw.data(), inflated, errorPos)) {
        return failInStream(outDiag, XG_I_DRAW_PNG_BAD_DATA, container.idatDataStart, errorPos,
                            XG_DRAW_IMAGE_DECODE);
    }
    if (inflated != raw.capacity()) {
        return failInStream(outDiag, XG_I_DRAW_PNG_TRUNCATED, container.idatDataStart, errorPos,
                            XG_DRAW_IMAGE_DECODE);
    }

    return rawToPixels(container, raw.data(), raw.capacity(), outPixels, stride);
}

XgStatus XgI_DrawPng_EncodedSize(int32_t width, int32_t height, size_t* outSize) {
    if (width <= 0 || height <= 0 || outSize == nullptr) {
        return XG_BAD_PARAM;
    }
    const uint64_t w = static_cast<uint64_t>(width);
    const uint64_t h = static_cast<uint64_t>(height);
    const uint64_t stride = w * 4u;  /* w ≤ 2^31 ⇒ 不溢出 */
    if (stride + 1u > UINT64_MAX / h) {
        return XG_OVERFLOW;
    }
    const uint64_t rawSize = h * (stride + 1u);
    const uint64_t blocks = (rawSize + 65534u) / 65535u;
    if (blocks > (UINT64_MAX - rawSize - 6u) / 5u) {
        return XG_OVERFLOW;
    }
    const uint64_t zlibSize = 2u + blocks * 5u + rawSize + 4u;
    const uint64_t total = 8u + 25u + 12u + zlibSize + 12u;
    if (total < zlibSize) {
        return XG_OVERFLOW;  /* 加法溢出 */
    }
    *outSize = static_cast<size_t>(total);
    return XG_OK;
}

XgStatus XgI_DrawPng_Encode(int32_t width, int32_t height, const uint8_t* rgba,
                             uint8_t* outBytes, size_t outCapacity, size_t* outLen) {
    if (width <= 0 || height <= 0 || rgba == nullptr || outBytes == nullptr || outLen == nullptr) {
        return XG_BAD_PARAM;
    }
    size_t need = 0u;
    const XgStatus st = XgI_DrawPng_EncodedSize(width, height, &need);
    if (st != XG_OK) {
        return st;
    }
    if (need > outCapacity) {
        return XG_OOM;
    }
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    const size_t stride = static_cast<size_t>(w) * 4u;

    memcpy(outBytes, kPngSignature, 8u);
    size_t pos = 8u;

    /* IHDR：length(4) + "IHDR"(4) + 宽高/位深/色彩类型(13) + CRC(4) */
    uint8_t ihdr[13];
    ihdr[0] = static_cast<uint8_t>((w >> 24) & 0xFFu);
    ihdr[1] = static_cast<uint8_t>((w >> 16) & 0xFFu);
    ihdr[2] = static_cast<uint8_t>((w >> 8) & 0xFFu);
    ihdr[3] = static_cast<uint8_t>(w & 0xFFu);
    ihdr[4] = static_cast<uint8_t>((h >> 24) & 0xFFu);
    ihdr[5] = static_cast<uint8_t>((h >> 16) & 0xFFu);
    ihdr[6] = static_cast<uint8_t>((h >> 8) & 0xFFu);
    ihdr[7] = static_cast<uint8_t>(h & 0xFFu);
    ihdr[8] = static_cast<uint8_t>(8u);   /* 位深 8 */
    ihdr[9] = static_cast<uint8_t>(6u);   /* 色彩类型 6（RGBA） */
    ihdr[10] = static_cast<uint8_t>(0u);  /* 压缩方式 */
    ihdr[11] = static_cast<uint8_t>(0u);  /* 滤波方式 */
    ihdr[12] = static_cast<uint8_t>(0u);  /* 非隔行 */
    outBytes[pos + 0u] = static_cast<uint8_t>(0u);
    outBytes[pos + 1u] = static_cast<uint8_t>(0u);
    outBytes[pos + 2u] = static_cast<uint8_t>(0u);
    outBytes[pos + 3u] = static_cast<uint8_t>(13u);
    memcpy(outBytes + pos + 4u, "IHDR", 4u);
    memcpy(outBytes + pos + 8u, ihdr, 13u);
    const uint32_t ihdrCrc = crc32(outBytes + pos + 4u, 17u);
    outBytes[pos + 21u] = static_cast<uint8_t>((ihdrCrc >> 24) & 0xFFu);
    outBytes[pos + 22u] = static_cast<uint8_t>((ihdrCrc >> 16) & 0xFFu);
    outBytes[pos + 23u] = static_cast<uint8_t>((ihdrCrc >> 8) & 0xFFu);
    outBytes[pos + 24u] = static_cast<uint8_t>(ihdrCrc & 0xFFu);
    pos += 25u;

    /* IDAT：length(4) + "IDAT"(4) + zlib(2 + stored 块 + adler32) + CRC(4) */
    const uint64_t rawTotal64 = static_cast<uint64_t>(h) * (stride + 1u);
    const uint64_t zlibSize = 2u + ((rawTotal64 + 65534u) / 65535u) * 5u + rawTotal64 + 4u;
    outBytes[pos + 0u] = static_cast<uint8_t>((zlibSize >> 24) & 0xFFu);
    outBytes[pos + 1u] = static_cast<uint8_t>((zlibSize >> 16) & 0xFFu);
    outBytes[pos + 2u] = static_cast<uint8_t>((zlibSize >> 8) & 0xFFu);
    outBytes[pos + 3u] = static_cast<uint8_t>(zlibSize & 0xFFu);
    memcpy(outBytes + pos + 4u, "IDAT", 4u);
    size_t zpos = pos + 8u;
    outBytes[zpos + 0u] = static_cast<uint8_t>(0x78u);  /* CM=8, CINFO=7 */
    outBytes[zpos + 1u] = static_cast<uint8_t>(0x01u);  /* FCHECK 使 (0x78<<8|0x01) % 31 == 0 */
    zpos += 2u;

    /* adler32（对原始扫描线：每行前置滤波字节 0） */
    uint32_t a = 1u;
    uint32_t b = 0u;
    const uint8_t zero = static_cast<uint8_t>(0u);
    for (uint32_t y = 0u; y < h; ++y) {
        adler32Update(a, b, &zero, 1u);
        adler32Update(a, b, rgba + static_cast<size_t>(y) * stride, stride);
    }
    const uint32_t adler = (b << 16) | a;

    /* stored deflate 块（未压缩）：块边界按 65535 字节切，可跨行 */
    size_t offset = 0u;
    const size_t rawTotal = static_cast<size_t>(rawTotal64);
    while (offset < rawTotal) {
        const size_t n = (rawTotal - offset > 65535u) ? 65535u : (rawTotal - offset);
        const bool last = (offset + n == rawTotal);
        outBytes[zpos + 0u] = static_cast<uint8_t>(last ? 1u : 0u);
        outBytes[zpos + 1u] = static_cast<uint8_t>(n & 0xFFu);
        outBytes[zpos + 2u] = static_cast<uint8_t>((n >> 8) & 0xFFu);
        const uint16_t nlen = static_cast<uint16_t>(~static_cast<uint16_t>(n));
        outBytes[zpos + 3u] = static_cast<uint8_t>(nlen & 0xFFu);
        outBytes[zpos + 4u] = static_cast<uint8_t>((nlen >> 8) & 0xFFu);
        zpos += 5u;
        size_t copied = 0u;
        while (copied < n) {
            const size_t streamPos = offset + copied;         /* 原始流内偏移 */
            const size_t y = streamPos / (stride + 1u);        /* 所在行 */
            const size_t inRow = streamPos % (stride + 1u);    /* 行内偏移（0 = 滤波字节） */
            const size_t rowLeft = (stride + 1u) - inRow;       /* 该行剩余字节 */
            const size_t take = (rowLeft < n - copied) ? rowLeft : (n - copied);
            uint8_t* dst = outBytes + zpos;
            if (inRow == 0u) {
                dst[0] = static_cast<uint8_t>(0u);  /* 行首滤波字节（None） */
                if (take > 1u) {
                    memcpy(dst + 1u, rgba + y * stride, take - 1u);
                }
            } else {
                memcpy(dst, rgba + y * stride + (inRow - 1u), take);
            }
            zpos += take;
            copied += take;
        }
        offset += n;
    }
    outBytes[zpos + 0u] = static_cast<uint8_t>((adler >> 24) & 0xFFu);
    outBytes[zpos + 1u] = static_cast<uint8_t>((adler >> 16) & 0xFFu);
    outBytes[zpos + 2u] = static_cast<uint8_t>((adler >> 8) & 0xFFu);
    outBytes[zpos + 3u] = static_cast<uint8_t>(adler & 0xFFu);
    zpos += 4u;
    const uint32_t idatCrc = crc32(outBytes + pos + 4u, 4u + static_cast<size_t>(zlibSize));
    outBytes[zpos + 0u] = static_cast<uint8_t>((idatCrc >> 24) & 0xFFu);
    outBytes[zpos + 1u] = static_cast<uint8_t>((idatCrc >> 16) & 0xFFu);
    outBytes[zpos + 2u] = static_cast<uint8_t>((idatCrc >> 8) & 0xFFu);
    outBytes[zpos + 3u] = static_cast<uint8_t>(idatCrc & 0xFFu);
    pos = zpos + 4u;

    /* IEND：length(4) + "IEND"(4) + CRC(4) */
    outBytes[pos + 0u] = static_cast<uint8_t>(0u);
    outBytes[pos + 1u] = static_cast<uint8_t>(0u);
    outBytes[pos + 2u] = static_cast<uint8_t>(0u);
    outBytes[pos + 3u] = static_cast<uint8_t>(0u);
    memcpy(outBytes + pos + 4u, "IEND", 4u);
    const uint32_t iendCrc = crc32(outBytes + pos + 4u, 4u);
    outBytes[pos + 8u] = static_cast<uint8_t>((iendCrc >> 24) & 0xFFu);
    outBytes[pos + 9u] = static_cast<uint8_t>((iendCrc >> 16) & 0xFFu);
    outBytes[pos + 10u] = static_cast<uint8_t>((iendCrc >> 8) & 0xFFu);
    outBytes[pos + 11u] = static_cast<uint8_t>(iendCrc & 0xFFu);
    pos += 12u;

    *outLen = pos;
    return XG_OK;
}

}  // extern "C"
