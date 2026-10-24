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
 *      **度量缓存的键是 (控件, 可用宽高, 模式, 度量版本号)**（08 篇 §6.1）：
 *      版本号由失效路径递增 ⇒ 内容一变，旧缓存条目自动失配（不需要显式清理）。
 *      缓存容量有界，超限淘汰最早的一条（先进先出）——否则"改了又改"的界面会
 *      让缓存无限增长。
 *
 *      **失效沿父链向上传播**（08 篇 §6.2）：祖先的尺寸可能依赖该控件。父链
 *      关系由约束图与子项登记推导，可能成环 ⇒ 传播带**深度计数**，超限返回
 *      XG_LAYOUT_DEPTH_LIMIT（不静默截断；成环本身由求解器报 XG_LAYOUT_CYCLE）。
 *      **本层看不到控件对象表** ⇒ 控件句柄的悬空判定由持有控件表的那一层负责；
 *      本层只判定"句柄非空 / 本层分区匹配 / 线程亲和"。这是分层的代价。
 *
 *      **逻辑方向只改变"逻辑边"的解释**（批次 5 B5-2）：设置方向 ⇒ 绑定容器的
 *      整棵子树**全量失效 + 重排**（08 篇 §8）；约束本身不用重写——约束图里写的
 *      是逻辑边（START/END），翻转发生在求解期的物理解释上（见 Engine.cpp）。
 *      **绝对定位优先于锚定与流式排列**（批次 5 B5-3）：绝对定位的子项不参与
 *      流式排列（不占位），但**仍是该布局的子项**（可被 AskGeometry 读回）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、draw/rect、layout/layout、
 *          layout/internal/geometry、layout/internal/layoutstore、
 *          layout/internal/solver（仅允许向下或同层依赖）
 *  导出:   XgLayout_Measure、XgLayout_Arrange、XgLayout_Invalidate、XgLayout_Solve、
 *          XgLayout_AskStats、XgLayout_AskTrace、XgLayout_Dump、XgLayout_AskGeometry、
 *          XgLayout_SetDirection、XgLayout_AskDirection、XgLayout_SetAbsolute、
 *          XgLayout_AskAbsolute、XgLayout_ClearAbsolute
 *  不变量: 度量缓存条目数有界；失效只影响该控件到根的路径，不影响兄弟子树；
 *          失败路径不写出半成品几何
 *  线程:   thread-affine（布局对象绑定创建线程，跨线程访问 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *      2026-10-22  rev2  追加 XgLayout_AskTrace：读回**最近一次求解**的传播轨迹
 *                       （变量数 / 传播步数 / 被放弃的软约束数）；每次 Solve 清零重计
 *      2026-10-23  rev3  批次 5 B5-2/B5-3 的真实实现：逻辑方向（Set/AskDirection，
 *                       切换方向 ⇒ 绑定子树全量失效 + 重排）与绝对定位
 *                       （Set/Ask/ClearAbsolute）
 *      2026-10-23  rev4  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev5  E0 族失败契约清扫（w_e0_2a）：`XgLayout_Solve` 的失败
 *                       路径（`XG_LAYOUT_CYCLE` / `XG_LAYOUT_INFEASIBLE`）**不写**
 *                       `*outUnsatisfied`（诊断载荷另有 `XgLayout_AskTrace` 的
 *                       明确口径）；规则出处：01 篇 §6 与 AGENTS §3.2
 *============================================================================*/
#include "Layout/Internal/Geometry.h"
#include "Layout/Internal/LayoutStore.h"
#include "Layout/Internal/Solver.h"

#include <stdio.h>
#include <string.h>

#include <string>
#include <unordered_map>
#include <utility>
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

/// 约束是否参与求解（与求解器同一口径：只有带 SOLVE 标志的约束进图）。
bool constraintInGraph(const XgConstraint& c) {
    return (c.flags & XG_CONSTRAINT_FLAG_SOLVE) != 0u;
}

