/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPathOps.cpp
 *  模块:   tests（单元测试） / draw（L2 绘制与几何） / pathops（路径布尔运算）
 *  职责:   路径布尔运算（并/交/差/异或）的行为测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **判据不靠"不崩"，靠可证伪的不变量**：① 面积不变量（鞋带公式算出的
 *      结果面积 vs 解析真值）；② **点包含交叉验证**——用**引擎自己的命中判定**
 *      （`XgPath_Contains`，扫描线奇偶规则）测一批采样点，逐点与解析真值比对；
 *      ③ 退化情形（空路径 / 单路径 / 自交 / 相切 / 共边 / 近乎相接）各有
 *      **规定的行为**断言，不是"碰巧的输出"断言。
 *
 *      **每条判据都配阳性对照**：把 Intersect 实现成 Union ⇒ 面积不变量必红；
 *      把精确谓词换成 epsilon 容差 ⇒ "近乎相接"用例必红（见交付报告 §4）。
 *      采样点**刻意避开边界**（半整数步长）⇒ 命中判定的边界二义不会污染真值。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、draw/path、draw/internal/pathops（白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：路径布尔运算）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/XGUI.h"

#include "XGUI/Draw/Path.h"

#include "Draw/Internal/PathOps.h"

#include <math.h>

#include <vector>

