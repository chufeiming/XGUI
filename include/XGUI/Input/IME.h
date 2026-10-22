/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   IME.h
 *  模块:   input（L5 输入与事件） / ime（输入法会话）
 *  职责:   输入法会话状态机、能力协商、预编辑串与提交
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **预编辑串与已提交文本必须分离**：IME 组合期间，"预编辑"是尚未
 *      确定的文本（可能被改写、被取消），"已提交"才是确定内容。二者混在
 *      一个缓冲里 ⇒ 用户按退格时删掉了已提交的文本。这是中文输入最常见的
 *      缺陷来源。
 *
 *      **预编辑串可为空**：`setMarkedText` 传空串表示取消预编辑，
 *      不是"预编辑为空文本"。这两种语义必须区分——macOS 的
 *      `NSTextInputClient` 正是这个模型，Windows TSF 则用单独的
 *      "composition 结束"事件表达。XGUI 统一为"空串 = 取消组合"。
 *
 *      **三平台协议差异巨大**：Windows TSF 是 COM 体系（回调 + 状态对象）、
 *      macOS 是 `NSTextInputClient`（marked text 模型）、X11 是 XIM
 *      （就地插入预编辑）、Wayland 是 `text-input-v3`（显式状态机）。
 *      XGUI 用统一会话状态机 + 能力协商 + 优雅降级把它们收敛：
 *      无 IME 时由 `XgIme_SynthesizeText` 按键码合成文本。
 *      能力位是降级的依据：平台不支持候选窗（on-screen keyboard）时
 *      上层应隐藏候选入口，而不是等一个永远不会来的事件。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、input/event
 *  导出:   XgImeState、XgImeCap、XgIme_*
 *  不变量: 同一 IME 上下文同一时刻至多一个预编辑串；
 *          状态迁移只允许 IDLE↔COMPOSING→COMMITTING→IDLE
 *  线程:   ctx-confined（IME 会话归属 UI 线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L5 输入与事件）
 *      2026-10-23  rev2  「说明」4→3 段：合并「三平台协议差异巨大」与「能力位是降级的依据」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *============================================================================*/
#ifndef XGUI_INPUT_IME_H
#define XGUI_INPUT_IME_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Input/Event.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 输入法会话状态 [STABLE]
typedef enum XgImeState {
    XG_IME_IDLE       = 0,  ///< 空闲（无组合）
    XG_IME_COMPOSING  = 1,  ///< 组合中（有预编辑串）
    XG_IME_COMMITTING = 2,  ///< 即将提交
    XG_IME_SUSPENDED  = 3   ///< 已挂起（焦点丢失/窗口最小化）
} XgImeState;

/// 输入法能力位 [STABLE]
typedef enum XgImeCap {
    XG_IME_CAP_NONE        = 0x00000000,  ///< 无能力
    XG_IME_CAP_PREEDIT     = 0x00000001,  ///< 支持预编辑串（组字可视化）
    XG_IME_CAP_CANDIDATE   = 0x00000002,  ///< 支持候选列表
    XG_IME_CAP_COMMIT      = 0x00000004,  ///< 支持提交串
    XG_IME_CAP_ON_SCREEN   = 0x00000008,  ///< 候选窗在屏内（否则走系统窗）
    XG_IME_CAP_DEAD_KEY    = 0x00000010,  ///< 支持死键
    XG_IME_CAP_HOTKEY_BYPASS = 0x00000020 ///< 支持"修饰键直通"（IME 不消费时应用仍收到）
} XgImeCap;

/**
 * @brief 查询输入法会话状态。[STABLE]
 * @param[in]  ctx  输入法上下文句柄。
 * @param[out] out 状态输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      ctx 无效或 out 为空。
 * @retval XG_STALE_HANDLE   句柄悬空。
 * @retval XG_INPUT_NO_IME   当前平台无 IME 能力。
 */
XgStatus XgIme_AskState(XgImeContext ctx, XgImeState* out);

