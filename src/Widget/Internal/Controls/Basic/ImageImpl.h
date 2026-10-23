/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ImageImpl.h
 *  模块:   widget（L7 控件与样式） / internal（图像控件内部实现）
 *  职责:   图像控件的默认绘制、注册表清扫与命中判定（仅本层与白盒测试可见）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgImageWidget_*` 六个冻结导出。
 *      **图像源是"借用的句柄"**（rev4 订正）：冻结头 `Widget/Image.h` 收的是
 *      `XgImage` 句柄——绘制管线的资源引用是**句柄 + 版本**（`XgPaintRef`），
 *      控件若只持有像素指针就**发不出可被渲染层解析的命令**。故本控件的状态里
 *      只存一个**句柄值**：不取得所有权、不复制像素，宿主须在控件可见期间保活
 *      该图像句柄（句柄的生产者在 L2）。
 *
 *      **四种缩放模式是四种明确语义，不是"一个缩放因子"**（冻结头说明）：
 *      等比适配（FIT，留边）与等比铺满（FILL，裁边）都保持宽高比但裁剪策略相反；
 *      拉伸（STRETCH）放弃宽高比会失真；原始（NONE）不缩放、超出部分裁掉。
 *      ⇒ 默认绘制把模式翻译成**目标矩形**，语义差异落在几何上，可被机械验证。
 *      **替代文本与 a11y 名称是"同一份事实"**（冻结头说明）：显式
 *      `XgA11y_SetName()` 优先于替代文本。本实现据此判定"名称槽归谁"——
 *      当前 a11y 名称若仍等于本控件上次发布的替代文本（或为空），说明槽位归
 *      本控件，可覆盖；否则说明宿主已显式命名，**不覆盖**（显式优先）。
 *
 *      **默认绘制的接线点**：`XgWidgetCore_PaintTree()` 在控件既无绘制回调
 *      又无钩子表时**什么都不画**——kind 默认绘制需要核心在派发处补一次按
 *      kind 的分派。本头提供 `XgIImage_DefaultPaint()`，形状与
 *      `XgWidgetPaintFn` 一致，可直接挂在该分派上。**接线由主智能体完成**。
 *      **命中判定的接线点**：图像控件**默认不接收指针事件**（不进命中链）——
 *      图像是纯呈现对象，鼠标穿透到下层控件。本头提供 `XgIImage_HitTest()`
 *      恒返回 false，供输入层调用（与分隔线的 `XgISeparator_HitTest()` 同构）。
 *      **接线由主智能体完成**（本组不修改输入层）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/image、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIImage_DefaultPaint、XgIImage_ResetRegistry、XgIImage_HitTest
 *  不变量: 图像源至多一个且恒为借用（句柄值，宿主保活）；替代文本恒为 NUL
 *          结尾的 UTF-8；缩放模式恒为 NONE/FIT/FILL/STRETCH 之一
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：图像控件真实实现）
 *      2026-10-21  rev2  图像源改回 `XgImage` 句柄（配合负责人 rev4 订正）：
 *                    资源引用不再是"空句柄"，而是**句柄 + 版本 + 种类**
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_IMAGEIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_IMAGEIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Image.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 图像控件的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[in] ctx  绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：一条 `XG_PAINT_CMD_DRAW_IMAGE` 命令，其**目标矩形**由缩放模式
 *       决定（NONE=原始尺寸、FIT=等比适配留边、FILL=等比铺满裁边、
 *       STRETCH=拉伸铺满），源矩形为整幅图像。
 * @note 无图像源时**不画**（不是画一个空壳）；未完成布局时同理。
 * @note 资源引用 `ref` = **句柄 + 版本 + 种类**（`XG_RESOURCE_IMAGE`）：句柄取自
 *       控件持有的借用手柄，版本号取自 L2 的 `XgImage_AskData()`（内容变化即
 *       递增）⇒ 渲染层可校验世代与版本。借用的句柄已失效时**不画**（跳过，
 *       不是错误）。
 */
XgStatus XgIImage_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 清扫图像控件的内部注册表（退出时调用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 幂等：重复调用同样返回 XG_OK；调用后既有控件句柄的图像状态一律失效。
 * @note 控件状态的文本副本（替代文本）在此释放——注册表析构不会替我们做。
 */
XgStatus XgIImage_ResetRegistry(void);

/**
 * @brief 图像控件的命中测试（输入层调用）。[INTERNAL]
 * @param[in] w 被命中的控件句柄。
 * @param[in] x 命中点 X（控件局部坐标，逻辑像素）。
 * @param[in] y 命中点 Y（控件局部坐标，逻辑像素）。
 * @return 恒为 false（图像控件**不接收指针事件**，不进命中链）。
 * @note 图像是纯呈现对象：鼠标穿透到下层控件。需要"点击图片"的宿主请经
 *       `XgWidget_SetHooks()` 的 hitTest 扩展点自行接管。
 */
bool XgIImage_HitTest(XgWidget w, float x, float y);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_IMAGEIMPL_H */
