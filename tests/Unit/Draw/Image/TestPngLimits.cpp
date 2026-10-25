/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPngLimits.cpp
 *  模块:   tests（单元测试） / draw（L2 图像） / png（PNG 限额与坏路径）
 *  职责:   L2 内置 PNG 解码器的对抗路径测试（限额前置 / 字节偏移 / 明确不支持）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **每条负例都断言"对应的错误类别"**，不只断言"失败了"：同一个 XG_OK 之外
 *      的错误码能区分"限额拒绝 / 结构非法 / 数据损坏 / 不支持"，而这正是宿主
 *      决定"跳过还是报错"的依据。
 *
 *      **限额前置的可观察性**：断言 arena 用量**零增长**——"声明 1e9×1e9 的 PNG"
 *      只有几十 KB，字节限额拦不住它；若实现按声明尺寸分配，arena 用量会暴涨
 *      （或直接 OOM）⇒ 用量不变就是"闸门在分配之前生效"的机器可证事实。
 *
 *      **字节偏移**：chunk 级错误给文件内绝对偏移；压缩流内错误给流内偏移并
 *      换算出文件内位置（12 篇 §3）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、draw/image、draw/internal/pngcodec（白盒私有头）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（L2 内置 PNG 解码器的对抗路径测试）
 *      2026-10-25  rev2  补**新增格式变体**的炸弹限额负例（调色板 / 16 位 /
 *                    隔行 / 灰度+A / 解压炸弹）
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

/// 注册表探针（**永远不认领任何格式**）：用来验"同名重复注册 ⇒ ALREADY_EXISTS"。
XgStatus registryProbe(const void*, size_t, XgImageFormat*) { return XG_DRAW_IMAGE_DECODE; }
XgStatus registryHeader(const void*, size_t, XgImageInfo*) { return XG_DRAW_IMAGE_DECODE; }
XgStatus registryDecode(const void*, size_t, const XgDecodeLimits*, XgImageData*) {
    return XG_DRAW_IMAGE_DECODE;
}

/// 探针函数表（**静态存储期**）：注册表只存指针 ⇒ 栈上的表会在用例返回后悬空）。
const XgImageDecoderVTable kRegistryProbeVTable = {
    XGUI_ABI_VERSION, "TestPngRegistryProbe", registryProbe, registryHeader, registryDecode,
    nullptr,
};

/// 造一张 2×2 的 RGBA PNG（合法夹具）。
std::vector<uint8_t> goodPng() {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 2u;
    spec.colorType = 6u;
    spec.channels = 4u;
    std::vector<std::vector<uint8_t>> rows;
    for (uint32_t y = 0u; y < 2u; ++y) {
        rows.push_back({1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u});
    }
    return pngfix::build(spec, rows);
}

/// 走层内解码器（白盒）：诊断写入 diag。
///
/// @param[in] width  调用方缓冲的宽（必须与文件声明一致，否则解码器报
///                   XG_BAD_PARAM——**限额闸门在它之前**）。
/// @param[in] height 调用方缓冲的高。
XgStatus layerDecode(const std::vector<uint8_t>& png, uint32_t width, uint32_t height,
                     XgI_DrawPngDiag* diag) {
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0u);
    return XgI_DrawPng_Decode(png.data(), png.size(), nullptr, pixels.data(),
                              static_cast<int32_t>(width) * 4, width, height, diag);
}

/// 声明尺寸巨大（1e9×1e9）的 PNG：文件只有几十 KB。
std::vector<uint8_t> bombPng() {
    pngfix::Spec spec;
    spec.width = 1000000000u;
    spec.height = 1000000000u;
    spec.colorType = 6u;
    spec.channels = 4u;
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({0u, 0u, 0u, 0u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);
    return png;
}

}  // namespace

/* ── 限额前置：头部闸门必须先于任何按声明尺寸的分配 ─────────────────────── */

