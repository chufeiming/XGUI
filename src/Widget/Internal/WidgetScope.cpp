/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   WidgetScope.cpp
 *  模块:   widget（L7 控件与样式） / internal（作用域登记的层内接线）
 *  职责:   L7 侧的作用域登记通道实现（含节点销毁适配器）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **销毁适配器只做转发**：真正的拆除（摘链 + 释放槽位 + 旁表解绑 + 统计对账）
 *      在控件层的内核里 ⇒ 由 `src/Widget/Widget.cpp` 注入进来（见 WidgetScope.h 的
 *      说明）。适配器把"注册时登记的节点指针"原样回传给注入的销毁原语；**未注入
 *      时退回层内自带的退役原语**（`XgWidgetCore_ScopeDestroy`）⇒ 作用域退出的
 *      契约（"该作用域内创建的对象全部失效"）不会因为"忘了注入"而破口。
 *
 *      **未绑定 ⇒ 空操作；生产路径已接线**：`XgI_WidgetScope_BindPublicScope()` 把通道
 *      绑到公共面 `XgScope_Register`（公共面引擎本体的层内导出已改名为公共名 ⇒ 绑到的
 *      就是**真实引擎**）；**未绑定时登记是空操作**（对象不受任何作用域约束）。
 *      `src/Widget/Widget.cpp` 在**进程装载时**调用
 *      `XgI_WidgetScope_BindProductionScope()` ⇒ 通道默认绑在真引擎上 ⇒ L7 控件**真的
 *      参与**作用域失效；该事实记在只读面 `XgI_WidgetScope_AskProductionWired()`
 *      （**历史事实**：之后的显式解绑不改写它）⇒ 不靠注释自证。
 *      ★ **MILD 降级按严重级判定**：公共面回 **MILD**（`XgStatus_Severity(st) ==
 *      XG_SEV_MILD`，含 `XG_NOT_IMPLEMENTED` / `XG_UNSUPPORTED`）⇒ 登记**跳过该
 *      路径**（不登记、不上抛）⇒ 控件照常创建；真实失败码仍**如实上抛**。
 *
 *      **通道类型用公共契约**：登记通道的类型与公共面 `XgScope_Register` **逐字同
 *      签名**（销毁回调用公共 `XgScopeDestroyFn`）⇒ 绑定 `&XgScope_Register` 时
 *      **零转型**、层内不再手写第二份回调原型。
 *------------------------------------------------------------------------------
 *  依赖:   widget/internal/widgetscope、widget/internal/widgetcore、core/scope（公共面）
 *  导出:   XgI_WidgetScope_*
 *  不变量: 见 WidgetScope.h 的不变量行
 *  线程:   接线位进程级（写入一次后只读）；登记发生在创建线程上
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：L7 作用域登记接线）
 *      2026-10-24  rev2  **销毁适配器未注入时退回层内退役原语**（批次 8-B）
 *      2026-10-24  rev3  **类型统一到公共契约**（批次 8-C）：改用公共
 *                      `XgScopeDestroyFn` ＋ 与 `XgScope_Register` 同签名的通道类型；
 *                      新增显式绑定面 `XgI_WidgetScope_BindPublicScope()` 与查询面
 *                      `XgI_WidgetScope_AskRegisterFn()`
 *      2026-10-24  rev4  **生产接线落地**（批次 8-D）：新增生产接线入口
 *                      `XgI_WidgetScope_BindProductionScope()` 与只读面
 *                      `XgI_WidgetScope_AskProductionWired()`
 *      2026-10-24  rev5  **MILD 降级**（批次 8-D）：公共面返回 `XG_NOT_IMPLEMENTED`
 *                      （"能力缺失"）⇒ 登记**跳过该路径**（返回 XG_OK、不登记），
 *                      不把"能力缺失"当"操作失败"上抛（否则公共面回退成桩 ⇒ 控件
 *                      创建不出来）；真实失败码仍如实上抛。
 *      2026-10-24  rev6  **MILD 判定改为按严重级**（批次 8-D 收口 / P1-1）：判据
 *                      = `XgStatus_Severity(st) == XG_SEV_MILD`（公共头 `Status.h`
 *                      把 MILD 定为**一个级**）⇒ 不再按单个错误码列举 ⇒ 同为 MILD 的
 *                      `XG_UNSUPPORTED`（及未来新增的 MILD 码）**自动命中**；真实
 *                      失败码仍如实上抛（不吞）。
 *============================================================================*/
#include "Widget/Internal/WidgetScope.h"

#include <atomic>

