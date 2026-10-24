/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AppScope.h
 *  模块:   app（L9 应用与扩展） / internal（作用域登记的层内接线）
 *  职责:   L9 对象表与"作用域代号"引擎之间的登记通道（创建即登记 ⇒ 作用域退出即失效）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **登记通道的类型统一到公共契约**：销毁回调用**公共** `XgScopeDestroyFn`
 *      （`include/XGUI/Core/Scope.h`，批次 7 已冻结），通道类型与公共面 `XgScope_Register`
 *      **逐字同签名** ⇒ 绑定 `&XgScope_Register` 时**零转型、零手写原型**；层内不再自带
 *      第二份回调类型声明 ⇒ 两份声明不会各自漂移。
 *
 *      **绑定点显式，生产路径已接上**：`XgI_AppScope_BindPublicScope()` 把通道绑到公共面
 *      `XgScope_Register`（**零转型**）；L9 的**生产初始化路径**（`XgApplication_Create`，
 *      见 `src/App/Application.cpp`）在应用实例建成**之后**调用它 ⇒ 此后由应用创建的 L9
 *      对象在**活动作用域**内创建时参与作用域失效（作用域退出 ⇒ 对象被销毁 ⇒ 句柄解析
 *      返回 `XG_STALE_HANDLE`）。**未绑定时登记是空操作**（对象不受任何作用域约束）。
 *      ★ **MILD 降级按严重级判定**：通道回 **MILD**（`XgStatus_Severity(st) == XG_SEV_MILD`，
 *      含 `XG_NOT_IMPLEMENTED` / `XG_UNSUPPORTED`）⇒ 登记**跳过该路径**（不登记、不上抛）
 *      ⇒ 对象照常创建；**真实失败码**仍**如实上抛**。⚠ 这与"未绑定 ⇒ 空操作"是**两条不同
 *      的路径**（前者通道**被问过并回了 MILD**，后者通道**根本没被问过**）。
 *
 *      **本进程内首次创建**的应用实例是根对象，不参与作用域失效；此后创建的实例若在
 *      活动作用域内创建，**参与**作用域失效（残差已登记：作用域退出时其槽位与事件
 *      循环一并释放，宿主句柄随即悬空 ⇒ 宿主**不得**在活动作用域内创建第二个应用实例）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/scope（公共面）
 *  导出:   XgAppScopeChannelFn、XgI_AppScope_*
 *  不变量: 绑定前登记为空操作（不改变任何对象的有效性）；绑定后创建的每个 L9 对象
 *          都**至多**登记一次（MILD ⇒ 跳过登记、不上抛；真实失败 ⇒ 对象被销毁且
 *          错误上抛）；通道**默认未绑定**
 *  线程:   接线位是**进程级**（写入一次后只读）；登记调用发生在对象的创建线程上
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：L9 作用域登记接线）
 *      2026-10-24  rev2  **类型统一到公共契约**（批次 8-C 同构）：删掉层内自带的销毁
 *                      回调类型与通道类型声明 ⇒ 改用公共 `XgScopeDestroyFn` ＋ 与公共面
 *                      `XgScope_Register` 同签名的通道类型；新增显式绑定面
 *                      `XgI_AppScope_BindPublicScope()` 与查询面
 *                      `XgI_AppScope_AskRegisterFn()`
 *      2026-10-24  rev3  **措辞限定**（T4 整改 C2）："根对象不参与作用域失效"改成
 *                      **有条件**陈述——只对**本进程内首次创建**的实例成立；此后创建
 *                      的实例若在活动作用域内创建则**参与**作用域失效（残差已登记：
 *                      作用域退出时其槽位与事件循环一并释放 ⇒ 宿主句柄随即悬空）。
 *                      ⚠ **仅注释**；逻辑未动。
 *      2026-10-24  rev4  **MILD 降级口径落地**（A-069 ⑩ 的裁定外推）：`XgI_AppScope_Register`
 *                      的契约补上"MILD ⇒ 跳过该路径、流程照常"（判据＝
 *                      `XgStatus_Severity(st) == XG_SEV_MILD`，**按严重级**而非逐个错误码）
 *                      + "真实失败码 ⇒ 如实上抛"；并把"未绑定 ⇒ 空操作"与"MILD 降级"
 *                      **明确区分为两条路径**（前者通道没被问过，后者被问过并回了 MILD）。
 *                      ⚠ 层内私有头 ⇒ **无 ABI 影响**（公共面零改动 ⇒ 不升 minor、不重拍快照）。
 *============================================================================*/
