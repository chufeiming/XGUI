/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPngDecode.cpp
 *  模块:   tests（单元测试） / draw（L2 图像） / png（PNG 解码行为）
 *  职责:   L2 内置 PNG 解码器的行为测试（色彩类型 / 位深 / 滤波 / 隔行 / 分片）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **逐像素断言，不只断言尺寸**：解码器最贵的失败模式是"尺寸对、像素错"
 *      （滤波反了 / 通道序错了 / alpha 没预乘……）⇒ 只断言宽高会把它们全放过。
 *
 *      **零外部资产**：夹具在字节层面拼出（见 PngFixture.h）⇒ 不依赖任何图片
 *      文件（本仓没有图像资产，且黄金快照的基线是 Git LFS 指针 ⇒ 依赖外部文件
 *      等于依赖"跑不了"）。
 *
 *      **预乘是 L2 不变量**（05 篇 §6.4 INV-1）⇒ 半透明像素断言的是**预乘后**
 *      的数值；层内解码器输出直通 RGBA，预乘在导入侧完成（05 篇 §8.4）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、draw/image、draw/internal/pngcodec（白盒私有头）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（L2 内置 PNG 解码器的行为测试）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/XGUI.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Draw/Image.h"

#include "Draw/Internal/PngCodec.h"

#include <vector>

#include "PngFixture.h"

namespace {

/// 解码一张 PNG 并取回像素（成功返回 true）。
bool decodePixels(const std::vector<uint8_t>& png, XgArena* arena, const uint8_t** px,
                   int32_t* stride) {
    XgImageData* image = nullptr;
    if (XgImage_Decode(png.data(), png.size(), nullptr, arena, &image) != XG_OK) {
        return false;
    }
    XgTextureFormat format = XG_TEXFMT_A8;
    return XgImage_AskPixels(image, px, stride, &format) == XG_OK;
}

/// 断言某个像素（逐通道）。
///
/// ⚠ **缓冲为空时只记失败、不解引用**：本框架"断言失败不中断用例"⇒ 若解码
///   失败后仍拿空指针比像素 ⇒ 整个套件**段错误**⇒ 后续用例全被掩盖
///   （"一条用例崩了"比"一条用例红了"更难定位）。
void checkPixel(const uint8_t* px, int32_t stride, uint32_t x, uint32_t y, int r, int g, int b,
                int a) {
    CHECK(px != nullptr);
    if (px == nullptr) {
        return;
    }
    const uint8_t* p = px + static_cast<ptrdiff_t>(y) * stride + static_cast<ptrdiff_t>(x) * 4;
    CHECK_EQ(static_cast<int>(p[0]), r);
    CHECK_EQ(static_cast<int>(p[1]), g);
    CHECK_EQ(static_cast<int>(p[2]), b);
    CHECK_EQ(static_cast<int>(p[3]), a);
}

/// 造一行 16 位样本（每样本 2 字节，大端）。
std::vector<uint8_t> sample16Row(const uint16_t* samples, uint32_t count) {
    std::vector<uint8_t> row;
    for (uint32_t i = 0u; i < count; ++i) {
        row.push_back(static_cast<uint8_t>((samples[i] >> 8) & 0xFFu));
        row.push_back(static_cast<uint8_t>(samples[i] & 0xFFu));
    }
    return row;
}

/// 造一组"全同色"的 RGBA 行。
std::vector<std::vector<uint8_t>> solidRows(uint32_t width, uint32_t height, uint32_t rgba) {
    std::vector<std::vector<uint8_t>> rows;
    for (uint32_t y = 0u; y < height; ++y) {
        std::vector<uint8_t> row;
        for (uint32_t x = 0u; x < width; ++x) {
            row.push_back(static_cast<uint8_t>((rgba >> 24) & 0xFFu));
            row.push_back(static_cast<uint8_t>((rgba >> 16) & 0xFFu));
            row.push_back(static_cast<uint8_t>((rgba >> 8) & 0xFFu));
            row.push_back(static_cast<uint8_t>(rgba & 0xFFu));
        }
        rows.push_back(row);
    }
    return rows;
}

}  // namespace

/* ── 真彩 8 位（含预乘） ─────────────────────────────────────────────────── */

