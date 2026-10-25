/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestCrashHandler.cpp
 *  模块:   tests（单元测试） / app（L9） / crash（崩溃报告）
 *  职责:   崩溃报告机制的判据（装卸还原、快照纯度、吞错隔离、不递归、真崩溃取证）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **不在本进程里真触发 `SIGSEGV`**：那会把整个测试二进制带崩 ⇒ 真红但没有
 *      信息量（且会被判成"测试基础设施缺陷"）⇒ 真崩溃一律 **fork 出子进程**做，
 *      父进程判读子进程的**死亡方式**与**输出内容**。
 *
 *      **"异步信号安全"的可判证据**：子进程在崩溃前把内核的**分配计数**归零，
 *      崩溃回调（**跑在处理器内部**）读回该计数并写进 stderr ⇒ 父进程断言它是
 *      **0** ⇒ 崩溃处理路径**没有发起任何通用堆分配请求**（`XgMem_Alloc` /
 *      `XgMem_Realloc` 计数为 0）。⚠ 口径**只覆盖通用堆**：Arena 走的是另一条
 *      内部路径（`memRawAllocOwned`），其计数不在 `XgMemStats.allocCount` 里 ——
 *      本实现**不碰 Arena**，故该口径对本判据是充分的。
 *
 *      **每例自带前置复位**：崩溃处理器与回调表都是**进程级**全局态 ⇒ 每例开头
 *      显式复位自己需要的前置态、结尾显式清理 ⇒ 本文件与其它文件的**执行顺序
 *      无关**；末例再钉一条"收尾复位"判据（不留跨文件污染）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（内部头 App/CrashHandler.h ＋ App/Internal/Diag/CrashHandler.h；白盒）
 *          ＋公共头 XGUI/Core/Mem.h
 *  导出:   无（测试用例注册）
 *  不变量: 每例结束时崩溃处理器**未安装**、回调表**已清空**
 *  线程:   单线程（fork 用例在子进程里单独跑）
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-SAFETY 崩溃报告判据）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include "App/CrashHandler.h"
#include "App/Internal/Diag/CrashHandler.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"

#if defined(__unix__) || defined(__APPLE__)
#  define XG_CRASH_TEST_HAS_FORK 1
#  include <signal.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

#if defined(XG_CRASH_TEST_HAS_FORK)
/* glibc 的 `SA_RESTORER`（0x04000000）是**内部跳板标记**：只要用 glibc 装过
 * 处理器，它就会带上这个标志 ⇒ 它**不表达"当前是哪个处理器"** ⇒ 比较处置时
 * 必须排除它（否则会把"处理器已还原"误判成"没还原"）。
 * ⚠ glibc 只在 `_GNU_SOURCE` 下导出该宏 ⇒ 这里给字面量兜底并注明来源。 */
#  ifndef SA_RESTORER
#    define SA_RESTORER 0x04000000
#  endif
#endif

