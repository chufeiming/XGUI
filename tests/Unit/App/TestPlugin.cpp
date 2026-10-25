/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPlugin.cpp
 *  模块:   tests（单元测试） / app/plugin（插件宿主与扩展点）
 *  职责:   App/Plugin.h 4 个导出的正常/错误/冲突/保留位路径断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **扩展点槽位是进程级且不可撤销**（公共冻结面没有"注销扩展"的导出）⇒
 *      每个用例占用**互不相同**的扩展点，避免用例之间互相污染。
 *
 *      **插件标识由宿主分配**（公共头注记）：本文件用 `XgHandle_Make` 造不透明
 *      令牌，验证"首次写入即登记、只读查询对未登记 id 返回 XG_NOT_FOUND"。
 *
 *      **负例为何非空转**：每个负例都配同入口同形状的正例，并断言
 *      ① 正例确实改变了状态（槽位被占、能力位被记下），② 负例**没有**改变状态。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、app/plugin、app/internal/pluginhost
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：插件宿主测试）
 *      2026-10-25  rev2  增**层内撤销路径**与**扩展点归属查询**的判据（批次 9c：
 *                      加载器的回滚与卸载依赖它们 ⇒ 归属/撤销必须可测）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "App/Internal/PluginHost.h"

#include "XGUI/App/Plugin.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

namespace {

/// 插件标识（宿主分配的不透明令牌）。
XgPluginId pluginId(uint32_t token) {
    return XgHandle_Make(token, 1u, 0u);
}

/// 假扩展实现（内容不重要，只要指针可区分）。
int gExtensionPayloadA = 1;
int gExtensionPayloadB = 2;

}  // namespace

XG_TEST(AppPlugin, RegisterExtensionOk) {
    const XgPluginId id = pluginId(101u);
    const void* impl = &gExtensionPayloadA;
    uint32_t size = sizeof(gExtensionPayloadA);
    CHECK_EQ(XgPlugin_RegisterExtension(id, XG_EXTENSION_POINT_PLATFORM, impl, size), XG_OK);
    /* 正例：真的能查回来 */
    const void* found = nullptr;
    uint32_t foundSize = 0u;
    CHECK_EQ(XgPlugin_AskExtension(XG_EXTENSION_POINT_PLATFORM, &found, &foundSize), XG_OK);
    CHECK(found == impl);
    CHECK_EQ(foundSize, sizeof(gExtensionPayloadA));
}

XG_TEST(AppPlugin, RegisterExtensionConflict) {
    const XgPluginId id = pluginId(102u);
    const void* first = &gExtensionPayloadA;
    const void* second = &gExtensionPayloadB;
    CHECK_EQ(XgPlugin_RegisterExtension(id, XG_EXTENSION_POINT_TEXT_SHAPING, first,
                                        sizeof(gExtensionPayloadA)),
             XG_OK);
    /* 负例：同一扩展点再注册 ⇒ 冲突（不允许隐式覆盖） */
    CHECK_EQ(XgPlugin_RegisterExtension(id, XG_EXTENSION_POINT_TEXT_SHAPING, second,
                                        sizeof(gExtensionPayloadB)),
             XG_ALREADY_EXISTS);
    /* 正例对照：槽位仍指向**第一个**实现（没被顶掉） */
    const void* found = nullptr;
    CHECK_EQ(XgPlugin_AskExtension(XG_EXTENSION_POINT_TEXT_SHAPING, &found, nullptr), XG_OK);
    CHECK(found == first);
}

XG_TEST(AppPlugin, RegisterExtensionBadPoint) {
    const XgPluginId id = pluginId(103u);
    const void* impl = &gExtensionPayloadA;
    /* 负例：扩展点号越界 ⇒ XG_UNSUPPORTED */
    CHECK_EQ(XgPlugin_RegisterExtension(id, XG_EXTENSION_POINT_COUNT, impl,
                                        sizeof(gExtensionPayloadA)),
             XG_UNSUPPORTED);
    /* 正例对照：合法扩展点可注册 */
    CHECK_EQ(XgPlugin_RegisterExtension(id, XG_EXTENSION_POINT_IMAGE_DECODER, impl,
                                        sizeof(gExtensionPayloadA)),
             XG_OK);
    const void* found = nullptr;
    CHECK_EQ(XgPlugin_AskExtension(XG_EXTENSION_POINT_IMAGE_DECODER, &found, nullptr), XG_OK);
    CHECK(found == impl);
}

