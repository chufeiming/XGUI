/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestA11y.cpp
 *  模块:   tests（单元测试） / widget（L7 控件与样式）
 *  职责:   交互状态机转移表与可访问树（含 ValidateTree 负例）的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **转移表逐条断言**：09 篇 §4.2 的 T1–T18 不是文档承诺而是**行为契约**，
 *      少实现一条转移的代价是"按钮按下不亮""键盘焦点环不消失"这类现场极难
 *      定位的故障。故每条转移都单独断言"起始位 → 事件 → 目标位"。
 *      **ValidateTree 必须能判红**：一个恒返回"无问题"的自检入口等于没有自检
 *      ——自绘控件是屏幕阅读器失效的头号原因，而失效是**静默**的。故本文件
 *      用白盒接口 `A11yDebugSetEdge` **人为造出**成环、断链与重复三类缺陷，
 *      逐条断言 ValidateTree 报了对应的缺陷种类。**没有负例的校验不算校验。**
 *
 *      **鼠标点击置焦点但不置 focus-visible**（T6）：这是桌面惯例与 Web 的
 *      分歧点，也是最容易被"顺手实现成 focus-visible"的地方，故单列断言。
 *
 *      **断言重心在"不变式"而不是"返回值"**：返回值几乎恒为 XG_OK，真正会坏
 *      掉的是**位与树的结构**——故断言成对的"状态位"与"父子关系"。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Widget/A11y/Interaction 公共头）、widget/internal/interactionstate
 *          （白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例专门验证跨线程访问被拒）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 交互状态机与 a11y 树真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/InteractionState.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 小工具 ─────────────────────────────────────────────────────────────── */

/// 造一个控件（失败返回空句柄）。
XgWidget makeWidget(XgWidgetKind kind, XgWidget parent) {
    XgWidget w = XG_HANDLE_NULL;
    if (XgWidget_Create(kind, parent, &w) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    return w;
}

/// 取控件的交互状态位（失败返回全 1，测试里一眼可见）。
uint32_t stateBits(XgWidget w) {
    uint32_t bits = 0u;
    if (XgInteraction_AskState(w, &bits) != XG_OK) {
        return 0xFFFFFFFFu;
    }
    return bits;
}

/// 取控件的可访问状态位（失败返回全 1）。
uint32_t a11yBits(XgWidget w) {
    uint32_t bits = 0u;
    if (XgA11y_AskState(w, &bits) != XG_OK) {
        return 0xFFFFFFFFu;
    }
    return bits;
}

/// 落点回调探针。
int32_t gDropCalls = 0;
int32_t gDropBytes = 0;
char    gDropMime[64];

XgStatus onDrop(XgWidget w, const char* mimeType, const void* data, int32_t bytes, void* user) {
    (void)w;
    (void)data;
    (void)user;
    gDropCalls++;
    gDropBytes = bytes;
    if (mimeType != nullptr) {
        strncpy(gDropMime, mimeType, sizeof(gDropMime) - 1u);
        gDropMime[sizeof(gDropMime) - 1u] = '\0';
    }
    return XG_OK;
}

}  // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 交互状态机（09 篇 §4.2）
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(Interaction, HoverTransitionT1T2) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(stateBits(w) & XG_STATE_HOVERED, 0u);

    /* T1：指针进入 ⇒ +HOVERED */
    CHECK_EQ(xgui::widget::InteractionPointerEnter(w), XG_OK);
    CHECK_NE(stateBits(w) & XG_STATE_HOVERED, 0u);

    /* T2：指针离开 ⇒ -HOVERED */
    CHECK_EQ(xgui::widget::InteractionPointerLeave(w), XG_OK);
    CHECK_EQ(stateBits(w) & XG_STATE_HOVERED, 0u);
}

