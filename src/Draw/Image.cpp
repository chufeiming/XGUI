/*==============================================================================
 *  XGUI — 工业级 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Image.cpp
 *  模块:   draw（L2 绘制与几何） / image（图像解码、缩放与格式）
 *  职责:   图像格式/滤镜/纹理格式枚举、解码限额、解码器插件接口与缩放
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **限额检查严格按"字节 → 头部 → 像素数 → 单边 → 分配"的顺序前置**：一个
 *      声明 1e9×1e9 的图像文件只有几十 KB，字节限额拦不住，但按声明尺寸分配
 *      会直接耗尽内存（12 篇 §2.2）。本实现在任何按输入值决定的分配之前完成
 *      全部四项检查，故超限输入的 arena 用量不增长——这正是可断言的证据；且
 *      像素数必须用 64 位算：width×height 在 32 位下会溢出，溢出后的值恰好
 *      小于限额，于是"超限"被误判为"未超限"——这是防炸弹闸门最隐蔽的失效方式。
 *
 *      **解码器是可插拔的，核心零第三方依赖**：注册表是进程级的固定槽位数组
 *      （不做动态扩容——扩容会让已分发的实现指针失效）。内建实现 BMP（无压缩、
 *      最小实现面）与 **PNG**（自研 inflate，零第三方依赖——实现收敛在
 *      src/Draw/Image/PngCodec.cpp，全仓唯一）；JPEG 需要霍夫曼 + IDCT ⇒
 *      **本波不实现**（属插件职责），探测到即报"格式不受支持"。宿主若自带同名
 *      格式的插件 ⇒ **插件优先于内建**（内建是最小兜底，不是天花板）。缩放在线性
 *      空间进行——直接在 sRGB 编码值上做高阶滤波会产生边缘过冲（亮边变暗），
 *      这是图像缩放的经典缺陷（05 篇 §5.3 的例外登记）。⚠ 解码回调签名不足以
 *      让插件完成解码（契约问题，已登记）：`XgImageDecoderDecode` 只拿到
 *      `XgImageData*`，既无 arena 也无输出缓冲，而 XgImageData 是不透明类型
 *      ——插件无从构造它；本实现约定核心在限额通过后分配图像与像素缓冲，再把
 *      `XgImageData*` 交给解码器填充。
 *
 *      **图像句柄是"生产者"，不是"接口降级"**（2026-10-21 补齐）：绘制管线是
 *      句柄 + 版本制（`XgPaintRef`：handle + version + kind，重放时逐个校验
 *      世代与版本，07 篇 §2.4）⇒ 控件若只持 `const XgImageData*`，就永远发不
 *      出可被渲染层解析的 DRAW_IMAGE 命令（像素永远落不了地）；而 `XgImage`
 *      句柄此前全仓无生产者 ⇒ 图像功能是空的。故本文件补上 `XgImage_Create` /
 *      `XgImage_Destroy` / `XgImage_AskData` 三个导出，实现落在层内句柄表
 *      （`src/Draw/Internal/ImageStore.{h,cpp}`，分区号 5，理由见该头文件）。
 *      所有权三态中本文件取"句柄借用像素"：句柄不拥有 `data` 的像素——像素由
 *      `data` 的 Arena 承载，Arena 必须活得比句柄久；句柄表只拥有槽位数组与
 *      空闲栈；版本号本批恒为 1（公共面没有内容替换接口 ⇒ 内容不可变 ⇒
 *      版本无需递增）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、core/handle、core/thread、draw/color、draw/rect、
 *          draw/image、draw/internal/imagestore、draw/internal/pngcodec
 *  导出:   XgImage_*
 *  不变量: 解码后像素总数 <= 限额；图像内容恒为预乘 alpha；
 *          图像尺寸 <= XG_IMAGE_DEFAULT_MAX_DIMENSION；
 *          图像句柄的版本号恒为 1（内容不可变）
 *  线程:   ctx-confined（一个图像同一时刻仅一个线程使用）；解码器注册表线程安全；
 *          图像**句柄** thread-affine（绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L2 绘制与几何真实实现）
 *      2026-10-21  rev2  补图像句柄生产者三个导出（Create/Destroy/AskData）
 *      2026-10-23  rev3  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *      2026-10-23  rev4  内建 PNG 解码器（实现收敛进 L2 的 src/Draw/Image/PngCodec.cpp；
 *                    宿主插件优先于内建；JPEG 仍属插件职责、本波不实现）
 *      2026-10-24  rev5  XgImage_Decode 的失败路径**不再写出参**（AGENTS §3.2
 *                    「失败不写出参」/ 01 篇 §6 出参语义表）
 *============================================================================*/
