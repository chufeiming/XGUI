/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Tray.cpp
 *  模块:   shell（L8 窗口外壳） / tray（系统托盘）
 *  职责:   Shell/Tray.h 全部导出：托盘能力协商、图标创建/销毁与属性设置
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **托盘是"可选服务"而非核心能力**（25 篇 §5、20 篇 Q3）：各平台托盘
 *      协议互不兼容，macOS 更是没有真正的系统托盘。故内核只提供**模型与能力
 *      协商**，具体协议由可选后端实现 ⇒ 未注册后端时：
 *        · `XgTray_AskSupported` 返回 false；
 *        · `XgTray_Create` 返回 XG_UNSUPPORTED（MILD），宿主据此隐藏入口。
 *      绝不返回"假成功"。
 *      **后端调用一律在锁外**：后端可能回调内核（自死锁）。顺序恒为：
 *      「取后端快照 → 改内核状态 → 调后端」。
 *
 *      **菜单是借用引用**：托盘挂接菜单期间，菜单对象必须保持有效；内核在
 *      `XgMenu_Destroy` 侧拒绝销毁被借用的菜单（XG_IN_USE），不让悬垂引用
 *      发生（Shell/Tray.h 的 @note 要求宿主先销毁托盘图标）。
 *
 *      **图像解码留给后端**：L2 的解码器与 L8 无依赖关系，后端返回
 *      XG_DRAW_IMAGE_DECODE / XG_DRAW_IMAGE_LIMIT 时原样上抛。
 *      **托盘图标也受弹出作用域约束**：在弹出作用域（上下文菜单的嵌套事件
 *      循环）内创建的托盘图标，弹出结束后**句柄失效**（世代号推进 ⇒
 *      XG_STALE_HANDLE），其**后端图标在锁外销毁**（不留系统托盘残影）——
 *      与菜单 / 菜单项走**同一条**失效通道（不另造机制）。
 *------------------------------------------------------------------------------
 *  依赖:   shell/tray、shell/internal/shellbackend、shell/internal/shellstore、
 *          shell/internal/shellmenumodel、core/mem、core/thread
 *  导出:   XgTray_AskSupported/Create/Destroy/SetIcon/SetTooltip/SetMenu
 *  不变量: 一个托盘图标在同一时刻至多挂一个菜单；托盘存活期间被借用的菜单
 *          不可销毁；弹出作用域内创建的托盘图标在弹出结束后句柄悬空
 *  线程:   thread-affine（托盘图标绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：系统托盘）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  **托盘图标纳入弹出作用域的失效登记**（复用菜单项的
 *                      世代号通道；限额前置预检 + 锁外销毁后端图标）
 *============================================================================*/
#include <string.h>

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellMenuModel.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Shell/Tray.h"

namespace {

/// 解析托盘槽位并校验线程亲和（调用方须已持有层内互斥量）。
XgStatus resolveTrayLocked(XgTrayIcon icon, XgShellSlot** out) {
    XgShellSlot* slot = nullptr;
    const XgStatus st = XgI_ShellStore_Resolve(icon, XG_SHELL_OBJ_TRAY, &slot);
    if (st != XG_OK) {
        return st;
    }
    const XgStatus affinity = XgThread_AssertAffinity(slot->affinity);
    if (affinity != XG_OK) {
        return affinity;
    }
    *out = slot;
    return XG_OK;
}

} // namespace

