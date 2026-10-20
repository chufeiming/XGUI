/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Flex.h
 *  模块:   layout（L6 布局） / flex（弹性盒管理器与其属性）
 *  职责:   Flex 布局管理器的方向/换行/对齐属性与子项伸缩属性
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **Flex 是约束图的特定形状，不是第二套求解器**（08 篇 §4.2）：一条
 *      `flex-direction: row` 展开为约束边——每个子节点 `START(子) >= END(前一个子)
 *      + gap`（链式）、`END(子) <= START(容器) - padEnd`（不越界）、`grow: N` 为
 *      剩余空间的**软约束 + 权重**、`flex-basis` 为子节点的首选宽度、
 *      `align-items` 为交叉轴上的软约束。所有语义都能在约束图里表达 ⇒
 *      **不需要第二套求解器** ⇒ Flex 容器里嵌 Grid 不会语义打架。
 *
 *      **grow/shrink/basis 三个值缺一不可**（08 篇 §4.2）：basis 是"首选宽度"
 *      （等价于 Measure 的 preferred），grow 是"剩余空间按比例分"，shrink 是
 *      "空间不足时按比例压缩"。只有 grow 没有 shrink，界面在窄屏下会溢出；
 *      只有 shrink 没有 grow，界面在宽屏下不会填满。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/layoutmgr（仅允许向下依赖）
 *  导出:   XgFlexDirection、XgFlexWrap、XgFlexJustify、XgFlexAlign、XgFlexItem、
 *          XgFlex_*
 *  不变量: grow/shrink 均 >= 0；basis >= 0；order 为有符号且同父容器内唯一
 *  线程:   thread-affine（Flex 管理器绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *============================================================================*/
#ifndef XGUI_LAYOUT_FLEX_H
#define XGUI_LAYOUT_FLEX_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// Flex 主轴方向（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgFlexDirection {
    XG_FLEX_ROW            = 0,  ///< 水平，从起始边到终止边
    XG_FLEX_COLUMN         = 1,  ///< 垂直，从起始边到终止边
    XG_FLEX_ROW_REVERSE    = 2,  ///< 水平反向
    XG_FLEX_COLUMN_REVERSE = 3   ///< 垂直反向
} XgFlexDirection;

/// Flex 换行策略（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgFlexWrap {
    XG_FLEX_WRAP_NONE        = 0,  ///< 不换行（溢出）
    XG_FLEX_WRAP             = 1,  ///< 换行
    XG_FLEX_WRAP_REVERSE     = 2   ///< 反向换行
} XgFlexWrap;

/// Flex 主轴对齐（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgFlexJustify {
    XG_FLEX_JUSTIFY_START        = 0,  ///< 起始边对齐
    XG_FLEX_JUSTIFY_END          = 1,  ///< 终止边对齐
    XG_FLEX_JUSTIFY_CENTER       = 2,  ///< 居中
    XG_FLEX_JUSTIFY_SPACE_BETWEEN = 3, ///< 空间均匀分布在子项之间
    XG_FLEX_JUSTIFY_SPACE_AROUND = 4, ///< 空间均匀分布在子项两侧
    XG_FLEX_JUSTIFY_SPACE_EVENLY = 5  ///< 空间均匀分布（含首尾）
} XgFlexJustify;

/// Flex 交叉轴对齐（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgFlexAlign {
    XG_FLEX_ALIGN_AUTO      = 0,  ///< 跟随容器
    XG_FLEX_ALIGN_START     = 1,  ///< 起始边对齐
    XG_FLEX_ALIGN_END       = 2,  ///< 终止边对齐
    XG_FLEX_ALIGN_CENTER    = 3,  ///< 居中
    XG_FLEX_ALIGN_STRETCH   = 4,  ///< 拉伸填满交叉轴
    XG_FLEX_ALIGN_BASELINE  = 5   ///< 基线对齐（仅交叉轴为垂直时有效）
} XgFlexAlign;

/// Flex 子项属性（每子节点一份）[STABLE]
typedef struct XgFlexItem {
    float    grow;      ///< 剩余空间的分配权重（>= 0；0 = 不参与伸展）
    float    shrink;    ///< 空间不足时的压缩权重（>= 0；0 = 不压缩）
    float    basis;     ///< 首选尺寸（>= 0；0 表示用控件的 preferred 尺寸）
    int32_t  order;     ///< 排列次序（同父容器内唯一；小者在前）
    XgFlexAlign alignSelf; ///< 交叉轴对齐覆盖（XG_FLEX_ALIGN_AUTO = 跟随容器）
} XgFlexItem;

/**
 * @brief 设置 Flex 主轴方向。[STABLE]
 * @param[in] layout Flex 布局管理器句柄。
 * @param[in] dir    主轴方向。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效或 dir 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 设置后触发该容器的子树级失效与一次重排。
 * @see XgFlex_SetJustify()
 */
XgStatus XgFlex_SetDirection(XgLayout layout, XgFlexDirection dir);

/**
 * @brief 设置 Flex 换行策略。[STABLE]
 * @param[in] layout Flex 布局管理器句柄。
 * @param[in] wrap   换行策略。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效或 wrap 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgFlex_SetDirection()
 */
XgStatus XgFlex_SetWrap(XgLayout layout, XgFlexWrap wrap);

/**
 * @brief 设置 Flex 主轴对齐。[STABLE]
 * @param[in] layout   Flex 布局管理器句柄。
 * @param[in] justify  主轴对齐方式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效或 justify 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgFlex_SetAlign()
 */
XgStatus XgFlex_SetJustify(XgLayout layout, XgFlexJustify justify);

/**
 * @brief 设置 Flex 交叉轴对齐。[STABLE]
 * @param[in] layout Flex 布局管理器句柄。
 * @param[in] align  交叉轴对齐方式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效或 align 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgFlex_SetJustify()
 */
XgStatus XgFlex_SetAlign(XgLayout layout, XgFlexAlign align);

/**
 * @brief 设置 Flex 间隙（主轴上相邻子项之间的间距）。[STABLE]
 * @param[in] layout Flex 布局管理器句柄。
 * @param[in] gap    间隙（逻辑像素；负值按 0 处理）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgFlex_SetDirection()
 */
XgStatus XgFlex_SetGap(XgLayout layout, float gap);

/**
 * @brief 设置某个子节点的 Flex 属性。[STABLE]
 * @param[in] layout Flex 布局管理器句柄。
 * @param[in] child  子节点控件句柄。
 * @param[in] item   子项属性。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout/child/item 无效，或 grow/shrink/basis 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_ALREADY_EXISTS 同父容器内已存在相同 order 的子项。
 * @note 子项属性按 (布局管理器, 子节点) 二元组保存；子节点换父时属性随之迁移。
 * @see XgFlex_AskItem()
 */
XgStatus XgFlex_SetItem(XgLayout layout, XgHandle child, const XgFlexItem* item);

/**
 * @brief 查询某个子节点的 Flex 属性。[STABLE]
 * @param[in]  layout Flex 布局管理器句柄。
 * @param[in]  child  子节点控件句柄。
 * @param[out] out    子项属性（未设置过时返回默认值：grow=0/shrink=1/basis=0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout/child 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 默认 shrink 为 1：空间不足时**默认允许压缩**（否则界面会溢出）。
 * @see XgFlex_SetItem()
 */
XgStatus XgFlex_AskItem(XgLayout layout, XgHandle child, XgFlexItem* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_LAYOUT_FLEX_H */
