/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ShellBackend.cpp
 *  模块:   shell（L8 窗口外壳） / internal（可选服务后端注册实现）
 *  职责:   托盘/通知/菜单呈现/装饰能力的注册表读写
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **受控的全局可变状态（文件头登记的例外）**：后端注册表用**函数内
 *      static** 持有，由 L8 的层内互斥量保护——与 L0 对象表同性质。
 *
 *      **后端调用一律在锁外**：后端实现可能回调内核（重新进入 L8），若在
 *      锁内调用就是自死锁。故公共导出的顺序恒为：
 *      「取后端快照（加锁）→ 改内核状态（加锁）→ 调后端（**不加锁**）」。
 *
 *      **注册/注销的并发约束**：注册表假定在**初始化期或测试复位期**变更；
 *      运行期并发注销不在契约内（宿主不得在事件循环中途换后端）。
 *      **嵌套循环驱动者同样如此**：它在应用实例创建时注册一次，运行期不换。
 *------------------------------------------------------------------------------
 *  依赖:   shell/internal/shellbackend、shell/internal/shellstore
 *  导出:   XgI_Shell_SetTrayBackend 等注册/查询/复位接口
 *          （含 XgI_Shell_Set/AskNestedLoopProvider）
 *  不变量: 同一时刻每类后端至多注册一个；嵌套循环驱动者至多注册一个
 *  线程:   注册表加锁（进程级共享）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：可选服务后端注册）
 *      2026-10-24  rev2  **嵌套循环驱动者注册表迁入**（含复位：注册表随
 *                      `XgI_Shell_ResetAll()` 一并清空）
 *============================================================================*/
#include "Shell/Internal/ShellBackend.h"

#include "Shell/Internal/ShellStore.h"

namespace {

/* ── 进程级后端注册表（受控的全局可变状态：函数内 static + 层内互斥量） ── */
struct BackendRegistry {
    const XgShellTrayBackend*  tray        = nullptr;
    void*                       trayUser    = nullptr;
    const XgShellNotifyBackend* notify      = nullptr;
    void*                       notifyUser  = nullptr;
    XgShellMenuPresenterFn      presenter   = nullptr;
    void*                       presenterUser = nullptr;
    XgShellDecorProviderFn      decor       = nullptr;
    void*                       decorUser   = nullptr;
    XgShellNestedLoopFn         nestedLoop  = nullptr;
    void*                       nestedLoopUser = nullptr;
};

BackendRegistry& registry() {
    static BackendRegistry reg;
    return reg;
}

} // namespace

void XgI_Shell_SetTrayBackend(const XgShellTrayBackend* backend, void* user) {
    XgI_Shell_Lock();
    BackendRegistry& reg = registry();
    reg.tray = backend;
    reg.trayUser = user;
    XgI_Shell_Unlock();
}

void XgI_Shell_SetNotifyBackend(const XgShellNotifyBackend* backend, void* user) {
    XgI_Shell_Lock();
    BackendRegistry& reg = registry();
    reg.notify = backend;
    reg.notifyUser = user;
    XgI_Shell_Unlock();
}

void XgI_Shell_SetMenuPresenter(XgShellMenuPresenterFn presenter, void* user) {
    XgI_Shell_Lock();
    BackendRegistry& reg = registry();
    reg.presenter = presenter;
    reg.presenterUser = user;
    XgI_Shell_Unlock();
}

void XgI_Shell_SetDecorProvider(XgShellDecorProviderFn provider, void* user) {
    XgI_Shell_Lock();
    BackendRegistry& reg = registry();
    reg.decor = provider;
    reg.decorUser = user;
    XgI_Shell_Unlock();
}

void XgI_Shell_SetNestedLoopProvider(XgShellNestedLoopFn provider, void* user) {
    XgI_Shell_Lock();
    BackendRegistry& reg = registry();
    reg.nestedLoop = provider;
    reg.nestedLoopUser = user;
    XgI_Shell_Unlock();
}

void XgI_Shell_AskTrayBackend(const XgShellTrayBackend** out, void** user) {
    XgI_Shell_Lock();
    const BackendRegistry& reg = registry();
    if (out != nullptr) {
        *out = reg.tray;
    }
    if (user != nullptr) {
        *user = reg.trayUser;
    }
    XgI_Shell_Unlock();
}

void XgI_Shell_AskNotifyBackend(const XgShellNotifyBackend** out, void** user) {
    XgI_Shell_Lock();
    const BackendRegistry& reg = registry();
    if (out != nullptr) {
        *out = reg.notify;
    }
    if (user != nullptr) {
        *user = reg.notifyUser;
    }
    XgI_Shell_Unlock();
}

void XgI_Shell_AskMenuPresenter(XgShellMenuPresenterFn* presenter, void** user) {
    XgI_Shell_Lock();
    const BackendRegistry& reg = registry();
    if (presenter != nullptr) {
        *presenter = reg.presenter;
    }
    if (user != nullptr) {
        *user = reg.presenterUser;
    }
    XgI_Shell_Unlock();
}

void XgI_Shell_AskDecorProvider(XgShellDecorProviderFn* provider, void** user) {
    XgI_Shell_Lock();
    const BackendRegistry& reg = registry();
    if (provider != nullptr) {
        *provider = reg.decor;
    }
    if (user != nullptr) {
        *user = reg.decorUser;
    }
    XgI_Shell_Unlock();
}

void XgI_Shell_AskNestedLoopProvider(XgShellNestedLoopFn* provider, void** user) {
    XgI_Shell_Lock();
    const BackendRegistry& reg = registry();
    if (provider != nullptr) {
        *provider = reg.nestedLoop;
    }
    if (user != nullptr) {
        *user = reg.nestedLoopUser;
    }
    XgI_Shell_Unlock();
}

void XgI_Shell_ResetBackends(void) {
    XgI_Shell_Lock();
    BackendRegistry& reg = registry();
    reg.tray = nullptr;
    reg.trayUser = nullptr;
    reg.notify = nullptr;
    reg.notifyUser = nullptr;
    reg.presenter = nullptr;
    reg.presenterUser = nullptr;
    reg.decor = nullptr;
    reg.decorUser = nullptr;
    reg.nestedLoop = nullptr;
    reg.nestedLoopUser = nullptr;
    XgI_Shell_Unlock();
}