/// 在约束图里找一条环（**显式栈，禁递归**；确定性：按登记顺序遍历）。
///
/// **为什么要有它**：`Layout.h` 的契约写明"约束图存在环（**诊断中给出环上的控件
/// 路径**）"——只回一个 `XG_LAYOUT_CYCLE` 状态码而不指出**哪几个控件**成环，
/// 宿主无法定位（约束图可能有上千条边）。转储是本层唯一的诊断文本出口 ⇒ 环的
/// 路径必须在这里可见。
///
/// **方向约定**：约束 `from ← to` 意为"from 的位置依赖 to" ⇒ 依赖边取 `from → to`。
///
/// @param[in]  cons 约束表（登记顺序）。
/// @param[out] path 环路径（首尾同一点；控件句柄序列）。
/// @return true = 找到环；false = 无环。
bool findCyclePath(const std::vector<XgConstraint>& cons, std::vector<XgHandle>* path) {
    /* ① 节点表：按**登记顺序**出现 ⇒ 遍历顺序确定（转储必须逐字节可复现） */
    std::vector<XgHandle> nodes;
    std::unordered_map<XgHandle, int32_t> index;
    auto nodeIndexOf = [&nodes, &index](XgHandle h) -> int32_t {
        const auto it = index.find(h);
        if (it != index.end()) {
            return it->second;
        }
        const int32_t idx = static_cast<int32_t>(nodes.size());
        nodes.push_back(h);
        index.emplace(h, idx);
        return idx;
    };
    std::vector<std::pair<int32_t, int32_t>> links;
    for (const XgConstraint& c : cons) {
        if (!constraintInGraph(c)) {
            continue;
        }
        const int32_t fromIdx = nodeIndexOf(c.from);
        int32_t toIdx = -1;
        if (!XgHandle_IsNull(c.to)) {
            toIdx = nodeIndexOf(c.to);
        }
        links.emplace_back(fromIdx, toIdx);
    }
    if (nodes.empty()) {
        return false;
    }
    /* ② 邻接表：from 依赖 to */
    std::vector<std::vector<int32_t>> adj(nodes.size());
    for (const auto& link : links) {
        if (link.second >= 0) {
            adj[static_cast<size_t>(link.first)].push_back(link.second);
        }
    }
    /* ③ 迭代 DFS（三色法）：回边（指向灰点）即环 */
    std::vector<uint8_t> color(nodes.size(), 0u);  /* 0=白 1=灰 2=黑 */
    std::vector<size_t> nextEdge(nodes.size(), 0u);
    std::vector<int32_t> stack;
    for (size_t start = 0u; start < nodes.size(); ++start) {
        if (color[start] != 0u) {
            continue;
        }
        color[start] = 1u;
        stack.push_back(static_cast<int32_t>(start));
        nextEdge[start] = 0u;
        while (!stack.empty()) {
            const int32_t cur = stack.back();
            const size_t curIdx = static_cast<size_t>(cur);
            if (nextEdge[curIdx] >= adj[curIdx].size()) {
                color[curIdx] = 2u;
                stack.pop_back();
                continue;
            }
            const int32_t nxt = adj[curIdx][nextEdge[curIdx]];
            ++nextEdge[curIdx];
            if (color[static_cast<size_t>(nxt)] == 1u) {
                /* 回边：环 = 栈上 nxt → … → cur，再回到 nxt */
                size_t begin = 0u;
                for (size_t i = 0u; i < stack.size(); ++i) {
                    if (stack[i] == nxt) {
                        begin = i;
                        break;
                    }
                }
                path->clear();
                for (size_t i = begin; i < stack.size(); ++i) {
                    path->push_back(nodes[static_cast<size_t>(stack[i])]);
                }
                path->push_back(nodes[static_cast<size_t>(nxt)]);
                return true;
            }
            if (color[static_cast<size_t>(nxt)] == 0u) {
                color[static_cast<size_t>(nxt)] = 1u;
                nextEdge[static_cast<size_t>(nxt)] = 0u;
                stack.push_back(nxt);
            }
        }
    }
    return false;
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
        /* 传播轨迹是**单次**快照：每次求解开始即清零重计（契约见 Layout.h 的
         * XgLayout_AskTrace）——它是"这一次求解"的量，**不是**跨求解的累计量。 */
        obj->trace = XgLayoutTrace{};
        WidgetNode* node = nullptr;
        st = lookupWidgetLocked(reg, container, false, &node);
        if (st != XG_OK) {
            return st;
        }
        std::vector<XgHandle> kids;
        std::vector<XgRectF> kidRects;
        xgui::layout::layoutChildren(reg, *node, node->bounds, kids, kidRects);
        xgui::layout::SolveResult solved;
        st = xgui::layout::solveAndPlace(*node, node->bounds, kids, kidRects, solved,
                                         xgui::layout::boundLayoutOf(reg, *node));
        /* 轨迹快照：求解器跑过就有计数。⚠ 失败路径（成环 / 互斥）上这是**已处理到
         * 的程度**（变量数已计入图、传播步数为中断前的步数），不是"成功求解"的量。 */
        obj->trace.variableCount = solved.variableCount;
        obj->trace.propagationSteps = solved.propagationSteps;
        obj->trace.droppedSoftCount = solved.unsatisfied;
        if (st != XG_OK) {
            /* ⚠ **失败路径不写出参**（E0 档）：`XG_LAYOUT_CYCLE` /
             *   `XG_LAYOUT_INFEASIBLE` 不是本出参的容量档（E1）也不是诊断载荷
             *   档（E2）——诊断载荷是 `XgLayout_AskTrace`（另有明确口径）⇒
             *   `*outUnsatisfied` 保持调用方原值。 */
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
            *outUnsatisfied = solved.unsatisfied;  /* 成功路径：写真实未满足数 */
        }
        return XG_OK;
    });
}

/* ── 逻辑方向（B5-2）与绝对定位（B5-3） ───────────────────────────────────── */