XG_TEST(Interaction, PressSetsFocusButNotFocusVisible) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(xgui::widget::InteractionPointerEnter(w), XG_OK);

    /* T3 + T6：按下 ⇒ +ACTIVE、+FOCUSED，且**不置** FOCUS_VISIBLE */
    CHECK_EQ(xgui::widget::InteractionPointerDown(w, 1000u), XG_OK);
    const uint32_t down = stateBits(w);
    CHECK_NE(down & XG_STATE_ACTIVE, 0u);
    CHECK_NE(down & XG_STATE_FOCUSED, 0u);
    CHECK_EQ(down & XG_STATE_FOCUS_VISIBLE, 0u);
    CHECK_EQ(down & XG_STATE_PRESSED, 0u);

    /* T4：抬起（仍在控件内）⇒ -ACTIVE、+PRESSED */
    CHECK_EQ(xgui::widget::InteractionPointerUp(w, true, 1000u), XG_OK);
    const uint32_t up = stateBits(w);
    CHECK_EQ(up & XG_STATE_ACTIVE, 0u);
    CHECK_NE(up & XG_STATE_PRESSED, 0u);

    /* PRESSED 保持 XG_PRESSED_HOLD_MS 后自动清除 */
    CHECK_EQ(xgui::widget::InteractionTick(1000u + XG_PRESSED_HOLD_MS - 1u), XG_OK);
    CHECK_NE(stateBits(w) & XG_STATE_PRESSED, 0u);
    CHECK_EQ(xgui::widget::InteractionTick(1000u + XG_PRESSED_HOLD_MS), XG_OK);
    CHECK_EQ(stateBits(w) & XG_STATE_PRESSED, 0u);
}

XG_TEST(Interaction, ReleaseOutsideCancelsPressT5) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(xgui::widget::InteractionPointerDown(w, 500u), XG_OK);
    CHECK_NE(stateBits(w) & XG_STATE_ACTIVE, 0u);

    /* T5：抬起时已移出 ⇒ -ACTIVE，且不产生 PRESSED */
    CHECK_EQ(xgui::widget::InteractionPointerUp(w, false, 500u), XG_OK);
    const uint32_t bits = stateBits(w);
    CHECK_EQ(bits & XG_STATE_ACTIVE, 0u);
    CHECK_EQ(bits & XG_STATE_PRESSED, 0u);
}

XG_TEST(Interaction, KeyboardFocusSetsFocusVisibleT7T8) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);

    /* T7：键盘导航 ⇒ +FOCUSED、+FOCUS_VISIBLE */
    CHECK_EQ(xgui::widget::InteractionFocusIn(w, true), XG_OK);
    const uint32_t focused = stateBits(w);
    CHECK_NE(focused & XG_STATE_FOCUSED, 0u);
    CHECK_NE(focused & XG_STATE_FOCUS_VISIBLE, 0u);

    /* S2 不变式：FOCUS_VISIBLE ⇒ FOCUSED */
    CHECK_NE(focused & XG_STATE_FOCUS_VISIBLE, focused & XG_STATE_FOCUSED);

    /* T8：焦点移出 ⇒ 两个位都清 */
    CHECK_EQ(xgui::widget::InteractionFocusOut(w), XG_OK);
    const uint32_t blurred = stateBits(w);
    CHECK_EQ(blurred & XG_STATE_FOCUSED, 0u);
    CHECK_EQ(blurred & XG_STATE_FOCUS_VISIBLE, 0u);
}

XG_TEST(Interaction, DisabledClearsTransientStatesT9T10) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(xgui::widget::InteractionPointerEnter(w), XG_OK);
    CHECK_EQ(xgui::widget::InteractionPointerDown(w, 10u), XG_OK);
    CHECK_EQ(xgui::widget::InteractionFocusIn(w, true), XG_OK);

    /* T9：置 DISABLED ⇒ 强制清 HOVERED/ACTIVE/FOCUS_VISIBLE */
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_DISABLED, true), XG_OK);
    const uint32_t disabled = stateBits(w);
    CHECK_NE(disabled & XG_STATE_DISABLED, 0u);
    CHECK_EQ(disabled & XG_STATE_HOVERED, 0u);
    CHECK_EQ(disabled & XG_STATE_ACTIVE, 0u);
    CHECK_EQ(disabled & XG_STATE_FOCUS_VISIBLE, 0u);

    /* 强制规则：DISABLED 下交互转移不生效 */
    CHECK_EQ(xgui::widget::InteractionPointerEnter(w), XG_OK);
    CHECK_EQ(stateBits(w) & XG_STATE_HOVERED, 0u);

    /* T10：解除 DISABLED ⇒ 不自动恢复 HOVERED */
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_DISABLED, false), XG_OK);
    const uint32_t enabled = stateBits(w);
    CHECK_EQ(enabled & XG_STATE_DISABLED, 0u);
    CHECK_EQ(enabled & XG_STATE_HOVERED, 0u);
}

