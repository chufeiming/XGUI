/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Decoder.cpp
 *  模块:   draw（L2 绘制与几何） / internal（图像解码器注册表与插件契约）
 *  职责:   L2 图像解码器注册表（进程级固定槽位）、内建 BMP/PNG 解码器与契约分发
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **注册表是进程级的固定槽位数组**（不做动态扩容——扩容会让已分发的实现
 *      指针失效）。新旧两套契约**共用这一张表** ⇒ 跨契约的同名查重是必要的，
 *      否则"同名两个解码器"会让选中结果依赖注册顺序。
 *
 *      **宿主插件优先于内建**：内建 BMP（无压缩，最小实现面）与 PNG（自研
 *      inflate，零第三方依赖）是**兜底**而非天花板——宿主自带同名格式的插件
 *      必须能覆盖它们。选中的解码器若认领了该格式，就用宿主的；否则用内建。
 *      JPEG 需要霍夫曼 + IDCT ⇒ **本波不实现**（属插件职责），探测到即报
 *      "格式不受支持"（XG_UNSUPPORTED，**绝不伪成功**）。
 *
 *      **内建解码器本身就是新契约的参考实现**：两者都写**直通（非预乘）
 *      RGBA8**，预乘由核心在导入侧统一完成 ⇒ 内建路径与插件路径的像素语义
 *      完全一致，不会出现"有的解码器自己预乘、有的不预乘"的双重标准。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/image、draw/internal/decoder、
 *          draw/internal/geometry、draw/internal/pngcodec
 *  导出:   XgI_DrawDecoder_*（层内）
 *  不变量: 注册表容量固定；同名唯一；解码输出恒为直通 RGBA8；失败不写主出参
 *  线程:   注册表加锁（进程级共享）；解码回调由核心串行调用
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（注册表从 Image.cpp 收敛到层内；补全新契约；
 *                    内建 BMP/PNG 改为新契约实现；预乘统一到导入侧）
 *============================================================================*/
#include "Draw/Internal/Decoder.h"

#include <string.h>

#include <chrono>
#include <mutex>

#include "XGUI/XGUI.h"

#include "Draw/Internal/Geometry.h"
#include "Draw/Internal/PngCodec.h"

namespace {

/// 解码器注册表容量（固定槽位；扩容会让已分发的实现指针失效）。
constexpr uint32_t kMaxDecoders = 16u;

/// BMP 文件头长度。
constexpr uint32_t kBmpFileHeaderSize = 14u;
/// BMP 信息头长度（BITMAPINFOHEADER）。
constexpr uint32_t kBmpInfoHeaderSize = 40u;

/// 注册表条目（新旧契约二选一）。
struct DecoderEntry {
    const XgImageDecoderVTable*  legacy = nullptr;  ///< 旧契约函数表
    const XgI_DrawDecoderVTable* modern = nullptr;  ///< 新契约函数表
    void*                         self = nullptr;    ///< 解码器自身上下文
    bool                          builtin = false;   ///< 是否内建
};

std::mutex    gDecoderMutex;
DecoderEntry  gDecoders[kMaxDecoders];
uint32_t      gDecoderCount = 0u;
bool          gBuiltinRegistered = false;

/// 条目的名字（新旧契约统一取名 ⇒ 跨契约查重）。
const char* entryName(const DecoderEntry& entry) {
    return (entry.modern != nullptr) ? entry.modern->name : entry.legacy->name;
}

/// 小端读 16 位。
uint16_t readU16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8));
}

/// 小端读 32 位。
uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

/// 小端读有符号 32 位。
int32_t readS32(const uint8_t* p) {
    const uint32_t v = readU32(p);
    int32_t sv = 0;
    memcpy(&sv, &v, sizeof(sv));
    return sv;
}

