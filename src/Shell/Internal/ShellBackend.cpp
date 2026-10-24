/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ShellBackend.cpp
 *  模块:   shell（L8 窗口外壳） / internal（可选服务后端注册实现）
 *  职责:   托盘/通知/菜单呈现/装饰能力的注册表读写 ＋ 公共注入面转调
 *           ＋ 作用域引擎接线位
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
 *      **作用域接线位**用原子读写（不是互斥量）：它只是"往哪个引擎接线"的
 *      指针，**不承载状态** ⇒ 作用域的权威状态永远只有 L0 引擎那一份。
 *------------------------------------------------------------------------------
 *  依赖:   shell/internal/shellbackend、shell/internal/shellstore、core/scope
 *  导出:   XgI_Shell_SetTrayBackend 等注册/查询/复位接口
 *          （含 XgI_Shell_Set/AskNestedLoopProvider、XgI_ShellScope_*）
 *          XgMenu_SetPresenter、XgMenu_SetNestedLoopProvider（公共注入面）
 *  不变量: 同一时刻每类后端至多注册一个；嵌套循环驱动者至多注册一个
 *  线程:   注册表加锁（进程级共享）；作用域接线位原子读写
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：可选服务后端注册）
 *      2026-10-24  rev2  **嵌套循环驱动者注册表迁入**（含复位：注册表随
 *                      `XgI_Shell_ResetAll()` 一并清空）
 *      2026-10-24  rev3  **公共注入面接线**（批次 7）：实现
 *                      `XgMenu_SetPresenter` / `XgMenu_SetNestedLoopProvider`
 *                      （转调层内注册表；`structSize` 按**范围**判定；`fn==NULL`
 *                      ⇒ 注销）＋ 新增**作用域引擎接线位**（未绑定 ⇒ 公共面）
 *============================================================================*/
#include "Shell/Internal/ShellBackend.h"

#include <atomic>

#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Scope.h"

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

/* ── 作用域引擎接线位（**不承载状态**：只决定"往哪个引擎接线"） ───────────── */

std::atomic<XgShellScopePushFn>& scopePushFn() {
    static std::atomic<XgShellScopePushFn> fn{nullptr};
    return fn;
}

std::atomic<XgShellScopePopFn>& scopePopFn() {
    static std::atomic<XgShellScopePopFn> fn{nullptr};
    return fn;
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
    /* 作用域接线位复位 ⇒ 回到**公共面**默认接线（未绑定）。 */
    scopePushFn().store(nullptr, std::memory_order_release);
    scopePopFn().store(nullptr, std::memory_order_release);
}

/* ───────────────────────────────────────────────────────────────────────────
 * 作用域引擎接线位（跨层接缝 = 公共面 `XGUI/Core/Scope.h`）
 * ─────────────────────────────────────────────────────────────────────────── */

void XgI_ShellScope_SetFns(XgShellScopePushFn push, XgShellScopePopFn pop) {
    scopePushFn().store(push, std::memory_order_release);
    scopePopFn().store(pop, std::memory_order_release);
}

XgStatus XgI_ShellScope_Push(XgScopeEpoch* out) {
    const XgShellScopePushFn fn = scopePushFn().load(std::memory_order_acquire);
    if (fn != nullptr) {
        return fn(out);
    }
    /* 未绑定 ⇒ 走**公共面**（L8 唯一合法的跨层接缝）⇒ Core 侧公共面落地后
       自动生效；本层不复制作用域状态（唯一事实源）。 */
    return XgScope_Push(out);
}

XgStatus XgI_ShellScope_Pop(void) {
    const XgShellScopePopFn fn = scopePopFn().load(std::memory_order_acquire);
    if (fn != nullptr) {
        return fn();
    }
    return XgScope_Pop();
}

/* ───────────────────────────────────────────────────────────────────────────
 * 公共注入面（`XGUI/Shell/Backend.h`；批次 7 冻结）
 *
 * **转调层内注册表即可**：层内类型是公共面的**别名** ⇒ 无适配器、无两套状态。
 * -------------------------------------------------------------------------- */

XgStatus XgMenu_SetPresenter(const XgMenuPresenterDesc* desc) {
    if (desc == nullptr) {
        return XG_BAD_PARAM;  /* 失败不写出参（本导出无出参） */
    }
    /* `structSize` 按**范围**判定：小于内核已知字段长度 ⇒ 拒收；更大 ⇒ 尾部是
       宿主新增的字段、内核忽略（向前兼容）。 */
    if (desc->structSize < static_cast<uint32_t>(sizeof(XgMenuPresenterDesc))) {
        return XG_BAD_PARAM;
    }
    /* `fn == NULL` ⇒ **注销**（不是错误）。 */
    XgI_Shell_SetMenuPresenter(desc->fn, (desc->fn != nullptr) ? desc->user : nullptr);
    return XG_OK;
}

XgStatus XgMenu_SetNestedLoopProvider(const XgMenuNestedLoopDesc* desc) {
    if (desc == nullptr) {
        return XG_BAD_PARAM;  /* 失败不写出参（本导出无出参） */
    }
    if (desc->structSize < static_cast<uint32_t>(sizeof(XgMenuNestedLoopDesc))) {
        return XG_BAD_PARAM;
    }
    XgI_Shell_SetNestedLoopProvider(desc->fn, (desc->fn != nullptr) ? desc->user : nullptr);
    return XG_OK;
}
