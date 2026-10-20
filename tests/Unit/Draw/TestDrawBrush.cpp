/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestDrawBrush.cpp
 *  模块:   tests（单元测试） / draw（L2 绘制与几何） / brush（画刷读取口）
 *  职责:   画刷渐变参数读取口（XgBrush_AskLinearGradient）的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **读回必须逐字段等于写入**：渐变参数是"画刷的值"（不可变值语义），
 *      故读取口的正确性判据是"读回来的东西与创建时**逐字段相等**"——不是
 *      "看起来差不多"。渐变参数一旦被上层缓存或序列化，任何一位的偏差都会
 *      变成"同一份样式画出两种颜色"。
 *
 *      **停靠点是副本、不是借用调用方的数组**：公共头把 stops 标为 borrowed，
 *      但"创建时拷贝"是硬要求（画刷要进命令流并被重放）。故断言读回的指针
 *      **不等于**调用方数组，且内容逐字节相等。
 *
 *      **预乘色按存储原样返回**：读取口不做色彩空间转换，故断言的是**预乘**
 *      字节本身；需要直通 alpha 的消费者应自行反预乘。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、draw/brush、draw/color、draw/transform
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（A-039 渐变读取口）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/XGUI.h"

#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Transform.h"

namespace {

/// 创建一个带配额的 Arena。
bool makeArena(XgArena** out, size_t capacity) {
    return XgArena_Create(capacity, out) == XG_OK;
}

/// 构造一个 3 停靠点的线性渐变参数（覆盖非平凡的 spread 与 localToUser）。
void makeLinearGradient(XgLinearGradient* grad, XgGradientStop* stops) {
    stops[0].pos = 0.0f;
    stops[0].color = XgColor_FromRgba(255, 0, 0, 255);
    stops[1].pos = 0.5f;
    stops[1].color = XgColor_FromRgba(0, 255, 0, 128);  /* 预乘：g = 128 */
    stops[2].pos = 1.0f;
    stops[2].color = XgColor_FromRgba(0, 0, 255, 255);
    grad->start.x = 10.0f;
    grad->start.y = -5.0f;
    grad->end.x = 110.0f;
    grad->end.y = 25.0f;
    grad->stops = stops;
    grad->stopCount = 3u;
    grad->spread = XG_SPREAD_REFLECT;
    /* 非平凡的局部矩阵：平移 ∘ 缩放（m = T ∘ S） */
    XgMatrix3 t;
    XgMatrix3 s;
    (void)XgMatrix3_MakeTranslate(3.0f, 4.0f, &t);
    (void)XgMatrix3_MakeScale(2.0f, 0.5f, &s);
    (void)XgMatrix3_Multiply(&grad->localToUser, &t, &s);
}

}  // namespace

