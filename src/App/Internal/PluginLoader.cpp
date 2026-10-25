/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PluginLoader.cpp
 *  模块:   app（L9 应用与扩展） / internal（插件的运行期加载器）
 *  职责:   动态库的打开/取符号/关闭、ABI 对账、能力协商、登记与卸载
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **平台封装照抄仓内先例**：动态库的取用沿用 L1 的 X11 后端口径（POSIX 走
 *      `dlopen/dlsym/dlclose`，Windows 走 `LoadLibraryW/GetProcAddress/FreeLibrary`）
 *      ⇒ 不另造一套动态库封装；符号取用沿用它的 `memcpy` 手法（POSIX 允许
 *      `dlsym` 结果转成函数指针，但**直接强转会被 `-Wpedantic` 判红**）。
 *
 *      **加载器自身不分配堆内存**：已加载表是**定长静态表**⇒ 插件经宿主 API 做的
 *      分配在 `XgMem_Stats` 上**只可能来自插件自己**⇒ "宿主分配器被真正使用"
 *      这条判据因此是可归因的（不是"总量变了"这种含糊读数）。
 *
 *      **失败不留半写状态**：任一阶段失败 ⇒ 撤销该插件已登记的一切（扩展点槽位
 *      ＋ 能力位）＋ 关闭动态库 ＋ 不进已加载表 ⇒ 宿主侧看不到任何残留。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/{pluginloader,pluginhost}、app/pluginabi（对账）、
 *          core/diag、dlfcn（POSIX）/ windows（Windows）
 *  导出:   XgI_PluginLoader_Load/Unload/AskLoaded/AskDesc/AskLoadedCount
 *  不变量: 未通过校验的插件绝不进入已加载表；已加载插件的扩展点归属唯一；
 *          卸载时先撤销登记后关库（不留悬垂指针）
 *  线程:   thread-affine（加载器归属宿主线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-PLUGIN 层内插件运行期加载器实现）
 *============================================================================*/
#include "App/Internal/PluginLoader.h"

#include "App/Internal/PluginHost.h"

#include <string.h>

#include "XGUI/App/PluginAbi.h"
#include "XGUI/Core/Diag.h"
#include "XGUI/XGUI.h"

#if defined(_WIN32)
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

