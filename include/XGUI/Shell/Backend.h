/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Backend.h
 *  模块:   shell（L8 窗口外壳） / backend（宿主注入面）
 *  职责:   弹出流程的两个宿主注入点的公共注册面（呈现者 + 嵌套循环驱动者）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **注入而非直连**：嵌套事件循环的实现住在 L9（`XgLoop`），而依赖只允许向下
 *      （L8 不能向上依赖 L9，`tools/depscan.py` 是硬门禁）⇒ 只能**注入**。
 *
 *      **本头只暴露"弹出流程"的两个注入点**：菜单**呈现者**（谁来画）与**嵌套事件
 *      循环驱动者**（谁来跑内层循环）。托盘/通知/装饰后端的注入面**不在本批**
 *      （它们仍是 L8 层内面；将来若要公开，另按纯追加起议题）。
 *
 *      **注册项带 `structSize`（向前兼容）**：宿主与内核的版本可能不同 ⇒ 注册项按
 *      **范围**判定（`structSize` 小于内核已知字段长度 ⇒ 拒收并报 `XG_BAD_PARAM`；
 *      更大 ⇒ 尾部是宿主新增的字段、内核忽略）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、shell/menu（仅用其冻结类型）
 *  导出:   XgMenuPresenterFn、XgMenuNestedLoopFn、XgMenuPopupRequest、
 *          XgMenuPresenterDesc、XgMenuNestedLoopDesc、
 *          XgMenu_SetPresenter、XgMenu_SetNestedLoopProvider
 *  不变量: 同一时刻呈现者至多注册一个、驱动者至多注册一个；注销后注册项立即为空；
 *          注册项的 `user` 与回调为**borrowed**（须在注销前有效）
 *  线程:   注册表加锁（进程级共享）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 7 公共面：弹出流程的宿主注入面）
 *============================================================================*/
#ifndef XGUI_SHELL_BACKEND_H
#define XGUI_SHELL_BACKEND_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Menu.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 菜单呈现者：把菜单模型交给宿主呈现。[STABLE]
 *
 * @param[in] user   透传上下文（注册时给定的 `user`）。
 * @param[in] menu   待呈现的菜单模型。
 * @param[in] parent 父窗口。
 * @param[in] x      弹出位置 x（父窗口逻辑坐标）。
 * @param[in] y      弹出位置 y（父窗口逻辑坐标）。
 * @return XgStatus 呈现成功返回 XG_OK；失败码**原样上抛**给 `XgMenu_ShowContext` 的调用方。
 * @note 呈现者**不负责**嵌套事件循环（那是驱动者的事）；未注册驱动者时由呈现者自带循环。
 * @note 呈现者在**锁外**被调用（呈现者可能回调内核 ⇒ 持锁即自死锁）。
 */
typedef XgStatus (*XgMenuPresenterFn)(void* user, XgMenu menu, XgWindow parent,
                                       int32_t x, int32_t y);

/**
 * @brief 弹出请求（呈现与嵌套循环的输入；**宿主只读**）。[STABLE]
 *
 * @note `structSize` **打头**且按**范围**判定（不是精确相等）：宿主只读
 *       `[0, structSize)`；内核声明的长度**更大** ⇒ 尾部是内核新增的字段、宿主忽略；
 *       **更小** ⇒ 宿主读不到自己已知的字段 ⇒ 拒收。
 * @note 本结构由内核构造并传给驱动者；驱动者**不得修改**它。
 */
typedef struct XgMenuPopupRequest {
    uint32_t structSize;  ///< 本结构长度（字节）；宿主按**范围**判定，只读 [0, structSize)
    XgMenu   menu;        ///< 待弹出的菜单模型
    XgWindow parent;      ///< 父窗口
    int32_t  x;           ///< 弹出位置 x（父窗口逻辑坐标）
    int32_t  y;           ///< 弹出位置 y（父窗口逻辑坐标）
    uint32_t depth;       ///< 弹出嵌套深度（1 = 最外层弹出）
} XgMenuPopupRequest;

