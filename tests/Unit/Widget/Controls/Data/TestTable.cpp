/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestTable.cpp
 *  模块:   tests（单元测试） / widget/table（表格控件）
 *  职责:   表格控件的行列/单元格/排序意图/矩形选中区与错误路径的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/TableImpl.h`
 *      与 `Widget/Internal/WidgetCore.h`——前者提供单元格控件查询入口（公共面
 *      不暴露单元格句柄），后者提供**布置**入口。
 *      **"单元格是表格的最小语义单位"**：寻址越界一律返回 `XG_RANGE`（不静默
 *      截断）；空单元格返回**空串**（长度 0）而不是错误。二者都断言。
 *
 *      **选中区是矩形**：断言的是矩形的四个角，而不是"选中了几个格子"——位图
 *      模型下"几个格子"与"什么形状"是两件事。
 *
 *      **负例为何非空转**（E2-3 组的变异验证法）：每条负例都配一条**同形正例**——
 *      同一入口、同一参数形状，只把"非法值"换成"合法值"，断言正例成功且**状态
 *      确实变了**。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Table/Widget/A11y 公共头）、widget/internal/tableimpl、
 *          widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 表格控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/Controls/Data/TableImpl.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Table.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 创建一个表格控件（游离）。
XgWidget makeTable() {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(XG_WIDGET_KIND_TABLE, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 销毁一个控件（立即销毁 ⇒ 句柄随即悬空）。
void destroyWidget(XgWidget widget) {
    (void)XgWidget_DestroyNow(widget);
}

/// 造一个列描述（structSize 正确）。
XgTableColumnOpts makeColumn(const char* title, float width, float minWidth, uint32_t flags) {
    XgTableColumnOpts spec;
    memset(&spec, 0, sizeof(spec));
    spec.structSize = static_cast<int32_t>(sizeof(XgTableColumnOpts));
    spec.title = title;
    spec.width = width;
    spec.minWidth = minWidth;
    spec.flags = flags;
    return spec;
}

/// 装入 2 行 2 列的表格。
XgStatus loadGrid(XgWidget widget) {
    int32_t index = -1;
    XgTableColumnOpts column = makeColumn("名称", 80.0f, 0.0f, 0u);
    XgStatus st = XgTable_AddColumn(widget, &column, &index);
    if (st != XG_OK) {
        return st;
    }
    column = makeColumn("数量", 40.0f, 0.0f, 0u);
    st = XgTable_AddColumn(widget, &column, &index);
    if (st != XG_OK) {
        return st;
    }
    st = XgTable_SetRowCount(widget, 2);
    if (st != XG_OK) {
        return st;
    }
    (void)XgTable_SetCellText(widget, 0, 0, "苹果");
    (void)XgTable_SetCellText(widget, 0, 1, "3");
    (void)XgTable_SetCellText(widget, 1, 0, "梨");
    (void)XgTable_SetCellText(widget, 1, 1, "5");
    return XG_OK;
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(Table, RowsColumnsAndCellsRoundTrip) {
    XgWidget widget = makeTable();
    CHECK_EQ(loadGrid(widget), XG_OK);

    int32_t rows = 0;
    CHECK_EQ(XgTable_AskRowCount(widget, &rows), XG_OK);
    CHECK_EQ(rows, 2);
    int32_t columns = 0;
    CHECK_EQ(XgTable_AskColumnCount(widget, &columns), XG_OK);
    CHECK_EQ(columns, 2);

    const char* text = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgTable_AskCellText(widget, 0, 0, &text, &len), XG_OK);
    CHECK_EQ(len, 6);
    CHECK(text != nullptr && strcmp(text, "苹果") == 0);

    /* 空单元格返回空串（长度 0），不是错误 */
    CHECK_EQ(XgTable_SetRowCount(widget, 3), XG_OK);
    CHECK_EQ(XgTable_AskCellText(widget, 2, 0, &text, &len), XG_OK);
    CHECK_EQ(len, 0);
    CHECK(text != nullptr && text[0] == '\0');
    destroyWidget(widget);
}

XG_TEST(Table, ColumnWidthIsClampedToMinimum) {
    XgWidget widget = makeTable();
    int32_t index = -1;
    XgTableColumnOpts column = makeColumn("列", 0.0f, 50.0f, 0u);
    CHECK_EQ(XgTable_AddColumn(widget, &column, &index), XG_OK);

    /* 小于最小宽时按最小宽处理（**不返回错误**） */
    CHECK_EQ(XgTable_SetColumnWidth(widget, 0, 10.0f), XG_OK);
    float width = 0.0f;
    CHECK_EQ(XgTable_AskColumnWidth(widget, 0, &width), XG_OK);
    CHECK_NEAR(width, 50.0f, 0.001);

    CHECK_EQ(XgTable_SetColumnWidth(widget, 0, 120.0f), XG_OK);
    CHECK_EQ(XgTable_AskColumnWidth(widget, 0, &width), XG_OK);
    CHECK_NEAR(width, 120.0f, 0.001);
    destroyWidget(widget);
}

XG_TEST(Table, SortIsAnIntentNotAReorder) {
    XgWidget widget = makeTable();
    CHECK_EQ(loadGrid(widget), XG_OK);

    CHECK_EQ(XgTable_Sort(widget, 1, XG_TABLE_SORT_DESCENDING), XG_OK);
    int32_t column = -1;
    XgTableSortOrder order = XG_TABLE_SORT_NONE;
    CHECK_EQ(XgTable_AskSort(widget, &column, &order), XG_OK);
    CHECK_EQ(column, 1);
    CHECK_EQ(order, XG_TABLE_SORT_DESCENDING);

    /* 排序只是**意图**：内核不重排数据，单元格文本原样保留 */
    const char* text = nullptr;
    CHECK_EQ(XgTable_AskCellText(widget, 0, 0, &text, nullptr), XG_OK);
    CHECK(text != nullptr && strcmp(text, "苹果") == 0);

    /* 清除排序意图 */
    CHECK_EQ(XgTable_Sort(widget, 1, XG_TABLE_SORT_NONE), XG_OK);
    CHECK_EQ(XgTable_AskSort(widget, &column, &order), XG_OK);
    CHECK_EQ(column, -1);
    CHECK_EQ(order, XG_TABLE_SORT_NONE);
    destroyWidget(widget);
}

XG_TEST(Table, SelectionIsARectangle) {
    XgWidget widget = makeTable();
    CHECK_EQ(loadGrid(widget), XG_OK);
    CHECK_EQ(XgTable_SetSelectionMode(widget, XG_TABLE_SELECTION_CELL), XG_OK);

    CHECK_EQ(XgTable_SelectRange(widget, 0, 0, 1, 1), XG_OK);
    XgTableSelection selection;
    CHECK_EQ(XgTable_AskSelection(widget, &selection), XG_OK);
    CHECK_EQ(selection.valid, 1);
    CHECK_EQ(selection.rowFirst, 0);
    CHECK_EQ(selection.rowLast, 1);
    CHECK_EQ(selection.columnFirst, 0);
    CHECK_EQ(selection.columnLast, 1);

    /* 末位小于首位 ⇒ 清空选区 */
    CHECK_EQ(XgTable_SelectRange(widget, 1, 1, 0, 0), XG_OK);
    CHECK_EQ(XgTable_AskSelection(widget, &selection), XG_OK);
    CHECK_EQ(selection.valid, 0);

    CHECK_EQ(XgTable_ClearSelection(widget), XG_OK);
    CHECK_EQ(XgTable_AskSelection(widget, &selection), XG_OK);
    CHECK_EQ(selection.valid, 0);
    destroyWidget(widget);
}

XG_TEST(Table, RowModeSelectsWholeRows) {
    XgWidget widget = makeTable();
    CHECK_EQ(loadGrid(widget), XG_OK);
    CHECK_EQ(XgTable_SetSelectionMode(widget, XG_TABLE_SELECTION_ROW), XG_OK);
    CHECK_EQ(XgTable_SelectRange(widget, 0, 0, 0, 0), XG_OK);
    XgTableSelection selection;
    CHECK_EQ(XgTable_AskSelection(widget, &selection), XG_OK);
    CHECK_EQ(selection.valid, 1);
    /* 行模式 ⇒ 取整行（列区间覆盖全部列） */
    CHECK_EQ(selection.rowFirst, 0);
    CHECK_EQ(selection.rowLast, 0);
    CHECK_EQ(selection.columnFirst, 0);
    CHECK_EQ(selection.columnLast, 1);
    destroyWidget(widget);
}

XG_TEST(Table, CellsAreAccessibleObjects) {
    XgWidget widget = makeTable();
    CHECK_EQ(loadGrid(widget), XG_OK);

    XgWidget cell = XG_HANDLE_NULL;
    CHECK_EQ(XgITable_AskCellWidget(widget, 0, 0, &cell), XG_OK);
    CHECK(cell != XG_HANDLE_NULL);
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgA11y_AskRole(cell, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_CELL);
    const char* name = nullptr;
    CHECK_EQ(XgA11y_AskName(cell, &name, nullptr), XG_OK);
    CHECK(name != nullptr && strcmp(name, "苹果") == 0);

    /* 选中态写在单元格控件上（T12） */
    CHECK_EQ(XgTable_SetSelectionMode(widget, XG_TABLE_SELECTION_CELL), XG_OK);
    CHECK_EQ(XgTable_SelectRange(widget, 0, 0, 0, 0), XG_OK);
    uint32_t bits = XG_STATE_NONE;
    CHECK_EQ(XgInteraction_AskState(cell, &bits), XG_OK);
    CHECK((bits & XG_STATE_SELECTED) != 0u);
    destroyWidget(widget);
}

/* ── 负例（每条都配同形正例，说明校验非空转） ─────────────────────────── */

XG_TEST(Table, OutOfRangeCellIsRejectedButValidCellIsNot) {
    XgWidget widget = makeTable();
    CHECK_EQ(loadGrid(widget), XG_OK);

    /* 负例：行列越界（不静默截断） */
    CHECK_EQ(XgTable_SetCellText(widget, 9, 0, "x"), XG_RANGE);
    CHECK_EQ(XgTable_SetCellText(widget, 0, 9, "x"), XG_RANGE);
    CHECK_EQ(XgTable_AskCellText(widget, 9, 0, nullptr, nullptr), XG_BAD_PARAM);
    /* 同形正例：合法单元格必须成功**且文本确实变了**——
       若把校验改成"恒返回无问题"，本断言会因文本未变而红 ⇒ 负例非空转 */
    CHECK_EQ(XgTable_SetCellText(widget, 1, 1, "9"), XG_OK);
    const char* text = nullptr;
    CHECK_EQ(XgTable_AskCellText(widget, 1, 1, &text, nullptr), XG_OK);
    CHECK(text != nullptr && strcmp(text, "9") == 0);
    destroyWidget(widget);
}

XG_TEST(Table, NoSortColumnIsRejectedButSortableColumnIsNot) {
    XgWidget widget = makeTable();
    int32_t index = -1;
    XgTableColumnOpts locked = makeColumn("锁定", 0.0f, 0.0f, 0x0002u);
    CHECK_EQ(XgTable_AddColumn(widget, &locked, &index), XG_OK);
    XgTableColumnOpts plain = makeColumn("普通", 0.0f, 0.0f, 0u);
    CHECK_EQ(XgTable_AddColumn(widget, &plain, &index), XG_OK);

    /* 负例：标记为不可排序的列 */
    CHECK_EQ(XgTable_Sort(widget, 0, XG_TABLE_SORT_ASCENDING), XG_READONLY);
    /* 同形正例：普通列必须成功**且排序意图确实记下了** */
    CHECK_EQ(XgTable_Sort(widget, 1, XG_TABLE_SORT_ASCENDING), XG_OK);
    int32_t column = -1;
    XgTableSortOrder order = XG_TABLE_SORT_NONE;
    CHECK_EQ(XgTable_AskSort(widget, &column, &order), XG_OK);
    CHECK_EQ(column, 1);
    CHECK_EQ(order, XG_TABLE_SORT_ASCENDING);
    destroyWidget(widget);
}

XG_TEST(Table, NoneSelectionModeRejectsRangeButCellModeAcceptsIt) {
    XgWidget widget = makeTable();
    CHECK_EQ(loadGrid(widget), XG_OK);

    /* 负例：选择模式为 NONE（只读展示） */
    CHECK_EQ(XgTable_SetSelectionMode(widget, XG_TABLE_SELECTION_NONE), XG_OK);
    CHECK_EQ(XgTable_SelectRange(widget, 0, 0, 0, 0), XG_READONLY);
    /* 同形正例：切回单元格模式后同一调用必须成功**且选区确实建立了** */
    CHECK_EQ(XgTable_SetSelectionMode(widget, XG_TABLE_SELECTION_CELL), XG_OK);
    CHECK_EQ(XgTable_SelectRange(widget, 0, 0, 0, 0), XG_OK);
    XgTableSelection selection;
    CHECK_EQ(XgTable_AskSelection(widget, &selection), XG_OK);
    CHECK_EQ(selection.valid, 1);
    destroyWidget(widget);
}

XG_TEST(Table, MalformedArgsAreRejected) {
    XgWidget widget = makeTable();

    CHECK_EQ(XgTable_SetRowCount(widget, -1), XG_BAD_PARAM);
    int32_t index = -1;
    XgTableColumnOpts column = makeColumn("列", 0.0f, 0.0f, 0u);
    column.structSize = static_cast<int32_t>(sizeof(XgTableColumnOpts)) - 4;
    CHECK_EQ(XgTable_AddColumn(widget, &column, &index), XG_BAD_PARAM);
    CHECK_EQ(XgTable_AddColumn(widget, nullptr, &index), XG_BAD_PARAM);
    CHECK_EQ(loadGrid(widget), XG_OK);
    CHECK_EQ(XgTable_SetCellText(widget, 0, 0, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTable_AskRowCount(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTable_AskColumnCount(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgTable_AskSelection(widget, nullptr), XG_BAD_PARAM);
    destroyWidget(widget);
}

/* ── 悬空句柄与线程亲和 ───────────────────────────────────────────────── */

XG_TEST(Table, StaleHandleIsRejected) {
    XgWidget widget = makeTable();
    destroyWidget(widget);
    int32_t rows = 0;
    CHECK_EQ(XgTable_AskRowCount(widget, &rows), XG_STALE_HANDLE);
}

XG_TEST(Table, CrossThreadAccessIsRejected) {
    XgWidget widget = makeTable();
    XgStatus observed = XG_OK;
    std::thread worker([widget, &observed]() {
        int32_t rows = 0;
        observed = XgTable_AskRowCount(widget, &rows);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
    destroyWidget(widget);
}

/* ── 四件套：默认绘制 ─────────────────────────────────────────────────── */

XG_TEST(Table, DefaultPaintEmitsGeometry) {
    XgWidget widget = makeTable();
    CHECK_EQ(loadGrid(widget), XG_OK);
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 240.0f, 80.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);
    XgRectF clip = XgRectF_Make(0.0f, 0.0f, 240.0f, 80.0f);
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &clip;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    CHECK_EQ(XgITable_DefaultPaint(widget, &ctx, nullptr), XG_OK);
    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 表头带 + 网格线 ⇒ 至少三条填充矩形命令 */
    CHECK(count >= 3u);
    XgArena_Destroy(arena);
    destroyWidget(widget);
}
