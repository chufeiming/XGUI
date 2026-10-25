/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestDraw.cpp
 *  模块:   tests（单元测试） / draw（L2 绘制与几何）
 *  职责:   L2 绘制与几何层的单元测试（颜色/矩形/变换/路径/混合/抗锯齿/图像）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **每类运算都要有"解析对照"**：本文件不验证"代码没崩"，而是验证"结果等于
 *      手算出来的值"——预乘的整数商、矩阵复合的代入值、圆弧的解析端点、混合的
 *      规范公式、覆盖率的钳位边界。理由是：几何层的 bug 几乎都是"看起来对但
 *      差一点点"，只有与解析值对拍才能抓住。
 *
 *      **确定性用"两次构造逐位比较"验证**：黄金快照依赖同输入同输出，故对
 *      Path/Transform/Color 各有一条"同一输入两次调用产出相同字节"的断言。
 *
 *      **限额必须在分配前生效**：图像解码的超限用例同时断言"解码回调未被调用"
 *      与"Arena 用量零增长"——只断言错误码不足以证明"分配前拒绝"。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、draw/internal/geometry（白盒私有头）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L2 绘制与几何真实实现）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/XGUI.h"

#include "XGUI/Draw/AA.h"
#include "XGUI/Draw/Blend.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Draw/Path.h"
#include "XGUI/Draw/Pen.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Draw/Transform.h"

#include "Draw/Internal/Geometry.h"

#include <string.h>

#include <vector>

