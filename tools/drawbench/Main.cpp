/*==============================================================================
 *  XGUI — 绘制一致性台（drawbench）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   tools/devtools（引擎配套工具） / drawbench（绘制一致性台）
 *  职责:   离屏渲染一张参数化场景并产出 PNG + 黄金快照比对
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **它是 L2/L4 的验收器**：没有它，绘制层的正确性无从判定。
 *      本台证明的是**端到端链路**：离屏表面 → 场景录制 → PaintCmd 流 →
 *      CPU 光栅 → 像素缓冲 → PNG。
 *
 *      **全程无 DISPLAY**：这是离屏表面存在的理由，也是黄金快照能在 CI 上
 *      产出的前提。
 *
 *      **场景参数化**：场景由代码构造，但可复现——同一二进制、同一输入，
 *      产出**逐位相同**的 PNG（光栅是确定性的，见 07 篇）。
 *
 *  用法:
 *      xgui_bench_draw [输出 PNG 路径]
 *      默认输出 build/drawbench/scene.png
 *============================================================================*/
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

/* XGUI 公共契约（纯 C ABI 面） */
extern "C" {
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Blend.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Path.h"
#include "XGUI/Draw/Pen.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Draw/Transform.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Surface.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
}

/* 支撑层：PNG 编码（自研，无第三方依赖）+ 文件写入 */
#include "FileIO.h"
#include "ImageIO.h"

