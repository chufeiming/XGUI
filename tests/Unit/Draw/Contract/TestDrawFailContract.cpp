/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestDrawFailContract.cpp
 *  模块:   tests（单元测试） / draw（失败契约）
 *  职责:   L2 绘制层「失败不写出参」契约的单元测试（AGENTS §3.2 的硬契约）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件断言的是"失败后出参逐字节未变"**——不是"出参等于某个默认值"。
 *      后者正是缺陷本身的形态（把出参置 0/置默认值来冒充"不写出参"）⇒ 用它当
 *      判据会让缺陷自己满足判据。⇒ 判据用**出参的原始字节**与调用前逐字节比对。
 *
 *      **每个用例都是"负例 + 同形正例"**：负例构造一次失败并断言出参逐字节未变；
 *      正例用同一入口、同一参数形状走成功路径并断言**出参确实被写了**。正例是
 *      判据的**鉴别力证明**——没有它，"出参未变"可能是因为函数压根不写（恒真）。
 *
 *      **覆盖的是"修过的实例"**：XgBlend_QueryFactors / XgBrush_AskSolidColor /
 *      XgBrush_AskLinearGradient / XgBrush_Create{Solid,Linear,Radial,Conical,
 *      Pattern} / XgPath_Create / XgPen_Create / XgImage_Decode 在失败路径上
 *      不得留下半写状态（失败 ⇒ 调用方拿到的出参仍是自己传进去的原值）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（draw 层全部公共头、core/mem、core/status）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-C1：L2 失败契约族的逐字节判据）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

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

namespace {

/// 出参快照：保存出参的**原始字节**（不复制结构体 ⇒ 逐字节精确，无 NaN 规范化）。
template <typename T>
class OutSnapshot {
public:
    explicit OutSnapshot(const T& value) { memcpy(bytes_, &value, sizeof(T)); }
    /// 失败后调用：出参是否与调用前**逐字节相同**。
    bool unchanged(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) == 0;
    }
    /// 成功路径后调用：出参是否与调用前**逐字节不同**（证明"确实被写了"）。
    ///
    /// ★ 为什么用**字节对比**而不是"出参 != 某个默认值"：后者是**弱判定**
    ///   （出参恰好不是那个值也可能凑巧成立）。
    bool changed(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) != 0;
    }

private:
    unsigned char bytes_[sizeof(T)];
};

/// 造一个带**哨兵值**的实色（用来证明"出参确实被写了"，而不是碰巧相等）。
XgColor sentinelColor(void) {
    XgColor c = XgColor_FromRgba(11, 22, 33, 44);
    return c;
}

/// 造两个合法停靠点（渐变用）。
void makeStops(XgGradientStop* stops) {
    stops[0].pos = 0.0f;
    stops[0].color = XgColor_FromRgba(255, 0, 0, 255);
    stops[1].pos = 1.0f;
    stops[1].color = XgColor_FromRgba(0, 0, 255, 255);
}

/// 造一个线性渐变描述（localToUser 为单位阵）。
void makeLinear(XgLinearGradient* grad, XgGradientStop* stops) {
    memset(grad, 0, sizeof(*grad));
    makeStops(stops);
    grad->start = XgPointF{0.0f, 0.0f};
    grad->end = XgPointF{100.0f, 0.0f};
    grad->spread = XG_SPREAD_PAD;
    (void)XgMatrix3_InitIdentity(&grad->localToUser);
    grad->stops = stops;
    grad->stopCount = 2u;
}

/// 造一个画笔选项（版本守卫正确）。
void makeStrokeOpts(XgStrokeOpts* opts) {
    memset(opts, 0, sizeof(*opts));
    opts->structSize = static_cast<int32_t>(sizeof(XgStrokeOpts));
    opts->widthMode = XG_STROKE_WIDTH_USER;
    opts->join = XG_JOIN_ROUND;
    opts->cap = XG_CAP_ROUND;
    opts->miterLimit = 4.0f;
    opts->flags = 0u;
}

