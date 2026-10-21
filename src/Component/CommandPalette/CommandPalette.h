/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   CommandPalette.h
 *  模块:   component（可选高级控件库） / commandpalette（命令面板机制）
 *  职责:   命令面板机制：模糊匹配排序、焦点抢占与归还、异步结果提供者
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Component 层的公共头**：它**不进 include/XGUI/ 目录**（核心冻结
 *      面不得被可选库撑大）。使用者自行把 `src/` 加入 include 路径，然后
 *      `#include "Component/CommandPalette/CommandPalette.h"`。
 *
 *      **只含机制，不含业务语义**（26 篇 §0.1 的推论 1）：面板不知道"新建
 *      文件"是什么，它只知道"有条目、条目有标题与关键词、标题能被一段查询
 *      模糊匹配"。条目的语义由使用者定义。
 *
 *      **不自行实现基础控件**（推论 2）：本组件不造输入框、不造列表。它提供
 *      **匹配排序 + 焦点记账 + 异步取数**三样机制。
 *
 *      **焦点抢占是"令牌机制"**：L7 迄今**没有**焦点管理 API（无
 *      `XgWidget_SetFocus`），因此本组件提供的是**抢占用/归还目标的记账**，
 *      宿主据此裁决按键路由。组件**不假装**自己能设置系统焦点。
 *
 *      **所有权三态**：
 *        · `XgCommandPalette*` 实例：**调用方拥有**（Create/Destroy 配对）；
 *        · 实例内部的条目池：**组件自有**（随 Destroy 整体释放）；
 *        · 条目的 id / 标题 / 关键词：**组件自有**（调用时**拷贝**进实例）；
 *        · 提供者与命令回调的 `user` 指针：**借用**（组件不接管生命周期）。
 *
 *      **线程亲和**：实例绑定创建线程；跨线程访问返回 XG_WRONG_THREAD。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/widget（仅向下依赖；不引用任何 Internal 私有头）
 *  导出:   XgCommandPalette、XgCommandPaletteState、XgCommandPaletteEntry、
 *          XgCommandPaletteProviderFn、XgCommandPaletteCommandFn、
 *          XgCommandPalette_*
 *  不变量: 条目 id 唯一；查询非空时，结果只含能与查询模糊匹配的条目；
 *          结果按得分降序排列、同分保持注册顺序（**确定性**）；面板关闭时
 *          焦点归还目标恒为打开时记录的控件
 *  线程:   thread-affine（实例绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *============================================================================*/
#ifndef XGUI_COMPONENT_COMMANDPALETTE_COMMANDPALETTE_H
#define XGUI_COMPONENT_COMMANDPALETTE_COMMANDPALETTE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 命令标识符最大长度（含结尾 NUL）。
#define XG_COMMAND_PALETTE_ID_MAX 40

/// 命令标题最大长度（含结尾 NUL）。
#define XG_COMMAND_PALETTE_TITLE_MAX 80

/// 命令关键词最大长度（含结尾 NUL）。
#define XG_COMMAND_PALETTE_KEYWORD_MAX 80

/// 面板容量上限（超限返回 XG_OVERFLOW，不静默扩容）。
#define XG_COMMAND_PALETTE_MAX_ENTRIES 96
#define XG_COMMAND_PALETTE_MAX_PUSHED 48

/// 面板状态。
typedef enum XgCommandPaletteState {
    XG_COMMAND_PALETTE_STATE_IDLE    = 0,  ///< 空闲（未设置查询）
    XG_COMMAND_PALETTE_STATE_PENDING = 1,  ///< 已发起取数，等待提供者回填
    XG_COMMAND_PALETTE_STATE_READY   = 2   ///< 结果就绪（可查询排名）
} XgCommandPaletteState;

/// 命令条目（注册项与异步推入项共用同一形状）。
typedef struct XgCommandPaletteEntry {
    char   id[XG_COMMAND_PALETTE_ID_MAX];               ///< 命令 id
    char   title[XG_COMMAND_PALETTE_TITLE_MAX];         ///< 标题（参与匹配）
    char   keywords[XG_COMMAND_PALETTE_KEYWORD_MAX];    ///< 关键词（参与匹配）
    int32_t score;                                      ///< 最近一次匹配的得分（越大越靠前）
} XgCommandPaletteEntry;

/// 命令面板实例（不透明类型）。
typedef struct XgCommandPalette XgCommandPalette;

/// 异步结果提供者（面板在查询变化时调用它索取候选）。
/// @param[in] query 当前查询文本（**借用**，仅在调用期间有效）。
/// @param[in] user  注册时传入的用户数据（**借用**）。
/// @return XgStatus 成功返回 XG_OK；非零值被面板记为**取数失败**（面板转入
///         READY 且结果为空，不伪成功）。
/// @note 提供者可在回调内经 `XgCommandPalette_PushEntry()` 推入候选项；
///       回调外调用该接口返回 XG_BUSY。
typedef XgStatus (*XgCommandPaletteProviderFn)(const char* query, void* user);

