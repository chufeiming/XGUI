/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   DataViewImpl.h
 *  模块:   widget（L7 控件与样式） / internal（数据视图控件内部实现）
 *  职责:   数据视图控件的默认绘制、注册表清扫与命中判定（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgDataView_*` 十个冻结导出。
 *      **DataView 消费 View，不重复实现虚拟化**：`XgView`（Widget/View.h）是
 *      **数据源 + 行委托**——按索引产出一个行节点，管住虚拟化窗口、节点回收与
 *      复用池；本控件是**把数据画成表格/卡片的投影层**（列、宽度、单元格取文）。
 *      虚拟化、节点回收、委托工厂一律经 `XgView_*` 走。
 *
 *      **单元格文本的唯一来源是 cell provider**（`XgDataView_SetCellProvider`）：
 *      视图的行委托**不得**重复产出文本——数据源只回答"第 i 行是什么"，不回答
 *      "第 i 行第 j 列显示成什么样"。
 *      **角色在创建后不可变 ⇒ 默认角色在"绘制时"才登记**：形态 GRID/CARD 可
 *      运行时切换，但**已注册的无障碍角色不可变**——卡片形态要求宿主在控件
 *      **可见前**把角色注册为 GROUP。若本控件在更早的时刻（例如任何一次
 *      值模型调用）抢下 TABLE，宿主的 GROUP 注册就会被 `XG_A11Y_ROLE_LOCKED`
 *      挡掉 ⇒ 绘制是宿主能抢先登记角色的**最后一个窗口**。
 *
 *      **命中判定的接线点**：数据视图**默认不接收指针事件**（不进命中链）——
 *      v1 不做单元格选择模型，它对指针而言是纯呈现对象。本头提供
 *      `XgIDataView_HitTest()` 恒返回 false。**接线由主智能体完成**。
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调
 *      又无钩子表时**什么都不画**——kind 默认绘制需要核心在派发处补一次按
 *      kind 的分派。本头提供 `XgIDataView_DefaultPaint()`，形状与
 *      `XgWidgetPaintFn` 一致，可直接挂在该分派上。**接线由主智能体完成**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/dataview、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIDataView_DefaultPaint、XgIDataView_ResetRegistry、XgIDataView_HitTest
 *  不变量: 列数非负；列索引落在 [0, 列数)；数据源至多一个且恒有效；
 *          单元格文本只来自 cell provider；取文回调进行中时改状态 ⇒
 *          XG_WIDGET_STATE_MUTATED；已注册的无障碍角色不被形态切换改写
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：数据视图控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_DATAVIEWIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_DATAVIEWIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/DataView.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 数据视图控件的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[in] ctx  绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_WIDGET_VIEW_RANGE_INVALID 可见单元格越界（行超出数据源行数，或
 *         列超出列定义数）。
 * @note 绘制内容：网格形态 = 底色 + 表头带 + 列分隔线 + 行分隔线；卡片形态 =
 *       底色 + 每行一张卡片底。
 * @note **绘制阶段会调用 cell provider 取文**（文本的唯一来源）：provider 返回
 *       的错误码原样上抛（含 `XG_WIDGET_VIEW_RANGE_INVALID`）。
 * @note ⚠ **文字本身不在本实现内画出**：字形批需要 L3 排版结果，控件层不自行
 *       排版（与既有 13 个控件同约定）。需要显示文字的宿主经
 *       `XgWidget_SetHooks()` 覆盖本实现。
 * @note 本实现**不改变已注册的无障碍角色**（形态切换不重写角色）；默认角色
 *       在此处（绘制时）登记，给宿主留出"可见前注册 GROUP"的窗口。
 */
XgStatus XgIDataView_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 清扫数据视图控件的内部注册表（退出时调用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 幂等：重复调用同样返回 XG_OK；调用后既有控件句柄的视图状态一律失效。
 * @note 列标题的副本在此释放——注册表析构不会替我们做。
 */
XgStatus XgIDataView_ResetRegistry(void);

/**
 * @brief 数据视图控件的命中测试（输入层调用）。[INTERNAL]
 * @param[in] w 被命中的控件句柄。
 * @param[in] x 命中点 X（控件局部坐标，逻辑像素）。
 * @param[in] y 命中点 Y（控件局部坐标，逻辑像素）。
 * @return 恒为 false（数据视图**不接收指针事件**，不进命中链）。
 * @note v1 不做单元格选择模型；需要交互的宿主经 `XgWidget_SetHooks()` 的
 *       hitTest 扩展点自行接管。
 */
bool XgIDataView_HitTest(XgWidget w, float x, float y);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_DATAVIEWIMPL_H */
