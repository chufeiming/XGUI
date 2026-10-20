/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   View.h
 *  模块:   widget（L7 控件与样式） / view（虚拟化视图与行委托）
 *  职责:   虚拟化数据视图的行数、委托工厂、窗口余量与节点回收
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **数据项数量与物化节点数量解耦**（09 篇 §8.1）：概念行数可达 10^6，
 *      物化节点数只有"可见窗口 + 余量"。被滚出窗口的行**回收进复用池**
 *      （不销毁）——销毁+重建一个节点的成本（分配、样式编译、a11y 注册、
 *      布局子树）远高于重新绑定。
 *
 *      **回收必须触发样式与 a11y 的重算**（09 篇 §8.1）：这是回收机制引入的
 *      新失效路径，必须与"样式表变化"正交建模，否则会出现"旧行的名字念在
 *      新行上"的串行 bug。
 *
 *      **委托是"如何把一行变成一个节点"的可替换策略**（09 篇 §8.2）：本引擎
 *      **不引入 MVC 模型层**——00 篇 §3.1 的核心纪律是"机制进核心，语义交
 *      上层"，数据绑定属应用层。视图只提供"按索引产出一个节点"的口子。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/class、widget/widget（仅允许向下依赖）
 *  导出:   XgView、XgViewItemFactoryFn、XgViewStats、XgView_*
 *  不变量: 物化节点数 <= 可见行数 + 2*overscan（不含 AT 驻留的额外节点）；
 *          池中节点不持有任何行数据；回收/绑定不改变节点的结构性属性
 *  线程:   thread-affine（视图绑定创建线程；委托工厂在视图的亲和线程上调用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *      2026-10-20  rev2  追加 XgView_Destroy / XgView_Update 与 XgViewStats.measureCount
 *                       （清偿 09 篇 §12.1 E2-4 ③：视图只创建不回收 ⇒ 状态随视图数线性增长）
 *============================================================================*/
#ifndef XGUI_WIDGET_VIEW_H
#define XGUI_WIDGET_VIEW_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Class.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 虚拟化视图句柄 [STABLE]
typedef XgHandle XgView;

/**
 * @brief 行委托工厂类型（按索引产出或更新一个行节点）。[STABLE]
 * @param[in]  view    视图句柄。
 * @param[in]  index   行索引（0 .. itemCount-1）。
 * @param[out] outNode 该行对应的节点句柄（失败时不写）。
 * @param[in]  user    注册时传入的用户数据。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_WIDGET_VIEW_RANGE_INVALID index 越界。
 * @note 工厂在**视图的亲和线程**上被调用；返回的节点被视图接管生命周期。
 * @see XgView_SetItemFactory()
 */
typedef XgStatus (*XgViewItemFactoryFn)(XgView view, int64_t index,
                                         XgWidget* outNode, void* user);

/// 虚拟化统计（可观测性）[STABLE]
typedef struct XgViewStats {
    int64_t itemCount;      ///< 概念行数
    int64_t materializedCount;///< 当前物化节点数
    int64_t pooledCount;    ///< 池中空闲节点数
    int64_t recycleCount;   ///< 累计回收次数
    int64_t rebindCount;    ///< 累计重新绑定次数
    int64_t visibleFirst;   ///< 当前可见窗口的首行索引
    int64_t visibleLast;    ///< 当前可见窗口的末行索引
    int64_t measureCount;   ///< 累计测量次数（= 委托工厂调用次数）
} XgViewStats;

/**
 * @brief 创建虚拟化视图。[STABLE]
 * @param[in]  kind   视图的控件种类（通常为 XG_WIDGET_KIND_VIEW）。
 * @param[in]  parent 父控件句柄（XG_HANDLE_NULL 表示先创建为游离视图）。
 * @param[out] out    新建视图句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   out 为空或 kind 非法。
 * @retval XG_OOM         内存不足或超出 Arena 配额。
 * @retval XG_STALE_HANDLE 父句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 父控件不属于当前线程。
 * @see XgView_SetItemFactory()
 */
XgStatus XgView_Create(XgWidgetKind kind, XgHandle parent, XgView* out);

/**
 * @brief 设置概念行数。[STABLE]
 * @param[in] view  视图句柄。
 * @param[in] count 概念行数（>= 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效或 count 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 行数变化会触发视图子树的重排与重绘。
 * @see XgView_AskItemCount()
 */
XgStatus XgView_SetItemCount(XgView view, int64_t count);

/**
 * @brief 查询概念行数。[STABLE]
 * @param[in]  view 视图句柄。
 * @param[out] out  概念行数。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgView_SetItemCount()
 */
XgStatus XgView_AskItemCount(XgView view, int64_t* out);

/**
 * @brief 设置行委托工厂。[STABLE]
 * @param[in] view  视图句柄。
 * @param[in] fn    委托工厂（可空 ⇒ 使用内置模板）。
 * @param[in] user  用户数据（工厂回调时原样回传）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 工厂在**视图的亲和线程**上被调用；回调内的重入调用受限。
 * @see XgViewItemFactoryFn
 */
XgStatus XgView_SetItemFactory(XgView view, XgViewItemFactoryFn fn, void* user);

/**
 * @brief 设置窗口余量（额外物化的行数）。[STABLE]
 * @param[in] view     视图句柄。
 * @param[in] overscan 额外物化行数（>= 0；默认 2）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效或 overscan 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 余量太小会在快速滚动时露出空白。
 * @see XgView_AskStats()
 */
XgStatus XgView_SetOverscan(XgView view, int32_t overscan);

/**
 * @brief 查询当前可见窗口的行区间。[STABLE]
 * @param[in]  view      视图句柄。
 * @param[out] outFirst 首行索引（失败时不写）。
 * @param[out] outLast  末行索引（含；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效或 outFirst/outLast 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_WIDGET_VIEW_RANGE_INVALID 行区间非法（越界或 first > last）。
 * @see XgView_AskStats()
 */
XgStatus XgView_AskVisibleRange(XgView view, int64_t* outFirst, int64_t* outLast);

/**
 * @brief 取虚拟化统计。[STABLE]
 * @param[in]  view 视图句柄。
 * @param[out] out  统计快照（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 纯查询，无副作用。
 * @see XgViewStats
 */
XgStatus XgView_AskStats(XgView view, XgViewStats* out);

/**
 * @brief 销毁视图并释放其全部内部资源。[STABLE]
 * @param[in] view 视图句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    view 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **幂等**：已销毁的视图返回 XG_STALE_HANDLE。
 * @warning 视图**只创建不回收**是冻结头的原状（缺口）⇒ 宿主若不调用本函数，
 *          视图状态会随视图数线性增长。
 */
XgStatus XgView_Destroy(XgView view);

/**
 * @brief 重新同步视图的可见窗口（绘制前调用）。[STABLE]
 * @param[in] view 视图句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    view 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 可见窗口由**滚动位置 + 视口高 + 行高**三者决定；宿主滚动后调用本函数
 *       可让物化节点与新窗口对齐（否则要等到下一次查询可见区间才同步）。
 * @see XgView_AskVisibleRange()
 */
XgStatus XgView_Update(XgView view);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_VIEW_H */
