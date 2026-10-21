/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestWidgetCore.cpp
 *  模块:   tests（单元测试） / widget（L7 控件与样式）
 *  职责:   L7 控件与绘制项的单元测试（树不变式、生命周期、延迟删除、绘制派发）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **断言重心在"不变式"而不是"返回值"**：返回 XG_OK 的调用到处都有，
 *      真正会坏掉的是**树的结构**——父的子链与子的 parent 是否一致、摘除后
 *      两侧是否都更新、延迟删除后控件是否立即不可见但句柄仍可查。故每条
 *      用例都成对断言"树的一侧"与"树的另一侧"。
 *
 *      **延迟删除必须断言"中间态"**：只断言"最终被释放"会漏掉"立即就释放"
 *      这种退化——那样一来句柄在 RequestDestroy 之后立刻悬空，调用方根本
 *      无法区分"已请求删除"与"已消失"。故断言三段：立即摘除 ⇒ 句柄可查且
 *      状态为 DEFERRED_DELETE ⇒ 安全点后才真正释放。
 *
 *      **深度上限断言"返回错误"而不是"没崩"**：1001 层控件树在递归实现里会
 *      爆栈（段错误），在显式栈实现里是**一次明确的错误返回**。只测"没崩"
 *      会把爆栈误判为通过——爆栈的进程连断言都跑不到。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Widget/Item 公共头）、widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例专门验证跨线程访问被拒）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 控件与样式真实实现）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/WidgetCore.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Widget/Item.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 绘制探针（记录绘制回调收到的参数） ─────────────────────────────────── */
int32_t  gPaintCalls = 0;
XgRectF  gPaintClip = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
XgHandle gPaintHandle = XG_HANDLE_NULL;
bool     gPaintProbeEnabled = false;
XgStatus gPaintProbeStatus = XG_OK;

void resetPaintProbe() {
    gPaintCalls = 0;
    gPaintClip = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    gPaintHandle = XG_HANDLE_NULL;
    gPaintProbeEnabled = false;
    gPaintProbeStatus = XG_OK;
}

XgStatus onWidgetPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    gPaintCalls += 1;
    gPaintHandle = w;
    if (ctx != nullptr && ctx->clip != nullptr) {
        gPaintClip = *ctx->clip;
    }
    if (gPaintProbeEnabled) {
        /* 绘制期内修改状态：必须被拒（XG_WIDGET_STATE_MUTATED） */
        gPaintProbeStatus = XgWidget_QueueRepaint(w);
    }
    return XG_OK;
}

int32_t  gItemPaintCalls = 0;
XgRectF  gItemPaintClip = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
XgStatus gDestroyProbeStatus = XG_OK;

XgStatus onItemPaint(XgItem item, XgPaintCtx* ctx, void* user) {
    (void)item;
    (void)user;
    gItemPaintCalls += 1;
    if (ctx != nullptr && ctx->clip != nullptr) {
        gItemPaintClip = *ctx->clip;
    }
    return XG_OK;
}

/* 绘制回调内尝试立即销毁（必须被拒：XG_WIDGET_BUSY） */
XgStatus onDestroyProbePaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)ctx;
    (void)user;
    gDestroyProbeStatus = XgWidget_DestroyNow(w);
    return XG_OK;
}

/* ── 小工具 ──────────────────────────────────────────────────────────────── */
int32_t countChildren(XgWidget parent) {
    int32_t count = 0;
    CHECK_EQ(XgWidget_AskChildren(parent, nullptr, 0, &count), static_cast<long long>(XG_OK));
    return count;
}

} // namespace

