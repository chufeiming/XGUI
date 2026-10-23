/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestWidgetRetire.cpp
 *  模块:   tests（单元测试） / widget（L7 控件与样式） / scope（退役态）
 *  职责:   L7「退役态」的判据：句柄立刻悬空 + 内存延后释放 + 既有语义不回归
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **退役态要断言两件事，而它们是分开的**：① **句柄立刻悬空**（解析 ⇒
 *      `XG_STALE_HANDLE`，**在泵运行之前**）；② **内存延后释放**（泵运行前节点
 *      仍在 L7 表里 ⇒ 计数不减；泵运行后才真正归还槽位）。只断言①会漏掉
 *      "立即就释放"这种退化（那样内存回收时机被改了）；只断言②会漏掉
 *      "句柄还活着"这种退化（那样宿主重新校验会误判为有效）。
 *
 *      **"计数不减"是内存未释放的可观测证据**：L7 只在真正释放节点时给
 *      `destroyedCount` 计数（`coreReleaseSubtree`）⇒ 退役后、泵前计数不动 ⇒
 *      节点没被释放 ⇒ 其内存仍归 L7 表所有（没泄漏、没早崩）。
 *
 *      **与 `XgWidget_RequestDestroy` 的差别要显式断言**：摘除段（离开父链）
 *      两者一致，但摘除段的句柄**RequestDestroy 仍可查**、**退役立即悬空** ⇒
 *      断言这一对，才能证明"退役"是**新增的第三态**而不是把既有语义改了。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Widget/Internal/ 下的内部头、Core/Internal/Scope.h；白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例结束时作用域栈为空、引擎接线被解除、创建的节点都被释放
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-B：L7「退役态」判据）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Core/Internal/Scope.h"
#include "Widget/Internal/WidgetCore.h"
#include "Widget/Internal/WidgetScope.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 把 L7 接到真实的 L0 作用域引擎上（登记通道 + **层内退役原语**）。
void bindEngine() {
    XgI_WidgetScope_SetRegisterFn(&XgI_Scope_Register);
    XgI_WidgetScope_SetDestroyFn(&XgWidgetCore_ScopeDestroy);
}

/// 只接登记通道（**不接**销毁原语）⇒ 检验"未注入时退回层内退役原语"。
void bindRegisterOnly() {
    XgI_WidgetScope_SetRegisterFn(&XgI_Scope_Register);
    XgI_WidgetScope_SetDestroyFn(nullptr);
}

/// 解除接线（把进程级接线位恢复成"未绑定"）。
void unbindEngine() {
    XgI_WidgetScope_SetRegisterFn(nullptr);
    XgI_WidgetScope_SetDestroyFn(nullptr);
}

/// 句柄是否仍能解析（**对外**解析口径：退役 ⇒ 悬空）。
bool handleAlive(XgHandle h) {
    XgWNode* node = nullptr;
    return XgWidgetCore_Lookup(h, &node) == XG_OK;
}

/// 当前待释放（DEFERRED_DELETE）控件数。
int64_t pendingCount() {
    XgWidgetStats stats = {};
    (void)XgWidget_AskStats(&stats);
    return stats.pendingDelete;
}

/// 累计已销毁控件数。
int64_t destroyedCount() {
    XgWidgetStats stats = {};
    (void)XgWidget_AskStats(&stats);
    return stats.destroyedCount;
}

/// 把待释放队列**抽干**（释放已在待释放队列里的节点）+ 清空作用域栈。
///
/// ⚠ **为什么每个用例都要先抽干**：待释放队列是**进程级**的 ⇒ 别的用例
///   （如 `RequestDestroyIsIdempotent`）留下的待释放节点会混进本用例的计数 ⇒
///   "泵之后"的差值就不精确了。⇒ 先抽干再取基线 ⇒ 差值只属于本用例。
/// ⚠ **还要清空作用域栈**：作用域是**线程私有**的进程状态 ⇒ 别的用例压着作用域
///   时，本用例创建的控件会被登记进去 ⇒ 在别处弹出作用域时把本用例的控件退役
///   ⇒ 计数串台。⇒ 每个用例都从"无作用域"开始。
void prepareEnv() {
    XgI_Scope_Reset();
    (void)XgWidgetCore_PumpDeferredDeletes();
}

}  // namespace

/* ── 退役态本身 ──────────────────────────────────────────────────────────── */

