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
 *      **弹出进入嵌套事件循环**（25 篇 §4.4 / 10 篇 §4.2）：`XgMenu_ShowContext`
 *      压入一层**弹出作用域**（嵌套深度上限 8，超限 XG_OVERFLOW；作用域**按线程
 *      私有**，跨线程互不串扰），并调用
 *      **注入的**嵌套循环驱动者（`XgI_Shell_SetNestedLoopProvider`，注册表在
 *      ShellBackend.h 一族）进入嵌套循环——**L8 不能向上依赖 L9**（依赖只允许
 *      向下）⇒ 只能注入；作用域退出时**弹出期间创建的临时对象全部失效**
 *      （菜单 / 菜单项 / **托盘图标**；世代号推进 ⇒ 句柄悬空）。
 *      **弹出另接一层跨层作用域代号**（`XgScope_Push`/`XgScope_Pop`；公共面
 *      `XGUI/Core/Scope.h`，接线位在 ShellBackend.h 一族）：弹出期间在**别的层**
 *      创建并登记进作用域的对象，也在弹出结束时失效 ⇒ 跨层失效与层内失效走同一条
 *      通道。**压入失败 ⇒ 弹出不开始**（如实上抛）；**弹出必须在 L8 互斥量之外**
 *      （销毁回调会取层内锁 ⇒ 持锁即自死锁）。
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
 *          core/mem、core/scope、core/thread
 *  导出:   XgMenu_Create/Destroy/AddItem/SetLabel/SetShortcut/
 *          SetStateCallback/ShowContext/FindById、
 *          XgI_ShellMenu_CheckPopupRoom/RegisterPopupCreated/AskHandleValid
 *  不变量: 菜单项标识在单个菜单内唯一；菜单项父子关系无环且深度受限；
 *          父链与子链双向一致；托盘挂接期间菜单不可销毁；
 *          弹出嵌套深度 <= 8；弹出期间创建的临时对象（菜单 / 菜单项 / 托盘图标）
 *          在弹出结束后句柄悬空
 *  线程:   thread-affine（菜单绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：窗口菜单模型）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-23  rev3  **上下文菜单进入嵌套事件循环**（25 篇 §4.4）：弹出作用域
 *                      （深度上限 8，超限 XG_OVERFLOW）＋ 注入式嵌套循环驱动者
 *                      ＋ 弹出期间创建的临时对象在弹出结束后失效（世代号校验）
 *      2026-10-24  rev4  **驱动者注册表迁往 ShellBackend.h**（后端注册表一族 ⇒
 *                      纳入 `XgI_Shell_ResetAll()` 复位范围）；**托盘图标纳入
 *                      弹出作用域的失效登记**（后端图标在**锁外**销毁）
 *      2026-10-24  rev5  **弹出接跨层作用域代号**（`XgScope_Push`/`XgScope_Pop`）：
 *                      弹出前压入、返回期弹出（RAII ⇒ 任何返回路径都配平）、
 *                      **弹出在 L8 互斥量之外**（销毁回调会取层内锁）
 *============================================================================*/
#include <string.h>

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellMenuModel.h"
#include "Shell/Internal/ShellPolicy.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Scope.h"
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

/* ── 弹出作用域（嵌套事件循环的层内状态） ────────────────────────────────── */

/** 弹出嵌套深度上限（10 篇 §4.2：嵌套深度有上限，防递归嵌套栈溢出）。
 *
 *  与 L9 事件循环的嵌套上限（`XG_APP_LOOP_MAX_NEST_DEPTH` = 8）、L8 模态栈
 *  上限（`XG_SHELL_MODAL_MAX_DEPTH` = 8）**同值** ⇒ 三处口径一致。
 */
#define XG_SHELL_MAX_POPUP_DEPTH 8u

/** 弹出期间可登记的临时对象数上限（12 篇 §2：限额前置，超限响亮失败）。 */
#define XG_SHELL_MAX_POPUP_OBJECTS 1024u

/** 同时弹出的线程数上限（弹出作用域是**线程私有**的：跨线程互不干扰）。 */
#define XG_SHELL_MAX_POPUP_THREADS 8u