#include "XGUI/Draw/Image.h"

#include <math.h>
#include <string.h>

#include <chrono>
#include <mutex>

#include "XGUI/XGUI.h"

#include "Draw/Internal/Geometry.h"
#include "Draw/Internal/ImageStore.h"
#include "Draw/Internal/PngCodec.h"

namespace {

/// 解码器注册表容量（固定槽位；扩容会让已分发的实现指针失效）。
constexpr uint32_t kMaxDecoders = 16;

/// BMP 文件头长度。
constexpr uint32_t kBmpFileHeaderSize = 14u;
/// BMP 信息头长度（BITMAPINFOHEADER）。
constexpr uint32_t kBmpInfoHeaderSize = 40u;

/// 注册表条目。
struct DecoderEntry {
    const XgImageDecoderVTable* vtable;
    void*                         self;
};

std::mutex        gDecoderMutex;
DecoderEntry      gDecoders[kMaxDecoders];
uint32_t          gDecoderCount = 0;
bool              gBuiltinRegistered = false;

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

/// 过滤器核半径。
float filterRadius(XgFilter filter) {
    switch (filter) {
        case XG_FILTER_NEAREST:
            return 0.5f;
        case XG_FILTER_BILINEAR:
            return 1.0f;
        case XG_FILTER_MITCHELL:
            return 2.0f;
        case XG_FILTER_LANCZOS3:
            return 3.0f;
        default:
            return 1.0f;
    }
}

/// 过滤器核函数（归一化在调用处做）。
float filterKernel(XgFilter filter, float t) {
    const float x = fabsf(t);
    switch (filter) {
        case XG_FILTER_NEAREST:
            return (x <= 0.5f) ? 1.0f : 0.0f;
        case XG_FILTER_BILINEAR:
            return (x < 1.0f) ? (1.0f - x) : 0.0f;
        case XG_FILTER_MITCHELL: {
            /* Mitchell-Netravali，b = c = 1/3（05 篇 §8.3） */
            constexpr float a = 1.0f / 3.0f;
            constexpr float a2 = a + 2.0f;
            constexpr float a3 = a + 3.0f;
            if (x < 1.0f) {
                return a2 * x * x * x - a3 * x * x + 1.0f;
            }
            if (x < 2.0f) {
                return a * (x * x * x - 5.0f * x * x + 8.0f * x - 4.0f);
            }
            return 0.0f;
        }
        case XG_FILTER_LANCZOS3: {
            if (x >= 3.0f) {
                return 0.0f;
            }
            constexpr float pi = 3.14159265358979323846f;
            const float px = pi * x;
            if (x < 1e-6f) {
                return 1.0f;
            }
            return (sinf(px) / px) * (sinf(px / 3.0f) / (px / 3.0f));
        }
        default:
            return 0.0f;
    }
}

/// 源像素 → 直通 sRGB 字节 → 线性字节。
void sourceToLinear(const uint8_t* px, float out[3], float* alpha) {
    const uint8_t a = px[3];
    *alpha = static_cast<float>(a) / 255.0f;
    const uint8_t r = xgdraw::unpremulByte(px[0], a);
    const uint8_t g = xgdraw::unpremulByte(px[1], a);
    const uint8_t b = xgdraw::unpremulByte(px[2], a);
    out[0] = static_cast<float>(xgdraw::kSrgbToLinear[r]) / 255.0f;
    out[1] = static_cast<float>(xgdraw::kSrgbToLinear[g]) / 255.0f;
    out[2] = static_cast<float>(xgdraw::kSrgbToLinear[b]) / 255.0f;
}

/// 线性直通值 → 预乘 sRGB 字节。
void linearToDest(float linear[3], float alpha, uint8_t* dst) {
    int32_t ab = static_cast<int32_t>(floorf(alpha * 255.0f + 0.5f));
    if (ab < 0) {
        ab = 0;
    } else if (ab > 255) {
        ab = 255;
    }
    const uint8_t a8 = static_cast<uint8_t>(ab);
    for (int i = 0; i < 3; ++i) {
        float v = linear[i];
        if (!(v > 0.0f)) {
            v = 0.0f;
        } else if (v > 1.0f) {
            v = 1.0f;
        }
        int32_t lb = static_cast<int32_t>(floorf(v * 255.0f + 0.5f));
        if (lb < 0) {
            lb = 0;
        } else if (lb > 255) {
            lb = 255;
        }
        const uint8_t srgb = xgdraw::kLinearToSrgb[static_cast<uint8_t>(lb)];
        dst[i] = xgdraw::premulByte(srgb, a8);
    }
    dst[3] = a8;
}

/// 缩放（线性空间滤波）。
void resample(const uint8_t* src, int32_t srcStride, uint32_t srcW, uint32_t srcH, uint8_t* dst,
              int32_t dstStride, uint32_t dstW, uint32_t dstH, XgFilter filter) {
    const float scaleX = (dstW > 0) ? (static_cast<float>(srcW) / static_cast<float>(dstW)) : 1.0f;
    const float scaleY = (dstH > 0) ? (static_cast<float>(srcH) / static_cast<float>(dstH)) : 1.0f;
    /* 缩小方向放大支撑半径 = 预滤波（抗锯齿），放大方向半径不变 */
    const float radius = filterRadius(filter);
    /* 缩小方向放大支撑半径 = 预滤波（抗锯齿），放大方向半径不变；
     * NEAREST 例外——它必须真的是"取最近的一个像素"，否则缩小时会退化成盒滤波 */
    const bool nearest = (filter == XG_FILTER_NEAREST);
    const float radX = nearest ? radius : (radius * ((scaleX > 1.0f) ? scaleX : 1.0f));
    const float radY = nearest ? radius : (radius * ((scaleY > 1.0f) ? scaleY : 1.0f));

    for (uint32_t dy = 0; dy < dstH; ++dy) {
        uint8_t* dstRow = dst + static_cast<ptrdiff_t>(dy) * dstStride;
        /* 输出像素中心 → 源**索引**坐标（源像素 i 的中心在 i+0.5） */
        const float sy = (static_cast<float>(dy) + 0.5f) * scaleY - 0.5f;
        const int32_t y0 = static_cast<int32_t>(floorf(sy - radY));
        const int32_t y1 = static_cast<int32_t>(floorf(sy + radY));
        for (uint32_t dx = 0; dx < dstW; ++dx) {
            const float sx = (static_cast<float>(dx) + 0.5f) * scaleX - 0.5f;
            const int32_t x0 = static_cast<int32_t>(floorf(sx - radX));
            const int32_t x1 = static_cast<int32_t>(floorf(sx + radX));
            float sumW = 0.0f;
            float acc[3] = {0.0f, 0.0f, 0.0f};
            float accA = 0.0f;
            for (int32_t yy = y0; yy <= y1; ++yy) {
                const int32_t cy = (yy < 0) ? 0 : ((yy >= static_cast<int32_t>(srcH))
                                                        ? static_cast<int32_t>(srcH) - 1
                                                        : yy);
                const float wy = filterKernel(filter, (static_cast<float>(yy) - sy) /
                                                             ((scaleY > 1.0f) ? scaleY : 1.0f));
                if (wy == 0.0f) {
                    continue;
                }
                const uint8_t* srcRow = src + static_cast<ptrdiff_t>(cy) * srcStride;
                for (int32_t xx = x0; xx <= x1; ++xx) {
                    const int32_t cx = (xx < 0) ? 0 : ((xx >= static_cast<int32_t>(srcW))
                                                            ? static_cast<int32_t>(srcW) - 1
                                                            : xx);
                    const float wx = filterKernel(filter, (static_cast<float>(xx) - sx) /
                                                                 ((scaleX > 1.0f) ? scaleX : 1.0f));
                    if (wx == 0.0f) {
                        continue;
                    }
                    const float w = wx * wy;
                    float lin[3];
                    float alpha = 0.0f;
                    sourceToLinear(srcRow + static_cast<ptrdiff_t>(cx) * 4, lin, &alpha);
                    acc[0] += w * lin[0];
                    acc[1] += w * lin[1];
                    acc[2] += w * lin[2];
                    accA += w * alpha;
                    sumW += w;
                }
            }
            uint8_t* out = dstRow + static_cast<ptrdiff_t>(dx) * 4;
            if (sumW <= 0.0f) {
                out[0] = 0;
                out[1] = 0;
                out[2] = 0;
                out[3] = 0;
                continue;
            }
            const float invW = 1.0f / sumW;
            const float alpha = accA * invW;
            float straight[3] = {acc[0] * invW, acc[1] * invW, acc[2] * invW};
            linearToDest(straight, alpha, out);
        }
    }
}

}  // namespace

