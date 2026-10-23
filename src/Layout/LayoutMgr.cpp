/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   LayoutMgr.cpp
 *  模块:   layout（L6 布局） / layoutmgr（内置布局管理器注册与创建）
 *  职责:   内置布局管理器的创建、绑定与查询（真实实现）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **L6 自持对象表**：L0 的对象表是 Core 私有头（depscan 明文规定 Internal
 *      私有头只在本层内可见），L0 也没有公开的"创建对象"入口 ⇒ L6 维护自己的
 *      槽位表，句柄位布局仍遵 XgHandle_Make（partition|slot|gen）。分区号取 2
 *      （L0 = 0、L7 = 1），跨层误用必被分区检查拦下。
 *      **一个管理器至多绑定一个控件**（LayoutMgr.h 的不变量）；替换管理器不改变
 *      控件身份 ⇒ 换布局策略不需要重建控件树。
 *
 *      **本构建启用的管理器是 6 种**：STACK / BOX_H / BOX_V / FLEX / GRID /
 *      ANCHOR。ANCHOR 自批次 5 冻结了属性面（`XgAnchor_SetItem`/`AskItem`）
 *      ⇒ 这个枚举值**第一次可以真正实现**（08 篇 §13.3.1）。SPLITTER 仍无
 *      属性入口（缺"拖动 → 回写位置"的公共通路），按 LayoutMgr.h 的 @retval
 *      返回 XG_UNSUPPORTED（"该种类在当前构建中未启用"），而不是造一个"能创建
 *      但不能配置"的空壳。XgLayoutMgr_ListKinds() 如实列出启用的 6 种。
 *
 *      **BOX_H / BOX_V 是 Flex 的退化形态**：方向固定、无 grow/shrink ⇒ 复用同一
 *      套 Flex 语义（08 篇 §4.1：管理器是约束图的预设，不是第二套语义）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、layout/layoutmgr、
 *          layout/internal/layoutstore（仅允许向下或同层依赖）
 *  导出:   XgLayoutMgr_Create、XgLayoutMgr_SetLayout、XgLayoutMgr_AskLayout、
 *          XgLayoutMgr_AskKind、XgLayoutMgr_ListKinds、XgLayoutMgr_Release
 *  不变量: 活布局对象的 (slot, gen) 与槽位表一致；管理器的 owner 线程恒为其创建线程
 *  线程:   thread-affine（管理器绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *      2026-10-23  rev2  批次 5 B5-1：**解禁 XG_LAYOUT_KIND_ANCHOR**（属性面已
 *                       冻结）⇒ 启用种类由 5 种变 6 种；SPLITTER 仍 XG_UNSUPPORTED
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Layout/Internal/LayoutStore.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Layout/LayoutMgr.h"

namespace {

/// 本构建启用的内置布局管理器种类（SPLITTER 无属性入口，未启用）。
const XgLayoutKind kEnabledKinds[] = {
    XG_LAYOUT_KIND_STACK,
    XG_LAYOUT_KIND_BOX_H,
    XG_LAYOUT_KIND_BOX_V,
    XG_LAYOUT_KIND_FLEX,
    XG_LAYOUT_KIND_GRID,
    XG_LAYOUT_KIND_ANCHOR,
};

/// 启用种类的数量。
constexpr int32_t kEnabledKindCount =
    static_cast<int32_t>(sizeof(kEnabledKinds) / sizeof(kEnabledKinds[0]));

}  // namespace

using xgui::layout::kLayoutPartition;
using xgui::layout::LayoutObject;
using xgui::layout::LayoutRegistry;
using xgui::layout::lookupLayoutLocked;
using xgui::layout::lookupWidgetLocked;
using xgui::layout::WidgetNode;
using xgui::layout::withRegistry;

XgStatus XgLayoutMgr_Create(XgLayoutKind kind, XgLayout* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t kindValue = static_cast<int32_t>(kind);
    if (kindValue < static_cast<int32_t>(XG_LAYOUT_KIND_STACK)
        || kindValue > static_cast<int32_t>(XG_LAYOUT_KIND_SPLITTER)) {
        return XG_BAD_PARAM;  /* 枚举外的值：非法 */
    }
    if (kind == XG_LAYOUT_KIND_SPLITTER) {
        /* SPLITTER 延后到批次 6（08 篇 §13.3.1）：可拖动分隔条还缺"拖动 → 回写
         * 位置"的公共通路（拖动是 L5 的输入语义，L6 不得反向依赖 L5）⇒ 继续
         * 返回 XG_UNSUPPORTED，且 ListKinds() 继续不列它 ⇒ **能力位与实际能力
         * 一致**（少报与虚报同样是错的）。 */
        return XG_UNSUPPORTED;
    }
    return withRegistry([kind, out](LayoutRegistry& reg) -> XgStatus {
        /* 槽位分配：优先复用空闲槽位（世代号在释放时递增 ⇒ 旧句柄不会复活）。 */
        uint32_t slot = 0u;
        uint32_t gen = 1u;
        if (!reg.freeSlots.empty()) {
            slot = reg.freeSlots.back();
            reg.freeSlots.pop_back();
            gen = reg.slotGen[static_cast<size_t>(slot)];
        } else {
            slot = reg.nextSlot;
            reg.nextSlot += 1u;
            reg.slotGen.push_back(1u);
        }
        LayoutObject obj;
        obj.handle = XgHandle_Make(slot, static_cast<uint8_t>(gen), kLayoutPartition);
        obj.kind = kind;
        obj.owner = XgThread_Current();
        if (kind == XG_LAYOUT_KIND_BOX_H) {
            obj.direction = XG_FLEX_ROW;
        } else if (kind == XG_LAYOUT_KIND_BOX_V) {
            obj.direction = XG_FLEX_COLUMN;
        }
        reg.layouts.emplace(obj.handle, obj);
        *out = obj.handle;
        return XG_OK;
    });
}