XG_TEST(WidgetRetire, RetiredHandleBecomesStaleImmediately) {
    prepareEnv();
    XgWidget parent = XG_HANDLE_NULL;
    XgWidget child = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &child),
             static_cast<long long>(XG_OK));

    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_Lookup(child, &node), static_cast<long long>(XG_OK));
    CHECK(node != nullptr);

    CHECK_EQ(XgWidgetCore_RetireNode(node), static_cast<long long>(XG_OK));

    /* ① 句柄**立刻**悬空（对外解析口径） */
    XgWNode* resolved = nullptr;
    CHECK_EQ(XgWidgetCore_Lookup(child, &resolved), static_cast<long long>(XG_STALE_HANDLE));
    CHECK(resolved == nullptr);
    CHECK(!handleAlive(child));
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(child, &state), static_cast<long long>(XG_STALE_HANDLE));

    /* ② 立即摘除（与 RequestDestroy 同款：用户看不到已退役控件） */
    int32_t children = -1;
    CHECK_EQ(XgWidget_AskChildren(parent, nullptr, 0, &children), static_cast<long long>(XG_OK));
    CHECK_EQ(children, 0);

    /* ③ 清理：让父节点一起回收（被退役的子节点走泵回收） */
    CHECK_EQ(XgWidget_DestroyNow(parent), static_cast<long long>(XG_OK));
    prepareEnv();
}

XG_TEST(WidgetRetire, RetiredMemoryIsReleasedOnlyAfterPump) {
    prepareEnv();
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));

    const int64_t pendingBefore = pendingCount();
    const int64_t destroyedBefore = destroyedCount();

    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_Lookup(widget, &node), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidgetCore_RetireNode(node), static_cast<long long>(XG_OK));

    /* ① 泵**之前**：内存**未**释放（计数不减 ⇒ 节点仍在 L7 表里） */
    CHECK_EQ(pendingCount(), pendingBefore + 1);
    CHECK_EQ(destroyedCount(), destroyedBefore);
    CHECK(!handleAlive(widget));

    /* ② 泵**之后**：节点被回收 */
    CHECK_EQ(XgWidgetCore_PumpDeferredDeletes(), static_cast<long long>(XG_OK));
    CHECK_EQ(pendingCount(), pendingBefore);
    CHECK_EQ(destroyedCount(), destroyedBefore + 1);
    CHECK(!handleAlive(widget));
}

XG_TEST(WidgetRetire, RetireIsIdempotent) {
    prepareEnv();
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));

    const int64_t pendingBefore = pendingCount();
    const int64_t destroyedBefore = destroyedCount();

    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_Lookup(widget, &node), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidgetCore_RetireNode(node), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidgetCore_RetireNode(node), static_cast<long long>(XG_OK));

    /* 只计一次、只入队一次 ⇒ 泵只释放一次 */
    CHECK_EQ(pendingCount(), pendingBefore + 1);
    CHECK_EQ(XgWidgetCore_PumpDeferredDeletes(), static_cast<long long>(XG_OK));
    CHECK_EQ(destroyedCount(), destroyedBefore + 1);
    CHECK_EQ(pendingCount(), pendingBefore);
}

XG_TEST(WidgetRetire, RetireRejectsNullNode) {
    /* 失败契约：空节点 ⇒ XG_BAD_PARAM（不崩、不写出参——本原语无出参） */
    CHECK_EQ(XgWidgetCore_RetireNode(nullptr), static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(WidgetRetire, RetireCascadesToSubtreeHandles) {
    prepareEnv();
    XgWidget root = XG_HANDLE_NULL;
    XgWidget mid = XG_HANDLE_NULL;
    XgWidget leaf = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &root),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, root, &mid),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, mid, &leaf),
             static_cast<long long>(XG_OK));

    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_Lookup(root, &node), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidgetCore_RetireNode(node), static_cast<long long>(XG_OK));

    /* 整棵子树的句柄都立刻悬空 */
    CHECK(!handleAlive(root));
    CHECK(!handleAlive(mid));
    CHECK(!handleAlive(leaf));

    /* 泵一次 ⇒ 三个节点一起回收 */
    const int64_t destroyedBefore = destroyedCount();
    CHECK_EQ(XgWidgetCore_PumpDeferredDeletes(), static_cast<long long>(XG_OK));
    CHECK_EQ(destroyedCount(), destroyedBefore + 3);
}

/* ── 既有语义不回归：退役 ≠ RequestDestroy ───────────────────────────────── */

