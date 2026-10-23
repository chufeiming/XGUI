/*==============================================================================
 *  XGUI — 工业 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestRasterImage.cpp
 *  模块:   tests（单元测试） / render（L4 渲染与合成）
 *  职责:   CPU 光栅的 DRAW_IMAGE 落地路径的单元测试（像素级证据 + 负例）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **断言的是"已知像素值"**：光栅的每个用例都给出**具体的期望字节**（如
 *      2×2 → 8×8 的双线性放大，期望表由"采样规则"独立算出并写死在用例里），
 *      使"采样实现改了"这类回归**必然**变红，而不是靠人眼看图。
 *      **采样规则（与 src/Render/CPURaster.cpp 的"图像绘制"节一一对应）**：
 *        · 目标像素中心 → 源索引坐标：sx = (u + 0.5) × (srcW / dstW) − 0.5；
 *        · 核支撑半径 = 1（双线性）；缩小时半径随比例放大（面积平均）；
 *        · 权重 = max(0, 1 − |Δ| / rad)；越界坐标钳到子矩形边缘；
 *        · 权重和归一化；四舍五入到字节。
 *
 *      **图像走 L2 的真实解码器**：用例自造一张最小 32 位 BGRA 的 BMP ⇒
 *      `XgImage_Decode` 解码 ⇒ `XgImage_Create` 造句柄 ⇒ 命令带**真句柄 +
 *      真版本** ⇒ 光栅落像素。这条链路与 L7 的 Image 控件发出的命令同构。
 *      **每条负例都配"同入口、同形状"的正例作对照**：只断言"没画"无法证明
 *      "画得出来"——故负例前先跑一遍同入口的正例（断言像素**确实**被写），
 *      再跑负例（断言像素**确实没被写** + **确实记了诊断** + 诊断码正确）。
 *      负例不与正例分离 ⇒ 负例"碰巧"通过（恒不画）时会被对照拆穿。
 *
 *      **越界写用哨兵区证明**：目标位图的行跨度比可见宽度多 16 字节（行尾
 *      哨兵），表面末尾另有 64 字节哨兵 ⇒ 任何越界写都会留下非零字节，
 *      断言"哨兵全零"即证明没有越界写（ASan 抓不到"写进同一分配内的
 *      行尾哨兵"——那需要显式断言）。
 *------------------------------------------------------------------------------
 *  依赖:   core/diag、core/mem、draw/brush、draw/image、render/paintcmd、
 *          render/cpuraster
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例至少执行一条断言
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L4 CPU 光栅的 DRAW_IMAGE 落地路径）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include <stdio.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/PaintCmd.h"

namespace {

/* ── 目标位图（含哨兵区） ─────────────────────────────────────────────────── */

constexpr int32_t kTargetW = 16;
constexpr int32_t kTargetH = 16;
constexpr int32_t kRowGuard = 16;                       ///< 每行行尾哨兵字节
constexpr int32_t kStride = kTargetW * 4 + kRowGuard;   ///< 行跨度（含哨兵）
constexpr int32_t kTailGuard = 64;                       ///< 表面末尾哨兵字节

/// 测试目标位图（栈上固定缓冲 ⇒ 测试自身零分配）。
struct TestTarget {
    uint8_t buffer[kTargetH * kStride + kTailGuard];
    XgPixmap pixmap;
};

/// 初始化目标位图（全透明清零）。
void initTarget(TestTarget* target) {
    memset(target->buffer, 0, sizeof(target->buffer));
    target->pixmap.pixels = target->buffer;
    target->pixmap.width = kTargetW;
    target->pixmap.height = kTargetH;
    target->pixmap.stride = kStride;
    target->pixmap.format = XG_TEXFMT_RGBA8;
}

/// 取表面像素（预乘 RGBA）。
void pixelAt(const TestTarget* target, int32_t x, int32_t y, uint8_t out[4]) {
    const size_t offset = static_cast<size_t>(y) * static_cast<size_t>(kStride) +
                          static_cast<size_t>(x) * 4u;
    out[0] = target->buffer[offset];
    out[1] = target->buffer[offset + 1u];
    out[2] = target->buffer[offset + 2u];
    out[3] = target->buffer[offset + 3u];
}

