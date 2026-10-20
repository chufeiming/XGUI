/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Layout.cpp
 *  模块:   layout（L6 布局） / layout（两阶段协议、失效、求解与诊断转储）
 *  职责:   Measure / Arrange 两阶段协议、失效传播、约束求解、统计与转储
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **Measure 与 Arrange 拆成两阶段**（08 篇 §2）：Measure 回答"在给定可用
 *      空间下我想要多大"（可缓存），Arrange 回答"拿到最终矩形后把子树摆进去"
 *      （不缓存但无分配）。本文件是这两个阶段的公开入口，几何算法在 Engine.cpp。
 *
 *      **度量缓存的键是 (控件, 可用宽高, 模式, 度量版本号)**（08 篇 §6.1）：
 *      版本号由失效路径递增 ⇒ 内容一变，旧缓存条目自动失配（不需要显式清理）。
 *      缓存容量有界，超限淘汰最早的一条（先进先出）——否则"改了又改"的界面会
 *      让缓存无限增长。
 *
 *      **失效沿父链向上传播**（08 篇 §6.2）：祖先的尺寸可能依赖该控件。父链
 *      关系由约束图与子项登记推导，可能成环 ⇒ 传播带**深度计数**，超限返回
 *      XG_LAYOUT_DEPTH_LIMIT（不静默截断；成环本身由求解器报 XG_LAYOUT_CYCLE）。
 *
 *      **本层看不到控件对象表** ⇒ 控件句柄的悬空判定由持有控件表的那一层负责；
 *      本层只判定"句柄非空 / 本层分区匹配 / 线程亲和"。这是分层的代价。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、draw/rect、layout/layout、
 *          layout/internal/geometry、layout/internal/layoutstore、
 *          layout/internal/solver（仅允许向下或同层依赖）
 *  导出:   XgLayout_Measure、XgLayout_Arrange、XgLayout_Invalidate、XgLayout_Solve、
 *          XgLayout_AskStats、XgLayout_Dump、XgLayout_AskGeometry
 *  不变量: 度量缓存条目数有界；失效只影响该控件到根的路径，不影响兄弟子树；
 *          失败路径不写出半成品几何
 *  线程:   thread-affine（布局对象绑定创建线程，跨线程访问 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *============================================================================*/
#include "Layout/Internal/Geometry.h"
#include "Layout/Internal/LayoutStore.h"
#include "Layout/Internal/Solver.h"

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"

namespace {

/// 度量缓存的容量上限（超限淘汰最早的一条 ⇒ 缓存有界）。
constexpr size_t kMeasureCacheLimit = 64u;

/// 把格式化的一行追加到转储文本。
void appendLine(std::string& out, const char* text) {
    out.append(text);
}

}  // namespace

using xgui::layout::LayoutObject;
using xgui::layout::LayoutRegistry;
using xgui::layout::lookupLayoutLocked;
using xgui::layout::lookupWidgetLocked;
using xgui::layout::MeasureCacheEntry;
using xgui::layout::WidgetNode;
using xgui::layout::withRegistry;

XgStatus XgLayout_Measure(XgLayout layout, XgHandle widget, float availWidth,
                           float availHeight, XgMeasureMode mode,
                           XgMeasureResult* out) {
    if (out == nullptr || XgHandle_IsNull(widget)) {
        return XG_BAD_PARAM;
    }
    const int32_t modeValue = static_cast<int32_t>(mode);
    if (modeValue < static_cast<int32_t>(XG_MEASURE_PREFERRED)
        || modeValue > static_cast<int32_t>(XG_MEASURE_MINIMUM)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, widget, availWidth, availHeight, mode,
                         out](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        WidgetNode* node = nullptr;
        st = lookupWidgetLocked(reg, widget, false, &node);
        if (st != XG_OK) {
            return st;  /* 控件在本层无状态 ⇒ XG_BAD_PARAM */
        }
        const uint64_t version = node->measureVersion;
        for (const MeasureCacheEntry& entry : obj->measureCache) {
            if (entry.widget != widget || entry.version != version) {
                continue;
            }
            if (entry.availWidth != availWidth || entry.availHeight != availHeight
                || entry.mode != mode) {
                continue;
            }
            *out = entry.result;
            obj->stats.cacheHitCount += 1;
            return XG_OK;
        }
        XgMeasureResult result = {0.0f, 0.0f, -1.0f};
        st = xgui::layout::measureSubtree(reg, widget, availWidth, availHeight, mode,
                                          result);
        if (st != XG_OK) {
            return st;
        }
        obj->stats.measureCount += 1;
        MeasureCacheEntry entry;
        entry.widget = widget;
        entry.availWidth = availWidth;
        entry.availHeight = availHeight;
        entry.mode = mode;
        entry.version = version;
        entry.result = result;
        if (obj->measureCache.size() >= kMeasureCacheLimit) {
            obj->measureCache.erase(obj->measureCache.begin());
        }
        obj->measureCache.push_back(entry);
        *out = result;
        return XG_OK;
    });
}

