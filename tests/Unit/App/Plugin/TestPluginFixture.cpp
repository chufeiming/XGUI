/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPluginFixture.cpp
 *  模块:   tests（单元测试） / app/plugin（插件加载器的测试夹具）
 *  职责:   插件夹具实现：导出冻结面的入口符号与可选元数据符号
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **一个源文件、六个变体**：变体差异（缺入口 / 坏 ABI 版本 / 缺能力位 /
 *      抢扩展点 / 坏指令集档位）用编译期宏 `XGUI_TEST_PLUGIN_VARIANT` 表达 ⇒
 *      六个动态库目标共用一份实现 ⇒ 变体之间**不会**互相漂移。
 *
 *      **夹具把与宿主的交互如实写进扩展实现体**：宿主分配器是否可用、宿主能力
 *      查询的答案、扩展点登记的状态码 ⇒ 测试从**公共面**读回这些结果 ⇒ 判据是
 *      "可观测的事实"，不是"夹具自己说它成功了"。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/pluginhost（扩展表布局）、app/plugin、app/pluginabi、
 *          core/diag、core/status、XGUI 伞头
 *  导出:   xg_plugin_entry_v1（唯一必需符号）、xg_plugin_abi_info_v1（可选元数据）
 *  不变量: 入口永不崩溃；入口返回值恒在 `XG_PLUGIN_REJECT_*` 值域内
 *  线程:   单线程（测试进程内顺序执行）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-PLUGIN 插件加载器测试夹具实现）
 *============================================================================*/
#include "TestPluginFixture.h"

/* ⚠ **只有编成动态库时才产出实现**：本文件位于 `tests/Unit/` 下 ⇒ 会被 Unit 的
 *   `GLOB_RECURSE` 收进**行为测试二进制**（同一份源码编两次）⇒ 若不圈起来，测试
 *   二进制里会多出一份 `xg_plugin_entry_v1` 定义（导出符号污染 ＋ 重复实现）。
 *   ⇒ 动态库目标定义 `XGUI_TEST_PLUGIN_AS_LIBRARY` ⇒ 只有它拿到真正的实现。
 *   （测试二进制里本文件是空 TU ⇒ 不产生任何符号。） */
#if defined(XGUI_TEST_PLUGIN_AS_LIBRARY)

#include "App/Internal/PluginHost.h"

#include <stdio.h>
#include <string.h>

#include "XGUI/App/Plugin.h"
#include "XGUI/App/PluginAbi.h"
#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Status.h"
#include "XGUI/XGUI.h"

#ifndef XGUI_TEST_PLUGIN_VARIANT
#  define XGUI_TEST_PLUGIN_VARIANT XG_TEST_PLUGIN_VARIANT_GOOD
#endif

/* ── 变体相关的常量（编译期） ─────────────────────────────────────────────── */

#if XGUI_TEST_PLUGIN_VARIANT == XG_TEST_PLUGIN_VARIANT_BAD_ABI
/// 坏 ABI 版本：主版本 + 1 ⇒ 对账判"主版本不同"（19 篇 §2.2）。
#  define XG_TEST_PLUGIN_ABI_VERSION (XGUI_ABI_VERSION + 0x00010000u)
#else
#  define XG_TEST_PLUGIN_ABI_VERSION XGUI_ABI_VERSION
#endif

#if XGUI_TEST_PLUGIN_VARIANT == XG_TEST_PLUGIN_VARIANT_BAD_ARCH
/// 坏指令集档位：EXTENDED 高于宿主的 BASELINE ⇒ 对账判"档位超档"。
#  define XG_TEST_PLUGIN_ARCH_LEVEL XG_ARCH_EXTENDED
#else
#  define XG_TEST_PLUGIN_ARCH_LEVEL XG_ARCH_PORTABLE
#endif

#if XGUI_TEST_PLUGIN_VARIANT == XG_TEST_PLUGIN_VARIANT_MISSING_CAPS
/// 所需能力位含宿主给不出的 bit 3 ⇒ 对账判"能力位缺失"。
#  define XG_TEST_PLUGIN_REQUIRED_CAPS 0x0000000Fu
#else
#  define XG_TEST_PLUGIN_REQUIRED_CAPS 0x00000007u
#endif

#if XGUI_TEST_PLUGIN_VARIANT == XG_TEST_PLUGIN_VARIANT_CONFLICT
#  define XG_TEST_PLUGIN_NAME "xgui-test-conflict"
#else
#  define XG_TEST_PLUGIN_NAME "xgui-test-plugin"
#endif

#if XGUI_TEST_PLUGIN_VARIANT != XG_TEST_PLUGIN_VARIANT_NO_ENTRY