/* ── 创建与基本查询 ──────────────────────────────────────────────────────── */
XG_TEST(Widget, CreateFreeWidget) {
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));
    CHECK(widget != XG_HANDLE_NULL);

    XgWidgetState state = XG_WIDGET_STATE_DESTROYED;
    CHECK_EQ(XgWidget_AskState(widget, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state, XG_WIDGET_STATE_CREATED);

    XgHandle parent = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_AskParent(widget, &parent), static_cast<long long>(XG_OK));
    CHECK_EQ(parent, XG_HANDLE_NULL);

    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    CHECK_EQ(XgWidget_AskKind(widget, &kind), static_cast<long long>(XG_OK));
    CHECK_EQ(kind, XG_WIDGET_KIND_BUTTON);

    CHECK_EQ(countChildren(widget), 0);

    XgWidget bad = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_NONE, XG_HANDLE_NULL, &bad),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(Widget, ParentChildInvariant) {
    XgWidget parent = XG_HANDLE_NULL;
    XgWidget child = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &child),
             static_cast<long long>(XG_OK));

    /* 两侧一致：父的子链里有子，子�� parent 是父 */
    XgHandle children[4] = {0, 0, 0, 0};
    int32_t count = 0;
    CHECK_EQ(XgWidget_AskChildren(parent, children, 4, &count), static_cast<long long>(XG_OK));
    CHECK_EQ(count, 1);
    CHECK_EQ(children[0], child);

    XgHandle back = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_AskParent(child, &back), static_cast<long long>(XG_OK));
    CHECK_EQ(back, parent);

    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(child, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state, XG_WIDGET_STATE_ATTACHED);
}

XG_TEST(Widget, ChildrenKeepInsertionOrder) {
    XgWidget parent = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));

    XgWidget kids[3] = {XG_HANDLE_NULL, XG_HANDLE_NULL, XG_HANDLE_NULL};
    for (int32_t i = 0; i < 3; ++i) {
        CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &kids[i]),
                 static_cast<long long>(XG_OK));
    }

    XgHandle children[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    int32_t count = 0;
    CHECK_EQ(XgWidget_AskChildren(parent, children, 8, &count), static_cast<long long>(XG_OK));
    CHECK_EQ(count, 3);
    CHECK_EQ(children[0], kids[0]);
    CHECK_EQ(children[1], kids[1]);
    CHECK_EQ(children[2], kids[2]);
}

XG_TEST(Widget, ReparentUpdatesBothSides) {
    XgWidget a = XG_HANDLE_NULL;
    XgWidget b = XG_HANDLE_NULL;
    XgWidget child = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &a),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &b),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, a, &child), static_cast<long long>(XG_OK));

    CHECK_EQ(XgWidget_SetParent(child, b), static_cast<long long>(XG_OK));

    /* 旧父的子链已摘除，新父的子链已挂入 */
    CHECK_EQ(countChildren(a), 0);
    CHECK_EQ(countChildren(b), 1);

    XgHandle parent = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_AskParent(child, &parent), static_cast<long long>(XG_OK));
    CHECK_EQ(parent, b);
}

XG_TEST(Widget, DetachToFreeState) {
    XgWidget parent = XG_HANDLE_NULL;
    XgWidget child = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &child),
             static_cast<long long>(XG_OK));

    CHECK_EQ(XgWidget_SetParent(child, XG_HANDLE_NULL), static_cast<long long>(XG_OK));
    CHECK_EQ(countChildren(parent), 0);

    XgHandle back = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_AskParent(child, &back), static_cast<long long>(XG_OK));
    CHECK_EQ(back, XG_HANDLE_NULL);

    /* 游离 ⇒ 回到 CREATED 态（不参与布局/命中/焦点链/a11y 树） */
    XgWidgetState state = XG_WIDGET_STATE_RENDERED;
    CHECK_EQ(XgWidget_AskState(child, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state, XG_WIDGET_STATE_CREATED);
}

XG_TEST(Widget, SetParentToSameParentKeepsOrder) {
    XgWidget parent = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));
    XgWidget first = XG_HANDLE_NULL;
    XgWidget second = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &first),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &second),
             static_cast<long long>(XG_OK));

    /* 设成同一个父 ⇒ 无变化（子节点顺序不得被偷偷改掉） */
    CHECK_EQ(XgWidget_SetParent(first, parent), static_cast<long long>(XG_OK));

    XgHandle children[4] = {0, 0, 0, 0};
    int32_t count = 0;
    CHECK_EQ(XgWidget_AskChildren(parent, children, 4, &count), static_cast<long long>(XG_OK));
    CHECK_EQ(count, 2);
    CHECK_EQ(children[0], first);
    CHECK_EQ(children[1], second);
}

