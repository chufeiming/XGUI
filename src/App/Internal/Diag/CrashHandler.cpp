/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   CrashHandler.cpp
 *  模块:   app（L9 应用与扩展） / internal（崩溃报告的平台胶水）
 *  职责:   崩溃处理器的装卸（POSIX 信号 / Windows 异常）与异步信号安全的落地写
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **崩溃现场的唯一允许动作**：拼一段**定长**文本 ＋ `write()` 出去 ＋ 把
 *      **已冻结**的快照交给回调。全程**无分配、无锁、无格式化**（`printf` 与
 *      `std::string` 一律不碰）⇒ 内存已被破坏时也不会二次崩溃在分配器的锁上。
 *
 *      **原处理器必须被还原**：安装时用 `sigaction` 取回旧处置并存下，卸载时逐字
 *      还原 ⇒ 正常退出路径上不留"幽灵处理器"，也不吞掉宿主的既有处置。
 *
 *      **二次崩溃的处置**：信号处理器有**重入守卫**；已在处理中 ⇒ 只写一条极简
 *      记录、**不再派发回调**（绝不递归），随后把进程交回默认处置（原信号死亡）。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/Diag/CrashHandler.h（私有面）、app/CrashHandler.h（接缝面）
 *  导出:   XgI_Crash_InstallPlatform、XgI_Crash_UninstallPlatform、
 *          XgI_Crash_IsPlatformInstalled、XgI_Crash_WriteRecord
 *  不变量: 安装/还原**成对**；原处置被逐字还原；崩溃写路径只用预分配缓冲
 *  线程:   安装/还原由宿主在单一控制线程上调用；崩溃写路径可能发生在任意线程
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-SAFETY 崩溃报告平台胶水）
 *============================================================================*/
#include "App/Internal/Diag/CrashHandler.h"

#include <string.h>

#if defined(_WIN32)
#  define XG_CRASH_PLATFORM_WINDOWS 1
#  include <windows.h>
#else
#  define XG_CRASH_PLATFORM_POSIX 1
#  include <errno.h>
#  include <pthread.h>
#  include <signal.h>
#  include <time.h>
#  include <unistd.h>
#endif

