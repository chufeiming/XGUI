/*==============================================================================
 *  XGUI — 示例支撑层：应用外壳（AppShell）
 *------------------------------------------------------------------------------
 *  文件:   AppShell.h
 *  模块:   examples（示例应用） / support（最小自研支撑层） / appshell
 *  职责:   示例共享的应用外壳件：把外壳子项登记进布局管理器
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **头文件化（无 .cpp）**：本件是**纯内联的薄封装**，不引入任何新目标 ⇒
 *      `examples/CMakeLists.txt` **不需要改**（支撑层库 xgui_support 的源文件
 *      清单保持不变）——这是本件头文件化的唯一理由。
 *
 *      **它解决的是"示例的界面没有几何"这件事实**：L6 的布局管理器**只知道自己
 *      登记过的子项**（`XgFlex_SetItem` / `XgGrid_Attach` / 约束图登记），子控件
 *      仅仅"挂在父控件下"**并不会**进入布局 ⇒ 父子都拿不到矩形
 *      （实测：未登记时 `XgLayout_AskGeometry` 全部返回 `XG_NOT_FOUND`，
 *      控件层 bounds 全为 0×0 ⇒ **所有控件的默认绘制器都走"未完成布局"分支
 *      ⇒ 界面一个像素都画不出来**）。
 *
 *      **首选尺寸（basis）由应用给出**：控件层目前**没有内在度量**（无钩子的控件
 *      度量恒为 0×0，`XgWidgetCore_Measure` 的默认分支如此）⇒ 菜单栏/工具栏/
 *      状态栏这类"外壳件"的首选高度只能由**应用**声明。
 *      ⇒ 引擎补齐控件度量之后，这里的 `basis` 应改回 0（= 用控件自己的
 *      preferred 尺寸）——**这是已登记的跟进项，不是终态**。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI 公共面（layout/flex、layout/layoutmgr、widget/widget）
 *  导出:   xgsupport::ShellSlot、xgsupport::RegisterShellSlots
 *  不变量: 登记成功后，子项在布局层有绝对矩形；本件**不碰**控件层几何
 *  线程:   单线程（示例装配期）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（E5 示例批次的像素黄金快照前置：界面得有几何）
 *============================================================================*/
#ifndef XGUI_EXAMPLES_SUPPORT_APPSHELL_H
#define XGUI_EXAMPLES_SUPPORT_APPSHELL_H

#include <stdint.h>
#include <string.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Widget/Widget.h"

namespace xgsupport {

/// 外壳槽位：一个子控件 + 它的首选尺寸声明。
struct ShellSlot {
    XgWidget widget;  ///< 子控件句柄（必须非空）
    float    basis;   ///< 首选尺寸（**沿主轴**：BOX_V = 高，BOX_H = 宽；0 = 控件自己的尺寸）
    float    grow;    ///< 剩余空间的分配权重（0 = 不伸展）
};

/**
 * @brief 把外壳槽位登记进**盒式**布局管理器（BOX_V / BOX_H 皆可）。
 *
 * BOX_V / BOX_H 是 Flex 的退化形态（方向固定、无 grow/shrink 的额外语义），故
 * 登记走 `XgFlex_SetItem`。
 *
 * @param[in] layout 布局管理器句柄。
 * @param[in] slots  槽位数组（按数组顺序即**主轴顺序**）。
 * @param[in] count  槽位个数。
 * @return XGStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM layout 为空、slots 为空或 count < 0。
 * @note 交叉轴一律 STRETCH（外壳件横向/纵向铺满）——与"外壳件"的语义一致。
 */
inline XgStatus RegisterShellSlots(XgLayout layout, const ShellSlot* slots, int32_t count) {
    if (layout == XG_HANDLE_NULL || slots == nullptr || count < 0) {
        return XG_BAD_PARAM;
    }
    for (int32_t i = 0; i < count; ++i) {
        if (slots[i].widget == XG_HANDLE_NULL) {
            return XG_BAD_PARAM;
        }
        XgFlexItem item;
        memset(&item, 0, sizeof(item));
        item.grow = slots[i].grow;
        item.shrink = 1.0f;
        item.basis = slots[i].basis;
        item.order = i;
        item.alignSelf = XG_FLEX_ALIGN_STRETCH;
        const XgStatus st = XgFlex_SetItem(layout, slots[i].widget, &item);
        if (st != XG_OK) {
            return st;  /* 登记失败必须报出来：否则界面"没几何"这件事被吞掉 */
        }
    }
    return XG_OK;
}

}  // namespace xgsupport

#endif /* XGUI_EXAMPLES_SUPPORT_APPSHELL_H */
