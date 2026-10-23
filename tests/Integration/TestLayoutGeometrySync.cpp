/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestLayoutGeometrySync.cpp
 *  模块:   tests（集成测试） / integration（L4 链路③ 求解→回写→绘制→命令流）
 *  职责:   「布局求解 → 几何回写 → 绘制」的端到端断言（含非零父子偏移）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件钉的是那条链上唯一缺过的一段**（缺口 D-13 / D-16）：布局层算出的
 *      几何必须**进得去**控件 bounds（`XgWidget_SyncLayoutGeometry`），否则控件
 *      bounds 恒 0×0 ⇒ 默认绘制器在"bounds 为零"处直接返回 ⇒ 一条命令都不产出。
 *
 *      **为什么必须带非零父子偏移**：既有 `tests/Unit/Widget/TestPanelClip.cpp`
 *      的正负例**全部在原点**（父偏移为 0）⇒ 父子偏移被**双重计入**或**漏计**
 *      这类位置错误在原点上**看不出来**（数量对、位置也对 ⇒ 假绿）。本文件的
 *      期望值全部是**手算值**：
 *        · 根容器 400×300，Flex 居中，子项 basis=100 ⇒ 自由空间 300 ⇒ 偏移 150
 *          ⇒ **容器落在 x=150**（父偏移非零）；
 *        · 容器 100×300，两个子项 basis=40、间隙 10 ⇒ A 在 x=0、B 在 x=50
 *          （容器局部）；换算到绝对位置 ⇒ **A 在 x=150、B 在 x=200**；
 *        · 另有一条用**父的布局**回写子控件 ⇒ 布局空间与父坐标空间**差一层**
 *          （不减父原点 ⇒ A 从 150 漂到 300）。
 *
 *      **断言的是命令流的绝对坐标**（不是"引擎给的数"）：每个子项在自己的
 *      局部原点发一条 8×8 的填充矩形 ⇒ 录制期平移后，它的绝对坐标必须等于
 *      该子项的**树空间原点** ⇒ 父子偏移真的生效了。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、tests/integration/integrationharness
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 4：布局几何 → 控件 bounds 的桥的端到端断言）
 *      2026-10-23  rev2  补"用父的布局回写子控件"的端到端用例（坐标换算差一层）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cstring>

#include "IntegrationHarness.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 根容器尺寸（手算基准）。
constexpr float kRootWidth = 400.0f;
constexpr float kRootHeight = 300.0f;
/// 容器子项的 basis（手算基准）。
constexpr float kContainerBasis = 100.0f;
/// 子控件的 basis（手算基准）。
constexpr float kChildBasis = 40.0f;
/// 子控件之间的间隙（手算基准）。
constexpr float kChildGap = 10.0f;

/// 期望的**绝对**位置（手算值；不是"引擎给的数"）。
/// 根容器 400 宽、容器 basis=100 ⇒ 自由空间 300 ⇒ 居中偏移 150。
constexpr float kExpectedContainerX = (kRootWidth - kContainerBasis) * 0.5f;
/// 容器 100 宽、两个 40 宽子项、间隙 10 ⇒ A 在容器局部 0、B 在容器局部 50。
constexpr float kExpectedChildAOffsetX = 0.0f;
constexpr float kExpectedChildBOffsetX = kChildBasis + kChildGap;

/// 记录绘制顺序的探针：每个节点在**自己的局部原点**发一条固定大小的矩形。
struct SyncProbe {
    XgHandle order[8] = {0};  ///< 绘制顺序（句柄）
    int32_t  orderCount = 0;  ///< 已记录的节点数
    bool     stylePresent = false;  ///< 绘制上下文是否带样式表
    int32_t  styleCount = -1;       ///< 样式表的条目数（-1 = 没拿到表）
    bool     styleHasBackground = false;  ///< 表里能否查到背景色
    XgStyleColor background = {0.0f, 0.0f, 0.0f, 0.0f};  ///< 查到的背景色（逐分量）
};

