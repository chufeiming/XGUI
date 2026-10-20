/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Progress.h
 *  模块:   widget（L7 控件与样式） / progress（进度条：值、范围与不确定态）
 *  职责:   进度条控件的取值范围、当前值与不确定态
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **不确定态是独立状态，不是"特殊值"**（14 篇 §7.1）：下载一个总量未知
 *      的文件时，"当前进度"根本不存在——把它表达成 value == 0 或
 *      value == max 会让上层无法区分"刚开始"与"总量未知"。故不确定态用
 *      **显式布尔**表达，而不是靠值的特判。
 *
 *      **值用 int64_t 而不是 float**：进度值常来自"已传输字节数 / 总字节数"
 *      这类整数量；用浮点会引入精度与舍入争议（本批次门禁禁止 `-Wdouble-
 *      promotion` 告警，整数路径更干净）。比例由内核按范围换算给出。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（进度条无交互状态机——它
 *      不接收指针事件；不确定态映射到 XG_STATE_BUSY）、默认绘制（kind 默认
 *      实现，可经 XgWidget_SetHooks 覆盖）、a11y 角色（PROGRESS_BAR）、
 *      样式属性（经 XgStyle_AskDefault 按 kind 取默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgProgress、XG_ROLE_PROGRESS_DEFAULT、XgProgress_*
 *  不变量: 最大值 >= 最小值；不确定态下当前值无意义（保留上次值但不参与绘制）
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *============================================================================*/
#ifndef XGUI_WIDGET_PROGRESS_H
#define XGUI_WIDGET_PROGRESS_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 进度条控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：进度条**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_PROGRESS, parent, &w)` 创建后直接当作
/// `XgProgress` 使用。不另设一套创建路径。
typedef XgHandle XgProgress;

/// 进度条控件的默认可访问角色 [STABLE]
#define XG_ROLE_PROGRESS_DEFAULT XG_A11Y_ROLE_PROGRESS_BAR

/**
 * @brief 设置取值范围。[STABLE]
 * @param[in] progress 进度条控件句柄。
 * @param[in] minimum  最小值。
 * @param[in] maximum  最大值（>= minimum）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   progress 无效，或 maximum 小于 minimum。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 范围变化会把当前值夹到新范围内（不报错）。
 * @see XgProgress_AskRange()
 */
XgStatus XgProgress_SetRange(XgProgress progress, int64_t minimum, int64_t maximum);

/**
 * @brief 查询取值范围。[STABLE]
 * @param[in]  progress  进度条控件句柄。
 * @param[out] outMin    最小值（失败时不写）。
 * @param[out] outMax    最大值（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   progress 无效，或 outMin/outMax 至少一个为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgProgress_SetRange()
 */
XgStatus XgProgress_AskRange(XgProgress progress, int64_t* outMin, int64_t* outMax);

/**
 * @brief 设置当前值。[STABLE]
 * @param[in] progress 进度条控件句柄。
 * @param[in] value    当前值。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   progress 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       值超出范围（不静默截断）。
 * @see XgProgress_AskValue()
 */
XgStatus XgProgress_SetValue(XgProgress progress, int64_t value);

/**
 * @brief 查询当前值。[STABLE]
 * @param[in]  progress 进度条控件句柄。
 * @param[out] out      当前值（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   progress 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 不确定态下返回值无意义（保留上次值）。
 * @see XgProgress_SetValue()
 */
XgStatus XgProgress_AskValue(XgProgress progress, int64_t* out);

/**
 * @brief 设置不确定态。[STABLE]
 * @param[in] progress     进度条控件句柄。
 * @param[in] indeterminate true 表示总量未知（动画条），false 表示确定进度。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   progress 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 不确定态置位 XG_STATE_BUSY；退出不确定态时当前值仍需显式设置。
 * @see XgProgress_AskIndeterminate()
 */
XgStatus XgProgress_SetIndeterminate(XgProgress progress, bool indeterminate);

/**
 * @brief 查询不确定态。[STABLE]
 * @param[in]  progress 进度条控件句柄。
 * @param[out] out      是否处于不确定态（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   progress 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgProgress_SetIndeterminate()
 */
XgStatus XgProgress_AskIndeterminate(XgProgress progress, bool* out);

/**
 * @brief 查询完成比例。[STABLE]
 * @param[in]  progress 进度条控件句柄。
 * @param[out] out      完成比例（0.0 .. 1.0；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   progress 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 范围退化为单点（minimum == maximum）时返回 1.0；不确定态下返回 0.0。
 * @see XgProgress_SetValue()
 */
XgStatus XgProgress_AskFraction(XgProgress progress, float* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_PROGRESS_H */
