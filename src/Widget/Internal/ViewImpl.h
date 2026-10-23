/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ViewImpl.h
 *  模块:   widget（L7 控件与样式） / view（虚拟化视图内部实现）
 *  职责:   虚拟化视图的内部几何注入、内部统计与注册表清理（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgView_*` 七个冻结导出。
 *      **为什么需要内部几何注入口**：可见区间的计算公式是
 *      `first = floor(scrollOffset / rowHeight)`、
 *      `last = first + ceil(viewportHeight / rowHeight) - 1`，三个输入分别来自
 *      **L6 的滚动位置**（`XgScroll_AskOffset`）、**L7 的控件矩形**
 *      （`XgWidget_AskBounds`）与**L7 的样式默认值**（行高）。三者在 L6/L7
 *      实现落地前都不可得，于是视图需要一个**回退值**来源，否则它连一个
 *      确定的行为都没有。注入接口只写回退值：真实几何一旦可得即以真实几何
 *      为准（`XgIView_SetGeometry` 注入的值不会被当成权威来源）。
 *
 *      **白盒测试的价值**：测试目标被显式允许 include Internal 私有头
 *      （tests/CMakeLists.txt 的白盒说明），于是"可见区间跟随滚动位置"这一
 *      条契约**可以被断言**，而不必等 L6 滚动容器先落地。
 *
 *      **没有公共销毁接口是已知缺口**：`View.h` 的七个冻结导出里**没有**
 *      `XgView_Destroy`，因此视图对象只能创建不能回收。本头提供
 *      `XgIView_Destroy()` 供 L7 控件层在控件销毁时调用，并提供
 *      `XgIView_ResetRegistry()` 供测试清理。缺口已登记为契约问题。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/view（仅允许向下依赖）
 *  导出:   XgIViewGeometry、XgIViewInternalStats、XgIView_SetGeometry、
 *          XgIView_AskGeometry、XgIView_AskInternalStats、XgIView_Destroy、
 *          XgIView_ResetRegistry
 *  不变量: 注入几何的三个分量均 > 0（scrollOffset 可为 0）；视图状态由其
 *          亲和线程独占访问；注册表清理后无残留视图
 *  线程:   thread-affine（视图相关接口绑定视图的亲和线程；注册表清理需在
 *          无视图在用时调用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 虚拟化视图真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_VIEWIMPL_H
#define XGUI_WIDGET_INTERNAL_VIEWIMPL_H

#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/View.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 视图的视口几何（内部；回退值而非权威来源）[INTERNAL]
typedef struct XgIViewGeometry {
    int32_t structSize;    ///< 结构大小（向前兼容守卫）
    float   rowHeight;     ///< 行高（逻辑像素；> 0）
    float   viewportHeight;///< 视口高（逻辑像素；> 0）
    float   scrollOffset;  ///< 垂直滚动偏移（逻辑像素；>= 0）
} XgIViewGeometry;

/// 视图的内部统计（补充冻结头未承载的计数）[INTERNAL]
typedef struct XgIViewInternalStats {
    int32_t structSize;      ///< 结构大小（向前兼容守卫）
    int64_t factoryCallCount;///< 累计委托工厂调用次数（"测量次数"）
    int64_t windowFirst;     ///< 物化窗口首行（含）
    int64_t windowLast;      ///< 物化窗口末行（含）
    int64_t nodeCapacity;    ///< 节点缓冲容量
    int64_t poolCapacity;    ///< 复用池容量
} XgIViewInternalStats;

/**
 * @brief 注入视图的视口几何（回退值）。[INTERNAL]
 * @param[in] view     视图句柄。
 * @param[in] geometry 几何参数（structSize 必须与本头一致）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效，或 geometry 的字段非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 注入值是**回退值**：L6/L7 的真实几何可得时以真实几何为准。
 */
XgStatus XgIView_SetGeometry(XgView view, const XgIViewGeometry* geometry);

/**
 * @brief 查询视图当前的视口几何。[INTERNAL]
 * @param[in]  view 视图句柄。
 * @param[out] out  几何参数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 */
XgStatus XgIView_AskGeometry(XgView view, XgIViewGeometry* out);

/**
 * @brief 查询视图的内部统计。[INTERNAL]
 * @param[in]  view 视图句柄。
 * @param[out] out  内部统计（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 */
XgStatus XgIView_AskInternalStats(XgView view, XgIViewInternalStats* out);

/**
 * @brief 销毁视图并释放其全部内部资源。[INTERNAL]
 * @param[in] view 视图句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   view 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 幂等：已销毁的视图返回 XG_STALE_HANDLE。
 */
XgStatus XgIView_Destroy(XgView view);

/**
 * @brief 清空视图注册表（测试清理用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 释放全部视图状态；调用后既有视图句柄一律失效。
 */
XgStatus XgIView_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_VIEWIMPL_H */