namespace {

/* ── 落地写的预分配缓冲（**崩溃现场唯一的写目标**） ───────────────────────── */
const size_t kRecordCapacity = 512;
char        g_recordBuffer[kRecordCapacity];

/// 追加一段文本（**不分配、不格式化**）；`s` 为空时写 `-`。
size_t appendText(char* buf, size_t cap, size_t pos, const char* s) {
    if (s == nullptr) {
        s = "-";
    }
    while (*s != '\0' && pos + 1u < cap) {
        buf[pos] = *s;
        ++pos;
        ++s;
    }
    return pos;
}

/// 追加一个十进制无符号数（手写进制转换 ⇒ 不碰 `printf`）。
size_t appendDecimal(char* buf, size_t cap, size_t pos, uint64_t value) {
    char tmp[24];
    size_t n = 0u;
    if (value == 0u) {
        tmp[0] = '0';
        n = 1u;
    } else {
        while (value > 0u && n < sizeof(tmp)) {
            tmp[n] = static_cast<char>('0' + (value % 10u));
            ++n;
            value /= 10u;
        }
    }
    while (n > 0u && pos + 1u < cap) {
        buf[pos] = tmp[n - 1u];
        ++pos;
        --n;
    }
    return pos;
}

/// 追加一个十六进制数（带 `0x` 前缀）。
size_t appendHex(char* buf, size_t cap, size_t pos, uint64_t value) {
    static const char kDigits[] = "0123456789abcdef";
    char tmp[24];
    size_t n = 0u;
    if (value == 0u) {
        tmp[0] = '0';
        n = 1u;
    } else {
        while (value > 0u && n < sizeof(tmp)) {
            tmp[n] = kDigits[value & 0xFu];
            ++n;
            value >>= 4;
        }
    }
    pos = appendText(buf, cap, pos, "0x");
    while (n > 0u && pos + 1u < cap) {
        buf[pos] = tmp[n - 1u];
        ++pos;
        --n;
    }
    return pos;
}

/// 指针 → 整数值。
///
/// ⚠ **不用 `reinterpret_cast`**：12 篇 §5.1 禁内核使用它（序列化层是唯一豁免），
///   而崩溃现场的故障地址必须以数值形态上报 ⇒ 此处用 `memcpy` 做**字节搬运**
///   （定义良好 ＋ `memcpy` 是异步信号安全函数）。
uint64_t pointerToBits(const void* p) {
    uint64_t bits = 0u;
    const void* src = p;
    size_t n = (sizeof(bits) < sizeof(src)) ? sizeof(bits) : sizeof(src);
    memcpy(&bits, &src, n);
    return bits;
}

/// 把缓冲写到标准错误（`write` 是 POSIX 明列的**异步信号安全**函数）。
void writeRecordToStderr(const char* buf, size_t len) {
#if defined(XG_CRASH_PLATFORM_WINDOWS)
    /* Windows 没有 `write(2)` 语义 ⇒ 用无分配的 `WriteFile` 到标准错误句柄。 */
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD written = 0;
    if (h == INVALID_HANDLE_VALUE || h == nullptr) {
        return;
    }
    WriteFile(h, buf, static_cast<DWORD>(len), &written, nullptr);
#else
    ssize_t written = write(STDERR_FILENO, buf, len);
    (void)written;   /* 崩溃现场不关心写失败 */
#endif
}

#if defined(XG_CRASH_PLATFORM_POSIX)

/// 崩溃处理器覆盖的信号（**固定集合** ⇒ 装卸成对、范围有界）
const int kCrashSignals[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT };
const int kCrashSignalCount = 5;

/// 原处置（安装时取回、卸载时逐字还原）
struct sigaction g_oldActions[kCrashSignalCount];
bool            g_platformInstalled = false;

/// 信号处理器**重入守卫**（非 0 ＝ 正在处理中 ⇒ 嵌套崩溃不再派发回调）
volatile sig_atomic_t g_handlerActive = 0;

/// 取当前线程的原始标识（`pthread_self` 是异步信号安全函数）。
uint64_t currentThreadRawId(void) {
    pthread_t self = pthread_self();
    return static_cast<uint64_t>(static_cast<unsigned long>(self));
}

/// 取当前时刻（毫秒）；`clock_gettime` 是异步信号安全函数。
uint64_t nowMillis(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return 0u;
    }
    return static_cast<uint64_t>(ts.tv_sec) * 1000u
           + static_cast<uint64_t>(ts.tv_nsec / 1000000L);
}

/// 交回默认处置并原样重发信号 ⇒ 进程以**原信号**死亡（不掩盖崩溃）。
void handBackToDefault(int sig) {
    struct sigaction dfl = {};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    (void)sigaction(sig, &dfl, nullptr);
    (void)raise(sig);
}

/// 崩溃信号处理器（**异步信号安全**：只拼文本 ＋ `write()` ＋ 派发回调）。
void crashSignalHandler(int sig, siginfo_t* info, void* ucontext) {
    (void)ucontext;

    if (g_handlerActive != 0) {
        /* 二次崩溃 ⇒ **不再派发回调**（绝不递归）⇒ 只留一条极简记录。 */
        size_t pos = 0u;
        pos = appendText(g_recordBuffer, kRecordCapacity, pos, "XGUI-CRASH-NESTED sig=");
        pos = appendDecimal(g_recordBuffer, kRecordCapacity, pos,
                            static_cast<uint64_t>(sig));
        pos = appendText(g_recordBuffer, kRecordCapacity, pos, "\n");
        writeRecordToStderr(g_recordBuffer, pos);
        handBackToDefault(sig);
        return;
    }
    g_handlerActive = 1;

    XgCrashEvent ev;
    ev.signal = static_cast<int32_t>(sig);
    ev.faultCode = (info != nullptr) ? info->si_code : 0;
    ev.faultAddress = (info != nullptr) ? pointerToBits(info->si_addr) : 0u;
    ev.threadId = currentThreadRawId();
    ev.timestampMs = nowMillis();

    XgCrashSnapshot snapshot;
    if (XgCrash_BuildSnapshot(&ev, nullptr, &snapshot) == XG_OK) {
        XgI_Crash_WriteRecord(&snapshot);
        XgI_Crash_DispatchSnapshot(&snapshot);
    }

    g_handlerActive = 0;
    handBackToDefault(sig);
}

