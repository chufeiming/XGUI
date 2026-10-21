/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   LabelImpl.h
 *  模块:   widget（L7 控件与样式） / internal（标签控件内部实现）
 *  职责:   标签控件的默认绘制与内部注册表清扫入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgLabel_*` 四个冻结导出。
 *
 *      **对齐不是本控件的属性**（冻结头说明）：对齐由样式属性
 *      `XG_STYLE_PROP_TEXT_ALIGN` 表达，样式在绑定期编译成扁平属性表、绘制期
 *      只做 O(1) 查表。若在控件头另开 `XgLabel_SetAlign()`，就等于在样式体系
 *      之外再造第二套外观事实源。故本控件**不持有也不解释**对齐。
 *
 *      **换行是行为**：换行与否决定控件的测量结果（多行文本的高度随宽度变化），
 *      无法从样式属性推出 ⇒ 由控件持有（`XgLabel_SetWrap()`），设置后触发该
 *      控件到根的路径上的子树级失效。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/label、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgILabel_DefaultPaint、XgILabel_ResetRegistry
 *  不变量: 标签文本恒为 NUL 结尾的 UTF-8；换行关闭时标签高度恒为单行高
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：标签真实实现）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_LABELIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_LABELIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Label.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 标签的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**背景层**（整条控件矩形，样式默认背景色；透明则无内容可
 *       提交）。**不含文字**——文字需 L3 排版，控件层不自行排版；需要文字的
 *       宿主请经 `XgWidget_SetHooks()` 覆盖本实现。
 * @note 标签**不是"无语义"的控件**：默认登记 `XG_A11Y_ROLE_LABEL` 进入 a11y
 *       树作为静态文本（装饰性占位请宿主调 `XgA11y_MarkDecorative()`）。
 */
XgStatus XgILabel_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 清扫标签控件的内部注册表（退出时调用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 幂等；清扫后既有标签句柄的**控件层状态**一律失效（须重新创建控件）。
 */
XgStatus XgILabel_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_LABELIMPL_H */
