/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   List.h
 *  模块:   widget（L7 控件与样式） / list（列表：条目、单/多选模型与可见区间）
 *  职责:   列表控件的条目集合、选择模型（单选/多选）与可见区间
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **选择模型是列表的语义，不是通用选中位**（09 篇 §2.1）：单选列表与多选
 *      列表的差异不只是"能不能按住 Ctrl"——它还决定了"清空选择"是清一个还是
 *      清一组、"当前项"是唯一值还是集合值。故本头把选择模式作为显式
 *      状态，并让"查询选中项"走两段式（先取数量、再取列表），避免调用方
 *      为一个变长集合猜缓冲区大小。
 *
 *      **可见区间与条目数解耦**：列表可能有 10^6 个条目，但只有一屏被物化。
 *      本头暴露"可见区间"（首末条目号）而不暴露"内部节点"，是因为应用层
 *      真正需要回答的问题是"我滚到哪里了"与"哪些条目在屏幕上"，而不是
 *      内核的复用池细节（09 篇 §8.1）。
 *      禁止泛型属性包：列表的语义是"条目 + 选择"，若退化为 `void*` 属性
 *      包，"这一行是否被选中"就变成运行期查表，编译器无法再校验误用。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（选中条目驱动
 *      XG_STATE_SELECTED）、默认绘制（kind 默认实现，可经 XgWidget_SetHooks
 *      覆盖）、a11y 角色（列表 LIST；条目 LIST_ITEM）、样式属性（经
 *      XgStyle_AskDefault 按 kind 取默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgList、XgListSelectionMode、XgListItemFlags、XgListItemOpts、
 *          XG_ROLE_LIST_DEFAULT、XgList_*
 *  不变量: 条目数非负；单选模式下至多一个条目处于选中态；可见区间恒在
 *          [0, 条目数-1] 内
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *      2026-10-23  rev2  「说明」4→3 段：合并「可见区间与条目数解耦」与「禁止泛型属性包」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *============================================================================*/
#ifndef XGUI_WIDGET_LIST_H
#define XGUI_WIDGET_LIST_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 列表控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：列表**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_LIST, parent, &w)` 创建后直接当作 `XgList`
/// 使用。不另设一套创建路径。
typedef XgHandle XgList;

/// 列表控件的默认可访问角色 [STABLE]
#define XG_ROLE_LIST_DEFAULT XG_A11Y_ROLE_LIST

/// 列表选择模式（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgListSelectionMode {
    XG_LIST_SELECTION_NONE     = 0,  ///< 不可选（只读展示）
    XG_LIST_SELECTION_SINGLE   = 1,  ///< 单选：至多一个选中项
    XG_LIST_SELECTION_MULTIPLE = 2   ///< 多选：选中项是一个集合
} XgListSelectionMode;

/// 列表条目标志位（位掩码；数值即 ABI，只追加不复用）[STABLE]
typedef enum XgListItemFlags {
    XG_LIST_ITEM_FLAG_NONE     = 0x0000,  ///< 无标志（零值哨兵）
    XG_LIST_ITEM_FLAG_SELECTABLE = 0x0001, ///< 可被选中（默认）
    XG_LIST_ITEM_FLAG_DISABLED  = 0x0002,  ///< 禁用（灰显且不可选中）
    XG_LIST_ITEM_FLAG_ICON     = 0x0004   ///< 带图标（文本左侧留出图标位）
} XgListItemFlags;

/// 列表条目描述（版本化选项结构）[STABLE]
///
/// 以 `structSize` 打头：将来追加字段时，按旧头编译的调用方会被**大声拒绝**
/// （读取侧据 structSize 以 XG_BAD_PARAM 拒收），而不是静默越界读。
typedef struct XgListItemOpts {
    int32_t   structSize;  ///< **必须** = sizeof(XgListItemOpts)（向前兼容守卫）
    const char* text;      ///< 条目文本（UTF-8；NUL 结尾；调用方保证调用期间有效）
    uint32_t  flags;       ///< 条目标志位（见 XgListItemFlags）
    int32_t   height;      ///< 条目高度（逻辑像素；<= 0 表示等高默认）
} XgListItemOpts;

/**
 * @brief 批量设置条目。[STABLE]
 * @param[in] list  列表控件句柄。
 * @param[in] items 条目描述数组（可为 NULL 且 count 为 0，表示清空）。
 * @param[in] count 条目数（>= 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list 无效，或 items 为空但 count 非 0。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目数超出上限。
 * @note 整体替换：已有选择态与可见区间被重置（条目号可能不再对应旧数据）。
 * @see XgList_SetItemText()
 */
XgStatus XgList_SetItems(XgList list, const XgListItemOpts* items, int32_t count);

/**
 * @brief 查询条目数。[STABLE]
 * @param[in]  list 列表控件句柄。
 * @param[out] out  条目数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgList_SetItems()
 */