/** 单线程一条弹出链上可创建的**托盘图标**数上限。
 *
 *  @note **为什么单独设限**：托盘图标出作用域时要**在锁外**销毁后端图标 ⇒
 *        需要一块"待销毁后端句柄"的定长缓冲（后端调用不得持锁：后端可能回调
 *        内核 ⇒ 自死锁）。定长缓冲 ⇒ 必须有**前置限额**兜底（限额前置，
 *        12 篇 §2）⇒ 缓冲**结构上**够用，不会静默漏销毁。
 */
#define XG_SHELL_MAX_POPUP_TRAYS 32u

/// 弹出期间创建的对象的登记项（句柄 + 种类 + 登记它的那一层作用域深度）。
struct PopupCreated {
    XgHandle  handle;     ///< 对象句柄（销毁后世代号推进 ⇒ 句柄悬空）
    XgThreadId owner;     ///< 创建它的线程（弹出作用域是线程私有的）
    uint8_t   kind;       ///< XgShellObjKind
    uint8_t   scopeDepth; ///< 登记它的那一层弹出作用域的深度（1 = 最外层弹出）
};

/// 弹出作用域的**线程记录**：同一线程的弹出共享深度，跨线程互不干扰。
struct PopupThreadScope {
    XgThreadId thread;  ///< 归属线程（XG_THREAD_INVALID = 空槽）
    uint32_t   depth;   ///< 该线程当前的弹出嵌套深度
    uint32_t   trayCount; ///< 该线程本条弹出链上已登记的托盘图标数
};

/// 弹出作用域状态（进程级；受层内互斥量保护）。
struct PopupState {
    PopupThreadScope threads[XG_SHELL_MAX_POPUP_THREADS]; ///< 线程记录
    uint32_t    createdCount;                             ///< 已登记的临时对象数
    PopupCreated created[XG_SHELL_MAX_POPUP_OBJECTS];      ///< 登记表
};

PopupState& popupState() {
    static PopupState state = {};
    return state;
}

/// 查当前线程的弹出作用域记录（**不**开槽；没有则返回 NULL）。
PopupThreadScope* findPopupThreadScopeLocked() {
    PopupState& state = popupState();
    const XgThreadId current = XgThread_Current();
    for (uint32_t i = 0; i < XG_SHELL_MAX_POPUP_THREADS; ++i) {
        if (state.threads[i].thread == current) {
            return &state.threads[i];
        }
    }
    return nullptr;
}

/// 取当前线程的弹出作用域记录（没有则开一个；**线程数超限**返回 NULL）。
///
/// @note **为什么按线程分**：弹出作用域是**线程私有**的——两个线程各自弹出
///       菜单时，深度与"弹出期间创建的对象"不得互相串（否则一方出作用域会
///       把另一方的对象失效掉）。
PopupThreadScope* popupThreadScopeLocked() {
    PopupState& state = popupState();
    PopupThreadScope* found = findPopupThreadScopeLocked();
    if (found != nullptr) {
        return found;
    }
    const XgThreadId current = XgThread_Current();
    for (uint32_t i = 0; i < XG_SHELL_MAX_POPUP_THREADS; ++i) {
        if (state.threads[i].thread == XG_THREAD_INVALID) {
            state.threads[i].thread = current;
            state.threads[i].depth = 0u;
            state.threads[i].trayCount = 0u;
            return &state.threads[i];
        }
    }
    return nullptr;  /* 同时弹出的线程数超限 */
}

/// 弹出登记表的容量预检（**限额前置**：检查在分配之前）。
///
/// @note **托盘另受一条限额**：单线程一条弹出链上的托盘图标数上限
///       （XG_SHELL_MAX_POPUP_TRAYS）——它保证"待销毁后端句柄"那块定长缓冲
///       结构上够用（否则后端图标会静默漏销毁）。
bool popupRegistryHasRoomLocked(XgShellObjKind kind) {
    const PopupState& state = popupState();
    const PopupThreadScope* scope = findPopupThreadScopeLocked();
    if (scope == nullptr || scope->depth == 0u) {
        return true;  /* 本线程没有弹出在跑 ⇒ 无需登记 */
    }
    if (state.createdCount >= XG_SHELL_MAX_POPUP_OBJECTS) {
        return false;
    }
    if (kind == XG_SHELL_OBJ_TRAY && scope->trayCount >= XG_SHELL_MAX_POPUP_TRAYS) {
        return false;
    }
    return true;
}