namespace {

/* ── 已加载插件表（静态可变状态：按 01 篇的例外登记——进程级加载表） ────────── */

/// 已加载插件表容量（与公共面 `XG_APP_MAX_PLUGINS` 同量级；超限 ⇒ 响亮失败）。
constexpr uint32_t kMaxLoadedPlugins = 16u;

/// 路径副本容量（定长；内核禁动态字符串）。
constexpr size_t kPathCapacity = 512u;

/// 打开失败时的原因文本容量。
constexpr size_t kErrCapacity = 192u;

/// 宿主支持的指令集档位（对账用：插件声明"要求"，宿主报"支持到哪一档"）。
constexpr uint32_t kHostArchLevel = static_cast<uint32_t>(XG_ARCH_BASELINE);

/// 拒绝原因（以 uint32_t 承载：枚举的底层类型由实现决定，跨编译器不保证一致）。
constexpr uint32_t kRejectNone = static_cast<uint32_t>(XG_PLUGIN_REJECT_NONE);
constexpr uint32_t kRejectPolicy = static_cast<uint32_t>(XG_PLUGIN_REJECT_POLICY);
constexpr uint32_t kRejectSymbolMissing = static_cast<uint32_t>(XG_PLUGIN_REJECT_SYMBOL_MISSING);
constexpr uint32_t kRejectCount = static_cast<uint32_t>(XG_PLUGIN_REJECT_COUNT);

/// 一个已加载插件的运行时记录。
struct LoadedPlugin {
    void*      handle;      ///< 动态库句柄（dlopen / LoadLibrary）
    XgPluginId id;          ///< 插件标识（宿主分配）
    uint32_t   caps;        ///< 已登记的能力位
    uint32_t   abiVersion;  ///< 插件的 ABI 版本
    const XgPluginDesc* desc;///< 插件描述（借用：指向插件模块内的静态数据）
    char       path[kPathCapacity];  ///< 路径副本（定长）
    bool       used;        ///< 槽位是否被占用
};

/// 进程级已加载表（静态可变状态：宿主单线程访问）。
LoadedPlugin gLoaded[kMaxLoadedPlugins];

/// 已加载插件数（与 gLoaded 同步维护）。
uint32_t gLoadedCount = 0u;

/// 把文本拼进定长缓冲（内核禁动态字符串 ⇒ 全部走定长缓冲）。
void appendText(char* buf, size_t cap, const char* text) {
    if (buf == nullptr || cap == 0u || text == nullptr) {
        return;
    }
    size_t len = 0u;
    while (len + 1u < cap && buf[len] != '\0') {
        ++len;
    }
    while (len + 1u < cap && text[0] != '\0') {
        buf[len] = text[0];
        ++len;
        ++text;
    }
    buf[len] = '\0';
}

/// 复制文本到定长缓冲（超出部分截断）。
void copyText(char* dst, size_t cap, const char* src) {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    size_t i = 0u;
    while (i + 1u < cap && src != nullptr && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

/// 清零结果结构（唯一的初始化点；后续都是"完整写出"）。
void resetResult(XgI_PluginLoadResult* out) {
    memset(out, 0, sizeof(*out));
    out->structSize = static_cast<uint32_t>(sizeof(*out));
}

/// 记录一次拒绝（统一写出点：阶段、状态码、拒绝原因、可读文本）。
XgStatus writeReject(XgI_PluginLoadResult* out, uint32_t phase, XgStatus status,
                     uint32_t reason, const char* text) {
    out->phase = phase;
    out->status = static_cast<uint32_t>(status);
    out->rejectReason = reason;
    appendText(out->reason, sizeof(out->reason), text);
    return status;
}

/// 把对账裁决抄进结果结构。
void copyVerdict(XgI_PluginLoadResult* out, const XgPluginAbiVerdict& verdict) {
    out->pluginAbiVersion = verdict.pluginAbiVersion;
    out->hostAbiVersion = verdict.hostAbiVersion;
    out->archLevel = verdict.archLevel;
    out->requiredCaps = verdict.requiredCaps;
    out->missingCaps = verdict.missingCaps;
    out->providedExtensions = verdict.providedExtensions;
}

/// 撤销一个插件已登记的一切（回滚与卸载共用 ⇒ 失败路径不留半写状态）。
void rollbackPlugin(XgPluginId id) {
    if (XgHandle_IsNull(id)) {
        return;
    }
    (void)XgI_Plugin_ReleasePlugin(id);
}

/// 取一个空槽位（无空位 ⇒ 空指针 ⇒ 响亮失败）。
LoadedPlugin* allocSlot() {
    for (uint32_t i = 0u; i < kMaxLoadedPlugins; ++i) {
        if (!gLoaded[i].used) {
            return &gLoaded[i];
        }
    }
    return nullptr;
}

/// 查已加载插件记录（未加载 ⇒ 空指针）。
LoadedPlugin* findLoaded(XgPluginId id) {
    if (XgHandle_IsNull(id)) {
        return nullptr;
    }
    for (uint32_t i = 0u; i < kMaxLoadedPlugins; ++i) {
        if (gLoaded[i].used && gLoaded[i].id == id) {
            return &gLoaded[i];
        }
    }
    return nullptr;
}

#if defined(_WIN32)

/// 打开动态库（Windows：LoadLibraryW；路径按 UTF-8 → UTF-16 转换）。
void* openLibrary(const char* path, char* err, size_t errCap) {
    wchar_t wide[1024];
    const int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 1024);
    if (n <= 0) {
        appendText(err, errCap, "路径无法转换为 UTF-16");
        return nullptr;
    }
    HMODULE mod = LoadLibraryW(wide);
    if (mod == nullptr) {
        appendText(err, errCap, "LoadLibraryW 失败（文件不存在或不是动态库）");
        return nullptr;
    }
    return static_cast<void*>(mod);
}

/// 取符号（Windows：GetProcAddress）。
void* findSymbol(void* lib, const char* name) {
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(lib), name));
}

/// 关闭动态库（Windows：FreeLibrary）。
void closeLibrary(void* lib) {
    if (lib != nullptr) {
        FreeLibrary(static_cast<HMODULE>(lib));
    }
}

#else