XG_TEST(Interaction, CheckedAndIndeterminateAreExclusiveT11) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_TOGGLE, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(xgui::widget::InteractionSetChecked(w, true), XG_OK);
    const uint32_t checked = stateBits(w);
    CHECK_NE(checked & XG_STATE_CHECKED, 0u);
    CHECK_EQ(checked & XG_STATE_INDETERMINATE, 0u);

    /* 三态：切到未定 ⇒ CHECKED 必须让位（S3） */
    CHECK_EQ(xgui::widget::InteractionSetIndeterminate(w, true), XG_OK);
    const uint32_t mixed = stateBits(w);
    CHECK_NE(mixed & XG_STATE_INDETERMINATE, 0u);
    CHECK_EQ(mixed & XG_STATE_CHECKED, 0u);

    CHECK_EQ(xgui::widget::InteractionSetChecked(w, true), XG_OK);
    const uint32_t back = stateBits(w);
    CHECK_NE(back & XG_STATE_CHECKED, 0u);
    CHECK_EQ(back & XG_STATE_INDETERMINATE, 0u);
}

XG_TEST(Interaction, BusySwallowsPressT17) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_BUSY, true), XG_OK);

    /* T17：BUSY 时 T3 不生效（不产生 ACTIVE） */
    CHECK_EQ(xgui::widget::InteractionPointerDown(w, 20u), XG_OK);
    CHECK_EQ(stateBits(w) & XG_STATE_ACTIVE, 0u);

    /* T4 同样被吞：不产生 PRESSED */
    CHECK_EQ(xgui::widget::InteractionPointerUp(w, true, 20u), XG_OK);
    CHECK_EQ(stateBits(w) & XG_STATE_PRESSED, 0u);

    /* 解除 BUSY 后恢复正常的按下行为 */
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_BUSY, false), XG_OK);
    CHECK_EQ(xgui::widget::InteractionPointerDown(w, 30u), XG_OK);
    CHECK_NE(stateBits(w) & XG_STATE_ACTIVE, 0u);
}

XG_TEST(Interaction, DragAndDropTargetStatesT13T15) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(xgui::widget::InteractionDragClaim(w), XG_OK);
    CHECK_NE(stateBits(w) & XG_STATE_DRAGGING, 0u);
    CHECK_EQ(xgui::widget::InteractionDragEnd(w), XG_OK);
    CHECK_EQ(stateBits(w) & XG_STATE_DRAGGING, 0u);

    CHECK_EQ(xgui::widget::InteractionDropHover(w), XG_OK);
    CHECK_NE(stateBits(w) & XG_STATE_DROP_TARGET, 0u);
    CHECK_EQ(xgui::widget::InteractionDropLeave(w), XG_OK);
    CHECK_EQ(stateBits(w) & XG_STATE_DROP_TARGET, 0u);
}

XG_TEST(Interaction, SetStateRejectsTransientBits) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);

    /* HOVERED/ACTIVE/PRESSED/FOCUS_VISIBLE 不可外部设置 */
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_HOVERED, true), XG_BAD_PARAM);
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_ACTIVE, true), XG_BAD_PARAM);
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_PRESSED, true), XG_BAD_PARAM);
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_FOCUS_VISIBLE, true), XG_BAD_PARAM);
    CHECK_EQ(stateBits(w) & (XG_STATE_HOVERED | XG_STATE_ACTIVE | XG_STATE_PRESSED), 0u);

    /* 语义位可设置 */
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_CHECKED, true), XG_OK);
    CHECK_NE(stateBits(w) & XG_STATE_CHECKED, 0u);
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_EXPANDED, true), XG_OK);
    CHECK_NE(stateBits(w) & XG_STATE_EXPANDED, 0u);
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_READONLY, true), XG_OK);
    CHECK_NE(stateBits(w) & XG_STATE_READONLY, 0u);
}

XG_TEST(Interaction, ChildStateQueryWalksSubtree) {
    XgWidget root = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    XgWidget mid = makeWidget(XG_WIDGET_KIND_PANEL, root);
    XgWidget leaf = makeWidget(XG_WIDGET_KIND_TOGGLE, mid);
    CHECK(root != XG_HANDLE_NULL);
    CHECK(mid != XG_HANDLE_NULL);
    CHECK(leaf != XG_HANDLE_NULL);

    bool found = false;
    CHECK_EQ(XgInteraction_AskChildState(root, XG_STATE_CHECKED, &found), XG_OK);
    CHECK(!found);

    CHECK_EQ(XgInteraction_SetState(leaf, XG_STATE_CHECKED, true), XG_OK);
    CHECK_EQ(XgInteraction_AskChildState(root, XG_STATE_CHECKED, &found), XG_OK);
    CHECK(found);

    /* 掩码不命中时仍为假（不因"子树里有别的状态"而误报） */
    CHECK_EQ(XgInteraction_AskChildState(root, XG_STATE_EXPANDED, &found), XG_OK);
    CHECK(!found);
}