/// 登记一个"弹出期间创建"的临时对象（调用方须已持有层内互斥量）。
void registerPopupCreatedLocked(XgHandle handle, XgShellObjKind kind) {
    PopupState& state = popupState();
    PopupThreadScope* scope = popupThreadScopeLocked();
    if (scope == nullptr || scope->depth == 0u ||
        state.createdCount >= XG_SHELL_MAX_POPUP_OBJECTS) {
        return;  /* 没有弹出在跑，或登记表已满（创建路径已先做过预检） */
    }
    PopupCreated& entry = state.created[state.createdCount];
    entry.handle = handle;
    entry.owner = XgThread_Current();
    entry.kind = static_cast<uint8_t>(kind);
    entry.scopeDepth = static_cast<uint8_t>(scope->depth);
    state.createdCount += 1u;
    if (kind == XG_SHELL_OBJ_TRAY) {
        scope->trayCount += 1u;
    }
}

/// 压入一层弹出作用域（**嵌套深度上限 8**：超限**响亮失败**，不静默降级）。
/// @param[out] depth 压入后的深度（>= 1）。
/// @return XG_OK 成功；XG_OVERFLOW 深度已达上限或同时弹出的线程数超限。
XgStatus pushPopupScopeLocked(uint32_t* depth) {
    PopupThreadScope* scope = popupThreadScopeLocked();
    if (scope == nullptr) {
        return XG_OVERFLOW;  /* 同时弹出的线程数超限 */
    }
    if (scope->depth == 0u) {
        /* 本线程的最外层弹出开始 ⇒ 本线程的旧登记作废 */
        PopupState& state = popupState();
        uint32_t keep = 0u;
        for (uint32_t i = 0; i < state.createdCount; ++i) {
            if (state.created[i].owner != scope->thread) {
                state.created[keep] = state.created[i];
                keep += 1u;
            }
        }
        state.createdCount = keep;
    }
    if (scope->depth >= XG_SHELL_MAX_POPUP_DEPTH) {
        return XG_OVERFLOW;
    }
    scope->depth += 1u;
    *depth = scope->depth;
    return XG_OK;
}

/// 销毁菜单的项树与菜单槽位（**迭代**：树深不可控 ⇒ 禁递归）。
/// @param[in] menu     菜单句柄。
/// @param[in] menuSlot 菜单槽位（调用方须已持有层内互斥量）。
void destroyMenuTreeLocked(XgMenu menu, XgShellSlot* menuSlot) {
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
    (void)XgI_ShellStore_Destroy(menu);
}

/// 清理托盘对被销毁菜单的借用（借用引用不得悬垂）。
void releaseTrayBorrowsLocked(XgMenu menu) {
    const uint32_t total = XgI_ShellStore_CountKind(XG_SHELL_OBJ_TRAY);
    for (uint32_t i = 0; i < total; ++i) {
        XgShellSlot* tray = nullptr;
        if (XgI_ShellStore_At(XG_SHELL_OBJ_TRAY, i, &tray) != XG_OK) {
            continue;
        }
        if (tray->tray.hasMenu && tray->tray.menu == menu) {
            tray->tray.hasMenu = false;
            tray->tray.menu = XG_HANDLE_NULL;
        }
    }
}

