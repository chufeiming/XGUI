/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Registry.cpp
 *  模块:   platform（L1 平台抽象） / backend（后端发现与回退链）
 *  职责:   平台后端的注册表、探测顺序、能力位匹配与回退链
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **回退必须可诊断，缺失必须可判定**：Qt 的平台插件加载失败是**静默**的
 *      （研究篇 §16），宿主只知道"没有窗口"，不知道"为什么没有"——这正是
 *      部署期最难查的一类问题。XGUI 的做法是：显式指定的后端不可用 ⇒ 返回
 *      `XG_PLATFORM_NO_BACKEND` 并把原因写进后端名（04 篇 §4.3）；自动探测
 *      走完 ⇒ 同样返回该码，**绝不静默降级到"看起来能用"的后端**。
 *
 *      **能力位是选择的硬条件，不是提示**：宿主声明"我必须要离屏表面"，
 *      候选后端没有该能力位就算**不匹配**——不匹配即出局，而不是"先凑合用"。
 *      这条纪律堵死了 Qt "QPA 到处返回 nullptr" 的老路（04 篇 §3.1）。
 *
 *      **注册表是编译期事实，不是运行时插件扫描**：本仓的平台后端是 19 篇插件
 *      机制的显式例外（04 篇 Q3：必须进程内加载），且后端 ABI 由 `XgBackendOps`
 *      固定。真正的插件式扫描留给后续批次；本批次先把**选择语义**立住。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/surfaceimpl、core/status
 *  导出:   XgI_BackendSelect
 *  不变量: 注册表条目名唯一；不可用条目必带原因文本
 *  线程:   immutable（注册表为编译期常量；选择过程只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：后端发现与回退链）
 *============================================================================*/
#include "Platform/Internal/SurfaceImpl.h"

