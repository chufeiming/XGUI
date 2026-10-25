/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestDecoderPlugin.cpp
 *  模块:   tests（单元测试） / draw（L2 图像） / decoder（可插拔解码器契约）
 *  职责:   验证"第三方可插拔解码器"契约**真的够用**（注册 → 公共入口 → 拿到像素）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件里有两个"真的第三方解码器"**（不是桩、不是恒真断言）：一个走**新
 *      契约**（层内 `XgI_DrawDecoderVTable`），一个走**旧契约**（公共面
 *      `XgImageDecoderVTable`）。两者都实现一个**真实的小格式**（"XGT1"/"XGT2"：
 *      魔数 + 宽高 + 直通 RGBA 像素），并**经注册表注册、经公共解码入口
 *      `XgImage_Decode` 被选中**，最后**逐像素断言**拿到的值。
 *
 *      **证明的是"契约够用"，不是"注册成功"**：若契约缺了输出缓冲 / 格式信息 /
 *      限额 / arena 中的任何一项，插件就**写不出像素**，用例必然红；插件还必须
 *      能看到**限额**（否则它无从遵守防炸弹纪律）与**arena**（临时缓冲的归属）。
 *
 *      **像素语义被钉死**：解码器写**直通（非预乘）RGBA8**，**核心在导入侧统一
 *      预乘**（公共头"内部一律预乘 alpha"；05 篇 §8.4）⇒ 半透明像素断言的是
 *      **预乘后**的数值。**注册表是进程级且不可卸载** ⇒ 插件的"认领"行为必须由
 *      **全局开关**控制（`gPngClaimEnabled`），否则它会污染后续用例（注册表没有
 *      "注销"这一说）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、draw/image、draw/internal/decoder（白盒私有头）、
 *          draw/internal/geometry（XgImageData 布局，白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（第三方解码器契约的端到端验证：新契约 + 旧契约 +
 *                    宿主插件优先于内建 + 限额前置 + 失败不写出参）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/XGUI.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Draw/Image.h"

#include "Draw/Internal/Decoder.h"
#include "Draw/Internal/Geometry.h"

#include <cstring>
#include <vector>

#include "PngFixture.h"

namespace {

/* ── 测试专用格式 XGT1 / XGT2 ────────────────────────────────────────────
 * 字节布局：魔数(4) + 宽(u32 LE) + 高(u32 LE) + 直通 RGBA 像素(w*h*4)。
 * ---------------------------------------------------------------------- */

constexpr char kXgt1Magic[4] = {'X', 'G', 'T', '1'};
constexpr char kXgt2Magic[4] = {'X', 'G', 'T', '2'};
constexpr size_t kXgtHeaderSize = 12u;  /* 魔数(4) + 宽(4) + 高(4) */

/// 写 u32 小端。
void putU32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

/// 读 u32 小端。
uint32_t getU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

/// 造一个 XGT 字节流（魔数 + 宽高 + 像素）。
std::vector<uint8_t> makeXgt(const char* magic, uint32_t width, uint32_t height,
                             const std::vector<uint8_t>& pixels) {
    std::vector<uint8_t> out;
    out.insert(out.end(), magic, magic + 4);
    putU32(out, width);
    putU32(out, height);
    out.insert(out.end(), pixels.begin(), pixels.end());
    return out;
}

/// 造 2×2 的直通 RGBA 像素（红不透明 / 绿半透明 / 蓝四分透明 / 杂色）。
std::vector<uint8_t> samplePixels() {
    return {255u, 0u, 0u, 255u, 0u, 255u, 0u, 128u, 0u, 0u, 255u, 64u, 10u, 20u, 30u, 40u};
}

/* ── 新契约插件（XGT1）的可观测状态 ─────────────────────────────────────── */

bool     gXgtProbeCalled = false;
bool     gXgtHeaderCalled = false;
bool     gXgtDecodeCalled = false;
uint32_t gXgtStride = 0u;
uint32_t gXgtWidth = 0u;
uint32_t gXgtHeight = 0u;
XgArena* gXgtArena = nullptr;
uint64_t gXgtMaxBytes = 0u;
uint64_t gXgtMaxPixels = 0u;
uint32_t gXgtMaxDimension = 0u;
uint32_t gXgtMaxTimeMs = 0u;
XgStatus gXgtFailWith = XG_OK;

/// 复位新契约插件的可观测状态。
void resetXgtState() {
    gXgtProbeCalled = false;
    gXgtHeaderCalled = false;
    gXgtDecodeCalled = false;
    gXgtStride = 0u;
    gXgtWidth = 0u;
    gXgtHeight = 0u;
    gXgtArena = nullptr;
    gXgtMaxBytes = 0u;
    gXgtMaxPixels = 0u;
    gXgtMaxDimension = 0u;
    gXgtMaxTimeMs = 0u;
    gXgtFailWith = XG_OK;
}

/* ── "认领 PNG"的宿主插件（用来验"宿主插件优先于内建"） ───────────────── */

bool gPngClaimEnabled = false;
bool gPngClaimDecodeCalled = false;

/* ── 旧契约插件（XGT2）的可观测状态 ─────────────────────────────────────── */

bool gLegacyDecodeCalled = false;

/* ── 公共入口用的小工具 ─────────────────────────────────────────────────── */

/// 解码并取回像素（成功返回 true）。
bool decodePixels(const std::vector<uint8_t>& blob, XgArena* arena, const uint8_t** px,
                   int32_t* stride) {
    XgImageData* image = nullptr;
    if (XgImage_Decode(blob.data(), blob.size(), nullptr, arena, &image) != XG_OK) {
        return false;
    }
    XgTextureFormat format = XG_TEXFMT_A8;
    return XgImage_AskPixels(image, px, stride, &format) == XG_OK;
}

/// 断言某个像素（逐通道）；缓冲为空时只记失败、不解引用。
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

}  // namespace

