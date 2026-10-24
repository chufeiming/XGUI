/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Table.h
 *  模块:   widget（L7 控件与样式） / table（表格：行列、单元格、排序与选中区）
 *  职责:   表格控件的行列规模、单元格存取、列宽、排序与矩形选中区
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **单元格是表格的最小语义单位**（09 篇 §2.1）：表格若只有"行"而没有
 *      "单元格"，就无法表达"选中一个单元格""这一格是只读""按第 2 列排序"——
 *      这些正是表格控件区别于列表控件的全部意义。故本头以 (row, column) 为
 *      寻址方式（而非泛型属性包），并把选中区建模为矩形而非散点集。
 *      选中区是矩形而非位图：位图（每格一位）的空间开销随行列平方增长，
 *      且"选区"在表格里的语义本就是连续矩形（Ctrl 扩选、Shift 扩选都保持
 *      矩形）。以 (rowFirst, rowLast, columnFirst, columnLast) 表达，既省空间
 *      又让"扩选"是 O(1) 的算术而不是集合运算。
 *
 *      **排序是表格自己的行为，不是数据层的**：内核不引入 MVC 模型层
 *      （00 篇 §3.1 的纪律：机制进核心，语义交上层），故排序只表达"按哪一列、
 *      升序还是降序"这一意图，实际重排由上层提供的单元格数据决定。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（选区变化驱动
 *      XG_STATE_SELECTED）、默认绘制（kind 默认实现，可经 XgWidget_SetHooks
 *      覆盖）、a11y 角色（表格本体 GROUP；表头/行/单元格分别 HEADER/ROW/CELL）、
 *      样式属性（经 XgStyle_AskDefault 按 kind 取默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgTable、XgTableSortOrder、XgTableSelectionMode、XgTableColumnOpts、
 *          XgTableSelection、XG_ROLE_TABLE_DEFAULT、XgTable_*
 *  不变量: 行列数非负；选中区为空时 rowFirst > rowLast；单元格寻址越界一律
 *          返回 XG_RANGE（不静默截断）
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *      2026-10-20  rev2  负责人冻结 E2-4 头；默认 a11y 角色改取 TABLE
 *      2026-10-23  rev3  「说明」4→3 段：合并「单元格是最小语义单位」与「选中区是矩形而非位图」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *============================================================================*/
#ifndef XGUI_WIDGET_TABLE_H
#define XGUI_WIDGET_TABLE_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 表格控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：表格**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_TABLE, parent, &w)` 创建后直接当作 `XgTable`
/// 使用。不另设一套创建路径。
typedef XgHandle XgTable;

/// 表格控件的默认可访问角色 [STABLE]
///
/// 表格本体取 TABLE；其内部的表头、行、单元格分别取 HEADER / ROW / CELL。
#define XG_ROLE_TABLE_DEFAULT XG_A11Y_ROLE_TABLE

/// 表格排序方向（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgTableSortOrder {
    XG_TABLE_SORT_NONE       = 0,  ///< 未排序（按数据自然序）
    XG_TABLE_SORT_ASCENDING  = 1,  ///< 升序
    XG_TABLE_SORT_DESCENDING = 2   ///< 降序
} XgTableSortOrder;

/// 表格选中模式（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgTableSelectionMode {
    XG_TABLE_SELECTION_NONE   = 0,  ///< 不可选（只读展示）
    XG_TABLE_SELECTION_CELL   = 1,  ///< 单元格可选
    XG_TABLE_SELECTION_ROW    = 2,  ///< 整行可选
    XG_TABLE_SELECTION_COLUMN = 3,  ///< 整列可选
    XG_TABLE_SELECTION_BLOCK  = 4   ///< 矩形块可选（行 × 列）
} XgTableSelectionMode;

/// 列描述（版本化选项结构）[STABLE]
///
/// 以 `structSize` 打头：将来追加字段时，按旧头编译的调用方会被**大声拒绝**
/// （读取侧据 structSize 以 XG_BAD_PARAM 拒收），而不是静默越界读。
typedef struct XgTableColumnOpts {
    int32_t   structSize;  ///< **必须** = sizeof(XgTableColumnOpts)（向前兼容守卫）
    const char* title;     ///< 列标题（UTF-8；NUL 结尾；调用方保证调用期间有效）
    float     width;       ///< 列宽（逻辑像素；<= 0 表示用默认宽）
    float     minWidth;    ///< 列最小宽（逻辑像素；<= 0 表示不设下限）
    uint32_t  flags;       ///< 列标志位（位 1 = 不可排序【已实现】；位 0 = 不可重排【**预留位**：当前版本没有列重排导出 ⇒ 暂无行为效果，待该能力落地时生效】）
} XgTableColumnOpts;

/// 表格选中区（矩形；空区用 rowFirst > rowLast 表达）[STABLE]
typedef struct XgTableSelection {
    int32_t structSize;  ///< 结构大小（向前兼容守卫）
    int32_t rowFirst;    ///< 首行行号（含）
    int32_t rowLast;     ///< 末行行号（含；小于 rowFirst 表示空选区）
    int32_t columnFirst; ///< 首列列号（含）
    int32_t columnLast;  ///< 末列列号（含；小于 columnFirst 表示空选区）
    bool    valid;       ///< 是否有选区（false 时其余字段无意义）
} XgTableSelection;

/**
 * @brief 设置行数。[STABLE]
 * @param[in] table 表格控件句柄。
 * @param[in] rows  行数（>= 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table 无效或 rows 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 行数减少会丢弃越界单元格的内容；行数增加产生空单元格。
 * @see XgTable_AskRowCount()
 */
XgStatus XgTable_SetRowCount(XgTable table, int32_t rows);