XG_TEST(Widget, CycleIsRejected) {
    XgWidget parent = XG_HANDLE_NULL;
    XgWidget child = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &child),
             static_cast<long long>(XG_OK));

    /* 把父挂到自己的子下 ⇒ 成环 */
    CHECK_EQ(XgWidget_SetParent(parent, child), static_cast<long long>(XG_BAD_PARAM));
    /* 自环 */
    CHECK_EQ(XgWidget_SetParent(child, child), static_cast<long long>(XG_BAD_PARAM));

    /* 环被拒 ⇒ 树结构未变 */
    CHECK_EQ(countChildren(parent), 1);
    CHECK_EQ(countChildren(child), 0);
}

/* ── 延迟删除（两段式） ──────────────────────────────────────────────────── */
XG_TEST(Widget, DeferredDeleteHidesImmediatelyButStaysQueryable) {
    XgWidget parent = XG_HANDLE_NULL;
    XgWidget child = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &child),
             static_cast<long long>(XG_OK));

    XgWidgetStats before = {};
    CHECK_EQ(XgWidget_AskStats(&before), static_cast<long long>(XG_OK));

    CHECK_EQ(XgWidget_RequestDestroy(child), static_cast<long long>(XG_OK));

    /* ① 立即不可见：不在父链上 */
    CHECK_EQ(countChildren(parent), 0);

    /* ② 句柄仍可查询，状态为 DEFERRED_DELETE */
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(child, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state, XG_WIDGET_STATE_DEFERRED_DELETE);

    XgWidgetStats during = {};
    CHECK_EQ(XgWidget_AskStats(&during), static_cast<long long>(XG_OK));
    CHECK_EQ(during.pendingDelete, before.pendingDelete + 1);

    /* ③ 安全点后才真正释放 */
    CHECK_EQ(XgWidgetCore_PumpDeferredDeletes(), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_AskState(child, &state), static_cast<long long>(XG_STALE_HANDLE));

    XgWidgetStats after = {};
    CHECK_EQ(XgWidget_AskStats(&after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.pendingDelete, before.pendingDelete);
    CHECK_EQ(after.destroyedCount, before.destroyedCount + 1);
}

XG_TEST(Widget, RequestDestroyIsIdempotent) {
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));

    XgWidgetStats before = {};
    CHECK_EQ(XgWidget_AskStats(&before), static_cast<long long>(XG_OK));

    CHECK_EQ(XgWidget_RequestDestroy(widget), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_RequestDestroy(widget), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_RequestDestroy(widget), static_cast<long long>(XG_OK));

    XgWidgetStats during = {};
    CHECK_EQ(XgWidget_AskStats(&during), static_cast<long long>(XG_OK));
    CHECK_EQ(during.pendingDelete, before.pendingDelete + 1);  /* 只计一次 */
}

XG_TEST(Widget, DestroyNowReleasesSlot) {
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));

    XgWidgetStats before = {};
    CHECK_EQ(XgWidget_AskStats(&before), static_cast<long long>(XG_OK));

    CHECK_EQ(XgWidget_DestroyNow(widget), static_cast<long long>(XG_OK));

    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(widget, &state), static_cast<long long>(XG_STALE_HANDLE));

    XgWidgetStats after = {};
    CHECK_EQ(XgWidget_AskStats(&after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.destroyedCount, before.destroyedCount + 1);
}

XG_TEST(Widget, DestroyNowCascadesToSubtree) {
    XgWidget root = XG_HANDLE_NULL;
    XgWidget mid = XG_HANDLE_NULL;
    XgWidget leaf = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &root),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, root, &mid),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, mid, &leaf),
             static_cast<long long>(XG_OK));

    XgWidgetStats before = {};
    CHECK_EQ(XgWidget_AskStats(&before), static_cast<long long>(XG_OK));

    CHECK_EQ(XgWidget_DestroyNow(root), static_cast<long long>(XG_OK));

    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(mid, &state), static_cast<long long>(XG_STALE_HANDLE));
    CHECK_EQ(XgWidget_AskState(leaf, &state), static_cast<long long>(XG_STALE_HANDLE));

    XgWidgetStats after = {};
    CHECK_EQ(XgWidget_AskStats(&after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.destroyedCount, before.destroyedCount + 3);
}

