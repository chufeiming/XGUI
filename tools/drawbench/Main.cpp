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
 *      xgui_bench_draw [输出 PNG 路径] [场景名]
 *      默认输出 build/drawbench/scene.png；默认场景 = drawbench（既有基线场景）。
 *      场景名：drawbench | image | blend | geometry | compose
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
#include "XGUI/Draw/Image.h"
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

/// 实色（**预乘 alpha**，与 L2 的颜色不变量一致）。
///
/// ⚠ **只预乘一次**：`XgColor_FromRgba` **内部已经预乘** ⇒ 再调一次
///   `XgColor_Premultiply` 就是**二次预乘**（半透明色被压暗两次：alpha=140 的
///   (255,96,64) 会变成 (77,29,19)，而不是 (140,53,35)）⇒ 渲染出的半透明叠色
///   偏暗 ⇒ **基线记录的是错的渲染**。
///
///   **2026-10-23 负责人裁定 ⇒ 已修**：本函数此前是**二次预乘** ⇒ 全台现在
///   **只有这一条颜色语义**（旧的 `SolidOnce()` 已并入本函数 ⇒ 不再两套口径，
///   否则"哪个场景变了"永远不可解释）。
///   ⇒ 既有 `drawbench` 基线**已重录**（走 snapshot-accept 流程）：差分证明见
///   交付报告——变化像素**恰为**半透明画刷的覆盖区，且逐像素等于公式预测值；
///   **不透明区域逐字节不变**（不透明源色经穷举证明不受预乘口径影响）。
XgColor Solid(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return XgColor_FromRgba(r, g, b, a);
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

/* ============================================================================
 *  黄金快照场景库（**每个场景只压一条路径**）
 * ----------------------------------------------------------------------------
 *  为什么要多个场景：像素级回归网原本只覆盖 1 个场景（drawbench）⇒ 绘制路径的
 *  大部分行为**没有任何像素级保护**——改坏了没人知道，等到有人补基线时就会把
 *  "回归"一起录进去。新场景与路径的对应关系：
 *
 *      image     L2 图像解码/缩放 + L4 DRAW_IMAGE 采样（1:1 / 放大 / 缩小）
 *      blend     L4 混合模式（Porter-Duff / 可分离）+ alpha 合成
 *      geometry  L2 路径（圆/三角/线/曲线/矩形）+ 几何抗锯齿边缘
 *      compose   离屏表面 → 图像 → 主画布的**重新合成**（含缩小与整体调制）
 *
 *  **确定性**：场景里没有时间、随机数、线程调度顺序、指针地址 ⇒ 同一二进制连跑
 *  两次 ⇒ PNG 逐字节相同（基线成立的前提）。
 * ==========================================================================*/

/** 新场景的画布尺寸（统一 320×240；引擎的 PNG 编码器输出未压缩块 ⇒ 约 307 KB/张）。 */
constexpr int32_t kSnapW = 320;
constexpr int32_t kSnapH = 240;

/** 离屏表面 + 其 CPU 可见像素（**离屏渲染的唯一公共通路**）。 */
struct Offscreen {
    XgHandle surface = XG_HANDLE_NULL;
    uint8_t*  pixels  = nullptr;
    uint32_t  stride  = 0u;
    int32_t   width   = 0;
    int32_t   height  = 0;
};

/** 建离屏表面并取其像素缓冲。 */
XgStatus MakeOffscreen(int32_t w, int32_t h, Offscreen* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgSurfaceDesc desc{};
    desc.structSize = static_cast<int32_t>(sizeof(XgSurfaceDesc));
    desc.width  = static_cast<uint32_t>(w);
    desc.height = static_cast<uint32_t>(h);
    desc.format = XG_SURFACE_FORMAT_R8G8B8A8;
    desc.usage  = XG_SURFACE_USAGE_RENDER | XG_SURFACE_USAGE_READBACK;
    desc.isWindow = 0;
    XG_STATUS_CHECK(XgSurface_Create(&desc, &out->surface));
    const void* native = nullptr;
    uint32_t stride = 0u;
    XG_STATUS_CHECK(XgSurface_AskPixelBuffer(out->surface, &native, &stride));
    if (native == nullptr) {
        return XG_PLATFORM_NO_SURFACE;
    }
    out->pixels = static_cast<uint8_t*>(const_cast<void*>(native));
    out->stride = stride;
    out->width  = w;
    out->height = h;
    return XG_OK;
}

/** 释放离屏表面。 */
void DestroyOffscreen(Offscreen* off) {
    if (off == nullptr || off->surface == XG_HANDLE_NULL) {
        return;
    }
    (void)XgSurface_Destroy(off->surface);
    off->surface = XG_HANDLE_NULL;
    off->pixels  = nullptr;
}

/** 导出 PNG：表面像素是**预乘**的 ⇒ 先反预乘（PNG 要的是直通 alpha）。 */
bool ExportPng(const Offscreen& off, const std::string& outPath) {
    const size_t pixels = static_cast<size_t>(off.width) * static_cast<size_t>(off.height);
    std::vector<uint8_t> rgba(pixels * 4u);
    for (int32_t y = 0; y < off.height; ++y) {
        std::memcpy(&rgba[static_cast<size_t>(y) * static_cast<size_t>(off.width) * 4u],
                    off.pixels + static_cast<size_t>(y) * static_cast<size_t>(off.stride),
                    static_cast<size_t>(off.width) * 4u);
    }
    UnpremultiplyInPlace(rgba.data(), pixels);
    std::vector<uint8_t> png;
    if (!xgsupport::PngEncode(off.width, off.height, rgba.data(), png)) {
        std::printf("  [FAIL] PngEncode\n");
        return false;
    }
    const xgsupport::IoStatus ws = xgsupport::FileWriteAll(outPath, png.data(), png.size());
    if (ws != xgsupport::IoStatus::Ok) {
        std::printf("  [FAIL] 写文件 %s -> %s\n", outPath.c_str(),
                    xgsupport::IoStatusText(ws));
        return false;
    }
    std::printf("  [ok]   已写出 %s（PNG %zu 字节）\n", outPath.c_str(), png.size());
    return true;
}

/** 把命令流光栅到目标位图（**与主场景同一条 CPU 光栅路径**）。 */
XgStatus RasterizeTo(XgPaintSink* sink, Offscreen* target) {
    XgPaintCmdStream stream{};
    XG_STATUS_CHECK(XgPaintSink_Freeze(sink, &stream));
    XgPixmap pix{};
    pix.pixels = target->pixels;
    pix.width  = target->width;
    pix.height = target->height;
    pix.stride = static_cast<int32_t>(target->stride);
    pix.format = XG_TEXFMT_RGBA8;
    XgRasterStats stats{};
    return XgCpuRaster_Rasterize(&stream, &pix, &stats);
}

/** 图像句柄的登记簿（**句柄必须活过光栅期** ⇒ 光栅之后才销毁）。 */
std::vector<XgImage> gImageHandles;

/** 发一条 DRAW_IMAGE 命令（引用 = 句柄 + 版本 + 种类）。 */
XgStatus EmitDrawImage(XgPaintSink* sink, XgImage handle, uint32_t version,
                        int32_t dx, int32_t dy, int32_t dw, int32_t dh,
                        int32_t sw, int32_t sh, const XgBrush* modulate) {
    XgPaintCmd cmd{};
    cmd.type = XG_PAINT_CMD_DRAW_IMAGE;
    cmd.payload.drawImage.ref.handle = handle;
    cmd.payload.drawImage.ref.version = version;
    cmd.payload.drawImage.ref.kind = XG_RESOURCE_IMAGE;
    cmd.payload.drawImage.dst = XgRectI_Make(dx, dy, dw, dh);
    cmd.payload.drawImage.src = XgRectI_Make(0, 0, sw, sh);
    cmd.payload.drawImage.brush = modulate;
    return XgPaintSink_Emit(sink, &cmd);
}

/** 发一条 FILL_PATH 命令（包围盒由路径自身算出 ⇒ 与本台既有场景同款）。 */
XgStatus EmitFillPath(XgPaintSink* sink, const XgPath* path, const XgBrush* brush) {
    XgRectF b{};
    (void)XgPath_GetBounds(path, &b);
    XgPaintCmd cmd{};
    cmd.type = XG_PAINT_CMD_FILL_PATH;
    cmd.payload.fillPath.path = path;
    cmd.payload.fillPath.brush = brush;
    cmd.payload.fillPath.bounds = XgRectI_Make(static_cast<int32_t>(b.origin.x),
                                                static_cast<int32_t>(b.origin.y),
                                                static_cast<int32_t>(b.size.width),
                                                static_cast<int32_t>(b.size.height));
    return XgPaintSink_Emit(sink, &cmd);
}

/** 发一条 STROKE_PATH 命令（包围盒由路径自身算出）。 */
XgStatus EmitStrokePath(XgPaintSink* sink, const XgPath* path, const XgPen* pen,
                         const XgBrush* brush) {
    XgRectF b{};
    (void)XgPath_GetBounds(path, &b);
    XgPaintCmd cmd{};
    cmd.type = XG_PAINT_CMD_STROKE_PATH;
    cmd.payload.strokePath.path = path;
    cmd.payload.strokePath.pen = pen;
    cmd.payload.strokePath.brush = brush;
    cmd.payload.strokePath.bounds = XgRectI_Make(static_cast<int32_t>(b.origin.x),
                                                  static_cast<int32_t>(b.origin.y),
                                                  static_cast<int32_t>(b.size.width),
                                                  static_cast<int32_t>(b.size.height));
    return XgPaintSink_Emit(sink, &cmd);
}

/** 圆形路径（两段 180° 弧；与本台既有场景同款构造）。 */
XgStatus CirclePath(XgPath* path, float cx, float cy, float r, bool closePath) {
    XG_STATUS_CHECK(XgPath_MoveTo(path, cx + r, cy));
    XG_STATUS_CHECK(XgPath_AddArc(path, cx, cy, r, r, 0.0f, 3.14159265f));
    XG_STATUS_CHECK(XgPath_AddArc(path, cx, cy, r, r, 3.14159265f, 3.14159265f));
    if (closePath) {
        XG_STATUS_CHECK(XgPath_Close(path));
    }
    return XG_OK;
}

/** 建一支画笔（线宽 + 接头 + 端帽）。 */
XgStatus MakePen(XgArena* arena, float width, XgLineJoin join, XgLineCap cap,
                  XgPen** out) {
    XgStrokeOpts opts{};
    opts.structSize = static_cast<int32_t>(sizeof(XgStrokeOpts));
    opts.widthMode = XG_STROKE_WIDTH_DEVICE;
    opts.join = join;
    opts.cap = cap;
    opts.miterLimit = 4.0f;
    opts.flags = 0;
    XG_STATUS_CHECK(XgPen_Create(arena, &opts, out));
    XG_STATUS_CHECK(XgPen_SetWidth(*out, width));
    return XG_OK;
}

/** L2 缩放 ⇒ 图像句柄 + 版本（**版本必须与光栅期一致** ⇒ 从句柄问回来）。 */
bool MakeScaledImage(XgArena* arena, const XgImageData* src, uint32_t w, uint32_t h,
                      XgFilter filter, XgImage* outHandle, uint32_t* outVersion) {
    XgImageData* scaled = nullptr;
    const XgStatus st = XgImage_Scale(arena, src, w, h, filter, &scaled);
    if (st != XG_OK) {
        std::printf("  [FAIL] XgImage_Scale(%u×%u) -> %s\n", w, h, XgStatus_Text(st));
        ++gFail;
        return false;
    }
    const XgStatus cst = XgImage_Create(scaled, outHandle);
    if (cst != XG_OK) {
        std::printf("  [FAIL] XgImage_Create(缩放图) -> %s\n", XgStatus_Text(cst));
        ++gFail;
        return false;
    }
    gImageHandles.push_back(*outHandle);
    const XgImageData* back = nullptr;
    const XgStatus ast = XgImage_AskData(*outHandle, &back, outVersion);
    if (ast != XG_OK) {
        std::printf("  [FAIL] XgImage_AskData(缩放图) -> %s\n", XgStatus_Text(ast));
        ++gFail;
        return false;
    }
    return true;
}

/** 造 32×32 的源图（确定性图案；右下象限**半透明** ⇒ 覆盖导入侧的预乘路径）。 */
bool BuildSourcePng(std::vector<uint8_t>* outPng) {
    constexpr int32_t kN = 32;
    std::vector<uint8_t> rgba(static_cast<size_t>(kN) * static_cast<size_t>(kN) * 4u);
    for (int32_t y = 0; y < kN; ++y) {
        for (int32_t x = 0; x < kN; ++x) {
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(kN) +
                              static_cast<size_t>(x)) * 4u;
            const bool border = (x == 0 || y == 0 || x == kN - 1 || y == kN - 1);
            const bool diag = (x == y);
            const uint8_t a = (x >= 16 && y >= 16) ? 128u : 255u;
            uint8_t r = static_cast<uint8_t>(x * 8);
            uint8_t g = static_cast<uint8_t>(y * 8);
            uint8_t b = static_cast<uint8_t>((x + y) * 4);
            if (border) {
                r = 255u;
                g = 255u;
                b = 255u;
            } else if (diag) {
                r = 0u;
                g = 0u;
                b = 0u;
            }
            rgba[i + 0u] = r;
            rgba[i + 1u] = g;
            rgba[i + 2u] = b;
            rgba[i + 3u] = a;
        }
    }
    if (!xgsupport::PngEncode(kN, kN, rgba.data(), *outPng)) {
        std::printf("  [FAIL] 源图 PngEncode\n");
        return false;
    }
    return true;
}