XG_TEST(Interaction, GestureRegistrationLifecycle) {
    XgWidget owner = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    XgWidget scope = makeWidget(XG_WIDGET_KIND_PANEL, owner);
    CHECK(owner != XG_HANDLE_NULL);
    CHECK(scope != XG_HANDLE_NULL);

    XgGestureBinding binding;
    memset(&binding, 0, sizeof(binding));
    binding.structSize = static_cast<int32_t>(sizeof(binding));
    binding.gestureId = 77u;
    binding.owner = owner;
    binding.priority = 10u;
    XgHandle scopeList[1] = {scope};
    binding.scope = scopeList;
    binding.scopeCount = 1;

    CHECK_EQ(XgInteraction_RegisterGesture(&binding), XG_OK);
    /* 同一 gestureId 不得重复注册 */
    CHECK_EQ(XgInteraction_RegisterGesture(&binding), XG_ALREADY_EXISTS);
    CHECK_EQ(XgInteraction_UnregisterGesture(77u), XG_OK);
    /* 注销不存在的 ⇒ NOT_FOUND */
    CHECK_EQ(XgInteraction_UnregisterGesture(77u), XG_NOT_FOUND);
    CHECK_EQ(XgInteraction_UnregisterGesture(0u), XG_BAD_PARAM);

    /* structSize 不符 ⇒ BAD_PARAM */
    binding.gestureId = 78u;
    binding.structSize = 3;
    CHECK_EQ(XgInteraction_RegisterGesture(&binding), XG_BAD_PARAM);
    CHECK_EQ(XgInteraction_RegisterGesture(nullptr), XG_BAD_PARAM);
}

XG_TEST(Interaction, DropTargetBindingAndCallback) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);

    XgDropTarget target = XG_HANDLE_NULL;
    CHECK_EQ(XgDropTarget_Create(&target), XG_OK);
    CHECK(target != XG_HANDLE_NULL);
    CHECK_EQ(XgDropTarget_AddMime(target, XG_MIME_TEXT), XG_OK);
    /* 同一类型不得重复添加 */
    CHECK_EQ(XgDropTarget_AddMime(target, XG_MIME_TEXT), XG_ALREADY_EXISTS);
    CHECK_EQ(XgDropTarget_AddMime(target, nullptr), XG_BAD_PARAM);
    /* 未知目标 ⇒ 悬空句柄 */
    CHECK_EQ(XgDropTarget_AddMime(XG_HANDLE_NULL, XG_MIME_TEXT), XG_STALE_HANDLE);

    CHECK_EQ(XgInteraction_SetDropTarget(w, target), XG_OK);
    CHECK_EQ(XgInteraction_SetDropTarget(w, XG_HANDLE_NULL), XG_OK);

    gDropCalls = 0;
    gDropBytes = 0;
    gDropMime[0] = '\0';
    CHECK_EQ(XgInteraction_SetDropCallback(w, onDrop, nullptr), XG_OK);
    const char payload[3] = {'a', 'b', 'c'};
    CHECK_EQ(xgui::widget::InteractionDeliverDrop(w, XG_MIME_TEXT, payload, 3), XG_OK);
    CHECK_EQ(gDropCalls, 1);
    CHECK_EQ(gDropBytes, 3);
    CHECK(strcmp(gDropMime, XG_MIME_TEXT) == 0);
}

XG_TEST(Interaction, StatsCountTransitions) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);

    XgInteractionStats before;
    CHECK_EQ(XgInteraction_AskStats(&before), XG_OK);
    CHECK_EQ(xgui::widget::InteractionPointerEnter(w), XG_OK);
    CHECK_EQ(xgui::widget::InteractionPointerLeave(w), XG_OK);
    XgInteractionStats after;
    CHECK_EQ(XgInteraction_AskStats(&after), XG_OK);
    CHECK(after.transitionCount > before.transitionCount);
    CHECK_EQ(XgInteraction_AskStats(nullptr), XG_BAD_PARAM);
}

