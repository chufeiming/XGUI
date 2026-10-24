/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestE0Residual.cpp
 *  模块:   tests（单元测试） / widget（E0 失败契约）
 *  职责:   L7 控件层残余 9 处「失败路径写出参」的 E0 通则契约钉子测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      本文件钉住 AGENTS §3.2 / 01 篇 §6 的 **E0 通则**：普通失败**必须不写**
 *      出参 —— 失败后出参**逐字节**保持调用方传入的原样。判据是「逐字节未变」，
 *      **不是**「出参等于某个默认值」：后者恰是缺陷本身的形态（把出参置空来冒充
 *      "不写出参"）⇒ 用它当判据会让**缺陷自己满足判据** ⇒ 必须用原始字节 memcmp。
 *
 *      **覆盖的六个入口**（层内导出；档位以各自的内部头为准）：`XgWidgetCore_
 *      CreateNode`、`XgITextLine_DisplayText`、`XgIList_AskItemWidget`、
 *      `XgITable_AskCellWidget`、`XgITree_AskNodeWidget`、`XgIPopup_Measure`。
 *      六处的共同缺陷形态：**哨兵写落在失败出口之上**（分配失败 / 解析失败 /
 *      越界 / 内容度量失败）⇒ 调用方在失败后读到的是半写状态。
 *
 *      **每个用例都是"负例 ＋ 同形正例"**：负例断言失败后出参逐字节未变；正例用
 *      同一入口、同一参数形状走成功路径并断言**出参确实被写了**（写前/写后两份
 *      字节快照 memcmp）⇒ 正例是判据的**鉴别力证明**（没有它，"出参未变"可能
 *      只是因为函数压根不写，恒真）。哨兵值刻意**不等于**缺陷会写的那个值。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（widget 层公共头 ＋ core/handle、core/mem、core/status、layout）、
 *          widget 层内部白盒头（仅测试目标可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（控件侧残余 9 处的 E0 契约钉子 ＋ 逐字节量具自检）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Widget/Internal/Controls/Basic/TextLineImpl.h"
#include "Widget/Internal/Controls/Data/ListImpl.h"
#include "Widget/Internal/Controls/Data/TableImpl.h"
#include "Widget/Internal/Controls/Data/TreeImpl.h"
#include "Widget/Internal/Controls/Overlay/PopupImpl.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Widget/List.h"
#include "XGUI/Widget/Popup.h"
#include "XGUI/Widget/Table.h"
#include "XGUI/Widget/TextLine.h"
#include "XGUI/Widget/Tree.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 出参快照：保存出参的**原始字节**（不复制结构体 ⇒ 逐字节精确，无浮点规范化）。
template <typename T>
class OutSnapshot {
public:
    explicit OutSnapshot(const T& value) { memcpy(bytes_, &value, sizeof(T)); }
    /// 失败后调用：出参是否与调用前**逐字节相同**。
    bool unchanged(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) == 0;
    }
    /// 成功路径后调用：出参是否与调用前**逐字节不同**（证明"确实被写了"）。
    bool changed(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) != 0;
    }

private:
    unsigned char bytes_[sizeof(T)];
};

/* ── 哨兵值（**必须不等于**缺陷实现会写的那个值，否则"出参未变"恒真） ─── */

/* · `XgWidgetCore_CreateNode` 的缺陷实现会写 nullptr ⇒ 哨兵取**非空**地址
 *   （只作字节比对，从不解引用）。 */
XgWNode* nodeSentinel() {
    return reinterpret_cast<XgWNode*>(static_cast<uintptr_t>(0x5A5A5A5Au));
}

/* · `XgITextLine_DisplayText` 的缺陷实现会写"空串指针"与"零长度" ⇒ 两者都取非零
 *   （空串字面量的地址与本哨兵必不同）。 */
const char* textSentinel() {
    return reinterpret_cast<const char*>(static_cast<uintptr_t>(0x5A5A5A5Au));
}
const int32_t kLenSentinel = 0x5A5A5A5A;