/** 场景 image：L2 解码 + L2 缩放 + L4 采样（1:1 / 放大 / 缩小）。 */
bool BuildImageScene(XgArena* arena, XgPaintSink* sink) {
    XgBrush* bg = nullptr;
    XgColor bgColor = Solid(18, 20, 26, 255);
    if (XgBrush_CreateSolid(arena, &bgColor, &bg) != XG_OK) {
        return false;
    }
    XgPaintCmd cmd{};
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = XgRectI_Make(0, 0, kSnapW, kSnapH);
    cmd.payload.fillRect.brush = bg;
    if (XgPaintSink_Emit(sink, &cmd) != XG_OK) {
        return false;
    }

    /* 源图：PNG 字节 → **引擎内建解码器** → 图像句柄（版本随内容递增）。 */
    std::vector<uint8_t> png;
    if (!BuildSourcePng(&png)) {
        return false;
    }
    XgImageData* data = nullptr;
    const XgStatus decSt = XgImage_Decode(png.data(), png.size(), nullptr, arena, &data);
    Step("XgImage_Decode(源图 PNG)", decSt);
    if (decSt != XG_OK) {
        return false;
    }
    XgImage handle = XG_HANDLE_NULL;
    const XgStatus createSt = XgImage_Create(data, &handle);
    Step("XgImage_Create(源图)", createSt);
    if (createSt != XG_OK) {
        return false;
    }
    gImageHandles.push_back(handle);
    uint32_t version = 0u;
    const XgImageData* back = nullptr;
    const XgStatus askSt = XgImage_AskData(handle, &back, &version);
    Step("XgImage_AskData(源图)", askSt);
    if (askSt != XG_OK) {
        return false;
    }

    /* L2 的缩放（`XgImage_Scale`）⇒ 覆盖 L2 的缩放滤波口径。 */
    XgImage bilinear64 = XG_HANDLE_NULL;
    uint32_t bilinear64Version = 0u;
    if (!MakeScaledImage(arena, data, 64u, 64u, XG_FILTER_BILINEAR, &bilinear64,
                         &bilinear64Version)) {
        return false;
    }
    XgImage nearest64 = XG_HANDLE_NULL;
    uint32_t nearest64Version = 0u;
    if (!MakeScaledImage(arena, data, 64u, 64u, XG_FILTER_NEAREST, &nearest64,
                         &nearest64Version)) {
        return false;
    }
    XgImage bilinear96 = XG_HANDLE_NULL;
    uint32_t bilinear96Version = 0u;
    if (!MakeScaledImage(arena, data, 96u, 96u, XG_FILTER_BILINEAR, &bilinear96,
                         &bilinear96Version)) {
        return false;
    }

    /* 布局（320×240）：
     *   第一行 y=10  ：1:1(32) / L4 2×(64) / L4 3×(96) / L2 双线性(64)
     *   第二行 y=115 ：L4 0.5×(16) / L4 0.25×(8) / L2 最近邻(64) / L2 双线性(96) */
    if (EmitDrawImage(sink, handle, version, 10, 10, 32, 32, 32, 32, nullptr) != XG_OK) {
        return false;
    }
    if (EmitDrawImage(sink, handle, version, 50, 10, 64, 64, 32, 32, nullptr) != XG_OK) {
        return false;
    }
    if (EmitDrawImage(sink, handle, version, 120, 10, 96, 96, 32, 32, nullptr) != XG_OK) {
        return false;
    }
    if (EmitDrawImage(sink, bilinear64, bilinear64Version, 220, 10, 64, 64, 64, 64,
                      nullptr) != XG_OK) {
        return false;
    }
    if (EmitDrawImage(sink, handle, version, 10, 115, 16, 16, 32, 32, nullptr) != XG_OK) {
        return false;
    }
    if (EmitDrawImage(sink, handle, version, 35, 115, 8, 8, 32, 32, nullptr) != XG_OK) {
        return false;
    }
    if (EmitDrawImage(sink, nearest64, nearest64Version, 55, 115, 64, 64, 64, 64,
                      nullptr) != XG_OK) {
        return false;
    }
    if (EmitDrawImage(sink, bilinear96, bilinear96Version, 130, 115, 96, 96, 96, 96,
                      nullptr) != XG_OK) {
        return false;
    }
    return true;
}

