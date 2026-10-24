/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Clipboard.h
 *  模块:   platform（L1 平台抽象） / clipboard（剪贴板与数据格式协商）
 *  职责:   剪贴板数据的写入、读取、格式协商与变更通知
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **内核持副本，调用方不留引用**：Qt 的 `QClipboard::mimeData()` 返回
 *      `borrowed` 指针，宿主一释放就悬垂（研究篇 §12）。XGUI 在 `SetData` 时
 *      **拷贝**数据（owned），调用方可立即释放自己的缓冲；`GetData` 走
 *      **两段式**（先问长度再取），出参是调用方缓冲。
 *
 *      **剪贴板是跨进程数据面，必须限额**：不设限时一个恶意应用就能让宿主
 *      分配 GB 级内存（12 篇 §3 的四类限额之一）。故单次数据上限 16 MiB，
 *      超限返回 XG_RANGE。
 *
 *      **每次读取都要重新取**：Win32 的剪贴板是全局的、其它应用随时可能改
 *      它（20 篇坑位 11）；X11 的 CLIPBOARD 选择器是发起进程私有的，语义
 *      与其它平台不同（20 篇坑位 18）。内核在 SetData 时即成为 owner，
 *      使三平台语义一致。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XG_CLIPBOARD_*、XgClipboardOwnerFn、XgClipboard、
 *          XgClipboard_SetData/GetData/AskFormats/Clear/RegisterOwner
 *  不变量: SetData 的数据在返回后即可被内核独立持有；单次数据量 <= 限额
 *  线程:   ctx-confined（剪贴板是进程级全局资源；访问须串行）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L1 平台抽象）
 *      2026-10-24  rev2  「导出」字段订正：删除不存在的 `XgClipboardFormat`
 *                      （公共面无该类型：格式位以 `uint32_t` 掩码表达，宏族
 *                      `XG_CLIPBOARD_*` 已在列）
 *============================================================================*/
#ifndef XGUI_PLATFORM_CLIPBOARD_H
#define XGUI_PLATFORM_CLIPBOARD_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 剪贴板格式位（值即 ABI，只追加不复用） ──────────────────────────────
 * ⚠ **公共面没有 `XgClipboardFormat` 类型**：格式位以 `uint32_t` 掩码表达
 *   （常量 `XG_CLIPBOARD_*` ＋ 参数 `fmt`）⇒ 盒式头「导出」字段据实只列宏族。
 * ─────────────────────────────────────────────────────────────────────── */
#define XG_CLIPBOARD_TEXT        0x0001u  ///< UTF-8 文本
#define XG_CLIPBOARD_TEXT_LIST   0x0002u  ///< 换行分隔的文本列表
#define XG_CLIPBOARD_IMAGE       0x0004u  ///< 平台原生图像
#define XG_CLIPBOARD_HTML        0x0008u  ///< HTML 片段
#define XG_CLIPBOARD_RTF         0x0010u  ///< RTF
#define XG_CLIPBOARD_CUSTOM_BASE 0x0100u  ///< 自定义格式起点（+ 序号，最多 0x0FFF）

/// 剪贴板单项字节上限（16 MiB）：跨进程数据面的防炸弹闸门；超限返回 XG_RANGE
#define XG_CLIPBOARD_MAX_BYTES 16777216

/// 剪贴板变更回调（所有者注册）
/// 语义：formats 为变更后**可用**的格式位掩码；user 为注册时透传的上下文
typedef void (*XgClipboardOwnerFn)(uint32_t formats, void* user);

/// 剪贴板句柄（类型化别名；底层为 XgHandle，误传由运行期类校验拦截）
typedef XgHandle XgClipboard;

/**
 * @brief 写入剪贴板数据。[STABLE]
 * @param[in] fmt  格式位（XG_CLIPBOARD_* 之一）。
 * @param[in] data 数据字节（可空表示清空该格式）。
 * @param[in] bytes 数据字节数。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM              fmt 不是已登记的格式位。
 * @retval XG_RANGE                  bytes 超过 XG_CLIPBOARD_MAX_BYTES。
 * @retval XG_INPUT_CLIPBOARD_BUSY   剪贴板被其它应用占用（可重试）。
 * @retval XG_PLATFORM_CLIPBOARD_UNAVAILABLE 当前平台无系统剪贴板（MILD 级）。
 * @note 内核**拷贝**数据：调用方在返回后即可释放自己的缓冲（所有权归内核）。
 * @warning 剪贴板是进程级全局资源；并发写入须由调用方串行化。
 * @see XgClipboard_GetData()
 */
XgStatus XgClipboard_SetData(uint32_t fmt, const void* data, int32_t bytes);

/**
 * @brief 读取剪贴板数据（两段式）。[STABLE]
 * @param[in]  fmt  格式位（XG_CLIPBOARD_* 之一）。
 * @param[out] buf  接收缓冲（**调用方拥有**；可空，仅用于两段式查询）。
 * @param[in]  cap  缓冲字节数。
 * @param[out] len  实际写入字节数（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    fmt 不是已登记的格式位。
 * @retval XG_NOT_FOUND    当前剪贴板不含该格式。
 * @retval XG_OVERFLOW     缓冲不足；*len 已写入**需求字节数**。
 * @retval XG_INPUT_CLIPBOARD_BUSY 剪贴板被其它应用占用（可重试）。
 * @note 两段式：先传 buf=NULL/cap=0 取需求长度，再传足量缓冲取值。
 * @warning 每次读取都重新向系统取值；不要缓存内容（20 篇坑位 11）。
 */
XgStatus XgClipboard_GetData(uint32_t fmt, void* buf, int32_t cap, int32_t* len);

/**
 * @brief 查询当前剪贴板可用的格式位。[STABLE]
 * @param[out] mask 可用格式位掩码（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM mask 为空。
 * @retval XG_PLATFORM_CLIPBOARD_UNAVAILABLE 当前平台无系统剪贴板（MILD 级）。
 * @note 上层据此决定"能否提供富文本粘贴"，避免运行期才发现。
 */
XgStatus XgClipboard_AskFormats(uint32_t* mask);

/**
 * @brief 清空剪贴板。[STABLE]
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_INPUT_CLIPBOARD_BUSY 剪贴板被其它应用占用（可重试）。
 * @retval XG_PLATFORM_CLIPBOARD_UNAVAILABLE 当前平台无系统剪贴板（MILD 级）。
 * @note 清空后所有已注册所有者会收到变更通知（格式掩码为 0）。
 */
XgStatus XgClipboard_Clear(void);

/**
 * @brief 注册剪贴板变更所有者。[STABLE]
 * @param[in] owner 所有者句柄（用于自动注销；须为有效对象句柄）。
 * @param[in] fn    变更回调（传 NULL 表示注销）。
 * @param[in] user  透传给 fn 的用户上下文。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM     owner 为空句柄。
 * @retval XG_STALE_HANDLE  句柄悬空（世代号不匹配）。
 * @retval XG_ALREADY_EXISTS 同一 owner 已注册（须先传 NULL 注销）。
 * @note 所有者对象销毁时自动注销，无需显式调用。
 * @warning 回调在剪贴板变更的线程上执行；回调体内不得再调用会触发变更的接口。
 */
XgStatus XgClipboard_RegisterOwner(XgHandle owner, XgClipboardOwnerFn fn, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_CLIPBOARD_H */
