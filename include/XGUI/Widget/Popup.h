/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Popup.h
 *  模块:   widget（L7 控件与样式） / popup（弹出层：内容、位置、模态与自动关闭）
 *  职责:   弹出层控件的内容承载、摆放位置、模态性与自动关闭策略
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **模态与自动关闭是两件事**：模态（modal）决定"弹出期间谁能被交互"，
 *      自动关闭（auto-close）决定"什么时候自己收起"。前者是**输入路由**语义
 *      （L5 派发阶段拦截），后者是**生命周期**语义（收起即摘除）。压成一个
 *      布尔会让"模态但常驻"（如模态对话框不自动关）无法表达。
 *
 *      **位置用"放置策略 + 坐标"表达，而不是只给坐标**：组合框的下拉要在
 *      控件下方、上下文菜单要在指针处、居中对话框要在父窗口中央——这三种
 *      的坐标来源完全不同。若只给绝对坐标，调用方就得自己算"控件下方"的
 *      位置，而控件一移动就得重算。故策略由内核解释，坐标只在需要时给出。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（模态期间被拦截的输入不
 *      产生状态转移；弹出层自身置位 XG_STATE_FOCUSED）、默认绘制（kind 默认
 *      实现，可经 XgWidget_SetHooks 覆盖）、a11y 角色（GROUP——当前角色表
 *      **没有 POPUP 角色**，已登记为契约问题）、样式属性（经
 *      XgStyle_AskDefault 按 kind 取默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgPopup、XgPopupPlacement、XgPopupFlags、XgPopupOpts、
 *          XG_ROLE_POPUP_DEFAULT、XgPopup_*
 *  不变量: 同一时刻至多一个弹出层可见（模态弹出层独占输入）；弹出层内容
 *          至多一个控件；位置坐标以宿主控件局部坐标表达
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *      2026-10-20  rev2  负责人冻结 E2-4 头；默认 a11y 角色改取 POPUP
 *============================================================================*/
#ifndef XGUI_WIDGET_POPUP_H
#define XGUI_WIDGET_POPUP_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 弹出层控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：弹出层**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_POPUP, parent, &w)` 创建后直接当作
/// `XgPopup` 使用。不另设一套创建路径。
typedef XgHandle XgPopup;

/// 弹出层放置策略（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgPopupPlacement {
    XG_POPUP_PLACEMENT_POINTER   = 0,  ///< 指针处（上下文菜单）
    XG_POPUP_PLACEMENT_ABSOLUTE  = 1,  ///< 绝对坐标（spec 的 x/y）
    XG_POPUP_PLACEMENT_RELATIVE  = 2,  ///< 相对宿主控件（spec 的 x/y 为偏移）
    XG_POPUP_PLACEMENT_CENTER    = 3   ///< 宿主控件居中
} XgPopupPlacement;

/// 弹出层标志位（位掩码；数值即 ABI，只追加不复用）[STABLE]
typedef enum XgPopupFlags {
    XG_POPUP_FLAG_NONE        = 0x0000,  ///< 无标志（零值哨兵）
    XG_POPUP_FLAG_MODAL       = 0x0001,  ///< 模态：弹出期间拦截其余输入
    XG_POPUP_FLAG_AUTO_CLOSE  = 0x0002,  ///< 自动关闭：点击外部即收起
    XG_POPUP_FLAG_NO_GRAVITY  = 0x0004   ///< 禁止翻转：不因越界而翻转方位
} XgPopupFlags;

/// 弹出层描述（版本化选项结构）[STABLE]
///
/// 以 `structSize` 打头：将来追加字段时，按旧头编译的调用方会被**大声拒绝**
/// （读取侧据 structSize 以 XG_BAD_PARAM 拒收），而不是静默越界读。
typedef struct XgPopupOpts {
    int32_t   structSize;  ///< **必须** = sizeof(XgPopupOpts)（向前兼容守卫）
    XgWidget  content;     ///< 内容控件句柄（XG_HANDLE_NULL 表示暂无内容）
    XgPopupPlacement placement; ///< 放置策略。
    uint32_t  flags;       ///< 弹出层标志位（见 XgPopupFlags）
    float     x;           ///< 坐标 X（放置策略需要时有效；宿主局部坐标）
    float     y;           ///< 坐标 Y（放置策略需要时有效；宿主局部坐标）
} XgPopupOpts;

