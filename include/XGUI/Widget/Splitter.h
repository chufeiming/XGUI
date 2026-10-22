/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Splitter.h
 *  模块:   widget（L7 控件与样式） / splitter（分割器：分隔条、方向、拖拽与比例）
 *  职责:   分割器控件的面板集合、分隔条方向与尺寸比例、拖拽过程
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **拖拽是"三段式"的，不是"一个回调"**（09 篇 §4.2 的状态机纪律）：
 *      分割条的拖动必须区分"按下（开始）—移动（更新）—松开（结束）"。若把它
 *      压成"给我位置，我改比例"一个函数，实现者无法判断本次移动是拖拽中
 *      还是程序化设置，于是"用户拖到一半时布局重算把比例重置"这类缺陷
 *      无法被避免。故本头显式给出 Begin / DragTo / End 三段。
 *
 *      **比例用"尺寸数组"而非"百分比"**：面板尺寸以逻辑像素表达更贴近布局
 *      求解（17 篇的布局结果就是像素），百分比在多次换算后会累积误差。
 *      尺寸数组的语义是"期望值"，实际分配由布局求解器在总空间约束下裁定。
 *      禁止泛型属性包：分割器的语义是"面板 + 分隔条 + 方向 + 拖拽"，
 *      退化为属性包会让"比例"变成运行期查表，且拖拽三段无法表达。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（拖拽中置位 XG_STATE_DRAGGING、
 *      悬停置位 XG_STATE_HOVERED）、默认绘制（kind 默认实现，可经
 *      XgWidget_SetHooks 覆盖）、a11y 角色（GROUP；分隔条为 SEPARATOR）、
 *      样式属性（经 XgStyle_AskDefault 按 kind 取默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgSplitter、XgSplitterOrientation、XgSplitterHandleFlags、
 *          XG_ROLE_SPLITTER_DEFAULT、XgSplitter_*
 *  不变量: 面板数非负；尺寸数组长度恒等于面板数；拖拽中至多一个分隔条被激活
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *      2026-10-20  rev2  负责人冻结 E2-4 头；默认 a11y 角色改取 SPLITTER
 *      2026-10-23  rev3  「说明」4→3 段：合并「比例用尺寸数组而非百分比」与「禁止泛型属性包」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *============================================================================*/
#ifndef XGUI_WIDGET_SPLITTER_H
#define XGUI_WIDGET_SPLITTER_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 分割器控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：分割器**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_SPLITTER, parent, &w)` 创建后直接当作
/// `XgSplitter` 使用。不另设一套创建路径。
typedef XgHandle XgSplitter;

/// 分割器方向（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgSplitterOrientation {
    XG_SPLITTER_ORIENTATION_HORIZONTAL = 0,  ///< 水平排列：分隔条为竖线
    XG_SPLITTER_ORIENTATION_VERTICAL   = 1   ///< 垂直排列：分隔条为横线
} XgSplitterOrientation;

/// 分隔条标志位（位掩码；数值即 ABI，只追加不复用）[STABLE]
typedef enum XgSplitterHandleFlags {
    XG_SPLITTER_HANDLE_FLAG_NONE      = 0x0000,  ///< 无标志（零值哨兵）
    XG_SPLITTER_HANDLE_FLAG_COLLAPSIBLE = 0x0001, ///< 可双击折叠/展开该面板
    XG_SPLITTER_HANDLE_FLAG_RESIZABLE = 0x0002   ///< 可拖动改变尺寸（默认）
} XgSplitterHandleFlags;

/// 分割器控件的默认可访问角色 [STABLE]
///
/// 分割器本体取 SPLITTER；分隔条本身取 SEPARATOR。
#define XG_ROLE_SPLITTER_DEFAULT XG_A11Y_ROLE_SPLITTER

/**
 * @brief 追加一个面板。[STABLE]
 * @param[in]  splitter 分割器控件句柄。
 * @param[in]  widget   面板控件句柄。
 * @param[in]  size     面板期望尺寸（逻辑像素；<= 0 表示由布局裁定）。
 * @param[out] outIndex 新面板的面板号（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   splitter/widget/outIndex 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_ALREADY_EXISTS 同一控件已被本分割器占用。
 * @note 追加面板会重新求解分隔条位置。
 * @see XgSplitter_SetPaneSizes()
 */
XgStatus XgSplitter_AddPane(XgSplitter splitter, XgWidget widget, float size,
                              int32_t* outIndex);

/**
 * @brief 查询面板数。[STABLE]
 * @param[in]  splitter 分割器控件句柄。
 * @param[out] out     面板数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   splitter 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSplitter_AddPane()
 */
XgStatus XgSplitter_AskPaneCount(XgSplitter splitter, int32_t* out);