/** 场景 blend：L4 的混合模式 + alpha 合成。 */
bool BuildBlendScene(XgArena* arena, XgPaintSink* sink) {
    XgBrush* bg = nullptr;
    XgColor bgColor = Solid(28, 28, 32, 255);
    if (XgBrush_CreateSolid(arena, &bgColor, &bg) != XG_OK) {
        return false;
    }
    XgPaintCmd cmd{};
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = XgRectI_Make(0, 0, kSnapW, kSnapH);
    cmd.payload.fillRect.brush = bg;
    if (XgPaintSink_Emit(sink, &cmd) != XG_OK) {
        return false;
    }

    struct Cell {
        XgBlendMode mode;
        const char*  name;
        uint8_t      baseR;
        uint8_t      baseG;
        uint8_t      baseB;
        uint8_t      srcR;
        uint8_t      srcG;
        uint8_t      srcB;
        uint8_t      srcA;
    };
    /* 覆盖三族混合：Porter-Duff（SourceOver/Xor/Clear/SourceIn）、可分离
     * （Multiply/Difference/ColorDodge）、饱和型（Plus）。 */
    const Cell cells[8] = {
        {XG_BLEND_SOURCE_OVER, "SourceOver", 200, 60, 60, 90, 200, 250, 160},
        {XG_BLEND_MULTIPLY,     "Multiply",   60, 160, 90, 240, 200, 60, 200},
        {XG_BLEND_DIFFERENCE,  "Difference", 70, 130, 220, 230, 90, 160, 200},
        {XG_BLEND_PLUS,        "Plus",       40, 40, 40, 120, 130, 240, 180},
        {XG_BLEND_XOR,         "Xor",        90, 90, 140, 200, 70, 210, 170},
        {XG_BLEND_SOURCE_IN,   "SourceIn",   210, 120, 50, 70, 200, 120, 210},
        {XG_BLEND_CLEAR,       "Clear",      150, 150, 150, 240, 240, 240, 255},
        {XG_BLEND_COLOR_DODGE, "ColorDodge", 50, 90, 160, 250, 120, 30, 190},
    };
    const int32_t cellX[4] = {10, 90, 170, 250};
    const int32_t cellY[2] = {16, 96};
    for (uint32_t i = 0; i < 8u; ++i) {
        const int32_t x = cellX[i % 4u];
        const int32_t y = cellY[i / 4u];
        XgBrush* baseBrush = nullptr;
        XgColor baseColor = Solid(cells[i].baseR, cells[i].baseG, cells[i].baseB, 255);
        if (XgBrush_CreateSolid(arena, &baseColor, &baseBrush) != XG_OK) {
            return false;
        }
        XgPaintCmd base{};
        base.type = XG_PAINT_CMD_FILL_RECT;
        base.payload.fillRect.rect = XgRectI_Make(x, y, 60, 60);
        base.payload.fillRect.brush = baseBrush;
        if (XgPaintSink_Emit(sink, &base) != XG_OK) {
            return false;
        }
        XgBrush* srcBrush = nullptr;
        XgColor srcColor = Solid(cells[i].srcR, cells[i].srcG, cells[i].srcB, cells[i].srcA);
        if (XgBrush_CreateSolid(arena, &srcColor, &srcBrush) != XG_OK) {
            return false;
        }
        /* 混合模式走**状态栈**：`PUSH_STATE` → 绘制 → `POP_STATE`。 */
        XgPaintState state{};
        XgMatrix3 identity{};
        (void)XgMatrix3_InitIdentity(&identity);
        state.transform = identity;
        state.blend = static_cast<uint32_t>(cells[i].mode);
        state.opacity = 1.0f;
        state.aaMode = XG_GEOM_AA_GRAY;
        if (XgPaintSink_PushState(sink, &state) != XG_OK) {
            return false;
        }
        XgPaintCmd over{};
        over.type = XG_PAINT_CMD_FILL_RECT;
        over.payload.fillRect.rect = XgRectI_Make(x, y, 60, 60);
        over.payload.fillRect.brush = srcBrush;
        if (XgPaintSink_Emit(sink, &over) != XG_OK) {
            return false;
        }
        if (XgPaintSink_PopState(sink) != XG_OK) {
            return false;
        }
        std::printf("  [混合] %-11s 格位 (%d,%d)\n", cells[i].name, x, y);
    }

    /* alpha 梯度：同一底色上叠 4 档 alpha 的白（SourceOver 的连续档）。 */
    XgBrush* rampBase = nullptr;
    XgColor rampBaseColor = Solid(60, 60, 70, 255);
    if (XgBrush_CreateSolid(arena, &rampBaseColor, &rampBase) != XG_OK) {
        return false;
    }
    XgPaintCmd rampBaseCmd{};
    rampBaseCmd.type = XG_PAINT_CMD_FILL_RECT;
    rampBaseCmd.payload.fillRect.rect = XgRectI_Make(10, 170, 300, 56);
    rampBaseCmd.payload.fillRect.brush = rampBase;
    if (XgPaintSink_Emit(sink, &rampBaseCmd) != XG_OK) {
        return false;
    }
    const uint8_t alphas[4] = {32u, 96u, 160u, 224u};
    for (uint32_t i = 0; i < 4u; ++i) {
        XgBrush* white = nullptr;
        XgColor whiteColor = Solid(255, 255, 255, alphas[i]);
        if (XgBrush_CreateSolid(arena, &whiteColor, &white) != XG_OK) {
            return false;
        }
        XgPaintCmd c{};
        c.type = XG_PAINT_CMD_FILL_RECT;
        c.payload.fillRect.rect = XgRectI_Make(20 + static_cast<int32_t>(i) * 44, 178, 40, 40);
        c.payload.fillRect.brush = white;
        if (XgPaintSink_Emit(sink, &c) != XG_OK) {
            return false;
        }
    }
    return true;
}

