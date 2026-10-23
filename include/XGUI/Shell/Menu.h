/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Menu.h
 *  模块:   shell（L8 窗口外壳） / menu（菜单）
 *  职责:   菜单栏、菜单项、上下文菜单的模型与展示
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **菜单模型与菜单呈现分离**：菜单**模型**（项树、标识、快捷键、
 *      状态）是内核数据；菜单**呈现**（谁来画）由宿主决定——可以是内核
 *      画的弹出窗口，也可以是平台原生菜单（macOS 的 NSMenu、Windows 的
 *      HMENU）。二者的差异被外壳层吸收。
 *
 *      **原生菜单的硬限制**：macOS 的原生菜单在应用最前端，与 XGUI 的
 *      窗口体系是两套坐标与事件系统。故原生菜单**只能承载静态结构**，
 *      勾选态需通过回调实时查询，不能由内核推送。故菜单项带
 *      "状态查询回调"而不是"状态字段"。
 *
 *      **快捷键走平台注册而非窗口内捕获**：全局快捷键（如 Ctrl+S）
 *      在窗口不聚焦时也要生效，必须注册到平台。菜单项声明的快捷键
 *      因此是**平台级**的，与事件循环的按键分发是两条路。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread
 *  导出:   XgMenu、XgMenuItem、XgMenuItemId、XgMenuStateFn、
 *          XgMenu_Create/Destroy/AddItem/SetLabel/SetShortcut/
 *          SetStateCallback/ShowContext/FindById
 *  不变量: 菜单项标识在单个菜单内唯一；菜单项的父子关系无环
 *  线程:   thread-affine（对象绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L8 窗口外壳）
 *============================================================================*/
#ifndef XGUI_SHELL_MENU_H
#define XGUI_SHELL_MENU_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 菜单句柄
typedef XgHandle XgMenu;

/// 菜单项句柄
typedef XgHandle XgMenuItem;

/// 菜单项标识（宿主自定义，菜单内唯一）[STABLE]
typedef uint32_t XgMenuItemId;

/// 菜单项状态位 [STABLE]
typedef enum XgMenuItemState {
    XG_MENU_ITEM_ENABLED  = 0x0001,  ///< 可用
    XG_MENU_ITEM_CHECKED  = 0x0002,  ///< 已勾选
    XG_MENU_ITEM_RADIO    = 0x0004,  ///< 单选样式
    XG_MENU_ITEM_VISIBLE  = 0x0008,  ///< 可见
    XG_MENU_ITEM_DISABLED = 0x0010   ///< 禁用（灰显）
} XgMenuItemState;

/// 菜单项状态查询回调（原生菜单场景下由平台实时拉取）[STABLE]
typedef uint32_t (*XgMenuStateFn)(XgMenuItem item, void* user);

/**
 * @brief 创建菜单。[STABLE]
 * @param[in]  out 新建的菜单句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       分配失败。
 */
XgStatus XgMenu_Create(XgMenu* out);

/**
 * @brief 销毁菜单。[STABLE]
 * @param[in] menu 菜单句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 其下菜单项一并销毁。
 */
XgStatus XgMenu_Destroy(XgMenu menu);

/**
 * @brief 追加菜单项。[STABLE]
 * @param[in] menu    所属菜单。
 * @param[in] parent  父菜单项；0 表示追加到根级。
 * @param[in] id      菜单项标识（菜单内唯一）。
 * @param[in] label   显示文本（UTF-8）。
 * @param[out] item   新建的菜单项句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      menu/item 无效或 label 为空。
 * @retval XG_STALE_HANDLE   句柄悬空。
 * @retval XG_ALREADY_EXISTS 同标识已存在。
 * @retval XG_OVERFLOW       菜单项数超限。
 */
XgStatus XgMenu_AddItem(XgMenu menu, XgMenuItem parent, XgMenuItemId id,
                        const char* label, XgMenuItem* item);

/**
 * @brief 设置菜单项文本。[STABLE]
 * @param[in] item  菜单项句柄。
 * @param[in] label 新文本（UTF-8）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    item 无效或 label 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 */
XgStatus XgMenu_SetLabel(XgMenuItem item, const char* label);

/**
 * @brief 设置菜单项快捷键。[STABLE]
 * @param[in] item    菜单项句柄。
 * @param[in] keyCode 平台无关的键码。
 * @param[in] mods    修饰键位掩码。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    item 无效。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 快捷键注册到**平台**（窗口不聚焦时也生效），不是窗口内捕获。
 */
XgStatus XgMenu_SetShortcut(XgMenuItem item, uint32_t keyCode, uint32_t mods);

/**
 * @brief 设置菜单项状态查询回调。[STABLE]
 * @param[in] item 菜单项句柄。
 * @param[in] fn   状态回调；NULL 表示清除。
 * @param[in] user 透传上下文。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    item 无效。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 原生菜单场景下平台会**实时拉取**状态，故用回调而非状态字段。
 */
XgStatus XgMenu_SetStateCallback(XgMenuItem item, XgMenuStateFn fn, void* user);

/**
 * @brief 按标识查找菜单项。[STABLE]
 * @param[in]  menu 所属菜单。
 * @param[in]  id   菜单项标识。
 * @param[out] item 菜单项句柄输出（未找到时为 NULL，失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    item 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_NOT_FOUND    未找到该标识。
 */
XgStatus XgMenu_FindById(XgMenu menu, XgMenuItemId id, XgMenuItem* item);

/**
 * @brief 弹出上下文菜单。[STABLE]
 * @param[in] menu   菜单句柄。
 * @param[in] parent 父窗口句柄。
 * @param[in] x      弹出位置 x（父窗口逻辑坐标）。
 * @param[in] y      弹出位置 y（父窗口逻辑坐标）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    menu 或 parent 无效。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_OVERFLOW     弹出嵌套深度已达上限（8 层）。
 * @retval XG_UNSUPPORTED  未注册菜单呈现者（无呈现通道）。
 * @note 弹出期间进入**嵌套事件循环**（25 篇 §4.4 / 10 篇 §4.2）：关闭菜单只退出
 *       **内层**作用域，不波及外层；嵌套深度上限 8 层，超限响亮失败
 *       （XG_OVERFLOW），不静默降级。
 * @note 菜单关闭后所有指向弹出期间创建的**临时对象**的指针失效（10 篇 §4.2）⇒
 *       宿主不得把弹出期间取得的句柄留到之后用；嵌套结束后**必须重新校验**
 *       （F-17）：失效的句柄在使用时返回 XG_STALE_HANDLE，不会静默可用。
 */
XgStatus XgMenu_ShowContext(XgMenu menu, XgWindow parent, int32_t x, int32_t y);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_SHELL_MENU_H */
