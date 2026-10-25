/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Geometry.h
 *  模块:   draw（L2 绘制与几何） / internal（私有几何内核）
 *  职责:   L2 内部的定点换算、矩阵复合、曲线求值、混合核与图像布局
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **私有头只放"跨文件共享"的东西**：Color/Rect/Transform/Path/Brush/Pen/
 *      Blend/AA/Image 八个实现文件之间必须共用的定义（定点换算、矩阵复合、曲线
 *      求值、混合核、图像布局）集中在此。分散在各文件里各写一份是 05 篇 §7.2
 *      权重表问题的根因——同一个常量在两处漂移，症状是"某个后端的 AA 偏粗"，
 *      极难定位。
 *      XgImageData 的布局放在这里而不是 Image.cpp：解码器 ABI 要求插件把像素
 *      写进 `XgImageData*`，而 XgImageData 是不透明类型——插件拿不到布局就
 *      无法完成解码。故布局在此对层内与白盒测试公布；该缺口已登记为契约问题
 *      （见交付报告），待主智能体裁定是否把布局提到公共头或改签名。
 *
 *      **定点换算一律"四舍五入到最近"**：黄金快照依赖逐位一致，故换算规则必须
 *      唯一且与平台无关——floorf 在 IEEE 754 下是精确操作，不引入平台差异。
 *
 *      **混合核放在 L2 而不是 L4**：混合模式的数学定义（Porter-Duff 系数表、
 *      可分离/不可分离函数）是 L2 的领域知识（05 篇 §6）；L4 只负责把它交给
 *      后端。放在这里既让 CPU 光栅能直接复用，也让"混合结果可断言"成为可能。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/rect、draw/transform、draw/color、draw/blend
 *  导出:   无（私有）
 *  不变量: 定点换算单调且确定；混合核输出满足 C <= A（预乘不变量 INV-1）
 *  线程:   immutable（纯函数与常量）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L2 绘制与几何真实实现）
 *      2026-10-23  rev2  「说明」段数收敛：4→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *      2026-10-25  rev3  收进曲线展平原语（curveSubdivisions/flattenQuad/flattenCubic）——
 *                      命中测试与布尔运算共用同一份近似（两份近似必然漂移）
 *============================================================================*/
#ifndef XGUI_DRAW_INTERNAL_GEOMETRY_H
#define XGUI_DRAW_INTERNAL_GEOMETRY_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Blend.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Draw/Path.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Draw/Transform.h"

/// 图像布局（全局作用域：补全公共头前向声明的 `struct XgImageData`）。
///
/// 解码器 ABI 要求插件把像素写进 `XgImageData*`，而该类型在公共头里是**不透明
/// 类型**——插件拿不到布局就无法完成解码。故布局在此对层内与白盒测试公布；该
/// 缺口已登记为契约问题（见交付报告），待主智能体裁定是否把布局提到公共头、
/// 或改写解码回调签名。
struct XgImageData {
    XgArena*         arena;        ///< 承载像素的分配器（arena-scoped 所有权）
    uint8_t*         pixels;       ///< 像素数据（arena-scoped；预乘 alpha）
    int32_t          stride;       ///< 行跨度（字节）
    uint32_t         width;        ///< 宽（像素）
    uint32_t         height;       ///< 高（像素）
    XgTextureFormat  format;       ///< 像素格式
    XgColorSpace     space;        ///< 颜色空间标注
    XgImageFormat    sourceFormat; ///< 源文件格式
    bool             hasAlpha;     ///< 是否含 alpha 通道
};