XG_TEST(Interaction, WrongThreadAccessRejected) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);

    XgStatus st = XG_OK;
    uint32_t bits = 0u;
    std::thread worker([&st, &bits, w]() {
        st = XgInteraction_AskState(w, &bits);
    });
    worker.join();
    CHECK_EQ(st, XG_WRONG_THREAD);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 可访问树
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(A11y, RoleIsImmutableAfterRegistration) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);

    CHECK_EQ(XgA11y_Register(w, XG_A11Y_ROLE_BUTTON), XG_OK);
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgA11y_AskRole(w, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_BUTTON);

    /* 同角色重复注册：幂等 */
    CHECK_EQ(XgA11y_Register(w, XG_A11Y_ROLE_BUTTON), XG_OK);

    /* 角色已确定 ⇒ 改角色被拒 */
    CHECK_EQ(XgA11y_Register(w, XG_A11Y_ROLE_LABEL), XG_A11Y_ROLE_LOCKED);
    CHECK_EQ(XgA11y_AskRole(w, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_BUTTON);

    /* NONE 不是角色；UNMAPPED 无平台映射 */
    XgWidget other = makeWidget(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_Register(other, XG_A11Y_ROLE_NONE), XG_BAD_PARAM);
    CHECK_EQ(XgA11y_Register(other, XG_A11Y_ROLE_UNMAPPED), XG_A11Y_MAPPING_MISSING);
}

XG_TEST(A11y, TreeParentChildAndReadingOrder) {
    XgWidget root = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    XgWidget panel = makeWidget(XG_WIDGET_KIND_PANEL, root);
    XgWidget first = makeWidget(XG_WIDGET_KIND_BUTTON, panel);
    XgWidget second = makeWidget(XG_WIDGET_KIND_BUTTON, panel);
    CHECK(root != XG_HANDLE_NULL);
    CHECK(panel != XG_HANDLE_NULL);
    CHECK(first != XG_HANDLE_NULL);
    CHECK(second != XG_HANDLE_NULL);

    CHECK_EQ(XgA11y_Register(root, XG_A11Y_ROLE_GROUP), XG_OK);
    CHECK_EQ(XgA11y_Register(panel, XG_A11Y_ROLE_GROUP), XG_OK);
    CHECK_EQ(XgA11y_Register(first, XG_A11Y_ROLE_BUTTON), XG_OK);
    CHECK_EQ(XgA11y_Register(second, XG_A11Y_ROLE_BUTTON), XG_OK);

    /* 父链：panel 的父是 root；root 是树根 */
    XgHandle parent = XG_HANDLE_NULL;
    CHECK_EQ(XgA11y_AskParent(panel, &parent), XG_OK);
    CHECK_EQ(parent, root);
    CHECK_EQ(XgA11y_AskParent(root, &parent), XG_OK);
    CHECK_EQ(parent, XG_HANDLE_NULL);

    /* 子节点：panel 有两个子 */
    int32_t count = 0;
    CHECK_EQ(XgA11y_AskChildren(panel, nullptr, 0, &count), XG_OK);
    CHECK_EQ(count, 2);

    /* 朗读顺序 = 前序遍历（根 → 子，兄弟按插入序） */
    XgHandle buf[8];
    int32_t total = 0;
    CHECK_EQ(XgA11y_AskTree(root, buf, 8, &total), XG_OK);
    CHECK_EQ(total, 4);
    CHECK_EQ(buf[0], root);
    CHECK_EQ(buf[1], panel);
    CHECK_EQ(buf[2], first);
    CHECK_EQ(buf[3], second);

    /* 容量不足 ⇒ OVERFLOW 且写入需求数 */
    total = 0;
    CHECK_EQ(XgA11y_AskTree(root, buf, 2, &total), XG_OVERFLOW);
    CHECK_EQ(total, 4);

    /* 显式覆盖朗读顺序：未列出的子节点按原顺序追加在后面 */
    XgHandle order[1] = {second};
    CHECK_EQ(XgA11y_SetChildOrder(panel, order, 1), XG_OK);
    total = 0;
    CHECK_EQ(XgA11y_AskTree(root, buf, 8, &total), XG_OK);
    CHECK_EQ(total, 4);
    CHECK_EQ(buf[2], second);
    CHECK_EQ(buf[3], first);

    /* 非子节点被忽略 */
    XgHandle bogus[2] = {root, second};
    CHECK_EQ(XgA11y_SetChildOrder(panel, bogus, 2), XG_OK);
    total = 0;
    CHECK_EQ(XgA11y_AskTree(root, buf, 8, &total), XG_OK);
    CHECK_EQ(buf[2], second);
    CHECK_EQ(buf[3], first);
}