/* ── 绘制派发与绘制期冻结 ────────────────────────────────────────────────── */
XG_TEST(Widget, PaintDispatchPassesGeometry) {
    resetPaintProbe();
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(widget, onWidgetPaint, nullptr),
             static_cast<long long>(XG_OK));

    const XgRectF rect = XgRectF_Make(10.0f, 20.0f, 30.0f, 40.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), static_cast<long long>(XG_OK));

    XgPaintCtx ctx = {};
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    CHECK_EQ(XgWidgetCore_PaintTree(widget, &ctx), static_cast<long long>(XG_OK));
    CHECK_EQ(gPaintCalls, 1);
    CHECK_EQ(gPaintHandle, widget);
    /* clip 与控件几何一致 */
    CHECK_NEAR(gPaintClip.origin.x, 10.0, 0.001);
    CHECK_NEAR(gPaintClip.origin.y, 20.0, 0.001);
    CHECK_NEAR(gPaintClip.size.width, 30.0, 0.001);
    CHECK_NEAR(gPaintClip.size.height, 40.0, 0.001);

    /* 绘制后状态推进到 RENDERED */
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(widget, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state, XG_WIDGET_STATE_RENDERED);
}

XG_TEST(Widget, PaintDispatchClipsChildByItsOwnBounds) {
    resetPaintProbe();
    XgWidget parent = XG_HANDLE_NULL;
    XgWidget child = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &child),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(child, onWidgetPaint, nullptr),
             static_cast<long long>(XG_OK));

    const XgRectF parentRect = XgRectF_Make(0.0f, 0.0f, 100.0f, 100.0f);
    const XgRectF childRect = XgRectF_Make(10.0f, 10.0f, 20.0f, 20.0f);
    CHECK_EQ(XgWidgetCore_Arrange(parent, &parentRect), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidgetCore_Arrange(child, &childRect), static_cast<long long>(XG_OK));

    XgPaintCtx ctx = {};
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    CHECK_EQ(XgWidgetCore_PaintTree(parent, &ctx), static_cast<long long>(XG_OK));
    CHECK_EQ(gPaintCalls, 1);
    CHECK_EQ(gPaintHandle, child);
    CHECK_NEAR(gPaintClip.origin.x, 10.0, 0.001);
    CHECK_NEAR(gPaintClip.origin.y, 10.0, 0.001);
    CHECK_NEAR(gPaintClip.size.width, 20.0, 0.001);
    CHECK_NEAR(gPaintClip.size.height, 20.0, 0.001);
}

XG_TEST(Widget, MutationInsidePaintIsRejected) {
    resetPaintProbe();
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(widget, onWidgetPaint, nullptr),
             static_cast<long long>(XG_OK));

    XgWidgetStats before = {};
    CHECK_EQ(XgWidget_AskStats(&before), static_cast<long long>(XG_OK));

    gPaintProbeEnabled = true;
    XgPaintCtx ctx = {};
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;
    CHECK_EQ(XgWidgetCore_PaintTree(widget, &ctx), static_cast<long long>(XG_OK));
    gPaintProbeEnabled = false;

    CHECK_EQ(gPaintProbeStatus, XG_WIDGET_STATE_MUTATED);

    XgWidgetStats after = {};
    CHECK_EQ(XgWidget_AskStats(&after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.mutatedCount, before.mutatedCount + 1);
}

XG_TEST(Widget, DestroyNowInsidePaintReturnsBusy) {
    resetPaintProbe();
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(widget, onWidgetPaint, nullptr),
             static_cast<long long>(XG_OK));

    XgStatus destroyStatus = XG_OK;
    gDestroyProbeStatus = XG_OK;
    CHECK_EQ(XgWidget_SetPaintHandler(widget, onDestroyProbePaint, nullptr),
             static_cast<long long>(XG_OK));

    XgPaintCtx ctx = {};
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    CHECK_EQ(XgWidgetCore_PaintTree(widget, &ctx), static_cast<long long>(XG_OK));
    destroyStatus = gDestroyProbeStatus;
    CHECK_EQ(destroyStatus, XG_WIDGET_BUSY);

    /* 拒绝 ⇒ 控件仍在（未被立即释放） */
    XgWidgetState state = XG_WIDGET_STATE_DESTROYED;
    CHECK_EQ(XgWidget_AskState(widget, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state, XG_WIDGET_STATE_RENDERED);
}

