/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   EditImpl.h
 *  模块:   widget（L7 控件与样式） / internal（多行文本编辑内部实现）
 *  职责:   多行文本编辑的默认绘制、编辑提交入口与内部注册表清扫入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄与 `XgEdit_*` 九个冻结导出。
 *      **多行编辑与单行输入是"同一份值模型 + 一条换行策略"**（冻结头说明）：
 *      二者的值都只是文本、都有长度上限、都由 `XG_STATE_READONLY` 表达只读；
 *      差别只在"文本如何折行"。⇒ 本控件与单行输入**共用同一套语义口径**，
 *      避免"两套实现各自演化 ⇒ 语义漂移"。
 *
 *      **编辑提交口在内部面**：公共面是**纯值模型**（冻结头说明：变更回调"仅在
 *      用户交互引发时触发"），而"用户交互"由宿主/输入层驱动 ⇒ 派发口必须留在
 *      层内。`XgIEdit_CommitText()` 就是这个派发口。
 *
 *      **v1 不做选区/光标 API**（冻结头说明）：选区是输入交互的产物，属 L5
 *      输入与 L3 文本的领域；把它塞进控件公共头就等于引入第二套光标模型。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/edit、widget/widget（仅允许向下或同层依赖）
 *  导出:   XgIEdit_DefaultPaint、XgIEdit_CommitText、XgIEdit_ResetRegistry
 *  不变量: 文本恒为 NUL 结尾的 UTF-8；超长写入被拒（返回 XG_RANGE）而不截断；
 *          XG_STATE_READONLY 置位时编辑接口返回 XG_READONLY
 *  线程:   thread-affine（入口绑定控件所属线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：多行文本编辑真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_EDITIMPL_H
#define XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_EDITIMPL_H

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Edit.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 多行编辑的默认绘制（kind 默认实现；可经 XgWidget_SetHooks 覆盖）。[INTERNAL]
 * @param[in] w    被绘制的控件句柄。
 * @param[out] ctx 绘制上下文（只读视图 + 追加能力）。
 * @param[in] user 用户数据（本实现不用）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ctx 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制内容：**边框环**（样式默认边框色，四条 1 逻辑像素的细矩形）。
 *       **不含文字**——文字需 L3 排版，控件层不自行排版。
 */
XgStatus XgIEdit_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 用户编辑提交（派发变更回调的层内入口）。[INTERNAL]
 * @param[in] w    多行文本编辑控件句柄。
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
XgStatus XgIEdit_CommitText(XgWidget w, const char* text);

/**
 * @brief 清扫多行文本编辑的内部注册表（退出时调用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 幂等；清扫后既有控件句柄的**控件层状态**一律失效（须重新创建控件）。
 */
XgStatus XgIEdit_ResetRegistry(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_CONTROLS_BASIC_EDITIMPL_H */
