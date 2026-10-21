/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TitleBar.cpp
 *  模块:   shell（L8 窗口外壳） / titlebar（自绘标题栏）
 *  职责:   Shell/TitleBar.h 全部导出：自绘标题栏布局与按钮可见性
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **自绘标题栏必须能降级到原生**：部分平台（Wayland、macOS 部分场景）
 *      不允许客户端自绘标题栏 ⇒ `XgTitleBar_SetLayout` 在平台拒绝时返回
 *      XG_UNSUPPORTED（MILD）并把该窗口的实际装饰记为**原生**（不是静默
 *      忽略，也不是"设置了就以为生效了"）。
 *
 *      **按钮语义由平台定，视觉由宿主定**：最小化/最大化/关闭的**行为**由
 *      平台决定；本层只改**自绘外观**（隐藏按钮 = 布局里该位写成 -1），
 *      不改平台行为。
 *
 *      **布局校验前置**：structSize 不匹配、保留字段非 0、按钮标识非法或
 *      重复、按钮边长越界 ⇒ 响亮失败（XG_BAD_PARAM / XG_RANGE），不静默修正。
 *      按钮集合固定为三枚（最小化/最大化/关闭），故同一布局里不得重复。
 *------------------------------------------------------------------------------
 *  依赖:   shell/titlebar、shell/internal/shellpolicy、shell/internal/shellstore
 *  导出:   XgTitleBar_SetLayout/AskLayout/SetButtonVisible
 *  不变量: 按钮集合固定（最小化/最大化/关闭）；布局里每个按钮至多出现一次；
 *          隐藏按钮不改变平台行为
 *  线程:   thread-affine（策略记录绑定首次使用该窗口的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：自绘标题栏）
 *============================================================================*/
#include <string.h>

#include "Shell/Internal/ShellPolicy.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Shell/TitleBar.h"

namespace {

/// 标题栏按钮边长上限（逻辑像素；超限 ⇒ XG_RANGE）
constexpr int32_t kMaxTitleBarButtonSize = 256;

/// 按钮标识是否合法（-1 = 不显示；0..2 = 三个固定按钮）。
bool buttonIdIsValid(int32_t button) {
    return button == -1 || (button >= XG_TITLEBAR_MINIMIZE && button <= XG_TITLEBAR_CLOSE);
}

/// 布局里是否出现了重复按钮（-1 可重复；真实按钮至多一枚）。
bool hasDuplicateButton(const XgTitleBarLayout& layout) {
    for (int32_t i = 0; i < 3; ++i) {
        if (layout.buttonOrder[i] < 0) {
            continue;
        }
        for (int32_t j = i + 1; j < 3; ++j) {
            if (layout.buttonOrder[j] == layout.buttonOrder[i]) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

XgStatus XgTitleBar_SetLayout(XgWindow window, const XgTitleBarLayout* layout) {
    if (XgHandle_IsNull(window)) {
        return XG_BAD_PARAM;
    }
    if (layout == nullptr) {
        return XG_BAD_PARAM;
    }
    if (layout->structSize != static_cast<int32_t>(sizeof(XgTitleBarLayout))) {
        return XG_BAD_PARAM;
    }
    if (layout->reserved != 0) {
        return XG_BAD_PARAM;
    }
    for (int32_t i = 0; i < 3; ++i) {
        if (!buttonIdIsValid(layout->buttonOrder[i])) {
            return XG_BAD_PARAM;
        }
    }
    if (hasDuplicateButton(*layout)) {
        return XG_BAD_PARAM;
    }
    if (layout->buttonSize <= 0) {
        return XG_BAD_PARAM;
    }
    if (layout->buttonSize > kMaxTitleBarButtonSize) {
        return XG_RANGE;
    }

    XgI_Shell_Lock();
    XgShellDecor effective = XG_SHELL_DECOR_DEFAULT;
    const XgStatus st = XgI_ShellPolicy_ApplyLayout(window, layout, &effective);
    XgI_Shell_Unlock();
    return st;
}

XgStatus XgTitleBar_AskLayout(XgWindow window, XgTitleBarLayout* out) {
    if (XgHandle_IsNull(window)) {
        return XG_BAD_PARAM;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_Shell_Lock();
    XgTitleBarLayout layout;
    memset(&layout, 0, sizeof(layout));
    const XgStatus st = XgI_ShellPolicy_AskLayout(window, &layout);
    XgI_Shell_Unlock();
    if (st != XG_OK) {
        return st;
    }
    *out = layout;
    return XG_OK;
}

XgStatus XgTitleBar_SetButtonVisible(XgWindow window, XgTitleBarButton button, bool visible) {
    if (XgHandle_IsNull(window)) {
        return XG_BAD_PARAM;
    }
    if (button < XG_TITLEBAR_MINIMIZE || button > XG_TITLEBAR_CLOSE) {
        return XG_BAD_PARAM;
    }
    XgI_Shell_Lock();
    const XgStatus st = XgI_ShellPolicy_SetButtonVisible(window, button, visible);
    XgI_Shell_Unlock();
    return st;
}
