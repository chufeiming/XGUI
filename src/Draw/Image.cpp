/*==============================================================================
 *  XGUI — 工业级 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Image.cpp
 *  模块:   draw（L2 绘制与几何） / image（图像解码、缩放与格式）
 *  职责:   图像格式/滤镜/纹理格式枚举、解码限额、解码器插件接口与缩放
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **限额检查严格按"字节 → 头部 → 像素数 → 单边 → 分配"的顺序前置**：一个
 *      声明 1e9×1e9 的图像文件只有几十 KB，字节限额拦不住，但按声明尺寸分配
 *      会直接耗尽内存（12 篇 §2.2）。本实现在任何按输入值决定的分配之前完成
 *      全部四项检查，故超限输入的 arena 用量不增长——这正是可断言的证据；且
 *      像素数必须用 64 位算：width×height 在 32 位下会溢出，溢出后的值恰好
 *      小于限额，于是"超限"被误判为"未超限"——这是防炸弹闸门最隐蔽的失效方式。
 *
 *      **解码器是可插拔的，核心零第三方依赖**：注册表是进程级的固定槽位数组
 *      （不做动态扩容——扩容会让已分发的实现指针失效），**新旧两套契约共用
 *      这一张表**（契约与注册表收敛在 src/Draw/Internal/Decoder.h）。内建实现
 *      BMP（无压缩、最小实现面）与 **PNG**（自研 inflate，零第三方依赖——实现
 *      收敛在 src/Draw/Image/PngCodec.cpp，全仓唯一）；JPEG 需要霍夫曼 + IDCT
 *      ⇒ **本波不实现**（属插件职责），探测到即报"格式不受支持"。宿主若自带
 *      同名格式的插件 ⇒ **插件优先于内建**（内建是最小兜底，不是天花板）。
 *      ⚠ 公共面旧回调 `XgImageDecoderDecode` 只拿到不透明的 `XgImageData*`
 *      （无输出缓冲、无 arena）⇒ 第三方**无法真正解出像素**（契约缺口，已登记）
 *      ⇒ 层内另立**完整契约**（新类型 + 新注册导出；公共面本轮冻结 ⇒ 需要的
 *      公共面见交付报告 §3）：插件拿到输入字节 + 限额 + **输出像素缓冲** +
 *      格式信息 + arena + 失败诊断。两套契约都写**直通（非预乘）RGBA8**，
 *      预乘由核心在导入侧统一完成（05 篇 §8.4）。缩放在线性空间进行——直接在
 *      sRGB 编码值上做高阶滤波会产生边缘过冲（亮边变暗），这是图像缩放的经典
 *      缺陷（05 篇 §5.3 的例外登记）。
 *
 *      **图像句柄是"生产者"，不是"接口降级"**（2026-10-21 补齐）：绘制管线是
 *      句柄 + 版本制（`XgPaintRef`：handle + version + kind，重放时逐个校验
 *      世代与版本，07 篇 §2.4）⇒ 控件若只持 `const XgImageData*`，就永远发不
 *      出可被渲染层解析的 DRAW_IMAGE 命令（像素永远落不了地）；而 `XgImage`
 *      句柄此前全仓无生产者 ⇒ 图像功能是空的。故本文件补上 `XgImage_Create` /
 *      `XgImage_Destroy` / `XgImage_AskData` 三个导出，实现落在层内句柄表
 *      （`src/Draw/Internal/ImageStore.{h,cpp}`，分区号 5，理由见该头文件）。
 *      所有权三态中本文件取"句柄借用像素"：句柄不拥有 `data` 的像素——像素由
 *      `data` 的 Arena 承载，Arena 必须活得比句柄久；句柄表只拥有槽位数组与
 *      空闲栈；版本号本批恒为 1（公共面没有内容替换接口 ⇒ 内容不可变 ⇒
 *      版本无需递增）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、core/handle、core/thread、draw/color、draw/rect、
 *          draw/image、draw/internal/imagestore、draw/internal/pngcodec
 *  导出:   XgImage_*
 *  不变量: 解码后像素总数 <= 限额；图像内容恒为预乘 alpha；
 *          图像尺寸 <= XG_IMAGE_DEFAULT_MAX_DIMENSION；
 *          图像句柄的版本号恒为 1（内容不可变）
 *  线程:   ctx-confined（一个图像同一时刻仅一个线程使用）；解码器注册表线程安全；
 *          图像**句柄** thread-affine（绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L2 绘制与几何真实实现）
 *      2026-10-21  rev2  补图像句柄生产者三个导出（Create/Destroy/AskData）
 *      2026-10-23  rev3  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *      2026-10-23  rev4  内建 PNG 解码器（实现收敛进 L2 的 src/Draw/Image/PngCodec.cpp；
 *                    宿主插件优先于内建；JPEG 仍属插件职责、本波不实现）
 *      2026-10-24  rev5  XgImage_Decode 的失败路径**不再写出参**（AGENTS §3.2
 *                    「失败不写出参」/ 01 篇 §6 出参语义表）
 *      2026-10-25  rev6  解码器注册表与**完整插件契约**收敛到层内
 *                    （src/Draw/Internal/Decoder.{h,cpp}）；内建 BMP/PNG 改走
 *                    新契约；预乘统一到导入侧；头部解析失败码按原样透传
 *============================================================================*/
