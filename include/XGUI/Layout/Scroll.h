/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Scroll.h
 *  模块:   layout（L6 布局） / scroll（滚动容器与虚拟化策略）
 *  职责:   滚动容器的轴、范围、偏移、锚点保持与虚拟化估算策略
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **滚动容器不布局全部子节点**（08 篇 §7.1）：它只测量"可见区 + overscan"
 *      内的子节点，未测量的子节点用**估算尺寸**占位。估算尺寸必须**可修正**
 *      （08 篇 §7.2）——滚到该处时用真实测量替换估算，位置随之修正。
 *
 *      **锚点保持是虚拟化列表不"跳动"的关键**（08 篇 §7.2）：记录"当前可见的
 *      第一项 + 它相对视口顶部的偏移"，重排后按新几何重新对齐。若不保持锚点，
 *      滚到第 50 项时上方项的真实高度与估算不同 ⇒ 列表整体跳动，用户丢失
 *      位置——这是虚拟化列表最常见的缺陷。
 *
 *      **滚动位置以逻辑坐标存储**（08 篇 §7.2）：缩放/DPI 变化后位置不漂移。
 *      这要求内核在缩放变化时按比例换算，而不是把设备像素直接沿用。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/rect（仅允许向下依赖）
 *  导出:   XgScrollAxis、XgScrollStrategy、XgScrollAnchor、XgScroll_*
 *  不变量: offset ∈ [min, max]；min <= max；overscan >= 0
 *  线程:   thread-affine（滚动容器绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *      2026-10-20  rev2  追加 XgScroll_Release（容器销毁时释放其滚动状态；
 *                       滚动状态按句柄索引存放，不释放会随容器创建线性增长）
 *============================================================================*/
#ifndef XGUI_LAYOUT_SCROLL_H
#define XGUI_LAYOUT_SCROLL_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 滚动轴（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgScrollAxis {
    XG_SCROLL_AXIS_H = 0,  ///< 水平轴
    XG_SCROLL_AXIS_V = 1   ///< 垂直轴
} XgScrollAxis;

/// 虚拟化估算策略（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgScrollStrategy {
    XG_SCROLL_STRATEGY_FIXED   = 0,  ///< 固定尺寸：不测量未可见项
    XG_SCROLL_STRATEGY_ESTIMATE = 1, ///< 估算尺寸：按上次测量或均分估算
    XG_SCROLL_STRATEGY_MEASURE = 2   ///< 全量测量：精确但不做虚拟化
} XgScrollStrategy;

/// 滚动锚点（用于重排后保持视觉位置稳定）[STABLE]
typedef struct XgScrollAnchor {
    int32_t itemIndex;   ///< 锚点项索引
    float   itemOffset;  ///< 锚点项相对视口起点的偏移（逻辑像素）
} XgScrollAnchor;

/**
 * @brief 设置滚动轴的范围。[STABLE]
 * @param[in] scroll 滚动容器句柄。
 * @param[in] axis   滚动轴。
 * @param[in] min    最小偏移（逻辑像素）。
 * @param[in] max    最大偏移（逻辑像素；小于 min 时按 min 处理）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll 无效或 axis 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 范围变化会把当前偏移**夹到新范围内**（不报���）。
 * @see XgScroll_SetOffset()
 */
XgStatus XgScroll_SetRange(XgHandle scroll, XgScrollAxis axis, float min, float max);

/**
 * @brief 查询滚动轴的范围。[STABLE]
 * @param[in]  scroll 滚动容器句柄。
 * @param[in]  axis   滚动轴。
 * @param[out] outMin 最小偏移（失败时不写）。
 * @param[out] outMax 最大偏移（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll 无效或 outMin/outMax 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgScroll_SetRange()
 */
XgStatus XgScroll_AskRange(XgHandle scroll, XgScrollAxis axis,
                            float* outMin, float* outMax);

/**
 * @brief 设置滚动偏移。[STABLE]
 * @param[in] scroll 滚动容器句柄。
 * @param[in] axis   滚动轴。
 * @param[in] offset 目标偏移（逻辑像素；越界时夹到范围内）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll 无效或 axis 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 偏移以**逻辑坐标**存储，缩放变化时不漂移（08 篇 §7.2）。
 * @see XgScroll_AskOffset()
 */
XgStatus XgScroll_SetOffset(XgHandle scroll, XgScrollAxis axis, float offset);

/**
 * @brief 查询滚动偏移。[STABLE]
 * @param[in]  scroll 滚动容器句柄。
 * @param[in]  axis   滚动轴。
 * @param[out] out    当前偏移（逻辑像素）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgScroll_SetOffset()
 */
XgStatus XgScroll_AskOffset(XgHandle scroll, XgScrollAxis axis, float* out);

/**
 * @brief 设置虚拟化窗口余量（额外测量的项数）。[STABLE]
 * @param[in] scroll   滚动容器句柄。
 * @param[in] overscan 额外测量项数（>= 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll 无效或 overscan 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 余量太小会在快速滚动时露出空白；默认 2 项。
 * @see XgScroll_SetStrategy()
 */
XgStatus XgScroll_SetOverscan(XgHandle scroll, int32_t overscan);

/**
 * @brief 设置虚拟化估算策略。[STABLE]
 * @param[in] scroll   滚动容器句柄。
 * @param[in] strategy 估算策略。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll 无效或 strategy 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgScroll_SetOverscan()
 */
XgStatus XgScroll_SetStrategy(XgHandle scroll, XgScrollStrategy strategy);

/**
 * @brief 取当前滚动锚点（用于重排后恢复视觉位置）。[STABLE]
 * @param[in]  scroll 滚动容器句柄。
 * @param[out] out    锚点（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 无锚点时 itemIndex 为 -1。
 * @see XgScroll_RestoreAnchor()
 */
XgStatus XgScroll_AskAnchor(XgHandle scroll, XgScrollAnchor* out);

/**
 * @brief 按锚点恢复滚动位置。[STABLE]
 * @param[in] scroll 滚动容器句柄。
 * @param[in] anchor 锚点。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   scroll 无效或 anchor 的 itemIndex < -1。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 在布局重排**之后**调用；重排前调用无效果。
 * @see XgScroll_AskAnchor()
 */
XgStatus XgScroll_RestoreAnchor(XgHandle scroll, const XgScrollAnchor* anchor);

/**
 * @brief 释放某句柄的滚动状态（**滚动容器销毁时调用**）。[STABLE]
 * @param[in] scroll 滚动容器句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @note **幂等**：该句柄本就没有滚动状态时同样返回 XG_OK——销毁路径必须能
 *       无条件调用它。
 * @note **为什么需要**：滚动状态按**句柄**索引存放（本层在控件层之下，看不到
 *       控件对象表），若容器销毁时不释放，状态表会随容器创建**线性增长**。
 *       控件层在释放控件时调用本入口（L7 → L6 是合法的向下依赖）。
 */
XgStatus XgScroll_Release(XgHandle scroll);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_LAYOUT_SCROLL_H */