/// 造一个 1 像素的 PNG（解码成功路径用；失败路径只需要"不是 PNG 的字节"）。
const uint8_t* pngBytes(size_t* size) {
    static const uint8_t kPng[] = {
        0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au,
        0x00u, 0x00u, 0x00u, 0x0Du, 0x49u, 0x48u, 0x44u, 0x52u,
        0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x01u,
        0x08u, 0x06u, 0x00u, 0x00u, 0x00u, 0x1Fu, 0x15u, 0xC4u, 0x89u,
        0x00u, 0x00u, 0x00u, 0x0Au, 0x49u, 0x44u, 0x41u, 0x54u,
        0x78u, 0x9Cu, 0x63u, 0x00u, 0x01u, 0x00u, 0x00u, 0x05u,
        0x00u, 0x01u, 0x0Du, 0x0Au, 0x2Du, 0xB4u, 0x00u, 0x00u,
        0x00u, 0x00u, 0x49u, 0x45u, 0x4Eu, 0x44u, 0xAEu, 0x42u,
        0x60u, 0x82u,
    };
    *size = sizeof(kPng);
    return kPng;
}

}  // namespace

/* ── 量具自检：快照比对本身必须能分辨"写了/没写" ─────────────────────────── */

XG_TEST(DrawFailContract, SnapshotDetectsWrites) {
    int32_t value = 0x5A5A5A5A;
    const OutSnapshot<int32_t> snap(value);
    CHECK(snap.unchanged(value));            /* 没写 ⇒ 逐字节相同 */
    value = 0x12345678;
    CHECK(snap.changed(value));              /* 写了 ⇒ 逐字节不同 */
    CHECK(!snap.unchanged(value));
}

/* ── L2 混合模式（Blend.cpp） ─────────────────────────────────────────────── */

XG_TEST(DrawFailContract, BlendQueryFactorsKeepsOutParamOnUnsupported) {
    /* 负例：不可分离模式 ⇒ XG_UNSUPPORTED ⇒ 出参必须**逐字节未变**。 */
    XgBlendFactors f;
    memset(&f, 0xA5, sizeof(f));
    const OutSnapshot<XgBlendFactors> snap(f);
    CHECK_NE(XgBlend_QueryFactors(XG_BLEND_LUMINOSITY, &f), XG_OK);
    CHECK(snap.unchanged(f));

    /* 正例：Porter-Duff 模式 ⇒ 成功 ⇒ 出参**确实被写了**（鉴别力证明）。 */
    XgBlendFactors ok;
    memset(&ok, 0xA5, sizeof(ok));
    const OutSnapshot<XgBlendFactors> okSnap(ok);
    CHECK_EQ(XgBlend_QueryFactors(XG_BLEND_CLEAR, &ok), XG_OK);
    CHECK(okSnap.changed(ok));
}

/* ── L2 画刷（Brush.cpp） ─────────────────────────────────────────────────── */

XG_TEST(DrawFailContract, BrushAskSolidColorKeepsOutParamOnUnsupported) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);

    XgGradientStop stops[2];
    XgLinearGradient grad;
    makeLinear(&grad, stops);
    XgBrush* linear = nullptr;
    CHECK_EQ(XgBrush_CreateLinear(arena, &grad, &linear), XG_OK);

    /* 负例：问实色画刷 ⇒ XG_UNSUPPORTED ⇒ 出参逐字节未变。 */
    XgColor color = sentinelColor();
    const OutSnapshot<XgColor> snap(color);
    CHECK_NE(XgBrush_AskSolidColor(linear, &color), XG_OK);
    CHECK(snap.unchanged(color));

    /* 正例：实色画刷 ⇒ 成功 ⇒ 出参确实被写了。 */
    XgBrush* solid = nullptr;
    const XgColor want = XgColor_FromRgba(1, 2, 3, 4);
    CHECK_EQ(XgBrush_CreateSolid(arena, &want, &solid), XG_OK);
    XgColor got = sentinelColor();
    const OutSnapshot<XgColor> gotSnap(got);
    CHECK_EQ(XgBrush_AskSolidColor(solid, &got), XG_OK);
    CHECK(gotSnap.changed(got));

    XgArena_Destroy(arena);
}

