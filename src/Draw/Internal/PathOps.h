/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PathOps.h
 *  模块:   draw（L2 绘制与几何） / internal（路径层内接口与布尔运算）
 *  职责:   路径的层内布局、构造原语与四则布尔运算（并/交/差/异或）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **路径布局从 Path.cpp 提到本私有头**：布尔运算必须逐点读取**原始定点
 *      整数**——公共面的 `XgPath_AskPoint` 走 float 往返，而 SDF16.16 的 32 位
 *      定点经 float 往返后超过 2^23 的值不再可逆 ⇒ 精确谓词无从谈起。公共头
 *      仍是不透明类型（布局只在本层可见，与 Geometry.h 公布 `XgImageData`
 *      布局是同一条既有做法）。
 *
 *      **布尔运算 = 平面剖分 + 标签比较**：两条路径的所有线段求交、切成"片段"
 *      后构成平面图；每个片段两侧各有一个标签（在 A 内？ 在 B 内？）⇒ 四个
 *      操作统一成"比较两侧标签"：并 = A∨B、交 = A∧B、差 = A∧¬B、异或 = A⊕B。
 *      结果边界按"结果区在左"定向后逐环追踪 ⇒ 输出即结果区的边界闭合折线，
 *      其奇偶填充与结果区逐点一致（既有命中判定可直接验证）。
 *
 *      **符号判定全部是精确整数运算**：坐标平移后按 2 的幂缩放，跨度上限
 *      2^29 定点单位；谓词用 int64 叉积的**符号**判定，**不引入 epsilon**
 *      ⇒ 退化（共线/相切/共边/自交）情形的结果是确定的而非随机翻转。曲线按
 *      自适应细分展平成折线（误差 <= 0.25px 量级）⇒ 输出是折线多边形。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/path、draw/geometry（仅允许向下依赖）
 *  导出:   xgpathops::booleanOp / unionOp / intersectOp / subtractOp / xorOp（层内私有）
 *  不变量: 失败不写出参；成功时结果路径只含 MOVE/LINE/CLOSE（闭合折线多边形）；
 *          结果的奇偶填充 == 四个操作的解析真值
 *  线程:   reentrant（无共享可变状态；出参由调用方持有）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：路径布尔运算层内私有接口）
 *============================================================================*/
#ifndef XGUI_DRAW_INTERNAL_PATHOPS_H
#define XGUI_DRAW_INTERNAL_PATHOPS_H

#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Path.h"

#include "Draw/Internal/Geometry.h"

/// 路径对象（不透明类型的唯一实现）。
///
/// 定义在**全局作用域**：公共头只前向声明了 `struct XgPath`，实现必须在此
/// 补全同一个类型；若放进匿名命名空间，会变成与公共头无关的另一类型，
/// 出参类型随即对不上（这是不透明类型实现的经典陷阱）。
///
/// 本私有头公布布局，是为了让层内布尔运算能逐点读取**原始定点整数**
/// （理由见文件头「说明」）。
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

namespace xgpathops {

/// 单个 verb 消费的点数。
inline uint32_t verbPointCount(XgPathVerb verb) {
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
inline XgStatus appendVerb(XgPath* p, XgPathVerb verb) {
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

/// 追加**定点**点（不做 float 往返 ⇒ 大坐标下仍逐位精确）。
inline XgStatus appendFixedPoint(XgPath* p, int32_t fx, int32_t fy) {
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
    p->points[p->pointCount].x = fx;
    p->points[p->pointCount].y = fy;
    p->pointCount += 1u;
    return XG_OK;
}

/// 追加点（量化到 SDF16.16）。
inline XgStatus appendPoint(XgPath* p, float x, float y) {
    return appendFixedPoint(p, xgdraw::toFixed(x), xgdraw::toFixed(y));
}

/// 把路径内容复位（派生操作覆写目标前调用）。
inline void resetContent(XgPath* p) {
    p->verbCount = 0;
    p->pointCount = 0;
    p->hasCurrent = false;
    p->subpathClosed = false;
    p->subpathStart = 0;
    p->cur.x = 0;
    p->cur.y = 0;
}

/// 依据 verb 流重建"当前子路径"状态（变换/简化/布尔运算后调用）。
inline void rebuildState(XgPath* p) {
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
            if (seenMove) {
                /* CLOSE 之后当前点回到**子路径起点**（公共头的闭合语义） */
                p->cur = p->points[lastMove];
            }
        }
        if (n > 0) {
            p->cur = p->points[pt + n - 1u];
        }
        pt += n;
    }
    p->hasCurrent = seenMove && p->verbCount > 0;
    p->subpathStart = lastMove;
}

/// 布尔运算类型。
enum class BoolOp {
    Union,      ///< 并集：A ∪ B
    Intersect,  ///< 交集：A ∩ B
    Subtract,   ///< 差集：A − B
    Xor         ///< 异或：A △ B
};

/// 四则布尔运算（层内私有）。
///
/// @param[in]  a   路径甲。
/// @param[in]  b   路径乙。
/// @param[out] dst 结果路径（成功时整体替换；**失败时不写出参**）。
/// @param[in]  op  运算类型。
/// @return XgStatus 成功返回 XG_OK。
/// @retval XG_BAD_PARAM   a/b/dst 为空，或 a/b 与 dst 是同一路径。
/// @retval XG_RANGE       线段数超出 O(n²) 剖分上限，或结果点数/段数超限。
/// @retval XG_UNSUPPORTED 精确谓词的退化情形无法判定（MILD 级）。
XgStatus booleanOp(const XgPath* a, const XgPath* b, XgPath* dst, BoolOp op);

/// 并集（层内私有；将来公共面 `XgPath_Union` 的实现体）。
inline XgStatus unionOp(const XgPath* a, const XgPath* b, XgPath* dst) {
    return booleanOp(a, b, dst, BoolOp::Union);
}

/// 交集（层内私有；将来公共面 `XgPath_Intersect` 的实现体）。
inline XgStatus intersectOp(const XgPath* a, const XgPath* b, XgPath* dst) {
    return booleanOp(a, b, dst, BoolOp::Intersect);
}

/// 差集 A−B（层内私有；将来公共面 `XgPath_Subtract` 的实现体）。
inline XgStatus subtractOp(const XgPath* a, const XgPath* b, XgPath* dst) {
    return booleanOp(a, b, dst, BoolOp::Subtract);
}

/// 异或（层内私有；将来公共面 `XgPath_Xor` 的实现体）。
inline XgStatus xorOp(const XgPath* a, const XgPath* b, XgPath* dst) {
    return booleanOp(a, b, dst, BoolOp::Xor);
}

}  // namespace xgpathops

#endif /* XGUI_DRAW_INTERNAL_PATHOPS_H */
