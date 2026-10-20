/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestView.cpp
 *  模块:   tests（单元测试） / widget/view（虚拟化视图）
 *  职责:   虚拟化视图的窗口计算、滚动一致性、物化/回收/复用与统计断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/ViewImpl.h`（内部
 *      私有头），因而能**注入视口几何**（行高/视口高/滚动偏移）。这不是偷懒
 *      ——L6 的滚动容器与 L7 的控件矩形尚未落地，"可见区间跟随滚动位置"这条
 *      契约若只能靠它们来驱动，就**无法被断言**（未测过的契约等于不存在）。
 *      注入接口只写**回退值**，真实几何一旦可得即以真实几何为准。
 *
 *      **断言的是语义不变式，不是逐个值抄一遍**：ABI 快照负责"值有没有变"，
 *      本文件负责"值对不对"——窗口是否随滚动位置平移、物化节点数是否被
 *      `可见行数 + 2*overscan` 卡住、回收与复用的计数是否自洽。
 *
 *      **工厂侧模拟"应用复用节点"**：委托工厂的冻结签名只接受行号，因此
 *      节点复用必须由工厂侧完成。本文件的工厂用一个小缓存反复返回同样的
 *      节点句柄——这正是虚拟化视图的收益来源：**物化节点数不随概念行数
 *      线性增长**。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/view、widget/internal/viewimpl
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 虚拟化视图实现）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include <thread>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/View.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/ViewImpl.h"

namespace {

/// 工厂侧的节点缓存（模拟应用复用节点：反复返回同样的句柄）。
struct FactoryCache {
    XgWidget nodes[4];  ///< 四个"节点"句柄（测试用假句柄，不进入 L0 对象表）
    int32_t next;      ///< 轮转下标
    int64_t calls;     ///< 累计调用次数
    int64_t produced;  ///< 累计产出的不同句柄数
};

/// 测试用委托工厂：按行号产出一个来自缓存的节点句柄。
XgStatus testFactory(XgView view, int64_t index, XgWidget* outNode, void* user) {
    (void)view;
    (void)index;
    FactoryCache* cache = static_cast<FactoryCache*>(user);
    if (cache == nullptr || outNode == nullptr) {
        return XG_BAD_PARAM;
    }
    cache->calls += 1;
    const int32_t slot = cache->next;
    cache->next = (cache->next + 1) % 4;
    if (cache->nodes[slot] == XG_HANDLE_NULL) {
        /* 假句柄：高位区分来源，低位区分下标（不与真实句柄空间冲突） */
        cache->nodes[slot] = XG_HANDLE_NULL + 0x1000u + static_cast<XgWidget>(slot) + 1u;
        cache->produced += 1;
    }
    *outNode = cache->nodes[slot];
    return XG_OK;
}

/// 构造一份几何（行高 24 / 视口 480 / 偏移 0）。
XgIViewGeometry makeGeometry(float scrollOffset) {
    XgIViewGeometry geometry;
    geometry.structSize = static_cast<int32_t>(sizeof(XgIViewGeometry));
    geometry.rowHeight = 24.0f;
    geometry.viewportHeight = 480.0f;
    geometry.scrollOffset = scrollOffset;
    return geometry;
}

/// 视口高 480 / 行高 24 ⇒ 可见 21 行（480/24 + 1）。
constexpr int64_t kVisibleRows = 21;

}  // namespace

/* ── 生命周期与参数契约 ─────────────────────────────────────────────────── */

XG_TEST(View, CreateRejectsBadArguments) {
    XgView view = XG_HANDLE_NULL;
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_NONE, XG_HANDLE_NULL, &view), XG_BAD_PARAM);
    /* 悬空的父句柄 ⇒ XG_STALE_HANDLE（世代号不匹配） */
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_VIEW, static_cast<XgHandle>(0xFFFFFFFFull), &view),
             XG_STALE_HANDLE);
    CHECK_EQ(view, static_cast<XgHandle>(XG_HANDLE_NULL));
}

XG_TEST(View, ItemCountRoundTrips) {
    XgView view = XG_HANDLE_NULL;
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &view), XG_OK);
    CHECK(view != XG_HANDLE_NULL);

    int64_t count = -1;
    CHECK_EQ(XgView_AskItemCount(view, &count), XG_OK);
    CHECK_EQ(count, 0);

    CHECK_EQ(XgView_SetItemCount(view, 1024), XG_OK);
    CHECK_EQ(XgView_AskItemCount(view, &count), XG_OK);
    CHECK_EQ(count, 1024);

    /* 负数行数 ⇒ XG_BAD_PARAM；旧值保持不变 */
    CHECK_EQ(XgView_SetItemCount(view, -1), XG_BAD_PARAM);
    CHECK_EQ(XgView_AskItemCount(view, &count), XG_OK);
    CHECK_EQ(count, 1024);

    CHECK_EQ(XgView_AskItemCount(view, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgIView_Destroy(view), XG_OK);
}

XG_TEST(View, EmptyViewHasNoVisibleRange) {
    XgView view = XG_HANDLE_NULL;
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &view), XG_OK);
    int64_t first = 0;
    int64_t last = 0;
    /* 零行 ⇒ 无可见行 ⇒ 区间非法（first > last） */
    CHECK_EQ(XgView_AskVisibleRange(view, &first, &last), XG_WIDGET_VIEW_RANGE_INVALID);
    CHECK_EQ(XgIView_Destroy(view), XG_OK);
}

XG_TEST(View, StaleHandleIsRejected) {
    XgView view = XG_HANDLE_NULL;
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &view), XG_OK);
    CHECK_EQ(XgIView_Destroy(view), XG_OK);
    int64_t count = 0;
    CHECK_EQ(XgView_AskItemCount(view, &count), XG_STALE_HANDLE);
}

XG_TEST(View, CrossThreadAccessIsRejected) {
    XgView view = XG_HANDLE_NULL;
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &view), XG_OK);
    XgStatus observed = XG_OK;
    std::thread worker([view, &observed]() {
        int64_t count = 0;
        observed = XgView_AskItemCount(view, &count);
    });
    worker.join();
    /* 亲和违例是可判定的错误码，不是 UB */
    CHECK_EQ(observed, XG_WRONG_THREAD);
    CHECK_EQ(XgIView_Destroy(view), XG_OK);
}

/* ── 窗口计算与滚动一致性 ─────────────────────────────────────────────── */

XG_TEST(View, VisibleRangeCoversOneViewport) {
    XgView view = XG_HANDLE_NULL;
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &view), XG_OK);
    CHECK_EQ(XgView_SetItemCount(view, 1000000), XG_OK);
    XgIViewGeometry geometry = makeGeometry(0.0f);
    CHECK_EQ(XgIView_SetGeometry(view, &geometry), XG_OK);

    int64_t first = -1;
    int64_t last = -1;
    CHECK_EQ(XgView_AskVisibleRange(view, &first, &last), XG_OK);
    CHECK_EQ(first, 0);
    CHECK_EQ(last, kVisibleRows - 1);
    CHECK_EQ(XgIView_Destroy(view), XG_OK);
}

XG_TEST(View, VisibleRangeFollowsScrollOffset) {
    XgView view = XG_HANDLE_NULL;
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &view), XG_OK);
    CHECK_EQ(XgView_SetItemCount(view, 1000000), XG_OK);
    XgIViewGeometry geometry = makeGeometry(0.0f);
    CHECK_EQ(XgIView_SetGeometry(view, &geometry), XG_OK);

    int64_t first = -1;
    int64_t last = -1;
    CHECK_EQ(XgView_AskVisibleRange(view, &first, &last), XG_OK);

    /* 滚动 100 行（100 * 24 逻辑像素）⇒ 可见窗口整体平移 100 行 */
    geometry.scrollOffset = 2400.0f;
    CHECK_EQ(XgIView_SetGeometry(view, &geometry), XG_OK);
    CHECK_EQ(XgView_AskVisibleRange(view, &first, &last), XG_OK);
    CHECK_EQ(first, 100);
    CHECK_EQ(last, 100 + kVisibleRows - 1);

    /* 滚到末尾 ⇒ 末行钳在行数-1 */
    geometry.scrollOffset = 2400.0f * 100000.0f;
    CHECK_EQ(XgIView_SetGeometry(view, &geometry), XG_OK);
    CHECK_EQ(XgView_AskVisibleRange(view, &first, &last), XG_OK);
    CHECK_EQ(last, 999999);
    CHECK_EQ(XgIView_Destroy(view), XG_OK);
}

/* ── 物化 / 回收 / 复用与统计 ──────────────────────────────────────────── */

XG_TEST(View, MaterializationIsBoundedByOverscan) {
    XgView view = XG_HANDLE_NULL;
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &view), XG_OK);
    CHECK_EQ(XgView_SetItemCount(view, 1000000), XG_OK);
    CHECK_EQ(XgView_SetOverscan(view, 2), XG_OK);

    FactoryCache cache;
    memset(&cache, 0, sizeof(cache));
    CHECK_EQ(XgView_SetItemFactory(view, testFactory, &cache), XG_OK);

    XgIViewGeometry geometry = makeGeometry(0.0f);
    CHECK_EQ(XgIView_SetGeometry(view, &geometry), XG_OK);

    int64_t first = -1;
    int64_t last = -1;
    CHECK_EQ(XgView_AskVisibleRange(view, &first, &last), XG_OK);

    XgViewStats stats;
    CHECK_EQ(XgView_AskStats(view, &stats), XG_OK);
    CHECK_EQ(stats.itemCount, 1000000);
    CHECK_EQ(stats.visibleFirst, first);
    CHECK_EQ(stats.visibleLast, last);
    /* 物化节点数被"可见行数 + 2*overscan"卡住 —— 概念行数再大也不变 */
    CHECK(stats.materializedCount <= kVisibleRows + 2 * 2);
    CHECK(stats.materializedCount > 0);
    CHECK_EQ(stats.pooledCount, 0);
    CHECK_EQ(stats.recycleCount, 0);
    /* 工厂侧复用节点 ⇒ 复用计数 > 0，且产出过的不同节点数远小于行数 */
    CHECK(stats.rebindCount > 0);
    CHECK(cache.produced <= 4);

    XgIViewInternalStats internal;
    CHECK_EQ(XgIView_AskInternalStats(view, &internal), XG_OK);
    CHECK_EQ(internal.factoryCallCount, cache.calls);
    CHECK(internal.factoryCallCount < 100);

    CHECK_EQ(XgIView_Destroy(view), XG_OK);
}

XG_TEST(View, ScrolledOutRowsAreRecycledNotDestroyed) {
    XgView view = XG_HANDLE_NULL;
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &view), XG_OK);
    CHECK_EQ(XgView_SetItemCount(view, 1000000), XG_OK);
    CHECK_EQ(XgView_SetOverscan(view, 2), XG_OK);

    FactoryCache cache;
    memset(&cache, 0, sizeof(cache));
    CHECK_EQ(XgView_SetItemFactory(view, testFactory, &cache), XG_OK);

    XgIViewGeometry geometry = makeGeometry(0.0f);
    CHECK_EQ(XgIView_SetGeometry(view, &geometry), XG_OK);

    int64_t first = -1;
    int64_t last = -1;
    CHECK_EQ(XgView_AskVisibleRange(view, &first, &last), XG_OK);

    XgViewStats before;
    CHECK_EQ(XgView_AskStats(view, &before), XG_OK);

    /* 滚动到第 100 行 ⇒ 原窗口整体离开 ⇒ 全部回收进池（**不销毁**） */
    geometry.scrollOffset = 2400.0f;
    CHECK_EQ(XgIView_SetGeometry(view, &geometry), XG_OK);
    CHECK_EQ(XgView_AskVisibleRange(view, &first, &last), XG_OK);

    XgViewStats after;
    CHECK_EQ(XgView_AskStats(view, &after), XG_OK);
    CHECK_EQ(after.recycleCount, before.materializedCount);
    CHECK_EQ(after.pooledCount, before.materializedCount);
    CHECK(after.materializedCount <= kVisibleRows + 2 * 2);
    /* 节点被复用而非重建：工厂侧只产出过 4 个不同节点，与概念行数无关 */
    CHECK(cache.produced <= 4);
    CHECK(after.rebindCount > before.rebindCount);
    CHECK_EQ(XgIView_Destroy(view), XG_OK);
}

XG_TEST(View, OverscanMustNotBeNegative) {
    XgView view = XG_HANDLE_NULL;
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &view), XG_OK);
    CHECK_EQ(XgView_SetOverscan(view, -1), XG_BAD_PARAM);
    CHECK_EQ(XgView_SetOverscan(view, 4), XG_OK);
    CHECK_EQ(XgIView_Destroy(view), XG_OK);
}
