/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Toolbar.h
 *  模块:   widget（L7 控件与样式） / toolbar（工具栏：条目、方向与溢出折叠）
 *  职责:   工具栏控件的条目集合、排布方向与溢出折叠状态
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **溢出是"布局结果"而不是"数据"**：工具栏条目数多于可用宽度时，条目
 *      必须折叠成"更多"按钮。关键在于——**哪些条目被折叠是由布局算出来的，
 *      不是由数据决定的**。若让调用方自己挑"哪几个进溢出菜单"，就会出现
 *      "数据认为它在主栏、布局却画在溢出里"的双真相。故本头只暴露**溢出
 *      状态查询**（是否溢出、溢出了几个），条目折叠的裁决权在布局求解器。
 *
 *      **条目有三种形态**：按钮（图标/文字）、分隔线、自定义控件。第三种
 *      之所以要单列，是因为它**不参与溢出折叠的均分计算**（它有自己的宽度
 *      诉求），把它与按钮混为一谈会让均分算错。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（悬停/按下由通用状态机驱动）、
 *      默认绘制（kind 默认实现，可经 XgWidget_SetHooks 覆盖）、a11y 角色
 *      （TOOLBAR）、样式属性（经 XgStyle_AskDefault 按 kind 取默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgToolbar、XgToolbarOrientation、XgToolbarItemKind、XgToolbarItemFlags、
 *          XgToolbarItemOpts、XG_ROLE_TOOLBAR_DEFAULT、XgToolbar_*
 *  不变量: 条目数非负；分隔线条目不计入按钮计数；溢出数不大于条目数
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *============================================================================*/
#ifndef XGUI_WIDGET_TOOLBAR_H
#define XGUI_WIDGET_TOOLBAR_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 工具栏控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：工具栏**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_TOOLBAR, parent, &w)` 创建后直接当作
/// `XgToolbar` 使用。不另设一套创建路径。
typedef XgHandle XgToolbar;

/// 工具栏排布方向（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgToolbarOrientation {
    XG_TOOLBAR_ORIENTATION_HORIZONTAL = 0,  ///< 水平排布（单行）
    XG_TOOLBAR_ORIENTATION_VERTICAL   = 1   ///< 垂直排布（单列）
} XgToolbarOrientation;

/// 工具栏条目种类（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgToolbarItemKind {
    XG_TOOLBAR_ITEM_KIND_BUTTON    = 0,  ///< 按钮条目（图标或文字）
    XG_TOOLBAR_ITEM_KIND_SEPARATOR = 1,  ///< 分隔线条目
    XG_TOOLBAR_ITEM_KIND_WIDGET    = 2   ///< 自定义控件条目（不参与均分）
} XgToolbarItemKind;

/// 工具栏条目标志位（位掩码；数值即 ABI，只追加不复用）[STABLE]
typedef enum XgToolbarItemFlags {
    XG_TOOLBAR_ITEM_FLAG_NONE      = 0x0000,  ///< 无标志（零值哨兵）
    XG_TOOLBAR_ITEM_FLAG_CHECKABLE = 0x0001,  ///< 可勾选（显示按下态）
    XG_TOOLBAR_ITEM_FLAG_DISABLED  = 0x0002,  ///< 禁用（灰显且不可激活）
    XG_TOOLBAR_ITEM_FLAG_HIDDEN    = 0x0004   ///< 隐藏（不占位）
} XgToolbarItemFlags;

/// 工具栏条目描述（版本化选项结构）[STABLE]
///
/// 以 `structSize` 打头：将来追加字段时，按旧头编译的调用方会被**大声拒绝**
/// （读取侧据 structSize 以 XG_BAD_PARAM 拒收），而不是静默越界读。
typedef struct XgToolbarItemOpts {
    int32_t   structSize;  ///< **必须** = sizeof(XgToolbarItemOpts)（向前兼容守卫）
    const char* text;      ///< 条目文字（UTF-8；NUL 结尾；可空表示纯图标）
    const char* tooltip;   ///< 悬停提示（UTF-8；NUL 结尾；可空表示无提示）
    XgToolbarItemKind kind; ///< 条目种类。
    uint32_t  flags;       ///< 条目标志位（见 XgToolbarItemFlags）
} XgToolbarItemOpts;

/// 工具栏控件的默认可访问角色 [STABLE]
#define XG_ROLE_TOOLBAR_DEFAULT XG_A11Y_ROLE_TOOLBAR

