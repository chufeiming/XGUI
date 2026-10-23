/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Menu.cpp
 *  模块:   shell（L8 窗口外壳） / menu（窗口菜单模型）
 *  职责:   Shell/Menu.h 全部导出：菜单模型、菜单项、快捷键、状态回调与上下文弹出
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **命名域**：本文件是 **L8 窗口菜单模型**（`XgMenu` / `XgMenuItem` /
 *      `XgMenu_*` / `XG_MENU_ITEM_*`）。L7 的**控件级菜单**是 `XgMenuWidget` /
 *      `XgMenuEntry` / `XgMenuWidget_*`（在 Widget/Menu.h）。二者不撞名、
 *      不互相转换、互不依赖：L8 描述"窗口菜单（菜单栏/系统菜单/窗口命令）"，
 *      L7 描述"挂在控件或弹出层上的命令菜单"。
 *      **模型与呈现分离**（Menu.h 文件头）：本文件只管**模型**（项树、标识、
 *      标签、快捷键、状态查询回调）。呈现（内核弹出窗口 / 平台原生菜单）由
 *      注册的呈现者（`XgI_Shell_SetMenuPresenter`）负责；未注册呈现者时
 *      `XgMenu_ShowContext` 返回 XG_UNSUPPORTED（MILD），而不是假装弹出了。
 *
 *      **状态用回调而不是字段**：原生菜单由平台在**显示时**实时拉取状态，
 *      内核无法推送 ⇒ 菜单项存 `XgMenuStateFn` 回调。
 *      **快捷键只登记不注册**：快捷键需注册到**平台**（窗口不聚焦时也要生效），
 *      而 L1 的全局快捷键注册面尚不存在 ⇒ 本层只保存声明，由平台集成读取后
 *      注册（**契约缺口**，见交付报告）。
 *
 *      **项树是侵入式双向链**（与 L7 一致）：摘除 O(1)、父链与子链永远一致；
 *      遍历一律**迭代**（禁递归：树深不可控 ⇒ 栈溢出）。
 *------------------------------------------------------------------------------
 *  依赖:   shell/menu、shell/internal/shellstore、shell/internal/shellpolicy、
 *          shell/internal/shellbackend、shell/internal/shellmenumodel、
 *          core/mem、core/thread
 *  导出:   XgMenu_Create/Destroy/AddItem/SetLabel/SetShortcut/
 *          SetStateCallback/ShowContext/FindById
 *  不变量: 菜单项标识在单个菜单内唯一；菜单项父子关系无环且深度受限；
 *          父链与子链双向一致；托盘挂接期间菜单不可销毁
 *  线程:   thread-affine（菜单绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：窗口菜单模型）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include <string.h>

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellMenuModel.h"
#include "Shell/Internal/ShellPolicy.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Shell/Menu.h"

