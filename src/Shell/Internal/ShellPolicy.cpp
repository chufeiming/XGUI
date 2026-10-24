/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ShellPolicy.cpp
 *  模块:   shell（L8 窗口外壳） / internal（窗口外壳策略实现）
 *  职责:   每窗口的外壳策略记录、装饰协商、标题栏布局与模态栈
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **受控的全局可变状态（文件头登记的例外）**：策略表与模态栈用**函数内
 *      static** 持有，由 L8 的层内互斥量保护。
 *
 *      **装饰协商的顺序不可颠倒**：先把"请求自绘"记进策略表，再问平台能力
 *      提供者，最后把结果写进 `effectiveDecor`。于是无论平台允许与否，
 *      `XgShell_AskActualDecor` 都能给出**真值**——请求 ≠ 结果，但结果一定
 *      可查（25 篇 §2）。
 *
 *      **模态栈严格后进先出**：`PopModal` 传入非栈顶窗口时返回 XG_NOT_FOUND，
 *      而不是默默弹出栈顶——栈错乱会导致"关掉了错误的窗口"。
 *------------------------------------------------------------------------------
 *  依赖:   shell/internal/shellpolicy、shell/internal/shellstore、
 *          shell/internal/shellbackend、core/class、core/thread
 *  导出:   XgI_ShellPolicy_*
 *  不变量: 模态栈深度 <= 8；后进先出；每窗口至多一条策略记录
 *  线程:   策略表 thread-affine；模态栈归属 UI 线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：窗口策略与模态栈）
 *      2026-10-24  rev2  E0 失败契约：降级路径返回 XG_UNSUPPORTED 且**不写** `effective`
 *============================================================================*/
#include "Shell/Internal/ShellPolicy.h"

#include <string.h>

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Class.h"

namespace {

/* ── 模态栈（归属 UI 线程；深度上限 8） ─────────────────────────────────── */
struct ModalStack {
    XgWindow    entries[XG_SHELL_MODAL_MAX_DEPTH];  ///< 栈底 → 栈顶
    uint32_t    count;                              ///< 当前深度
    XgThreadId  owner;                              ///< 归属线程（未拥有 = 0）
};

/* ── 进程级策略表（受控的全局可变状态：函数内 static + 层内互斥量） ────── */
struct PolicyTable {
    XgShellWindowPolicy windows[XG_SHELL_MAX_WINDOWS];  ///< 窗口策略记录
    uint32_t             windowCount;                    ///< 已用记录数
    ModalStack           modal;                          ///< 模态栈
};

PolicyTable& policyTable() {
    static PolicyTable table;
    return table;
}

/// 默认可编辑标题栏布局（最小化 / 最大化 / 关闭，30 逻辑像素）。
XgTitleBarLayout defaultTitleBarLayout() {
    XgTitleBarLayout layout;
    memset(&layout, 0, sizeof(layout));
    layout.structSize = static_cast<int32_t>(sizeof(XgTitleBarLayout));
    layout.buttonOrder[0] = XG_TITLEBAR_MINIMIZE;
    layout.buttonOrder[1] = XG_TITLEBAR_MAXIMIZE;
    layout.buttonOrder[2] = XG_TITLEBAR_CLOSE;
    layout.buttonSize = 30;
    layout.reserved = 0;
    return layout;
}

/// 查策略记录（线性扫描；窗口数上限 256，线性扫描的代价可忽略）。
XgShellWindowPolicy* findPolicy(PolicyTable& table, XgWindow window) {
    for (uint32_t i = 0; i < table.windowCount; ++i) {
        if (table.windows[i].window == window) {
            return &table.windows[i];
        }
    }
    return nullptr;
}

} // namespace