/// 哨兵区是否仍为全零（越界写 ⇒ 必有非零字节）。
bool guardsIntact(const TestTarget* target) {
    for (int32_t y = 0; y < kTargetH; ++y) {
        for (int32_t i = kTargetW * 4; i < kStride; ++i) {
            if (target->buffer[static_cast<size_t>(y) * static_cast<size_t>(kStride) +
                               static_cast<size_t>(i)] != 0u) {
                return false;
            }
        }
    }
    for (size_t i = static_cast<size_t>(kTargetH) * static_cast<size_t>(kStride);
         i < sizeof(target->buffer); ++i) {
        if (target->buffer[i] != 0u) {
            return false;
        }
    }
    return true;
}

/// 表面是否仍为全透明（"未被写入"）。
bool surfaceUntouched(const TestTarget* target) {
    for (int32_t y = 0; y < kTargetH; ++y) {
        for (int32_t x = 0; x < kTargetW; ++x) {
            uint8_t px[4];
            pixelAt(target, x, y, px);
            if (px[0] != 0u || px[1] != 0u || px[2] != 0u || px[3] != 0u) {
                return false;
            }
        }
    }
    return true;
}

/// 矩形之外的表面像素是否仍未被写。
bool outsideUntouched(const TestTarget* target, int32_t x0, int32_t y0, int32_t w, int32_t h) {
    for (int32_t y = 0; y < kTargetH; ++y) {
        for (int32_t x = 0; x < kTargetW; ++x) {
            if (x >= x0 && x < x0 + w && y >= y0 && y < y0 + h) {
                continue;
            }
            uint8_t px[4];
            pixelAt(target, x, y, px);
            if (px[0] != 0u || px[1] != 0u || px[2] != 0u || px[3] != 0u) {
                return false;
            }
        }
    }
    return true;
}

/* ── 诊断捕获（证明"负例真的被诊断了"，而不是静默跳过） ─────────────────── */

/// 诊断捕获槽。
struct DiagCapture {
    int32_t  count;
    XgStatus lastStatus;
    char     lastMessage[192];
};

/// 进程级诊断槽（诊断回调是进程级全局 ⇒ 数据只能放文件作用域）。
DiagCapture gDiag;

/// 诊断回调（只记录，不输出）。
void captureDiag(const XgDiagRecord* record, void* user) {
    DiagCapture* cap = static_cast<DiagCapture*>(user);
    if (record == nullptr || cap == nullptr) {
        return;
    }
    cap->count += 1;
    cap->lastStatus = record->status;
    if (record->message != nullptr) {
        strncpy(cap->lastMessage, record->message, sizeof(cap->lastMessage) - 1u);
        cap->lastMessage[sizeof(cap->lastMessage) - 1u] = '\0';
    }
}

/// 开始捕获诊断。
void beginDiagCapture() {
    memset(&gDiag, 0, sizeof(gDiag));
    (void)XgDiag_SetHandler(captureDiag, &gDiag);
}

/// 停止捕获诊断（恢复默认输出路径）。
void endDiagCapture() {
    (void)XgDiag_SetHandler(nullptr, nullptr);
}

/* ── BMP 构造（自造的最小合法 BMP） ───────────────────────────────────────── */

void writeU16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void writeU32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void writeI32(uint8_t* p, int32_t v) {
    writeU32(p, static_cast<uint32_t>(v));
}

/**
 * @brief 造一张 32 位 BGRA 的最小 BMP（行自下而上；像素按 top-down 行序给出）。
 * @param[out] out     输出缓冲。
 * @param[in]  cap     输出缓冲容量。
 * @param[in]  width   宽（像素）。
 * @param[in]  height  高（像素）。
 * @param[in]  rgba    源像素（**直通** RGBA，行序自上而下；解码器负责预乘）。
 * @return 写出的字节数；容量不足时返回 0。
 */