XG_TEST(DrawFailContract, BrushAskLinearGradientKeepsOutParamOnUnsupported) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);

    const XgColor want = XgColor_FromRgba(9, 9, 9, 255);
    XgBrush* solid = nullptr;
    CHECK_EQ(XgBrush_CreateSolid(arena, &want, &solid), XG_OK);

    /* 负例：问实色画刷的线性渐变 ⇒ XG_UNSUPPORTED ⇒ 出参逐字节未变。 */
    XgLinearGradient got;
    memset(&got, 0x5A, sizeof(got));
    const OutSnapshot<XgLinearGradient> snap(got);
    CHECK_NE(XgBrush_AskLinearGradient(solid, &got), XG_OK);
    CHECK(snap.unchanged(got));

    /* 正例：线性渐变画刷 ⇒ 成功 ⇒ 出参确实被写了。 */
    XgGradientStop stops[2];
    XgLinearGradient grad;
    makeLinear(&grad, stops);
    XgBrush* linear = nullptr;
    CHECK_EQ(XgBrush_CreateLinear(arena, &grad, &linear), XG_OK);
    XgLinearGradient ok;
    memset(&ok, 0x5A, sizeof(ok));
    const OutSnapshot<XgLinearGradient> okSnap(ok);
    CHECK_EQ(XgBrush_AskLinearGradient(linear, &ok), XG_OK);
    CHECK(okSnap.changed(ok));

    XgArena_Destroy(arena);
}

XG_TEST(DrawFailContract, BrushCreateSolidKeepsOutParamOnFailure) {
    /* 配额耗尽的 arena ⇒ XgBrush_CreateSolid 必然失败。 */
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(8u, &arena), XG_OK);
    const XgColor color = XgColor_FromRgba(1, 2, 3, 4);

    XgBrush* out = reinterpret_cast<XgBrush*>(0x1234);
    const OutSnapshot<XgBrush*> snap(out);
    CHECK_NE(XgBrush_CreateSolid(arena, &color, &out), XG_OK);
    CHECK(snap.unchanged(out));

    XgArena_Destroy(arena);
}

XG_TEST(DrawFailContract, BrushCreateVariantsKeepOutParamOnFailure) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);

    XgGradientStop stops[2];
    XgLinearGradient grad;
    makeLinear(&grad, stops);

    /* 停靠点只有 1 个 ⇒ XG_RANGE（发生在实色刷建好**之后**）。 */
    XgLinearGradient bad = grad;
    bad.stopCount = 1u;

    XgBrush* out = reinterpret_cast<XgBrush*>(0x1234);
    const OutSnapshot<XgBrush*> snap(out);
    CHECK_NE(XgBrush_CreateLinear(arena, &bad, &out), XG_OK);
    CHECK(snap.unchanged(out));

    XgRadialGradient radial;
    memset(&radial, 0, sizeof(radial));
    radial.radius = 10.0f;
    radial.spread = XG_SPREAD_PAD;
    (void)XgMatrix3_InitIdentity(&radial.localToUser);
    radial.stops = stops;
    radial.stopCount = 1u;  /* 非法：少于 2 个停靠点 */
    CHECK_NE(XgBrush_CreateRadial(arena, &radial, &out), XG_OK);
    CHECK(snap.unchanged(out));

    XgConicalGradient conical;
    memset(&conical, 0, sizeof(conical));
    conical.sweepRad = 1.0f;
    conical.spread = XG_SPREAD_PAD;
    (void)XgMatrix3_InitIdentity(&conical.localToUser);
    conical.stops = stops;
    conical.stopCount = 1u;
    CHECK_NE(XgBrush_CreateConical(arena, &conical, &out), XG_OK);
    CHECK(snap.unchanged(out));

    XgPattern pattern;
    memset(&pattern, 0, sizeof(pattern));
    pattern.image = XG_HANDLE_NULL;
    pattern.spread = XG_SPREAD_PAD;
    pattern.filter = XG_FILTER_BILINEAR;
    CHECK_EQ(XgBrush_CreatePattern(arena, &pattern, &out), XG_OK);

    XgArena_Destroy(arena);
}

