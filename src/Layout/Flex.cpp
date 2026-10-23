/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Flex.cpp
 *  模块:   layout（L6 布局） / flex（弹性盒管理器与其属性）
 *  职责:   Flex 管理器的方向 / 换行 / 对齐 / 间隙与子项属性的读写（真实实现）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **Flex 不是第二套求解器**（08 篇 §4.2）：方向 / 换行 / 对齐 / 间隙 /
 *      子项属性都是**约束图的特定形状**的参数化描述——它们被翻译成约束后交给
 *      同一套求解器（见 Engine.cpp）。本文件只负责**存取这些参数**。
 *      **BOX_H / BOX_V 与 Flex 同构**：它们是"方向固定、无伸缩"的 Flex 变体
 *      ⇒ 共用同一套属性入口，isFlexKind() 判定即可。
 *
 *      **order 在同父容器内唯一**：Flex.h 的不变量写明"order 为有符号且同父
 *      容器内唯一"，且 SetItem 的 @retval 有 XG_ALREADY_EXISTS ⇒ 登记第二个
 *      相同 order 的子项必须被拒（否则排列次序不确定）。
 *
 *      **默认 shrink = 1**：空间不足时**默认允许压缩**——否则界面在窄屏下会
 *      溢出（Flex.h 的 @note）。这是"失败模式可见"与"默认不溢出"的折中。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/flex、layout/layoutmgr、
 *          layout/internal/layoutstore（仅允许向下或同层依赖）
 *  导出:   XgFlex_SetDirection、XgFlex_SetWrap、XgFlex_SetJustify、XgFlex_SetAlign、
 *          XgFlex_SetGap、XgFlex_SetItem、XgFlex_AskItem
 *  不变量: grow/shrink/basis >= 0；同一管理器的子项 order 互不相同；
 *          绑定容器的管理器至多一个
 *  线程:   thread-affine（Flex 管理器绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Layout/Internal/LayoutStore.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Flex.h"

namespace {

/// 在**一次持锁**内取出 Flex 管理器并执行操作（非 Flex 种类 ⇒ XG_BAD_PARAM）。
template <typename Fn>
XgStatus withFlexLayout(XgLayout layout, Fn fn) {
    return xgui::layout::withRegistry([layout, fn](xgui::layout::LayoutRegistry& reg)
                                          -> XgStatus {
        xgui::layout::LayoutObject* obj = nullptr;
        const XgStatus st = xgui::layout::lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        if (!xgui::layout::isFlexKind(obj->kind)) {
            return XG_BAD_PARAM;  /* 该管理器不是 Flex 语义 */
        }
        return fn(reg, *obj);
    });
}

/// 管理器属性变化 ⇒ 绑定容器标脏并累计失效计数（Flex.h 的 @note）。
void markFlexDirty(xgui::layout::LayoutRegistry& reg,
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

}  // namespace

using xgui::layout::ChildEntry;
using xgui::layout::LayoutRegistry;
using xgui::layout::WidgetNode;

XgStatus XgFlex_SetDirection(XgLayout layout, XgFlexDirection dir) {
    const int32_t value = static_cast<int32_t>(dir);
    if (value < 0 || value > static_cast<int32_t>(XG_FLEX_COLUMN_REVERSE)) {
        return XG_BAD_PARAM;
    }
    return withFlexLayout(layout, [dir](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        obj.direction = dir;
        markFlexDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgFlex_SetWrap(XgLayout layout, XgFlexWrap wrap) {
    const int32_t value = static_cast<int32_t>(wrap);
    if (value < 0 || value > static_cast<int32_t>(XG_FLEX_WRAP_REVERSE)) {
        return XG_BAD_PARAM;
    }
    return withFlexLayout(layout, [wrap](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        obj.wrap = wrap;
        markFlexDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgFlex_SetJustify(XgLayout layout, XgFlexJustify justify) {
    const int32_t value = static_cast<int32_t>(justify);
    if (value < 0 || value > static_cast<int32_t>(XG_FLEX_JUSTIFY_SPACE_EVENLY)) {
        return XG_BAD_PARAM;
    }
    return withFlexLayout(layout, [justify](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        obj.justify = justify;
        markFlexDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgFlex_SetAlign(XgLayout layout, XgFlexAlign align) {
    const int32_t value = static_cast<int32_t>(align);
    if (value < 0 || value > static_cast<int32_t>(XG_FLEX_ALIGN_BASELINE)) {
        return XG_BAD_PARAM;
    }
    return withFlexLayout(layout, [align](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        obj.align = align;
        markFlexDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgFlex_SetGap(XgLayout layout, float gap) {
    return withFlexLayout(layout, [gap](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        obj.gap = (gap > 0.0f) ? gap : 0.0f;  /* 负值按 0 处理 */
        markFlexDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgFlex_SetItem(XgLayout layout, XgHandle child, const XgFlexItem* item) {
    if (item == nullptr || XgHandle_IsNull(child)) {
        return XG_BAD_PARAM;
    }
    if (item->grow < 0.0f || item->shrink < 0.0f || item->basis < 0.0f) {
        return XG_BAD_PARAM;
    }
    return withFlexLayout(layout, [child, item](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        /* order 在同父容器内唯一 ⇒ 拒绝与既有子项重复的 order。 */
        for (const ChildEntry& entry : obj.children) {
            if (entry.child == child) {
                continue;
            }
            if (entry.flex.order == item->order) {
                return XG_ALREADY_EXISTS;
            }
        }
        bool found = false;
        for (ChildEntry& entry : obj.children) {
            if (entry.child == child) {
                entry.flex = *item;
                found = true;
                break;
            }
        }
        if (!found) {
            ChildEntry entry;
            entry.child = child;
            entry.flex = *item;
            obj.children.push_back(entry);
        }
        /* 登记即入子项表 ⇒ 该子项属于绑定容器（本层需要它的节点状态）。 */
        WidgetNode* node = nullptr;
        const XgStatus st = xgui::layout::lookupWidgetLocked(reg, child, true, &node);
        if (st != XG_OK) {
            return st;
        }
        markFlexDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgFlex_AskItem(XgLayout layout, XgHandle child, XgFlexItem* out) {
    if (out == nullptr || XgHandle_IsNull(child)) {
        return XG_BAD_PARAM;
    }
    return withFlexLayout(layout, [child, out](LayoutRegistry&, xgui::layout::LayoutObject& obj) -> XgStatus {
        for (const ChildEntry& entry : obj.children) {
            if (entry.child == child) {
                *out = entry.flex;
                return XG_OK;
            }
        }
        /* 未设置过 ⇒ 默认值（grow=0 / shrink=1 / basis=0 / order=0 / AUTO）。 */
        *out = XgFlexItem{0.0f, 1.0f, 0.0f, 0, XG_FLEX_ALIGN_AUTO};
        return XG_OK;
    });
}
