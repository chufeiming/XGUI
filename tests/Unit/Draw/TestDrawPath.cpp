/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestDrawPath.cpp
 *  模块:   tests（单元测试） / draw（L2 绘制与几何） / path（路径构造）
 *  职责:   当前点起点弧（XgPath_ArcTo）的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **ArcTo 必须与 AddArc 产出同一条曲线**：两者共用同一份近似实现，故在
 *      "当前点恰在弧起点"时，ArcTo 的结果必须与 AddArc（同起始角）**逐点相等**
 *      （XgPath_Equal）。这是"没有第二份近似"的机器判据——比"看起来像"强得多。
 *
 *      **当前点不得产生多余 LINE**：ArcTo 的弧起点即当前点，故追加的 verb
 *      只能是 CUBIC；若出现 LINE，说明实现退化成"补一条线再画弧"（会把圆角
 *      处的接缝变成可见折角）。
 *
 *      **端点用解析值对拍**：弧终点 = 椭圆参数点（cx + rx·cosθ, cy + ry·sinθ），
 *      与贝塞尔逼近无关，故可精确断言（1e-3 容差覆盖定点量化）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、draw/path、draw/transform
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（A-040 当前点起点弧）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/XGUI.h"

#include "XGUI/Draw/Path.h"

namespace {

/// 创建一个带配额的 Arena。
bool makeArena(XgArena** out, size_t capacity) {
    return XgArena_Create(capacity, out) == XG_OK;
}

/// 取路径第 index 个点。
XgPointF pointAt(const XgPath* p, uint32_t index) {
    XgPointF pt;
    pt.x = 0.0f;
    pt.y = 0.0f;
    (void)XgPath_AskPoint(p, index, &pt);
    return pt;
}

/// 路径里是否出现过 LINE verb（ArcTo 不得产生）。
bool hasLineVerb(const XgPath* p) {
    uint32_t segCount = 0;
    (void)XgPath_AskSegmentCount(p, &segCount);
    for (uint32_t i = 0; i < segCount; ++i) {
        XgPathVerb verb = XG_PATH_VERB_MOVE;
        uint32_t count = 0;
        (void)XgPath_AskSegment(p, i, &verb, &count);
        if (verb == XG_PATH_VERB_LINE) {
            return true;
        }
    }
    return false;
}

}  // namespace

