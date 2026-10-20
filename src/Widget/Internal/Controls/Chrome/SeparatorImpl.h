/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   SeparatorImpl.h
 *  模块:   widget（L7 控件与样式） / internal（分隔线控件内部实现）
 *  职责:   分隔线控件的默认绘制与命中测试入口（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgSeparator_*` 六个冻结导出。
 *
 *      **为什么需要内部命中入口**：冻结的 `Separator.h` 六个导出里**没有**
 *      "是否响应指针"的查询口，但头注释明确要求"不可拖的分隔线**不响应指针
 *      事件**（纯装饰语义）"。该约束的落点只能在**输入层的命中测试**上——
 *      L5 命中测试后问控件"这一点是不是你的"。本头提供
 *      `XgISeparator_HitTest()` 供输入层调用；**接线由主智能体完成**
 *      （本组不修改输入层）。
 *
 *      **默认绘制的接线点同理**：`XgWidgetCore_PaintTree()` 在控件既无绘制
 *      回调又无钩子表时**什么都不画**——kind 默认绘制需要核心在派发处补一
 *      次按 kind 的分派。本头提供 `XgISeparator_DefaultPaint()`，形状与
 *      `XgWidgetPaintFn` 一致，可直接挂在该分派上。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/separator、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgISeparator_DefaultPaint、XgISeparator_HitTest
 *  不变量: 命中测试对不可拖的分隔线恒返回 false；默认绘制不越出控件矩形
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 分隔线控件真实实现）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_SEPARATORIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_SEPARATORIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Separator.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 分隔线的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：控件矩形中央的一条**实心分隔线**——水平方向时线沿 X 展开、
 *       垂直方向时线沿 Y 展开；厚度取 `XgSeparator_AskThickness()` 的有效值
 *       （显式值；为 0 时取样式默认 `XG_STYLE_PROP_HEIGHT`），颜色取
 *       `XgStyle_AskDefault(SEPARATOR, XG_STYLE_PROP_BACKGROUND_COLOR)`。
 * @note 可拖分隔线在悬停（XG_STATE_HOVERED）或拖动（XG_STATE_DRAGGING）时
 *       加粗一倍，作为"这是把手"的视觉提示。
 * @note 绘制**不含文字**（字形批需要 L3 排版结果，L7 控件层不自行排版）；
 *       需要文字的宿主请经 `XgWidget_SetHooks()` 覆盖本实现。
 */
XgStatus XgISeparator_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 分隔线的命中测试（输入层调用；不可拖 ⇒ 恒不命中）。[INTERNAL]
 * @param[in] w  被命中的控件句柄。
 * @param[in] x  命中点 X（控件局部坐标，逻辑像素）。
 * @param[in] y  命中点 Y（控件局部坐标，逻辑像素）。
 * @return true 表示命中（仅可拖分隔线可能命中）。
 * @note 不可拖的分隔线是**纯装饰**：它不进入指针命中链，因而也不会被拖动
 *       仲裁认领（09 篇 §2.1 的"装饰不被迫承担交互语义"）。
 */
bool XgISeparator_HitTest(XgWidget w, float x, float y);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_CHROME_SEPARATORIMPL_H */
