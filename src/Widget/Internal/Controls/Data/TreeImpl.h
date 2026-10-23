/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TreeImpl.h
 *  模块:   widget（L7 控件与样式） / internal（树控件内部实现）
 *  职责:   树控件的默认绘制与内部查询入口（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgTree_*` 十二个冻结导出。
 *      **节点即控件**：本引擎的 a11y 树是控件树的**剪枝投影**（09 篇 §7.1），
 *      而可访问影子只能挂在**控件**上。故树节点对应一个**子控件**（kind =
 *      TREE），挂在父节点的控件之下（根级节点挂在树控件之下），并注册
 *      `XG_ROLE_TREE_ITEM_DEFAULT` 角色 + 节点文本作为可访问名——这样屏幕
 *      阅读器才能读出层级与文本，而树控件自身取 `XG_ROLE_TREE_DEFAULT`。
 *      节点控件**只承载语义**：不参与绘制（绘制由树控件整体完成）。
 *
 *      **展开/选中态写在节点控件上**（T16 / T12）：展开态置
 *      `XG_STATE_EXPANDED`，选中态置 `XG_STATE_SELECTED`，二者都经层内状态机
 *      `InteractionSetExpanded()` / `InteractionSetSelected()` 写入，故与
 *      09 篇 §4.2 的转移表（含 DISABLED 强制规则）一致。
 *
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调
 *      又无钩子表时**什么都不画**——kind 默认绘制需要核心在派发处补一次按
 *      kind 的分派。本头提供 `XgITree_DefaultPaint()`，形状与
 *      `XgWidgetPaintFn` 一致，可直接挂在该分派上。**接线由主智能体完成**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/tree、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgITree_DefaultPaint、XgITree_AskNodeWidget、XgITree_AskNodeCount
 *  不变量: 节点父子关系无环（深度 <= XG_WIDGET_TREE_DEPTH_MAX）；节点句柄在
 *          所属树内唯一；折叠节点的子节点不计入可见行区间
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 树控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_DATA_TREEIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_DATA_TREEIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Tree.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 树的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**树底色**（整条控件矩形）+ **缩进引导线**（每个可见层级
 *       一条竖线）+ **展开标记**（有子节点的行画一个方块标记）+ **选中条**
 *       （选中节点所在行的高亮横带）。行高固定 24 逻辑像素，可见窗口由
 *       展开态与滚动位置共同决定。
 * @note 绘制**不含文字**（字形批需要 L3 排版结果，L7 控件层不自行排版）；
 *       需要文字的宿主请经 `XgWidget_SetHooks()` 覆盖本实现。
 * @note 节点控件本身**不画任何东西**：它们只承载无障碍语义。
 */
XgStatus XgITree_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 取节点对应的可访问影子控件句柄（白盒测试用）。[INTERNAL]
 * @param[in]  tree 树控件句柄。
 * @param[in]  node 节点句柄。
 * @param[out] out  节点控件句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM tree 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   node 不在 tree 中。
 */
XgStatus XgITree_AskNodeWidget(XgTree tree, XgTreeNode node, XgWidget* out);

/**
 * @brief 取树的节点总数（含折叠子树内的节点；白盒测试用）。[INTERNAL]
 * @param[in]  tree 树控件句柄。
 * @param[out] out  节点总数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM tree 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 */
XgStatus XgITree_AskNodeCount(XgTree tree, int32_t* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_DATA_TREEIMPL_H */
