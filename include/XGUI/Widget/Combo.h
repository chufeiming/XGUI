/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Combo.h
 *  模块:   widget（L7 控件与样式） / combo（下拉组合框：选项、当前项、可编辑与弹出）
 *  职责:   组合框的选项集合、当前项、可编辑态与弹出列表的开合
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **"当前项"与"编辑文本"是两个状态，不是一个**（09 篇 §2.1）：可编辑的
 *      组合框里，用户输入的文本可以与任何选项都不匹配（此时是"编辑态"而非
 *      "选中态"）。若把二者压成一个"当前值"，上层就无法表达"输入了但没匹配"
 *      这一最常见的可编辑组合框场景。故本头分别暴露 `当前项索引` 与
 *      `编辑文本` 两个接口，并约定：编辑文本与选项文本不一致时当前项为 -1。
 *
 *      **弹出列表是控件的内部状态，不是窗口**：组合框的下拉部分属于本控件的
 *      子树，宿主不负责摆放它；只有"在哪个坐标系里定位"由宿主决定。故弹出
 *      接口不接收坐标，坐标由宿主在弹出前通过布局信息确定。
 *      禁止泛型属性包：组合框的语义是"选项 + 当前项 + 可编辑 + 弹出"，
 *      若退化为 `void*` 属性包，"取当前项"就变成运行期查表。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（禁用/聚焦由通用状态机驱动，
 *      弹出态由本控件的 `XgCombo_AskPopupOpen()` 暴露）、默认绘制（kind 默认
 *      实现，可经 XgWidget_SetHooks 覆盖）、a11y 角色（COMBO_BOX）、
 *      样式属性（经 XgStyle_AskDefault 按 kind 取默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgCombo、XgComboItemFlags、XgComboItemOpts、XG_ROLE_COMBO_DEFAULT、
 *          XgCombo_*
 *  不变量: 选项数非负；当前项索引在 [-1, 选项数-1] 内；弹出态下当前项不
 *          越界
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *      2026-10-23  rev2  「说明」4→3 段：合并「弹出列表是控件的内部状态」与「禁止泛型属性包」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *============================================================================*/
#ifndef XGUI_WIDGET_COMBO_H
#define XGUI_WIDGET_COMBO_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 组合框控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：组合框**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_COMBO, parent, &w)` 创建后直接当作 `XgCombo`
/// 使用。不另设一套创建路径。
typedef XgHandle XgCombo;

/// 组合框控件的默认可访问角色 [STABLE]
#define XG_ROLE_COMBO_DEFAULT XG_A11Y_ROLE_COMBO_BOX

/// 组合框选项标志位（位掩码；数值即 ABI，只追加不复用）[STABLE]
typedef enum XgComboItemFlags {
    XG_COMBO_ITEM_FLAG_NONE     = 0x0000,  ///< 无标志（零值哨兵）
    XG_COMBO_ITEM_FLAG_DISABLED  = 0x0001,  ///< 禁用（灰显且不可选）
    XG_COMBO_ITEM_FLAG_SEPARATOR = 0x0002,  ///< 分隔项（不可选，仅绘制横线）
    XG_COMBO_ITEM_FLAG_ICON     = 0x0004   ///< 带图标（文本左侧留出图标位）
} XgComboItemFlags;

/// 组合框选项描述（版本化选项结构）[STABLE]
///
/// 以 `structSize` 打头：将来追加字段时，按旧头编译的调用方会被**大声拒绝**
/// （读取侧据 structSize 以 XG_BAD_PARAM 拒收），而不是静默越界读。
typedef struct XgComboItemOpts {
    int32_t   structSize;  ///< **必须** = sizeof(XgComboItemOpts)（向前兼容守卫）
    const char* text;      ///< 选项文本（UTF-8；NUL 结尾；调用方保证调用期间有效）
    uint32_t  flags;       ///< 选项标志位（见 XgComboItemFlags）
} XgComboItemOpts;

/**
 * @brief 批量设置选项。[STABLE]
 * @param[in] combo 组合框控件句柄。
 * @param[in] items 选项描述数组（可为 NULL 且 count 为 0，表示清空）。
 * @param[in] count 选项数（>= 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo 无效，或 items 为空但 count 非 0。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       选项数超出上限。
 * @note 整体替换；当前项索引与编辑文本被重置（当前项归 -1）。
 * @see XgCombo_SetCurrentIndex()
 */
