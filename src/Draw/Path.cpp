/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Path.cpp
 *  模块:   draw（L2 绘制与几何） / path（路径表示、构造与度量）
 *  职责:   路径的段表示、不可变构造、几何度量与命中测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **verb 流 + 平行点数组，点数由 verb 决定**：MOVE/LINE 各 1 点、QUAD 2 点、
 *      CUBIC 3 点、CLOSE 0 点。该不变式（Σ verb 点数 == 点数组长度）可被单元
 *      测试直接断言，是路径可哈希、可比较的前提。控制点用 SDF16.16 定点存储：
 *      路径要跨线程共享、缓存、哈希，定点保证跨平台逐位一致（黄金快照可复现，
 *      01 篇 §9）；变换仍用 float，因为变换要连续合成，定点的累加误差会迅速
 *      劣化。缓冲按 2 倍增长而不做原地 realloc：Arena 只支持整体释放、不支持
 *      单块回收（11 篇 §3.2），没有 realloc 可用；增长时另分配一块并拷贝，旧块
 *      随 arena 作用域回收——代价是增长过程中有至多 2 倍的瞬时冗余，换来的是
 *      "路径只增不减、绝不搬移已有点的地址"。
 *
 *      **弧不设独立动词**：圆弧在构造时切成 ≤90° 的三次贝塞尔段；保留原生弧
 *      需要额外实现弧长积分、弧求值与弧命中测试，收益远小于成本（05 篇 §3.1）；
 *      半径误差 <= 0.02%，代价已登记。两种起弧入口共用同一份近似：
 *      `XgPath_AddArc` 从绝对角度起弧（起点与当前点不重合时补一条隐式 LINE
 *      连过去），`XgPath_ArcTo` 从当前点起弧（起始角由当前点反算，起点即当前
 *      点，不补 LINE）；二者的曲线生成走同一个 `pathAppendArc`——两份近似必然
 *      漂移，而"弧看起来差一点"的漂移极难定位；ArcTo 的曲线首点取当前点本身，
 *      保证弧与前一段逐点连续（不留亚像素裂缝）。MoveTo 会补一条隐式 LINE
 *      闭合上一条子路径：这是冻结公共头的明文约定，实现照此执行，好处是
 *      "每条子路径要么闭合、要么是最后一条"，数据模型的二义性被消除；代价是
 *      点数比调用方直觉多；05 篇 §13.1 ⑨ 曾提议改为 SVG/Qt 语义，因与冻结公共头
 *      冲突而待裁（D-17）。
 *
 *      **命中测试用扫描线奇偶规则 + 保守 epsilon**：不实现精确布尔运算——那需要
 *      鲁棒谓词，成本高于整个 2D 光栅内核（05 篇 §9）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/rect、draw/transform、draw/path
 *  导出:   XgPath_*
 *  不变量: 每条子路径以 MOVE 开始；verb 序列与点数组长度严格对应；
 *          点数 <= XG_PATH_MAX_POINTS；段数 <= XG_PATH_MAX_SEGMENTS
 *  线程:   ctx-confined（一个路径同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L2 绘制与几何真实实现）
 *      2026-10-20  rev2  实现 XgPath_ArcTo（当前点起点弧；清偿 A-040）；
 *                      弧的曲线生成抽到 pathAppendArc（AddArc 行为不变）
 *      2026-10-23  rev3  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *      2026-10-23  rev4  盒式头补 D-17 待裁项指针（MoveTo 隐式闭合语义）
 *      2026-10-24  rev5  XgPath_Create 的失败路径**不再写出参**（AGENTS §3.2
 *                      「失败不写出参」/ 01 篇 §6 出参语义表）
 *============================================================================*/
#include "XGUI/Draw/Path.h"

#include <math.h>

#include <atomic>

#include "Draw/Internal/Geometry.h"

/// 路径对象（不透明类型的唯一实现）。
///
/// 定义在**全局作用域**：公共头只前向声明了 `struct XgPath`，实现必须在此
/// 补全同一个类型；若放进匿名命名空间，会变成与公共头无关的另一类型，
/// 出参类型随即对不上（这是不透明类型实现的经典陷阱）。
struct XgPath {
    XgArena*           arena;         ///< 承载缓冲的分配器（arena-scoped 所有权）
    XgPathVerb*        verbs;         ///< verb 流
    uint32_t           verbCount;     ///< 已用 verb 数
    uint32_t           verbCapacity;  ///< verb 缓冲容量
    xgdraw::FixedPt*   points;        ///< 点数组（与 verb 流平行）
    uint32_t           pointCount;    ///< 已用点数
    uint32_t           pointCapacity; ///< 点缓冲容量
    uint32_t           version;       ///< 构造序号（路径不可变，故恒定）
    bool               hasCurrent;    ///< 是否存在当前点
    bool               subpathClosed; ///< 当前子路径是否已闭合
    uint32_t           subpathStart;  ///< 当前子路径起点在点数组中的下标
    xgdraw::FixedPt    cur;           ///< 当前点
};