namespace {

/// 创建一个带配额的 Arena。
bool makeArena(XgArena** out, size_t capacity) {
    return XgArena_Create(capacity, out) == XG_OK;
}

/// 造一个矩形路径（闭合子路径；方向不影响奇偶填充）。
///
/// @return 失败返回 nullptr（调用方必须先挡哨兵）。
XgPath* makeRect(XgArena* arena, float x, float y, float w, float h) {
    XgPath* p = nullptr;
    if (XgPath_Create(arena, &p) != XG_OK) {
        return nullptr;
    }
    if (XgPath_MoveTo(p, x, y) != XG_OK) {
        return nullptr;
    }
    if (XgPath_LineTo(p, x + w, y) != XG_OK) {
        return nullptr;
    }
    if (XgPath_LineTo(p, x + w, y + h) != XG_OK) {
        return nullptr;
    }
    if (XgPath_LineTo(p, x, y + h) != XG_OK) {
        return nullptr;
    }
    if (XgPath_Close(p) != XG_OK) {
        return nullptr;
    }
    return p;
}

/// 造一条自交路径（"沙漏"：(0,0)→(10,10)→(10,0)→(0,10)）。
XgPath* makeHourglass(XgArena* arena) {
    XgPath* p = nullptr;
    if (XgPath_Create(arena, &p) != XG_OK) {
        return nullptr;
    }
    if (XgPath_MoveTo(p, 0.0f, 0.0f) != XG_OK) {
        return nullptr;
    }
    if (XgPath_LineTo(p, 10.0f, 10.0f) != XG_OK) {
        return nullptr;
    }
    if (XgPath_LineTo(p, 10.0f, 0.0f) != XG_OK) {
        return nullptr;
    }
    if (XgPath_LineTo(p, 0.0f, 10.0f) != XG_OK) {
        return nullptr;
    }
    if (XgPath_Close(p) != XG_OK) {
        return nullptr;
    }
    return p;
}

/// 鞋带公式的叉积项。
inline double crossTerm(double x0, double y0, double x1, double y1) {
    return x0 * y1 - x1 * y0;
}

/// 路径面积（绝对值）。
///
/// 只处理直线段——布尔运算的结果**必是折线多边形**（曲线已展平）⇒ 鞋带
/// 公式给出精确面积。出现曲线段时返回 0（调用方可借此发现"结果不是折线"）。
double pathArea(const XgPath* p) {
    if (p == nullptr) {
        return 0.0;
    }
    uint32_t segCount = 0;
    if (XgPath_AskSegmentCount(p, &segCount) != XG_OK) {
        return 0.0;
    }
    double sum = 0.0;
    double cx = 0.0;
    double cy = 0.0;
    double sx = 0.0;
    double sy = 0.0;
    bool have = false;
    bool closed = true;
    uint32_t pt = 0;
    for (uint32_t i = 0; i < segCount; ++i) {
        XgPathVerb verb = XG_PATH_VERB_MOVE;
        uint32_t count = 0;
        if (XgPath_AskSegment(p, i, &verb, &count) != XG_OK) {
            return 0.0;
        }
        if (verb == XG_PATH_VERB_QUAD || verb == XG_PATH_VERB_CUBIC) {
            return 0.0;  // 结果里不该有曲线段
        }
        if (verb == XG_PATH_VERB_MOVE) {
            if (have && !closed) {
                sum += crossTerm(cx, cy, sx, sy);
            }
            XgPointF q;
            if (XgPath_AskPoint(p, pt, &q) != XG_OK) {
                return 0.0;
            }
            pt += 1u;
            cx = q.x;
            cy = q.y;
            sx = q.x;
            sy = q.y;
            have = true;
            closed = false;
        } else if (verb == XG_PATH_VERB_LINE) {
            XgPointF q;
            if (XgPath_AskPoint(p, pt, &q) != XG_OK) {
                return 0.0;
            }
            pt += 1u;
            sum += crossTerm(cx, cy, q.x, q.y);
            cx = q.x;
            cy = q.y;
        } else if (verb == XG_PATH_VERB_CLOSE) {
            sum += crossTerm(cx, cy, sx, sy);
            cx = sx;
            cy = sy;
            closed = true;
        }
    }
    if (have && !closed) {
        sum += crossTerm(cx, cy, sx, sy);
    }
    return fabs(sum) * 0.5;
}

/// 路径点数。
uint32_t pathPointCount(const XgPath* p) {
    uint32_t n = 0;
    uint32_t segCount = 0;
    if (p == nullptr || XgPath_AskSegmentCount(p, &segCount) != XG_OK) {
        return 0u;
    }
    for (uint32_t i = 0; i < segCount; ++i) {
        XgPathVerb verb = XG_PATH_VERB_MOVE;
        uint32_t count = 0;
        if (XgPath_AskSegment(p, i, &verb, &count) != XG_OK) {
            return 0u;
        }
        n += count;
    }
    return n;
}

/// 点是否在矩形内（解析真值；边界按"不在内"处理——采样点刻意避开边界）。
bool inRect(float x, float y, float rx, float ry, float rw, float rh) {
    return x > rx && x < rx + rw && y > ry && y < ry + rh;
}

/// 采样网格上的"命中判定 vs 解析真值"比对。
///
/// @return 不一致的点数（0 = 全部一致）。
///
/// ⚠ 同时返回采样点总数与"落在结果内/外"的点数 ⇒ 调用方能证明**采样真的
///   跑过且两类点都出现过**（否则"全一致"可能是恒真断言）。
int compareWithAnalytic(const XgPath* result, float x0, float y0, float x1, float y1,
                        bool (*truth)(float, float), int* sampled, int* insideCount,
                        int* outsideCount) {
    int mismatch = 0;
    int total = 0;
    int inside = 0;
    int outside = 0;
    /* ⚠ 采样点必须**避开所有边界**（矩形边都在整数坐标上）⇒ 网格偏移 0.25。
     *   否则落在边界上的点会让"奇偶命中判定"本身二义 ⇒ 误报成不一致。 */
    for (float y = y0 + 0.25f; y <= y1; y += 0.5f) {
        for (float x = x0 + 0.25f; x <= x1; x += 0.5f) {
            const bool expect = truth(x, y);
            const bool got = XgPath_Contains(result, x, y);
            total += 1;
            if (expect) {
                inside += 1;
            } else {
                outside += 1;
            }
            if (expect != got) {
                mismatch += 1;
            }
        }
    }
    if (sampled != nullptr) {
        *sampled = total;
    }
    if (insideCount != nullptr) {
        *insideCount = inside;
    }
    if (outsideCount != nullptr) {
        *outsideCount = outside;
    }
    return mismatch;
}

/// 两个矩形的解析并集（矩形 A = [0,10]²，B = [5,15]² ⇒ 重叠 5×5 = 25）。
bool truthUnion(float x, float y) {
    return inRect(x, y, 0.0f, 0.0f, 10.0f, 10.0f) || inRect(x, y, 5.0f, 5.0f, 10.0f, 10.0f);
}

/// 两个矩形的解析交集。
bool truthIntersect(float x, float y) {
    return inRect(x, y, 0.0f, 0.0f, 10.0f, 10.0f) && inRect(x, y, 5.0f, 5.0f, 10.0f, 10.0f);
}

/// 两个矩形的解析差集（A − B）。
bool truthSubtract(float x, float y) {
    return inRect(x, y, 0.0f, 0.0f, 10.0f, 10.0f) && !inRect(x, y, 5.0f, 5.0f, 10.0f, 10.0f);
}

/// 两个矩形的解析异或（恰在一个内）。
bool truthXor(float x, float y) {
    return inRect(x, y, 0.0f, 0.0f, 10.0f, 10.0f) != inRect(x, y, 5.0f, 5.0f, 10.0f, 10.0f);
}

/// 造一条"带洞"的路径（外方 [0,10]² + 内方 [3,7]²，两条子路径）。
///
/// ⚠ 奇偶规则下，内方是**洞**（环带被填、内方为空）⇒ 与"非零绕数"相反。
XgPath* makeRing(XgArena* arena) {
    XgPath* p = makeRect(arena, 0.0f, 0.0f, 10.0f, 10.0f);
    if (p == nullptr) {
        return nullptr;
    }
    if (XgPath_MoveTo(p, 3.0f, 3.0f) != XG_OK) {
        return nullptr;
    }
    if (XgPath_LineTo(p, 7.0f, 3.0f) != XG_OK) {
        return nullptr;
    }
    if (XgPath_LineTo(p, 7.0f, 7.0f) != XG_OK) {
        return nullptr;
    }
    if (XgPath_LineTo(p, 3.0f, 7.0f) != XG_OK) {
        return nullptr;
    }
    if (XgPath_Close(p) != XG_OK) {
        return nullptr;
    }
    return p;
}

/// 造一条含二次贝塞尔的路径（曲线会被展平成折线）。
///
/// 区域 = 曲线 (0,0)→(20,20)（控制点 (20,0)）与直线 (20,20)→(0,20) 围成，
/// 解析面积 = 800·(1 − 1/2 − 1/3 + 1/4) = 1000/3 ≈ 333.3333。
XgPath* makeQuadCurve(XgArena* arena) {
    XgPath* p = nullptr;
    if (XgPath_Create(arena, &p) != XG_OK) {
        return nullptr;
    }
    if (XgPath_MoveTo(p, 0.0f, 0.0f) != XG_OK) {
        return nullptr;
    }
    if (XgPath_QuadTo(p, 20.0f, 0.0f, 20.0f, 20.0f) != XG_OK) {
        return nullptr;
    }
    if (XgPath_LineTo(p, 0.0f, 20.0f) != XG_OK) {
        return nullptr;
    }
    if (XgPath_Close(p) != XG_OK) {
        return nullptr;
    }
    return p;
}

/// 造一条含指定段数的折线（用于复杂度闸门）。
///
/// @param[in] segments 线段数（= 顶点数 − 1）。
/// @return 失败返回 nullptr。
XgPath* makeManySegments(XgArena* arena, uint32_t segments) {
    XgPath* p = nullptr;
    if (XgPath_Create(arena, &p) != XG_OK) {
        return nullptr;
    }
    if (XgPath_MoveTo(p, 0.0f, 0.0f) != XG_OK) {
        return nullptr;
    }
    for (uint32_t i = 0; i < segments; ++i) {
        /* 沿 x 轴排开（步长极小也没关系：只测"段数超限"这条路） */
        if (XgPath_LineTo(p, static_cast<float>(i) * 0.001f, 0.0f) != XG_OK) {
            return nullptr;
        }
    }
    return p;
}

/// 单个矩形的解析真值。
bool truthRectA(float x, float y) {
    return inRect(x, y, 0.0f, 0.0f, 10.0f, 10.0f);
}

/// 单个矩形的解析真值（第二个矩形）。
bool truthRectB(float x, float y) {
    return inRect(x, y, 5.0f, 5.0f, 10.0f, 10.0f);
}

}  // namespace