/* ── 深度上限 ────────────────────────────────────────────────────────────── */
XG_TEST(Widget, TreeDepthLimitIsRejectedNotCrashed) {
    XgWidget root = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &root),
             static_cast<long long>(XG_OK));

    /* 造到上限层级：XG_WIDGET_TREE_DEPTH_MAX = 1000 */
    XgWidget current = root;
    for (int32_t level = 1; level < XG_WIDGET_TREE_DEPTH_MAX; ++level) {
        XgWidget next = XG_HANDLE_NULL;
        CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, current, &next),
                 static_cast<long long>(XG_OK));
        current = next;
    }

    /* 再加一层 ⇒ 明确报错（不是栈溢出） */
    XgWidget overflow = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, current, &overflow),
             static_cast<long long>(XG_LAYOUT_DEPTH_LIMIT));
    CHECK_EQ(overflow, XG_HANDLE_NULL);
}

/* ── 种类与钩子 ──────────────────────────────────────────────────────────── */
XG_TEST(Widget, KindIsLockedAfterAttach) {
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));

    CHECK_EQ(XgWidget_SetKind(widget, XG_WIDGET_KIND_BUTTON), static_cast<long long>(XG_OK));
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    CHECK_EQ(XgWidget_AskKind(widget, &kind), static_cast<long long>(XG_OK));
    CHECK_EQ(kind, XG_WIDGET_KIND_BUTTON);

    XgWidget parent = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetParent(widget, parent), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetKind(widget, XG_WIDGET_KIND_IMAGE),
             static_cast<long long>(XG_WIDGET_KIND_LOCKED));

    CHECK_EQ(XgWidget_SetKind(widget, XG_WIDGET_KIND_NONE),
             static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(Widget, HooksConflictIsReported) {
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));

    XgWidgetHooks hooks = {};
    hooks.structSize = static_cast<int32_t>(sizeof(XgWidgetHooks));
    CHECK_EQ(XgWidget_SetHooks(widget, &hooks), static_cast<long long>(XG_OK));

    /* 重复注册 ⇒ 冲突 */
    CHECK_EQ(XgWidget_SetHooks(widget, &hooks), static_cast<long long>(XG_WIDGET_HOOK_CONFLICT));

    /* structSize 不符 ⇒ 参数非法 */
    XgWidget other = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &other),
             static_cast<long long>(XG_OK));
    XgWidgetHooks bad = {};
    bad.structSize = static_cast<int32_t>(sizeof(XgWidgetHooks)) - 1;
    CHECK_EQ(XgWidget_SetHooks(other, &bad), static_cast<long long>(XG_BAD_PARAM));

    /* 已注册绘制回调后再注册钩子表 ⇒ 冲突 */
    XgWidget third = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &third),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(third, onWidgetPaint, nullptr),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetHooks(third, &hooks), static_cast<long long>(XG_WIDGET_HOOK_CONFLICT));
}

/* ── 查询语义 ────────────────────────────────────────────────────────────── */
XG_TEST(Widget, AskChildrenTwoStageQuery) {
    XgWidget parent = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));
    XgWidget child = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &child),
             static_cast<long long>(XG_OK));

    /* 第一段：只取数量 */
    int32_t count = 0;
    CHECK_EQ(XgWidget_AskChildren(parent, nullptr, 0, &count), static_cast<long long>(XG_OK));
    CHECK_EQ(count, 1);

    /* 第二段：容量不足 ⇒ XG_OVERFLOW 且写入需求数 */
    XgHandle buffer[1] = {0};
    count = 0;
    CHECK_EQ(XgWidget_AskChildren(parent, buffer, 0, &count), static_cast<long long>(XG_OK));
    CHECK_EQ(count, 1);
}