XgStatus XgLayout_SetDirection(XgLayout layout, XgLayoutDirection dir) {
    const int32_t value = static_cast<int32_t>(dir);
    if (value < static_cast<int32_t>(XG_LAYOUT_DIRECTION_LTR)
        || value > static_cast<int32_t>(XG_LAYOUT_DIRECTION_RTL)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, dir](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        const XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        obj->layoutDirection = dir;
        /* 切换方向 ⇒ 布局**全量失效 + 重排**（08 篇 §8 实现要点第 4 条）。
         * 失效的是"绑定容器的整棵子树" ⇒ 下一帧的 Arrange 会重排全部子项。 */
        xgui::layout::invalidateBoundSubtree(reg, *obj);
        return XG_OK;
    });
}

XgStatus XgLayout_AskDirection(XgLayout layout, XgLayoutDirection* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, out](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        const XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;  /* 失败不写出参 */
        }
        /* 从未设置过时为 LTR（契约明说）。 */
        *out = obj->layoutDirection;
        return XG_OK;
    });
}

XgStatus XgLayout_SetAbsolute(XgLayout layout, XgHandle child, const XgRectF* rect) {
    if (rect == nullptr || XgHandle_IsNull(child)) {
        return XG_BAD_PARAM;
    }
    if (rect->size.width < 0.0f || rect->size.height < 0.0f) {
        return XG_BAD_PARAM;  /* 宽高为负 ⇒ 非法矩形 */
    }
    return withRegistry([layout, child, rect](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        const XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        obj->absoluteItems[child] = *rect;
        /* 绝对定位的子项**仍是该布局的子项**（可被 AskGeometry 读回 / 可被遍历）
         * ⇒ 登记进子项表（已登记则不重复登记）。 */
        bool found = false;
        for (const xgui::layout::ChildEntry& entry : obj->children) {
            if (entry.child == child) {
                found = true;
                break;
            }
        }
        if (!found) {
            xgui::layout::ChildEntry entry;
            entry.child = child;
            obj->children.push_back(entry);
        }
        WidgetNode* node = nullptr;
        const XgStatus nodeSt = lookupWidgetLocked(reg, child, true, &node);
        if (nodeSt != XG_OK) {
            return nodeSt;
        }
        obj->stats.invalidatedCount += 1;
        if (!XgHandle_IsNull(obj->boundWidget)) {
            auto it = reg.widgets.find(obj->boundWidget);
            if (it != reg.widgets.end()) {
                it->second.dirty = true;
                it->second.measureVersion += 1u;
            }
        }
        return XG_OK;
    });
}

XgStatus XgLayout_AskAbsolute(XgLayout layout, XgHandle child, XgRectF* out) {
    if (out == nullptr || XgHandle_IsNull(child)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, child, out](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        const XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        auto it = obj->absoluteItems.find(child);
        if (it == obj->absoluteItems.end()) {
            return XG_NOT_FOUND;  /* 不是绝对定位（未设置或已清除）；失败不写出参 */
        }
        *out = it->second;
        return XG_OK;
    });
}

XgStatus XgLayout_ClearAbsolute(XgLayout layout, XgHandle child) {
    if (XgHandle_IsNull(child)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, child](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        const XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        auto it = obj->absoluteItems.find(child);
        if (it == obj->absoluteItems.end()) {
            return XG_NOT_FOUND;  /* 本来就不是绝对定位 */
        }
        obj->absoluteItems.erase(it);
        obj->stats.invalidatedCount += 1;
        if (!XgHandle_IsNull(obj->boundWidget)) {
            auto boundIt = reg.widgets.find(obj->boundWidget);
            if (boundIt != reg.widgets.end()) {
                boundIt->second.dirty = true;
                boundIt->second.measureVersion += 1u;
            }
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

XgStatus XgLayout_AskTrace(XgLayout layout, XgLayoutTrace* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    return withRegistry([layout, out](LayoutRegistry& reg) -> XgStatus {
        LayoutObject* obj = nullptr;
        const XgStatus st = lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        /* 纯读回：最近一次求解的**单次**快照（从未求解过时全 0）。 */
        *out = obj->trace;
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

        /* ── 环的诊断（Layout.h 契约："诊断中给出环上的控件路径"） ─────────────
         * ⚠ **只在真的有环时输出**：无环时转储文本与此前逐字节一致（快照基线不变）。 */
        std::vector<XgHandle> cycle;
        if (findCyclePath(node->constraints, &cycle) && !cycle.empty()) {
            std::string cycleText = "  cycle nodes=" +
                                    std::to_string(static_cast<size_t>(cycle.size() - 1u)) + " path=";
            for (size_t i = 0u; i < cycle.size(); ++i) {
                char handleText[32];
                const int hw = snprintf(handleText, sizeof(handleText), "0x%llx",
                                        static_cast<unsigned long long>(cycle[i]));
                if (hw <= 0) {
                    continue;
                }
                cycleText.append(handleText);
                if (i + 1u < cycle.size()) {
                    cycleText.append(" -> ");
                }
            }
            cycleText.append("\n");
            appendLine(text, cycleText.c_str());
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
