/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Grid.cpp
 *  模块:   layout（L6 布局） / grid（网格管理器与行列轨道）
 *  职责:   Grid 管理器的行列数、轨道尺寸、单元格占位与间隙的读写（真实实现）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **Grid = 行轨道 + 列轨道 + 单元格占位**（08 篇 §4.3）：行高计算本身是
 *      一个"一维 Flex 分配"问题（min / preferred / grow 三值决定轨道尺寸），
 *      因此**复用同一套约束求解器**，而不是另写一套网格布局算法。本文件只
 *      存取这些参数，摆放由 Engine.cpp 统一完成。
 *      **轨道尺寸是三值模型**（与 Flex 同构）：min = 不可再压缩的下界，
 *      preferred = 首选尺寸，grow = 剩余空间的分配权重。负值按 0 处理
 *      （Grid.h 的 @note），因为"负的最小尺寸"没有几何意义。
 *
 *      **减少列数时丢弃越界占位而不是报错**（Grid.h 的 @note）：缩小网格是
 *      常见的交互（响应式折叠），把"用户缩小了网格"报成错误是错的。
 *
 *      **单元格内部的对齐由锚定约束表达**，Grid 不解释对齐语义（Grid.h 的
 *      @note）——因此本文件只存占位，不存对齐。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/grid、layout/layoutmgr、
 *          layout/internal/layoutstore（仅允许向下或同层依赖）
 *  导出:   XgGrid_SetColumnCount、XgGrid_SetRowCount、XgGrid_SetColumnTrack、
 *          XgGrid_SetRowTrack、XgGrid_Attach、XgGrid_Detach、XgGrid_SetGap
 *  不变量: 行列索引 >= 0 且 < 轨道数；rowSpan / colSpan >= 1；
 *          同一子节点至多一个占位
 *  线程:   thread-affine（Grid 管理器绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Layout/Internal/LayoutStore.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Grid.h"

namespace {

/// 在**一次持锁**内取出 Grid 管理器并执行操作（非 Grid 种类 ⇒ XG_BAD_PARAM）。
template <typename Fn>
XgStatus withGridLayout(XgLayout layout, Fn fn) {
    return xgui::layout::withRegistry([layout, fn](xgui::layout::LayoutRegistry& reg)
                                          -> XgStatus {
        xgui::layout::LayoutObject* obj = nullptr;
        const XgStatus st = xgui::layout::lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        if (obj->kind != XG_LAYOUT_KIND_GRID) {
            return XG_BAD_PARAM;  /* 该管理器不是 Grid 语义 */
        }
        return fn(reg, *obj);
    });
}

/// 管理器属性变化 ⇒ 绑定容器标脏并累计失效计数。
void markGridDirty(xgui::layout::LayoutRegistry& reg,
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

XgStatus XgGrid_SetColumnCount(XgLayout layout, int32_t count) {
    if (count < 0) {
        return XG_BAD_PARAM;
    }
    return withGridLayout(layout, [count](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        obj.columnCount = count;
        obj.columnTracks.resize(static_cast<size_t>(count));
        /* 缩小网格 ⇒ 丢弃越界的占位（不报错，见 Grid.h 的 @note）。 */
        std::vector<ChildEntry> kept;
        kept.reserve(obj.children.size());
        for (const ChildEntry& entry : obj.children) {
            if (entry.span.col < count) {
                kept.push_back(entry);
            }
        }
        obj.children = kept;
        markGridDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgGrid_SetRowCount(XgLayout layout, int32_t count) {
    if (count < 0) {
        return XG_BAD_PARAM;
    }
    return withGridLayout(layout, [count](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        obj.rowCount = count;
        obj.rowTracks.resize(static_cast<size_t>(count));
        std::vector<ChildEntry> kept;
        kept.reserve(obj.children.size());
        for (const ChildEntry& entry : obj.children) {
            if (entry.span.row < count) {
                kept.push_back(entry);
            }
        }
        obj.children = kept;
        markGridDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgGrid_SetColumnTrack(XgLayout layout, int32_t col, const XgGridTrack* track) {
    if (track == nullptr) {
        return XG_BAD_PARAM;
    }
    return withGridLayout(layout, [col, track](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        if (col < 0 || col >= obj.columnCount) {
            return XG_BAD_PARAM;  /* 列越界 */
        }
        XgGridTrack t = *track;
        if (t.min < 0.0f) {
            t.min = 0.0f;
        }
        if (t.preferred < 0.0f) {
            t.preferred = 0.0f;
        }
        if (t.grow < 0.0f) {
            t.grow = 0.0f;
        }
        obj.columnTracks[static_cast<size_t>(col)] = t;
        markGridDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgGrid_SetRowTrack(XgLayout layout, int32_t row, const XgGridTrack* track) {
    if (track == nullptr) {
        return XG_BAD_PARAM;
    }
    return withGridLayout(layout, [row, track](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        if (row < 0 || row >= obj.rowCount) {
            return XG_BAD_PARAM;  /* 行越界 */
        }
        XgGridTrack t = *track;
        if (t.min < 0.0f) {
            t.min = 0.0f;
        }
        if (t.preferred < 0.0f) {
            t.preferred = 0.0f;
        }
        if (t.grow < 0.0f) {
            t.grow = 0.0f;
        }
        obj.rowTracks[static_cast<size_t>(row)] = t;
        markGridDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgGrid_Attach(XgLayout layout, XgHandle child, const XgGridSpan* span) {
    if (span == nullptr || XgHandle_IsNull(child)) {
        return XG_BAD_PARAM;
    }
    if (span->row < 0 || span->col < 0 || span->rowSpan < 1 || span->colSpan < 1) {
        return XG_BAD_PARAM;
    }
    return withGridLayout(layout, [child, span](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        for (const ChildEntry& entry : obj.children) {
            if (entry.child == child) {
                return XG_ALREADY_EXISTS;  /* 该子节点已有占位 */
            }
        }
        ChildEntry entry;
        entry.child = child;
        entry.span = *span;
        obj.children.push_back(entry);
        /* 登记即入子项表 ⇒ 该子项属于绑定容器（本层需要它的节点状态）。 */
        WidgetNode* node = nullptr;
        const XgStatus st = xgui::layout::lookupWidgetLocked(reg, child, true, &node);
        if (st != XG_OK) {
            return st;
        }
        markGridDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgGrid_Detach(XgLayout layout, XgHandle child) {
    if (XgHandle_IsNull(child)) {
        return XG_BAD_PARAM;
    }
    return withGridLayout(layout, [child](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        std::vector<ChildEntry> kept;
        kept.reserve(obj.children.size());
        bool found = false;
        for (const ChildEntry& entry : obj.children) {
            if (entry.child == child && !found) {
                found = true;
                continue;
            }
            kept.push_back(entry);
        }
        if (!found) {
            return XG_NOT_FOUND;
        }
        obj.children = kept;
        markGridDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgGrid_SetGap(XgLayout layout, float gapX, float gapY) {
    return withGridLayout(layout, [gapX, gapY](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        obj.gapX = (gapX > 0.0f) ? gapX : 0.0f;  /* 负值按 0 处理 */
        obj.gapY = (gapY > 0.0f) ? gapY : 0.0f;
        markGridDirty(reg, obj);
        return XG_OK;
    });
}
