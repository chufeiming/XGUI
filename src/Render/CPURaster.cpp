/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   CPURaster.cpp
 *  模块:   render（L4 渲染与合成） / cpuraster（CPU 光栅后端）
 *  职责:   设备空间命令流 → 覆盖率 → 预乘混合 → 目标位图
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **CPU 光栅不是降级方案，而是三件事**：保底（无 GPU 环境必须能画）、
 *      基准（bench_raster_cpu 的对标对象）、对照（GPU 后端的正确性参考）。
 *      更关键的是它与 GPU 后端**消费同一份命令流**——这正是"同一控件可在
 *      两个后端间切换"的落地（07 篇 §1、§5）。
 *
 *      **覆盖率用整数累加，保证逐位可复现**：每条子扫描线把 X 方向的解析
 *      覆盖率（1/256 单位）累加进整数累加器，4 条子扫描线合计上限 1024，
 *      最终 alpha = catchOverflow(cov >> 2)。全程无浮点参与"是否覆盖"的
 *      判定 ⇒ 同一输入两次光栅产出**逐位相同**的字节（黄金快照的前提）。
 *      浮点只出现在**边位置**的计算上（那条路径对所有后端是同一份数据）；
 *      三角函数一律用手写常量表，**不调用 libm 的 sin/cos**（它们的最后
 *      一位在不同平台上可能不同，会毁掉跨平台快照）。
 *
 *      **热路径零分配**：所有中间数组（边表、交点、覆盖率、游程、路径点列）
 *      都在调用方持有的工作缓冲里；公共入口用**线程局部**工作缓冲，首次
 *      分配后不再分配（13 篇 §8）。
 *
 *      **降级必须可诊断、不得静默**：画刷类型不受支持、混合模式不受支持、
 *      资源引用无法解析，一律记诊断并返回 MILD 级错误码，**绝不悄悄换成
 *      SOURCE_OVER 或跳过抗锯齿**（05 篇 §6.5、07 篇 §6.1）。
 *
 *      **不变量里的缓存失效条款**：
 *        · 覆盖缓冲（XgAlphaRuns）：每次使用前必须 Reset（行内编码随行失效）；
 *        · 渐变：停靠点数组在画刷创建时拷贝，本层只读不改，故无失效需求；
 *        · 命令流缓存：失效触发见 Internal/Rasterizer.h 的说明段。
 *------------------------------------------------------------------------------
 *  依赖:   core/mem、core/status、draw/blend、draw/brush、draw/pen、
 *          draw/path、render/cpuraster、render/paintsink
 *  导出:   XgAlphaRuns_Init/Reset、XgCpuRaster_Rasterize/BlitSpan
 *  不变量: 覆盖缓冲的游程与间隙长度之和恒等于行宽；混合后像素满足 C <= A；
 *          同一命令流两次光栅产出逐位相同的字节
 *  线程:   ctx-confined（一个目标位图与覆盖缓冲同一时刻仅一个线程使用）；
 *          公共入口使用线程局部工作缓冲，跨线程安全
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L4 渲染层真实实现）
 *============================================================================*/
#include "XGUI/Render/CPURaster.h"

#include <math.h>
#include <string.h>

#include "Render/Internal/Rasterizer.h"

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Path.h"
#include "XGUI/Draw/Pen.h"

namespace {

/* ── 数值辅助（不依赖 libm 的三角函数：跨平台逐位一致的前提） ────────────── */

/// 向下取整（不依赖 libm 的 floor，避免跨平台最后一位差异）。
int32_t floorToInt(float v) {
    const int32_t i = static_cast<int32_t>(v);
    return (v < static_cast<float>(i)) ? (i - 1) : i;
}

/// 向上取整。
int32_t ceilToInt(float v) {
    const int32_t i = static_cast<int32_t>(v);
    return (v > static_cast<float>(i)) ? (i + 1) : i;
}

/// 钳位到 [lo, hi]。
int32_t clampInt(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

/// 钳位到 [0, 255]。
uint8_t clampByte(int32_t v) {
    if (v < 0) {
        return 0u;
    }
    if (v > 255) {
        return 255u;
    }
    return static_cast<uint8_t>(v);
}

/// 钳位到 [0, 1]。
float clamp01(float v) {
    if (v < 0.0f) {
        return 0.0f;
    }
    if (v > 1.0f) {
        return 1.0f;
    }
    return v;
}

/// 按需扩容数组（堆分配只在首次或容量不足时发生 ⇒ 稳态零分配）。
template <typename T>
XgStatus ensureArray(T** arr, uint32_t* cap, uint32_t need) {
    if (*cap >= need) {
        return XG_OK;
    }
    uint32_t newCap = (*cap == 0u) ? 16u : *cap;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgMem_Realloc(*arr, sizeof(T) * static_cast<size_t>(newCap), &mem));
    *arr = static_cast<T*>(mem);
    *cap = newCap;
    return XG_OK;
}

/* ── 目标位图访问 ─────────────────────────────────────────────────────────── */

/// 像素格式是否支持绘制（仅预乘 RGBA8 / BGRA8）。
bool formatSupported(XgTextureFormat fmt) {
    return fmt == XG_TEXFMT_RGBA8 || fmt == XG_TEXFMT_BGRA8;
}

/// 取像素首地址；越界返回空指针。
uint8_t* pixelAt(XgPixmap* target, int32_t x, int32_t y) {
    if (x < 0 || y < 0 || x >= target->width || y >= target->height) {
        return nullptr;
    }
    const size_t offset = static_cast<size_t>(y) * static_cast<size_t>(target->stride) +
                          static_cast<size_t>(x) * 4u;
    return target->pixels + offset;
}

/// 读像素（越界返回全透明）。
XgRasterColor readPixel(const XgPixmap* target, int32_t x, int32_t y) {
    XgRasterColor out;
    out.r = 0u;
    out.g = 0u;
    out.b = 0u;
    out.a = 0u;
    if (x < 0 || y < 0 || x >= target->width || y >= target->height) {
        return out;
    }
    const size_t offset = static_cast<size_t>(y) * static_cast<size_t>(target->stride) +
                          static_cast<size_t>(x) * 4u;
    const uint8_t* px = target->pixels + offset;
    if (target->format == XG_TEXFMT_BGRA8) {
        out.b = px[0];
        out.g = px[1];
        out.r = px[2];
    } else {
        out.r = px[0];
        out.g = px[1];
        out.b = px[2];
    }
    out.a = px[3];
    return out;
}

/// 写像素（越界时静默忽略——调用方已做边界裁剪）。
void writePixel(XgPixmap* target, int32_t x, int32_t y, XgRasterColor color) {
    uint8_t* px = pixelAt(target, x, y);
    if (px == nullptr) {
        return;
    }
    if (target->format == XG_TEXFMT_BGRA8) {
        px[0] = color.b;
        px[1] = color.g;
        px[2] = color.r;
    } else {
        px[0] = color.r;
        px[1] = color.g;
        px[2] = color.b;
    }
    px[3] = color.a;
}

/* ── 混合：Porter-Duff（整数） ───────────────────────────────────────────── */

/// 把 0..255 的 alpha 量换算成 0..256 的因子刻度（256 = 1.0）。
/// ⚠ 系数必须按**同一刻度**换算：若直接用 (256 − as) 当作"1 − as"，会把
///   0.50196 的透明度当成 0.5，蓝色通道多出 1 级（实测 127 ⇒ 128）。
uint32_t factorScale(uint32_t alpha255) {
    const uint32_t v = (alpha255 * 256u + 127u) / 255u;
    return (v > 256u) ? 256u : v;
}

/// Porter-Duff 系数（0..256 表示 0..1；256 = 1.0）。
void porterDuffFactors(XgBlendMode mode, uint32_t as, uint32_t ab, uint32_t* fs, uint32_t* fb) {
    switch (mode) {
    case XG_BLEND_CLEAR:
        *fs = 0u;
        *fb = 0u;
        break;
    case XG_BLEND_SOURCE:
        *fs = 256u;
        *fb = 0u;
        break;
    case XG_BLEND_DESTINATION:
        *fs = 0u;
        *fb = 256u;
        break;
    case XG_BLEND_SOURCE_OVER:
        *fs = 256u;
        *fb = factorScale(255u - as);
        break;
    case XG_BLEND_DESTINATION_OVER:
        *fs = factorScale(255u - ab);
        *fb = 256u;
        break;
    case XG_BLEND_SOURCE_IN:
        *fs = factorScale(ab);
        *fb = 0u;
        break;
    case XG_BLEND_DESTINATION_IN:
        *fs = 0u;
        *fb = factorScale(as);
        break;
    case XG_BLEND_SOURCE_OUT:
        *fs = factorScale(255u - ab);
        *fb = 0u;
        break;
    case XG_BLEND_DESTINATION_OUT:
        *fs = 0u;
        *fb = factorScale(255u - as);
        break;
    case XG_BLEND_SOURCE_ATOP:
        *fs = factorScale(ab);
        *fb = factorScale(255u - as);
        break;
    case XG_BLEND_DESTINATION_ATOP:
        *fs = factorScale(255u - ab);
        *fb = factorScale(as);
        break;
    case XG_BLEND_XOR:
        *fs = factorScale(255u - ab);
        *fb = factorScale(255u - as);
        break;
    case XG_BLEND_PLUS:
        *fs = 256u;
        *fb = 256u;
        break;
    default:
        break;
    }
}

/// Porter-Duff 合成（整数 ⇒ 跨平台逐位一致）。
void blendPorterDuff(XgBlendMode mode, XgRasterColor src, XgRasterColor dst, XgRasterColor* out) {
    uint32_t fs = 0u;
    uint32_t fb = 0u;
    porterDuffFactors(mode, src.a, dst.a, &fs, &fb);
    const int32_t fsi = static_cast<int32_t>(fs);
    const int32_t fbi = static_cast<int32_t>(fb);
    out->r = clampByte((fsi * src.r + fbi * dst.r + 128) / 256);
    out->g = clampByte((fsi * src.g + fbi * dst.g + 128) / 256);
    out->b = clampByte((fsi * src.b + fbi * dst.b + 128) / 256);
    out->a = clampByte((fsi * src.a + fbi * dst.a + 128) / 256);
}

/* ── 混合：可分离族（W3C Compositing L1 §9.2） ────────────────────────────── */

float bMultiply(float cb, float cs) {
    return cb * cs;
}

float bScreen(float cb, float cs) {
    return cb + cs - cb * cs;
}

float bHardLight(float cb, float cs) {
    if (cs <= 0.5f) {
        return bMultiply(cb, 2.0f * cs);
    }
    return bScreen(cb, 2.0f * cs - 1.0f);
}

float bOverlay(float cb, float cs) {
    return bHardLight(cs, cb);
}

float bSoftLight(float cb, float cs) {
    if (cs <= 0.5f) {
        return cb - (1.0f - 2.0f * cs) * cb * (1.0f - cb);
    }
    const float d = ((16.0f * cb - 12.0f) * cb + 4.0f) * cb;
    return cb + (2.0f * cs - 1.0f) * (d - cb);
}

float bColorDodge(float cb, float cs) {
    if (cb <= 0.0f) {
        return 0.0f;
    }
    if (cs >= 1.0f) {
        return 1.0f;
    }
    return clamp01(cb / (1.0f - cs));
}

float bColorBurn(float cb, float cs) {
    if (cb >= 1.0f) {
        return 1.0f;
    }
    if (cs <= 0.0f) {
        return 0.0f;
    }
    return 1.0f - clamp01((1.0f - cb) / cs);
}

float bDifference(float cb, float cs) {
    const float d = cb - cs;
    return (d < 0.0f) ? -d : d;
}

float bExclusion(float cb, float cs) {
    return cb + cs - 2.0f * cb * cs;
}

/// 可分离混合的 B 函数（按模式分派）。
float blendFunction(XgBlendMode mode, float cb, float cs) {
    switch (mode) {
    case XG_BLEND_MODULATE:
    case XG_BLEND_MULTIPLY:
        return bMultiply(cb, cs);
    case XG_BLEND_SCREEN:
        return bScreen(cb, cs);
    case XG_BLEND_OVERLAY:
        return bOverlay(cb, cs);
    case XG_BLEND_DARKEN:
        return (cb < cs) ? cb : cs;
    case XG_BLEND_LIGHTEN:
        return (cb > cs) ? cb : cs;
    case XG_BLEND_COLOR_DODGE:
        return bColorDodge(cb, cs);
    case XG_BLEND_COLOR_BURN:
        return bColorBurn(cb, cs);
    case XG_BLEND_HARD_LIGHT:
        return bHardLight(cb, cs);
    case XG_BLEND_SOFT_LIGHT:
        return bSoftLight(cb, cs);
    case XG_BLEND_DIFFERENCE:
        return bDifference(cb, cs);
    case XG_BLEND_EXCLUSION:
        return bExclusion(cb, cs);
    default:
        break;
    }
    return 0.0f;
}

/// 直通化（alpha 为 0 时三通道取 0）。
void unpremultiply(XgRasterColor color, float* rgb) {
    if (color.a == 0u) {
        rgb[0] = 0.0f;
        rgb[1] = 0.0f;
        rgb[2] = 0.0f;
        return;
    }
    const float inv = 1.0f / static_cast<float>(color.a);
    rgb[0] = static_cast<float>(color.r) * inv;
    rgb[1] = static_cast<float>(color.g) * inv;
    rgb[2] = static_cast<float>(color.b) * inv;
}

/// 可分离混合。
void blendSeparable(XgBlendMode mode, XgRasterColor src, XgRasterColor dst, XgRasterColor* out) {
    float cs[3];
    float cb[3];
    unpremultiply(src, cs);
    unpremultiply(dst, cb);
    const float as = static_cast<float>(src.a) / 255.0f;
    const float ab = static_cast<float>(dst.a) / 255.0f;
    const float ao = as + ab * (1.0f - as);

    uint8_t rgb[3];
    for (int32_t i = 0; i < 3; ++i) {
        const float blended = blendFunction(mode, cb[i], cs[i]);
        const float co = as * (1.0f - ab) * cs[i] + as * ab * blended + (1.0f - as) * ab * cb[i];
        const float premul = clamp01(co) * ao;
        rgb[i] = clampByte(static_cast<int32_t>(premul * 255.0f + 0.5f));
    }
    out->r = rgb[0];
    out->g = rgb[1];
    out->b = rgb[2];
    out->a = clampByte(static_cast<int32_t>(ao * 255.0f + 0.5f));
}

/* ── 混合：不可分离族（W3C Compositing L1 §9.3；RGB ↔ HSL 往返） ─────────── */

/// 相对亮度。
float luminance(const float* c) {
    return 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2];
}