/* · 三个 Ask*Widget 的缺陷实现会写 XG_HANDLE_NULL(0) ⇒ 哨兵取**非空**句柄。 */
XgWidget handleSentinel() {
    return XgHandle_Make(0x7Fu, 0x3u, XG_WIDGET_PARTITION);
}

/* · `XgIPopup_Measure` 的缺陷实现会写 {0, 0, -1} ⇒ 哨兵三个分量都取别的值。 */
XgMeasureResult measureSentinel() {
    XgMeasureResult result;
    result.width = 123.5f;
    result.height = 456.5f;
    result.baseline = 789.5f;
    return result;
}

/// 创建一个控件（游离）。
XgWidget makeWidget(XgWidgetKind kind) {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(kind, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 造一个列表条目描述（structSize 正确）。
XgListItemOpts makeListItem(const char* text) {
    XgListItemOpts spec;
    memset(&spec, 0, sizeof(spec));
    spec.structSize = static_cast<int32_t>(sizeof(XgListItemOpts));
    spec.text = text;
    spec.flags = XG_LIST_ITEM_FLAG_SELECTABLE;
    spec.height = 0;
    return spec;
}

/// 造一个表格列描述（structSize 正确）。
XgTableColumnOpts makeColumn(const char* title) {
    XgTableColumnOpts spec;
    memset(&spec, 0, sizeof(spec));
    spec.structSize = static_cast<int32_t>(sizeof(XgTableColumnOpts));
    spec.title = title;
    spec.width = 0.0f;
    spec.minWidth = 0.0f;
    spec.flags = 0u;
    return spec;
}

/// 造一个树节点描述（structSize 正确）。
XgTreeNodeOpts makeTreeNode(const char* label) {
    XgTreeNodeOpts spec;
    memset(&spec, 0, sizeof(spec));
    spec.structSize = static_cast<int32_t>(sizeof(XgTreeNodeOpts));
    spec.label = label;
    spec.flags = 0u;
    spec.sortKey = 0;
    return spec;
}

/// 注入分配器：**一律失败**（制造分配失败这条失败路径）。
void* alwaysFailAlloc(void* ptr, size_t size, void* user) {
    (void)ptr;
    (void)size;
    (void)user;
    return nullptr;  /* 一律分配失败 */
}

/// 用例级守卫：进入时装上"一律失败"的分配器，退出时恢复默认分配器。
///
/// ⚠ **只在失败路径的用例里用**：注入期间内核的任何分配都会失败 ⇒ 用例里
/// 除被测调用外**不得**有别的分配动作。
class FailingAllocScope {
public:
    FailingAllocScope() { XgMem_SetAllocator(&alwaysFailAlloc, nullptr); }
    ~FailingAllocScope() { XgMem_SetAllocator(nullptr, nullptr); }
    FailingAllocScope(const FailingAllocScope&) = delete;
    FailingAllocScope& operator=(const FailingAllocScope&) = delete;
};

/// 度量回调：**一律失败**（制造 `XgIPopup_Measure` 的"内容度量失败"这条路径）。
XgStatus failingMeasure(XgWidget w, float availWidth, float availHeight, XgMeasureMode mode,
                        XgMeasureResult* out, void* user) {
    (void)w;
    (void)availWidth;
    (void)availHeight;
    (void)mode;
    (void)out;
    (void)user;
    return XG_UNSUPPORTED;  /* 度量能力不可用 ⇒ 失败（不写出参） */
}

}  // namespace

/* ── XgWidgetCore_CreateNode ───────────────────────────────────────────────── */

XG_TEST(FailContractE0Residual, CreateNodeKeepsOutParamWhenAllocFails) {
    /* 失败路径：节点内存分配失败 ⇒ XG_OOM。★ 哨兵写此前落在**这条失败出口之上**
     *   ⇒ 调用方在失败后读到 nullptr（半写状态）。 */
    XgWNode* out = nodeSentinel();
    const OutSnapshot<XgWNode*> snap(out);
    {
        const FailingAllocScope scope;
        CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &out), XG_OOM);
    }
    CHECK(snap.unchanged(out));  /* 出参逐字节未变 */

    /* 量具自检（就地）：哨兵（非空地址）与缺陷会写的 nullptr **必须不同**，
     *   否则"出参未变"恒真 ⇒ 判据无牙。 */
    XgWNode* nulled = nullptr;
    CHECK(!snap.unchanged(nulled));  /* 写成 nullptr ⇒ 判据必须报"变了" */
}