namespace {

/// 已注册回调的**本地台账**（用于逐例清理 ⇒ 不留跨用例污染）
struct RegisteredCallback {
    XgCrashCallbackFn fn;
    void*             user;
};
RegisteredCallback g_registered[XG_CRASH_MAX_CALLBACKS];
uint32_t           g_registeredCount = 0;

/// 互不相同的用户上下文（用**取地址**区分 ⇒ 不用 `reinterpret_cast`）
int g_userTokens[XG_CRASH_MAX_CALLBACKS];

/// 记录派发次数的回调（成功）
int g_okCalls = 0;
int g_failCalls = 0;
int g_recursiveCalls = 0;

/// 回调看到的现场（用于断言"冻结的快照"确实交到了回调手里）
int32_t  g_seenSignal = -1;
uint64_t g_seenTimestamp = 0u;
uint64_t g_seenWindowId = 0u;

XgStatus okCallback(const XgCrashSnapshot* snapshot, void* user) {
    (void)user;
    g_okCalls += 1;
    if (snapshot != nullptr) {
        g_seenSignal = snapshot->event.signal;
        g_seenTimestamp = snapshot->event.timestampMs;
        g_seenWindowId = snapshot->context.windowId;
    }
    return XG_OK;
}

XgStatus failingCallback(const XgCrashSnapshot* snapshot, void* user) {
    (void)snapshot;
    (void)user;
    g_failCalls += 1;
    return XG_BAD_PARAM;      /* 用错误码表达失败（本仓禁异常） */
}

/// 回调**自己**再触发一次派发 ⇒ 重入守卫必须挡住（绝不递归）。
///
/// ⚠ 重入**有次数上限**（3 次）：这样"守卫被破坏"时的表现是**可判红的断言失败**
///   （回调被调用 3 次），而不是无限递归把栈打爆（那会让整个测试二进制死掉，
///   真红但没有信息量）。
XgStatus recursiveCallback(const XgCrashSnapshot* snapshot, void* user) {
    (void)user;
    g_recursiveCalls += 1;
    if (g_recursiveCalls < 3) {
        XgI_Crash_DispatchSnapshot(snapshot);
    }
    return XG_OK;
}

/// 注册并记账（便于逐例清理）
XgStatus registerCallback(XgCrashCallbackFn fn, void* user) {
    const XgStatus st = XgCrash_AddCallback(fn, user);
    if (st == XG_OK && g_registeredCount < static_cast<uint32_t>(XG_CRASH_MAX_CALLBACKS)) {
        g_registered[g_registeredCount].fn = fn;
        g_registered[g_registeredCount].user = user;
        g_registeredCount += 1u;
    }
    return st;
}

/// 清空回调表（每例收尾 ⇒ 不留跨用例污染）
void clearCallbacks(void) {
    for (uint32_t i = 0; i < g_registeredCount; ++i) {
        (void)XgCrash_RemoveCallback(g_registered[i].fn, g_registered[i].user);
    }
    g_registeredCount = 0u;
}

/// 复位计数器
void resetCounters(void) {
    g_okCalls = 0;
    g_failCalls = 0;
    g_recursiveCalls = 0;
    g_seenSignal = -1;
    g_seenTimestamp = 0u;
    g_seenWindowId = 0u;
}

/// 数一数子串出现次数
int countOccurrences(const char* haystack, const char* needle) {
    int n = 0;
    const size_t len = strlen(needle);
    const char* p = haystack;
    while ((p = strstr(p, needle)) != nullptr) {
        n += 1;
        p += len;
    }
    return n;
}

/// **安全**的文本比较（两侧任一为空 ⇒ 判不等，**不 deref**）。
///
/// ⚠ 为什么需要它：被比较的文本指针来自**被测实现**（可能是空）⇒ 直接
///   `strcmp(nullptr, ...)` 会把**测试二进制**带崩 ⇒ 那是"真红但没有信息量"
///   （而且违反"断言前先挡哨兵/空指针"的纪律）⇒ 这里**先挡哨兵再比较**。
bool textEquals(const char* actual, const char* expected) {
    if (actual == nullptr || expected == nullptr) {
        return false;
    }
    return strcmp(actual, expected) == 0;
}

#if defined(XG_CRASH_TEST_HAS_FORK)

/// 子进程里写的标记缓冲（**预分配** ⇒ 崩溃现场不分配）
char g_childMarker[64];

/// 崩溃回调（**跑在信号处理器内部**）：把内核的分配计数写进 stderr。
///
/// ⚠ 只用 `write()` ＋ 静态缓冲 ⇒ 自身也满足异步信号安全。
XgStatus childCrashCallback(const XgCrashSnapshot* snapshot, void* user) {
    (void)snapshot;
    (void)user;
    XgMemStats stats;
    memset(&stats, 0, sizeof(stats));
    (void)XgMem_Stats(&stats);

    static const char kPrefix[] = "XGUI-CRASH-ALLOC=";
    size_t n = 0u;
    while (kPrefix[n] != '\0' && n + 1u < sizeof(g_childMarker)) {
        g_childMarker[n] = kPrefix[n];
        n += 1u;
    }
    int64_t v = stats.allocCount;
    char digits[24];
    size_t d = 0u;
    if (v == 0) {
        digits[d] = '0';
        d = 1u;
    } else {
        while (v > 0 && d < sizeof(digits)) {
            digits[d] = static_cast<char>('0' + (v % 10));
            d += 1u;
            v /= 10;
        }
    }
    while (d > 0u && n + 1u < sizeof(g_childMarker)) {
        g_childMarker[n] = digits[d - 1u];
        n += 1u;
        d -= 1u;
    }
    g_childMarker[n] = '\n';
    n += 1u;
    const ssize_t written = write(STDERR_FILENO, g_childMarker, n);
    (void)written;
    return XG_OK;
}

/// 子进程主体：装处理器 → 归零分配计数 → 触发 `SIGSEGV`。
///
/// ★ 不返回：崩溃后进程以**原信号**死亡（处理器交回默认处置）。
void childRunCrash(int pipeWriteFd) {
    if (dup2(pipeWriteFd, STDERR_FILENO) < 0) {
        _exit(71);
    }
    (void)close(pipeWriteFd);

    (void)XgCrash_SetBuildInfo("child-mod", "0.1", "build-child", 42u);
    (void)XgCrash_AddCallback(&childCrashCallback, nullptr);
    if (XgCrash_Install() != XG_OK) {
        _exit(74);
    }
    /* ★ 基线归零放在**安装之后**：安装动作本身不该被算进"崩溃处理期间的分配"。 */
    (void)XgMem_ResetStats();

    (void)raise(SIGSEGV);
    _exit(72);      /* 不应到达：处理器交回默认处置 ⇒ 进程应被信号杀死 */
}

#endif /* XG_CRASH_TEST_HAS_FORK */

}  // namespace