namespace {

/* ── 内部表示 ───────────────────────────────────────────────────────────────
 * 公共头未公开定点点类型（XgPathPt 只存在于设计稿），故内部自建一份并改名为
 * FixedPt：将来公共头若公开同名类型，两处并存会撞名。
 * ---------------------------------------------------------------------- */

/// 路径构造序号（进程级；05 篇 §3.3：版本号实为构造序号）。
std::atomic<uint32_t> gPathVersion{0};

/// 单个 verb 消费的点数。
uint32_t verbPointCount(XgPathVerb verb) {
    switch (verb) {
        case XG_PATH_VERB_MOVE:
        case XG_PATH_VERB_LINE:
            return 1;
        case XG_PATH_VERB_QUAD:
            return 2;
        case XG_PATH_VERB_CUBIC:
            return 3;
        case XG_PATH_VERB_CLOSE:
            return 0;
        default:
            return 0;
    }
}

/// 追加 verb（必要时按 2 倍扩容）。
XgStatus pathAppendVerb(XgPath* p, XgPathVerb verb) {
    if (p->verbCount >= XG_PATH_MAX_SEGMENTS) {
        return XG_RANGE;
    }
    if (p->verbCount == p->verbCapacity) {
        uint32_t next = (p->verbCapacity == 0) ? 16u : p->verbCapacity * 2u;
        if (next > XG_PATH_MAX_SEGMENTS) {
            next = XG_PATH_MAX_SEGMENTS;
        }
        void* raw = nullptr;
        XgStatus st = XgArena_Alloc(p->arena, sizeof(XgPathVerb) * next, &raw);
        if (st != XG_OK) {
            return st;
        }
        XgPathVerb* buf = static_cast<XgPathVerb*>(raw);
        for (uint32_t i = 0; i < p->verbCount; ++i) {
            buf[i] = p->verbs[i];
        }
        p->verbs = buf;
        p->verbCapacity = next;
    }
    p->verbs[p->verbCount] = verb;
    p->verbCount += 1u;
    return XG_OK;
}

/// 追加点（量化到 SDF16.16）。
XgStatus pathAppendPoint(XgPath* p, float x, float y) {
    if (p->pointCount >= XG_PATH_MAX_POINTS) {
        return XG_RANGE;
    }
    if (p->pointCount == p->pointCapacity) {
        uint32_t next = (p->pointCapacity == 0) ? 32u : p->pointCapacity * 2u;
        if (next > XG_PATH_MAX_POINTS) {
            next = XG_PATH_MAX_POINTS;
        }
        void* raw = nullptr;
        XgStatus st = XgArena_Alloc(p->arena, sizeof(xgdraw::FixedPt) * next, &raw);
        if (st != XG_OK) {
            return st;
        }
        xgdraw::FixedPt* buf = static_cast<xgdraw::FixedPt*>(raw);
        for (uint32_t i = 0; i < p->pointCount; ++i) {
            buf[i] = p->points[i];
        }
        p->points = buf;
        p->pointCapacity = next;
    }
    p->points[p->pointCount].x = xgdraw::toFixed(x);
    p->points[p->pointCount].y = xgdraw::toFixed(y);
    p->pointCount += 1u;
    return XG_OK;
}

/// 撤销最后追加的一个点。
///
/// 只允许撤销"单点 LINE"：撤销别的动词会破坏"verb 序列与点数组长度严格对应"
/// 的不变式（05 篇 §3.1），宁可少简化一点也不留一条无点的 verb。
void pathDropLastPoint(XgPath* p) {
    if (p->verbCount == 0u || p->pointCount == 0u) {
        return;
    }
    const XgPathVerb last = p->verbs[p->verbCount - 1u];
    if (last != XG_PATH_VERB_LINE) {
        return;
    }
    p->verbCount -= 1u;
    p->pointCount -= 1u;
}

/// 取第 index 段的信息。
bool pathSegmentAt(const XgPath* p, uint32_t index, XgPathVerb* verb, uint32_t* pointStart,
                   uint32_t* pointCount) {
    if (index >= p->verbCount) {
        return false;
    }
    uint32_t pt = 0;
    for (uint32_t i = 0; i < index; ++i) {
        pt += verbPointCount(p->verbs[i]);
    }
    *verb = p->verbs[index];
    *pointStart = pt;
    *pointCount = verbPointCount(*verb);
    return true;
}

/// 点的浮点坐标。
XgPointF pointAtF(const XgPath* p, uint32_t index) {
    XgPointF pt;
    pt.x = xgdraw::fromFixed(p->points[index].x);
    pt.y = xgdraw::fromFixed(p->points[index].y);
    return pt;
}

/// 线段与水平射线的交点计数（奇偶规则的一半）。
///
/// @param[in] tx 射线起点 X（+X 方向）。
/// @param[in] ty 射线所在的 Y。
/// @param[in] x0 段起点 X。
/// @param[in] y0 段起点 Y。
/// @param[in] x1 段终点 X。
/// @param[in] y1 段终点 Y。
/// @param[in,out] crossings 交点计数（累加）。
void countCrossing(float tx, float ty, float x0, float y0, float x1, float y1, int32_t* crossings) {
    if ((y0 > ty) == (y1 > ty)) {
        return;
    }
    const float dy = y1 - y0;
    if (dy == 0.0f) {
        return;
    }
    const float t = (ty - y0) / dy;
    const float xh = x0 + t * (x1 - x0);
    if (xh > tx) {
        *crossings += 1;
    }
}

/// 曲线段的自适应细分数（按控制多边形长度，误差 <= 0.25px 量级）。
uint32_t curveSubdivisions(float polyLen) {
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
void flattenQuad(const float p0[2], const float p1[2], const float p2[2], float* out,
                 uint32_t maxPoints, uint32_t* count) {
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
        xgdraw::evalQuad(p0, p1, p2, t, q);
        out[k * 2u] = q[0];
        out[k * 2u + 1u] = q[1];
        k += 1u;
    }
    *count = k;
}

/// 三次贝塞尔的折线展平（写入调用方缓冲，最多 maxPoints 个点）。
void flattenCubic(const float p0[2], const float p1[2], const float p2[2], const float p3[2],
                  float* out, uint32_t maxPoints, uint32_t* count) {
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
        xgdraw::evalCubic(p0, p1, p2, p3, t, q);
        out[k * 2u] = q[0];
        out[k * 2u + 1u] = q[1];
        k += 1u;
    }
    *count = k;
}

