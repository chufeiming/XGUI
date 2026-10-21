/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   DataView.h
 *  模块:   widget（L7 控件与样式） / dataview（数据视图控件：表格/卡片投影与单元格取文）
 *  职责:   数据视图控件的数据源绑定、呈现形态、列定义与单元格取文
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **`View.h` 与本头是"数据源"与"显示"的两件事，名字相近但职责相反**：
 *      `XgView`（Widget/View.h）是**数据源 + 行委托**——它按索引产出一个
 *      行节点，并管住虚拟化窗口、节点回收与复用池（09 篇 §8.1）；本头的
 *      `XgDataView` 是**把数据画成表格/卡片的控件**——它决定数据以什么形态
 *      呈现（网格还是卡片）、有哪些列、每格写什么字。故 DataView **消费**
 *      一个 View，而不是取代它：虚拟化、节点回收、委托工厂一律经 `XgView_*`
 *      走，本头不重复实现。
 *
 *      **列与单元格文本是"呈现层的事实"，因此由本头持有**：数据源只回答
 *      "第 i 行是什么"，不回答"第 i 行第 j 列显示成什么样"。列标题、列宽与
 *      单元格取文都属于投影，必须与数据源解耦——同一个数据源要在表格视图与
 *      卡片视图里各画一次。
 *
 *      **角色在创建后不可变，故网格与卡片的 a11y 角色不同**：本头默认取
 *      `XG_A11Y_ROLE_TABLE`；若宿主以卡片形态呈现，应在控件**可见之前**
 *      调 `XgA11y_Register()` 改注册为 GROUP（角色不可后改，见 A11y.h）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/view、widget/widget
 *          （仅允许向下依赖）
 *  导出:   XgDataView、XG_ROLE_DATAVIEW_DEFAULT、XgDataViewPresentation、
 *          XgDataViewColumnOpts、XgDataViewCellFn、XgDataView_*
 *  不变量: 列数非负；列索引落在 [0, 列数)；数据源至多一个且恒有效
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：数据视图值模型骨架）
 *      2026-10-21  rev2  追加呈现形态、列定义与单元格取文回调（补齐呈现层）
 *============================================================================*/
#ifndef XGUI_WIDGET_DATAVIEW_H
#define XGUI_WIDGET_DATAVIEW_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/View.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 数据视图控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：由 `XgWidget_Create(XG_WIDGET_KIND_VIEW, parent, &w)`
/// 创建后直接当作 `XgDataView` 使用。不另设一套创建路径。
typedef XgHandle XgDataView;

/// 数据视图控件的默认可访问角色 [STABLE]
#define XG_ROLE_DATAVIEW_DEFAULT XG_A11Y_ROLE_TABLE

/// 数据呈现形态（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgDataViewPresentation {
    XG_DATAVIEW_PRESENTATION_GRID = 0,  ///< 网格：行 × 列，表头 + 单元格
    XG_DATAVIEW_PRESENTATION_CARD = 1   ///< 卡片：每行一张卡片，列转为卡内字段
} XgDataViewPresentation;

/// 数据视图的列描述（版本化选项结构）[STABLE]
///
/// 以 `structSize` 打头：将来追加字段时，按旧头编译的调用方会被**大声拒绝**
/// （读取侧据 structSize 以 XG_BAD_PARAM 拒收），而不是静默越界读。
typedef struct XgDataViewColumnOpts {
    int32_t    structSize;  ///< **必须** = sizeof(XgDataViewColumnOpts)（向前兼容守卫）
    const char* title;      ///< 列标题（UTF-8；NUL 结尾；控件**复制**持有）
    float      width;       ///< 列宽（逻辑像素；>= 0；0 表示按内容自适应）
} XgDataViewColumnOpts;

/**
 * @brief 单元格取文回调类型（绘制某单元格时调用）。[STABLE]
 * @param[in]  view    数据视图控件句柄。
 * @param[in]  row     行索引（0 .. 数据源概念行数-1）。
 * @param[in]  column  列索引（0 .. 列数-1；卡片形态下恒为 0）。
 * @param[out] outText 单元格文本（**borrowed**，仅回调内有效；控件不复制）。
 * @param[in]  user    注册时传入的用户数据。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   outText 为空。
 * @retval XG_WIDGET_VIEW_RANGE_INVALID 行/列索引越界。
 * @note 回调在控件的亲和线程上、**绘制阶段**被调用；它**不得**修改控件状态
 *       （否则返回 XG_WIDGET_STATE_MUTATED）。
 * @see XgDataView_SetCellProvider()
 */
typedef XgStatus (*XgDataViewCellFn)(XgDataView view, int64_t row, int32_t column,
                                      const char** outText, void* user);

