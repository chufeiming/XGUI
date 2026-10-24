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
 *      ⚠ 但**"已实现"（编译期）≠ "可用"（运行期）**：条目的 `available` 表达的是
 *      "本构建是否实现了该后端"；X11 能不能用还取决于**运行环境**（DISPLAY 是否
 *      设置、libX11 能否 dlopen、X 服务端是否可达）⇒ 探测链在选它之前问一次
 *      **运行期探测**（`XgI_X11Probe`），失败即出局并把**具体原因**（DISPLAY 的
 *      值 / dlopen 错误串 / 缺失的符号名）写进诊断文本——这样宿主看到的是
 *      "我试过 x11，但它不可用：DISPLAY 未设置"，而不是"没试过"（Qt 的静默失败
 *      老路，04 篇 §4.3）。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/surfaceimpl、platform/internal/x11backend、core/status
 *  导出:   XgI_BackendSelect
 *  不变量: 注册表条目名唯一；不可用条目必带原因文本
 *  线程:   immutable（注册表为编译期常量；选择过程只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：后端发现与回退链）
 *      2026-10-23  rev2  接入 "x11" 条目：Unix 探测链加 x11（自动选中需显式
 *                      同意，理由见 `XgI_X11Probe`），并补**运行期可用性探测**
 *                      （编译期"已实现" ≠ 运行期"可用"）——失败即出局且原因入诊断
 *      2026-10-24  rev3  E0 失败契约：`outEntry` 只在成功路径交出（入口不再写 nullptr）
 *============================================================================*/
#include "Platform/Internal/Backend.h"
#include "Platform/Internal/Text.h"
#include "Platform/Internal/X11Backend.h"

#include <string.h>

namespace {

/* ── 后端注册表 ───────────────────────────────────────────────────────────
 * ⚠ `available=false` 的条目**不是"占位符"**：它们是"该后端在本构建中不存在"
 * 的**事实声明**。探测链会逐个询问它们并把原因写进诊断文本，故宿主能看到
 * "我试过 xcb，但它不在这个构建里"而不是"没试过"。
 * ---------------------------------------------------------------------- */
const XgBackendEntry kBackends[] = {
    { "win32", false, "not built in this batch", nullptr },
    { "wayland", false, "not built in this batch", nullptr },
    { "xcb", false, "not built in this batch", nullptr },
    { "cocoa", false, "not built in this batch", nullptr },
    { "headless", false, "not built in this batch", nullptr },
    /* ⚠ `available` 是**编译期事实**（本构建是否实现了该后端）；X11 的**运行期**
     *   可用性由探测链另行探测（见 `runtimeProbe`）——两者都要，缺一不可。 */
    { "x11", XgI_X11Compiled(), XgI_X11UnavailableNote(), XgI_X11Ops() },
    { "offscreen", true, nullptr, XgI_OffscreenOps() },
};

constexpr int32_t kBackendCount = static_cast<int32_t>(sizeof(kBackends) / sizeof(kBackends[0]));

/* ── 平台默认探测顺序（04 篇 §4.3） ────────────────────────────────────── */
const char* const* probeChain(int32_t* count) {
#if defined(_WIN32)
    static const char* chain[] = { "win32" };
#elif defined(__APPLE__)
    static const char* chain[] = { "cocoa" };
#else
    /* Unix：wayland → xcb → x11（x11 是本批次落地的真后端；wayland/xcb 仍未实现）
       ⚠ **x11 的自动选中需显式同意**（`XGUI_X11_AUTO=1`）：X11 会话常与 Wayland
       会话并存（WSLg 两者都有），"默认用哪个后端"是产品策略；且本后端**还没有
       CPU 可见像素**，当前渲染管线用不了它 ⇒ 不该由探测链单方面改掉默认后端。 */
    static const char* chain[] = { "wayland", "xcb", "x11" };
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

/* ── 运行期可用性探测 ───────────────────────────────────────────────────────
 * 注册表条目的 `available` 是**编译期事实**（本构建是否实现了该后端）；
 * 但"能不能用"还取决于**运行环境**——X11 需要 DISPLAY、可 dlopen 的 libX11
 * 与可达的 X 服务端 ⇒ 探测链在选它之前问一次运行期探测。
 * ⚠ **探测失败即出局**（并把原因写进诊断文本），**不**是"先凑合用"——
 * 这条纪律堵死了 Qt "QPA 到处返回 nullptr" 的老路（04 篇 §3.1）。
 * ---------------------------------------------------------------------- */
XgStatus runtimeProbe(const char* name, int32_t mode, char* reason, int32_t cap) {
    if (name == nullptr) {
        return XG_BAD_PARAM;
    }
    if (strcmp(name, "x11") == 0) {
        return XgI_X11Probe(mode, reason, cap);
    }
    return XG_OK;  /* 其余后端的可用性就是编译期事实 */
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
        appendReject(reason, cap, len, name, entry->note != nullptr ? entry->note : "not available");
        return false;
    }
    /* 运行期探测（自动探测链口径）：不可用即出局，原因入诊断文本 */
    char probeReason[192];
    probeReason[0] = '\0';
    const XgStatus probeSt = runtimeProbe(name, XG_I_X11_PROBE_AUTO, probeReason,
                                          static_cast<int32_t>(sizeof(probeReason)));
    if (probeSt != XG_OK) {
        appendReject(reason, cap, len, name,
                     probeReason[0] != '\0' ? probeReason : "runtime probe failed");
        return false;
    }
    if (!capsMatch(XgI_EntryCaps(entry), requiredCaps)) {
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
    /* ⚠ **不在入口写出参**（E0 通则）：失败时 `*outEntry` 必须**逐字节保持调用方
       传入的原样**（调用方拿不到半写状态）⇒ 选中后端**只在成功路径**交出。 */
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
            XgI_AppendText(reason, reasonCap, &reasonLen,
                           entry->note != nullptr ? entry->note : "not available");
            return XG_PLATFORM_NO_BACKEND;
        }
        /* 运行期探测（显式指定口径）：**不**回退到别的后端，但必须给出原因 */
        char probeReason[192];
        probeReason[0] = '\0';
        const XgStatus probeSt = runtimeProbe(entry->name, XG_I_X11_PROBE_EXPLICIT,
                                              probeReason,
                                              static_cast<int32_t>(sizeof(probeReason)));
        if (probeSt != XG_OK) {
            XgI_AppendText(reason, reasonCap, &reasonLen, "backend '");
            XgI_AppendText(reason, reasonCap, &reasonLen, entry->name);
            XgI_AppendText(reason, reasonCap, &reasonLen, "' unavailable: ");
            XgI_AppendText(reason, reasonCap, &reasonLen,
                           probeReason[0] != '\0' ? probeReason : "runtime probe failed");
            return XG_PLATFORM_NO_BACKEND;
        }
        if (!capsMatch(XgI_EntryCaps(entry), requiredCaps)) {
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
