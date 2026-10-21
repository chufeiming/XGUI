/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Slider.h
 *  模块:   widget（L7 控件与样式） / slider（滑块：范围、步长、当前值与方向）
 *  职责:   滑块控件的取值范围、步长、当前值、方向与拖动开关
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **滑块的值是连续量，故用 double 而不是整数**：进度条的值来自"已传输
 *      字节数 / 总字节数"这类整数量（故 Progress 用 int64_t），而滑块的值
 *      天然是连续量（音量 0.0–1.0、时间轴毫秒）。把连续量塞进整数会逼调用
 *      方自行换算，换算比例一旦在两处不同就会出现"显示值与实际值差一档"。
 *
 *      **范围变化夹值、步长吸附、两者都不静默**：范围收窄时当前值被**夹**到
 *      新范围内（与 Progress 同一口径：内核给出确定的当前状态，而不是让
 *      上层面对一个越界的旧值）；但显式写入越界值则返回 `XG_RANGE`。
 *
 *      **"是否可拖动"是行为不是外观**：滑块可以只读展示（例如只显示当前值
 *      的滑杆），此时仍可聚焦并用键盘调整，但指针拖动被关闭。禁用态则走
 *      共享的 `XG_STATE_DISABLED` 语义位，本头不另开开关。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgSlider、XG_ROLE_SLIDER_DEFAULT、XgSliderOrientation、
 *          XgSliderValueChangedFn、XgSlider_*
 *  不变量: 范围最小值 <= 最大值；步长 >= 0；当前值恒落在 [min, max] 内
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：滑块值模型骨架）
 *      2026-10-21  rev2  追加步长、方向、拖动开关与变更回调（补齐行为层）
 *============================================================================*/
#ifndef XGUI_WIDGET_SLIDER_H
#define XGUI_WIDGET_SLIDER_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 滑块控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：由 `XgWidget_Create(XG_WIDGET_KIND_SLIDER, parent, &w)`
/// 创建后直接当作 `XgSlider` 使用。不另设一套创建路径。
typedef XgHandle XgSlider;

/// 滑块控件的默认可访问角色 [STABLE]
#define XG_ROLE_SLIDER_DEFAULT XG_A11Y_ROLE_SLIDER

/// 滑块方向（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgSliderOrientation {
    XG_SLIDER_ORIENT_HORIZONTAL = 0,  ///< 水平（默认）
    XG_SLIDER_ORIENT_VERTICAL   = 1   ///< 垂直
} XgSliderOrientation;

/**
 * @brief 滑块值变更回调类型（用户调整后触发）。[STABLE]
 * @param[in] slider 滑块控件句柄。
 * @param[in] value  变更后的值。
 * @param[in] user   注册时传入的用户数据。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_OK 回调正常完成。
 * @note 回调在控件的亲和线程上、事件派发栈内被调用。
 * @note 回调**仅在用户交互**引发时触发；`XgSlider_SetValue()` 不触发。
 * @see XgSlider_SetValueChangedHandler()
 */
typedef XgStatus (*XgSliderValueChangedFn)(XgSlider slider, double value, void* user);

/**
 * @brief 设置取值范围。[STABLE]
 * @param[in] slider 滑块控件句柄。
 * @param[in] min    最小值。
 * @param[in] max    最大值（>= min）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   slider 无效，或 max 小于 min。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 范围变化会把当前值**夹**到新范围内（不报错）。
 * @see XgSlider_AskRange()
 */
XgStatus XgSlider_SetRange(XgSlider slider, double min, double max);

/**
 * @brief 查询取值范围。[STABLE]
 * @param[in]  slider 滑块控件句柄。
 * @param[out] outMin 最小值（失败时不写）。
 * @param[out] outMax 最大值（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   slider 无效，或 outMin/outMax 至少一个为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSlider_SetRange()
 */
XgStatus XgSlider_AskRange(XgSlider slider, double* outMin, double* outMax);

/**
 * @brief 设置当前值。[STABLE]
 * @param[in] slider 滑块控件句柄。
 * @param[in] value  当前值。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   slider 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       值超出范围（**不静默截断**）。
 * @see XgSlider_AskValue()
 */
XgStatus XgSlider_SetValue(XgSlider slider, double value);

/**
 * @brief 查询当前值。[STABLE]
 * @param[in]  slider 滑块控件句柄。
 * @param[out] out    当前值（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   slider 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSlider_SetValue()
 */
XgStatus XgSlider_AskValue(XgSlider slider, double* out);

/**
 * @brief 设置步长。[STABLE]
 * @param[in] slider 滑块控件句柄。
 * @param[in] step   步长（>= 0；0 表示连续取值、不吸附）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   slider 无效或 step 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 步长 > 0 时，用户调整后的值被吸附到"最小值 + n*步长"的最近点。
 * @see XgSlider_AskStep()
 */
XgStatus XgSlider_SetStep(XgSlider slider, double step);

/**
 * @brief 查询步长。[STABLE]
 * @param[in]  slider 滑块控件句柄。
 * @param[out] out    步长（0 表示连续取值）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   slider 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSlider_SetStep()
 */
XgStatus XgSlider_AskStep(XgSlider slider, double* out);

/**
 * @brief 设置滑块方向。[STABLE]
 * @param[in] slider    滑块控件句柄。
 * @param[in] orientation 滑块方向。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   slider 无效或 orientation 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 方向改变测量结果 ⇒ 设置后触发该控件到根的路径上的子树级失效。
 * @see XgSlider_AskOrientation()
 */
XgStatus XgSlider_SetOrientation(XgSlider slider, XgSliderOrientation orientation);

/**
 * @brief 查询滑块方向。[STABLE]
 * @param[in]  slider 滑块控件句柄。
 * @param[out] out    滑块方向（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   slider 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSlider_SetOrientation()
 */
XgStatus XgSlider_AskOrientation(XgSlider slider, XgSliderOrientation* out);

/**
 * @brief 设置是否允许指针拖动。[STABLE]
 * @param[in] slider   滑块控件句柄。
 * @param[in] draggable true 表示允许拖动，false 表示只可键盘调整。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   slider 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 关闭拖动不等于禁用：控件仍可聚焦并用方向键调整值。
 * @see XgSlider_AskDraggable()
 */
XgStatus XgSlider_SetDraggable(XgSlider slider, bool draggable);

/**
 * @brief 查询是否允许指针拖动。[STABLE]
 * @param[in]  slider 滑块控件句柄。
 * @param[out] out    是否允许拖动（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   slider 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgSlider_SetDraggable()
 */
XgStatus XgSlider_AskDraggable(XgSlider slider, bool* out);

/**
 * @brief 注册值变更回调。[STABLE]
 * @param[in] slider 滑块控件句柄。
 * @param[in] fn      变更回调（可空 ⇒ 清除回调并丢弃 user）。
 * @param[in] user    用户数据（回调时原样回传；控件**不拥有**它）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   slider 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **生命周期**：控件持有 fn 与 user 的**借用**副本；控件销毁时**不调用**
 *       回调、**不释放** user。
 * @warning 回调在事件派发栈内被调用 ⇒ 回调内**不得**销毁或摘除该控件。
 * @see XgSliderValueChangedFn
 */
XgStatus XgSlider_SetValueChangedHandler(XgSlider slider, XgSliderValueChangedFn fn, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_SLIDER_H */
