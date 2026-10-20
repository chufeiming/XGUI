/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   LayoutMgr.h
 *  模块:   layout（L6 布局） / layoutmgr（内置布局管理器注册与创建）
 *  职责:   内置布局管理器的种类枚举、创建、绑定与查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **布局管理器是约束图的预设，不是第二套求解器**（08 篇 §4）：Flex 不是
 *      "另一套布局"，而是**约束图的特定形状**——它的所有语义都能在约束图里
 *      表达。好处是"一个 Flex 容器里嵌一个 Grid"不会遇到"两套布局系统语义
 *      打架"的问题，这是 Qt（QBoxLayout vs QGridLayout 互不嵌套友好）与 CSS
 *      Flex/Grid（规范不兼容，只能二选一）都踩过的坑。
 *
 *      **管理器是挂在控件上的可替换对象**（09 篇 §2.3）：控件至多持有一个
 *      布局管理器，替换它不改变控件本身。这样"同一棵树换布局策略"不需要
 *      重建控件——这是 GTK3 时代 GtkBox child properties 做不到的。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/layout（仅允许向下依赖）
 *  导出:   XgLayoutKind、XgLayoutMgr_*
 *  不变量: 一个控件至多绑定一个布局管理器；替换管理器不改变控件身份
 *  线程:   thread-affine（布局管理器绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *      2026-10-20  rev2  追加 XgLayoutMgr_Release（布局对象表按创建累积，
 *                       无释放口 ⇒ 宿主不释放则线性增长）
 *============================================================================*/
#ifndef XGUI_LAYOUT_LAYOUTMGR_H
#define XGUI_LAYOUT_LAYOUTMGR_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 内置布局管理器种类（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgLayoutKind {
    XG_LAYOUT_KIND_STACK     = 0,  ///< 叠放：所有子节点四边钉到容器（页面/弹层）
    XG_LAYOUT_KIND_BOX_H     = 1,  ///< 水平盒：子节点依次排列，间隙均分
    XG_LAYOUT_KIND_BOX_V     = 2,  ///< 垂直盒：子节点依次排列，间隙均分
    XG_LAYOUT_KIND_FLEX      = 3,  ///< 弹性盒：盒 + grow/shrink/basis + wrap
    XG_LAYOUT_KIND_GRID      = 4,  ///< 网格：二维行列轨道，单元格可跨行跨列
    XG_LAYOUT_KIND_ANCHOR    = 5,  ///< 锚定：子节点相对锚点定位（浮层/角标）
    XG_LAYOUT_KIND_SPLITTER  = 6   ///< 分离器：盒 + 可拖动分隔条（侧栏）
} XgLayoutKind;

/**
 * @brief 创建一个内置布局管理器。[STABLE]
 * @param[in]  kind 布局管理器种类。
 * @param[out] out  新建的管理器句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   kind 非法或 out 为空。
 * @retval XG_OOM         内存不足或超出 Arena 配额。
 * @retval XG_UNSUPPORTED 该种类在当前构建中未启用。
 * @note 新建的管理器**未绑定任何控件**；用 XgLayoutMgr_SetLayout() 绑定。
 * @see XgLayoutMgr_SetLayout()
 */
XgStatus XgLayoutMgr_Create(XgLayoutKind kind, XgLayout* out);

/**
 * @brief 把布局管理器绑定到控件。[STABLE]
 * @param[in] widget 目标控件句柄。
 * @param[in] layout 布局管理器句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget 或 layout 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_IN_USE       布局管理器已被其他控件占用。
 * @note 绑定会触发该控件的**子树级失效**与一次重排。
 * @see XgLayoutMgr_AskLayout()
 */
XgStatus XgLayoutMgr_SetLayout(XgHandle widget, XgLayout layout);

/**
 * @brief 查询控件绑定的布局管理器。[STABLE]
 * @param[in]  widget 控件句柄。
 * @param[out] out    布局管理器句柄（无布局时为 XG_HANDLE_NULL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgLayoutMgr_SetLayout()
 */
XgStatus XgLayoutMgr_AskLayout(XgHandle widget, XgLayout* out);

/**
 * @brief 查询布局管理器的种类。[STABLE]
 * @param[in]  layout 布局管理器句柄。
 * @param[out] out    种类（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgLayoutMgr_Create()
 */
XgStatus XgLayoutMgr_AskKind(XgLayout layout, XgLayoutKind* out);

/**
 * @brief 列出当前构建支持的内置布局管理器种类。[STABLE]
 * @param[out] buf      接收种类数组的缓冲区（可空，仅查询数量）。
 * @param[in]  cap      缓冲区容量（元素个数）。
 * @param[out] outCount 种类数量。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM outCount 为空。
 * @retval XG_OVERFLOW  容量不足（**已写入需求数**；buf 内容不可依赖）。
 * @note 两段式查询：buf 传 NULL 且 cap 传 0 可只取数量。
 * @see XgLayoutKind
 */
XgStatus XgLayoutMgr_ListKinds(XgLayoutKind* buf, int32_t cap, int32_t* outCount);

/**
 * @brief 释放布局对象。[STABLE]
 * @param[in] layout 布局对象句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    layout 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **幂等**：已释放的布局对象返回 `XG_STALE_HANDLE`。
 * @warning 布局对象表按创建累积 ⇒ 宿主若不释放，**表会随布局数线性增长**。
 * @see XgLayoutMgr_Create()
 */
XgStatus XgLayoutMgr_Release(XgLayout layout);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_LAYOUT_LAYOUTMGR_H */
