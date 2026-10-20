/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Diag.cpp
 *  模块:   core（L0 底座） / diag（诊断与断言）
 *  职责:   诊断记录发射、处理器注册与断言失败处理
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **默认输出走 stderr，且带等级前缀与位置**：诊断的第一读者往往不是人，
 *      而是崩溃日志里的几行文本——没有位置信息就没法定位。
 *
 *      **断言失败不 abort**：内核不崩溃（见 Diag.h 文件头）。宿主收到
 *      XG_DIAG_FATAL 级记录后自行决定终止或恢复；内核只负责**如实上报**。
 *      这与"内核禁异常"是同一条纪律：跨边界的失败必须是**可判定的数据**，
 *      不是不可捕获的控制流。
 *
 *      **重入保护**：宿主回调里若再触发诊断，会无限递归。故用一个
 *      线程局部标志做深度限流（超过 8 层直接丢弃），保证内核不会因
 *      日志系统的问题而崩溃——诊断系统自身的失效必须静默降级，不能成为故障源。
 *------------------------------------------------------------------------------
 *  依赖:   core/diag、core/thread
 *  导出:   XgDiag_SetHandler/SetLevel/Emit/Fail
 *  不变量: 诊断回调不被重入超过 8 层
 *  线程:   thread-safe
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#include "XGUI/Core/Diag.h"

#include <stdio.h>

#include <atomic>

#include "XGUI/Core/Thread.h"

namespace {

std::atomic<XgDiagFn>   gHandler{nullptr};
std::atomic<void*>      gHandlerUser{nullptr};
std::atomic<int>        gLevel{XG_DIAG_WARN};

thread_local int tDiagDepth = 0;
constexpr int kMaxDiagDepth = 8;

const char* levelText(XgDiagLevel level) {
    switch (level) {
        case XG_DIAG_TRACE: return "TRACE";
        case XG_DIAG_DEBUG: return "DEBUG";
        case XG_DIAG_INFO:  return "INFO";
        case XG_DIAG_WARN:  return "WARN";
        case XG_DIAG_ERROR: return "ERROR";
        case XG_DIAG_FATAL: return "FATAL";
        default:            return "???";
    }
}

} // namespace

XgStatus XgDiag_SetHandler(XgDiagFn fn, void* user) {
    gHandlerUser.store(user, std::memory_order_relaxed);
    gHandler.store(fn, std::memory_order_release);
    return XG_OK;
}

XgStatus XgDiag_SetLevel(XgDiagLevel level) {
    gLevel.store(static_cast<int>(level), std::memory_order_relaxed);
    return XG_OK;
}

void XgDiag_Emit(XgDiagLevel level, XgStatus status, const char* message,
                 const char* file, int32_t line) {
    if (tDiagDepth >= kMaxDiagDepth) {
        /* 深度限流：诊断系统自身的失效必须静默降级，不能成为故障源 */
        return;
    }
    ++tDiagDepth;

    XgDiagRecord record;
    record.level = level;
    record.segment = XgStatus_Segment(status);
    record.status = status;
    record.message = message;
    record.file = file;
    record.line = line;
    record.threadId = static_cast<uint32_t>(XgThread_Current() & 0xFFFFFFFFull);

    XgDiagFn fn = gHandler.load(std::memory_order_acquire);
    if (fn != nullptr) {
        fn(&record, gHandlerUser.load(std::memory_order_relaxed));
    } else if (level >= static_cast<XgDiagLevel>(gLevel.load(std::memory_order_relaxed))) {
        fprintf(stderr, "[XGUI][%s][%s:%d][tid=%u] %s (status=0x%08X)\n",
                levelText(level),
                file != nullptr ? file : "?", static_cast<int>(line),
                static_cast<unsigned>(record.threadId),
                message != nullptr ? message : "",
                static_cast<unsigned>(static_cast<uint32_t>(status)));
    }

    --tDiagDepth;
}

XgStatus XgDiag_Fail(const char* cond, XgStatus status, const char* file, int32_t line) {
    XgDiag_Emit(status == XG_OOM ? XG_DIAG_FATAL : XG_DIAG_ERROR,
                status, cond, file, line);
    return status;
}