namespace xgdraw {

/* ── 定点（SDF16.16） ───────────────────────────────────────────────────────
 * 路径控制点用定点存储，保证跨平台逐位一致（05 篇 §2.2）。变换仍用 float：
 * 变换要连续合成，定点的累加误差会迅速劣化。
 * ---------------------------------------------------------------------- */
constexpr int32_t kFixShift = 16;
constexpr int32_t kFixOne   = 65536;

/// 浮点 → 定点（四舍五入到最近；用 floorf 保证与平台无关）。
inline int32_t toFixed(float v) {
    const float scaled = v * 65536.0f;
    if (!(scaled > -2147483000.0f && scaled < 2147483000.0f)) {
        return 0;  /* 非有限值：钳到 0，避免 UB（NaN 会绕过所有比较） */
    }
    return static_cast<int32_t>(floorf(scaled + 0.5f));
}

/// 定点 → 浮点。
inline float fromFixed(int32_t v) {
    return static_cast<float>(v) * (1.0f / 65536.0f);
}

/// 定点点（路径内部表示；不与公共头同名，避免将来公开 XgPathPt 时撞名）。
struct FixedPt {
    int32_t x;
    int32_t y;
};

/// 有限性判定（NaN/Inf 一律视为非法几何）。
inline bool isFiniteF(float v) {
    return v == v && v > -3.0e38f && v < 3.0e38f;
}

/* ── sRGB 线性化查表 ───────────────────────────────────────────────────────
 * 构建期以 60 位十进制精度算出并固化：sRGB 的 EOTF/OETF 含 2.4 次幂，不同
 * 平台的 pow 会在最后一位上分叉，而黄金快照要求跨平台逐位一致。固化为常量
 * 表后，运行期只做查表——无浮点分支、天然确定。
 * 代价（已登记）：8 bit 线性空间的暗部量化很粗，sRGB→线性→sRGB 的往返在
 * sRGB 值 0..7 处最大误差 6/255，其余区间 <= 1/255。
 * ---------------------------------------------------------------------- */

/** sRGB 编码值 → 线性值（0..255 量化）。 */
const uint8_t kSrgbToLinear[256] = {
      0,   0,   0,   0,   0,   0,   0,   1,   1,   1,   1,   1,   1,   1,   1,   1,
      1,   1,   2,   2,   2,   2,   2,   2,   2,   2,   3,   3,   3,   3,   3,   3,
      4,   4,   4,   4,   4,   5,   5,   5,   5,   6,   6,   6,   6,   7,   7,   7,
      8,   8,   8,   8,   9,   9,   9,  10,  10,  10,  11,  11,  12,  12,  12,  13,
     13,  13,  14,  14,  15,  15,  16,  16,  17,  17,  17,  18,  18,  19,  19,  20,
     20,  21,  22,  22,  23,  23,  24,  24,  25,  25,  26,  27,  27,  28,  29,  29,
     30,  30,  31,  32,  32,  33,  34,  35,  35,  36,  37,  37,  38,  39,  40,  41,
     41,  42,  43,  44,  45,  45,  46,  47,  48,  49,  50,  51,  51,  52,  53,  54,
     55,  56,  57,  58,  59,  60,  61,  62,  63,  64,  65,  66,  67,  68,  69,  70,
     71,  72,  73,  74,  76,  77,  78,  79,  80,  81,  82,  84,  85,  86,  87,  88,
     90,  91,  92,  93,  95,  96,  97,  99, 100, 101, 103, 104, 105, 107, 108, 109,
    111, 112, 114, 115, 116, 118, 119, 121, 122, 124, 125, 127, 128, 130, 131, 133,
    134, 136, 138, 139, 141, 142, 144, 146, 147, 149, 151, 152, 154, 156, 157, 159,
    161, 163, 164, 166, 168, 170, 171, 173, 175, 177, 179, 181, 183, 184, 186, 188,
    190, 192, 194, 196, 198, 200, 202, 204, 206, 208, 210, 212, 214, 216, 218, 220,
    222, 224, 226, 229, 231, 233, 235, 237, 239, 242, 244, 246, 248, 250, 253, 255,
};

/** 线性值 → sRGB 编码值（0..255 量化）。 */
const uint8_t kLinearToSrgb[256] = {
      0,  13,  22,  28,  34,  38,  42,  46,  50,  53,  56,  59,  61,  64,  66,  69,
     71,  73,  75,  77,  79,  81,  83,  85,  86,  88,  90,  92,  93,  95,  96,  98,
     99, 101, 102, 104, 105, 106, 108, 109, 110, 112, 113, 114, 115, 117, 118, 119,
    120, 121, 122, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133, 134, 135, 136,
    137, 138, 139, 140, 141, 142, 143, 144, 145, 146, 147, 148, 148, 149, 150, 151,
    152, 153, 154, 155, 155, 156, 157, 158, 159, 159, 160, 161, 162, 163, 163, 164,
    165, 166, 167, 167, 168, 169, 170, 170, 171, 172, 173, 173, 174, 175, 175, 176,
    177, 178, 178, 179, 180, 180, 181, 182, 182, 183, 184, 185, 185, 186, 187, 187,
    188, 189, 189, 190, 190, 191, 192, 192, 193, 194, 194, 195, 196, 196, 197, 197,
    198, 199, 199, 200, 200, 201, 202, 202, 203, 203, 204, 205, 205, 206, 206, 207,
    208, 208, 209, 209, 210, 210, 211, 212, 212, 213, 213, 214, 214, 215, 215, 216,
    216, 217, 218, 218, 219, 219, 220, 220, 221, 221, 222, 222, 223, 223, 224, 224,
    225, 226, 226, 227, 227, 228, 228, 229, 229, 230, 230, 231, 231, 232, 232, 233,
    233, 234, 234, 235, 235, 236, 236, 237, 237, 238, 238, 238, 239, 239, 240, 240,
    241, 241, 242, 242, 243, 243, 244, 244, 245, 245, 246, 246, 246, 247, 247, 248,
    248, 249, 249, 250, 250, 251, 251, 251, 252, 252, 253, 253, 254, 254, 255, 255,
};

/// 预乘：p = (c·a + 127) / 255（四舍五入到最近）。
inline uint8_t premulByte(uint8_t c, uint8_t a) {
    const int32_t v = (static_cast<int32_t>(c) * static_cast<int32_t>(a) + 127) / 255;
    return static_cast<uint8_t>(v > 255 ? 255 : v);
}

/// 反预乘：s = (c·255 + a/2) / a；a == 0 时取 0。
inline uint8_t unpremulByte(uint8_t c, uint8_t a) {
    if (a == 0) {
        return 0;
    }
    int32_t v = (static_cast<int32_t>(c) * 255 + static_cast<int32_t>(a) / 2) /
                static_cast<int32_t>(a);
    if (v > 255) {
        v = 255;
    } else if (v < 0) {
        v = 0;
    }
    return static_cast<uint8_t>(v);
}

/* ── 矩阵 ───────────────────────────────────────────────────────────────── */

/// 矩阵复合：out = a ∘ b（先施加 b 再施加 a），与 SVG/Qt 的书写顺序一致。
inline void mulMatrix(const XgMatrix3& a, const XgMatrix3& b, XgMatrix3* out) {
    out->m00 = a.m00 * b.m00 + a.m01 * b.m10;
    out->m01 = a.m00 * b.m01 + a.m01 * b.m11;
    out->m02 = a.m00 * b.m02 + a.m01 * b.m12 + a.m02;
    out->m10 = a.m10 * b.m00 + a.m11 * b.m10;
    out->m11 = a.m10 * b.m01 + a.m11 * b.m11;
    out->m12 = a.m10 * b.m02 + a.m11 * b.m12 + a.m12;
}

/// 变换点（含平移）。
inline void mapPoint(const XgMatrix3& m, float x, float y, float* ox, float* oy) {
    *ox = m.m00 * x + m.m01 * y + m.m02;
    *oy = m.m10 * x + m.m11 * y + m.m12;
}

/// 行列式（2×2 线性部分）。
inline float mulMatrixDet(const XgMatrix3& m) {
    return m.m00 * m.m11 - m.m01 * m.m10;
}

/* ── 曲线求值 ───────────────────────────────────────────────────────────── */

/// 二次贝塞尔求值（B(t) = (1-t)²P0 + 2(1-t)t P1 + t²P2）。
inline void evalQuad(const float p0[2], const float p1[2], const float p2[2],
                     float t, float out[2]) {
    const float mt = 1.0f - t;
    const float a0 = mt * mt;
    const float a1 = 2.0f * mt * t;
    const float a2 = t * t;
    out[0] = a0 * p0[0] + a1 * p1[0] + a2 * p2[0];
    out[1] = a0 * p0[1] + a1 * p1[1] + a2 * p2[1];
}

/// 三次贝塞尔求值。
inline void evalCubic(const float p0[2], const float p1[2], const float p2[2],
                      const float p3[2], float t, float out[2]) {
    const float mt = 1.0f - t;
    const float a0 = mt * mt * mt;
    const float a1 = 3.0f * mt * mt * t;
    const float a2 = 3.0f * mt * t * t;
    const float a3 = t * t * t;
    out[0] = a0 * p0[0] + a1 * p1[0] + a2 * p2[0] + a3 * p3[0];
    out[1] = a0 * p0[1] + a1 * p1[1] + a2 * p2[1] + a3 * p3[1];
}

/* ── 曲线展平（描边/命中测试/布尔运算共用同一份近似） ─────────────────────
 * 展平策略只有这一处：按控制多边形长度取细分数（误差 <= 0.25px 量级）。
 * 命中测试（Path.cpp）、布尔运算（PathOps.cpp）必须共用它——两份近似必然
 * 漂移，而"弧看起来差一点"的漂移极难定位。
 * ---------------------------------------------------------------------- */

/// 曲线段的自适应细分数（按控制多边形长度，误差 <= 0.25px 量级）。
inline uint32_t curveSubdivisions(float polyLen) {
    const float approx = ceilf(polyLen * 0.5f);
    if (!(approx > 4.0f)) {
        return 4u;
    }
    if (approx > static_cast<float>(XG_PATH_MAX_SUBDIVISION)) {
        return XG_PATH_MAX_SUBDIVISION;
    }
    return static_cast<uint32_t>(approx);
}

/// 二次贝塞尔的折线展平（写入调用方缓冲，最多 maxPoints 个点）。
inline void flattenQuad(const float p0[2], const float p1[2], const float p2[2], float* out,
                         uint32_t maxPoints, uint32_t* count) {
    if (maxPoints == 0u) {
        *count = 0u;
        return;
    }
    const float polyLen = sqrtf((p1[0] - p0[0]) * (p1[0] - p0[0]) + (p1[1] - p0[1]) * (p1[1] - p0[1])) +
                           sqrtf((p2[0] - p1[0]) * (p2[0] - p1[0]) + (p2[1] - p1[1]) * (p2[1] - p1[1]));
    uint32_t n = curveSubdivisions(polyLen);
    if (n + 1u > maxPoints) {
        n = maxPoints - 1u;
    }
    uint32_t k = 0;
    for (uint32_t i = 0; i <= n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(n);
        float q[2];
        evalQuad(p0, p1, p2, t, q);
        out[k * 2u] = q[0];
        out[k * 2u + 1u] = q[1];
        k += 1u;
    }
    *count = k;
}

/// 三次贝塞尔的折线展平（写入调用方缓冲，最多 maxPoints 个点）。
inline void flattenCubic(const float p0[2], const float p1[2], const float p2[2], const float p3[2],
                          float* out, uint32_t maxPoints, uint32_t* count) {
    if (maxPoints == 0u) {
        *count = 0u;
        return;
    }
    const float l1 = sqrtf((p1[0] - p0[0]) * (p1[0] - p0[0]) + (p1[1] - p0[1]) * (p1[1] - p0[1]));
    const float l2 = sqrtf((p2[0] - p1[0]) * (p2[0] - p1[0]) + (p2[1] - p1[1]) * (p2[1] - p1[1]));
    const float l3 = sqrtf((p3[0] - p2[0]) * (p3[0] - p2[0]) + (p3[1] - p2[1]) * (p3[1] - p2[1]));
    uint32_t n = curveSubdivisions(l1 + l2 + l3);
    if (n + 1u > maxPoints) {
        n = maxPoints - 1u;
    }
    uint32_t k = 0;
    for (uint32_t i = 0; i <= n; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(n);
        float q[2];
        evalCubic(p0, p1, p2, p3, t, q);
        out[k * 2u] = q[0];
        out[k * 2u + 1u] = q[1];
        k += 1u;
    }
    *count = k;
}

/* ── 颜色（混合核用） ───────────────────────────────────────────────────── */

/// 单位区间 RGB（直通 alpha）。
struct RgbF {
    float r;
    float g;
    float b;
};

/// 预乘字节 → 单位直通 RGB（0..1）。
inline void toUnitStraight(const XgColor& c, RgbF* out) {
    if (c.a == 0) {
        out->r = 0.0f;
        out->g = 0.0f;
        out->b = 0.0f;
        return;
    }
    /* 预乘字节 → 直通字节 → 0..1 */
    const float inv = 255.0f / static_cast<float>(c.a);
    out->r = (static_cast<float>(c.r) * inv) / 255.0f;
    out->g = (static_cast<float>(c.g) * inv) / 255.0f;
    out->b = (static_cast<float>(c.b) * inv) / 255.0f;
}

/// **预乘**单位 RGB → 预乘字节（通道值本身已是预乘量，不再乘 alpha）。
inline XgColor fromUnitPremul(const RgbF& premul, float alpha) {
    XgColor out;
    out.space = XG_COLORSPACE_SRGB;
    int32_t a = static_cast<int32_t>(floorf(alpha * 255.0f + 0.5f));
    if (a < 0) {
        a = 0;
    } else if (a > 255) {
        a = 255;
    }
    out.a = static_cast<uint8_t>(a);
    const float ch[3] = {premul.r, premul.g, premul.b};
    uint8_t* dst[3] = {&out.r, &out.g, &out.b};
    for (int i = 0; i < 3; ++i) {
        float v = ch[i];
        if (!(v > 0.0f)) {
            v = 0.0f;
        } else if (v > 1.0f) {
            v = 1.0f;
        }
        int32_t s = static_cast<int32_t>(floorf(v * 255.0f + 0.5f));
        if (s < 0) {
            s = 0;
        } else if (s > a) {
            /* 预乘不变量：通道不得超过 alpha */
            s = a;
        }
        *dst[i] = static_cast<uint8_t>(s);
    }
    return out;
}

/* ── 混合核 ────────────────────────────────────────────────────────────────
 * 预乘 alpha 下：co = αs·fs·Cs + αb·fb·Cb（05 篇 §6.3）。
 * ⚠ 可分离/不可分离混合的数学定义在**直通空间**（INV-2），故内核先反预乘、
 *   混合、再预乘。
 * ---------------------------------------------------------------------- */

/// 逐分量可分离混合函数 B(Cb, Cs)。
inline void blendSeparable(XgBlendMode mode, const RgbF& cb, const RgbF& cs, RgbF* out) {
    const float b[3] = {cb.r, cb.g, cb.b};
    const float s[3] = {cs.r, cs.g, cs.b};
    float o[3] = {0.0f, 0.0f, 0.0f};
    for (int i = 0; i < 3; ++i) {
        const float cbv = b[i];
        const float csv = s[i];
        float v = 0.0f;
        switch (mode) {
            case XG_BLEND_PLUS:
                v = cbv + csv;
                if (v > 1.0f) {
                    v = 1.0f;
                }
                break;
            case XG_BLEND_MODULATE:
            case XG_BLEND_MULTIPLY:
                v = cbv * csv;
                break;
            case XG_BLEND_SCREEN:
                v = cbv + csv - cbv * csv;
                break;
            case XG_BLEND_OVERLAY:
                /* overlay(cb, cs) = hardlight(cs, cb)：角色互换，不可直接复用 hardlight */
                if (cbv <= 0.5f) {
                    v = csv * (2.0f * cbv);
                } else {
                    const float d = (2.0f * cbv) - 1.0f;
                    v = csv + d * (1.0f - csv);
                }
                break;
            case XG_BLEND_DARKEN:
                v = (cbv < csv) ? cbv : csv;
                break;
            case XG_BLEND_LIGHTEN:
                v = (cbv > csv) ? cbv : csv;
                break;
            case XG_BLEND_COLOR_DODGE:
                if (cbv <= 0.0f) {
                    v = 0.0f;
                } else if (csv >= 1.0f) {
                    v = 1.0f;
                } else {
                    v = cbv / (1.0f - csv);
                    if (v > 1.0f) {
                        v = 1.0f;
                    }
                }
                break;
            case XG_BLEND_COLOR_BURN:
                if (cbv >= 1.0f) {
                    v = 1.0f;
                } else if (csv <= 0.0f) {
                    v = 0.0f;
                } else {
                    v = 1.0f - (1.0f - cbv) / csv;
                    if (v < 0.0f) {
                        v = 0.0f;
                    }
                }
                break;
            case XG_BLEND_HARD_LIGHT:
                if (csv <= 0.5f) {
                    v = cbv * (2.0f * csv);
                } else {
                    v = cbv + (2.0f * csv - 1.0f) * (1.0f - cbv);
                }
                break;
            case XG_BLEND_SOFT_LIGHT: {
                if (csv <= 0.5f) {
                    v = cbv - (1.0f - 2.0f * csv) * cbv * (1.0f - cbv);
                } else {
                    float d = 0.0f;
                    if (cbv <= 0.25f) {
                        d = ((16.0f * cbv - 12.0f) * cbv + 4.0f) * cbv;
                    } else {
                        d = sqrtf(cbv);
                    }
                    v = cbv + (2.0f * csv - 1.0f) * (d - cbv);
                }
                break;
            }
            case XG_BLEND_DIFFERENCE:
                v = (cbv > csv) ? (cbv - csv) : (csv - cbv);
                break;
            case XG_BLEND_EXCLUSION:
                v = cbv + csv - 2.0f * cbv * csv;
                break;
            default:
                v = csv;
                break;
        }
        if (!(v > 0.0f)) {
            v = 0.0f;
        } else if (v > 1.0f) {
            v = 1.0f;
        }
        o[i] = v;
    }
    out->r = o[0];
    out->g = o[1];
    out->b = o[2];
}

/// RGB → HSL（h ∈ [0,1)，s/l ∈ [0,1]）。
inline void rgbToHsl(const RgbF& c, float* h, float* s, float* l) {
    const float mx = (c.r > c.g) ? ((c.r > c.b) ? c.r : c.b) : ((c.g > c.b) ? c.g : c.b);
    const float mn = (c.r < c.g) ? ((c.r < c.b) ? c.r : c.b) : ((c.g < c.b) ? c.g : c.b);
    const float sum = mx + mn;
    const float dif = mx - mn;
    float hh = 0.0f;
    if (dif > 0.0f) {
        if (mx == c.r) {
            hh = (c.g - c.b) / dif;
        } else if (mx == c.g) {
            hh = 2.0f + (c.b - c.r) / dif;
        } else {
            hh = 4.0f + (c.r - c.g) / dif;
        }
        hh /= 6.0f;
        if (hh < 0.0f) {
            hh += 1.0f;
        }
    }
    *h = hh;
    *l = sum * 0.5f;
    if (sum <= 0.0f) {
        *s = 0.0f;
    } else {
        *s = dif / sum;
    }
}

/// HSL → RGB。
inline void hslToRgb(float h, float s, float l, RgbF* out) {
    if (s <= 0.0f) {
        out->r = l;
        out->g = l;
        out->b = l;
        return;
    }
    const float q = (l < 0.5f) ? (l * (1.0f + s)) : (l + s - l * s);
    const float p = (2.0f * l) - q;
    float rgb[3];
    const float hk[3] = {h + 1.0f / 3.0f, h, h - 1.0f / 3.0f};
    for (int i = 0; i < 3; ++i) {
        float t = hk[i];
        if (t < 0.0f) {
            t += 1.0f;
        } else if (t > 1.0f) {
            t -= 1.0f;
        }
        float v = 0.0f;
        if (t < 1.0f / 6.0f) {
            v = p + (q - p) * 6.0f * t;
        } else if (t < 0.5f) {
            v = q;
        } else if (t < 2.0f / 3.0f) {
            v = p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
        } else {
            v = p;
        }
        rgb[i] = v;
    }
    out->r = rgb[0];
    out->g = rgb[1];
    out->b = rgb[2];
}

/// 不可分离混合（B 的定义在 HSL 空间，W3C Compositing L1 §9.3）。
inline void blendNonSeparable(XgBlendMode mode, const RgbF& cb, const RgbF& cs, RgbF* out) {
    float hb = 0.0f;
    float sb = 0.0f;
    float lb = 0.0f;
    float hs = 0.0f;
    float ss = 0.0f;
    float ls = 0.0f;
    rgbToHsl(cb, &hb, &sb, &lb);
    rgbToHsl(cs, &hs, &ss, &ls);
    float h = hs;
    float s = ss;
    float l = ls;
    switch (mode) {
        case XG_BLEND_HUE:
            h = hb;
            break;
        case XG_BLEND_SATURATION:
            s = sb;
            break;
        case XG_BLEND_COLOR:
            h = hb;
            s = sb;
            break;
        case XG_BLEND_LUMINOSITY:
            l = lb;
            break;
        default:
            break;
    }
    hslToRgb(h, s, l, out);
}

/// Porter-Duff 系数（W3C Compositing L1 §9.1；随源/目标 alpha 变化）。
///
/// @param[in]  mode   混合模式（须为 PD 12 算子之一）。
/// @param[in]  alphaS 源 alpha（0..1）。
/// @param[in]  alphaB 目标 alpha（0..1）。
/// @param[out] fs     源系数。
/// @param[out] fb     目标系数。
inline void pdFactors(XgBlendMode mode, float alphaS, float alphaB, float* fs, float* fb) {
    switch (mode) {
        case XG_BLEND_CLEAR:
            *fs = 0.0f;
            *fb = 0.0f;
            break;
        case XG_BLEND_SOURCE:
            *fs = 1.0f;
            *fb = 0.0f;
            break;
        case XG_BLEND_DESTINATION:
            *fs = 0.0f;
            *fb = 1.0f;
            break;
        case XG_BLEND_SOURCE_OVER:
            *fs = 1.0f;
            *fb = 1.0f - alphaS;
            break;
        case XG_BLEND_DESTINATION_OVER:
            *fs = 1.0f - alphaB;
            *fb = 1.0f;
            break;
        case XG_BLEND_SOURCE_IN:
            *fs = alphaB;
            *fb = 0.0f;
            break;
        case XG_BLEND_DESTINATION_IN:
            *fs = 0.0f;
            *fb = alphaS;
            break;
        case XG_BLEND_SOURCE_OUT:
            *fs = 1.0f - alphaB;
            *fb = 0.0f;
            break;
        case XG_BLEND_DESTINATION_OUT:
            *fs = 0.0f;
            *fb = 1.0f - alphaS;
            break;
        case XG_BLEND_SOURCE_ATOP:
            *fs = alphaB;
            *fb = 1.0f - alphaS;
            break;
        case XG_BLEND_DESTINATION_ATOP:
            *fs = 1.0f - alphaB;
            *fb = alphaS;
            break;
        case XG_BLEND_XOR:
            *fs = 1.0f - alphaB;
            *fb = 1.0f - alphaS;
            break;
        default:
            *fs = 1.0f;
            *fb = 1.0f - alphaS;
            break;
    }
}

/// 混合一个像素（预乘 alpha；编码值空间合成，与生态一致，05 篇 §5.3）。
///
/// @param[in]  mode 混合模式。
/// @param[in]  src  源色（预乘）。
/// @param[in]  dst  目标色（预乘）。
/// @param[out] out  结果色（预乘）。
inline void blendPixel(XgBlendMode mode, const XgColor& src, const XgColor& dst, XgColor* out) {
    const float as = static_cast<float>(src.a) / 255.0f;
    const float ab = static_cast<float>(dst.a) / 255.0f;
    RgbF cs;
    RgbF cb;
    toUnitStraight(src, &cs);
    toUnitStraight(dst, &cb);

    if (mode <= XG_BLEND_XOR) {
        /* ── Porter-Duff 12 算子：系数表对齐 W3C Compositing L1 §9.1 ──
         * 合成式（直通空间的颜色 Cs/Cb）：co = αs·fs·Cs + αb·fb·Cb，
         * αo = αs·fs + αb·fb。co 已是**预乘**量，直接落盘。 */
        float fs = 0.0f;
        float fb = 0.0f;
        pdFactors(mode, as, ab, &fs, &fb);
        const RgbF premul{
            as * fs * cs.r + ab * fb * cb.r,
            as * fs * cs.g + ab * fb * cb.g,
            as * fs * cs.b + ab * fb * cb.b,
        };
        const float ao = as * fs + ab * fb;
        *out = fromUnitPremul(premul, ao);
        return;
    }

    /* ── 可分离/不可分离：W3C Compositing L1 §9.2 的合成式 ──
     * co = αs(1−αb)·Cs + αs·αb·B(Cb,Cs) + (1−αs)·αb·Cb
     * αo = αs + αb(1−αs) */
    RgbF blended;
    if (XgBlend_IsNonSeparable(mode)) {
        blendNonSeparable(mode, cb, cs, &blended);
    } else {
        blendSeparable(mode, cb, cs, &blended);
    }
    const float ao = as + ab * (1.0f - as);
    const RgbF premul{
        as * (1.0f - ab) * cs.r + as * ab * blended.r + (1.0f - as) * ab * cb.r,
        as * (1.0f - ab) * cs.g + as * ab * blended.g + (1.0f - as) * ab * cb.g,
        as * (1.0f - ab) * cs.b + as * ab * blended.b + (1.0f - as) * ab * cb.b,
    };
    *out = fromUnitPremul(premul, ao);
}

}  // namespace xgdraw

#endif /* XGUI_DRAW_INTERNAL_GEOMETRY_H */