/** 场景 geometry：路径几何 + 抗锯齿边缘。 */
bool BuildGeometryScene(XgArena* arena, XgPaintSink* sink) {
    XgBrush* bg = nullptr;
    XgColor bgColor = Solid(16, 18, 22, 255);
    if (XgBrush_CreateSolid(arena, &bgColor, &bg) != XG_OK) {
        return false;
    }
    XgPaintCmd cmd{};
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = XgRectI_Make(0, 0, kSnapW, kSnapH);
    cmd.payload.fillRect.brush = bg;
    if (XgPaintSink_Emit(sink, &cmd) != XG_OK) {
        return false;
    }

    XgBrush* white = nullptr;
    XgColor whiteColor = Solid(245, 245, 245, 255);
    if (XgBrush_CreateSolid(arena, &whiteColor, &white) != XG_OK) {
        return false;
    }

    /* ① 填充圆（**抗锯齿边缘**：圆弧被离散成三次贝塞尔 ⇒ 边缘必有灰阶）。 */
    XgPath* disc = nullptr;
    if (XgPath_Create(arena, &disc) != XG_OK) {
        return false;
    }
    if (CirclePath(disc, 58.0f, 58.0f, 40.0f, true) != XG_OK) {
        return false;
    }
    XgBrush* discBrush = nullptr;
    XgColor discColor = Solid(90, 200, 250, 255);
    if (XgBrush_CreateSolid(arena, &discColor, &discBrush) != XG_OK) {
        return false;
    }
    if (EmitFillPath(sink, disc, discBrush) != XG_OK) {
        return false;
    }

    /* ② 描边圆（开放弧 ⇒ 圆头端点；描边宽度进 AA 覆盖率）。 */
    XgPath* ring = nullptr;
    if (XgPath_Create(arena, &ring) != XG_OK) {
        return false;
    }
    if (CirclePath(ring, 168.0f, 58.0f, 36.0f, false) != XG_OK) {
        return false;
    }
    XgPen* ringPen = nullptr;
    if (MakePen(arena, 5.0f, XG_JOIN_ROUND, XG_CAP_ROUND, &ringPen) != XG_OK) {
        return false;
    }
    if (EmitStrokePath(sink, ring, ringPen, white) != XG_OK) {
        return false;
    }

    /* ③ 填充三角（斜边的 AA 边缘）。 */
    XgPath* tri = nullptr;
    if (XgPath_Create(arena, &tri) != XG_OK) {
        return false;
    }
    if (XgPath_MoveTo(tri, 244.0f, 24.0f) != XG_OK) {
        return false;
    }
    if (XgPath_LineTo(tri, 304.0f, 24.0f) != XG_OK) {
        return false;
    }
    if (XgPath_LineTo(tri, 274.0f, 96.0f) != XG_OK) {
        return false;
    }
    if (XgPath_Close(tri) != XG_OK) {
        return false;
    }
    XgBrush* triBrush = nullptr;
    XgColor triColor = Solid(250, 170, 60, 255);
    if (XgBrush_CreateSolid(arena, &triColor, &triBrush) != XG_OK) {
        return false;
    }
    if (EmitFillPath(sink, tri, triBrush) != XG_OK) {
        return false;
    }

    /* ④ 斜线（圆头端点；斜向 AA 是覆盖率计算最容易漂的地方）。 */
    XgPath* diag = nullptr;
    if (XgPath_Create(arena, &diag) != XG_OK) {
        return false;
    }
    if (XgPath_MoveTo(diag, 24.0f, 130.0f) != XG_OK) {
        return false;
    }
    if (XgPath_LineTo(diag, 124.0f, 224.0f) != XG_OK) {
        return false;
    }
    XgPen* diagPen = nullptr;
    if (MakePen(arena, 6.0f, XG_JOIN_ROUND, XG_CAP_ROUND, &diagPen) != XG_OK) {
        return false;
    }
    if (EmitStrokePath(sink, diag, diagPen, white) != XG_OK) {
        return false;
    }

    /* ⑤ 二次曲线描边（曲线的离散与覆盖率）。 */
    XgPath* curve = nullptr;
    if (XgPath_Create(arena, &curve) != XG_OK) {
        return false;
    }
    if (XgPath_MoveTo(curve, 140.0f, 224.0f) != XG_OK) {
        return false;
    }
    if (XgPath_QuadTo(curve, 170.0f, 120.0f, 200.0f, 224.0f) != XG_OK) {
        return false;
    }
    XgPen* curvePen = nullptr;
    if (MakePen(arena, 4.0f, XG_JOIN_ROUND, XG_CAP_ROUND, &curvePen) != XG_OK) {
        return false;
    }
    if (EmitStrokePath(sink, curve, curvePen, white) != XG_OK) {
        return false;
    }

    /* ⑥ 矩形描边（斜接接头 + 水平/垂直边的 AA）。 */
    XgPath* rect = nullptr;
    if (XgPath_Create(arena, &rect) != XG_OK) {
        return false;
    }
    if (XgPath_MoveTo(rect, 216.0f, 140.0f) != XG_OK) {
        return false;
    }
    if (XgPath_LineTo(rect, 300.0f, 140.0f) != XG_OK) {
        return false;
    }
    if (XgPath_LineTo(rect, 300.0f, 220.0f) != XG_OK) {
        return false;
    }
    if (XgPath_LineTo(rect, 216.0f, 220.0f) != XG_OK) {
        return false;
    }
    if (XgPath_Close(rect) != XG_OK) {
        return false;
    }
    XgPen* rectPen = nullptr;
    if (MakePen(arena, 4.0f, XG_JOIN_MITER, XG_CAP_BUTT, &rectPen) != XG_OK) {
        return false;
    }
    if (EmitStrokePath(sink, rect, rectPen, white) != XG_OK) {
        return false;
    }
    return true;
}