#ifndef XGUI_APP_INTERNAL_APPSCOPE_H
#define XGUI_APP_INTERNAL_APPSCOPE_H

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Scope.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 作用域登记通道的类型（与公共面 `XgScope_Register` **逐字同签名**）。[INTERNAL]
 * @note 销毁回调用**公共** `XgScopeDestroyFn` ⇒ 与公共面**类型同一**
 *       ⇒ 绑定 `&XgScope_Register` 时**零转型、零手写原型**。
 */
typedef XgStatus (*XgAppScopeChannelFn)(XgHandle h, XgScopeDestroyFn destroy, void* user);

/**
 * @brief 绑定作用域登记通道（接线位）。[INTERNAL]
 * @param[in] fn 登记通道（可空 ⇒ 解除绑定；解除后登记为空操作）。
 */
void XgI_AppScope_SetRegisterFn(XgAppScopeChannelFn fn);

/**
 * @brief 把作用域登记通道绑到**公共面** `XgScope_Register`（接公共契约的显式绑定点）。[INTERNAL]
 * @note 本函数是 L9 侧"接到公共作用域面"的**唯一**绑定入口：通道类型与公共面同签名
 *       ⇒ 绑定处**零转型**（层内不再手写一份回调原型）。
 * @note **默认不绑**：未调用本函数时登记是空操作（对象不受任何作用域约束）。
 * @note **生产调用点**：L9 的初始化路径 `XgApplication_Create`（`src/App/Application.cpp`）
 *       在应用实例建成之后调用它 ⇒ 绑定一旦发生，L9 对象即参与作用域失效
 *       （作用域退出 ⇒ 对象被销毁 ⇒ 句柄解析返回 `XG_STALE_HANDLE`）。
 */
void XgI_AppScope_BindPublicScope(void);

/**
 * @brief 取当前绑定的登记通道（可空 ＝ 未绑定）。[INTERNAL]
 * @return 当前通道；未绑定时返回空指针。
 * @note 供宿主/测试**读出**绑定结果（"绑定点显式"必须**可核对**，不能只写在注释里）。
 */
XgAppScopeChannelFn XgI_AppScope_AskRegisterFn(void);

/**
 * @brief 把一个 L9 对象登记进当前作用域。[INTERNAL]
 * @param[in] h 新建对象的句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_OVERFLOW 登记区已满（**未登记** ⇒ 调用方须销毁刚建的对象并上抛错误）。
 * @note 当前没有作用域 ⇒ 直接成功且不登记（对象不受任何作用域约束）。
 * @note **未绑定登记通道 ⇒ 直接成功且不登记**（通道未接 ⇒ 无作用域 ⇒ 不登记）。
 * @note ★ **MILD ⇒ 跳过该路径、流程照常**：通道回 **MILD**（`XgStatus_Severity(st) ==
 *      XG_SEV_MILD`，含 `XG_NOT_IMPLEMENTED` / `XG_UNSUPPORTED`）⇒ 返回 XG_OK、**不登记**
 *      （对象照常创建，只是不受作用域约束）⇒ 与 L7 同口径。**真实失败码原样上抛**。
 * @note 登记失败 ⇒ 调用方**必须**销毁刚建的对象（否则留下"没被登记的对象"）。
 */
XgStatus XgI_AppScope_Register(XgHandle h);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_INTERNAL_APPSCOPE_H */