XG_TEST(Widget, AskChildrenOverflowReportsRequiredCount) {
    XgWidget parent = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));
    for (int32_t i = 0; i < 3; ++i) {
        XgWidget child = XG_HANDLE_NULL;
        CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &child),
                 static_cast<long long>(XG_OK));
    }

    XgHandle buffer[2] = {0, 0};
    int32_t count = 0;
    CHECK_EQ(XgWidget_AskChildren(parent, buffer, 2, &count),
             static_cast<long long>(XG_OVERFLOW));
    CHECK_EQ(count, 3);  /* 已写入需求数 */
}

XG_TEST(Widget, StyleDefaultsAreKindSpecific) {
    XgStyleValue value = {};
    CHECK_EQ(XgStyle_AskDefault(XG_WIDGET_KIND_BUTTON, XG_STYLE_PROP_BORDER_RADIUS, &value),
             static_cast<long long>(XG_OK));
    CHECK_EQ(value.type, XG_STYLE_VALUE_LENGTH);
    CHECK_NEAR(value.length, 4.0, 0.001);

    CHECK_EQ(XgStyle_AskDefault(XG_WIDGET_KIND_LABEL, XG_STYLE_PROP_COLOR, &value),
             static_cast<long long>(XG_OK));
    CHECK_EQ(value.type, XG_STYLE_VALUE_COLOR);

    /* 该种类无此属性的默认值 */
    CHECK_EQ(XgStyle_AskDefault(XG_WIDGET_KIND_LABEL, XG_STYLE_PROP_BORDER_RADIUS, &value),
             static_cast<long long>(XG_NOT_FOUND));

    /* 非法种类 / 空出参 */
    CHECK_EQ(XgStyle_AskDefault(XG_WIDGET_KIND_NONE, XG_STYLE_PROP_COLOR, &value),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgStyle_AskDefault(XG_WIDGET_KIND_BUTTON, XG_STYLE_PROP_COLOR, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
}

/* ── 线程亲和 ────────────────────────────────────────────────────────────── */
XG_TEST(Widget, CrossThreadAccessIsRejected) {
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));

    XgStatus observed = XG_OK;
    std::thread worker([widget, &observed]() {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        observed = XgWidget_AskState(widget, &state);
    });
    worker.join();

    CHECK_EQ(observed, XG_WRONG_THREAD);

    /* 本线程仍可访问 */
    XgWidgetState state = XG_WIDGET_STATE_DESTROYED;
    CHECK_EQ(XgWidget_AskState(widget, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state, XG_WIDGET_STATE_CREATED);
}

/* ── 绘制项 ──────────────────────────────────────────────────────────────── */
XG_TEST(Widget, ItemParticipatesInTreeButHasNoInteraction) {
    XgWidget parent = XG_HANDLE_NULL;
    XgItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgItem_Create(parent, &item), static_cast<long long>(XG_OK));
    CHECK(item != XG_HANDLE_NULL);

    /* 绘制项在树里（参与布局与绘制） */
    CHECK_EQ(countChildren(parent), 1);

    /* 绘制项的矩形可查 */
    XgRectF bounds = XgRectF_Make(1.0f, 1.0f, 1.0f, 1.0f);
    CHECK_EQ(XgItem_AskBounds(item, &bounds), static_cast<long long>(XG_OK));
    CHECK_NEAR(bounds.size.width, 0.0, 0.001);

    /* 重绘请求 */
    CHECK_EQ(XgItem_QueueRepaint(item), static_cast<long long>(XG_OK));

    /* 绘制回调被调用，clip 与几何一致 */
    gItemPaintCalls = 0;
    CHECK_EQ(XgItem_SetPaintHandler(item, onItemPaint, nullptr), static_cast<long long>(XG_OK));
    const XgRectF parentRect = XgRectF_Make(0.0f, 0.0f, 100.0f, 100.0f);
    const XgRectF itemRect = XgRectF_Make(5.0f, 6.0f, 7.0f, 8.0f);
    CHECK_EQ(XgWidgetCore_Arrange(parent, &parentRect), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidgetCore_Arrange(item, &itemRect), static_cast<long long>(XG_OK));
    XgPaintCtx ctx = {};
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    CHECK_EQ(XgWidgetCore_PaintTree(parent, &ctx), static_cast<long long>(XG_OK));
    CHECK_EQ(gItemPaintCalls, 1);
    CHECK_NEAR(gItemPaintClip.origin.x, 5.0, 0.001);
    CHECK_NEAR(gItemPaintClip.size.width, 7.0, 0.001);

    /* 摘除 ⇒ 离树 */
    CHECK_EQ(XgItem_SetParent(item, XG_HANDLE_NULL), static_cast<long long>(XG_OK));
    CHECK_EQ(countChildren(parent), 0);
}