/// 失效一个菜单项（从父链摘除 + 销毁槽位 ⇒ 句柄悬空）。
void destroyItemLocked(XgMenuItem item) {
    XgShellSlot* itemSlot = nullptr;
    if (XgI_ShellStore_Resolve(item, XG_SHELL_OBJ_MENU_ITEM, &itemSlot) != XG_OK) {
        return;  /* 已随菜单销毁 ⇒ 无需再处理 */
    }
    XgShellSlot* ownerSlot = nullptr;
    if (XgI_ShellStore_Resolve(itemSlot->item.owner, XG_SHELL_OBJ_MENU, &ownerSlot) == XG_OK) {
        unlinkItem(ownerSlot, itemSlot);
        if (ownerSlot->menu.itemCount > 0u) {
            ownerSlot->menu.itemCount -= 1u;
        }
        if (itemSlot->item.parent == XG_HANDLE_NULL && ownerSlot->menu.rootCount > 0u) {
            ownerSlot->menu.rootCount -= 1u;
        }
    }
    (void)XgI_ShellStore_Destroy(item);
}

/// 弹出一层弹出作用域：**本层创建的临时对象全部失效**（世代号推进 ⇒ 悬空）。
///
/// @note 失效用**既有**的句柄机制（销毁 ⇒ 世代号不匹配 ⇒ XG_STALE_HANDLE），
///       不另造一套"失效标记"。
/// @note **只失效本线程本层创建的对象**：别的线程的弹出作用域不受影响。
/// @param[out] trayIcons 本层托盘图标的**后端句柄**（须在**锁外**销毁）。
/// @param[out] trayCount 托盘后端句柄的个数（<= XG_SHELL_MAX_POPUP_TRAYS）。
void popPopupScopeLocked(void* trayIcons[], uint32_t* trayCount) {
    PopupState& state = popupState();
    PopupThreadScope* scope = findPopupThreadScopeLocked();
    *trayCount = 0u;
    if (scope == nullptr || scope->depth == 0u) {
        return;
    }
    const XgThreadId owner = scope->thread;
    const uint32_t scopeDepth = scope->depth;
    scope->depth -= 1u;
    if (scope->depth == 0u) {
        scope->thread = XG_THREAD_INVALID;  /* 本线程没有弹出在跑了 */
        scope->trayCount = 0u;
    }

    /* ① 菜单：连同其项树一并销毁（树里的项都由这个菜单带走）。 */
    for (uint32_t i = 0; i < state.createdCount; ++i) {
        const PopupCreated entry = state.created[i];
        if (entry.owner != owner || entry.scopeDepth != scopeDepth ||
            entry.kind != XG_SHELL_OBJ_MENU) {
            continue;
        }
        XgShellSlot* menuSlot = nullptr;
        if (XgI_ShellStore_Resolve(entry.handle, XG_SHELL_OBJ_MENU, &menuSlot) != XG_OK) {
            continue;  /* 已被宿主销毁 ⇒ 无需再处理 */
        }
        releaseTrayBorrowsLocked(entry.handle);
        destroyMenuTreeLocked(entry.handle, menuSlot);
    }

    /* ② 菜单项：父菜单仍在 ⇒ 摘链 + 销毁（已随 ① 销毁的自动跳过）。 */
    for (uint32_t i = 0; i < state.createdCount; ++i) {
        const PopupCreated entry = state.created[i];
        if (entry.owner != owner || entry.scopeDepth != scopeDepth ||
            entry.kind != XG_SHELL_OBJ_MENU_ITEM) {
            continue;
        }
        destroyItemLocked(entry.handle);
    }

    /* ③ 托盘图标：与菜单项同一条失效通道（世代号推进 ⇒ 句柄悬空）。
     *    ⚠ **后端图标的销毁必须在锁外**（后端可能回调内核 ⇒ 自死锁）⇒ 这里只
     *    摘出后端句柄交给调用方在锁外销毁。 */
    for (uint32_t i = 0; i < state.createdCount; ++i) {
        const PopupCreated entry = state.created[i];
        if (entry.owner != owner || entry.scopeDepth != scopeDepth ||
            entry.kind != XG_SHELL_OBJ_TRAY) {
            continue;
        }
        XgShellSlot* traySlot = nullptr;
        if (XgI_ShellStore_Resolve(entry.handle, XG_SHELL_OBJ_TRAY, &traySlot) != XG_OK) {
            continue;  /* 已被宿主销毁 ⇒ 无需再处理 */
        }
        if (*trayCount < XG_SHELL_MAX_POPUP_TRAYS) {
            trayIcons[*trayCount] = traySlot->tray.backendIcon;
            *trayCount += 1u;
        }
        (void)XgI_ShellStore_Destroy(entry.handle);
    }

    /* ④ 清理登记：只保留别的线程或更外层作用域的登记项。 */
    uint32_t keep = 0u;
    for (uint32_t i = 0; i < state.createdCount; ++i) {
        if (state.created[i].owner != owner || state.created[i].scopeDepth < scopeDepth) {
            state.created[keep] = state.created[i];
            keep += 1u;
        }
    }
    state.createdCount = keep;
}