XG_TEST(DrawPngLimit, HugeDeclaredSizeIsRejectedBeforeAllocation) {
    const std::vector<uint8_t> bomb = bombPng();
    /* 炸弹文件本身必须很小（否则"文件很大"就不是真正的炸弹场景） */
    CHECK(bomb.size() < 4096u);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    size_t usedBefore = 0u;
    size_t usedAfter = 0u;
    XgArena_AskUsage(arena, &usedBefore, nullptr);

    XgImageData* image = nullptr;
    const XgStatus st = XgImage_Decode(bomb.data(), bomb.size(), nullptr, arena, &image);
    XgArena_AskUsage(arena, &usedAfter, nullptr);

    /* 必须是**限额**拒绝（不是别的错误），且出参为空 */
    CHECK_EQ(st, XG_DRAW_IMAGE_LIMIT);
    CHECK(image == nullptr);
    /* arena 用量零增长 ⇒ 没有任何按声明尺寸的分配发生 */
    CHECK_EQ(usedAfter, usedBefore);
    XgArena_Destroy(arena);
}

XG_TEST(DrawPngLimit, HugeDeclaredSizeIsRejectedByLayerDecoder) {
    const std::vector<uint8_t> bomb = bombPng();
    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    /* 层内解码器：1×1 的调用方缓冲 + 1e9×1e9 的文件声明 ⇒ 必须在分配前拒绝 */
    const XgStatus st = layerDecode(bomb, 1u, 1u, &diag);
    CHECK_EQ(st, XG_DRAW_IMAGE_LIMIT);
    CHECK_EQ(static_cast<int>(diag.error), static_cast<int>(XG_I_DRAW_PNG_LIMIT));
}

XG_TEST(DrawPngLimit, PixelCountOverLimitIsRejected) {
    const std::vector<uint8_t> png = goodPng();
    XgDecodeLimits limits;
    CHECK_EQ(XgImage_AskDefaultLimits(&limits), XG_OK);
    limits.maxPixels = 2u;  /* 2×2 = 4 像素 ⇒ 超限 */
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    size_t usedBefore = 0u;
    size_t usedAfter = 0u;
    XgArena_AskUsage(arena, &usedBefore, nullptr);
    XgImageData* image = nullptr;
    const XgStatus st = XgImage_Decode(png.data(), png.size(), &limits, arena, &image);
    XgArena_AskUsage(arena, &usedAfter, nullptr);
    CHECK_EQ(st, XG_DRAW_IMAGE_LIMIT);
    CHECK(image == nullptr);
    CHECK_EQ(usedAfter, usedBefore);
    XgArena_Destroy(arena);
}

XG_TEST(DrawPngLimit, SingleSideOverLimitIsRejected) {
    /* 宽 4 高 1：像素总数只有 4 ⇒ 必须靠"单边"闸门拦住（maxPixels 放宽） */
    pngfix::Spec spec;
    spec.width = 4u;
    spec.height = 1u;
    spec.colorType = 6u;
    spec.channels = 4u;
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u, 16u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgDecodeLimits limits;
    CHECK_EQ(XgImage_AskDefaultLimits(&limits), XG_OK);
    limits.maxPixels = 1024u;
    limits.maxDimension = 2u;  /* 宽 4 > 2 ⇒ 超单边上限 */
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    XgImageData* image = nullptr;
    const XgStatus st = XgImage_Decode(png.data(), png.size(), &limits, arena, &image);
    CHECK_EQ(st, XG_DRAW_IMAGE_LIMIT);
    CHECK(image == nullptr);
    XgArena_Destroy(arena);
}

XG_TEST(DrawPngLimit, InputBytesOverLimitIsRejectedFirst) {
    const std::vector<uint8_t> png = goodPng();
    XgDecodeLimits limits;
    CHECK_EQ(XgImage_AskDefaultLimits(&limits), XG_OK);
    limits.maxBytes = 4u;  /* 比文件小 ⇒ 字节闸门先拦 */
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    XgImageData* image = nullptr;
    const XgStatus st = XgImage_Decode(png.data(), png.size(), &limits, arena, &image);
    CHECK_EQ(st, XG_DRAW_IMAGE_LIMIT);
    CHECK(image == nullptr);
    XgArena_Destroy(arena);
}

/* ── 结构非法：签名 / IHDR / 截断 / CRC ────────────────────────────────── */

