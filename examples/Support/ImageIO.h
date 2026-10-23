//==============================================================================
//  XGUI — 示例支撑层
//------------------------------------------------------------------------------
//  文件:   ImageIO.h
//  模块:   examples/support（支撑层） / imageio（PNG 编解码）
//  职责:   最小 PNG 编码（黄金快照用）与解码（图像显示用）
//  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
//------------------------------------------------------------------------------
//  说明:
//      **PNG 编解码的实现已收敛进引擎层内 L2**（src/Draw/Image/PngCodec.cpp：
//      自研 inflate/deflate、零第三方依赖）⇒ 全仓**只有一份** PNG 实现（写两套
//      必然漂移）。本支撑层因此只是**薄转发器**：对外接口与语义**完全不变**
//      （解码结果仍是直通 alpha 的 RGBA8），示例与黄金快照门禁的调用点无需改动。
//
//      **编码用 stored（不压缩）deflate 块**：PNG 的 zlib 流允许未压缩块，
//      产出的文件完全合法，只是大一些。快照文件体积可接受，换来的是
//      编码器只有几十行且**不会算错 CRC**——快照的正确性比体积重要。
//
//      **解码限额前置 + 能力边界**：IHDR 里的宽高在**分配缓冲区之前**检查，超限
//      直接拒绝——否则"声明 1e9×1e9 的 PNG"会在校验前就 OOM（12 篇 §2.2）。层内
//      实现另支持 16 位深度与隔行（Adam7）；APNG / CgBI 等**明确不支持**
//      （返回 Unsupported，**不猜、不近似**，26 篇 Q1 的裁定）。
//------------------------------------------------------------------------------
//  变更:
//      2026-10-23  rev1  PNG 实现收敛进引擎层内 L2（src/Draw/Image/PngCodec.cpp）
//                    ⇒ 本文件降为薄转发器，对外接口与语义不变
//------------------------------------------------------------------------------
#ifndef XGUI_EXAMPLES_SUPPORT_IMAGEIO_H
#define XGUI_EXAMPLES_SUPPORT_IMAGEIO_H

#include <cstdint>
#include <string>
#include <vector>

namespace xgsupport {

/// 解码错误码。
enum class ImageError {
    Ok = 0,        ///< 成功
    BadSignature,  ///< 不是 PNG
    BadChunk,      ///< chunk 结构非法
    BadHeader,     ///< IHDR 非法
    Unsupported,   ///< 合法但不支持的格式（16 位/隔行/未知色彩类型）
    BadData,       ///< IDAT/deflate 数据损坏
    TooLarge,      ///< 超过限额
    Truncated      ///< 数据被截断
};

/// 取 ImageError 的稳定文本。
const char* ImageErrorText(ImageError e);

/// 解码后的图像：8 位 RGBA，行优先，行距 = width*4。
struct Image {
    int32_t              width = 0;
    int32_t              height = 0;
    std::vector<uint8_t> rgba;  ///< 长度 = width * height * 4

    /// 取像素（越界返回全透明黑）。
    void Pixel(int32_t x, int32_t y, uint8_t* r, uint8_t* g, uint8_t* b, uint8_t* a) const;
};

/// 解码上限（防止解码炸弹）。
constexpr int64_t kMaxImagePixels = 64ll * 1024ll * 1024ll;  // 约 64M 像素
constexpr int64_t kMaxImageBytes  = 256ll * 1024ll * 1024ll; // 解码后字节上限

/// 解码 PNG。
///
/// @param[in]  data PNG 字节。
/// @param[out] img  解码结果。
/// @param[out] err  错误码。
/// @return true 表示成功。
///
/// 限额在**分配之前**检查：IHDR 声明的宽高先过 kMaxImagePixels，
/// 再分配缓冲区。
bool PngDecode(const std::vector<uint8_t>& data, Image& img, ImageError& err);

/// 编码为 PNG（8 位 RGBA，非隔行，stored deflate）。
///
/// @param[in]  width  宽（> 0）。
/// @param[in]  height 高（> 0）。
/// @param[in]  rgba  像素数据（长度 = width*height*4）。
/// @param[out] out   PNG 字节。
/// @return true 表示成功。
bool PngEncode(int32_t width, int32_t height, const uint8_t* rgba,
               std::vector<uint8_t>& out);

/// 把 RGBA 转为 BGRA（多数平台的原生像素序）。
void RgbaToBgra(const uint8_t* rgba, uint8_t* bgra, size_t pixels);

} // namespace xgsupport

#endif // XGUI_EXAMPLES_SUPPORT_IMAGEIO_H