XG_TEST(AppPlugin, RegisterExtensionNullImpl) {
    const XgPluginId id = pluginId(104u);
    /* 负例：空实现 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgPlugin_RegisterExtension(id, XG_EXTENSION_POINT_THEME, nullptr, 4u), XG_BAD_PARAM);
    /* 负例：零长度实现 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgPlugin_RegisterExtension(id, XG_EXTENSION_POINT_THEME, &gExtensionPayloadA, 0u),
             XG_BAD_PARAM);
    /* 负例：空插件标识 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgPlugin_RegisterExtension(XG_HANDLE_NULL, XG_EXTENSION_POINT_THEME,
                                        &gExtensionPayloadA, sizeof(gExtensionPayloadA)),
             XG_BAD_PARAM);
    /* 正例对照：合法参数可注册 */
    CHECK_EQ(XgPlugin_RegisterExtension(id, XG_EXTENSION_POINT_THEME, &gExtensionPayloadA,
                                        sizeof(gExtensionPayloadA)),
             XG_OK);
}

XG_TEST(AppPlugin, AskExtensionEmptySlot) {
    const void* found = reinterpret_cast<const void*>(0x1);
    uint32_t size = 7u;
    /* 无人注册的扩展点 ⇒ XG_OK 且实现指针为 NULL */
    CHECK_EQ(XgPlugin_AskExtension(XG_EXTENSION_POINT_A11Y_BRIDGE, &found, &size), XG_OK);
    CHECK(found == nullptr);
    CHECK_EQ(size, 0u);
    /* 负例：出参为空 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgPlugin_AskExtension(XG_EXTENSION_POINT_A11Y_BRIDGE, nullptr, nullptr),
             XG_BAD_PARAM);
    /* 负例：扩展点号越界 ⇒ XG_UNSUPPORTED */
    const void* any = nullptr;
    CHECK_EQ(XgPlugin_AskExtension(XG_EXTENSION_POINT_COUNT, &any, nullptr),
             XG_UNSUPPORTED);
}

XG_TEST(AppPlugin, CapabilityRoundTrip) {
    const XgPluginId id = pluginId(105u);
    uint32_t caps = 0u;
    /* 负例：未登记的插件 ⇒ XG_NOT_FOUND */
    CHECK_EQ(XgPlugin_AskCapability(id, &caps), XG_NOT_FOUND);
    /* 正例：登记后能查回来 */
    CHECK_EQ(XgPlugin_RegisterCapability(id, 0x0000000Fu), XG_OK);
    CHECK_EQ(XgPlugin_AskCapability(id, &caps), XG_OK);
    CHECK_EQ(caps, 0x0000000Fu);
    /* 再登记一个位 ⇒ 累加 */
    CHECK_EQ(XgPlugin_RegisterCapability(id, 0x00000100u), XG_OK);
    CHECK_EQ(XgPlugin_AskCapability(id, &caps), XG_OK);
    CHECK_EQ(caps, 0x0000010Fu);
}

XG_TEST(AppPlugin, CapabilityReservedBitsRejected) {
    const XgPluginId id = pluginId(106u);
    /* 负例：命中保留位（bits 16..31）⇒ XG_BAD_PARAM */
    CHECK_EQ(XgPlugin_RegisterCapability(id, 0x00010000u), XG_BAD_PARAM);
    /* 负例：未登记 ⇒ XG_NOT_FOUND（说明上一步确实没写进去） */
    uint32_t caps = 0xFFFFFFFFu;
    CHECK_EQ(XgPlugin_AskCapability(id, &caps), XG_NOT_FOUND);
    /* 正例：只用可用位 ⇒ 登记成功 */
    CHECK_EQ(XgPlugin_RegisterCapability(id, 0x0000FFFFu), XG_OK);
    CHECK_EQ(XgPlugin_AskCapability(id, &caps), XG_OK);
    CHECK_EQ(caps, 0x0000FFFFu);
}