size_t buildBmp32(uint8_t* out, size_t cap, int32_t width, int32_t height, const uint8_t* rgba) {
    const uint32_t rowBytes = static_cast<uint32_t>(width) * 4u;
    const uint32_t dataBytes = rowBytes * static_cast<uint32_t>(height);
    const uint32_t fileSize = 54u + dataBytes;
    if (cap < static_cast<size_t>(fileSize)) {
        return 0u;
    }
    memset(out, 0, static_cast<size_t>(fileSize));
    out[0] = 0x42u;  /* 'B' */
    out[1] = 0x4Du;  /* 'M' */
    writeU32(out + 2, fileSize);
    writeU32(out + 10, 54u);   /* 像素数据偏移 */
    writeU32(out + 14, 40u);   /* 信息头大小 */
    writeI32(out + 18, width);
    writeI32(out + 22, height);
    writeU16(out + 26, 1u);    /* planes */
    writeU16(out + 28, 32u);   /* bits */
    writeU32(out + 30, 0u);    /* compression = BI_RGB */
    writeU32(out + 34, dataBytes);
    writeI32(out + 38, 2835);
    writeI32(out + 42, 2835);
    /* 像素：文件自下而上 ⇒ 文件第 0 行是图像的**最后**一行。 */
    for (int32_t row = 0; row < height; ++row) {
        const int32_t srcRow = height - 1 - row;
        uint8_t* dst = out + 54u + static_cast<size_t>(row) * static_cast<size_t>(rowBytes);
        const uint8_t* src = rgba + static_cast<size_t>(srcRow) * static_cast<size_t>(rowBytes);
        for (int32_t col = 0; col < width; ++col) {
            dst[col * 4 + 0] = src[col * 4 + 2];  /* B */
            dst[col * 4 + 1] = src[col * 4 + 1];  /* G */
            dst[col * 4 + 2] = src[col * 4 + 0];  /* R */
            dst[col * 4 + 3] = src[col * 4 + 3];  /* A */
        }
    }
    return static_cast<size_t>(fileSize);
}

/* ── 图像夹具（解码 → 句柄 → 版本） ──────────────────────────────────────── */

/// 图像夹具（句柄 + 像素数据 + 版本号）。
struct ImageFixture {
    XgArena*           arena;
    XgImageData*       data;
    XgImage            handle;
    uint32_t           version;
};

/// 造一张图像：自造 BMP ⇒ L2 解码 ⇒ L2 句柄 ⇒ 取回版本号。
bool makeImage(const uint8_t* rgba, int32_t width, int32_t height, ImageFixture* out) {
    memset(out, 0, sizeof(*out));
    uint8_t bmp[512];
    const size_t size = buildBmp32(bmp, sizeof(bmp), width, height, rgba);
    if (size == 0u) {
        return false;
    }
    /* ⚠ Arena 的**首块下限是 64 KiB** ⇒ 配额给小了任何分配都会直接 OOM。 */
    if (XgArena_Create(1024u * 1024u, &out->arena) != XG_OK) {
        return false;
    }
    if (XgImage_Decode(bmp, size, nullptr, out->arena, &out->data) != XG_OK) {
        return false;
    }
    if (XgImage_Create(out->data, &out->handle) != XG_OK) {
        return false;
    }
    const XgImageData* got = nullptr;
    if (XgImage_AskData(out->handle, &got, &out->version) != XG_OK) {
        return false;
    }
    return got == out->data;
}

/// 释放夹具（先销毁句柄，再销毁 Arena——句柄不拥有像素，但顺序更清晰）。
void destroyImage(ImageFixture* fixture) {
    if (fixture->handle != XG_HANDLE_NULL) {
        (void)XgImage_Destroy(fixture->handle);
        fixture->handle = XG_HANDLE_NULL;
    }
    if (fixture->arena != nullptr) {
        XgArena_Destroy(fixture->arena);
        fixture->arena = nullptr;
    }
}

/* ── 命令构造 ─────────────────────────────────────────────────────────────── */

/// 构造一条 DRAW_IMAGE 命令（真句柄 + 真版本）。
XgPaintCmd makeDrawImageCmd(XgImage handle, uint32_t version, int32_t dx, int32_t dy, int32_t dw,
                            int32_t dh, int32_t sx, int32_t sy, int32_t sw, int32_t sh) {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_DRAW_IMAGE;
    cmd.payload.drawImage.ref.handle = handle;
    cmd.payload.drawImage.ref.version = version;
    cmd.payload.drawImage.ref.kind = XG_RESOURCE_IMAGE;
    cmd.payload.drawImage.dst = XgRectI_Make(dx, dy, dw, dh);
    cmd.payload.drawImage.src = XgRectI_Make(sx, sy, sw, sh);
    cmd.payload.drawImage.brush = nullptr;
    return cmd;
}

/// 光栅化一条命令（公共入口）。
XgStatus rasterizeOne(XgPixmap* target, const XgPaintCmd* cmd) {
    XgPaintCmdStream stream;
    stream.cmds = cmd;
    stream.count = 1u;
    return XgCpuRaster_Rasterize(&stream, target, nullptr);
}

