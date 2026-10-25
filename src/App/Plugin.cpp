/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Plugin.cpp
 *  模块:   app（L9 应用与扩展） / plugin（插件宿主与扩展点）
 *  职责:   App/Plugin.h 全部导出：扩展点注册/查询与插件能力位登记
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **扩展点槽位固定、冲突显式报错**：同一扩展点只允许一个实现，后来者返回
 *      `XG_ALREADY_EXISTS`——不允许隐式覆盖。隐式覆盖会让"宿主 A 注册的扩展被
 *      插件 B 悄悄顶掉"，症状极难定位。插件标识由宿主分配：公共冻结面没有"登
 *      记插件"的导出（只有能力位登记与扩展点注册），故插件 id 是宿主自选的不透
 *      明令牌（非空句柄）。本层以它为键维护插件表：首次写入（能力位登记或扩展点
 *      注册）即自动登记该 id；只读查询对未登记的 id 返回 `XG_NOT_FOUND`。层内另
 *      供**撤销路径**（`XgI_Plugin_ReleasePlugin`）：按"归属字段匹配"释放该插件
 *      占用的槽位与能力登记 ⇒ 卸载与加载失败回滚共用它，且**不误伤**别人的实现。
 *
 *      **能力位分域不重叠**：插件能力位与平台能力位（04 篇 §3）是两个独立的位
 *      空间。因两者的字段都是 32 位（公共头已冻结），无法在位位置上完全互斥⇒
 *      本层的可执行约定是（分字规则，公共头只写了"与保留位冲突"，具体位段在此
 *      登记）：这样"平台位"与"插件位"分属不同的字（不同字段、不同生命周期），
 *      语义不串扰。公共头把插件能力字段扩到 64 位是更彻底的修法（属公共面只追
 *      加流程，已登记为后续批次需求，见交付报告）。
 *        · 插件能力字里 bits 16..31 为保留位（必须为 0）；
 *        · 插件可用空间 = bits 0..15（16 位，两个域）；
 *        · 登记时若命中保留位 ⇒ `XG_BAD_PARAM`（"与保留位冲突"，不静默忽略）。
 *
 *      **受控的全局可变状态（文件头登记的例外）**：插件表与扩展点槽位是进程级
 *      注册表（与 L6 布局对象表、L7 控件表、L8 外壳表同构），按同一例外登记：
 *      用函数内 static + 互斥量，避免静态初始化顺序问题。
 *------------------------------------------------------------------------------
 *  依赖:   app/plugin、app/internal/pluginhost、core/handle、core/status
 *  导出:   XgPlugin_RegisterExtension/AskExtension/RegisterCapability/AskCapability；
 *          XgI_Plugin_AskExtensionOwner、XgI_Plugin_ReleasePlugin（层内）
 *  不变量: 每个扩展点槽位至多一个实现；插件能力位恒不占用保留位；
 *          插件表条目数 <= XG_APP_MAX_PLUGINS；撤销只作用于归属匹配的槽位
 *  线程:   thread-affine（注册表归属宿主线程；查询加锁）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：插件宿主与扩展点）
 *      2026-10-23  rev2  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *      2026-10-25  rev3  增**层内撤销路径**（XgI_Plugin_ReleasePlugin）与**扩展点
 *                      归属查询**（XgI_Plugin_AskExtensionOwner）：批次 9c 的加载器
 *                      需要"按归属撤销"才能做到失败路径不留半写状态（公共面零改动）
 *============================================================================*/
#include <mutex>

#include "App/Internal/AppTypes.h"
#include "App/Internal/PluginHost.h"

#include "XGUI/App/Plugin.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

namespace {

/// 插件能力字的保留位（bits 16..31）：登记时必须为 0。
constexpr uint32_t kPluginReservedBits = 0xFFFF0000u;

/// 插件可用能力位（bits 0..15）。
constexpr uint32_t kPluginUsableBits = 0x0000FFFFu;

/// 插件表条目
struct PluginEntry {
    XgPluginId id;    ///< 插件标识（宿主分配）
    uint32_t   caps;  ///< 已登记的能力位
    bool       used;  ///< 槽位是否被占用
};

/// 扩展点槽位
struct ExtensionSlot {
    const void* impl;      ///< 实现指针（borrowed：随插件卸载失效）
    uint32_t    implSize;  ///< 实现结构大小
    XgPluginId  owner;     ///< 注册者
    bool        used;      ///< 是否已被占用
};

/// 进程级插件注册表（受控的全局可变状态：函数内 static + 互斥量）
struct PluginRegistry {
    std::mutex      mutex;
    PluginEntry     plugins[XG_APP_MAX_PLUGINS];
    ExtensionSlot   slots[XG_EXTENSION_POINT_COUNT];
    uint32_t        pluginCount = 0u;
};

PluginRegistry& registry() {
    static PluginRegistry reg;
    return reg;
}

/// 查插件条目（**调用方须已持锁**）。
PluginEntry* findPlugin(PluginRegistry& reg, XgPluginId id) {
    for (uint32_t i = 0; i < XG_APP_MAX_PLUGINS; ++i) {
        if (reg.plugins[i].used && reg.plugins[i].id == id) {
            return &reg.plugins[i];
        }
    }
    return nullptr;
}

/// 登记插件（**调用方须已持锁**）；已登记则直接返回。
PluginEntry* registerPlugin(PluginRegistry& reg, XgPluginId id) {
    PluginEntry* existing = findPlugin(reg, id);
    if (existing != nullptr) {
        return existing;
    }
    for (uint32_t i = 0; i < XG_APP_MAX_PLUGINS; ++i) {
        if (!reg.plugins[i].used) {
            reg.plugins[i].id = id;
            reg.plugins[i].caps = 0u;
            reg.plugins[i].used = true;
            reg.pluginCount += 1u;
            return &reg.plugins[i];
        }
    }
    return nullptr;  /* 插件数超限 */
}

}  // namespace

