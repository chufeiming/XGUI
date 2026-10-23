/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Color.cpp
 *  模块:   draw（L2 绘制与几何） / color（颜色表示、颜色空间与预乘转换）
 *  职责:   预乘 alpha 颜色的构造、互转、插值与 sRGB 线性化查表
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **线性化用常量表而非运行时 pow**：sRGB 的 EOTF/OETF 含 2.4 次幂，调用
 *      不同的 libm 会在最后一位上分叉（不同平台的 pow 不保证正确舍入），而黄金
 *      快照要求跨平台逐位一致。故两张 256 项表在构建期用 60 位十进制精度
 *      算出并固化在源码里，运行期只做查表——既无浮点分支，也天然确定。
 *      代价必须登记：8 bit 线性空间的暗部量化很粗。sRGB→线性→sRGB 的往返
 *      在 sRGB 值 0..7（最暗）处最大误差为 6/255，其余区间 <= 1/255。这是
 *      公共头把查表长度冻结为 `XG_COLOR_LUT_SIZE`（256）的直接后果，不是实现
 *      缺陷；要消掉它必须提高 LUT 长度或改用半精度以上的中���表示（需改头）。
 *
 *      **预乘不变量在每个出口强制**：预乘通道一旦大于 alpha，混合结果就会出现
 *      "发灰/黑边"（05 篇 §6.4 INV-1）。故所有构造路径都把通道钳到 alpha，
 *      而不是依赖调用方自律。
 *
 *      **插值必须先反预乘**：预乘值直接线性插值在 alpha 变化时会产生暗边
 *      （半透明黑叠到白上会得到灰而不是预期的中间色），这是渐变最常见的缺陷。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、draw/color
 *  导出:   XgColor_*
 *  不变量: 输出颜色的每个通道 <= alpha；ToStraight/FromPremul 往返误差 <= 1/255
 *  线程:   immutable（纯值类型 + 只读常量表）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L2 绘制与几何真实实现）
 *      2026-10-23  rev2  「说明」段数收敛：4→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *============================================================================*/
#include "XGUI/Draw/Color.h"

#include "Draw/Internal/Geometry.h"

namespace {

/// sRGB 线性化查表见私有头（`xgdraw::kSrgbToLinear` / `xgdraw::kLinearToSrgb`）：
/// 两张表是**构建期**以 60 位十进制精度算出的常量，固化在源码里以保证跨平台
/// 逐位一致——运行期的 pow 在不同 libm 上会分叉（黄金快照依赖一致性）。

/// 预乘：p = (c·a + 127) / 255（四舍五入到最近）。
uint8_t premulChannel(uint8_t c, uint8_t a) {
    return xgdraw::premulByte(c, a);
}

/// 反预乘：s = (c·255 + a/2) / a；a == 0 时三通道取 0（公共头约定）。
uint8_t unpremulChannel(uint8_t c, uint8_t a) {
    return xgdraw::unpremulByte(c, a);
}

/// 三个通道统一做"反预乘 → 查表 → 预乘"的通道变换。
void mapChannels(const XgColor& in, const uint8_t* table, XgColor* out) {
    const uint8_t straight[3] = {
        unpremulChannel(in.r, in.a),
        unpremulChannel(in.g, in.a),
        unpremulChannel(in.b, in.a),
    };
    const uint8_t mapped[3] = {
        table[straight[0]],
        table[straight[1]],
        table[straight[2]],
    };
    out->r = premulChannel(mapped[0], in.a);
    out->g = premulChannel(mapped[1], in.a);
    out->b = premulChannel(mapped[2], in.a);
    out->a = in.a;
}

}  // namespace

extern "C" {

XgColor XgColor_FromRgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    XgColor c;
    c.r = premulChannel(r, a);
    c.g = premulChannel(g, a);
    c.b = premulChannel(b, a);
    c.a = a;
    c.space = XG_COLORSPACE_SRGB;
    return c;
}

XgColor XgColor_FromPremul(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    XgColor c;
    /* 钳到 alpha：预乘不变量不允许通道大于 alpha（公共头要求调用方遵守，实现兜底） */
    c.r = (r > a) ? a : r;
    c.g = (g > a) ? a : g;
    c.b = (b > a) ? a : b;
    c.a = a;
    c.space = XG_COLORSPACE_SRGB;
    return c;
}