namespace {

/// 登记通道（接线位；未绑定 = 空指针 = 空操作）。
std::atomic<XgWidgetScopeChannelFn>& registerFn() {
    static std::atomic<XgWidgetScopeChannelFn> fn{nullptr};
    return fn;
}

/// 控件节点的销毁原语（接线位；未绑定 = 空指针 = 退回层内自带退役原语）。
std::atomic<XgScopeDestroyFn>& destroyFn() {
    static std::atomic<XgScopeDestroyFn> fn{nullptr};
    return fn;
}

/// "生产路径已把通道接到公共面真引擎"这一**历史事实**（接线那一刻的判定）。
///
/// ⚠ **历史事实，不是当前状态**：之后的显式解绑**不改写**它 ⇒ "生产接线过没有"
///   与"通道此刻指向哪里"是两件事，判据里必须分开用。
std::atomic<bool>& productionWired() {
    static std::atomic<bool> wired{false};
    return wired;
}

/// 销毁适配器：转发给控件层注入的销毁原语（上下文 = 节点指针）。
///
/// ⚠ **未注入时用层内自带的退役原语**（不是"什么都不做"）：作用域退出的契约是
///   "该作用域内创建的对象**全部失效**" ⇒ 销毁原语缺失时静默不销毁 = 契约破口
///   （对象会活过作用域）⇒ 默认走 `XgWidgetCore_ScopeDestroy`（退役：句柄立刻
///   悬空 + 内存延后释放）。注入位保留，是为了让"销毁"可以被专门化。
///
/// @note 本函数的类型就是**公共** `XgScopeDestroyFn` ⇒ 交给公共面
///       `XgScope_Register` 的销毁回调**类型与公共契约同一**（零转型）。
void widgetScopeDestroy(XgHandle h, void* user) {
    XgScopeDestroyFn fn = destroyFn().load(std::memory_order_acquire);
    if (fn != nullptr) {
        fn(h, user);
        return;
    }
    /* 未注入 ⇒ L7 内置退役原语（按句柄解析 ⇒ 容忍"对象已经不在了"） */
    XgWidgetCore_ScopeDestroy(h, user);
}

}  // namespace

void XgI_WidgetScope_SetRegisterFn(XgWidgetScopeChannelFn fn) {
    registerFn().store(fn, std::memory_order_release);
}

void XgI_WidgetScope_BindPublicScope(void) {
    /* ★ 零转型绑定：通道类型与公共面 `XgScope_Register` 逐字同签名
     *   （销毁回调用公共 `XgScopeDestroyFn`）⇒ 绑定处不再手写一份原型。 */
    XgI_WidgetScope_SetRegisterFn(&XgScope_Register);
}

XgWidgetScopeChannelFn XgI_WidgetScope_AskRegisterFn(void) {
    return registerFn().load(std::memory_order_acquire);
}

void XgI_WidgetScope_BindProductionScope(void) {
    /* ★ 生产接线**复用**同一绑定实现（不另写一份绑定 ⇒ 两处不会漂移），
     *   额外只记一个"历史事实"位 ⇒ 只读面能核对"生产路径确实接了线"。 */
    XgI_WidgetScope_BindPublicScope();
    productionWired().store(true, std::memory_order_release);
}

bool XgI_WidgetScope_AskProductionWired(void) {
    return productionWired().load(std::memory_order_acquire);
}

void XgI_WidgetScope_SetDestroyFn(XgScopeDestroyFn fn) {
    destroyFn().store(fn, std::memory_order_release);
}

XgStatus XgI_WidgetScope_Register(XgWNode* node) {
    if (node == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetScopeChannelFn fn = registerFn().load(std::memory_order_acquire);
    if (fn == nullptr) {
        return XG_OK;  /* 未绑定 ⇒ 空操作（无作用域 ⇒ 不登记） */
    }
    const XgStatus st = fn(node->handle, &widgetScopeDestroy, node);
    if (XgStatus_Severity(st) == XG_SEV_MILD) {
        /* ★ **MILD 降级（按严重级判定，不按单个错误码）**：公共面的作用域登记
         *   **能力缺失**（骨架桩 / 当前平台不支持）⇒ 按公共头 `Status.h` 的 MILD
         *   语义（"能力缺失"≠"操作失败"）⇒ **跳过该路径**（不登记、不上抛）⇒
         *   对象照常创建，只是不受作用域约束。
         *   ⚠ 判据按**严重级**（`XG_SEV_MILD`）而不是逐个错误码：公共头把 MILD 定为
         *     **一个级**（`XG_NOT_IMPLEMENTED` / `XG_UNSUPPORTED` **一律**是 MILD）⇒
         *     逐码列举＝**按码开洞** ⇒ 未来新增的 MILD 码**自动命中**，不需白名单。
         *   ⚠ **真实失败码**（XG_BAD_PARAM / XG_RANGE / XG_BUSY / XG_OVERFLOW / …）仍
         *     **如实上抛**（调用方须释放刚建的对象并上抛错误）⇒ 不静默吞掉。 */
        return XG_OK;
    }
    return st;
}
