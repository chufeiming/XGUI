/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Shell.cpp
 *  模块:   shell（L8 窗口外壳） / shell（外壳服务聚合）
 *  职责:   Shell/Shell.h 全部导出：实际装饰模式查询与模态栈
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **"平台窗口"与"外壳策略"的界**：窗口是 **L1 平台**的对象（原生窗口、
 *      几何、可见性、标题、状态位），本层**不创建窗口、不复制窗口状态**。
 *      外壳层持有的是**每个窗口的外壳策略**：装饰协商结果、自绘标题栏布局、
 *      按钮可见性、模态归属。策略以平台窗口句柄为键；句柄是**外部令牌**
 *      （borrowed 视图，窗口销毁即失效）。
 *
 *      **请求 ≠ 结果**：自绘标题栏可能被平台拒绝（Wayland 不允许客户端自绘
 *      标题栏）⇒ 降级为原生装饰并让上层可查（`XgShell_AskActualDecor`）。
 *      上层**必须**读实际值，不能假设请求被满足——否则会出现"标题栏画了两遍"。
 *
 *      **模态栈归属 UI 线程**：栈非空后即绑定首次推入的线程；其它线程访问
 *      返回 XG_WRONG_THREAD（而不是默默改栈）。栈深上限 8（25 篇 §3.3）。
 *------------------------------------------------------------------------------
 *  依赖:   shell/shell、shell/internal/shellpolicy、shell/internal/shellstore
 *  导出:   XgShell_AskActualDecor/PushModal/PopModal/QueryModalDepth
 *  不变量: 模态栈深度 <= 8；严格后进先出；同一时刻至多一个顶层模态
 *  线程:   thread-affine（模态栈归属 UI 线程；策略记录绑定首次使用的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：装饰协商与模态栈）
 *============================================================================*/
#include "Shell/Internal/ShellPolicy.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Shell/Shell.h"

XgStatus XgShell_AskActualDecor(XgWindow window, XgShellDecor* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_IsNull(window)) {
        return XG_BAD_PARAM;
    }
    XgI_Shell_Lock();
    XgShellWindowPolicy* policy = nullptr;
    const XgStatus st = XgI_ShellPolicy_ResolveWindow(window, &policy);
    XgShellDecor decor = XG_SHELL_DECOR_DEFAULT;
    if (st == XG_OK) {
        decor = policy->effectiveDecor;
    }
    XgI_Shell_Unlock();
    if (st != XG_OK) {
        return st;
    }
    *out = decor;
    return XG_OK;
}

XgStatus XgShell_PushModal(XgWindow window) {
    if (XgHandle_IsNull(window)) {
        return XG_BAD_PARAM;
    }
    XgI_Shell_Lock();
    const XgStatus st = XgI_ShellPolicy_PushModal(window);
    XgI_Shell_Unlock();
    return st;
}

XgStatus XgShell_PopModal(XgWindow window) {
    if (XgHandle_IsNull(window)) {
        return XG_BAD_PARAM;
    }
    XgI_Shell_Lock();
    const XgStatus st = XgI_ShellPolicy_PopModal(window);
    XgI_Shell_Unlock();
    return st;
}

XgStatus XgShell_QueryModalDepth(int32_t* depth) {
    if (depth == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_Shell_Lock();
    const XgStatus st = XgI_ShellPolicy_QueryModalDepth(depth);
    XgI_Shell_Unlock();
    return st;
}