XG_TEST(FailContractE0Residual, CreateNodeWritesOutParamOnSuccess) {
    /* 同形正例：成功路径**确实**写出节点指针（否则"永远不写"也能骗过负例）。 */
    XgWNode* out = nodeSentinel();
    const OutSnapshot<XgWNode*> snap(out);
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &out), XG_OK);
    CHECK(snap.changed(out));
    CHECK(out != nullptr);
    if (out != nullptr) {
        XgWidgetCore_FreeNode(out);
    }
}

/* ── XgITextLine_DisplayText ──────────────────────────────────────────────── */

XG_TEST(FailContractE0Residual, DisplayTextKeepsOutParamsOnBadHandle) {
    /* 失败路径 ①：空句柄 ⇒ XG_BAD_PARAM。 */
    const char* out = textSentinel();
    int32_t len = kLenSentinel;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_EQ(XgITextLine_DisplayText(XG_HANDLE_NULL, &out, &len), XG_BAD_PARAM);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));

    /* 失败路径 ②：种类不符（面板不是单行文本）⇒ XG_BAD_PARAM。 */
    const XgWidget panel = makeWidget(XG_WIDGET_KIND_PANEL);
    CHECK(panel != XG_HANDLE_NULL);
    const char* out2 = textSentinel();
    int32_t len2 = kLenSentinel;
    const OutSnapshot<const char*> snapOut2(out2);
    const OutSnapshot<int32_t> snapLen2(len2);
    CHECK_EQ(XgITextLine_DisplayText(panel, &out2, &len2), XG_BAD_PARAM);
    CHECK(snapOut2.unchanged(out2));
    CHECK(snapLen2.unchanged(len2));
    (void)XgWidget_DestroyNow(panel);

    /* 量具自检：缺陷会写的"空串指针 ＋ 零长度"必须被判成"变了"（有牙）。 */
    const char* empty = "";
    int32_t zero = 0;
    CHECK(!snapOut.unchanged(empty));
    CHECK(!snapLen.unchanged(zero));
}

XG_TEST(FailContractE0Residual, DisplayTextWritesOutParamsOnSuccess) {
    const XgWidget line = makeWidget(XG_WIDGET_KIND_TEXT);
    CHECK(line != XG_HANDLE_NULL);
    CHECK_EQ(XgTextLine_SetText(line, "abc"), XG_OK);

    const char* out = textSentinel();
    int32_t len = kLenSentinel;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_EQ(XgITextLine_DisplayText(line, &out, &len), XG_OK);
    CHECK(snapOut.changed(out));
    CHECK(snapLen.changed(len));
    CHECK(out != nullptr && strcmp(out, "abc") == 0);
    CHECK_EQ(len, 3);
    (void)XgWidget_DestroyNow(line);
}

/* ── XgIList_AskItemWidget ─────────────────────────────────────────────────── */