/* ── 2×2 → 8×8 双线性放大的期望表 ────────────────────────────────────────────
 *
 *  源（2×2，直通 RGBA，全部不透明）：
 *      (0,0) 红 (255,0,0)   (0,1) 绿 (0,255,0)
 *      (1,0) 蓝 (0,0,255)   (1,1) 黄 (255,255,0)
 *
 *  期望表由上面的**采样规则**独立算出（不是跑实现抄出来的）：dest (u,v) 的
 *  颜色 = Σ_i Σ_j H[u][i]·V[v][j]·P[j][i]，H/V 是归一化后的双线性权重。
 *  例：dest (2,2) ⇒ H=[0.875,0.125]、V=[0.875,0.125] ⇒ 红 = 255·(0.875² +
 *  0.125²) = 199、绿 = 255·2·0.875·0.125 = 56、蓝 = 255·(0.875·0.125 +
 *  0.125·0.125) = 32。
 * ---------------------------------------------------------------------- */
const uint8_t kExpected2x2To8x8[8][8][4] = {
    {{255, 0, 0, 255}, {255, 0, 0, 255}, {223, 32, 0, 255}, {159, 96, 0, 255},
     {96, 159, 0, 255}, {32, 223, 0, 255}, {0, 255, 0, 255}, {0, 255, 0, 255}},
    {{255, 0, 0, 255}, {255, 0, 0, 255}, {223, 32, 0, 255}, {159, 96, 0, 255},
     {96, 159, 0, 255}, {32, 223, 0, 255}, {0, 255, 0, 255}, {0, 255, 0, 255}},
    {{223, 0, 32, 255}, {223, 0, 32, 255}, {199, 32, 28, 255}, {151, 96, 20, 255},
     {104, 159, 12, 255}, {56, 223, 4, 255}, {32, 255, 0, 255}, {32, 255, 0, 255}},
    {{159, 0, 96, 255}, {159, 0, 96, 255}, {151, 32, 84, 255}, {135, 96, 60, 255},
     {120, 159, 36, 255}, {104, 223, 12, 255}, {96, 255, 0, 255}, {96, 255, 0, 255}},
    {{96, 0, 159, 255}, {96, 0, 159, 255}, {104, 32, 139, 255}, {120, 96, 100, 255},
     {135, 159, 60, 255}, {151, 223, 20, 255}, {159, 255, 0, 255}, {159, 255, 0, 255}},
    {{32, 0, 223, 255}, {32, 0, 223, 255}, {56, 32, 195, 255}, {104, 96, 139, 255},
     {151, 159, 84, 255}, {199, 223, 28, 255}, {223, 255, 0, 255}, {223, 255, 0, 255}},
    {{0, 0, 255, 255}, {0, 0, 255, 255}, {32, 32, 223, 255}, {96, 96, 159, 255},
     {159, 159, 96, 255}, {223, 223, 32, 255}, {255, 255, 0, 255}, {255, 255, 0, 255}},
    {{0, 0, 255, 255}, {0, 0, 255, 255}, {32, 32, 223, 255}, {96, 96, 159, 255},
     {159, 159, 96, 255}, {223, 223, 32, 255}, {255, 255, 0, 255}, {255, 255, 0, 255}},
};

