/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   CrashHandler.cpp
 *  模块:   app（L9 应用与扩展） / crash（崩溃报告可移植核心）
 *  职责:   快照构造、回调表、派发（吞错 ＋ 重入守卫）、吞错环形缓冲
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是"可移植核心"**：不含任何平台信号 API ⇒ 快照构造、回调注册、
 *      派发与吞错全部**可单测**（不必真触发崩溃）。平台胶水（装卸处理器、
 *      异步信号安全的落地写）在 `App/Internal/Diag/CrashHandler.cpp`。
 *
 *      **本文件不做任何分配**：回调表、上下文、构建信息指针、吞错环形缓冲**全是
 *      静态存储** ⇒ 崩溃现场调用这里的任何函数都不会碰分配器（分配器要拿锁，
 *      而崩溃时那把锁可能正被别人持着 ⇒ 崩在分配器里就是二次崩溃）。
 *
 *      **派发的不变量**：① 不递归（重入守卫）② 一个回调出错不影响其余回调
 *      ③ 错误只进**预分配**环形缓冲、不外抛（本仓禁异常 ⇒ 用错误码表达失败）。
 *------------------------------------------------------------------------------
 *  依赖:   app/CrashHandler.h（层内接缝面）、app/internal/CrashHandler.h（私有面）
 *  导出:   XgCrash_Install、XgCrash_Uninstall、XgCrash_IsInstalled、
 *          XgCrash_AddCallback、XgCrash_RemoveCallback、XgCrash_SetBuildInfo、
 *          XgCrash_SetContext、XgCrash_BuildSnapshot、XgCrash_ErrorCount、
 *          XgCrash_CopyError
 *  不变量: 回调表长度 ≤ `XG_CRASH_MAX_CALLBACKS`；吞错环形缓冲长度 ≤
 *          `XG_CRASH_ERROR_RING_CAPACITY`；构建信息指针来自宿主预注册的静态文本
 *  线程:   进程级全局态；写入口由宿主在单一控制线程上串行调用
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-SAFETY 崩溃报告可移植核心）
 *============================================================================*/
#include "App/CrashHandler.h"

#include "App/Internal/Diag/CrashHandler.h"

#include <string.h>

namespace {

/// 一个已注册的崩溃回调
struct CrashCallbackSlot {
    XgCrashCallbackFn fn;   ///< 回调函数（不可空）
    void*             user; ///< 透传上下文
};

/// 预注册的构建信息（**只存指针**：崩溃现场不拷贝、不分配）
struct CrashBuildInfo {
    const char* moduleName;       ///< 模块名（静态文本）
    const char* version;          ///< 版本（静态文本）
    const char* buildId;          ///< 构建 id（静态文本）
    uint64_t    buildTimestampMs; ///< 构建时刻（毫秒）
};

/// 回调表（**固定容量** ⇒ 注册数有界）
CrashCallbackSlot g_callbacks[XG_CRASH_MAX_CALLBACKS];
uint32_t          g_callbackCount = 0;

/// 已登记的崩溃上下文（**按值**存放 ⇒ 崩溃现场只读副本）
XgCrashContext g_context;
bool           g_contextSet = false;

/// 预注册的构建信息
CrashBuildInfo g_buildInfo = { nullptr, nullptr, nullptr, 0 };

/// 被吞掉的回调错误（**预分配**环形缓冲：崩溃现场不再分配）
XgCrashCallbackError g_errorRing[XG_CRASH_ERROR_RING_CAPACITY];
uint32_t             g_errorRingHead = 0;   ///< 下一个写入位
uint32_t             g_errorRingCount = 0;  ///< 已记录条数（≤ 容量）
uint64_t             g_errorTotal = 0;      ///< 累计吞错次数（**只增不减**）

/// 派发重入守卫（**非 0 表示"正在派发"** ⇒ 嵌套派发直接返回 ⇒ 绝不递归）
uint32_t g_dispatchDepth = 0;

}  // namespace

/* ── 安装 / 卸载 ─────────────────────────────────────────────────────────── */

XgStatus XgCrash_Install(void) {
    return XgI_Crash_InstallPlatform();
}

XgStatus XgCrash_Uninstall(void) {
    return XgI_Crash_UninstallPlatform();
}

bool XgCrash_IsInstalled(void) {
    return XgI_Crash_IsPlatformInstalled();
}

/* ── 回调注册 ────────────────────────────────────────────────────────────── */

XgStatus XgCrash_AddCallback(XgCrashCallbackFn fn, void* user) {
    if (fn == nullptr) {
        return XG_BAD_PARAM;
    }
    if (g_callbackCount >= static_cast<uint32_t>(XG_CRASH_MAX_CALLBACKS)) {
        return XG_OVERFLOW;   /* 未注册 ⇒ 调用方须自行降级 */
    }
    g_callbacks[g_callbackCount].fn = fn;
    g_callbacks[g_callbackCount].user = user;
    g_callbackCount += 1u;
    return XG_OK;
}

