/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PanelImpl.h
 *  模块:   widget（L7 控件与样式） / internal（面板控件内部实现）
 *  职责:   面板控件的默认绘制、注册表清扫与命中判定（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgPanel_*` 三个冻结导出。
 *      **面板是"只做布局、不产生交互事件"的纯容器**：背景、边框、圆角、内边距
 *      一律走既有样式属性（`XG_STYLE_PROP_BACKGROUND_COLOR` / `BORDER` /
 *      `BORDER_RADIUS` / `PADDING`），本组**不另造外观接口**。
 *      **内容区 = 面板矩形 − 样式 PADDING**：面板的可用矩形由几何与样式共同
 *      决定，故作为可查询事实给出。PADDING 取自**控件编译后的属性表**
 *      （宿主在应用样式表里设的值必须真的生效），无样式表时回落到 kind 默认值。
 *
 *      **裁剪只影响绘制**：子项的布局几何不变（溢出部分仍占据其分配矩形）。
 *      ⚠ **裁剪的实际落点在核心**：核心画子树时按"父裁剪 ∩ 父矩形"计算子项
 *      裁剪矩形，面板要求"裁到内容区"时，核心需在计算子项裁剪前读
 *      `XgPanel_AskClipChildren()` 与 `XgPanel_AskContentRect()`（两个都是
 *      **公共**导出，核心可直接调用）。**接线已完成**（2026-10-22，见
 *      `src/Widget/Widget.cpp` 的 rev4）：核心把子项裁剪收窄成"父裁剪 ∩
 *      内容区"，并在命令流里发出矩形裁剪通道 ⇒ 越界子项的**像素**被裁掉；
 *      嵌套时逐层求交 ⇒ 内层不得放开祖先的裁剪。
 *
 *      **命中判定的接线点**：面板**默认不接收指针事件**（不进命中链）——纯容器
 *      应当让鼠标穿透到下层控件。本头提供 `XgIPanel_HitTest()` 恒返回 false。
 *      **接线由主智能体完成**（本组不修改输入层）。
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调
 *      又无钩子表时**什么都不画**——kind 默认绘制需要核心在派发处补一次按
 *      kind 的分派。本头提供 `XgIPanel_DefaultPaint()`，形状与
 *      `XgWidgetPaintFn` 一致，可直接挂在该分派上。**接线由主智能体完成**。
 *      **样式快照缓存（rev3）**：内容区与外观色是**同一次样式解析**的两个
 *      投影 ⇒ 面板内部把两者一起缓存（见 `Panel.cpp` 的 `PanelStyleCache`）
 *      ⇒ 绘制期样式编译次数 = 0。失效只有两条：**样式变更**（样式引擎重编译
 *      绑定 ⇒ 产物代次 +1）与**几何变更**（面板宽高）⇒ 都不可能漏。
 *      本头追加 `XgIPanel_AskCacheStats()`：白盒测试用它核对"确实命中了缓存"。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/panel、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIPanel_DefaultPaint、XgIPanel_ResetRegistry、XgIPanel_HitTest、
 *          XgIPanel_AskCacheStats
 *  不变量: 内容区恒包含于面板矩形内（内边距为正时宽高非负）；裁剪开关只影响
 *          绘制、不改布局几何；面板**不接收指针事件**
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：面板控件真实实现）
 *      2026-10-22  rev2  裁剪落点接线完成（核心读本控件的两个公共导出 ⇒
 *                      子项裁剪真的生效；本头的职责不变）
 *      2026-10-22  rev3  追加 `XgIPanel_AskCacheStats()`（白盒：样式快照缓存
 *                      的命中/未命中计数；诊断用，非 ABI）
 *      2026-10-23  rev4  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_PANELIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_PANELIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Panel.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 面板控件的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[in] ctx  绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：样式属性给出的**背景色**（`BACKGROUND_COLOR`）与**边框色**
 *       （`BORDER`）——边框画成 1 逻辑像素的框，背景画在框内。
 * @note 颜色全部取自**控件编译后的样式属性表**（回落 kind 默认值）：宿主在
 *       应用样式表里写的值必须真的生效，故本实现不只读 kind 默认值。
 * @note 背景与边框都透明时**不画**（不是画一个空壳）。
 * @note 圆角（`BORDER_RADIUS`）**不在本实现内**：绘制命令流没有圆角矩形命令，
 *       圆角需要路径（L2 的 `XgPath_*`），属跨控件共享的样式渲染能力。
 */
XgStatus XgIPanel_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 清扫面板控件的内部注册表（退出时调用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 幂等：重复调用同样返回 XG_OK；调用后既有控件句柄的面板状态一律失效。
 */
XgStatus XgIPanel_ResetRegistry(void);

/**
 * @brief 面板控件的命中测试（输入层调用）。[INTERNAL]
 * @param[in] w 被命中的控件句柄。
 * @param[in] x 命中点 X（控件局部坐标，逻辑像素）。
 * @param[in] y 命中点 Y（控件局部坐标，逻辑像素）。
 * @return 恒为 false（面板**不接收指针事件**，不进命中链）。
 * @note 面板是纯容器：鼠标穿透到下层控件。需要"整块可点"（如卡片）的宿主
 *       请经 `XgWidget_SetHooks()` 的 hitTest 扩展点自行接管。
 */
bool XgIPanel_HitTest(XgWidget w, float x, float y);

/**
 * @brief 取面板样式快照缓存的命中/未命中计数。[INTERNAL]
 * @param[out] hits   命中次数（可空）。
 * @param[out] misses 未命中次数（可空）。
 * @return XG_OK 成功。
 * @note **诊断用**（非 ABI）：命中 = 样式产物代次与面板宽高都没变 ⇒ 直接复用
 *       缓存（**零样式编译**）；未命中 = 重算并回填。
 * @note 纯读（原子读；不取引擎/注册表锁 ⇒ 不扰动被测路径）。
 */
XgStatus XgIPanel_AskCacheStats(int64_t* hits, int64_t* misses);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_PANELIMPL_H */
