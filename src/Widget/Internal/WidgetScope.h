/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   WidgetScope.h
 *  模块:   widget（L7 控件与样式） / internal（作用域登记的层内接线）
 *  职责:   L7 控件节点与"作用域代号"引擎之间的登记通道（创建即登记 ⇒ 作用域退出即失效）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **登记通道的类型统一到公共契约**：销毁回调用**公共** `XgScopeDestroyFn`
 *      （`include/XGUI/Core/Scope.h`，批次 7 已冻结），通道类型与公共面 `XgScope_Register`
 *      **逐字同签名** ⇒ 绑定 `&XgScope_Register` 时**零转型、零手写原型**；层内不再自带
 *      第二份回调类型声明 ⇒ 两份声明不会各自漂移。
 *
 *      **生产接线已接上（静态初始化）**：`src/Widget/Widget.cpp` 在**进程装载时**调用
 *      `XgI_WidgetScope_BindProductionScope()` ⇒ 通道默认绑在**公共面真引擎**上 ⇒
 *      L7 控件**真的参与**作用域失效（创建即登记 ⇒ 作用域退出 ⇒ 句柄立刻悬空）。
 *      该事实**可读出**（`XgI_WidgetScope_AskProductionWired()`）⇒ 不靠注释自证。
 *      显式解绑后登记仍是**空操作**（对象不受任何作用域约束）。
 *      **MILD 降级（按严重级判定）**：公共面回**MILD**（`XgStatus_Severity(st) ==
 *      XG_SEV_MILD`；如公共面回退成桩返回 `XG_NOT_IMPLEMENTED`，或当前平台
 *      `XG_UNSUPPORTED`）⇒ 登记**跳过该路径**（不登记、也不上抛）⇒ 控件照常创建。
 *
 *      **销毁原语仍是注入位**：L7 的退役态原语（摘链 ＋ 释放槽位 ＋ 旁表解绑）
 *      属**单独批次**（必须单独设计）⇒ 生产路径**未注入** ⇒ 走层内自带的退役原语
 *      （`XgWidgetCore_ScopeDestroy`：退役 ⇒ 句柄立刻悬空，**内存仍走既有延迟释放
 *      路径**）⇒ 作用域退出的契约不会因为"忘了注入"而破口。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/scope（公共面）、widget/internal/widgetcore
 *  导出:   XgWidgetScopeChannelFn、XgI_WidgetScope_*
 *  不变量: 绑定前登记为空操作（不改变任何对象的有效性）；绑定后创建的每个 L7 节点
 *          都恰好登记一次（登记失败 ⇒ 节点被释放且错误上抛）；退役后句柄恒为
 *          `XG_STALE_HANDLE`（内存延后释放）；**生产路径已接线**（进程装载时完成，
 *          显式解绑可覆盖）；生产接线**只写一次**（创建路径不重绑 ⇒ "解绑态"可观察）
 *  线程:   接线位是**进程级**（写入一次后只读）；登记调用发生在节点的创建线程上
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：L7 作用域登记接线）
 *      2026-10-24  rev2  **退役态语义入文档**（批次 8-B）：销毁原语未注入时的默认
 *                      行为改为"层内退役原语"（不再是"不销毁"）
 *      2026-10-24  rev3  **类型统一到公共契约**（批次 8-C）：删掉层内自带的两份回调
 *                      与通道类型声明 ⇒ 改用公共 `XgScopeDestroyFn` ＋ 与公共面
 *                      `XgScope_Register` 同签名的通道类型；新增显式绑定面
 *                      `XgI_WidgetScope_BindPublicScope()` 与查询面
 *                      `XgI_WidgetScope_AskRegisterFn()`
 *      2026-10-24  rev4  **生产接线落地**（批次 8-D）：新增生产接线入口
 *                      `XgI_WidgetScope_BindProductionScope()` 与只读面
 *                      `XgI_WidgetScope_AskProductionWired()`（"生产路径确实接到公共面
 *                      真引擎"必须**可核对**，不能只写在注释里）
 *      2026-10-24  rev5  **MILD 降级**（批次 8-D）：`XgI_WidgetScope_Register` 遇公共面
 *                      的 `XG_NOT_IMPLEMENTED`（"能力缺失"）⇒ 跳过登记、不上抛。
 *      2026-10-24  rev6  **MILD 判定改为按严重级**（批次 8-D 收口 / P1-1）：判据
 *                      = `XgStatus_Severity(st) == XG_SEV_MILD`（公共头 `Status.h`
 *                      把 MILD 定为**一个级**）⇒ 同为 MILD 的 `XG_UNSUPPORTED`
 *                      （及未来新增的 MILD 码）**自动命中**，不再按单个码列举。
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_WIDGETSCOPE_H
#define XGUI_WIDGET_INTERNAL_WIDGETSCOPE_H

#include "Widget/Internal/WidgetCore.h"

#include <stdbool.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Scope.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 作用域登记通道的类型（与公共面 `XgScope_Register` **逐字同签名**）。[INTERNAL]
 * @note 销毁回调用**公共** `XgScopeDestroyFn` ⇒ 与公共面**类型同一**
 *       ⇒ 绑定 `&XgScope_Register` 时**零转型、零手写原型**。
 */