#elif defined(XG_CRASH_PLATFORM_WINDOWS)

LPTOP_LEVEL_EXCEPTION_FILTER g_oldFilter = nullptr;
PVOID                       g_oldVectored = nullptr;
bool                        g_platformInstalled = false;

/// 线程内的"已采集"标记（VEH 与未处理过滤器**不会重复采集**同一异常）。
__declspec(thread) LONG g_threadCaptured = 0;

/// 取当前时刻（毫秒）。
uint64_t nowMillis(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t ticks = (static_cast<uint64_t>(ft.dwHighDateTime) << 32)
                     | static_cast<uint64_t>(ft.dwLowDateTime);
    /* FILETIME 是 100 ns 计数 ⇒ 毫秒 = ticks / 10000 */
    return ticks / 10000u;
}

/// 采集一次崩溃（写记录 ＋ 派发回调）。返回 true ＝ 本次已采集。
bool captureWindowsCrash(EXCEPTION_POINTERS* info) {
    if (g_threadCaptured != 0) {
        return false;   /* 同一异常已采集过（不重复） */
    }
    g_threadCaptured = 1;

    XgCrashEvent ev;
    ev.signal = 0;
    ev.faultCode = 0;
    ev.faultAddress = 0u;
    ev.threadId = static_cast<uint64_t>(GetCurrentThreadId());
    ev.timestampMs = nowMillis();
    if (info != nullptr && info->ExceptionRecord != nullptr) {
        ev.signal = static_cast<int32_t>(info->ExceptionRecord->ExceptionCode);
        ev.faultAddress = pointerToBits(info->ExceptionRecord->ExceptionAddress);
    }

    XgCrashSnapshot snapshot;
    if (XgCrash_BuildSnapshot(&ev, nullptr, &snapshot) == XG_OK) {
        XgI_Crash_WriteRecord(&snapshot);
        XgI_Crash_DispatchSnapshot(&snapshot);
    }
    return true;
}

/// 向量异常处理器（**先于**未处理过滤器运行；交回搜索 ⇒ 崩溃不被掩盖）。
LONG WINAPI crashVectoredHandler(EXCEPTION_POINTERS* info) {
    (void)captureWindowsCrash(info);
    return EXCEPTION_CONTINUE_SEARCH;
}

