/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Tabs.h
 *  模块:   widget（L7 控件与样式） / tabs（标签页：页签、当前页、页签栏布局与关闭）
 *  职责:   标签页控件的页签集合、当前页、页签栏布局查询与页签关闭
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **页签与页面是"索引 + 控件"的一对，不是两个平行列表**（09 篇 §2.1）：
 *      标签页控件若把"页签标题"与"页面控件"分成两个独立数组，插入/删除页签时
 *      二者极易失步——标题移到第 3 个而页面还在第 2 位。故本头用一个描述
 *      结构同时携带二者，并保证"页签号"是唯一索引。
 *
 *      **页签栏布局必须可查询**：宿主常需要知道"当前页签在页签栏的哪个矩形"
 *      以放置浮动控件（角标、下拉箭头）。若布局只存在于内核内部，宿主就只能
 *      猜——故本头暴露页签栏矩形与单个页签矩形两个查询口。
 *      关闭是受控动作：可关闭页签的关闭请求（用户点了 ×）与"直接移除页签"
 *      是两件事——前者允许宿主拦截（如"有未保存修改"）。故既有"关闭页签"，
 *      又有"移除页签"，二者语义不同。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（当前页签驱动 XG_STATE_SELECTED
 *      与 XG_STATE_EXPANDED）、默认绘制（kind 默认实现，可经 XgWidget_SetHooks
 *      覆盖）、a11y 角色（页签栏 TAB_LIST；页签 TAB）、样式属性（经
 *      XgStyle_AskDefault 按 kind 取默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/rect、widget/a11y、widget/widget
 *          （仅允许向下依赖）
 *  导出:   XgTabs、XG_ROLE_TABS_DEFAULT、XgTabPlacement、XgTabFlags、XgTabOpts、
 *          XgTabs_*
 *  不变量: 页签数非负；当前页号在 [-1, 页签数-1] 内；页签栏矩形恒包含于
 *          控件矩形
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *      2026-10-23  rev2  「说明」4→3 段：合并「页签栏布局必须可查询」与「关闭是受控动作」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *      2026-10-24  rev3  「导出」字段订正：删除不存在的 `XG_ROLE_TABS_DEFAULT`
 *                      （本头不提供默认角色宏；页签栏的默认可访问角色是
 *                      `XG_A11Y_ROLE_TAB_LIST`（见 `Widget/A11y.h`））
 *      2026-10-24  rev4  **纯追加** `#define XG_ROLE_TABS_DEFAULT XG_A11Y_ROLE_TAB_LIST`
 *                      （批次 9a 议题四）：**补上**标签页控件的默认可访问角色宏
 *                      （仓内二十余个控件头都有，唯独本头缺 ⇒ 真实缺口）⇒ 宏体即
 *                      `XG_A11Y_ROLE_TAB_LIST`，与实现侧本就取的值**天然一致**
 *                      ⇒ **零实现改动**；「导出」字段同步**加回**该 token
 *                      （rev3 清掉它，是因为当时正文**没有定义**它 ⇒ 头在说谎）。
 *============================================================================*/
#ifndef XGUI_WIDGET_TABS_H
#define XGUI_WIDGET_TABS_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 标签页控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：标签页**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_TABS, parent, &w)` 创建后直接当作 `XgTabs`
/// 使用。不另设一套创建路径。
typedef XgHandle XgTabs;

/// 标签页控件的默认可访问角色 [STABLE]
#define XG_ROLE_TABS_DEFAULT XG_A11Y_ROLE_TAB_LIST

/// 页签栏位置（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgTabPlacement {
    XG_TAB_PLACEMENT_TOP    = 0,  ///< 页签栏在顶部
    XG_TAB_PLACEMENT_BOTTOM = 1,  ///< 页签栏在底部
    XG_TAB_PLACEMENT_LEFT   = 2,  ///< 页签栏在左侧（纵向排布）
    XG_TAB_PLACEMENT_RIGHT  = 3   ///< 页签栏在右侧（纵向排布）
} XgTabPlacement;

/// 页签标志位（位掩码；数值即 ABI，只追加不复用）[STABLE]
typedef enum XgTabFlags {
    XG_TAB_FLAG_NONE     = 0x0000,  ///< 无标志（零值哨兵）
    XG_TAB_FLAG_CLOSABLE = 0x0001,  ///< 该页签可被关闭（显示关闭按钮）
    XG_TAB_FLAG_DISABLED = 0x0002,  ///< 该页签禁用（灰显且不可激活）
    XG_TAB_FLAG_MODIFIED = 0x0004   ///< 该页签有未保存修改（显示标记点）
} XgTabFlags;

/// 页签描述（版本化选项结构）[STABLE]
///
/// 以 `structSize` 打头：将来追加字段时，按旧头编译的调用方会被**大声拒绝**
/// （读取侧据 structSize 以 XG_BAD_PARAM 拒收），而不是静默越界读。
typedef struct XgTabOpts {
    int32_t   structSize;  ///< **必须** = sizeof(XgTabOpts)（向前兼容守卫）
    const char* label;     ///< 页签标题（UTF-8；NUL 结尾；调用方保证调用期间有效）
    XgWidget  page;        ///< 页面控件句柄（XG_HANDLE_NULL 表示暂无页面）
    uint32_t  flags;       ///< 页签标志位（见 XgTabFlags）
} XgTabOpts;