/// 把颜色裁剪回 [0,1]（保持色相与亮度）。
void clipColor(float* c) {
    const float l = luminance(c);
    float n = c[0];
    float x = c[0];
    for (int32_t i = 1; i < 3; ++i) {
        if (c[i] < n) {
            n = c[i];
        }
        if (c[i] > x) {
            x = c[i];
        }
    }
    if (n < 0.0f) {
        const float d = l - n;
        if (d != 0.0f) {
            for (int32_t i = 0; i < 3; ++i) {
                c[i] = l + (c[i] - l) * l / d;
            }
        }
    }
    if (x > 1.0f) {
        const float d = x - l;
        if (d != 0.0f) {
            for (int32_t i = 0; i < 3; ++i) {
                c[i] = l + (c[i] - l) * (1.0f - l) / d;
            }
        }
    }
}

/// 设置亮度（保持色相与饱和度）。
void setLum(float* c, float l) {
    const float d = l - luminance(c);
    for (int32_t i = 0; i < 3; ++i) {
        c[i] += d;
    }
    clipColor(c);
}

/// 饱和度（最大分量减最小分量）。
float saturationOf(const float* c) {
    float n = c[0];
    float x = c[0];
    for (int32_t i = 1; i < 3; ++i) {
        if (c[i] < n) {
            n = c[i];
        }
        if (c[i] > x) {
            x = c[i];
        }
    }
    return x - n;
}

/// 设置饱和度（保持色相与亮度）。
void setSat(float* c, float s) {
    /* 三个分量按大小排序（插入排序；分量少，无需更花招）。 */
    float mn = c[0];
    float md = c[1];
    float mx = c[2];
    if (mn > md) {
        const float t = mn;
        mn = md;
        md = t;
    }
    if (md > mx) {
        const float t = md;
        md = mx;
        mx = t;
    }
    if (mn > md) {
        const float t = mn;
        mn = md;
        md = t;
    }
    if (mx > 0.0f) {
        md = (md - mn) * s / (mx - mn);
        mn = 0.0f;
    } else {
        md = 0.0f;
        mn = 0.0f;
    }
    /* 按原分量的相对次序还原（分量相等时按首次出现的位置归位）。 */
    float sorted[3] = {mn, md, mx};
    uint32_t used = 0u;
    for (int32_t i = 0; i < 3; ++i) {
        uint32_t pick = used;
        for (uint32_t j = used; j < 3u; ++j) {
            if (sorted[j] < sorted[pick]) {
                pick = j;
            }
        }
        const float v = sorted[pick];
        sorted[pick] = sorted[used];
        c[i] = v;
        used = (pick == used) ? (used + 1u) : used;
    }
}

/// 不可分离混合（Hue / Saturation / Color / Luminosity）。
void blendNonSeparable(XgBlendMode mode, XgRasterColor src, XgRasterColor dst, XgRasterColor* out) {
    float cs[3];
    float cb[3];
    unpremultiply(src, cs);
    unpremultiply(dst, cb);
    const float as = static_cast<float>(src.a) / 255.0f;
    const float ab = static_cast<float>(dst.a) / 255.0f;
    const float ao = as + ab * (1.0f - as);

    float result[3];
    switch (mode) {
    case XG_BLEND_HUE: {
        float tmp[3] = {cs[0], cs[1], cs[2]};
        setSat(tmp, saturationOf(cb));
        setLum(tmp, luminance(cb));
        result[0] = tmp[0];
        result[1] = tmp[1];
        result[2] = tmp[2];
        break;
    }
    case XG_BLEND_SATURATION: {
        float tmp[3] = {cb[0], cb[1], cb[2]};
        setSat(tmp, saturationOf(cs));
        setLum(tmp, luminance(cb));
        result[0] = tmp[0];
        result[1] = tmp[1];
        result[2] = tmp[2];
        break;
    }
    case XG_BLEND_COLOR: {
        float tmp[3] = {cs[0], cs[1], cs[2]};
        setLum(tmp, luminance(cb));
        result[0] = tmp[0];
        result[1] = tmp[1];
        result[2] = tmp[2];
        break;
    }
    default: { /* XG_BLEND_LUMINOSITY */
        float tmp[3] = {cb[0], cb[1], cb[2]};
        setLum(tmp, luminance(cs));
        result[0] = tmp[0];
        result[1] = tmp[1];
        result[2] = tmp[2];
        break;
    }
    }

    uint8_t rgb[3];
    for (int32_t i = 0; i < 3; ++i) {
        const float premul = clamp01(result[i]) * ao;
        rgb[i] = clampByte(static_cast<int32_t>(premul * 255.0f + 0.5f));
    }
    out->r = rgb[0];
    out->g = rgb[1];
    out->b = rgb[2];
    out->a = clampByte(static_cast<int32_t>(ao * 255.0f + 0.5f));
}

/// 模式是否属于 Porter-Duff 族。
bool isPorterDuffMode(XgBlendMode mode) {
    return mode <= XG_BLEND_PLUS;
}

/// 模式是否属于可分离族。
bool isSeparableMode(XgBlendMode mode) {
    return (mode >= XG_BLEND_MODULATE) && (mode <= XG_BLEND_MULTIPLY);
}

/// 按模式族分派混合。
void blendInto(XgBlendMode mode, XgRasterColor src, XgRasterColor dst, XgRasterColor* out) {
    if (isPorterDuffMode(mode)) {
        blendPorterDuff(mode, src, dst, out);
    } else if (isSeparableMode(mode)) {
        blendSeparable(mode, src, dst, out);
    } else {
        blendNonSeparable(mode, src, dst, out);
    }
}