/// 打开动态库（POSIX：dlopen；**RTLD_NOW** ⇒ 缺符号在打开时就暴露，不留到调用时）。
void* openLibrary(const char* path, char* err, size_t errCap) {
    void* lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr) {
        const char* msg = dlerror();
        appendText(err, errCap, "dlopen 失败：");
        appendText(err, errCap, msg != nullptr ? msg : "未知错误");
    }
    return lib;
}

/// 取符号（POSIX：dlsym）。
void* findSymbol(void* lib, const char* name) {
    return dlsym(lib, name);
}

/// 关闭动态库（POSIX：dlclose）。
void closeLibrary(void* lib) {
    if (lib != nullptr) {
        (void)dlclose(lib);
    }
}

#endif  /* _WIN32 */

/// 核对扩展点归属：插件**声明**的扩展点必须**真的**由它持有（位说"能"就得真能）。
XgStatus checkExtensionOwnership(XgPluginId id, uint32_t providedCaps,
                                 XgI_PluginLoadResult* out) {
    const uint32_t count = static_cast<uint32_t>(XG_EXTENSION_POINT_COUNT);
    for (uint32_t p = 0u; p < count; ++p) {
        const uint32_t bit = 1u << p;
        const bool declared = (providedCaps & bit) != 0u;
        XgPluginId owner = XG_HANDLE_NULL;
        const XgStatus st =
            XgI_Plugin_AskExtensionOwner(static_cast<XgExtensionPoint>(p), &owner);
        const bool owned = (st == XG_OK) && (owner == id);
        if (declared == owned) {
            continue;
        }
        if (declared) {
            return writeReject(out, XG_APP_PLUGIN_PHASE_REGISTER, XG_ALREADY_EXISTS,
                               kRejectPolicy, "扩展点已有其它实现（冲突）：不允许隐式覆盖");
        }
        return writeReject(out, XG_APP_PLUGIN_PHASE_REGISTER, XG_UNSUPPORTED, kRejectPolicy,
                           "插件登记了未声明的扩展点（能力位与行为不一致）");
    }
    return XG_OK;
}

/// 打开动态库、取符号，并做**前置对账**（**不执行任何插件代码**）。
XgStatus resolveEntry(const char* path, void** lib, XgPluginEntryFn* entry,
                       const XgPluginAbiInfo** info, XgI_PluginLoadResult* out) {
    char err[kErrCapacity];
    err[0] = '\0';
    void* handle = openLibrary(path, err, sizeof(err));
    if (handle == nullptr) {
        return writeReject(out, XG_APP_PLUGIN_PHASE_OPEN, XG_APP_IO_OPEN_FAILED, kRejectNone, err);
    }
    /* 入口是**唯一必需**符号；元数据符号**可选**（没有它 ⇒ 只能做入口后的对账）。 */
    void* entrySym = findSymbol(handle, XG_PLUGIN_ENTRY_SYMBOL);
    if (entrySym == nullptr) {
        closeLibrary(handle);
        return writeReject(out, XG_APP_PLUGIN_PHASE_SYMBOL, XG_NOT_FOUND, kRejectSymbolMissing,
                           "缺少唯一必需符号 xg_plugin_entry_v1");
    }
    XgPluginEntryFn fn = nullptr;
    static_assert(sizeof(fn) == sizeof(entrySym), "函数指针与对象指针须同宽");
    memcpy(&fn, &entrySym, sizeof(fn));

    const XgPluginAbiInfo* meta = nullptr;
    void* metaSym = findSymbol(handle, XG_PLUGIN_ABI_INFO_SYMBOL);
    if (metaSym != nullptr) {
        meta = reinterpret_cast<const XgPluginAbiInfo*>(metaSym);
    }

    /* 前置对账：宿主在**执行任何插件代码之前**决定"要不要加载它"（19 篇 §2.2）。 */
    if (meta != nullptr) {
        XgPluginAbiVerdict verdict = {};
        const XgStatus st = XgPluginAbi_Verify(XGUI_ABI_VERSION, kHostArchLevel,
                                               XgI_PluginHost_AskCaps(), meta, nullptr,
                                               &verdict);
        if (st != XG_OK) {
            closeLibrary(handle);
            return writeReject(out, XG_APP_PLUGIN_PHASE_ABI, st, kRejectPolicy,
                               "对账调用失败（宿主档位非法）");
        }
        copyVerdict(out, verdict);
        if (verdict.rejectReason != kRejectNone) {
            closeLibrary(handle);
            return writeReject(out, XG_APP_PLUGIN_PHASE_ABI, XG_UNSUPPORTED, verdict.rejectReason,
                               XgPluginAbi_Explain(verdict.rejectReason));
        }
    }

    *lib = handle;
    *entry = fn;
    *info = meta;
    return XG_OK;
}