XG_TEST(WidgetRetire, RequestDestroyKeepsHandleQueryableButRetireDoesNot) {
    prepareEnv();
    XgWidget requested = XG_HANDLE_NULL;
    XgWidget retired = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &requested),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &retired),
             static_cast<long long>(XG_OK));

    /* ① RequestDestroy：摘除段句柄**仍可查**（既有语义，不得改） */
    CHECK_EQ(XgWidget_RequestDestroy(requested), static_cast<long long>(XG_OK));
    CHECK(handleAlive(requested));
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(requested, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state, static_cast<long long>(XG_WIDGET_STATE_DEFERRED_DELETE));

    /* ② 退役：摘除段句柄**立刻悬空**（新增的第三态） */
    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_Lookup(retired, &node), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidgetCore_RetireNode(node), static_cast<long long>(XG_OK));
    CHECK(!handleAlive(retired));

    CHECK_EQ(XgWidgetCore_PumpDeferredDeletes(), static_cast<long long>(XG_OK));
}

/* ── 端到端：作用域退出 ⇒ L7 节点立即悬空 ───────────────────────────────── */

XG_TEST(WidgetRetire, ScopePopRetiresWidgetHandleBeforePump) {
    prepareEnv();
    XgI_Scope_Reset();
    bindEngine();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), static_cast<long long>(XG_OK));

    /* 作用域内创建的控件 ⇒ 自动登记 */
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));
    CHECK(handleAlive(widget));

    const int64_t pendingBefore = pendingCount();
    const int64_t destroyedBefore = destroyedCount();

    /* 作用域退出 ⇒ 节点被退役 */
    CHECK_EQ(XgI_Scope_Pop(), static_cast<long long>(XG_OK));

    /* ① 句柄**立刻**悬空（泵还没跑） */
    CHECK(!handleAlive(widget));
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(widget, &state), static_cast<long long>(XG_STALE_HANDLE));
    /* ② 内存**尚未**释放（待释放计数 +1、已销毁计数不动） */
    CHECK_EQ(pendingCount(), pendingBefore + 1);
    CHECK_EQ(destroyedCount(), destroyedBefore);
    /* ③ 泵跑一次 ⇒ 回收 */
    CHECK_EQ(XgWidgetCore_PumpDeferredDeletes(), static_cast<long long>(XG_OK));
    CHECK_EQ(destroyedCount(), destroyedBefore + 1);
    CHECK_EQ(pendingCount(), pendingBefore);

    unbindEngine();
    XgI_Scope_Reset();
}

XG_TEST(WidgetRetire, ScopePopWithoutInjectedDestroyStillRetires) {
    /* 未注入销毁原语时**不得**静默不销毁（否则对象活过作用域 ⇒ 契约破口） */
    prepareEnv();
    XgI_Scope_Reset();
    bindRegisterOnly();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), static_cast<long long>(XG_OK));

    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));

    CHECK_EQ(XgI_Scope_Pop(), static_cast<long long>(XG_OK));
    CHECK(!handleAlive(widget));

    const int64_t destroyedBefore = destroyedCount();
    CHECK_EQ(XgWidgetCore_PumpDeferredDeletes(), static_cast<long long>(XG_OK));
    CHECK_EQ(destroyedCount(), destroyedBefore + 1);

    unbindEngine();
    XgI_Scope_Reset();
}

XG_TEST(WidgetRetire, ScopeDestroyToleratesAlreadyDestroyedNode) {
    /* 销毁回调必须容忍"对象已经不在了"（引擎对销毁回调的规定） */
    prepareEnv();
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));
    const XgHandle handle = widget;
    CHECK_EQ(XgWidget_DestroyNow(widget), static_cast<long long>(XG_OK));
    CHECK(!handleAlive(handle));

    /* 对已消失的对象调用销毁原语 ⇒ 不崩、不重复释放 */
    XgWidgetCore_ScopeDestroy(handle, nullptr);
    const int64_t destroyedAfter = destroyedCount();
    CHECK_EQ(XgWidgetCore_PumpDeferredDeletes(), static_cast<long long>(XG_OK));
    CHECK_EQ(destroyedCount(), destroyedAfter);
}

XG_TEST(WidgetRetire, UnboundEngineLeavesWidgetUntouched) {
    /* 未绑定引擎 ⇒ 登记是空操作 ⇒ 作用域退出**不**影响既有控件（行为与今天一致） */
    prepareEnv();
    XgI_Scope_Reset();
    unbindEngine();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), static_cast<long long>(XG_OK));

    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));

    CHECK_EQ(XgI_Scope_Pop(), static_cast<long long>(XG_OK));
    CHECK(handleAlive(widget));

    CHECK_EQ(XgWidget_DestroyNow(widget), static_cast<long long>(XG_OK));
    XgI_Scope_Reset();
}
