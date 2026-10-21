/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Button.h
 *  模块:   widget（L7 控件与样式） / button（按钮：文本、图标与点击回调）
 *  职责:   按钮控件的文本、图标与点击回调
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **三态是推导结果而不是三个开关**：normal / hover / pressed 分别对应
 *      `XG_STATE_HOVERED` / `XG_STATE_ACTIVE` / `XG_STATE_PRESSED`，而这三个
 *      位**外部不可设置**——交互层只允许外部设置 7 个语义位（CHECKED /
 *      INDETERMINATE / SELECTED / EXPANDED / BUSY / READONLY / DISABLED）。
 *      本头因此**不提供**任何"设置悬停/按下态"的接口：给了就会出现"悬停态
 *      与真实指针位置脱节"的画面。
 *
 *      **可点击区域默认是控件矩形**：命中判定由控件层的通用矩形命中承担；
 *      宿主需要异形热区（圆形图标按钮）时走 `XgWidget_SetHooks()` 的
 *      hitTest 扩展点——那是控件层的通用扩展口，不为按钮单开一条。
 *
 *      **点击回调的持有方是控件，`user` 的持有方是宿主**：控件持有函数指针
 *      与 `user` 的**借用**副本；控件销毁时**不调用**回调、也**不释放**
 *      `user`。把回调生命周期写死在这层，是为了不让每个上层框架各自发明
 *      一套（Qt 的父子析构序、GTK 的 signal 引用计数，在纯 C ABI 下都无处
 *      安放）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgButton、XG_ROLE_BUTTON_DEFAULT、XgButtonClickedFn、XgButton_*
 *  不变量: 按钮文本恒为 NUL 结尾的 UTF-8；点击回调至多一个；XG_STATE_DISABLED
 *          置位时不触发点击回调
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件公共头：按钮值模型骨架）
 *      2026-10-21  rev2  追加图标源与点击回调（补齐交互/呈现层）
 *      2026-10-21  rev3  图标源由 `XgImage` 句柄改为 `const XgImageData*`
 *                      （负责人裁定：句柄全仓无生产者，L2 解码器才是真源）
 *      2026-10-21  rev4  **改回 `XgImage` 句柄**（负责人自我订正：绘制管线的
 *                      图像引用是"句柄 + 版本"；缺的是**生产者**，不是接口降级）
 *============================================================================*/
#ifndef XGUI_WIDGET_BUTTON_H
#define XGUI_WIDGET_BUTTON_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 按钮控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：按钮**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_BUTTON, parent, &w)` 创建后直接当作
/// `XgButton` 使用。不另设一套创建路径。
typedef XgHandle XgButton;

/// 按钮控件的默认可访问角色 [STABLE]
#define XG_ROLE_BUTTON_DEFAULT XG_A11Y_ROLE_BUTTON

/**
 * @brief 按钮点击回调类型（用户激活按钮时调用）。[STABLE]
 * @param[in] button 被点击的按钮句柄。
 * @param[in] user   注册时传入的用户数据。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_OK 回调正常完成。
 * @note 回调在按钮的亲和线程上、事件派发栈内被调用。
 * @note 回调**仅在用户交互**引发时触发；程序化设置文本/图标不触发。
 * @see XgButton_SetClickedHandler()
 */
typedef XgStatus (*XgButtonClickedFn)(XgButton button, void* user);

/**
 * @brief 设置按钮文本。[STABLE]
 * @param[in] button 按钮控件句柄。
 * @param[in] text   按钮文本（UTF-8；NUL 结尾；调用方保证在调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   button 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 控件**复制**文本（调用方可在返回后复用其缓冲区）。
 * @see XgButton_AskText()
 */
XgStatus XgButton_SetText(XgButton button, const char* text);

/**
 * @brief 查询按钮文本。[STABLE]
 * @param[in]  button 按钮控件句柄。
 * @param[out] out    按钮文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len    文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   button 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgButton_SetText()
 */
XgStatus XgButton_AskText(XgButton button, const char** out, int32_t* len);

/**
 * @brief 设置按钮图标。[STABLE]
 * @param[in] button 按钮控件句柄。
 * @param[in] icon   图像句柄（XG_HANDLE_NULL 表示无图标）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   button 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_WRONG_PARTITION 图像句柄不属于 L2 图像分区（错误码原样上抛）。
 * @note 图像句柄是**借用**：控件不取得图像的所有权，宿主须在按钮可见期间
 *       保持图像有效。宿主销毁图像后控件持有的句柄即失效 ⇒ 绘制期须
 *       **跳过该图标**，不得使用悬垂句柄。
 * @see XgButton_AskIcon()
 */
XgStatus XgButton_SetIcon(XgButton button, XgImage icon);

/**
 * @brief 查询按钮图标。[STABLE]
 * @param[in]  button 按钮控件句柄。
 * @param[out] out    图像句柄（无图标时为 XG_HANDLE_NULL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   button 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgButton_SetIcon()
 */
XgStatus XgButton_AskIcon(XgButton button, XgImage* out);

/**
 * @brief 注册按钮点击回调。[STABLE]
 * @param[in] button 按钮控件句柄。
 * @param[in] fn     点击回调（可空 ⇒ 清除回调并丢弃 user）。
 * @param[in] user   用户数据（回调时原样回传；控件**不拥有**它）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   button 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **生命周期**：控件持有 fn 与 user 的**借用**副本；控件销毁时**不调用**
 *       回调、**不释放** user——宿主若需要"控件已销毁"的通知，必须在销毁前
 *       自行清除回调并处理自己的对象寿命。
 * @warning 回调在事件派发栈内被调用 ⇒ 回调内**不得**销毁或摘除该按钮。
 * @see XgButtonClickedFn
 */
XgStatus XgButton_SetClickedHandler(XgButton button, XgButtonClickedFn fn, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_BUTTON_H */