XG_TEST(FailContractE0Residual, AskItemWidgetKeepsOutParamOnFailure) {
    /* 失败路径 ①：空句柄 ⇒ XG_BAD_PARAM。 */
    XgWidget out = handleSentinel();
    const OutSnapshot<XgWidget> snap(out);
    CHECK_EQ(XgIList_AskItemWidget(XG_HANDLE_NULL, 0, &out), XG_BAD_PARAM);
    CHECK(snap.unchanged(out));

    /* 失败路径 ②：条目号越界 ⇒ XG_RANGE。 */
    const XgWidget list = makeWidget(XG_WIDGET_KIND_LIST);
    CHECK(list != XG_HANDLE_NULL);
    XgListItemOpts items[2];
    items[0] = makeListItem("A");
    items[1] = makeListItem("B");
    CHECK_EQ(XgList_SetItems(list, items, 2), XG_OK);

    XgWidget out2 = handleSentinel();
    const OutSnapshot<XgWidget> snap2(out2);
    CHECK_EQ(XgIList_AskItemWidget(list, 99, &out2), XG_RANGE);
    CHECK(snap2.unchanged(out2));

    /* 量具自检：缺陷会写的空句柄（0）必须被判成"变了"（有牙）。 */
    XgWidget nulled = XG_HANDLE_NULL;
    CHECK(!snap.unchanged(nulled));
    (void)XgWidget_DestroyNow(list);
}

XG_TEST(FailContractE0Residual, AskItemWidgetWritesOutParamOnSuccess) {
    const XgWidget list = makeWidget(XG_WIDGET_KIND_LIST);
    CHECK(list != XG_HANDLE_NULL);
    XgListItemOpts items[2];
    items[0] = makeListItem("A");
    items[1] = makeListItem("B");
    CHECK_EQ(XgList_SetItems(list, items, 2), XG_OK);

    XgWidget out = handleSentinel();
    const OutSnapshot<XgWidget> snap(out);
    CHECK_EQ(XgIList_AskItemWidget(list, 0, &out), XG_OK);
    CHECK(snap.changed(out));
    CHECK(out != XG_HANDLE_NULL);
    (void)XgWidget_DestroyNow(list);
}

/* ── XgITable_AskCellWidget ───────────────────────────────────────────────── */

XG_TEST(FailContractE0Residual, AskCellWidgetKeepsOutParamOnFailure) {
    /* 失败路径 ①：空句柄 ⇒ XG_BAD_PARAM。 */
    XgWidget out = handleSentinel();
    const OutSnapshot<XgWidget> snap(out);
    CHECK_EQ(XgITable_AskCellWidget(XG_HANDLE_NULL, 0, 0, &out), XG_BAD_PARAM);
    CHECK(snap.unchanged(out));

    /* 失败路径 ②：行号越界 ⇒ XG_RANGE。 */
    const XgWidget table = makeWidget(XG_WIDGET_KIND_TABLE);
    CHECK(table != XG_HANDLE_NULL);
    CHECK_EQ(XgTable_SetRowCount(table, 2), XG_OK);
    const XgTableColumnOpts column = makeColumn("C0");
    int32_t columnIndex = -1;
    CHECK_EQ(XgTable_AddColumn(table, &column, &columnIndex), XG_OK);

    XgWidget out2 = handleSentinel();
    const OutSnapshot<XgWidget> snap2(out2);
    CHECK_EQ(XgITable_AskCellWidget(table, 99, 0, &out2), XG_RANGE);
    CHECK(snap2.unchanged(out2));

    /* 失败路径 ③：列号越界 ⇒ XG_RANGE。 */
    XgWidget out3 = handleSentinel();
    const OutSnapshot<XgWidget> snap3(out3);
    CHECK_EQ(XgITable_AskCellWidget(table, 0, 99, &out3), XG_RANGE);
    CHECK(snap3.unchanged(out3));

    /* 量具自检：缺陷会写的空句柄（0）必须被判成"变了"（有牙）。 */
    XgWidget nulled = XG_HANDLE_NULL;
    CHECK(!snap.unchanged(nulled));
    (void)XgWidget_DestroyNow(table);
}

