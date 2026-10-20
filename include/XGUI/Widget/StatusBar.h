/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   StatusBar.h
 *  模块:   widget（L7 控件与样式） / statusbar（状态栏：分区、文本与伸缩比）
 *  职责:   状态栏控件的分区集合、分区文本与伸缩比例
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **分区是"带伸缩比的一段"**：状态栏的典型形态是"左：提示文本……
 *      右：时间"。若只支持"一段状态栏一个文本"，就无法表达右对齐的时间戳
 *      与左对齐的提示各占其位。故本头以**分区**为最小单位，每个分区带
 *      自己的文本、对齐方式与伸缩比（stretch ratio）。
 *
 *      **伸缩比是"相对权重"不是"绝对宽度"**：伸展比 2:1 表示两分区按 2:1
 *      分配**多余空间**（而非总宽）。这与 Flex 布局的语义一致，也保证
 *      分区数变化时布局仍然稳定。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（状态栏无交互状态机——它
 *      不接收指针事件，鼠标穿透语义由宿主保证）、默认绘制（kind 默认实现，
 *      可经 XgWidget_SetHooks 覆盖）、a11y 角色（STATUS）、样式属性（经
 *      XgStyle_AskDefault 按 kind 取默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/rect、widget/a11y、widget/widget
 *          （仅允许向下依赖）
 *  导出:   XgStatusBar、XgStatusAlign、XgStatusSectionOpts、
 *          XG_ROLE_STATUSBAR_DEFAULT、XgStatusBar_*
 *  不变量: 分区数非负；伸缩比 >= 0；分区矩形恒互不重叠且并起来等于控件宽
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *============================================================================*/
#ifndef XGUI_WIDGET_STATUSBAR_H
#define XGUI_WIDGET_STATUSBAR_H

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

/// 状态栏控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：状态栏**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_STATUSBAR, parent, &w)` 创建后直接当作
/// `XgStatusBar` 使用。不另设一套创建路径。
typedef XgHandle XgStatusBar;

/// 分区内文本对齐方式（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgStatusAlign {
    XG_STATUS_ALIGN_LEFT   = 0,  ///< 左对齐（默认）
    XG_STATUS_ALIGN_CENTER = 1,  ///< 居中
    XG_STATUS_ALIGN_RIGHT  = 2   ///< 右对齐
} XgStatusAlign;

/// 状态栏控件的默认可访问角色 [STABLE]
#define XG_ROLE_STATUSBAR_DEFAULT XG_A11Y_ROLE_STATUS

/// 状态栏分区描述（版本化选项结构）[STABLE]
///
/// 以 `structSize` 打头：将来追加字段时，按旧头编译的调用方会被**大声拒绝**
/// （读取侧据 structSize 以 XG_BAD_PARAM 拒收），而不是静默越界读。
typedef struct XgStatusSectionOpts {
    int32_t   structSize;  ///< **必须** = sizeof(XgStatusSectionOpts)（向前兼容守卫）
    const char* text;      ///< 分区文本（UTF-8；NUL 结尾；调用方保证调用期间有效）
    float     stretch;     ///< 伸缩比（>= 0；0 表示不参与多余空间分配）
    XgStatusAlign align;   ///< 文本对齐方式。
} XgStatusSectionOpts;

/**
 * @brief 追加一个分区。[STABLE]
 * @param[in]  bar       状态栏控件句柄。
 * @param[in]  spec      分区描述（structSize 必须与本头一致）。
 * @param[out] outIndex  新分区的分区号（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   bar/spec/outIndex 无效，或 spec->structSize 不符。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 追加后重排；伸缩比参与多余空间的分配。
 * @see XgStatusBar_RemoveSection()
 */
XgStatus XgStatusBar_AddSection(XgStatusBar bar, const XgStatusSectionOpts* spec,
                                 int32_t* outIndex);

/**
 * @brief 移除一个分区。[STABLE]
 * @param[in] bar   状态栏控件句柄。
 * @param[in] index 分区号（0 .. 分区数-1）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   bar 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       分区号越界。
 * @see XgStatusBar_AddSection()
 */
XgStatus XgStatusBar_RemoveSection(XgStatusBar bar, int32_t index);

/**
 * @brief 查询分区数。[STABLE]
 * @param[in]  bar 状态栏控件句柄。
 * @param[out] out 分区数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   bar 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgStatusBar_AddSection()
 */
XgStatus XgStatusBar_AskSectionCount(XgStatusBar bar, int32_t* out);

/**
 * @brief 设置分区文本。[STABLE]
 * @param[in] bar   状态栏控件句柄。
 * @param[in] index 分区号（0 .. 分区数-1）。
 * @param[in] text  文本（UTF-8；NUL 结尾；调用方保证调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   bar 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       分区号越界。
 * @see XgStatusBar_AskText()
 */
XgStatus XgStatusBar_SetText(XgStatusBar bar, int32_t index, const char* text);

/**
 * @brief 查询分区文本。[STABLE]
 * @param[in]  bar   状态栏控件句柄。
 * @param[in]  index 分区号（0 .. 分区数-1）。
 * @param[out] out   分区文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len   文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   bar/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       分区号越界。
 * @see XgStatusBar_SetText()
 */
XgStatus XgStatusBar_AskText(XgStatusBar bar, int32_t index, const char** out, int32_t* len);

/**
 * @brief 设置分区伸缩比。[STABLE]
 * @param[in] bar     状态栏控件句柄。
 * @param[in] index   分区号（0 .. 分区数-1）。
 * @param[in] stretch 伸缩比（>= 0；0 表示不参与多余空间分配）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   bar 无效或 stretch 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       分区号越界。
 * @note 伸缩比是**相对权重**：多余空间按各分区伸缩比之和的比例分配。
 * @see XgStatusBar_AskStretch()
 */
XgStatus XgStatusBar_SetStretch(XgStatusBar bar, int32_t index, float stretch);

/**
 * @brief 查询分区伸缩比。[STABLE]
 * @param[in]  bar    状态栏控件句柄。
 * @param[in]  index  分区号（0 .. 分区数-1）。
 * @param[out] out    伸缩比（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   bar/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       分区号越界。
 * @see XgStatusBar_SetStretch()
 */
XgStatus XgStatusBar_AskStretch(XgStatusBar bar, int32_t index, float* out);

/**
 * @brief 查询分区矩形。[STABLE]
 * @param[in]  bar   状态栏控件句柄。
 * @param[in]  index 分区号（0 .. 分区数-1）。
 * @param[out] out   分区矩形（控件局部坐标；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   bar/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       分区号越界。
 * @note 未完成布局时返回空矩形（宽或高为 0）。
 * @see XgStatusBar_SetStretch()
 */
XgStatus XgStatusBar_AskSectionRect(XgStatusBar bar, int32_t index, XgRectF* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_STATUSBAR_H */