/** 场景 compose：离屏表面 → 图像 → 主画布的重新合成。 */
bool BuildComposeScene(XgArena* arena, XgPaintSink* sink) {
    XgBrush* bg = nullptr;
    XgColor bgColor = Solid(40, 44, 52, 255);
    if (XgBrush_CreateSolid(arena, &bgColor, &bg) != XG_OK) {
        return false;
    }
    XgPaintCmd cmd{};
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = XgRectI_Make(0, 0, kSnapW, kSnapH);
    cmd.payload.fillRect.brush = bg;
    if (XgPaintSink_Emit(sink, &cmd) != XG_OK) {
        return false;
    }

    /* ── 离屏子表面（**故意不铺满** ⇒ 留出透明区 ⇒ 合成时能看到 alpha） ── */
    Offscreen sub{};
    const XgStatus subSt = MakeOffscreen(160, 120, &sub);
    Step("XgSurface_Create(子表面 160x120)", subSt);
    if (subSt != XG_OK) {
        return false;
    }
    XgPaintSink* subSink = nullptr;
    if (XgPaintSink_Create(arena, &subSink) != XG_OK) {
        DestroyOffscreen(&sub);
        return false;
    }
    XgBrush* panel = nullptr;
    XgColor panelColor = Solid(220, 90, 120, 255);
    if (XgBrush_CreateSolid(arena, &panelColor, &panel) != XG_OK) {
        DestroyOffscreen(&sub);
        return false;
    }
    XgPaintCmd panelCmd{};
    panelCmd.type = XG_PAINT_CMD_FILL_RECT;
    panelCmd.payload.fillRect.rect = XgRectI_Make(10, 10, 140, 80);
    panelCmd.payload.fillRect.brush = panel;
    if (XgPaintSink_Emit(subSink, &panelCmd) != XG_OK) {
        DestroyOffscreen(&sub);
        return false;
    }
    XgPath* dot = nullptr;
    if (XgPath_Create(arena, &dot) != XG_OK) {
        DestroyOffscreen(&sub);
        return false;
    }
    if (CirclePath(dot, 46.0f, 50.0f, 24.0f, true) != XG_OK) {
        DestroyOffscreen(&sub);
        return false;
    }
    XgBrush* dotBrush = nullptr;
    XgColor dotColor = Solid(250, 220, 90, 255);
    if (XgBrush_CreateSolid(arena, &dotColor, &dotBrush) != XG_OK) {
        DestroyOffscreen(&sub);
        return false;
    }
    if (EmitFillPath(subSink, dot, dotBrush) != XG_OK) {
        DestroyOffscreen(&sub);
        return false;
    }
    const XgStatus subRaster = RasterizeTo(subSink, &sub);
    Step("XgCpuRaster_Rasterize(子表面)", subRaster);
    if (subRaster != XG_OK) {
        DestroyOffscreen(&sub);
        return false;
    }

    /* ── 子表面像素 → PNG 字节 → **引擎内建解码器** → 图像句柄 ── */
    const size_t subPixels = 160u * 120u;
    std::vector<uint8_t> rgba(subPixels * 4u);
    for (int32_t y = 0; y < sub.height; ++y) {
        std::memcpy(&rgba[static_cast<size_t>(y) * 160u * 4u],
                    sub.pixels + static_cast<size_t>(y) * static_cast<size_t>(sub.stride),
                    160u * 4u);
    }
    UnpremultiplyInPlace(rgba.data(), subPixels);
    std::vector<uint8_t> png;
    if (!xgsupport::PngEncode(160, 120, rgba.data(), png)) {
        std::printf("  [FAIL] 子表面 PngEncode\n");
        DestroyOffscreen(&sub);
        return false;
    }
    XgImageData* data = nullptr;
    const XgStatus decSt = XgImage_Decode(png.data(), png.size(), nullptr, arena, &data);
    Step("XgImage_Decode(子表面 PNG)", decSt);
    if (decSt != XG_OK) {
        DestroyOffscreen(&sub);
        return false;
    }
    XgImage handle = XG_HANDLE_NULL;
    const XgStatus createSt = XgImage_Create(data, &handle);
    Step("XgImage_Create(子表面)", createSt);
    if (createSt != XG_OK) {
        DestroyOffscreen(&sub);
        return false;
    }
    gImageHandles.push_back(handle);
    uint32_t version = 0u;
    const XgImageData* back = nullptr;
    const XgStatus askSt = XgImage_AskData(handle, &back, &version);
    Step("XgImage_AskData(子表面)", askSt);
    DestroyOffscreen(&sub);
    if (askSt != XG_OK) {
        return false;
    }

    /* ── 合成到主画布：1:1 / 缩小 / 整体调制（三种合成姿势） ── */
    XgBrush* tint = nullptr;
    XgColor tintColor = Solid(255, 200, 120, 255);
    if (XgBrush_CreateSolid(arena, &tintColor, &tint) != XG_OK) {
        return false;
    }
    if (EmitDrawImage(sink, handle, version, 20, 20, 160, 120, 160, 120, nullptr) != XG_OK) {
        return false;
    }
    if (EmitDrawImage(sink, handle, version, 200, 20, 80, 60, 160, 120, nullptr) != XG_OK) {
        return false;
    }
    if (EmitDrawImage(sink, handle, version, 140, 100, 160, 120, 160, 120, tint) != XG_OK) {
        return false;
    }
    return true;
}