XgStatus XgLayout_Arrange(XgLayout layout, XgHandle widget, const XgRectF* rect) {
    if (rect == nullptr || XgHandle_IsNull(widget)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, widget, rect](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        WidgetNode* node = nullptr;
        st = lookupWidgetLocked(reg, widget, false, &node);
        if (st != XG_OK) {
            return st;
        }
        XgRectF target = *rect;
        if (target.size.width < 0.0f) {
            target.size.width = 0.0f;
        }
        if (target.size.height < 0.0f) {
            target.size.height = 0.0f;
        }
        st = xgui::layout::arrangeSubtree(reg, widget, target);
        if (st != XG_OK) {
            return st;
        }
        node->bounds = target;
        node->dirty = false;
        obj->stats.arrangeCount += 1;
        return XG_OK;
    });
}

XgStatus XgLayout_Invalidate(XgLayout layout, XgHandle widget) {
    if (XgHandle_IsNull(widget)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, widget](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        const XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        /* 沿父链向上传播（显式循环 + 深度计数：父链可能成环）。 */
        XgHandle current = widget;
        int32_t depth = 0;
        while (!XgHandle_IsNull(current)) {
            if (depth >= XG_LAYOUT_DEPTH_MAX) {
                return XG_LAYOUT_DEPTH_LIMIT;
            }
            WidgetNode* node = nullptr;
            const XgStatus nodeStatus = lookupWidgetLocked(reg, current, false, &node);
            if (nodeStatus != XG_OK) {
                break;  /* 该控件在本层无状态 ⇒ 父链到此为止 */
            }
            node->dirty = true;
            node->measureVersion += 1u;
            obj->stats.invalidatedCount += 1;
            current = xgui::layout::findParent(reg, current);
            depth += 1;
        }
        return XG_OK;
    });
}

XgStatus XgLayout_Solve(XgLayout layout, XgHandle container, int32_t* outUnsatisfied) {
    if (XgHandle_IsNull(container)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, container, outUnsatisfied](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        WidgetNode* node = nullptr;
        st = lookupWidgetLocked(reg, container, false, &node);
        if (st != XG_OK) {
            return st;
        }
        std::vector<XgHandle> kids;
        std::vector<XgRectF> kidRects;
        xgui::layout::layoutChildren(reg, *node, node->bounds, kids, kidRects);
        xgui::layout::SolveResult solved;
        st = xgui::layout::solveAndPlace(*node, node->bounds, kids, kidRects, solved);
        if (st != XG_OK) {
            if (outUnsatisfied != nullptr) {
                *outUnsatisfied = 0;
            }
            return st;
        }
        for (size_t i = 0u; i < kids.size(); ++i) {
            /* 子项的节点状态按需创建（Stack 的子项只来自约束图，未必有节点）。 */
            WidgetNode* childNode = nullptr;
            if (lookupWidgetLocked(reg, kids[i], true, &childNode) == XG_OK) {
                childNode->bounds = kidRects[i];
                childNode->dirty = false;
                childNode->hasArranged = true;
            }
        }
        obj->stats.solveCount += 1;
        obj->stats.unsatisfiedCount += solved.unsatisfied;
        if (outUnsatisfied != nullptr) {
            *outUnsatisfied = solved.unsatisfied;
        }
        return XG_OK;
    });
}

XgStatus XgLayout_AskGeometry(XgLayout layout, XgHandle child, XgRectF* out) {
    if (out == nullptr || XgHandle_IsNull(child)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, child, out](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        const XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        /* 子项必须在该布局管辖的子项集合里（管理器登记 ∪ 约束图登记）。 */
        if (!xgui::layout::isChildOfLayout(reg, *obj, child)) {
            return XG_NOT_FOUND;
        }
        WidgetNode* node = nullptr;
        const XgStatus nodeSt = lookupWidgetLocked(reg, child, false, &node);
        if (nodeSt == XG_BAD_PARAM) {
            return XG_NOT_FOUND;  /* 本层无该子项的状态 ⇒ 尚未被布置 */
        }
        if (nodeSt != XG_OK) {
            return nodeSt;
        }
        if (!node->hasArranged) {
            return XG_NOT_FOUND;  /* 尚未被布置 ⇒ 没有几何可回读 */
        }
        /* 回读的就是几何引擎写入的那份矩形 ⇒ 与 Arrange **逐位相同**。 */
        *out = node->bounds;
        return XG_OK;
    });
}