XgStatus XgList_AskItemCount(XgList list, int32_t* out);

/**
 * @brief 设置条目文本。[STABLE]
 * @param[in] list  列表控件句柄。
 * @param[in] index 条目号（0 .. 条目数-1）。
 * @param[in] text  文本（UTF-8；NUL 结尾；调用方保证调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目号越界。
 * @see XgList_AskItemText()
 */
XgStatus XgList_SetItemText(XgList list, int32_t index, const char* text);

/**
 * @brief 查询条目文本。[STABLE]
 * @param[in]  list  列表控件句柄。
 * @param[in]  index 条目号（0 .. 条目数-1）。
 * @param[out] out   条目文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len   文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目号越界。
 * @see XgList_SetItemText()
 */
XgStatus XgList_AskItemText(XgList list, int32_t index, const char** out, int32_t* len);

/**
 * @brief 设置选择模式。[STABLE]
 * @param[in] list 列表控件句柄。
 * @param[in] mode 选择模式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list 无效或 mode 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 切到单选模式时保留第一个选中项并清除其余；切到 NONE 清除全部。
 * @see XgList_AskSelectionMode()
 */
XgStatus XgList_SetSelectionMode(XgList list, XgListSelectionMode mode);

/**
 * @brief 查询选择模式。[STABLE]
 * @param[in]  list 列表控件句柄。
 * @param[out] out  选择模式（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgList_SetSelectionMode()
 */
XgStatus XgList_AskSelectionMode(XgList list, XgListSelectionMode* out);

/**
 * @brief 设置某条目的选中态。[STABLE]
 * @param[in] list  列表控件句柄。
 * @param[in] index 条目号（0 .. 条目数-1）。
 * @param[in] on    true 选中，false 取消选中。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目号越界。
 * @retval XG_READONLY    选择模式为 XG_LIST_SELECTION_NONE，或该条目被禁用。
 * @note 单选模式下选中另一项会自动取消原选中项；选中态驱动 XG_STATE_SELECTED。
 * @see XgList_AskSelected()
 */
XgStatus XgList_SetSelected(XgList list, int32_t index, bool on);

/**
 * @brief 查询某条目的选中态。[STABLE]
 * @param[in]  list  列表控件句柄。
 * @param[in]  index 条目号（0 .. 条目数-1）。
 * @param[out] out   是否选中（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目号越界。
 * @see XgList_SetSelected()
 */
XgStatus XgList_AskSelected(XgList list, int32_t index, bool* out);

/**
 * @brief 列出选中的条目号（两段式查询）。[STABLE]
 * @param[in]  list  列表控件句柄。
 * @param[out] buf   接收条目号的缓冲区（可空，仅查询数量）。
 * @param[in]  cap   缓冲区容量（元素个数）。
 * @param[out] count 选中条目数（失败时不写；溢出时**写入需求数**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list 或 count 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_OVERFLOW    容量不足（**已写入需求数**；buf 内容不可依赖）。
 * @note 两段式：buf 传 NULL 且 cap 传 0 可只取数量。
 * @see XgList_SetSelected()
 */
XgStatus XgList_AskSelectedItems(XgList list, int32_t* buf, int32_t cap, int32_t* count);

/**
 * @brief 清空选择。[STABLE]
 * @param[in] list 列表控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 幂等：已无选中项时返回 XG_OK。
 * @see XgList_SetSelected()
 */
XgStatus XgList_ClearSelection(XgList list);

/**
 * @brief 设置可见区间。[STABLE]
 * @param[in] list  列表控件句柄。
 * @param[in] first 首条目号（含）。
 * @param[in] last  末条目号（含；小于 first 表示空区间）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目号越界（区间超出条目数）。
 * @note 与滚动位置一致：滚动容器改变偏移时应同步本值，二者不可各行其是。
 * @see XgList_AskVisibleRange()
 */
XgStatus XgList_SetVisibleRange(XgList list, int32_t first, int32_t last);

/**
 * @brief 查询可见区间。[STABLE]
 * @param[in]  list  列表控件句柄。
 * @param[out] outFirst 首条目号（失败时不写）。
 * @param[out] outLast  末条目号（含；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list/outFirst/outLast 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgList_SetVisibleRange()
 */
XgStatus XgList_AskVisibleRange(XgList list, int32_t* outFirst, int32_t* outLast);

/**
 * @brief 滚动使指定条目可见。[STABLE]
 * @param[in] list  列表控件句柄。
 * @param[in] index 条目号（0 .. 条目数-1）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   list 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目号越界。
 * @note 已可见时不滚动（幂等）；否则以最小位移使其可见。
 * @see XgList_AskVisibleRange()
 */
XgStatus XgList_EnsureVisible(XgList list, int32_t index);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_LIST_H */