XgStatus XgI_ShellPolicy_ResolveWindow(XgWindow window, XgShellWindowPolicy** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_IsNull(window)) {
        return XG_BAD_PARAM;
    }

    /* ① L8 自有对象（菜单/菜单项/托盘）不是窗口 */
    XgShellSlot* own = nullptr;
    if (XgI_ShellStore_Resolve(window, XG_SHELL_OBJ_NONE, &own) == XG_OK) {
        return XG_BAD_PARAM;
    }

    PolicyTable& table = policyTable();
    XgShellWindowPolicy* found = findPolicy(table, window);
    if (found != nullptr) {
        /* ② 已建档：登记在 L0 对象表里的窗口一旦失效 ⇒ 悬空 */
        if (found->coreBacked) {
            XgClass cls = XG_CLASS_INVALID;
            if (XgObject_Class(static_cast<XgObject>(window), &cls) != XG_OK) {
                return XG_STALE_HANDLE;
            }
        }
        const XgStatus affinity = XgThread_AssertAffinity(found->affinity);
        if (affinity != XG_OK) {
            return affinity;
        }
        *out = found;
        return XG_OK;
    }

    /* ③ 首次使用：能解析为 L0 对象表里的窗口则采用对象表的类与亲和线程 */
    XgClass cls = XG_CLASS_INVALID;
    const XgStatus resolved = XgObject_Class(static_cast<XgObject>(window), &cls);
    XgThreadId affinity = XgThread_Current();
    bool coreBacked = false;
    if (resolved == XG_OK) {
        if (cls != XG_CLASS_WINDOW) {
            return XG_BAD_PARAM;
        }
        coreBacked = true;
        XgThreadId storeAffinity = XG_THREAD_INVALID;
        if (XgObject_Affinity(static_cast<XgObject>(window), &storeAffinity) == XG_OK &&
            storeAffinity != XG_THREAD_INVALID) {
            affinity = storeAffinity;
        }
    } else if (resolved != XG_STALE_HANDLE) {
        /* 跨分区等：不是本层可管辖的窗口 */
        return XG_BAD_PARAM;
    }
    const XgStatus affinityCheck = XgThread_AssertAffinity(affinity);
    if (affinityCheck != XG_OK) {
        return affinityCheck;
    }

    if (table.windowCount >= XG_SHELL_MAX_WINDOWS) {
        return XG_OVERFLOW;
    }
    XgShellWindowPolicy& policy = table.windows[table.windowCount];
    memset(&policy, 0, sizeof(policy));
    policy.window = window;
    policy.affinity = affinity;
    policy.requestedDecor = XG_SHELL_DECOR_DEFAULT;
    policy.effectiveDecor = XG_SHELL_DECOR_DEFAULT;
    policy.mode = XG_SHELL_MODE_NORMAL;
    policy.layout = defaultTitleBarLayout();
    policy.hasLayout = false;
    policy.buttonVisible[0] = true;
    policy.buttonVisible[1] = true;
    policy.buttonVisible[2] = true;
    policy.coreBacked = coreBacked;
    table.windowCount += 1u;
    *out = &policy;
    return XG_OK;
}

XgStatus XgI_ShellPolicy_ApplyLayout(XgWindow window, const XgTitleBarLayout* layout,
                                      XgShellDecor* effective) {
    if (layout == nullptr) {
        return XG_BAD_PARAM;
    }
    XgShellWindowPolicy* policy = nullptr;
    const XgStatus st = XgI_ShellPolicy_ResolveWindow(window, &policy);
    if (st != XG_OK) {
        return st;
    }

    policy->requestedDecor = XG_SHELL_DECOR_NONE;

    XgShellDecorProviderFn provider = nullptr;
    void* user = nullptr;
    XgI_Shell_AskDecorProvider(&provider, &user);
    const bool allowSelfDraw = (provider == nullptr) ? true : provider(user);
    if (!allowSelfDraw) {
        /* 平台不允许自绘标题栏 ⇒ 降级到原生（不静默忽略：返回 MILD 级错误码）
           ⚠ **失败路径不写 `*effective`**（E0 通则，且与 ShellPolicy.h 的
           `@param[out] effective …（失败时不写）` 一致）：降级结果只落在**内部**
           策略状态上（`effectiveDecor` / `hasLayout`），由成功出口对外报。 */
        policy->effectiveDecor = XG_SHELL_DECOR_NATIVE;
        policy->hasLayout = false;
        return XG_UNSUPPORTED;
    }

    policy->effectiveDecor = XG_SHELL_DECOR_NONE;
    policy->hasLayout = true;
    policy->layout = *layout;
    policy->buttonVisible[0] = true;
    policy->buttonVisible[1] = true;
    policy->buttonVisible[2] = true;
    if (effective != nullptr) {
        *effective = policy->effectiveDecor;
    }
    return XG_OK;
}