XG_TEST(Draw, PathArcToStartsFromCurrentPointWithoutExtraLine) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* p = nullptr;
    CHECK(XgPath_Create(arena, &p) == XG_OK);
    /* 当前点落在圆 (0,0) r=10 的 0° 处 */
    CHECK_EQ(XgPath_MoveTo(p, 10.0f, 0.0f), XG_OK);
    const float halfPi = 1.5707963267948966f;
    CHECK_EQ(XgPath_ArcTo(p, 0.0f, 0.0f, 10.0f, 10.0f, halfPi), XG_OK);

    /* MOVE + 1 段 CUBIC（扫掠 90° ⇒ 一段） */
    uint32_t segCount = 0;
    CHECK_EQ(XgPath_AskSegmentCount(p, &segCount), XG_OK);
    CHECK_EQ(segCount, 2u);
    XgPathVerb verb = XG_PATH_VERB_MOVE;
    uint32_t count = 0;
    CHECK_EQ(XgPath_AskSegment(p, 1, &verb, &count), XG_OK);
    CHECK_EQ(verb, static_cast<long long>(XG_PATH_VERB_CUBIC));
    CHECK_EQ(count, 3u);
    /* 弧起点即当前点 ⇒ 不得补隐式 LINE */
    CHECK(!hasLineVerb(p));

    /* 终点 = 弧终点（解析值：θ=90° ⇒ (0, 10)）；路径最后一点即更新后的当前点 */
    const XgPointF end = pointAt(p, 3);
    CHECK_NEAR(end.x, 0.0, 1e-3);
    CHECK_NEAR(end.y, 10.0, 1e-3);
    /* 点数恰为 4（MOVE 1 + CUBIC 3）：当前点已更新为弧终点，且无多余点 */
    XgPointF beyond;
    CHECK_EQ(XgPath_AskPoint(p, 4, &beyond), XG_RANGE);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathArcToMatchesAddArcOnSameStartAngle) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    const float halfPi = 1.5707963267948966f;
    const float twoPi = 6.2831853071795864f;

    /* 同一起点、同一条椭圆：ArcTo 与 AddArc 必须产出**逐点相等**的路径 */
    XgPath* viaArcTo = nullptr;
    XgPath* viaAddArc = nullptr;
    CHECK(XgPath_Create(arena, &viaArcTo) == XG_OK);
    CHECK(XgPath_Create(arena, &viaAddArc) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(viaArcTo, 10.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_MoveTo(viaAddArc, 10.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_ArcTo(viaArcTo, 0.0f, 0.0f, 10.0f, 10.0f, halfPi), XG_OK);
    CHECK_EQ(XgPath_AddArc(viaAddArc, 0.0f, 0.0f, 10.0f, 10.0f, 0.0f, halfPi), XG_OK);
    CHECK(XgPath_Equal(viaArcTo, viaAddArc));
    CHECK_EQ(XgPath_Hash(viaArcTo), XgPath_Hash(viaAddArc));

    /* 整圆同理（4 段 ≤90° 的 cubic） */
    XgPath* fullTo = nullptr;
    XgPath* fullAdd = nullptr;
    CHECK(XgPath_Create(arena, &fullTo) == XG_OK);
    CHECK(XgPath_Create(arena, &fullAdd) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(fullTo, 10.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_MoveTo(fullAdd, 10.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_ArcTo(fullTo, 0.0f, 0.0f, 10.0f, 10.0f, twoPi), XG_OK);
    CHECK_EQ(XgPath_AddArc(fullAdd, 0.0f, 0.0f, 10.0f, 10.0f, 0.0f, twoPi), XG_OK);
    CHECK(XgPath_Equal(fullTo, fullAdd));
    /* 整圆回到起点 */
    const XgPointF back = pointAt(fullTo, 12);
    CHECK_NEAR(back.x, 10.0, 1e-3);
    CHECK_NEAR(back.y, 0.0, 1e-3);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathArcToRejectsCurrentPointOffEllipse) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* p = nullptr;
    CHECK(XgPath_Create(arena, &p) == XG_OK);
    /* 当前点在圆内、不在圆上 */
    CHECK_EQ(XgPath_MoveTo(p, 5.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_ArcTo(p, 0.0f, 0.0f, 10.0f, 10.0f, 1.0f), XG_DRAW_DEGENERATE);
    /* 失败不改动路径 */
    uint32_t segCount = 0;
    CHECK_EQ(XgPath_AskSegmentCount(p, &segCount), XG_OK);
    CHECK_EQ(segCount, 1u);

    /* 椭圆上判定用的是归一化半径：椭圆 (0,0) rx=20 ry=10 的点 (20, 0) 在椭圆上 */
    XgPath* q = nullptr;
    CHECK(XgPath_Create(arena, &q) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(q, 20.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_ArcTo(q, 0.0f, 0.0f, 20.0f, 10.0f, 1.5707963267948966f), XG_OK);
    /* 而 (20, 5) 不在椭圆上（归一化半径 > 1） */
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(r, 20.0f, 5.0f), XG_OK);
    CHECK_EQ(XgPath_ArcTo(r, 0.0f, 0.0f, 20.0f, 10.0f, 1.0f), XG_DRAW_DEGENERATE);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathArcToRequiresCurrentPoint) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* p = nullptr;
    CHECK(XgPath_Create(arena, &p) == XG_OK);
    /* 无 MOVE ⇒ 无当前点（与 XgPath_LineTo 同一约定） */
    CHECK_EQ(XgPath_ArcTo(p, 0.0f, 0.0f, 10.0f, 10.0f, 1.0f), XG_DRAW_EMPTY_PATH);
    /* 空指针 */
    CHECK_EQ(XgPath_ArcTo(nullptr, 0.0f, 0.0f, 10.0f, 10.0f, 1.0f), XG_BAD_PARAM);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathArcToRejectsInvalidRadius) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* p = nullptr;
    CHECK(XgPath_Create(arena, &p) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(p, 10.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_ArcTo(p, 0.0f, 0.0f, 0.0f, 10.0f, 1.0f), XG_DRAW_DEGENERATE);
    CHECK_EQ(XgPath_ArcTo(p, 0.0f, 0.0f, 10.0f, 0.0f, 1.0f), XG_DRAW_DEGENERATE);
    CHECK_EQ(XgPath_ArcTo(p, 0.0f, 0.0f, -10.0f, 10.0f, 1.0f), XG_DRAW_DEGENERATE);
    /* 失败不改动路径 */
    uint32_t segCount = 0;
    CHECK_EQ(XgPath_AskSegmentCount(p, &segCount), XG_OK);
    CHECK_EQ(segCount, 1u);
    XgArena_Destroy(arena);
}

XG_TEST(Draw, PathArcToSweepDirectionAndOvershoot) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    const float halfPi = 1.5707963267948966f;
    const float twoPi = 6.2831853071795864f;
    const float fourPi = 12.5663706143591729f;

    /* 负扫掠 = 顺时针：终点 (0, -10) */
    XgPath* cw = nullptr;
    CHECK(XgPath_Create(arena, &cw) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(cw, 10.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_ArcTo(cw, 0.0f, 0.0f, 10.0f, 10.0f, -halfPi), XG_OK);
    const XgPointF cwEnd = pointAt(cw, 3);
    CHECK_NEAR(cwEnd.x, 0.0, 1e-3);
    CHECK_NEAR(cwEnd.y, -10.0, 1e-3);

    /* 扫掠超过 2π **不裁剪**（与 AddArc 同约定）：4π ⇒ 8 段，回到起点 */
    XgPath* over = nullptr;
    CHECK(XgPath_Create(arena, &over) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(over, 10.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_ArcTo(over, 0.0f, 0.0f, 10.0f, 10.0f, fourPi), XG_OK);
    uint32_t segCount = 0;
    CHECK_EQ(XgPath_AskSegmentCount(over, &segCount), XG_OK);
    CHECK_EQ(segCount, 9u);  /* MOVE + 8 段 cubic */
    const XgPointF overEnd = pointAt(over, 24);
    CHECK_NEAR(overEnd.x, 10.0, 1e-3);
    CHECK_NEAR(overEnd.y, 0.0, 1e-3);

    /* 零扫掠不是错误（与 AddArc 同约定），且不改动路径 */
    XgPath* zero = nullptr;
    CHECK(XgPath_Create(arena, &zero) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(zero, 10.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_ArcTo(zero, 0.0f, 0.0f, 10.0f, 10.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_AskSegmentCount(zero, &segCount), XG_OK);
    CHECK_EQ(segCount, 1u);

    /* 椭圆弧：rx=20 ry=10，90° ⇒ 终点 (0, 10) */
    XgPath* ell = nullptr;
    CHECK(XgPath_Create(arena, &ell) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(ell, 20.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_ArcTo(ell, 0.0f, 0.0f, 20.0f, 10.0f, halfPi), XG_OK);
    const XgPointF ellEnd = pointAt(ell, 3);
    CHECK_NEAR(ellEnd.x, 0.0, 1e-3);
    CHECK_NEAR(ellEnd.y, 10.0, 1e-3);
    /* 整圆分段数与 AddArc 一致：4 段 */
    XgPath* ellFull = nullptr;
    CHECK(XgPath_Create(arena, &ellFull) == XG_OK);
    CHECK_EQ(XgPath_MoveTo(ellFull, 20.0f, 0.0f), XG_OK);
    CHECK_EQ(XgPath_ArcTo(ellFull, 0.0f, 0.0f, 20.0f, 10.0f, twoPi), XG_OK);
    CHECK_EQ(XgPath_AskSegmentCount(ellFull, &segCount), XG_OK);
    CHECK_EQ(segCount, 5u);
    XgArena_Destroy(arena);
}