/* ── 跨层作用域代号（epoch）的配平守卫 ───────────────────────────────────── */

/**
 * 弹出作用域（**跨层** epoch）的配平守卫：压入了就**必定**弹出。
 *
 *  @note **为什么用 RAII 而不是"单出口"**：压入之后还有一条失败路径（层内弹出
 *        作用域超限 ⇒ 响亮失败）⇒ 单出口会漏掉那条路径的配平 ⇒ 作用域栈泄漏。
 *        RAII ⇒ **任何返回路径都配平**。
 *
 *  @note ⚠ **弹出必须在 L8 互斥量之外**：`XgScope_Pop` 会回调各层的作用域销毁
 *        函数 ⇒ 回调里若再取 L8 锁 ⇒ **自死锁**（层内销毁路径会取本层锁）。
 *        ⇒ 本守卫在 `XgMenu_ShowContext` 的**返回期**析构，而该函数的所有加锁
 *        区段都在返回前释放 ⇒ 析构时**不持 L8 锁**。
 */
struct PopupEpochGuard {
    XgScopeEpoch epoch;  ///< 已压入的作用域代号（XG_SCOPE_NO_EPOCH = 未压入）

    explicit PopupEpochGuard(XgScopeEpoch value) : epoch(value) {}

    ~PopupEpochGuard() {
        if (epoch != XG_SCOPE_NO_EPOCH) {
            (void)XgI_ShellScope_Pop();
        }
    }

    PopupEpochGuard(const PopupEpochGuard&) = delete;
    PopupEpochGuard& operator=(const PopupEpochGuard&) = delete;
};

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 菜单生命周期
 * ─────────────────────────────────────────────────────────────────────────── */
