/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Anchor.cpp
 *  模块:   layout（L6 布局） / anchor（锚定布局管理器与子项锚定属性）
 *  职责:   XgAnchor_SetItem / XgAnchor_AskItem 的真实实现与锚定 → 约束的展开
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **锚定是约束图的一种形状，不是第二套求解器**（08 篇 §4.1 / Anchor.h）：
 *      本文件只负责**存取锚定规格**与**把规格展开成约束边**；真正的定位由
 *      Engine.cpp 的同一套求解器完成 ⇒ 锚定子项与流式子项可以混排。
 *
 *      **锚边用逻辑边（START / END / CENTER）**：容器方向为 RTL 时 START 即右
 *      ⇒ **锚定属性不随方向改变而重写**，只随方向改变而解释不同（08 篇 §8）。
 *
 *      **锚定只定位，不定尺寸**：子项在被锚定的两个轴上取其首选尺寸；宿主若要
 *      指定尺寸，走约束图（`XgConstraint_Add`）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/anchor、layout/constraint、
 *          layout/internal/anchorrules、layout/internal/layoutstore（同层或向下）
 *  导出:   XgAnchor_SetItem、XgAnchor_AskItem
 *  不变量: 同一子项的锚定属性唯一；h/v 取值限于 START/END/CENTER；
 *          登记锚定属性的子项同时进入该管理器的子项表（仍是该布局的子项）
 *  线程:   thread-affine（布局管理器绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 5 B5-1：让 XG_LAYOUT_KIND_ANCHOR 从
 *                      "恒 XG_UNSUPPORTED"变成可实现；口径见 08 篇 §13.3.1）
 *============================================================================*/
#include "Layout/Internal/AnchorRules.h"
#include "Layout/Internal/ConstraintStore.h"
#include "Layout/Internal/LayoutStore.h"

#include <string.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Anchor.h"

namespace {

/// 锚定属性变化 ⇒ 绑定容器标脏并累计失效计数（Anchor.h 的 @note：追加属性不立即求解）。
void markAnchorDirty(xgui::layout::LayoutRegistry& reg,
                     xgui::layout::LayoutObject& obj) {
    obj.stats.invalidatedCount += 1;
    if (XgHandle_IsNull(obj.boundWidget)) {
        return;
    }
    auto it = reg.widgets.find(obj.boundWidget);
    if (it == reg.widgets.end()) {
        return;
    }
    it->second.dirty = true;
    it->second.measureVersion += 1u;
}

/// 构造一条"参照父容器"的锚定约束边。
///
/// @param[in] child 子控件句柄。
/// @param[in] axis  作用轴。
/// @param[in] edge  锚边（逻辑边；from 与 to 取同一条边）。
/// @param[in] delta 偏移（已按方向取号）。
/// @return 约束描述。
XgConstraint anchorConstraint(XgHandle child, XgAxis axis, XgEdge edge, float delta) {
    XgConstraint c;
    c.from = child;
    c.axis = axis;
    c.fromEdge = edge;
    c.to = XG_HANDLE_NULL;  /* 参照父容器 */
    c.toEdge = edge;
    c.kind = XG_CONSTRAINT_ADD;
    c.delta = delta;
    c.ratio = 0.0f;
    c.strength = xgui::layout::kAnchorStrength;
    c.flags = XG_CONSTRAINT_FLAG_SOLVE | XG_CONSTRAINT_FLAG_BREAKABLE;
    return c;
}

}  // namespace

using xgui::layout::ChildEntry;
using xgui::layout::LayoutObject;
using xgui::layout::LayoutRegistry;
using xgui::layout::lookupLayoutLocked;
using xgui::layout::lookupWidgetLocked;
using xgui::layout::withRegistry;
using xgui::layout::WidgetNode;

XgStatus XgAnchor_SetItem(XgLayout layout, XgHandle child, const XgAnchorItem* item) {
    if (item == nullptr || XgHandle_IsNull(child)) {
        return XG_BAD_PARAM;
    }
    /* 锚边只允许 START / END / CENTER（Anchor.h 的不变量）。
     * ⚠ **按位取原始整数**再判定（不按枚举类型加载）：宿主可能塞入**枚举外**的
     *   取值 ⇒ 按枚举加载它按 C++ 标准是 UB，UBSan 的 enum 检查会在加载点报错
     *   ——而"收到非法值必须被拒"正是这里要验证的行为 ⇒ 这个 UB 是**被测行为
     *   本身**（与测试夹具 outOfRangeEnum 的处理同款）。 */
    int32_t hValue = 0;
    int32_t vValue = 0;
    memcpy(&hValue, &item->h, sizeof(item->h));
    memcpy(&vValue, &item->v, sizeof(item->v));
    if (!xgui::layout::anchorEdgeValueValid(hValue)
        || !xgui::layout::anchorEdgeValueValid(vValue)) {
        return XG_BAD_PARAM;
    }
    /* 偏移必须是有限值：NaN / Inf 会把几何污染成不可复现的值。 */
    if (!xgui::layout::isFiniteValue(item->offsetH)
        || !xgui::layout::isFiniteValue(item->offsetV)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, child, item](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        const XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        obj->anchorItems[child] = *item;
        /* 登记锚定属性 ⇒ 该子项**仍是该布局的子项**（可被读回几何 / 可被遍历）。 */
        bool found = false;
        for (const ChildEntry& entry : obj->children) {
            if (entry.child == child) {
                found = true;
                break;
            }
        }
        if (!found) {
            ChildEntry entry;
            entry.child = child;
            obj->children.push_back(entry);
        }
        WidgetNode* node = nullptr;
        const XgStatus nodeSt = lookupWidgetLocked(reg, child, true, &node);
        if (nodeSt != XG_OK) {
            return nodeSt;
        }
        markAnchorDirty(reg, *obj);
        return XG_OK;
    });
}

XgStatus XgAnchor_AskItem(XgLayout layout, XgHandle child, XgAnchorItem* out) {
    if (out == nullptr || XgHandle_IsNull(child)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, child, out](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        const XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;  /* 失败不写出参 */
        }
        auto it = obj->anchorItems.find(child);
        if (it != obj->anchorItems.end()) {
            *out = it->second;
            return XG_OK;
        }
        /* 未设置过 ⇒ 默认值（h=START、v=START、偏移 0）。 */
        *out = XgAnchorItem{XG_EDGE_START, XG_EDGE_START, 0.0f, 0.0f};
        return XG_OK;
    });
}

/* ── 锚定 → 约束边的展开（层内规则，见 AnchorRules.h） ─────────────────────── */

namespace xgui {
namespace layout {

void expandAnchorConstraints(XgHandle child, const XgAnchorItem& item, bool rtl,
                             std::vector<XgConstraint>& out) {
    /* 水平轴：逻辑方向决定取号（LTR = +1，RTL = −1）。
     * START / CENTER 沿逻辑方向内缩 ⇒ +offset；END 沿逻辑方向内缩 ⇒ −offset
     * （"止边内缩"= 止边往起边靠）。 */
    const float hSign = rtl ? -1.0f : 1.0f;
    const float hDelta = hSign * item.offsetH * ((item.h == XG_EDGE_END) ? -1.0f : 1.0f);
    out.push_back(anchorConstraint(child, XG_AXIS_H, item.h, hDelta));

    /* 垂直轴：方向**不影响**垂直轴（START=上、END=下恒定）。 */
    const float vDelta = item.offsetV * ((item.v == XG_EDGE_END) ? -1.0f : 1.0f);
    out.push_back(anchorConstraint(child, XG_AXIS_V, item.v, vDelta));
}

}  // namespace layout
}  // namespace xgui
