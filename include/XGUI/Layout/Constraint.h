/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Constraint.h
 *  模块:   layout（L6 布局） / constraint（约束结构与约束图增删查）
 *  职责:   约束边结构、轴/边/关系枚举与约束图的增删查接口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **约束是声明式的边，求解是统一的图问题**（08 篇 §1）：Qt 的
 *      `sizeHint/minimumSize/maximumSize` 三个数表达不了"搜索框宽度 = 标签宽度
 *      + 间距，且不小于输入框最小宽度"这类真实关系，于是复杂布局必须子类化
 *      `QWidget`，正确性完全依赖子类化者的经验，**框架无法验证**。约束图把
 *      这三件事变成数据。
 *
 *      **约束作用在"边"上而非"点"上**（08 篇 §3.2）："按钮贴在右边距" =
 *      `END(按钮) == END(容器) - 8`（边到边）。边到边的关系是**局部的**——
 *      兄弟之间的约束不需要经过父级传递尺寸，这是它能表达"依赖兄弟"的根因。
 *
 *      **强度（strength）不可省**（08 篇 §3.3）：真实布局里有软约束（"尽量
 *      居中"）与硬约束（"必须贴边"）。只有一种强度时，冲突无法表达——这正是
 *      Qt `sizeHint` 体系下布局冲突只能靠"程序员自己算清楚"的原因。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle（仅允许向下依赖）
 *  导出:   XgConstraintKind、XgAxis、XgEdge、XgConstraint、XgConstraint_*、
 *          XG_CONSTRAINT_FLAG_*
 *  不变量: 约束的 from/to 必须在同一父容器下（08 篇 Q2 未决前按此限制）；
 *          strength ∈ [0,1]；to 为 XG_HANDLE_NULL 时表示参照父容器
 *  线程:   thread-affine（约束图绑定所属容器的创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *============================================================================*/
#ifndef XGUI_LAYOUT_CONSTRAINT_H
#define XGUI_LAYOUT_CONSTRAINT_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 约束关系类型（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgConstraintKind {
    XG_CONSTRAINT_EQUAL   = 0,  ///< from == to
    XG_CONSTRAINT_LESS    = 1,  ///< from <= to
    XG_CONSTRAINT_GREATER = 2,  ///< from >= to
    XG_CONSTRAINT_ADD     = 3,  ///< from == to + delta
    XG_CONSTRAINT_PERCENT = 4   ///< from == to * ratio
} XgConstraintKind;

/// 约束作用轴（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgAxis {
    XG_AXIS_H = 0,  ///< 水平轴
    XG_AXIS_V = 1   ///< 垂直轴
} XgAxis;

/// 约束作用的边（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgEdge {
    XG_EDGE_START    = 0,  ///< 起点（水平=左，垂直=上）
    XG_EDGE_END      = 1,  ///< 终点（水平=右，垂直=下）
    XG_EDGE_CENTER   = 2,  ///< 中心
    XG_EDGE_BASELINE = 3   ///< 基线（仅垂直轴有效）
} XgEdge;

/// 约束标志位（位掩码；只追加不复用）[STABLE]
#define XG_CONSTRAINT_FLAG_SOLVE   0x00000001u  ///< 参与本轮求解
#define XG_CONSTRAINT_FLAG_BREAKABLE 0x00000002u ///< 允许在冲突时被放弃（软约束）

/// 约束边（声明式的关系描述）[STABLE]
typedef struct XgConstraint {
    XgHandle       from;      ///< 施加约束的控件
    XgAxis         axis;      ///< 作用轴
    XgEdge         fromEdge;  ///< from 的哪条边
    XgHandle       to;        ///< 被参照的控件（XG_HANDLE_NULL 表示父容器）
    XgEdge         toEdge;    ///< to 的哪条边
    XgConstraintKind kind;    ///< 关系类型
    float          delta;     ///< 间距/偏移（ADD 关系用）
    float          ratio;     ///< 比例（PERCENT 关系用）
    float          strength;  ///< 强度：0=弱（可违反），1=强（不可违反）
    uint32_t       flags;     ///< 行为标志（见 XG_CONSTRAINT_FLAG_*）
} XgConstraint;

/**
 * @brief 向容器追加一条约束。[STABLE]
 * @param[in] container 容器控件句柄（约束图的宿主）。
 * @param[in] c         约束描述。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   container 或 c 为空，或 c 字段非法（strength 越界等）。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_ALREADY_EXISTS 同一条约束已存在。
 * @note 追加约束**不立即求解**；求解由 XgLayout_Solve() 统一触发。
 * @warning from 与 to 必须处于同一父容器下（08 篇 Q2 的待裁定约束）。
 * @see XgLayout_Solve()
 */
XgStatus XgConstraint_Add(XgHandle container, const XgConstraint* c);

/**
 * @brief 从容器移除一条约束。[STABLE]
 * @param[in] container 容器控件句柄。
 * @param[in] c         要移除的约束描述（按值比较，flags 不参与比较）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   container 或 c 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   容器中无此约束。
 * @note 移除后需重新求解才能反映到几何。
 * @see XgConstraint_Add()
 */
XgStatus XgConstraint_Remove(XgHandle container, const XgConstraint* c);

/**
 * @brief 列出容器的全部约束。[STABLE]
 * @param[in]  container 容器控件句柄。
 * @param[out] buf       接收约束数组的缓冲区（可空，仅查询数量）。
 * @param[in]  cap       缓冲区容量（元素个数）。
 * @param[out] outCount  约束数量。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   container 无效或 outCount 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_OVERFLOW    容量不足（**已写入需求数**；buf 内容不可依赖）。
 * @note 两段式查询：buf 传 NULL 且 cap 传 0 可只取数量。
 * @see XgConstraint_Add()
 */
XgStatus XgConstraint_Ask(XgHandle container, XgConstraint* buf,
                          int32_t cap, int32_t* outCount);

/**
 * @brief 清除容器的全部约束。[STABLE]
 * @param[in] container 容器控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   container 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 容器销毁时自动调用；正常路径不应显式调用。
 * @see XgConstraint_Add()
 */
XgStatus XgConstraint_Clear(XgHandle container);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_LAYOUT_CONSTRAINT_H */