#include "XGUI/Draw/Image.h"

#include <math.h>
#include <string.h>

#include "XGUI/XGUI.h"

#include "Draw/Internal/Decoder.h"
#include "Draw/Internal/Geometry.h"
#include "Draw/Internal/ImageStore.h"

namespace {

/// 过滤器核半径。
float filterRadius(XgFilter filter) {
    switch (filter) {
        case XG_FILTER_NEAREST:
            return 0.5f;
        case XG_FILTER_BILINEAR:
            return 1.0f;
        case XG_FILTER_MITCHELL:
            return 2.0f;
        case XG_FILTER_LANCZOS3:
            return 3.0f;
        default:
            return 1.0f;
    }
}

/// 过滤器核函数（归一化在调用处做）。
float filterKernel(XgFilter filter, float t) {
    const float x = fabsf(t);
    switch (filter) {
        case XG_FILTER_NEAREST:
            return (x <= 0.5f) ? 1.0f : 0.0f;
        case XG_FILTER_BILINEAR:
            return (x < 1.0f) ? (1.0f - x) : 0.0f;
        case XG_FILTER_MITCHELL: {
            /* Mitchell-Netravali，b = c = 1/3（05 篇 §8.3） */
            constexpr float a = 1.0f / 3.0f;
            constexpr float a2 = a + 2.0f;
            constexpr float a3 = a + 3.0f;
            if (x < 1.0f) {
                return a2 * x * x * x - a3 * x * x + 1.0f;
            }
            if (x < 2.0f) {
                return a * (x * x * x - 5.0f * x * x + 8.0f * x - 4.0f);
            }
            return 0.0f;
        }
        case XG_FILTER_LANCZOS3: {
            if (x >= 3.0f) {
                return 0.0f;
            }
            constexpr float pi = 3.14159265358979323846f;
            const float px = pi * x;
            if (x < 1e-6f) {
                return 1.0f;
            }
            return (sinf(px) / px) * (sinf(px / 3.0f) / (px / 3.0f));
        }
        default:
            return 0.0f;
    }
}

/// 源像素 → 直通 sRGB 字节 → 线性字节。
void sourceToLinear(const uint8_t* px, float out[3], float* alpha) {
    const uint8_t a = px[3];
    *alpha = static_cast<float>(a) / 255.0f;
    const uint8_t r = xgdraw::unpremulByte(px[0], a);
    const uint8_t g = xgdraw::unpremulByte(px[1], a);
    const uint8_t b = xgdraw::unpremulByte(px[2], a);
    out[0] = static_cast<float>(xgdraw::kSrgbToLinear[r]) / 255.0f;
    out[1] = static_cast<float>(xgdraw::kSrgbToLinear[g]) / 255.0f;
    out[2] = static_cast<float>(xgdraw::kSrgbToLinear[b]) / 255.0f;
}

/// 线性直通值 → 预乘 sRGB 字节。
void linearToDest(float linear[3], float alpha, uint8_t* dst) {
    int32_t ab = static_cast<int32_t>(floorf(alpha * 255.0f + 0.5f));
    if (ab < 0) {
        ab = 0;
    } else if (ab > 255) {
        ab = 255;
    }
    const uint8_t a8 = static_cast<uint8_t>(ab);
    for (int i = 0; i < 3; ++i) {
        float v = linear[i];
        if (!(v > 0.0f)) {
            v = 0.0f;
        } else if (v > 1.0f) {
            v = 1.0f;
        }
        int32_t lb = static_cast<int32_t>(floorf(v * 255.0f + 0.5f));
        if (lb < 0) {
            lb = 0;
        } else if (lb > 255) {
            lb = 255;
        }
        const uint8_t srgb = xgdraw::kLinearToSrgb[static_cast<uint8_t>(lb)];
        dst[i] = xgdraw::premulByte(srgb, a8);
    }
    dst[3] = a8;
}

/// 缩放（线性空间滤波）。
void resample(const uint8_t* src, int32_t srcStride, uint32_t srcW, uint32_t srcH, uint8_t* dst,
              int32_t dstStride, uint32_t dstW, uint32_t dstH, XgFilter filter) {
    const float scaleX = (dstW > 0) ? (static_cast<float>(srcW) / static_cast<float>(dstW)) : 1.0f;
    const float scaleY = (dstH > 0) ? (static_cast<float>(srcH) / static_cast<float>(dstH)) : 1.0f;
    /* 缩小方向放大支撑半径 = 预滤波（抗锯齿），放大方向半径不变 */
    const float radius = filterRadius(filter);
    /* 缩小方向放大支撑半径 = 预滤波（抗锯齿），放大方向半径不变；
     * NEAREST 例外——它必须真的是"取最近的一个像素"，否则缩小时会退化成盒滤波 */
    const bool nearest = (filter == XG_FILTER_NEAREST);
    const float radX = nearest ? radius : (radius * ((scaleX > 1.0f) ? scaleX : 1.0f));
    const float radY = nearest ? radius : (radius * ((scaleY > 1.0f) ? scaleY : 1.0f));

    for (uint32_t dy = 0; dy < dstH; ++dy) {
        uint8_t* dstRow = dst + static_cast<ptrdiff_t>(dy) * dstStride;
        /* 输出像素中心 → 源**索引**坐标（源像素 i 的中心在 i+0.5） */
        const float sy = (static_cast<float>(dy) + 0.5f) * scaleY - 0.5f;
        const int32_t y0 = static_cast<int32_t>(floorf(sy - radY));
        const int32_t y1 = static_cast<int32_t>(floorf(sy + radY));
        for (uint32_t dx = 0; dx < dstW; ++dx) {
            const float sx = (static_cast<float>(dx) + 0.5f) * scaleX - 0.5f;
            const int32_t x0 = static_cast<int32_t>(floorf(sx - radX));
            const int32_t x1 = static_cast<int32_t>(floorf(sx + radX));
            float sumW = 0.0f;
            float acc[3] = {0.0f, 0.0f, 0.0f};
            float accA = 0.0f;
            for (int32_t yy = y0; yy <= y1; ++yy) {
                const int32_t cy = (yy < 0) ? 0 : ((yy >= static_cast<int32_t>(srcH))
                                                        ? static_cast<int32_t>(srcH) - 1
                                                        : yy);
                const float wy = filterKernel(filter, (static_cast<float>(yy) - sy) /
                                                             ((scaleY > 1.0f) ? scaleY : 1.0f));
                if (wy == 0.0f) {
                    continue;
                }
                const uint8_t* srcRow = src + static_cast<ptrdiff_t>(cy) * srcStride;
                for (int32_t xx = x0; xx <= x1; ++xx) {
                    const int32_t cx = (xx < 0) ? 0 : ((xx >= static_cast<int32_t>(srcW))
                                                            ? static_cast<int32_t>(srcW) - 1
                                                            : xx);
                    const float wx = filterKernel(filter, (static_cast<float>(xx) - sx) /
                                                                 ((scaleX > 1.0f) ? scaleX : 1.0f));
                    if (wx == 0.0f) {
                        continue;
                    }
                    const float w = wx * wy;
                    float lin[3];
                    float alpha = 0.0f;
                    sourceToLinear(srcRow + static_cast<ptrdiff_t>(cx) * 4, lin, &alpha);
                    acc[0] += w * lin[0];
                    acc[1] += w * lin[1];
                    acc[2] += w * lin[2];
                    accA += w * alpha;
                    sumW += w;
                }
            }
            uint8_t* out = dstRow + static_cast<ptrdiff_t>(dx) * 4;
            if (sumW <= 0.0f) {
                out[0] = 0;
                out[1] = 0;
                out[2] = 0;
                out[3] = 0;
                continue;
            }
            const float invW = 1.0f / sumW;
            const float alpha = accA * invW;
            float straight[3] = {acc[0] * invW, acc[1] * invW, acc[2] * invW};
            linearToDest(straight, alpha, out);
        }
    }
}

}  // namespace