/// 调用插件入口（并校验它交出了描述）。
XgStatus invokeEntry(XgPluginEntryFn entry, XgI_PluginHostApi* api, const XgPluginDesc** desc,
                      XgI_PluginLoadResult* out) {
    const XgPluginDesc* got = nullptr;
    const int32_t rc = entry(&got, &api->base);
    out->entryResult = static_cast<uint32_t>(rc);
    if (rc != 0) {
        /* 插件自报拒绝：返回值域即 `XG_PLUGIN_REJECT_*`（19 篇 §2.1）。 */
        const uint32_t reason = (rc > 0 && static_cast<uint32_t>(rc) < kRejectCount)
                                    ? static_cast<uint32_t>(rc)
                                    : kRejectPolicy;
        return writeReject(out, XG_APP_PLUGIN_PHASE_ENTRY, XG_UNSUPPORTED, reason,
                           XgPluginAbi_Explain(reason));
    }
    if (got == nullptr) {
        return writeReject(out, XG_APP_PLUGIN_PHASE_ENTRY, XG_UNSUPPORTED, kRejectPolicy,
                           "插件入口未交出描述");
    }
    *desc = got;
    return XG_OK;
}

/// 后置对账：两处 ABI 版本须一致 ＋ **能力位协商**（所需能力位只存在于描述里）。
XgStatus verifyAfterEntry(const XgPluginAbiInfo* info, const XgPluginDesc* desc,
                           XgI_PluginLoadResult* out) {
    XgPluginAbiVerdict verdict = {};
    const XgStatus st = XgPluginAbi_Verify(XGUI_ABI_VERSION, kHostArchLevel,
                                           XgI_PluginHost_AskCaps(), info, desc, &verdict);
    if (st != XG_OK) {
        return writeReject(out, XG_APP_PLUGIN_PHASE_ABI, st, kRejectPolicy, "对账调用失败");
    }
    copyVerdict(out, verdict);
    if (verdict.rejectReason != kRejectNone) {
        return writeReject(out, XG_APP_PLUGIN_PHASE_ABI, XG_UNSUPPORTED, verdict.rejectReason,
                           XgPluginAbi_Explain(verdict.rejectReason));
    }
    return XG_OK;
}

/// 登记能力位，并核对扩展点归属（**声明 ＝ 实际持有**）。
XgStatus registerPlugin(XgPluginId id, const XgPluginDesc* desc, XgI_PluginLoadResult* out) {
    const XgStatus capSt = XgPlugin_RegisterCapability(id, desc->providedCaps);
    if (capSt != XG_OK) {
        return writeReject(out, XG_APP_PLUGIN_PHASE_REGISTER, capSt, kRejectPolicy,
                           "能力位登记失败（providedCaps 违反冻结面的位空间约定）");
    }
    return checkExtensionOwnership(id, desc->providedCaps, out);
}

}  // namespace

