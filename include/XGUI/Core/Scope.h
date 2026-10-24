/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Scope.h
 *  模块:   core（L0 底座） / scope（跨层作用域代号与作用域内对象登记）
 *  职责:   作用域的压入/弹出与"作用域内对象"的登记面（跨层接缝）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **跨层接缝只能是公共头**：作用域代号要被 L7/L8/L9 在"创建对象"的那一刻读到，
 *      而 `Core/Internal/` 是 Core 私有头（门禁 G4：Internal 私有头只在本层内可见）
 *      ⇒ 对外必须是本文件（引擎本体住在 `src/Core/Internal/Scope.*`）。
 *
 *      **作用域栈按线程私有、代号按进程全局**：作用域是"某线程的栈帧"（两个线程各弹
 *      菜单不得互相失效对方的对象），代号是跨层的失效凭据（撞号会让两个作用域的对象
 *      互相误伤）⇒ 栈用线程局部存储、代号用原子计数。
 *
 *      **失效发生在"作用域退出的那一瞬间"，复用各层既有的世代号机制**：退出时引擎按
 *      **登记逆序**回调各层的销毁函数 ⇒ 槽位释放 ⇒ 世代号失配 ⇒ 句柄解析返回
 *      `XG_STALE_HANDLE` ⇒ **不另造一套"失效标记"，也不新增错误码**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XgScopeEpoch、XG_SCOPE_NO_EPOCH、XG_SCOPE_MAX_DEPTH、XgScopeDestroyFn、
 *          XgScope_Push、XgScope_Pop、XgScope_Register
 *  不变量: 同一线程的栈深度 ∈ [0, XG_SCOPE_MAX_DEPTH]；代号非 0 且进程内不重复；
 *          登记项只属于压入它的那一层作用域；登记项的销毁顺序恒为登记的逆序
 *  线程:   作用域栈与登记表线程私有；代号计数器原子（跨线程唯一）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 7 公共面：跨层作用域代号接缝）
 *      2026-10-24  rev2  **补写 MILD 降级约定**（注释级，零语义/零 ABI 改动）：
 *                      L9（App）与 L7（Widget）层的登记包装已按 **severity 档**
 *                      判定 MILD 并"降级为不登记 + 返回 XG_OK"（见 23 篇台账
 *                      A-069 的 E0/MILD 裁定）⇒ 本面此前**没有**写这条约定
 *                      ⇒ 读者无从得知"能力缺失时对象不受作用域约束"。
 *                      ★ **本函数自身的失败返回码不变**（仍只有三种、不含 MILD 档）；
 *                      降级是**调用方那一层**的策略 ⇒ 属"头在说谎"族的**补全**，
 *                      不是契约变更 ⇒ 不升 minor、不重拍 ABI 快照。
 *============================================================================*/
#ifndef XGUI_CORE_SCOPE_H
#define XGUI_CORE_SCOPE_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 作用域代号（64 位；进程内唯一；0 保留为"无作用域"）[STABLE]
typedef uint64_t XgScopeEpoch;

/// "无作用域"哨兵（作用域栈为空时的当前代号）[STABLE]
#define XG_SCOPE_NO_EPOCH ((XgScopeEpoch)0)

/// 作用域嵌套深度上限（含最外层）[STABLE]
///
/// 取值 8 与 L8 弹出作用域深度上限、L9 事件循环嵌套上限、25 篇 §3.3 的模态栈上限同值
/// ⇒ 全仓一个口径。超限返回 `XG_OVERFLOW`（响亮失败，不静默降级）。
#define XG_SCOPE_MAX_DEPTH 8u

/**
 * @brief 作用域内对象的销毁回调（各层自备：引擎只负责"何时调"，不负责"怎么销毁"）。[STABLE]
 *
 * @param[in] h    对象句柄（登记时传入的原值）。
 * @param[in] user 登记时传入的用户上下文（层内对象指针等）。
 * @note 该回调在**退出作用域的那个线程**上被调用 ⇒ 与对象的线程亲和一致。
 * @note 该回调**必须容忍"对象已经不在了"**（已被宿主提前销毁 ⇒ 什么都不做）。
 */
typedef void (*XgScopeDestroyFn)(XgHandle h, void* user);

/**
 * @brief 压入一层作用域（发放新的作用域代号）。[STABLE]
 * @param[out] out 新作用域的代号（**失败时不写**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空（**失败时不写出参**：out 保持调用方原样）。
 * @retval XG_OVERFLOW  嵌套深度已达上限（**栈不变**：不压入、不改当前代号）。
 * @retval XG_BUSY      正在执行销毁回调（**禁止重入**：销毁回调里的压入会破坏栈）。
 * @note 代号进程内唯一且单调递增；0 保留为"无作用域"（`XG_SCOPE_NO_EPOCH`）。
 * @note **本面是跨层接缝**：L7/L8/L9 在"创建对象"的那一刻把对象登记进当前作用域
 *       （`XgScope_Register`）⇒ 作用域退出时该对象失效（句柄解析返回 `XG_STALE_HANDLE`）。
 * @see XgScope_Pop()
 * @see XgScope_Register()
 */
XgStatus XgScope_Push(XgScopeEpoch* out);

/**
 * @brief 弹出一层作用域（该层内登记的对象全部失效）。[STABLE]
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM 当前线程没有可弹的作用域（**栈不变**）。
 * @retval XG_BUSY     正在执行销毁回调（**禁止重入**：重入会弹出错误的帧）。
 * @note **失效在本函数返回前完成**（对象已被销毁 ⇒ 句柄解析返回 `XG_STALE_HANDLE`）。
 * @note 销毁回调按**登记逆序**调用（后创建者先销毁 ⇒ 子先于父）。
 * @note **无出参** ⇒ 不存在"失败时写出参"的可能（失败不留半写状态）。
 * @see XgScope_Push()
 */
XgStatus XgScope_Pop(void);

/**
 * @brief 把一个对象登记进当前作用域（作用域退出时销毁它）。[STABLE]
 * @param[in] h       对象句柄（销毁时原样回传给回调）。
 * @param[in] destroy 作用域退出时的销毁回调（**不得为空**）。
 * @param[in] user    销毁回调的用户上下文（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM destroy 为空（**未登记**）。
 * @retval XG_OVERFLOW  登记区已满（**未登记** ⇒ 调用方须销毁刚建的对象并上抛错误）。
 * @retval XG_BUSY      正在执行销毁回调（**禁止重入**：那时作用域正在关闭）。
 * @note **当前没有作用域 ⇒ 直接成功且不登记**（对象不受任何作用域约束）。
 * @note **MILD 降级约定（跨层接缝）**：各层（L7/L8/L9）在"创建对象"的那一刻经**本面**
 *       登记对象。若某一层的绑定面**尚未具备该能力**（返回 MILD 档状态码 ⇒ 按
 *       `Status.h` 的 **severity 档**判定，不按单个错误码列举），该层**自行降级为
 *       "不登记"并返回 `XG_OK`** ⇒ 对象照常创建，只是不受作用域约束。
 *       ⇒ ★ **本函数自身不返回 MILD 档状态码**（本面的失败返回码只有上列三种）；
 *       降级是**调用方那一层**的策略，不是本面的行为。
 * @note 销毁回调在**退出作用域的那个线程**上被调用 ⇒ 与对象的线程亲和一致。
 * @see XgScope_Push()
 */
XgStatus XgScope_Register(XgHandle h, XgScopeDestroyFn destroy, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_CORE_SCOPE_H */
