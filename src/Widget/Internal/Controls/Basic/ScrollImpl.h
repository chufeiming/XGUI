/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ScrollImpl.h
 *  模块:   widget（L7 控件与样式） / internal（滚动容器控件内部实现）
 *  职责:   滚动容器控件的默认绘制、注册表清扫与命中判定（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgScrollWidget_*` 六个冻结导出。
 *      **L6 管状态、L7 管控件，是同一件东西的两层**：L6 的 `XgScroll_*` 持有滚动
 *      **状态**（轴、范围、偏移、锚点），按句柄索引存放；L7 的滚动容器控件持有
 *      **控件**（子树、视口矩形、滚动条的呈现与交互）。
 *
 *      **偏移只有一处真源**：偏移的读写**一律**走 L6 的 `XgScroll_AskOffset()` /
 *      `XgScroll_SetOffset()`（传入本控件句柄即可）。本控件**不另存一份偏移**
 *      ——两头各有一套偏移，宿主就必须猜"哪一套才是真的"，而滚动位置一旦分叉，
 *      表现就是"滚动条动了但内容没动"。
 *      **内容尺寸是几何事实，不是滚动状态**：内容尺寸由控件的子树测量得出，
 *      滚动范围则由"内容尺寸 − 视口尺寸"推出。把这层换算放在 L7，是因为只有 L7
 *      知道视口与滚动条占了多少——L6 看不到控件。
 *
 *      **命中判定的接线点**：滚动容器**默认不接收指针事件**（不进命中链）——它
 *      是纯容器；滚动条本身在 v1 不是独立控件（角色宏 `XG_ROLE_SCROLLBAR_DEFAULT`
 *      供宿主使用）。本头提供 `XgIScroll_HitTest()` 恒返回 false。
 *      **接线由主智能体完成**（本组不修改输入层）。
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调
 *      又无钩子表时**什么都不画**——kind 默认绘制需要核心在派发处补一次按
 *      kind 的分派。本头提供 `XgIScroll_DefaultPaint()`，形状与
 *      `XgWidgetPaintFn` 一致，可直接挂在该分派上。**接线由主智能体完成**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、layout/scroll、widget/scroll、widget/widget
 *          （仅允许向下或同层依赖）
 *  导出:   XgIScroll_DefaultPaint、XgIScroll_ResetRegistry、XgIScroll_HitTest
 *  不变量: 视口恒包含于控件矩形内；内容尺寸非负；滚动偏移恒存于 L6（控件不另存）；
 *          关轴 ⇒ 该轴范围为 0 且偏移为 0；隐藏滚动条 ⇒ 视口尺寸不变
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：滚动容器控件真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_SCROLLIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_SCROLLIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Scroll.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 滚动容器控件的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[in] ctx  绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**滚动条**（轨道 + 滑块）。轴不可用、内容不溢出、或滚动条
 *       不可见时**不画**该轴的条（不是画一个空壳）。
 * @note 滑块长度按"视口尺寸 / 内容尺寸"的比例计算（滚动条语义要求滑块长度
 *       反映可见比例），并夹在一个最小长度内。
 * @note **隐藏滚动条不改变视口尺寸**（防内容跳动）⇒ 视口计算不看可见性，只看
 *       "轴是否可用 + 内容是否溢出"。
 */
XgStatus XgIScroll_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 清扫滚动容器控件的内部注册表（退出时调用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 幂等：重复调用同样返回 XG_OK；调用后既有控件句柄的容器状态一律失效。
 * @note L6 的滚动状态由控件核心在控件释放时经 `XgScroll_Release()` 清理，
 *       本清扫只管 L7 侧的容器状态。
 */
XgStatus XgIScroll_ResetRegistry(void);

/**
 * @brief 滚动容器控件的命中测试（输入层调用）。[INTERNAL]
 * @param[in] w 被命中的控件句柄。
 * @param[in] x 命中点 X（控件局部坐标，逻辑像素）。
 * @param[in] y 命中点 Y（控件局部坐标，逻辑像素）。
 * @return 恒为 false（滚动容器**不接收指针事件**，不进命中链）。
 * @note 容器是纯容器：鼠标穿透到下层控件。需要"拖滚动条"的宿主请经
 *       `XgWidget_SetHooks()` 的 hitTest 扩展点自行接管。
 */
bool XgIScroll_HitTest(XgWidget w, float x, float y);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_SCROLLIMPL_H */