XG_TEST(PathOps, UnionAreaMatchesInclusionExclusion) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* a = makeRect(arena, 0.0f, 0.0f, 10.0f, 10.0f);
    XgPath* b = makeRect(arena, 5.0f, 5.0f, 10.0f, 10.0f);
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(a != nullptr);
    CHECK(b != nullptr);
    if (a == nullptr || b == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    /* 公共面导出必须是真实现（不再是桩） */
    CHECK_EQ(XgPath_Union(a, b, r), XG_OK);
    /* |A| + |B| − |A∩B| = 100 + 100 − 25 */
    CHECK_NEAR(pathArea(r), 175.0, 1e-6);

    /* 层内四操作与公共面同源 ⇒ 面积必须一致 */
    XgPath* r2 = nullptr;
    CHECK(XgPath_Create(arena, &r2) == XG_OK);
    CHECK(r2 != nullptr);
    if (r2 != nullptr) {
        CHECK_EQ(xgpathops::unionOp(a, b, r2), XG_OK);
        CHECK_NEAR(pathArea(r2), 175.0, 1e-6);
        CHECK(XgPath_Equal(r, r2));
    }
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, IntersectAreaEqualsOverlap) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* a = makeRect(arena, 0.0f, 0.0f, 10.0f, 10.0f);
    XgPath* b = makeRect(arena, 5.0f, 5.0f, 10.0f, 10.0f);
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(a != nullptr);
    CHECK(b != nullptr);
    if (a == nullptr || b == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    CHECK_EQ(xgpathops::intersectOp(a, b, r), XG_OK);
    CHECK_NEAR(pathArea(r), 25.0, 1e-6);
    /* 交集必须**小于**并集（把 Intersect 误实现成 Union ⇒ 此处必红） */
    XgPath* u = nullptr;
    CHECK(XgPath_Create(arena, &u) == XG_OK);
    CHECK(u != nullptr);
    if (u != nullptr) {
        CHECK_EQ(xgpathops::unionOp(a, b, u), XG_OK);
        CHECK(pathArea(r) < pathArea(u));
    }
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, SubtractAreaEqualsDifference) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* a = makeRect(arena, 0.0f, 0.0f, 10.0f, 10.0f);
    XgPath* b = makeRect(arena, 5.0f, 5.0f, 10.0f, 10.0f);
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(a != nullptr);
    CHECK(b != nullptr);
    if (a == nullptr || b == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    CHECK_EQ(xgpathops::subtractOp(a, b, r), XG_OK);
    /* |A − B| = |A| − |A∩B| = 100 − 25 */
    CHECK_NEAR(pathArea(r), 75.0, 1e-6);
    /* 顺序不可交换：A − B ≠ B − A */
    XgPath* rev = nullptr;
    CHECK(XgPath_Create(arena, &rev) == XG_OK);
    CHECK(rev != nullptr);
    if (rev != nullptr) {
        CHECK_EQ(xgpathops::subtractOp(b, a, rev), XG_OK);
        CHECK_NEAR(pathArea(rev), 75.0, 1e-6);
        CHECK(!XgPath_Equal(r, rev));
    }
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, XorAreaEqualsSymmetricDifference) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* a = makeRect(arena, 0.0f, 0.0f, 10.0f, 10.0f);
    XgPath* b = makeRect(arena, 5.0f, 5.0f, 10.0f, 10.0f);
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(a != nullptr);
    CHECK(b != nullptr);
    if (a == nullptr || b == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    CHECK_EQ(xgpathops::xorOp(a, b, r), XG_OK);
    /* |A △ B| = |A| + |B| − 2|A∩B| = 100 + 100 − 50 */
    CHECK_NEAR(pathArea(r), 150.0, 1e-6);
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, ContainmentMatchesAnalyticTruthForAllFourOps) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* a = makeRect(arena, 0.0f, 0.0f, 10.0f, 10.0f);
    XgPath* b = makeRect(arena, 5.0f, 5.0f, 10.0f, 10.0f);
    CHECK(a != nullptr);
    CHECK(b != nullptr);
    if (a == nullptr || b == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    struct Case {
        xgpathops::BoolOp op;
        bool (*truth)(float, float);
        const char* name;
    };
    const Case cases[4] = {
        {xgpathops::BoolOp::Union, truthUnion, "union"},
        {xgpathops::BoolOp::Intersect, truthIntersect, "intersect"},
        {xgpathops::BoolOp::Subtract, truthSubtract, "subtract"},
        {xgpathops::BoolOp::Xor, truthXor, "xor"},
    };
    for (int i = 0; i < 4; ++i) {
        XgPath* r = nullptr;
        CHECK(XgPath_Create(arena, &r) == XG_OK);
        CHECK(r != nullptr);
        if (r == nullptr) {
            continue;
        }
        CHECK_EQ(xgpathops::booleanOp(a, b, r, cases[i].op), XG_OK);
        int sampled = 0;
        int inside = 0;
        int outside = 0;
        const int mismatch = compareWithAnalytic(r, -2.0f, -2.0f, 17.0f, 17.0f, cases[i].truth,
                                                 &sampled, &inside, &outside);
        /* 采样必须真的跑过，且"内/外"两类点都出现过 ⇒ 断言不是恒真 */
        CHECK(sampled > 100);
        CHECK(inside > 0);
        CHECK(outside > 0);
        CHECK_EQ(mismatch, 0);
    }
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, EmptyPathSemanticsAreDetermined) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* empty = nullptr;
    XgPath* b = makeRect(arena, 5.0f, 5.0f, 10.0f, 10.0f);
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &empty) == XG_OK);
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(empty != nullptr);
    CHECK(b != nullptr);
    if (empty == nullptr || b == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    /* 空路径没有可绘制段 ⇒ 并/异或 = 对方，交/差 = 空集 */
    CHECK_EQ(xgpathops::unionOp(empty, b, r), XG_OK);
    CHECK_NEAR(pathArea(r), 100.0, 1e-6);
    /* 命中判定与解析真值一致（结果就是 B 本身：B = [5,15]²） */
    int sampled = 0;
    int inside = 0;
    int outside = 0;
    const int mismatch = compareWithAnalytic(r, 2.0f, 2.0f, 17.0f, 17.0f, truthRectB, &sampled,
                                             &inside, &outside);
    CHECK(sampled > 100);
    CHECK(inside > 0);
    CHECK(outside > 0);
    CHECK_EQ(mismatch, 0);
    CHECK_EQ(xgpathops::xorOp(empty, b, r), XG_OK);
    CHECK_NEAR(pathArea(r), 100.0, 1e-6);
    CHECK_EQ(xgpathops::intersectOp(empty, b, r), XG_OK);
    CHECK_NEAR(pathArea(r), 0.0, 1e-9);
    CHECK_EQ(xgpathops::subtractOp(empty, b, r), XG_OK);
    CHECK_NEAR(pathArea(r), 0.0, 1e-9);
    /* 交换律：空 ∪ B 与 B ∪ 空 同面积 */
    CHECK_EQ(xgpathops::unionOp(b, empty, r), XG_OK);
    CHECK_NEAR(pathArea(r), 100.0, 1e-6);
    /* 两个空路径 ⇒ 空集（成功，不是失败） */
    XgPath* empty2 = nullptr;
    CHECK(XgPath_Create(arena, &empty2) == XG_OK);
    CHECK(empty2 != nullptr);
    if (empty2 != nullptr) {
        CHECK_EQ(XgPath_Union(empty, empty2, r), XG_OK);
        CHECK_NEAR(pathArea(r), 0.0, 1e-9);
        CHECK_EQ(pathPointCount(r), 0u);
    }
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, SinglePathSemanticsAreDetermined) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* a = makeRect(arena, 0.0f, 0.0f, 10.0f, 10.0f);
    XgPath* empty = nullptr;
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &empty) == XG_OK);
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(a != nullptr);
    CHECK(empty != nullptr);
    if (a == nullptr || empty == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    /* 单路径（对方为空）：并/差/异或 = 自身，交 = 空集 */
    CHECK_EQ(xgpathops::unionOp(a, empty, r), XG_OK);
    CHECK_NEAR(pathArea(r), 100.0, 1e-6);
    CHECK_EQ(xgpathops::subtractOp(a, empty, r), XG_OK);
    CHECK_NEAR(pathArea(r), 100.0, 1e-6);
    CHECK_EQ(xgpathops::xorOp(a, empty, r), XG_OK);
    CHECK_NEAR(pathArea(r), 100.0, 1e-6);
    CHECK_EQ(xgpathops::intersectOp(a, empty, r), XG_OK);
    CHECK_NEAR(pathArea(r), 0.0, 1e-9);
    /* 命中判定与解析真值一致（结果就是 A 本身） */
    int sampled = 0;
    int inside = 0;
    int outside = 0;
    CHECK_EQ(xgpathops::unionOp(a, empty, r), XG_OK);
    const int mismatch = compareWithAnalytic(r, -2.0f, -2.0f, 12.0f, 12.0f, truthRectA, &sampled,
                                             &inside, &outside);
    CHECK(sampled > 100);
    CHECK(inside > 0);
    CHECK(outside > 0);
    CHECK_EQ(mismatch, 0);
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, SharedEdgeIsNotPartOfUnionBoundary) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    /* 两个**共边**的方块（x = 10 是公共边） */
    XgPath* a = makeRect(arena, 0.0f, 0.0f, 10.0f, 10.0f);
    XgPath* b = makeRect(arena, 10.0f, 0.0f, 10.0f, 10.0f);
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(a != nullptr);
    CHECK(b != nullptr);
    if (a == nullptr || b == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    CHECK_EQ(xgpathops::unionOp(a, b, r), XG_OK);
    /* 并集 = 20×10 的一个矩形 ⇒ 面积 200 */
    CHECK_NEAR(pathArea(r), 200.0, 1e-6);
    /* 公共边**不得留在结果边界上**：若被误留，边界会在 (10,0)/(10,10) 处"打褶"
     * ⇒ 顶点数变成 8；正确结果是 6 个顶点（(10,0) 是共线的中间点，保留）。 */
    CHECK(pathPointCount(r) <= 6u);
    /* 公共边两侧都在结果内（这是"公共边不在边界上"的语义判据） */
    CHECK(XgPath_Contains(r, 9.99f, 5.0f));
    CHECK(XgPath_Contains(r, 10.01f, 5.0f));
    /* 交集 = 空集（只共边不共面） */
    CHECK_EQ(xgpathops::intersectOp(a, b, r), XG_OK);
    CHECK_NEAR(pathArea(r), 0.0, 1e-9);
    /* 差集 A − B = A 本身 */
    CHECK_EQ(xgpathops::subtractOp(a, b, r), XG_OK);
    CHECK_NEAR(pathArea(r), 100.0, 1e-6);
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, CornerTouchingPathsAreDetermined) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    /* 两个**只在角上相切**的方块 */
    XgPath* a = makeRect(arena, 0.0f, 0.0f, 10.0f, 10.0f);
    XgPath* b = makeRect(arena, 10.0f, 10.0f, 10.0f, 10.0f);
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(a != nullptr);
    CHECK(b != nullptr);
    if (a == nullptr || b == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    CHECK_EQ(xgpathops::unionOp(a, b, r), XG_OK);
    CHECK_NEAR(pathArea(r), 200.0, 1e-6);
    /* 并集里两块都在（相切点本身按"边界二义"避开） */
    CHECK(XgPath_Contains(r, 5.0f, 5.0f));
    CHECK(XgPath_Contains(r, 15.0f, 15.0f));
    CHECK(!XgPath_Contains(r, 12.0f, 5.0f));
    /* 交集为空（相切不共面） */
    CHECK_EQ(xgpathops::intersectOp(a, b, r), XG_OK);
    CHECK_NEAR(pathArea(r), 0.0, 1e-9);
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, SelfIntersectingPathKeepsEvenOddRegion) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* hour = makeHourglass(arena);
    XgPath* empty = nullptr;
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &empty) == XG_OK);
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(hour != nullptr);
    CHECK(empty != nullptr);
    if (hour == nullptr || empty == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    /* 自交路径按**奇偶规则**填 ⇒ 两个"叶瓣"各 25 ⇒ 面积 50 */
    CHECK_EQ(xgpathops::unionOp(hour, empty, r), XG_OK);
    CHECK_NEAR(pathArea(r), 50.0, 1e-6);
    /* 两个叶瓣内部在内，两叶之间在外 */
    CHECK(XgPath_Contains(r, 2.0f, 5.0f));
    CHECK(XgPath_Contains(r, 8.0f, 5.0f));
    CHECK(!XgPath_Contains(r, 5.0f, 1.0f));
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, NearTouchingEdgesAreNotMergedByEpsilon) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    /* B 的左边在 A 的右边**内侧 1 个定点单位**（1.5e-5 用户单位）——
     * 若谓词用 epsilon 容差，两者会被判成"重合"⇒ 交集会塌成 0。 */
    XgPath* a = makeRect(arena, 0.0f, 0.0f, 10.0f, 10.0f);
    XgPath* b = makeRect(arena, 9.9999847f, 0.0f, 10.0f, 10.0f);
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(a != nullptr);
    CHECK(b != nullptr);
    if (a == nullptr || b == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    /* 精确判定：交集是 1 定点单位宽的薄条 ⇒ 面积 = 10 / 65536（epsilon 实现给 0） */
    CHECK_EQ(xgpathops::intersectOp(a, b, r), XG_OK);
    CHECK_NEAR(pathArea(r), 1.52587890625e-4, 1e-8);
    /* 并集 = 两者之和 − 交集 */
    CHECK_EQ(xgpathops::unionOp(a, b, r), XG_OK);
    CHECK_NEAR(pathArea(r), 199.99984741210938, 1e-6);
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, ResultIsClosedPolygonAndBadParamsRejected) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* a = makeRect(arena, 0.0f, 0.0f, 10.0f, 10.0f);
    XgPath* b = makeRect(arena, 5.0f, 5.0f, 10.0f, 10.0f);
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(a != nullptr);
    CHECK(b != nullptr);
    if (a == nullptr || b == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    CHECK_EQ(XgPath_Union(a, b, r), XG_OK);
    /* 结果结构：每条子路径以 MOVE 开始、以 CLOSE 结束，且不含曲线段 */
    uint32_t segCount = 0;
    CHECK_EQ(XgPath_AskSegmentCount(r, &segCount), XG_OK);
    CHECK(segCount > 0u);
    uint32_t moves = 0;
    uint32_t closes = 0;
    uint32_t lines = 0;
    for (uint32_t i = 0; i < segCount; ++i) {
        XgPathVerb verb = XG_PATH_VERB_MOVE;
        uint32_t count = 0;
        CHECK_EQ(XgPath_AskSegment(r, i, &verb, &count), XG_OK);
        if (verb == XG_PATH_VERB_MOVE) {
            moves += 1u;
            CHECK_EQ(count, 1u);
        } else if (verb == XG_PATH_VERB_CLOSE) {
            closes += 1u;
            CHECK_EQ(count, 0u);
        } else if (verb == XG_PATH_VERB_LINE) {
            lines += 1u;
            CHECK_EQ(count, 1u);
        }
    }
    CHECK(moves > 0u);
    CHECK_EQ(moves, closes);
    CHECK(lines > 0u);
    /* 失败契约：空指针 / 源与目标同一路径 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgPath_Union(nullptr, b, r), XG_BAD_PARAM);
    CHECK_EQ(XgPath_Union(a, nullptr, r), XG_BAD_PARAM);
    CHECK_EQ(XgPath_Union(a, b, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgPath_Union(a, r, r), XG_BAD_PARAM);
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, NestedContoursKeepEvenOddHoleSemantics) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* ring = makeRing(arena);
    XgPath* empty = nullptr;
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &empty) == XG_OK);
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(ring != nullptr);
    CHECK(empty != nullptr);
    if (ring == nullptr || empty == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    /* 两条子路径（外方 + 内方）⇒ 奇偶规则 ⇒ 内方是**洞** ⇒ 面积 = 100 − 16 */
    CHECK_EQ(xgpathops::unionOp(ring, empty, r), XG_OK);
    CHECK_NEAR(pathArea(r), 84.0, 1e-6);
    /* 环带在内、内方在外 */
    CHECK(XgPath_Contains(r, 1.0f, 5.0f));
    CHECK(!XgPath_Contains(r, 5.0f, 5.0f));
    /* 结果的子路径数 = 2（外轮廓 + 洞轮廓）⇒ 洞没被吞掉 */
    uint32_t segCount = 0;
    CHECK_EQ(XgPath_AskSegmentCount(r, &segCount), XG_OK);
    uint32_t moves = 0;
    for (uint32_t i = 0; i < segCount; ++i) {
        XgPathVerb verb = XG_PATH_VERB_MOVE;
        uint32_t count = 0;
        CHECK_EQ(XgPath_AskSegment(r, i, &verb, &count), XG_OK);
        if (verb == XG_PATH_VERB_MOVE) {
            moves += 1u;
        }
    }
    CHECK_EQ(moves, 2u);
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, CurvedInputIsFlattenedToPolygonWithExpectedArea) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 20));
    XgPath* curve = makeQuadCurve(arena);
    XgPath* empty = nullptr;
    XgPath* r = nullptr;
    CHECK(XgPath_Create(arena, &empty) == XG_OK);
    CHECK(XgPath_Create(arena, &r) == XG_OK);
    CHECK(curve != nullptr);
    CHECK(empty != nullptr);
    if (curve == nullptr || empty == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    /* 曲线被展平成折线 ⇒ 结果是**折线多边形**，面积逼近解析值 1000/3 */
    CHECK_EQ(xgpathops::unionOp(curve, empty, r), XG_OK);
    CHECK_NEAR(pathArea(r), 333.3333333333, 1.0);
    /* 结果里不得出现曲线段（展平是"输出契约"的一部分） */
    uint32_t segCount = 0;
    CHECK_EQ(XgPath_AskSegmentCount(r, &segCount), XG_OK);
    for (uint32_t i = 0; i < segCount; ++i) {
        XgPathVerb verb = XG_PATH_VERB_MOVE;
        uint32_t count = 0;
        CHECK_EQ(XgPath_AskSegment(r, i, &verb, &count), XG_OK);
        CHECK(verb != XG_PATH_VERB_QUAD);
        CHECK(verb != XG_PATH_VERB_CUBIC);
    }
    XgArena_Destroy(arena);
}

