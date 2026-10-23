/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ShellMenuModel.h
 *  模块:   shell（L8 窗口外壳） / internal（菜单模型的只读视图）
 *  职责:   菜单项快照、标签两段式读取、菜单项计数与确定性文本转储
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：只在本层（Shell）内可见。
 *      **为什么需要只读视图**：公共面（Shell/Menu.h）只有写入与"按标识查找"，
 *      没有"读回标签/快捷键/勾选态"的入口——因为**窗口菜单模型**的读者是
 *      **平台原生菜单**（macOS NSMenu / Windows HMENU）与呈现层，它们在
 *      渲染时才拉取状态（状态回调机制，见 Menu.h 文件头）。本视图就是那条
 *      读取通道的层内实现。
 *
 *      **转储是确定性的**：项树按**插入序深度优先**遍历，输出格式固定 ⇒ 同一
 *      串命令两次转储**逐字节相同**（确定性验收的证据来源）。
 *
 *      **所有函数都不加锁**：调用方（公共导出、白盒测试）须自行持有层内
 *      互斥量或保证单线程访问。
 *------------------------------------------------------------------------------
 *  依赖:   shell/menu（仅本层可见）
 *  导出:   XgShellItemInfo、XgI_ShellMenu_*
 *  不变量: 转储顺序 = 插入序深度优先；每行对应且仅对应一个菜单项
 *  线程:   与所属菜单同线程（跨线程访问由调用方的解析路径拒绝）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：菜单模型只读视图）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_SHELL_INTERNAL_SHELLMENUMODEL_H
#define XGUI_SHELL_INTERNAL_SHELLMENUMODEL_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Menu.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 菜单项快照（**不含**标签文本：标签另行两段式读取）
typedef struct XgShellItemInfo {
    XgMenuItemId id;          ///< 宿主自定义标识
    uint32_t     keyCode;     ///< 快捷键键码（0 = 无）
    uint32_t     mods;        ///< 快捷键修饰键位掩码
    uint32_t     depth;       ///< 树深（根级 = 1）
    uint32_t     childCount;  ///< 直接子项数
    bool         hasShortcut; ///< 是否声明过快捷键
    bool         hasStateFn;  ///< 是否注册了状态查询回调
    bool         hasParent;   ///< 是否有父项（false = 根级项）
} XgShellItemInfo;

/**
 * @brief 取项树中 cur 之后的下一个项（深度优先、插入序）。[INTERNAL]
 * @param[in] cur 当前项句柄。
 * @return 下一个项句柄；没有则返回 XG_HANDLE_NULL。
 * @note **迭代实现，不递归**（树深不可控 ⇒ 递归会栈溢出）。
 * @note 调用方须已持有层内互斥量。
 */
XgMenuItem XgI_ShellMenu_NextItem(XgMenuItem cur);

/**
 * @brief 在菜单里按标识查找菜单项。[INTERNAL]
 * @param[in] menu 菜单句柄。
 * @param[in] id   菜单项标识。
 * @return 菜单项句柄；未找到返回 XG_HANDLE_NULL。
 * @note 调用方须已持有层内互斥量。
 */
XgMenuItem XgI_ShellMenu_FindById(XgMenu menu, XgMenuItemId id);

/**
 * @brief 读回菜单项快照。[INTERNAL]
 * @param[in]  item 菜单项句柄。
 * @param[out] out  快照输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄无效或不是菜单项。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 菜单项不属于当前线程。
 */
XgStatus XgI_ShellMenu_AskItem(XgMenuItem item, XgShellItemInfo* out);

/**
 * @brief 两段式读取菜单项标签。[INTERNAL]
 * @param[in]  item 菜单项句柄。
 * @param[out] buf  标签缓冲（可空；两段式查询）。
 * @param[in]  cap  缓冲字节数。
 * @param[out] len  实际写入长度（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    cap 为 0 且 buf 非空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_OVERFLOW     缓冲不足（*len 已写入需求字节数）。
 */
XgStatus XgI_ShellMenu_AskLabel(XgMenuItem item, char* buf, int32_t cap, int32_t* len);

/**
 * @brief 取菜单的菜单项总数（含各级）。[INTERNAL]
 * @param[in]  menu  菜单句柄。
 * @param[out] count 计数输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄无效。
 * @retval XG_STALE_HANDLE 句柄悬空。
 */
XgStatus XgI_ShellMenu_Count(XgMenu menu, uint32_t* count);

/**
 * @brief 取菜单的根级项数。[INTERNAL]
 * @param[in]  menu  菜单句柄。
 * @param[out] count 计数输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄无效。
 * @retval XG_STALE_HANDLE 句柄悬空。
 */
XgStatus XgI_ShellMenu_RootCount(XgMenu menu, uint32_t* count);

/**
 * @brief 把菜单模型转储为确定性文本。[INTERNAL]
 * @param[in]  menu 菜单句柄。
 * @param[out] buf  缓冲（可空；两段式查询）。
 * @param[in]  cap  缓冲字节数。
 * @param[out] len  实际写入长度（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    cap 为 0 且 buf 非空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_OVERFLOW     缓冲不足（*len 已写入需求字节数）。
 * @note 每行格式：`depth id keyCode mods flags label`（flags：1 = 有状态回调，
 *       2 = 有快捷键）；行序 = 插入序深度优先 ⇒ **两次转储逐字节相同**。
 */
XgStatus XgI_ShellMenu_Dump(XgMenu menu, char* buf, int32_t cap, int32_t* len);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_SHELL_INTERNAL_SHELLMENUMODEL_H */
