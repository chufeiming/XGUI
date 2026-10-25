/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PluginHost.cpp
 *  模块:   app（L9 应用与扩展） / internal（宿主侧的插件 ABI 接线）
 *  职责:   宿主能力位、宿主 API 表（函数指针表）与插件标识铸造的实现
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **插件的内存一律经宿主注入分配器**：`XgI_PluginHost_Alloc/Release` 直接
 *      转调 `XgMem_Alloc/XgMem_Free` ⇒ 插件**没有旁路**（宿主注入了内存池时，
 *      插件的分配也进同一个池）。这是"分配器可注入"契约在插件面上的兑现点，
 *      也是"宿主池无旁路"这条纪律能被测试读数证明的抓手。
 *
 *      **诊断与能力查询同样走宿主通道**：log ⇒ `XgDiag_Emit`（结构化、非格式化）；
 *      queryCap ⇒ 查宿主能力位掩码 ⇒ **只报真有的**（谎报会放行跑不动的插件）。
 *
 *      **静态可变状态只有两处**（按 01 篇的例外登记）：宿主能力位掩码与插件
 *      标识的槽位序号 ⇒ 二者都只增/只由宿主单线程写 ⇒ 用原子量兜住可见性。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/{pluginhost,apptypes}、core/{mem,diag,handle}、XGUI 伞头
 *  导出:   XgI_PluginHost_SetCaps/AskCaps/AllocPluginId/Alloc/Release/Log/
 *          QueryCap/BuildApi
 *  不变量: 宿主 API 的 alloc/release 恒走注入分配器；插件 id 恒非空且槽位落在高段
 *          隔离区；queryCap 对非法位号返回 -1
 *  线程:   thread-affine（宿主接线位；能力位与 id 序号用原子量保证可见性）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-PLUGIN 层内插件宿主接线实现）
 *============================================================================*/
#include "App/Internal/PluginHost.h"

#include <atomic>

#include "App/Internal/AppTypes.h"

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/XGUI.h"

namespace {

/* ── 静态可变状态（例外登记：宿主接线位，进程级） ────────────────────────── */

/// 宿主当前提供的能力位掩码（只报真有的；宿主单线程写，读侧用原子保证可见性）。
std::atomic<uint32_t> gHostCaps{XG_APP_HOST_CAPS_DEFAULT};

/// 插件标识的槽位序号（单调递增 ⇒ 标识不复用 ⇒ 无 ABA 风险）。
std::atomic<uint32_t> gPluginSlotSeq{1u};

/// 插件槽位序号达到上限时的保护值（超出即拒绝再分配）。
constexpr uint32_t kPluginSlotSeqMax = 0x0000FFFFu;

}  // namespace

void XgI_PluginHost_SetCaps(uint32_t caps) {
    gHostCaps.store(caps & XG_APP_HOST_CAPS_DEFAULT, std::memory_order_release);
}

uint32_t XgI_PluginHost_AskCaps(void) {
    return gHostCaps.load(std::memory_order_acquire);
}

XgPluginId XgI_PluginHost_AllocPluginId(void) {
    const uint32_t seq = gPluginSlotSeq.fetch_add(1u, std::memory_order_relaxed);
    if (seq > kPluginSlotSeqMax) {
        return XG_HANDLE_NULL;  /* 槽位序号耗尽 ⇒ 响亮失败（空标识） */
    }
    /* 槽位取高段基址 ⇒ 与同层的应用实例表槽位空间不相交（不产生"假命中"）。 */
    const uint32_t slot = XG_APP_PLUGIN_SLOT_BASE + seq;
    return XgHandle_Make(slot, static_cast<uint8_t>(1u), XG_APP_PARTITION);
}

void* XgI_PluginHost_Alloc(size_t size) {
    void* out = nullptr;
    if (XgMem_Alloc(size, &out) != XG_OK) {
        return nullptr;
    }
    return out;
}

void XgI_PluginHost_Release(void* ptr) {
    XgMem_Free(ptr);
}

void XgI_PluginHost_Log(int32_t level, const char* msg) {
    if (msg == nullptr) {
        return;
    }
    int32_t lv = level;
    if (lv < static_cast<int32_t>(XG_DIAG_TRACE) || lv > static_cast<int32_t>(XG_DIAG_FATAL)) {
        lv = static_cast<int32_t>(XG_DIAG_INFO);  /* 插件给了越界等级 ⇒ 归一，不猜 */
    }
    XgDiag_Emit(static_cast<XgDiagLevel>(lv), XG_OK, msg, __FILE__, __LINE__);
}

int32_t XgI_PluginHost_QueryCap(uint32_t capId) {
    if (capId >= 32u) {
        return -1;  /* 位号越界 ⇒ 非法（不猜） */
    }
    const uint32_t mask = XgI_PluginHost_AskCaps();
    const uint32_t bit = 1u << capId;
    return (mask & bit) != 0u ? 1 : 0;
}

XgStatus XgI_PluginHost_BuildApi(XgI_PluginHostApi* out, uint32_t hostAbiVersion,
                                  XgPluginId pluginId) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->base.size = static_cast<uint32_t>(sizeof(XgI_PluginHostApi));
    out->base.abiVersion = hostAbiVersion;
    out->base.alloc = &XgI_PluginHost_Alloc;
    out->base.release = &XgI_PluginHost_Release;
    out->base.log = &XgI_PluginHost_Log;
    out->base.queryCap = &XgI_PluginHost_QueryCap;
    out->extMagic = XG_APP_HOST_API_EXT_MAGIC;
    out->extSize = static_cast<uint32_t>(sizeof(XgI_PluginHostApi));
    out->pluginId = pluginId;
    out->hostCaps = XgI_PluginHost_AskCaps();
    out->registerExtension = &XgPlugin_RegisterExtension;
    return XG_OK;
}