XgStatus XgTray_AskSupported(bool* supported) {
    if (supported == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgShellTrayBackend* backend = nullptr;
    void* user = nullptr;
    XgI_Shell_AskTrayBackend(&backend, &user);
    *supported = (backend != nullptr);
    return XG_OK;
}

XgStatus XgTray_Create(XgTrayIcon* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgShellTrayBackend* backend = nullptr;
    void* user = nullptr;
    XgI_Shell_AskTrayBackend(&backend, &user);
    if (backend == nullptr || backend->create == nullptr) {
        return XG_UNSUPPORTED;  /* 当前构建无托盘后端：如实报告 */
    }

    XgI_Shell_Lock();
    /* 限额前置：弹出期间的临时对象登记表已满 ⇒ 响亮失败（不分配、不半写状态） */
    if (XgI_ShellMenu_CheckPopupRoom(XG_SHELL_OBJ_TRAY) != XG_OK) {
        XgI_Shell_Unlock();
        return XG_OVERFLOW;
    }
    XgHandle handle = XG_HANDLE_NULL;
    XgStatus st = XgI_ShellStore_Create(XG_SHELL_OBJ_TRAY, &handle);
    if (st == XG_OK) {
        /* 登记进**弹出作用域**（若本线程有弹出在跑）⇒ 弹出结束后该图标失效。
         * ⚠ 登记与创建**同一临界区** ⇒ 不会"分配了却没登记"（漏登记＝静默失效
         *   通道破口）。 */
        XgI_ShellMenu_RegisterPopupCreated(handle, XG_SHELL_OBJ_TRAY);
    }
    XgI_Shell_Unlock();
    if (st != XG_OK) {
        return st;
    }

    void* backendIcon = nullptr;
    st = backend->create(user, handle, &backendIcon);
    if (st != XG_OK) {
        XgI_Shell_Lock();
        (void)XgI_ShellStore_Destroy(handle);
        XgI_Shell_Unlock();
        return st;
    }

    XgI_Shell_Lock();
    XgShellSlot* slot = nullptr;
    (void)XgI_ShellStore_Resolve(handle, XG_SHELL_OBJ_TRAY, &slot);
    slot->tray.backendIcon = backendIcon;
    XgI_Shell_Unlock();

    *out = handle;
    return XG_OK;
}

XgStatus XgTray_Destroy(XgTrayIcon icon) {
    XgI_Shell_Lock();
    XgShellSlot* slot = nullptr;
    XgStatus st = resolveTrayLocked(icon, &slot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }
    void* backendIcon = slot->tray.backendIcon;
    slot->tray.backendIcon = nullptr;
    XgI_Shell_Unlock();

    const XgShellTrayBackend* backend = nullptr;
    void* user = nullptr;
    XgI_Shell_AskTrayBackend(&backend, &user);
    if (backend != nullptr && backend->destroy != nullptr) {
        backend->destroy(user, backendIcon);
    }

    XgI_Shell_Lock();
    st = XgI_ShellStore_Destroy(icon);
    XgI_Shell_Unlock();
    return st;
}

XgStatus XgTray_SetIcon(XgTrayIcon icon, const char* imageRef) {
    if (imageRef == nullptr || imageRef[0] == '\0') {
        return XG_BAD_PARAM;
    }
    if (strlen(imageRef) > static_cast<size_t>(XG_SHELL_MAX_ICONREF_BYTES)) {
        return XG_RANGE;  /* 限额前置：不截断 */
    }
    XgI_Shell_Lock();
    XgShellSlot* slot = nullptr;
    XgStatus st = resolveTrayLocked(icon, &slot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }
    char* copy = nullptr;
    st = XgI_ShellStore_CopyText(imageRef, XG_SHELL_MAX_ICONREF_BYTES, &copy);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }
    XgMem_Free(slot->tray.imageRef);
    slot->tray.imageRef = copy;
    slot->tray.hasImage = true;
    void* backendIcon = slot->tray.backendIcon;
    XgI_Shell_Unlock();

    const XgShellTrayBackend* backend = nullptr;
    void* user = nullptr;
    XgI_Shell_AskTrayBackend(&backend, &user);
    if (backend != nullptr && backend->setIcon != nullptr) {
        return backend->setIcon(user, backendIcon, imageRef);
    }
    return XG_OK;
}

XgStatus XgTray_SetTooltip(XgTrayIcon icon, const char* tooltip) {
    if (tooltip != nullptr && strlen(tooltip) > static_cast<size_t>(XG_SHELL_MAX_TOOLTIP_BYTES)) {
        return XG_RANGE;
    }
    XgI_Shell_Lock();
    XgShellSlot* slot = nullptr;
    XgStatus st = resolveTrayLocked(icon, &slot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }
    char* copy = nullptr;
    if (tooltip != nullptr && tooltip[0] != '\0') {
        st = XgI_ShellStore_CopyText(tooltip, XG_SHELL_MAX_TOOLTIP_BYTES, &copy);
        if (st != XG_OK) {
            XgI_Shell_Unlock();
            return st;
        }
    }
    XgMem_Free(slot->tray.tooltip);
    slot->tray.tooltip = copy;
    slot->tray.hasTooltip = (copy != nullptr);
    void* backendIcon = slot->tray.backendIcon;
    XgI_Shell_Unlock();

    const XgShellTrayBackend* backend = nullptr;
    void* user = nullptr;
    XgI_Shell_AskTrayBackend(&backend, &user);
    if (backend != nullptr && backend->setTooltip != nullptr) {
        return backend->setTooltip(user, backendIcon, (copy != nullptr) ? copy : nullptr);
    }
    return XG_OK;
}

XgStatus XgTray_SetMenu(XgTrayIcon icon, XgMenu menu) {
    if (XgHandle_IsNull(menu)) {
        return XG_BAD_PARAM;
    }
    XgI_Shell_Lock();
    XgShellSlot* slot = nullptr;
    XgStatus st = resolveTrayLocked(icon, &slot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }
    XgShellSlot* menuSlot = nullptr;
    st = XgI_ShellStore_Resolve(menu, XG_SHELL_OBJ_MENU, &menuSlot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }
    const XgStatus affinity = XgThread_AssertAffinity(menuSlot->affinity);
    if (affinity != XG_OK) {
        XgI_Shell_Unlock();
        return affinity;
    }
    slot->tray.menu = menu;
    slot->tray.hasMenu = true;
    void* backendIcon = slot->tray.backendIcon;
    XgI_Shell_Unlock();

    const XgShellTrayBackend* backend = nullptr;
    void* user = nullptr;
    XgI_Shell_AskTrayBackend(&backend, &user);
    if (backend != nullptr && backend->setMenu != nullptr) {
        return backend->setMenu(user, backendIcon, menu);
    }
    return XG_OK;
}
