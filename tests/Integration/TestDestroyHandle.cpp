/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestDestroyHandle.cpp
 *  模块:   tests（集成测试） / integration（L4 链路⑥ 销毁→句柄失效→后续访问）
 *  职责:   L7 控件生命周期 → L7 控件树 → L4 绘制遍历的跨层链路集成测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **跨了哪几层**：L7 Widget（生命周期状态机、两段式删除）+ L7 控件树
 *      （父子链、焦点链）+ L4 Render（绘制遍历对已摘除节点的处理）。
 *      **两段式删除必须断言"中间态"**：只断言"最终被释放"会漏掉"立即就释放"
 *      这种退化——那样调用方无法区分"已请求删除"与"已消失"。故本文件断言
 *      三段：请求后立即摘除（父链/焦点链/绘制都看不见它）⇒ 句柄仍可查且状态
 *      为 DEFERRED_DELETE ⇒ 安全点释放后句柄一律返回 `XG_STALE_HANDLE`。
 *
 *      **"悬空访问必须返回错误而非 UB"**（16 篇 §2 L4 的原话）是本文件的主
 *      断言：释放之后对旧句柄的每一次访问都必须拿到错误码，而不是崩溃、
 *      不是 UB、也不是"静默成功"。
 *
 *      **ABA 防护**：槽位会被复用，但句柄值必须不同 ⇒ 旧句柄不得因为"槽位
 *      又有了活对象"而复活（否则旧引用会打到新对象上）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、tests/integration/integrationharness
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（16 篇 §2 L4 集成测试层落地）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cstring>

#include "IntegrationHarness.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Widget.h"

using xguiint::FlatTree;
using xguiint::PaintProbe;

namespace {

/// 取控件的直接子节点数量（失败返回 -1）。
int32_t childCount(XgWidget parent) {
    int32_t count = -1;
    if (XgWidget_AskChildren(parent, nullptr, 0, &count) != XG_OK) {
        return -1;
    }
    return count;
}

/// 取可获焦控件数量（失败返回 -1）。
int32_t focusCount(XgWidget root) {
    XgWidget order[16];
    int32_t count = -1;
    if (XgWidget_AskFocusOrder(root, order, 16, &count) != XG_OK) {
        return -1;
    }
    return count;
}

/// 焦点链里是否**含**指定控件（失败或不含返回 false）。
///
/// ⚠ 焦点链的**长度**取决于"哪类控件进 Tab 序"（可获焦策略：非绘制项、未禁用、
/// 非装饰）⇒ 把长度写死成常量会因**无关的策略变更**而误报 ⇒ 需要的是
/// "某个具体控件在链里"这个**成员事实**。
bool focusChainContains(XgWidget root, XgWidget target) {
    XgWidget order[16];
    int32_t count = -1;
    if (XgWidget_AskFocusOrder(root, order, 16, &count) != XG_OK) {
        return false;
    }
    for (int32_t i = 0; i < count; ++i) {
        if (order[i] == target) {
            return true;
        }
    }
    return false;
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、请求销毁 ⇒ 立即摘除（父链 / 焦点链 / 绘制遍历）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationDestroy, RequestDestroyDetachesTheNodeImmediately) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    const int32_t childrenBefore = childCount(tree.root);
    const int32_t focusBefore = focusCount(tree.root);
    /* 基线断言要**精确**且**不脆**（D-23）：① root 的直接子项恰为 **2**
     * （harness 的 FlatTree 定义如此）⇒ 精确值；下界 ">= 2" 对"少建了一个子项"
     * 照样通过 ⇒ 假绿。② 焦点链的**长度**取决于"哪类控件进 Tab 序"（可获焦策略），
     * 写死数字会让"策略变了"误报成"销毁逻辑坏了" ⇒ 改为断言**成员**：
     * 可获焦的 childB 必须在链里（BUTTON：非绘制项、未禁用、无装饰标记）。 */
    CHECK_EQ(childrenBefore, 2);
    CHECK(focusChainContains(tree.root, tree.childB));

    /* 请求销毁 ⇒ 立即摘除，但**句柄仍可查**（中间态）。 */
    CHECK_EQ(XgWidget_RequestDestroy(tree.childB), static_cast<long long>(XG_OK));

    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(tree.childB, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(state),
             static_cast<long long>(XG_WIDGET_STATE_DEFERRED_DELETE));

    /* 父链：子节点立即少一个（用户看不到已删控件）。 */
    CHECK_EQ(childCount(tree.root), childrenBefore - 1);
    /* 焦点链：同样立即少一个。 */
    CHECK_EQ(focusCount(tree.root), focusBefore - 1);
    /* 幂等：重复请求仍然成功。 */
    CHECK_EQ(XgWidget_RequestDestroy(tree.childB), static_cast<long long>(XG_OK));
}

