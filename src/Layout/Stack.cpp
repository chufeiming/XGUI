/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Stack.cpp
 *  模块:   layout（L6 布局） / stack（叠放布局管理器）
 *  职责:   Stack 管理器的子项对齐、当前页索引与子项数量的读写（真实实现）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **"当前页"是语义而非几何**：叠放的子节点几何完全相同，区别只在哪一个
 *      可见 / 可获焦。Stack 因此只维护一个**当前索引**，不参与几何求解——
 *      可见性由控件层（09 篇）决定（Stack.h 的说明）。
 *
 *      **对齐编码由本层定义**：Stack.h 的 align 是裸 int32（公共头没有给出
 *      枚举），且其 @note 写明"主轴 / 交叉轴组合语义见实现"⇒ 本层采用
 *      "低 4 位 = 水平、高 4 位 = 垂直，每组 0=起始 1=居中 2=终止 3=拉伸"的
 *      组合编码，默认 0x33（拉伸 × 拉伸）＝ 四边钉到容器（完全叠放）。
 *
 *      **Stack 没有"登记子项"的入口**：冻结的公共头里 Stack 只有对齐 / 当前页
 *      / 数量四个函数 ⇒ 子项只能来自**绑定容器的约束图**（`to == 父容器` 的
 *      约束，其 `from` 即子项）。这与 Flex / Grid 由 SetItem / Attach 登记
 *      子项不同，是公共头的形状决定的，不是遗漏。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/stack、layout/layoutmgr、
 *          layout/internal/layoutstore（仅允许向下或同层依赖）
 *  导出:   XgStack_SetAlignment、XgStack_SetCurrent、XgStack_AskCurrent、
 *          XgStack_AskCount
 *  不变量: 当前索引 ∈ [-1, 子项数-1]；-1 表示无当前页；对齐每组取值 ∈ [0,3]
 *  线程:   thread-affine（Stack 管理器绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *============================================================================*/
#include "Layout/Internal/LayoutStore.h"

#include <vector>

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Stack.h"

namespace {

/// 在**一次持锁**内取出 Stack 管理器并执行操作（非 Stack 种类 ⇒ XG_BAD_PARAM）。
template <typename Fn>
XgStatus withStackLayout(XgLayout layout, Fn fn) {
    return xgui::layout::withRegistry([layout, fn](xgui::layout::LayoutRegistry& reg)
                                          -> XgStatus {
        xgui::layout::LayoutObject* obj = nullptr;
        const XgStatus st = xgui::layout::lookupLayoutLocked(reg, layout, &obj);
        if (st != XG_OK) {
            return st;
        }
        if (obj->kind != XG_LAYOUT_KIND_STACK) {
            return XG_BAD_PARAM;  /* 该管理器不是 Stack 语义 */
        }
        return fn(reg, *obj);
    });
}

/// 管理器属性变化 ⇒ 绑定容器标脏并累计失效计数。
void markStackDirty(xgui::layout::LayoutRegistry& reg,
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

using xgui::layout::collectManagerChildren;
using xgui::layout::kStackAlignStretch;
using xgui::layout::kStackAlignVShift;
using xgui::layout::LayoutRegistry;

XgStatus XgStack_SetAlignment(XgLayout layout, int32_t align) {
    if (align < 0) {
        return XG_BAD_PARAM;
    }
    const int32_t hAlign = align & 0x0F;
    const int32_t vAlign = (align >> kStackAlignVShift) & 0x0F;
    if (hAlign > kStackAlignStretch || vAlign > kStackAlignStretch) {
        return XG_BAD_PARAM;  /* 对齐编码越界 */
    }
    return withStackLayout(layout, [align](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        obj.stackAlign = align;
        markStackDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgStack_SetCurrent(XgLayout layout, int32_t index) {
    if (index < -1) {
        return XG_BAD_PARAM;
    }
    return withStackLayout(layout, [index](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        if (index >= 0) {
            std::vector<XgHandle> kids;
            collectManagerChildren(reg, obj, kids);
            if (index >= static_cast<int32_t>(kids.size())) {
                return XG_NOT_FOUND;  /* 索引越界 */
            }
        }
        obj.stackCurrent = index;
        markStackDirty(reg, obj);
        return XG_OK;
    });
}

XgStatus XgStack_AskCurrent(XgLayout layout, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    return withStackLayout(layout, [out](LayoutRegistry&, xgui::layout::LayoutObject& obj) -> XgStatus {
        *out = obj.stackCurrent;
        return XG_OK;
    });
}

XgStatus XgStack_AskCount(XgLayout layout, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    return withStackLayout(layout, [out](LayoutRegistry& reg, xgui::layout::LayoutObject& obj) -> XgStatus {
        std::vector<XgHandle> kids;
        collectManagerChildren(reg, obj, kids);
        *out = static_cast<int32_t>(kids.size());
        return XG_OK;
    });
}