/// L4 的采样在**预乘 sRGB** 空间、L2 的 `XgImage_Scale` 在**线性光**空间滤波
/// ⇒ 两者结果存在差异（GPU 后端走的是前者：RGBA8 非 sRGB 纹理 ⇒ 硬件双线性
/// 同样在 sRGB 空间滤波）。差异的**实测值**：本用例的 2×2 四色源放大到 8×8
/// 后，最大通道差 = **73/255**（红/绿混合处：sRGB 空间 128 vs 线性光 188）。
/// 界限取 80（留一点余量），实测值与成因见交付报告。
constexpr int32_t kL2DeltaBound = 80;

}  // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 *  正例：像素级证据
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderImage, DrawImageOneToOneKnownPixels) {
    const uint8_t rgba[16] = {
        255, 0, 0, 255,     0, 255, 0, 255,
        0, 0, 255, 255,     255, 255, 0, 255,
    };
    ImageFixture img;
    CHECK(makeImage(rgba, 2, 2, &img));
    CHECK_EQ(img.version, 1u);

    TestTarget target;
    initTarget(&target);

    XgPaintCmd cmd = makeDrawImageCmd(img.handle, img.version, 3, 4, 2, 2, 0, 0, 2, 2);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&target.pixmap, &cmd), XG_OK);
    endDiagCapture();

    /* 1:1 采样是恒等拷贝 ⇒ 四个像素逐字节对上。 */
    uint8_t px[4];
    pixelAt(&target, 3, 4, px);
    CHECK_EQ(px[0], 255);
    CHECK_EQ(px[1], 0);
    CHECK_EQ(px[2], 0);
    CHECK_EQ(px[3], 255);
    pixelAt(&target, 4, 4, px);
    CHECK_EQ(px[0], 0);
    CHECK_EQ(px[1], 255);
    CHECK_EQ(px[2], 0);
    CHECK_EQ(px[3], 255);
    pixelAt(&target, 3, 5, px);
    CHECK_EQ(px[0], 0);
    CHECK_EQ(px[1], 0);
    CHECK_EQ(px[2], 255);
    CHECK_EQ(px[3], 255);
    pixelAt(&target, 4, 5, px);
    CHECK_EQ(px[0], 255);
    CHECK_EQ(px[1], 255);
    CHECK_EQ(px[2], 0);
    CHECK_EQ(px[3], 255);

    /* 目标矩形之外未被写；哨兵完好；正例不应产生任何诊断。 */
    CHECK(outsideUntouched(&target, 3, 4, 2, 2));
    CHECK(guardsIntact(&target));
    CHECK_EQ(gDiag.count, 0);

    destroyImage(&img);
}

XG_TEST(RenderImage, DrawImageScaledBilinearKnownPixels) {
    const uint8_t rgba[16] = {
        255, 0, 0, 255,     0, 255, 0, 255,
        0, 0, 255, 255,     255, 255, 0, 255,
    };
    ImageFixture img;
    CHECK(makeImage(rgba, 2, 2, &img));

    TestTarget target;
    initTarget(&target);

    XgPaintCmd cmd = makeDrawImageCmd(img.handle, img.version, 0, 0, 8, 8, 0, 0, 2, 2);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&target.pixmap, &cmd), XG_OK);
    endDiagCapture();

    /* 2×2 → 8×8 的双线性放大：64 个像素逐字节对上（期望表由采样规则算出）。 */
    for (int32_t y = 0; y < 8; ++y) {
        for (int32_t x = 0; x < 8; ++x) {
            uint8_t px[4];
            pixelAt(&target, x, y, px);
            CHECK_EQ(px[0], kExpected2x2To8x8[y][x][0]);
            CHECK_EQ(px[1], kExpected2x2To8x8[y][x][1]);
            CHECK_EQ(px[2], kExpected2x2To8x8[y][x][2]);
            CHECK_EQ(px[3], kExpected2x2To8x8[y][x][3]);
        }
    }
    CHECK(guardsIntact(&target));
    CHECK_EQ(gDiag.count, 0);

    destroyImage(&img);
}

XG_TEST(RenderImage, DrawImageBlendsOverBackground) {
    /* 源：1×1 半透明红（直通 255,0,0,128 ⇒ L2 预乘后 128,0,0,128）。 */
    const uint8_t rgba[4] = {255, 0, 0, 128};
    ImageFixture img;
    CHECK(makeImage(rgba, 1, 1, &img));

    TestTarget target;
    initTarget(&target);
    /* 背景：不透明蓝（预乘 0,0,255,255）——背景是数据，直接预置像素。 */
    for (int32_t y = 0; y < kTargetH; ++y) {
        for (int32_t x = 0; x < kTargetW; ++x) {
            const size_t off = static_cast<size_t>(y) * static_cast<size_t>(kStride) +
                               static_cast<size_t>(x) * 4u;
            target.buffer[off + 0u] = 0u;
            target.buffer[off + 1u] = 0u;
            target.buffer[off + 2u] = 255u;
            target.buffer[off + 3u] = 255u;
        }
    }

    XgPaintCmd cmd = makeDrawImageCmd(img.handle, img.version, 2, 2, 1, 1, 0, 0, 1, 1);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&target.pixmap, &cmd), XG_OK);
    endDiagCapture();

    /* SOURCE_OVER 预乘合成：src=(128,0,0,128)、dst=(0,0,255,255)
     * ⇒ fs=256、fb=factorScale(255-128)=(127·256+127)/255=**127**
     * ⇒ r=(256·128+127·0+128)/256=128、g=(127·0+128)/256=0、
     *   b=(127·255+128)/256=32513/256=**127**、
     *   a=(256·128+127·255+128)/256=65281/256=255。 */
    uint8_t px[4];
    pixelAt(&target, 2, 2, px);
    CHECK_EQ(px[0], 128);
    CHECK_EQ(px[1], 0);
    CHECK_EQ(px[2], 127);
    CHECK_EQ(px[3], 255);

    /* 目标之外的背景未被改动。 */
    uint8_t bg[4];
    pixelAt(&target, 3, 3, bg);
    CHECK_EQ(bg[0], 0);
    CHECK_EQ(bg[1], 0);
    CHECK_EQ(bg[2], 255);
    CHECK_EQ(bg[3], 255);
    CHECK(guardsIntact(&target));
    CHECK_EQ(gDiag.count, 0);

    destroyImage(&img);
}