extern "C" {

XgStatus XgImage_RegisterDecoder(const XgImageDecoderVTable* vtable, void* self) {
    /* 实现收敛在层内注册表（src/Draw/Internal/Decoder.cpp）：新旧两套契约共用
     * 同一张表 ⇒ 跨契约同名查重、宿主插件优先于内建等规则只有一处实现。 */
    return XgI_DrawDecoder_RegisterLegacy(vtable, self);
}

XgStatus XgImage_AskDefaultLimits(XgDecodeLimits* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->maxBytes = XG_IMAGE_DEFAULT_MAX_BYTES;
    out->maxPixels = XG_IMAGE_DEFAULT_MAX_PIXELS;
    out->maxDimension = XG_IMAGE_DEFAULT_MAX_DIMENSION;
    out->maxTimeMs = XG_IMAGE_DEFAULT_MAX_TIME_MS;
    return XG_OK;
}

XgStatus XgImage_Decode(const void* data, size_t size, const XgDecodeLimits* limits, XgArena* arena,
                         XgImageData** out) {
    if (data == nullptr || size == 0u || arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgDecodeLimits lim;
    if (limits != nullptr) {
        lim = *limits;
    } else {
        (void)XgImage_AskDefaultLimits(&lim);
    }

    /* ── 闸门 1：输入字节数（任何分配之前） ── */
    if (static_cast<uint64_t>(size) > lim.maxBytes) {
        return XG_DRAW_IMAGE_LIMIT;
    }

    /* 内建解码器幂等注册（宿主同名插件已注册时让位） */
    (void)XgI_DrawDecoder_EnsureBuiltins();

    /* ── 找到能识别该格式的解码器（**宿主插件优先于内建**） ── */
    XgI_DrawDecoderRef ref = {};  /* 失败时 select 不写出参 ⇒ 这里先自初始化 */
    const XgStatus selectStatus = XgI_DrawDecoder_Select(data, size, &ref);
    if (selectStatus != XG_OK) {
        /* 无解码器认领 / 认得但不支持（如 JPEG）⇒ 原样透传（**绝不伪成功**） */
        return selectStatus;
    }

    /* ── 闸门 2/3/4：头部声明的尺寸 → 像素数 → 单边（仍在分配之前） ── */
    XgImageInfo info;
    memset(&info, 0, sizeof(info));
    XgStatus headerStatus = XG_DRAW_IMAGE_DECODE;
    if (ref.modern != nullptr) {
        headerStatus = ref.modern->decodeHeader(ref.self, data, size, &info);
    } else {
        headerStatus = ref.legacy->decodeHeader(data, size, &info);
    }
    if (headerStatus != XG_OK) {
        /* 失败码**按原样透传**（AGENTS §3.2：同一类失败必须是同一个码；
         * "做不到"用 XG_UNSUPPORTED，不要用通用错误码糊弄）。 */
        return (headerStatus == XG_BAD_PARAM) ? XG_DRAW_IMAGE_DECODE : headerStatus;
    }
    if (info.width == 0u || info.height == 0u) {
        return XG_DRAW_IMAGE_DECODE;
    }
    const uint64_t pixels = static_cast<uint64_t>(info.width) * static_cast<uint64_t>(info.height);
    if (pixels > lim.maxPixels) {
        return XG_DRAW_IMAGE_LIMIT;
    }
    if (info.width > lim.maxDimension || info.height > lim.maxDimension) {
        return XG_DRAW_IMAGE_LIMIT;
    }
    const uint64_t bytes = pixels * 4ull;
    if (bytes > static_cast<uint64_t>(SIZE_MAX)) {
        return XG_DRAW_IMAGE_LIMIT;
    }

    /* ── 限额全部通过 ⇒ 现在才分配 ── */
    void* rawImage = nullptr;
    XgStatus st = XgArena_Alloc(arena, sizeof(XgImageData), &rawImage);
    if (st != XG_OK) {
        return st;
    }
    XgImageData* image = static_cast<XgImageData*>(rawImage);
    image->arena = arena;
    image->pixels = nullptr;
    image->stride = static_cast<int32_t>(info.width * 4u);
    image->width = info.width;
    image->height = info.height;
    image->format = XG_TEXFMT_RGBA8;
    image->space = info.space;
    image->sourceFormat = info.format;
    image->hasAlpha = info.hasAlpha;

    void* rawPixels = nullptr;
    st = XgArena_Alloc(arena, static_cast<size_t>(bytes), &rawPixels);
    if (st != XG_OK) {
        return st;
    }
    image->pixels = static_cast<uint8_t*>(rawPixels);
    memset(image->pixels, 0, static_cast<size_t>(bytes));

    /* ── 解码（输出缓冲已就绪，解码器只负责填充） ── */
    if (ref.modern != nullptr) {
        XgI_DrawDecodeTarget target;
        target.arena = arena;
        target.pixels = image->pixels;
        target.stride = image->stride;
        target.width = info.width;
        target.height = info.height;
        target.format = XG_TEXFMT_RGBA8;
        target.space = info.space;
        target.sourceFormat = info.format;
        target.hasAlpha = info.hasAlpha;
        XgI_DrawDecoderDiag diag;
        memset(&diag, 0, sizeof(diag));
        st = ref.modern->decode(ref.self, data, size, &lim, &target, &diag);
    } else {
        st = ref.legacy->decode(data, size, &lim, image);
    }
    if (st != XG_OK) {
        return st;
    }
    if (image->width != info.width || image->height != info.height) {
        /* 解码器改了尺寸 ⇒ 与缓冲不匹配，拒绝 */
        return XG_DRAW_IMAGE_DECODE;
    }
    /* ── 导入侧统一预乘 alpha ──
     * 两套契约都写**直通（非预乘）RGBA8**；预乘只在这里发生一次
     * （L2 不变量：内存中任何颜色 C 满足 0 <= C <= A；05 篇 §6.4 / §8.4）。 */
    XgI_DrawDecoder_Premultiply(image->pixels, image->stride, info.width, info.height);
    *out = image;
    return XG_OK;
}

XgStatus XgImage_Scale(XgArena* arena, const XgImageData* src, uint32_t dstW, uint32_t dstH,
                        XgFilter filter, XgImageData** out) {
    if (arena == nullptr || src == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (dstW == 0u || dstH == 0u) {
        return XG_BAD_PARAM;
    }
    if (static_cast<int32_t>(filter) < 0 || static_cast<int32_t>(filter) > XG_FILTER_LANCZOS3) {
        return XG_BAD_PARAM;
    }
    if (src->pixels == nullptr || src->width == 0u || src->height == 0u) {
        return XG_BAD_PARAM;
    }
    /* 目标尺寸同样过限额（用默认限额；接口未提供自定义限额入口——已登记） */
    const uint64_t pixels = static_cast<uint64_t>(dstW) * static_cast<uint64_t>(dstH);
    if (pixels > XG_IMAGE_DEFAULT_MAX_PIXELS || dstW > XG_IMAGE_DEFAULT_MAX_DIMENSION ||
        dstH > XG_IMAGE_DEFAULT_MAX_DIMENSION) {
        return XG_DRAW_IMAGE_LIMIT;
    }
    const uint64_t bytes = pixels * 4ull;
    if (bytes > static_cast<uint64_t>(SIZE_MAX)) {
        return XG_DRAW_IMAGE_LIMIT;
    }

    void* rawImage = nullptr;
    XgStatus st = XgArena_Alloc(arena, sizeof(XgImageData), &rawImage);
    if (st != XG_OK) {
        return st;
    }
    XgImageData* image = static_cast<XgImageData*>(rawImage);
    image->arena = arena;
    image->pixels = nullptr;
    image->stride = static_cast<int32_t>(dstW * 4u);
    image->width = dstW;
    image->height = dstH;
    image->format = XG_TEXFMT_RGBA8;
    image->space = src->space;
    image->sourceFormat = src->sourceFormat;
    image->hasAlpha = src->hasAlpha;

    void* rawPixels = nullptr;
    st = XgArena_Alloc(arena, static_cast<size_t>(bytes), &rawPixels);
    if (st != XG_OK) {
        return st;
    }
    image->pixels = static_cast<uint8_t*>(rawPixels);
    memset(image->pixels, 0, static_cast<size_t>(bytes));

    resample(src->pixels, src->stride, src->width, src->height, image->pixels, image->stride, dstW,
             dstH, filter);
    *out = image;
    return XG_OK;
}

XgStatus XgImage_AskInfo(const XgImageData* src, XgImageInfo* info) {
    if (src == nullptr || info == nullptr) {
        return XG_BAD_PARAM;
    }
    info->width = src->width;
    info->height = src->height;
    info->format = src->sourceFormat;
    info->space = src->space;
    info->hasAlpha = src->hasAlpha;
    return XG_OK;
}

XgStatus XgImage_AskPixels(const XgImageData* src, const uint8_t** data, int32_t* stride,
                            XgTextureFormat* format) {
    if (src == nullptr || data == nullptr || stride == nullptr || format == nullptr) {
        return XG_BAD_PARAM;
    }
    *data = src->pixels;
    *stride = src->stride;
    *format = src->format;
    return XG_OK;
}

/* ── 图像句柄（生产者） ───────────────────────────────────────────────────
 * 绘制管线是"句柄 + 版本"制 ⇒ 控件必须能拿到**可被渲染层解析**的图像句柄，
 * 否则像素永远落不了地。三个导出的语义（公共面已冻结）：
 *   · Create：由已解码数据造句柄；**不拥有**像素（借用）——Arena 须活得比句柄久。
 *   · Destroy：销毁句柄；重复销毁返回 XG_STALE_HANDLE（不崩溃）。
 *   · AskData：取回**借用的**像素数据与版本号（内容变化即递增；本批恒为 1）。
 * 三者皆 **thread-affine**：句柄绑定创建线程，跨线程访问返回 XG_WRONG_THREAD。
 * ---------------------------------------------------------------------- */
XgStatus XgImage_Create(const XgImageData* data, XgImage* out) {
    if (data == nullptr || out == nullptr) {
        return XG_BAD_PARAM;  /* 失败时**不写** out */
    }
    XgHandle handle = XG_HANDLE_NULL;
    const XgStatus st = XgI_DrawStore_Create(data, &handle);
    if (st != XG_OK) {
        return st;
    }
    *out = handle;
    return XG_OK;
}

XgStatus XgImage_Destroy(XgImage image) {
    if (XgHandle_IsNull(image)) {
        return XG_BAD_PARAM;
    }
    return XgI_DrawStore_Destroy(image);
}

XgStatus XgImage_AskData(XgImage image, const XgImageData** outData, uint32_t* outVersion) {
    if (XgHandle_IsNull(image) || outData == nullptr) {
        return XG_BAD_PARAM;  /* 失败时**不写** outData/outVersion */
    }
    const XgImageData* data = nullptr;
    uint32_t version = 0u;
    const XgStatus st = XgI_DrawStore_Ask(image, &data, &version);
    if (st != XG_OK) {
        return st;
    }
    *outData = data;
    if (outVersion != nullptr) {
        *outVersion = version;
    }
    return XG_OK;
}

}  // extern "C"