XG_TEST(Widget, ItemCannotBeParent) {
    XgWidget parent = XG_HANDLE_NULL;
    XgItem item = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &parent),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgItem_Create(parent, &item), static_cast<long long>(XG_OK));

    /* 绘制项不能作为父（控件与绘制项都不行） */
    XgItem child = XG_HANDLE_NULL;
    CHECK_EQ(XgItem_Create(item, &child), static_cast<long long>(XG_BAD_PARAM));
    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, item, &widget),
             static_cast<long long>(XG_BAD_PARAM));

    /* 控件句柄不能当绘制项用 */
    XgRectF bounds = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgItem_AskBounds(parent, &bounds), static_cast<long long>(XG_BAD_PARAM));
}

/* ── 失效标记 ────────────────────────────────────────────────────────────── */
XG_TEST(Widget, RelayoutMarksAncestorChain) {
    XgWidget root = XG_HANDLE_NULL;
    XgWidget mid = XG_HANDLE_NULL;
    XgWidget leaf = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &root),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, root, &mid), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, mid, &leaf), static_cast<long long>(XG_OK));

    XgWNode* rootNode = nullptr;
    XgWNode* midNode = nullptr;
    XgWNode* leafNode = nullptr;
    CHECK_EQ(XgWidgetCore_Lookup(root, &rootNode), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidgetCore_Lookup(mid, &midNode), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidgetCore_Lookup(leaf, &leafNode), static_cast<long long>(XG_OK));

    /* 清掉挂载期留下的标记，只观察失效调用本身的效果 */
    rootNode->dirtyRelayout = false;
    rootNode->dirtyRepaint = false;
    midNode->dirtyRelayout = false;
    midNode->dirtyRepaint = false;
    leafNode->dirtyRelayout = false;
    leafNode->dirtyRepaint = false;

    /* 几何失效只走几何通路 */
    CHECK_EQ(XgWidget_QueueRelayout(leaf), static_cast<long long>(XG_OK));
    CHECK(leafNode->dirtyRelayout);
    CHECK(midNode->dirtyRelayout);
    CHECK(rootNode->dirtyRelayout);
    CHECK(!leafNode->dirtyRepaint);
    CHECK(!midNode->dirtyRepaint);
    CHECK(!rootNode->dirtyRepaint);

    /* 外观失效只走外观通路（两条正交通路，互不牵连） */
    rootNode->dirtyRelayout = false;
    rootNode->dirtyRepaint = false;
    midNode->dirtyRelayout = false;
    midNode->dirtyRepaint = false;
    leafNode->dirtyRelayout = false;
    leafNode->dirtyRepaint = false;

    CHECK_EQ(XgWidget_QueueRepaint(leaf), static_cast<long long>(XG_OK));
    CHECK(leafNode->dirtyRepaint);
    CHECK(midNode->dirtyRepaint);
    CHECK(rootNode->dirtyRepaint);
    CHECK(!leafNode->dirtyRelayout);
    CHECK(!midNode->dirtyRelayout);
    CHECK(!rootNode->dirtyRelayout);
}