XG_TEST(Draw, BrushAskLinearGradientRoundTripsEveryField) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgGradientStop stops[3];
    XgLinearGradient grad;
    makeLinearGradient(&grad, stops);
    XgBrush* brush = nullptr;
    CHECK_EQ(XgBrush_CreateLinear(arena, &grad, &brush), XG_OK);

    XgLinearGradient got;
    CHECK_EQ(XgBrush_AskLinearGradient(brush, &got), XG_OK);
    /* 轴两端 */
    CHECK_EQ(got.start.x, grad.start.x);
    CHECK_EQ(got.start.y, grad.start.y);
    CHECK_EQ(got.end.x, grad.end.x);
    CHECK_EQ(got.end.y, grad.end.y);
    /* 停靠点数与扩展模式 */
    CHECK_EQ(got.stopCount, 3u);
    CHECK_EQ(got.spread, static_cast<long long>(XG_SPREAD_REFLECT));
    /* 局部矩阵逐字段相等 */
    CHECK_EQ(got.localToUser.m00, grad.localToUser.m00);
    CHECK_EQ(got.localToUser.m01, grad.localToUser.m01);
    CHECK_EQ(got.localToUser.m02, grad.localToUser.m02);
    CHECK_EQ(got.localToUser.m10, grad.localToUser.m10);
    CHECK_EQ(got.localToUser.m11, grad.localToUser.m11);
    CHECK_EQ(got.localToUser.m12, grad.localToUser.m12);

    /* 停靠点：位置与预乘色逐字段相等 */
    CHECK(got.stops != nullptr);
    CHECK(got.stops != stops);  /* 内部副本，不是调用方数组 */
    for (uint32_t i = 0; i < got.stopCount; ++i) {
        CHECK_EQ(got.stops[i].pos, stops[i].pos);
        CHECK_EQ(got.stops[i].color.r, stops[i].color.r);
        CHECK_EQ(got.stops[i].color.g, stops[i].color.g);
        CHECK_EQ(got.stops[i].color.b, stops[i].color.b);
        CHECK_EQ(got.stops[i].color.a, stops[i].color.a);
        CHECK_EQ(got.stops[i].color.space, static_cast<long long>(stops[i].color.space));
    }
    /* 预乘语义：半透明绿通道已被预乘（255·128/255 = 128） */
    CHECK_EQ(got.stops[1].color.g, 128);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, BrushAskLinearGradientRejectsNonLinearBrush) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgLinearGradient got;
    XgColor solid = XgColor_FromRgba(1, 2, 3, 255);

    /* 实色画刷 ⇒ XG_UNSUPPORTED（与 XgBrush_AskSolidColor 同一约定） */
    XgBrush* solidBrush = nullptr;
    CHECK_EQ(XgBrush_CreateSolid(arena, &solid, &solidBrush), XG_OK);
    CHECK_EQ(XgBrush_AskLinearGradient(solidBrush, &got), XG_UNSUPPORTED);

    /* 径向 / 锥形 / 图案画刷同样不支持读取（当前只有线性一档） */
    XgGradientStop stops[2];
    stops[0].pos = 0.0f;
    stops[0].color = solid;
    stops[1].pos = 1.0f;
    stops[1].color = solid;
    XgRadialGradient radial;
    radial.center.x = 0.0f;
    radial.center.y = 0.0f;
    radial.radius = 10.0f;
    radial.stops = stops;
    radial.stopCount = 2u;
    radial.spread = XG_SPREAD_PAD;
    (void)XgMatrix3_InitIdentity(&radial.localToUser);
    XgBrush* radialBrush = nullptr;
    CHECK_EQ(XgBrush_CreateRadial(arena, &radial, &radialBrush), XG_OK);
    CHECK_EQ(XgBrush_AskLinearGradient(radialBrush, &got), XG_UNSUPPORTED);

    XgConicalGradient conical;
    conical.center.x = 0.0f;
    conical.center.y = 0.0f;
    conical.startRad = 0.0f;
    conical.sweepRad = 1.0f;
    conical.stops = stops;
    conical.stopCount = 2u;
    conical.spread = XG_SPREAD_PAD;
    (void)XgMatrix3_InitIdentity(&conical.localToUser);
    XgBrush* conicalBrush = nullptr;
    CHECK_EQ(XgBrush_CreateConical(arena, &conical, &conicalBrush), XG_OK);
    CHECK_EQ(XgBrush_AskLinearGradient(conicalBrush, &got), XG_UNSUPPORTED);

    XgPattern pattern;
    pattern.image = XG_HANDLE_NULL;
    (void)XgMatrix3_InitIdentity(&pattern.localToUser);
    pattern.spread = XG_SPREAD_PAD;
    pattern.filter = XG_FILTER_NEAREST;
    XgBrush* patternBrush = nullptr;
    CHECK_EQ(XgBrush_CreatePattern(arena, &pattern, &patternBrush), XG_OK);
    CHECK_EQ(XgBrush_AskLinearGradient(patternBrush, &got), XG_UNSUPPORTED);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, BrushAskLinearGradientRejectsNullPointers) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgGradientStop stops[2];
    stops[0].pos = 0.0f;
    stops[0].color = XgColor_FromRgba(0, 0, 0, 255);
    stops[1].pos = 1.0f;
    stops[1].color = XgColor_FromRgba(255, 255, 255, 255);
    XgLinearGradient grad;
    grad.start.x = 0.0f;
    grad.start.y = 0.0f;
    grad.end.x = 1.0f;
    grad.end.y = 0.0f;
    grad.stops = stops;
    grad.stopCount = 2u;
    grad.spread = XG_SPREAD_PAD;
    (void)XgMatrix3_InitIdentity(&grad.localToUser);
    XgBrush* brush = nullptr;
    CHECK_EQ(XgBrush_CreateLinear(arena, &grad, &brush), XG_OK);

    XgLinearGradient got;
    CHECK_EQ(XgBrush_AskLinearGradient(nullptr, &got), XG_BAD_PARAM);
    CHECK_EQ(XgBrush_AskLinearGradient(brush, nullptr), XG_BAD_PARAM);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, BrushAskLinearGradientIsDeterministic) {
    /* 同一画刷两次读回必须产出逐位相同的参数（命令缓存键依赖它） */
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgGradientStop stops[2];
    stops[0].pos = 0.0f;
    stops[0].color = XgColor_FromRgba(9, 8, 7, 255);
    stops[1].pos = 1.0f;
    stops[1].color = XgColor_FromRgba(1, 2, 3, 64);
    XgLinearGradient grad;
    grad.start.x = 1.0f;
    grad.start.y = 2.0f;
    grad.end.x = 3.0f;
    grad.end.y = 4.0f;
    grad.stops = stops;
    grad.stopCount = 2u;
    grad.spread = XG_SPREAD_MIRROR;
    (void)XgMatrix3_InitIdentity(&grad.localToUser);
    XgBrush* brush = nullptr;
    CHECK_EQ(XgBrush_CreateLinear(arena, &grad, &brush), XG_OK);

    XgLinearGradient a;
    XgLinearGradient b;
    CHECK_EQ(XgBrush_AskLinearGradient(brush, &a), XG_OK);
    CHECK_EQ(XgBrush_AskLinearGradient(brush, &b), XG_OK);
    CHECK(a.start.x == b.start.x);
    CHECK(a.start.y == b.start.y);
    CHECK(a.end.x == b.end.x);
    CHECK(a.end.y == b.end.y);
    CHECK(a.stopCount == b.stopCount);
    CHECK(a.spread == b.spread);
    CHECK(a.localToUser.m00 == b.localToUser.m00);
    CHECK(a.localToUser.m11 == b.localToUser.m11);
    CHECK(a.stops == b.stops);  /* 同一份内部副本的借用指针 */
    CHECK(a.stops[0].color.r == b.stops[0].color.r);
    CHECK(a.stops[1].color.a == b.stops[1].color.a);
    XgArena_Destroy(arena);
}