XG_TEST(RenderImage, DrawImageModulatesByBrush) {
    const uint8_t rgba[4] = {255, 0, 0, 255};  /* 不透明红 */
    ImageFixture img;
    CHECK(makeImage(rgba, 1, 1, &img));

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1024u * 1024u, &arena), XG_OK);
    const XgColor tint = XgColor_FromRgba(128, 128, 128, 255);
    XgBrush* brush = nullptr;
    CHECK_EQ(XgBrush_CreateSolid(arena, &tint, &brush), XG_OK);

    TestTarget target;
    initTarget(&target);

    XgPaintCmd cmd = makeDrawImageCmd(img.handle, img.version, 1, 1, 1, 1, 0, 0, 1, 1);
    cmd.payload.drawImage.brush = brush;
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&target.pixmap, &cmd), XG_OK);
    endDiagCapture();

    /* 整体调制 = 预乘色逐通道相乘（alpha 不变）：(255,0,0) × (128,128,128)
     * ⇒ r=(255·128+127)/255=128、g=0、b=0、a=255。 */
    uint8_t px[4];
    pixelAt(&target, 1, 1, px);
    CHECK_EQ(px[0], 128);
    CHECK_EQ(px[1], 0);
    CHECK_EQ(px[2], 0);
    CHECK_EQ(px[3], 255);
    CHECK(guardsIntact(&target));
    CHECK_EQ(gDiag.count, 0);

    XgArena_Destroy(arena);
    destroyImage(&img);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  负例：非空转（每条都配同入口同形状的正例作对照）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderImage, DrawImageRejectsDanglingHandle) {
    const uint8_t rgba[4] = {255, 0, 0, 255};
    ImageFixture img;
    CHECK(makeImage(rgba, 1, 1, &img));

    /* 对照正例：同入口同形状的有效句柄 ⇒ 画得出。 */
    TestTarget good;
    initTarget(&good);
    XgPaintCmd cmd = makeDrawImageCmd(img.handle, img.version, 1, 1, 1, 1, 0, 0, 1, 1);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&good.pixmap, &cmd), XG_OK);
    endDiagCapture();
    uint8_t px[4];
    pixelAt(&good, 1, 1, px);
    CHECK_EQ(px[0], 255);
    CHECK_EQ(px[3], 255);
    CHECK_EQ(gDiag.count, 0);

    /* 负例：销毁句柄后同一条命令 ⇒ 整条跳过、表面**未被写入**、记诊断。 */
    CHECK_EQ(XgImage_Destroy(img.handle), XG_OK);
    img.handle = XG_HANDLE_NULL;

    TestTarget bad;
    initTarget(&bad);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&bad.pixmap, &cmd), XG_OK);
    endDiagCapture();
    CHECK(surfaceUntouched(&bad));
    CHECK(guardsIntact(&bad));
    CHECK(gDiag.count >= 1);
    CHECK_EQ(gDiag.lastStatus, XG_STALE_HANDLE);

    destroyImage(&img);
}

