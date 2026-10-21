/*==============================================================================
 *  XGUI — 控件画廊验收器（gallery）
 *------------------------------------------------------------------------------
 *  文件:   Render.cpp
 *  模块:   tools/devtools（引擎配套工具） / gallery（离屏渲染与合成）
 *  职责:   单格离屏渲染（控件 → 绘制命令 → CPU 光栅）与画布合成
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **一格一画布**：每个格子单独渲染到自己的像素块，再合成到总画布。
 *
 *      **为什么不是"一棵控件树画一张大图"**：13 个控件的默认绘制**全部按控件
 *      局部坐标作画**（局部原点 = 控件左上角，命令里不含父级偏移）⇒ 同一张
 *      画布上的多个控件会重叠在同一点。引擎侧"按控件原点平移"的渲染桥**尚未
 *      落地**（公共面没有 widget→paint 的入口）⇒ 本台用"一格一块"的方式绕开
 *      缺口：每格只有一棵控件树，控件原点即像素原点。
 *      ⇒ 副作用（**如实记账**）：本台不验证"控件在树中的相对位置"，只验证
 *      "控件在给定尺寸下的默认外观与状态响应"。
 *
 *      **光栅目标是预乘 alpha**（CPURaster.h 的契约）⇒ 格子底色是不透明的，
 *      合成用**预乘 source-over**；总画布全程不透明 ⇒ 写 PNG 前无需反预乘。
 *
 *      **空白判定用实测像素**：非背景像素数 = 与格子底色差异超过容差的像素数。
 *      底色是**已知常量**，不是"看起来是背景"的猜测 ⇒ 判定可复现、可进黄金快照。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI/Core/Mem.h、XGUI/Draw/Rect.h、XGUI/Render/CPURaster.h、
 *          XGUI/Render/PaintSink.h、Widget/Internal/WidgetCore.h（层内核对接口：
 *          布置与绘制树的唯一入口；与 tests/Unit/Widget 的白盒用法同源）
 *  导出:   gallery::RenderCell、gallery::Canvas::*
 *  不变量: 格子像素块尺寸恒为 cellW*cellH*4；控件在光栅之后才销毁
 *  线程:   ctx-confined（单线程工具）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版
 *============================================================================*/
#include "Gallery.h"

#include "Widget/Internal/DefaultPaint.h"
#include "Widget/Internal/StyleEngine.h"
#include "Widget/Internal/WidgetCore.h"

#include <cstdio>
#include <cstring>

#include "XGUI/Core/Mem.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Image.h"
#include "XGUI/Widget/Interaction.h"

