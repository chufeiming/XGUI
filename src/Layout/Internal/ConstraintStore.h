/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ConstraintStore.h
 *  模块:   layout（L6 布局） / internal（约束图的数据校验与比较口径）
 *  职责:   约束字段合法性校验、约束等价比较与约束图的内部读写工具
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **约束的合法性在入口一次性判死**：Constraint.h 的 @retval 写明"c 字段非法
 *      （strength 越界等）⇒ XG_BAD_PARAM"。把校验集中在头里，是为了让**增删查
 *      三条路径共用同一套口径**——否则"加得进、删不掉、查不出"会成为最难查的
 *      一类缺陷。
 *
 *      **等价比较不参与 flags**：Constraint.h 的 Remove 明确"按值比较，flags 不
 *      参与比较"。flags 是**行为位**（是否参与求解 / 是否可放弃），不是约束的
 *      身份；把行为位算进身份会让"改了 flags 就删不掉原约束"。
 *
 *      **本层看不到控件对象表** ⇒ 只能校验句柄的**形式**（非空、边/轴/种类在
 *      枚举内），不能校验句柄是否真的存在。句柄的悬空判定由持有控件表的那一层
 *      负责——这是分层的代价，写在这里以免后来者误以为本层能查。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/constraint（仅允许向下或同层依赖）
 *  导出:   无（内部校验口径；实现见 src/Layout/Constraint.cpp）
 *  不变量: isFiniteValue 对 NaN 返回 false；constraintFieldsValid 对 NaN 字段
 *          一律判非法
 *  线程:   immutable（纯函数，无共享可变状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *============================================================================*/
#ifndef XGUI_LAYOUT_INTERNAL_CONSTRAINTSTORE_H
#define XGUI_LAYOUT_INTERNAL_CONSTRAINTSTORE_H

#include <stdint.h>

#include <cfloat>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Constraint.h"

namespace xgui {
namespace layout {

/// 浮点是否为有限值（NaN / Inf 一律判否）。
inline bool isFiniteValue(float v) {
    return (v == v) && (v <= FLT_MAX) && (v >= -FLT_MAX);
}

/// 约束字段是否合法（只查**形式**，不查句柄是否存在）。
///
/// @param[in] c 约束描述。
/// @return true 表示字段合法。
/// @note 强度必须落在 [0,1]；轴/边/种类必须在枚举内；flags 只能是已登记位；
///       基线边只在垂直轴有效；delta / ratio 必须是有限值。
inline bool constraintFieldsValid(const XgConstraint& c) {
    if (XgHandle_IsNull(c.from)) {
        return false;
    }
    if (c.axis != XG_AXIS_H && c.axis != XG_AXIS_V) {
        return false;
    }
    if (c.fromEdge != XG_EDGE_START && c.fromEdge != XG_EDGE_END
        && c.fromEdge != XG_EDGE_CENTER && c.fromEdge != XG_EDGE_BASELINE) {
        return false;
    }
    if (c.toEdge != XG_EDGE_START && c.toEdge != XG_EDGE_END
        && c.toEdge != XG_EDGE_CENTER && c.toEdge != XG_EDGE_BASELINE) {
        return false;
    }
    if (c.kind != XG_CONSTRAINT_EQUAL && c.kind != XG_CONSTRAINT_LESS
        && c.kind != XG_CONSTRAINT_GREATER && c.kind != XG_CONSTRAINT_ADD
        && c.kind != XG_CONSTRAINT_PERCENT) {
        return false;
    }
    /* 强度 ∈ [0,1]（写成"否定式"⇒ NaN 也被判非法） */
    if (!(c.strength >= 0.0f && c.strength <= 1.0f)) {
        return false;
    }
    if (!isFiniteValue(c.delta) || !isFiniteValue(c.ratio)) {
        return false;
    }
    const uint32_t known = XG_CONSTRAINT_FLAG_SOLVE | XG_CONSTRAINT_FLAG_BREAKABLE;
    if ((c.flags & ~known) != 0u) {
        return false;
    }
    /* 基线只在垂直轴有效 */
    if (c.axis == XG_AXIS_H
        && (c.fromEdge == XG_EDGE_BASELINE || c.toEdge == XG_EDGE_BASELINE)) {
        return false;
    }
    return true;
}

/// 两条约束是否等价（**flags 不参与比较**，见 Constraint.h 的 Remove）。
inline bool constraintSame(const XgConstraint& a, const XgConstraint& b) {
    return a.from == b.from && a.axis == b.axis && a.fromEdge == b.fromEdge
        && a.to == b.to && a.toEdge == b.toEdge && a.kind == b.kind
        && a.delta == b.delta && a.ratio == b.ratio && a.strength == b.strength;
}

/// 在约束表中查找等价项（返回下标；无则返回 -1）。
inline int32_t findConstraint(const std::vector<XgConstraint>& list,
                              const XgConstraint& c) {
    for (size_t i = 0u; i < list.size(); ++i) {
        if (constraintSame(list[i], c)) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

/// 约束是否**参与本轮求解**（SOLVE 位）。
inline bool constraintParticipates(const XgConstraint& c) {
    return (c.flags & XG_CONSTRAINT_FLAG_SOLVE) != 0u;
}

/// 约束是否**可被放弃**（BREAKABLE 位 ⇒ 软约束）。
inline bool constraintBreakable(const XgConstraint& c) {
    return (c.flags & XG_CONSTRAINT_FLAG_BREAKABLE) != 0u;
}

}  // namespace layout
}  // namespace xgui

#endif /* XGUI_LAYOUT_INTERNAL_CONSTRAINTSTORE_H */