/** 场景录制体：在 sink 里录下这个场景的全部命令。 */
using SceneBuilder = bool (*)(XgArena* arena, XgPaintSink* sink);

/** 场景执行骨架：后端 → 表面 → 录制 → 光栅 → 导出 PNG → 收尾。 */
int RunSnapshotScene(const char* sceneName, const std::string& outPath, SceneBuilder build) {
    std::printf("XGUI drawbench —— 场景: %s\n", sceneName);
    std::printf("目标: %s\n\n", outPath.c_str());

    XgPlatformOptions opts{};
    opts.structSize = static_cast<int32_t>(sizeof(XgPlatformOptions));
    opts.platformName = "offscreen";
    opts.appName = "XGUI drawbench";
    opts.user = nullptr;
    Step("XgPlatform_Initialize(offscreen)", XgPlatform_Initialize(&opts));

    Offscreen off{};
    Step("XgSurface_Create(离屏 320x240 RGBA)", MakeOffscreen(kSnapW, kSnapH, &off));
    if (off.pixels == nullptr) {
        std::printf("\n无法取得像素缓冲，后续步骤跳过。\n");
        return 1;
    }

    XgArena* arena = nullptr;
    Step("XgArena_Create", XgArena_Create(0, &arena));

    XgPaintSink* sink = nullptr;
    Step("XgPaintSink_Create", XgPaintSink_Create(arena, &sink));

    if (!build(arena, sink)) {
        std::printf("  [FAIL] 场景录制失败\n");
        ++gFail;
    }

    XgPaintCmdStream stream{};
    const XgStatus freezeSt = XgPaintSink_Freeze(sink, &stream);
    Step("XgPaintSink_Freeze", freezeSt);
    uint32_t cmdCount = 0u;
    (void)XgPaintCmdStream_AskCount(&stream, &cmdCount);
    XgPixmap target{};
    target.pixels = off.pixels;
    target.width  = off.width;
    target.height = off.height;
    target.stride = static_cast<int32_t>(off.stride);
    target.format = XG_TEXFMT_RGBA8;
    XgRasterStats stats{};
    Step("XgCpuRaster_Rasterize", XgCpuRaster_Rasterize(&stream, &target, &stats));
    std::printf("  命令数: %u\n", cmdCount);
    std::printf("  统计: pixels=%lld spans=%lld blended=%lld\n",
                static_cast<long long>(stats.pixelCount),
                static_cast<long long>(stats.spanCount),
                static_cast<long long>(stats.blendedPixels));

    Step("XgSurface_Present", XgSurface_Present(off.surface, XG_SURFACE_PRESENT_DISCARD));

    if (!ExportPng(off, outPath)) {
        ++gFail;
    }

    /* 图像句柄必须在**光栅之后**销毁（句柄引用的像素由 arena 承载）。 */
    for (size_t i = 0; i < gImageHandles.size(); ++i) {
        (void)XgImage_Destroy(gImageHandles[i]);
    }
    gImageHandles.clear();

    XgArena_Destroy(arena);
    DestroyOffscreen(&off);
    (void)XgPlatform_Shutdown();

    std::printf("\n失败步骤: %d\n", gFail);
    return gFail == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    const std::string outPath = (argc > 1) ? argv[1] : "build/drawbench/scene.png";
    /* ★ 场景分派（第 2 个参数）：默认 = drawbench（既有场景，行为**逐字不变**）。
     *   新场景各自独立 ⇒ 一条路径坏了只红一个场景，不会连坐既有基线。 */
    const std::string scene = (argc > 2) ? argv[2] : "drawbench";
    if (scene == "image") {
        return RunSnapshotScene("image", outPath, BuildImageScene);
    }
    if (scene == "blend") {
        return RunSnapshotScene("blend", outPath, BuildBlendScene);
    }
    if (scene == "geometry") {
        return RunSnapshotScene("geometry", outPath, BuildGeometryScene);
    }
    if (scene == "compose") {
        return RunSnapshotScene("compose", outPath, BuildComposeScene);
    }
    if (scene != "drawbench") {
        std::printf("未知场景: %s（可用: drawbench / image / blend / geometry / compose）\n",
                    scene.c_str());
        return 2;
    }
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
    Step("RoundedRectPath(卡片)", RoundedRectPath(card, 40.0f, 40.0f, 300.0f, 200.0f, 24.0f));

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