/// 预乘颜色按覆盖率缩放（覆盖率 0..255）。
XgRasterColor scaleColor(XgRasterColor color, uint8_t coverage) {
    XgRasterColor out;
    const int32_t cov = static_cast<int32_t>(coverage);
    out.r = static_cast<uint8_t>((static_cast<int32_t>(color.r) * cov + 127) / 255);
    out.g = static_cast<uint8_t>((static_cast<int32_t>(color.g) * cov + 127) / 255);
    out.b = static_cast<uint8_t>((static_cast<int32_t>(color.b) * cov + 127) / 255);
    out.a = static_cast<uint8_t>((static_cast<int32_t>(color.a) * cov + 127) / 255);
    return out;
}

/* ── 线程局部工作缓冲 ─────────────────────────────────────────────────────── */

/// 线程局部工作缓冲持有者（析构时释放 ⇒ ASan/LSan 无泄漏）。
struct ThreadScratchHolder {
    XgRasterScratch scratch;
    ThreadScratchHolder() {
        memset(&scratch, 0, sizeof(scratch));
    }
    ~ThreadScratchHolder() {
        XgRasterScratch_Release(&scratch);
    }
};

thread_local ThreadScratchHolder gThreadScratch;

/// 取当前线程的工作缓冲。
XgRasterScratch* threadScratch() {
    return &gThreadScratch.scratch;
}

/* ── 画刷 → 内部填充源 ────────────────────────────────────────────────────── */

/// 默认实色（空画刷时的取值）：不透明黑。
XgRasterColor defaultSolidColor() {
    XgRasterColor color;
    color.r = 0u;
    color.g = 0u;
    color.b = 0u;
    color.a = 255u;
    return color;
}

/// 预乘色 → 直通色（反预乘）。
///
/// ⚠ **为什么必须反预乘**：画刷里的渐变停靠点色是**预乘**的（Brush.h 的契约：
///   "内存表示恒为预乘"），而光栅的渐变求值按"**先插值再预乘**"的纪律工作在
///   **直通色**上——预乘色直接插值会在 alpha 变化处产生暗边（Color.h 的插值
///   纪律）。⇒ 消费侧必须先反预乘。
/// @note a == 0 时反预乘无定义，取中性值（全 0，alpha 仍为 0）。
XgRasterColor unpremultiplyColor(XgColor c) {
    XgRasterColor out;
    out.r = 0u;
    out.g = 0u;
    out.b = 0u;
    out.a = c.a;
    if (c.a == 0u) {
        return out;
    }
    const uint32_t a = c.a;
    uint32_t r = (static_cast<uint32_t>(c.r) * 255u + a / 2u) / a;
    uint32_t g = (static_cast<uint32_t>(c.g) * 255u + a / 2u) / a;
    uint32_t b = (static_cast<uint32_t>(c.b) * 255u + a / 2u) / a;
    out.r = static_cast<uint8_t>(r > 255u ? 255u : r);
    out.g = static_cast<uint8_t>(g > 255u ? 255u : g);
    out.b = static_cast<uint8_t>(b > 255u ? 255u : b);
    return out;
}

/// 由画刷的**线性渐变**构造光栅用的设备空间渐变。
///
/// ⚠ **渐变的轴在用户空间**：几何在录制期已烘焙到设备空间，但**画刷没有**
///   ——它是命令里按引用携带的 ⇒ 渐变轴必须在光栅期经**当前变换**映到设备
///   空间（否则带变换的渐变会画歪）。
/// ⚠ `localToUser`（渐变局部空间→用户坐标）**在线性路径上不参与**：线性渐变
///   的轴已由 `start`/`end` 显式给出，再套一层局部矩阵会二次变换。该字段的
///   语义（径向/锥形）待那两种渐变落地时统一裁定（已登记为契约缺口）。
XgStatus buildLinearGradient(const XgLinearGradient* grad, const XgMatrix3* toDevice,
                              XgRasterScratch* s) {
    if (grad->stopCount < 2u || grad->stopCount > XG_GRADIENT_MAX_STOPS) {
        return XG_RANGE;
    }
    if (grad->stops == nullptr) {
        return XG_BAD_PARAM;
    }
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    XG_PROPAGATE(XgMatrix3_MapPoint(toDevice, grad->start.x, grad->start.y, &x0, &y0));
    XG_PROPAGATE(XgMatrix3_MapPoint(toDevice, grad->end.x, grad->end.y, &x1, &y1));
    for (uint32_t i = 0u; i < grad->stopCount; ++i) {
        if (grad->stops[i].color.space != XG_COLORSPACE_SRGB) {
            /* 光栅内部颜色无色彩空间字段 ⇒ 线性 sRGB 停靠点会被按 sRGB 混合
             * （偏亮）。**不做静默转换**，如实告警。 */
            (void)XgDiag_Emit(XG_DIAG_WARN, XG_UNSUPPORTED,
                              "brush: gradient stop in a non-sRGB space is blended as sRGB",
                              __FILE__, __LINE__);
        }
        s->gradStopPos[i] = grad->stops[i].pos;
        s->gradStopColor[i] = unpremultiplyColor(grad->stops[i].color);
    }
    s->gradient.x0 = x0;
    s->gradient.y0 = y0;
    s->gradient.x1 = x1;
    s->gradient.y1 = y1;
    s->gradient.stopCount = grad->stopCount;
    s->gradient.stopPos = s->gradStopPos;
    s->gradient.stopColor = s->gradStopColor;
    return XG_OK;
}

/// 取当前状态的变换（用户→设备）；无状态栈时为恒等。
///
/// ⚠ 几何在录制期已烘焙到设备空间，但**画刷是按引用携带的**⇒ 渐变轴必须在
///   光栅期用当前变换映到设备空间（否则带变换的渐变画歪）。
XgMatrix3 currentTransform(const XgPaintState* states, uint32_t depth) {
    XgMatrix3 m;
    (void)XgMatrix3_InitIdentity(&m);
    if (depth > 0u) {
        m = states[depth - 1u].transform;
    }
    return m;
}

/// 由公共画刷构造内部填充源。
/// ⚠ **只支持线性渐变**：径向/锥形/图案在光栅侧尚无求值器 ⇒ 明确返回
///   XG_UNSUPPORTED 并记诊断，**不静默换成实色**（05 篇 §6.5）。
XgStatus brushToPaint(const XgBrush* brush, XgRasterPaint* paint, XgRasterScratch* s,
                       const XgMatrix3* toDevice) {
    if (paint == nullptr || s == nullptr || toDevice == nullptr) {
        return XG_BAD_PARAM;
    }
    paint->gradient = nullptr;
    if (brush == nullptr) {
        paint->color = defaultSolidColor();
        return XG_OK;
    }
    XgBrushType type = XG_BRUSH_SOLID;
    XgStatus st = XgBrush_AskType(brush, &type);
    if (st != XG_OK) {
        return st;
    }
    if (type == XG_BRUSH_SOLID) {
        XgColor color;
        st = XgBrush_AskSolidColor(brush, &color);
        if (st != XG_OK) {
            return st;
        }
        paint->color.r = color.r;
        paint->color.g = color.g;
        paint->color.b = color.b;
        paint->color.a = color.a;
        return XG_OK;
    }
    if (type == XG_BRUSH_LINEAR) {
        XgLinearGradient grad;
        st = XgBrush_AskLinearGradient(brush, &grad);
        if (st != XG_OK) {
            return st;
        }
        st = buildLinearGradient(&grad, toDevice, s);
        if (st != XG_OK) {
            return st;
        }
        paint->gradient = &s->gradient;
        return XG_OK;
    }
    (void)XgDiag_Emit(XG_DIAG_WARN, XG_UNSUPPORTED,
                      "brush: only linear gradients are supported by the CPU rasterizer",
                      __FILE__, __LINE__);
    return XG_UNSUPPORTED;
}

/* ── 路径构建（内部） ─────────────────────────────────────────────────────── */

/// 二次贝塞尔固定细分数（**固定值 ⇒ 逐位可复现**；不用自适应细分）。
constexpr uint32_t kQuadSegments = 8u;

/// 三次贝塞尔固定细分数。
constexpr uint32_t kCubicSegments = 16u;

/// 四分之一圆弧的三次贝塞尔逼近系数（经典值 4/3·(√2−1)）。
constexpr float kArcKappa = 0.5522847498f;

/// 描边圆角接头的多边形分段数。
constexpr uint32_t kJoinSegments = 12u;

/// 描边圆角接头用的单位圆常量表（30° 的整数倍；**不用 libm**）。
const float kJoinCos[kJoinSegments] = {
    1.0f, 0.8660254037844387f, 0.5f, 0.0f, -0.8660254037844387f, -0.5f,
    -1.0f, -0.8660254037844387f, -0.5f, 0.0f, 0.8660254037844387f, 0.5f};
const float kJoinSin[kJoinSegments] = {
    0.0f, 0.5f, 0.8660254037844387f, 1.0f, 0.8660254037844387f, 0.5f,
    0.0f, -0.5f, -0.8660254037844387f, -1.0f, -0.8660254037844387f, -0.5f};

/// 追加一个点。
XgStatus appendPoint(XgRasterPathBuilder* b, float x, float y) {
    XgRasterScratch* s = b->scratch;
    XG_PROPAGATE(ensureArray(&s->pathPts, &s->pathPtCap, (b->ptCount + 1u) * 2u));
    s->pathPts[b->ptCount * 2u] = x;
    s->pathPts[b->ptCount * 2u + 1u] = y;
    ++b->ptCount;
    return XG_OK;
}

/// 追加一个子路径记录。
XgStatus appendContour(XgRasterPathBuilder* b, uint32_t first, bool closed) {
    XgRasterScratch* s = b->scratch;
    XG_PROPAGATE(ensureArray(&s->pathContour, &s->pathContourCap, b->contourCount + 1u));
    XG_PROPAGATE(ensureArray(&s->pathClosed, &s->pathClosedCap, b->contourCount + 1u));
    s->pathContour[b->contourCount] = first;
    s->pathClosed[b->contourCount] = closed ? 1u : 0u;
    ++b->contourCount;
    return XG_OK;
}

/// 标记最后一个子路径为闭合。
void markLastContourClosed(XgRasterPathBuilder* b) {
    if (b->contourCount == 0u) {
        return;
    }
    b->scratch->pathClosed[b->contourCount - 1u] = 1u;
}