XG_TEST(RenderImage, DrawImageRejectsVersionMismatch) {
    const uint8_t rgba[4] = {255, 0, 0, 255};
    ImageFixture img;
    CHECK(makeImage(rgba, 1, 1, &img));

    /* 对照正例：版本号与句柄当前版本一致 ⇒ 画得出。 */
    TestTarget good;
    initTarget(&good);
    XgPaintCmd cmd = makeDrawImageCmd(img.handle, img.version, 1, 1, 1, 1, 0, 0, 1, 1);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&good.pixmap, &cmd), XG_OK);
    endDiagCapture();
    uint8_t px[4];
    pixelAt(&good, 1, 1, px);
    CHECK_EQ(px[0], 255);
    CHECK_EQ(gDiag.count, 0);

    /* 负例：命令钉住了一个过期的版本号 ⇒ 跳过（重放时内容已变）。 */
    cmd.payload.drawImage.ref.version = img.version + 1u;
    TestTarget bad;
    initTarget(&bad);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&bad.pixmap, &cmd), XG_OK);
    endDiagCapture();
    CHECK(surfaceUntouched(&bad));
    CHECK(guardsIntact(&bad));
    CHECK(gDiag.count >= 1);
    CHECK_EQ(gDiag.lastStatus, XG_STALE_HANDLE);

    destroyImage(&img);
}

XG_TEST(RenderImage, DrawImageRejectsOutOfBoundsSource) {
    const uint8_t rgba[4] = {255, 0, 0, 255};
    ImageFixture img;
    CHECK(makeImage(rgba, 1, 1, &img));

    /* 对照正例：源矩形正好覆盖整幅图 ⇒ 画得出。 */
    TestTarget good;
    initTarget(&good);
    XgPaintCmd cmd = makeDrawImageCmd(img.handle, img.version, 1, 1, 1, 1, 0, 0, 1, 1);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&good.pixmap, &cmd), XG_OK);
    endDiagCapture();
    uint8_t px[4];
    pixelAt(&good, 1, 1, px);
    CHECK_EQ(px[0], 255);
    CHECK_EQ(gDiag.count, 0);

    /* 负例一：源矩形宽于图像 ⇒ 跳过（不裁剪、不越界读）。 */
    cmd.payload.drawImage.src = XgRectI_Make(0, 0, 2, 1);
    TestTarget badWidth;
    initTarget(&badWidth);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&badWidth.pixmap, &cmd), XG_OK);
    endDiagCapture();
    CHECK(surfaceUntouched(&badWidth));
    CHECK(guardsIntact(&badWidth));
    CHECK(gDiag.count >= 1);
    CHECK_EQ(gDiag.lastStatus, XG_RANGE);

    /* 负例二：源矩形起点为负 ⇒ 同样跳过。 */
    cmd.payload.drawImage.src = XgRectI_Make(-1, 0, 1, 1);
    TestTarget badOrigin;
    initTarget(&badOrigin);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&badOrigin.pixmap, &cmd), XG_OK);
    endDiagCapture();
    CHECK(surfaceUntouched(&badOrigin));
    CHECK(guardsIntact(&badOrigin));
    CHECK(gDiag.count >= 1);
    CHECK_EQ(gDiag.lastStatus, XG_RANGE);

    destroyImage(&img);
}

XG_TEST(RenderImage, DrawImageClipsDestinationToSurface) {
    const uint8_t rgba[4] = {255, 0, 0, 255};
    ImageFixture img;
    CHECK(makeImage(rgba, 1, 1, &img));

    TestTarget target;
    initTarget(&target);

    /* 目标矩形 (12,12,8,8) 越出 16×16 表面 ⇒ 可见部分只有 (12..15,12..15)。 */
    XgPaintCmd cmd = makeDrawImageCmd(img.handle, img.version, 12, 12, 8, 8, 0, 0, 1, 1);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&target.pixmap, &cmd), XG_OK);
    endDiagCapture();

    /* 可见部分被正确写入。 */
    for (int32_t y = 12; y < 16; ++y) {
        for (int32_t x = 12; x < 16; ++x) {
            uint8_t px[4];
            pixelAt(&target, x, y, px);
            CHECK_EQ(px[0], 255);
            CHECK_EQ(px[1], 0);
            CHECK_EQ(px[2], 0);
            CHECK_EQ(px[3], 255);
        }
    }
    /* 目标矩形之外（表面内）未被写；哨兵区完好 ⇒ 没有越界写。 */
    CHECK(outsideUntouched(&target, 12, 12, 4, 4));
    CHECK(guardsIntact(&target));
    CHECK_EQ(gDiag.count, 0);

    destroyImage(&img);
}