/// 命令执行回调（面板激活某条结果时调用）。
/// @param[in] commandId 被激活的命令 id（**借用**，仅在调用期间有效）。
/// @param[in] user      注册时传入的用户数据（**借用**）。
/// @return XgStatus 成功返回 XG_OK；非零值原样回传给激活者。
typedef XgStatus (*XgCommandPaletteCommandFn)(const char* commandId, void* user);

/**
 * @brief 创建一个命令面板实例。[STABLE]
 * @param[out] out 新建实例（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       内存不足。
 * @see XgCommandPalette_Destroy()
 */
XgStatus XgCommandPalette_Create(XgCommandPalette** out);

/**
 * @brief 销毁命令面板实例。[STABLE]
 * @param[in] palette 目标实例；NULL 时无操作。
 * @note 幂等：重复销毁安全。
 * @see XgCommandPalette_Create()
 */
void XgCommandPalette_Destroy(XgCommandPalette* palette);

/**
 * @brief 注册一条命令。[STABLE]
 * @param[in] palette  面板实例。
 * @param[in] id       命令 id（不可空、不可重复）。
 * @param[in] title    标题（不可空；参与模糊匹配）。
 * @param[in] keywords 关键词（可空；参与模糊匹配）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      palette / id / title 为空。
 * @retval XG_ALREADY_EXISTS 同名命令已存在（**条目数不变**）。
 * @retval XG_OVERFLOW      条目数超上限（**条目数不变**）。
 * @retval XG_RANGE          文本超出长度上限。
 * @see XgCommandPalette_SetQuery()
 */
XgStatus XgCommandPalette_AddCommand(XgCommandPalette* palette, const char* id,
                                      const char* title, const char* keywords);

/**
 * @brief 设置查询并触发取数与匹配。[STABLE]
 * @param[in] palette 面板实例。
 * @param[in] query   查询文本（可空 ⇒ 等价于空串）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 为空。
 * @note 未安装提供者时：立即完成匹配，面板状态转为 READY。
 *       装了提供者时：面板状态转为 PENDING，宿主在取数完成后调用
 *       `XgCommandPalette_Complete()` 完成匹配。
 * @see XgCommandPalette_Complete()
 */
XgStatus XgCommandPalette_SetQuery(XgCommandPalette* palette, const char* query);

/**
 * @brief 完成本轮取数并计算匹配排名。[STABLE]
 * @param[in] palette 面板实例。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 为空。
 * @note 幂等：已处于 READY 时会**按当前查询重算**排名。
 * @see XgCommandPalette_SetQuery()
 */
XgStatus XgCommandPalette_Complete(XgCommandPalette* palette);

/**
 * @brief 推入一条异步候选项（仅可在提供者回调内调用）。[STABLE]
 * @param[in] palette  面板实例。
 * @param[in] id       命令 id（不可空、不可与既有项重复）。
 * @param[in] title    标题（不可空）。
 * @param[in] keywords 关键词（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      palette / id / title 为空。
 * @retval XG_BUSY          当前不在提供者回调内（**未推入任何项**）。
 * @retval XG_ALREADY_EXISTS 同名命令已存在（**推入数不变**）。
 * @retval XG_OVERFLOW      推入数超上限（**推入数不变**）。
 * @see XgCommandPaletteProviderFn
 */
XgStatus XgCommandPalette_PushEntry(XgCommandPalette* palette, const char* id,
                                     const char* title, const char* keywords);

/**
 * @brief 查询面板状态。[STABLE]
 * @param[in]  palette 面板实例。
 * @param[out] out     状态输出（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 或 out 为空。
 * @see XgCommandPaletteState
 */
XgStatus XgCommandPalette_AskState(XgCommandPalette* palette, XgCommandPaletteState* out);

/**
 * @brief 查询结果条数（按排名）。[STABLE]
 * @param[in]  palette 面板实例。
 * @param[out] count   条数输出（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 或 count 为空。
 * @note 面板处于 PENDING 时恒为 0（结果尚未就绪）。
 * @see XgCommandPalette_AskResult()
 */
XgStatus XgCommandPalette_AskResultCount(XgCommandPalette* palette, int32_t* count);

/**
 * @brief 查询最近一次取数的结果码。[STABLE]
 * @param[in]  palette 面板实例。
 * @param[out] out     结果码输出（不可空；无取数记录时为 XG_OK）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 或 out 为空。
 * @note 取数失败时该码非零 ⇒ "没有结果"与"取数失败"可区分（不伪成功）。
 * @see XgCommandPalette_SetQuery()
 */
XgStatus XgCommandPalette_AskProviderStatus(XgCommandPalette* palette, XgStatus* out);

