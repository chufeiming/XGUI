/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Anchor.h
 *  模块:   layout（L6 布局） / anchor（锚定布局管理器与子项锚定属性）
 *  职责:   Anchor 布局管理器的子项锚定属性（相对父容器定位）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **Anchor 是约束图的一种形状，不是第二套求解器**（08 篇 §4.1）：一条
 *      "子项锚定到父容器的右上角、内缩 8 像素"展开为两条约束边——
 *      `START(子) >= END(容器) - 8`（水平）与 `END(子) <= END(容器) - 8`（垂直），
 *      语义与 Flex/Grid 完全同源 ⇒ 锚定子项与流式子项可以混排在同一个容器里。
 *
 *      **锚边用逻辑边（START/END）而非物理边（LEFT/RIGHT）**（08 篇 §8）：容器
 *      方向为 RTL 时 `START` 即右 ⇒ 锚定属性**不随方向改变而重写**，只随方向
 *      改变而**解释不同**。这是 08 篇 §8「约束系统用 START/END 而非 LEFT/RIGHT
 *      ⇒ RTL 自动生效」纪律在锚定子项上的落点。
 *
 *      **锚定只定位，不定尺寸**：子项在被锚定的两个轴上取其**首选尺寸**
 *      （Measure 的 preferred），宿主若要指定尺寸，走约束图（`XgConstraint_Add`）。
 *      锚定属性与约束图**并存**：约束图负责尺寸与额外关系，锚定属性负责默认位置。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/constraint（同层或向下）
 *  导出:   XgAnchorItem、XgAnchor_SetItem、XgAnchor_AskItem
 *  不变量: 同一子项的锚定属性唯一；h/v 取值限于 XgEdge 的 START/END/CENTER
 *  线程:   thread-affine（布局管理器绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 5 公共面冻结 B5-1：让 XG_LAYOUT_KIND_ANCHOR
 *                      从"恒 XG_UNSUPPORTED"变成可实现——此前该枚举值已在公共面
 *                      承诺，实现侧却因"无属性入口"直接拒绝；缺口见 08 篇 §13.3
 *                      与 §13.3.1 的冻结裁定，覆盖矩阵见 14 篇 §6）
 *      2026-10-23  rev2  **注释级订正**（零 ABI 改动）：`XgAnchor_SetItem` 的
 *                      `@note` 补明"**锚定子项仍参与流式排列**；不占位请用
 *                      `XgLayout_SetAbsolute`"——08 篇 §13.3.2 的边界裁定：
 *                      "不占位"归绝对定位，锚定只是叠加在流式结果之上的定位形状。
 *============================================================================*/
#ifndef XGUI_LAYOUT_ANCHOR_H
#define XGUI_LAYOUT_ANCHOR_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Constraint.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 锚定子项的定位规格 [STABLE]
typedef struct XgAnchorItem {
    XgEdge h;         ///< 水平锚边：START（逻辑起）/ END（逻辑止）/ CENTER
    XgEdge v;         ///< 垂直锚边：START（上）/ END（下）/ CENTER
    float  offsetH;   ///< 水平内缩（逻辑像素；恒为"朝容器内侧"为正）
    float  offsetV;   ///< 垂直内缩（逻辑像素；恒为"朝容器内侧"为正）
} XgAnchorItem;

/**
 * @brief 设置某个子节点的锚定属性。[STABLE]
 * @param[in] layout Anchor 布局管理器句柄。
 * @param[in] child  子节点控件句柄。
 * @param[in] item   锚定规格（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    layout/child/item 无效（item 为空，或 h/v 取值非法）。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **偏移恒为"内缩"语义**（朝容器内侧为正），与锚边的取法无关：
 *       `h == START` 时子项的逻辑起边落在「容器逻辑起边 + offsetH」；
 *       `h == END` 时子项的逻辑止边落在「容器逻辑止边 − offsetH」；
 *       `h == CENTER` 时子项的水平中心落在「容器水平中心 + offsetH」。
 *       垂直轴同理（START=上、END=下）。⇒ 同一份规格在 LTR 与 RTL 下**写法不变**，
 *       只有"起止"的物理含义随方向翻转。
 * @note **锚定只定位，不定尺寸**：子项在被锚定的两个轴上取其首选尺寸
 *       （Measure 的 preferred）。要指定尺寸请走约束图（`XgConstraint_Add`）。
 * @note ⚠ **锚定子项仍参与流式排列**（锚定是**定位形状**，不是"脱离流式"）：
 *       锚定属性叠加在流式结果**之上**，**不占位**是绝对定位的语义。
 *       要让子项**不参与**流式排列（不占位、不被 gap/track 影响），请用
 *       `XgLayout_SetAbsolute()`（08 篇 §13.3.2 的边界裁定）。
 * @note 追加/修改属性**不立即求解**；求解由 `XgLayout_Solve()` 统一触发。
 * @see XgAnchor_AskItem()
 * @see XgLayout_Solve()
 */
XgStatus XgAnchor_SetItem(XgLayout layout, XgHandle child, const XgAnchorItem* item);

/**
 * @brief 查询某个子节点的锚定属性。[STABLE]
 * @param[in]  layout Anchor 布局管理器句柄。
 * @param[in]  child  子节点控件句柄。
 * @param[out] out    锚定规格（未设置过时返回默认值：h=START、v=START、偏移 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    layout/child/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgAnchor_SetItem()
 */
XgStatus XgAnchor_AskItem(XgLayout layout, XgHandle child, XgAnchorItem* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_LAYOUT_ANCHOR_H */
