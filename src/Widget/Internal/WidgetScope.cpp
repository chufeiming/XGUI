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
 *      **未绑定登记通道 ⇒ 空操作**：登记通道未绑定时，登记既不失败也不登记 ⇒ L7 的
 *      行为与今天完全一致（冻结窗口内不引入半成品的失效路径）。
 *------------------------------------------------------------------------------
 *  依赖:   widget/internal/widgetscope、widget/internal/widgetcore
 *  导出:   XgI_WidgetScope_*
 *  不变量: 见 WidgetScope.h 的不变量行
 *  线程:   接线位进程级（写入一次后只读）；登记发生在创建线程上
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：L7 作用域登记接线）
 *      2026-10-24  rev2  **销毁适配器未注入时退回层内退役原语**（批次 8-B）
 *============================================================================*/
#include "Widget/Internal/WidgetScope.h"

#include <atomic>

namespace {

/// 登记通道（接线位；未绑定 = 空指针 = 空操作）。
std::atomic<XgWidgetScopeRegisterFn>& registerFn() {
    static std::atomic<XgWidgetScopeRegisterFn> fn{nullptr};
    return fn;
}

/// 控件节点的销毁原语（接线位；未绑定 = 空指针 = 不销毁）。
std::atomic<XgWidgetScopeDestroyFn>& destroyFn() {
    static std::atomic<XgWidgetScopeDestroyFn> fn{nullptr};
    return fn;
}

/// 销毁适配器：转发给控件层注入的销毁原语（上下文 = 节点指针）。
///
/// ⚠ **未注入时用层内自带的退役原语**（不是"什么都不做"）：作用域退出的契约是
///   "该作用域内创建的对象**全部失效**" ⇒ 销毁原语缺失时静默不销毁 = 契约破口
///   （对象会活过作用域）⇒ 默认走 `XgWidgetCore_ScopeDestroy`（退役：句柄立刻
///   悬空 + 内存延后释放）。注入位保留，是为了让"销毁"可以被专门化。
void widgetScopeDestroy(XgHandle h, void* user) {
    XgWidgetScopeDestroyFn fn = destroyFn().load(std::memory_order_acquire);
    if (fn != nullptr) {
        fn(h, user);
        return;
    }
    /* 未注入 ⇒ L7 内置退役原语（按句柄解析 ⇒ 容忍"对象已经不在了"） */
    XgWidgetCore_ScopeDestroy(h, user);
}

}  // namespace

void XgI_WidgetScope_SetRegisterFn(XgWidgetScopeRegisterFn fn) {
    registerFn().store(fn, std::memory_order_release);
}

void XgI_WidgetScope_SetDestroyFn(XgWidgetScopeDestroyFn fn) {
    destroyFn().store(fn, std::memory_order_release);
}

XgStatus XgI_WidgetScope_Register(XgWNode* node) {
    if (node == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetScopeRegisterFn fn = registerFn().load(std::memory_order_acquire);
    if (fn == nullptr) {
        return XG_OK;  /* 未绑定 ⇒ 空操作（无作用域 ⇒ 不登记） */
    }
    return fn(node->handle, &widgetScopeDestroy, node);
}
