/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PathOps.cpp
 *  模块:   draw（L2 绘制与几何） / pathops（路径布尔运算）
 *  职责:   四则路径布尔运算（并/交/差/异或）的精确实现
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **算法 = 平面剖分（arrangement）+ 标签比较**：① 把两条路径展平成线段；
 *      ② 求出所有线段对（含各自内部）的交点并把线段切成"片段"；③ 片段合并成
 *      平面图的边（同端点的片段合并，记录 A/B 各自沿它经过的次数）；④ 每条边
 *      两侧各取一个标签（在 A 内？ 在 B 内？）——标签由**精确整数**的射线交点
 *      计数给出；⑤ 四个操作统一成"比较两侧标签"：并 = A∨B、交 = A∧B、
 *      差 = A∧¬B、异或 = A⊕B；⑥ 结果边界按"结果区在左"定向后逐环追踪。
 *
 *      **符号判定不用 epsilon**：坐标先平移（去负）再按 2 的幂缩放，跨度上限
 *      2^29 定点单位 ⇒ 任意差值 <= 跨度、叉积 <= 2·跨度² ⇒ int64 足够。所有
 *      "是否相交/在左/在右/穿过顶点"的判定都是**整数符号比较**，退化情形
 *      （共线、相切、共边、自交）的结果是确定的。交点的**坐标**用 double
 *      计算后取整（位置量化，误差 <= 1/65536 用户单位），符号判定不依赖它。
 *
 *      **代价与边界**：O(n²) 剖分（n = 线段数），线段数超上限返回 XG_RANGE；
 *      曲线按自适应细分展平（误差 <= 0.25px 量级）⇒ 输出是折线多边形；
 *      射线方向若在有限候选内仍"退化"（穿过顶点/与边共线）⇒ 返回
 *      XG_UNSUPPORTED（宁可判不了，也不产出可能错的路径）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/path、draw/geometry
 *  导出:   xgpathops::booleanOp
 *  不变量: 失败不写出参；成功时结果路径只含 MOVE/LINE/CLOSE；结果路径的奇偶
 *          填充 == 四个操作的解析真值
 *  线程:   reentrant（无共享可变状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：路径布尔运算）
 *============================================================================*/
#include "Draw/Internal/PathOps.h"

#include <math.h>

#include <algorithm>
#include <map>
#include <utility>
#include <vector>