typedef XgStatus (*XgWidgetScopeChannelFn)(XgHandle h, XgScopeDestroyFn destroy, void* user);

/**
 * @brief 绑定作用域登记通道（接线位）。[INTERNAL]
 * @param[in] fn 登记通道（可空 ⇒ 解除绑定；解除后登记为空操作）。
 */
void XgI_WidgetScope_SetRegisterFn(XgWidgetScopeChannelFn fn);

/**
 * @brief 把登记通道绑到**公共面** `XgScope_Register`（接公共契约的显式绑定点）。[INTERNAL]
 * @note 本函数是 L7 侧"接到公共作用域面"的**唯一**绑定入口：通道类型与公共面同签名
 *       ⇒ 绑定处**零转型**（层内不再手写一份回调原型）。
 * @note **生产路径已接线**：进程装载时由 `src/Widget/Widget.cpp` 的静态初始化调用
 *       `XgI_WidgetScope_BindProductionScope()`（⇒ 通道默认绑在真引擎上）。
 * @note **显式解绑后登记是空操作**（对象不受任何作用域约束）⇒ 该状态**可观察**。
 */
void XgI_WidgetScope_BindPublicScope(void);

/**
 * @brief **生产接线**入口：把登记通道绑到公共面真引擎（**只有生产路径调用**）。[INTERNAL]
 * @note 与 `XgI_WidgetScope_BindPublicScope()` 的分工：本函数**复用**同一绑定实现，
 *       额外记录"生产接线已落到公共面真引擎"这一**历史事实** ⇒ 只读面
 *       `XgI_WidgetScope_AskProductionWired()` 可核对"生产路径确实接了线"。
 * @note ⚠ **只有生产路径（`src/Widget/Widget.cpp`）可以调用本函数** ⇒ 否则该只读面
 *       就分不清"生产路径接了线"与"测试手工接了线"（判据失真）。
 */
void XgI_WidgetScope_BindProductionScope(void);

/**
 * @brief 问"生产路径是否已把通道接到公共面真引擎"（只读）。[INTERNAL]
 * @return 生产路径经由 `XgI_WidgetScope_BindProductionScope()` 接过线 ⇒ true。
 * @note **历史事实**：记录的是"接线那一刻"的判定 ⇒ 之后的显式解绑**不改写**它
 *       （否则"生产接线"与"当前通道指向"两件事会被混为一谈）。
 */
bool XgI_WidgetScope_AskProductionWired(void);

/**
 * @brief 取当前绑定的登记通道（可空 ＝ 未绑定）。[INTERNAL]
 * @return 当前通道；未绑定时返回空指针。
 * @note 供宿主/测试**读出**绑定结果（"绑定点显式"必须**可核对**，不能只写在注释里）。
 */
XgWidgetScopeChannelFn XgI_WidgetScope_AskRegisterFn(void);

/**
 * @brief 绑定控件节点的销毁原语（接线位）。[INTERNAL]
 * @param[in] fn 销毁原语（可空 ⇒ 解除绑定 ⇒ 退回层内自带的退役原语）。
 * @note 由 `src/Widget/Widget.cpp` 注入：它必须完成"摘链 + 释放槽位 + 旁表解绑"的
 *       完整拆除，并**容忍**"节点已经不在了"。
 * @note 未绑定时的默认行为是 `XgWidgetCore_ScopeDestroy`（**退役**：句柄立刻悬空
 *       + 内存延后释放）⇒ 作用域退出的契约不会因为"忘了注入"而破口。
 */
void XgI_WidgetScope_SetDestroyFn(XgScopeDestroyFn fn);

/**
 * @brief 把一个控件节点登记进当前作用域。[INTERNAL]
 * @param[in] node 新建节点（不得为空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM node 为空。
 * @retval XG_OVERFLOW 登记区已满（**未登记** ⇒ 调用方须释放刚建的节点并上抛错误）。
 * @note 当前没有作用域 ⇒ 直接成功且不登记（对象不受任何作用域约束）。
 * @note ★ **MILD 降级（按严重级判定）**：公共面返回**MILD 级**错误码（"能力缺失"，
 *       如公共面尚是骨架桩的 `XG_NOT_IMPLEMENTED`，或平台不支持的
 *       `XG_UNSUPPORTED`）⇒ **跳过该路径**（返回 XG_OK、**不登记**）⇒ 控件照常创建，
 *       只是不受作用域约束；"能力缺失"**不是**"操作失败" ⇒ 不上抛。
 *       ★ 判据 = `XgStatus_Severity(st) == XG_SEV_MILD`（公共头 `XGUI/Core/Status.h`
 *       把 MILD 定为**一个严重级**）⇒ **按级**判定而非逐个错误码列举 ⇒ 未来新增的
 *       MILD 码**自动命中**（不维护白名单）。
 * @note **真实失败码**（`XG_BAD_PARAM` / `XG_RANGE` / `XG_BUSY` / `XG_OVERFLOW` / …）
 *       **如实上抛**（不静默吞掉）。
 */
XgStatus XgI_WidgetScope_Register(XgWNode* node);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_WIDGETSCOPE_H */
