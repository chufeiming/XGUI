/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ButtonImpl.h
 *  模块:   widget（L7 控件与样式） / internal（按钮控件内部实现）
 *  职责:   按钮控件的默认绘制、用户激活入口与内部注册表清扫入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgButton_*` 七个冻结导出。
 *
 *      **回调的派发口在内部面**：公共面是**纯值模型**（冻结头说明：回调"仅在
 *      用户交互引发时触发"），而"用户交互"由宿主/输入层驱动 ⇒ 派发口必须留在
 *      层内。`XgIButton_Activate()` 就是这个派发口：宿主在判定"用户激活了本
 *      按钮"后调用它，它负责走状态机转移（T3/T4）并派发点击回调。
 *      ⚠ **按钮默认不进命中链**（10 个基础控件的共同约定）：命中判定由控件层的
 *      通用矩形命中承担，"卡片整体可点"走 `XgWidget_SetHooks()` 的 hitTest——
 *      本控件**不自行拦截指针**，也不注册任何命中钩子。
 *
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调
 *      又无钩子表时什么都不画——kind 默认绘制需要核心在派发处补一次按 kind 的
 *      分派。本头提供 `XgIButton_DefaultPaint()`，形状与 `XgWidgetPaintFn` 一致，
 *      可直接挂在该分派上。**接线由主智能体完成**（`Controls/DefaultPaint.cpp`）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/button、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIButton_DefaultPaint、XgIButton_Activate、XgIButton_ResetRegistry
 *  不变量: 按钮文本恒为 NUL 结尾的 UTF-8；图标是**借用**指针（控件不拥有像素）；
 *          点击回调至多一个；XG_STATE_DISABLED 置位时不触发点击回调
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：按钮真实实现）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_BUTTONIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_BUTTONIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Button.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 按钮的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**底色矩形**（整条控件矩形，样式默认背景色）。**不含文字与
 *       图标**——文字需 L3 排版、图标需宿主提供像素，控件层不自行排版/解码；
 *       需要文字的宿主请经 `XgWidget_SetHooks()` 覆盖本实现。
 */
XgStatus XgIButton_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 用户激活按钮（派发点击回调的层内入口）。[INTERNAL]
 * @param[in] w 按钮控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   句柄无效或控件种类不是按钮。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 语义：先走通用状态机转移（T3 按下 / T4 抬起 ⇒ 短暂高亮），再派发
 *       点击回调。**XG_STATE_DISABLED 置位时不派发回调**（冻结头不变量）。
 * @warning 回调在派发栈内被调用 ⇒ 回调内**不得**销毁或摘除该按钮。
 */
XgStatus XgIButton_Activate(XgWidget w);

/**
 * @brief 清扫按钮控件的内部注册表（退出时调用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 幂等；清扫后既有按钮句柄的**控件层状态**一律失效（须重新创建控件）。
 */
XgStatus XgIButton_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_BUTTONIMPL_H */
