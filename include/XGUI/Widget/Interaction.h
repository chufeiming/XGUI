/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Interaction.h
 *  模块:   widget（L7 控件与样式） / interaction（交互状态机、状态位与拖放）
 *  职责:   交互状态位、状态转移查询、业务手势注册与拖放目标契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **状态是位集合而不是枚举**（09 篇 §4.1）：状态之间**正交共存**——一个
 *      控件可以同时是 hover | focused | checked。位掩码一次表达组合，枚举
 *      则会爆炸成 2^n 个组合。Qt 的 `QStyle::StateFlag` 与 GTK4 的
 *      `GtkStateFlags` 都是位标志，本引擎与之同构。
 *
 *      **但比三方多做一步：状态是样式选择器的编译期输入**（09 篇 §5.4）。
 *      GTK4 的 `:focus-visible` 伪类**同时设在焦点控件与其所有祖先**
 *      （研究篇 §6 记录的"unlike CSS"语义反转），本引擎不做这种隐式传播——
 *      祖先需要感知后代状态时，走**显式查询** XgInteraction_AskChildState()。
 *
 *      **业务手势在内核手势之外注册**（09 篇 §4.5）：内核手势（拖/缩放/旋转/
 *      长按）由 L5 识别（03 篇 §9），业务手势（如 CAD 的两点平移）由 L7 注册
 *      到 L5 识别器上——**注册而非继承**，因为本引擎的公共面是纯 C ABI，
 *      没有可供继承的 C++ 类。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle（仅允许向下依赖）
 *  导出:   XG_STATE_*、XG_PRESSED_HOLD_MS、XG_MIME_*、XgInteractionStats、
 *          XgGestureBinding、XgDropTarget、XgDropCallbackFn、XgInteraction_*、
 *          XgDropTarget_*
 *  不变量: DISABLED 置位时 HOVERED/ACTIVE/FOCUS_VISIBLE 均未置位；
 *          FOCUS_VISIBLE 置位时 FOCUSED 必置位；INDETERMINATE 与 CHECKED 互斥
 *  线程:   thread-affine（交互状态绑定所属控件的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *      2026-10-21  rev2  写明 XgInteraction_SetState 的白名单（7 个语义位）
 *                       ——此前只说"等语义位"，不可机器核对
 *      2026-10-24  rev3  「导出」字段订正：`XgState_*` → `XG_STATE_*`（大小写笔误）
 *      2026-10-24  rev4  「导出」字段**补列**本头真实提供的 `XG_MIME_*` 宏族
 *                      （「导出」字段失真有**两个方向**：列了没有／有而没列）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERACTION_H
#define XGUI_WIDGET_INTERACTION_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 交互状态位（位掩码；数值即 ABI，只追加不复用）[STABLE]
#define XG_STATE_NONE          0x00000000  ///< 无状态（零值哨兵）
#define XG_STATE_HOVERED       0x00000001  ///< 指针悬停在其上（1u << 0）
#define XG_STATE_ACTIVE        0x00000002  ///< 已按下，按住期间（1u << 1）
#define XG_STATE_PRESSED       0x00000004  ///< 已点击并释放，短暂高亮（1u << 2）
#define XG_STATE_FOCUSED       0x00000008  ///< 持有键盘焦点（1u << 3）
#define XG_STATE_FOCUS_VISIBLE 0x00000010  ///< 焦点可见，键盘导航引起（1u << 4）
#define XG_STATE_DISABLED      0x00000020  ///< 禁用（1u << 5）
#define XG_STATE_CHECKED       0x00000040  ///< 选中或勾选（1u << 6）
#define XG_STATE_INDETERMINATE 0x00000080  ///< 三态中的未定（1u << 7）
#define XG_STATE_SELECTED      0x00000100  ///< 在列表中被选中（1u << 8）
#define XG_STATE_DRAGGING      0x00000200  ///< 正被拖动（1u << 9）
#define XG_STATE_DROP_TARGET   0x00000400  ///< 是拖放的放置目标（1u << 10）
#define XG_STATE_EXPANDED      0x00000800  ///< 展开态，折叠面板或树节点（1u << 11）
#define XG_STATE_BUSY          0x00001000  ///< 忙碌，屏蔽重复触发（1u << 12）
#define XG_STATE_READONLY      0x00002000  ///< 只读，可聚焦可复制不可编辑（1u << 13）

/// 按下高亮的保持时长（毫秒）[STABLE]
#define XG_PRESSED_HOLD_MS 120

/// 拖放数据类型（UTF-8 MIME 风格标识）[STABLE]
#define XG_MIME_TEXT "text/plain;charset=utf-8"

/// 交互统计（可观测性）[STABLE]
typedef struct XgInteractionStats {
    int64_t transitionCount; ///< 累计状态转移次数
    int64_t gestureClaimCount;///< 累计手势认领次数
    int64_t gestureRejectCount;///< 累计手势拒绝次数
    int64_t dragBeginCount;  ///< 累计拖放开始次数
    int64_t dropAcceptCount; ///< 累计拖放接受次数
} XgInteractionStats;

/// 业务手势绑定（把 L5 识别器绑定到 L7 控件与作用域）[STABLE]
typedef struct XgGestureBinding {
    int32_t   structSize;  ///< 结构大小（向前兼容守卫）
    uint32_t  gestureId;   ///< L5 手势识别器 id（XgGesture_Register 的返回值）
    XgHandle  owner;       ///< 归属控件（XG_HANDLE_NULL 表示由 L7 内部路由）
    uint32_t  priority;    ///< 同族内仲裁优先级（越大越优先）
    XgHandle* scope;       ///< 生效范围（可空 = owner 自身及其子树）
    int32_t   scopeCount;  ///< 范围长度
} XgGestureBinding;