/// 绘制回调：在本地原点发一条 8×8 的填充矩形（坐标由引擎的录制期平移决定）。
XgStatus onSyncPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    SyncProbe* probe = static_cast<SyncProbe*>(user);
    if (probe != nullptr) {
        if (probe->orderCount < 8) {
            probe->order[probe->orderCount] = w;
        }
        probe->orderCount += 1;
        if (ctx != nullptr) {
            probe->stylePresent = (ctx->style != nullptr);
            probe->styleCount = (ctx->style != nullptr) ? ctx->style->count : -1;
            if (ctx->style != nullptr) {
                XgStyleValue value;
                std::memset(&value, 0, sizeof(value));
                if (XgStyleTable_Get(ctx->style, XG_STYLE_PROP_BACKGROUND_COLOR, &value) == XG_OK) {
                    probe->styleHasBackground = true;
                    probe->background = value.color;
                }
            }
        }
    }
    if (ctx == nullptr || ctx->cmdSink == nullptr) {
        return XG_BAD_PARAM;
    }
    XgPaintCmd cmd;
    std::memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = XgRectI_Make(0, 0, 8, 8);
    return XgPaintSink_Emit(static_cast<XgPaintSink*>(ctx->cmdSink), &cmd);
}

/// 登记一个 Flex 子项（basis 固定、grow=0、shrink=1）。
XgStatus addItem(XgLayout layout, XgWidget child, int32_t order, float basis) {
    XgFlexItem item;
    std::memset(&item, 0, sizeof(item));
    item.grow = 0.0f;
    item.shrink = 1.0f;
    item.basis = basis;
    item.order = order;
    item.alignSelf = XG_FLEX_ALIGN_AUTO;
    return XgFlex_SetItem(layout, child, &item);
}

/// 场景：根容器 → 容器 → 两个子控件。
struct Chain {
    XgWidget root = XG_HANDLE_NULL;      ///< 根容器（布局 rootLayout 的宿主）
    XgWidget container = XG_HANDLE_NULL; ///< 中间容器（**父偏移非零**的那一层）
    XgWidget childA = XG_HANDLE_NULL;   ///< 容器的第一个子项
    XgWidget childB = XG_HANDLE_NULL;   ///< 容器的第二个子项
    XgLayout rootLayout = XG_HANDLE_NULL;      ///< 绑定在根容器上的布局
    XgLayout containerLayout = XG_HANDLE_NULL;///< 绑定在容器上的布局
};

/// 搭场景：控件树 + 两级布局 + 一次求解 + 两次几何回写。
///
/// @param[in,out] chain 场景。
/// @param[in] registerChildB 是否把 childB 登记进容器布局（false ⇒ 它**不受管辖**）。
/// @return XG_OK 成功。
XgStatus buildChain(Chain* chain, bool registerChildB = true) {
    if (chain == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &chain->root);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, chain->root, &chain->container);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_LABEL, chain->container, &chain->childA);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_LABEL, chain->container, &chain->childB);
    if (st != XG_OK) {
        return st;
    }

    /* 根容器上的布局：容器居中 ⇒ **父偏移非零**。 */
    st = XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &chain->rootLayout);
    if (st != XG_OK) {
        return st;
    }
    st = XgLayoutMgr_SetLayout(chain->root, chain->rootLayout);
    if (st != XG_OK) {
        return st;
    }
    st = XgFlex_SetDirection(chain->rootLayout, XG_FLEX_ROW);
    if (st != XG_OK) {
        return st;
    }
    st = XgFlex_SetJustify(chain->rootLayout, XG_FLEX_JUSTIFY_CENTER);
    if (st != XG_OK) {
        return st;
    }
    st = addItem(chain->rootLayout, chain->container, 0, kContainerBasis);
    if (st != XG_OK) {
        return st;
    }

    /* 容器上的布局：两个子项并排。 */
    st = XgLayoutMgr_Create(XG_LAYOUT_KIND_FLEX, &chain->containerLayout);
    if (st != XG_OK) {
        return st;
    }
    st = XgLayoutMgr_SetLayout(chain->container, chain->containerLayout);
    if (st != XG_OK) {
        return st;
    }
    st = XgFlex_SetDirection(chain->containerLayout, XG_FLEX_ROW);
    if (st != XG_OK) {
        return st;
    }
    st = XgFlex_SetGap(chain->containerLayout, kChildGap);
    if (st != XG_OK) {
        return st;
    }
    st = addItem(chain->containerLayout, chain->childA, 0, kChildBasis);
    if (st != XG_OK) {
        return st;
    }
    if (!registerChildB) {
        return XG_OK;  /* childB **不登记** ⇒ 该布局不管辖它 */
    }
    return addItem(chain->containerLayout, chain->childB, 1, kChildBasis);
}

