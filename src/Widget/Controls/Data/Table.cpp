/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Table.cpp
 *  模块:   widget（L7 控件与样式） / table（表格：行列、单元格、排序与选中区）
 *  职责:   表格控件的行列模型、单元格存取、排序意图、矩形选中区与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **单元格是表格的最小语义单位**（冻结头说明）：表格若只有"行"而没有
 *      "单元格"，就无法表达"选中一个单元格""按第 2 列排序"。故本实现以
 *      (row, column) 为寻址方式，寻址越界一律返回 `XG_RANGE`（不静默截断）。
 *      **选中区是矩形而非位图**（冻结头说明）：位图的空间开销随行列平方增长，
 *      且"选区"在表格里的语义本就是连续矩形。故以
 *      (rowFirst, rowLast, columnFirst, columnLast) 表达，"扩选"是 O(1) 的
 *      算术而不是集合运算。
 *
 *      **排序是表格自己的行为，不是数据层的**（冻结头说明）：内核不引入 MVC
 *      模型层，故排序只表达"按哪一列、升序还是降序"这一**意图**，实际重排
 *      由上层按单元格数据执行。本实现只记录意图并把它暴露给样式与朗读。
 *      **表头/行/单元格各有可访问角色**：表格本体取 TABLE，表头/行/单元格
 *      分别取 HEADER / ROW / CELL。由于影子只能挂在控件上，每个表头、每一
 *      行、每个单元格都对应一个子控件；选中态写在**单元格控件**上。
 *
 *      **默认绘制只画几何**：表头带 + 网格线 + 选区高亮。文本由上层经
 *      `XgWidget_SetHooks()` 绘制（字形批需要 L3 排版结果）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、render/paintcmd、render/paintsink、
 *          widget/a11y、widget/interaction、widget/style、widget/widget、
 *          widget/internal/interactionstate、widget/internal/tableimpl
 *  导出:   XgTable_SetRowCount、XgTable_AskRowCount、XgTable_AddColumn、
 *          XgTable_AskColumnCount、XgTable_SetCellText、XgTable_AskCellText、
 *          XgTable_SetColumnWidth、XgTable_AskColumnWidth、XgTable_Sort、
 *          XgTable_AskSort、XgTable_SetSelectionMode、XgTable_SelectRange、
 *          XgTable_ClearSelection、XgTable_AskSelection、XgITable_DefaultPaint、
 *          XgITable_AskCellWidget
 *  不变量: 行列数非负；单元格文本数恒等于 行数 × 列数；单元格控件数恒等于
 *          单元格文本数；选中区为空时 rowFirst > rowLast；当前列号在
 *          [-1, 列数-1] 内
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 表格控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  失败契约（E0 通则）：`XgITable_AskCellWidget` 的空句柄哨兵
 *                      写**下沉到成功路径** —— 解析失败与行列号越界不再写出参。
 *      2026-10-24  rev4  删掉零使用点的 `kColumnFlagFixed`（位 0 ＝ 不可重排）：
 *                      该位是**预留位** —— 当前版本**没有列重排导出**
 *                      （公共头 `XgTableColumnOpts::flags` 已注明「暂无行为效果」）
 *                      ⇒ 定义一个没人用的常量只会被 clang 的
 *                      `-Werror=unused-const-variable` 判红（入口② 第一层根因）
 *                      ⇒ 位布局的**唯一事实源**是公共头（冻结的 ABI 面）。
 *============================================================================*/
#include "Widget/Internal/Controls/Data/TableImpl.h"

#include "Widget/Internal/Controls/ResetRegistry.h"
#include <string.h>

#include <cmath>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/InteractionState.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷槽位数（表头/网格/高亮/底色）。
constexpr int32_t kBrushSlotCount = 4;

/// 控件自有 Arena 的配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB），
/// 否则第一次分配就被配额闸门挡下（XgArena 的块下限是 64 KiB）。
constexpr size_t kPaintArenaCapacity = 262144u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 行数上限（防止误用导致的巨量分配）。
constexpr int32_t kMaxRowCount = 1048576;

/// 列数上限（防止误用导致的巨量分配）。
constexpr int32_t kMaxColumnCount = 4096;