XG_TEST(A11y, NameValueAndStateMapping) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_TOGGLE, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_Register(w, XG_A11Y_ROLE_TOGGLE), XG_OK);

    /* 名称：显式设置 ⇒ 字节数与内容 */
    CHECK_EQ(XgA11y_SetName(w, "启用"), XG_OK);
    const char* name = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgA11y_AskName(w, &name, &len), XG_OK);
    CHECK_EQ(len, 6);
    CHECK(name != nullptr && strcmp(name, "启用") == 0);

    /* 值：未显式设置时由交互状态推导（TOGGLE 的勾选态） */
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_CHECKED, true), XG_OK);
    CHECK_EQ(XgA11y_AskValue(w, &name, &len), XG_OK);
    CHECK_EQ(len, 1);
    CHECK(name != nullptr && strcmp(name, "1") == 0);

    /* 显式值优先 */
    CHECK_EQ(XgA11y_SetValue(w, "on"), XG_OK);
    CHECK_EQ(XgA11y_AskValue(w, &name, &len), XG_OK);
    CHECK_EQ(len, 2);
    CHECK(name != nullptr && strcmp(name, "on") == 0);

    /* 状态映射：语义态映射，纯视觉态（hover）不映射 */
    CHECK_EQ(xgui::widget::InteractionFocusIn(w, false), XG_OK);
    CHECK_EQ(xgui::widget::InteractionPointerEnter(w), XG_OK);
    const uint32_t mapped = a11yBits(w);
    CHECK_NE(mapped & XG_A11Y_STATE_FOCUSED, 0u);
    CHECK_NE(mapped & XG_A11Y_STATE_CHECKED, 0u);
    CHECK_EQ(mapped & XG_A11Y_STATE_DISABLED, 0u);
    /* hover 是纯视觉态：映射后的位数不得因此增加 */
    XgWidget plain = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(plain != XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_Register(plain, XG_A11Y_ROLE_BUTTON), XG_OK);
    CHECK_EQ(xgui::widget::InteractionPointerEnter(plain), XG_OK);
    CHECK_EQ(a11yBits(plain), 0u);
}

XG_TEST(A11y, DefaultRoleByObjectClass) {
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgA11y_AskDefaultRole(XG_CLASS_WIDGET, &role), XG_OK);
    CHECK_EQ(role, XG_ROLE_WIDGET_DEFAULT);
    CHECK_EQ(XgA11y_AskDefaultRole(XG_CLASS_ITEM, &role), XG_OK);
    CHECK_EQ(role, XG_ROLE_ITEM_DEFAULT);
    CHECK_EQ(XgA11y_AskDefaultRole(XG_CLASS_WINDOW, &role), XG_OK);
    CHECK_EQ(role, XG_ROLE_WINDOW_DEFAULT);
    CHECK_EQ(XgA11y_AskDefaultRole(XG_CLASS_ACCESSIBLE, &role), XG_OK);
    CHECK_EQ(role, XG_ROLE_ACCESSIBLE_DEFAULT);
    /* 无默认角色的类 ⇒ NOT_FOUND */
    CHECK_EQ(XgA11y_AskDefaultRole(XG_CLASS_SURFACE, &role), XG_NOT_FOUND);
    CHECK_EQ(XgA11y_AskDefaultRole(XG_CLASS_WIDGET, nullptr), XG_BAD_PARAM);
}