XgStatus XgCombo_SetItems(XgCombo combo, const XgComboItemOpts* items, int32_t count);

/**
 * @brief 查询选项数。[STABLE]
 * @param[in]  combo 组合框控件句柄。
 * @param[out] out   选项数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgCombo_SetItems()
 */
XgStatus XgCombo_AskItemCount(XgCombo combo, int32_t* out);

/**
 * @brief 设置选项文本。[STABLE]
 * @param[in] combo 组合框控件句柄。
 * @param[in] index 选项号（0 .. 选项数-1）。
 * @param[in] text  文本（UTF-8；NUL 结尾；调用方保证调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       选项号越界。
 * @see XgCombo_AskItemText()
 */
XgStatus XgCombo_SetItemText(XgCombo combo, int32_t index, const char* text);

/**
 * @brief 查询选项文本。[STABLE]
 * @param[in]  combo 组合框控件句柄。
 * @param[in]  index 选项号（0 .. 选项数-1）。
 * @param[out] out   选项文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len   文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       选项号越界。
 * @see XgCombo_SetItemText()
 */
XgStatus XgCombo_AskItemText(XgCombo combo, int32_t index, const char** out, int32_t* len);

/**
 * @brief 设置当前项。[STABLE]
 * @param[in] combo 组合框控件句柄。
 * @param[in] index 选项号（0 .. 选项数-1）；-1 表示无当前项。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       选项号越界。
 * @note 设置当前项会**同步编辑文本**为该选项文本（可编辑时亦如此）。
 * @see XgCombo_AskCurrentIndex()
 */
XgStatus XgCombo_SetCurrentIndex(XgCombo combo, int32_t index);

/**
 * @brief 查询当前项。[STABLE]
 * @param[in]  combo 组合框控件句柄。
 * @param[out] out   当前项选项号（无当前项时为 -1；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 编辑文本与任何选项都不匹配时当前项为 -1（"编辑态"）。
 * @see XgCombo_SetCurrentIndex()
 */
XgStatus XgCombo_AskCurrentIndex(XgCombo combo, int32_t* out);

/**
 * @brief 设置可编辑态。[STABLE]
 * @param[in] combo    组合框控件句柄。
 * @param[in] editable true 允许用户直接输入文本。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 由可编辑转为不可编辑时，编辑文本被丢弃并回填当前项文本。
 * @see XgCombo_AskEditable()
 */
XgStatus XgCombo_SetEditable(XgCombo combo, bool editable);

/**
 * @brief 查询可编辑态。[STABLE]
 * @param[in]  combo 组合框控件句柄。
 * @param[out] out   是否可编辑（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgCombo_SetEditable()
 */
XgStatus XgCombo_AskEditable(XgCombo combo, bool* out);

/**
 * @brief 设置编辑文本（仅可编辑态有意义）。[STABLE]
 * @param[in] combo 组合框控件句柄。
 * @param[in] text  文本（UTF-8；NUL 结尾；调用方保证调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_READONLY    控件不可编辑。
 * @note 文本与选项不匹配时当前项归 -1（进入"编辑态"）。
 * @see XgCombo_AskEditText()
 */
XgStatus XgCombo_SetEditText(XgCombo combo, const char* text);

/**
 * @brief 查询编辑文本。[STABLE]
 * @param[in]  combo 组合框控件句柄。
 * @param[out] out   编辑文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len   文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 不可编辑时返回当前项文本。
 * @see XgCombo_SetEditText()
 */
XgStatus XgCombo_AskEditText(XgCombo combo, const char** out, int32_t* len);

/**
 * @brief 弹出下拉列表。[STABLE]
 * @param[in] combo 组合框控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_READONLY    控件被禁用。
 * @note 幂等：已弹出时返回 XG_OK；弹出列表属于本控件子树。
 * @see XgCombo_HidePopup()
 */
XgStatus XgCombo_ShowPopup(XgCombo combo);

/**
 * @brief 收起下拉列表。[STABLE]
 * @param[in] combo 组合框控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 幂等：未弹出时返回 XG_OK。
 * @see XgCombo_ShowPopup()
 */
XgStatus XgCombo_HidePopup(XgCombo combo);

/**
 * @brief 查询弹出态。[STABLE]
 * @param[in]  combo 组合框控件句柄。
 * @param[out] out   是否处于弹出态（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   combo 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgCombo_ShowPopup()
 */
XgStatus XgCombo_AskPopupOpen(XgCombo combo, bool* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_COMBO_H */