/// 点的距离（用于简化判定）。
float pointDistance(float x0, float y0, float x1, float y1) {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    return sqrtf(dx * dx + dy * dy);
}

/// 点到线段的垂距（简化判定用）。
float pointLineDistance(float px, float py, float ax, float ay, float bx, float by) {
    const float dx = bx - ax;
    const float dy = by - ay;
    const float len2 = dx * dx + dy * dy;
    if (len2 <= 0.0f) {
        return pointDistance(px, py, ax, ay);
    }
    float t = ((px - ax) * dx + (py - ay) * dy) / len2;
    if (t < 0.0f) {
        t = 0.0f;
    } else if (t > 1.0f) {
        t = 1.0f;
    }
    const float cx = ax + t * dx;
    const float cy = ay + t * dy;
    return pointDistance(px, py, cx, cy);
}

/// 追加一段弧（**AddArc 与 ArcTo 共用的唯一一份近似**，05 篇 §3.1）。
///
/// 曲线生成与分段策略只有这一处实现：两份近似必然漂移，而"弧看起来差一点"
/// 的漂移极难定位（半径误差 0.02% 量级，肉眼可见但难以归因）。
///
/// @param[in] p         路径。
/// @param[in] cx,cy     椭圆中心。
/// @param[in] rx,ry     椭圆半径（调用方已校验 > 0）。
/// @param[in] startRad  起始角。
/// @param[in] sweepRad  扫掠角（调用方已校验非 0 且有限）。
/// @param[in] connect   true  = 弧起点与当前点不重合时补一条隐式 LINE（AddArc
///                      语义）；false = 弧起点即当前点，**不补** LINE（ArcTo 语义）。
/// @param[in] startPt   曲线首点覆盖（nullptr = 用椭圆参数点）。ArcTo 传当前点，
///                      以保证弧与前一段**逐点连续**（不产生亚像素裂缝）。
/// @return XgStatus 成功返回 XG_OK。
XgStatus pathAppendArc(XgPath* p, float cx, float cy, float rx, float ry, float startRad,
                        float sweepRad, bool connect, const XgPointF* startPt) {
    const float kHalfPi = 1.5707963267948966f;
    const float absSweep = fabsf(sweepRad);
    uint32_t segCount = static_cast<uint32_t>(ceilf(absSweep / kHalfPi));
    if (segCount == 0u) {
        segCount = 1u;
    }
    /* 限额前置：段数与点数上限先判，再动手追加 */
    if (static_cast<uint64_t>(p->verbCount) + segCount > XG_PATH_MAX_SEGMENTS) {
        return XG_RANGE;
    }
    if (static_cast<uint64_t>(p->pointCount) + static_cast<uint64_t>(segCount) * 3ull >
        XG_PATH_MAX_POINTS) {
        return XG_RANGE;
    }

    const float sx = cx + rx * cosf(startRad);
    const float sy = cy + ry * sinf(startRad);
    if (!p->hasCurrent) {
        XgStatus st = pathAppendVerb(p, XG_PATH_VERB_MOVE);
        if (st != XG_OK) {
            return st;
        }
        st = pathAppendPoint(p, sx, sy);
        if (st != XG_OK) {
            return st;
        }
        p->subpathStart = p->pointCount - 1u;
        p->hasCurrent = true;
        p->subpathClosed = false;
    } else if (connect) {
        const float curX = xgdraw::fromFixed(p->cur.x);
        const float curY = xgdraw::fromFixed(p->cur.y);
        if (pointDistance(curX, curY, sx, sy) > 1e-6f) {
            /* 弧起点与当前点不重合：补一条隐式 LINE，保证段间连续（与 SVG 的 A 一致） */
            XgStatus st = pathAppendVerb(p, XG_PATH_VERB_LINE);
            if (st != XG_OK) {
                return st;
            }
            st = pathAppendPoint(p, sx, sy);
            if (st != XG_OK) {
                return st;
            }
            p->cur = p->points[p->pointCount - 1u];
        }
    }

    const float delta = sweepRad / static_cast<float>(segCount);
    /* 三次贝塞尔逼近圆弧的系数：k = 4/3 · tan(Δθ/4) */
    const float k = (4.0f / 3.0f) * tanf(delta * 0.25f);
    float theta = startRad;
    for (uint32_t i = 0; i < segCount; ++i) {
        const float theta1 = theta + delta;
        const float c0 = cosf(theta);
        const float s0 = sinf(theta);
        const float c1 = cosf(theta1);
        const float s1 = sinf(theta1);
        float p0x = cx + rx * c0;
        float p0y = cy + ry * s0;
        if (i == 0u && startPt != nullptr) {
            /* 首点用调用方给的点（ArcTo 的当前点）⇒ 与前一段逐点连续 */
            p0x = startPt->x;
            p0y = startPt->y;
        }
        const float p3x = cx + rx * c1;
        const float p3y = cy + ry * s1;
        const float p1x = p0x + k * (-rx * s0);
        const float p1y = p0y + k * (ry * c0);
        const float p2x = p3x - k * (-rx * s1);
        const float p2y = p3y - k * (ry * c1);
        XgStatus st = pathAppendVerb(p, XG_PATH_VERB_CUBIC);
        if (st != XG_OK) {
            return st;
        }
        st = pathAppendPoint(p, p1x, p1y);
        if (st != XG_OK) {
            return st;
        }
        st = pathAppendPoint(p, p2x, p2y);
        if (st != XG_OK) {
            return st;
        }
        st = pathAppendPoint(p, p3x, p3y);
        if (st != XG_OK) {
            return st;
        }
        p->cur = p->points[p->pointCount - 1u];
        theta = theta1;
    }
    return XG_OK;
}

