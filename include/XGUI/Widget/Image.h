/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Image.h
 *  模块:   widget（L7 控件与样式） / image（图像控件：图像源、缩放模式与替代文本）
 *  职责:   图像控件的图像源、缩放模式与无障碍替代文本
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **图像控件持有的是"解码后的图像数据"，不是"图像句柄"**：`XgImage` 虽在
 *      Core/Handle.h 里预留了句柄别名，但**全仓没有任何生产者**（L0 公共面只有
 *      只读查询 `XgObject_Class` / `XgObject_Affinity`，没有通用对象创建口）
 *      ⇒ 用它等于承诺一个不存在的对象，控件的图像源将永远填不上。
 *      L2 的 `XgImage_Decode()` 是**真实生产者**，产出 arena-scoped 的
 *      `XgImageData*`。故本头直接收 `const XgImageData*`（**借用**：宿主须在
 *      控件可见期间保持其 Arena 存活），控件不复制像素。
 *      **将来若 L2 具备跨 Arena 的句柄生产者，再评估切换**（登记为待 v2）。
 *
 *      **缩放模式是"四种明确语义"，不是"一个缩放因子"**：等比适配（FIT，
 *      letterbox）与等比铺满（FILL，cover）保持宽高比、留边不同；拉伸
 *      （STRETCH）放弃宽高比会失真；原始（NONE）不缩放。压成一个"缩放因子"
 *      就无法表达"保持宽高比"这一最常见的要求。
 *
 *      **替代文本是无障碍语义，不是装饰**：图像没有替代文本时，屏幕阅读器
 *      只能读出"图像"二字；`XG_A11Y_ROLE_IMAGE` 的存在要求控件能给出名称。
 *      本头的替代文本与 a11y 名称是**同一份事实**（a11y 名称的优先级里，
 *      显式设置最高），不另开第二套命名通道。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/image、widget/a11y、widget/widget
 *          （仅允许向下依赖；draw/image 为 L2，方向向下）
 *  导出:   XgImageWidget、XG_ROLE_IMAGE_DEFAULT、XgImageScaleMode、
 *          XgImageWidget_*
 *  不变量: 图像源句柄至多一个；替代文本恒为 NUL 结尾的 UTF-8
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：图像控件值模型骨架）
 *      2026-10-21  rev2  追加缩放模式与替代文本（补齐呈现层）
 *      2026-10-21  rev3  图像源由 `XgImage` 句柄改为 `const XgImageData*`
 *                      （负责人裁定：句柄全仓无生产者，L2 解码器才是真源）
 *============================================================================*/
#ifndef XGUI_WIDGET_IMAGE_H
#define XGUI_WIDGET_IMAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 图像控件句柄 [STABLE]
///
/// ⚠ **不叫 `XgImage`**：L0 的 `XgImage` 已是**图像资源**的句柄别名
/// （Core/Handle.h），若本头再定义同名类型，二者在同一 C ABI 命名空间里
/// 撞名。故图像控件用 `XgImageWidget`，函数前缀用 `XgImageWidget_`——
/// 与 L7 菜单控件用 `XgMenuWidget`（避开 L8 的 `XgMenu`）同一处置。
typedef XgHandle XgImageWidget;

/// 图像控件的默认可访问角色 [STABLE]
#define XG_ROLE_IMAGE_DEFAULT XG_A11Y_ROLE_IMAGE

/// 图像缩放模式（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgImageScaleMode {
    XG_IMAGE_SCALE_NONE    = 0,  ///< 原始尺寸：不缩放，超出部分裁剪
    XG_IMAGE_SCALE_FIT     = 1,  ///< 等比适配：保持宽高比，完整放入控件内（留边）
    XG_IMAGE_SCALE_FILL    = 2,  ///< 等比铺满：保持宽高比，覆盖控件（裁边）
    XG_IMAGE_SCALE_STRETCH = 3   ///< 拉伸：铺满控件，**放弃**宽高比（会失真）
} XgImageScaleMode;

/**
 * @brief 设置图像源。[STABLE]
 * @param[in] widget 图像控件句柄。
 * @param[in] image  图像数据（NULL 表示无图像）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 图像数据是**借用**（arena-scoped）：控件不取得所有权、也不复制像素，
 *       宿主须在控件可见期间保持其 Arena 存活。
 * @see XgImageWidget_AskImage()
 */
XgStatus XgImageWidget_SetImage(XgImageWidget widget, const XgImageData* image);

/**
 * @brief 查询图像源。[STABLE]
 * @param[in]  widget 图像控件句柄。
 * @param[out] out    图像数据（**borrowed**；无图像时为 NULL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgImageWidget_SetImage()
 */
XgStatus XgImageWidget_AskImage(XgImageWidget widget, const XgImageData** out);

/**
 * @brief 设置缩放模式。[STABLE]
 * @param[in] widget 图像控件句柄。
 * @param[in] mode   缩放模式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget 无效或 mode 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 缩放模式改变测量结果 ⇒ 设置后触发该控件到根的路径上的子树级失效。
 * @see XgImageWidget_AskScaleMode()
 */
XgStatus XgImageWidget_SetScaleMode(XgImageWidget widget, XgImageScaleMode mode);

/**
 * @brief 查询缩放模式。[STABLE]
 * @param[in]  widget 图像控件句柄。
 * @param[out] out    缩放模式（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgImageWidget_SetScaleMode()
 */
XgStatus XgImageWidget_AskScaleMode(XgImageWidget widget, XgImageScaleMode* out);

/**
 * @brief 设置替代文本（无障碍）。[STABLE]
 * @param[in] widget 图像控件句柄。
 * @param[in] alt    替代文本（UTF-8；NUL 结尾；调用方保证在调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget 无效或 alt 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 控件**复制**文本（调用方可在返回后复用其缓冲区）。
 * @note 替代文本是**可访问名称的来源之一**：宿主若已显式调用
 *       `XgA11y_SetName()` 设置了名称，则以显式名称为准（A11y.h 的名称
 *       优先级：显式设置 > 关联标签 > 唯一子控件文本 > 控件标识）。
 * @see XgImageWidget_AskAltText()
 */
XgStatus XgImageWidget_SetAltText(XgImageWidget widget, const char* alt);

/**
 * @brief 查询替代文本。[STABLE]
 * @param[in]  widget 图像控件句柄。
 * @param[out] out    替代文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len    文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgImageWidget_SetAltText()
 */
XgStatus XgImageWidget_AskAltText(XgImageWidget widget, const char** out, int32_t* len);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_IMAGE_H */
