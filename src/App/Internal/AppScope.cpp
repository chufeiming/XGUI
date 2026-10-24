/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AppScope.cpp
 *  模块:   app（L9 应用与扩展） / internal（作用域登记的层内接线）
 *  职责:   L9 侧的作用域登记通道实现（含槽位销毁适配器）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **销毁适配器把"句柄失效"落到 L9 的既有语义上**：L9 槽位被销毁 ⇒ `live=false`
 *      ⇒ 句柄解析（`XgI_AppStore_Resolve`）返回 `XG_STALE_HANDLE`。适配器**忽略**销毁
 *      的返回码：宿主可能已提前销毁该对象（`XG_STALE_HANDLE`），那正是"容忍对象已经
 *      不在了"的规定 ⇒ 不算失败、也不上报。
 *
 *      **未绑定 ⇒ 空操作**：登记通道未绑定时，登记既不失败也不登记 ⇒ L9 的行为与今天
 *      完全一致（公共面引擎本体的层内导出已改名为公共名 ⇒ 绑定面一旦被调用，绑到的
 *      就是**真实引擎**；生产绑定调用点见 `src/App/Application.cpp` 的初始化路径）。
 *
 *      **通道类型用公共契约**：登记通道的类型与公共面 `XgScope_Register` **逐字同
 *      签名**（销毁回调用公共 `XgScopeDestroyFn`）⇒ 绑定 `&XgScope_Register` 时
 *      **零转型**、层内不再手写第二份回调原型。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/appscope、app/internal/appstore、core/scope（公共面）
 *  导出:   XgI_AppScope_*
 *  不变量: 见 AppScope.h 的不变量行
 *  线程:   接线位进程级（写入一次后只读）；登记发生在创建线程上
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：L9 作用域登记接线）
 *      2026-10-24  rev2  **类型统一到公共契约**（批次 8-C 同构）：通道改用公共
 *                      `XgScopeDestroyFn` ＋ 与公共面 `XgScope_Register` 同签名的通道
 *                      类型；新增显式绑定面 `XgI_AppScope_BindPublicScope()` 与查询面
 *                      `XgI_AppScope_AskRegisterFn()`
 *============================================================================*/
#include "App/Internal/AppScope.h"

#include <atomic>

#include "App/Internal/AppStore.h"

namespace {

/// 登记通道（接线位；未绑定 = 空指针 = 空操作）。
std::atomic<XgAppScopeChannelFn>& registerFn() {
    static std::atomic<XgAppScopeChannelFn> fn{nullptr};
    return fn;
}

/// 销毁适配器：把 L9 槽位销毁掉（句柄随之悬空）。
///
/// @note **自己取层内互斥量**：`XgI_AppStore_Destroy` 的前置条件是"调用方须已持有层内
///   互斥量"，而引擎是在**作用域退出的那一刻**回调本适配器的（此刻并不持锁）⇒ 适配器
///   必须自己加锁。层内锁是**递归**互斥量 ⇒ 与"调用方已持锁"的路径不冲突。
///
/// @note 本函数的类型就是**公共** `XgScopeDestroyFn` ⇒ 交给公共面
///       `XgScope_Register` 的销毁回调**类型与公共契约同一**（零转型）。
void appScopeDestroy(XgHandle h, void* user) {
    (void)user;
    XgI_App_Lock();
    (void)XgI_AppStore_Destroy(h);  /* 已销毁 ⇒ XG_STALE_HANDLE，容忍 */
    XgI_App_Unlock();
}

}  // namespace

void XgI_AppScope_SetRegisterFn(XgAppScopeChannelFn fn) {
    registerFn().store(fn, std::memory_order_release);
}

void XgI_AppScope_BindPublicScope(void) {
    /* ★ 零转型绑定：通道类型与公共面 `XgScope_Register` 逐字同签名
     *   （销毁回调用公共 `XgScopeDestroyFn`）⇒ 绑定处不再手写一份原型。 */
    XgI_AppScope_SetRegisterFn(&XgScope_Register);
}

XgAppScopeChannelFn XgI_AppScope_AskRegisterFn(void) {
    return registerFn().load(std::memory_order_acquire);
}

XgStatus XgI_AppScope_Register(XgHandle h) {
    XgAppScopeChannelFn fn = registerFn().load(std::memory_order_acquire);
    if (fn == nullptr) {
        return XG_OK;  /* 未绑定 ⇒ 空操作（无作用域 ⇒ 不登记） */
    }
    return fn(h, &appScopeDestroy, nullptr);
}
