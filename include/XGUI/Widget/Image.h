/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Image.h
 *  模块:   widget（L7 控件与样式） / image（图像控件：图像源、缩放模式与替代文本）
 *  职责:   图像控件的图像源、缩放模式与无障碍替代文本
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **图像控件持有的是"图像句柄"，不是"像素数据"**：`XgImage` 是 L0 的
 *      类型化句柄（Core/Handle.h），它可跨 Arena 存活、可被多处共享；L2 的
 *      `XgImageData` 是**作用域内**的解码产物（arena-scoped），把它直接交给
 *      控件会让控件的寿命被某个 Arena 绑架。故本头只接受句柄。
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
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgImageWidget、XG_ROLE_IMAGE_DEFAULT、XgImageWidget_*
 *  不变量: 图像源句柄至多一个；替代文本恒为 NUL 结尾的 UTF-8
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：图像控件值模型骨架）
 *============================================================================*/
#ifndef XGUI_WIDGET_IMAGE_H
#define XGUI_WIDGET_IMAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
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

/**
 * @brief 设置图像源。[STABLE]
 * @param[in] widget 图像控件句柄。
 * @param[in] image  图像句柄（XG_HANDLE_NULL 表示无图像）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 图像句柄是**借用**：控件不取得图像的所有权，宿主须在控件可见期间
 *       保持图像有效。
 * @see XgImageWidget_AskImage()
 */
XgStatus XgImageWidget_SetImage(XgImageWidget widget, XgImage image);

/**
 * @brief 查询图像源。[STABLE]
 * @param[in]  widget 图像控件句柄。
 * @param[out] out    图像句柄（无图像时为 XG_HANDLE_NULL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgImageWidget_SetImage()
 */
XgStatus XgImageWidget_AskImage(XgImageWidget widget, XgImage* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_IMAGE_H */