XG_TEST(FailContractE0Residual, AskCellWidgetWritesOutParamOnSuccess) {
    const XgWidget table = makeWidget(XG_WIDGET_KIND_TABLE);
    CHECK(table != XG_HANDLE_NULL);
    CHECK_EQ(XgTable_SetRowCount(table, 2), XG_OK);
    const XgTableColumnOpts column = makeColumn("C0");
    int32_t columnIndex = -1;
    CHECK_EQ(XgTable_AddColumn(table, &column, &columnIndex), XG_OK);

    XgWidget out = handleSentinel();
    const OutSnapshot<XgWidget> snap(out);
    CHECK_EQ(XgITable_AskCellWidget(table, 0, 0, &out), XG_OK);
    CHECK(snap.changed(out));
    CHECK(out != XG_HANDLE_NULL);
    (void)XgWidget_DestroyNow(table);
}

/* ── XgITree_AskNodeWidget ────────────────────────────────────────────────── */

XG_TEST(FailContractE0Residual, AskNodeWidgetKeepsOutParamOnFailure) {
    /* 失败路径 ①：空句柄 ⇒ XG_BAD_PARAM。 */
    XgWidget out = handleSentinel();
    const OutSnapshot<XgWidget> snap(out);
    CHECK_EQ(XgITree_AskNodeWidget(XG_HANDLE_NULL, XG_HANDLE_NULL, &out), XG_BAD_PARAM);
    CHECK(snap.unchanged(out));

    /* 失败路径 ②：种类不符（面板不是树）⇒ XG_BAD_PARAM。 */
    const XgWidget panel = makeWidget(XG_WIDGET_KIND_PANEL);
    CHECK(panel != XG_HANDLE_NULL);
    XgWidget out2 = handleSentinel();
    const OutSnapshot<XgWidget> snap2(out2);
    CHECK_EQ(XgITree_AskNodeWidget(panel, XG_HANDLE_NULL, &out2), XG_BAD_PARAM);
    CHECK(snap2.unchanged(out2));

    /* 量具自检：缺陷会写的空句柄（0）必须被判成"变了"（有牙）。 */
    XgWidget nulled = XG_HANDLE_NULL;
    CHECK(!snap.unchanged(nulled));
    (void)XgWidget_DestroyNow(panel);
}

XG_TEST(FailContractE0Residual, AskNodeWidgetWritesOutParamOnSuccess) {
    const XgWidget tree = makeWidget(XG_WIDGET_KIND_TREE);
    CHECK(tree != XG_HANDLE_NULL);
    const XgTreeNodeOpts spec = makeTreeNode("root");
    XgTreeNode node = XG_HANDLE_NULL;
    CHECK_EQ(XgTree_AddNode(tree, XG_HANDLE_NULL, &spec, &node), XG_OK);
    CHECK(node != XG_HANDLE_NULL);

    XgWidget out = handleSentinel();
    const OutSnapshot<XgWidget> snap(out);
    CHECK_EQ(XgITree_AskNodeWidget(tree, node, &out), XG_OK);
    CHECK(snap.changed(out));
    CHECK(out != XG_HANDLE_NULL);
    (void)XgWidget_DestroyNow(tree);
}

/* ── XgIPopup_Measure ─────────────────────────────────────────────────────── */