/**
 * @brief 追加一个页签。[STABLE]
 * @param[in]  tabs     标签页控件句柄。
 * @param[in]  spec     页签描述（structSize 必须与本头一致）。
 * @param[out] outIndex 新页签的页签号（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tabs/spec/outIndex 无效，或 spec->structSize 不符。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_ALREADY_EXISTS 同一页面控件已被其它页签占用。
 * @note 追加后若此前无当前页，则新页签成为当前页。
 * @see XgTabs_RemoveTab()
 */
XgStatus XgTabs_AddTab(XgTabs tabs, const XgTabOpts* spec, int32_t* outIndex);

/**
 * @brief 移除一个页签。[STABLE]
 * @param[in] tabs   标签页控件句柄。
 * @param[in] index  页签号（0 .. 页签数-1）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tabs 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       页签号越界。
 * @note 移除当前页时，当前页号顺延到相邻页；页面控件**不被销毁**（所有权
 *       仍属调用方）。
 * @see XgTabs_CloseTab()
 */
XgStatus XgTabs_RemoveTab(XgTabs tabs, int32_t index);

/**
 * @brief 关闭一个页签（受控关闭）。[STABLE]
 * @param[in] tabs   标签页控件句柄。
 * @param[in] index  页签号（0 .. 页签数-1）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tabs 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       页签号越界。
 * @retval XG_READONLY    该页签未置 XG_TAB_FLAG_CLOSABLE。
 * @note 关闭请求**可被宿主拦截**（如"有未保存修改"）：宿主应在关闭前查询
 *       页签的修改标记并自行决定是否调用 XgTabs_RemoveTab()。
 * @see XgTabs_RemoveTab()
 */
XgStatus XgTabs_CloseTab(XgTabs tabs, int32_t index);

/**
 * @brief 查询页签数。[STABLE]
 * @param[in]  tabs 标签页控件句柄。
 * @param[out] out  页签数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tabs 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTabs_AddTab()
 */
XgStatus XgTabs_AskTabCount(XgTabs tabs, int32_t* out);

/**
 * @brief 设置当前页。[STABLE]
 * @param[in] tabs  标签页控件句柄。
 * @param[in] index 页签号（0 .. 页签数-1）；-1 表示无当前页。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tabs 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       页签号越界。
 * @retval XG_READONLY    目标页签被禁用。
 * @note 当前页驱动 XG_STATE_SELECTED；切换当前页会重排页面区域。
 * @see XgTabs_AskCurrentIndex()
 */
XgStatus XgTabs_SetCurrentIndex(XgTabs tabs, int32_t index);

/**
 * @brief 查询当前页。[STABLE]
 * @param[in]  tabs 标签页控件句柄。
 * @param[out] out  当前页号（无当前页时为 -1；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tabs 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTabs_SetCurrentIndex()
 */
XgStatus XgTabs_AskCurrentIndex(XgTabs tabs, int32_t* out);

/**
 * @brief 设置页签标题。[STABLE]
 * @param[in] tabs  标签页控件句柄。
 * @param[in] index 页签号（0 .. 页签数-1）。
 * @param[in] label 新标题（UTF-8；NUL 结尾；调用方保证调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tabs 无效或 label 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       页签号越界。
 * @see XgTabs_AskTabLabel()
 */
XgStatus XgTabs_SetTabLabel(XgTabs tabs, int32_t index, const char* label);

/**
 * @brief 查询页签标题。[STABLE]
 * @param[in]  tabs  标签页控件句柄。
 * @param[in]  index 页签号（0 .. 页签数-1）。
 * @param[out] out   页签标题（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len   标题字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tabs/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       页签号越界。
 * @see XgTabs_SetTabLabel()
 */
XgStatus XgTabs_AskTabLabel(XgTabs tabs, int32_t index, const char** out, int32_t* len);

/**
 * @brief 设置页签栏位置。[STABLE]
 * @param[in] tabs      标签页控件句柄。
 * @param[in] placement 页签栏位置。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tabs 无效或 placement 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 切换位置会重排页面区域（横向 ↔ 纵向）。
 * @see XgTabs_AskPlacement()
 */
XgStatus XgTabs_SetPlacement(XgTabs tabs, XgTabPlacement placement);

/**
 * @brief 查询页签栏位置。[STABLE]
 * @param[in]  tabs 标签页控件句柄。
 * @param[out] out  页签栏位置（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tabs 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTabs_SetPlacement()
 */
XgStatus XgTabs_AskPlacement(XgTabs tabs, XgTabPlacement* out);

/**
 * @brief 查询页签栏矩形。[STABLE]
 * @param[in]  tabs 标签页控件句柄。
 * @param[out] out  页签栏矩形（控件局部坐标；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tabs 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 未完成布局时返回空矩形（宽或高为 0）。
 * @see XgTabs_AskTabRect()
 */
XgStatus XgTabs_AskTabBarRect(XgTabs tabs, XgRectF* out);

/**
 * @brief 查询单个页签的矩形。[STABLE]
 * @param[in]  tabs  标签页控件句柄。
 * @param[in]  index 页签号（0 .. 页签数-1）。
 * @param[out] out   页签矩形（控件局部坐标；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tabs/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       页签号越界。
 * @note 页签被挤出可视范围时返回空矩形（仍在页签栏内，只是不在视口内）。
 * @see XgTabs_AskTabBarRect()
 */
XgStatus XgTabs_AskTabRect(XgTabs tabs, int32_t index, XgRectF* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_TABS_H */