namespace {

/// 夹具提供的扩展点：布局管理器（bit 5）。公共面里其余 5 个扩展点已被既有用例
/// 占用（扩展点槽位一旦占用不可替换），故夹具固定用最后一个。
constexpr uint32_t kFixtureExtensionBit = 1u << 5;

/// 夹具的扩展实现体（静态：宿主登记的是它的地址）。
XgTestPluginImpl gImpl = {XG_TEST_PLUGIN_IMPL_MAGIC, XGUI_TEST_PLUGIN_VARIANT, 0u, 0u};

/// 夹具的插件描述（入口交出它的地址）。
const XgPluginDesc gDesc = {
    static_cast<uint32_t>(XG_TEST_PLUGIN_ABI_VERSION),
    XG_TEST_PLUGIN_NAME,
    "1.0.0",
    "W-PLUGIN",
    static_cast<uint32_t>(XG_TEST_PLUGIN_REQUIRED_CAPS),
    kFixtureExtensionBit,
};

/// 日志用缓冲（静态：诊断记录要求文本的生命周期不短于本次调用）。
char gLogBuffer[128] = {0};

/// 把一个状态码写进日志文本（结构化日志不做格式化 ⇒ 这里自己拼十进制）。
void reportStatus(const XgHostApi* api, const char* tag, XgStatus status) {
    if (api == nullptr || api->log == nullptr) {
        return;
    }
    (void)snprintf(gLogBuffer, sizeof(gLogBuffer), "xgui-test-plugin: %s status=%d", tag,
                   static_cast<int>(status));
    api->log(XG_DIAG_INFO, gLogBuffer);
}

}  // namespace

extern "C" XGUI_TEST_PLUGIN_EXPORT int32_t xg_plugin_entry_v1(const XgPluginDesc** desc,
                                                              void* hostApi) {
    if (desc == nullptr || hostApi == nullptr) {
        return static_cast<int32_t>(XG_PLUGIN_REJECT_POLICY);
    }
    const XgHostApi* api = static_cast<const XgHostApi*>(hostApi);

    /* ── 扩展段自证：宿主是否提供了追加段（老宿主 ⇒ 插件只做基础动作） ── */
    const XgI_PluginHostApi* ext = static_cast<const XgI_PluginHostApi*>(hostApi);
    const bool hasExt = (api->size >= sizeof(XgI_PluginHostApi)) &&
                        (ext->extMagic == XG_APP_HOST_API_EXT_MAGIC) &&
                        (ext->extSize >= sizeof(XgI_PluginHostApi));

    /* ── ① 走一次宿主分配器（插件的内存必须经宿主注入分配器） ── */
    uint32_t allocOk = 0u;
    if (api->alloc != nullptr && api->release != nullptr) {
        void* buf = api->alloc(64u);
        if (buf != nullptr) {
            allocOk = 1u;
            memset(buf, 0x5A, 64u);
            api->release(buf);
        }
    }

    /* ── ② 走一次宿主能力查询（位号 0 = 宿主分配器） ── */
    int32_t capAnswer = 0;
    if (api->queryCap != nullptr) {
        capAnswer = api->queryCap(0u);
    }

    /* ── ③ 走一次宿主诊断通道 ── */
    if (api->log != nullptr) {
        api->log(XG_DIAG_INFO, "xgui-test-plugin: entry");
    }

    /* ── ④ 登记扩展点（**经宿主提供的回调**：公共面没有"插件自登记"的通路） ── */
    gImpl.magic = XG_TEST_PLUGIN_IMPL_MAGIC;
    gImpl.variant = XGUI_TEST_PLUGIN_VARIANT;
    gImpl.capAnswer = static_cast<uint32_t>(capAnswer);
    gImpl.allocOk = allocOk;
    XgStatus regStatus = XG_UNSUPPORTED;
    if (hasExt && ext->registerExtension != nullptr) {
        regStatus = ext->registerExtension(ext->pluginId, XG_EXTENSION_POINT_LAYOUT_MGR,
                                           &gImpl, static_cast<uint32_t>(sizeof(gImpl)));
    }
    reportStatus(api, "ext register", regStatus);

    /* ── ⑤ 交出描述 ── */
    *desc = &gDesc;
    return 0;
}

#endif  /* 变体：缺唯一必需符号 */

extern "C" XGUI_TEST_PLUGIN_EXPORT const XgPluginAbiInfo xg_plugin_abi_info_v1 = {
    static_cast<uint32_t>(sizeof(XgPluginAbiInfo)),
    static_cast<uint32_t>(XG_TEST_PLUGIN_ABI_VERSION),
    static_cast<uint32_t>(XG_TEST_PLUGIN_ARCH_LEVEL),
    0u,
};

#endif  /* XGUI_TEST_PLUGIN_AS_LIBRARY */