namespace {

/* ── 后端注册表 ───────────────────────────────────────────────────────────
 * ⚠ `available=false` 的条目**不是"占位符"**：它们是"该后端在本构建中不存在"
 * 的**事实声明**。探测链会逐个询问它们并把原因写进诊断文本，故宿主能看到
 * "我试过 xcb，但它不在这个构建里"而不是"没试过"。
 * ---------------------------------------------------------------------- */
const XgBackendEntry kBackends[] = {
    { "win32", 0u, false, "not built in this batch", nullptr },
    { "wayland", 0u, false, "not built in this batch", nullptr },
    { "xcb", 0u, false, "not built in this batch", nullptr },
    { "cocoa", 0u, false, "not built in this batch", nullptr },
    { "headless", 0u, false, "not built in this batch", nullptr },
    { "offscreen", static_cast<uint64_t>(XG_PLATFORM_CAP_SURFACE_OFFSCREEN), true, nullptr,
      XgI_OffscreenOps() },
};

constexpr int32_t kBackendCount = static_cast<int32_t>(sizeof(kBackends) / sizeof(kBackends[0]));

/* ── 平台默认探测顺序（04 篇 §4.3） ────────────────────────────────────── */
const char* const* probeChain(int32_t* count) {
#if defined(_WIN32)
    static const char* chain[] = { "win32" };
#elif defined(__APPLE__)
    static const char* chain[] = { "cocoa" };
#else
    static const char* chain[] = { "wayland", "xcb" };
#endif
    *count = static_cast<int32_t>(sizeof(chain) / sizeof(chain[0]));
    return chain;
}

/* ── 回退链（04 篇 §4.3）：离屏用于测试/CI，headless 为纯计算 ──────────── */
const char* const* fallbackChain(int32_t* count) {
    static const char* chain[] = { "offscreen", "headless" };
    *count = static_cast<int32_t>(sizeof(chain) / sizeof(chain[0]));
    return chain;
}

/* 按名字查注册表条目 */
const XgBackendEntry* findBackend(const char* name) {
    if (name == nullptr) {
        return nullptr;
    }
    for (int32_t i = 0; i < kBackendCount; ++i) {
        const char* candidate = kBackends[i].name;
        int32_t c = 0;
        while (candidate[c] != '\0' && name[c] != '\0' && candidate[c] == name[c]) {
            ++c;
        }
        if (candidate[c] == '\0' && name[c] == '\0') {
            return &kBackends[i];
        }
    }
    return nullptr;
}

/* 能力位匹配：宿主要求的能力必须被候选后端**全部**提供 */
bool capsMatch(uint64_t caps, uint64_t required) {
    return (caps & required) == required;
}

/* 修剪原因串尾部的分隔符（避免诊断文本出现 "a: b; )" 这种半截标点） */
void trimReason(char* buf) {
    if (buf == nullptr) {
        return;
    }
    int32_t n = 0;
    while (buf[n] != '\0') {
        ++n;
    }
    while (n > 0 && (buf[n - 1] == ' ' || buf[n - 1] == ';')) {
        --n;
    }
    buf[n] = '\0';
}

/* 把"某个候选为何出局"追加进原因串 */
void appendReject(char* reason, int32_t cap, int32_t* len, const char* name,
                  const char* why) {
    XgI_AppendText(reason, cap, len, name);
    XgI_AppendText(reason, cap, len, ": ");
    XgI_AppendText(reason, cap, len, why);
    XgI_AppendText(reason, cap, len, "; ");
}

/* 试一个候选后端；命中则写入 *outEntry 并返回 true */
bool tryCandidate(const char* name, uint64_t requiredCaps, const XgBackendEntry** outEntry,
                  char* reason, int32_t cap, int32_t* len) {
    const XgBackendEntry* entry = findBackend(name);
    if (entry == nullptr) {
        appendReject(reason, cap, len, name, "unknown backend");
        return false;
    }
    if (!entry->available) {
        appendReject(reason, cap, len, name, "not available");
        return false;
    }
    if (!capsMatch(entry->caps, requiredCaps)) {
        appendReject(reason, cap, len, name, "lacks required capability");
        return false;
    }
    *outEntry = entry;
    return true;
}

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 后端选择
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_BackendSelect(const char* requestedName, uint64_t requiredCaps,
                            const XgBackendEntry** outEntry,
                            char* reason, int32_t reasonCap) {
    if (outEntry == nullptr) {
        return XG_BAD_PARAM;
    }
    *outEntry = nullptr;
    int32_t reasonLen = 0;
    if (reason != nullptr && reasonCap > 0) {
        reason[0] = '\0';
    }

    /* ── 显式指定：直取该名字，不匹配即失败（**不**回退到别的后端） ───── */
    if (requestedName != nullptr && requestedName[0] != '\0') {
        const XgBackendEntry* entry = findBackend(requestedName);
        if (entry == nullptr) {
            XgI_AppendText(reason, reasonCap, &reasonLen, "backend '");
            XgI_AppendText(reason, reasonCap, &reasonLen, requestedName);
            XgI_AppendText(reason, reasonCap, &reasonLen, "' not found");
            return XG_PLATFORM_NO_BACKEND;
        }
        if (!entry->available) {
            XgI_AppendText(reason, reasonCap, &reasonLen, "backend '");
            XgI_AppendText(reason, reasonCap, &reasonLen, entry->name);
            XgI_AppendText(reason, reasonCap, &reasonLen, "' unavailable: ");
            XgI_AppendText(reason, reasonCap, &reasonLen, entry->note);
            return XG_PLATFORM_NO_BACKEND;
        }
        if (!capsMatch(entry->caps, requiredCaps)) {
            XgI_AppendText(reason, reasonCap, &reasonLen, "backend '");
            XgI_AppendText(reason, reasonCap, &reasonLen, entry->name);
            XgI_AppendText(reason, reasonCap, &reasonLen, "' lacks required capability");
            return XG_PLATFORM_NO_BACKEND;
        }
        *outEntry = entry;
        return XG_OK;
    }

    /* ── 自动选择：平台默认探测链 → 回退链 ───────────────────────────── */
    /* 探测失败原因单独收集：回退成功时它是"为什么落到离屏"的答案，
     * 回退也失败时它是"到底试过什么"的证据。 */
    char probeReason[192];
    probeReason[0] = '\0';
    int32_t probeLen = 0;

    int32_t probeCount = 0;
    const char* const* probe = probeChain(&probeCount);
    for (int32_t i = 0; i < probeCount; ++i) {
        if (tryCandidate(probe[i], requiredCaps, outEntry, probeReason,
                         static_cast<int32_t>(sizeof(probeReason)), &probeLen)) {
            return XG_OK;
        }
    }

    /* 探测链走完 ⇒ 进入回退链；原因改述为"没有原生显示后端" */
    trimReason(probeReason);
    XgI_AppendText(reason, reasonCap, &reasonLen, "no native display backend");
    if (probeLen > 0) {
        XgI_AppendText(reason, reasonCap, &reasonLen, " (");
        XgI_AppendText(reason, reasonCap, &reasonLen, probeReason);
        XgI_AppendText(reason, reasonCap, &reasonLen, ")");
    }

    int32_t fallbackCount = 0;
    const char* const* fallback = fallbackChain(&fallbackCount);
    char fallbackReason[160];
    fallbackReason[0] = '\0';
    int32_t fallbackLen = 0;
    for (int32_t i = 0; i < fallbackCount; ++i) {
        if (tryCandidate(fallback[i], requiredCaps, outEntry, fallbackReason,
                         static_cast<int32_t>(sizeof(fallbackReason)), &fallbackLen)) {
            return XG_OK;
        }
    }

    /* 回退链也走完 ⇒ 无可用后端：把回退链的失败原因一并报出 */
    trimReason(fallbackReason);
    if (fallbackLen > 0) {
        XgI_AppendText(reason, reasonCap, &reasonLen, "; fallback: ");
        XgI_AppendText(reason, reasonCap, &reasonLen, fallbackReason);
    }
    return XG_PLATFORM_NO_BACKEND;
}