/**
 * @brief 追加一个条目。[STABLE]
 * @param[in]  toolbar  工具栏控件句柄。
 * @param[in]  spec     条目描述（structSize 必须与本头一致）。
 * @param[out] outIndex 新条目的条目号（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toolbar/spec/outIndex 无效，或 spec->structSize 不符。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 追加后重排；条目宽度诉求不同，均分结果可能变化。
 * @see XgToolbar_RemoveItem()
 */
XgStatus XgToolbar_AddItem(XgToolbar toolbar, const XgToolbarItemOpts* spec,
                            int32_t* outIndex);

/**
 * @brief 移除一个条目。[STABLE]
 * @param[in] toolbar 工具栏控件句柄。
 * @param[in] index  条目号（0 .. 条目数-1）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toolbar 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目号越界。
 * @see XgToolbar_AddItem()
 */
XgStatus XgToolbar_RemoveItem(XgToolbar toolbar, int32_t index);

/**
 * @brief 查询条目数。[STABLE]
 * @param[in]  toolbar 工具栏控件句柄。
 * @param[out] out    条目数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toolbar 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgToolbar_AddItem()
 */
XgStatus XgToolbar_AskItemCount(XgToolbar toolbar, int32_t* out);

/**
 * @brief 设置条目文字。[STABLE]
 * @param[in] toolbar 工具栏控件句柄。
 * @param[in] index  条目号（0 .. 条目数-1）。
 * @param[in] text   文字（UTF-8；NUL 结尾；调用方保证调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toolbar 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目号越界。
 * @see XgToolbar_AskItemText()
 */
XgStatus XgToolbar_SetItemText(XgToolbar toolbar, int32_t index, const char* text);

/**
 * @brief 查询条目文字。[STABLE]
 * @param[in]  toolbar 工具栏控件句柄。
 * @param[in]  index   条目号（0 .. 条目数-1）。
 * @param[out] out     条目文字（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len     文字字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toolbar/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目号越界。
 * @see XgToolbar_SetItemText()
 */
XgStatus XgToolbar_AskItemText(XgToolbar toolbar, int32_t index, const char** out, int32_t* len);

/**
 * @brief 设置排布方向。[STABLE]
 * @param[in] toolbar     工具栏控件句柄。
 * @param[in] orientation 排布方向。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toolbar 无效或 orientation 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 切换方向会重排并可能改变溢出结果。
 * @see XgToolbar_AskOrientation()
 */
XgStatus XgToolbar_SetOrientation(XgToolbar toolbar, XgToolbarOrientation orientation);

/**
 * @brief 查询排布方向。[STABLE]
 * @param[in]  toolbar 工具栏控件句柄。
 * @param[out] out     排布方向（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toolbar 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgToolbar_SetOrientation()
 */
XgStatus XgToolbar_AskOrientation(XgToolbar toolbar, XgToolbarOrientation* out);

/**
 * @brief 设置条目可见性。[STABLE]
 * @param[in] toolbar 工具栏控件句柄。
 * @param[in] index  条目号（0 .. 条目数-1）。
 * @param[in] visible true 可见，false 隐藏。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toolbar 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       条目号越界。
 * @note 隐藏的条目不占位、不计入溢出折叠的候选集。
 * @see XgToolbar_AskOverflow()
 */
XgStatus XgToolbar_SetItemVisible(XgToolbar toolbar, int32_t index, bool visible);

/**
 * @brief 查询溢出折叠状态。[STABLE]
 * @param[in]  toolbar       工具栏控件句柄。
 * @param[out] outOverflowing 是否存在被折叠进"更多"的条目（失败时不写）。
 * @param[out] outCount      被折叠的条目数（失败时不写；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toolbar 或 outOverflowing 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 溢出结果由布局求解器裁定——**调用方不指定哪些条目被折叠**。
 * @see XgToolbar_SetItemVisible()
 */
XgStatus XgToolbar_AskOverflow(XgToolbar toolbar, bool* outOverflowing, int32_t* outCount);

/**
 * @brief 启用/禁用溢出折叠。[STABLE]
 * @param[in] toolbar     工具栏控件句柄。
 * @param[in] allowOverflow true 允许折叠成"更多"，false 始终平铺。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   toolbar 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 禁用溢出会导致宽度不足时条目被裁剪（宿主应保证给足宽度）。
 * @see XgToolbar_AskOverflow()
 */
XgStatus XgToolbar_SetOverflowEnabled(XgToolbar toolbar, bool allowOverflow);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_TOOLBAR_H */