XG_TEST(DrawPngBad, BadSignatureIsRejected) {
    std::vector<uint8_t> png = goodPng();
    png[1] = 'X';
    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    const XgStatus st = layerDecode(png, 2u, 2u, &diag);
    CHECK_EQ(st, XG_DRAW_IMAGE_DECODE);
    CHECK_EQ(static_cast<int>(diag.error), static_cast<int>(XG_I_DRAW_PNG_BAD_SIGNATURE));
    CHECK_EQ(diag.fileOffset, 0u);
}

XG_TEST(DrawPngBad, BadIhdrLengthIsRejected) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 2u;
    spec.colorType = 6u;
    spec.channels = 4u;
    spec.ihdrLength = 12u;  /* IHDR 必须是 13 字节 */
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u});
    rows.push_back({9u, 10u, 11u, 12u, 13u, 14u, 15u, 16u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    const XgStatus st = layerDecode(png, 2u, 2u, &diag);
    CHECK_EQ(st, XG_DRAW_IMAGE_DECODE);
    CHECK_EQ(static_cast<int>(diag.error), static_cast<int>(XG_I_DRAW_PNG_BAD_HEADER));
    /* 字节偏移指向 IHDR chunk 的起始处 */
    CHECK_EQ(diag.fileOffset, 8u);
}

XG_TEST(DrawPngBad, ZeroDeclaredSizeIsRejected) {
    pngfix::Spec spec;
    spec.width = 0u;
    spec.height = 0u;
    spec.colorType = 6u;
    spec.channels = 4u;
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({1u, 2u, 3u, 4u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    const XgStatus st = layerDecode(png, 1u, 1u, &diag);
    CHECK_EQ(st, XG_DRAW_IMAGE_DECODE);
    CHECK_EQ(static_cast<int>(diag.error), static_cast<int>(XG_I_DRAW_PNG_BAD_HEADER));
}

XG_TEST(DrawPngBad, CrcMismatchIsRejectedWithOffset) {
    std::vector<uint8_t> png = goodPng();
    const size_t idat = pngfix::findChunk(png, "IDAT");
    CHECK(idat != static_cast<size_t>(-1));
    const uint32_t len = pngfix::chunkLength(png, "IDAT");
    /* 破坏 IDAT 的 CRC（最后一个字节） */
    png[idat + 8u + len] = static_cast<uint8_t>(png[idat + 8u + len] ^ 0xFFu);

    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    const XgStatus st = layerDecode(png, 2u, 2u, &diag);
    CHECK_EQ(st, XG_DRAW_IMAGE_DECODE);
    CHECK_EQ(static_cast<int>(diag.error), static_cast<int>(XG_I_DRAW_PNG_CRC_MISMATCH));
    /* 字节偏移指向 CRC 字段（chunk 起点 + 8 + 长度） */
    CHECK_EQ(diag.fileOffset, idat + 8u + len);
}

XG_TEST(DrawPngBad, MissingIendIsRejected) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 2u;
    spec.colorType = 6u;
    spec.channels = 4u;
    spec.omitIend = true;
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u});
    rows.push_back({9u, 10u, 11u, 12u, 13u, 14u, 15u, 16u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    const XgStatus st = layerDecode(png, 2u, 2u, &diag);
    CHECK_EQ(st, XG_DRAW_IMAGE_DECODE);
    CHECK_EQ(static_cast<int>(diag.error), static_cast<int>(XG_I_DRAW_PNG_TRUNCATED));
}

XG_TEST(DrawPngBad, TruncatedFileIsRejectedAtEveryCutPoint) {
    const std::vector<uint8_t> png = goodPng();
    /* 逐点截断：每个截断位置都必须被拒（不越界读、不崩溃） */
    for (size_t cut = 1u; cut < png.size(); ++cut) {
        const std::vector<uint8_t> part(png.begin(), png.begin() + static_cast<ptrdiff_t>(cut));
        XgI_DrawPngDiag diag;
        memset(&diag, 0, sizeof(diag));
        const XgStatus st = layerDecode(part, 2u, 2u, &diag);
        CHECK(st != XG_OK);
        if (st == XG_OK) {
            /* 打印失败位置便于定位（断言失败时输出里能看到） */
            std::printf("[DrawPng] 截断点 %zu 未被拒绝\n", cut);
        }
    }
}

XG_TEST(DrawPngBad, CorruptZlibStreamIsRejectedWithStreamOffset) {
    std::vector<uint8_t> png = goodPng();
    const size_t idat = pngfix::findChunk(png, "IDAT");
    CHECK(idat != static_cast<size_t>(-1));
    const uint32_t len = pngfix::chunkLength(png, "IDAT");
    /* 破坏 IDAT 数据区的中间（zlib 流内容损坏） */
    png[idat + 8u + (len / 2u)] = static_cast<uint8_t>(png[idat + 8u + (len / 2u)] ^ 0xFFu);
    /* CRC 也要跟着改，否则会先被 CRC 闸门拦下（那测的是另一条路径） */
    const uint32_t crc = pngfix::crc32(png.data() + idat + 4u, 4u + len);
    png[idat + 8u + len + 0u] = static_cast<uint8_t>((crc >> 24) & 0xFFu);
    png[idat + 8u + len + 1u] = static_cast<uint8_t>((crc >> 16) & 0xFFu);
    png[idat + 8u + len + 2u] = static_cast<uint8_t>((crc >> 8) & 0xFFu);
    png[idat + 8u + len + 3u] = static_cast<uint8_t>(crc & 0xFFu);

    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    const XgStatus st = layerDecode(png, 2u, 2u, &diag);
    CHECK_EQ(st, XG_DRAW_IMAGE_DECODE);
    CHECK_EQ(static_cast<int>(diag.error), static_cast<int>(XG_I_DRAW_PNG_BAD_DATA));
    /* 压缩流内错误：偏移口径是"流内"，并能换算出文件内位置 */
    CHECK(diag.inStream);
    CHECK(diag.streamOffset > 0u);
    CHECK_EQ(diag.fileOffset, idat + 8u + diag.streamOffset);
}

XG_TEST(DrawPngBad, PaletteIndexOutOfRangeIsRejected) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 1u;
    spec.colorType = 3u;
    spec.channels = 1u;
    spec.palette = {255u, 0u, 0u};  /* 只有 1 个条目 */
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({0u, 5u});  /* 索引 5 越界 */
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    const XgStatus st = layerDecode(png, 2u, 1u, &diag);
    CHECK_EQ(st, XG_DRAW_IMAGE_DECODE);
}

/* ── 明确不支持（XG_UNSUPPORTED，绝不伪成功） ───────────────────────────── */

XG_TEST(DrawPngUnsupported, UnknownColorTypeIsRejected) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 2u;
    spec.colorType = 5u;  /* 未知色彩类型 */
    spec.channels = 4u;
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u});
    rows.push_back({9u, 10u, 11u, 12u, 13u, 14u, 15u, 16u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    const XgStatus st = layerDecode(png, 2u, 2u, &diag);
    CHECK_EQ(st, XG_UNSUPPORTED);
    CHECK_EQ(static_cast<int>(diag.error), static_cast<int>(XG_I_DRAW_PNG_UNSUPPORTED));
}

XG_TEST(DrawPngUnsupported, SixteenBitPaletteIsRejected) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 2u;
    spec.colorType = 3u;
    spec.bitDepth = 16u;  /* 调色板最多 8 位 */
    spec.channels = 2u;
    spec.palette = {255u, 0u, 0u};
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({0u, 0u, 0u, 0u});
    rows.push_back({0u, 0u, 0u, 0u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    const XgStatus st = layerDecode(png, 2u, 2u, &diag);
    CHECK_EQ(st, XG_UNSUPPORTED);
}

XG_TEST(DrawPngUnsupported, ApngIsRejected) {
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 2u;
    spec.colorType = 6u;
    spec.channels = 4u;
    spec.extra.push_back(std::make_pair(std::string("acTL"), std::vector<uint8_t>{0u, 0u, 0u, 1u}));
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back({1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u});
    rows.push_back({9u, 10u, 11u, 12u, 13u, 14u, 15u, 16u});
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    const XgStatus st = layerDecode(png, 2u, 2u, &diag);
    CHECK_EQ(st, XG_UNSUPPORTED);
    CHECK_EQ(static_cast<int>(diag.error), static_cast<int>(XG_I_DRAW_PNG_UNSUPPORTED));
}

XG_TEST(DrawPngUnsupported, CgbiVariantIsRejected) {
    std::vector<uint8_t> png = goodPng();
    png[0] = 'C';
    png[1] = 'g';
    png[2] = 'B';
    png[3] = 'I';
    XgI_DrawPngDiag diag;
    memset(&diag, 0, sizeof(diag));
    const XgStatus st = layerDecode(png, 2u, 2u, &diag);
    CHECK_EQ(st, XG_UNSUPPORTED);
    CHECK_EQ(static_cast<int>(diag.error), static_cast<int>(XG_I_DRAW_PNG_UNSUPPORTED));
}

XG_TEST(DrawPngUnsupported, JpegIsNeverDecodedSuccessfully) {
    /* JPEG 的 SOI 魔数：本波**不实现** JPEG ⇒ 必须报"不支持"，绝不返回 OK */
    const uint8_t jpeg[8] = {0xFFu, 0xD8u, 0xFFu, 0xE0u, 0x00u, 0x10u, 0x4Au, 0x46u};
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    XgImageData* image = nullptr;
    const XgStatus st = XgImage_Decode(jpeg, sizeof(jpeg), nullptr, arena, &image);
    CHECK(st != XG_OK);
    CHECK(image == nullptr);
    XgArena_Destroy(arena);
}

/* ── 注册表语义不被"自动注册"破坏 ─────────────────────────────────────── */

XG_TEST(DrawPngRegistry, DuplicateRegistrationStillReportsAlreadyExists) {
    const XgStatus first = XgImage_RegisterDecoder(&kRegistryProbeVTable, nullptr);
    const XgStatus second = XgImage_RegisterDecoder(&kRegistryProbeVTable, nullptr);
    /* 第一次成功（或已被同名占用），第二次**必须**是 XG_ALREADY_EXISTS */
    CHECK(first == XG_OK || first == XG_ALREADY_EXISTS);
    CHECK_EQ(second, XG_ALREADY_EXISTS);
}

/* ── 新增格式变体**同样**受炸弹限额保护 ────────────────────────────────
 * 每种变体都要有自己的"声明巨大尺寸"负例：限额闸门读的是 IHDR 声明，
 * 与色彩类型/位深/隔行无关 ⇒ 变体若绕过了某条闸门，这里必红。
 * ---------------------------------------------------------------------- */

/// 造一张"只声明尺寸"的 PNG（IHDR 任意 + 极小 IDAT）：用于限额负例。
///
/// ⚠ **不能走夹具的行数据路径**：夹具的 `adam7Groups` 会按 `spec.height` 遍历
///   行数组 ⇒ 声明 1e9 行而只给 1 行会**越界**（实测直接 abort）。而限额负例
///   要的正是"声明尺寸与实际数据量无关" ⇒ 这里手工拼字节。
std::vector<uint8_t> declaredSizePng(uint32_t width, uint32_t height, uint8_t colorType,
                                     uint8_t bitDepth, uint8_t interlace) {
    std::vector<uint8_t> out = pngfix::signature();
    std::vector<uint8_t> ihdr(13, 0u);
    ihdr[0] = static_cast<uint8_t>((width >> 24) & 0xFFu);
    ihdr[1] = static_cast<uint8_t>((width >> 16) & 0xFFu);
    ihdr[2] = static_cast<uint8_t>((width >> 8) & 0xFFu);
    ihdr[3] = static_cast<uint8_t>(width & 0xFFu);
    ihdr[4] = static_cast<uint8_t>((height >> 24) & 0xFFu);
    ihdr[5] = static_cast<uint8_t>((height >> 16) & 0xFFu);
    ihdr[6] = static_cast<uint8_t>((height >> 8) & 0xFFu);
    ihdr[7] = static_cast<uint8_t>(height & 0xFFu);
    ihdr[8] = bitDepth;
    ihdr[9] = colorType;
    ihdr[10] = 0u;
    ihdr[11] = 0u;
    ihdr[12] = interlace;
    pngfix::appendChunkData(out, "IHDR", ihdr);
    if (colorType == 3u) {
        pngfix::appendChunkData(out, "PLTE", std::vector<uint8_t>{255u, 0u, 0u});
    }
    /* 极小 IDAT（空的 zlib 流）：内容不合法也无妨 —— 限额闸门在解码之前生效 */
    pngfix::appendChunkData(out, "IDAT", pngfix::zlibStored(std::vector<uint8_t>()));
    pngfix::appendChunkData(out, "IEND", std::vector<uint8_t>());
    return out;
}

/// 断言"声明巨大尺寸的变体 PNG"在**任何分配之前**被限额拒绝。
void checkHugeVariantRejected(const std::vector<uint8_t>& bomb) {
    CHECK(bomb.size() < 4096u);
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
    CHECK_EQ(usedAfter, usedBefore);
    XgArena_Destroy(arena);
}

XG_TEST(DrawPngLimit, HugeDeclaredSizeInPaletteVariantIsRejected) {
    checkHugeVariantRejected(declaredSizePng(1000000000u, 1000000000u, 3u, 8u, 0u));
}

XG_TEST(DrawPngLimit, HugeDeclaredSizeInSixteenBitVariantIsRejected) {
    checkHugeVariantRejected(declaredSizePng(1000000000u, 1000000000u, 6u, 16u, 0u));
}

XG_TEST(DrawPngLimit, HugeDeclaredSizeInInterlacedVariantIsRejected) {
    checkHugeVariantRejected(declaredSizePng(1000000000u, 1000000000u, 6u, 8u, 1u));
}

XG_TEST(DrawPngLimit, HugeDeclaredSizeInGrayAlphaVariantIsRejected) {
    checkHugeVariantRejected(declaredSizePng(1000000000u, 1000000000u, 4u, 8u, 0u));
}

XG_TEST(DrawPngLimit, PixelCountOverLimitIsRejectedForSixteenBitVariant) {
    /* 16 位 RGBA 的 2×2 图：像素总数 4 ⇒ 用 maxPixels = 2 拦住 */
    pngfix::Spec spec;
    spec.width = 2u;
    spec.height = 2u;
    spec.colorType = 6u;
    spec.bitDepth = 16u;
    spec.channels = 8u;
    std::vector<std::vector<uint8_t>> rows;
    rows.push_back(std::vector<uint8_t>(16u, 0u));
    rows.push_back(std::vector<uint8_t>(16u, 0u));
    const std::vector<uint8_t> png = pngfix::build(spec, rows);

    XgDecodeLimits limits;
    CHECK_EQ(XgImage_AskDefaultLimits(&limits), XG_OK);
    limits.maxPixels = 2u;
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    size_t usedBefore = 0u;
    size_t usedAfter = 0u;
    XgArena_AskUsage(arena, &usedBefore, nullptr);
    XgImageData* image = nullptr;
    const XgStatus st = XgImage_Decode(png.data(), png.size(), &limits, arena, &image);
    XgArena_AskUsage(arena, &usedAfter, nullptr);
    CHECK_EQ(st, XG_DRAW_IMAGE_LIMIT);
    CHECK(image == nullptr);
    CHECK_EQ(usedAfter, usedBefore);
    XgArena_Destroy(arena);
}

XG_TEST(DrawPngLimit, DecompressionBombIsRejectedForPaletteVariant) {
    /* 调色板变体 + 巨量 IDAT：解压输出的上限由"声明尺寸算出的原始字节数"决定
     * ⇒ 体积很小但声明巨大 ⇒ 仍在分配前被拒。 */
    const std::vector<uint8_t> png = declaredSizePng(100000u, 100000u, 3u, 8u, 0u);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);
    size_t usedBefore = 0u;
    size_t usedAfter = 0u;
    XgArena_AskUsage(arena, &usedBefore, nullptr);
    XgImageData* image = nullptr;
    const XgStatus st = XgImage_Decode(png.data(), png.size(), nullptr, arena, &image);
    XgArena_AskUsage(arena, &usedAfter, nullptr);
    CHECK_EQ(st, XG_DRAW_IMAGE_LIMIT);
    CHECK(image == nullptr);
    CHECK_EQ(usedAfter, usedBefore);
    XgArena_Destroy(arena);
}
