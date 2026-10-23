/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ShellPolicy.h
 *  模块:   shell（L8 窗口外壳） / internal（窗口外壳策略与模态栈）
 *  职责:   每窗口的外壳策略记录、装饰协商、标题栏布局与模态栈
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：只在本层（Shell）内可见。
 *      **"平台窗口"与"外壳策略"是两件事**：窗口是 **L1 平台**的对象（原生
 *      窗口、几何、可见性、标题），外壳层**不创建窗口、不复制窗口状态**。
 *      本模块保存的是**每个窗口的外壳策略**：装饰模式协商结果、自绘标题栏
 *      布局、按钮可见性、模态归属。策略以**平台窗口句柄为键**，句柄本身是
 *      **外部令牌**（borrowed 视图，窗口销毁即失效）。
 *
 *      **窗口句柄的校验规则（三段）**：
 *        ① 空句柄 ⇒ XG_BAD_PARAM；
 *        ② 句柄落在 L8 自己的对象表里（菜单/菜单项/托盘）⇒ XG_BAD_PARAM
 *           （把菜单当窗口传是调用方的错，不是"悬空"）；
 *        ③ 否则按"**首次使用即纳入外壳管辖**"处理：查不到策略记录时新建一条，
 *           绑定当前线程；能在 L0 对象表里解析为窗口类的，额外采用对象表记录
 *           的亲和线程，并在对象表报告悬空时返回 XG_STALE_HANDLE。
 *
 *      **契约缺口（如实登记）**：L1 的窗口 API 目前仍是骨架期桩，L0 对象表
 *      也未登记窗口 ⇒ 窗口句柄 today 只能当**不透明令牌**处理，L8 无法观察
 *      平台窗口的销毁。待 L1 把窗口登记进 L0 对象表后，本模块的 ③ 分支自动
 *      获得悬空检测与权威亲和线程。
 *------------------------------------------------------------------------------
 *  依赖:   shell/shell、shell/titlebar、core/status、core/thread（仅本层可见）
 *  导出:   XgShellWindowPolicy、XgI_ShellPolicy_*
 *  不变量: 模态栈深度 <= 8；同一时刻至多一个顶层模态；模态栈后进先出；
 *          每个窗口至多一条策略记录
 *  线程:   策略表 thread-affine（记录绑定首次使用它的线程；跨线程 ⇒
 *          XG_WRONG_THREAD）；模态栈归属 UI 线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：窗口策略与模态栈）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_SHELL_INTERNAL_SHELLPOLICY_H
#define XGUI_SHELL_INTERNAL_SHELLPOLICY_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Shell/Shell.h"
#include "XGUI/Shell/TitleBar.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 每窗口的外壳策略（**策略**，不是窗口：窗口本体归 L1 平台）
typedef struct XgShellWindowPolicy {
    XgWindow        window;          ///< 平台窗口句柄（外部令牌，borrowed 视图）
    XgThreadId      affinity;        ///< 亲和线程（首次使用该窗口的线程）
    XgShellDecor    requestedDecor;  ///< 请求的装饰模式
    XgShellDecor    effectiveDecor;  ///< 协商后实际生效的装饰模式
    XgShellMode     mode;            ///< 外壳模式
    XgTitleBarLayout layout;         ///< 自绘标题栏布局（as set）
    bool            hasLayout;       ///< 是否已设置自绘布局
    bool            buttonVisible[3];///< 三个标题栏按钮的可见性
    bool            coreBacked;      ///< 窗口是否登记在 L0 对象表（可判悬空）
} XgShellWindowPolicy;

/**
 * @brief 解析窗口句柄为策略记录（**首次使用即建档**）。[INTERNAL]
 * @param[in]  window 平台窗口句柄。
 * @param[out] out    策略记录指针（**borrowed**：随策略表存活；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄为空、指向 L8 自有对象、或不是窗口。
 * @retval XG_STALE_HANDLE 已登记的窗口在 L0 对象表里失效。
 * @retval XG_WRONG_THREAD 记录属于其它线程。
 * @retval XG_OVERFLOW     窗口策略表已满（XG_SHELL_MAX_WINDOWS）。
 */
XgStatus XgI_ShellPolicy_ResolveWindow(XgWindow window, XgShellWindowPolicy** out);

/**
 * @brief 记录自绘标题栏布局并完成装饰协商。[INTERNAL]
 * @param[in]  window   平台窗口句柄。
 * @param[in]  layout   布局描述（调用方已校验字段合法性）。
 * @param[out] effective 协商后的实际装饰模式（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄无效。
 * @retval XG_WRONG_THREAD 记录属于其它线程。
 * @retval XG_UNSUPPORTED  平台不允许自绘标题栏（**已降级为原生装饰**）。
 */
XgStatus XgI_ShellPolicy_ApplyLayout(XgWindow window, const XgTitleBarLayout* layout,
                                      XgShellDecor* effective);

/**
 * @brief 读回自绘标题栏的有效布局（隐藏按钮以 -1 呈现）。[INTERNAL]
 * @param[in]  window 平台窗口句柄。
 * @param[out] out    布局输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄无效。
 * @retval XG_UNSUPPORTED  该窗口用原生标题栏（无自绘布局）。
 * @retval XG_WRONG_THREAD 记录属于其它线程。
 */
XgStatus XgI_ShellPolicy_AskLayout(XgWindow window, XgTitleBarLayout* out);

/**
 * @brief 设置标题栏按钮的可见性（**只改自绘外观，不改平台行为**）。[INTERNAL]
 * @param[in] window  平台窗口句柄。
 * @param[in] button  按钮标识（调用方已校验）。
 * @param[in] visible 是否可见。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄无效。
 * @retval XG_UNSUPPORTED  该窗口用原生标题栏（该设置无效）。
 * @retval XG_WRONG_THREAD 记录属于其它线程。
 */
XgStatus XgI_ShellPolicy_SetButtonVisible(XgWindow window, XgTitleBarButton button, bool visible);

/**
 * @brief 推入模态作用域。[INTERNAL]
 * @param[in] window 模态所属窗口句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄无效。
 * @retval XG_OVERFLOW     模态栈已达上限（8）。
 * @retval XG_WRONG_THREAD 模态栈属于其它线程。
 */
XgStatus XgI_ShellPolicy_PushModal(XgWindow window);

/**
 * @brief 弹出模态作用域（严格后进先出）。[INTERNAL]
 * @param[in] window 模态所属窗口句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄无效。
 * @retval XG_NOT_FOUND     栈空或栈顶不是该窗口（栈不匹配）。
 * @retval XG_WRONG_THREAD 模态栈属于其它线程。
 */
XgStatus XgI_ShellPolicy_PopModal(XgWindow window);

/**
 * @brief 查询模态栈深度。[INTERNAL]
 * @param[out] depth 深度输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    depth 为空。
 * @retval XG_WRONG_THREAD 模态栈属于其它线程。
 */
XgStatus XgI_ShellPolicy_QueryModalDepth(int32_t* depth);

/**
 * @brief 清空窗口策略表与模态栈（进程退出或测试复位用）。[INTERNAL]
 */
void XgI_ShellPolicy_Shutdown(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_SHELL_INTERNAL_SHELLPOLICY_H */
