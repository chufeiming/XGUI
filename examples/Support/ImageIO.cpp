//==============================================================================
//  XGUI — 示例支撑层
//------------------------------------------------------------------------------
//  文件:   ImageIO.cpp
//  模块:   examples/support（支撑层） / imageio（PNG 编解码）
//  职责:   PNG 编解码的**薄转发器**（实现住在引擎层内 L2）
//  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
//------------------------------------------------------------------------------
//  说明:
//      **PNG 编解码的实现已收敛进 L2**（src/Draw/Image/PngCodec.cpp）：自研
//      inflate、CRC32、五种行滤波与 Adam7 隔行全部在那一份里 ⇒ 全仓**不再有
//      第二份 PNG 实现**（写两套必然漂移）。本文件只保留**既有对外接口**
//      （`xgsupport::PngDecode` / `PngEncode` / `Image` / `ImageError`）并转发到
//      层内实现 ⇒ 示例与黄金快照门禁的调用点**一个字都不用改**。
//
//      **语义保持不变**：层内解码器输出**直通**（非预乘）RGBA8，本文件原样透传
//      ⇒ `xgsupport::Image::rgba` 仍是直通 alpha（与改造前逐字节一致）。
//
//      **能力扩大（不破坏既有语义）**：层内实现另支持 16 位深度、隔行（Adam7）、
//      CRC 校验与字节偏移诊断；此前这些情形一律报 `Unsupported`。
//
//  变更:
//      2026-10-23  rev1  PNG 实现收敛进引擎层内 L2（src/Draw/Image/PngCodec.cpp）
//                    ⇒ 本文件降为薄转发器，对外接口与语义不变
//==============================================================================
#include "ImageIO.h"

#include <cstring>

#include "Draw/Internal/PngCodec.h"

namespace xgsupport {
namespace {

/// 层内错误分类 → 支撑层错误码。
ImageError mapError(XgI_DrawPngError error) {
    switch (error) {
        case XG_I_DRAW_PNG_OK:
            return ImageError::Ok;
        case XG_I_DRAW_PNG_BAD_SIGNATURE:
            return ImageError::BadSignature;
        case XG_I_DRAW_PNG_BAD_CHUNK:
        case XG_I_DRAW_PNG_CRC_MISMATCH:
            return ImageError::BadChunk;
        case XG_I_DRAW_PNG_BAD_HEADER:
            return ImageError::BadHeader;
        case XG_I_DRAW_PNG_UNSUPPORTED:
            return ImageError::Unsupported;
        case XG_I_DRAW_PNG_BAD_DATA:
            return ImageError::BadData;
        case XG_I_DRAW_PNG_LIMIT:
            return ImageError::TooLarge;
        case XG_I_DRAW_PNG_TRUNCATED:
            return ImageError::Truncated;
        default:
            return ImageError::BadData;
    }
}

/// 支撑层的解码限额（与改造前同口径：像素总数 + 解码后字节数）。
XgDecodeLimits supportLimits() {
    XgDecodeLimits limits;
    limits.maxBytes = static_cast<uint64_t>(kMaxImageBytes);
    limits.maxPixels = static_cast<uint64_t>(kMaxImagePixels);
    limits.maxDimension = 0xFFFFFFFFu;  /* 支撑层不限单边（只限像素总数） */
    limits.maxTimeMs = 0u;
    return limits;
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
    err = ImageError::Ok;
    if (data.empty()) {
        err = ImageError::BadSignature;
        return false;
    }
    XgI_DrawPngDiag diag;
    XgImageInfo info;
    memset(&info, 0, sizeof(info));
    if (XgI_DrawPng_DecodeHeader(data.data(), data.size(), &info, &diag) != XG_OK) {
        err = mapError(diag.error);
        return false;
    }
    /* **限额前置**：声明的宽高先过限额，再分配缓冲区（12 篇 §2.2） */
    const int64_t pixels = static_cast<int64_t>(info.width) * static_cast<int64_t>(info.height);
    if (pixels > kMaxImagePixels) {
        err = ImageError::TooLarge;
        return false;
    }
    if (pixels * 4 > kMaxImageBytes) {
        err = ImageError::TooLarge;
        return false;
    }
    std::vector<uint8_t> rgba(static_cast<size_t>(pixels) * 4u, 0u);
    const XgDecodeLimits limits = supportLimits();
    if (XgI_DrawPng_Decode(data.data(), data.size(), &limits, rgba.data(),
                            static_cast<int32_t>(info.width) * 4, info.width, info.height,
                            &diag) != XG_OK) {
        err = mapError(diag.error);
        return false;
    }
    img.width = static_cast<int32_t>(info.width);
    img.height = static_cast<int32_t>(info.height);
    img.rgba = rgba;
    return true;
}

bool PngEncode(int32_t width, int32_t height, const uint8_t* rgba,
               std::vector<uint8_t>& out) {
    out.clear();
    if (width <= 0 || height <= 0 || rgba == nullptr) {
        return false;
    }
    size_t need = 0u;
    if (XgI_DrawPng_EncodedSize(width, height, &need) != XG_OK) {
        return false;
    }
    out.resize(need);
    size_t written = 0u;
    if (XgI_DrawPng_Encode(width, height, rgba, out.data(), out.size(), &written) != XG_OK) {
        out.clear();
        return false;
    }
    out.resize(written);
    return true;
}

} // namespace xgsupport