XgStatus XgPlugin_RegisterExtension(XgPluginId plugin, XgExtensionPoint point, const void* impl,
                                    uint32_t implSize) {
    if (XgHandle_IsNull(plugin) || impl == nullptr || implSize == 0u) {
        return XG_BAD_PARAM;
    }
    if (static_cast<int32_t>(point) < 0 ||
        static_cast<int32_t>(point) >= static_cast<int32_t>(XG_EXTENSION_POINT_COUNT)) {
        return XG_UNSUPPORTED;
    }
    PluginRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    ExtensionSlot& slot = reg.slots[static_cast<int32_t>(point)];
    if (slot.used) {
        return XG_ALREADY_EXISTS;  /* 不允许隐式覆盖 */
    }
    if (registerPlugin(reg, plugin) == nullptr) {
        return XG_QUEUE_FULL;  /* 插件数超限：响亮失败 */
    }
    slot.impl = impl;
    slot.implSize = implSize;
    slot.owner = plugin;
    slot.used = true;
    return XG_OK;
}

XgStatus XgPlugin_AskExtension(XgExtensionPoint point, const void** impl, uint32_t* implSize) {
    if (impl == nullptr) {
        return XG_BAD_PARAM;
    }
    if (static_cast<int32_t>(point) < 0 ||
        static_cast<int32_t>(point) >= static_cast<int32_t>(XG_EXTENSION_POINT_COUNT)) {
        return XG_UNSUPPORTED;
    }
    PluginRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    const ExtensionSlot& slot = reg.slots[static_cast<int32_t>(point)];
    *impl = slot.used ? slot.impl : nullptr;  /* borrowed：禁止释放 */
    if (implSize != nullptr) {
        *implSize = slot.used ? slot.implSize : 0u;
    }
    return XG_OK;
}

XgStatus XgPlugin_RegisterCapability(XgPluginId plugin, uint32_t caps) {
    if (XgHandle_IsNull(plugin)) {
        return XG_BAD_PARAM;
    }
    if ((caps & kPluginReservedBits) != 0u) {
        return XG_BAD_PARAM;  /* 命中保留位 ⇒ 与平台能力位空间冲突 */
    }
    PluginRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    PluginEntry* entry = registerPlugin(reg, plugin);
    if (entry == nullptr) {
        return XG_QUEUE_FULL;
    }
    entry->caps |= (caps & kPluginUsableBits);  /* 登记 = 累加 */
    return XG_OK;
}

XgStatus XgPlugin_AskCapability(XgPluginId plugin, uint32_t* caps) {
    if (caps == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_IsNull(plugin)) {
        return XG_BAD_PARAM;
    }
    PluginRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    const PluginEntry* entry = findPlugin(reg, plugin);
    if (entry == nullptr) {
        return XG_NOT_FOUND;  /* 插件未登记 */
    }
    *caps = entry->caps;
    return XG_OK;
}

/* ── 层内操作（插件注册表的归属与撤销；声明见 App/Internal/PluginHost.h） ──── */

XgStatus XgI_Plugin_AskExtensionOwner(XgExtensionPoint point, XgPluginId* owner) {
    if (owner == nullptr) {
        return XG_BAD_PARAM;
    }
    if (static_cast<int32_t>(point) < 0 ||
        static_cast<int32_t>(point) >= static_cast<int32_t>(XG_EXTENSION_POINT_COUNT)) {
        return XG_UNSUPPORTED;
    }
    PluginRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    const ExtensionSlot& slot = reg.slots[static_cast<int32_t>(point)];
    if (!slot.used) {
        return XG_NOT_FOUND;  /* 该扩展点尚无实现 */
    }
    *owner = slot.owner;
    return XG_OK;
}

XgStatus XgI_Plugin_ReleasePlugin(XgPluginId plugin) {
    if (XgHandle_IsNull(plugin)) {
        return XG_BAD_PARAM;
    }
    PluginRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    /* 只释放**归属字段匹配**的槽位 ⇒ 绝不误伤别的插件的实现（归属是撤销的依据）。 */
    for (uint32_t i = 0u; i < static_cast<uint32_t>(XG_EXTENSION_POINT_COUNT); ++i) {
        ExtensionSlot& slot = reg.slots[i];
        if (slot.used && slot.owner == plugin) {
            slot.impl = nullptr;
            slot.implSize = 0u;
            slot.owner = XG_HANDLE_NULL;
            slot.used = false;
        }
    }
    /* 撤销能力位登记（未登记 ⇒ 无操作，仍返回成功）。 */
    PluginEntry* entry = findPlugin(reg, plugin);
    if (entry != nullptr) {
        entry->used = false;
        entry->caps = 0u;
        entry->id = XG_HANDLE_NULL;
        if (reg.pluginCount > 0u) {
            --reg.pluginCount;
        }
    }
    return XG_OK;
}