XG_TEST(PathOps, SegmentCountLimitRejectsWithoutWritingDst) {
    XgArena* arena = nullptr;
    CHECK(makeArena(&arena, 1u << 22));
    /* 段数超出 O(n²) 剖分上限（4096）⇒ XG_RANGE，且**失败不写出参** */
    XgPath* huge = makeManySegments(arena, 5000u);
    XgPath* empty = nullptr;
    XgPath* r = makeRect(arena, 1.0f, 1.0f, 2.0f, 2.0f);
    CHECK(XgPath_Create(arena, &empty) == XG_OK);
    CHECK(huge != nullptr);
    CHECK(empty != nullptr);
    CHECK(r != nullptr);
    if (huge == nullptr || empty == nullptr || r == nullptr) {
        XgArena_Destroy(arena);
        return;
    }
    uint32_t before = 0;
    CHECK_EQ(XgPath_AskSegmentCount(r, &before), XG_OK);
    CHECK(before > 0u);
    CHECK_EQ(xgpathops::unionOp(huge, empty, r), XG_RANGE);
    uint32_t after = 0;
    CHECK_EQ(XgPath_AskSegmentCount(r, &after), XG_OK);
    CHECK_EQ(after, before);  // 失败不写出参
    XgArena_Destroy(arena);
}