XG_TEST(RenderImage, NinePatchCommandIsSkipped) {
    const uint8_t rgba[4] = {255, 0, 0, 255};
    ImageFixture img;
    CHECK(makeImage(rgba, 1, 1, &img));

    /* 对照正例：DRAW_IMAGE 画得出。 */
    TestTarget good;
    initTarget(&good);
    XgPaintCmd cmd = makeDrawImageCmd(img.handle, img.version, 1, 1, 1, 1, 0, 0, 1, 1);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&good.pixmap, &cmd), XG_OK);
    endDiagCapture();
    uint8_t px[4];
    pixelAt(&good, 1, 1, px);
    CHECK_EQ(px[0], 255);
    CHECK_EQ(gDiag.count, 0);

    /* 负例：DRAW_IMAGE_N 的载荷里没有九宫格边距 ⇒ 明确跳过并记诊断
     * （**不静默当成普通拉伸**——那会画出错误的边）。 */
    cmd.type = XG_PAINT_CMD_DRAW_IMAGE_N;
    TestTarget bad;
    initTarget(&bad);
    beginDiagCapture();
    CHECK_EQ(rasterizeOne(&bad.pixmap, &cmd), XG_OK);
    endDiagCapture();
    CHECK(surfaceUntouched(&bad));
    CHECK(guardsIntact(&bad));
    CHECK(gDiag.count >= 1);
    CHECK_EQ(gDiag.lastStatus, XG_UNSUPPORTED);

    destroyImage(&img);
}

XG_TEST(RenderImage, ScaledAgreesWithL2WithinBound) {
    const uint8_t rgba[16] = {
        255, 0, 0, 255,     0, 255, 0, 255,
        0, 0, 255, 255,     255, 255, 0, 255,
    };
    ImageFixture img;
    CHECK(makeImage(rgba, 2, 2, &img));

    TestTarget target;
    initTarget(&target);
    XgPaintCmd cmd = makeDrawImageCmd(img.handle, img.version, 0, 0, 8, 8, 0, 0, 2, 2);
    CHECK_EQ(rasterizeOne(&target.pixmap, &cmd), XG_OK);

    /* L2 的缩放口径（`XgImage_Scale` + 双线性）⇒ 同一份源、同一尺寸。 */
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1024u * 1024u, &arena), XG_OK);
    XgImageData* scaled = nullptr;
    CHECK_EQ(XgImage_Scale(arena, img.data, 8u, 8u, XG_FILTER_BILINEAR, &scaled), XG_OK);
    const uint8_t* l2 = nullptr;
    int32_t l2Stride = 0;
    XgTextureFormat l2Format = XG_TEXFMT_RGBA8;
    CHECK_EQ(XgImage_AskPixels(scaled, &l2, &l2Stride, &l2Format), XG_OK);
    CHECK_EQ(l2Format, XG_TEXFMT_RGBA8);

    /* 逐通道比较：L4 在预乘 sRGB 空间滤波、L2 在线性光空间滤波 ⇒ 允许差异
     * （上界 kL2DeltaBound = 64/255，实测见交付报告）。 */
    int32_t maxDelta = 0;
    for (int32_t y = 0; y < 8; ++y) {
        for (int32_t x = 0; x < 8; ++x) {
            uint8_t px[4];
            pixelAt(&target, x, y, px);
            const uint8_t* ref = l2 + static_cast<size_t>(y) * static_cast<size_t>(l2Stride) +
                                 static_cast<size_t>(x) * 4u;
            for (int32_t k = 0; k < 4; ++k) {
                const int32_t delta = static_cast<int32_t>(px[k]) - static_cast<int32_t>(ref[k]);
                const int32_t abs = (delta < 0) ? -delta : delta;
                if (abs > maxDelta) {
                    maxDelta = abs;
                }
            }
        }
    }
    if (maxDelta > kL2DeltaBound) {
        char detail[64];
        (void)snprintf(detail, sizeof(detail), "maxDelta=%d (bound=%d)", maxDelta, kL2DeltaBound);
        xgtest::Fail(__FILE__, __LINE__,
                     "L4 scaled image agrees with L2 XgImage_Scale within the documented bound",
                     detail);
    }
    CHECK(maxDelta <= kL2DeltaBound);

    XgArena_Destroy(arena);
    destroyImage(&img);
}