/// 跑完"求解 → 回写 → 再求解 → 再回写"两轮（帧循环的两步）。
///
/// @param[in,out] chain 场景。
/// @return XG_OK 成功。
XgStatus solveAndSync(Chain* chain) {
    const XgRectF rootRect = XgRectF_Make(0.0f, 0.0f, kRootWidth, kRootHeight);
    XgStatus st = XgLayout_Arrange(chain->rootLayout, chain->root, &rootRect);
    if (st != XG_OK) {
        return st;
    }
    int32_t unsatisfied = 0;
    st = XgLayout_Solve(chain->rootLayout, chain->root, &unsatisfied);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_SyncLayoutGeometry(chain->root, chain->rootLayout);
    if (st != XG_OK) {
        return st;
    }
    /* 容器自身的矩形（回写到控件层的那份）喂给容器上的布局。 */
    XgRectF containerRect;
    std::memset(&containerRect, 0, sizeof(containerRect));
    st = XgWidget_AskBounds(chain->container, &containerRect);
    if (st != XG_OK) {
        return st;
    }
    st = XgLayout_Arrange(chain->containerLayout, chain->container, &containerRect);
    if (st != XG_OK) {
        return st;
    }
    st = XgLayout_Solve(chain->containerLayout, chain->container, &unsatisfied);
    if (st != XG_OK) {
        return st;
    }
    return XgWidget_SyncLayoutGeometry(chain->container, chain->containerLayout);
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、端到端：求解 → 回写 → 绘制 → 命令流的绝对位置
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationSync, SolveSyncPaintPutsChildCommandsAtAbsolutePosition) {
    Chain chain;
    CHECK_EQ(buildChain(&chain), static_cast<long long>(XG_OK));
    CHECK_EQ(solveAndSync(&chain), static_cast<long long>(XG_OK));

    /* 容器确实拿到了**非零**的父偏移（这一步失败 ⇒ 后面全是原点上的假绿）。 */
    XgRectF containerBounds;
    std::memset(&containerBounds, 0, sizeof(containerBounds));
    CHECK_EQ(XgWidget_AskBounds(chain.container, &containerBounds), static_cast<long long>(XG_OK));
    CHECK_NEAR(containerBounds.origin.x, kExpectedContainerX, 1e-3);
    CHECK_NEAR(containerBounds.size.width, kContainerBasis, 1e-3);

    /* 子控件的分配矩形是**容器局部**的（父坐标系）⇒ A 在 0、B 在 50。 */
    XgRectF boundsA;
    std::memset(&boundsA, 0, sizeof(boundsA));
    CHECK_EQ(XgWidget_AskBounds(chain.childA, &boundsA), static_cast<long long>(XG_OK));
    CHECK_NEAR(boundsA.origin.x, kExpectedChildAOffsetX, 1e-3);
    XgRectF boundsB;
    std::memset(&boundsB, 0, sizeof(boundsB));
    CHECK_EQ(XgWidget_AskBounds(chain.childB, &boundsB), static_cast<long long>(XG_OK));
    CHECK_NEAR(boundsB.origin.x, kExpectedChildBOffsetX, 1e-3);

    /* 绘制：把**容器**当绘制树的根（它的 bounds 已非零 ⇒ 裁剪链非空）。 */
    SyncProbe probe;
    CHECK_EQ(XgWidget_SetPaintHandler(chain.childA, onSyncPaint, &probe),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetPaintHandler(chain.childB, onSyncPaint, &probe),
             static_cast<long long>(XG_OK));

    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, static_cast<int32_t>(kRootWidth),
                                          static_cast<int32_t>(kRootHeight));
    CHECK_EQ(XgWidget_PaintTree(chain.container, sink, &viewport), static_cast<long long>(XG_OK));

    /* 两个子项各发一条命令（容器自身没有样式 ⇒ 默认绘制器不产命令）。
     * ⚠ **只数"探针发的"那些**（8×8）：样式引擎是**进程级单例**，别的用例装载过
     *   应用层样式表 ⇒ 默认绘制器可能额外产出命令 ⇒ 用尺寸把探针命令挑出来，
     *   避免"别的用例的全局状态"把本用例的判据变成假红。 */
    XgPaintCmdStream stream;
    std::memset(&stream, 0, sizeof(stream));
    CHECK_EQ(XgPaintSink_Freeze(sink, &stream), static_cast<long long>(XG_OK));
    XgRectI probeRects[4];
    uint32_t probeCount = 0u;
    for (uint32_t i = 0; i < stream.count && probeCount < 4u; ++i) {
        XgPaintCmd cmd;
        std::memset(&cmd, 0, sizeof(cmd));
        CHECK_EQ(XgPaintCmdStream_Ask(&stream, i, &cmd), static_cast<long long>(XG_OK));
        if (cmd.type != XG_PAINT_CMD_FILL_RECT) {
            continue;
        }
        const XgRectI& rect = cmd.payload.fillRect.rect;
        if (rect.size.width != 8 || rect.size.height != 8) {
            continue;  /* 不是探针发的那条 */
        }
        probeRects[probeCount++] = rect;
    }
    CHECK_EQ(probeCount, 2u);

    /* **绝对坐标**：A 在 150（= 容器偏移 150 + 容器局部 0）、B 在 200（150 + 50）。 */
    CHECK_EQ(probeRects[0].origin.x,
             static_cast<int32_t>(kExpectedContainerX + kExpectedChildAOffsetX));
    CHECK_EQ(probeRects[0].origin.y, 0);
    CHECK_EQ(probeRects[0].size.width, 8);
    CHECK_EQ(probeRects[0].size.height, 8);
    CHECK_EQ(probeRects[1].origin.x,
             static_cast<int32_t>(kExpectedContainerX + kExpectedChildBOffsetX));
    CHECK_EQ(probeRects[1].origin.y, 0);
    CHECK_EQ(probeRects[1].size.width, 8);
    CHECK_EQ(probeRects[1].size.height, 8);

    /* 绘制顺序 = 文档序（先 A 后 B）。 */
    CHECK_EQ(probe.orderCount, 2);
    CHECK_EQ(probe.order[0], chain.childA);
    CHECK_EQ(probe.order[1], chain.childB);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 一之二、**用父的布局回写子控件**：坐标换算差**一层**时的绝对位置
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationSync, ManagedChildStaysPutWhenSyncedByItsParentsLayout) {
    Chain chain;
    CHECK_EQ(buildChain(&chain), static_cast<long long>(XG_OK));
    CHECK_EQ(solveAndSync(&chain), static_cast<long long>(XG_OK));

    /* 第一次回写（"容器自己的布局"回写容器）⇒ childA 的局部偏移是 0。 */
    XgRectF boundsA;
    std::memset(&boundsA, 0, sizeof(boundsA));
    CHECK_EQ(XgWidget_AskBounds(chain.childA, &boundsA), static_cast<long long>(XG_OK));
    CHECK_NEAR(boundsA.origin.x, kExpectedChildAOffsetX, 1e-3);

    /* ⚠ **决定性的一步**：改用**父的布局**（容器上的布局）回写 childA 本身。
     *   这条路径里，布局给出的矩形在**容器的父空间**里，而 childA 的 bounds 要在
     *   **容器的局部空间**里 ⇒ 必须减去容器在布局空间里的原点（150）。
     *   ⚠ 不减 ⇒ childA 的局部偏移变成 150 ⇒ 绝对位置从 150 漂到 300。 */
    CHECK_EQ(XgWidget_SyncLayoutGeometry(chain.childA, chain.containerLayout),
             static_cast<long long>(XG_OK));
    std::memset(&boundsA, 0, sizeof(boundsA));
    CHECK_EQ(XgWidget_AskBounds(chain.childA, &boundsA), static_cast<long long>(XG_OK));
    CHECK_NEAR(boundsA.origin.x, kExpectedChildAOffsetX, 1e-3);
    CHECK_NEAR(boundsA.size.width, kChildBasis, 1e-3);

    /* 绘制：绝对位置必须仍是 150（= 容器偏移 150 + 容器局部 0）。 */
    SyncProbe probe;
    CHECK_EQ(XgWidget_SetPaintHandler(chain.childA, onSyncPaint, &probe),
             static_cast<long long>(XG_OK));
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, static_cast<int32_t>(kRootWidth),
                                          static_cast<int32_t>(kRootHeight));
    CHECK_EQ(XgWidget_PaintTree(chain.container, sink, &viewport), static_cast<long long>(XG_OK));

    XgPaintCmdStream stream;
    std::memset(&stream, 0, sizeof(stream));
    CHECK_EQ(XgPaintSink_Freeze(sink, &stream), static_cast<long long>(XG_OK));
    XgRectI probeRect = XgRectI_Make(0, 0, 0, 0);
    uint32_t probeCount = 0u;
    for (uint32_t i = 0; i < stream.count; ++i) {
        XgPaintCmd cmd;
        std::memset(&cmd, 0, sizeof(cmd));
        CHECK_EQ(XgPaintCmdStream_Ask(&stream, i, &cmd), static_cast<long long>(XG_OK));
        if (cmd.type != XG_PAINT_CMD_FILL_RECT) {
            continue;
        }
        const XgRectI& rect = cmd.payload.fillRect.rect;
        if (rect.size.width != 8 || rect.size.height != 8) {
            continue;  /* 不是探针发的那条 */
        }
        probeRect = rect;
        probeCount += 1u;
    }
    CHECK_EQ(probeCount, 1u);
    CHECK_EQ(probeRect.origin.x,
             static_cast<int32_t>(kExpectedContainerX + kExpectedChildAOffsetX));
    CHECK_EQ(probeRect.origin.y, 0);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、失败契约与"不管辖就跳过"
 * ═══════════════════════════════════════════════════════════════════════════ */