XG_TEST(FailContractE0Residual, PopupMeasureKeepsOutParamWhenContentMeasureFails) {
    /* 内容控件的度量回调失败 ⇒ `XgIPopup_Measure` 失败。★ 零尺寸哨兵写此前落在
     *   **这条失败出口之上** ⇒ 调用方在失败后读到 {0, 0, -1}（半写状态）。 */
    const XgWidget popup = makeWidget(XG_WIDGET_KIND_POPUP);
    CHECK(popup != XG_HANDLE_NULL);
    const XgWidget content = makeWidget(XG_WIDGET_KIND_PANEL);
    CHECK(content != XG_HANDLE_NULL);

    XgWidgetHooks hooks;
    memset(&hooks, 0, sizeof(hooks));
    hooks.structSize = static_cast<int32_t>(sizeof(XgWidgetHooks));
    hooks.measure = &failingMeasure;
    CHECK_EQ(XgWidget_SetHooks(content, &hooks), XG_OK);
    CHECK_EQ(XgPopup_SetContent(popup, content), XG_OK);

    XgMeasureResult out = measureSentinel();
    const OutSnapshot<XgMeasureResult> snap(out);
    CHECK_EQ(XgIPopup_Measure(popup, 100.0f, 100.0f, XG_MEASURE_PREFERRED, &out, nullptr),
             XG_UNSUPPORTED);
    CHECK(snap.unchanged(out));  /* 整个结构体逐字节未变 */

    /* 量具自检（就地）：缺陷会写的 {0, 0, -1} 必须被判成"变了"（有牙）。 */
    XgMeasureResult zeroed;
    zeroed.width = 0.0f;
    zeroed.height = 0.0f;
    zeroed.baseline = -1.0f;
    CHECK(!snap.unchanged(zeroed));

    (void)XgWidget_DestroyNow(popup);
}

XG_TEST(FailContractE0Residual, PopupMeasureWritesOutParamOnSuccess) {
    /* 同形正例 ①：有内容 ⇒ 内容度量成功 ⇒ 出参被写成内容的度量结果。 */
    const XgWidget popup = makeWidget(XG_WIDGET_KIND_POPUP);
    CHECK(popup != XG_HANDLE_NULL);
    const XgWidget content = makeWidget(XG_WIDGET_KIND_PANEL);
    CHECK(content != XG_HANDLE_NULL);
    CHECK_EQ(XgPopup_SetContent(popup, content), XG_OK);

    XgMeasureResult out = measureSentinel();
    const OutSnapshot<XgMeasureResult> snap(out);
    CHECK_EQ(XgIPopup_Measure(popup, 100.0f, 100.0f, XG_MEASURE_PREFERRED, &out, nullptr),
             XG_OK);
    CHECK(snap.changed(out));
    (void)XgWidget_DestroyNow(popup);

    /* 同形正例 ②：无内容 ⇒ 零尺寸（**成功路径**上的零尺寸写是合法的）。 */
    const XgWidget emptyPopup = makeWidget(XG_WIDGET_KIND_POPUP);
    CHECK(emptyPopup != XG_HANDLE_NULL);
    XgMeasureResult out2 = measureSentinel();
    const OutSnapshot<XgMeasureResult> snap2(out2);
    CHECK_EQ(XgIPopup_Measure(emptyPopup, 100.0f, 100.0f, XG_MEASURE_PREFERRED, &out2, nullptr),
             XG_OK);
    CHECK(snap2.changed(out2));
    CHECK_NEAR(out2.width, 0.0f, 0.001);
    CHECK_NEAR(out2.height, 0.0f, 0.001);
    (void)XgWidget_DestroyNow(emptyPopup);
}

/* ── 量具自检：逐字节比对本身必须能分辨"写了 / 没写" ──────────────────────── */

XG_TEST(FailContractE0Residual, ByteCompareDetectsChange) {
    /* ★ 没有这一条，"出参未变"可能只是**量具恒真**（比对器坏了也判绿）⇒
     *   这里对**已改**的值做一次比对，必须报告"变了" ⇒ 量具有鉴别力。 */
    uint32_t buf = 0x5A5A5A5Au;
    const OutSnapshot<uint32_t> snap(buf);
    CHECK(snap.unchanged(buf));        /* 没动 ⇒ 报"未变" */
    CHECK(!snap.changed(buf));         /* 没动 ⇒ 不得报"变了" */
    buf = 0x5A5A5A5Bu;                 /* 改一个字节 */
    CHECK(!snap.unchanged(buf));       /* 动了 ⇒ 必须报"变了"（量具有鉴别力） */
    CHECK(snap.changed(buf));
}