/* ── 装卸：装上后处置改变，卸载后原处理器被还原 ──────────────────────────── */

XG_TEST(CrashHandler, InstallChangesDispositionAndUninstallRestoresIt) {
#if defined(XG_CRASH_TEST_HAS_FORK)
    clearCallbacks();
    resetCounters();

    struct sigaction before = {};
    struct sigaction during = {};
    struct sigaction after = {};

    /* 先取回**原处置**（安装前） */
    CHECK_EQ(sigaction(SIGSEGV, nullptr, &before), 0);
    CHECK(!XgCrash_IsInstalled());

    /* 安装 */
    CHECK_EQ(XgCrash_Install(), XG_OK);
    CHECK(XgCrash_IsInstalled());

    /* 装上后：处置**确实变了**，且带上了 `SA_SIGINFO`（要 `siginfo_t`） */
    CHECK_EQ(sigaction(SIGSEGV, nullptr, &during), 0);
    CHECK(during.sa_handler != before.sa_handler);
    CHECK((during.sa_flags & SA_SIGINFO) != 0);

    /* 重复安装被拒（不覆盖已有安装） */
    CHECK_EQ(XgCrash_Install(), XG_IN_USE);

    /* 卸载 ⇒ 原处置**被还原**（不留"幽灵处理器"）。
     * ⚠ 比较 `sa_flags` 时**排除 `SA_RESTORER`**：它是 glibc 的内部跳板标记
     *   （装过处理器就会带上），**不表达"当前是哪个处理器"** ⇒ 处理器身份由
     *   `sa_handler` 单独断言（那一条**没有**被放宽）。 */
    CHECK_EQ(XgCrash_Uninstall(), XG_OK);
    CHECK(!XgCrash_IsInstalled());
    CHECK_EQ(sigaction(SIGSEGV, nullptr, &after), 0);
    CHECK(after.sa_handler == before.sa_handler);
    CHECK_EQ(after.sa_flags & ~SA_RESTORER, before.sa_flags & ~SA_RESTORER);

    /* 重复卸载被拒（无可还原者） */
    CHECK_EQ(XgCrash_Uninstall(), XG_NOT_FOUND);
#else
    /* 无 POSIX 信号的平台：本判据不适用（如实留空，不假装通过） */
    CHECK(!XgCrash_IsInstalled());
#endif
}

/* ── 快照：纯函数 ＋ 运行期登记的上下文 ＋ 注入的时间戳 ──────────────────── */

