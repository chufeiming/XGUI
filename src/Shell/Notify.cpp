/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Notify.cpp
 *  模块:   shell（L8 窗口外壳） / notify（系统通知）
 *  职责:   Shell/Notify.h 全部导出：通知能力协商与通知发送
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **通知是"尽力而为"的通道**（Notify.h 文件头）：可能被静音、被专注模式
 *      吞掉、被用户关闭。故返回 XG_OK **只代表已提交给平台**，不代表用户已
 *      看到；关键告警不得只依赖本通道。
 *      **通知内容是不可信输入**：正文可能来自远端数据 ⇒ 受长度限额约束
 *      （XG_NOTIFY_MAX_TEXT），**超限返回 XG_RANGE，不截断**。
 *
 *      **校验顺序：先参数与限额，后能力**：参数非法或超限时先响亮失败
 *      （XG_BAD_PARAM / XG_RANGE），再问"平台有没有通知能力"
 *      （XG_UNSUPPORTED）。理由：能力缺失是 MILD 级（宿主可跳过该路径），
 *      参数错误是调用方的 bug——把后者报成"平台不支持"会掩盖真实缺陷。
 *
 *      **通知是可选服务**：未注册通知后端时 `XgNotify_AskSupported` 返回
 *      false、`XgNotify_Send` 返回 XG_UNSUPPORTED（不假装已送达）。
 *------------------------------------------------------------------------------
 *  依赖:   shell/notify、shell/internal/shellbackend、shell/internal/shellstore、
 *          core/class、core/status
 *  导出:   XgNotify_AskSupported/Send
 *  不变量: 通知正文长度不超过 XG_NOTIFY_MAX_TEXT（超出返回 XG_RANGE，不截断）
 *  线程:   无对象状态（能力查询与发送均为线程安全调用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：系统通知）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include <string.h>

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Class.h"
#include "XGUI/Shell/Notify.h"

namespace {

/// 通知标题长度上限（字节；与菜单标签同量级，超限 ⇒ XG_RANGE）
constexpr uint32_t kMaxNotifyTitleBytes = 1024u;

/// 应用句柄是否可接受：能解析为 L0 对象时必须是"应用实例"类。
XgStatus checkApplicationHandle(XgApplication app) {
    /* L8 自有对象（菜单/菜单项/托盘图标）不是应用实例 */
    XgShellSlot* own = nullptr;
    if (XgI_ShellStore_Resolve(app, XG_SHELL_OBJ_NONE, &own) == XG_OK) {
        return XG_BAD_PARAM;
    }
    XgClass cls = XG_CLASS_INVALID;
    const XgStatus st = XgObject_Class(static_cast<XgObject>(app), &cls);
    if (st == XG_OK) {
        return (cls == XG_CLASS_APPLICATION) ? XG_OK : XG_BAD_PARAM;
    }
    if (st == XG_STALE_HANDLE) {
        return XG_OK;  /* 未登记进 L0 对象表的应用实例：按不透明令牌处理 */
    }
    return XG_BAD_PARAM;
}

} // namespace

XgStatus XgNotify_AskSupported(bool* supported) {
    if (supported == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgShellNotifyBackend* backend = nullptr;
    void* user = nullptr;
    XgI_Shell_AskNotifyBackend(&backend, &user);
    *supported = (backend != nullptr);
    return XG_OK;
}

XgStatus XgNotify_Send(XgApplication app, XgNotifyLevel level,
                       const char* title, const char* body) {
    if (XgHandle_IsNull(app)) {
        return XG_BAD_PARAM;
    }
    if (title == nullptr || title[0] == '\0') {
        return XG_BAD_PARAM;
    }
    if (strlen(title) > static_cast<size_t>(kMaxNotifyTitleBytes)) {
        return XG_RANGE;
    }
    if (body != nullptr && strlen(body) > static_cast<size_t>(XG_NOTIFY_MAX_TEXT)) {
        return XG_RANGE;  /* 不可信输入的长度闸门：超限不截断 */
    }
    const int32_t levelValue = static_cast<int32_t>(level);
    if (levelValue < static_cast<int32_t>(XG_NOTIFY_INFO) ||
        levelValue > static_cast<int32_t>(XG_NOTIFY_CRITICAL)) {
        return XG_RANGE;
    }
    const XgStatus appStatus = checkApplicationHandle(app);
    if (appStatus != XG_OK) {
        return appStatus;
    }

    const XgShellNotifyBackend* backend = nullptr;
    void* user = nullptr;
    XgI_Shell_AskNotifyBackend(&backend, &user);
    if (backend == nullptr || backend->send == nullptr) {
        return XG_UNSUPPORTED;  /* 无通知后端：如实报告"未送达" */
    }
    return backend->send(user, app, level, title, body);
}