XgStatus XgLayout_AskStats(XgLayout layout, XgLayoutStats* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, out](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        const XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        *out = obj->stats;
        return XG_OK;
    });
}

XgStatus XgLayout_Dump(XgLayout layout, XgHandle container, char* buf, int32_t cap,
                        int32_t* outBytes) {
    if (XgHandle_IsNull(container)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, container, buf, cap, outBytes](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        WidgetNode* node = nullptr;
        st = lookupWidgetLocked(reg, container, false, &node);
        if (st != XG_OK) {
            return st;
        }

        /* ── 生成转储文本（确定性：登记顺序即输出顺序） ─────────────────── */
        std::string text;
        char line[256];
        int written = 0;

        written = snprintf(line, sizeof(line),
                           "layout kind=%d handle=0x%llx\n",
                           static_cast<int>(obj->kind),
                           static_cast<unsigned long long>(obj->handle));
        if (written > 0) {
            appendLine(text, line);
        }
        written = snprintf(line, sizeof(line),
                           "stats measure=%lld arrange=%lld hit=%lld solve=%lld "
                           "inval=%lld unsat=%lld\n",
                           static_cast<long long>(obj->stats.measureCount),
                           static_cast<long long>(obj->stats.arrangeCount),
                           static_cast<long long>(obj->stats.cacheHitCount),
                           static_cast<long long>(obj->stats.solveCount),
                           static_cast<long long>(obj->stats.invalidatedCount),
                           static_cast<long long>(obj->stats.unsatisfiedCount));
        if (written > 0) {
            appendLine(text, line);
        }
        written = snprintf(line, sizeof(line),
                           "container handle=0x%llx bound=0x%llx dirty=%d "
                           "measured=%.2fx%.2f\n",
                           static_cast<unsigned long long>(node->handle),
                           static_cast<unsigned long long>(node->boundLayout),
                           node->dirty ? 1 : 0, static_cast<double>(node->measured.width),
                           static_cast<double>(node->measured.height));
        if (written > 0) {
            appendLine(text, line);
        }

        std::vector<XgHandle> kids;
        xgui::layout::collectChildren(reg, container, kids);
        for (XgHandle child : kids) {
            auto childIt = reg.widgets.find(child);
            const float x = (childIt != reg.widgets.end()) ? childIt->second.bounds.origin.x : 0.0f;
            const float y = (childIt != reg.widgets.end()) ? childIt->second.bounds.origin.y : 0.0f;
            const float w =
                (childIt != reg.widgets.end()) ? childIt->second.bounds.size.width : 0.0f;
            const float h =
                (childIt != reg.widgets.end()) ? childIt->second.bounds.size.height : 0.0f;
            written = snprintf(line, sizeof(line),
                               "  child handle=0x%llx bounds=%.2f,%.2f %.2fx%.2f\n",
                               static_cast<unsigned long long>(child),
                               static_cast<double>(x), static_cast<double>(y),
                               static_cast<double>(w), static_cast<double>(h));
            if (written > 0) {
                appendLine(text, line);
            }
        }
        for (const XgConstraint& c : node->constraints) {
            written = snprintf(line, sizeof(line),
                               "  constraint from=0x%llx axis=%d fromEdge=%d "
                               "to=0x%llx toEdge=%d kind=%d delta=%.2f ratio=%.2f "
                               "strength=%.2f flags=0x%x\n",
                               static_cast<unsigned long long>(c.from),
                               static_cast<int>(c.axis), static_cast<int>(c.fromEdge),
                               static_cast<unsigned long long>(c.to),
                               static_cast<int>(c.toEdge), static_cast<int>(c.kind),
                               static_cast<double>(c.delta), static_cast<double>(c.ratio),
                               static_cast<double>(c.strength), c.flags);
            if (written > 0) {
                appendLine(text, line);
            }
        }

        const int32_t needed = static_cast<int32_t>(text.size());
        if (outBytes != nullptr) {
            *outBytes = needed;
        }
        if (buf == nullptr) {
            return XG_OK;  /* 两段式：只取长度 */
        }
        if (cap < needed + 1) {
            return XG_OVERFLOW;  /* 已写入需求数；buffer 内容不可依赖 */
        }
        memcpy(buf, text.c_str(), static_cast<size_t>(needed) + 1u);
        return XG_OK;
    });
}