XgStatus XgLayoutMgr_Release(XgLayout layout) {
    return withRegistry([layout](LayoutRegistry& reg) -> XgStatus {
        if (!xgui::layout::isLayoutHandle(layout)) {
            return XG_BAD_PARAM;  /* 不是本层的句柄 ⇒ 误用 */
        }
        auto it = reg.layouts.find(layout);
        if (it == reg.layouts.end()) {
            return XG_STALE_HANDLE;  /* 已释放（或从未创建）⇒ 句柄悬空 */
        }
        LayoutObject& obj = it->second;
        if (obj.owner != XgThread_Current()) {
            return XG_WRONG_THREAD;
        }
        /* 解绑：控件侧的绑定关系必须一并清掉，否则控件会指向一个已死的布局。 */
        if (!XgHandle_IsNull(obj.boundWidget)) {
            auto nodeIt = reg.widgets.find(obj.boundWidget);
            if (nodeIt != reg.widgets.end() && nodeIt->second.boundLayout == layout) {
                nodeIt->second.boundLayout = XG_HANDLE_NULL;
            }
        }
        const uint32_t slot = XgHandle_AskSlot(layout);
        const uint32_t gen = XgHandle_AskGen(layout);
        reg.layouts.erase(it);
        /* 槽位回收：世代号递增 ⇒ 旧句柄此后必然失配（ABA 防护）。
         * 世代号到顶（255）时**退役该槽位**，不让世代号回绕。 */
        if (slot < reg.slotGen.size() && reg.slotGen[static_cast<size_t>(slot)] == gen
            && gen < 255u) {
            reg.slotGen[static_cast<size_t>(slot)] = gen + 1u;
            reg.freeSlots.push_back(slot);
        }
        return XG_OK;
    });
}

XgStatus XgLayoutMgr_SetLayout(XgHandle widget, XgLayout layout) {
    if (XgHandle_IsNull(widget)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([widget, layout](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        WidgetNode* node = nullptr;
        st = lookupWidgetLocked(reg, widget, true, &node);
        if (st != XG_OK) {
            return st;
        }
        if (!XgHandle_IsNull(obj->boundWidget) && obj->boundWidget != widget) {
            return XG_IN_USE;  /* 已被别的控件占用 */
        }
        /* 替换旧绑定：旧管理器解绑，控件身份不变。 */
        if (!XgHandle_IsNull(node->boundLayout) && node->boundLayout != layout) {
            auto oldIt = reg.layouts.find(node->boundLayout);
            if (oldIt != reg.layouts.end() && oldIt->second.boundWidget == widget) {
                oldIt->second.boundWidget = XG_HANDLE_NULL;
            }
        }
        obj->boundWidget = widget;
        node->boundLayout = layout;
        node->dirty = true;
        node->measureVersion += 1u;
        obj->stats.invalidatedCount += 1;
        return XG_OK;
    });
}

XgStatus XgLayoutMgr_AskLayout(XgHandle widget, XgLayout* out) {
    if (out == nullptr || XgHandle_IsNull(widget)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([widget, out](LayoutRegistry& reg) -> XgStatus {
        WidgetNode* node = nullptr;
        const XgStatus st = lookupWidgetLocked(reg, widget, false, &node);
        if (st == XG_BAD_PARAM) {
            *out = XG_HANDLE_NULL;  /* 本层无该控件的状态 ⇒ 未绑定任何管理器 */
            return XG_OK;
        }
        if (st != XG_OK) {
            return st;
        }
        *out = node->boundLayout;
        return XG_OK;
    });
}

XgStatus XgLayoutMgr_AskKind(XgLayout layout, XgLayoutKind* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, out](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        const XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        *out = obj->kind;
        return XG_OK;
    });
}

XgStatus XgLayoutMgr_ListKinds(XgLayoutKind* buf, int32_t cap, int32_t* outCount) {
    if (outCount == nullptr) {
        return XG_BAD_PARAM;
    }
    *outCount = kEnabledKindCount;
    if (buf == nullptr) {
        return XG_OK;  /* 两段式：只取数量 */
    }
    if (cap < kEnabledKindCount) {
        return XG_OVERFLOW;  /* 已写入需求数；buf 内容不可依赖 */
    }
    for (int32_t i = 0; i < kEnabledKindCount; ++i) {
        buf[i] = kEnabledKinds[i];
    }
    return XG_OK;
}