namespace {

/* ── 测试夹具 ─────────────────────────────────────────────────────────────── */

/// 创建一个带配额的 Arena（配额用于验证限额在分配前生效）。
bool makeArena(XgArena** out, size_t capacity) {
    return XgArena_Create(capacity, out) == XG_OK;
}

/// 构造一个 2×2 的 24 位 BMP（顶部：红、绿；底部：蓝、白）。
///
/// BMP 是自底向上存储的，故文件里的第一行是图像的底行。
std::vector<uint8_t> makeBmp2x2() {
    const uint32_t rowBytes = 8u;  /* ((2*24+31)/32)*4 */
    const uint32_t offset = 14u + 40u;
    const uint32_t fileSize = offset + rowBytes * 2u;
    std::vector<uint8_t> buf(fileSize, 0u);
    buf[0] = 0x42u;  /* 'B' */
    buf[1] = 0x4Du;  /* 'M' */
    auto put32 = [&buf](size_t at, uint32_t v) {
        buf[at + 0] = static_cast<uint8_t>(v & 0xFFu);
        buf[at + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        buf[at + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        buf[at + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    };
    auto put16 = [&buf](size_t at, uint16_t v) {
        buf[at + 0] = static_cast<uint8_t>(v & 0xFFu);
        buf[at + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    };
    put32(2, fileSize);
    put32(10, offset);
    put32(14, 40u);   /* biSize */
    put32(18, 2u);    /* biWidth */
    put32(22, 2u);    /* biHeight（正数 = 自底向上） */
    put16(26, 1u);    /* biPlanes */
    put16(28, 24u);   /* biBitCount */
    put32(30, 0u);    /* biCompression = BI_RGB */
    /* 第 0 行 = 图像底行：蓝、白 */
    buf[offset + 0] = 255u;  /* B */
    buf[offset + 1] = 0u;    /* G */
    buf[offset + 2] = 0u;    /* R */
    buf[offset + 3] = 255u;  /* B */
    buf[offset + 4] = 255u;  /* G */
    buf[offset + 5] = 255u;  /* R */
    /* 第 1 行 = 图像顶行：红、绿 */
    buf[offset + 8] = 0u;    /* B */
    buf[offset + 9] = 0u;    /* G */
    buf[offset + 10] = 255u; /* R */
    buf[offset + 11] = 0u;   /* B */
    buf[offset + 12] = 255u; /* G */
    buf[offset + 13] = 0u;   /* R */
    return buf;
}

/// 声明 100000×100000 的"炸弹"解码器（用于验证限额前置）。
bool gBombDecoderCalled = false;

}  // namespace

/* 解码器回调必须与公共头（extern "C" 内声明的函数指针类型）语言链接一致，
 * 故这里用 extern "C" 定义。 */
extern "C" {

static XgStatus bombProbe(const void* data, size_t size, XgImageFormat* outFormat) {
    if (data == nullptr || outFormat == nullptr || size < 1u) {
        return XG_BAD_PARAM;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    if (p[0] != 0xABu) {
        return XG_DRAW_IMAGE_DECODE;
    }
    *outFormat = XG_IMAGE_FORMAT_PNG;
    return XG_OK;
}

static XgStatus bombDecodeHeader(const void* data, size_t size, XgImageInfo* outInfo) {
    (void)data;
    (void)size;
    if (outInfo == nullptr) {
        return XG_BAD_PARAM;
    }
    outInfo->width = 100000u;
    outInfo->height = 100000u;
    outInfo->format = XG_IMAGE_FORMAT_PNG;
    outInfo->space = XG_COLORSPACE_SRGB;
    outInfo->hasAlpha = true;
    return XG_OK;
}

static XgStatus bombDecode(const void* data, size_t size, const XgDecodeLimits* limits,
                            XgImageData* outImage) {
    (void)data;
    (void)size;
    (void)limits;
    (void)outImage;
    gBombDecoderCalled = true;
    return XG_DRAW_IMAGE_DECODE;
}

}  // extern "C"

/* ── 颜色 ─────────────────────────────────────────────────────────────────── */

XG_TEST(Draw, ColorPremultiplyIsExact) {
    /* 预乘 p = (c·a + 127) / 255：255×128 → (32640+127)/255 = 128 */
    const XgColor half = XgColor_FromRgba(255, 255, 255, 128);
    CHECK_EQ(half.r, 128);
    CHECK_EQ(half.g, 128);
    CHECK_EQ(half.b, 128);
    CHECK_EQ(half.a, 128);
    /* 不透明色：预乘是恒等 */
    const XgColor opaque = XgColor_FromRgba(200, 100, 50, 255);
    CHECK_EQ(opaque.r, 200);
    CHECK_EQ(opaque.g, 100);
    CHECK_EQ(opaque.b, 50);
    /* 预乘构造：通道超过 alpha 时被钳位（预乘不变量） */
    const XgColor clamped = XgColor_FromPremul(200, 100, 50, 128);
    CHECK_EQ(clamped.r, 128);
    CHECK_EQ(clamped.g, 100);
    CHECK_EQ(clamped.b, 50);
}

XG_TEST(Draw, ColorStraightRoundTripWithinOneStep) {
    const XgColor src = XgColor_FromRgba(200, 100, 50, 255);
    XgColor back;
    CHECK_EQ(XgColor_ToStraight(&src, &back), XG_OK);
    CHECK_EQ(back.r, 200);
    CHECK_EQ(back.g, 100);
    CHECK_EQ(back.b, 50);
    /* 半透明：往返误差 <= 1/255（公共头不变量） */
    const XgColor half = XgColor_FromRgba(200, 100, 50, 128);
    XgColor halfBack;
    CHECK_EQ(XgColor_ToStraight(&half, &halfBack), XG_OK);
    CHECK(halfBack.r >= 199 && halfBack.r <= 200);
    CHECK(halfBack.g >= 100 && halfBack.g <= 101);
    CHECK(halfBack.b >= 50 && halfBack.b <= 51);
    /* alpha == 0 时三通道取 0 */
    const XgColor zero = XgColor_FromRgba(200, 100, 50, 0);
    XgColor zeroBack;
    CHECK_EQ(XgColor_ToStraight(&zero, &zeroBack), XG_OK);
    CHECK_EQ(zeroBack.r, 0);
    CHECK_EQ(zeroBack.g, 0);
    CHECK_EQ(zeroBack.b, 0);
}

XG_TEST(Draw, ColorLerpEndpointsAndMidpoint) {
    const XgColor black = XgColor_FromRgba(0, 0, 0, 255);
    const XgColor white = XgColor_FromRgba(255, 255, 255, 255);
    XgColor out;
    CHECK_EQ(XgColor_Lerp(&black, &white, 0.0f, XG_COLORSPACE_SRGB, &out), XG_OK);
    CHECK_EQ(out.r, 0);
    CHECK_EQ(out.a, 255);
    CHECK_EQ(XgColor_Lerp(&black, &white, 1.0f, XG_COLORSPACE_SRGB, &out), XG_OK);
    CHECK_EQ(out.r, 255);
    /* sRGB 编码值空间的中点 = 128（与 CSS/Skia 一致） */
    CHECK_EQ(XgColor_Lerp(&black, &white, 0.5f, XG_COLORSPACE_SRGB, &out), XG_OK);
    CHECK_EQ(out.r, 128);
    CHECK_EQ(out.g, 128);
    CHECK_EQ(out.b, 128);
    /* 线性空间插值：结果字节本身是**线性值**（与 ToLinear 的存储约定一致），
     * 其 sRGB 编码值约 188（#BCBCBC）——这正是"线性更暗"的来源。 */
    CHECK_EQ(XgColor_Lerp(&black, &white, 0.5f, XG_COLORSPACE_LINEAR_SRGB, &out), XG_OK);
    CHECK_EQ(out.r, 128);
    CHECK_EQ(out.space, static_cast<long long>(XG_COLORSPACE_LINEAR_SRGB));
}

XG_TEST(Draw, ColorLinearKnownValues) {
    const XgColor white = XgColor_FromRgba(255, 255, 255, 255);
    const XgColor mid = XgColor_FromRgba(128, 128, 128, 255);
    const XgColor black = XgColor_FromRgba(0, 0, 0, 255);
    XgColor lin;
    CHECK_EQ(XgColor_ToLinear(&white, &lin), XG_OK);
    CHECK_EQ(lin.r, 255);
    CHECK_EQ(XgColor_ToLinear(&black, &lin), XG_OK);
    CHECK_EQ(lin.r, 0);
    /* sRGB 128 的线性值 ≈ 0.2159 → 55/255 */
    CHECK_EQ(XgColor_ToLinear(&mid, &lin), XG_OK);
    CHECK_EQ(lin.r, 55);
    CHECK_EQ(lin.a, 255);
    CHECK_EQ(lin.space, static_cast<long long>(XG_COLORSPACE_LINEAR_SRGB));
    /* 反线性化回到 sRGB 编码值 */
    XgColor srgb;
    CHECK_EQ(XgColor_FromLinear(&lin, &srgb), XG_OK);
    CHECK_EQ(srgb.r, 128);
    CHECK_EQ(srgb.space, static_cast<long long>(XG_COLORSPACE_SRGB));
}

XG_TEST(Draw, ColorIsDeterministic) {
    /* 同一输入两次调用必须产出逐位相同的字节（黄金快照依赖这一点） */
    const XgColor src = XgColor_FromRgba(37, 91, 203, 173);
    XgColor a;
    XgColor b;
    CHECK_EQ(XgColor_ToLinear(&src, &a), XG_OK);
    CHECK_EQ(XgColor_ToLinear(&src, &b), XG_OK);
    CHECK_EQ(a.r, b.r);
    CHECK_EQ(a.g, b.g);
    CHECK_EQ(a.b, b.b);
    CHECK_EQ(a.a, b.a);
    XgColor p1;
    XgColor p2;
    CHECK_EQ(XgColor_Premultiply(&src, &p1), XG_OK);
    CHECK_EQ(XgColor_Premultiply(&src, &p2), XG_OK);
    CHECK_EQ(p1.r, p2.r);
    CHECK_EQ(p1.g, p2.g);
    CHECK_EQ(p1.b, p2.b);
}

XG_TEST(Draw, ColorSpaceTagRoundTrip) {
    XgColor c = XgColor_FromRgba(10, 20, 30, 255);
    XgColorSpace space = XG_COLORSPACE_SRGB;
    CHECK_EQ(XgColor_AskSpace(&c, &space), XG_OK);
    CHECK_EQ(space, static_cast<long long>(XG_COLORSPACE_SRGB));
    CHECK_EQ(XgColor_SetSpace(&c, XG_COLORSPACE_LINEAR_SRGB), XG_OK);
    CHECK_EQ(XgColor_AskSpace(&c, &space), XG_OK);
    CHECK_EQ(space, static_cast<long long>(XG_COLORSPACE_LINEAR_SRGB));
    /* 标注不改变颜色数值 */
    CHECK_EQ(c.r, 10);
    CHECK_EQ(c.g, 20);
    CHECK_EQ(c.b, 30);
    CHECK(XgColor_Equal(&c, &c));
    CHECK(!XgColor_Equal(nullptr, &c));
}

/* ── 矩形与向量 ───────────────────────────────────────────────────────────── */

XG_TEST(Draw, RectMakeNormalizesNegativeSize) {
    const XgRectF r = XgRectF_Make(10.0f, 20.0f, -5.0f, -7.0f);
    CHECK_EQ(r.size.width, 0.0f);
    CHECK_EQ(r.size.height, 0.0f);
    CHECK_EQ(r.origin.x, 10.0f);
    CHECK_EQ(r.origin.y, 20.0f);
    const XgRectI ri = XgRectI_Make(10, 20, -5, -7);
    CHECK_EQ(ri.size.width, 0);
    CHECK_EQ(ri.size.height, 0);
    CHECK(XgRectF_IsEmpty(&r));
    CHECK(XgRectI_IsEmpty(&ri));
}

XG_TEST(Draw, RectIntersectAndUnion) {
    const XgRectF a = XgRectF_Make(0.0f, 0.0f, 10.0f, 10.0f);
    const XgRectF b = XgRectF_Make(5.0f, 5.0f, 10.0f, 10.0f);
    XgRectF out;
    CHECK_EQ(XgRectF_Intersect(&a, &b, &out), XG_OK);
    CHECK_EQ(out.origin.x, 5.0f);
    CHECK_EQ(out.origin.y, 5.0f);
    CHECK_EQ(out.size.width, 5.0f);
    CHECK_EQ(out.size.height, 5.0f);
    /* 无交集是正常结果（写入空矩形，不报错） */
    const XgRectF c = XgRectF_Make(100.0f, 100.0f, 1.0f, 1.0f);
    CHECK_EQ(XgRectF_Intersect(&a, &c, &out), XG_OK);
    CHECK(XgRectF_IsEmpty(&out));
    CHECK_EQ(XgRectF_Union(&a, &c, &out), XG_OK);
    CHECK_EQ(out.origin.x, 0.0f);
    CHECK_EQ(out.origin.y, 0.0f);
    CHECK_EQ(out.size.width, 101.0f);
    CHECK_EQ(out.size.height, 101.0f);
    /* 整数版 */
    const XgRectI ia = XgRectI_Make(0, 0, 10, 10);
    const XgRectI ib = XgRectI_Make(5, 5, 10, 10);
    XgRectI iout;
    CHECK_EQ(XgRectI_Intersect(&ia, &ib, &iout), XG_OK);
    CHECK_EQ(iout.size.width, 5);
    CHECK_EQ(iout.size.height, 5);
    CHECK_EQ(XgRectI_Union(&ia, &ib, &iout), XG_OK);
    CHECK_EQ(iout.size.width, 15);
}

XG_TEST(Draw, RectContainsAndIntersects) {
    const XgRectF r = XgRectF_Make(0.0f, 0.0f, 10.0f, 10.0f);
    CHECK(XgRectF_Contains(&r, 5.0f, 5.0f));
    CHECK(XgRectF_Contains(&r, 0.0f, 0.0f));   /* 闭区间：边界算在内 */
    CHECK(XgRectF_Contains(&r, 10.0f, 10.0f));
    CHECK(!XgRectF_Contains(&r, -0.5f, 5.0f));
    CHECK(!XgRectF_Contains(&r, 5.0f, 10.5f));
    /* 空矩形不含任何点 */
    const XgRectF empty = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK(!XgRectF_Contains(&empty, 0.0f, 0.0f));
    /* 包含矩形 */
    const XgRectF inner = XgRectF_Make(1.0f, 1.0f, 2.0f, 2.0f);
    const XgRectF outer = XgRectF_Make(0.0f, 0.0f, 5.0f, 5.0f);
    CHECK(XgRectF_ContainsRect(&outer, &inner));
    CHECK(!XgRectF_ContainsRect(&inner, &outer));
    /* 相交：仅边相接不算相交（交集为空） */
    const XgRectF touch = XgRectF_Make(10.0f, 0.0f, 5.0f, 5.0f);
    CHECK(!XgRectF_Intersects(&r, &touch));
    const XgRectF over = XgRectF_Make(9.0f, 0.0f, 5.0f, 5.0f);
    CHECK(XgRectF_Intersects(&r, &over));
}

XG_TEST(Draw, RectInflateAndRounding) {
    const XgRectI r = XgRectI_Make(10, 10, 20, 20);
    XgRectI out;
    CHECK_EQ(XgRectI_Inflate(&r, 5, 5, &out), XG_OK);
    CHECK_EQ(out.origin.x, 5);
    CHECK_EQ(out.origin.y, 5);
    CHECK_EQ(out.size.width, 30);
    CHECK_EQ(out.size.height, 30);
    /* 收缩到负尺寸归一为空矩形，不报错 */
    CHECK_EQ(XgRectI_Inflate(&r, -15, -15, &out), XG_OK);
    CHECK_EQ(out.size.width, 0);
    CHECK_EQ(out.size.height, 0);
    /* 浮点 → 整数：外扩取整（floor 左上 / ceil 右下） */
    const XgRectF f = XgRectF_Make(0.5f, 0.5f, 10.25f, 10.25f);
    XgRectI fi;
    CHECK_EQ(XgRectF_ToRectI(&f, &fi), XG_OK);
    CHECK_EQ(fi.origin.x, 0);
    CHECK_EQ(fi.origin.y, 0);
    CHECK_EQ(fi.size.width, 11);
    CHECK_EQ(fi.size.height, 11);
    /* 整数 → 浮点 */
    XgRectF back;
    CHECK_EQ(XgRectI_ToRectF(&fi, &back), XG_OK);
    CHECK_EQ(back.origin.x, 0.0f);
    CHECK_EQ(back.size.width, 11.0f);
}

XG_TEST(Draw, VectorArithmetic) {
    const XgVectorF a = {3.0f, 4.0f};
    const XgVectorF b = {1.0f, 2.0f};
    XgVectorF out;
    CHECK_EQ(XgVectorF_Add(&a, &b, &out), XG_OK);
    CHECK_EQ(out.x, 4.0f);
    CHECK_EQ(out.y, 6.0f);
    CHECK_EQ(XgVectorF_Scale(&a, 2.5f, &out), XG_OK);
    CHECK_EQ(out.x, 7.5f);
    CHECK_EQ(out.y, 10.0f);
    CHECK_EQ(XgVectorF_Add(nullptr, &b, &out), XG_BAD_PARAM);
}

/* ── 变换 ─────────────────────────────────────────────────────────────────── */

XG_TEST(Draw, MatrixMultiplyAppliesRightFactorFirst) {
    XgMatrix3 t;
    XgMatrix3 s;
    XgMatrix3 m;
    CHECK_EQ(XgMatrix3_MakeTranslate(10.0f, 20.0f, &t), XG_OK);
    CHECK_EQ(XgMatrix3_MakeScale(2.0f, 3.0f, &s), XG_OK);
    /* out = a ∘ b：先施加 b 再施加 a */
    CHECK_EQ(XgMatrix3_Multiply(&m, &t, &s), XG_OK);
    float x = 0.0f;
    float y = 0.0f;
    CHECK_EQ(XgMatrix3_MapPoint(&m, 1.0f, 1.0f, &x, &y), XG_OK);
    CHECK_EQ(x, 12.0f);  /* (1,1) → 缩放 → (2,3) → 平移 → (12,23) */
    CHECK_EQ(y, 23.0f);
    /* 复合顺序反过来结果不同：s ∘ t 把平移也缩放 */
    XgMatrix3 m2;
    CHECK_EQ(XgMatrix3_Multiply(&m2, &s, &t), XG_OK);
    CHECK_EQ(XgMatrix3_MapPoint(&m2, 1.0f, 1.0f, &x, &y), XG_OK);
    CHECK_EQ(x, 22.0f);
    CHECK_EQ(y, 63.0f);
}

XG_TEST(Draw, MatrixInvertAndDeterminant) {
    XgMatrix3 t;
    XgMatrix3 s;
    XgMatrix3 m;
    XgMatrix3 inv;
    (void)XgMatrix3_MakeTranslate(10.0f, 20.0f, &t);
    (void)XgMatrix3_MakeScale(2.0f, 3.0f, &s);
    (void)XgMatrix3_Multiply(&m, &t, &s);
    CHECK_NEAR(XgMatrix3_Determinant(&m), 6.0, 1e-4);
    CHECK_EQ(XgMatrix3_Invert(&m, &inv), XG_OK);
    float x = 0.0f;
    float y = 0.0f;
    (void)XgMatrix3_MapPoint(&m, 1.0f, 1.0f, &x, &y);
    float bx = 0.0f;
    float by = 0.0f;
    (void)XgMatrix3_MapPoint(&inv, x, y, &bx, &by);
    CHECK_NEAR(bx, 1.0, 1e-4);
    CHECK_NEAR(by, 1.0, 1e-4);
    /* 奇异矩阵：行列式为 0 ⇒ XG_DRAW_DEGENERATE（不返回 inf） */
    XgMatrix3 singular;
    (void)XgMatrix3_MakeScale(0.0f, 1.0f, &singular);
    CHECK_EQ(XgMatrix3_Invert(&singular, &inv), XG_DRAW_DEGENERATE);
}

XG_TEST(Draw, MatrixDecomposeRecoversParts) {
    XgMatrix3 t;
    XgMatrix3 r;
    XgMatrix3 s;
    XgMatrix3 m;
    const float quarter = 0.7853981633974483f;  /* π/4 */
    (void)XgMatrix3_MakeTranslate(10.0f, 20.0f, &t);
    (void)XgMatrix3_MakeRotate(quarter, &r);
    (void)XgMatrix3_MakeScale(2.0f, 3.0f, &s);
    /* m = T ∘ R ∘ S */
    XgMatrix3 rs;
    (void)XgMatrix3_Multiply(&rs, &r, &s);
    (void)XgMatrix3_Multiply(&m, &t, &rs);
    XgTransformParts parts;
    CHECK_EQ(XgMatrix3_Decompose(&m, &parts), XG_OK);
    CHECK_NEAR(parts.translate.x, 10.0, 1e-3);
    CHECK_NEAR(parts.translate.y, 20.0, 1e-3);
    CHECK_NEAR(parts.rotate, quarter, 1e-3);
    CHECK_NEAR(parts.scale.x, 2.0, 1e-3);
    CHECK_NEAR(parts.scale.y, 3.0, 1e-3);
    CHECK_NEAR(parts.shear.x, 0.0, 1e-3);
}

XG_TEST(Draw, MatrixMapVectorIgnoresTranslation) {
    XgMatrix3 m;
    (void)XgMatrix3_MakeTranslate(100.0f, 200.0f, &m);
    float x = 0.0f;
    float y = 0.0f;
    (void)XgMatrix3_MapVector(&m, 1.0f, 2.0f, &x, &y);
    CHECK_EQ(x, 1.0f);
    CHECK_EQ(y, 2.0f);
    (void)XgMatrix3_MapPoint(&m, 1.0f, 2.0f, &x, &y);
    CHECK_EQ(x, 101.0f);
    CHECK_EQ(y, 202.0f);
}

XG_TEST(Draw, MatrixIsDeterministic) {
    /* 同一输入两次复合必须产出逐位相同的矩阵 */
    XgMatrix3 a;
    XgMatrix3 b;
    XgMatrix3 m1;
    XgMatrix3 m2;
    (void)XgMatrix3_MakeRotate(0.3f, &a);
    (void)XgMatrix3_MakeScale(1.7f, 0.9f, &b);
    (void)XgMatrix3_Multiply(&m1, &a, &b);
    (void)XgMatrix3_Multiply(&m2, &a, &b);
    CHECK(m1.m00 == m2.m00);
    CHECK(m1.m01 == m2.m01);
    CHECK(m1.m02 == m2.m02);
    CHECK(m1.m10 == m2.m10);
    CHECK(m1.m11 == m2.m11);
    CHECK(m1.m12 == m2.m12);
}

XG_TEST(Draw, TransformStackPushPopAndSnapshot) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgTransformStack* stack = nullptr;
    /* 冻结头的出参是单层指针槽：按"槽里放句柄"语义传入 */
    CHECK_EQ(XgTransformStack_Create(arena, reinterpret_cast<XgTransformStack*>(&stack)), XG_OK);
    CHECK(stack != nullptr);
    CHECK_EQ(XgTransformStack_AskDepth(stack), 0u);
    XgMatrix3 cur;
    CHECK_EQ(XgTransformStack_AskCurrent(stack, &cur), XG_OK);
    CHECK_EQ(cur.m00, 1.0f);
    CHECK_EQ(cur.m02, 0.0f);

    XgMatrix3 s;
    XgMatrix3 t;
    (void)XgMatrix3_MakeScale(2.0f, 2.0f, &s);
    (void)XgMatrix3_MakeTranslate(10.0f, 0.0f, &t);
    CHECK_EQ(XgTransformStack_Push(stack, &s), XG_OK);
    CHECK_EQ(XgTransformStack_AskDepth(stack), 1u);
    CHECK_EQ(XgTransformStack_Push(stack, &t), XG_OK);
    CHECK_EQ(XgTransformStack_AskDepth(stack), 2u);
    /* 组合矩阵 = 父 ∘ 子：combined = S ∘ T ⇒ 平移被父的缩放放大 */
    CHECK_EQ(XgTransformStack_AskCurrent(stack, &cur), XG_OK);
    CHECK_EQ(cur.m00, 2.0f);
    CHECK_EQ(cur.m02, 20.0f);

    /* 快照：此后 push/pop 不影响它 */
    XgTransformSnapshot* snap = nullptr;
    CHECK_EQ(XgTransformStack_Snapshot(stack, reinterpret_cast<XgTransformSnapshot*>(&snap)), XG_OK);
    XgMatrix3 snapMatrix;
    CHECK_EQ(XgTransformSnapshot_AskMatrix(snap, &snapMatrix), XG_OK);
    CHECK_EQ(snapMatrix.m02, 20.0f);
    CHECK_EQ(XgTransformStack_Pop(stack), XG_OK);
    CHECK_EQ(XgTransformStack_Pop(stack), XG_OK);
    CHECK_EQ(XgTransformStack_AskDepth(stack), 0u);
    CHECK_EQ(XgTransformSnapshot_AskMatrix(snap, &snapMatrix), XG_OK);
    CHECK_EQ(snapMatrix.m02, 20.0f);
    /* 空栈弹出：XG_RANGE */
    CHECK_EQ(XgTransformStack_Pop(stack), XG_RANGE);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, TransformStackDepthLimit) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgTransformStack* stack = nullptr;
    CHECK_EQ(XgTransformStack_Create(arena, reinterpret_cast<XgTransformStack*>(&stack)), XG_OK);
    XgMatrix3 s;
    (void)XgMatrix3_MakeScale(1.0f, 1.0f, &s);
    /* 深度限额 64 层：第 65 次必须被拒（不静默截断） */
    for (int i = 0; i < 64; ++i) {
        CHECK_EQ(XgTransformStack_Push(stack, &s), XG_OK);
    }
    CHECK_EQ(XgTransformStack_AskDepth(stack), 64u);
    CHECK_EQ(XgTransformStack_Push(stack, &s), XG_RANGE);
    XgArena_Destroy(arena);
}

/* ── 路径 ─────────────────────────────────────────────────────────────────── */

namespace {

/// 构造一条 10×10 的方形闭合路径。
bool makeSquare(XgArena* arena, XgPath** out) {
    XgPath* p = nullptr;
    if (XgPath_Create(arena, &p) != XG_OK) {
        return false;
    }
    if (XgPath_MoveTo(p, 0.0f, 0.0f) != XG_OK) {
        return false;
    }
    if (XgPath_LineTo(p, 10.0f, 0.0f) != XG_OK) {
        return false;
    }
    if (XgPath_LineTo(p, 10.0f, 10.0f) != XG_OK) {
        return false;
    }
    if (XgPath_LineTo(p, 0.0f, 10.0f) != XG_OK) {
        return false;
    }
    if (XgPath_Close(p) != XG_OK) {
        return false;
    }
    *out = p;
    return true;
}

}  // namespace

XG_TEST(Draw, PathVerbPointCountInvariant) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* p = nullptr;
    CHECK(XgPath_Create(arena, &p) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(p, 0.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_LineTo(p, 10.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_QuadTo(p, 15.0f, 5.0f, 10.0f, 10.0f), XG_OK);
    CHECK_EQ(XgPath_CubicTo(p, 8.0f, 12.0f, 4.0f, 12.0f, 0.0f, 10.0f), XG_OK);
    CHECK_EQ(XgPath_Close(p), XG_OK);
    uint32_t segCount = 0;
    CHECK_EQ(XgPath_AskSegmentCount(p, &segCount), XG_OK);
    CHECK_EQ(segCount, 5u);
    uint32_t expected = 0;
    for (uint32_t i = 0; i < segCount; ++i) {
        XgPathVerb verb = XG_PATH_VERB_MOVE;
        uint32_t count = 0;
        CHECK_EQ(XgPath_AskSegment(p, i, &verb, &count), XG_OK);
        expected += count;
    }
    /* Σ verb 点数 == 点数组长度 */
    uint32_t actual = 0;
    XgPointF pt;
    while (XgPath_AskPoint(p, actual, &pt) == XG_OK) {
        actual += 1u;
    }
    CHECK_EQ(actual, expected);
    CHECK_EQ(actual, 7u);  /* MOVE 1 + LINE 1 + QUAD 2 + CUBIC 3 */
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathArcSplitsIntoQuarterCubic) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* p = nullptr;
    CHECK(XgPath_Create(arena, &p) == XG_OK);
    const float twoPi = 6.2831853071795864f;
    CHECK_EQ(XgPath_AddArc(p, 0.0f, 0.0f, 10.0f, 10.0f, 0.0f, twoPi), XG_OK);
    uint32_t segCount = 0;
    CHECK_EQ(XgPath_AskSegmentCount(p, &segCount), XG_OK);
    /* 隐式 MOVE + 4 段 ≤90° 的 cubic */
    CHECK_EQ(segCount, 5u);
    XgPathVerb verb = XG_PATH_VERB_MOVE;
    uint32_t count = 0;
    CHECK_EQ(XgPath_AskSegment(p, 1, &verb, &count), XG_OK);
    CHECK_EQ(verb, static_cast<long long>(XG_PATH_VERB_CUBIC));
    CHECK_EQ(count, 3u);
    /* 整圆的终点回到起点（解析值 (10, 0)） */
    XgPointF end;
    CHECK_EQ(XgPath_AskPoint(p, 12, &end), XG_OK);
    CHECK_NEAR(end.x, 10.0, 1e-3);
    CHECK_NEAR(end.y, 0.0, 1e-3);
    /* 半径非法 ⇒ XG_DRAW_DEGENERATE */
    XgPath* bad = nullptr;
    CHECK(XgPath_Create(arena, &bad) == XG_OK);
    CHECK_EQ(XgPath_AddArc(bad, 0.0f, 0.0f, 0.0f, 10.0f, 0.0f, 1.0f), XG_DRAW_DEGENERATE);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathTransformScalesPoints) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* src = nullptr;
    XgPath* dst = nullptr;
    CHECK(XgPath_Create(arena, &src) == XG_OK);
    CHECK(XgPath_Create(arena, &dst) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(src, 1.0f, 2.0f), XG_OK);
    CHECK_EQ(XgPath_LineTo(src, 3.0f, 4.0f), XG_OK);
    XgMatrix3 s;
    (void)XgMatrix3_MakeScale(2.0f, 2.0f, &s);
    CHECK_EQ(XgPath_Transform(src, &s, dst), XG_OK);
    XgPointF pt;
    CHECK_EQ(XgPath_AskPoint(dst, 0, &pt), XG_OK);
    CHECK_EQ(pt.x, 2.0f);
    CHECK_EQ(pt.y, 4.0f);
    CHECK_EQ(XgPath_AskPoint(dst, 1, &pt), XG_OK);
    CHECK_EQ(pt.x, 6.0f);
    CHECK_EQ(pt.y, 8.0f);
    /* 源与目标重叠 ⇒ 拒绝 */
    CHECK_EQ(XgPath_Transform(src, &s, src), XG_BAD_PARAM);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathBoundsVersusTightBounds) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* p = nullptr;
    CHECK(XgPath_Create(arena, &p) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(p, 0.0f, 0.0f), XG_OK);
    /* 控制点远在曲线之外：控制点包围盒 ≫ 实际包围盒 */
    CHECK_EQ(XgPath_QuadTo(p, 100.0f, 100.0f, 10.0f, 0.0f), XG_OK);
    XgRectF bounds;
    XgRectF tight;
    CHECK_EQ(XgPath_GetBounds(p, &bounds), XG_OK);
    CHECK_EQ(XgPath_GetTightBounds(p, &tight), XG_OK);
    CHECK(bounds.size.width > tight.size.width);
    CHECK(bounds.size.height > tight.size.height);
    /* 解析对照：二次贝塞尔 B(t) = (1-t)²P0 + 2(1-t)tP1 + t²P2
     *   X 方向极值 t = 10/19 ⇒ x = 19000/361 ≈ 52.6316
     *   Y 方向极值 t = 1/2  ⇒ y = 50 */
    CHECK_NEAR(tight.size.width, 19000.0 / 361.0, 1e-2);
    CHECK_NEAR(tight.size.height, 50.0, 1e-2);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathEqualAndHash) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* a = nullptr;
    XgPath* b = nullptr;
    XgPath* c = nullptr;
    CHECK(makeSquare(arena, &a));
    CHECK(makeSquare(arena, &b));
    CHECK(XgPath_Create(arena, &c) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(c, 0.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_LineTo(c, 1.0f, 0.0f), XG_OK);
    CHECK(XgPath_Equal(a, b));
    CHECK_EQ(XgPath_Hash(a), XgPath_Hash(b));
    CHECK(!XgPath_Equal(a, c));
    CHECK(XgPath_Hash(a) != XgPath_Hash(c));
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathIsDeterministic) {
    /* 同一输入两次构造 ⇒ 逐位相同的点与哈希 */
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* a = nullptr;
    XgPath* b = nullptr;
    CHECK(makeSquare(arena, &a));
    CHECK(makeSquare(arena, &b));
    CHECK_EQ(XgPath_Hash(a), XgPath_Hash(b));
    for (uint32_t i = 0; i < 4u; ++i) {
        XgPointF pa;
        XgPointF pb;
        CHECK_EQ(XgPath_AskPoint(a, i, &pa), XG_OK);
        CHECK_EQ(XgPath_AskPoint(b, i, &pb), XG_OK);
        CHECK(pa.x == pb.x);
        CHECK(pa.y == pb.y);
    }
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathContainsUsesEvenOddRule) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* p = nullptr;
    CHECK(makeSquare(arena, &p));
    CHECK(XgPath_Contains(p, 5.0f, 5.0f));
    CHECK(!XgPath_Contains(p, 15.0f, 5.0f));
    CHECK(!XgPath_Contains(p, -1.0f, 5.0f));
    CHECK(!XgPath_Contains(p, 5.0f, 20.0f));
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathSimplifyDropsCollinearPoints) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* p = nullptr;
    XgPath* s = nullptr;
    CHECK(XgPath_Create(arena, &p) == XG_OK);
    CHECK(XgPath_Create(arena, &s) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(p, 0.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_LineTo(p, 10.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_LineTo(p, 20.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_LineTo(p, 30.0f, 0.0f), XG_OK);
    uint32_t before = 0;
    CHECK_EQ(XgPath_AskSegmentCount(p, &before), XG_OK);
    CHECK_EQ(before, 4u);
    CHECK_EQ(XgPath_Simplify(p, 0.25f, s), XG_OK);
    uint32_t after = 0;
    CHECK_EQ(XgPath_AskSegmentCount(s, &after), XG_OK);
    CHECK(after < before);
    XgPointF pt;
    CHECK_EQ(XgPath_AskPoint(s, 1, &pt), XG_OK);
    CHECK_NEAR(pt.x, 30.0, 1e-3);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathErrorPathsAndVersion) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* p = nullptr;
    CHECK(XgPath_Create(arena, &p) == XG_OK);
    /* 没有 MOVE 就画线 ⇒ XG_DRAW_EMPTY_PATH */
    CHECK_EQ(XgPath_LineTo(p, 1.0f, 1.0f), XG_DRAW_EMPTY_PATH);
    CHECK_EQ(XgPath_Close(p), XG_DRAW_EMPTY_PATH);
    /* 版本号恒定（路径不可变），不同实例的构造序号不同 */
    const uint32_t v1 = XgPath_AskVersion(p);
    CHECK_EQ(v1, XgPath_AskVersion(p));
    XgPath* q = nullptr;
    CHECK(XgPath_Create(arena, &q) == XG_OK);
    CHECK(XgPath_AskVersion(q) != v1);
    /* 布尔运算已落地（真实现，不再是桩）：两个空路径的并集 = 空集（成功） */
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK_EQ(XgPath_Union(p, q, r), XG_OK);
    uint32_t unionSegs = 0;
    CHECK_EQ(XgPath_AskSegmentCount(r, &unionSegs), XG_OK);
    CHECK_EQ(unionSegs, 0u);
    XgArena_Destroy(arena);
}

/* ── 混合 ─────────────────────────────────────────────────────────────────── */

XG_TEST(Draw, BlendPorterDuffFactorTable) {
    XgBlendFactors f;
    CHECK_EQ(XgBlend_QueryFactors(XG_BLEND_CLEAR, &f), XG_OK);
    CHECK_EQ(f.fs, 0.0f);
    CHECK_EQ(f.fb, 0.0f);
    CHECK_EQ(XgBlend_QueryFactors(XG_BLEND_SOURCE, &f), XG_OK);
    CHECK_EQ(f.fs, 1.0f);
    CHECK_EQ(f.fb, 0.0f);
    CHECK_EQ(XgBlend_QueryFactors(XG_BLEND_DESTINATION, &f), XG_OK);
    CHECK_EQ(f.fs, 0.0f);
    CHECK_EQ(f.fb, 1.0f);
    /* 可分离/不可分离不是 Porter-Duff 算子 */
    CHECK_EQ(XgBlend_QueryFactors(XG_BLEND_MULTIPLY, &f), XG_UNSUPPORTED);
    CHECK_EQ(XgBlend_QueryFactors(XG_BLEND_LUMINOSITY, &f), XG_UNSUPPORTED);
    /* 越界 */
    CHECK_EQ(XgBlend_QueryFactors(static_cast<XgBlendMode>(XG_BLEND_COUNT), &f), XG_BAD_PARAM);
}

XG_TEST(Draw, BlendClassification) {
    CHECK(XgBlend_IsPorterDuff(XG_BLEND_CLEAR));
    CHECK(XgBlend_IsPorterDuff(XG_BLEND_XOR));
    CHECK(!XgBlend_IsPorterDuff(XG_BLEND_PLUS));
    CHECK(XgBlend_IsSeparable(XG_BLEND_PLUS));
    CHECK(XgBlend_IsSeparable(XG_BLEND_MULTIPLY));
    CHECK(!XgBlend_IsSeparable(XG_BLEND_HUE));
    CHECK(XgBlend_IsNonSeparable(XG_BLEND_HUE));
    CHECK(XgBlend_IsNonSeparable(XG_BLEND_LUMINOSITY));
    CHECK(!XgBlend_IsNonSeparable(XG_BLEND_SOURCE_OVER));
    /* 29 个模式：12 个 PD + 13 个可分离 + 4 个不可分离 */
    uint32_t pd = 0;
    uint32_t sep = 0;
    uint32_t nonSep = 0;
    for (int i = 0; i < XG_BLEND_COUNT; ++i) {
        const XgBlendMode m = static_cast<XgBlendMode>(i);
        if (XgBlend_IsPorterDuff(m)) {
            pd += 1u;
        } else if (XgBlend_IsSeparable(m)) {
            sep += 1u;
        } else if (XgBlend_IsNonSeparable(m)) {
            nonSep += 1u;
        }
    }
    CHECK_EQ(pd, 12u);
    CHECK_EQ(sep, 13u);
    CHECK_EQ(nonSep, 4u);
}

XG_TEST(Draw, BlendTextNeverNull) {
    CHECK(XgBlend_Text(XG_BLEND_SOURCE_OVER) != nullptr);
    CHECK(std::string(XgBlend_Text(XG_BLEND_SOURCE_OVER)) == std::string("SourceOver"));
    /* 29 是哨兵（不是模式）：越界 ⇒ 哨兵文本 */
    CHECK(std::string(XgBlend_Text(static_cast<XgBlendMode>(XG_BLEND_COUNT))) ==
          std::string("Unknown"));
}

XG_TEST(Draw, BlendPixelUnderPremultipliedAlpha) {
    /* 白底上的半透明白 ⇒ 中灰（50% 覆盖 ⇒ 128），alpha 不变 */
    const XgColor src = XgColor_FromRgba(255, 255, 255, 128);
    const XgColor dst = XgColor_FromRgba(0, 0, 0, 255);
    XgColor out;
    xgdraw::blendPixel(XG_BLEND_SOURCE_OVER, src, dst, &out);
    CHECK_EQ(out.r, 128);
    CHECK_EQ(out.g, 128);
    CHECK_EQ(out.b, 128);
    CHECK_EQ(out.a, 255);
    /* CLEAR 抹掉目标 */
    xgdraw::blendPixel(XG_BLEND_CLEAR, src, dst, &out);
    CHECK_EQ(out.r, 0);
    CHECK_EQ(out.a, 0);
    /* SOURCE 只留源 */
    xgdraw::blendPixel(XG_BLEND_SOURCE, src, dst, &out);
    CHECK_EQ(out.r, 128);
    CHECK_EQ(out.a, 128);
    /* DESTINATION 只留目标 */
    xgdraw::blendPixel(XG_BLEND_DESTINATION, src, dst, &out);
    CHECK_EQ(out.r, 0);
    CHECK_EQ(out.a, 255);
    /* 预乘不变量：任何模式下通道都不得超过 alpha */
    for (int i = 0; i < XG_BLEND_COUNT; ++i) {
        xgdraw::blendPixel(static_cast<XgBlendMode>(i), src, dst, &out);
        CHECK(out.r <= out.a);
        CHECK(out.g <= out.a);
        CHECK(out.b <= out.a);
    }
}

/* ── 抗锯齿 ───────────────────────────────────────────────────────────────── */

XG_TEST(Draw, AaSubsampleWeightsSumTo256AndDecrease) {
    uint8_t w[XG_AA_SUBSAMPLE_COUNT] = {0};
    CHECK_EQ(XgAA_QuerySubsampleWeights(w), XG_OK);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < XG_AA_SUBSAMPLE_COUNT; ++i) {
        sum += static_cast<uint32_t>(w[i]);
    }
    CHECK_EQ(sum, 256u);
    /* 逐行递减（错位补偿） */
    for (uint32_t i = 1; i < XG_AA_SUBSAMPLE_COUNT; ++i) {
        CHECK(w[i] < w[i - 1u]);
    }
    CHECK_EQ(XgAA_QuerySubsampleWeights(nullptr), XG_BAD_PARAM);
}