/* ── 内建 BMP / PNG 解码器 ────────────────────────────────────────────────
 * BMP 是零依赖即可正确解码的最简格式：文件头 + 信息头 + 裸像素。
 * PNG 需要 DEFLATE ⇒ 本层**自带**一份自研 inflate（零第三方依赖，01 篇 §1），
 * 实现收敛在 src/Draw/Image/PngCodec.cpp（**全仓唯一**的 PNG 实现）。
 * JPEG 需要霍夫曼 + IDCT ⇒ 本波**不实现**（探测到即报"格式不受支持"）。
 * ---------------------------------------------------------------------- */
extern "C" {

static XgStatus bmpProbe(const void* data, size_t size, XgImageFormat* outFormat) {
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

static XgStatus bmpDecodeHeader(const void* data, size_t size, XgImageInfo* outInfo) {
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

static XgStatus bmpDecode(const void* data, size_t size, const XgDecodeLimits* limits,
                           XgImageData* outImage) {
    if (data == nullptr || outImage == nullptr || outImage->pixels == nullptr) {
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
        uint8_t* dstRow = outImage->pixels + static_cast<ptrdiff_t>(row) * outImage->stride;
        for (uint32_t col = 0; col < static_cast<uint32_t>(width); ++col) {
            const uint8_t* s = srcRowPtr + static_cast<size_t>(col) * bytesPerPixel;
            uint8_t* d = dstRow + static_cast<ptrdiff_t>(col) * 4;
            const uint8_t b = s[0];
            const uint8_t g = s[1];
            const uint8_t r = s[2];
            const uint8_t a = (bytesPerPixel == 4u) ? s[3] : 255u;
            d[0] = xgdraw::premulByte(r, a);
            d[1] = xgdraw::premulByte(g, a);
            d[2] = xgdraw::premulByte(b, a);
            d[3] = a;
        }
    }
    outImage->hasAlpha = (bytesPerPixel == 4u);
    return XG_OK;
}

/* ── 内建 PNG 解码器（转发到层内唯一实现） ───────────────────────────────
 * 探测 / 头部解析 / 解码都在 src/Draw/Image/PngCodec.cpp；本文件只做
 * ① 插件 ABI 的适配（函数指针表）与 ② **导入侧预乘 alpha**（05 篇 §8.4：
 * "解码器输出（通常是非预乘的直通 RGBA）→ 导入时统一预乘"）。
 * ---------------------------------------------------------------------- */
static XgStatus pngProbe(const void* data, size_t size, XgImageFormat* outFormat) {
    return XgI_DrawPng_Probe(data, size, outFormat);
}

static XgStatus pngDecodeHeader(const void* data, size_t size, XgImageInfo* outInfo) {
    return XgI_DrawPng_DecodeHeader(data, size, outInfo, nullptr);
}

static XgStatus pngDecode(const void* data, size_t size, const XgDecodeLimits* limits,
                           XgImageData* outImage) {
    if (data == nullptr || outImage == nullptr || outImage->pixels == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_DrawPngDiag diag;
    const XgStatus st = XgI_DrawPng_Decode(data, size, limits, outImage->pixels, outImage->stride,
                                            outImage->width, outImage->height, &diag);
    if (st != XG_OK) {
        return st;
    }
    /* 预乘 alpha（L2 不变量：内存中任何颜色 C 满足 0 <= C <= A；05 篇 §6.4） */
    for (uint32_t row = 0u; row < outImage->height; ++row) {
        uint8_t* dstRow = outImage->pixels + static_cast<ptrdiff_t>(row) * outImage->stride;
        for (uint32_t col = 0u; col < outImage->width; ++col) {
            uint8_t* px = dstRow + static_cast<ptrdiff_t>(col) * 4;
            const uint8_t a = px[3];
            px[0] = xgdraw::premulByte(px[0], a);
            px[1] = xgdraw::premulByte(px[1], a);
            px[2] = xgdraw::premulByte(px[2], a);
        }
    }
    return XG_OK;
}

}  // extern "C"

namespace {

/// 内建解码器的函数表。
const XgImageDecoderVTable kBuiltinBmpVTable = {
    XGUI_ABI_VERSION, "BMP", bmpProbe, bmpDecodeHeader, bmpDecode, nullptr,
};

/// 内建 PNG 解码器的函数表（名字取 **"builtin-png"** ⇒ 不易与宿主插件撞名）。
const XgImageDecoderVTable kBuiltinPngVTable = {
    XGUI_ABI_VERSION, "builtin-png", pngProbe, pngDecodeHeader, pngDecode, nullptr,
};

/// 是否内建解码器（**宿主插件优先于内建**：宿主自带实现应覆盖内建最小实现）。
bool isBuiltinDecoder(const XgImageDecoderVTable* vtable) {
    return vtable == &kBuiltinBmpVTable || vtable == &kBuiltinPngVTable;
}

/// 注册一个内建解码器（调用方持锁；同名已存在 ⇒ 让位给宿主）。
void registerBuiltinLocked(const XgImageDecoderVTable& vtable) {
    for (uint32_t i = 0; i < gDecoderCount; ++i) {
        if (strcmp(gDecoders[i].vtable->name, vtable.name) == 0) {
            return;
        }
    }
    if (gDecoderCount < kMaxDecoders) {
        gDecoders[gDecoderCount].vtable = &vtable;
        gDecoders[gDecoderCount].self = nullptr;
        gDecoderCount += 1u;
    }
}

/// 注册内建解码器（幂等；同名插件已注册时让位）。
void ensureBuiltinDecoder() {
    std::lock_guard<std::mutex> lock(gDecoderMutex);
    if (gBuiltinRegistered) {
        return;
    }
    gBuiltinRegistered = true;
    registerBuiltinLocked(kBuiltinBmpVTable);
    registerBuiltinLocked(kBuiltinPngVTable);
}

}  // namespace

extern "C" {

XgStatus XgImage_RegisterDecoder(const XgImageDecoderVTable* vtable, void* self) {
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
        if (strcmp(gDecoders[i].vtable->name, vtable->name) == 0) {
            return XG_ALREADY_EXISTS;
        }
    }
    if (gDecoderCount >= kMaxDecoders) {
        return XG_QUEUE_FULL;
    }
    gDecoders[gDecoderCount].vtable = vtable;
    gDecoders[gDecoderCount].self = self;
    gDecoderCount += 1u;
    return XG_OK;
}

XgStatus XgImage_AskDefaultLimits(XgDecodeLimits* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->maxBytes = XG_IMAGE_DEFAULT_MAX_BYTES;
    out->maxPixels = XG_IMAGE_DEFAULT_MAX_PIXELS;
    out->maxDimension = XG_IMAGE_DEFAULT_MAX_DIMENSION;
    out->maxTimeMs = XG_IMAGE_DEFAULT_MAX_TIME_MS;
    return XG_OK;
}

XgStatus XgImage_Decode(const void* data, size_t size, const XgDecodeLimits* limits, XgArena* arena,
                         XgImageData** out) {
    if (data == nullptr || size == 0u || arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgDecodeLimits lim;
    if (limits != nullptr) {
        lim = *limits;
    } else {
        (void)XgImage_AskDefaultLimits(&lim);
    }

    /* ── 闸门 1：输入字节数（任何分配之前） ── */
    if (static_cast<uint64_t>(size) > lim.maxBytes) {
        return XG_DRAW_IMAGE_LIMIT;
    }

    ensureBuiltinDecoder();

    /* ── 找到能识别该格式的解码器（**宿主插件优先于内建**） ── */
    const XgImageDecoderVTable* vtable = nullptr;
    void* self = nullptr;
    XgStatus unsupportedStatus = XG_OK;
    {
        std::lock_guard<std::mutex> lock(gDecoderMutex);
        const XgImageDecoderVTable* builtinMatch = nullptr;
        void* builtinSelf = nullptr;
        for (uint32_t i = 0; i < gDecoderCount; ++i) {
            XgImageFormat fmt = XG_IMAGE_FORMAT_UNKNOWN;
            const XgStatus probeStatus = gDecoders[i].vtable->probe(data, size, &fmt);
            if (probeStatus == XG_UNSUPPORTED) {
                /* 认得这个格式，但本实现不支持（如 CgBI）⇒ 记下来 */
                if (unsupportedStatus == XG_OK) {
                    unsupportedStatus = XG_UNSUPPORTED;
                }
                continue;
            }
            if (probeStatus != XG_OK) {
                continue;
            }
            if (isBuiltinDecoder(gDecoders[i].vtable)) {
                /* 内建先记下：等扫完全部注册项，确认没有宿主插件认领同一格式 */
                if (builtinMatch == nullptr) {
                    builtinMatch = gDecoders[i].vtable;
                    builtinSelf = gDecoders[i].self;
                }
                continue;
            }
            vtable = gDecoders[i].vtable;
            self = gDecoders[i].self;
            break;
        }
        if (vtable == nullptr && builtinMatch != nullptr) {
            vtable = builtinMatch;
            self = builtinSelf;
        }
    }
    if (vtable == nullptr) {
        /* JPEG：本波不实现 ⇒ 明确报"不支持"（**绝不伪成功、绝不返回 OK**） */
        if (unsupportedStatus == XG_UNSUPPORTED || looksLikeJpeg(data, size)) {
            return XG_UNSUPPORTED;
        }
        return XG_DRAW_IMAGE_DECODE;  /* 格式不受支持 */
    }

    /* ── 闸门 2/3/4：头部声明的尺寸 → 像素数 → 单边（仍在分配之前） ── */
    XgImageInfo info;
    memset(&info, 0, sizeof(info));
    if (vtable->decodeHeader(data, size, &info) != XG_OK) {
        return XG_DRAW_IMAGE_DECODE;
    }
    if (info.width == 0u || info.height == 0u) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const uint64_t pixels = static_cast<uint64_t>(info.width) * static_cast<uint64_t>(info.height);
    if (pixels > lim.maxPixels) {
        return XG_DRAW_IMAGE_LIMIT;
    }
    if (info.width > lim.maxDimension || info.height > lim.maxDimension) {
        return XG_DRAW_IMAGE_LIMIT;
    }
    const uint64_t bytes = pixels * 4ull;
    if (bytes > static_cast<uint64_t>(SIZE_MAX)) {
        return XG_DRAW_IMAGE_LIMIT;
    }

    /* ── 限额全部通过 ⇒ 现在才分配 ── */
    void* rawImage = nullptr;
    XgStatus st = XgArena_Alloc(arena, sizeof(XgImageData), &rawImage);
    if (st != XG_OK) {
        return st;
    }
    XgImageData* image = static_cast<XgImageData*>(rawImage);
    image->arena = arena;
    image->pixels = nullptr;
    image->stride = static_cast<int32_t>(info.width * 4u);
    image->width = info.width;
    image->height = info.height;
    image->format = XG_TEXFMT_RGBA8;
    image->space = info.space;
    image->sourceFormat = info.format;
    image->hasAlpha = info.hasAlpha;

    void* rawPixels = nullptr;
    st = XgArena_Alloc(arena, static_cast<size_t>(bytes), &rawPixels);
    if (st != XG_OK) {
        return st;
    }
    image->pixels = static_cast<uint8_t*>(rawPixels);
    memset(image->pixels, 0, static_cast<size_t>(bytes));

    /* ── 解码（输出缓冲已就绪，解码器只负责填充） ── */
    st = vtable->decode(data, size, &lim, image);
    if (st != XG_OK) {
        return st;
    }
    if (image->width != info.width || image->height != info.height) {
        /* 解码器改了尺寸 ⇒ 与缓冲不匹配，拒绝 */
        return XG_DRAW_IMAGE_DECODE;
    }
    (void)self;
    *out = image;
    return XG_OK;
}

XgStatus XgImage_Scale(XgArena* arena, const XgImageData* src, uint32_t dstW, uint32_t dstH,
                        XgFilter filter, XgImageData** out) {
    if (arena == nullptr || src == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (dstW == 0u || dstH == 0u) {
        return XG_BAD_PARAM;
    }
    if (static_cast<int32_t>(filter) < 0 || static_cast<int32_t>(filter) > XG_FILTER_LANCZOS3) {
        return XG_BAD_PARAM;
    }
    if (src->pixels == nullptr || src->width == 0u || src->height == 0u) {
        return XG_BAD_PARAM;
    }
    /* 目标尺寸同样过限额（用默认限额；接口未提供自定义限额入口——已登记） */
    const uint64_t pixels = static_cast<uint64_t>(dstW) * static_cast<uint64_t>(dstH);
    if (pixels > XG_IMAGE_DEFAULT_MAX_PIXELS || dstW > XG_IMAGE_DEFAULT_MAX_DIMENSION ||
        dstH > XG_IMAGE_DEFAULT_MAX_DIMENSION) {
        return XG_DRAW_IMAGE_LIMIT;
    }
    const uint64_t bytes = pixels * 4ull;
    if (bytes > static_cast<uint64_t>(SIZE_MAX)) {
        return XG_DRAW_IMAGE_LIMIT;
    }

    void* rawImage = nullptr;
    XgStatus st = XgArena_Alloc(arena, sizeof(XgImageData), &rawImage);
    if (st != XG_OK) {
        return st;
    }
    XgImageData* image = static_cast<XgImageData*>(rawImage);
    image->arena = arena;
    image->pixels = nullptr;
    image->stride = static_cast<int32_t>(dstW * 4u);
    image->width = dstW;
    image->height = dstH;
    image->format = XG_TEXFMT_RGBA8;
    image->space = src->space;
    image->sourceFormat = src->sourceFormat;
    image->hasAlpha = src->hasAlpha;

    void* rawPixels = nullptr;
    st = XgArena_Alloc(arena, static_cast<size_t>(bytes), &rawPixels);
    if (st != XG_OK) {
        return st;
    }
    image->pixels = static_cast<uint8_t*>(rawPixels);
    memset(image->pixels, 0, static_cast<size_t>(bytes));

    resample(src->pixels, src->stride, src->width, src->height, image->pixels, image->stride, dstW,
             dstH, filter);
    *out = image;
    return XG_OK;
}

XgStatus XgImage_AskInfo(const XgImageData* src, XgImageInfo* info) {
    if (src == nullptr || info == nullptr) {
        return XG_BAD_PARAM;
    }
    info->width = src->width;
    info->height = src->height;
    info->format = src->sourceFormat;
    info->space = src->space;
    info->hasAlpha = src->hasAlpha;
    return XG_OK;
}

XgStatus XgImage_AskPixels(const XgImageData* src, const uint8_t** data, int32_t* stride,
                            XgTextureFormat* format) {
    if (src == nullptr || data == nullptr || stride == nullptr || format == nullptr) {
        return XG_BAD_PARAM;
    }
    *data = src->pixels;
    *stride = src->stride;
    *format = src->format;
    return XG_OK;
}

/* ── 图像句柄（生产者） ───────────────────────────────────────────────────
 * 绘制管线是"句柄 + 版本"制 ⇒ 控件必须能拿到**可被渲染层解析**的图像句柄，
 * 否则像素永远落不了地。三个导出的语义（公共面已冻结）：
 *   · Create：由已解码数据造句柄；**不拥有**像素（借用）——Arena 须活得比句柄久。
 *   · Destroy：销毁句柄；重复销毁返回 XG_STALE_HANDLE（不崩溃）。
 *   · AskData：取回**借用的**像素数据与版本号（内容变化即递增；本批恒为 1）。
 * 三者皆 **thread-affine**：句柄绑定创建线程，跨线程访问返回 XG_WRONG_THREAD。
 * ---------------------------------------------------------------------- */
XgStatus XgImage_Create(const XgImageData* data, XgImage* out) {
    if (data == nullptr || out == nullptr) {
        return XG_BAD_PARAM;  /* 失败时**不写** out */
    }
    XgHandle handle = XG_HANDLE_NULL;
    const XgStatus st = XgI_DrawStore_Create(data, &handle);
    if (st != XG_OK) {
        return st;
    }
    *out = handle;
    return XG_OK;
}

XgStatus XgImage_Destroy(XgImage image) {
    if (XgHandle_IsNull(image)) {
        return XG_BAD_PARAM;
    }
    return XgI_DrawStore_Destroy(image);
}

XgStatus XgImage_AskData(XgImage image, const XgImageData** outData, uint32_t* outVersion) {
    if (XgHandle_IsNull(image) || outData == nullptr) {
        return XG_BAD_PARAM;  /* 失败时**不写** outData/outVersion */
    }
    const XgImageData* data = nullptr;
    uint32_t version = 0u;
    const XgStatus st = XgI_DrawStore_Ask(image, &data, &version);
    if (st != XG_OK) {
        return st;
    }
    *outData = data;
    if (outVersion != nullptr) {
        *outVersion = version;
    }
    return XG_OK;
}

}  // extern "C"