XG_TEST(DrawPng, Rgba8OpaqueRedBlockIsExact) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 2u;
    spec.colorType = 6u;
    spec.channels = 4u;
    const std::vector<uint8_t> png = pngfix::build(spec, solidRows(2u, 2u, 0xFF0000FFu));

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    CHECK_EQ(stride, 8);
    for (uint32_t y = 0u; y < 2u; ++y) {
        for (uint32_t x = 0u; x < 2u; ++x) {
            checkPixel(px, stride, x, y, 255, 0, 0, 255);
        }
    }
    XgArena_Destroy(arena);
}

XG_TEST(DrawPng, Rgba8SemiTransparentIsPremultiplied) {
    pngfix::Spec spec;
    spec.width = 1u;
    spec.height = 1u;
    spec.colorType = 6u;
    spec.channels = 4u;
    /* 半透明红：直通 (255,0,0,128) ⇒ 预乘后 R = (255*128+127)/255 = 128 */
    const std::vector<uint8_t> png = pngfix::build(spec, solidRows(1u, 1u, 0xFF000080u));

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    checkPixel(px, stride, 0u, 0u, 128, 0, 0, 128);
    XgArena_Destroy(arena);
}

XG_TEST(DrawPng, Rgb8BecomesOpaque) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 1u;
    spec.colorType = 2u;
    spec.channels = 3u;
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({10u, 20u, 30u, 200u, 100u, 50u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    checkPixel(px, stride, 0u, 0u, 10, 20, 30, 255);
    checkPixel(px, stride, 1u, 0u, 200, 100, 50, 255);
    XgArena_Destroy(arena);
}

/* ── 灰度 / 灰度+A ──────────────────────────────────────────────────────── */

XG_TEST(DrawPng, Gray8BecomesRgb) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 1u;
    spec.colorType = 0u;
    spec.channels = 1u;
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({0x80u, 0x40u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    checkPixel(px, stride, 0u, 0u, 128, 128, 128, 255);
    checkPixel(px, stride, 1u, 0u, 64, 64, 64, 255);
    XgArena_Destroy(arena);
}

XG_TEST(DrawPng, GrayAlpha8IsPremultiplied) {
    pngfix::Spec spec;
    spec.width = 1u;
    spec.height = 1u;
    spec.colorType = 4u;
    spec.channels = 2u;
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({0x80u, 0x40u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    /* 直通 (128,128,128,64) ⇒ 预乘 R = (128*64+127)/255 = 32 */
    checkPixel(px, stride, 0u, 0u, 32, 32, 32, 64);
    XgArena_Destroy(arena);
}

XG_TEST(DrawPng, Gray16IsReducedToEightBit) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 1u;
    spec.colorType = 0u;
    spec.bitDepth = 16u;
    spec.channels = 2u;
    std::vector<std::vector<uint8_t>> rows;
    const uint16_t samples[2] = {0x8000u, 0xFFFFu};
    rows.push_back(sample16Row(samples, 2u));
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    checkPixel(px, stride, 0u, 0u, 128, 128, 128, 255);
    checkPixel(px, stride, 1u, 0u, 255, 255, 255, 255);
    XgArena_Destroy(arena);
}

XG_TEST(DrawPng, Rgba16IsReducedToEightBit) {
    pngfix::Spec spec;
    spec.width = 1u;
    spec.height = 1u;
    spec.colorType = 6u;
    spec.bitDepth = 16u;
    spec.channels = 8u;
    std::vector<std::vector<uint8_t>> rows;
    const uint16_t samples[4] = {0xFFFFu, 0x0000u, 0x0000u, 0xFFFFu};
    rows.push_back(sample16Row(samples, 4u));
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    checkPixel(px, stride, 0u, 0u, 255, 0, 0, 255);
    XgArena_Destroy(arena);
}

/* ── 调色板与 tRNS ──────────────────────────────────────────────────────── */

XG_TEST(DrawPng, PaletteUsesPaletteAndTrnsAlpha) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 1u;
    spec.colorType = 3u;
    spec.channels = 1u;
    spec.palette = {255u, 0u, 0u, 0u, 255u, 0u};
    spec.trns = {0u, 128u};
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({0u, 1u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    /* 索引 0：调色板红 + 全透明 ⇒ 预乘后全 0 */
    checkPixel(px, stride, 0u, 0u, 0, 0, 0, 0);
    /* 索引 1：调色板绿 + alpha 128 ⇒ 预乘后 G = (255*128+127)/255 = 128 */
    checkPixel(px, stride, 1u, 0u, 0, 128, 0, 128);
    XgArena_Destroy(arena);
}

XG_TEST(DrawPng, TrnsGrayKeyMakesPixelTransparent) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 1u;
    spec.colorType = 0u;
    spec.channels = 1u;
    spec.trns = {0x00u, 0x40u};  /* 16 位透明色键 = 64 */
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({64u, 100u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    checkPixel(px, stride, 0u, 0u, 0, 0, 0, 0);
    checkPixel(px, stride, 1u, 0u, 100, 100, 100, 255);
    XgArena_Destroy(arena);
}

XG_TEST(DrawPng, OneBitGrayIsExpandedToEightBit) {
    /* 1 位灰度：4 个像素 = 1 字节（0b1010）⇒ 覆盖"亚字节位深"的取样路径 */
    pngfix::Spec spec;
    spec.width = 4u;
    spec.height = 1u;
    spec.colorType = 0u;
    spec.bitDepth = 1u;
    spec.channels = 1u;  /* 滤波单位 = 1 字节（PNG 规范：每像素字节数向上取整到 1） */
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({0xA0u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    checkPixel(px, stride, 0u, 0u, 255, 255, 255, 255);
    checkPixel(px, stride, 1u, 0u, 0, 0, 0, 255);
    checkPixel(px, stride, 2u, 0u, 255, 255, 255, 255);
    checkPixel(px, stride, 3u, 0u, 0, 0, 0, 255);
    XgArena_Destroy(arena);
}

/* ── 行滤波（五种各一例） ───────────────────────────────────────────────── */

XG_TEST(DrawPng, AllFiveRowFiltersDecodeIdentically) {
    /* 一幅 3×2 的图：每行像素各不相同 ⇒ 滤波反了就会露出差异。
     * ⚠ 像素**全不透明**：本例只验"滤波"，不掺预乘（预乘另有专例） */
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({255u, 0u, 0u, 255u, 0u, 255u, 0u, 255u, 0u, 0u, 255u, 255u});
    rows.push_back({10u, 20u, 30u, 255u, 50u, 60u, 70u, 255u, 90u, 100u, 110u, 255u});
    const int expect[6][4] = {
        {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255},
        {10, 20, 30, 255}, {50, 60, 70, 255}, {90, 100, 110, 255},
    };
    for (uint8_t filter = 0u; filter < 5u; ++filter) {
        pngfix::Spec spec;
        spec.width = 3u;
        spec.height = 2u;
        spec.colorType = 6u;
        spec.channels = 4u;
        spec.filter = filter;
        const std::vector<uint8_t> png = pngfix::build(spec, rows);

        XgArena* arena = nullptr;
        CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
        const uint8_t* px = nullptr;
        int32_t stride = 0;
        CHECK(decodePixels(png, arena, &px, &stride));
        for (uint32_t y = 0u; y < 2u; ++y) {
            for (uint32_t x = 0u; x < 3u; ++x) {
                const int* e = expect[y * 3u + x];
                checkPixel(px, stride, x, y, e[0], e[1], e[2], e[3]);
            }
        }
        XgArena_Destroy(arena);
    }
}

/* ── 隔行（Adam7）与多 IDAT 分片 ───────────────────────────────────────── */

XG_TEST(DrawPng, Adam7InterlacedDecodesToSamePixels) {
    std::vector<std::vector<uint8_t>> rows;
    for (uint32_t y = 0u; y < 4u; ++y) {
        std::vector<uint8_t> row;
        for (uint32_t x = 0u; x < 4u; ++x) {
            row.push_back(static_cast<uint8_t>(x * 60u + 10u));
            row.push_back(static_cast<uint8_t>(y * 60u + 10u));
            row.push_back(static_cast<uint8_t>(x * y * 20u));
            row.push_back(255u);
        }
        rows.push_back(row);
    }
    pngfix::Spec spec;
    spec.width = 4u;
    spec.height = 4u;
    spec.colorType = 6u;
    spec.channels = 4u;
    spec.interlace = 1u;
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    for (uint32_t y = 0u; y < 4u; ++y) {
        for (uint32_t x = 0u; x < 4u; ++x) {
            checkPixel(px, stride, x, y, static_cast<int>(x * 60u + 10u),
                      static_cast<int>(y * 60u + 10u), static_cast<int>(x * y * 20u), 255);
        }
    }
    XgArena_Destroy(arena);
}

XG_TEST(DrawPng, MultipleIdatChunksDecodeIdentically) {
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({1u, 2u, 3u, 255u, 5u, 6u, 7u, 255u});
    rows.push_back({9u, 10u, 11u, 255u, 13u, 14u, 15u, 255u});
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 2u;
    spec.colorType = 6u;
    spec.channels = 4u;
    spec.splitIdat = true;
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    /* 两片 IDAT 必须都存在（否则夹具本身没测到"多片"） */
    size_t idatCount = 0u;
    size_t pos = 8u;
    while (pos + 12u <= png.size()) {
        const uint32_t len = (static_cast<uint32_t>(png[pos]) << 24) |
                             (static_cast<uint32_t>(png[pos + 1u]) << 16) |
                             (static_cast<uint32_t>(png[pos + 2u]) << 8) |
                             static_cast<uint32_t>(png[pos + 3u]);
        if (std::memcmp(png.data() + pos + 4u, "IDAT", 4u) == 0) {
            idatCount += 1u;
        }
        pos += 12u + static_cast<size_t>(len);
    }
    CHECK_EQ(idatCount, 2u);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    checkPixel(px, stride, 0u, 0u, 1, 2, 3, 255);
    checkPixel(px, stride, 1u, 0u, 5, 6, 7, 255);
    checkPixel(px, stride, 0u, 1u, 9, 10, 11, 255);
    checkPixel(px, stride, 1u, 1u, 13, 14, 15, 255);
    XgArena_Destroy(arena);
}

/* ── 辅助块（识别并忽略） ───────────────────────────────────────────────── */

XG_TEST(DrawPng, AncillaryChunksAreRecognizedAndIgnored) {
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({7u, 8u, 9u, 255u});
    pngfix::Spec spec;
    spec.width = 1u;
    spec.height = 1u;
    spec.colorType = 6u;
    spec.channels = 4u;
    spec.extra.push_back(std::make_pair(std::string("gAMA"), std::vector<uint8_t>{0u, 0u, 0xB2u, 0x2Fu}));
    spec.extra.push_back(std::make_pair(std::string("sRGB"), std::vector<uint8_t>{0u}));
    spec.extra.push_back(
        std::make_pair(std::string("iCCP"), std::vector<uint8_t>{0u, 0u, 0u, 0u}));
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    checkPixel(px, stride, 0u, 0u, 7, 8, 9, 255);
    XgArena_Destroy(arena);
}

/* ── 收敛性：宿主不必注册插件即可解 PNG ────────────────────────────────── */

XG_TEST(DrawPng, BuiltinPngDecodesWithoutAnyPluginDecoder) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 2u;
    spec.colorType = 6u;
    spec.channels = 4u;
    const std::vector<uint8_t> png = pngfix::build(spec, solidRows(2u, 2u, 0x00FF00FFu));

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));
    checkPixel(px, stride, 0u, 0u, 0, 255, 0, 255);
    checkPixel(px, stride, 1u, 1u, 0, 255, 0, 255);
    XgArena_Destroy(arena);
}

/* ── 层内契约：解码器输出**直通** RGBA（预乘在导入侧） ─────────────────── */

XG_TEST(DrawPng, LayerDecoderOutputsStraightRgba) {
    pngfix::Spec spec;
    spec.width = 1u;
    spec.height = 1u;
    spec.colorType = 6u;
    spec.channels = 4u;
    const std::vector<uint8_t> png = pngfix::build(spec, solidRows(1u, 1u, 0xFF000080u));

    std::vector<uint8_t> pixels(4u, 0u);
    XgI_DrawPngDiag diag;
    const XgStatus st = XgI_DrawPng_Decode(png.data(), png.size(), nullptr, pixels.data(), 4, 1u,
                                            1u, &diag);
    CHECK_EQ(st, XG_OK);
    /* 直通：R 仍是 255（未预乘）⇒ 导入侧才做预乘（05 篇 §8.4） */
    CHECK_EQ(static_cast<int>(pixels[0]), 255);
    CHECK_EQ(static_cast<int>(pixels[1]), 0);
    CHECK_EQ(static_cast<int>(pixels[2]), 0);
    CHECK_EQ(static_cast<int>(pixels[3]), 128);
}