XG_TEST(Draw, AaCoverageClampAndCompose) {
    /* 累加到 256 必须钳到 255（否则纯覆盖像素 alpha 回绕成 0 ⇒ 空洞） */
    CHECK_EQ(XgAlpha_CatchOverflow(256), 255);
    CHECK_EQ(XgAlpha_CatchOverflow(255), 255);
    CHECK_EQ(XgAlpha_CatchOverflow(0), 0);
    CHECK_EQ(XgAlpha_CatchOverflow(128), 128);
    /* 覆盖率合成（源在目标之上） */
    CHECK_EQ(XgAlpha_Compose(0, 255), 255);
    CHECK_EQ(XgAlpha_Compose(255, 255), 255);
    CHECK_EQ(XgAlpha_Compose(0, 0), 0);
    CHECK_EQ(XgAlpha_Compose(255, 0), 255);
    CHECK_EQ(XgAlpha_Compose(128, 255), 255);
    CHECK_EQ(XgAlpha_Compose(128, 0), 128);
}

/* ── 画刷与画笔 ───────────────────────────────────────────────────────────── */

XG_TEST(Draw, BrushSolidAndGradient) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    const XgColor red = XgColor_FromRgba(255, 0, 0, 255);
    XgBrush* brush = nullptr;
    CHECK_EQ(XgBrush_CreateSolid(arena, &red, &brush), XG_OK);
    XgBrushType type = XG_BRUSH_PATTERN;
    CHECK_EQ(XgBrush_AskType(brush, &type), XG_OK);
    CHECK_EQ(type, static_cast<long long>(XG_BRUSH_SOLID));
    XgColor got;
    CHECK_EQ(XgBrush_AskSolidColor(brush, &got), XG_OK);
    CHECK_EQ(got.r, 255);
    CHECK_EQ(got.a, 255);
    /* 混合模式：L2 接受全部 29 种 */
    CHECK_EQ(XgBrush_SetBlendMode(brush, XG_BLEND_MULTIPLY), XG_OK);
    XgBlendMode mode = XG_BLEND_CLEAR;
    CHECK_EQ(XgBrush_AskBlendMode(brush, &mode), XG_OK);
    CHECK_EQ(mode, static_cast<long long>(XG_BLEND_MULTIPLY));
    CHECK_EQ(XgBrush_SetBlendMode(brush, static_cast<XgBlendMode>(XG_BLEND_COUNT)), XG_BAD_PARAM);

    /* 线性渐变：停靠点被拷贝进 arena */
    XgGradientStop stops[2];
    stops[0].pos = 0.0f;
    stops[0].color = red;
    stops[1].pos = 1.0f;
    stops[1].color = XgColor_FromRgba(0, 0, 255, 255);
    XgLinearGradient grad;
    grad.start.x = 0.0f;
    grad.start.y = 0.0f;
    grad.end.x = 100.0f;
    grad.end.y = 0.0f;
    grad.stops = stops;
    grad.stopCount = 2u;
    grad.spread = XG_SPREAD_PAD;
    CHECK_EQ(XgMatrix3_InitIdentity(&grad.localToUser), XG_OK);
    XgBrush* linear = nullptr;
    CHECK_EQ(XgBrush_CreateLinear(arena, &grad, &linear), XG_OK);
    CHECK_EQ(XgBrush_AskType(linear, &type), XG_OK);
    CHECK_EQ(type, static_cast<long long>(XG_BRUSH_LINEAR));
    /* 非实色画刷问实色 ⇒ XG_UNSUPPORTED */
    CHECK_EQ(XgBrush_AskSolidColor(linear, &got), XG_UNSUPPORTED);
    /* 停靠点太少 / 位置非单调 ⇒ 拒绝 */
    XgLinearGradient bad = grad;
    bad.stopCount = 1u;
    XgBrush* tmp = nullptr;
    CHECK_EQ(XgBrush_CreateLinear(arena, &bad, &tmp), XG_RANGE);
    XgGradientStop unordered[2];
    unordered[0].pos = 0.8f;
    unordered[0].color = red;
    unordered[1].pos = 0.2f;
    unordered[1].color = stops[1].color;
    bad.stops = unordered;
    bad.stopCount = 2u;
    CHECK_EQ(XgBrush_CreateLinear(arena, &bad, &tmp), XG_RANGE);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PenOptionsAndDash) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgStrokeOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(XgStrokeOpts));
    opts.widthMode = XG_STROKE_WIDTH_DEVICE;
    opts.join = XG_JOIN_ROUND;
    opts.cap = XG_CAP_ROUND;
    opts.miterLimit = 4.0f;
    opts.flags = 0u;
    XgPen* pen = nullptr;
    CHECK_EQ(XgPen_Create(arena, &opts, &pen), XG_OK);
    XgStrokeWidthMode mode = XG_STROKE_WIDTH_USER;
    CHECK_EQ(XgPen_AskWidthMode(pen, &mode), XG_OK);
    CHECK_EQ(mode, static_cast<long long>(XG_STROKE_WIDTH_DEVICE));
    XgLineJoin join = XG_JOIN_MITER;
    XgLineCap cap = XG_CAP_BUTT;
    CHECK_EQ(XgPen_AskJoinCap(pen, &join, &cap), XG_OK);
    CHECK_EQ(join, static_cast<long long>(XG_JOIN_ROUND));
    CHECK_EQ(cap, static_cast<long long>(XG_CAP_ROUND));
    /* 版本守卫：structSize 不匹配 ⇒ 拒绝 */
    XgStrokeOpts wrong = opts;
    wrong.structSize = static_cast<int32_t>(sizeof(XgStrokeOpts) - 4);
    XgPen* bad = nullptr;
    CHECK_EQ(XgPen_Create(arena, &wrong, &bad), XG_BAD_PARAM);
    /* 斜接限 < 1 ⇒ XG_RANGE */
    wrong = opts;
    wrong.miterLimit = 0.5f;
    CHECK_EQ(XgPen_Create(arena, &wrong, &bad), XG_RANGE);
    /* 线宽范围 */
    CHECK_EQ(XgPen_SetWidth(pen, 3.0f), XG_OK);
    float w = 0.0f;
    CHECK_EQ(XgPen_AskWidth(pen, &w), XG_OK);
    CHECK_EQ(w, 3.0f);
    CHECK_EQ(XgPen_SetWidth(pen, -1.0f), XG_RANGE);
    CHECK_EQ(XgPen_SetWidth(pen, XG_STROKE_MAX_WIDTH + 1.0f), XG_RANGE);
    /* 虚线：奇数长度被拒；合法虚线被拷贝并可回读 */
    const float dashes[3] = {4.0f, 2.0f, 1.0f};
    XgDashPattern pat;
    pat.dashes = dashes;
    pat.count = 3u;
    pat.phase = 1.0f;
    CHECK_EQ(XgPen_SetDash(pen, &pat), XG_BAD_PARAM);
    pat.count = 2u;
    CHECK_EQ(XgPen_SetDash(pen, &pat), XG_OK);
    XgDashPattern got;
    CHECK_EQ(XgPen_AskDash(pen, &got), XG_OK);
    CHECK_EQ(got.count, 2u);
    CHECK_EQ(got.dashes[0], 4.0f);
    CHECK_EQ(got.dashes[1], 2.0f);
    CHECK_EQ(got.phase, 1.0f);
    /* 清除虚线 */
    pat.count = 0u;
    pat.dashes = nullptr;
    CHECK_EQ(XgPen_SetDash(pen, &pat), XG_OK);
    CHECK_EQ(XgPen_AskDash(pen, &got), XG_OK);
    CHECK_EQ(got.count, 0u);
    XgArena_Destroy(arena);
}