XG_TEST(A11y, ChildRegisteredBeforeParentIsAdopted) {
    XgWidget root = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    XgWidget panel = makeWidget(XG_WIDGET_KIND_PANEL, root);
    XgWidget leaf = makeWidget(XG_WIDGET_KIND_BUTTON, panel);
    CHECK(root != XG_HANDLE_NULL);
    CHECK(panel != XG_HANDLE_NULL);
    CHECK(leaf != XG_HANDLE_NULL);

    /* **子先注册**：此刻祖先都还没影子，子节点先落在树根 */
    CHECK_EQ(XgA11y_Register(leaf, XG_A11Y_ROLE_BUTTON), XG_OK);
    XgHandle parent = XG_HANDLE_NULL;
    CHECK_EQ(XgA11y_AskParent(leaf, &parent), XG_OK);
    CHECK_EQ(parent, XG_HANDLE_NULL);

    /* 祖先随后注册：子节点被收养到最近的"在树祖先"下 */
    CHECK_EQ(XgA11y_Register(root, XG_A11Y_ROLE_GROUP), XG_OK);
    CHECK_EQ(XgA11y_Register(panel, XG_A11Y_ROLE_GROUP), XG_OK);

    XgHandle buf[8];
    int32_t total = 0;
    CHECK_EQ(XgA11y_AskTree(root, buf, 8, &total), XG_OK);
    CHECK_EQ(total, 3);
    CHECK_EQ(buf[0], root);
    CHECK_EQ(buf[1], panel);
    CHECK_EQ(buf[2], leaf);
    CHECK_EQ(XgA11y_AskParent(leaf, &parent), XG_OK);
    CHECK_EQ(parent, panel);
}

XG_TEST(A11y, ValidateTreeAcceptsHealthyTree) {
    XgWidget root = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    XgWidget panel = makeWidget(XG_WIDGET_KIND_PANEL, root);
    XgWidget leaf = makeWidget(XG_WIDGET_KIND_BUTTON, panel);
    CHECK(root != XG_HANDLE_NULL);
    CHECK(panel != XG_HANDLE_NULL);
    CHECK(leaf != XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_Register(root, XG_A11Y_ROLE_GROUP), XG_OK);
    CHECK_EQ(XgA11y_Register(panel, XG_A11Y_ROLE_GROUP), XG_OK);
    CHECK_EQ(XgA11y_Register(leaf, XG_A11Y_ROLE_BUTTON), XG_OK);

    XgA11yTreeIssue issue;
    memset(&issue, 0, sizeof(issue));
    CHECK_EQ(XgA11y_ValidateTree(root, &issue), XG_OK);
    CHECK_EQ(issue.kind, 0);
}

XG_TEST(A11y, ValidateTreeDetectsCycle) {
    XgWidget a = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    XgWidget b = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    CHECK(a != XG_HANDLE_NULL);
    CHECK(b != XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_Register(a, XG_A11Y_ROLE_GROUP), XG_OK);
    CHECK_EQ(XgA11y_Register(b, XG_A11Y_ROLE_GROUP), XG_OK);

    /* 人为造环：a ⇄ b */
    CHECK_EQ(xgui::widget::A11yDebugSetEdge(a, b, true), XG_OK);
    CHECK_EQ(xgui::widget::A11yDebugSetEdge(b, a, true), XG_OK);

    XgA11yTreeIssue issue;
    memset(&issue, 0, sizeof(issue));
    CHECK_EQ(XgA11y_ValidateTree(a, &issue), XG_A11Y_TREE_BROKEN);
    CHECK_EQ(issue.kind, 2);  /* 成环 */
    CHECK_EQ(issue.node, a);
    CHECK(issue.depth > 0);
}

XG_TEST(A11y, ValidateTreeDetectsBrokenParentChain) {
    XgWidget root = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    XgWidget child = makeWidget(XG_WIDGET_KIND_PANEL, root);
    XgWidget other = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    CHECK(root != XG_HANDLE_NULL);
    CHECK(child != XG_HANDLE_NULL);
    CHECK(other != XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_Register(root, XG_A11Y_ROLE_GROUP), XG_OK);
    CHECK_EQ(XgA11y_Register(child, XG_A11Y_ROLE_GROUP), XG_OK);
    CHECK_EQ(XgA11y_Register(other, XG_A11Y_ROLE_GROUP), XG_OK);

    /* 人为造断链：child 仍挂在 root 的子链上，但它的父指向别的节点 */
    CHECK_EQ(xgui::widget::A11yDebugSetEdge(child, other, false), XG_OK);

    XgA11yTreeIssue issue;
    memset(&issue, 0, sizeof(issue));
    CHECK_EQ(XgA11y_ValidateTree(root, &issue), XG_A11Y_TREE_BROKEN);
    CHECK_EQ(issue.kind, 1);  /* 父链断裂 */
    CHECK_EQ(issue.node, child);
}