/// 未处理异常过滤器（最后一道；VEH 未采集时才采集）。
LONG WINAPI crashUnhandledFilter(EXCEPTION_POINTERS* info) {
    (void)captureWindowsCrash(info);
    if (g_oldFilter != nullptr) {
        return g_oldFilter(info);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

#endif /* 平台分支 */

}  // namespace

/* ── 落地写（崩溃现场唯一的输出动作） ────────────────────────────────────── */

void XgI_Crash_WriteRecord(const XgCrashSnapshot* snapshot) {
    if (snapshot == nullptr) {
        return;
    }
    size_t pos = 0u;
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, "XGUI-CRASH sig=");
    pos = appendDecimal(g_recordBuffer, kRecordCapacity, pos,
                        static_cast<uint64_t>(snapshot->event.signal));
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, " code=");
    pos = appendDecimal(g_recordBuffer, kRecordCapacity, pos,
                        static_cast<uint64_t>(snapshot->event.faultCode));
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, " addr=");
    pos = appendHex(g_recordBuffer, kRecordCapacity, pos, snapshot->event.faultAddress);
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, " tid=");
    pos = appendDecimal(g_recordBuffer, kRecordCapacity, pos, snapshot->event.threadId);
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, " ts=");
    pos = appendDecimal(g_recordBuffer, kRecordCapacity, pos, snapshot->event.timestampMs);
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, " build=");
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, snapshot->buildId);
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, " module=");
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, snapshot->moduleName);
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, " version=");
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, snapshot->version);
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, " buildTs=");
    pos = appendDecimal(g_recordBuffer, kRecordCapacity, pos, snapshot->buildTimestampMs);
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, " ctx.win=");
    pos = appendHex(g_recordBuffer, kRecordCapacity, pos, snapshot->context.windowId);
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, " ctx.state=");
    pos = appendHex(g_recordBuffer, kRecordCapacity, pos, snapshot->context.stateId);
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, " ctx.th=");
    pos = appendDecimal(g_recordBuffer, kRecordCapacity, pos,
                        static_cast<uint64_t>(snapshot->context.threadHint));
    pos = appendText(g_recordBuffer, kRecordCapacity, pos, "\n");
    writeRecordToStderr(g_recordBuffer, pos);
}

/* ── 安装 / 卸载 ─────────────────────────────────────────────────────────── */

XgStatus XgI_Crash_InstallPlatform(void) {
#if defined(XG_CRASH_PLATFORM_POSIX)
    if (g_platformInstalled) {
        return XG_IN_USE;
    }
    struct sigaction action = {};
    action.sa_sigaction = &crashSignalHandler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_SIGINFO;
    for (int i = 0; i < kCrashSignalCount; ++i) {
        if (sigaction(kCrashSignals[i], &action, &g_oldActions[i]) != 0) {
            /* 回滚：已装上的逐个还原 ⇒ 不留半装状态 */
            for (int j = 0; j < i; ++j) {
                (void)sigaction(kCrashSignals[j], &g_oldActions[j], nullptr);
            }
            return XG_UNSUPPORTED;   /* 平台拒绝 ⇒ MILD 级"能力缺失" */
        }
    }
    g_platformInstalled = true;
    return XG_OK;
#elif defined(XG_CRASH_PLATFORM_WINDOWS)
    if (g_platformInstalled) {
        return XG_IN_USE;
    }
    g_oldFilter = SetUnhandledExceptionFilter(&crashUnhandledFilter);
    g_oldVectored = AddVectoredExceptionHandler(1, &crashVectoredHandler);
    if (g_oldVectored == nullptr) {
        (void)SetUnhandledExceptionFilter(g_oldFilter);
        g_oldFilter = nullptr;
        return XG_UNSUPPORTED;
    }
    g_platformInstalled = true;
    return XG_OK;
#else
    return XG_UNSUPPORTED;
#endif
}

XgStatus XgI_Crash_UninstallPlatform(void) {
#if defined(XG_CRASH_PLATFORM_POSIX)
    if (!g_platformInstalled) {
        return XG_NOT_FOUND;
    }
    for (int i = 0; i < kCrashSignalCount; ++i) {
        (void)sigaction(kCrashSignals[i], &g_oldActions[i], nullptr);
    }
    g_platformInstalled = false;
    return XG_OK;
#elif defined(XG_CRASH_PLATFORM_WINDOWS)
    if (!g_platformInstalled) {
        return XG_NOT_FOUND;
    }
    if (g_oldVectored != nullptr) {
        RemoveVectoredExceptionHandler(g_oldVectored);
        g_oldVectored = nullptr;
    }
    (void)SetUnhandledExceptionFilter(g_oldFilter);
    g_oldFilter = nullptr;
    g_platformInstalled = false;
    return XG_OK;
#else
    return XG_UNSUPPORTED;
#endif
}

bool XgI_Crash_IsPlatformInstalled(void) {
    return g_platformInstalled;
}