/**
 * @brief 嵌套事件循环驱动者：进入**一层**嵌套事件循环，直到弹出被关闭。[STABLE]
 *
 * @param[in] user    透传上下文（注册时给定的 `user`）。
 * @param[in] request 弹出请求（**只读**；`request->depth` = 弹出嵌套深度）。
 * @return XgStatus 嵌套循环正常结束返回 XG_OK；失败码**原样上抛**。
 * @note 驱动者返回即"**弹出已结束**"；宿主在菜单关闭时**请求退出当前嵌套作用域**
 *       （如 L9 的 `XgLoop_Quit`）⇒ 内层退出**不波及外层**。
 * @note 驱动者**不负责呈现**（呈现由呈现者负责）。
 */
typedef XgStatus (*XgMenuNestedLoopFn)(void* user, XgMenuPopupRequest* request);

/**
 * @brief 菜单呈现者的注册项（**borrowed**）。[STABLE]
 *
 * @note `structSize` **打头**且按**范围**判定：必须 **>=** 本结构的已知长度；
 *       更大 ⇒ 尾部是宿主新增的字段、内核忽略。
 */
typedef struct XgMenuPresenterDesc {
    uint32_t         structSize;  ///< 本结构长度（字节）；必须 >= sizeof 本结构的已知字段
    XgMenuPresenterFn fn;         ///< 呈现回调；NULL 表示**注销**
    void*             user;       ///< 透传上下文（可空；**borrowed**）
} XgMenuPresenterDesc;

/**
 * @brief 嵌套事件循环驱动者的注册项（**borrowed**）。[STABLE]
 *
 * @note `structSize` **打头**且按**范围**判定：必须 **>=** 本结构的已知长度；
 *       更大 ⇒ 尾部是宿主新增的字段、内核忽略。
 */
typedef struct XgMenuNestedLoopDesc {
    uint32_t            structSize;  ///< 本结构长度（字节）；必须 >= sizeof 本结构的已知字段
    XgMenuNestedLoopFn  fn;          ///< 驱动者回调；NULL 表示**注销**
    void*               user;        ///< 透传上下文（可空；**borrowed**）
} XgMenuNestedLoopDesc;

/**
 * @brief 注册菜单呈现者（**borrowed**：回调与 `user` 须在注销前有效）。[STABLE]
 * @param[in] desc 呈现者注册项（**不得为空**）；`desc->fn` 为 NULL 表示**注销**。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM desc 为空，或 desc->structSize 小于内核已知字段长度。
 * @note **幂等覆盖**：后注册者胜；注册后**立即生效**（下一次 `XgMenu_ShowContext` 用新呈现者）。
 * @note 未注册呈现者 ⇒ `XgMenu_ShowContext` 返回 `XG_UNSUPPORTED`（**如实报告，不假装弹出**）。
 * @see XgMenu_SetNestedLoopProvider()
 */
XgStatus XgMenu_SetPresenter(const XgMenuPresenterDesc* desc);

/**
 * @brief 注册嵌套事件循环驱动者（**borrowed**：回调与 `user` 须在注销前有效）。[STABLE]
 * @param[in] desc 驱动者注册项（**不得为空**）；`desc->fn` 为 NULL 表示**注销**。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM desc 为空，或 desc->structSize 小于内核已知字段长度。
 * @note 驱动者返回即"**弹出已结束**"；返回码**原样上抛**给 `XgMenu_ShowContext` 的调用方。
 * @note 驱动者**必须**在弹出所在线程（UI 线程）执行；跨线程调用 L9 的事件循环会得到
 *       `XG_WRONG_THREAD` ⇒ 驱动者**必须原样上抛，不得吞掉**。
 * @note 未注册驱动者 ⇒ `XgMenu_ShowContext` **只呈现、不进入**内核驱动的嵌套循环
 *       （由呈现者自带循环）——**如实报告，不假装弹出**。
 * @see XgMenu_SetPresenter()
 */
XgStatus XgMenu_SetNestedLoopProvider(const XgMenuNestedLoopDesc* desc);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_SHELL_BACKEND_H */