/* ── 边表构建 ─────────────────────────────────────────────────────────────── */

/// 追加一条边（水平边对扫描线无贡献，直接丢弃）。
XgStatus appendEdge(XgRasterScratch* s, float x0, float y0, float x1, float y1) {
    if (y0 == y1) {
        return XG_OK;
    }
    XG_PROPAGATE(ensureArray(&s->edges, &s->edgeCap, s->edgeCount + 1u));
    XgRasterEdge* edge = &s->edges[s->edgeCount];
    if (y0 < y1) {
        edge->yMin = y0;
        edge->yMax = y1;
        edge->dir = 1;
        edge->x = x0;
        edge->dxdy = (x1 - x0) / (y1 - y0);
    } else {
        edge->yMin = y1;
        edge->yMax = y0;
        edge->dir = -1;
        edge->x = x1;
        edge->dxdy = (x0 - x1) / (y0 - y1);
    }
    ++s->edgeCount;
    return XG_OK;
}

/// 多边形有向面积（用于统一四边形绕向）。
float polygonSignedArea(const float* xs, const float* ys, uint32_t count) {
    float area = 0.0f;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint32_t j = (i + 1u) % count;
        area += xs[i] * ys[j] - xs[j] * ys[i];
    }
    return area * 0.5f;
}

/// 由路径视图构建边表（填充用：所有子路径隐式闭合）。
XgStatus buildFillEdges(const XgRasterPathView* path, XgRasterScratch* s) {
    s->edgeCount = 0u;
    for (uint32_t c = 0u; c < path->contourCount; ++c) {
        const uint32_t first = path->contourFirst[c];
        const uint32_t next = (c + 1u < path->contourCount) ? path->contourFirst[c + 1u]
                                                             : path->ptCount;
        const uint32_t count = next - first;
        if (count < 2u) {
            continue;
        }
        for (uint32_t i = 0u; i < count; ++i) {
            const uint32_t i0 = first + i;
            const uint32_t i1 = first + ((i + 1u) % count);
            XG_PROPAGATE(appendEdge(s, path->pts[i0 * 2u], path->pts[i0 * 2u + 1u],
                                    path->pts[i1 * 2u], path->pts[i1 * 2u + 1u]));
        }
    }
    return XG_OK;
}

/// 由路径视图构建描边边表。
/// 每条线段生成一个外扩四边形，每个连接点生成一个圆形接头；四边形与接头的
/// 绕向统一后，非零环绕规则即可把重叠部分并成一条描边带。
XgStatus buildStrokeEdges(const XgRasterPathView* path, float half, XgRasterScratch* s) {
    s->edgeCount = 0u;
    for (uint32_t c = 0u; c < path->contourCount; ++c) {
        const uint32_t first = path->contourFirst[c];
        const uint32_t next = (c + 1u < path->contourCount) ? path->contourFirst[c + 1u]
                                                             : path->ptCount;
        const uint32_t count = next - first;
        const bool closed = path->contourClosed[c] != 0u;
        if (count < 2u) {
            continue;
        }
        const uint32_t segCount = closed ? count : (count - 1u);
        for (uint32_t i = 0u; i < segCount; ++i) {
            const uint32_t i0 = first + i;
            const uint32_t i1 = first + ((i + 1u) % count);
            const float x0 = path->pts[i0 * 2u];
            const float y0 = path->pts[i0 * 2u + 1u];
            const float x1 = path->pts[i1 * 2u];
            const float y1 = path->pts[i1 * 2u + 1u];
            const float dx = x1 - x0;
            const float dy = y1 - y0;
            const float len = sqrtf(dx * dx + dy * dy);
            if (len <= 0.0f) {
                continue;
            }
            const float nx = (-dy / len) * half;
            const float ny = (dx / len) * half;
            float xs[4];
            float ys[4];
            xs[0] = x0 + nx; ys[0] = y0 + ny;
            xs[1] = x1 + nx; ys[1] = y1 + ny;
            xs[2] = x1 - nx; ys[2] = y1 - ny;
            xs[3] = x0 - nx; ys[3] = y0 - ny;
            if (polygonSignedArea(xs, ys, 4u) < 0.0f) {
                /* 统一绕向（正面积），否则四边形会互相"抵消"。
                 * ⚠ 必须**整体逆序**（0↔3、1↔2），只交换相邻两点会得到"蝴蝶结"
                 *   自交形状——那会让覆盖率算错（实测线带内部只有 25% 覆盖）。 */
                float tx = xs[0];
                float ty = ys[0];
                xs[0] = xs[3]; ys[0] = ys[3];
                xs[3] = tx;    ys[3] = ty;
                tx = xs[1];
                ty = ys[1];
                xs[1] = xs[2]; ys[1] = ys[2];
                xs[2] = tx;    ys[2] = ty;
            }
            for (uint32_t k = 0u; k < 4u; ++k) {
                const uint32_t k1 = (k + 1u) % 4u;
                XG_PROPAGATE(appendEdge(s, xs[k], ys[k], xs[k1], ys[k1]));
            }
            /* 圆形接头（覆盖线段之间的空隙）。**末端不加** ⇒ 平头端帽
             * （端帽样式属画笔参数，内部光核未暴露，按平头实现并在此说明）。 */
            const bool isTerminal = (!closed && (i + 1u == segCount));
            if (!isTerminal) {
                for (uint32_t k = 0u; k < kJoinSegments; ++k) {
                    const float jx = x1 + kJoinCos[k] * half;
                    const float jy = y1 + kJoinSin[k] * half;
                    const float jx1 = x1 + kJoinCos[(k + 1u) % kJoinSegments] * half;
                    const float jy1 = y1 + kJoinSin[(k + 1u) % kJoinSegments] * half;
                    XG_PROPAGATE(appendEdge(s, jx, jy, jx1, jy1));
                }
            }
        }
    }
    return XG_OK;
}

/* ── 覆盖率计算 ───────────────────────────────────────────────────────────── */

/// 交点按 X 升序排序（插入排序：规模小，且**稳定**⇒ 逐位可复现）。
void sortCrossings(XgRasterCrossing* crossings, uint32_t count) {
    for (uint32_t i = 1u; i < count; ++i) {
        const XgRasterCrossing key = crossings[i];
        uint32_t j = i;
        while (j > 0u && crossings[j - 1u].x > key.x) {
            crossings[j] = crossings[j - 1u];
            --j;
        }
        crossings[j] = key;
    }
}

/// 把一段水平覆盖区间累加进覆盖率累加器（X 方向解析覆盖）。
void accumulateSpan(XgRasterScratch* s, float xa, float xb, int32_t colBegin, int32_t colEnd) {
    if (xb <= xa) {
        return;
    }
    int32_t px = floorToInt(xa);
    const int32_t pxEnd = ceilToInt(xb);
    while (px < pxEnd) {
        const float lo = static_cast<float>(px);
        const float hi = static_cast<float>(px + 1);
        const float a = (xa > lo) ? xa : lo;
        const float b = (xb < hi) ? xb : hi;
        if (px >= colBegin && px < colEnd && b > a) {
            const uint32_t add = static_cast<uint32_t>((b - a) * 256.0f + 0.5f);
            s->coverage[px] += add;
        }
        ++px;
    }
}

/// 计算某一像素行的覆盖率（4 条子扫描线 × X 解析覆盖）。
XgStatus computeRowCoverage(XgRasterScratch* s, bool evenOdd, int32_t y,
                             int32_t colBegin, int32_t colEnd) {
    const uint32_t len = static_cast<uint32_t>(colEnd - colBegin);
    const uint32_t base = static_cast<uint32_t>(colBegin);
    memset(&s->coverage[base], 0, sizeof(uint32_t) * len);
    for (uint32_t k = 0u; k < 4u; ++k) {
        const float subY = static_cast<float>(y) + (static_cast<float>(k) + 0.5f) * 0.25f;
        uint32_t crossCount = 0u;
        for (uint32_t i = 0u; i < s->edgeCount; ++i) {
            const XgRasterEdge* edge = &s->edges[i];
            if (subY < edge->yMin || subY >= edge->yMax) {
                continue;
            }
            const float x = edge->x + edge->dxdy * (subY - edge->yMin);
            s->crossings[crossCount].x = x;
            s->crossings[crossCount].dir = edge->dir;
            ++crossCount;
        }
        sortCrossings(s->crossings, crossCount);
        int32_t winding = 0;
        for (uint32_t i = 0u; i + 1u < crossCount; ++i) {
            winding += s->crossings[i].dir;
            const bool covered = evenOdd ? ((i % 2u) == 0u) : (winding != 0);
            if (!covered) {
                continue;
            }
            accumulateSpan(s, s->crossings[i].x, s->crossings[i + 1u].x, colBegin, colEnd);
        }
    }
    for (uint32_t i = 0u; i < len; ++i) {
        const uint32_t cov = s->coverage[base + i] >> 2;
        s->alpha[base + i] = XgRaster_CatchOverflow(static_cast<uint16_t>(cov));
    }
    return XG_OK;
}