/// 列宽默认值（逻辑像素）。
constexpr float kDefaultColumnWidth = 100.0f;

/// 行高默认值（逻辑像素）。
constexpr float kDefaultRowHeight = 24.0f;

/// 表头带高度（逻辑像素）。
constexpr float kHeaderHeight = 20.0f;

/// 网格线宽度（逻辑像素）。
constexpr float kGridLineWidth = 1.0f;

/// 列标志位：不可排序。
constexpr uint32_t kColumnFlagNoSort = 0x0002u;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 一个表格列。
struct Column {
    std::string title;                              ///< 列标题
    float       width = kDefaultColumnWidth;         ///< 列宽
    float       minWidth = 0.0f;                    ///< 列最小宽（<= 0 = 不设下限）
    uint32_t    flags = 0u;                         ///< 列标志位
    XgWidget    header = XG_HANDLE_NULL;            ///< 表头控件（角色 HEADER）
};

/// 表格选中区（矩形；空区用 rowFirst > rowLast 表达）。
struct Selection {
    bool    valid = false;
    int32_t rowFirst = 0;
    int32_t rowLast = -1;
    int32_t columnFirst = 0;
    int32_t columnLast = -1;
};

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                        ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr, nullptr, nullptr}; ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                        ///< 画刷对应颜色
    bool hasColor[kBrushSlotCount] = {false, false, false, false};    ///< 颜色是否已记录
};

/// 表格控件状态（每个控件一份；由其亲和线程独占访问）。
struct TableState {
    XgWidget widget = XG_HANDLE_NULL;            ///< 控件句柄
    int32_t rows = 0;                            ///< 行数
    std::vector<Column> columns;                 ///< 列集合
    std::vector<std::vector<std::string>> cells; ///< 单元格文本（行 × 列）
    std::vector<XgWidget> rowWidgets;            ///< 行控件（角色 ROW）
    std::vector<std::vector<XgWidget>> cellWidgets; ///< 单元格控件（角色 CELL）
    int32_t sortColumn = -1;                     ///< 排序列号（-1 = 未排序）
    XgTableSortOrder sortOrder = XG_TABLE_SORT_NONE; ///< 排序方向
    XgTableSelectionMode mode = XG_TABLE_SELECTION_CELL; ///< 选中模式
    Selection selection;                         ///< 选中区
    BrushSet brushes;                            ///< 绘制用画刷
};

/// 表格状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
///
/// **状态按值存放**（不是指针）：`std::unordered_map` 的元素引用在插入/删除
/// 其它元素时**保持有效**，故取出的状态指针在整个调用期间有效；同时免去
/// 手工分配与释放（内核的一切分配走 XgMem/Arena，17 篇 §4）。
struct TableRegistry {
    ~TableRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex mutex;                                 ///< 保护 states
    std::unordered_map<XgHandle, TableState> states;   ///< 控件句柄 → 状态
};

TableRegistry& registry() {
    static TableRegistry reg;
    return reg;
}

/* ── 样式与画刷辅助 ───────────────────────────────────────────────────── */

