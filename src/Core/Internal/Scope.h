/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Scope.h
 *  模块:   core（L0 底座） / scope（作用域代号与作用域内对象登记）
 *  职责:   跨层共享的"作用域代号"引擎：作用域栈、代号发放、作用域内对象登记与失效
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **代号是跨层共享的"值"，故住在最低层（L0）**：作用域代号要被 L7/L8/L9 各层在
 *      "创建对象"的那一刻读到，而依赖只允许向下 ⇒ 代号只能住在人人可见的最底层。
 *      ⚠ 但 `Core/Internal/` 下的头是 Core 私有头（门禁 G4：Internal 私有头只在本层内可
 *      见）⇒ L7/L8/L9 **引用不到**本头 ⇒ 对外的接缝必须是**公共头**
 *      （`include/XGUI/Core/Scope.h`，批次 6 公共面冻结窗口再落）⇒ 本头是那份公共面
 *      之下的**实现**，导出名带 `XgI_` 前缀以示"尚未对外"。
 *
 *      **作用域栈按线程私有、代号按进程全局**：作用域是"某线程的栈帧"（两个线程各弹
 *      菜单不得互相失效对方的对象），而代号必须**进程内唯一**（它是跨层的失效凭据，
 *      撞号会让两个作用域的对象互相误伤）⇒ 栈用线程局部存储、代号用原子计数。
 *
 *      **失效发生在"作用域退出的那一瞬间"，且复用各层既有的世代号机制**：退出时引擎
 *      按**登记逆序**回调各层的销毁函数 ⇒ 对象的槽位被释放 ⇒ 世代号失配 ⇒ 句柄解析
 *      返回 `XG_STALE_HANDLE` ⇒ 宿主"嵌套结束后重新校验"（10 篇 §4.2 / F-17）自然失败
 *      ⇒ **不另造一套"失效标记"，也不新增错误码**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XgScopeEpoch、XgScopeDestroyFn、XgI_Scope_*
 *  不变量: 同一线程的栈深度 ∈ [0, XG_SCOPE_MAX_DEPTH]；代号非 0 且进程内不重复；
 *          登记项只属于压入它的那一层作用域（内层退出不影响外层登记的对象）；
 *          登记项的销毁顺序恒为登记的逆序
 *  线程:   作用域栈与登记表线程私有；代号计数器原子（跨线程唯一）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：跨层作用域代号引擎）
 *============================================================================*/
#ifndef XGUI_CORE_INTERNAL_SCOPE_H
#define XGUI_CORE_INTERNAL_SCOPE_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 作用域代号（64 位；进程内唯一；0 保留为"无作用域"）
///
/// ⚠ 本 typedef 暂居 Core 私有头；批次 6 公共面落地时**迁至**
///   `include/XGUI/Core/Scope.h`，本头改为 include 那份公共头（避免同名重复定义）。
typedef uint64_t XgScopeEpoch;

/// "无作用域"哨兵（作用域栈为空时的当前代号）
#define XG_SCOPE_NO_EPOCH ((XgScopeEpoch)0)

/// 作用域嵌套深度上限（含最外层）
///
/// 理由：10 篇 §4.2 要求"嵌套深度有上限（防止递归嵌套导致的栈溢出）"；取值 8 与
/// 25 篇 §3.3 的模态栈上限、L8 弹出作用域深度上限、L9 事件循环嵌套上限同值 ⇒ 全仓
/// 一个口径。超限返回 `XG_OVERFLOW`（响亮失败，不静默降级）。
#define XG_SCOPE_MAX_DEPTH 8u

/// 登记区总容量上限（跨所有嵌套层共享）
///
/// 限额前置：登记前检查 ⇒ 超限返回 `XG_OVERFLOW`，调用方必须销毁刚建的对象并把错误
/// 上抛（不得留下"没被登记的对象"——那会让它在作用域退出后仍然有效）。
#define XG_SCOPE_MAX_REGISTRY 4096u

/// 作用域内对象的销毁回调（各层自备：引擎只负责"何时调"，不负责"怎么销毁"）
///
/// @param[in] h    对象句柄（登记时传入的原值）。
/// @param[in] user 登记时传入的用户上下文（层内对象指针等）。
/// @note 该回调在**作用域退出的线程**上被调用 ⇒ 与对象的线程亲和一致。
/// @note 该回调**必须容忍"对象已经不在了"**（已被宿主提前销毁 ⇒ 什么都不做）。
typedef void (*XgScopeDestroyFn)(XgHandle h, void* user);

/**
 * @brief 压入一层作用域（发放新的作用域代号）。[INTERNAL]
 * @param[out] out 新作用域的代号（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OVERFLOW  嵌套深度已达上限（**栈不变**）。
 * @retval XG_BUSY      正在执行销毁回调（**禁止重入**：销毁回调里的压入会破坏栈）。
 * @note 代号进程内唯一且单调递增（0 保留为"无作用域"）。
 */
XgStatus XgI_Scope_Push(XgScopeEpoch* out);

/**
 * @brief 弹出一层作用域（该层内登记的对象全部失效）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM 当前线程没有可弹的作用域。
 * @retval XG_BUSY     正在执行销毁回调（**禁止重入**：重入会弹出错误的帧）。
 * @note 失效在**本函数返回前**完成（对象已被销毁 ⇒ 句柄解析返回 `XG_STALE_HANDLE`）。
 * @note 销毁回调按**登记逆序**调用（子对象后创建 ⇒ 先销毁）。
 */
XgStatus XgI_Scope_Pop(void);

/**
 * @brief 取当前线程的当前作用域代号。[INTERNAL]
 * @return 当前代号；无作用域时返回 `XG_SCOPE_NO_EPOCH`（0）。
 */
XgScopeEpoch XgI_Scope_Current(void);

/**
 * @brief 取当前线程的作用域嵌套深度。[INTERNAL]
 * @return 深度（0 = 无作用域）。
 */
uint32_t XgI_Scope_Depth(void);

/**
 * @brief 把一个对象登记进当前作用域。[INTERNAL]
 * @param[in] h       对象句柄。
 * @param[in] destroy 作用域退出时的销毁回调（不得为空）。
 * @param[in] user    销毁回调的用户上下文。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM destroy 为空。
 * @retval XG_OVERFLOW  登记区已满（**未登记**；调用方须销毁刚建的对象并上抛错误）。
 * @retval XG_BUSY      正在执行销毁回调（**禁止重入**：那时作用域正在关闭）。
 * @note **当前没有作用域 ⇒ 直接成功且不登记**（对象不受任何作用域约束）。
 */
XgStatus XgI_Scope_Register(XgHandle h, XgScopeDestroyFn destroy, void* user);

/**
 * @brief 取当前作用域已登记的对象数。[INTERNAL]
 * @return 当前层的登记数（0 = 无作用域或本层未登记任何对象）。
 */
uint32_t XgI_Scope_RegisteredCount(void);

/**
 * @brief 复位作用域引擎（**仅供测试**）。[INTERNAL]
 * @note 丢弃本线程的作用域栈与登记项；**不**销毁已登记的对象（那些对象仍由各层持有）。
 */
void XgI_Scope_Reset(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_CORE_INTERNAL_SCOPE_H */