namespace gallery {
namespace {

/// 格子底色（**已知常量** ⇒ 空白判定可复现）。
constexpr uint8_t kCellBgR = 24;
constexpr uint8_t kCellBgG = 26;
constexpr uint8_t kCellBgB = 34;

/// 底色差异容差（0..255 每通道）。
constexpr int32_t kContentTolerance = 2;

/// 两数之差的绝对值（避免引入 <cmath> 的浮点提升告警）。
int32_t AbsDiff(uint8_t a, uint8_t b) {
    const int32_t d = static_cast<int32_t>(a) - static_cast<int32_t>(b);
    return (d < 0) ? -d : d;
}

/// 统计与格子底色不同的像素数（= 内容像素数）。
int64_t CountContent(const std::vector<uint8_t>& px, int32_t width, int32_t height) {
    int64_t count = 0;
    for (int32_t y = 0; y < height; ++y) {
        for (int32_t x = 0; x < width; ++x) {
            const size_t idx =
                (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
            if (AbsDiff(px[idx + 0], kCellBgR) > kContentTolerance ||
                AbsDiff(px[idx + 1], kCellBgG) > kContentTolerance ||
                AbsDiff(px[idx + 2], kCellBgB) > kContentTolerance) {
                ++count;
            }
        }
    }
    return count;
}

}  // namespace

/* ── 画布 ──────────────────────────────────────────────────────────────────── */

void Canvas::Init(int32_t w, int32_t h, uint8_t r, uint8_t g, uint8_t b) {
    width = w;
    height = h;
    rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0u);
    for (size_t i = 0; i < rgba.size(); i += 4u) {
        rgba[i + 0] = r;
        rgba[i + 1] = g;
        rgba[i + 2] = b;
        rgba[i + 3] = 255u;
    }
}

void Canvas::SetPixel(int32_t x, int32_t y, uint8_t r, uint8_t g, uint8_t b) {
    if (x < 0 || y < 0 || x >= width || y >= height) {
        return;
    }
    const size_t idx =
        (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
    rgba[idx + 0] = r;
    rgba[idx + 1] = g;
    rgba[idx + 2] = b;
    rgba[idx + 3] = 255u;
}

void Canvas::FillRect(int32_t x, int32_t y, int32_t w, int32_t h, uint8_t r, uint8_t g, uint8_t b) {
    for (int32_t py = y; py < y + h; ++py) {
        for (int32_t px = x; px < x + w; ++px) {
            SetPixel(px, py, r, g, b);
        }
    }
}

void Canvas::StrokeRect(int32_t x, int32_t y, int32_t w, int32_t h,
                        uint8_t r, uint8_t g, uint8_t b) {
    if (w <= 0 || h <= 0) {
        return;
    }
    for (int32_t px = x; px < x + w; ++px) {
        SetPixel(px, y, r, g, b);
        SetPixel(px, y + h - 1, r, g, b);
    }
    for (int32_t py = y; py < y + h; ++py) {
        SetPixel(x, py, r, g, b);
        SetPixel(x + w - 1, py, r, g, b);
    }
}

void Canvas::Composite(int32_t x, int32_t y, int32_t w, int32_t h, const uint8_t* src) {
    if (src == nullptr) {
        return;
    }
    for (int32_t sy = 0; sy < h; ++sy) {
        const int32_t dy = y + sy;
        if (dy < 0 || dy >= height) {
            continue;
        }
        for (int32_t sx = 0; sx < w; ++sx) {
            const int32_t dx = x + sx;
            if (dx < 0 || dx >= width) {
                continue;
            }
            const size_t si =
                (static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(sx)) * 4u;
            const size_t di =
                (static_cast<size_t>(dy) * static_cast<size_t>(width) + static_cast<size_t>(dx)) * 4u;
            const uint32_t sa = src[si + 3];
            if (sa == 0u) {
                continue;
            }
            if (sa == 255u) {
                rgba[di + 0] = src[si + 0];
                rgba[di + 1] = src[si + 1];
                rgba[di + 2] = src[si + 2];
                rgba[di + 3] = 255u;
                continue;
            }
            /* 预乘 source-over：dst = src + dst * (1 - src.a) */
            const uint32_t inv = 255u - sa;
            for (int32_t c = 0; c < 3; ++c) {
                const uint32_t s = src[si + static_cast<size_t>(c)];
                const uint32_t d = rgba[di + static_cast<size_t>(c)];
                rgba[di + static_cast<size_t>(c)] =
                    static_cast<uint8_t>(s + ((d * inv + 127u) / 255u));
            }
            rgba[di + 3] = 255u;
        }
    }
}

/* ── 单格渲染 ──────────────────────────────────────────────────────────────── */

XgStatus RenderCell(const ControlSpec& spec, State state, int32_t cellW, int32_t cellH,
                    std::vector<uint8_t>& out, CellResult& result) {
    result.kind = spec.kind;
    result.state = state;

    /* 格子底色（已知常量 ⇒ 空白判定可复现）。 */
    out.assign(static_cast<size_t>(cellW) * static_cast<size_t>(cellH) * 4u, 0u);
    for (size_t i = 0; i < out.size(); i += 4u) {
        out[i + 0] = kCellBgR;
        out[i + 1] = kCellBgG;
        out[i + 2] = kCellBgB;
        out[i + 3] = 255u;
    }

    XgArena* arena = nullptr;
    XgStatus st = XgArena_Create(0, &arena);
    if (st != XG_OK) {
        result.paintStatus = st;
        return st;
    }

    XgWidget w = XG_HANDLE_NULL;
    st = XgWidget_Create(spec.kind, XG_HANDLE_NULL, &w);
    if (st != XG_OK) {
        result.buildStatus = st;
        XgArena_Destroy(arena);
        return st;
    }

    /* 1b. 登记到样式引擎（**宿主职责**）。
     *
     * ⚠ 控件层只在**挂载**（有父）时自动登记样式快照；本台的格子控件是**游离
     *   控件**（无父）⇒ 没人替它登记 ⇒ `XgStyleSheet_Compile` 会以
     *   XG_BAD_PARAM 拒收 ⇒ 宿主样式（面板的背景/边框）永远不生效。
     *   ⇒ 这里显式登记一次（控件释放时控件层会自动解绑，见 Widget.cpp）。
     * ⚠ 交互状态位不在此填：状态在**装配之后**才驱动，而样式引擎的"状态变化
     *   通知"这一路尚未接线（台账 A-048）⇒ 宿主样式不含伪类规则时无影响。 */
    xgui_style::StyleWidgetInfo styleInfo;
    memset(&styleInfo, 0, sizeof(styleInfo));
    styleInfo.kind = static_cast<int32_t>(spec.kind);
    styleInfo.parent = XG_HANDLE_NULL;
    (void)xgui_style::XgI_StyleBindWidget(w, &styleInfo);

    /* 1. 装配内容（公开 API）。 */
    CellAux aux;
    if (spec.build != nullptr) {
        result.buildStatus = spec.build(w, &aux);
    }
    /* 2. 驱动状态（公开 API + 引擎状态机）。 */
    if (result.buildStatus == XG_OK) {
        if (spec.applyState != nullptr) {
            result.stateStatus = spec.applyState(w, state, &aux);
        } else {
            result.stateStatus = ApplyState(w, state);
        }
    }
    /* 3. 回读状态位（实测，不是声称）。 */
    (void)XgInteraction_AskState(w, &result.stateBits);

    /* 4. 布置：控件局部原点 = 像素原点。 */
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, static_cast<float>(cellW),
                                       static_cast<float>(cellH));
    st = XgWidgetCore_Arrange(w, &rect);
    if (st != XG_OK) {
        result.paintStatus = st;
        (void)XgWidget_RequestDestroy(w);
        (void)XgWidget_PumpDeferredDeletes();
        XgArena_Destroy(arena);
        return st;
    }

    /* 5. 绘制：控件树 → 绘制命令流。 */
    XgPaintSink* sink = nullptr;
    st = XgPaintSink_Create(arena, &sink);
    if (st != XG_OK) {
        result.paintStatus = st;
        (void)XgWidget_RequestDestroy(w);
        (void)XgWidget_PumpDeferredDeletes();
        XgArena_Destroy(arena);
        return st;
    }
    XgPaintCtx ctx{};
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &rect;
    ctx.style = nullptr;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;
    result.paintStatus = XgWidgetCore_PaintTree(w, &ctx);

    /* 6. 冻结 → 光栅（借用控件的画刷 ⇒ 必须在销毁控件之前完成）。 */
    if (result.paintStatus == XG_OK) {
        XgPaintCmdStream stream{};
        st = XgPaintSink_Freeze(sink, &stream);
        if (st != XG_OK) {
            result.paintStatus = st;
        } else {
            result.commandCount = static_cast<int64_t>(stream.count);
            for (uint32_t i = 0; i < stream.count; ++i) {
                if (stream.cmds[i].type == XG_PAINT_CMD_DRAW_GLYPHS) {
                    ++result.glyphCommands;
                }
            }
            XgPixmap target{};
            target.pixels = out.data();
            target.width = cellW;
            target.height = cellH;
            target.stride = cellW * 4;
            target.format = XG_TEXFMT_RGBA8;
            XgRasterStats stats{};
            st = XgCpuRaster_Rasterize(&stream, &target, &stats);
            if (st != XG_OK) {
                result.paintStatus = st;
            }
        }
    }

    /* 7. 内容像素统计与空白归因。 */
    result.contentPixels = CountContent(out, cellW, cellH);
    result.blankReason = spec.blankReason;
    if (result.contentPixels == 0) {
        if (spec.blankReason != nullptr) {
            /* 显式豁免（"有意为空"）：理由随目录项进清单与豁免表 ⇒ 不默默放过。 */
            result.gap = Gap::IntentionalBlank;
        } else {
            result.gap = HasDefaultPainter(spec.kind) ? Gap::Blank : Gap::NoPainter;
        }
    }

    /* 8. 收尾：控件必须在光栅之后销毁。 */
    (void)XgWidget_RequestDestroy(w);
    (void)XgWidget_PumpDeferredDeletes();
    /* 9. 回收装配期资源（图像句柄 / 数据源）：在控件销毁之后。 */
    if (spec.teardown != nullptr) {
        const XgStatus td = spec.teardown(w, &aux);
        if (td != XG_OK && result.paintStatus == XG_OK) {
            result.paintStatus = td;  /* 回收失败也要如实上报（判据 B） */
        }
    }
    XgArena_Destroy(arena);
    return result.paintStatus;
}

}  // namespace gallery