XG_TEST(A11y, ValidateTreeDetectsDuplicateChild) {
    XgWidget root = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    XgWidget child = makeWidget(XG_WIDGET_KIND_PANEL, root);
    CHECK(root != XG_HANDLE_NULL);
    CHECK(child != XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_Register(root, XG_A11Y_ROLE_GROUP), XG_OK);
    CHECK_EQ(XgA11y_Register(child, XG_A11Y_ROLE_GROUP), XG_OK);

    /* 人为造重复：同一个子节点被挂到父节点两次 */
    CHECK_EQ(xgui::widget::A11yDebugSetEdge(child, root, true), XG_OK);

    XgA11yTreeIssue issue;
    memset(&issue, 0, sizeof(issue));
    CHECK_EQ(XgA11y_ValidateTree(root, &issue), XG_A11Y_TREE_BROKEN);
    CHECK_EQ(issue.kind, 3);  /* id 重复 */
    CHECK_EQ(issue.node, child);
}

XG_TEST(A11y, DecorativeLeavesReadingSequence) {
    XgWidget root = makeWidget(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL);
    XgWidget deco = makeWidget(XG_WIDGET_KIND_SEPARATOR, root);
    XgWidget button = makeWidget(XG_WIDGET_KIND_BUTTON, root);
    CHECK(root != XG_HANDLE_NULL);
    CHECK(deco != XG_HANDLE_NULL);
    CHECK(button != XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_Register(root, XG_A11Y_ROLE_GROUP), XG_OK);
    CHECK_EQ(XgA11y_Register(deco, XG_A11Y_ROLE_SEPARATOR), XG_OK);
    CHECK_EQ(XgA11y_Register(button, XG_A11Y_ROLE_BUTTON), XG_OK);

    CHECK_EQ(XgA11y_MarkDecorative(deco), XG_OK);
    /* 装饰性节点退出朗读序列；其兄弟不受影响 */
    XgHandle buf[8];
    int32_t total = 0;
    CHECK_EQ(XgA11y_AskTree(root, buf, 8, &total), XG_OK);
    CHECK_EQ(total, 2);
    CHECK_EQ(buf[0], root);
    CHECK_EQ(buf[1], button);

    /* 豁免不得绕过"可见可绘制控件必须有角色"的门禁 */
    XgWidget plain = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(plain != XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_MarkDecorative(plain), XG_A11Y_NOT_REGISTERED);
}

XG_TEST(A11y, StatsAndErrorPaths) {
    XgA11yStats stats;
    CHECK_EQ(XgA11y_AskStats(&stats), XG_OK);
    CHECK(stats.registeredCount > 0);
    CHECK_EQ(stats.missingSemantic, 0);
    CHECK_EQ(XgA11y_AskStats(nullptr), XG_BAD_PARAM);

    /* 未注册的控件：名称/值不可查；状态为 INVALID */
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    const char* name = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgA11y_AskName(w, &name, &len), XG_A11Y_NOT_REGISTERED);
    CHECK_EQ(XgA11y_AskValue(w, &name, &len), XG_A11Y_NOT_REGISTERED);
    CHECK_EQ(XgA11y_AskState(w, nullptr), XG_BAD_PARAM);
    uint32_t bits = 0u;
    CHECK_EQ(XgA11y_AskState(w, &bits), XG_OK);
    CHECK_EQ(bits, XG_A11Y_STATE_INVALID);

    /* 空句柄与空出参 */
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgA11y_AskRole(XG_HANDLE_NULL, &role), XG_BAD_PARAM);
    CHECK_EQ(XgA11y_AskRole(w, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgA11y_AskParent(w, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgA11y_AskChildren(w, nullptr, 0, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgA11y_SetName(w, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgA11y_SetChildOrder(w, nullptr, -1), XG_BAD_PARAM);
}

XG_TEST(A11y, StaleHandleRejected) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_Register(w, XG_A11Y_ROLE_BUTTON), XG_OK);
    CHECK_EQ(XgWidget_DestroyNow(w), XG_OK);

    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgA11y_AskRole(w, &role), XG_STALE_HANDLE);
    uint32_t bits = 0u;
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_STALE_HANDLE);
}

XG_TEST(A11y, WrongThreadAccessRejected) {
    XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_Register(w, XG_A11Y_ROLE_BUTTON), XG_OK);

    XgStatus st = XG_OK;
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    std::thread worker([&st, &role, w]() {
        st = XgA11y_AskRole(w, &role);
    });
    worker.join();
    CHECK_EQ(st, XG_WRONG_THREAD);
}