XgStatus XgCrash_RemoveCallback(XgCrashCallbackFn fn, void* user) {
    if (fn == nullptr) {
        return XG_BAD_PARAM;
    }
    for (uint32_t i = 0; i < g_callbackCount; ++i) {
        if (g_callbacks[i].fn == fn && g_callbacks[i].user == user) {
            /* 末位搬过来 ⇒ 保持紧凑（不留空洞） */
            for (uint32_t j = i; j + 1u < g_callbackCount; ++j) {
                g_callbacks[j] = g_callbacks[j + 1u];
            }
            g_callbackCount -= 1u;
            g_callbacks[g_callbackCount].fn = nullptr;
            g_callbacks[g_callbackCount].user = nullptr;
            return XG_OK;
        }
    }
    return XG_NOT_FOUND;      /* 未改动回调表 */
}

/* ── 构建信息与上下文登记 ────────────────────────────────────────────────── */

XgStatus XgCrash_SetBuildInfo(const char* moduleName, const char* version,
                               const char* buildId, uint64_t buildTimestampMs) {
    if (moduleName == nullptr || version == nullptr || buildId == nullptr) {
        return XG_BAD_PARAM;
    }
    g_buildInfo.moduleName = moduleName;
    g_buildInfo.version = version;
    g_buildInfo.buildId = buildId;
    g_buildInfo.buildTimestampMs = buildTimestampMs;
    return XG_OK;
}

XgStatus XgCrash_SetContext(const XgCrashContext* context) {
    if (context == nullptr) {
        return XG_BAD_PARAM;
    }
    g_context = *context;     /* 按值拷贝 ⇒ 调用方可立即释放 */
    g_contextSet = true;
    return XG_OK;
}

/* ── 快照构造（纯函数） ──────────────────────────────────────────────────── */

XgStatus XgCrash_BuildSnapshot(const XgCrashEvent* event, const XgCrashContext* context,
                               XgCrashSnapshot* out) {
    if (event == nullptr || out == nullptr) {
        return XG_BAD_PARAM;   /* 失败不写出参 */
    }
    memset(out, 0, sizeof(*out));
    out->event = *event;
    if (context != nullptr) {
        out->context = *context;
    } else if (g_contextSet) {
        out->context = g_context;   /* 用已登记的上下文（运行期登记） */
    } else {
        memset(&out->context, 0, sizeof(out->context));
    }
    out->moduleName = g_buildInfo.moduleName;
    out->version = g_buildInfo.version;
    out->buildId = g_buildInfo.buildId;
    out->buildTimestampMs = g_buildInfo.buildTimestampMs;
    return XG_OK;
}

/* ── 吞错环形缓冲 ────────────────────────────────────────────────────────── */

uint32_t XgCrash_ErrorCount(void) {
    return static_cast<uint32_t>(g_errorTotal);
}

XgStatus XgCrash_CopyError(uint32_t index, XgCrashCallbackError* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (index >= g_errorRingCount) {
        return XG_RANGE;       /* 超出已记录条数 */
    }
    /* index 0 ＝ 最近一条 ⇒ 环形缓冲里往回数。
     * ⚠ **最新的那条在 `head - 1` 处**（写入时先落在 `head` 再把 `head` 前移）
     *   ⇒ 不能用 `head + count - 1`（那是"最旧的一条"的位置）——用错会读到
     *   别的条目 ⇒ 看起来"计数对、内容错"。 */
    uint32_t pos = (g_errorRingHead + static_cast<uint32_t>(XG_CRASH_ERROR_RING_CAPACITY)
                    - 1u - index)
                   % static_cast<uint32_t>(XG_CRASH_ERROR_RING_CAPACITY);
    *out = g_errorRing[pos];
    return XG_OK;
}

/* ── 派发（供平台胶水调用） ──────────────────────────────────────────────── */

void XgI_Crash_DispatchSnapshot(const XgCrashSnapshot* snapshot) {
    if (snapshot == nullptr) {
        return;
    }
    if (g_dispatchDepth != 0u) {
        return;                 /* 重入守卫 ⇒ 绝不递归 */
    }
    g_dispatchDepth = 1u;
    /* 回调数在派发期间可能变（宿主在回调里增删回调）⇒ 每轮重读上界 */
    for (uint32_t i = 0; i < g_callbackCount; ++i) {
        XgCrashCallbackFn fn = g_callbacks[i].fn;
        void* user = g_callbacks[i].user;   /* 先取快照：回调可能改动回调表 */
        if (fn == nullptr) {
            continue;
        }
        XgStatus st = fn(snapshot, user);
        if (st != XG_OK) {
            /* 吞掉：记进环形缓冲 ⇒ 一个回调出错不影响其余回调 */
            XgI_Crash_NoteCallbackError(static_cast<int32_t>(i), st);
        }
    }
    g_dispatchDepth = 0u;
}

void XgI_Crash_NoteCallbackError(int32_t callbackIndex, XgStatus status) {
    g_errorRing[g_errorRingHead].callbackIndex = callbackIndex;
    g_errorRing[g_errorRingHead].status = static_cast<int32_t>(status);
    g_errorRingHead = (g_errorRingHead + 1u)
                      % static_cast<uint32_t>(XG_CRASH_ERROR_RING_CAPACITY);
    if (g_errorRingCount < static_cast<uint32_t>(XG_CRASH_ERROR_RING_CAPACITY)) {
        g_errorRingCount += 1u;
    }
    g_errorTotal += 1u;         /* 累计计数只增不减（覆盖不回退） */
}