XG_TEST(IntegrationDestroy, DestroyedNodeIsSkippedByPaintTraversal) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    PaintProbe probe;
    CHECK_EQ(XgWidget_SetPaintHandler(tree.root, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childA, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(tree.childB, xguiint::onProbePaint, &probe),
             static_cast<long long>(XG_OK));

    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 100);

    CHECK_EQ(XgWidget_PaintTree(tree.root, sink, &viewport), static_cast<long long>(XG_OK));
    CHECK_EQ(probe.calls, 3);
    CHECK_EQ(probe.order[2], static_cast<int32_t>(XgHandle_AskSlot(tree.childB)));

    /* 销毁之后 ⇒ 绘制遍历不得再访问它。 */
    CHECK_EQ(XgWidget_RequestDestroy(tree.childB), static_cast<long long>(XG_OK));
    probe.reset();
    CHECK_EQ(XgWidget_PaintTree(tree.root, sink, &viewport), static_cast<long long>(XG_OK));
    CHECK_EQ(probe.calls, 2);
    CHECK_EQ(probe.orderCount, 2);
    CHECK_EQ(probe.order[0], static_cast<int32_t>(XgHandle_AskSlot(tree.root)));
    CHECK_EQ(probe.order[1], static_cast<int32_t>(XgHandle_AskSlot(tree.childA)));
    /* 被删节点的槽号不得出现在访问序列里。 */
    CHECK_NE(probe.order[0], static_cast<int32_t>(XgHandle_AskSlot(tree.childB)));
    CHECK_NE(probe.order[1], static_cast<int32_t>(XgHandle_AskSlot(tree.childB)));
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、安全点释放 ⇒ 悬空句柄一律返回错误（不是 UB）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationDestroy, DanglingHandleReturnsErrorInsteadOfUndefinedBehaviour) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    const XgWidget dead = tree.childB;
    CHECK_EQ(XgWidget_RequestDestroy(dead), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_PumpDeferredDeletes(), static_cast<long long>(XG_OK));

    /* 释放之后：每一次访问旧句柄都必须拿到 `XG_STALE_HANDLE`。 */
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(dead, &state), static_cast<long long>(XG_STALE_HANDLE));

    XgRectF bounds;
    std::memset(&bounds, 0, sizeof(bounds));
    CHECK_EQ(XgWidget_AskBounds(dead, &bounds), static_cast<long long>(XG_STALE_HANDLE));

    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    CHECK_EQ(XgWidget_AskKind(dead, &kind), static_cast<long long>(XG_STALE_HANDLE));

    CHECK_EQ(XgWidget_QueueRepaint(dead), static_cast<long long>(XG_STALE_HANDLE));
    CHECK_EQ(XgWidget_QueueRelayout(dead), static_cast<long long>(XG_STALE_HANDLE));

    XgHandle parent = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_AskParent(dead, &parent), static_cast<long long>(XG_STALE_HANDLE));

    int32_t count = -1;
    CHECK_EQ(XgWidget_AskChildren(dead, nullptr, 0, &count),
             static_cast<long long>(XG_STALE_HANDLE));

    /* 释放之后再请求销毁也必须是错误（不是"幂等成功"）。 */
    CHECK_EQ(XgWidget_RequestDestroy(dead), static_cast<long long>(XG_STALE_HANDLE));

    /* 画一个含悬空节点的树也必须返回错误，而不是崩。 */
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 100);
    CHECK_EQ(XgWidget_PaintTree(dead, sink, &viewport), static_cast<long long>(XG_STALE_HANDLE));
}

XG_TEST(IntegrationDestroy, ReusedSlotDoesNotReviveTheOldHandle) {
    FlatTree tree;
    CHECK(xguiint::buildFlatTree(&tree));

    const XgWidget dead = tree.childB;
    CHECK_EQ(XgWidget_RequestDestroy(dead), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_PumpDeferredDeletes(), static_cast<long long>(XG_OK));

    /* 槽位会被复用（回收策略是 LIFO）⇒ 新对象的槽号可能与旧对象相同。 */
    XgWidget fresh = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, tree.root, &fresh),
             static_cast<long long>(XG_OK));
    CHECK(fresh != XG_HANDLE_NULL);

    /* 但句柄值必须不同（世代号不同）⇒ 旧句柄不得复活。 */
    CHECK(fresh != dead);
    XgWidgetState staleState = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(dead, &staleState), static_cast<long long>(XG_STALE_HANDLE));

    /* 新对象是活的（状态推进到 ATTACHED）。 */
    XgWidgetState freshState = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(fresh, &freshState), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(freshState),
             static_cast<long long>(XG_WIDGET_STATE_ATTACHED));
}