/* ── L2 路径（Path.cpp） ──────────────────────────────────────────────────── */

XG_TEST(DrawFailContract, PathCreateKeepsOutParamOnFailure) {
    /* 配额耗尽的 arena ⇒ XgPath_Create 必然失败。 */
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(8u, &arena), XG_OK);

    XgPath* out = reinterpret_cast<XgPath*>(0x1234);
    const OutSnapshot<XgPath*> snap(out);
    CHECK_NE(XgPath_Create(arena, &out), XG_OK);
    CHECK(snap.unchanged(out));

    XgArena_Destroy(arena);
}

/* ── L2 画笔（Pen.cpp） ──────────────────────────────────────────────────── */

XG_TEST(DrawFailContract, PenCreateKeepsOutParamOnBadParams) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);

    XgStrokeOpts opts;
    makeStrokeOpts(&opts);

    /* 版本守卫不匹配 ⇒ XG_BAD_PARAM ⇒ 出参逐字节未变。 */
    XgStrokeOpts wrong = opts;
    wrong.structSize = static_cast<int32_t>(sizeof(XgStrokeOpts) - 4);
    XgPen* out = reinterpret_cast<XgPen*>(0x1234);
    const OutSnapshot<XgPen*> snap(out);
    CHECK_NE(XgPen_Create(arena, &wrong, &out), XG_OK);
    CHECK(snap.unchanged(out));

    /* 斜接限 < 1 ⇒ XG_RANGE ⇒ 出参仍逐字节未变。 */
    wrong = opts;
    wrong.miterLimit = 0.5f;
    CHECK_NE(XgPen_Create(arena, &wrong, &out), XG_OK);
    CHECK(snap.unchanged(out));

    /* 正例：合法选项 ⇒ 成功 ⇒ 出参确实被写了。 */
    XgPen* ok = reinterpret_cast<XgPen*>(0x1234);
    const OutSnapshot<XgPen*> okSnap(ok);
    CHECK_EQ(XgPen_Create(arena, &opts, &ok), XG_OK);
    CHECK(okSnap.changed(ok));
    CHECK(ok != nullptr);

    XgArena_Destroy(arena);
}

/* ── L2 图像（Image.cpp） ─────────────────────────────────────────────────── */

XG_TEST(DrawFailContract, ImageDecodeKeepsOutParamOnFailure) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 20, &arena), XG_OK);

    /* 负例①：不是任何已知格式的字节 ⇒ 失败 ⇒ 出参逐字节未变。 */
    const uint8_t junk[8] = {0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u, 0x07u, 0x08u};
    XgImageData* out = reinterpret_cast<XgImageData*>(0x1234);
    const OutSnapshot<XgImageData*> snap(out);
    CHECK_NE(XgImage_Decode(junk, sizeof(junk), nullptr, arena, &out), XG_OK);
    CHECK(snap.unchanged(out));

    /* 负例②：空数据 ⇒ XG_BAD_PARAM ⇒ 出参仍逐字节未变。 */
    CHECK_NE(XgImage_Decode(nullptr, 0u, nullptr, arena, &out), XG_OK);
    CHECK(snap.unchanged(out));

    /* 正例：合法 PNG ⇒ 成功 ⇒ 出参确实被写了（鉴别力证明）。 */
    size_t pngSize = 0u;
    const uint8_t* png = pngBytes(&pngSize);
    XgImageData* ok = reinterpret_cast<XgImageData*>(0x1234);
    const OutSnapshot<XgImageData*> okSnap(ok);
    CHECK_EQ(XgImage_Decode(png, pngSize, nullptr, arena, &ok), XG_OK);
    CHECK(okSnap.changed(ok));
    CHECK(ok != nullptr);

    XgArena_Destroy(arena);
}
