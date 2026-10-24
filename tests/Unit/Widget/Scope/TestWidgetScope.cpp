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
 *  不变量: 每个用例结束时作用域栈为空、**登记通道已解绑**（进程级单例 ⇒ 收尾
 *          复位，否则跨文件污染 ⇒ 顺序依赖 ⇒ 潜在 flaky）；本文件创建的节点都被
 *          释放（无泄漏）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：L7 作用域登记链路的判据）
 *      2026-10-24  rev2  **收尾复位**（批次 8-D 收口 / W-V-T4FIX 的跨文件污染修复）：
 *                      登记通道是**进程级单例** ⇒ 每个用例收尾**解绑**（末例原写
 *                      `bindEngine()` ⇒ 留下"已绑定"态 ⇒ 后续文件随**链接顺序**得到
 *                      不同结果）；新增末位判据 `ScopeFileLeavesRegisterChannelUnbound`
 *                      （收尾态必须是"未绑定"）⇒ 污染再犯即红。
 *      2026-10-24  rev3  **四处收尾解绑补判据**（Widget 波独立验收 W-V-E03 / P2-2）：
 *                      四处收尾 `unbindEngine()` 此前**无任何断言盯住** ⇒ 实测"删掉
 *                      它们测试仍然全绿"（＝静默缺口）⇒ 每处补一条"收尾后通道确实
 *                      未绑定"的判据（`XgI_WidgetScope_AskRegisterFn()`）；末例因
 *                      **全程未绑定**通道（否则该断言恒真）⇒ 先制造"已绑定"态再收尾
 *                      解绑（量具自检，同形正例）⇒ 删除收尾解绑 ⇒ 对应用例**红**。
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
    XgI_WidgetScope_SetRegisterFn(&XgScope_Register);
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
    CHECK_EQ(XgScope_Push(&epoch), XG_OK);

    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
    CHECK(node != nullptr);
    const XgHandle handle = node->handle;
    CHECK_EQ(XgI_WidgetScope_Register(node), XG_OK);
    CHECK(handleAlive(handle));

    /* 作用域退出 ⇒ 该作用域内创建的节点全部失效 */
    CHECK_EQ(XgScope_Pop(), XG_OK);
    CHECK(!handleAlive(handle));

    /* ★ 收尾**解绑**：登记通道是**进程级单例** ⇒ 用例收尾必须把它复位成"未绑定"态
     *   （否则跨文件污染 ⇒ 顺序依赖 ⇒ 潜在 flaky）。 */
    unbindEngine();
    /* ★ **收尾态判据**（把注释里承诺的行为变成可判的判据）：收尾解绑之后，登记通道
     *   必须**确实**处于"未绑定"态（`AskRegisterFn()` 是唯一可读出口）。
     *   ⚠ 判别力：本用例开头 `bindEngine()` 过 ⇒ 删掉上面的 `unbindEngine()` ⇒
     *     本断言**红**（不再是无判据的收尾 ⇒ 不再是"删了也照样全绿"的静默缺口）。 */
    CHECK(XgI_WidgetScope_AskRegisterFn() == nullptr);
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
    CHECK_EQ(XgScope_Push(&epoch), XG_OK);
    CHECK_EQ(XgScope_Pop(), XG_OK);
    CHECK(handleAlive(handle));

    XgWidgetCore_FreeNode(node);
    unbindEngine();  /* ★ 收尾复位：通道是进程级单例（见末例的同款说明） */
    /* ★ **收尾态判据**：收尾解绑之后通道必须是"未绑定"态（本用例开头 `bindEngine()`
     *   过 ⇒ 删掉收尾解绑 ⇒ 本断言**红**）。 */
    CHECK(XgI_WidgetScope_AskRegisterFn() == nullptr);
    XgI_Scope_Reset();
}