namespace {

/// 解析菜单槽位并校验线程亲和（调用方须已持有层内互斥量）。
XgStatus resolveMenuLocked(XgMenu menu, XgShellSlot** out) {
    XgShellSlot* slot = nullptr;
    const XgStatus st = XgI_ShellStore_Resolve(menu, XG_SHELL_OBJ_MENU, &slot);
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

/// 解析菜单项槽位并校验线程亲和（调用方须已持有层内互斥量）。
XgStatus resolveItemLocked(XgMenuItem item, XgShellSlot** out) {
    XgShellSlot* slot = nullptr;
    const XgStatus st = XgI_ShellStore_Resolve(item, XG_SHELL_OBJ_MENU_ITEM, &slot);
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

/// 把新项挂到父项（或根级链）尾部（侵入式双向链）。
void linkItem(XgShellSlot* menuSlot, XgShellSlot* itemSlot, XgShellSlot* parentSlot,
              XgMenuItem itemHandle) {
    const XgMenuItem prev = (parentSlot != nullptr) ? parentSlot->item.lastChild
                                                    : menuSlot->menu.lastRoot;
    itemSlot->item.prevSibling = prev;
    itemSlot->item.nextSibling = XG_HANDLE_NULL;
    if (prev != XG_HANDLE_NULL) {
        XgShellSlot* prevSlot = nullptr;
        if (XgI_ShellStore_Resolve(prev, XG_SHELL_OBJ_MENU_ITEM, &prevSlot) == XG_OK) {
            prevSlot->item.nextSibling = itemHandle;
        }
    } else if (parentSlot != nullptr) {
        parentSlot->item.firstChild = itemHandle;
    } else {
        menuSlot->menu.firstRoot = itemHandle;
    }
    if (parentSlot != nullptr) {
        parentSlot->item.lastChild = itemHandle;
    } else {
        menuSlot->menu.lastRoot = itemHandle;
    }
}

/// 从父项（或根级链）摘除（父链与子链**同时**更新）。
void unlinkItem(XgShellSlot* menuSlot, XgShellSlot* itemSlot) {
    const XgMenuItem prev = itemSlot->item.prevSibling;
    const XgMenuItem next = itemSlot->item.nextSibling;
    XgShellSlot* parentSlot = nullptr;
    if (itemSlot->item.parent != XG_HANDLE_NULL) {
        (void)XgI_ShellStore_Resolve(itemSlot->item.parent, XG_SHELL_OBJ_MENU_ITEM, &parentSlot);
    }
    if (prev != XG_HANDLE_NULL) {
        XgShellSlot* prevSlot = nullptr;
        if (XgI_ShellStore_Resolve(prev, XG_SHELL_OBJ_MENU_ITEM, &prevSlot) == XG_OK) {
            prevSlot->item.nextSibling = next;
        }
    } else if (parentSlot != nullptr) {
        parentSlot->item.firstChild = next;
    } else {
        menuSlot->menu.firstRoot = next;
    }
    if (next != XG_HANDLE_NULL) {
        XgShellSlot* nextSlot = nullptr;
        if (XgI_ShellStore_Resolve(next, XG_SHELL_OBJ_MENU_ITEM, &nextSlot) == XG_OK) {
            nextSlot->item.prevSibling = prev;
        }
    } else if (parentSlot != nullptr) {
        parentSlot->item.lastChild = prev;
    } else {
        menuSlot->menu.lastRoot = prev;
    }
}

/// 该菜单是否被某个托盘图标借用（借用引用不得悬垂）。
bool menuIsBorrowedByTray(XgMenu menu) {
    const uint32_t total = XgI_ShellStore_CountKind(XG_SHELL_OBJ_TRAY);
    for (uint32_t i = 0; i < total; ++i) {
        XgShellSlot* tray = nullptr;
        if (XgI_ShellStore_At(XG_SHELL_OBJ_TRAY, i, &tray) != XG_OK) {
            continue;
        }
        if (tray->tray.hasMenu && tray->tray.menu == menu) {
            return true;
        }
    }
    return false;
}

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 菜单生命周期
 * ─────────────────────────────────────────────────────────────────────────── */
XgStatus XgMenu_Create(XgMenu* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_Shell_Lock();
    XgHandle handle = XG_HANDLE_NULL;
    const XgStatus st = XgI_ShellStore_Create(XG_SHELL_OBJ_MENU, &handle);
    XgI_Shell_Unlock();
    if (st != XG_OK) {
        return st;
    }
    *out = handle;
    return XG_OK;
}

XgStatus XgMenu_Destroy(XgMenu menu) {
    XgI_Shell_Lock();
    XgShellSlot* menuSlot = nullptr;
    XgStatus st = resolveMenuLocked(menu, &menuSlot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }

    /* 托盘挂接期间菜单必须保持有效（借用引用不得悬垂） */
    if (menuIsBorrowedByTray(menu)) {
        XgI_Shell_Unlock();
        return XG_IN_USE;
    }

    /* 迭代释放项树（后序：先子后父；**不递归**） */
    XgMenuItem cur = menuSlot->menu.firstRoot;
    while (cur != XG_HANDLE_NULL) {
        XgShellSlot* slot = nullptr;
        if (XgI_ShellStore_Resolve(cur, XG_SHELL_OBJ_MENU_ITEM, &slot) != XG_OK) {
            break;
        }
        if (slot->item.firstChild != XG_HANDLE_NULL) {
            cur = slot->item.firstChild;
            continue;
        }
        const XgMenuItem next = slot->item.nextSibling;
        const XgMenuItem parent = slot->item.parent;
        unlinkItem(menuSlot, slot);
        (void)XgI_ShellStore_Destroy(cur);
        if (next != XG_HANDLE_NULL) {
            cur = next;
        } else {
            cur = parent;
        }
    }
    menuSlot->menu.firstRoot = XG_HANDLE_NULL;
    menuSlot->menu.lastRoot = XG_HANDLE_NULL;
    menuSlot->menu.itemCount = 0u;
    menuSlot->menu.rootCount = 0u;

    st = XgI_ShellStore_Destroy(menu);
    XgI_Shell_Unlock();
    return st;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 菜单项
 * ─────────────────────────────────────────────────────────────────────────── */
XgStatus XgMenu_AddItem(XgMenu menu, XgMenuItem parent, XgMenuItemId id,
                        const char* label, XgMenuItem* item) {
    if (item == nullptr) {
        return XG_BAD_PARAM;
    }
    if (label == nullptr || label[0] == '\0') {
        return XG_BAD_PARAM;
    }
    if (strlen(label) > static_cast<size_t>(XG_SHELL_MAX_LABEL_BYTES)) {
        return XG_RANGE;  /* 限额前置：不截断 */
    }

    XgI_Shell_Lock();
    XgShellSlot* menuSlot = nullptr;
    XgStatus st = resolveMenuLocked(menu, &menuSlot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }

    XgShellSlot* parentSlot = nullptr;
    uint32_t depth = 1u;
    if (parent != XG_HANDLE_NULL) {
        st = resolveItemLocked(parent, &parentSlot);
        if (st != XG_OK) {
            XgI_Shell_Unlock();
            return st;
        }
        if (parentSlot->item.owner != menu) {
            XgI_Shell_Unlock();
            return XG_BAD_PARAM;  /* 父项不属于本菜单 */
        }
        depth = parentSlot->item.depth + 1u;
        if (depth > XG_SHELL_MAX_MENU_DEPTH) {
            XgI_Shell_Unlock();
            return XG_OVERFLOW;
        }
    }

    if (XgI_ShellMenu_FindById(menu, id) != XG_HANDLE_NULL) {
        XgI_Shell_Unlock();
        return XG_ALREADY_EXISTS;
    }
    if (menuSlot->menu.itemCount >= XG_SHELL_MAX_ITEMS_PER_MENU) {
        XgI_Shell_Unlock();
        return XG_OVERFLOW;
    }

    char* labelCopy = nullptr;
    st = XgI_ShellStore_CopyText(label, XG_SHELL_MAX_LABEL_BYTES, &labelCopy);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }

    XgHandle itemHandle = XG_HANDLE_NULL;
    st = XgI_ShellStore_Create(XG_SHELL_OBJ_MENU_ITEM, &itemHandle);
    if (st != XG_OK) {
        XgMem_Free(labelCopy);
        XgI_Shell_Unlock();
        return st;
    }
    XgShellSlot* itemSlot = nullptr;
    (void)XgI_ShellStore_Resolve(itemHandle, XG_SHELL_OBJ_MENU_ITEM, &itemSlot);

    itemSlot->item.id = id;
    itemSlot->item.label = labelCopy;
    itemSlot->item.keyCode = 0u;
    itemSlot->item.mods = 0u;
    itemSlot->item.stateFn = nullptr;
    itemSlot->item.stateUser = nullptr;
    itemSlot->item.parent = (parentSlot != nullptr) ? parent : XG_HANDLE_NULL;
    itemSlot->item.firstChild = XG_HANDLE_NULL;
    itemSlot->item.lastChild = XG_HANDLE_NULL;
    itemSlot->item.prevSibling = XG_HANDLE_NULL;
    itemSlot->item.nextSibling = XG_HANDLE_NULL;
    itemSlot->item.owner = menu;
    itemSlot->item.depth = depth;
    itemSlot->item.hasShortcut = false;

    linkItem(menuSlot, itemSlot, parentSlot, itemHandle);
    menuSlot->menu.itemCount += 1u;
    if (parentSlot == nullptr) {
        menuSlot->menu.rootCount += 1u;
    }

    *item = itemHandle;
    XgI_Shell_Unlock();
    return XG_OK;
}

XgStatus XgMenu_SetLabel(XgMenuItem item, const char* label) {
    if (label == nullptr || label[0] == '\0') {
        return XG_BAD_PARAM;
    }
    if (strlen(label) > static_cast<size_t>(XG_SHELL_MAX_LABEL_BYTES)) {
        return XG_RANGE;
    }
    XgI_Shell_Lock();
    XgShellSlot* slot = nullptr;
    XgStatus st = resolveItemLocked(item, &slot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }
    char* copy = nullptr;
    st = XgI_ShellStore_CopyText(label, XG_SHELL_MAX_LABEL_BYTES, &copy);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }
    XgMem_Free(slot->item.label);
    slot->item.label = copy;
    XgI_Shell_Unlock();
    return XG_OK;
}

XgStatus XgMenu_SetShortcut(XgMenuItem item, uint32_t keyCode, uint32_t mods) {
    XgI_Shell_Lock();
    XgShellSlot* slot = nullptr;
    const XgStatus st = resolveItemLocked(item, &slot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }
    slot->item.keyCode = keyCode;
    slot->item.mods = mods;
    slot->item.hasShortcut = (keyCode != 0u);
    XgI_Shell_Unlock();
    return XG_OK;
}

XgStatus XgMenu_SetStateCallback(XgMenuItem item, XgMenuStateFn fn, void* user) {
    XgI_Shell_Lock();
    XgShellSlot* slot = nullptr;
    const XgStatus st = resolveItemLocked(item, &slot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }
    slot->item.stateFn = fn;
    slot->item.stateUser = user;
    XgI_Shell_Unlock();
    return XG_OK;
}

XgStatus XgMenu_FindById(XgMenu menu, XgMenuItemId id, XgMenuItem* item) {
    if (item == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_Shell_Lock();
    XgShellSlot* menuSlot = nullptr;
    const XgStatus st = resolveMenuLocked(menu, &menuSlot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }
    const XgMenuItem found = XgI_ShellMenu_FindById(menu, id);
    XgI_Shell_Unlock();
    if (found == XG_HANDLE_NULL) {
        return XG_NOT_FOUND;
    }
    *item = found;
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 上下文弹出（模型 → 呈现）
 * ─────────────────────────────────────────────────────────────────────────── */
XgStatus XgMenu_ShowContext(XgMenu menu, XgWindow parent, int32_t x, int32_t y) {
    if (XgHandle_IsNull(menu)) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_IsNull(parent)) {
        return XG_BAD_PARAM;
    }

    XgI_Shell_Lock();
    XgShellSlot* menuSlot = nullptr;
    XgStatus st = resolveMenuLocked(menu, &menuSlot);
    if (st != XG_OK) {
        XgI_Shell_Unlock();
        return st;
    }
    XgShellWindowPolicy* policy = nullptr;
    st = XgI_ShellPolicy_ResolveWindow(parent, &policy);
    XgI_Shell_Unlock();
    if (st != XG_OK) {
        return st;
    }

    /* 呈现者在**锁外**调用：呈现者可能回调内核（自死锁） */
    XgShellMenuPresenterFn presenter = nullptr;
    void* user = nullptr;
    XgI_Shell_AskMenuPresenter(&presenter, &user);
    if (presenter == nullptr) {
        return XG_UNSUPPORTED;  /* 无呈现通道：如实报告，不假装弹出 */
    }
    return presenter(user, menu, parent, x, y);
}