/// 把路径的当前子路径状态复位（Transform/Simplify 覆写目标路径后调用）。
void pathResetContent(XgPath* p) {
    p->verbCount = 0;
    p->pointCount = 0;
    p->hasCurrent = false;
    p->subpathClosed = false;
    p->subpathStart = 0;
    p->cur.x = 0;
    p->cur.y = 0;
}

/// 依据 verb 流重建"当前子路径"状态（变换/简化后调用）。
void pathRebuildState(XgPath* p) {
    p->hasCurrent = false;
    p->subpathClosed = false;
    p->subpathStart = 0;
    uint32_t pt = 0;
    uint32_t lastMove = 0;
    bool seenMove = false;
    for (uint32_t i = 0; i < p->verbCount; ++i) {
        const XgPathVerb v = p->verbs[i];
        const uint32_t n = verbPointCount(v);
        if (v == XG_PATH_VERB_MOVE) {
            lastMove = pt;
            seenMove = true;
            p->subpathClosed = false;
        } else if (v == XG_PATH_VERB_CLOSE) {
            p->subpathClosed = true;
        }
        if (n > 0) {
            p->cur = p->points[pt + n - 1u];
        }
        pt += n;
    }
    p->hasCurrent = seenMove && p->verbCount > 0;
    p->subpathStart = lastMove;
}

}  // namespace

