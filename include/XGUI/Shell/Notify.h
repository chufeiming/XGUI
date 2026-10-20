/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Notify.h
 *  模块:   shell（L8 窗口外壳） / notify（系统通知）
 *  职责:   系统通知的发送与能力查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **通知是"尽力而为"的通道**：通知可能被系统静音、被专注模式吞掉、
 *      被用户关闭。故 API 必须**如实报告"是否送达"**（而非"是否已调用"），
 *      且宿主不得把通知当作可靠通道（如关键告警不能只靠通知）。
 *
 *      **通知内容可以是不可信输入**：通知正文可能来自远端数据（如告警
 *      消息），故须受长度限额约束（12 篇 §2），防止用超长文本撑爆通知
 *      系统的缓冲。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread
 *  导出:   XgNotifyLevel、XgNotify_AskSupported/Send
 *  不变量: 通知正文长度不超过限额（超出返回 XG_RANGE，不截断）
 *  线程:   thread-affine（对象绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L8 窗口外壳）
 *============================================================================*/
#ifndef XGUI_SHELL_NOTIFY_H
#define XGUI_SHELL_NOTIFY_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 通知级别 [STABLE]
typedef enum XgNotifyLevel {
    XG_NOTIFY_INFO     = 0,  ///< 信息
    XG_NOTIFY_WARNING  = 1,  ///< 警告
    XG_NOTIFY_ERROR    = 2,  ///< 错误
    XG_NOTIFY_CRITICAL = 3   ///< 严重（可能打断用户）
} XgNotifyLevel;

/// 通知正文长度上限（字节，超出即拒绝）
#define XG_NOTIFY_MAX_TEXT 1024

/**
 * @brief 查询当前平台是否支持系统通知。[STABLE]
 * @param[out] supported 是否支持（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM supported 为空。
 * @note Linux 依赖通知守护进程（可能未运行）；macOS 需用户授权。
 */
XgStatus XgNotify_AskSupported(bool* supported);

/**
 * @brief 发送系统通知。[STABLE]
 * @param[in] app   应用实例句柄（用于关联通知与应用）。
 * @param[in] level 通知级别。
 * @param[in] title 标题（UTF-8）。
 * @param[in] body  正文（UTF-8，可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM app 无效或 title 为空。
 * @retval XG_UNSUPPORTED 当前平台无通知能力。
 * @retval XG_RANGE       正文超过 XG_NOTIFY_MAX_TEXT（**不截断**）。
 * @note 返回 OK **只代表已提交给平台**，不代表用户已看到（可能被静音/专注
 *       模式吞掉）。关键告警不得只依赖本通道。
 */
XgStatus XgNotify_Send(XgApplication app, XgNotifyLevel level,
                       const char* title, const char* body);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_SHELL_NOTIFY_H */
