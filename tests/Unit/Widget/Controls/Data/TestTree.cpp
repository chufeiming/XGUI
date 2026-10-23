/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestTree.cpp
 *  模块:   tests（单元测试） / widget/tree（树控件）
 *  职责:   树控件的节点层级、展开折叠、选中态、可见行区间与错误路径的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/TreeImpl.h`
 *      与 `Widget/Internal/WidgetCore.h`——前者提供节点控件与节点总数查询入口
 *      （公共面不暴露节点对应的控件句柄），后者提供**布置**入口。
 *      **可见行是"剔除了折叠子树"的行序号**：断言的是"折叠后可见行数减少、
 *      展开后恢复、行号能反查回节点"，而不是节点句柄的顺序——后者与可见行是
 *      两件事（折叠头说明明确区分）。
 *
 *      **节点句柄是独立句柄空间**：移除后旧句柄必须判为 `XG_STALE_HANDLE`
 *      （世代号递增 ⇒ ABA 防护）；跨树使用必须判为 `XG_BAD_PARAM`（冻结头
 *      类型说明："节点句柄只在所属树内有效，跨树使用返回 XG_BAD_PARAM"）。
 *
 *      **负例为何非空转**（E2-3 组的变异验证法）：每条负例都配一条**同形正例**——
 *      同一入口、同一参数形状，只把"非法值"换成"合法值"，断言正例成功且**状态
 *      确实变了**。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Tree/Widget 公共头）、widget/internal/treeimpl、
 *          widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 树控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/Controls/Data/TreeImpl.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Tree.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 创建一个树控件（游离）。
XgWidget makeTree() {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(XG_WIDGET_KIND_TREE, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 销毁一个控件（立即销毁 ⇒ 句柄随即悬空）。
void destroyWidget(XgWidget widget) {
    (void)XgWidget_DestroyNow(widget);
}

/// 造一个节点描述（structSize 正确）。
XgTreeNodeOpts makeNode(const char* label, uint32_t flags, int32_t sortKey) {
    XgTreeNodeOpts spec;
    memset(&spec, 0, sizeof(spec));
    spec.structSize = static_cast<int32_t>(sizeof(XgTreeNodeOpts));
    spec.label = label;
    spec.flags = flags;
    spec.sortKey = sortKey;
    return spec;
}

/// 插入一个根级节点。
XgStatus addRoot(XgWidget tree, const char* label, uint32_t flags, int32_t sortKey,
                 XgTreeNode* out) {
    XgTreeNodeOpts spec = makeNode(label, flags, sortKey);
    return XgTree_AddNode(tree, XG_HANDLE_NULL, &spec, out);
}

/// 插入一个子节点。
XgStatus addChild(XgWidget tree, XgTreeNode parent, const char* label, uint32_t flags,
                  int32_t sortKey, XgTreeNode* out) {
    XgTreeNodeOpts spec = makeNode(label, flags, sortKey);
    return XgTree_AddNode(tree, parent, &spec, out);
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(Tree, AddNodeAndQueryLabel) {
    XgWidget tree = makeTree();

    XgTreeNode node = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "根", XG_TREE_NODE_FLAG_SELECTABLE, 0, &node), XG_OK);
    CHECK(node != XG_HANDLE_NULL);

    const char* label = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgTree_AskLabel(tree, node, &label, &len), XG_OK);
    CHECK_EQ(len, 3);
    CHECK(label != nullptr && strcmp(label, "根") == 0);

    int32_t children = -1;
    CHECK_EQ(XgTree_AskChildCount(tree, node, &children), XG_OK);
    CHECK_EQ(children, 0);

    CHECK_EQ(XgTree_SetLabel(tree, node, "新根"), XG_OK);
    CHECK_EQ(XgTree_AskLabel(tree, node, &label, &len), XG_OK);
    CHECK_EQ(len, 6);
    CHECK(label != nullptr && strcmp(label, "新根") == 0);
    destroyWidget(tree);
}

XG_TEST(Tree, ExpandChangesVisibleRows) {
    XgWidget tree = makeTree();

    XgTreeNode root = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "A", XG_TREE_NODE_FLAG_SELECTABLE, 0, &root), XG_OK);
    XgTreeNode child = XG_HANDLE_NULL;
    CHECK_EQ(addChild(tree, root, "A1", XG_TREE_NODE_FLAG_SELECTABLE, 0, &child), XG_OK);

    /* 折叠态：子节点不占用可见行 */
    int32_t first = -1;
    int32_t last = -1;
    CHECK_EQ(XgTree_AskVisibleRows(tree, &first, &last), XG_OK);
    CHECK_EQ(first, 0);
    CHECK_EQ(last, 0);

    /* 展开后子节点进入可见行 */
    CHECK_EQ(XgTree_Expand(tree, root), XG_OK);
    bool expanded = false;
    CHECK_EQ(XgTree_AskExpanded(tree, root, &expanded), XG_OK);
    CHECK_EQ(expanded, 1);
    CHECK_EQ(XgTree_AskVisibleRows(tree, &first, &last), XG_OK);
    CHECK_EQ(first, 0);
    CHECK_EQ(last, 1);

    /* 行号反查节点 */
    XgTreeNode at = XG_HANDLE_NULL;
    CHECK_EQ(XgTree_AskNodeAt(tree, 0, &at), XG_OK);
    CHECK_EQ(at, root);
    CHECK_EQ(XgTree_AskNodeAt(tree, 1, &at), XG_OK);
    CHECK_EQ(at, child);

    /* 折叠回去 */
    CHECK_EQ(XgTree_Collapse(tree, root), XG_OK);
    CHECK_EQ(XgTree_AskExpanded(tree, root, &expanded), XG_OK);
    CHECK_EQ(expanded, 0);
    CHECK_EQ(XgTree_AskVisibleRows(tree, &first, &last), XG_OK);
    CHECK_EQ(last, 0);
    destroyWidget(tree);
}

XG_TEST(Tree, SelectionIsExclusive) {
    XgWidget tree = makeTree();

    XgTreeNode a = XG_HANDLE_NULL;
    XgTreeNode b = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "A", XG_TREE_NODE_FLAG_SELECTABLE, 0, &a), XG_OK);
    CHECK_EQ(addRoot(tree, "B", XG_TREE_NODE_FLAG_SELECTABLE, 1, &b), XG_OK);

    CHECK_EQ(XgTree_SetSelected(tree, a, true), XG_OK);
    CHECK_EQ(XgTree_SetSelected(tree, b, true), XG_OK);
    bool selected = true;
    CHECK_EQ(XgTree_AskSelected(tree, a, &selected), XG_OK);
    CHECK_EQ(selected, 0);  /* 单选语义：新选中的排他掉旧的 */
    CHECK_EQ(XgTree_AskSelected(tree, b, &selected), XG_OK);
    CHECK_EQ(selected, 1);
    destroyWidget(tree);
}

XG_TEST(Tree, SiblingsAreSortedBySortKey) {
    XgWidget tree = makeTree();

    XgTreeNode late = XG_HANDLE_NULL;
    XgTreeNode early = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "B", XG_TREE_NODE_FLAG_SELECTABLE, 10, &late), XG_OK);
    CHECK_EQ(addRoot(tree, "A", XG_TREE_NODE_FLAG_SELECTABLE, 1, &early), XG_OK);

    /* 可见行序按排序键升序 ⇒ 行 0 是 sortKey 更小的那个 */
    XgTreeNode at = XG_HANDLE_NULL;
    CHECK_EQ(XgTree_AskNodeAt(tree, 0, &at), XG_OK);
    CHECK_EQ(at, early);
    CHECK_EQ(XgTree_AskNodeAt(tree, 1, &at), XG_OK);
    CHECK_EQ(at, late);
    destroyWidget(tree);
}

XG_TEST(Tree, NodeStateLivesOnTheNodeWidget) {
    XgWidget tree = makeTree();

    XgTreeNode root = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "A", XG_TREE_NODE_FLAG_SELECTABLE, 0, &root), XG_OK);
    XgTreeNode child = XG_HANDLE_NULL;
    CHECK_EQ(addChild(tree, root, "A1", XG_TREE_NODE_FLAG_SELECTABLE, 0, &child), XG_OK);

    /* 节点即控件：展开/选中态写在节点控件上（T16 / T12） */
    XgWidget item = XG_HANDLE_NULL;
    CHECK_EQ(XgITree_AskNodeWidget(tree, root, &item), XG_OK);
    CHECK(item != XG_HANDLE_NULL);

    uint32_t bits = XG_STATE_NONE;
    CHECK_EQ(XgInteraction_AskState(item, &bits), XG_OK);
    CHECK((bits & XG_STATE_EXPANDED) == 0u);
    CHECK_EQ(XgTree_Expand(tree, root), XG_OK);
    CHECK_EQ(XgInteraction_AskState(item, &bits), XG_OK);
    CHECK((bits & XG_STATE_EXPANDED) != 0u);

    CHECK_EQ(XgTree_SetSelected(tree, root, true), XG_OK);
    CHECK_EQ(XgInteraction_AskState(item, &bits), XG_OK);
    CHECK((bits & XG_STATE_SELECTED) != 0u);

    int32_t total = 0;
    CHECK_EQ(XgITree_AskNodeCount(tree, &total), XG_OK);
    CHECK_EQ(total, 2);
    destroyWidget(tree);
}

/* ── 负例（每条都配同形正例，说明校验非空转） ─────────────────────────── */

XG_TEST(Tree, RemovedNodeHandleBecomesStale) {
    XgWidget tree = makeTree();

    XgTreeNode node = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "A", XG_TREE_NODE_FLAG_SELECTABLE, 0, &node), XG_OK);
    CHECK_EQ(XgTree_RemoveNode(tree, node), XG_OK);
    /* 移除后该子树所有节点句柄一律失效 */
    const char* label = nullptr;
    CHECK_EQ(XgTree_AskLabel(tree, node, &label, nullptr), XG_STALE_HANDLE);
    CHECK_EQ(XgTree_Expand(tree, node), XG_STALE_HANDLE);
    CHECK_EQ(XgTree_SetSelected(tree, node, true), XG_STALE_HANDLE);
    /* 同形正例：重新插入的节点句柄有效**且标签确实变了**——
       若把校验改成"恒返回无问题"，本断言会因取不到标签而红 ⇒ 负例非空转 */
    XgTreeNode again = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "B", XG_TREE_NODE_FLAG_SELECTABLE, 0, &again), XG_OK);
    CHECK_EQ(XgTree_AskLabel(tree, again, &label, nullptr), XG_OK);
    CHECK(label != nullptr && strcmp(label, "B") == 0);
    destroyWidget(tree);
}

XG_TEST(Tree, NodeFromAnotherTreeIsRejected) {
    XgWidget first = makeTree();
    XgWidget second = makeTree();

    XgTreeNode node = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(first, "A", XG_TREE_NODE_FLAG_SELECTABLE, 0, &node), XG_OK);
    /* 节点句柄只在所属树内有效 ⇒ 跨树使用返回 XG_BAD_PARAM */
    const char* label = nullptr;
    CHECK_EQ(XgTree_AskLabel(second, node, &label, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTree_Expand(second, node), XG_BAD_PARAM);
    destroyWidget(second);
    destroyWidget(first);
}

XG_TEST(Tree, LeafParentIsRejectedButNormalParentIsNot) {
    XgWidget tree = makeTree();

    XgTreeNode leaf = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "叶", XG_TREE_NODE_FLAG_SELECTABLE | XG_TREE_NODE_FLAG_LEAF, 0,
                     &leaf), XG_OK);
    XgTreeNode child = XG_HANDLE_NULL;
    /* 负例：父节点是叶节点（无子节点槽） */
    CHECK_EQ(addChild(tree, leaf, "X", XG_TREE_NODE_FLAG_SELECTABLE, 0, &child), XG_NOT_FOUND);
    /* 负例：叶节点不可展开 */
    CHECK_EQ(XgTree_Expand(tree, leaf), XG_READONLY);
    /* 同形正例：普通节点可以挂子节点**且子节点确实建出来了** */
    XgTreeNode normal = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "普通", XG_TREE_NODE_FLAG_SELECTABLE, 1, &normal), XG_OK);
    CHECK_EQ(addChild(tree, normal, "X", XG_TREE_NODE_FLAG_SELECTABLE, 0, &child), XG_OK);
    int32_t children = 0;
    CHECK_EQ(XgTree_AskChildCount(tree, normal, &children), XG_OK);
    CHECK_EQ(children, 1);
    destroyWidget(tree);
}

XG_TEST(Tree, UnselectableNodeIsRejectedButSelectableOneIsNot) {
    XgWidget tree = makeTree();

    XgTreeNode locked = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "锁定", XG_TREE_NODE_FLAG_NONE, 0, &locked), XG_OK);
    /* 负例：未置 SELECTABLE 的节点不可选中 */
    CHECK_EQ(XgTree_SetSelected(tree, locked, true), XG_READONLY);
    /* 同形正例：可选择节点必须成功**且选中态确实变了** */
    XgTreeNode normal = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "普通", XG_TREE_NODE_FLAG_SELECTABLE, 1, &normal), XG_OK);
    CHECK_EQ(XgTree_SetSelected(tree, normal, true), XG_OK);
    bool selected = false;
    CHECK_EQ(XgTree_AskSelected(tree, normal, &selected), XG_OK);
    CHECK_EQ(selected, 1);
    destroyWidget(tree);
}

XG_TEST(Tree, MalformedSpecAndNullArgsAreRejected) {
    XgWidget tree = makeTree();

    XgTreeNode node = XG_HANDLE_NULL;
    XgTreeNodeOpts spec = makeNode("A", XG_TREE_NODE_FLAG_SELECTABLE, 0);
    spec.structSize = static_cast<int32_t>(sizeof(XgTreeNodeOpts)) - 4;
    CHECK_EQ(XgTree_AddNode(tree, XG_HANDLE_NULL, &spec, &node), XG_BAD_PARAM);
    CHECK_EQ(XgTree_AddNode(tree, XG_HANDLE_NULL, nullptr, &node), XG_BAD_PARAM);
    spec = makeNode("A", XG_TREE_NODE_FLAG_SELECTABLE, 0);
    CHECK_EQ(XgTree_AddNode(tree, XG_HANDLE_NULL, &spec, nullptr), XG_BAD_PARAM);
    CHECK_EQ(addRoot(tree, "A", XG_TREE_NODE_FLAG_SELECTABLE, 0, &node), XG_OK);

    CHECK_EQ(XgTree_SetLabel(tree, node, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTree_AskLabel(tree, node, nullptr, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTree_AskExpanded(tree, node, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTree_AskSelected(tree, node, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTree_AskChildCount(tree, node, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTree_AskVisibleRows(tree, nullptr, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTree_AskNodeAt(tree, 0, nullptr), XG_BAD_PARAM);
    /* 空树没有可见行 ⇒ 区间非法 */
    XgWidget empty = makeTree();
    int32_t first = 0;
    int32_t last = 0;
    CHECK_EQ(XgTree_AskVisibleRows(empty, &first, &last), XG_RANGE);
    destroyWidget(empty);
    destroyWidget(tree);
}

/* ── 悬空句柄与线程亲和 ───────────────────────────────────────────────── */

XG_TEST(Tree, StaleHandleIsRejected) {
    XgWidget tree = makeTree();
    XgTreeNode node = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "A", XG_TREE_NODE_FLAG_SELECTABLE, 0, &node), XG_OK);

    /* 活着的树 + 空节点句柄 ⇒ 参数非法 */
    int32_t children = 0;
    CHECK_EQ(XgTree_AskChildCount(tree, XG_HANDLE_NULL, &children), XG_BAD_PARAM);

    /* 控件销毁后，树句柄悬空（世代号不匹配）⇒ 悬空而非参数非法 */
    destroyWidget(tree);
    const char* label = nullptr;
    CHECK_EQ(XgTree_AskLabel(tree, node, &label, nullptr), XG_STALE_HANDLE);
}

XG_TEST(Tree, CrossThreadAccessIsRejected) {
    XgWidget tree = makeTree();
    XgStatus observed = XG_OK;
    std::thread worker([tree, &observed]() {
        int32_t first = 0;
        int32_t last = 0;
        observed = XgTree_AskVisibleRows(tree, &first, &last);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
    destroyWidget(tree);
}

/* ── 四件套：默认绘制 ─────────────────────────────────────────────────── */

XG_TEST(Tree, DefaultPaintEmitsGeometry) {
    XgWidget tree = makeTree();
    XgTreeNode root = XG_HANDLE_NULL;
    CHECK_EQ(addRoot(tree, "A", XG_TREE_NODE_FLAG_SELECTABLE, 0, &root), XG_OK);
    XgTreeNode child = XG_HANDLE_NULL;
    CHECK_EQ(addChild(tree, root, "A1", XG_TREE_NODE_FLAG_SELECTABLE, 0, &child), XG_OK);
    CHECK_EQ(XgTree_Expand(tree, root), XG_OK);
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 200.0f, 100.0f);
    CHECK_EQ(XgWidgetCore_Arrange(tree, &rect), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);
    XgRectF clip = XgRectF_Make(0.0f, 0.0f, 200.0f, 100.0f);
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &clip;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    CHECK_EQ(XgITree_DefaultPaint(tree, &ctx, nullptr), XG_OK);
    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 底色 + 缩进引导线 + 展开标记 ⇒ 至少三条填充矩形命令 */
    CHECK(count >= 3u);
    XgArena_Destroy(arena);
    destroyWidget(tree);
}