XG_TEST(AppPlugin, CapabilityNullPluginRejected) {
    uint32_t caps = 0u;
    /* 负例：空插件标识 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgPlugin_RegisterCapability(XG_HANDLE_NULL, 0x1u), XG_BAD_PARAM);
    CHECK_EQ(XgPlugin_AskCapability(XG_HANDLE_NULL, &caps), XG_BAD_PARAM);
    /* 负例：空出参 ⇒ XG_BAD_PARAM */
    const XgPluginId id = pluginId(107u);
    CHECK_EQ(XgPlugin_RegisterCapability(id, 0x2u), XG_OK);
    CHECK_EQ(XgPlugin_AskCapability(id, nullptr), XG_BAD_PARAM);
    /* 正例对照：合法查询 */
    CHECK_EQ(XgPlugin_AskCapability(id, &caps), XG_OK);
    CHECK_EQ(caps, 0x2u);
}

XG_TEST(AppPlugin, ExtensionOwnerAndRelease) {
    /* 本用例用**布局管理器**扩展点（其余 5 个槽位已被上面的用例永久占用），
     * 且用完即撤销 ⇒ 不影响别的用例（插件加载器的夹具也用它）。 */
    const XgPluginId id = pluginId(108u);
    const void* impl = &gExtensionPayloadA;
    /* 正例：登记后能查到归属 */
    CHECK_EQ(XgPlugin_RegisterExtension(id, XG_EXTENSION_POINT_LAYOUT_MGR, impl,
                                        sizeof(gExtensionPayloadA)),
             XG_OK);
    XgPluginId owner = XG_HANDLE_NULL;
    CHECK_EQ(XgI_Plugin_AskExtensionOwner(XG_EXTENSION_POINT_LAYOUT_MGR, &owner), XG_OK);
    CHECK(owner == id);
    /* 负例：出参为空 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgI_Plugin_AskExtensionOwner(XG_EXTENSION_POINT_LAYOUT_MGR, nullptr), XG_BAD_PARAM);
    /* 负例：扩展点号越界 ⇒ XG_UNSUPPORTED */
    XgPluginId owner2 = XG_HANDLE_NULL;
    CHECK_EQ(XgI_Plugin_AskExtensionOwner(XG_EXTENSION_POINT_COUNT, &owner2), XG_UNSUPPORTED);
    /* 撤销 ⇒ 槽位释放、能力登记撤销（卸载与加载失败回滚共用这条路径） */
    CHECK_EQ(XgI_Plugin_ReleasePlugin(id), XG_OK);
    const void* found = reinterpret_cast<const void*>(0x1);
    CHECK_EQ(XgPlugin_AskExtension(XG_EXTENSION_POINT_LAYOUT_MGR, &found, nullptr), XG_OK);
    CHECK(found == nullptr);
    uint32_t caps = 0u;
    CHECK_EQ(XgPlugin_AskCapability(id, &caps), XG_NOT_FOUND);
    /* 撤销后槽位没有归属了 */
    CHECK_EQ(XgI_Plugin_AskExtensionOwner(XG_EXTENSION_POINT_LAYOUT_MGR, &owner),
             XG_NOT_FOUND);
    /* 负例：空插件标识 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgI_Plugin_ReleasePlugin(XG_HANDLE_NULL), XG_BAD_PARAM);
    /* 正例对照：撤销后同一扩展点可以重新登记（槽位确实被释放了） */
    const XgPluginId id2 = pluginId(109u);
    CHECK_EQ(XgPlugin_RegisterExtension(id2, XG_EXTENSION_POINT_LAYOUT_MGR, impl,
                                        sizeof(gExtensionPayloadA)),
             XG_OK);
    CHECK_EQ(XgI_Plugin_ReleasePlugin(id2), XG_OK);
}
