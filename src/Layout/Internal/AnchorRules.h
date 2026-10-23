/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AnchorRules.h
 *  模块:   layout（L6 布局） / internal（锚定属性的合法性口径与约束展开）
 *  职责:   锚定规格的校验口径，以及"锚定 → 约束边"的展开规则
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **锚定是约束图的一种形状，不是第二套求解器**（08 篇 §4.1 / Anchor.h）：
 *      一条"锚定到父容器右上角、内缩 8"展开为两条约束边，与 Flex / Grid 同源
 *      ⇒ 锚定子项与流式子项可以混排在同一个容器里，求解器也只有一套。
 *
 *      **展开式用"逻辑边"书写**：约束边的 `fromEdge` / `toEdge` 取同一条逻辑边
 *      （START↔START、END↔END、CENTER↔CENTER），偏移量 `delta` 按方向取号
 *      ——LTR 时 `delta = +offset`（END 边取负，因其语义是"止边内缩"），
 *      RTL 时水平轴整体取号 ⇒ **同一份规格在 LTR / RTL 下写法不变**。
 *
 *      **锚定约束是软约束**（strength < 1）：锚定属性负责"默认位置"，用户显式
 *      写在约束图里的硬约束优先（08 篇 §13.1 的软硬口径）⇒ 锚定被压过时计入
 *      未满足数，可诊断。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/anchor、layout/constraint（同层或向下）
 *  导出:   anchorEdgeValueValid、kAnchorStrength、expandAnchorConstraints
 *  不变量: 展开出的约束边一律 `to == XG_HANDLE_NULL`（参照父容器）、
 *          带 SOLVE + BREAKABLE 标志、strength < 1
 *  线程:   immutable（纯函数，无共享可变状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 5 B5-1：锚定属性的校验口径与约束展开）
 *============================================================================*/
#ifndef XGUI_LAYOUT_INTERNAL_ANCHORRULES_H
#define XGUI_LAYOUT_INTERNAL_ANCHORRULES_H

#include <stdint.h>

#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Anchor.h"
#include "XGUI/Layout/Constraint.h"

namespace xgui {
namespace layout {

/// 锚定边的取值是否合法（**只允许 START / END / CENTER**；BASELINE 不合法）。
///
/// @param[in] value 锚边的**原始整数**取值（不是枚举类型本身）。
/// @return true 表示合法。
/// @note Anchor.h 的不变量写明"h/v 取值限于 XgEdge 的 START/END/CENTER" ⇒
///       BASELINE（仅垂直轴有效）不是合法的锚边。
/// @note **为什么按整数判定**：公共结构体里的边字段是枚举类型，而宿主可能塞入
///       **枚举外**的取值 ⇒ 按枚举类型加载它按 C++ 标准是 UB，UBSan 的 enum
///       检查会在"按枚举加载"处报错——而"收到非法值必须被拒"恰恰是本层要
///       验证的行为 ⇒ 这个 UB 是**被测行为本身**（与测试夹具 outOfRangeEnum
///       的处理同款：按位取原始整数，绕开枚举加载）。
inline bool anchorEdgeValueValid(int32_t value) {
    return value == static_cast<int32_t>(XG_EDGE_START)
        || value == static_cast<int32_t>(XG_EDGE_END)
        || value == static_cast<int32_t>(XG_EDGE_CENTER);
}

/// 锚定约束的强度（**软约束**：显式约束优先，锚定只给默认位置）。
constexpr float kAnchorStrength = 0.5f;

/// 把锚定规格展开成**两条约束边**（水平 + 垂直），追加到 out。
///
/// @param[in]  child 子控件句柄（约束的 `from`）。
/// @param[in]  item  锚定规格。
/// @param[in]  rtl   水平轴是否处于 RTL（逻辑起 = 右）。
/// @param[out] out   约束表（追加）。
/// @note 偏移恒为"内缩"语义（朝容器内侧为正）：START 边 +offset、END 边 −offset、
///       CENTER 边 +offset（沿逻辑方向）；RTL 时水平轴取号翻转。
void expandAnchorConstraints(XgHandle child, const XgAnchorItem& item, bool rtl,
                             std::vector<XgConstraint>& out);

}  // namespace layout
}  // namespace xgui

#endif /* XGUI_LAYOUT_INTERNAL_ANCHORRULES_H */