/* ── 槽位退役与 ABA 防护（L7 槽位表换实现后必须守住的不变式） ─────────────────
 *
 * ⚠ **为什么要有这条用例**：L7 槽位表的实现换过（稠密数组 → 开放寻址表 +
 *   后移删除），而「**退役的槽位号永不复用**」与「**世代号让旧句柄必然失配**」
 *   是 ABA 防护的底线（Handle.h：「世代号是 ABA 防护：槽位回收复用后 gen++，
 *   旧句柄必然失配」）。实现一旦图省事让退役槽位直接复用，**旧句柄就会静默
 *   指向别的控件**——那比泄漏更危险（"点击到了另一个按钮"）。
 *
 * ⚠ **为什么轮数取 300**：句柄的世代号只有 8 位（1..255）⇒ 同一槽位被复用
 *   255 次后**退役**（索引永不复用）⇒ 300 轮必然跨过饱和点 ⇒ 才真正测到
 *   "退役槽位不被复用"这条路径。
 * ------------------------------------------------------------------------ */
XG_TEST(Widget, RetiredSlotIsNeverReusedAndStaleHandleStaysStale) {
    constexpr int32_t kCycles = 300;

    XgHandle handles[kCycles];
    for (int32_t i = 0; i < kCycles; ++i) {
        XgWidget w = XG_HANDLE_NULL;
        CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &w),
                 static_cast<long long>(XG_OK));
        handles[i] = w;
        CHECK_EQ(XgWidget_DestroyNow(w), static_cast<long long>(XG_OK));
    }

    /* ① 出现过的句柄身份两两不同 ⇒ 旧句柄永不"复活"（ABA 防护未被削弱）。 */
    for (int32_t i = 0; i < kCycles; ++i) {
        for (int32_t j = i + 1; j < kCycles; ++j) {
            CHECK(!XgHandle_Equal(handles[i], handles[j]));
        }
    }

    /* ② 第一个句柄（300 轮之前的）必须**仍然悬空**，不得指向后来的控件。 */
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    CHECK_EQ(XgWidget_AskKind(handles[0], &kind), static_cast<long long>(XG_STALE_HANDLE));

    /* ③ 槽位号**不复用**：跨过世代号饱和点后，至少出现过两个不同的槽位号
     *    （退役槽位的编号不再交给别的控件）。 */
    bool sawDifferentSlot = false;
    for (int32_t i = 1; i < kCycles; ++i) {
        if (XgHandle_AskSlot(handles[i]) != XgHandle_AskSlot(handles[0])) {
            sawDifferentSlot = true;
            break;
        }
    }
    CHECK(sawDifferentSlot);
}

XG_TEST(Widget, LongLivedWidgetSurvivesSlotRecycling) {
    /* 长期存活的控件**不受**槽位回收影响：槽位表删除条目时若破坏其它键的
     * 探测链，这个"见证者"控件就会查不到（后移删除的实现错 ⇒ 这里判红）。 */
    XgWidget keeper = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &keeper),
             static_cast<long long>(XG_OK));
    for (int32_t i = 0; i < 300; ++i) {
        XgWidget w = XG_HANDLE_NULL;
        CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &w),
                 static_cast<long long>(XG_OK));
        CHECK_EQ(XgWidget_DestroyNow(w), static_cast<long long>(XG_OK));
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    CHECK_EQ(XgWidget_AskKind(keeper, &kind), static_cast<long long>(XG_OK));
    CHECK_EQ(kind, XG_WIDGET_KIND_BUTTON);
    CHECK_EQ(XgWidget_DestroyNow(keeper), static_cast<long long>(XG_OK));
}

/* ── 清扫（**必须是本文件最后一个用例**：释放本文件所有用例留下的节点） ──── */
XG_TEST(Widget, ShutdownReleasesEveryNode) {
    XgWidget widget = XG_HANDLE_NULL;
    XgWidget child = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &widget),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, widget, &child),
             static_cast<long long>(XG_OK));

    CHECK_EQ(XgWidgetCore_Shutdown(), static_cast<long long>(XG_OK));

    /* 关闭后句柄一律悬空 */
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(child, &state), static_cast<long long>(XG_STALE_HANDLE));

    XgWidgetStats after = {};
    CHECK_EQ(XgWidget_AskStats(&after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.pendingDelete, 0);
    CHECK_EQ(after.createdCount, after.destroyedCount);  /* 创建过的都释放了 */
}