/* 解码器回调必须与层内头（extern "C" 内声明的函数指针类型）语言链接一致。 */
extern "C" {

/* ── 新契约插件（XGT1） ─────────────────────────────────────────────────── */

static XgStatus xgt1Probe(void* self, const void* data, size_t size, XgImageFormat* outFormat) {
    (void)self;
    if (data == nullptr || outFormat == nullptr) {
        return XG_BAD_PARAM;
    }
    if (size < kXgtHeaderSize) {
        return XG_DRAW_IMAGE_DECODE;
    }
    if (std::memcmp(data, kXgt1Magic, 4u) != 0) {
        return XG_DRAW_IMAGE_DECODE;
    }
    gXgtProbeCalled = true;
    /* 公共枚举里**没有**第三方格式的槽位 ⇒ 只能报 UNKNOWN（缺口见交付报告 §3） */
    *outFormat = XG_IMAGE_FORMAT_UNKNOWN;
    return XG_OK;
}

static XgStatus xgt1Header(void* self, const void* data, size_t size, XgImageInfo* outInfo) {
    (void)self;
    if (data == nullptr || outInfo == nullptr) {
        return XG_BAD_PARAM;
    }
    if (size < kXgtHeaderSize) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    if (std::memcmp(p, kXgt1Magic, 4u) != 0) {
        return XG_DRAW_IMAGE_DECODE;
    }
    gXgtHeaderCalled = true;
    outInfo->width = getU32(p + 4);
    outInfo->height = getU32(p + 8);
    outInfo->format = XG_IMAGE_FORMAT_UNKNOWN;
    outInfo->space = XG_COLORSPACE_SRGB;
    outInfo->hasAlpha = true;
    return XG_OK;
}

static XgStatus xgt1Decode(void* self, const void* data, size_t size, const XgDecodeLimits* limits,
                            const XgI_DrawDecodeTarget* target, XgI_DrawDecoderDiag* outDiag) {
    (void)self;
    if (data == nullptr || target == nullptr || target->pixels == nullptr || limits == nullptr) {
        return XG_BAD_PARAM;
    }
    gXgtDecodeCalled = true;
    /* 记录插件**实际拿到**的上下文（契约完备性的可观测证据） */
    gXgtStride = static_cast<uint32_t>(target->stride);
    gXgtWidth = target->width;
    gXgtHeight = target->height;
    gXgtArena = target->arena;
    gXgtMaxBytes = limits->maxBytes;
    gXgtMaxPixels = limits->maxPixels;
    gXgtMaxDimension = limits->maxDimension;
    gXgtMaxTimeMs = limits->maxTimeMs;

    if (gXgtFailWith != XG_OK) {
        if (outDiag != nullptr) {
            outDiag->status = gXgtFailWith;
            outDiag->fileOffset = 0u;
        }
        return gXgtFailWith;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    if (std::memcmp(p, kXgt1Magic, 4u) != 0) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const uint64_t needed = static_cast<uint64_t>(target->width) *
                            static_cast<uint64_t>(target->height) * 4ull;
    if (size < kXgtHeaderSize + needed) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const uint8_t* src = p + kXgtHeaderSize;
    for (uint32_t row = 0u; row < target->height; ++row) {
        uint8_t* dst = target->pixels + static_cast<ptrdiff_t>(row) * target->stride;
        std::memcpy(dst, src + static_cast<size_t>(row) * target->width * 4u,
                    static_cast<size_t>(target->width) * 4u);
    }
    return XG_OK;
}

/// 新契约插件的函数表（**静态存储期**：注册表只存指针）。
const XgI_DrawDecoderVTable kXgt1VTable = {
    XG_I_DRAW_DECODER_ABI_VERSION, "xgt1-test-decoder", xgt1Probe, xgt1Header, xgt1Decode,
    nullptr,
};

/* ── "认领 PNG"的宿主插件 ──────────────────────────────────────────────── */

static XgStatus pngClaimProbe(void* self, const void* data, size_t size, XgImageFormat* outFormat) {
    (void)self;
    if (data == nullptr || outFormat == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ 只有开关打开时才认领 PNG ⇒ 否则会污染后续所有 PNG 用例
     *   （注册表**没有注销**这一说 ⇒ 这是"宿主插件优先"用例的安全阀）。 */
    if (!gPngClaimEnabled || size < 24u) {
        return XG_DRAW_IMAGE_DECODE;
    }
    static const uint8_t kSig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    if (std::memcmp(data, kSig, 8u) != 0) {
        return XG_DRAW_IMAGE_DECODE;
    }
    *outFormat = XG_IMAGE_FORMAT_PNG;
    return XG_OK;
}

static XgStatus pngClaimHeader(void* self, const void* data, size_t size, XgImageInfo* outInfo) {
    (void)self;
    if (data == nullptr || outInfo == nullptr || size < 24u) {
        return XG_BAD_PARAM;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    outInfo->width = (static_cast<uint32_t>(p[16]) << 24) | (static_cast<uint32_t>(p[17]) << 16) |
                     (static_cast<uint32_t>(p[18]) << 8) | static_cast<uint32_t>(p[19]);
    outInfo->height = (static_cast<uint32_t>(p[20]) << 24) | (static_cast<uint32_t>(p[21]) << 16) |
                      (static_cast<uint32_t>(p[22]) << 8) | static_cast<uint32_t>(p[23]);
    outInfo->format = XG_IMAGE_FORMAT_PNG;
    outInfo->space = XG_COLORSPACE_SRGB;
    outInfo->hasAlpha = true;
    return XG_OK;
}

static XgStatus pngClaimDecode(void* self, const void* data, size_t size,
                                const XgDecodeLimits* limits, const XgI_DrawDecodeTarget* target,
                                XgI_DrawDecoderDiag* outDiag) {
    (void)self;
    (void)data;
    (void)size;
    (void)limits;
    (void)outDiag;
    if (target == nullptr || target->pixels == nullptr) {
        return XG_BAD_PARAM;
    }
    gPngClaimDecodeCalled = true;
    /* 一律填成品红 ⇒ 与内建 PNG 的结果**必然不同**（便于断言"走的是插件"） */
    for (uint32_t row = 0u; row < target->height; ++row) {
        uint8_t* dst = target->pixels + static_cast<ptrdiff_t>(row) * target->stride;
        for (uint32_t col = 0u; col < target->width; ++col) {
            uint8_t* px = dst + static_cast<ptrdiff_t>(col) * 4;
            px[0] = 255u;
            px[1] = 0u;
            px[2] = 255u;
            px[3] = 255u;
        }
    }
    return XG_OK;
}

const XgI_DrawDecoderVTable kPngClaimVTable = {
    XG_I_DRAW_DECODER_ABI_VERSION, "png-claim-test-decoder", pngClaimProbe, pngClaimHeader,
    pngClaimDecode, nullptr,
};

/* ── 旧契约插件（XGT2） ────────────────────────────────────────────────── */

static XgStatus xgt2Probe(const void* data, size_t size, XgImageFormat* outFormat) {
    if (data == nullptr || outFormat == nullptr) {
        return XG_BAD_PARAM;
    }
    if (size < kXgtHeaderSize || std::memcmp(data, kXgt2Magic, 4u) != 0) {
        return XG_DRAW_IMAGE_DECODE;
    }
    *outFormat = XG_IMAGE_FORMAT_UNKNOWN;
    return XG_OK;
}

static XgStatus xgt2Header(const void* data, size_t size, XgImageInfo* outInfo) {
    if (data == nullptr || outInfo == nullptr || size < kXgtHeaderSize) {
        return XG_BAD_PARAM;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    outInfo->width = getU32(p + 4);
    outInfo->height = getU32(p + 8);
    outInfo->format = XG_IMAGE_FORMAT_UNKNOWN;
    outInfo->space = XG_COLORSPACE_SRGB;
    outInfo->hasAlpha = true;
    return XG_OK;
}

static XgStatus xgt2Decode(const void* data, size_t size, const XgDecodeLimits* limits,
                            XgImageData* outImage) {
    (void)limits;
    if (data == nullptr || outImage == nullptr || outImage->pixels == nullptr) {
        return XG_BAD_PARAM;
    }
    gLegacyDecodeCalled = true;
    const uint8_t* p = static_cast<const uint8_t*>(data);
    if (std::memcmp(p, kXgt2Magic, 4u) != 0) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const uint64_t needed = static_cast<uint64_t>(outImage->width) *
                            static_cast<uint64_t>(outImage->height) * 4ull;
    if (size < kXgtHeaderSize + needed) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const uint8_t* src = p + kXgtHeaderSize;
    for (uint32_t row = 0u; row < outImage->height; ++row) {
        uint8_t* dst = outImage->pixels + static_cast<ptrdiff_t>(row) * outImage->stride;
        std::memcpy(dst, src + static_cast<size_t>(row) * outImage->width * 4u,
                    static_cast<size_t>(outImage->width) * 4u);
    }
    return XG_OK;
}

/// 旧契约插件的函数表（**静态存储期**）。
const XgImageDecoderVTable kXgt2VTable = {
    XGUI_ABI_VERSION, "xgt2-legacy-test-decoder", xgt2Probe, xgt2Header, xgt2Decode, nullptr,
};

}  // extern "C"

namespace {

/// 注册新契约插件（**幂等**：注册表不可卸载 ⇒ 第二次起返回 ALREADY_EXISTS）。
XgStatus ensureXgt1Registered() {
    const XgStatus st = XgI_DrawDecoder_Register(&kXgt1VTable, nullptr);
    return (st == XG_ALREADY_EXISTS) ? XG_OK : st;
}

/// 注册"认领 PNG"的宿主插件（幂等）。
XgStatus ensurePngClaimRegistered() {
    const XgStatus st = XgI_DrawDecoder_Register(&kPngClaimVTable, nullptr);
    return (st == XG_ALREADY_EXISTS) ? XG_OK : st;
}

/// 注册旧契约插件（幂等）。
XgStatus ensureXgt2Registered() {
    const XgStatus st = XgImage_RegisterDecoder(&kXgt2VTable, nullptr);
    return (st == XG_ALREADY_EXISTS) ? XG_OK : st;
}

}  // namespace

/* ── 端到端：第三方解码器 ⇒ 注册表 ⇒ 公共入口 ⇒ 真的拿到像素 ───────────── */

XG_TEST(DecoderPlugin, ThirdPartyDecoderProducesPixelsThroughPublicEntry) {
    CHECK_EQ(ensureXgt1Registered(), XG_OK);
    resetXgtState();

    const std::vector<uint8_t> blob = makeXgt(kXgt1Magic, 2u, 2u, samplePixels());
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(blob, arena, &px, &stride));

    /* 公共入口**真的**走到了插件（不是只证明"注册成功"） */
    CHECK(gXgtProbeCalled);
    CHECK(gXgtHeaderCalled);
    CHECK(gXgtDecodeCalled);

    /* 插件拿到的**上下文**必须完整：输出缓冲 + 尺寸 + arena + 限额 */
    CHECK_EQ(gXgtStride, 8u);
    CHECK_EQ(gXgtWidth, 2u);
    CHECK_EQ(gXgtHeight, 2u);
    CHECK(gXgtArena != nullptr);
    CHECK_EQ(gXgtMaxBytes, static_cast<long long>(XG_IMAGE_DEFAULT_MAX_BYTES));
    CHECK_EQ(gXgtMaxPixels, static_cast<long long>(XG_IMAGE_DEFAULT_MAX_PIXELS));
    CHECK_EQ(gXgtMaxDimension, static_cast<long long>(XG_IMAGE_DEFAULT_MAX_DIMENSION));
    CHECK_EQ(gXgtMaxTimeMs, static_cast<long long>(XG_IMAGE_DEFAULT_MAX_TIME_MS));

    /* 插件写的是**直通** RGBA；**核心在导入侧统一预乘** ⇒ 断言预乘后的值 */
    checkPixel(px, stride, 0u, 0u, 255, 0, 0, 255);
    checkPixel(px, stride, 1u, 0u, 0, 128, 0, 128);
    checkPixel(px, stride, 0u, 1u, 0, 0, 64, 64);
    checkPixel(px, stride, 1u, 1u, 2, 3, 5, 40);
    XgArena_Destroy(arena);
}

XG_TEST(DecoderPlugin, DecodedMetadataReportsThirdPartyFormatAsUnknown) {
    CHECK_EQ(ensureXgt1Registered(), XG_OK);
    const std::vector<uint8_t> blob = makeXgt(kXgt1Magic, 2u, 2u, samplePixels());
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    XgImageData* image = nullptr;
    CHECK_EQ(XgImage_Decode(blob.data(), blob.size(), nullptr, arena, &image), XG_OK);
    CHECK(image != nullptr);
    if (image != nullptr) {
        XgImageInfo info;
        CHECK_EQ(XgImage_AskInfo(image, &info), XG_OK);
        CHECK_EQ(info.width, 2u);
        CHECK_EQ(info.height, 2u);
        CHECK(info.hasAlpha);
        /* 公共枚举**没有**第三方格式的槽位 ⇒ 只能是 UNKNOWN（缺口见交付报告 §3） */
        CHECK_EQ(static_cast<int>(info.format), static_cast<int>(XG_IMAGE_FORMAT_UNKNOWN));
    }
    XgArena_Destroy(arena);
}

/* ── 注册契约：同名 / 缺成员 / ABI 版本 ────────────────────────────────── */

XG_TEST(DecoderPlugin, RegistrationRejectsInvalidVtables) {
    CHECK_EQ(XgI_DrawDecoder_Register(nullptr, nullptr), XG_BAD_PARAM);

    XgI_DrawDecoderVTable broken = kXgt1VTable;
    broken.name = nullptr;
    CHECK_EQ(XgI_DrawDecoder_Register(&broken, nullptr), XG_BAD_PARAM);

    broken = kXgt1VTable;
    broken.decode = nullptr;
    CHECK_EQ(XgI_DrawDecoder_Register(&broken, nullptr), XG_BAD_PARAM);

    broken = kXgt1VTable;
    broken.probe = nullptr;
    CHECK_EQ(XgI_DrawDecoder_Register(&broken, nullptr), XG_BAD_PARAM);

    /* ABI 版本不匹配 ⇒ 直接拒绝（19 篇 §5：不做"尽力而为"的调用） */
    broken = kXgt1VTable;
    broken.abiVersion = XG_I_DRAW_DECODER_ABI_VERSION + 1u;
    CHECK_EQ(XgI_DrawDecoder_Register(&broken, nullptr), XG_BAD_PARAM);
}

XG_TEST(DecoderPlugin, DuplicateRegistrationReportsAlreadyExists) {
    const XgStatus first = XgI_DrawDecoder_Register(&kXgt1VTable, nullptr);
    const XgStatus second = XgI_DrawDecoder_Register(&kXgt1VTable, nullptr);
    CHECK(first == XG_OK || first == XG_ALREADY_EXISTS);
    CHECK_EQ(second, XG_ALREADY_EXISTS);
}

/* ── 宿主插件优先于内建 ────────────────────────────────────────────────── */

XG_TEST(DecoderPlugin, HostPluginWinsOverBuiltinPng) {
    CHECK_EQ(ensurePngClaimRegistered(), XG_OK);
    gPngClaimEnabled = true;
    gPngClaimDecodeCalled = false;

    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 2u;
    spec.colorType = 6u;
    spec.channels = 4u;
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({1u, 2u, 3u, 255u, 4u, 5u, 6u, 255u});
    rows.push_back({7u, 8u, 9u, 255u, 10u, 11u, 12u, 255u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(png, arena, &px, &stride));

    /* 走的是**宿主插件**（不是内建 PNG）⇒ 拿到的是插件写的品红 */
    CHECK(gPngClaimDecodeCalled);
    checkPixel(px, stride, 0u, 0u, 255, 0, 255, 255);
    checkPixel(px, stride, 1u, 1u, 255, 0, 255, 255);

    /* ★ 安全阀：关掉开关 ⇒ 后续 PNG 用例重新走内建（注册表不可注销） */
    gPngClaimEnabled = false;
    XgArena_Destroy(arena);
}

/* ── 失败契约：失败码透传 + 失败不写出参 ───────────────────────────────── */

XG_TEST(DecoderPlugin, PluginFailurePropagatesAndLeavesOutParamUnwritten) {
    CHECK_EQ(ensureXgt1Registered(), XG_OK);
    resetXgtState();
    const std::vector<uint8_t> blob = makeXgt(kXgt1Magic, 2u, 2u, samplePixels());

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    XgImageData* image = reinterpret_cast<XgImageData*>(0x1);  /* 哨兵：失败时不得被改写 */

    gXgtFailWith = XG_DRAW_IMAGE_DECODE;
    CHECK_EQ(XgImage_Decode(blob.data(), blob.size(), nullptr, arena, &image), XG_DRAW_IMAGE_DECODE);
    CHECK(image == reinterpret_cast<XgImageData*>(0x1));  /* 失败不写出参 */

    gXgtFailWith = XG_UNSUPPORTED;
    image = reinterpret_cast<XgImageData*>(0x1);
    CHECK_EQ(XgImage_Decode(blob.data(), blob.size(), nullptr, arena, &image), XG_UNSUPPORTED);
    CHECK(image == reinterpret_cast<XgImageData*>(0x1));  /* 失败不写出参 */

    gXgtFailWith = XG_OK;
    XgArena_Destroy(arena);
}

/* ── 限额：闸门必须在插件解码**之前**生效 ─────────────────────────────── */

XG_TEST(DecoderPlugin, LimitIsEnforcedBeforePluginDecode) {
    CHECK_EQ(ensureXgt1Registered(), XG_OK);
    resetXgtState();

    /* 声明 1e5×1e5 的"炸弹"：文件只有 12 字节 */
    const std::vector<uint8_t> bomb = makeXgt(kXgt1Magic, 100000u, 100000u, {});
    CHECK(bomb.size() < 64u);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    size_t usedBefore = 0u;
    size_t usedAfter = 0u;
    XgArena_AskUsage(arena, &usedBefore, nullptr);
    XgImageData* image = nullptr;
    const XgStatus st = XgImage_Decode(bomb.data(), bomb.size(), nullptr, arena, &image);
    XgArena_AskUsage(arena, &usedAfter, nullptr);

    CHECK_EQ(st, XG_DRAW_IMAGE_LIMIT);
    CHECK(image == nullptr);
    /* 插件的解码回调**未被调用** ⇒ 拒绝发生在解码之前 */
    CHECK(!gXgtDecodeCalled);
    /* arena 用量零增长 ⇒ 没有任何按声明尺寸的分配发生 */
    CHECK_EQ(usedAfter, usedBefore);
    XgArena_Destroy(arena);
}

/* ── 旧契约仍然可用（公共面 ABI 未破） ────────────────────────────────── */

XG_TEST(DecoderPlugin, LegacyContractStillRoutesThroughPublicEntry) {
    CHECK_EQ(ensureXgt2Registered(), XG_OK);
    gLegacyDecodeCalled = false;

    const std::vector<uint8_t> blob = makeXgt(kXgt2Magic, 2u, 2u, samplePixels());
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    CHECK(decodePixels(blob, arena, &px, &stride));

    /* 旧契约的插件**也被公共入口选中并真的解出了像素** */
    CHECK(gLegacyDecodeCalled);
    /* 像素语义与新契约**统一**：直通写入 ⇒ 核心预乘 */
    checkPixel(px, stride, 0u, 0u, 255, 0, 0, 255);
    checkPixel(px, stride, 1u, 0u, 0, 128, 0, 128);
    XgArena_Destroy(arena);
}

/* ── 注册表自述 ────────────────────────────────────────────────────────── */

XG_TEST(DecoderPlugin, RegistryReportsBuiltinsAndPlugins) {
    CHECK_EQ(XgI_DrawDecoder_EnsureBuiltins(), XG_OK);
    const uint32_t count = XgI_DrawDecoder_Count();
    /* 至少两个内建（BMP / PNG）+ 本文件注册的插件 */
    CHECK(count >= 4u);
    /* 幂等：再调一次不会重复注册 */
    CHECK_EQ(XgI_DrawDecoder_EnsureBuiltins(), XG_OK);
    CHECK_EQ(XgI_DrawDecoder_Count(), count);
}