XG_TEST(Widget, ScopeNestedOnlyInnerNodeInvalidated) {
    XgI_Scope_Reset();
    bindEngine();
    XgScopeEpoch outer = 0;
    XgScopeEpoch inner = 0;
    CHECK_EQ(XgScope_Push(&outer), XG_OK);

    XgWNode* outerNode = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &outerNode), XG_OK);
    const XgHandle outerHandle = outerNode->handle;
    CHECK_EQ(XgI_WidgetScope_Register(outerNode), XG_OK);

    CHECK_EQ(XgScope_Push(&inner), XG_OK);
    XgWNode* innerNode = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &innerNode), XG_OK);
    const XgHandle innerHandle = innerNode->handle;
    CHECK_EQ(XgI_WidgetScope_Register(innerNode), XG_OK);

    /* 内层退出 ⇒ 只失效内层创建的节点 */
    CHECK_EQ(XgScope_Pop(), XG_OK);
    CHECK(!handleAlive(innerHandle));
    CHECK(handleAlive(outerHandle));

    /* 外层退出 ⇒ 外层创建的节点才失效 */
    CHECK_EQ(XgScope_Pop(), XG_OK);
    CHECK(!handleAlive(outerHandle));

    unbindEngine();  /* ★ 收尾复位：通道是进程级单例（见末例的同款说明） */
    /* ★ **收尾态判据**：收尾解绑之后通道必须是"未绑定"态（本用例开头 `bindEngine()`
     *   过 ⇒ 删掉收尾解绑 ⇒ 本断言**红**）。 */
    CHECK(XgI_WidgetScope_AskRegisterFn() == nullptr);
    XgI_Scope_Reset();
}

XG_TEST(Widget, ScopeUnboundRegisterLeavesNodeAlive) {
    XgI_Scope_Reset();
    unbindEngine();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgScope_Push(&epoch), XG_OK);

    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
    const XgHandle handle = node->handle;
    CHECK_EQ(XgI_WidgetScope_Register(node), XG_OK);

    /* 未绑定登记通道 ⇒ 登记是空操作（冻结窗口内不引入半成品的失效路径） */
    CHECK_EQ(XgScope_Pop(), XG_OK);
    CHECK(handleAlive(handle));

    XgWidgetCore_FreeNode(node);
    /* ★ 收尾**解绑**（不是 bind）：登记通道是**进程级单例** ⇒ 若在此留下"已绑定"态，
     *   后续测试文件里"在活动作用域内创建控件/应用实例"的用例会随**文件链接顺序**得到
     *   不同结果（顺序依赖 ⇒ 潜在 flaky）⇒ 收尾必须把通道复位成进程起点的"未绑定"态。
     *   （独立验收员 W-V-T4FIX 查出：末例收尾写的是 `bindEngine()` ⇒ 跨文件污染。）
     *   ★ **判别力（量具自检，同形正例）**：本用例的前提就是"通道**未绑定**"（⇒ 登记
     *     是空操作）⇒ **全程未绑定** ⇒ 收尾态天然是"未绑定" ⇒ 若只补一条"收尾后未绑定"
     *     的断言，它**恒真**（＝静默缺口：删掉收尾解绑也照样全绿）⇒ 故先制造一次
     *     "已绑定"态再收尾解绑 ⇒ 删掉收尾解绑 ⇒ **本用例红**。 */
    bindEngine();
    unbindEngine();
    /* ★ **收尾态判据**（把注释里承诺的行为变成可判的判据）：收尾解绑之后，登记通道
     *   必须**确实**处于"未绑定"态（`AskRegisterFn()` 是唯一可读出口）。 */
    CHECK(XgI_WidgetScope_AskRegisterFn() == nullptr);
    XgI_Scope_Reset();
}

XG_TEST(Widget, ScopeFileLeavesRegisterChannelUnbound) {
    /* ★ **收尾态判据**（跨文件污染护栏）：本文件末例收尾后，**进程级**登记通道必须
     *   处于"**未绑定**"态 ⇒ 否则后续文件（按链接顺序）会继承"已绑定"态 ⇒ "在活动
     *   作用域内创建控件/应用实例"的用例会随**文件链接顺序**得到不同结果
     *   （flaky 隐患；独立验收员 W-V-T4FIX 实测：带残留 ⇒ 通道 BOUND ⇒ 实例 DEAD）。
     *   ⚠ 本用例**必须排在本文件最后**（它判的正是"上一例收尾后的状态"）。 */
    CHECK(XgI_WidgetScope_AskRegisterFn() == nullptr);
}