/**
 * @brief 取当前预编辑串。[STABLE]
 * @param[in]  ctx 输入法上下文句柄。
 * @param[out] out 预编辑串指针（**borrowed**，仅在当前调用栈内有效；失败时不写）。
 * @param[out] len 字节数（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    ctx 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_NOT_FOUND    当前无预编辑串（状态非 COMPOSING）。
 * @note 指针**仅在本次调用内有效**——需要持有必须复制。
 *       预编辑串可为空串（表示"取消组合"），此时返回 XG_OK 且 len=0。
 */
XgStatus XgIme_AskPreedit(XgImeContext ctx, const char** out, int32_t* len);

/**
 * @brief 查询输入法能力位。[STABLE]
 * @param[in]  ctx 输入法上下文句柄。
 * @param[out] caps 能力位输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    ctx 无效或 caps 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 能力位是**降级的依据**：宿主据此隐藏不支持的入口。
 */
XgStatus XgIme_AskCaps(XgImeContext ctx, uint32_t* caps);

/**
 * @brief 注入提交串（由平台 IME 层调用）。[STABLE]
 * @param[in] ctx  输入法上下文句柄。
 * @param[in] text 提交文本（UTF-8）。
 * @param[in] len  字节数；< 0 表示按 NUL 结尾计算。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    ctx 无效或 text 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 提交后组合状态回到 IDLE。
 */
XgStatus XgIme_Commit(XgImeContext ctx, const char* text, int32_t len);

/**
 * @brief 取消当前组合。[STABLE]
 * @param[in] ctx 输入法上下文句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    ctx 无效。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 取消只丢弃**预编辑**，不影响已提交文本（两者的分离是 IME 正确性的前提）。
 */
XgStatus XgIme_Cancel(XgImeContext ctx);

/**
 * @brief 设定 IME 的焦点对象。[STABLE]
 * @param[in] ctx    输入法上下文句柄。
 * @param[in] target 焦点对象句柄；0 表示无焦点。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    ctx 无效。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 焦点变化会挂起/恢复 IME 会话（状态迁移到 SUSPENDED / IDLE）。
 */
XgStatus XgIme_SetFocus(XgImeContext ctx, XgHandle target);

/**
 * @brief 无 IME 时的按键合成降级。[STABLE]
 * @param[in]  keyEv 按键事件。
 * @param[out] out   合成文本指针（borrowed；失败时不写）。
 * @param[out] len   字节数（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    keyEv 或 out 为空。
 * @retval XG_NOT_FOUND    该按键不产生字符（如功能键、修饰键）。
 * @note 降级路径必须覆盖**基本拉丁输入**；完整 IME（如中文拼音）无降级——
 *       此时上层应提示"当前环境不支持该输入方式"，而不是静默丢字符。
 */
XgStatus XgIme_SynthesizeText(const XgKeyEvent* keyEv, const char** out, int32_t* len);

/**
 * @brief 设置当前会话的**预编辑串**（组合中的可见文本）。[STABLE]
 * @param[in] ctx  输入法会话句柄。
 * @param[in] text 预编辑串（UTF-8；可空 ⇒ 等价于取消组合）。
 * @param[in] len  text 的字节数（不含结尾 NUL；< 0 视为非法）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    ctx 无效，或 text 为空而 len 非 0，或 len < 0。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **这是"平台 IME 后端 → 内核"的注入口**：没有它，宿主/后端无法把组合中的
 *       文本送进内核 ⇒ 预编辑状态机无法被驱动（`tools/ime` 的 `PREEDIT_INJECTION_API`
 *       判据因此长期 UNVERIFIED）。与 `XgIme_AskPreedit` 构成**同一份事实的两个方向**。
 * @note 预编辑串**不是已提交文本**：调用方不得用它替代 `XgIme_Commit`。
 * @see XgIme_AskPreedit()
 * @see XgIme_Commit()
 */
XgStatus XgIme_SetPreedit(XgImeContext ctx, const char* text, int32_t len);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_INPUT_IME_H */
