/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ShellTypes.h
 *  模块:   shell（L8 窗口外壳） / internal（层内公共类型与限额）
 *  职责:   L8 内部共享的类型、限额常量与对象负载定义
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1），
 *      只在本层（Shell）内可见。
 *      **L8 自持对象表，而不是复用 L0 的对象表**：理由与 L7 一致——L0 的
 *      `Core/Internal/Store.h` 是 Core 私有头，depscan 明文规定"Internal 私有头
 *      只在本层内可见"；L0 公共面也没有"创建任意对象"的入口。故 L8 维护
 *      **自己的槽位表**，句柄位布局仍遵 `XgHandle_Make`（partition|slot|gen），
 *      世代号语义与 L0 一致（槽位回收复用后 gen 递增，旧句柄必然失配）。
 *
 *      **分区号取 2**：L0 对象表用 0、L7 控件表用 1 ⇒ L8 用 2。跨层误用
 *      （把控件句柄当菜单句柄、把菜单句柄当窗口句柄）会被分区检查拦下，
 *      而不是"安静地指向了别的东西"。
 *
 *      **限额前置**：所有限额都在**分配之前**检查，超限响亮失败
 *      （XG_RANGE / XG_OVERFLOW），**绝不静默截断**（12 篇 §2）。
 *------------------------------------------------------------------------------
 *  依赖:   core/handle、core/status、core/thread、shell/menu（仅允许向下或同层）
 *  导出:   XG_SHELL_PARTITION、限额宏、XgShellObjKind、XgShell* 负载结构
 *  不变量: 每个活槽位恰有一个句柄；句柄的 (partition, slot, gen) 与槽位表一致；
 *          菜单项的父子关系无环且深度 <= XG_SHELL_MAX_MENU_DEPTH
 *  线程:   负载内容 thread-affine（跨线程访问返回 XG_WRONG_THREAD）；
 *          槽位表本身加锁保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：层内类型与限额）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_SHELL_INTERNAL_SHELLTYPES_H
#define XGUI_SHELL_INTERNAL_SHELLTYPES_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Shell/Menu.h"

#ifdef __cplusplus
extern "C" {
#endif

/// L8 自持对象表的分区号（L0 用 0、L7 用 1 ⇒ L8 用 2）
#define XG_SHELL_PARTITION 2u

/* ── 限额（12 篇 §2：防炸弹输入；检查一律在分配之前） ─────────────────────── */
#define XG_SHELL_MAX_LABEL_BYTES    1024u  ///< 菜单项标签上限（字节）
#define XG_SHELL_MAX_TOOLTIP_BYTES  1024u  ///< 托盘提示文本上限（字节）
#define XG_SHELL_MAX_ICONREF_BYTES  1024u  ///< 托盘图标引用上限（字节）
#define XG_SHELL_MAX_ITEMS_PER_MENU 1024u  ///< 单菜单的菜单项数上限
#define XG_SHELL_MAX_MENU_DEPTH      32u  ///< 菜单项树深度上限（防栈溢出）
#define XG_SHELL_MAX_WINDOWS        256u  ///< 外壳管辖的窗口数上限
#define XG_SHELL_MAX_DRAW_OPS      4096u  ///< 单次外壳绘制的意图条目上限
#define XG_SHELL_MAX_CODEPOINTS     4096u  ///< 单次外壳绘制的码点总数上限

/// 模态栈深度上限（Shell.h 的不变式：<= 8）
#define XG_SHELL_MODAL_MAX_DEPTH 8

/// L8 对象种类（槽位表内区分菜单 / 菜单项 / 托盘图标）
typedef enum XgShellObjKind {
    XG_SHELL_OBJ_NONE      = 0,  ///< 零值哨兵（空槽位）
    XG_SHELL_OBJ_MENU      = 1,  ///< 菜单模型
    XG_SHELL_OBJ_MENU_ITEM = 2,  ///< 菜单项
    XG_SHELL_OBJ_TRAY      = 3   ///< 托盘图标
} XgShellObjKind;

/// 菜单项负载（**owned**：label 由 XgMem 分配；其余为值语义）
typedef struct XgShellMenuItem {
    XgMenuItemId  id;          ///< 宿主自定义标识（菜单内唯一）
    char*         label;       ///< 标签文本（owned；UTF-8）
    uint32_t      keyCode;     ///< 快捷键键码（0 = 无）
    uint32_t      mods;        ///< 快捷键修饰键位掩码
    XgMenuStateFn stateFn;     ///< 状态查询回调（可空）
    void*         stateUser;   ///< 状态回调上下文（borrowed）
    XgMenuItem    parent;      ///< 父项（0 = 根级）
    XgMenuItem    firstChild;  ///< 子链头
    XgMenuItem    lastChild;   ///< 子链尾
    XgMenuItem    prevSibling; ///< 前兄
    XgMenuItem    nextSibling; ///< 后兄
    XgMenu        owner;       ///< 所属菜单
    uint32_t      depth;       ///< 树深（根级 = 1）
    bool          hasShortcut; ///< 是否声明过快捷键
} XgShellMenuItem;

/// 菜单负载（根级项链 + 计数）
typedef struct XgShellMenu {
    XgMenuItem firstRoot;  ///< 根级项链头
    XgMenuItem lastRoot;   ///< 根级项链尾
    uint32_t    itemCount; ///< 菜单项总数（含各级）
    uint32_t    rootCount; ///< 根级项数
} XgShellMenu;

/// 托盘图标负载
typedef struct XgShellTray {
    char*  imageRef;    ///< 图标引用（owned；UTF-8；可空）
    char*  tooltip;     ///< 提示文本（owned；UTF-8；可空）
    XgMenu menu;        ///< 挂接的菜单（**borrowed**：托盘存活期间必须有效）
    void*  backendIcon; ///< 后端私有句柄（borrowed 视图；由后端拥有）
    bool   hasMenu;     ///< 是否已挂接菜单
    bool   hasImage;    ///< 是否已设置图标
    bool   hasTooltip;  ///< 是否已设置提示文本
} XgShellTray;

/// 槽位（一个槽位 = 一个 L8 对象）
typedef struct XgShellSlot {
    uint8_t         gen;       ///< 世代号（1..255；0 = 从未使用）
    XgShellObjKind  kind;      ///< 对象种类
    XgThreadId      affinity;  ///< 亲和线程（创建线程）
    bool            live;      ///< 是否存活
    XgShellMenu     menu;      ///< 菜单负载
    XgShellMenuItem item;      ///< 菜单项负载
    XgShellTray     tray;      ///< 托盘负载
} XgShellSlot;

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_SHELL_INTERNAL_SHELLTYPES_H */