XgStatus XgMenu_Create(XgMenu* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_Shell_Lock();
    /* 限额前置：弹出期间的临时对象登记表已满 ⇒ 响亮失败（不分配、不半写状态） */
    if (!popupRegistryHasRoomLocked(XG_SHELL_OBJ_MENU)) {
        XgI_Shell_Unlock();
        return XG_OVERFLOW;
    }
    XgHandle handle = XG_HANDLE_NULL;
    const XgStatus st = XgI_ShellStore_Create(XG_SHELL_OBJ_MENU, &handle);
    if (st == XG_OK) {
        registerPopupCreatedLocked(handle, XG_SHELL_OBJ_MENU);
    }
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
    destroyMenuTreeLocked(menu, menuSlot);
    XgI_Shell_Unlock();
    return XG_OK;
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

    /* 限额前置：弹出期间的临时对象登记表已满 ⇒ 响亮失败（在分配之前） */
    if (!popupRegistryHasRoomLocked(XG_SHELL_OBJ_MENU_ITEM)) {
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
    registerPopupCreatedLocked(itemHandle, XG_SHELL_OBJ_MENU_ITEM);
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
 * 上下文弹出（模型 → 呈现 → 嵌套事件循环）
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

    /* 嵌套循环驱动者（**注入**：L8 不能向上依赖 L9 的事件循环 ⇒ 不能直连） */
    XgShellNestedLoopFn driver = nullptr;
    void* driverUser = nullptr;
    XgI_Shell_AskNestedLoopProvider(&driver, &driverUser);

    /* 弹出**前**压入一层作用域（跨层失效凭据）：作用域代号由 L0 发放 ⇒ 弹出
       期间在**别的层**创建并登记进作用域的对象，也在弹出结束时失效（10 篇 §4.2 /
       F-17）⇒ 宿主"嵌套结束后重新校验"自然失败（句柄解析返回 XG_STALE_HANDLE）。
       ⚠ **失败 ⇒ 弹出不开始**（如实上抛错误码，不假装弹出）：此刻还没压入任何
         作用域 ⇒ 无需回滚。 */
    XgScopeEpoch epoch = XG_SCOPE_NO_EPOCH;
    const XgStatus scopeSt = XgI_ShellScope_Push(&epoch);
    if (scopeSt != XG_OK && scopeSt != XG_NOT_IMPLEMENTED) {
        return scopeSt;
    }
    /* XG_NOT_IMPLEMENTED 是 **MILD 级 = "能力缺失"**（公共头 Status.h：调用方
       的正确反应是**跳过该路径**）⇒ 跳过"压入作用域"这一步，弹出照常（弹出期
       对象的失效仍由 L8 自有的弹出作用域保证，见 popPopupScopeLocked）。
       ⚠ **本分支是防御性路径**：真实引擎已实现（`XgScope_Push` 只返回
         `XG_OK`/`XG_BAD_PARAM`/`XG_BUSY`/`XG_OVERFLOW`，**从不**返回
         `XG_NOT_IMPLEMENTED`）⇒ 该分支覆盖的是『作用域引擎缺失/被摘桩』的构建。 */
    const PopupEpochGuard scopeGuard(epoch);

    /* 压入弹出作用域：嵌套深度上限 8 ⇒ 超限**响亮失败**（不静默降级） */
    XgI_Shell_Lock();
    uint32_t depth = 0u;
    const XgStatus pushSt = pushPopupScopeLocked(&depth);
    XgI_Shell_Unlock();
    if (pushSt != XG_OK) {
        return pushSt;  /* 守卫析构 ⇒ 跨层作用域配平（且在 L8 锁外） */
    }

    XgShellPopupRequest request;
    request.structSize = static_cast<uint32_t>(sizeof(XgMenuPopupRequest));
    request.menu = menu;
    request.parent = parent;
    request.x = x;
    request.y = y;
    request.depth = depth;

    st = presenter(user, menu, parent, x, y);
    if (st == XG_OK && driver != nullptr) {
        /* 进入嵌套事件循环：关闭菜单只退出**内层**作用域，不波及外层 */
        st = driver(driverUser, &request);
    }

    /* 出作用域 ⇒ 本层创建的临时对象全部失效（宿主不得留到之后用） */
    void* trayIcons[XG_SHELL_MAX_POPUP_TRAYS];
    uint32_t trayCount = 0u;
    XgI_Shell_Lock();
    popPopupScopeLocked(trayIcons, &trayCount);
    XgI_Shell_Unlock();

    /* 托盘图标的后端销毁在**锁外**（后端可能回调内核 ⇒ 持锁即自死锁） */
    if (trayCount > 0u) {
        const XgShellTrayBackend* backend = nullptr;
        void* backendUser = nullptr;
        XgI_Shell_AskTrayBackend(&backend, &backendUser);
        if (backend != nullptr && backend->destroy != nullptr) {
            for (uint32_t i = 0; i < trayCount; ++i) {
                backend->destroy(backendUser, trayIcons[i]);
            }
        }
    }
    return st;
}

/* ── 层内：弹出作用域登记与句柄重新校验 ─────────────────────────────────── */

XgStatus XgI_ShellMenu_CheckPopupRoom(XgShellObjKind kind) {
    return popupRegistryHasRoomLocked(kind) ? XG_OK : XG_OVERFLOW;
}

void XgI_ShellMenu_RegisterPopupCreated(XgHandle handle, XgShellObjKind kind) {
    registerPopupCreatedLocked(handle, kind);
}

XgStatus XgI_ShellMenu_AskHandleValid(XgHandle handle, XgShellObjKind kind) {
    XgI_Shell_Lock();
    XgShellSlot* slot = nullptr;
    const XgStatus st = XgI_ShellStore_Resolve(handle, kind, &slot);
    XgI_Shell_Unlock();
    return st;
}