XG_TEST(IntegrationSync, InvalidArgumentsAreRejected) {
    Chain chain;
    CHECK_EQ(buildChain(&chain), static_cast<long long>(XG_OK));

    /* 空容器 / 空布局 ⇒ 参数错误（不是"什么都没做就成功"）。 */
    CHECK_EQ(XgWidget_SyncLayoutGeometry(XG_HANDLE_NULL, chain.rootLayout),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgWidget_SyncLayoutGeometry(chain.root, XG_HANDLE_NULL),
             static_cast<long long>(XG_BAD_PARAM));

    /* 布局**没有绑定在容器自己身上**、也不管辖它 ⇒ 空间关系不可比 ⇒ 拒绝。 */
    CHECK_EQ(XgWidget_SyncLayoutGeometry(chain.childA, chain.rootLayout),
             static_cast<long long>(XG_BAD_PARAM));

    /* 悬空句柄 ⇒ 悬空错误。 */
    XgWidget dead = chain.childB;
    CHECK_EQ(XgWidget_DestroyNow(dead), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SyncLayoutGeometry(dead, chain.containerLayout),
             static_cast<long long>(XG_STALE_HANDLE));
}

XG_TEST(IntegrationSync, UnmanagedChildIsSkippedNotAnError) {
    Chain chain;
    /* childB **不登记**进容器布局 ⇒ 该布局不管辖它。 */
    CHECK_EQ(buildChain(&chain, false), static_cast<long long>(XG_OK));

    CHECK_EQ(solveAndSync(&chain), static_cast<long long>(XG_OK));

    /* childB 的分配矩形**没有被回写**（仍是初始的 0×0）⇒ 跳过而不是报错。 */
    XgRectF boundsB;
    std::memset(&boundsB, 0, sizeof(boundsB));
    CHECK_EQ(XgWidget_AskBounds(chain.childB, &boundsB), static_cast<long long>(XG_OK));
    CHECK_NEAR(boundsB.size.width, 0.0, 1e-6);
    CHECK_NEAR(boundsB.size.height, 0.0, 1e-6);

    /* childA 照常被回写 ⇒ 跳过的是"那个"子项，不是整棵树。 */
    XgRectF boundsA;
    std::memset(&boundsA, 0, sizeof(boundsA));
    CHECK_EQ(XgWidget_AskBounds(chain.childA, &boundsA), static_cast<long long>(XG_OK));
    CHECK_NEAR(boundsA.size.width, kChildBasis, 1e-3);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、缺口 D-09：绘制期拿得到本控件编译后的样式属性表
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(IntegrationSync, PaintContextCarriesTheCompiledStyleTable) {
    /* ⚠ **样式表必须先装载、再建控件**：控件挂载时样式引擎才登记它并**首次编译**
     *   ⇒ 先建控件后装表，依赖"装载触发重编译"这条副作用（次序敏感，易脆）。
     *   样式引擎是**进程级单例** ⇒ 应用层样式表是**全局**的 ⇒ 本用例用完把应用层
     *   换成"不命中任何控件"的中性表，避免影响同进程的后续用例。 */
    const char* css = "Label { background-color: #336699; }";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_LoadApp(xguiint::arena(), css, static_cast<int32_t>(std::strlen(css)),
                                   &sheet),
             static_cast<long long>(XG_OK));

    Chain chain;
    CHECK_EQ(buildChain(&chain), static_cast<long long>(XG_OK));
    CHECK_EQ(solveAndSync(&chain), static_cast<long long>(XG_OK));

    SyncProbe probe;
    CHECK_EQ(XgWidget_SetPaintHandler(chain.childA, onSyncPaint, &probe),
             static_cast<long long>(XG_OK));
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(xguiint::arena(), &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, static_cast<int32_t>(kRootWidth),
                                          static_cast<int32_t>(kRootHeight));
    CHECK_EQ(XgWidget_PaintTree(chain.container, sink, &viewport), static_cast<long long>(XG_OK));

    /* ⚠ **D-09 的兑现点**：`XgPaintCtx.style` 曾**恒传 NULL** ⇒ 宿主在绘制回调里
     *   根本查不到本控件的样式 ⇒ 公共面承诺落空。 */
    CHECK(probe.stylePresent);
    CHECK(probe.styleCount >= 1);

    /* 表里的背景色必须**逐分量**等于 #336699（不是"非零即过"）。 */
    CHECK(probe.styleHasBackground);
    CHECK_NEAR(probe.background.r, 0x33 / 255.0, 1e-3);
    CHECK_NEAR(probe.background.g, 0x66 / 255.0, 1e-3);
    CHECK_NEAR(probe.background.b, 0x99 / 255.0, 1e-3);
    CHECK_NEAR(probe.background.a, 1.0, 1e-3);

    /* 中性表：把应用层换成"不命中任何控件"的表（收尾，不影响后续用例）。 */
    const char* neutral = "NoSuchKind { background-color: #000000; }";
    XgStyleSheet neutralSheet = XG_HANDLE_NULL;
    CHECK_EQ(XgStyleSheet_LoadApp(xguiint::arena(), neutral,
                                   static_cast<int32_t>(std::strlen(neutral)), &neutralSheet),
             static_cast<long long>(XG_OK));
}