namespace {

/* ── 精确整数几何 ───────────────────────────────────────────────────────────
 * 坐标是**平移并按 2 的幂缩放后**的定点整数：平移去负、缩放把跨度压到
 * kMaxSpan 以内 ⇒ 任意差值的绝对值 <= 跨度、叉积 <= 2·跨度² <= 2^59 ⇒
 * int64 足够，**所有符号判定都是精确整数运算**。
 * ---------------------------------------------------------------------- */

/// 坐标跨度上限（定点单位）：叉积 <= 2·跨度²，跨度 = 2^28 ⇒ <= 2^57（int64 余量充足）。
constexpr int64_t kMaxSpan = 1LL << 28;

/// 线段数上限（O(n²) 剖分的复杂度闸门）。
constexpr size_t kMaxSegments = 4096;

/// 射线方向候选个数（每个候选在左半平面内绕转，避开退化）。
constexpr int kRayCandidates = 17;

/// 整点（平移+缩放后的定点坐标）。
struct IPoint {
    int64_t x;
    int64_t y;
};

/// 二维叉积（精确整数）。
inline int64_t crossv(int64_t ax, int64_t ay, int64_t bx, int64_t by) {
    return ax * by - ay * bx;
}

/// 展平后的输入线段（owner：0 = A，1 = B）。
struct Seg {
    IPoint a;
    IPoint b;
    uint8_t owner;
};

/// 合并后的边（片段）：countA/countB = 两条路径的边界沿它经过的次数。
struct MergedEdge {
    int32_t v0;
    int32_t v1;
    uint8_t countA;
    uint8_t countB;
};

/// 结果边（已定向：结果区在**左**）。
struct ResultEdge {
    int32_t from;
    int32_t to;
};

/// 点相等（精确）。
inline bool samePoint(const IPoint& p, const IPoint& q) {
    return p.x == q.x && p.y == q.y;
}

/// 点的字典序（用于排序去重）。
inline bool pointLess(const IPoint& p, const IPoint& q) {
    if (p.x != q.x) {
        return p.x < q.x;
    }
    return p.y < q.y;
}

/// 方向向量的逆时针序比较（半平面 + 叉积；精确整数）。
///
/// 角度区间取 [0, 2π)：上半平面（含 +X 轴）在前。
inline bool angleLess(int64_t ax, int64_t ay, int64_t bx, int64_t by) {
    const bool ha = (ay > 0) || (ay == 0 && ax > 0);
    const bool hb = (by > 0) || (by == 0 && bx > 0);
    if (ha != hb) {
        return ha;
    }
    return crossv(ax, ay, bx, by) > 0;
}

/// 包围盒（定点单位）。
struct Box {
    int64_t minX;
    int64_t minY;
    int64_t maxX;
    int64_t maxY;
    bool valid;
};

/// 路径**控制点**包围盒（曲线的极值点必在控制多边形内 ⇒ 是曲线的外包盒）。
Box controlBounds(const XgPath* p) {
    Box b;
    b.minX = 0;
    b.minY = 0;
    b.maxX = 0;
    b.maxY = 0;
    b.valid = false;
    for (uint32_t i = 0; i < p->pointCount; ++i) {
        const int64_t x = static_cast<int64_t>(p->points[i].x);
        const int64_t y = static_cast<int64_t>(p->points[i].y);
        if (!b.valid) {
            b.minX = x;
            b.minY = y;
            b.maxX = x;
            b.maxY = y;
            b.valid = true;
            continue;
        }
        if (x < b.minX) {
            b.minX = x;
        }
        if (x > b.maxX) {
            b.maxX = x;
        }
        if (y < b.minY) {
            b.minY = y;
        }
        if (y > b.maxY) {
            b.maxY = y;
        }
    }
    return b;
}

/// 坐标域（平移原点 + 缩放档位）。
struct Frame {
    int64_t ox;
    int64_t oy;
    int32_t shift;
};

/// 计算两条路径的公共坐标域：平移去负 + 按 2 的幂缩放到跨度上限内。
Frame makeFrame(const Box& a, const Box& b) {
    Frame f;
    f.ox = 0;
    f.oy = 0;
    f.shift = 0;
    if (!a.valid && !b.valid) {
        return f;
    }
    int64_t minX = 0;
    int64_t minY = 0;
    int64_t maxX = 0;
    int64_t maxY = 0;
    bool valid = false;
    const Box* boxes[2] = {&a, &b};
    for (int i = 0; i < 2; ++i) {
        const Box& bx = *boxes[i];
        if (!bx.valid) {
            continue;
        }
        if (!valid) {
            minX = bx.minX;
            minY = bx.minY;
            maxX = bx.maxX;
            maxY = bx.maxY;
            valid = true;
            continue;
        }
        minX = std::min(minX, bx.minX);
        minY = std::min(minY, bx.minY);
        maxX = std::max(maxX, bx.maxX);
        maxY = std::max(maxY, bx.maxY);
    }
    f.ox = minX;
    f.oy = minY;
    int64_t span = std::max(maxX - minX, maxY - minY);
    while (span > kMaxSpan) {
        span = (span + 1) / 2;
        f.shift += 1;
    }
    return f;
}

/// 把定点坐标映射进坐标域（平移 + 缩放，四舍五入）。
IPoint toDomain(const Frame& f, int64_t fx, int64_t fy) {
    IPoint p;
    int64_t vx = fx - f.ox;
    int64_t vy = fy - f.oy;
    if (f.shift > 0) {
        const int64_t half = static_cast<int64_t>(1) << (f.shift - 1);
        vx = (vx + half) >> f.shift;
        vy = (vy + half) >> f.shift;
    }
    p.x = vx;
    p.y = vy;
    return p;
}

/// 把坐标域里的坐标映射回原始定点坐标（缩放还原）。
int32_t fromDomain(const Frame& f, int64_t v) {
    int64_t r = f.ox + (v << f.shift);
    if (r > 2147483647LL) {
        r = 2147483647LL;
    }
    if (r < -2147483648LL) {
        r = -2147483648LL;
    }
    return static_cast<int32_t>(r);
}

/// 把路径展平成线段序列（曲线按自适应细分摊平）。
///
/// @param[in]  p     路径。
/// @param[in]  owner 归属标记（0 = A，1 = B）。
/// @param[in]  f     坐标域。
/// @param[out] out   线段序列。
void collectSegments(const XgPath* p, uint8_t owner, const Frame& f, std::vector<Seg>* out) {
    float flat[2u * (XG_PATH_MAX_SUBDIVISION + 1u)];
    IPoint cur{0, 0};
    IPoint start{0, 0};
    float curFx = 0.0f;
    float curFy = 0.0f;
    float startFx = 0.0f;
    float startFy = 0.0f;
    bool have = false;
    bool closed = true;
    uint32_t pt = 0;

    auto emit = [&out, owner](const IPoint& from, const IPoint& to) {
        if (from.x == to.x && from.y == to.y) {
            return;  // 零长段：无几何意义
        }
        Seg s;
        s.a = from;
        s.b = to;
        s.owner = owner;
        out->push_back(s);
    };

    for (uint32_t i = 0; i < p->verbCount; ++i) {
        switch (p->verbs[i]) {
            case XG_PATH_VERB_MOVE: {
                const IPoint np = toDomain(f, static_cast<int64_t>(p->points[pt].x),
                                           static_cast<int64_t>(p->points[pt].y));
                pt += 1u;
                cur = np;
                start = np;
                curFx = xgdraw::fromFixed(p->points[pt - 1u].x);
                curFy = xgdraw::fromFixed(p->points[pt - 1u].y);
                startFx = curFx;
                startFy = curFy;
                have = true;
                closed = false;
                break;
            }
            case XG_PATH_VERB_LINE: {
                const IPoint np = toDomain(f, static_cast<int64_t>(p->points[pt].x),
                                           static_cast<int64_t>(p->points[pt].y));
                pt += 1u;
                if (have) {
                    emit(cur, np);
                }
                cur = np;
                curFx = xgdraw::fromFixed(p->points[pt - 1u].x);
                curFy = xgdraw::fromFixed(p->points[pt - 1u].y);
                break;
            }
            case XG_PATH_VERB_QUAD: {
                const float p1x = xgdraw::fromFixed(p->points[pt].x);
                const float p1y = xgdraw::fromFixed(p->points[pt].y);
                const float p2x = xgdraw::fromFixed(p->points[pt + 1u].x);
                const float p2y = xgdraw::fromFixed(p->points[pt + 1u].y);
                pt += 2u;
                if (!have) {
                    break;
                }
                const float p0[2] = {curFx, curFy};
                const float p1[2] = {p1x, p1y};
                const float p2[2] = {p2x, p2y};
                uint32_t n = 0;
                xgdraw::flattenQuad(p0, p1, p2, flat, XG_PATH_MAX_SUBDIVISION + 1u, &n);
                for (uint32_t k = 1; k < n; ++k) {
                    const bool last = (k + 1u == n);
                    IPoint np;
                    if (last) {
                        /* 曲线末点用**路径里的原始定点值** ⇒ 段间不留量化缝 */
                        np = toDomain(f, static_cast<int64_t>(p->points[pt - 1u].x),
                                      static_cast<int64_t>(p->points[pt - 1u].y));
                    } else {
                        np = toDomain(f, static_cast<int64_t>(xgdraw::toFixed(flat[k * 2u])),
                                      static_cast<int64_t>(xgdraw::toFixed(flat[k * 2u + 1u])));
                    }
                    emit(cur, np);
                    cur = np;
                    curFx = flat[k * 2u];
                    curFy = flat[k * 2u + 1u];
                }
                break;
            }
            case XG_PATH_VERB_CUBIC: {
                const float p1x = xgdraw::fromFixed(p->points[pt].x);
                const float p1y = xgdraw::fromFixed(p->points[pt].y);
                const float p2x = xgdraw::fromFixed(p->points[pt + 1u].x);
                const float p2y = xgdraw::fromFixed(p->points[pt + 1u].y);
                const float p3x = xgdraw::fromFixed(p->points[pt + 2u].x);
                const float p3y = xgdraw::fromFixed(p->points[pt + 2u].y);
                pt += 3u;
                if (!have) {
                    break;
                }
                const float p0[2] = {curFx, curFy};
                const float p1[2] = {p1x, p1y};
                const float p2[2] = {p2x, p2y};
                const float p3[2] = {p3x, p3y};
                uint32_t n = 0;
                xgdraw::flattenCubic(p0, p1, p2, p3, flat, XG_PATH_MAX_SUBDIVISION + 1u, &n);
                for (uint32_t k = 1; k < n; ++k) {
                    const bool last = (k + 1u == n);
                    IPoint np;
                    if (last) {
                        np = toDomain(f, static_cast<int64_t>(p->points[pt - 3u].x),
                                      static_cast<int64_t>(p->points[pt - 3u].y));
                    } else {
                        np = toDomain(f, static_cast<int64_t>(xgdraw::toFixed(flat[k * 2u])),
                                      static_cast<int64_t>(xgdraw::toFixed(flat[k * 2u + 1u])));
                    }
                    emit(cur, np);
                    cur = np;
                    curFx = flat[k * 2u];
                    curFy = flat[k * 2u + 1u];
                }
                break;
            }
            case XG_PATH_VERB_CLOSE: {
                if (have && !closed) {
                    emit(cur, start);
                }
                cur = start;
                curFx = startFx;
                curFy = startFy;
                closed = true;
                break;
            }
            default:
                break;
        }
    }
    /* 末条子路径若未闭合 ⇒ 隐式闭合（填充语义即如此，与 XgPath_Contains 同约定） */
    if (have && !closed) {
        emit(cur, start);
    }
}

/// 两条线段的交点（真交点；平行或共线时返回 false）。
///
/// @param[in]  s1,s2 线段。
/// @param[out] out  交点（坐标取整后的量化位置）。
/// @return true 表示存在交点。
///
/// ⚠ **符号判定是精确整数**（t/u 是否落在 [0,1] 由整数比较给出）；
///   交点的**坐标**用 double 计算后取整（位置量化，不参与符号判定）。
bool segmentIntersection(const Seg& s1, const Seg& s2, IPoint* out) {
    const int64_t dx1 = s1.b.x - s1.a.x;
    const int64_t dy1 = s1.b.y - s1.a.y;
    const int64_t dx2 = s2.b.x - s2.a.x;
    const int64_t dy2 = s2.b.y - s2.a.y;
    const int64_t qx = s2.a.x - s1.a.x;
    const int64_t qy = s2.a.y - s1.a.y;
    const int64_t den = dx1 * dy2 - dy1 * dx2;
    if (den == 0) {
        return false;  // 平行（含共线）——共线重叠另行处理
    }
    const int64_t tnum = qx * dy2 - qy * dx2;
    const int64_t unum = qx * dy1 - qy * dx1;
    bool tOk = false;
    bool uOk = false;
    if (den > 0) {
        tOk = (tnum >= 0 && tnum <= den);
        uOk = (unum >= 0 && unum <= den);
    } else {
        tOk = (tnum <= 0 && tnum >= den);
        uOk = (unum <= 0 && unum >= den);
    }
    if (!tOk || !uOk) {
        return false;
    }
    const double t = static_cast<double>(tnum) / static_cast<double>(den);
    const double px = static_cast<double>(s1.a.x) + static_cast<double>(dx1) * t;
    const double py = static_cast<double>(s1.a.y) + static_cast<double>(dy1) * t;
    out->x = static_cast<int64_t>(floor(px + 0.5));
    out->y = static_cast<int64_t>(floor(py + 0.5));
    return true;
}

/// 共线线段的重叠区间端点（若有正长重叠）。
///
/// @param[in]  s1,s2 线段。
/// @param[out] lo,hi 重叠区间的两个端点（必是四个端点之一）。
/// @return true 表示存在正长重叠。
bool collinearOverlap(const Seg& s1, const Seg& s2, IPoint* lo, IPoint* hi) {
    const int64_t dx1 = s1.b.x - s1.a.x;
    const int64_t dy1 = s1.b.y - s1.a.y;
    const int64_t qx = s2.a.x - s1.a.x;
    const int64_t qy = s2.a.y - s1.a.y;
    if (crossv(dx1, dy1, qx, qy) != 0) {
        return false;  // 不共线
    }
    const bool useX = (dx1 * dx1 >= dy1 * dy1);
    auto proj = [useX](const IPoint& p) -> int64_t { return useX ? p.x : p.y; };
    const int64_t pa = proj(s1.a);
    const int64_t pb = proj(s1.b);
    const int64_t qa = proj(s2.a);
    const int64_t qb = proj(s2.b);
    const int64_t loProj = std::max(std::min(pa, pb), std::min(qa, qb));
    const int64_t hiProj = std::min(std::max(pa, pb), std::max(qa, qb));
    if (loProj >= hiProj) {
        return false;  // 无正长重叠（单点接触：两端点已共享，无需切分）
    }
    const IPoint* cand[4] = {&s1.a, &s1.b, &s2.a, &s2.b};
    IPoint pl{0, 0};
    IPoint ph{0, 0};
    bool haveLo = false;
    bool haveHi = false;
    for (int i = 0; i < 4; ++i) {
        const int64_t pv = proj(*cand[i]);
        if (!haveLo && pv == loProj) {
            pl = *cand[i];
            haveLo = true;
        }
        if (!haveHi && pv == hiProj) {
            ph = *cand[i];
            haveHi = true;
        }
    }
    if (!haveLo || !haveHi) {
        return false;
    }
    *lo = pl;
    *hi = ph;
    return true;
}

/// 射线（起点 M，方向 d）与一组线段的**真交点**计数。
///
/// @param[in] segs 线段集合。
/// @param[in] mx2,my2 起点 M 的**二倍**坐标（整数 ⇒ 无需分数）。
/// @param[in] dx,dy 射线方向（整数向量）。
/// @return 交点个数（奇偶即"射线离开 M 后所在一侧是否在路径内"）。
///
/// 约定：交点恰在射线起点（num == 0）不计——射线离开后不会再穿回同一条直线。
int32_t countRayCrossings(const std::vector<Seg>& segs, int64_t mx2, int64_t my2, int64_t dx,
                          int64_t dy) {
    int32_t n = 0;
    for (size_t i = 0; i < segs.size(); ++i) {
        const Seg& s = segs[i];
        const int64_t ex = s.b.x - s.a.x;
        const int64_t ey = s.b.y - s.a.y;
        const int64_t den = dx * ey - dy * ex;  // cross(d, e)
        if (den == 0) {
            continue;  // 平行 ⇒ 不构成穿越（泛型性检查已排除共线重叠）
        }
        const int64_t wx = 2 * s.a.x - mx2;  // 2·(a − M)
        const int64_t wy = 2 * s.a.y - my2;
        const int64_t numT = wx * ey - wy * ex;  // 交点沿**射线**的参数分子
        if (numT == 0) {
            continue;  // 交点恰在射线起点 ⇒ 不计（射线离开后不会再穿回同一条直线）
        }
        const int64_t numS = wx * dy - wy * dx;  // 交点沿线**段**的参数分子
        const bool forward = (numT > 0) == (den > 0);
        /* ⚠ 起点 M 是**半整数**（中点）⇒ 参数分子带因子 2 ⇒ s = numS / (2·den)。
         *   交点必须**落在线段上**（只看"直线相交"会把线段之外的延长线交点
         *   也算成穿越 ⇒ 标签全错 ⇒ 边界自相矛盾 ⇒ 退化成 XG_UNSUPPORTED）。 */
        const int64_t den2 = 2 * den;
        bool onSegment = false;
        if (den2 > 0) {
            onSegment = (numS >= 0 && numS <= den2);
        } else {
            onSegment = (numS <= 0 && numS >= den2);
        }
        if (forward && onSegment) {
            n += 1;
        }
    }
    return n;
}

/// 射线方向是否"泛型"：不与任何线段共线、也不穿过任何顶点。
///
/// 非泛型的射线会让交点计数出现二义（射线穿过顶点时该顶点的两条邻边同时
/// 被计数 ⇒ 奇偶翻转），故必须避开。
bool isGenericRay(const std::vector<Seg>& segs, const std::vector<IPoint>& vtx, int64_t mx2,
                  int64_t my2, int64_t dx, int64_t dy) {
    for (size_t i = 0; i < segs.size(); ++i) {
        const Seg& s = segs[i];
        const int64_t ex = s.b.x - s.a.x;
        const int64_t ey = s.b.y - s.a.y;
        if (dx * ey - dy * ex != 0) {
            continue;  // 不平行 ⇒ 不会共线
        }
        const int64_t wx = 2 * s.a.x - mx2;
        const int64_t wy = 2 * s.a.y - my2;
        if (wx * ey - wy * ex == 0) {
            return false;  // 线段所在直线与射线共线 ⇒ 重叠 ⇒ 二义
        }
    }
    for (size_t i = 0; i < vtx.size(); ++i) {
        const int64_t vx = 2 * vtx[i].x - mx2;
        const int64_t vy = 2 * vtx[i].y - my2;
        if (vx * dy - vy * dx == 0) {
            return false;  // 射线穿过顶点 ⇒ 二义
        }
    }
    return true;
}

/// 操作的标签函数（两侧标签 → 该侧是否属于结果区）。
bool opValue(xgpathops::BoolOp op, bool inA, bool inB) {
    switch (op) {
        case xgpathops::BoolOp::Union:
            return inA || inB;
        case xgpathops::BoolOp::Intersect:
            return inA && inB;
        case xgpathops::BoolOp::Subtract:
            return inA && !inB;
        case xgpathops::BoolOp::Xor:
            return inA != inB;
    }
    return false;
}

}  // namespace