XgStatus XgColor_ToStraight(const XgColor* c, XgColor* out) {
    if (c == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->r = unpremulChannel(c->r, c->a);
    out->g = unpremulChannel(c->g, c->a);
    out->b = unpremulChannel(c->b, c->a);
    out->a = c->a;
    out->space = c->space;
    return XG_OK;
}

XgStatus XgColor_Premultiply(const XgColor* c, XgColor* out) {
    if (c == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->r = premulChannel(c->r, c->a);
    out->g = premulChannel(c->g, c->a);
    out->b = premulChannel(c->b, c->a);
    out->a = c->a;
    out->space = c->space;
    return XG_OK;
}

XgStatus XgColor_Unpremultiply(const XgColor* c, XgColor* out) {
    if (c == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->r = unpremulChannel(c->r, c->a);
    out->g = unpremulChannel(c->g, c->a);
    out->b = unpremulChannel(c->b, c->a);
    out->a = c->a;
    out->space = c->space;
    return XG_OK;
}

XgStatus XgColor_Lerp(const XgColor* c0, const XgColor* c1, float t,
                      XgColorSpace space, XgColor* out) {
    if (c0 == nullptr || c1 == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* NaN 落到 0：t 的区间钳位必须对 NaN 也给出确定结果 */
    float f = t;
    if (!(f > 0.0f)) {
        f = 0.0f;
    } else if (f > 1.0f) {
        f = 1.0f;
    }

    XgColor s0;
    XgColor s1;
    if (XgColor_ToStraight(c0, &s0) != XG_OK) {
        return XG_BAD_PARAM;
    }
    if (XgColor_ToStraight(c1, &s1) != XG_OK) {
        return XG_BAD_PARAM;
    }

    const float c0v[3] = {static_cast<float>(s0.r), static_cast<float>(s0.g),
                          static_cast<float>(s0.b)};
    const float c1v[3] = {static_cast<float>(s1.r), static_cast<float>(s1.g),
                          static_cast<float>(s1.b)};
    float res[3];
    for (int i = 0; i < 3; ++i) {
        float a = c0v[i];
        float b = c1v[i];
        if (space == XG_COLORSPACE_LINEAR_SRGB) {
            /* 在线性空间插值：结果字节本身就是线性值，与 ToLinear 的存储约定一致 */
            a = static_cast<float>(xgdraw::kSrgbToLinear[static_cast<uint8_t>(a)]);
            b = static_cast<float>(xgdraw::kSrgbToLinear[static_cast<uint8_t>(b)]);
        }
        const float mixed = a + (b - a) * f;
        if (space == XG_COLORSPACE_LINEAR_SRGB) {
            res[i] = floorf(mixed + 0.5f);
        } else {
            res[i] = mixed;
        }
    }

    const float a0 = static_cast<float>(s0.a) / 255.0f;
    const float a1 = static_cast<float>(s1.a) / 255.0f;
    const float alpha = a0 + (a1 - a0) * f;
    int32_t alphaByte = static_cast<int32_t>(floorf(alpha * 255.0f + 0.5f));
    if (alphaByte < 0) {
        alphaByte = 0;
    } else if (alphaByte > 255) {
        alphaByte = 255;
    }
    const uint8_t a8 = static_cast<uint8_t>(alphaByte);

    const uint8_t rgb[3] = {
        static_cast<uint8_t>(floorf(res[0] + 0.5f)),
        static_cast<uint8_t>(floorf(res[1] + 0.5f)),
        static_cast<uint8_t>(floorf(res[2] + 0.5f)),
    };
    out->r = premulChannel(rgb[0], a8);
    out->g = premulChannel(rgb[1], a8);
    out->b = premulChannel(rgb[2], a8);
    out->a = a8;
    out->space = space;
    return XG_OK;
}

XgStatus XgColor_ToLinear(const XgColor* c, XgColor* out) {
    if (c == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    mapChannels(*c, xgdraw::kSrgbToLinear, out);
    out->space = XG_COLORSPACE_LINEAR_SRGB;
    return XG_OK;
}

XgStatus XgColor_FromLinear(const XgColor* c, XgColor* out) {
    if (c == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    mapChannels(*c, xgdraw::kLinearToSrgb, out);
    out->space = XG_COLORSPACE_SRGB;
    return XG_OK;
}

XgStatus XgColor_AskSpace(const XgColor* c, XgColorSpace* space) {
    if (c == nullptr || space == nullptr) {
        return XG_BAD_PARAM;
    }
    *space = c->space;
    return XG_OK;
}

XgStatus XgColor_SetSpace(XgColor* c, XgColorSpace space) {
    if (c == nullptr) {
        return XG_BAD_PARAM;
    }
    c->space = space;
    return XG_OK;
}

bool XgColor_Equal(const XgColor* a, const XgColor* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    /* 公共头语义：比较四个通道；颜色空间只是来源标注，不参与相等判定 */
    return a->r == b->r && a->g == b->g && a->b == b->b && a->a == b->a;
}

}  // extern "C"