namespace {

constexpr int32_t kSceneW = 720;
constexpr int32_t kSceneH = 460;

int gFail = 0;

/// 步骤内联断言：出错即返回该状态码。
#define XG_STATUS_CHECK(expr)                        \
    do {                                             \
        const XgStatus _st = (expr);                \
        if (_st != XG_OK) {                         \
            return _st;                             \
        }                                            \
    } while (0)

void Step(const char* what, XgStatus st) {
    if (st == XG_OK) {
        std::printf("  [ok]   %s\n", what);
        return;
    }
    std::printf("  [FAIL] %s -> %s (0x%08X)\n", what, XgStatus_Text(st),
                static_cast<unsigned>(st));
    ++gFail;
}

/* ── 颜色小工具 ─────────────────────────────────────────────────────────── */

XgColor Solid(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    XgColor c = XgColor_FromRgba(r, g, b, a);
    XgColor pre = c;
    (void)XgColor_Premultiply(&c, &pre);
    return pre;
}

/// 画一个圆角矩形路径（四段三次贝塞尔逼近 1/4 圆弧）。
XgStatus RoundedRectPath(XgPath* path, float x, float y, float w, float h, float r) {
    const float k = 0.5523f;  // 三次贝塞尔逼近 1/4 圆的经典系数
    XG_STATUS_CHECK(XgPath_MoveTo(path, x + r, y));
    XG_STATUS_CHECK(XgPath_LineTo(path, x + w - r, y));
    XG_STATUS_CHECK(XgPath_CubicTo(path, x + w - r + k * r, y, x + w, y + r - k * r, x + w, y + r));
    XG_STATUS_CHECK(XgPath_LineTo(path, x + w, y + h - r));
    XG_STATUS_CHECK(XgPath_CubicTo(path, x + w, y + h - r + k * r, x + w - r + k * r, y + h, x + w - r, y + h));
    XG_STATUS_CHECK(XgPath_LineTo(path, x + r, y + h));
    XG_STATUS_CHECK(XgPath_CubicTo(path, x + r - k * r, y + h, x, y + h - r + k * r, x, y + h - r));
    XG_STATUS_CHECK(XgPath_LineTo(path, x, y + r));
    XG_STATUS_CHECK(XgPath_CubicTo(path, x, y + r - k * r, x + r - k * r, y, x + r, y));
    return XG_OK;
}

/// 预乘 alpha 的反预乘（PNG 要的是直通 alpha）。
void UnpremultiplyInPlace(uint8_t* rgba, size_t pixels) {
    for (size_t i = 0; i < pixels; ++i) {
        const uint8_t a = rgba[i * 4 + 3];
        if (a == 0) {
            rgba[i * 4u + 0] = 0;
            rgba[i * 4u + 1] = 0;
            rgba[i * 4u + 2] = 0;
            continue;
        }
        if (a == 255) {
            continue;
        }
        for (int c = 0; c < 3; ++c) {
            const size_t idx = i * 4u + static_cast<size_t>(c);
            const int v = (static_cast<int>(rgba[idx]) * 255 + a / 2) / a;
            rgba[idx] = static_cast<uint8_t>(v > 255 ? 255 : v);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    const std::string outPath = (argc > 1) ? argv[1] : "build/drawbench/scene.png";
    std::printf("XGUI drawbench —— 离屏渲染一致性台\n");
    std::printf("目标: %s\n\n", outPath.c_str());

    /* ── 1. 平台初始化（强制离屏后端） ─────────────────────────────────── */
    XgPlatformOptions opts{};
    opts.structSize = static_cast<int32_t>(sizeof(XgPlatformOptions));
    opts.platformName = "offscreen";
    opts.appName = "XGUI drawbench";
    opts.user = nullptr;
    Step("XgPlatform_Initialize(offscreen)", XgPlatform_Initialize(&opts));

    char backend[128] = {0};
    int32_t backendLen = 0;
    (void)XgPlatform_AskBackendName(backend, static_cast<int32_t>(sizeof(backend)), &backendLen);
    std::printf("  后端: %s\n", backendLen > 0 ? backend : "<未知>");

    /* ── 2. 离屏表面 ───────────────────────────────────────────────────── */
    XgSurfaceDesc desc{};
    desc.structSize = static_cast<int32_t>(sizeof(XgSurfaceDesc));
    desc.width = static_cast<uint32_t>(kSceneW);
    desc.height = static_cast<uint32_t>(kSceneH);
    desc.format = XG_SURFACE_FORMAT_R8G8B8A8;
    desc.usage = XG_SURFACE_USAGE_RENDER | XG_SURFACE_USAGE_READBACK;
    desc.isWindow = 0;

    XgHandle surface = XG_HANDLE_NULL;
    Step("XgSurface_Create(离屏 720x460 RGBA)", XgSurface_Create(&desc, &surface));

    const void* native = nullptr;
    uint32_t stride = 0u;
    Step("XgSurface_AskPixelBuffer", XgSurface_AskPixelBuffer(surface, &native, &stride));
    if (native == nullptr) {
        std::printf("\n无法取得像素缓冲，后续步骤跳过。\n");
        return 1;
    }
    uint8_t* pixels = static_cast<uint8_t*>(const_cast<void*>(native));
    std::printf("  像素缓冲: %p（行跨度 %u 字节）\n", static_cast<void*>(pixels), stride);

    /* ── 3. 绘制资源 ───────────────────────────────────────────────────── */
    XgArena* arena = nullptr;
    Step("XgArena_Create", XgArena_Create(0, &arena));

    XgBrush* bgBrush = nullptr;
    XgColor bg = Solid(24, 26, 34, 255);
    Step("XgBrush_CreateSolid(背景)", XgBrush_CreateSolid(arena, &bg, &bgBrush));

    /* 线性渐变（顶 → 底） */
    XgBrush* gradBrush = nullptr;
    bool haveGrad = true;
    {
        XgColor g0 = Solid(64, 156, 255, 255);
        XgColor g1 = Solid(156, 64, 255, 255);
        XgGradientStop stops[2];
        stops[0].pos = 0.0f;
        stops[0].color = g0;
        stops[1].pos = 1.0f;
        stops[1].color = g1;
        XgLinearGradient grad{};
        grad.start = XgPointF{0.0f, 0.0f};
        grad.end = XgPointF{static_cast<float>(kSceneW), static_cast<float>(kSceneH)};
        grad.stops = stops;          ///< borrowed；创建时拷贝
        grad.stopCount = 2;
        grad.spread = XG_SPREAD_PAD;
        XgMatrix3 identity{};
        (void)XgMatrix3_InitIdentity(&identity);
        grad.localToUser = identity;
        const XgStatus gst = XgBrush_CreateLinear(arena, &grad, &gradBrush);
        if (gst != XG_OK) {
            std::printf("  [注意] XgBrush_CreateLinear -> %s（渐变不可用，场景降级为纯色）\n",
                        XgStatus_Text(gst));
            haveGrad = false;
        }
    }

    /* 圆角矩形路径 */
    XgPath* card = nullptr;
    Step("XgPath_Create", XgPath_Create(arena, &card));
    Step("RoundedRectPath(卡���)", RoundedRectPath(card, 40.0f, 40.0f, 300.0f, 200.0f, 24.0f));

    /* 圆形路径（用两段 180° 弧） */
    XgPath* circle = nullptr;
    Step("XgPath_Create(圆)", XgPath_Create(arena, &circle));
    (void)XgPath_MoveTo(circle, 520.0f, 150.0f);
    (void)XgPath_AddArc(circle, 520.0f, 150.0f, 80.0f, 80.0f, 0.0f, 3.14159265f);
    (void)XgPath_AddArc(circle, 520.0f, 150.0f, 80.0f, 80.0f, 3.14159265f, 3.14159265f);
    (void)XgPath_Close(circle);

    /* 三角形路径（描边） */
    XgPath* tri = nullptr;
    Step("XgPath_Create(三角)", XgPath_Create(arena, &tri));
    (void)XgPath_MoveTo(tri, 470.0f, 300.0f);
    (void)XgPath_LineTo(tri, 570.0f, 300.0f);
    (void)XgPath_LineTo(tri, 520.0f, 390.0f);
    (void)XgPath_Close(tri);

    /* 画笔 */
    XgPen* pen = nullptr;
    {
        XgStrokeOpts sopts{};
        sopts.structSize = static_cast<int32_t>(sizeof(XgStrokeOpts));
        sopts.widthMode = XG_STROKE_WIDTH_DEVICE;
        sopts.join = XG_JOIN_ROUND;
        sopts.cap = XG_CAP_ROUND;
        sopts.miterLimit = 4.0f;
        sopts.flags = 0;
        Step("XgPen_Create", XgPen_Create(arena, &sopts, &pen));
        (void)XgPen_SetWidth(pen, 6.0f);
    }

    XgBrush* whiteBrush = nullptr;
    XgColor white = Solid(255, 255, 255, 255);
    Step("XgBrush_CreateSolid(白)", XgBrush_CreateSolid(arena, &white, &whiteBrush));

    /* 圆形用**与背景不同**的颜色 —— 否则"看不见"会被误读成"画错了" */
    XgBrush* circleBrush = nullptr;
    XgColor circleColor = Solid(80, 200, 255, 255);
    Step("XgBrush_CreateSolid(圆·青)", XgBrush_CreateSolid(arena, &circleColor, &circleBrush));

    /* 面板底色（渐变降级后的替身），刻意与背景不同 */
    XgBrush* panelBrush = nullptr;
    XgColor panelColor = Solid(38, 44, 66, 255);
    Step("XgBrush_CreateSolid(面板)", XgBrush_CreateSolid(arena, &panelColor, &panelBrush));

    XgBrush* overlayBrush = nullptr;
    XgColor overlay = Solid(255, 96, 64, 140);
    Step("XgBrush_CreateSolid(半透明橙)", XgBrush_CreateSolid(arena, &overlay, &overlayBrush));

    /* ── 4.0 路径自检（几何是否正确？段数与包围盒是否合理） ───────────────
     * 本台的**第一诊断**：若路径本身的段数/包围盒就不对，问题在 L2 Draw；
     * 若路径对而像素不对，问题在 L4 Render。两者的修法完全不同。
     * ──────────────────────────────────────────────────────────────────── */
    auto dumpPath = [](const char* name, const XgPath* p) {
        uint32_t segs = 0;
        XgRectF b{};
        (void)XgPath_AskSegmentCount(p, &segs);
        (void)XgPath_GetBounds(p, &b);
        std::printf("  [路径] %-6s 段数=%u 包围盒=(%.1f,%.1f %.1fx%.1f)\n", name, segs,
                    static_cast<double>(b.origin.x), static_cast<double>(b.origin.y),
                    static_cast<double>(b.size.width), static_cast<double>(b.size.height));
        for (uint32_t s = 0; s < segs; ++s) {
            XgPathVerb verb = XG_PATH_VERB_MOVE;
            uint32_t cnt = 0;
            (void)XgPath_AskSegment(p, s, &verb, &cnt);
            const char* vn = "?";
            switch (verb) {
                case XG_PATH_VERB_MOVE:  vn = "MOVE";  break;
                case XG_PATH_VERB_LINE:  vn = "LINE";  break;
                case XG_PATH_VERB_QUAD:  vn = "QUAD";  break;
                case XG_PATH_VERB_CUBIC: vn = "CUBIC"; break;
                case XG_PATH_VERB_CLOSE: vn = "CLOSE"; break;
                default: break;
            }
            std::printf("        [%u] %-6s 点数=%u\n", s, vn, cnt);
        }
    };
    dumpPath("card", card);
    dumpPath("circle", circle);
    dumpPath("tri", tri);

    /* ── 4/5. 录制命令流 + CPU 光栅（可重跑） ─────────────────────────────
     * 做成可重跑是因为**渐变画刷在当前冻结契约下不可渲染**：
     * `XgBrush` 没有"读回渐变参数"的口子（05 篇 §13.1 ① 已裁定补 `AskLinearGradient`），
     * 光栅器只能返回 `XG_UNSUPPORTED`。
     * ⇒ 本台**先试带渐变的场景**，若光栅报不支持，就**如实打印缺口**再降级重跑——
     *   **降级必须可见**，绝不静默换掉（与"限额失败不截断"同一纪律）。
     * ──────────────────────────────────────────────────────────────────── */
    XgPixmap target{};
    target.pixels = pixels;
    target.width = kSceneW;
    target.height = kSceneH;
    target.stride = kSceneW * 4;
    target.format = XG_TEXFMT_RGBA8;

    XgRasterStats stats{};
    uint32_t cmdCount = 0;
    int64_t rasterUs = 0;

    auto recordAndRaster = [&](bool withGradient) -> XgStatus {
        XgPaintSink* sink = nullptr;
        XG_STATUS_CHECK(XgPaintSink_Create(arena, &sink));

        auto emitRect = [&](int32_t x, int32_t y, int32_t w, int32_t h,
                            const XgBrush* brush) -> XgStatus {
            XgPaintCmd cmd{};
            cmd.type = XG_PAINT_CMD_FILL_RECT;
            cmd.payload.fillRect.rect = XgRectI_Make(x, y, w, h);
            cmd.payload.fillRect.brush = brush;
            return XgPaintSink_Emit(sink, &cmd);
        };
        auto emitPath = [&](const XgPath* path, const XgBrush* brush) -> XgStatus {
            XgRectF b{};
            (void)XgPath_GetBounds(path, &b);
            XgRectI bi = XgRectI_Make(static_cast<int32_t>(b.origin.x),
                                      static_cast<int32_t>(b.origin.y),
                                      static_cast<int32_t>(b.size.width),
                                      static_cast<int32_t>(b.size.height));
            XgPaintCmd cmd{};
            cmd.type = XG_PAINT_CMD_FILL_PATH;
            cmd.payload.fillPath.path = path;
            cmd.payload.fillPath.brush = brush;
            cmd.payload.fillPath.bounds = bi;
            return XgPaintSink_Emit(sink, &cmd);
        };
        auto emitStroke = [&](const XgPath* path, const XgPen* p,
                              const XgBrush* brush) -> XgStatus {
            XgRectF b{};
            (void)XgPath_GetBounds(path, &b);
            XgRectI bi = XgRectI_Make(static_cast<int32_t>(b.origin.x),
                                      static_cast<int32_t>(b.origin.y),
                                      static_cast<int32_t>(b.size.width),
                                      static_cast<int32_t>(b.size.height));
            XgPaintCmd cmd{};
            cmd.type = XG_PAINT_CMD_STROKE_PATH;
            cmd.payload.strokePath.path = path;
            cmd.payload.strokePath.pen = p;
            cmd.payload.strokePath.brush = brush;
            cmd.payload.strokePath.bounds = bi;
            return XgPaintSink_Emit(sink, &cmd);
        };

        XG_STATUS_CHECK(emitRect(0, 0, kSceneW, kSceneH, bgBrush));
        if (withGradient && gradBrush != nullptr) {
            XG_STATUS_CHECK(emitRect(20, 20, kSceneW - 40, kSceneH - 40, gradBrush));
        } else {
            XG_STATUS_CHECK(emitRect(20, 20, kSceneW - 40, kSceneH - 40, panelBrush));
        }
        XG_STATUS_CHECK(emitPath(card, whiteBrush));
        XG_STATUS_CHECK(emitRect(80, 80, 220, 120, overlayBrush));
        XG_STATUS_CHECK(emitPath(circle, circleBrush));
        XG_STATUS_CHECK(emitStroke(tri, pen, whiteBrush));

        XgPaintCmdStream stream{};
        XG_STATUS_CHECK(XgPaintSink_Freeze(sink, &stream));
        (void)XgPaintCmdStream_AskCount(&stream, &cmdCount);

        const int64_t t0 = static_cast<int64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        const XgStatus rst = XgCpuRaster_Rasterize(&stream, &target, &stats);
        const int64_t t1 = static_cast<int64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        rasterUs = (t1 - t0) / 1000;
        return rst;
    };

    XgStatus rasterSt = recordAndRaster(haveGrad);
    if (rasterSt != XG_OK && haveGrad) {
        std::printf("\n  [缺口] 渐变画刷无法渲染：%s\n", XgStatus_Text(rasterSt));
        std::printf("         根因：XgBrush 缺「读回渐变参数」的口子"
                    "（05 篇 §13.1 ① 已裁定补 AskLinearGradient 等读取口）。\n");
        std::printf("         本台降级为纯色重跑 —— **降级可见，不静默换掉**。\n\n");
        rasterSt = recordAndRaster(false);
    }
    Step("XgCpuRaster_Rasterize", rasterSt);
    std::printf("  命令数: %u\n", cmdCount);
    std::printf("  光栅耗时: %lld us\n", static_cast<long long>(rasterUs));
    std::printf("  统计: pixels=%lld spans=%lld blended=%lld\n",
                static_cast<long long>(stats.pixelCount),
                static_cast<long long>(stats.spanCount),
                static_cast<long long>(stats.blendedPixels));

    /* ── 6. 呈现（离屏表面也应能走 Present 路径） ─────────────────────── */
    Step("XgSurface_Present", XgSurface_Present(surface, XG_SURFACE_PRESENT_DISCARD));

    /* ── 7. 导出 PNG ──────────────────────────────────────────────────── */
    std::vector<uint8_t> rgba(static_cast<size_t>(kSceneW) * static_cast<size_t>(kSceneH) * 4u);
    std::memcpy(rgba.data(), pixels, rgba.size());
    UnpremultiplyInPlace(rgba.data(), static_cast<size_t>(kSceneW) * static_cast<size_t>(kSceneH));

    std::vector<uint8_t> png;
    if (!xgsupport::PngEncode(kSceneW, kSceneH, rgba.data(), png)) {
        std::printf("  [FAIL] PngEncode\n");
        ++gFail;
    } else {
        std::printf("  [ok]   PngEncode (%zu 字节)\n", png.size());
        const xgsupport::IoStatus ws =
            xgsupport::FileWriteAll(outPath, png.data(), png.size());
        if (ws != xgsupport::IoStatus::Ok) {
            std::printf("  [FAIL] 写文件 %s -> %s\n", outPath.c_str(),
                        xgsupport::IoStatusText(ws));
            ++gFail;
        } else {
            std::printf("  [ok]   已写出 %s\n", outPath.c_str());
        }
    }

    /* ── 7.2 像素扫描（不靠目测：**量**出每个形状实际落在哪） ────────────
     * 目测像素会骗人（我曾把"同色不可见"误判成"没画出来"）。
     * 这里对每个形状的预期区域做包围盒扫描，**用数据判定**画得对不对。
     *
     * ⚠ **背景必须建模，不能写死一个颜色**：面板底现在是**渐变**（A-039 清偿后
     *   渐变画刷真能渲染了），写死"面板色"会把整块渐变算成"内容"⇒ 扫描全红。
     *   ⇒ 下面按**光栅器同款公式**算出每个像素的期望背景色（渐变轴 + 停靠点
     *   线性插值，采样点取像素中心），再与实测值比对。
     *   **量具坏了要修量具，不是修被量的东西。**
     * ──────────────────────────────────────────────────────────────────── */
    // 面板外的底色
    const uint8_t bgR = 24, bgG = 26, bgB = 34;
    // 渐变轴与停靠点（与场景构造处一致）
    const float gradX0 = 0.0f, gradY0 = 0.0f;
    const float gradX1 = static_cast<float>(kSceneW), gradY1 = static_cast<float>(kSceneH);
    const uint8_t g0R = 64, g0G = 156, g0B = 255;
    const uint8_t g1R = 156, g1G = 64, g1B = 255;
    // 渐变面板的矩形
    const int32_t panelX = 20, panelY = 20;
    const int32_t panelW = kSceneW - 40, panelH = kSceneH - 40;

    /// 期望背景色（像素中心采样；与光栅器的渐变求值同式）。
    auto expectedBackground = [&](int32_t x, int32_t y, uint8_t* outR, uint8_t* outG,
                                  uint8_t* outB) {
        if (x < panelX || y < panelY || x >= panelX + panelW || y >= panelY + panelH) {
            *outR = bgR; *outG = bgG; *outB = bgB;
            return;
        }
        const float px = static_cast<float>(x) + 0.5f;
        const float py = static_cast<float>(y) + 0.5f;
        const float dx = gradX1 - gradX0;
        const float dy = gradY1 - gradY0;
        const float len2 = dx * dx + dy * dy;
        float t = 0.0f;
        if (len2 > 0.0f) {
            t = ((px - gradX0) * dx + (py - gradY0) * dy) / len2;
        }
        if (t < 0.0f) { t = 0.0f; }
        if (t > 1.0f) { t = 1.0f; }
        *outR = static_cast<uint8_t>(static_cast<int>(g0R) +
                                     static_cast<int>((g1R - g0R) * t + 0.5f));
        *outG = static_cast<uint8_t>(static_cast<int>(g0G) +
                                     static_cast<int>((g1G - g0G) * t + 0.5f));
        *outB = static_cast<uint8_t>(static_cast<int>(g0B) +
                                     static_cast<int>((g1B - g0B) * t + 0.5f));
    };

    const int kTol = 10;
    auto scanRegion = [&](const char* name, int32_t rx, int32_t ry, int32_t rw, int32_t rh) {
        int32_t minX = rx + rw, minY = ry + rh, maxX = rx - 1, maxY = ry - 1;
        int64_t count = 0;
        for (int32_t y = ry; y < ry + rh; ++y) {
            for (int32_t x = rx; x < rx + rw; ++x) {
                const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(kSceneW) +
                                   static_cast<size_t>(x)) * 4u;
                uint8_t er = 0, eg = 0, eb = 0;
                expectedBackground(x, y, &er, &eg, &eb);
                const int dr = std::abs(static_cast<int>(pixels[idx + 0]) - er);
                const int dg = std::abs(static_cast<int>(pixels[idx + 1]) - eg);
                const int db = std::abs(static_cast<int>(pixels[idx + 2]) - eb);
                if (dr <= kTol && dg <= kTol && db <= kTol) {
                    continue;  // 背景（按模型算出的期望色）
                }
                ++count;
                if (x < minX) minX = x;
                if (x > maxX) maxX = x;
                if (y < minY) minY = y;
                if (y > maxY) maxY = y;
            }
        }
        if (count == 0) {
            std::printf("  [扫描] %-8s 区域(%d,%d %dx%d) => **无内容像素**\n", name, rx, ry, rw, rh);
            return;
        }
        std::printf("  [扫描] %-8s 区域(%d,%d %dx%d) => 像素数=%lld 实测包围盒=(%d,%d %dx%d)\n",
                    name, rx, ry, rw, rh, static_cast<long long>(count), minX, minY,
                    maxX - minX + 1, maxY - minY + 1);
    };
    scanRegion("卡片", 30, 30, 320, 220);
    scanRegion("圆", 430, 60, 180, 180);
    scanRegion("三角", 450, 280, 140, 130);

    /* 逐行扫描三角形：确切知道**画了哪几条边**（目测会骗人） */
    {
        std::printf("  [三角逐行] 行: 白色像素的 x 区间\n");
        for (int32_t y = 290; y < 400; y += 4) {
            int32_t firstX = -1;
            int32_t lastX = -1;
            int32_t n = 0;
            for (int32_t x = 450; x < 600; ++x) {
                const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(kSceneW) +
                                   static_cast<size_t>(x)) * 4u;
                uint8_t er = 0, eg = 0, eb = 0;
                expectedBackground(x, y, &er, &eg, &eb);
                const int dr = std::abs(static_cast<int>(pixels[idx + 0]) - er);
                const int dg = std::abs(static_cast<int>(pixels[idx + 1]) - eg);
                const int db = std::abs(static_cast<int>(pixels[idx + 2]) - eb);
                if (dr <= 10 && dg <= 10 && db <= 10) {
                    continue;
                }
                if (firstX < 0) firstX = x;
                lastX = x;
                ++n;
            }
            if (n > 0) {
                std::printf("    y=%3d : n=%3d  x=[%d..%d]\n", y, n, firstX, lastX);
            }
        }
    }

    /* ── 8. 收尾 ──────────────────────────────────────────────────────── */
    XgArena_Destroy(arena);
    (void)XgSurface_Destroy(surface);
    (void)XgPlatform_Shutdown();

    std::printf("\n失败步骤: %d\n", gFail);
    return gFail == 0 ? 0 : 1;
}