/**
 * @brief 绑定数据源。[STABLE]
 * @param[in] view   数据视图控件句柄。
 * @param[in] source 数据源（`XgView`；XG_HANDLE_NULL 表示解除绑定）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 数据源是**借用**：控件不取得数据源的所有权（数据源本身是控件树中的
 *       一员，其寿命由控件树决定），控件只持有引用。
 * @see XgDataView_AskSource()
 */
XgStatus XgDataView_SetSource(XgDataView view, XgView source);

/**
 * @brief 查询数据源。[STABLE]
 * @param[in]  view 数据视图控件句柄。
 * @param[out] out  数据源句柄（未绑定时为 XG_HANDLE_NULL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgDataView_SetSource()
 */
XgStatus XgDataView_AskSource(XgDataView view, XgView* out);

/**
 * @brief 设置呈现形态。[STABLE]
 * @param[in] view        数据视图控件句柄。
 * @param[in] presentation 呈现形态。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效或 presentation 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 呈现形态改变布局 ⇒ 设置后触发该控件到根的路径上的子树级失效。
 * @note 形态**不改变已注册的无障碍角色**（角色创建后不可变）：卡片形态下宿主
 *       应在控件可见前把角色注册为 GROUP。
 * @see XgDataView_AskPresentation()
 */
XgStatus XgDataView_SetPresentation(XgDataView view, XgDataViewPresentation presentation);

/**
 * @brief 查询呈现形态。[STABLE]
 * @param[in]  view 数据视图控件句柄。
 * @param[out] out  呈现形态（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgDataView_SetPresentation()
 */
XgStatus XgDataView_AskPresentation(XgDataView view, XgDataViewPresentation* out);

/**
 * @brief 追加一列。[STABLE]
 * @param[in]  view     数据视图控件句柄。
 * @param[in]  spec     列描述（structSize 必须与本头一致）。
 * @param[out] outIndex 新列的列号（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view/spec/outIndex 无效，或 spec->structSize 不符。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE        spec->width 为负。
 * @note 控件**复制**列标题（调用方可在返回后复用其缓冲区）。
 * @see XgDataView_RemoveColumn()
 */
XgStatus XgDataView_AddColumn(XgDataView view, const XgDataViewColumnOpts* spec,
                               int32_t* outIndex);

/**
 * @brief 移除一列。[STABLE]
 * @param[in] view  数据视图控件句柄。
 * @param[in] index 列号（0 .. 列数-1）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       列号越界。
 * @see XgDataView_AddColumn()
 */
XgStatus XgDataView_RemoveColumn(XgDataView view, int32_t index);

/**
 * @brief 查询列数。[STABLE]
 * @param[in]  view 数据视图控件句柄。
 * @param[out] out  列数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgDataView_AddColumn()
 */
XgStatus XgDataView_AskColumnCount(XgDataView view, int32_t* out);

/**
 * @brief 覆盖一列的描述。[STABLE]
 * @param[in] view  数据视图控件句柄。
 * @param[in] index 列号（0 .. 列数-1）。
 * @param[in] spec  列描述（structSize 必须与本头一致）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view/spec 无效，或 spec->structSize 不符。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       列号越界或 spec->width 为负。
 * @note 控件**复制**列标题（调用方可在返回后复用其缓冲区）。
 * @see XgDataView_AskColumn()
 */
XgStatus XgDataView_SetColumn(XgDataView view, int32_t index, const XgDataViewColumnOpts* spec);

/**
 * @brief 查询一列的描述。[STABLE]
 * @param[in]  view  数据视图控件句柄。
 * @param[in]  index 列号（0 .. 列数-1）。
 * @param[out] out   列描述（失败时不写；title 为 **borrowed**，仅调用内有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       列号越界。
 * @note 调用方须先把 out->structSize 置为 sizeof(XgDataViewColumnOpts)。
 * @see XgDataView_SetColumn()
 */
XgStatus XgDataView_AskColumn(XgDataView view, int32_t index, XgDataViewColumnOpts* out);

/**
 * @brief 注册单元格取文回调。[STABLE]
 * @param[in] view 数据视图控件句柄。
 * @param[in] fn   取文回调（可空 ⇒ 清除回调并丢弃 user）。
 * @param[in] user 用户数据（回调时原样回传；控件**不拥有**它）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **生命周期**：控件持有 fn 与 user 的**借用**副本；控件销毁时**不调用**
 *       回调、**不释放** user。
 * @warning 回调在绘制阶段被调用 ⇒ 回调内**不得**修改控件状态。
 * @see XgDataViewCellFn
 */
XgStatus XgDataView_SetCellProvider(XgDataView view, XgDataViewCellFn fn, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_DATAVIEW_H */