/// 拖放落点回调类型 [STABLE]
typedef XgStatus (*XgDropCallbackFn)(XgWidget w, const char* mimeType,
                                      const void* data, int32_t bytes, void* user);

/// 拖放目标句柄（放置目标的能力描述）[STABLE]
typedef XgHandle XgDropTarget;

/**
 * @brief 查询控件的交互状态掩码。[STABLE]
 * @param[in]  w   控件句柄。
 * @param[out] out 状态位掩码（见 XG_STATE_*）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 状态位只由 L7 内部状态机修改；外部只能经 XgInteraction_SetState()。
 * @see XgInteraction_SetState()
 */
XgStatus XgInteraction_AskState(XgWidget w, uint32_t* out);

/**
 * @brief 设置控件的白名单交互状态位。[STABLE]
 * @param[in] w    控件句柄。
 * @param[in] bits 状态位掩码（只允许白名单位，见 XgInteraction_SetState 可设位）。
 * @param[in] on   true 置位，false 清位。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 bits 含不可外部设置的位。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 外部**不可**设置 HOVERED/ACTIVE/PRESSED/FOCUS_VISIBLE（它们由
 *       状态机根据输入与焦点事件推导）。
 *       **可设置的位（白名单）**：`XG_STATE_CHECKED` / `XG_STATE_INDETERMINATE`
 *       / `XG_STATE_SELECTED` / `XG_STATE_EXPANDED` / `XG_STATE_BUSY` /
 *       `XG_STATE_READONLY` / `XG_STATE_DISABLED`（7 个语义位）。
 *       ⚠ 传入白名单外的位 ⇒ `XG_BAD_PARAM`（**不静默忽略**）。
 * @see XgInteraction_AskState()
 */
XgStatus XgInteraction_SetState(XgWidget w, uint32_t bits, bool on);

/**
 * @brief 查询控件子树内是否存在处于某状态的控件。[STABLE]
 * @param[in]  w    控件句柄。
 * @param[in]  mask 状态位掩码（任一位命中即为真）。
 * @param[out] out  是否命中（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_LAYOUT_DEPTH_LIMIT 子树深度超限。
 * @note 这是**显式查询**而非隐式状态传播——祖先的样式不被远处后代的状态污染。
 * @note 遍历用显式栈（禁递归）。
 * @see XgInteraction_AskState()
 */
XgStatus XgInteraction_AskChildState(XgWidget w, uint32_t mask, bool* out);

/**
 * @brief 注册业务手势（把 L5 识别器绑定到 L7 控件与作用域）。[STABLE]
 * @param[in] binding 手势绑定描述。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   binding 为空或字段非法（structSize 不符、范围句柄无效）。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_ALREADY_EXISTS 该 gestureId 已注册。
 * @note 手势 id 来自 L5 的 XgGesture_Register()；本接口只负责**作用域与归属**。
 * @see XgInteraction_UnregisterGesture()
 */
XgStatus XgInteraction_RegisterGesture(const XgGestureBinding* binding);

/**
 * @brief 注销业务手势。[STABLE]
 * @param[in] gestureId L5 手势识别器 id。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   gestureId 非法。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   该手势未注册。
 * @see XgInteraction_RegisterGesture()
 */
XgStatus XgInteraction_UnregisterGesture(uint32_t gestureId);

/**
 * @brief 创建拖放目标。[STABLE]
 * @param[out] out 拖放目标句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       内存不足或超出 Arena 配额。
 * @see XgDropTarget_AddMime()
 */
XgStatus XgDropTarget_Create(XgDropTarget* out);

/**
 * @brief 向拖放目标添加可接受的数据类型。[STABLE]
 * @param[in] target   拖放目标句柄。
 * @param[in] mimeType MIME 风格标识（UTF-8；NUL 结尾）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   target 无效或 mimeType 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_ALREADY_EXISTS 该类型已添加。
 * @note 目标类型的**协商顺序**由平台决定（Wayland 走 data-device 协议）。
 * @see XgDropTarget_Create()
 */
XgStatus XgDropTarget_AddMime(XgDropTarget target, const char* mimeType);

/**
 * @brief 把拖放目标绑定到控件。[STABLE]
 * @param[in] w      控件句柄。
 * @param[in] target 拖放目标句柄（XG_HANDLE_NULL 表示解除绑定）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绑定后拖放悬停其上会置位 XG_STATE_DROP_TARGET。
 * @see XgDropTarget_Create()
 */
XgStatus XgInteraction_SetDropTarget(XgWidget w, XgDropTarget target);

/**
 * @brief 设置拖放落点回调。[STABLE]
 * @param[in] w    控件句柄。
 * @param[in] fn   落点回调（可空 ⇒ 清除）。
 * @param[in] user 用户数据（回调时原样回传）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgInteraction_SetDropTarget()
 */
XgStatus XgInteraction_SetDropCallback(XgWidget w, XgDropCallbackFn fn, void* user);

/**
 * @brief 取交互统计。[STABLE]
 * @param[out] out 统计快照（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 纯查询，无副作用。
 * @see XgInteractionStats
 */
XgStatus XgInteraction_AskStats(XgInteractionStats* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERACTION_H */
