/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Image.h
 *  模块:   widget（L7 控件与样式） / image（图像控件：图像源、缩放模式与替代文本）
 *  职责:   图像控件的图像源、缩放模式与无障碍替代文本
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **图像控件持有的是"图像句柄"，不是"像素数据"**：绘制管线的图像引用是
 *      句柄 + 版本（`XgPaintRef`：handle + version + kind，重放时逐个校验
 *      世代与版本）⇒ 控件若只持有 `const XgImageData*`，就无法发出可被渲染层
 *      解析的 DRAW_IMAGE 命令（像素永远落不了地）。
 *      `XgImage` 是 L0 的类型化句柄（Core/Handle.h），它可跨 Arena 存活、可被多处
 *      共享；L2 的 `XgImageData` 是作用域内的解码产物（arena-scoped），把它
 *      直接交给控件会让控件的寿命被某个 Arena 绑架。故本头只接受句柄。
 *      ⚠ 2026-10-21 订正（负责人）：本头 rev3 曾把图像源改为
 *      `const XgImageData*`，理由是"句柄全仓无生产者"。该理由成立但处置错了：
 *      没有生产者是生产者缺失，不是接口该降级——把架构缺口推给调用方，等于
 *      让每个宿主各自造一遍图像资源管理。⇒ 已改回句柄，并派专项补上 L2 的
 *      图像句柄生产者（`XgImage_Create` / `XgImage_Destroy` + 版本号）。
 *      本头与该生产者同批落地，在生产者落地前，图像源无法填充（如实登记
 *      ⇒ 见台账 A-053）。
 *
 *      **缩放模式是"四种明确语义"，不是"一个缩放因子"**：等比适配（FIT，
 *      letterbox）与等比铺满（FILL，cover）保持宽高比、留边不同；拉伸
 *      （STRETCH）放弃宽高比会失真；原始（NONE）不缩放。压成一个"缩放因子"
 *      就无法表达"保持宽高比"这一最常见的要求。
 *
 *      **替代文本是无障碍语义，不是装饰**：图像没有替代文本时，屏幕阅读器
 *      只能读出"图像"二字；`XG_A11Y_ROLE_IMAGE` 的存在要求控件能给出名称。
 *      本头的替代文本与 a11y 名称是同一份事实（a11y 名称的优先级里，
 *      显式设置最高），不另开第二套命名通道。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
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
 *      2026-10-21  rev4  **改回 `XgImage` 句柄**（负责人自我订正：绘制管线的
 *                      图像引用是"句柄 + 版本"，控件收指针则像素永远落不了地；
 *                      缺的是**生产者**，不是接口该降级 ⇒ 派专项补 L2 生产者）
 *      2026-10-23  rev5  「说明」4→3 段：合并「句柄 vs 像素数据」与 rev3 订正记录（wD14p：D-14 公共头盒式头「说明」段收敛）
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
 * @param[in] image  图像句柄（XG_HANDLE_NULL 表示无图像）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_WRONG_PARTITION 图像句柄不属于 L2 图像分区（错误码原样上抛）。
 * @note 图像句柄是**借用**：控件不取得图像的所有权，宿主须在控件可见期间
 *       保持图像有效。宿主销毁图像后控件持有的句柄即失效 ⇒ 绘制期须
 *       **跳过该图像**，不得使用悬垂句柄。
 * @see XgImageWidget_AskImage()
 */
XgStatus XgImageWidget_SetImage(XgImageWidget widget, XgImage image);

/**
 * @brief 查询图像源。[STABLE]
 * @param[in]  widget 图像控件句柄。
 * @param[out] out    图像句柄（**borrowed**；无图像时为 XG_HANDLE_NULL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgImageWidget_SetImage()
 */
XgStatus XgImageWidget_AskImage(XgImageWidget widget, XgImage* out);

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