XG_TEST(CrashHandler, BuildSnapshotCopiesEventAndRegisteredContext) {
    clearCallbacks();
    resetCounters();

    XgCrashEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.signal = 11;
    ev.faultCode = 1;
    ev.faultAddress = 0x1234u;
    ev.threadId = 4242u;
    ev.timestampMs = 1700000000123ull;

    CHECK_EQ(XgCrash_SetBuildInfo("mod-x", "9.9", "build-abc", 1700000000000ull), XG_OK);

    XgCrashContext ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.windowId = 0x1111u;
    ctx.stateId = 0x2222u;
    ctx.threadHint = 7u;
    CHECK_EQ(XgCrash_SetContext(&ctx), XG_OK);

    /* ★ 登记是**按值拷贝** ⇒ 事后改调用方的结构**不影响**已登记的内容
     *   （否则崩溃现场读到的就是"宿主后来改过的"值，而不是崩溃那一刻的值）。 */
    ctx.windowId = 0x9999u;

    XgCrashSnapshot snap;
    CHECK_EQ(XgCrash_BuildSnapshot(&ev, nullptr, &snap), XG_OK);

    CHECK_EQ(snap.event.signal, 11);
    CHECK_EQ(snap.event.faultCode, 1);
    CHECK_EQ(snap.event.faultAddress, 0x1234);
    CHECK_EQ(snap.event.threadId, 4242);
    CHECK_EQ(snap.event.timestampMs, 1700000000123ull);   /* 注入的时间戳原样出现 */
    CHECK_EQ(snap.context.windowId, 0x1111);              /* 登记时的值，不是改后的 */
    CHECK_EQ(snap.context.stateId, 0x2222);
    CHECK_EQ(snap.context.threadHint, 7);
    CHECK(snap.moduleName != nullptr);
    CHECK(textEquals(snap.moduleName, "mod-x"));
    CHECK(textEquals(snap.version, "9.9"));
    CHECK(textEquals(snap.buildId, "build-abc"));
    CHECK_EQ(snap.buildTimestampMs, 1700000000000ull);

    /* 显式传入的上下文**覆盖**已登记的上下文 */
    XgCrashContext other;
    memset(&other, 0, sizeof(other));
    other.windowId = 0x3333u;
    CHECK_EQ(XgCrash_BuildSnapshot(&ev, &other, &snap), XG_OK);
    CHECK_EQ(snap.context.windowId, 0x3333);

    /* ★ 失败**不写出参** */
    XgCrashSnapshot untouched;
    memset(&untouched, 0, sizeof(untouched));
    untouched.event.signal = -12345;
    CHECK_EQ(XgCrash_BuildSnapshot(nullptr, nullptr, &untouched), XG_BAD_PARAM);
    CHECK_EQ(untouched.event.signal, -12345);
}

/* ── 回调：一个出错不影响其余 ＋ 错误被吞掉并计数 ───────────────────────── */

XG_TEST(CrashHandler, CallbackFailureIsSwallowedAndOtherCallbacksStillRun) {
    clearCallbacks();
    resetCounters();

    const uint32_t errorsBefore = XgCrash_ErrorCount();

    CHECK_EQ(registerCallback(&failingCallback, nullptr), XG_OK);
    CHECK_EQ(registerCallback(&okCallback, nullptr), XG_OK);

    XgCrashEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.signal = 7;
    ev.timestampMs = 555u;

    XgCrashSnapshot snap;
    CHECK_EQ(XgCrash_BuildSnapshot(&ev, nullptr, &snap), XG_OK);

    XgI_Crash_DispatchSnapshot(&snap);

    /* 两个回调**都被调用了** ⇒ 一个失败**不影响**另一个 */
    CHECK_EQ(g_failCalls, 1);
    CHECK_EQ(g_okCalls, 1);

    /* 失败被**吞掉**并**计数**（可见） */
    CHECK_EQ(XgCrash_ErrorCount(), errorsBefore + 1u);

    XgCrashCallbackError err;
    memset(&err, 0, sizeof(err));
    CHECK_EQ(XgCrash_CopyError(0, &err), XG_OK);
    CHECK_EQ(err.callbackIndex, 0);        /* 出错的是第 0 个回调 */
    CHECK_EQ(err.status, XG_BAD_PARAM);

    /* 越界索引 ⇒ 可判定的错误码 ＋ **不写出参** */
    XgCrashCallbackError untouched;
    memset(&untouched, 0, sizeof(untouched));
    untouched.callbackIndex = -999;
    CHECK_EQ(XgCrash_CopyError(1u, &untouched), XG_RANGE);
    CHECK_EQ(untouched.callbackIndex, -999);

    clearCallbacks();
}

/* ── 派发不递归（回调自己再崩 ⇒ 不会递归进回调） ────────────────────────── */

XG_TEST(CrashHandler, DispatchDoesNotRecurseWhenCallbackTriggersDispatch) {
    clearCallbacks();
    resetCounters();

    CHECK_EQ(registerCallback(&recursiveCallback, nullptr), XG_OK);

    XgCrashEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.signal = 4;

    XgCrashSnapshot snap;
    CHECK_EQ(XgCrash_BuildSnapshot(&ev, nullptr, &snap), XG_OK);

    XgI_Crash_DispatchSnapshot(&snap);

    /* ★ 回调里那次嵌套派发被**重入守卫**挡住 ⇒ 回调只被调用了 1 次 */
    CHECK_EQ(g_recursiveCalls, 1);

    clearCallbacks();
}

/* ── 回调表有界 ＋ 注销语义 ──────────────────────────────────────────────── */

