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
 *      完全一致（冻结窗口内不引入半成品的失效路径）。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/appscope、app/internal/appstore
 *  导出:   XgI_AppScope_*
 *  不变量: 见 AppScope.h 的不变量行
 *  线程:   接线位进程级（写入一次后只读）；登记发生在创建线程上
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：L9 作用域登记接线）
 *============================================================================*/
#include "App/Internal/AppScope.h"

#include <atomic>

#include "App/Internal/AppStore.h"

namespace {

/// 登记通道（接线位；未绑定 = 空指针 = 空操作）。
std::atomic<XgAppScopeRegisterFn>& registerFn() {
    static std::atomic<XgAppScopeRegisterFn> fn{nullptr};
    return fn;
}

/// 销毁适配器：把 L9 槽位销毁掉（句柄随之悬空）。
///
/// @note **自己取层内互斥量**：`XgI_AppStore_Destroy` 的前置条件是"调用方须已持有层内
///   互斥量"，而引擎是在**作用域退出的那一刻**回调本适配器的（此刻并不持锁）⇒ 适配器
///   必须自己加锁。层内锁是**递归**互斥量 ⇒ 与"调用方已持锁"的路径不冲突。
void appScopeDestroy(XgHandle h, void* user) {
    (void)user;
    XgI_App_Lock();
    (void)XgI_AppStore_Destroy(h);  /* 已销毁 ⇒ XG_STALE_HANDLE，容忍 */
    XgI_App_Unlock();
}

}  // namespace

void XgI_AppScope_SetRegisterFn(XgAppScopeRegisterFn fn) {
    registerFn().store(fn, std::memory_order_release);
}

XgStatus XgI_AppScope_Register(XgHandle h) {
    XgAppScopeRegisterFn fn = registerFn().load(std::memory_order_acquire);
    if (fn == nullptr) {
        return XG_OK;  /* 未绑定 ⇒ 空操作（无作用域 ⇒ 不登记） */
    }
    return fn(h, &appScopeDestroy, nullptr);
}