/// 把一行覆盖率按游程编码写入工作缓冲并混合到目标。
/// 编码格式：(覆盖长度, 间隙长度) 对序列，以 0 终止——覆盖与间隙长度之和
/// 恒等于本行的覆盖范围宽度（CPURaster.h 的覆盖缓冲不变式）。
XgStatus blitRow(XgPixmap* target, XgRasterScratch* s, const XgRasterPaint* paint,
                  XgBlendMode blend, const XgClipEntry* clip, int32_t y,
                  int32_t colBegin, int32_t colEnd, XgRasterStats* stats) {
    const uint32_t len = static_cast<uint32_t>(colEnd - colBegin);
    const uint32_t base = static_cast<uint32_t>(colBegin);
    XG_PROPAGATE(ensureArray(&s->runs, &s->runsCap, len + 2u));

    int32_t clipBegin = colBegin;
    int32_t clipEnd = colEnd;
    if (clip != nullptr && clip->kind == XG_CLIP_RECT) {
        clipBegin = clampInt(clip->rect.origin.x, colBegin, colEnd);
        clipEnd = clampInt(clip->rect.origin.x + clip->rect.size.width, colBegin, colEnd);
    }

    uint32_t out = 0u;
    uint32_t pos = 0u;
    /* 首个覆盖段相对 colBegin 的偏移。
     * ⚠ 游程编码只存 (覆盖长度, 间隙长度) 的**相对量**，**不含行首空隙**——
     *   编码的总和恒等于"本行覆盖范围宽度"（覆盖缓冲不变式），所以混合时
     *   **必须**从首个覆盖像素起步，不能从 colBegin 起步。
     *   否则整行覆盖会左移「首个覆盖像素的偏移」：形状被整体搬走，且行尾
     *   的覆盖被截断（实测：圆的填充只剩左缘 4px、三角描边只剩顶端短钩）。 */
    uint32_t firstStart = 0u;
    while (pos < len) {
        while (pos < len && s->alpha[base + pos] == 0u) {
            ++pos;
        }
        if (pos >= len) {
            break;
        }
        if (out == 0u) {
            firstStart = pos;
        }
        const uint32_t start = pos;
        while (pos < len && s->alpha[base + pos] != 0u) {
            ++pos;
        }
        const uint32_t runLen = pos - start;
        uint32_t gap = 0u;
        uint32_t scan = pos;
        while (scan < len && s->alpha[base + scan] == 0u) {
            ++gap;
            ++scan;
        }
        s->runs[out] = static_cast<uint16_t>(runLen);
        s->runs[out + 1u] = static_cast<uint16_t>(gap);
        out += 2u;
        pos = scan;
    }
    s->runs[out] = 0u;  /* 终止符 */

    /* 按游程混合（起点 = 首个覆盖像素，见 firstStart 处的说明）。 */
    uint32_t idx = 0u;
    uint32_t x = static_cast<uint32_t>(colBegin) + firstStart;
    while (idx < out) {
        const uint32_t runLen = s->runs[idx];
        const uint32_t gap = s->runs[idx + 1u];
        for (uint32_t i = 0u; i < runLen; ++i) {
            const int32_t px = static_cast<int32_t>(x + i);
            if (px < clipBegin || px >= clipEnd) {
                continue;
            }
            const uint8_t cov = s->alpha[px];
            if (cov == 0u) {
                continue;
            }
            XgRasterColor paintColor = paint->color;
            if (paint->gradient != nullptr) {
                XG_PROPAGATE(XgRaster_GradientColor(paint->gradient,
                                                    static_cast<float>(px) + 0.5f,
                                                    static_cast<float>(y) + 0.5f, &paintColor));
            }
            const XgRasterColor src = scaleColor(paintColor, cov);
            const XgRasterColor dst = readPixel(target, px, y);
            XgRasterColor blended;
            blendInto(blend, src, dst, &blended);
            writePixel(target, px, y, blended);
            if (stats != nullptr) {
                ++stats->blendedPixels;
            }
        }
        if (stats != nullptr) {
            ++stats->spanCount;
        }
        x += runLen + gap;
        idx += 2u;
    }
    if (stats != nullptr) {
        stats->pixelCount += static_cast<int64_t>(len);
    }
    return XG_OK;
}

/// 计算路径包围盒（设备空间）。
void pathBounds(const XgRasterPathView* path, float* minX, float* minY, float* maxX, float* maxY) {
    float x0 = path->pts[0];
    float y0 = path->pts[1];
    float x1 = x0;
    float y1 = y0;
    for (uint32_t i = 1u; i < path->ptCount; ++i) {
        const float x = path->pts[i * 2u];
        const float y = path->pts[i * 2u + 1u];
        if (x < x0) { x0 = x; }
        if (x > x1) { x1 = x; }
        if (y < y0) { y0 = y; }
        if (y > y1) { y1 = y; }
    }
    *minX = x0;
    *minY = y0;
    *maxX = x1;
    *maxY = y1;
}

/// 准备一行的覆盖率与混合所需的缓冲（覆盖率/alpha 按目标宽度分配）。
XgStatus prepareRowBuffers(XgRasterScratch* s, const XgPixmap* target) {
    const uint32_t width = static_cast<uint32_t>(target->width);
    XG_PROPAGATE(ensureArray(&s->coverage, &s->coverageCap, width));
    XG_PROPAGATE(ensureArray(&s->alpha, &s->alphaCap, width));
    return XG_OK;
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 *  内部光栅内核
 * ═════════════════════════════════════════════════════════════════════════ */

uint8_t XgRaster_CatchOverflow(uint16_t a) {
    return static_cast<uint8_t>(a - (a >> 8));
}

XgStatus XgRasterScratch_Init(XgRasterScratch* s) {
    if (s == nullptr) {
        return XG_BAD_PARAM;
    }
    memset(s, 0, sizeof(*s));
    return XG_OK;
}

void XgRasterScratch_Release(XgRasterScratch* s) {
    if (s == nullptr) {
        return;
    }
    XgMem_Free(s->edges);
    XgMem_Free(s->crossings);
    XgMem_Free(s->coverage);
    XgMem_Free(s->alpha);
    XgMem_Free(s->runs);
    XgMem_Free(s->pathPts);
    XgMem_Free(s->pathContour);
    XgMem_Free(s->pathClosed);
    memset(s, 0, sizeof(*s));
}

XgStatus XgRasterPathBuilder_Init(XgRasterPathBuilder* b, XgRasterScratch* scratch,
                                   uint32_t pointCapacity) {
    if (b == nullptr || scratch == nullptr || pointCapacity == 0u) {
        return XG_BAD_PARAM;
    }
    b->scratch = scratch;
    b->ptCount = 0u;
    b->contourCount = 0u;
    b->hasCurrent = false;
    XG_PROPAGATE(ensureArray(&scratch->pathPts, &scratch->pathPtCap, pointCapacity * 2u));
    XG_PROPAGATE(ensureArray(&scratch->pathContour, &scratch->pathContourCap, 8u));
    XG_PROPAGATE(ensureArray(&scratch->pathClosed, &scratch->pathClosedCap, 8u));
    return XG_OK;
}

XgStatus XgRasterPathBuilder_MoveTo(XgRasterPathBuilder* b, float x, float y) {
    if (b == nullptr || b->scratch == nullptr) {
        return XG_BAD_PARAM;
    }
    if (b->hasCurrent) {
        /* 上一条子路径未闭合 ⇒ 补一条隐式 LINE 回起点（Path.h 的语义）。 */
        markLastContourClosed(b);
        b->hasCurrent = false;
    }
    const uint32_t first = b->ptCount;
    XG_PROPAGATE(appendPoint(b, x, y));
    XG_PROPAGATE(appendContour(b, first, false));
    b->hasCurrent = true;
    return XG_OK;
}

XgStatus XgRasterPathBuilder_LineTo(XgRasterPathBuilder* b, float x, float y) {
    if (b == nullptr || b->scratch == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!b->hasCurrent) {
        return XG_DRAW_EMPTY_PATH;
    }
    XG_PROPAGATE(appendPoint(b, x, y));
    return XG_OK;
}

XgStatus XgRasterPathBuilder_QuadTo(XgRasterPathBuilder* b, float cx, float cy, float x, float y) {
    if (b == nullptr || b->scratch == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!b->hasCurrent) {
        return XG_DRAW_EMPTY_PATH;
    }
    const uint32_t base = b->ptCount;
    const float x0 = b->scratch->pathPts[(base - 1u) * 2u];
    const float y0 = b->scratch->pathPts[(base - 1u) * 2u + 1u];
    for (uint32_t i = 1u; i <= kQuadSegments; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kQuadSegments);
        const float mt = 1.0f - t;
        const float px = mt * mt * x0 + 2.0f * mt * t * cx + t * t * x;
        const float py = mt * mt * y0 + 2.0f * mt * t * cy + t * t * y;
        XG_PROPAGATE(appendPoint(b, px, py));
    }
    return XG_OK;
}

XgStatus XgRasterPathBuilder_CubicTo(XgRasterPathBuilder* b, float c1x, float c1y,
                                      float c2x, float c2y, float x, float y) {
    if (b == nullptr || b->scratch == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!b->hasCurrent) {
        return XG_DRAW_EMPTY_PATH;
    }
    const uint32_t base = b->ptCount;
    const float x0 = b->scratch->pathPts[(base - 1u) * 2u];
    const float y0 = b->scratch->pathPts[(base - 1u) * 2u + 1u];
    for (uint32_t i = 1u; i <= kCubicSegments; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kCubicSegments);
        const float mt = 1.0f - t;
        const float a = mt * mt * mt;
        const float bb = 3.0f * mt * mt * t;
        const float cc = 3.0f * mt * t * t;
        const float d = t * t * t;
        const float px = a * x0 + bb * c1x + cc * c2x + d * x;
        const float py = a * y0 + bb * c1y + cc * c2y + d * y;
        XG_PROPAGATE(appendPoint(b, px, py));
    }
    return XG_OK;
}

XgStatus XgRasterPathBuilder_Close(XgRasterPathBuilder* b) {
    if (b == nullptr || b->scratch == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!b->hasCurrent) {
        return XG_DRAW_EMPTY_PATH;
    }
    markLastContourClosed(b);
    b->hasCurrent = false;
    return XG_OK;
}

