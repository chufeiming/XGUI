/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TextLineImpl.h
 *  模块:   widget（L7 控件与样式） / internal（单行文本输入内部实现）
 *  职责:   单行文本输入的默认绘制、编辑提交入口与内部注册表清扫入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgTextLine_*` 九个冻结导出。
 *      **密码态：值是明文、呈现是掩码**（冻结头说明）。文本值仍是明文（否则
 *      剪贴板、输入法、宿主校验都拿不到真值），但**绘制与无障碍朗读一律掩码**
 *      ——屏幕阅读器会把控件文本念出来，在公共场合朗读明文密码是**信息泄漏**。
 *      ⇒ 本控件把"给 a11y 用的文本"换成掩码，而 `XgTextLine_AskText()` 仍是
 *      明文（只有**程序化读取**才得明文）。
 *
 *      **编辑提交口在内部面**：公共面是**纯值模型**（冻结头说明：变更回调"仅在
 *      用户交互引发时触发"），而"用户交互"由宿主/输入层驱动 ⇒ 派发口必须留在
 *      层内。`XgITextLine_CommitText()` 就是这个派发口：宿主在收到用户的编辑
 *      后调用它，它负责校验（只读 / 超长）、落值并派发变更回调。
 *
 *      **只读态只有一个事实源**：`XG_STATE_READONLY`（交互层白名单里可外部
 *      设置的语义位）。本控件**不设** `SetReadOnly()` 之类的私有开关 ⇒ 不存在
 *      "状态位已置而私有开关未置"这种无解局面。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/textline、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgITextLine_DefaultPaint、XgITextLine_CommitText、
 *          XgITextLine_ResetRegistry
 *  不变量: 文本恒为 NUL 结尾的 UTF-8；超长写入被拒（返回 XG_RANGE）而不截断；
 *          XG_STATE_READONLY 置位时编辑接口返回 XG_READONLY；
 *          密码态下**绘制与无障碍朗读恒为掩码**
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：单行文本输入真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_TEXTLINEIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_TEXTLINEIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/TextLine.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 单行输入的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**边框环**（样式默认边框色，四条 1 逻辑像素的细矩形）。
 *       **不含文字与光标**——文字需 L3 排版、光标属 L5 输入，控件层不自行排版。
 * @note 密码态下若由宿主排版文字，宿主**必须**用掩码文本（掩码由控件提供，
 *       见 `XgITextLine_DisplayText`）。
 */
XgStatus XgITextLine_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 用户编辑提交（派发变更回调的层内入口）。[INTERNAL]
 * @param[in] w    单行文本输入控件句柄。
 * @param[in] text 用户编辑后的文本（UTF-8；NUL 结尾）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   句柄无效、种类不符或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_READONLY     控件处于只读态（XG_STATE_READONLY 置位）。
 * @retval XG_RANGE        文本超过长度上限（**不静默截断**）。
 * @note 语义：校验（只读 / 超长）→ 落值 → **文本真的变了才**派发变更回调。
 * @warning 回调在派发栈内被调用 ⇒ 回调内**不得**销毁或摘除该控件。
 */
XgStatus XgITextLine_CommitText(XgWidget w, const char* text);

/**
 * @brief 取控件的**呈现文本**（密码态下为掩码；供宿主排版与朗读使用）。[INTERNAL]
 * @param[in]  w   单行文本输入控件句柄。
 * @param[out] out 呈现文本（**borrowed**；仅调用内有效；密码态下为掩码）。
 * @param[out] len 字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   句柄无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **明文只经 `XgTextLine_AskText()` 出**；本入口给出的是**呈现/朗读**用
 *       的文本（密码态下恒为掩码）——朗读明文密码是信息泄漏。
 */
XgStatus XgITextLine_DisplayText(XgWidget w, const char** out, int32_t* len);

/**
 * @brief 清扫单行文本输入的内部注册表（退出时调用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 幂等；清扫后既有控件句柄的**控件层状态**一律失效（须重新创建控件）。
 */
XgStatus XgITextLine_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_TEXTLINEIMPL_H */