/// 弹出层控件的默认可访问角色 [STABLE]
///
/// 弹出层取 POPUP（菜单宿主 / 浮层容器）。
#define XG_ROLE_POPUP_DEFAULT XG_A11Y_ROLE_POPUP

/**
 * @brief 设置弹出层内容。[STABLE]
 * @param[in] popup   弹出层控件句柄。
 * @param[in] content 内容控件句柄（XG_HANDLE_NULL 表示清空内容）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   popup 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_WIDGET_REPARENTED content 已属于其它父节点。
 * @note 内容控件**不被销毁**——所有权仍属调用方。
 * @see XgPopup_AskContent()
 */
XgStatus XgPopup_SetContent(XgPopup popup, XgWidget content);

/**
 * @brief 查询弹出层内容。[STABLE]
 * @param[in]  popup 弹出层控件句柄。
 * @param[out] out   内容控件句柄（无内容时为 XG_HANDLE_NULL；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   popup 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgPopup_SetContent()
 */
XgStatus XgPopup_AskContent(XgPopup popup, XgWidget* out);

/**
 * @brief 显示弹出层。[STABLE]
 * @param[in] popup 弹出层控件句柄。
 * @param[in] spec  弹出描述（structSize 必须与本头一致；可空表示用默认值）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   popup 无效，或 spec 的 structSize 不符。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_IN_USE      已有模态弹出层可见。
 * @note 幂等：已可见时更新描述并返回 XG_OK。
 * @see XgPopup_Hide()
 */
XgStatus XgPopup_Show(XgPopup popup, const XgPopupOpts* spec);

/**
 * @brief 隐藏弹出层。[STABLE]
 * @param[in] popup 弹出层控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   popup 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 幂等：未可见时返回 XG_OK；隐藏会解除模态输入拦截。
 * @see XgPopup_Show()
 */
XgStatus XgPopup_Hide(XgPopup popup);

/**
 * @brief 查询弹出层是否可见。[STABLE]
 * @param[in]  popup 弹出层控件句柄。
 * @param[out] out   是否可见（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   popup 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgPopup_Show()
 */
XgStatus XgPopup_AskVisible(XgPopup popup, bool* out);

/**
 * @brief 设置弹出层标志位。[STABLE]
 * @param[in] popup 弹出层控件句柄。
 * @param[in] flags 标志位（见 XgPopupFlags）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   popup 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 可见期间修改 XG_POPUP_FLAG_MODAL 会立即改变输入拦截状态。
 * @see XgPopup_AskFlags()
 */
XgStatus XgPopup_SetFlags(XgPopup popup, uint32_t flags);

/**
 * @brief 查询弹出层标志位。[STABLE]
 * @param[in]  popup 弹出层控件句柄。
 * @param[out] out   标志位（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   popup 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgPopup_SetFlags()
 */
XgStatus XgPopup_AskFlags(XgPopup popup, uint32_t* out);

/**
 * @brief 移动弹出层。[STABLE]
 * @param[in] popup 弹出层控件句柄。
 * @param[in] x     目标 X（宿主局部坐标；逻辑像素）。
 * @param[in] y     目标 Y（宿主局部坐标；逻辑像素）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   popup 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 仅对 XG_POPUP_PLACEMENT_ABSOLUTE / RELATIVE 有效；其余策略忽略。
 * @see XgPopup_AskPosition()
 */
XgStatus XgPopup_MoveTo(XgPopup popup, float x, float y);

/**
 * @brief 查询弹出层位置。[STABLE]
 * @param[in]  popup 弹出层控件句柄。
 * @param[out] outX  当前 X（宿主局部坐标；失败时不写；可空）。
 * @param[out] outY  当前 Y（宿主局部坐标；失败时不写；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   popup 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgPopup_MoveTo()
 */
XgStatus XgPopup_AskPosition(XgPopup popup, float* outX, float* outY);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_POPUP_H */
