/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AppScope.h
 *  模块:   app（L9 应用与扩展） / internal（作用域登记的层内接线）
 *  职责:   L9 对象表与"作用域代号"引擎之间的登记通道（创建即登记 ⇒ 作用域退出即失效）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **登记通道用"注入"而非直连**：作用域引擎住在 L0 Core，而 L0 的对象表与引擎都是
 *      **Core 私有头**（门禁 G4：Internal 私有头只在本层内可见）⇒ L9 引用不到 ⇒ 直连
 *      只能走公共头 `include/XGUI/Core/Scope.h`（批次 6 公共面冻结窗口再落）。
 *      ⇒ 在冻结窗口内，本层用**函数指针**留一个接线位（与 Shell 的"嵌套循环驱动者
 *      注入"同一手法）：未绑定 ⇒ 登记是空操作（行为与今天完全一致，不引入半成品路径）。
 *
 *      **L9 的失效靠"销毁槽位"兑现**：L9 槽位被销毁 ⇒ `live=false` ⇒ 句柄解析返回
 *      `XG_STALE_HANDLE` ⇒ 宿主"嵌套结束后重新校验"（10 篇 §4.2 / F-17）自然失败 ⇒
 *      **不另造一套"失效标记"，也不新增错误码**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XgAppScopeDestroyFn、XgAppScopeRegisterFn、XgI_AppScope_*
 *  不变量: 绑定前登记为空操作（不改变任何对象的有效性）；绑定后创建的每个 L9 对象
 *          都恰好登记一次（登记失败 ⇒ 对象被销毁且错误上抛）
 *  线程:   接线位是**进程级**（写入一次后只读）；登记调用发生在对象的创建线程上
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：L9 作用域登记接线）
 *============================================================================*/
#ifndef XGUI_APP_INTERNAL_APPSCOPE_H
#define XGUI_APP_INTERNAL_APPSCOPE_H

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 作用域内对象的销毁回调（L9 侧：销毁槽位）
typedef void (*XgAppScopeDestroyFn)(XgHandle h, void* user);

/// 作用域登记通道（与 L0 引擎的 `XgScope_Register` 同签名）
typedef XgStatus (*XgAppScopeRegisterFn)(XgHandle h, XgAppScopeDestroyFn destroy, void* user);

/**
 * @brief 绑定作用域登记通道（接线位）。[INTERNAL]
 * @param[in] fn 登记通道（可空 ⇒ 解除绑定；解除后登记为空操作）。
 * @note 批次 6 公共面 `XgScope_Register` 落地后，由 L9 的初始化路径绑定它。
 */
void XgI_AppScope_SetRegisterFn(XgAppScopeRegisterFn fn);

/**
 * @brief 把一个 L9 对象登记进当前作用域。[INTERNAL]
 * @param[in] h 新建对象的句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_OVERFLOW 登记区已满（**未登记** ⇒ 调用方须销毁刚建的对象并上抛错误）。
 * @note 当前没有作用域 ⇒ 直接成功且不登记（对象不受任何作用域约束）。
 * @note 登记失败 ⇒ 调用方**必须**销毁刚建的对象（否则留下"没被登记的对象"）。
 */
XgStatus XgI_AppScope_Register(XgHandle h);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_INTERNAL_APPSCOPE_H */