XG_TEST(CrashHandler, CallbackTableIsBoundedAndRemovalIsExact) {
    clearCallbacks();
    resetCounters();

    /* 注册到容量上限（每个用**不同的**用户上下文） */
    for (uint32_t i = 0; i < static_cast<uint32_t>(XG_CRASH_MAX_CALLBACKS); ++i) {
        CHECK_EQ(registerCallback(&okCallback, &g_userTokens[i]), XG_OK);
    }
    /* 再加一个 ⇒ 溢出（**未注册**） */
    CHECK_EQ(XgCrash_AddCallback(&okCallback, &g_userTokens[0]), XG_OVERFLOW);

    /* 注销不存在的 ⇒ `XG_NOT_FOUND`（**未改动**回调表） */
    CHECK_EQ(XgCrash_RemoveCallback(&failingCallback, nullptr), XG_NOT_FOUND);
    /* 空指针 ⇒ `XG_BAD_PARAM` */
    CHECK_EQ(XgCrash_AddCallback(nullptr, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgCrash_RemoveCallback(nullptr, nullptr), XG_BAD_PARAM);

    /* 注销一个真实注册 ⇒ 成功 */
    CHECK_EQ(XgCrash_RemoveCallback(&okCallback, &g_userTokens[0]), XG_OK);

    clearCallbacks();
}

/* ── 真崩溃取证：fork 出子进程，父进程判读死亡方式与输出 ─────────────────── */

XG_TEST(CrashHandler, ForkedChildCrashIsCapturedWithoutSecondCrashOrAllocation) {
#if defined(XG_CRASH_TEST_HAS_FORK)
    clearCallbacks();
    resetCounters();

    int fds[2];
    CHECK_EQ(pipe(fds), 0);

    const pid_t pid = fork();
    CHECK(pid > 0);
    if (pid == 0) {
        childRunCrash(fds[1]);
        _exit(73);      /* 不应到达 */
    }
    (void)close(fds[1]);

    char buf[4096];
    size_t total = 0u;
    for (;;) {
        const ssize_t r = read(fds[0], buf + total, sizeof(buf) - total - 1u);
        if (r <= 0) {
            break;
        }
        total += static_cast<size_t>(r);
        if (total + 1u >= sizeof(buf)) {
            break;
        }
    }
    buf[total] = '\0';
    (void)close(fds[0]);

    int status = 0;
    CHECK_EQ(waitpid(pid, &status, 0), pid);

    /* ★ 崩溃**没有被掩盖**：子进程以**原信号**死亡（不是被我们的代码"吃掉"后
     *   正常退出 ⇒ 那会把崩溃变成静默的失败）。 */
    CHECK(WIFSIGNALED(status));
    CHECK_EQ(WTERMSIG(status), SIGSEGV);

    /* ★ 崩溃记录**恰好写了一次** ⇒ 没有二次崩溃（递归派发） */
    CHECK_EQ(countOccurrences(buf, "XGUI-CRASH sig="), 1);
    CHECK_EQ(countOccurrences(buf, "XGUI-CRASH-NESTED"), 0);

    /* 记录里带着**预注册**的构建信息（说明快照确实被冻结构造出来了） */
    CHECK(strstr(buf, "build=build-child") != nullptr);
    CHECK(strstr(buf, "module=child-mod") != nullptr);
    CHECK(strstr(buf, "sig=11") != nullptr);

    /* ★ **异步信号安全的可判证据**：崩溃处理路径**没有发起任何通用堆分配** */
    CHECK(strstr(buf, "XGUI-CRASH-ALLOC=0") != nullptr);
#else
    /* 无 fork 的平台：本判据不适用（如实留空，不假装通过） */
    CHECK(!XgCrash_IsInstalled());
#endif
}

/* ── 收尾复位守卫（跨文件污染） ──────────────────────────────────────────── */

XG_TEST(CrashHandler, HandlerIsUninstalledAndCallbackTableIsEmptyAfterTests) {
    /* ★ 本例**刻意不做前置复位**：它要读的正是前面各例收尾后的残留态。
     *   若某例漏了卸载 ⇒ 处理器仍在 ⇒ 本条报红。 */
    CHECK(!XgCrash_IsInstalled());
    /* 回调表已清空 ⇒ 还能注册（容量有界 ⇒ 满了就会溢出） */
    CHECK_EQ(XgCrash_AddCallback(&okCallback, nullptr), XG_OK);
    CHECK_EQ(XgCrash_RemoveCallback(&okCallback, nullptr), XG_OK);
}