XgStatus XgI_PluginLoader_Load(const char* path, XgI_PluginLoadResult* out) {
    if (path == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    resetResult(out);
    out->hostAbiVersion = XGUI_ABI_VERSION;

    /* ── 0. 已加载表要有空位（超限 ⇒ 响亮失败，不静默丢弃） ── */
    LoadedPlugin* slot = allocSlot();
    if (slot == nullptr) {
        return writeReject(out, XG_APP_PLUGIN_PHASE_NONE, XG_QUEUE_FULL, kRejectPolicy,
                           "已加载插件数达上限");
    }

    /* ── 1. 打开动态库 ＋ 取符号 ＋ 前置对账 ── */
    void* lib = nullptr;
    XgPluginEntryFn entry = nullptr;
    const XgPluginAbiInfo* info = nullptr;
    XgStatus st = resolveEntry(path, &lib, &entry, &info, out);
    if (st != XG_OK) {
        return st;  /* 失败时库已关闭（resolveEntry 负责） */
    }

    /* ── 2. 铸造插件标识（宿主分配；公共面没有"创建插件"的导出） ── */
    const XgPluginId id = XgI_PluginHost_AllocPluginId();
    out->pluginId = id;
    if (XgHandle_IsNull(id)) {
        closeLibrary(lib);
        return writeReject(out, XG_APP_PLUGIN_PHASE_NONE, XG_QUEUE_FULL, kRejectPolicy,
                           "插件标识耗尽");
    }

    /* ── 3. 组装宿主 API 表并调用入口 ── */
    XgI_PluginHostApi api = {};
    (void)XgI_PluginHost_BuildApi(&api, XGUI_ABI_VERSION, id);
    const XgPluginDesc* desc = nullptr;
    st = invokeEntry(entry, &api, &desc, out);
    if (st != XG_OK) {
        rollbackPlugin(id);
        closeLibrary(lib);
        return st;
    }

    /* ── 4. 后置对账（两处版本一致 ＋ 能力位协商） ── */
    st = verifyAfterEntry(info, desc, out);
    if (st != XG_OK) {
        rollbackPlugin(id);
        closeLibrary(lib);
        return st;
    }

    /* ── 5. 登记能力位 ＋ 核对扩展点归属 ── */
    st = registerPlugin(id, desc, out);
    if (st != XG_OK) {
        rollbackPlugin(id);
        closeLibrary(lib);
        return st;
    }

    /* ── 6. 成功：登记进已加载表 ── */
    slot->handle = lib;
    slot->id = id;
    slot->caps = desc->providedCaps;
    slot->abiVersion = desc->abiVersion;
    slot->desc = desc;
    copyText(slot->path, sizeof(slot->path), path);
    slot->used = true;
    ++gLoadedCount;
    out->caps = desc->providedCaps;
    out->status = static_cast<uint32_t>(XG_OK);
    out->phase = XG_APP_PLUGIN_PHASE_NONE;
    copyText(out->path, sizeof(out->path), path);
    appendText(out->reason, sizeof(out->reason), "加载成功");
    return XG_OK;
}

XgStatus XgI_PluginLoader_Unload(XgPluginId plugin) {
    if (XgHandle_IsNull(plugin)) {
        return XG_BAD_PARAM;
    }
    LoadedPlugin* slot = findLoaded(plugin);
    if (slot == nullptr) {
        return XG_NOT_FOUND;
    }
    /* 顺序要紧：**先撤销登记、后关闭动态库** ⇒ 宿主不再持有指向已卸载代码的指针。 */
    (void)XgI_Plugin_ReleasePlugin(plugin);
    closeLibrary(slot->handle);
    slot->handle = nullptr;
    slot->desc = nullptr;
    slot->used = false;
    if (gLoadedCount > 0u) {
        --gLoadedCount;
    }
    return XG_OK;
}

XgStatus XgI_PluginLoader_AskLoaded(XgPluginId plugin, XgI_PluginLoadResult* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    LoadedPlugin* slot = findLoaded(plugin);
    if (slot == nullptr) {
        return XG_NOT_FOUND;
    }
    resetResult(out);
    out->pluginId = slot->id;
    out->caps = slot->caps;
    out->pluginAbiVersion = slot->abiVersion;
    out->hostAbiVersion = XGUI_ABI_VERSION;
    out->status = static_cast<uint32_t>(XG_OK);
    copyText(out->path, sizeof(out->path), slot->path);
    appendText(out->reason, sizeof(out->reason), "已加载");
    return XG_OK;
}

uint32_t XgI_PluginLoader_AskLoadedCount(void) {
    return gLoadedCount;
}

XgStatus XgI_PluginLoader_AskDesc(XgPluginId plugin, const XgPluginDesc** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    LoadedPlugin* slot = findLoaded(plugin);
    if (slot == nullptr) {
        return XG_NOT_FOUND;
    }
    if (slot->desc == nullptr) {
        return XG_NOT_FOUND;
    }
    *out = slot->desc;  /* 借用视图：随卸载失效 */
    return XG_OK;
}