/* ── 图像 ─────────────────────────────────────────────────────────────────── */

XG_TEST(Draw, ImageDefaultLimits) {
    XgDecodeLimits lim;
    CHECK_EQ(XgImage_AskDefaultLimits(&lim), XG_OK);
    CHECK_EQ(lim.maxBytes, static_cast<long long>(XG_IMAGE_DEFAULT_MAX_BYTES));
    CHECK_EQ(lim.maxPixels, static_cast<long long>(XG_IMAGE_DEFAULT_MAX_PIXELS));
    CHECK_EQ(lim.maxDimension, static_cast<long long>(XG_IMAGE_DEFAULT_MAX_DIMENSION));
    CHECK_EQ(lim.maxTimeMs, static_cast<long long>(XG_IMAGE_DEFAULT_MAX_TIME_MS));
    CHECK_EQ(XgImage_AskDefaultLimits(nullptr), XG_BAD_PARAM);
}

XG_TEST(Draw, ImageDecodeBmpProducesPremultipliedPixels) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    const std::vector<uint8_t> bmp = makeBmp2x2();
    XgImageData* img = nullptr;
    CHECK_EQ(XgImage_Decode(bmp.data(), bmp.size(), nullptr, arena, &img), XG_OK);
    CHECK(img != nullptr);
    XgImageInfo info;
    CHECK_EQ(XgImage_AskInfo(img, &info), XG_OK);
    CHECK_EQ(info.width, 2u);
    CHECK_EQ(info.height, 2u);
    CHECK_EQ(info.format, static_cast<long long>(XG_IMAGE_FORMAT_BMP));
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    XgTextureFormat fmt = XG_TEXFMT_A8;
    CHECK_EQ(XgImage_AskPixels(img, &px, &stride, &fmt), XG_OK);
    CHECK_EQ(fmt, static_cast<long long>(XG_TEXFMT_RGBA8));
    CHECK_EQ(stride, 8);
    /* 顶行：红、绿 */
    CHECK_EQ(px[0], 255);
    CHECK_EQ(px[1], 0);
    CHECK_EQ(px[2], 0);
    CHECK_EQ(px[3], 255);
    CHECK_EQ(px[4], 0);
    CHECK_EQ(px[5], 255);
    CHECK_EQ(px[6], 0);
    CHECK_EQ(px[7], 255);
    /* 底行：蓝、白 */
    CHECK_EQ(px[8], 0);
    CHECK_EQ(px[9], 0);
    CHECK_EQ(px[10], 255);
    CHECK_EQ(px[11], 255);
    CHECK_EQ(px[12], 255);
    CHECK_EQ(px[13], 255);
    CHECK_EQ(px[14], 255);
    CHECK_EQ(px[15], 255);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, ImageRejectsCorruptData) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    const uint8_t junk[16] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                               0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00};
    XgImageData* img = nullptr;
    CHECK_EQ(XgImage_Decode(junk, sizeof(junk), nullptr, arena, &img), XG_DRAW_IMAGE_DECODE);
    /* 截断的 BMP ⇒ 解码失败（不越界读） */
    const std::vector<uint8_t> bmp = makeBmp2x2();
    CHECK_EQ(XgImage_Decode(bmp.data(), 20u, nullptr, arena, &img), XG_DRAW_IMAGE_DECODE);
    CHECK_EQ(XgImage_Decode(nullptr, 0u, nullptr, arena, &img), XG_BAD_PARAM);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, ImageLimitIsCheckedBeforeAllocation) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    static const XgImageDecoderVTable kBombVTable = {
        XGUI_ABI_VERSION, "TestBombDecoder", bombProbe, bombDecodeHeader, bombDecode, nullptr,
    };
    CHECK_EQ(XgImage_RegisterDecoder(&kBombVTable, nullptr), XG_OK);
    /* 同名重复注册 ⇒ XG_ALREADY_EXISTS */
    CHECK_EQ(XgImage_RegisterDecoder(&kBombVTable, nullptr), XG_ALREADY_EXISTS);

    const uint8_t bomb[4] = {0xABu, 0x00u, 0x00u, 0x00u};
    size_t usedBefore = 0;
    size_t peakBefore = 0;
    XgArena_AskUsage(arena, &usedBefore, &peakBefore);
    gBombDecoderCalled = false;
    XgImageData* img = nullptr;
    /* 声明 1e5×1e5 = 1e10 像素 ⇒ 超限，必须在分配前被拒 */
    CHECK_EQ(XgImage_Decode(bomb, sizeof(bomb), nullptr, arena, &img), XG_DRAW_IMAGE_LIMIT);
    /* 解码回调未被调用 ⇒ 拒绝发生在解码之前 */
    CHECK(!gBombDecoderCalled);
    size_t usedAfter = 0;
    size_t peakAfter = 0;
    XgArena_AskUsage(arena, &usedAfter, &peakAfter);
    /* arena 用量零增长 ⇒ 没有任何按声明尺寸的分配发生 */
    CHECK_EQ(usedAfter, usedBefore);
    CHECK(img == nullptr);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, ImageByteLimitIsCheckedFirst) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgDecodeLimits lim;
    CHECK_EQ(XgImage_AskDefaultLimits(&lim), XG_OK);
    lim.maxBytes = 4u;
    const std::vector<uint8_t> bmp = makeBmp2x2();
    XgImageData* img = nullptr;
    CHECK_EQ(XgImage_Decode(bmp.data(), bmp.size(), &lim, arena, &img), XG_DRAW_IMAGE_LIMIT);
    CHECK(img == nullptr);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, ImageScaleNearestKeepsSourcePixels) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    const std::vector<uint8_t> bmp = makeBmp2x2();
    XgImageData* src = nullptr;
    CHECK_EQ(XgImage_Decode(bmp.data(), bmp.size(), nullptr, arena, &src), XG_OK);
    XgImageData* dst = nullptr;
    CHECK_EQ(XgImage_Scale(arena, src, 4u, 4u, XG_FILTER_NEAREST, &dst), XG_OK);
    CHECK(dst != nullptr);
    const uint8_t* px = nullptr;
    int32_t stride = 0;
    XgTextureFormat fmt = XG_TEXFMT_A8;
    CHECK_EQ(XgImage_AskPixels(dst, &px, &stride, &fmt), XG_OK);
    CHECK_EQ(stride, 16);
    /* 2×2 → 4×4 的最近邻：每个源像素复制成 2×2 */
    const uint8_t expect[4][4][4] = {
        {{255, 0, 0, 255}, {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 255, 0, 255}},
        {{255, 0, 0, 255}, {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 255, 0, 255}},
        {{0, 0, 255, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}, {255, 255, 255, 255}},
        {{0, 0, 255, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}, {255, 255, 255, 255}},
    };
    for (uint32_t y = 0; y < 4u; ++y) {
        for (uint32_t x = 0; x < 4u; ++x) {
            const uint8_t* p = px + static_cast<ptrdiff_t>(y) * stride + static_cast<ptrdiff_t>(x) * 4;
            for (int c = 0; c < 4; ++c) {
                CHECK_EQ(p[c], expect[y][x][c]);
            }
        }
    }
    /* 非法目标尺寸 */
    XgImageData* bad = nullptr;
    CHECK_EQ(XgImage_Scale(arena, src, 0u, 4u, XG_FILTER_NEAREST, &bad), XG_BAD_PARAM);
    XgArena_Destroy(arena);
}