extern "C" {

XgStatus XgPath_Create(XgArena* arena, XgPath** out) {
    if (arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    void* raw = nullptr;
    XgStatus st = XgArena_Alloc(arena, sizeof(XgPath), &raw);
    if (st != XG_OK) {
        return st;
    }
    XgPath* p = static_cast<XgPath*>(raw);
    p->arena = arena;
    p->verbs = nullptr;
    p->verbCount = 0;
    p->verbCapacity = 0;
    p->points = nullptr;
    p->pointCount = 0;
    p->pointCapacity = 0;
    p->version = gPathVersion.fetch_add(1u) + 1u;
    p->hasCurrent = false;
    p->subpathClosed = false;
    p->subpathStart = 0;
    p->cur.x = 0;
    p->cur.y = 0;
    *out = p;
    return XG_OK;
}

XgStatus XgPath_MoveTo(XgPath* path, float x, float y) {
    if (path == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 冻结头约定：MoveTo 自动闭合上一条未闭合的子路径（补一条隐式 LINE） */
    if (path->hasCurrent && !path->subpathClosed) {
        const xgdraw::FixedPt start = path->points[path->subpathStart];
        XgStatus st = pathAppendVerb(path, XG_PATH_VERB_LINE);
        if (st != XG_OK) {
            return st;
        }
        st = pathAppendPoint(path, xgdraw::fromFixed(start.x), xgdraw::fromFixed(start.y));
        if (st != XG_OK) {
            return st;
        }
    }
    XgStatus st = pathAppendVerb(path, XG_PATH_VERB_MOVE);
    if (st != XG_OK) {
        return st;
    }
    st = pathAppendPoint(path, x, y);
    if (st != XG_OK) {
        return st;
    }
    path->subpathStart = path->pointCount - 1u;
    path->hasCurrent = true;
    path->subpathClosed = false;
    path->cur = path->points[path->pointCount - 1u];
    return XG_OK;
}

XgStatus XgPath_LineTo(XgPath* path, float x, float y) {
    if (path == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!path->hasCurrent) {
        return XG_DRAW_EMPTY_PATH;
    }
    XgStatus st = pathAppendVerb(path, XG_PATH_VERB_LINE);
    if (st != XG_OK) {
        return st;
    }
    st = pathAppendPoint(path, x, y);
    if (st != XG_OK) {
        return st;
    }
    path->cur = path->points[path->pointCount - 1u];
    return XG_OK;
}

XgStatus XgPath_QuadTo(XgPath* path, float cx, float cy, float x, float y) {
    if (path == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!path->hasCurrent) {
        return XG_DRAW_EMPTY_PATH;
    }
    XgStatus st = pathAppendVerb(path, XG_PATH_VERB_QUAD);
    if (st != XG_OK) {
        return st;
    }
    st = pathAppendPoint(path, cx, cy);
    if (st != XG_OK) {
        return st;
    }
    st = pathAppendPoint(path, x, y);
    if (st != XG_OK) {
        return st;
    }
    path->cur = path->points[path->pointCount - 1u];
    return XG_OK;
}

XgStatus XgPath_CubicTo(XgPath* path, float c1x, float c1y, float c2x, float c2y, float x,
                        float y) {
    if (path == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!path->hasCurrent) {
        return XG_DRAW_EMPTY_PATH;
    }
    XgStatus st = pathAppendVerb(path, XG_PATH_VERB_CUBIC);
    if (st != XG_OK) {
        return st;
    }
    st = pathAppendPoint(path, c1x, c1y);
    if (st != XG_OK) {
        return st;
    }
    st = pathAppendPoint(path, c2x, c2y);
    if (st != XG_OK) {
        return st;
    }
    st = pathAppendPoint(path, x, y);
    if (st != XG_OK) {
        return st;
    }
    path->cur = path->points[path->pointCount - 1u];
    return XG_OK;
}

XgStatus XgPath_AddArc(XgPath* path, float cx, float cy, float rx, float ry, float startRad,
                        float sweepRad) {
    if (path == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!(rx > 0.0f) || !(ry > 0.0f)) {
        return XG_DRAW_DEGENERATE;
    }
    if (sweepRad == 0.0f) {
        /* 零扫掠：没有弧可加，不是错误 */
        return XG_OK;
    }
    if (!xgdraw::isFiniteF(startRad) || !xgdraw::isFiniteF(sweepRad)) {
        return XG_DRAW_DEGENERATE;
    }
    /* 起点由绝对角决定；与当前点不重合时补隐式 LINE（历史语义，不变） */
    return pathAppendArc(path, cx, cy, rx, ry, startRad, sweepRad, true, nullptr);
}

XgStatus XgPath_ArcTo(XgPath* path, float cx, float cy, float rx, float ry, float sweepRad) {
    if (path == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!path->hasCurrent) {
        /* 无当前点无从反算起始角（与 XgPath_LineTo 同一约定） */
        return XG_DRAW_EMPTY_PATH;
    }
    if (!(rx > 0.0f) || !(ry > 0.0f)) {
        return XG_DRAW_DEGENERATE;
    }
    if (sweepRad == 0.0f) {
        /* 零扫掠：没有弧可加，不是错误（与 XgPath_AddArc 同约定） */
        return XG_OK;
    }
    if (!xgdraw::isFiniteF(cx) || !xgdraw::isFiniteF(cy) || !xgdraw::isFiniteF(sweepRad)) {
        return XG_DRAW_DEGENERATE;
    }

    const float curX = xgdraw::fromFixed(path->cur.x);
    const float curY = xgdraw::fromFixed(path->cur.y);
    /* 当前点必须落在椭圆上：按**归一化半径**判定，相对偏差 <= 1e-3
     * （即到椭圆的相对距离 <= 半径量级的 0.1%）。NaN 比较为假 ⇒ 同样判退化。 */
    const float u = (curX - cx) / rx;
    const float v = (curY - cy) / ry;
    const float rNorm = sqrtf(u * u + v * v);
    if (!(fabsf(rNorm - 1.0f) <= 1e-3f)) {
        return XG_DRAW_DEGENERATE;
    }
    /* 起始角由当前点反算 */
    const float startRad = atan2f(v, u);

    /* 弧起点即当前点：不补隐式 LINE；曲线首点取当前点 ⇒ 与前一段逐点连续 */
    XgPointF startPt;
    startPt.x = curX;
    startPt.y = curY;
    return pathAppendArc(path, cx, cy, rx, ry, startRad, sweepRad, false, &startPt);
}

XgStatus XgPath_Close(XgPath* path) {
    if (path == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!path->hasCurrent) {
        return XG_DRAW_EMPTY_PATH;
    }
    XgStatus st = pathAppendVerb(path, XG_PATH_VERB_CLOSE);
    if (st != XG_OK) {
        return st;
    }
    path->subpathClosed = true;
    path->cur = path->points[path->subpathStart];
    return XG_OK;
}

XgStatus XgPath_Transform(const XgPath* src, const XgMatrix3* m, XgPath* dst) {
    if (src == nullptr || m == nullptr || dst == nullptr) {
        return XG_BAD_PARAM;
    }
    if (src == dst) {
        return XG_BAD_PARAM;
    }
    pathResetContent(dst);
    uint32_t pt = 0;
    for (uint32_t i = 0; i < src->verbCount; ++i) {
        const XgPathVerb verb = src->verbs[i];
        XgStatus st = pathAppendVerb(dst, verb);
        if (st != XG_OK) {
            return st;
        }
        const uint32_t n = verbPointCount(verb);
        for (uint32_t k = 0; k < n; ++k) {
            const float sx = xgdraw::fromFixed(src->points[pt].x);
            const float sy = xgdraw::fromFixed(src->points[pt].y);
            float ox = 0.0f;
            float oy = 0.0f;
            xgdraw::mapPoint(*m, sx, sy, &ox, &oy);
            st = pathAppendPoint(dst, ox, oy);
            if (st != XG_OK) {
                return st;
            }
            pt += 1u;
        }
    }
    pathRebuildState(dst);
    return XG_OK;
}

XgStatus XgPath_GetBounds(const XgPath* p, XgRectF* out) {
    if (p == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (p->pointCount == 0) {
        *out = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
        return XG_OK;
    }
    float minX = xgdraw::fromFixed(p->points[0].x);
    float maxX = minX;
    float minY = xgdraw::fromFixed(p->points[0].y);
    float maxY = minY;
    for (uint32_t i = 1; i < p->pointCount; ++i) {
        const float x = xgdraw::fromFixed(p->points[i].x);
        const float y = xgdraw::fromFixed(p->points[i].y);
        if (x < minX) {
            minX = x;
        }
        if (x > maxX) {
            maxX = x;
        }
        if (y < minY) {
            minY = y;
        }
        if (y > maxY) {
            maxY = y;
        }
    }
    *out = XgRectF_Make(minX, minY, maxX - minX, maxY - minY);
    return XG_OK;
}

XgStatus XgPath_GetTightBounds(const XgPath* p, XgRectF* out) {
    if (p == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    bool any = false;
    float minX = 0.0f;
    float maxX = 0.0f;
    float minY = 0.0f;
    float maxY = 0.0f;

    /* 极值点的闭式解：二次/三次贝塞尔求导后解方程，不做采样（05 篇 §3.4） */
    auto include = [&any, &minX, &maxX, &minY, &maxY](float x, float y) {
        if (!any) {
            minX = x;
            maxX = x;
            minY = y;
            maxY = y;
            any = true;
            return;
        }
        if (x < minX) {
            minX = x;
        }
        if (x > maxX) {
            maxX = x;
        }
        if (y < minY) {
            minY = y;
        }
        if (y > maxY) {
            maxY = y;
        }
    };

    float curX = 0.0f;
    float curY = 0.0f;
    float startX = 0.0f;
    float startY = 0.0f;
    bool have = false;
    uint32_t pt = 0;
    for (uint32_t i = 0; i < p->verbCount; ++i) {
        const XgPathVerb verb = p->verbs[i];
        switch (verb) {
            case XG_PATH_VERB_MOVE: {
                curX = xgdraw::fromFixed(p->points[pt].x);
                curY = xgdraw::fromFixed(p->points[pt].y);
                startX = curX;
                startY = curY;
                have = true;
                include(curX, curY);
                pt += 1u;
                break;
            }
            case XG_PATH_VERB_LINE: {
                const float x = xgdraw::fromFixed(p->points[pt].x);
                const float y = xgdraw::fromFixed(p->points[pt].y);
                if (have) {
                    include(curX, curY);
                    include(x, y);
                }
                curX = x;
                curY = y;
                have = true;
                pt += 1u;
                break;
            }
            case XG_PATH_VERB_QUAD: {
                const float p1x = xgdraw::fromFixed(p->points[pt].x);
                const float p1y = xgdraw::fromFixed(p->points[pt].y);
                const float p2x = xgdraw::fromFixed(p->points[pt + 1u].x);
                const float p2y = xgdraw::fromFixed(p->points[pt + 1u].y);
                if (have) {
                    const float p0[2] = {curX, curY};
                    const float p1[2] = {p1x, p1y};
                    const float p2[2] = {p2x, p2y};
                    include(curX, curY);
                    include(p2x, p2y);
                    const float den = p0[0] - 2.0f * p1[0] + p2[0];
                    if (den != 0.0f) {
                        const float t = (p0[0] - p1[0]) / den;
                        if (t > 0.0f && t < 1.0f) {
                            float q[2];
                            xgdraw::evalQuad(p0, p1, p2, t, q);
                            include(q[0], q[1]);
                        }
                    }
                    const float denY = p0[1] - 2.0f * p1[1] + p2[1];
                    if (denY != 0.0f) {
                        const float t = (p0[1] - p1[1]) / denY;
                        if (t > 0.0f && t < 1.0f) {
                            float q[2];
                            xgdraw::evalQuad(p0, p1, p2, t, q);
                            include(q[0], q[1]);
                        }
                    }
                }
                curX = p2x;
                curY = p2y;
                have = true;
                pt += 2u;
                break;
            }
            case XG_PATH_VERB_CUBIC: {
                const float p1x = xgdraw::fromFixed(p->points[pt].x);
                const float p1y = xgdraw::fromFixed(p->points[pt].y);
                const float p2x = xgdraw::fromFixed(p->points[pt + 1u].x);
                const float p2y = xgdraw::fromFixed(p->points[pt + 1u].y);
                const float p3x = xgdraw::fromFixed(p->points[pt + 2u].x);
                const float p3y = xgdraw::fromFixed(p->points[pt + 2u].y);
                if (have) {
                    const float p0[2] = {curX, curY};
                    const float p1[2] = {p1x, p1y};
                    const float p2[2] = {p2x, p2y};
                    const float p3[2] = {p3x, p3y};
                    include(curX, curY);
                    include(p3x, p3y);
                    /* B'(t)/3 = a·t² + b·t + c */
                    const float ax = -p0[0] + 3.0f * p1[0] - 3.0f * p2[0] + p3[0];
                    const float bx = 2.0f * (p0[0] - 2.0f * p1[0] + p2[0]);
                    const float cx = p1[0] - p0[0];
                    const float ay = -p0[1] + 3.0f * p1[1] - 3.0f * p2[1] + p3[1];
                    const float by = 2.0f * (p0[1] - 2.0f * p1[1] + p2[1]);
                    const float cy = p1[1] - p0[1];
                    for (int axis = 0; axis < 2; ++axis) {
                        const float a = (axis == 0) ? ax : ay;
                        const float b = (axis == 0) ? bx : by;
                        const float c = (axis == 0) ? cx : cy;
                        if (fabsf(a) < 1e-12f) {
                            if (fabsf(b) > 1e-12f) {
                                const float t = -c / b;
                                if (t > 0.0f && t < 1.0f) {
                                    float q[2];
                                    xgdraw::evalCubic(p0, p1, p2, p3, t, q);
                                    include(q[0], q[1]);
                                }
                            }
                            continue;
                        }
                        const float disc = b * b - 4.0f * a * c;
                        if (disc < 0.0f) {
                            continue;
                        }
                        const float sq = sqrtf(disc);
                        const float t1 = (-b + sq) / (2.0f * a);
                        const float t2 = (-b - sq) / (2.0f * a);
                        if (t1 > 0.0f && t1 < 1.0f) {
                            float q[2];
                            xgdraw::evalCubic(p0, p1, p2, p3, t1, q);
                            include(q[0], q[1]);
                        }
                        if (t2 > 0.0f && t2 < 1.0f) {
                            float q[2];
                            xgdraw::evalCubic(p0, p1, p2, p3, t2, q);
                            include(q[0], q[1]);
                        }
                    }
                }
                curX = p3x;
                curY = p3y;
                have = true;
                pt += 3u;
                break;
            }
            case XG_PATH_VERB_CLOSE: {
                if (have) {
                    include(curX, curY);
                    include(startX, startY);
                    curX = startX;
                    curY = startY;
                }
                break;
            }
            default:
                break;
        }
    }

    if (!any) {
        *out = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
        return XG_OK;
    }
    *out = XgRectF_Make(minX, minY, maxX - minX, maxY - minY);
    return XG_OK;
}

bool XgPath_Equal(const XgPath* a, const XgPath* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    if (a->verbCount != b->verbCount || a->pointCount != b->pointCount) {
        return false;
    }
    for (uint32_t i = 0; i < a->verbCount; ++i) {
        if (a->verbs[i] != b->verbs[i]) {
            return false;
        }
    }
    for (uint32_t i = 0; i < a->pointCount; ++i) {
        if (a->points[i].x != b->points[i].x || a->points[i].y != b->points[i].y) {
            return false;
        }
    }
    return true;
}

uint32_t XgPath_Hash(const XgPath* p) {
    if (p == nullptr) {
        return 0u;
    }
    /* FNV-1a 32 位：逐字节喂入 verb 与定点坐标 */
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < p->verbCount; ++i) {
        const uint8_t v = static_cast<uint8_t>(p->verbs[i]);
        hash ^= static_cast<uint32_t>(v);
        hash *= 16777619u;
    }
    for (uint32_t i = 0; i < p->pointCount; ++i) {
        const uint32_t xs = static_cast<uint32_t>(p->points[i].x);
        const uint32_t ys = static_cast<uint32_t>(p->points[i].y);
        for (int k = 0; k < 4; ++k) {
            const uint8_t byte = static_cast<uint8_t>((xs >> (k * 8)) & 0xFFu);
            hash ^= static_cast<uint32_t>(byte);
            hash *= 16777619u;
        }
        for (int k = 0; k < 4; ++k) {
            const uint8_t byte = static_cast<uint8_t>((ys >> (k * 8)) & 0xFFu);
            hash ^= static_cast<uint32_t>(byte);
            hash *= 16777619u;
        }
    }
    return hash;
}

uint32_t XgPath_AskVersion(const XgPath* p) {
    if (p == nullptr) {
        return 0u;
    }
    return p->version;
}

XgStatus XgPath_AskSegmentCount(const XgPath* p, uint32_t* n) {
    if (p == nullptr || n == nullptr) {
        return XG_BAD_PARAM;
    }
    *n = p->verbCount;
    return XG_OK;
}

XgStatus XgPath_AskSegment(const XgPath* p, uint32_t index, XgPathVerb* verb, uint32_t* count) {
    if (p == nullptr || verb == nullptr || count == nullptr) {
        return XG_BAD_PARAM;
    }
    uint32_t start = 0;
    uint32_t n = 0;
    if (!pathSegmentAt(p, index, verb, &start, &n)) {
        return XG_RANGE;
    }
    *count = n;
    return XG_OK;
}

XgStatus XgPath_AskPoint(const XgPath* p, uint32_t index, XgPointF* pt) {
    if (p == nullptr || pt == nullptr) {
        return XG_BAD_PARAM;
    }
    if (index >= p->pointCount) {
        return XG_RANGE;
    }
    *pt = pointAtF(p, index);
    return XG_OK;
}

XgStatus XgPath_Simplify(const XgPath* p, float eps, XgPath* dst) {
    if (p == nullptr || dst == nullptr) {
        return XG_BAD_PARAM;
    }
    if (p == dst) {
        return XG_BAD_PARAM;
    }
    const float tol = (eps > 0.0f) ? eps : 0.25f;

    pathResetContent(dst);
    uint32_t pt = 0;
    float curX = 0.0f;
    float curY = 0.0f;
    bool have = false;
    for (uint32_t i = 0; i < p->verbCount; ++i) {
        const XgPathVerb verb = p->verbs[i];
        switch (verb) {
            case XG_PATH_VERB_MOVE: {
                const float x = xgdraw::fromFixed(p->points[pt].x);
                const float y = xgdraw::fromFixed(p->points[pt].y);
                XgStatus st = pathAppendVerb(dst, XG_PATH_VERB_MOVE);
                if (st != XG_OK) {
                    return st;
                }
                st = pathAppendPoint(dst, x, y);
                if (st != XG_OK) {
                    return st;
                }
                curX = x;
                curY = y;
                have = true;
                pt += 1u;
                break;
            }
            case XG_PATH_VERB_LINE: {
                const float x = xgdraw::fromFixed(p->points[pt].x);
                const float y = xgdraw::fromFixed(p->points[pt].y);
                pt += 1u;
                if (!have) {
                    break;
                }
                if (pointDistance(curX, curY, x, y) <= tol) {
                    /* 冗余点：与当前点重合，直接丢弃 */
                    break;
                }
                /* 若上一个点与当前点几乎共线，则丢掉上一个点（保留更远的端点） */
                if (dst->pointCount >= 2u && dst->verbCount >= 2u &&
                    dst->verbs[dst->verbCount - 1u] == XG_PATH_VERB_LINE) {
                    const XgPointF prev = pointAtF(dst, dst->pointCount - 2u);
                    const XgPointF last = pointAtF(dst, dst->pointCount - 1u);
                    if (pointLineDistance(last.x, last.y, prev.x, prev.y, x, y) <= tol) {
                        pathDropLastPoint(dst);
                    }
                }
                XgStatus st = pathAppendVerb(dst, XG_PATH_VERB_LINE);
                if (st != XG_OK) {
                    return st;
                }
                st = pathAppendPoint(dst, x, y);
                if (st != XG_OK) {
                    return st;
                }
                curX = x;
                curY = y;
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
                /* 控制点贴近弦 ⇒ 退化为直线 */
                if (pointLineDistance(p1x, p1y, curX, curY, p2x, p2y) <= tol) {
                    XgStatus st = pathAppendVerb(dst, XG_PATH_VERB_LINE);
                    if (st != XG_OK) {
                        return st;
                    }
                    st = pathAppendPoint(dst, p2x, p2y);
                    if (st != XG_OK) {
                        return st;
                    }
                } else {
                    XgStatus st = pathAppendVerb(dst, XG_PATH_VERB_QUAD);
                    if (st != XG_OK) {
                        return st;
                    }
                    st = pathAppendPoint(dst, p1x, p1y);
                    if (st != XG_OK) {
                        return st;
                    }
                    st = pathAppendPoint(dst, p2x, p2y);
                    if (st != XG_OK) {
                        return st;
                    }
                }
                curX = p2x;
                curY = p2y;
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
                /* 曲线对弦的最大偏离：用若干采样点近似（保守：取最大偏离） */
                const float p0[2] = {curX, curY};
                const float p1[2] = {p1x, p1y};
                const float p2[2] = {p2x, p2y};
                const float p3[2] = {p3x, p3y};
                float maxDev = 0.0f;
                for (int s = 1; s < 8; ++s) {
                    const float t = static_cast<float>(s) / 8.0f;
                    float q[2];
                    xgdraw::evalCubic(p0, p1, p2, p3, t, q);
                    const float dev = pointLineDistance(q[0], q[1], curX, curY, p3x, p3y);
                    if (dev > maxDev) {
                        maxDev = dev;
                    }
                }
                if (maxDev <= tol) {
                    XgStatus st = pathAppendVerb(dst, XG_PATH_VERB_LINE);
                    if (st != XG_OK) {
                        return st;
                    }
                    st = pathAppendPoint(dst, p3x, p3y);
                    if (st != XG_OK) {
                        return st;
                    }
                } else {
                    XgStatus st = pathAppendVerb(dst, XG_PATH_VERB_CUBIC);
                    if (st != XG_OK) {
                        return st;
                    }
                    st = pathAppendPoint(dst, p1x, p1y);
                    if (st != XG_OK) {
                        return st;
                    }
                    st = pathAppendPoint(dst, p2x, p2y);
                    if (st != XG_OK) {
                        return st;
                    }
                    st = pathAppendPoint(dst, p3x, p3y);
                    if (st != XG_OK) {
                        return st;
                    }
                }
                curX = p3x;
                curY = p3y;
                break;
            }
            case XG_PATH_VERB_CLOSE: {
                XgStatus st = pathAppendVerb(dst, XG_PATH_VERB_CLOSE);
                if (st != XG_OK) {
                    return st;
                }
                break;
            }
            default:
                break;
        }
    }
    pathRebuildState(dst);
    return XG_OK;
}

bool XgPath_Contains(const XgPath* p, float x, float y) {
    if (p == nullptr) {
        return false;
    }
    int32_t crossings = 0;
    float curX = 0.0f;
    float curY = 0.0f;
    float startX = 0.0f;
    float startY = 0.0f;
    bool have = false;
    uint32_t pt = 0;
    /* 展平缓冲：段内细分最多 XG_PATH_MAX_SUBDIVISION 个子段 */
    float flat[2u * (XG_PATH_MAX_SUBDIVISION + 1u)];

    for (uint32_t i = 0; i < p->verbCount; ++i) {
        const XgPathVerb verb = p->verbs[i];
        switch (verb) {
            case XG_PATH_VERB_MOVE: {
                curX = xgdraw::fromFixed(p->points[pt].x);
                curY = xgdraw::fromFixed(p->points[pt].y);
                startX = curX;
                startY = curY;
                have = true;
                pt += 1u;
                break;
            }
            case XG_PATH_VERB_LINE: {
                const float nx = xgdraw::fromFixed(p->points[pt].x);
                const float ny = xgdraw::fromFixed(p->points[pt].y);
                pt += 1u;
                if (have) {
                    countCrossing(x, y, curX, curY, nx, ny, &crossings);
                }
                curX = nx;
                curY = ny;
                have = true;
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
                const float p0[2] = {curX, curY};
                const float p1[2] = {p1x, p1y};
                const float p2[2] = {p2x, p2y};
                uint32_t n = 0;
                flattenQuad(p0, p1, p2, flat, XG_PATH_MAX_SUBDIVISION + 1u, &n);
                for (uint32_t k = 1; k < n; ++k) {
                    countCrossing(x, y, flat[(k - 1u) * 2u], flat[(k - 1u) * 2u + 1u],
                                  flat[k * 2u], flat[k * 2u + 1u], &crossings);
                }
                curX = p2x;
                curY = p2y;
                have = true;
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
                const float p0[2] = {curX, curY};
                const float p1[2] = {p1x, p1y};
                const float p2[2] = {p2x, p2y};
                const float p3[2] = {p3x, p3y};
                uint32_t n = 0;
                flattenCubic(p0, p1, p2, p3, flat, XG_PATH_MAX_SUBDIVISION + 1u, &n);
                for (uint32_t k = 1; k < n; ++k) {
                    countCrossing(x, y, flat[(k - 1u) * 2u], flat[(k - 1u) * 2u + 1u],
                                  flat[k * 2u], flat[k * 2u + 1u], &crossings);
                }
                curX = p3x;
                curY = p3y;
                have = true;
                break;
            }
            case XG_PATH_VERB_CLOSE: {
                if (have) {
                    countCrossing(x, y, curX, curY, startX, startY, &crossings);
                    curX = startX;
                    curY = startY;
                }
                break;
            }
            default:
                break;
        }
    }
    /* 末条子路径若未闭合，隐式闭合后再判定（填充语义即如此） */
    if (have) {
        countCrossing(x, y, curX, curY, startX, startY, &crossings);
    }
    return (crossings & 1) != 0;
}

XgStatus XgPath_Union(const XgPath* a, const XgPath* b, XgPath* dst) {
    (void)a;
    (void)b;
    (void)dst;
    /* 首发不提供精确布尔运算：需要鲁棒谓词（无 epsilon 的符号判定），其实现成本
     * 高于整个 2D 光栅内核（05 篇 §9）。MILD 级返回，调用方据能力探测跳过。 */
    return XG_NOT_IMPLEMENTED;
}

}  // extern "C"
