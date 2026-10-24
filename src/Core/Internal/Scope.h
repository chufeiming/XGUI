/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Scope.h
 *  模块:   core（L0 底座） / scope（作用域代号与作用域内对象登记）
 *  职责:   跨层共享的"作用域代号"引擎：作用域栈、代号发放、作用域内对象登记与失效
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **公共面已落地（批次 7）**：跨层接缝的**唯一**契约面是
 *      `include/XGUI/Core/Scope.h`（`XgScope_Push` / `XgScope_Pop` / `XgScope_Register`
 *      ＋ `XgScopeEpoch` / `XG_SCOPE_NO_EPOCH` / `XG_SCOPE_MAX_DEPTH` / `XgScopeDestroyFn`）
 *      ⇒ 本头**不再重复定义**那四项（同名两份真相 ⇒ 必然漂移）⇒ 改为 include 那份公共头
 *      （方向合法：层内私有头 → 公共头）。
 *
 *      **公共面不导出"当前代号"**：跨层消费者只**登记对象**（`XgScope_Register`）、
 *      不读当前代号 ⇒ `XgI_Scope_Current` / `XgI_Scope_Depth` 仍是 Core 私有面
 *      （把它们导出 ⇒ 把内部实现细节冻结进 ABI）。
 *
 *      **代号是跨层共享的"值"，故住在最低层（L0）**：作用域代号要被 L7/L8/L9 各层在
 *      "创建对象"的那一刻读到，而依赖只允许向下 ⇒ 代号只能住在人人可见的最底层。
 *------------------------------------------------------------------------------
 *  依赖:   core/scope（公共面；含 core/status、core/handle）
 *  导出:   XgScopeEpoch、XgScopeDestroyFn、XgScope_Push/Pop/Register（经公共头）、
 *          XgI_Scope_Current/Depth/RegisteredCount/Reset
 *  不变量: 同一线程的栈深度 ∈ [0, XG_SCOPE_MAX_DEPTH]；代号非 0 且进程内不重复；
 *          登记项只属于压入它的那一层作用域（内层退出不影响外层登记的对象）；
 *          登记项的销毁顺序恒为登记的逆序
 *  线程:   作用域栈与登记表线程私有；代号计数器原子（跨线程唯一）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：跨层作用域代号引擎）
 *      2026-10-24  rev2  公共面接线：删同名重复定义，改 include 公共头
 *============================================================================*/
#ifndef XGUI_CORE_INTERNAL_SCOPE_H
#define XGUI_CORE_INTERNAL_SCOPE_H

#include <stdint.h>

#include "XGUI/Core/Scope.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 登记区总容量上限（跨所有嵌套层共享）
///
/// 限额前置：登记前检查 ⇒ 超限返回 `XG_OVERFLOW`，调用方必须销毁刚建的对象并把错误
/// 上抛（不得留下"没被登记的对象"——那会让它在作用域退出后仍然有效）。
///
/// ⚠ **层内私有**：登记区容量是最易随性能调优漂移的内部数字 ⇒ **不公开**
/// （公开即冻结进 ABI ⇒ 一次调优就要升 minor 版本 ＋ 重拍快照）。
#define XG_SCOPE_MAX_REGISTRY 4096u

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
