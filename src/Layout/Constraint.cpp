/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Constraint.cpp
 *  模块:   layout（L6 布局） / constraint（约束图的增删查清）
 *  职责:   容器约束图的追加、移除、列举与清除（真实实现）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **约束图按"容器"存放**：约束是**声明式的边**，边的宿主是容器 ⇒ 约束表
 *      挂在容器的节点上（与滚动状态按句柄索引同一模式）。本层在控件层之下，
 *      看不到控件对象表，故约束表由本层自持。
 *      **追加约束不立即求解**：求解由 XgLayout_Solve() 统一触发（Constraint.h
 *      的 @note）——批量修改时逐条求解会把 O(n) 的求解放大成 O(n²)。
 *
 *      **"失败也必须干净"**：任何失败路径都不留下半条约束；出参在失败时写入
 *      确定值（数量为 0），避免调用方在错误处理里打印未初始化内存。
 *
 *      **同一条约束的判重不参与 flags**：flags 是行为位（是否参与求解 / 是否可
 *      放弃），不是约束的身份（见 ConstraintStore.h 的说明）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/constraint、
 *          layout/internal/constraintstore、layout/internal/layoutstore
 *          （仅允许向下或同层依赖）
 *  导出:   XgConstraint_Add、XgConstraint_Remove、XgConstraint_Ask、
 *          XgConstraint_Clear
 *  不变量: 容器约束表内无重复项（按不含 flags 的值比较）；约束的 strength ∈ [0,1]
 *  线程:   thread-affine（约束表绑定首次使用它的线程；跨线程访问 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  E0 族失败契约清扫（w_e0_2a）：`XgConstraint_Ask` 的
 *                       `XG_BAD_PARAM` 失败路径**不写** `*outCount`（容量档
 *                       `XG_OVERFLOW` 的"已写入需求数"保留）；规则出处：01 篇 §6
 *                       与 AGENTS §3.2
 *============================================================================*/
#include "Layout/Internal/ConstraintStore.h"
#include "Layout/Internal/LayoutStore.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Constraint.h"

using xgui::layout::constraintFieldsValid;
using xgui::layout::findConstraint;
using xgui::layout::LayoutRegistry;
using xgui::layout::lookupWidgetLocked;
using xgui::layout::WidgetNode;
using xgui::layout::withRegistry;

XgStatus XgConstraint_Add(XgHandle container, const XgConstraint* c) {
    if (c == nullptr || XgHandle_IsNull(container)) {
        return XG_BAD_PARAM;
    }
    if (!constraintFieldsValid(*c)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([container, c](LayoutRegistry& reg) -> XgStatus {
        WidgetNode* node = nullptr;
        const XgStatus st = lookupWidgetLocked(reg, container, true, &node);
        if (st != XG_OK) {
            return st;
        }
        if (findConstraint(node->constraints, *c) >= 0) {
            return XG_ALREADY_EXISTS;
        }
        node->constraints.push_back(*c);
        node->dirty = true;
        node->measureVersion += 1u;
        return XG_OK;
    });
}

XgStatus XgConstraint_Remove(XgHandle container, const XgConstraint* c) {
    if (c == nullptr || XgHandle_IsNull(container)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([container, c](LayoutRegistry& reg) -> XgStatus {
        WidgetNode* node = nullptr;
        const XgStatus st = lookupWidgetLocked(reg, container, false, &node);
        if (st == XG_BAD_PARAM) {
            return XG_BAD_PARAM;  /* 该容器在本层没有约束图 */
        }
        if (st != XG_OK) {
            return st;
        }
        const int32_t index = findConstraint(node->constraints, *c);
        if (index < 0) {
            return XG_NOT_FOUND;
        }
        node->constraints.erase(node->constraints.begin() + index);
        node->dirty = true;
        node->measureVersion += 1u;
        return XG_OK;
    });
}

XgStatus XgConstraint_Ask(XgHandle container, XgConstraint* buf, int32_t cap,
                           int32_t* outCount) {
    if (outCount == nullptr || XgHandle_IsNull(container)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([container, buf, cap, outCount](LayoutRegistry& reg) -> XgStatus {
        WidgetNode* node = nullptr;
        const XgStatus st = lookupWidgetLocked(reg, container, false, &node);
        if (st == XG_BAD_PARAM) {
            /* ⚠ **失败路径不写出参**（E0 档）：`XG_BAD_PARAM` 不是容量档（E1）
             *   ⇒ `*outCount` 保持调用方原值（`XG_OVERFLOW` 那条"已写入需求数"
             *   的 E1 档在下方成功路径与容量检查处，保留不动）。 */
            return XG_BAD_PARAM;
        }
        if (st != XG_OK) {
            return st;
        }
        const int32_t total = static_cast<int32_t>(node->constraints.size());
        *outCount = total;  /* 成功路径与容量档（E1）都写需求数 */
        if (buf == nullptr) {
            return XG_OK;  /* 两段式：只取数量 */
        }
        if (cap < total) {
            return XG_OVERFLOW;  /* 已写入需求数；buf 内容不可依赖 */
        }
        for (int32_t i = 0; i < total; ++i) {
            buf[i] = node->constraints[static_cast<size_t>(i)];
        }
        return XG_OK;
    });
}

XgStatus XgConstraint_Clear(XgHandle container) {
    if (XgHandle_IsNull(container)) {
        return XG_BAD_PARAM;
    }
    return withRegistry([container](LayoutRegistry& reg) -> XgStatus {
        WidgetNode* node = nullptr;
        const XgStatus st = lookupWidgetLocked(reg, container, false, &node);
        if (st == XG_BAD_PARAM) {
            return XG_OK;  /* 幂等：本来就没有约束（销毁路径会无条件调用） */
        }
        if (st != XG_OK) {
            return st;
        }
        node->constraints.clear();
        node->dirty = true;
        node->measureVersion += 1u;
        return XG_OK;
    });
}
