/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   SliderImpl.h
 *  模块:   widget（L7 控件与样式） / internal（滑块控件内部实现）
 *  职责:   滑块控件的默认绘制、用户调整入口与内部注册表清扫入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgSlider_*` 十二个冻结导出。
 *      **范围变化夹值、步长吸附、两者都不静默**（冻结头说明）：范围收窄时当前
 *      值被**夹**到新范围内（内核给出确定的当前状态，而不是让上层面对一个越界
 *      的旧值）；但显式写入越界值则返回 `XG_RANGE`（"系统替你改"与"你的数据
 *      错了"是两件事）。步长 > 0 时，**用户调整后**的值被吸附到"最小值 +
 *      n×步长"的最近点；程序化 `XgSlider_SetValue()` **不吸附**（宿主要的是
 *      精确值，不是吸附值）。
 *
 *      **"是否可拖动"是行为不是外观**（冻结头说明）：关闭拖动 ≠ 禁用——控件仍
 *      可聚焦并用键盘调整值。本控件**不注册命中钩子、不拦截指针**（10 个基础
 *      控件的共同约定），拖动与否由宿主在调用 `XgISlider_AdjustValue()` 前
 *      自行判定。
 *
 *      **用户调整的派发口在内部面**：公共面是**纯值模型**（冻结头说明：值变更
 *      回调"仅在用户交互引发时触发"），而"用户交互"由宿主/输入层驱动 ⇒ 派发
 *      口留在层内。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/slider、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgISlider_DefaultPaint、XgISlider_AdjustValue、XgISlider_ResetRegistry
 *  不变量: 范围最小值 <= 最大值；步长 >= 0；当前值恒落在 [min, max] 内
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：滑块真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_SLIDERIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_SLIDERIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Slider.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 滑块的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**轨道**（沿排布轴的细条）+ **滑块方块**（按值定位）。
 *       **不含数值文字**——文字需 L3 排版，控件层不自行排版。
 */
XgStatus XgISlider_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 用户调整滑块值（派发值变更回调的层内入口）。[INTERNAL]
 * @param[in] w     滑块控件句柄。
 * @param[in] value 用户调整后的值（**会被夹到范围内并按步长吸附**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   句柄无效或控件种类不是滑块。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 语义：夹值 → 吸附（步长 > 0 时）→ 落值 → **值真的变了才**派发回调。
 * @warning 回调在派发栈内被调用 ⇒ 回调内**不得**销毁或摘除该控件。
 */
XgStatus XgISlider_AdjustValue(XgWidget w, double value);

/**
 * @brief 清扫滑块控件的内部注册表（退出时调用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 幂等；清扫后既有控件句柄的**控件层状态**一律失效（须重新创建控件）。
 */
XgStatus XgISlider_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_SLIDERIMPL_H */