/// JPEG 魔数（SOI + 标记 0xFF）：本波**不实现** JPEG。
///
/// @param[in] data 输入字节。
/// @param[in] size 输入字节数。
/// @return true 表示"这是 JPEG"（⇒ 调用方应报明确的『不支持』，绝不伪成功）。
bool looksLikeJpeg(const void* data, size_t size) {
    if (data == nullptr || size < 3u) {
        return false;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    return p[0] == 0xFFu && p[1] == 0xD8u && p[2] == 0xFFu;
}

/* ── 内建 BMP 解码器（新契约实现） ────────────────────────────────────────
 * BMP 是零依赖即可正确解码的最简格式：文件头 + 信息头 + 裸像素。
 * 输出为**直通（非预乘）RGBA8**（与 PNG 内建一致 ⇒ 预乘统一在导入侧）。
 * ---------------------------------------------------------------------- */

XgStatus bmpProbe(void* self, const void* data, size_t size, XgImageFormat* outFormat) {
    (void)self;
    if (data == nullptr || outFormat == nullptr) {
        return XG_BAD_PARAM;
    }
    if (size < kBmpFileHeaderSize) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    if (p[0] != 0x42u || p[1] != 0x4Du) {  /* 'B' 'M' */
        return XG_DRAW_IMAGE_DECODE;
    }
    *outFormat = XG_IMAGE_FORMAT_BMP;
    return XG_OK;
}

XgStatus bmpDecodeHeader(void* self, const void* data, size_t size, XgImageInfo* outInfo) {
    (void)self;
    if (data == nullptr || outInfo == nullptr) {
        return XG_BAD_PARAM;
    }
    if (size < kBmpFileHeaderSize + kBmpInfoHeaderSize) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    if (p[0] != 0x42u || p[1] != 0x4Du) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const uint32_t infoSize = readU32(p + 14);
    if (infoSize < kBmpInfoHeaderSize) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const int32_t width = readS32(p + 18);
    const int32_t height = readS32(p + 22);
    const uint16_t planes = readU16(p + 26);
    const uint16_t bits = readU16(p + 28);
    const uint32_t compression = readU32(p + 30);
    if (planes != 1u || compression != 0u) {
        return XG_DRAW_IMAGE_DECODE;  /* 只支持未压缩的真彩色 */
    }
    if (bits != 24u && bits != 32u) {
        return XG_DRAW_IMAGE_DECODE;
    }
    if (width <= 0 || height == 0) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const uint32_t absHeight = (height < 0) ? static_cast<uint32_t>(-height) : static_cast<uint32_t>(height);
    outInfo->width = static_cast<uint32_t>(width);
    outInfo->height = absHeight;
    outInfo->format = XG_IMAGE_FORMAT_BMP;
    outInfo->space = XG_COLORSPACE_SRGB;
    outInfo->hasAlpha = (bits == 32u);
    return XG_OK;
}

XgStatus bmpDecode(void* self, const void* data, size_t size, const XgDecodeLimits* limits,
                   const XgI_DrawDecodeTarget* target, XgI_DrawDecoderDiag* outDiag) {
    (void)self;
    if (data == nullptr || target == nullptr || target->pixels == nullptr) {
        return XG_BAD_PARAM;
    }
    if (size < kBmpFileHeaderSize + kBmpInfoHeaderSize) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    const uint32_t infoSize = readU32(p + 14);
    const int32_t width = readS32(p + 18);
    const int32_t height = readS32(p + 22);
    const uint16_t bits = readU16(p + 28);
    const uint32_t offset = readU32(p + 10);
    const uint32_t absHeight =
        (height < 0) ? static_cast<uint32_t>(-height) : static_cast<uint32_t>(height);
    const uint32_t bytesPerPixel = (bits == 32u) ? 4u : 3u;
    /* 行跨度按 **位** 计算再对齐到 4 字节（BMP 规范：(width·bpp + 31)/32·4） */
    const uint32_t rowBytes =
        ((static_cast<uint32_t>(width) * static_cast<uint32_t>(bits) + 31u) / 32u) * 4u;

    /* 边界与限额二次校验：解码前再确认一次，防止头部与实际数据不一致 */
    if (size < kBmpFileHeaderSize + infoSize) {
        return XG_DRAW_IMAGE_DECODE;
    }
    if (static_cast<uint64_t>(offset) + static_cast<uint64_t>(rowBytes) * absHeight > size) {
        return XG_DRAW_IMAGE_DECODE;
    }
    if (limits != nullptr) {
        const uint64_t pixels = static_cast<uint64_t>(width) * absHeight;
        if (pixels > limits->maxPixels || static_cast<uint32_t>(width) > limits->maxDimension ||
            absHeight > limits->maxDimension) {
            return XG_DRAW_IMAGE_LIMIT;
        }
    }
    /* 调用方缓冲必须容得下声明的尺寸（契约检查，不是限额） */
    if (static_cast<uint32_t>(width) > target->width || absHeight > target->height) {
        return XG_BAD_PARAM;
    }
    if (target->stride < 0 ||
        static_cast<uint64_t>(target->stride) < static_cast<uint64_t>(width) * 4u) {
        return XG_BAD_PARAM;
    }

    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    const bool topDown = (height < 0);
    for (uint32_t row = 0; row < absHeight; ++row) {
        if (limits != nullptr && limits->maxTimeMs > 0u && (row & 0x3Fu) == 0u) {
            const auto elapsed = std::chrono::steady_clock::now() - start;
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
            if (ms > static_cast<int64_t>(limits->maxTimeMs)) {
                return XG_TIMEOUT;
            }
        }
        const uint32_t srcRow = topDown ? row : (absHeight - 1u - row);
        const uint8_t* srcRowPtr = p + offset + static_cast<size_t>(rowBytes) * srcRow;
        uint8_t* dstRow = target->pixels + static_cast<ptrdiff_t>(row) * target->stride;
        for (uint32_t col = 0; col < static_cast<uint32_t>(width); ++col) {
            const uint8_t* s = srcRowPtr + static_cast<size_t>(col) * bytesPerPixel;
            uint8_t* d = dstRow + static_cast<ptrdiff_t>(col) * 4;
            /* 直通（非预乘）：预乘由核心在导入侧统一完成 */
            d[0] = s[2];
            d[1] = s[1];
            d[2] = s[0];
            d[3] = (bytesPerPixel == 4u) ? s[3] : 255u;
        }
    }
    (void)outDiag;
    return XG_OK;
}

/* ── 内建 PNG 解码器（新契约实现；实现收敛在 PngCodec.cpp） ─────────────── */

XgStatus pngProbe(void* self, const void* data, size_t size, XgImageFormat* outFormat) {
    (void)self;
    return XgI_DrawPng_Probe(data, size, outFormat);
}

XgStatus pngDecodeHeader(void* self, const void* data, size_t size, XgImageInfo* outInfo) {
    (void)self;
    return XgI_DrawPng_DecodeHeader(data, size, outInfo, nullptr);
}

XgStatus pngDecode(void* self, const void* data, size_t size, const XgDecodeLimits* limits,
                   const XgI_DrawDecodeTarget* target, XgI_DrawDecoderDiag* outDiag) {
    (void)self;
    if (data == nullptr || target == nullptr || target->pixels == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    const XgStatus st = XgI_DrawPng_Decode(data, size, limits, target->pixels, target->stride,
                                            target->width, target->height, &diag);
    if (st != XG_OK && outDiag != nullptr) {
        outDiag->status = st;
        outDiag->fileOffset = diag.fileOffset;
    }
    return st;
}

/// 内建解码器函数表（**新契约**；名字取 "builtin-*" ⇒ 不易与宿主插件撞名）。
const XgI_DrawDecoderVTable kBuiltinBmpVTable = {
    XG_I_DRAW_DECODER_ABI_VERSION, "builtin-bmp", bmpProbe, bmpDecodeHeader, bmpDecode, nullptr,
};

const XgI_DrawDecoderVTable kBuiltinPngVTable = {
    XG_I_DRAW_DECODER_ABI_VERSION, "builtin-png", pngProbe, pngDecodeHeader, pngDecode, nullptr,
};

/// 注册一个内建解码器（调用方持锁；同名已存在 ⇒ 让位给宿主）。
void registerBuiltinLocked(const XgI_DrawDecoderVTable& vtable) {
    for (uint32_t i = 0; i < gDecoderCount; ++i) {
        if (strcmp(entryName(gDecoders[i]), vtable.name) == 0) {
            return;
        }
    }
    if (gDecoderCount < kMaxDecoders) {
        gDecoders[gDecoderCount].modern = &vtable;
        gDecoders[gDecoderCount].self = nullptr;
        gDecoders[gDecoderCount].builtin = true;
        gDecoderCount += 1u;
    }
}

}  // namespace

extern "C" {

XgStatus XgI_DrawDecoder_Register(const XgI_DrawDecoderVTable* vtable, void* self) {
    if (vtable == nullptr) {
        return XG_BAD_PARAM;
    }
    if (vtable->name == nullptr || vtable->probe == nullptr || vtable->decodeHeader == nullptr ||
        vtable->decode == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ABI 对账：版本不匹配直接拒绝，不做"尽力而为"的调用（19 篇 §5） */
    if (vtable->abiVersion != XG_I_DRAW_DECODER_ABI_VERSION) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(gDecoderMutex);
    for (uint32_t i = 0; i < gDecoderCount; ++i) {
        if (strcmp(entryName(gDecoders[i]), vtable->name) == 0) {
            return XG_ALREADY_EXISTS;
        }
    }
    if (gDecoderCount >= kMaxDecoders) {
        return XG_QUEUE_FULL;
    }
    gDecoders[gDecoderCount].modern = vtable;
    gDecoders[gDecoderCount].self = self;
    gDecoders[gDecoderCount].builtin = false;
    gDecoderCount += 1u;
    return XG_OK;
}

XgStatus XgI_DrawDecoder_RegisterLegacy(const XgImageDecoderVTable* vtable, void* self) {
    if (vtable == nullptr) {
        return XG_BAD_PARAM;
    }
    if (vtable->name == nullptr || vtable->probe == nullptr || vtable->decodeHeader == nullptr ||
        vtable->decode == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ABI 对账：版本不匹配直接拒绝，不做"尽力而为"的调用（19 篇 §5） */
    if (vtable->abiVersion != XGUI_ABI_VERSION) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(gDecoderMutex);
    for (uint32_t i = 0; i < gDecoderCount; ++i) {
        if (strcmp(entryName(gDecoders[i]), vtable->name) == 0) {
            return XG_ALREADY_EXISTS;
        }
    }
    if (gDecoderCount >= kMaxDecoders) {
        return XG_QUEUE_FULL;
    }
    gDecoders[gDecoderCount].legacy = vtable;
    gDecoders[gDecoderCount].self = self;
    gDecoders[gDecoderCount].builtin = false;
    gDecoderCount += 1u;
    return XG_OK;
}

uint32_t XgI_DrawDecoder_Count(void) {
    std::lock_guard<std::mutex> lock(gDecoderMutex);
    return gDecoderCount;
}

XgStatus XgI_DrawDecoder_EnsureBuiltins(void) {
    std::lock_guard<std::mutex> lock(gDecoderMutex);
    if (gBuiltinRegistered) {
        return XG_OK;
    }
    gBuiltinRegistered = true;
    registerBuiltinLocked(kBuiltinBmpVTable);
    registerBuiltinLocked(kBuiltinPngVTable);
    return XG_OK;
}

XgStatus XgI_DrawDecoder_Select(const void* data, size_t size, XgI_DrawDecoderRef* outRef) {
    if (outRef == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则）：失败出口一律
     *   **不碰** outRef ⇒ 选中的引用只在**成功路径**上写回（出参在失败时保持
     *   调用方原值 ⇒ 调用方拿不到"半写"的解码器引用）。 */
    XgI_DrawDecoderRef builtinRef;
    memset(&builtinRef, 0, sizeof(builtinRef));
    bool builtinFound = false;
    bool unsupportedSeen = false;

    std::lock_guard<std::mutex> lock(gDecoderMutex);
    for (uint32_t i = 0; i < gDecoderCount; ++i) {
        const DecoderEntry& entry = gDecoders[i];
        XgImageFormat fmt = XG_IMAGE_FORMAT_UNKNOWN;
        XgStatus probeStatus = XG_DRAW_IMAGE_DECODE;
        if (entry.modern != nullptr) {
            probeStatus = entry.modern->probe(entry.self, data, size, &fmt);
        } else {
            probeStatus = entry.legacy->probe(data, size, &fmt);
        }
        if (probeStatus == XG_UNSUPPORTED) {
            /* 认得这个格式，但本实现不支持（如 CgBI）⇒ 记下来 */
            unsupportedSeen = true;
            continue;
        }
        if (probeStatus != XG_OK) {
            continue;
        }
        XgI_DrawDecoderRef candidate;
        memset(&candidate, 0, sizeof(candidate));
        candidate.legacy = entry.legacy;
        candidate.modern = entry.modern;
        candidate.self = entry.self;
        candidate.builtin = entry.builtin;
        if (entry.builtin) {
            /* 内建先记下：等扫完全部注册项，确认没有宿主插件认领同一格式 */
            if (!builtinFound) {
                builtinRef = candidate;
                builtinFound = true;
            }
            continue;
        }
        *outRef = candidate;  /* 成功路径才写出参 */
        return XG_OK;
    }
    if (builtinFound) {
        *outRef = builtinRef;  /* 成功路径才写出参 */
        return XG_OK;
    }
    /* JPEG：本波不实现 ⇒ 明确报"不支持"（**绝不伪成功、绝不返回 OK**） */
    if (unsupportedSeen || looksLikeJpeg(data, size)) {
        return XG_UNSUPPORTED;  /* 失败：不写出参 */
    }
    return XG_DRAW_IMAGE_DECODE;  /* 失败：不写出参 */
}

void XgI_DrawDecoder_Premultiply(uint8_t* pixels, int32_t stride, uint32_t width, uint32_t height) {
    if (pixels == nullptr || stride <= 0) {
        return;
    }
    for (uint32_t row = 0u; row < height; ++row) {
        uint8_t* dstRow = pixels + static_cast<ptrdiff_t>(row) * stride;
        for (uint32_t col = 0u; col < width; ++col) {
            uint8_t* px = dstRow + static_cast<ptrdiff_t>(col) * 4;
            const uint8_t a = px[3];
            px[0] = xgdraw::premulByte(px[0], a);
            px[1] = xgdraw::premulByte(px[1], a);
            px[2] = xgdraw::premulByte(px[2], a);
        }
    }
}

}  // extern "C"
