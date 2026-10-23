/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestWidgetScope.cpp
 *  模块:   tests（单元测试） / widget（L7 控件与样式） / scope（作用域登记）
 *  职责:   L7 控件节点的"作用域内创建 ⇒ 作用域退出即失效"链路护栏
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件把 L7 层接到真实的 L0 作用域引擎上**（白盒：测试可直接引用
 *      `Core/Internal/Scope.h` 与 `Widget/Internal/` 下的头）⇒ 验证的是**整条链路**
 *      （作用域退出 → 引擎回调 → 控件节点销毁 → 句柄悬空）。
 *
 *      **销毁原语用层内核对的既有入口**：本文件注入的销毁原语是"解析句柄 → 释放节点"
 *      （`XgWidgetCore_Lookup` + `XgWidgetCore_FreeNode`）⇒ 它**容忍**"节点已经不在
 *      了"（解析失败就什么都不做）⇒ 这正是引擎对销毁回调的规定。生产环境的注入实现
 *      （含摘链与旁表解绑）在批次 8-A 的接线提案里。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（内部头 Widget/Internal/ 下的头、Core/Internal/Scope.h；白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例结束时作用域栈为空；本文件创建的节点都被释放（无泄漏）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：L7 作用域登记链路的判据）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Core/Internal/Scope.h"
#include "Widget/Internal/WidgetCore.h"
#include "Widget/Internal/WidgetScope.h"

namespace {

/// 销毁原语（注入给 L7 的作用域登记通道）：解析句柄 → 释放节点。
///
/// @note **容忍"节点已经不在了"**：解析失败 ⇒ 直接返回（不重复释放）。
void destroyNode(XgHandle h, void* user) {
    (void)user;
    XgWNode* node = nullptr;
    if (XgWidgetCore_Lookup(h, &node) != XG_OK) {
        return;
    }
    XgWidgetCore_FreeNode(node);
}

/// 把 L7 层接到真实的 L0 作用域引擎上。
void bindEngine() {
    XgI_WidgetScope_SetRegisterFn(&XgI_Scope_Register);
    XgI_WidgetScope_SetDestroyFn(&destroyNode);
}

/// 解除接线（用于验证"未绑定 ⇒ 登记是空操作"）。
void unbindEngine() {
    XgI_WidgetScope_SetRegisterFn(nullptr);
    XgI_WidgetScope_SetDestroyFn(nullptr);
}

/// 句柄是否仍然有效（控件节点解析）。
bool handleAlive(XgHandle h) {
    XgWNode* node = nullptr;
    return XgWidgetCore_Lookup(h, &node) == XG_OK;
}

}  // namespace

XG_TEST(Widget, ScopeNodeCreatedInsideScopeIsInvalidated) {
    XgI_Scope_Reset();
    bindEngine();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), XG_OK);

    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
    CHECK(node != nullptr);
    const XgHandle handle = node->handle;
    CHECK_EQ(XgI_WidgetScope_Register(node), XG_OK);
    CHECK(handleAlive(handle));

    /* 作用域退出 ⇒ 该作用域内创建的节点全部失效 */
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK(!handleAlive(handle));

    XgI_Scope_Reset();
}

XG_TEST(Widget, ScopeNodeCreatedOutsideScopeStaysValid) {
    XgI_Scope_Reset();
    bindEngine();
    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
    const XgHandle handle = node->handle;
    CHECK_EQ(XgI_WidgetScope_Register(node), XG_OK);

    /* 作用域外创建的节点 ⇒ 不受任何作用域约束 */
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), XG_OK);
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK(handleAlive(handle));

    XgWidgetCore_FreeNode(node);
    XgI_Scope_Reset();
}

XG_TEST(Widget, ScopeNestedOnlyInnerNodeInvalidated) {
    XgI_Scope_Reset();
    bindEngine();
    XgScopeEpoch outer = 0;
    XgScopeEpoch inner = 0;
    CHECK_EQ(XgI_Scope_Push(&outer), XG_OK);

    XgWNode* outerNode = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &outerNode), XG_OK);
    const XgHandle outerHandle = outerNode->handle;
    CHECK_EQ(XgI_WidgetScope_Register(outerNode), XG_OK);

    CHECK_EQ(XgI_Scope_Push(&inner), XG_OK);
    XgWNode* innerNode = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &innerNode), XG_OK);
    const XgHandle innerHandle = innerNode->handle;
    CHECK_EQ(XgI_WidgetScope_Register(innerNode), XG_OK);

    /* 内层退出 ⇒ 只失效内层创建的节点 */
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK(!handleAlive(innerHandle));
    CHECK(handleAlive(outerHandle));

    /* 外层退出 ⇒ 外层创建的节点才失效 */
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK(!handleAlive(outerHandle));

    XgI_Scope_Reset();
}

XG_TEST(Widget, ScopeUnboundRegisterLeavesNodeAlive) {
    XgI_Scope_Reset();
    unbindEngine();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), XG_OK);

    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
    const XgHandle handle = node->handle;
    CHECK_EQ(XgI_WidgetScope_Register(node), XG_OK);

    /* 未绑定登记通道 ⇒ 登记是空操作（冻结窗口内不引入半成品的失效路径） */
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK(handleAlive(handle));

    XgWidgetCore_FreeNode(node);
    bindEngine();
    XgI_Scope_Reset();
}