XgStatus XgRasterPathBuilder_AddRect(XgRasterPathBuilder* b, float x, float y, float w, float h) {
    if (b == nullptr || b->scratch == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(XgRasterPathBuilder_MoveTo(b, x, y));
    XG_PROPAGATE(XgRasterPathBuilder_LineTo(b, x + w, y));
    XG_PROPAGATE(XgRasterPathBuilder_LineTo(b, x + w, y + h));
    XG_PROPAGATE(XgRasterPathBuilder_LineTo(b, x, y + h));
    return XgRasterPathBuilder_Close(b);
}

XgStatus XgRasterPathBuilder_AddRoundedRect(XgRasterPathBuilder* b, float x, float y,
                                             float w, float h, float rx, float ry) {
    if (b == nullptr || b->scratch == nullptr) {
        return XG_BAD_PARAM;
    }
    if (rx <= 0.0f || ry <= 0.0f) {
        return XgRasterPathBuilder_AddRect(b, x, y, w, h);
    }
    if (rx * 2.0f > w) {
        rx = w * 0.5f;
    }
    if (ry * 2.0f > h) {
        ry = h * 0.5f;
    }
    XG_PROPAGATE(XgRasterPathBuilder_MoveTo(b, x + rx, y));
    XG_PROPAGATE(XgRasterPathBuilder_LineTo(b, x + w - rx, y));
    XG_PROPAGATE(XgRasterPathBuilder_CubicTo(b,
        x + w - rx + kArcKappa * rx, y,
        x + w, y + ry - kArcKappa * ry,
        x + w, y + ry));
    XG_PROPAGATE(XgRasterPathBuilder_LineTo(b, x + w, y + h - ry));
    XG_PROPAGATE(XgRasterPathBuilder_CubicTo(b,
        x + w, y + h - ry + kArcKappa * ry,
        x + w - rx + kArcKappa * rx, y + h,
        x + w - rx, y + h));
    XG_PROPAGATE(XgRasterPathBuilder_LineTo(b, x + rx, y + h));
    XG_PROPAGATE(XgRasterPathBuilder_CubicTo(b,
        x + rx - kArcKappa * rx, y + h,
        x, y + h - ry + kArcKappa * ry,
        x, y + h - ry));
    XG_PROPAGATE(XgRasterPathBuilder_LineTo(b, x, y + ry));
    XG_PROPAGATE(XgRasterPathBuilder_CubicTo(b,
        x, y + ry - kArcKappa * ry,
        x + rx - kArcKappa * rx, y,
        x + rx, y));
    return XgRasterPathBuilder_Close(b);
}

XgStatus XgRasterPathBuilder_Finish(XgRasterPathBuilder* b, XgRasterPathView* out) {
    if (b == nullptr || out == nullptr || b->scratch == nullptr) {
        return XG_BAD_PARAM;
    }
    out->pts = b->scratch->pathPts;
    out->ptCount = b->ptCount;
    out->contourFirst = b->scratch->pathContour;
    out->contourClosed = b->scratch->pathClosed;
    out->contourCount = b->contourCount;
    out->evenOdd = false;
    return XG_OK;
}

XgStatus XgRaster_GradientColor(const XgRasterGradient* g, float x, float y, XgRasterColor* out) {
    if (g == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (g->stopCount < 2u || g->stopPos == nullptr || g->stopColor == nullptr) {
        return XG_BAD_PARAM;
    }
    const float dx = g->x1 - g->x0;
    const float dy = g->y1 - g->y0;
    const float len2 = dx * dx + dy * dy;
    if (len2 <= 0.0f) {
        return XG_DRAW_DEGENERATE;
    }
    float t = ((x - g->x0) * dx + (y - g->y0) * dy) / len2;
    /* PAD 扩展（默认）：超出 [0,1] 钳位到端点色。 */
    t = clamp01(t);

    uint32_t i = 0u;
    while (i + 1u < g->stopCount && g->stopPos[i + 1u] < t) {
        ++i;
    }
    const float p0 = g->stopPos[i];
    const float p1 = g->stopPos[i + 1u];
    float local = 0.0f;
    if (p1 > p0) {
        local = (t - p0) / (p1 - p0);
    }
    local = clamp01(local);

    const XgRasterColor c0 = g->stopColor[i];
    const XgRasterColor c1 = g->stopColor[i + 1u];
    const float ch0[3] = {static_cast<float>(c0.r), static_cast<float>(c0.g),
                          static_cast<float>(c0.b)};
    const float ch1[3] = {static_cast<float>(c1.r), static_cast<float>(c1.g),
                          static_cast<float>(c1.b)};
    uint8_t rgb[3];
    for (uint32_t k = 0u; k < 3u; ++k) {
        const float v = ch0[k] + (ch1[k] - ch0[k]) * local;
        rgb[k] = clampByte(static_cast<int32_t>(v + 0.5f));
    }
    const float alphaF = static_cast<float>(c0.a) +
                         (static_cast<float>(c1.a) - static_cast<float>(c0.a)) * local;
    const uint8_t alpha = clampByte(static_cast<int32_t>(alphaF + 0.5f));
    out->a = alpha;
    /* 停靠点颜色是**直通**的 ⇒ 求值后统一预乘。 */
    out->r = static_cast<uint8_t>((static_cast<int32_t>(rgb[0]) * alpha + 127) / 255);
    out->g = static_cast<uint8_t>((static_cast<int32_t>(rgb[1]) * alpha + 127) / 255);
    out->b = static_cast<uint8_t>((static_cast<int32_t>(rgb[2]) * alpha + 127) / 255);
    return XG_OK;
}

XgStatus XgRaster_BlendPixel(XgBlendMode mode, XgRasterColor src, XgRasterColor dst,
                             XgRasterColor* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (mode >= XG_BLEND_COUNT) {
        return XG_BAD_PARAM;
    }
    blendInto(mode, src, dst, out);
    return XG_OK;
}

XgStatus XgRaster_BlitSpanColor(XgPixmap* target, int32_t x, int32_t y, uint32_t width,
                                 const uint8_t* alpha, const XgRasterPaint* paint,
                                 XgBlendMode blend, const XgClipEntry* clip,
                                 XgRasterScratch* scratch) {
    if (target == nullptr || alpha == nullptr || paint == nullptr || scratch == nullptr) {
        return XG_BAD_PARAM;
    }
    if (width == 0u) {
        return XG_OK;
    }
    if (!formatSupported(target->format)) {
        return XG_UNSUPPORTED;
    }
    int32_t clipBegin = 0;
    int32_t clipEnd = target->width;
    if (clip != nullptr && clip->kind == XG_CLIP_RECT) {
        clipBegin = clip->rect.origin.x;
        clipEnd = clip->rect.origin.x + clip->rect.size.width;
    } else if (clip != nullptr && clip->kind != XG_CLIP_NONE) {
        return XG_UNSUPPORTED;
    }
    for (uint32_t i = 0u; i < width; ++i) {
        const int32_t px = x + static_cast<int32_t>(i);
        if (px < clipBegin || px >= clipEnd) {
            continue;
        }
        if (px < 0 || px >= target->width || y < 0 || y >= target->height) {
            continue;
        }
        const uint8_t cov = alpha[i];
        if (cov == 0u) {
            continue;
        }
        XgRasterColor base = paint->color;
        if (paint->gradient != nullptr) {
            XG_PROPAGATE(XgRaster_GradientColor(paint->gradient,
                                                static_cast<float>(px) + 0.5f,
                                                static_cast<float>(y) + 0.5f, &base));
        }
        const XgRasterColor src = scaleColor(base, cov);
        const XgRasterColor dst = readPixel(target, px, y);
        XgRasterColor blended;
        blendInto(blend, src, dst, &blended);
        writePixel(target, px, y, blended);
    }
    return XG_OK;
}

XgStatus XgRaster_FillRect(XgPixmap* target, const XgRectI* rect, const XgRasterPaint* paint,
                            XgBlendMode blend, const XgClipEntry* clip,
                            XgRasterScratch* scratch, XgRasterStats* stats) {
    if (target == nullptr || rect == nullptr || paint == nullptr || scratch == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!formatSupported(target->format)) {
        return XG_UNSUPPORTED;
    }
    int32_t x0 = rect->origin.x;
    int32_t y0 = rect->origin.y;
    int32_t x1 = x0 + rect->size.width;
    int32_t y1 = y0 + rect->size.height;
    if (clip != nullptr && clip->kind == XG_CLIP_RECT) {
        x0 = clampInt(x0, clip->rect.origin.x, clip->rect.origin.x + clip->rect.size.width);
        x1 = clampInt(x1, clip->rect.origin.x, clip->rect.origin.x + clip->rect.size.width);
        y0 = clampInt(y0, clip->rect.origin.y, clip->rect.origin.y + clip->rect.size.height);
        y1 = clampInt(y1, clip->rect.origin.y, clip->rect.origin.y + clip->rect.size.height);
    } else if (clip != nullptr && clip->kind != XG_CLIP_NONE) {
        return XG_UNSUPPORTED;
    }
    x0 = clampInt(x0, 0, target->width);
    x1 = clampInt(x1, 0, target->width);
    y0 = clampInt(y0, 0, target->height);
    y1 = clampInt(y1, 0, target->height);
    for (int32_t y = y0; y < y1; ++y) {
        for (int32_t x = x0; x < x1; ++x) {
            XgRasterColor base = paint->color;
            if (paint->gradient != nullptr) {
                XG_PROPAGATE(XgRaster_GradientColor(paint->gradient,
                                                    static_cast<float>(x) + 0.5f,
                                                    static_cast<float>(y) + 0.5f, &base));
            }
            const XgRasterColor src = base;
            const XgRasterColor dst = readPixel(target, x, y);
            XgRasterColor blended;
            blendInto(blend, src, dst, &blended);
            writePixel(target, x, y, blended);
            if (stats != nullptr) {
                ++stats->blendedPixels;
            }
        }
    }
    if (stats != nullptr) {
        stats->pixelCount += static_cast<int64_t>(x1 - x0) * static_cast<int64_t>(y1 - y0);
    }
    return XG_OK;
}

XgStatus XgRaster_FillPath(XgPixmap* target, const XgRasterPathView* path,
                            const XgRasterPaint* paint, XgBlendMode blend,
                            const XgClipEntry* clip, XgRasterScratch* scratch,
                            XgRasterStats* stats) {
    if (target == nullptr || path == nullptr || paint == nullptr || scratch == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!formatSupported(target->format)) {
        return XG_UNSUPPORTED;
    }
    if (path->ptCount == 0u || path->contourCount == 0u) {
        return XG_OK;
    }
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;
    pathBounds(path, &minX, &minY, &maxX, &maxY);

    int32_t rowBegin = clampInt(ceilToInt(minY), 0, target->height);
    int32_t rowEnd = clampInt(ceilToInt(maxY), 0, target->height);
    int32_t colBegin = clampInt(ceilToInt(minX), 0, target->width);
    int32_t colEnd = clampInt(ceilToInt(maxX), 0, target->width);
    if (clip != nullptr && clip->kind == XG_CLIP_RECT) {
        colBegin = clampInt(colBegin, clip->rect.origin.x,
                             clip->rect.origin.x + clip->rect.size.width);
        colEnd = clampInt(colEnd, clip->rect.origin.x,
                          clip->rect.origin.x + clip->rect.size.width);
        rowBegin = clampInt(rowBegin, clip->rect.origin.y,
                             clip->rect.origin.y + clip->rect.size.height);
        rowEnd = clampInt(rowEnd, clip->rect.origin.y,
                          clip->rect.origin.y + clip->rect.size.height);
    } else if (clip != nullptr && clip->kind != XG_CLIP_NONE) {
        return XG_UNSUPPORTED;
    }
    if (rowBegin >= rowEnd || colBegin >= colEnd) {
        return XG_OK;
    }

    XG_PROPAGATE(buildFillEdges(path, scratch));
    XG_PROPAGATE(prepareRowBuffers(scratch, target));
    XG_PROPAGATE(ensureArray(&scratch->crossings, &scratch->crossCap, scratch->edgeCount + 1u));

    for (int32_t y = rowBegin; y < rowEnd; ++y) {
        XG_PROPAGATE(computeRowCoverage(scratch, path->evenOdd, y, colBegin, colEnd));
        XG_PROPAGATE(blitRow(target, scratch, paint, blend, clip, y, colBegin, colEnd, stats));
    }
    return XG_OK;
}

XgStatus XgRaster_StrokePath(XgPixmap* target, const XgRasterPathView* path, float width,
                              const XgRasterPaint* paint, XgBlendMode blend,
                              const XgClipEntry* clip, XgRasterScratch* scratch,
                              XgRasterStats* stats) {
    if (target == nullptr || path == nullptr || paint == nullptr || scratch == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!formatSupported(target->format)) {
        return XG_UNSUPPORTED;
    }
    if (width <= 0.0f || path->ptCount == 0u || path->contourCount == 0u) {
        return XG_OK;
    }
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;
    pathBounds(path, &minX, &minY, &maxX, &maxY);
    const float half = width * 0.5f;

    int32_t rowBegin = clampInt(ceilToInt(minY - half), 0, target->height);
    int32_t rowEnd = clampInt(ceilToInt(maxY + half), 0, target->height);
    int32_t colBegin = clampInt(ceilToInt(minX - half), 0, target->width);
    int32_t colEnd = clampInt(ceilToInt(maxX + half), 0, target->width);
    if (clip != nullptr && clip->kind == XG_CLIP_RECT) {
        colBegin = clampInt(colBegin, clip->rect.origin.x,
                             clip->rect.origin.x + clip->rect.size.width);
        colEnd = clampInt(colEnd, clip->rect.origin.x,
                          clip->rect.origin.x + clip->rect.size.width);
        rowBegin = clampInt(rowBegin, clip->rect.origin.y,
                             clip->rect.origin.y + clip->rect.size.height);
        rowEnd = clampInt(rowEnd, clip->rect.origin.y,
                          clip->rect.origin.y + clip->rect.size.height);
    } else if (clip != nullptr && clip->kind != XG_CLIP_NONE) {
        return XG_UNSUPPORTED;
    }
    if (rowBegin >= rowEnd || colBegin >= colEnd) {
        return XG_OK;
    }

    XG_PROPAGATE(buildStrokeEdges(path, half, scratch));
    XG_PROPAGATE(prepareRowBuffers(scratch, target));
    XG_PROPAGATE(ensureArray(&scratch->crossings, &scratch->crossCap, scratch->edgeCount + 1u));

    for (int32_t y = rowBegin; y < rowEnd; ++y) {
        XG_PROPAGATE(computeRowCoverage(scratch, false, y, colBegin, colEnd));
        XG_PROPAGATE(blitRow(target, scratch, paint, blend, clip, y, colBegin, colEnd, stats));
    }
    return XG_OK;
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  公共 API：覆盖缓冲与命令流光栅
 * ═════════════════════════════════════════════════════════════════════════ */

namespace {

/// 由公共路径构造内部展平路径（遍历 verb 流与平行点数组）。
XgStatus buildPathFromXPath(const XgPath* path, XgRasterPathBuilder* builder) {
    uint32_t segCount = 0u;
    XG_PROPAGATE(XgPath_AskSegmentCount(path, &segCount));
    uint32_t pointIndex = 0u;
    for (uint32_t s = 0u; s < segCount; ++s) {
        XgPathVerb verb = XG_PATH_VERB_MOVE;
        uint32_t count = 0u;
        XG_PROPAGATE(XgPath_AskSegment(path, s, &verb, &count));
        switch (verb) {
        case XG_PATH_VERB_MOVE: {
            if (count < 1u) {
                break;
            }
            XgPointF point;
            XG_PROPAGATE(XgPath_AskPoint(path, pointIndex, &point));
            XG_PROPAGATE(XgRasterPathBuilder_MoveTo(builder, point.x, point.y));
            pointIndex += count;
            break;
        }
        case XG_PATH_VERB_LINE: {
            for (uint32_t i = 0u; i < count; ++i) {
                XgPointF point;
                XG_PROPAGATE(XgPath_AskPoint(path, pointIndex, &point));
                XG_PROPAGATE(XgRasterPathBuilder_LineTo(builder, point.x, point.y));
                ++pointIndex;
            }
            break;
        }
        case XG_PATH_VERB_QUAD: {
            if (count < 2u) {
                break;
            }
            XgPointF control;
            XgPointF point;
            XG_PROPAGATE(XgPath_AskPoint(path, pointIndex, &control));
            XG_PROPAGATE(XgPath_AskPoint(path, pointIndex + 1u, &point));
            XG_PROPAGATE(XgRasterPathBuilder_QuadTo(builder, control.x, control.y,
                                                    point.x, point.y));
            pointIndex += count;
            break;
        }
        case XG_PATH_VERB_CUBIC: {
            if (count < 3u) {
                break;
            }
            XgPointF c1;
            XgPointF c2;
            XgPointF point;
            XG_PROPAGATE(XgPath_AskPoint(path, pointIndex, &c1));
            XG_PROPAGATE(XgPath_AskPoint(path, pointIndex + 1u, &c2));
            XG_PROPAGATE(XgPath_AskPoint(path, pointIndex + 2u, &point));
            XG_PROPAGATE(XgRasterPathBuilder_CubicTo(builder, c1.x, c1.y, c2.x, c2.y,
                                                      point.x, point.y));
            pointIndex += count;
            break;
        }
        case XG_PATH_VERB_CLOSE: {
            XG_PROPAGATE(XgRasterPathBuilder_Close(builder));
            break;
        }
        default:
            break;
        }
    }
    return XG_OK;
}

/// 状态栈深度上限（与 PaintSink 的状态栈语义一致）。
constexpr uint32_t kMaxStateDepth = 32u;

/// 合成层栈深度上限。
constexpr uint32_t kMaxLayerDepth = XG_PAINT_MAX_LAYERS;

/// 把状态的全局不透明度折算进填充源的 alpha（不透明度是**乘法**语义：
/// opacity=0 ⇒ 完全透明，opacity=1 ⇒ 不变）。
void applyStateOpacity(XgRasterPaint* paint, const XgPaintState* state) {
    if (paint == nullptr || state == nullptr) {
        return;
    }
    float opacity = state->opacity;
    if (opacity < 0.0f) {
        opacity = 0.0f;
    }
    if (opacity > 1.0f) {
        opacity = 1.0f;
    }
    if (opacity >= 1.0f) {
        return;
    }
    const uint8_t scaled = static_cast<uint8_t>(
        (static_cast<int32_t>(paint->color.a) * static_cast<int32_t>(opacity * 255.0f + 0.5f) +
         127) / 255);
    paint->color.a = scaled;
    paint->color.r = static_cast<uint8_t>((static_cast<int32_t>(paint->color.r) * scaled + 127) / 255);
    paint->color.g = static_cast<uint8_t>((static_cast<int32_t>(paint->color.g) * scaled + 127) / 255);
    paint->color.b = static_cast<uint8_t>((static_cast<int32_t>(paint->color.b) * scaled + 127) / 255);
}

/// 取当前生效的合成层裁剪（无层时返回 false）。
/// 合成层在 CPU 后端没有离屏目标，其包围盒退化为**裁剪**（同一份命令流在
/// GPU 后端则会走离屏 + 合成两条 pass）。
bool layerClipEntry(uint32_t layerDepth, const XgRectI* layerClips, XgClipEntry* out) {
    if (layerDepth == 0u || out == nullptr) {
        return false;
    }
    out->kind = XG_CLIP_RECT;
    out->reserved = 0u;
    out->rect = layerClips[layerDepth - 1u];
    out->refId = 0u;
    return true;
}

} // namespace

XgStatus XgAlphaRuns_Init(XgArena* arena, uint32_t width, XgAlphaRuns* runs) {
    if (arena == nullptr || runs == nullptr || width == 0u) {
        return XG_BAD_PARAM;
    }
    /* 布局：[魔数][分配宽度][runs(width+1)][alpha(width+1)]
     * 魔数与分配宽度放在**指针之前**，使 Reset 无需 Arena 也能知道容量
     * （公共结构体里没有容量字段，而 Arena 不支持单块释放）。 */
    const size_t total = 8u + sizeof(uint16_t) * static_cast<size_t>(width + 1u) +
                         static_cast<size_t>(width + 1u);
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(arena, total, &mem));
    uint8_t* base = static_cast<uint8_t*>(mem);
    uint32_t* header = reinterpret_cast<uint32_t*>(base);
    header[0] = 0x58475231u;  /* "XGR1"：魔数 */
    header[1] = width;
    uint16_t* runArray = reinterpret_cast<uint16_t*>(base + 8u);
    uint8_t* alphaArray = base + 8u + sizeof(uint16_t) * static_cast<size_t>(width + 1u);
    memset(runArray, 0, sizeof(uint16_t) * static_cast<size_t>(width + 1u));
    memset(alphaArray, 0, static_cast<size_t>(width + 1u));
    runs->runs = runArray;
    runs->alpha = alphaArray;
    runs->width = width;
    return XG_OK;
}

XgStatus XgAlphaRuns_Reset(XgAlphaRuns* runs, uint32_t width) {
    if (runs == nullptr || width == 0u) {
        return XG_BAD_PARAM;
    }
    if (runs->runs == nullptr || runs->alpha == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 容量在 Init 时确定（存放在指针之前的头部里），Reset 不得放大它。 */
    const uint8_t* base = reinterpret_cast<const uint8_t*>(runs->runs) - 8u;
    const uint32_t* header = reinterpret_cast<const uint32_t*>(base);
    if (header[0] != 0x58475231u) {
        return XG_BAD_PARAM;
    }
    if (width > header[1]) {
        return XG_RANGE;
    }
    memset(runs->runs, 0, sizeof(uint16_t) * static_cast<size_t>(width + 1u));
    memset(runs->alpha, 0, static_cast<size_t>(width + 1u));
    runs->width = width;
    return XG_OK;
}

XgStatus XgCpuRaster_BlitSpan(XgPixmap* target, int32_t x, int32_t y, uint32_t width,
                               const uint8_t* alpha, const XgBrush* brush,
                               XgBlendMode blend, const XgClipEntry* clip) {
    if (target == nullptr || alpha == nullptr || brush == nullptr) {
        return XG_BAD_PARAM;
    }
    if (width == 0u) {
        return XG_OK;
    }
    if (!formatSupported(target->format)) {
        return XG_UNSUPPORTED;
    }
    XgRasterPaint paint;
    memset(&paint, 0, sizeof(paint));
    /* 跨度的坐标已是设备空间 ⇒ 渐变轴按恒等变换处理（无用户→设备变换可用）。 */
    XgMatrix3 identity;
    (void)XgMatrix3_InitIdentity(&identity);
    XG_PROPAGATE(brushToPaint(brush, &paint, threadScratch(), &identity));
    return XgRaster_BlitSpanColor(target, x, y, width, alpha, &paint, blend, clip,
                                  threadScratch());
}

XgStatus XgCpuRaster_Rasterize(const XgPaintCmdStream* stream, XgPixmap* target,
                                XgRasterStats* stats) {
    if (stream == nullptr || target == nullptr) {
        return XG_BAD_PARAM;
    }
    if (stream->count > XG_PAINT_MAX_COMMANDS) {
        return XG_RENDER_COMMAND_LIMIT;
    }
    if (!formatSupported(target->format)) {
        return XG_UNSUPPORTED;
    }
    if (stats != nullptr) {
        memset(stats, 0, sizeof(*stats));
    }
    XgRasterScratch* scratch = threadScratch();

    XgPaintState states[kMaxStateDepth];
    bool clipUnresolvedStack[kMaxStateDepth];
    uint32_t depth = 0u;
    XgRectI layerClips[kMaxLayerDepth];
    uint32_t layerDepth = 0u;
    bool clipUnresolved = false;
    XgClipEntry clipEntry;
    memset(&clipEntry, 0, sizeof(clipEntry));

    for (uint32_t i = 0u; i < stream->count; ++i) {
        const XgPaintCmd* cmd = &stream->cmds[i];
        switch (cmd->type) {
        case XG_PAINT_CMD_PUSH_STATE: {
            if (depth >= kMaxStateDepth) {
                return XG_RENDER_COMMAND_LIMIT;
            }
            clipUnresolvedStack[depth] = clipUnresolved;
            states[depth] = cmd->payload.state;
            ++depth;
            /* 当前状态的裁剪不可解析 ⇒ 受其约束的命令一律跳过（宁可少画，
             * 不可画到裁剪之外——"裁剪是视觉效果"，画错比不画更糟）。 */
            clipUnresolved = (states[depth - 1u].clipId != 0u);
            if (clipUnresolved) {
                (void)XgDiag_Emit(XG_DIAG_WARN, XG_UNSUPPORTED,
                                  "raster: clip id cannot be resolved without a clip table",
                                  __FILE__, __LINE__);
            }
            break;
        }
        case XG_PAINT_CMD_POP_STATE: {
            if (depth == 0u) {
                return XG_RANGE;
            }
            --depth;
            clipUnresolved = clipUnresolvedStack[depth];
            break;
        }
        case XG_PAINT_CMD_SET_BLEND:
        case XG_PAINT_CMD_SET_CLIP:
        case XG_PAINT_CMD_SET_TRANSFORM: {
            if (depth > 0u) {
                /* 状态增量作用于当前状态；变换已在录制期烘焙进几何，
                 * 故 transform 在光栅期不参与计算（07 篇 §2.3）。 */
                states[depth - 1u] = cmd->payload.state;
                clipUnresolved = (states[depth - 1u].clipId != 0u);
                if (cmd->type == XG_PAINT_CMD_SET_CLIP && clipUnresolved) {
                    (void)XgDiag_Emit(XG_DIAG_WARN, XG_UNSUPPORTED,
                                      "raster: clip id cannot be resolved without a clip table",
                                      __FILE__, __LINE__);
                }
            }
            break;
        }
        case XG_PAINT_CMD_PUSH_LAYER: {
            if (layerDepth < kMaxLayerDepth) {
                const XgRectI bounds = cmd->payload.layer.bounds;
                if (layerDepth == 0u) {
                    layerClips[0] = bounds;
                } else {
                    const XgRectI prev = layerClips[layerDepth - 1u];
                    const int32_t x0 = (prev.origin.x > bounds.origin.x) ? prev.origin.x
                                                                          : bounds.origin.x;
                    const int32_t y0 = (prev.origin.y > bounds.origin.y) ? prev.origin.y
                                                                          : bounds.origin.y;
                    const int32_t px1 = prev.origin.x + prev.size.width;
                    const int32_t py1 = prev.origin.y + prev.size.height;
                    const int32_t bx1 = bounds.origin.x + bounds.size.width;
                    const int32_t by1 = bounds.origin.y + bounds.size.height;
                    const int32_t x1 = (px1 < bx1) ? px1 : bx1;
                    const int32_t y1 = (py1 < by1) ? py1 : by1;
                    layerClips[layerDepth] = XgRectI_Make(x0, y0, (x1 > x0) ? (x1 - x0) : 0,
                                                          (y1 > y0) ? (y1 - y0) : 0);
                }
                ++layerDepth;
            }
            break;
        }
        case XG_PAINT_CMD_POP_LAYER: {
            if (layerDepth > 0u) {
                --layerDepth;
            }
            break;
        }
        case XG_PAINT_CMD_FILL_RECT: {
            if (clipUnresolved) {
                break;
            }
            XgRasterPaint paint;
            memset(&paint, 0, sizeof(paint));
            XgMatrix3 toDevice = currentTransform(states, depth);
            XG_PROPAGATE(brushToPaint(cmd->payload.fillRect.brush, &paint, scratch, &toDevice));
            applyStateOpacity(&paint, depth > 0u ? &states[depth - 1u] : nullptr);
            const XgBlendMode blend = (depth > 0u)
                                          ? static_cast<XgBlendMode>(states[depth - 1u].blend)
                                          : XG_BLEND_SOURCE_OVER;
            const XgClipEntry* clip = layerClipEntry(layerDepth, layerClips, &clipEntry)
                                         ? &clipEntry
                                         : nullptr;
            XG_PROPAGATE(XgRaster_FillRect(target, &cmd->payload.fillRect.rect, &paint, blend,
                                           clip, scratch, stats));
            break;
        }
        case XG_PAINT_CMD_FILL_PATH:
        case XG_PAINT_CMD_STROKE_PATH: {
            if (clipUnresolved) {
                break;
            }
            const XgPath* path = (cmd->type == XG_PAINT_CMD_FILL_PATH)
                                     ? cmd->payload.fillPath.path
                                     : cmd->payload.strokePath.path;
            if (path == nullptr) {
                break;
            }
            XgRasterPathBuilder builder;
            XG_PROPAGATE(XgRasterPathBuilder_Init(&builder, scratch, 64u));
            XG_PROPAGATE(buildPathFromXPath(path, &builder));
            XgRasterPathView view;
            XG_PROPAGATE(XgRasterPathBuilder_Finish(&builder, &view));
            const XgBlendMode blend = (depth > 0u)
                                          ? static_cast<XgBlendMode>(states[depth - 1u].blend)
                                          : XG_BLEND_SOURCE_OVER;
            XgRasterPaint paint;
            memset(&paint, 0, sizeof(paint));
            const XgClipEntry* clip = layerClipEntry(layerDepth, layerClips, &clipEntry)
                                         ? &clipEntry
                                         : nullptr;
            if (cmd->type == XG_PAINT_CMD_FILL_PATH) {
                XgMatrix3 toDevice = currentTransform(states, depth);
                XG_PROPAGATE(brushToPaint(cmd->payload.fillPath.brush, &paint, scratch, &toDevice));
                applyStateOpacity(&paint, depth > 0u ? &states[depth - 1u] : nullptr);
                XG_PROPAGATE(XgRaster_FillPath(target, &view, &paint, blend, clip, scratch, stats));
            } else {
                XgMatrix3 toDevice = currentTransform(states, depth);
                XG_PROPAGATE(brushToPaint(cmd->payload.strokePath.brush, &paint, scratch, &toDevice));
                applyStateOpacity(&paint, depth > 0u ? &states[depth - 1u] : nullptr);
                float width = 1.0f;
                const XgPen* pen = cmd->payload.strokePath.pen;
                if (pen != nullptr) {
                    XG_PROPAGATE(XgPen_AskWidth(pen, &width));
                }
                XG_PROPAGATE(XgRaster_StrokePath(target, &view, width, &paint, blend, clip,
                                                 scratch, stats));
            }
            break;
        }
        case XG_PAINT_CMD_DRAW_IMAGE:
        case XG_PAINT_CMD_DRAW_IMAGE_N:
        case XG_PAINT_CMD_DRAW_GLYPHS: {
            /* 资源引用是句柄；Render 层没有"句柄 → 像素"的入口（L2 的图像
             * 对象表在别的层）。按"跳过而非失败"（07 篇 §2.4）跳过该命令并
             * 记诊断——整帧失败是灾难性的（用户看到整个界面消失）。 */
            (void)XgDiag_Emit(XG_DIAG_WARN, XG_UNSUPPORTED,
                              "raster: image/glyph resource cannot be resolved in the render layer",
                              __FILE__, __LINE__);
            break;
        }
        default:
            break;
        }
    }
    return XG_OK;
}