/**
 * @brief 按排名取一条结果。[STABLE]
 * @param[in]  palette 面板实例。
 * @param[in]  index   排名下标（0 起）。
 * @param[out] out     条目输出（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 或 out 为空。
 * @retval XG_RANGE     下标越界（或面板尚未就绪）。
 * @note 结果按得分降序排列，**同分保持注册顺序**（确定性）。
 * @see XgCommandPalette_AskResultCount()
 */
XgStatus XgCommandPalette_AskResult(XgCommandPalette* palette, int32_t index,
                                     XgCommandPaletteEntry* out);

/**
 * @brief 激活一条结果（执行其命令）。[STABLE]
 * @param[in] palette 面板实例。
 * @param[in] index   排名下标（0 起）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 为空。
 * @retval XG_RANGE          下标越界（**未执行任何命令**）。
 * @retval XG_NOT_IMPLEMENTED 未注册命令回调（**未执行任何命令**）。
 * @see XgCommandPalette_SetCommandHandler()
 */
XgStatus XgCommandPalette_Activate(XgCommandPalette* palette, int32_t index);

/**
 * @brief 注册命令执行回调（覆盖先前注册）。[STABLE]
 * @param[in] palette 面板实例。
 * @param[in] fn      回调（传 NULL 注销）。
 * @param[in] user    用户数据（**借用**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 为空。
 * @see XgCommandPalette_Activate()
 */
XgStatus XgCommandPalette_SetCommandHandler(XgCommandPalette* palette,
                                             XgCommandPaletteCommandFn fn, void* user);

/**
 * @brief 注册异步结果提供者（覆盖先前注册）。[STABLE]
 * @param[in] palette 面板实例。
 * @param[in] fn      提供者（传 NULL 注销 ⇒ 查询直接本地完成）。
 * @param[in] user    用户数据（**借用**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 为空。
 * @see XgCommandPalette_SetQuery()
 */
XgStatus XgCommandPalette_SetProvider(XgCommandPalette* palette,
                                       XgCommandPaletteProviderFn fn, void* user);

/**
 * @brief 打开面板并抢占焦点。[STABLE]
 * @param[in] palette       面板实例。
 * @param[in] inputWidget   接收按键的控件（不可空；面板把焦点**令牌**给它）。
 * @param[in] previousFocus 打开前持有焦点的控件（可空 ⇒ 无归还目标）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 或 inputWidget 为空。
 * @retval XG_BUSY       面板已打开（**焦点令牌不变**）。
 * @note 这是**焦点令牌记账**，不是系统焦点设置：L7 无焦点管理 API，实际按键
 *       路由由宿主按令牌裁决（见文件头说明）。
 * @see XgCommandPalette_Close()
 */
XgStatus XgCommandPalette_Open(XgCommandPalette* palette, XgWidget inputWidget,
                                XgWidget previousFocus);

/**
 * @brief 关闭面板并归还焦点令牌。[STABLE]
 * @param[in] palette 面板实例。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 为空。
 * @note 幂等：未打开时无操作。归还目标 = 打开时记录的 previousFocus。
 * @see XgCommandPalette_Open()
 */
XgStatus XgCommandPalette_Close(XgCommandPalette* palette);

/**
 * @brief 查询焦点令牌状态。[STABLE]
 * @param[in]  palette       面板实例。
 * @param[out] outOwner      当前持有焦点的控件（不可空；无则写 XG_HANDLE_NULL）。
 * @param[out] outRestore    关闭时应归还的控件（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 或 outOwner 为空。
 * @see XgCommandPalette_Open()
 */
XgStatus XgCommandPalette_AskFocus(XgCommandPalette* palette, XgWidget* outOwner,
                                    XgWidget* outRestore);

/**
 * @brief 把命令面板挂到宿主控件上（安装绘制回调）。[STABLE]
 * @param[in] palette 面板实例。
 * @param[in] host    宿主控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 为空。
 * @retval XG_STALE_HANDLE 宿主句柄悬空。
 * @retval XG_WRONG_THREAD 宿主控件不属于当前线程。
 * @retval XG_BUSY       已挂到别的宿主控件（先 Detach）。
 * @note 绘制**只出几何骨架**（结果行色块）；文字由宿主经 L3 文本管线叠加。
 * @see XgCommandPalette_Detach()
 */
XgStatus XgCommandPalette_Attach(XgCommandPalette* palette, XgWidget host);

/**
 * @brief 解除宿主控件挂载（移除绘制回调）。[STABLE]
 * @param[in] palette 面板实例。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM palette 为空。
 * @note 幂等：未挂载时无操作。
 * @see XgCommandPalette_Attach()
 */
XgStatus XgCommandPalette_Detach(XgCommandPalette* palette);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_COMPONENT_COMMANDPALETTE_COMMANDPALETTE_H */