/// 两个样式色是否相同。
bool sameColor(const XgStyleColor& a, const XgStyleColor& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

/// 分量钳位到 [0,1]。
float clamp01(float v) {
    if (!(v > 0.0f)) {
        return 0.0f;
    }
    if (v > 1.0f) {
        return 1.0f;
    }
    return v;
}

/// 归一化分量 → 8 位通道（四舍五入）。
uint8_t toChannel(float v) {
    return static_cast<uint8_t>(clamp01(v) * 255.0f + 0.5f);
}

/// 取样式默认色（该种类无此属性时用兜底色）。
XgStyleColor defaultColor(XgWidgetKind kind, XgStylePropId prop, const XgStyleColor& fallback) {
    XgStyleValue value;
    if (XgStyle_AskDefault(kind, prop, &value) == XG_OK && value.type == XG_STYLE_VALUE_COLOR) {
        return value.color;
    }
    return fallback;
}

/// 取（必要时重建）某绘制槽位的实色画刷。
XgStatus brushFor(BrushSet* set, int32_t slot, const XgStyleColor& color, const XgBrush** out) {
    if (set == nullptr || out == nullptr || slot < 0 || slot >= kBrushSlotCount) {
        return XG_BAD_PARAM;
    }
    if (set->arena == nullptr) {
        XgStatus st = XgArena_Create(kPaintArenaCapacity, &set->arena);
        if (st != XG_OK) {
            return st;
        }
    }
    if (set->brush[slot] != nullptr && set->hasColor[slot] && sameColor(set->color[slot], color)) {
        *out = set->brush[slot];
        return XG_OK;
    }
    XgColor solid = XgColor_FromRgba(toChannel(color.r), toChannel(color.g), toChannel(color.b),
                                     toChannel(color.a));
    XgBrush* brush = nullptr;
    XgStatus st = XgBrush_CreateSolid(set->arena, &solid, &brush);
    if (st != XG_OK) {
        return st;
    }
    set->brush[slot] = brush;
    set->color[slot] = color;
    set->hasColor[slot] = true;
    *out = brush;
    return XG_OK;
}

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
XgStatus checkTable(XgWidget w, XgWidgetKind* kind) {
    if (w == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgWidget_AskKind(w, kind);
    if (st == XG_WRONG_PARTITION) {
        return XG_BAD_PARAM;  /* 不是控件句柄（分区不符）⇒ 视作无效句柄 */
    }
    if (st != XG_OK) {
        return st;
    }
    if (*kind != XG_WIDGET_KIND_TABLE) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupTable(XgWidget w, TableState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTable(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    TableRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(TableRegistry& reg) {
    if (reg.states.size() <= kPurgeThreshold) {
        return;
    }
    for (auto it = reg.states.begin(); it != reg.states.end(); ) {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        if (XgWidget_AskState(it->first, &state) == XG_STALE_HANDLE) {
            XgArena_Destroy(it->second.brushes.arena);
            it = reg.states.erase(it);
        } else {
            ++it;
        }
    }
}

/// 注册控件的可访问影子（幂等；应用已显式指定角色时不覆盖）。
void ensureSemantics(XgWidget w) {
    XgStatus st = XgA11y_Register(w, XG_ROLE_TABLE_DEFAULT);
    (void)st;
}

/// 取（必要时创建）控件状态。
XgStatus acquireTable(XgWidget w, TableState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkTable(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    TableRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        TableState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, TableState** out) {
    bool created = false;
    XgStatus st = acquireTable(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/// 销毁控件（立即销毁优先；派发栈/绘制期内退化为延迟销毁）。
void destroyWidget(XgWidget w) {
    if (w == XG_HANDLE_NULL) {
        return;
    }
    if (XgWidget_DestroyNow(w) != XG_OK) {
        (void)XgWidget_RequestDestroy(w);
    }
}

/// 为表格部件创建一个可访问影子控件。
///
/// @param[in]  parent 父控件（表格 / 行）。
/// @param[in]  kind   控件种类（与所属部件一致）。
/// @param[in]  role   可访问角色（HEADER / ROW / CELL）。
/// @param[in]  name   可访问名（可为空）。
/// @param[out] out    新建控件句柄（失败时不写）。
XgStatus createShadowWidget(XgWidget parent, XgWidgetKind kind, XgA11yRole role,
                            const char* name, XgWidget* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = XG_HANDLE_NULL;
    XgWidget item = XG_HANDLE_NULL;
    XgStatus st = XgWidget_Create(kind, parent, &item);
    if (st != XG_OK) {
        return st;
    }
    st = XgA11y_Register(item, role);
    if (st != XG_OK && st != XG_A11Y_ROLE_LOCKED) {
        destroyWidget(item);
        return st;
    }
    if (name != nullptr) {
        st = XgA11y_SetName(item, name);
        if (st != XG_OK && st != XG_A11Y_NOT_REGISTERED) {
            destroyWidget(item);
            return st;
        }
    }
    *out = item;
    return XG_OK;
}

/// 为一行创建行控件与该行的单元格控件。
XgStatus createRowWidgets(TableState* state, int32_t row) {
    XgWidget rowWidget = XG_HANDLE_NULL;
    XgStatus st = createShadowWidget(state->widget, XG_WIDGET_KIND_TABLE, XG_A11Y_ROLE_ROW,
                                     nullptr, &rowWidget);
    if (st != XG_OK) {
        return st;
    }
    std::vector<XgWidget> cells;
    cells.reserve(state->columns.size());
    for (size_t c = 0u; c < state->columns.size(); ++c) {
        XgWidget cell = XG_HANDLE_NULL;
        st = createShadowWidget(rowWidget, XG_WIDGET_KIND_TABLE, XG_A11Y_ROLE_CELL, nullptr, &cell);
        if (st != XG_OK) {
            for (XgWidget made : cells) {
                destroyWidget(made);
            }
            destroyWidget(rowWidget);
            return st;
        }
        cells.push_back(cell);
    }
    state->rowWidgets[static_cast<size_t>(row)] = rowWidget;
    state->cellWidgets[static_cast<size_t>(row)] = cells;
    return XG_OK;
}

/// 同步选中区到单元格控件（写 SELECTED 位）。
void applySelection(TableState* state) {
    for (int32_t r = 0; r < state->rows; ++r) {
        for (size_t c = 0u; c < state->cellWidgets[static_cast<size_t>(r)].size(); ++c) {
            bool on = false;
            if (state->selection.valid) {
                const int32_t column = static_cast<int32_t>(c);
                on = (r >= state->selection.rowFirst && r <= state->selection.rowLast
                      && column >= state->selection.columnFirst
                      && column <= state->selection.columnLast);
            }
            (void)xgui::widget::InteractionSetSelected(
                state->cellWidgets[static_cast<size_t>(r)][c], on);
        }
    }
}

/// 逻辑像素矩形 → 设备像素矩形（按缩放折算；边界取整）。
XgRectI toDeviceRect(const XgRectF& local, float scale) {
    const float s = (scale > 0.0f) ? scale : 1.0f;
    const float x0 = std::floor(local.origin.x * s);
    const float y0 = std::floor(local.origin.y * s);
    const float x1 = std::ceil((local.origin.x + local.size.width) * s);
    const float y1 = std::ceil((local.origin.y + local.size.height) * s);
    return XgRectI_Make(static_cast<int32_t>(x0), static_cast<int32_t>(y0),
                         static_cast<int32_t>(x1 - x0), static_cast<int32_t>(y1 - y0));
}

/// 发射一条填充矩形命令（设备空间）。
XgStatus emitFillRect(XgPaintCtx* ctx, const XgRectF& local, const XgBrush* brush) {
    if (ctx == nullptr || ctx->cmdSink == nullptr) {
        return XG_BAD_PARAM;
    }
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = toDeviceRect(local, ctx->scale);
    cmd.payload.fillRect.brush = brush;
    return XgPaintSink_Emit(static_cast<XgPaintSink*>(ctx->cmdSink), &cmd);
}

}  // namespace

extern "C" {

/* ── 冻结的十四个公开导出 ─────────────────────────────────────────────── */

XgStatus XgTable_SetRowCount(XgTable table, int32_t rows) {
    if (rows < 0) {
        return XG_BAD_PARAM;
    }
    if (rows > kMaxRowCount) {
        return XG_RANGE;
    }
    TableState* state = nullptr;
    XgStatus st = acquireWithSemantics(table, &state);
    if (st != XG_OK) {
        return st;
    }
    if (rows == state->rows) {
        return XG_OK;
    }
    if (rows < state->rows) {
        /* 行数减少 ⇒ 丢弃越界行（含其行控件与单元格控件） */
        for (int32_t r = rows; r < state->rows; ++r) {
            destroyWidget(state->rowWidgets[static_cast<size_t>(r)]);
        }
        state->rowWidgets.resize(static_cast<size_t>(rows));
        state->cellWidgets.resize(static_cast<size_t>(rows));
        state->cells.resize(static_cast<size_t>(rows));
    } else {
        /* 行数增加 ⇒ 产生空单元格与对应的行/单元格控件 */
        while (static_cast<int32_t>(state->rowWidgets.size()) < rows) {
            state->rowWidgets.push_back(XG_HANDLE_NULL);
            state->cellWidgets.push_back(std::vector<XgWidget>());
            state->cells.push_back(std::vector<std::string>());
        }
        for (int32_t r = state->rows; r < rows; ++r) {
            std::vector<std::string> row;
            row.reserve(state->columns.size());
            for (size_t c = 0u; c < state->columns.size(); ++c) {
                row.push_back(std::string());
            }
            state->cells[static_cast<size_t>(r)] = row;
            st = createRowWidgets(state, r);
            if (st != XG_OK) {
                return st;
            }
        }
    }
    state->rows = rows;
    /* 选区越界则收敛（收缩到新行数；首行越界则清空） */
    if (state->selection.valid) {
        if (state->selection.rowFirst >= rows) {
            state->selection = Selection();
        } else if (state->selection.rowLast >= rows) {
            state->selection.rowLast = rows - 1;
        }
    }
    applySelection(state);
    (void)XgWidget_QueueRepaint(table);
    return XG_OK;
}

XgStatus XgTable_AskRowCount(XgTable table, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TableState* state = nullptr;
    XgStatus st = lookupTable(table, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->rows : 0;
    return XG_OK;
}

XgStatus XgTable_AddColumn(XgTable table, const XgTableColumnOpts* spec, int32_t* outIndex) {
    if (spec == nullptr || outIndex == nullptr) {
        return XG_BAD_PARAM;
    }
    if (spec->structSize != static_cast<int32_t>(sizeof(XgTableColumnOpts))) {
        return XG_BAD_PARAM;
    }
    if (!(spec->width >= 0.0f) || !(spec->minWidth >= 0.0f)) {
        return XG_BAD_PARAM;
    }
    TableState* state = nullptr;
    XgStatus st = acquireWithSemantics(table, &state);
    if (st != XG_OK) {
        return st;
    }
    if (static_cast<int32_t>(state->columns.size()) >= kMaxColumnCount) {
        return XG_RANGE;
    }
    Column column;
    column.title = (spec->title != nullptr) ? std::string(spec->title) : std::string();
    column.width = (spec->width > 0.0f) ? spec->width : kDefaultColumnWidth;
    column.minWidth = (spec->minWidth > 0.0f) ? spec->minWidth : 0.0f;
    column.flags = spec->flags;
    st = createShadowWidget(table, XG_WIDGET_KIND_TABLE, XG_A11Y_ROLE_HEADER,
                            column.title.c_str(), &column.header);
    if (st != XG_OK) {
        return st;
    }
    state->columns.push_back(column);
    /* 已有各行补上本列的单元格（文本为空）与单元格控件 */
    for (int32_t r = 0; r < state->rows; ++r) {
        state->cells[static_cast<size_t>(r)].push_back(std::string());
        XgWidget cell = XG_HANDLE_NULL;
        st = createShadowWidget(state->rowWidgets[static_cast<size_t>(r)], XG_WIDGET_KIND_TABLE,
                                XG_A11Y_ROLE_CELL, nullptr, &cell);
        if (st != XG_OK) {
            return st;
        }
        state->cellWidgets[static_cast<size_t>(r)].push_back(cell);
    }
    *outIndex = static_cast<int32_t>(state->columns.size()) - 1;
    (void)XgWidget_QueueRepaint(table);
    return XG_OK;
}

XgStatus XgTable_AskColumnCount(XgTable table, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TableState* state = nullptr;
    XgStatus st = lookupTable(table, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? static_cast<int32_t>(state->columns.size()) : 0;
    return XG_OK;
}

XgStatus XgTable_SetCellText(XgTable table, int32_t row, int32_t column, const char* text) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    TableState* state = nullptr;
    XgStatus st = acquireWithSemantics(table, &state);
    if (st != XG_OK) {
        return st;
    }
    if (row < 0 || row >= state->rows) {
        return XG_RANGE;
    }
    if (column < 0 || column >= static_cast<int32_t>(state->columns.size())) {
        return XG_RANGE;
    }
    state->cells[static_cast<size_t>(row)][static_cast<size_t>(column)] = std::string(text);
    /* 可访问名跟随单元格文本 */
    (void)XgA11y_SetName(state->cellWidgets[static_cast<size_t>(row)][static_cast<size_t>(column)],
                         text);
    (void)XgWidget_QueueRepaint(table);
    return XG_OK;
}

XgStatus XgTable_AskCellText(XgTable table, int32_t row, int32_t column, const char** out,
                             int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TableState* state = nullptr;
    XgStatus st = lookupTable(table, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || row < 0 || row >= state->rows) {
        return XG_RANGE;
    }
    if (column < 0 || column >= static_cast<int32_t>(state->columns.size())) {
        return XG_RANGE;
    }
    const std::string& text = state->cells[static_cast<size_t>(row)][static_cast<size_t>(column)];
    *out = text.c_str();
    if (len != nullptr) {
        *len = static_cast<int32_t>(text.size());
    }
    return XG_OK;
}

XgStatus XgTable_SetColumnWidth(XgTable table, int32_t column, float width) {
    if (!(width >= 0.0f)) {
        return XG_BAD_PARAM;
    }
    TableState* state = nullptr;
    XgStatus st = acquireWithSemantics(table, &state);
    if (st != XG_OK) {
        return st;
    }
    if (column < 0 || column >= static_cast<int32_t>(state->columns.size())) {
        return XG_RANGE;
    }
    Column& col = state->columns[static_cast<size_t>(column)];
    float effective = width;
    if (col.minWidth > 0.0f && effective < col.minWidth) {
        effective = col.minWidth;  /* 小于最小宽时按最小宽处理（不返回错误） */
    }
    col.width = effective;
    (void)XgWidget_QueueRepaint(table);
    return XG_OK;
}

XgStatus XgTable_AskColumnWidth(XgTable table, int32_t column, float* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TableState* state = nullptr;
    XgStatus st = lookupTable(table, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || column < 0 || column >= static_cast<int32_t>(state->columns.size())) {
        return XG_RANGE;
    }
    *out = state->columns[static_cast<size_t>(column)].width;
    return XG_OK;
}

XgStatus XgTable_Sort(XgTable table, int32_t column, XgTableSortOrder order) {
    if (order != XG_TABLE_SORT_NONE && order != XG_TABLE_SORT_ASCENDING
        && order != XG_TABLE_SORT_DESCENDING) {
        return XG_BAD_PARAM;
    }
    TableState* state = nullptr;
    XgStatus st = acquireWithSemantics(table, &state);
    if (st != XG_OK) {
        return st;
    }
    if (column < 0 || column >= static_cast<int32_t>(state->columns.size())) {
        return XG_RANGE;
    }
    const Column& col = state->columns[static_cast<size_t>(column)];
    if (order != XG_TABLE_SORT_NONE && (col.flags & kColumnFlagNoSort) != 0u) {
        return XG_READONLY;  /* 该列标记为不可排序 */
    }
    if (order == XG_TABLE_SORT_NONE) {
        state->sortColumn = -1;
        state->sortOrder = XG_TABLE_SORT_NONE;
    } else {
        state->sortColumn = column;
        state->sortOrder = order;
    }
    (void)XgWidget_QueueRepaint(table);
    return XG_OK;
}

XgStatus XgTable_AskSort(XgTable table, int32_t* outColumn, XgTableSortOrder* outOrder) {
    if (outColumn == nullptr || outOrder == nullptr) {
        return XG_BAD_PARAM;
    }
    TableState* state = nullptr;
    XgStatus st = lookupTable(table, &state);
    if (st != XG_OK) {
        return st;
    }
    *outColumn = (state != nullptr) ? state->sortColumn : -1;
    *outOrder = (state != nullptr) ? state->sortOrder : XG_TABLE_SORT_NONE;
    return XG_OK;
}

XgStatus XgTable_SetSelectionMode(XgTable table, XgTableSelectionMode mode) {
    if (mode != XG_TABLE_SELECTION_NONE && mode != XG_TABLE_SELECTION_CELL
        && mode != XG_TABLE_SELECTION_ROW && mode != XG_TABLE_SELECTION_COLUMN
        && mode != XG_TABLE_SELECTION_BLOCK) {
        return XG_BAD_PARAM;
    }
    TableState* state = nullptr;
    XgStatus st = acquireWithSemantics(table, &state);
    if (st != XG_OK) {
        return st;
    }
    state->mode = mode;
    if (mode == XG_TABLE_SELECTION_NONE) {
        state->selection = Selection();
    }
    applySelection(state);
    (void)XgWidget_QueueRepaint(table);
    return XG_OK;
}

XgStatus XgTable_SelectRange(XgTable table, int32_t rowFirst, int32_t columnFirst, int32_t rowLast,
                              int32_t columnLast) {
    TableState* state = nullptr;
    XgStatus st = acquireWithSemantics(table, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state->mode == XG_TABLE_SELECTION_NONE) {
        return XG_READONLY;  /* 选中模式为 NONE（只读展示） */
    }
    if (rowFirst < 0 || rowFirst >= state->rows) {
        return XG_RANGE;
    }
    if (columnFirst < 0 || columnFirst >= static_cast<int32_t>(state->columns.size())) {
        return XG_RANGE;
    }
    if (rowLast < rowFirst || columnLast < columnFirst) {
        state->selection = Selection();  /* 末位小于首位 ⇒ 清空选区 */
        applySelection(state);
        (void)XgWidget_QueueRepaint(table);
        return XG_OK;
    }
    if (rowLast >= state->rows) {
        return XG_RANGE;
    }
    if (columnLast >= static_cast<int32_t>(state->columns.size())) {
        return XG_RANGE;
    }
    Selection selection;
    selection.valid = true;
    selection.rowFirst = rowFirst;
    selection.rowLast = rowLast;
    if (state->mode == XG_TABLE_SELECTION_ROW) {
        selection.columnFirst = 0;
        selection.columnLast = static_cast<int32_t>(state->columns.size()) - 1;
    } else if (state->mode == XG_TABLE_SELECTION_COLUMN) {
        selection.rowFirst = 0;
        selection.rowLast = state->rows - 1;
        selection.columnFirst = columnFirst;
        selection.columnLast = columnLast;
    } else {
        selection.columnFirst = columnFirst;
        selection.columnLast = columnLast;
    }
    state->selection = selection;
    applySelection(state);
    (void)XgWidget_QueueRepaint(table);
    return XG_OK;
}

XgStatus XgTable_ClearSelection(XgTable table) {
    TableState* state = nullptr;
    XgStatus st = acquireWithSemantics(table, &state);
    if (st != XG_OK) {
        return st;
    }
    state->selection = Selection();
    applySelection(state);
    (void)XgWidget_QueueRepaint(table);
    return XG_OK;
}

XgStatus XgTable_AskSelection(XgTable table, XgTableSelection* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    TableState* state = nullptr;
    XgStatus st = lookupTable(table, &state);
    if (st != XG_OK) {
        return st;
    }
    out->structSize = static_cast<int32_t>(sizeof(XgTableSelection));
    out->valid = false;
    out->rowFirst = 0;
    out->rowLast = -1;
    out->columnFirst = 0;
    out->columnLast = -1;
    if (state != nullptr && state->selection.valid) {
        out->valid = true;
        out->rowFirst = state->selection.rowFirst;
        out->rowLast = state->selection.rowLast;
        out->columnFirst = state->selection.columnFirst;
        out->columnLast = state->selection.columnLast;
    }
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgITable_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    TableState* state = nullptr;
    XgStatus st = lookupTable(w, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr) {
        return XG_OK;  /* 表头/行/单元格控件：只承载无障碍语义，不画任何东西 */
    }
    if (ctx->cmdSink == nullptr) {
        return XG_OK;
    }
    XgRectF bounds;
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f
        || bounds.size.height <= 0.0f) {
        return XG_OK;  /* 未完成布局：没有可画的矩形 */
    }

    const XgStyleColor gridColor = defaultColor(XG_WIDGET_KIND_TABLE, XG_STYLE_PROP_BORDER,
                                                XgStyleColor{0.35f, 0.35f, 0.35f, 1.0f});
    const XgStyleColor selectColor = defaultColor(XG_WIDGET_KIND_TABLE, XG_STYLE_PROP_COLOR,
                                                  XgStyleColor{0.25f, 0.45f, 0.75f, 1.0f});
    const XgBrush* gridBrush = nullptr;
    st = brushFor(&state->brushes, 0, gridColor, &gridBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* selectBrush = nullptr;
    st = brushFor(&state->brushes, 1, selectColor, &selectBrush);
    if (st != XG_OK) {
        return st;
    }

    /* 选区高亮（先画，随后网格线压在上面） */
    if (state->selection.valid) {
        const int32_t columnCount = static_cast<int32_t>(state->columns.size());
        float x = 0.0f;
        for (int32_t c = 0; c < state->selection.columnFirst && c < columnCount; ++c) {
            x += state->columns[static_cast<size_t>(c)].width;
        }
        float width = 0.0f;
        for (int32_t c = state->selection.columnFirst;
             c <= state->selection.columnLast && c < columnCount; ++c) {
            width += state->columns[static_cast<size_t>(c)].width;
        }
        const float y = kHeaderHeight + static_cast<float>(state->selection.rowFirst) * kDefaultRowHeight;
        const float height = static_cast<float>(state->selection.rowLast - state->selection.rowFirst + 1)
                             * kDefaultRowHeight;
        XgRectF highlight;
        highlight.origin.x = x;
        highlight.origin.y = y;
        highlight.size.width = width;
        highlight.size.height = height;
        st = emitFillRect(ctx, highlight, selectBrush);
        if (st != XG_OK) {
            return st;
        }
    }

    /* 表头带 */
    XgRectF header;
    header.origin.x = 0.0f;
    header.origin.y = 0.0f;
    header.size.width = bounds.size.width;
    header.size.height = kHeaderHeight;
    st = emitFillRect(ctx, header, gridBrush);
    if (st != XG_OK) {
        return st;
    }

    /* 网格线：竖线（列边界）+ 横线（行边界） */
    float x = 0.0f;
    for (const Column& column : state->columns) {
        x += column.width;
        if (x > bounds.size.width) {
            break;
        }
        XgRectF vertical;
        vertical.origin.x = x - kGridLineWidth;
        vertical.origin.y = 0.0f;
        vertical.size.width = kGridLineWidth;
        vertical.size.height = bounds.size.height;
        st = emitFillRect(ctx, vertical, gridBrush);
        if (st != XG_OK) {
            return st;
        }
    }
    for (int32_t r = 0; r <= state->rows; ++r) {
        const float y = kHeaderHeight + static_cast<float>(r) * kDefaultRowHeight;
        if (y > bounds.size.height) {
            break;
        }
        XgRectF horizontal;
        horizontal.origin.x = 0.0f;
        horizontal.origin.y = y - kGridLineWidth;
        horizontal.size.width = bounds.size.width;
        horizontal.size.height = kGridLineWidth;
        st = emitFillRect(ctx, horizontal, gridBrush);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

XgStatus XgITable_AskCellWidget(XgTable table, int32_t row, int32_t column, XgWidget* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败路径不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则；内部头
     *   `TableImpl.h` 的 `@param[out] out 单元格控件句柄（失败时不写）`）：
     *   解析失败与行列号越界两条出口都不得先写空句柄 ⇒ 哨兵写只在**成功路径**。 */
    TableState* state = nullptr;
    XgStatus st = lookupTable(table, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || row < 0 || row >= state->rows) {
        return XG_RANGE;
    }
    if (column < 0 || column >= static_cast<int32_t>(state->columns.size())) {
        return XG_RANGE;
    }
    *out = state->cellWidgets[static_cast<size_t>(row)][static_cast<size_t>(column)];
    return XG_OK;
}

}  // extern "C"

/* ── 注册表清扫（退出时由 L7 关闭流程调用） ──────────────────────────── */

XgStatus XgITable_ResetRegistry(void) {
    TableRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : reg.states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    reg.states.clear();
    return XG_OK;
}

/* ── 注册表的兜底清扫（进程退出时） ──────────────────────────────────────
 *
 * ⚠ **不能在这里调用本控件的 ResetRegistry**：那会经 registry() 重新取到
 *   **正在析构**的静态对象 ⇒ 未定义行为。静态析构与清扫必须是同一件事。
 */
TableRegistry::~TableRegistry() {
    /* 状态**按值**存放（map 析构自动释放其成员）⇒ 只须显式销毁其画刷
     * Arena（arena 是裸指针，不会随状态析构而释放）。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second.brushes.arena);
    }
    states.clear();
}