XgStatus XgI_ShellPolicy_AskLayout(XgWindow window, XgTitleBarLayout* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgShellWindowPolicy* policy = nullptr;
    const XgStatus st = XgI_ShellPolicy_ResolveWindow(window, &policy);
    if (st != XG_OK) {
        return st;
    }
    if (!policy->hasLayout) {
        return XG_UNSUPPORTED;  /* 原生标题栏：无自绘布局 */
    }
    XgTitleBarLayout layout = policy->layout;
    layout.structSize = static_cast<int32_t>(sizeof(XgTitleBarLayout));
    for (int32_t i = 0; i < 3; ++i) {
        const int32_t button = layout.buttonOrder[i];
        if (button < 0 || button > XG_TITLEBAR_CLOSE) {
            continue;  /* 非法值不会入库（写入时已校验）；此处只做防御 */
        }
        if (!policy->buttonVisible[button]) {
            layout.buttonOrder[i] = -1;
        }
    }
    *out = layout;
    return XG_OK;
}

XgStatus XgI_ShellPolicy_SetButtonVisible(XgWindow window, XgTitleBarButton button, bool visible) {
    if (button < XG_TITLEBAR_MINIMIZE || button > XG_TITLEBAR_CLOSE) {
        return XG_BAD_PARAM;
    }
    XgShellWindowPolicy* policy = nullptr;
    const XgStatus st = XgI_ShellPolicy_ResolveWindow(window, &policy);
    if (st != XG_OK) {
        return st;
    }
    if (!policy->hasLayout) {
        return XG_UNSUPPORTED;  /* 原生标题栏：该设置无效 */
    }
    policy->buttonVisible[button] = visible;
    return XG_OK;
}

XgStatus XgI_ShellPolicy_PushModal(XgWindow window) {
    XgShellWindowPolicy* policy = nullptr;
    const XgStatus st = XgI_ShellPolicy_ResolveWindow(window, &policy);
    if (st != XG_OK) {
        return st;
    }
    ModalStack& stack = policyTable().modal;
    if (stack.count == 0u) {
        stack.owner = XgThread_Current();
    } else if (stack.owner != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    if (stack.count >= XG_SHELL_MODAL_MAX_DEPTH) {
        return XG_OVERFLOW;
    }
    stack.entries[stack.count] = window;
    stack.count += 1u;
    return XG_OK;
}

XgStatus XgI_ShellPolicy_PopModal(XgWindow window) {
    XgShellWindowPolicy* policy = nullptr;
    const XgStatus st = XgI_ShellPolicy_ResolveWindow(window, &policy);
    if (st != XG_OK) {
        return st;
    }
    ModalStack& stack = policyTable().modal;
    if (stack.count == 0u) {
        return XG_NOT_FOUND;  /* 栈空：栈顶不是该窗口 */
    }
    if (stack.owner != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    if (stack.entries[stack.count - 1u] != window) {
        return XG_NOT_FOUND;  /* 栈不匹配：绝不默默弹出栈顶 */
    }
    stack.count -= 1u;
    if (stack.count == 0u) {
        stack.owner = XG_THREAD_INVALID;
    }
    return XG_OK;
}

XgStatus XgI_ShellPolicy_QueryModalDepth(int32_t* depth) {
    if (depth == nullptr) {
        return XG_BAD_PARAM;
    }
    const ModalStack& stack = policyTable().modal;
    if (stack.count > 0u && stack.owner != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    *depth = static_cast<int32_t>(stack.count);
    return XG_OK;
}

void XgI_ShellPolicy_Shutdown(void) {
    PolicyTable& table = policyTable();
    table.windowCount = 0u;
    table.modal.count = 0u;
    table.modal.owner = XG_THREAD_INVALID;
}
