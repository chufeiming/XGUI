/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   WidgetScope.h
 *  模块:   widget（L7 控件与样式） / internal（作用域登记的层内接线）
 *  职责:   L7 控件节点与"作用域代号"引擎之间的登记通道（创建即登记 ⇒ 作用域退出即失效）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **登记通道用"注入"而非直连**：作用域引擎住在 L0 Core，而 L0 的对象表与引擎都是
 *      **Core 私有头**（门禁 G4：Internal 私有头只在本层内可见）⇒ L7 引用不到 ⇒ 直连
 *      只能走公共头 `include/XGUI/Core/Scope.h`（批次 6 公共面冻结窗口再落）。
 *      ⇒ 在冻结窗口内，本层用**函数指针**留一个接线位（与 Shell 的"嵌套循环驱动者
 *      注入"同一手法）：未绑定 ⇒ 登记是空操作（行为与今天完全一致，不引入半成品路径）。
 *
 *      **销毁原语也注入**：L7 的控件销毁是"摘链 + 释放槽位 + 旁表解绑 + 统计对账"的
 *      组合，且受"绘制期/派发栈内不得立即释放"的保护 ⇒ 这些都在 `src/Widget/Widget.cpp`
 *      的层内核对接口里 ⇒ 本头只声明"谁来销毁"，由控件层把那个原语注入进来（注入方
 *      见批次 8-A 的接线提案）。**未注入时用层内自带的退役原语**
 *      （`XgWidgetCore_ScopeDestroy`：退役 ⇒ 句柄立刻悬空 + 内存延后释放）⇒
 *      "忘了注入"不会让对象活过作用域（契约不破口）。
 *
 *      **退役态是"句柄层面"的失效**：作用域退出要的是"句柄**立刻**悬空"，而 L7
 *      的两段式删除在泵运行前句柄**仍解析成功** ⇒ 宿主"嵌套结束后重新校验"
 *      （10 篇 §4.2 / F-17）会误判为有效。⇒ 退役态只改句柄的可见性，**内存仍走
 *      既有延迟释放路径**（泵/回收时机不变）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/internal/widgetcore
 *  导出:   XgWidgetScopeDestroyFn、XgWidgetScopeRegisterFn、XgI_WidgetScope_*
 *  不变量: 绑定前登记为空操作（不改变任何对象的有效性）；绑定后创建的每个 L7 节点
 *          都恰好登记一次（登记失败 ⇒ 节点被释放且错误上抛）；退役后句柄恒为
 *          `XG_STALE_HANDLE`（内存延后释放）
 *  线程:   接线位是**进程级**（写入一次后只读）；登记调用发生在节点的创建线程上
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：L7 作用域登记接线）
 *      2026-10-24  rev2  **退役态语义入文档**（批次 8-B）：销毁原语未注入时的默认
 *                      行为改为"层内退役原语"（不再是"不销毁"）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_WIDGETSCOPE_H
#define XGUI_WIDGET_INTERNAL_WIDGETSCOPE_H

#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 作用域内对象的销毁回调（L7 侧：销毁控件节点）
typedef void (*XgWidgetScopeDestroyFn)(XgHandle h, void* user);

/// 作用域登记通道（与 L0 引擎的 `XgScope_Register` 同签名）
typedef XgStatus (*XgWidgetScopeRegisterFn)(XgHandle h, XgWidgetScopeDestroyFn destroy, void* user);

/**
 * @brief 绑定作用域登记通道（接线位）。[INTERNAL]
 * @param[in] fn 登记通道（可空 ⇒ 解除绑定；解除后登记为空操作）。
 * @note 批次 6 公共面 `XgScope_Register` 落地后，由 L7 的初始化路径绑定它。
 */
void XgI_WidgetScope_SetRegisterFn(XgWidgetScopeRegisterFn fn);

/**
 * @brief 绑定控件节点的销毁原语（接线位）。[INTERNAL]
 * @param[in] fn 销毁原语（可空 ⇒ 解除绑定 ⇒ 退回层内自带的退役原语）。
 * @note 由 `src/Widget/Widget.cpp` 注入：它必须完成"摘链 + 释放槽位 + 旁表解绑"的
 *       完整拆除，并**容忍**"节点已经不在了"。
 * @note 未绑定时的默认行为是 `XgWidgetCore_ScopeDestroy`（**退役**：句柄立刻悬空
 *       + 内存延后释放）⇒ 作用域退出的契约不会因为"忘了注入"而破口。
 */
void XgI_WidgetScope_SetDestroyFn(XgWidgetScopeDestroyFn fn);

/**
 * @brief 把一个控件节点登记进当前作用域。[INTERNAL]
 * @param[in] node 新建节点（不得为空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM node 为空。
 * @retval XG_OVERFLOW 登记区已满（**未登记** ⇒ 调用方须释放刚建的节点并上抛错误）。
 * @note 当前没有作用域 ⇒ 直接成功且不登记（对象不受任何作用域约束）。
 */
XgStatus XgI_WidgetScope_Register(XgWNode* node);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_WIDGETSCOPE_H */