/**
 * @brief 设置分割器方向。[STABLE]
 * @param[in] splitter    分割器控件句柄。
 * @param[in] orientation 方向。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   splitter 无效或 orientation 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 切换方向会把已有面板尺寸按新方向的轴重新解释（宽度 ↔ 高度）。
 * @see XgSplitter_AskOrientation()
 */
XgStatus XgSplitter_SetOrientation(XgSplitter splitter, XgSplitterOrientation orientation);

/**
 * @brief 查询分割器方向。[STABLE]
 * @param[in]  splitter 分割器控件句柄。
 * @param[out] out      方向（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   splitter 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSplitter_SetOrientation()
 */
XgStatus XgSplitter_AskOrientation(XgSplitter splitter, XgSplitterOrientation* out);

/**
 * @brief 设置各面板的期望尺寸。[STABLE]
 * @param[in] splitter 分割器控件句柄。
 * @param[in] sizes    尺寸数组（长度须等于面板数；可空表示按等分重置）。
 * @param[in] count    尺寸数组长度（>= 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   splitter 无效，或 count 与面板数不符。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 尺寸是**期望值**：总空间不足时布局求解器按伸缩规则裁定实际尺寸。
 * @see XgSplitter_AskPaneSizes()
 */
XgStatus XgSplitter_SetPaneSizes(XgSplitter splitter, const float* sizes, int32_t count);

/**
 * @brief 查询各面板的期望尺寸（两段式查询）。[STABLE]
 * @param[in]  splitter 分割器控件句柄。
 * @param[out] buf      接收尺寸的缓冲区（可空，仅查询数量）。
 * @param[in]  cap      缓冲区容量（元素个数）。
 * @param[out] count    面板数（失败时不写；溢出时**写入需求数**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   splitter 或 count 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_OVERFLOW    容量不足（**已写入需求数**；buf 内容不可依赖）。
 * @note 两段式：buf 传 NULL 且 cap 传 0 可只取数量。
 * @see XgSplitter_SetPaneSizes()
 */
XgStatus XgSplitter_AskPaneSizes(XgSplitter splitter, float* buf, int32_t cap, int32_t* count);

/**
 * @brief 设置分隔条厚度。[STABLE]
 * @param[in] splitter 分割器控件句柄。
 * @param[in] width    分隔条厚度（逻辑像素；< 0 非法；0 表示用默认）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   splitter 无效或 width 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSplitter_AskHandleWidth()
 */
XgStatus XgSplitter_SetHandleWidth(XgSplitter splitter, float width);

/**
 * @brief 查询分隔条厚度。[STABLE]
 * @param[in]  splitter 分割器控件句柄。
 * @param[out] out      厚度（逻辑像素；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   splitter 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSplitter_SetHandleWidth()
 */
XgStatus XgSplitter_AskHandleWidth(XgSplitter splitter, float* out);

/**
 * @brief 开始拖动一个分隔条。[STABLE]
 * @param[in] splitter    分割器控件句柄。
 * @param[in] handleIndex 分隔条号（0 .. 面板数-2）。
 * @param[in] pos         指针位置（控件局部坐标；逻辑像素）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   splitter 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       分隔条号越界。
 * @retval XG_WIDGET_BUSY 已有分隔条处于拖拽中。
 * @note 拖拽期间置位 XG_STATE_DRAGGING；指针捕获由输入层负责。
 * @see XgSplitter_DragTo()
 */
XgStatus XgSplitter_BeginDrag(XgSplitter splitter, int32_t handleIndex, float pos);

/**
 * @brief 拖动中的位置更新。[STABLE]
 * @param[in] splitter 分割器控件句柄。
 * @param[in] pos      指针位置（控件局部坐标；逻辑像素）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   splitter 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_WIDGET_BUSY 当前不处于拖拽中（未 BeginDrag）。
 * @note 每次调用都会重新求解面板尺寸并请求重排。
 * @see XgSplitter_BeginDrag()
 */
XgStatus XgSplitter_DragTo(XgSplitter splitter, float pos);

/**
 * @brief 结束拖动。[STABLE]
 * @param[in] splitter 分割器控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   splitter 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 幂等：未在拖拽中时返回 XG_OK；结束时清位 XG_STATE_DRAGGING。
 * @see XgSplitter_BeginDrag()
 */
XgStatus XgSplitter_EndDrag(XgSplitter splitter);

/**
 * @brief 查询拖拽态。[STABLE]
 * @param[in]  splitter 分割器控件句柄。
 * @param[out] out      是否处于拖拽中（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   splitter 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSplitter_BeginDrag()
 */
XgStatus XgSplitter_AskDragging(XgSplitter splitter, bool* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_SPLITTER_H */