/**
 * @brief 查询行数。[STABLE]
 * @param[in]  table 表格控件句柄。
 * @param[out] out   行数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTable_SetRowCount()
 */
XgStatus XgTable_AskRowCount(XgTable table, int32_t* out);

/**
 * @brief 追加一列。[STABLE]
 * @param[in]  table    表格控件句柄。
 * @param[in]  spec     列描述（structSize 必须与本头一致）。
 * @param[out] outIndex 新列的列号（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table/spec/outIndex 无效，或 spec->structSize 不符。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 追加列不改变已有列号；删除列会整体前移后续列号。
 * @see XgTable_SetColumnWidth()
 */
XgStatus XgTable_AddColumn(XgTable table, const XgTableColumnOpts* spec, int32_t* outIndex);

/**
 * @brief 查询列数。[STABLE]
 * @param[in]  table 表格控件句柄。
 * @param[out] out   列数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTable_AddColumn()
 */
XgStatus XgTable_AskColumnCount(XgTable table, int32_t* out);

/**
 * @brief 写入单元格文本。[STABLE]
 * @param[in] table  表格控件句柄。
 * @param[in] row    行号（0 .. 行数-1）。
 * @param[in] column 列号（0 .. 列数-1）。
 * @param[in] text   文本（UTF-8；NUL 结尾；调用方保证调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       行号或列号越界（不静默截断）。
 * @see XgTable_AskCellText()
 */
XgStatus XgTable_SetCellText(XgTable table, int32_t row, int32_t column, const char* text);

/**
 * @brief 读取单元格文本。[STABLE]
 * @param[in]  table  表格控件句柄。
 * @param[in]  row    行号（0 .. 行数-1）。
 * @param[in]  column 列号（0 .. 列数-1）。
 * @param[out] out    单元格文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len    文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       行号或列号越界。
 * @note 空单元格返回空串（长度 0），不返回错误。
 * @see XgTable_SetCellText()
 */
XgStatus XgTable_AskCellText(XgTable table, int32_t row, int32_t column,
                             const char** out, int32_t* len);

/**
 * @brief 设置列宽。[STABLE]
 * @param[in] table  表格控件句柄。
 * @param[in] column 列号（0 .. 列数-1）。
 * @param[in] width  列宽（逻辑像素；< 0 非法）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table 无效或 width 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       列号越界。
 * @note 列宽小于该列最小宽时按最小宽处理（不返回错误）。
 * @see XgTable_AskColumnWidth()
 */
XgStatus XgTable_SetColumnWidth(XgTable table, int32_t column, float width);

/**
 * @brief 查询列宽。[STABLE]
 * @param[in]  table  表格控件句柄。
 * @param[in]  column 列号（0 .. 列数-1）。
 * @param[out] out    列宽（逻辑像素；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       列号越界。
 * @see XgTable_SetColumnWidth()
 */
XgStatus XgTable_AskColumnWidth(XgTable table, int32_t column, float* out);

/**
 * @brief 设置排序意图。[STABLE]
 * @param[in] table  表格控件句柄。
 * @param[in] column 排序列号（0 .. 列数-1）。
 * @param[in] order  排序方向。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table 无效或 order 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       列号越界。
 * @retval XG_READONLY    该列标记为不可排序。
 * @note 排序**意图**由内核记录；实际重排由上层按单元格数据执行。
 * @see XgTable_AskSort()
 */
XgStatus XgTable_Sort(XgTable table, int32_t column, XgTableSortOrder order);

/**
 * @brief 查询排序意图。[STABLE]
 * @param[in]  table    表格控件句柄。
 * @param[out] outColumn 排序列号（失败时不写；未排序时为 -1）。
 * @param[out] outOrder  排序方向（失败时不写；未排序时为 XG_TABLE_SORT_NONE）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table 无效，或 outColumn/outOrder 至少一个为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTable_Sort()
 */
XgStatus XgTable_AskSort(XgTable table, int32_t* outColumn, XgTableSortOrder* outOrder);

/**
 * @brief 设置选中模式。[STABLE]
 * @param[in] table 表格控件句柄。
 * @param[in] mode  选中模式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table 无效或 mode 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 切到 XG_TABLE_SELECTION_NONE 会清空现有选区。
 * @see XgTable_SelectRange()
 */
XgStatus XgTable_SetSelectionMode(XgTable table, XgTableSelectionMode mode);

/**
 * @brief 选中一个矩形区域。[STABLE]
 * @param[in] table    表格控件句柄。
 * @param[in] rowFirst 首行行号（含）。
 * @param[in] columnFirst 首列列号（含）。
 * @param[in] rowLast 末行行号（含；小于 rowFirst 表示清空选区）。
 * @param[in] columnLast 末列列号（含；小于 columnFirst 表示清空选区）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       行号或列号越界。
 * @retval XG_READONLY    选中模式为 XG_TABLE_SELECTION_NONE。
 * @note 选区驱动 XG_STATE_SELECTED；模式为 ROW/COLUMN 时按整行/整列取并集。
 * @see XgTable_ClearSelection()
 */
XgStatus XgTable_SelectRange(XgTable table, int32_t rowFirst, int32_t columnFirst,
                              int32_t rowLast, int32_t columnLast);

/**
 * @brief 清空选区。[STABLE]
 * @param[in] table 表格控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 幂等：已无选区时返回 XG_OK。
 * @see XgTable_SelectRange()
 */
XgStatus XgTable_ClearSelection(XgTable table);

/**
 * @brief 查询选区。[STABLE]
 * @param[in]  table 表格控件句柄。
 * @param[out] out   选区快照（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   table 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 无选区时 out->valid 为 false，其余字段无意义。
 * @see XgTable_SelectRange()
 */
XgStatus XgTable_AskSelection(XgTable table, XgTableSelection* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_TABLE_H */