namespace xgpathops {

XgStatus booleanOp(const XgPath* a, const XgPath* b, XgPath* dst, BoolOp op) {
    if (a == nullptr || b == nullptr || dst == nullptr) {
        return XG_BAD_PARAM;
    }
    if (a == dst || b == dst) {
        return XG_BAD_PARAM;
    }

    /* ── ① 展平：两条路径各自的线段序列 ─────────────────────────────── */
    const Frame frame = makeFrame(controlBounds(a), controlBounds(b));
    std::vector<Seg> segsA;
    std::vector<Seg> segsB;
    collectSegments(a, 0u, frame, &segsA);
    collectSegments(b, 1u, frame, &segsB);

    std::vector<Seg> all = segsA;
    all.insert(all.end(), segsB.begin(), segsB.end());
    const size_t segCount = all.size();
    if (segCount == 0u) {
        /* 两条路径都没有可绘制段 ⇒ 结果为空集（成功，不是失败） */
        resetContent(dst);
        rebuildState(dst);
        return XG_OK;
    }
    if (segCount > kMaxSegments) {
        return XG_RANGE;  // O(n²) 剖分的复杂度闸门
    }

    /* ── ② 求交并切分 ───────────────────────────────────────────────── */
    std::vector<std::vector<IPoint>> splits(segCount);
    for (size_t i = 0; i < segCount; ++i) {
        splits[i].push_back(all[i].a);
        splits[i].push_back(all[i].b);
    }
    for (size_t i = 0; i < segCount; ++i) {
        for (size_t j = i + 1u; j < segCount; ++j) {
            IPoint ip{0, 0};
            if (segmentIntersection(all[i], all[j], &ip)) {
                splits[i].push_back(ip);
                splits[j].push_back(ip);
                continue;
            }
            IPoint lo{0, 0};
            IPoint hi{0, 0};
            if (collinearOverlap(all[i], all[j], &lo, &hi)) {
                splits[i].push_back(lo);
                splits[i].push_back(hi);
                splits[j].push_back(lo);
                splits[j].push_back(hi);
            }
        }
    }

    /* ── ③ 顶点表（坐标去重；顺序固定 ⇒ 结果确定） ───────────────────── */
    std::vector<IPoint> vtx;
    for (size_t i = 0; i < segCount; ++i) {
        for (size_t k = 0; k < splits[i].size(); ++k) {
            vtx.push_back(splits[i][k]);
        }
    }
    std::sort(vtx.begin(), vtx.end(), pointLess);
    vtx.erase(std::unique(vtx.begin(), vtx.end(), samePoint), vtx.end());
    std::map<std::pair<int64_t, int64_t>, int32_t> vtxIndex;
    for (size_t i = 0; i < vtx.size(); ++i) {
        vtxIndex[std::make_pair(vtx[i].x, vtx[i].y)] = static_cast<int32_t>(i);
    }

    /* ── ④ 片段合并成边（同端点合并；记录 A/B 各自经过次数） ─────────── */
    std::map<std::pair<int32_t, int32_t>, std::pair<uint8_t, uint8_t>> merged;
    for (size_t i = 0; i < segCount; ++i) {
        const Seg& s = all[i];
        std::vector<IPoint>& sp = splits[i];
        const bool useX = ((s.b.x - s.a.x) * (s.b.x - s.a.x) >= (s.b.y - s.a.y) * (s.b.y - s.a.y));
        std::sort(sp.begin(), sp.end(), [useX](const IPoint& p1, const IPoint& p2) {
            const int64_t a1 = useX ? p1.x : p1.y;
            const int64_t a2 = useX ? p2.x : p2.y;
            if (a1 != a2) {
                return a1 < a2;
            }
            const int64_t b1 = useX ? p1.y : p1.x;
            const int64_t b2 = useX ? p2.y : p2.x;
            return b1 < b2;
        });
        sp.erase(std::unique(sp.begin(), sp.end(), samePoint), sp.end());
        for (size_t k = 1; k < sp.size(); ++k) {
            const int32_t va = vtxIndex[std::make_pair(sp[k - 1u].x, sp[k - 1u].y)];
            const int32_t vb = vtxIndex[std::make_pair(sp[k].x, sp[k].y)];
            if (va == vb) {
                continue;
            }
            const int32_t lo = std::min(va, vb);
            const int32_t hi = std::max(va, vb);
            std::pair<uint8_t, uint8_t>& cnt = merged[std::make_pair(lo, hi)];
            if (all[i].owner == 0u) {
                cnt.first = static_cast<uint8_t>(cnt.first + 1u);
            } else {
                cnt.second = static_cast<uint8_t>(cnt.second + 1u);
            }
        }
    }

    std::vector<MergedEdge> edges;
    edges.reserve(merged.size());
    for (std::map<std::pair<int32_t, int32_t>, std::pair<uint8_t, uint8_t>>::const_iterator it =
             merged.begin();
         it != merged.end(); ++it) {
        MergedEdge e;
        e.v0 = it->first.first;
        e.v1 = it->first.second;
        e.countA = it->second.first;
        e.countB = it->second.second;
        edges.push_back(e);
    }

    /* ── ⑤ 每条边两侧的标签（精确整数射线计数） ─────────────────────── */
    std::vector<ResultEdge> result;
    result.reserve(edges.size());
    for (size_t i = 0; i < edges.size(); ++i) {
        const MergedEdge& e = edges[i];
        const IPoint& pa = vtx[static_cast<size_t>(e.v0)];
        const IPoint& pb = vtx[static_cast<size_t>(e.v1)];
        const int64_t ex = pb.x - pa.x;
        const int64_t ey = pb.y - pa.y;
        /* 左法线（+90°）：射线须落进"左半平面"才能从边左侧离开 */
        const int64_t nx = -ey;
        const int64_t ny = ex;
        const int64_t mx2 = pa.x + pb.x;  // 起点 M 的二倍坐标（整数）
        const int64_t my2 = pa.y + pb.y;
        bool found = false;
        int64_t dx = 0;
        int64_t dy = 0;
        for (int t = -(kRayCandidates / 2); t <= (kRayCandidates / 2) && !found; ++t) {
            /* d = 左法线 + t·边方向 ⇒ 始终在左半平面，t 变化即绕转 */
            const int64_t cx = nx + static_cast<int64_t>(t) * ex;
            const int64_t cy = ny + static_cast<int64_t>(t) * ey;
            if (cx == 0 && cy == 0) {
                continue;
            }
            if (!isGenericRay(all, vtx, mx2, my2, cx, cy)) {
                continue;
            }
            dx = cx;
            dy = cy;
            found = true;
        }
        if (!found) {
            return XG_UNSUPPORTED;  // 退化到无法判定（MILD 级；宁可不产出，也不产出错的）
        }
        const bool inA = (countRayCrossings(segsA, mx2, my2, dx, dy) & 1) != 0;
        const bool inB = (countRayCrossings(segsB, mx2, my2, dx, dy) & 1) != 0;
        const bool inARight = inA != ((e.countA & 1u) != 0u);
        const bool inBRight = inB != ((e.countB & 1u) != 0u);
        const bool leftVal = opValue(op, inA, inB);
        const bool rightVal = opValue(op, inARight, inBRight);
        if (leftVal == rightVal) {
            continue;  // 不在结果边界上
        }
        ResultEdge re;
        if (leftVal) {
            re.from = e.v0;
            re.to = e.v1;
        } else {
            re.from = e.v1;
            re.to = e.v0;
        }
        result.push_back(re);
    }

    /* ── ⑥ 逐环追踪结果边界（结果区在左） ───────────────────────────── */
    std::vector<std::vector<int32_t>> outgoing(vtx.size());
    for (size_t i = 0; i < result.size(); ++i) {
        outgoing[static_cast<size_t>(result[i].from)].push_back(static_cast<int32_t>(i));
    }
    for (size_t v = 0; v < outgoing.size(); ++v) {
        std::vector<int32_t>& list = outgoing[v];
        std::sort(list.begin(), list.end(), [&result, &vtx](int32_t ea, int32_t eb) {
            const IPoint& a0 = vtx[static_cast<size_t>(result[static_cast<size_t>(ea)].from)];
            const IPoint& a1 = vtx[static_cast<size_t>(result[static_cast<size_t>(ea)].to)];
            const IPoint& b0 = vtx[static_cast<size_t>(result[static_cast<size_t>(eb)].from)];
            const IPoint& b1 = vtx[static_cast<size_t>(result[static_cast<size_t>(eb)].to)];
            const int64_t ax = a1.x - a0.x;
            const int64_t ay = a1.y - a0.y;
            const int64_t bx = b1.x - b0.x;
            const int64_t by = b1.y - b0.y;
            if (angleLess(ax, ay, bx, by)) {
                return true;
            }
            if (angleLess(bx, by, ax, ay)) {
                return false;
            }
            return result[static_cast<size_t>(ea)].to < result[static_cast<size_t>(eb)].to;
        });
    }

    std::vector<bool> visited(result.size(), false);
    std::vector<std::vector<int32_t>> loops;
    for (size_t start = 0; start < result.size(); ++start) {
        if (visited[start]) {
            continue;
        }
        std::vector<int32_t> loop;
        int32_t cur = static_cast<int32_t>(start);
        for (;;) {
            if (visited[static_cast<size_t>(cur)]) {
                return XG_UNSUPPORTED;  // 走回头路 ⇒ 剖分不自洽
            }
            visited[static_cast<size_t>(cur)] = true;
            loop.push_back(result[static_cast<size_t>(cur)].from);
            const int32_t head = result[static_cast<size_t>(cur)].to;
            const int32_t tail = result[static_cast<size_t>(cur)].from;
            const IPoint& hp = vtx[static_cast<size_t>(head)];
            const IPoint& tp = vtx[static_cast<size_t>(tail)];
            const int64_t rx = tp.x - hp.x;  // 反向着陆方向（head → tail）
            const int64_t ry = tp.y - hp.y;
            const std::vector<int32_t>& list = outgoing[static_cast<size_t>(head)];
            if (list.empty()) {
                return XG_UNSUPPORTED;  // 结果边界在顶点处断了
            }
            /* 后继 = 逆时针序里"角度 >= 反向着陆方向"的那条边的前一条（循环回绕） */
            size_t pos = 0;
            while (pos < list.size()) {
                const int32_t ei = list[pos];
                const IPoint& e0 = vtx[static_cast<size_t>(result[static_cast<size_t>(ei)].from)];
                const IPoint& e1 = vtx[static_cast<size_t>(result[static_cast<size_t>(ei)].to)];
                const int64_t ax = e1.x - e0.x;
                const int64_t ay = e1.y - e0.y;
                const bool before = angleLess(ax, ay, rx, ry);
                const bool same = !before && !angleLess(rx, ry, ax, ay);
                if (!before && !same) {
                    break;  // 角度 > θ_rev
                }
                ++pos;
            }
            const size_t idx = (pos == 0u) ? (list.size() - 1u) : (pos - 1u);
            const int32_t next = list[idx];
            cur = next;
            if (cur == static_cast<int32_t>(start)) {
                break;
            }
        }
        if (loop.size() >= 3u) {
            loops.push_back(loop);
        }
    }

    /* ── ⑦ 限额前置 + 写出结果 ───────────────────────────────────────── */
    uint64_t totalPoints = 0;
    uint64_t totalVerbs = 0;
    for (size_t i = 0; i < loops.size(); ++i) {
        totalPoints += static_cast<uint64_t>(loops[i].size());
        totalVerbs += static_cast<uint64_t>(loops[i].size()) + 1u;
    }
    if (totalPoints > static_cast<uint64_t>(XG_PATH_MAX_POINTS) ||
        totalVerbs > static_cast<uint64_t>(XG_PATH_MAX_SEGMENTS)) {
        return XG_RANGE;
    }

    resetContent(dst);
    for (size_t i = 0; i < loops.size(); ++i) {
        const std::vector<int32_t>& loop = loops[i];
        XgStatus st = appendVerb(dst, XG_PATH_VERB_MOVE);
        if (st != XG_OK) {
            return st;
        }
        st = appendFixedPoint(dst, fromDomain(frame, vtx[static_cast<size_t>(loop[0])].x),
                              fromDomain(frame, vtx[static_cast<size_t>(loop[0])].y));
        if (st != XG_OK) {
            return st;
        }
        for (size_t k = 1; k < loop.size(); ++k) {
            st = appendVerb(dst, XG_PATH_VERB_LINE);
            if (st != XG_OK) {
                return st;
            }
            st = appendFixedPoint(dst, fromDomain(frame, vtx[static_cast<size_t>(loop[k])].x),
                                  fromDomain(frame, vtx[static_cast<size_t>(loop[k])].y));
            if (st != XG_OK) {
                return st;
            }
        }
        st = appendVerb(dst, XG_PATH_VERB_CLOSE);
        if (st != XG_OK) {
            return st;
        }
    }
    rebuildState(dst);
    return XG_OK;
}

}  // namespace xgpathops
