/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPluginLoader.cpp
 *  模块:   tests（单元测试） / app/plugin（插件的运行期加载器）
 *  职责:   真加载动态库的判据：成功路径、ABI 对账、能力协商、冲突、回滚、卸载
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **测的是"从磁盘加载动态库"，不是"注册表能不能登记"**：夹具是**真的 SHARED
 *      库**（构建树里的 .so），测试用**绝对路径**加载它 ⇒ 走的是 `dlopen` →
 *      取符号 → 对账 → 入口 → 登记 的完整链路。任何一环没接上，这条用例都会红。
 *
 *      **每个用例都自清理**：扩展点槽位是进程级且**不可替换**（公共面契约）⇒
 *      本文件统一用**布局管理器**扩展点（其余 5 个已被既有用例占用），且每个
 *      用例结束时**卸载**插件把它释放掉 ⇒ 用例之间互不污染（顺序无关）。
 *
 *      **判据可归因**：加载器自身**不分配堆内存**（已加载表是定长静态表）⇒
 *      `XgMem_Stats` 的计数增量**只可能来自插件**⇒ "宿主分配器被真正使用"
 *      这条判据因此是精确的（增量恰为 1 次分配 ＋ 1 次释放），不是"总量变了"。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、app/internal/{pluginloader,
 *          pluginhost}、app/plugin、app/pluginabi、core/{diag,mem}、测试夹具头
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-PLUGIN 插件运行期加载器测试）
 *============================================================================*/
#include "TestPluginFixture.h"

#include "App/Internal/PluginHost.h"
#include "App/Internal/PluginLoader.h"

#include <cstdio>
#include <cstring>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/App/Plugin.h"
#include "XGUI/App/PluginAbi.h"
#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/XGUI.h"

namespace {

/// 夹具使用的扩展点：布局管理器（公共面其余 5 个槽位已被既有用例占用）。
constexpr XgExtensionPoint kFixturePoint = XG_EXTENSION_POINT_LAYOUT_MGR;

/// "不是动态库"的临时文件名（用于"路径存在但不是库"这条路径）。
constexpr const char* kNotALibraryFile = "xgui_plugin_not_a_library.txt";

/// 诊断捕获（插件的日志经宿主诊断通道到这里 ⇒ 可观测插件侧拿到的状态码）。
struct DiagCapture {
    char    text[2048];
    size_t  len;
    int32_t count;
};

/// 诊断回调（把消息抄进捕获缓冲）。
void diagHandler(const XgDiagRecord* record, void* user) {
    DiagCapture* capture = static_cast<DiagCapture*>(user);
    if (capture == nullptr || record == nullptr || record->message == nullptr) {
        return;
    }
    const size_t msgLen = strlen(record->message);
    if (capture->len + 1u < sizeof(capture->text)) {
        memcpy(capture->text + capture->len, record->message, msgLen);
        capture->len += msgLen;
        capture->text[capture->len] = '\0';
    }
    ++capture->count;
}

/// 捕获里是否含某段文本。
bool captureHas(const DiagCapture* capture, const char* needle) {
    if (capture == nullptr || needle == nullptr) {
        return false;
    }
    return strstr(capture->text, needle) != nullptr;
}

/// 扩展点槽位当前是否为空（用例开头断言 ⇒ 前一个用例没清理干净会立刻报红）。
bool fixtureSlotFree() {
    const void* impl = nullptr;
    if (XgPlugin_AskExtension(kFixturePoint, &impl, nullptr) != XG_OK) {
        return false;
    }
    return impl == nullptr;
}

/// 写一个"不是动态库"的临时文件。
bool writeNotALibrary() {
    FILE* fp = std::fopen(kNotALibraryFile, "wb");
    if (fp == nullptr) {
        return false;
    }
    const char* text = "this is not a dynamic library\n";
    const size_t len = strlen(text);
    const size_t written = std::fwrite(text, 1u, len, fp);
    std::fclose(fp);
    return written == len;
}

}  // namespace

XG_TEST(PluginLoader, LoadGoodPluginFromDisk) {
    CHECK(fixtureSlotFree());
    const uint32_t before = XgI_PluginLoader_AskLoadedCount();

    XgI_PluginLoadResult res;
    memset(&res, 0, sizeof(res));
    CHECK_EQ(XgI_PluginLoader_Load(XGUI_TEST_PLUGIN_GOOD_PATH, &res), XG_OK);
    /* 宿主确实写了结果结构（不是调用方留下的残留） */
    CHECK_EQ(res.structSize, sizeof(XgI_PluginLoadResult));
    CHECK_EQ(res.rejectReason, 0u);
    CHECK(res.pluginId != XG_HANDLE_NULL);
    CHECK_EQ(XgI_PluginLoader_AskLoadedCount(), before + 1u);

    /* 扩展点可查：槽位里就是**本插件**的实现 */
    const void* impl = nullptr;
    uint32_t implSize = 0u;
    CHECK_EQ(XgPlugin_AskExtension(kFixturePoint, &impl, &implSize), XG_OK);
    CHECK(impl != nullptr);
    CHECK_EQ(implSize, sizeof(XgTestPluginImpl));
    if (impl != nullptr) {
        const XgTestPluginImpl* rec = static_cast<const XgTestPluginImpl*>(impl);
        CHECK_EQ(rec->magic, XG_TEST_PLUGIN_IMPL_MAGIC);
        CHECK_EQ(rec->variant, XG_TEST_PLUGIN_VARIANT_GOOD);
        CHECK_EQ(rec->allocOk, 1u);   /* 插件的内存经宿主分配器拿到了 */
        CHECK_EQ(rec->capAnswer, 1);  /* 宿主能力查询：位号 0 = 宿主提供 */
    }

    /* 能力位可查（公共面） */
    uint32_t caps = 0u;
    CHECK_EQ(XgPlugin_AskCapability(res.pluginId, &caps), XG_OK);
    CHECK_EQ(caps, 1u << 5);

    /* 描述正确（插件交出来的原样） */
    const XgPluginDesc* desc = nullptr;
    CHECK_EQ(XgI_PluginLoader_AskDesc(res.pluginId, &desc), XG_OK);
    if (desc != nullptr) {
        CHECK_EQ(desc->abiVersion, XGUI_ABI_VERSION);
        CHECK(strcmp(desc->name, "xgui-test-plugin") == 0);
        CHECK(strcmp(desc->version, "1.0.0") == 0);
        CHECK_EQ(desc->requiredCaps, 0x00000007u);
        CHECK_EQ(desc->providedCaps, 1u << 5);
    }

    /* 卸载：扩展点释放、能力登记撤销、已加载表回退 */
    CHECK_EQ(XgI_PluginLoader_Unload(res.pluginId), XG_OK);
    CHECK(fixtureSlotFree());
    CHECK_EQ(XgPlugin_AskCapability(res.pluginId, &caps), XG_NOT_FOUND);
    CHECK_EQ(XgI_PluginLoader_AskLoadedCount(), before);
    /* 二次卸载 ⇒ XG_NOT_FOUND（不是"再卸一遍也成功"） */
    CHECK_EQ(XgI_PluginLoader_Unload(res.pluginId), XG_NOT_FOUND);
}

XG_TEST(PluginLoader, PluginMemoryGoesThroughHostAllocator) {
    CHECK(fixtureSlotFree());
    XgMemStats before;
    XgMemStats after;
    CHECK_EQ(XgMem_Stats(&before), XG_OK);

    XgI_PluginLoadResult res;
    memset(&res, 0, sizeof(res));
    CHECK_EQ(XgI_PluginLoader_Load(XGUI_TEST_PLUGIN_GOOD_PATH, &res), XG_OK);

    CHECK_EQ(XgMem_Stats(&after), XG_OK);
    /* 插件恰好申请并释放了一次 64 字节 ⇒ 增量恰为 1 次分配 ＋ 1 次释放，
       且存活字节回到原值（**没有绕过注入直接 malloc**：那样计数根本不会动）。 */
    CHECK_EQ(after.allocCount - before.allocCount, 1);
    CHECK_EQ(after.freeCount - before.freeCount, 1);
    CHECK_EQ(after.liveBytes - before.liveBytes, 0);

    CHECK_EQ(XgI_PluginLoader_Unload(res.pluginId), XG_OK);
    CHECK(fixtureSlotFree());
}

XG_TEST(PluginLoader, RejectAbiMajorMismatch) {
    CHECK(fixtureSlotFree());
    const uint32_t before = XgI_PluginLoader_AskLoadedCount();

    XgI_PluginLoadResult res;
    memset(&res, 0, sizeof(res));
    CHECK(XgI_PluginLoader_Load(XGUI_TEST_PLUGIN_BADABI_PATH, &res) != XG_OK);
    CHECK_EQ(res.phase, XG_APP_PLUGIN_PHASE_ABI);
    CHECK_EQ(res.rejectReason, XG_PLUGIN_REJECT_VERSION_INCOMPATIBLE);
    CHECK_EQ(res.pluginAbiVersion, XGUI_ABI_VERSION + 0x00010000u);
    CHECK(res.reason[0] != '\0');  /* 原因可诊断（非空文本） */
    /* 插件代码**根本没被执行** ⇒ 没有登记任何东西 */
    CHECK_EQ(XgI_PluginLoader_AskLoadedCount(), before);
    CHECK(fixtureSlotFree());
}

XG_TEST(PluginLoader, RejectUnsupportedArchLevel) {
    CHECK(fixtureSlotFree());
    const uint32_t before = XgI_PluginLoader_AskLoadedCount();

    XgI_PluginLoadResult res;
    memset(&res, 0, sizeof(res));
    CHECK(XgI_PluginLoader_Load(XGUI_TEST_PLUGIN_BADARCH_PATH, &res) != XG_OK);
    CHECK_EQ(res.phase, XG_APP_PLUGIN_PHASE_ABI);
    CHECK_EQ(res.rejectReason, XG_PLUGIN_REJECT_ARCH_UNSUPPORTED);
    CHECK_EQ(res.archLevel, XG_ARCH_EXTENDED);
    CHECK_EQ(XgI_PluginLoader_AskLoadedCount(), before);
    CHECK(fixtureSlotFree());
}

XG_TEST(PluginLoader, RejectMissingEntrySymbol) {
    CHECK(fixtureSlotFree());
    const uint32_t before = XgI_PluginLoader_AskLoadedCount();

    XgI_PluginLoadResult res;
    memset(&res, 0, sizeof(res));
    CHECK(XgI_PluginLoader_Load(XGUI_TEST_PLUGIN_NOENTRY_PATH, &res) != XG_OK);
    CHECK_EQ(res.phase, XG_APP_PLUGIN_PHASE_SYMBOL);
    CHECK_EQ(res.rejectReason, XG_PLUGIN_REJECT_SYMBOL_MISSING);
    CHECK_EQ(res.status, static_cast<uint32_t>(XG_NOT_FOUND));
    CHECK_EQ(XgI_PluginLoader_AskLoadedCount(), before);
    CHECK(fixtureSlotFree());
}

XG_TEST(PluginLoader, RejectMissingCapabilityAndRollback) {
    CHECK(fixtureSlotFree());
    const uint32_t before = XgI_PluginLoader_AskLoadedCount();

    XgI_PluginLoadResult res;
    memset(&res, 0, sizeof(res));
    CHECK(XgI_PluginLoader_Load(XGUI_TEST_PLUGIN_MISSINGCAPS_PATH, &res) != XG_OK);
    CHECK_EQ(res.phase, XG_APP_PLUGIN_PHASE_ABI);
    CHECK_EQ(res.rejectReason, XG_PLUGIN_REJECT_CAPABILITY_MISSING);
    CHECK_EQ(res.requiredCaps, 0x0000000Fu);
    CHECK_EQ(res.missingCaps, 0x00000008u);
    /* **回滚**：该插件在入口里已经登记了扩展点 ⇒ 拒绝后必须撤销 ⇒ 槽位是空的
       （半写状态就是"槽位里留着一个已被拒绝插件的实现"）。 */
    CHECK(fixtureSlotFree());
    CHECK_EQ(XgI_PluginLoader_AskLoadedCount(), before);
    uint32_t caps = 0u;
    CHECK_EQ(XgPlugin_AskCapability(res.pluginId, &caps), XG_NOT_FOUND);
}

XG_TEST(PluginLoader, RejectUnopenablePath) {
    const uint32_t before = XgI_PluginLoader_AskLoadedCount();

    XgI_PluginLoadResult res;
    memset(&res, 0, sizeof(res));
    /* 负例 1：路径不存在 */
    CHECK(XgI_PluginLoader_Load("xgui_no_such_plugin_library.so", &res) != XG_OK);
    CHECK_EQ(res.phase, XG_APP_PLUGIN_PHASE_OPEN);
    CHECK_EQ(res.status, static_cast<uint32_t>(XG_APP_IO_OPEN_FAILED));

    /* 负例 2：路径存在但不是动态库（临时文件；工作目录不可写时改用目录本身） */
    const bool wrote = writeNotALibrary();
    const char* notALib = wrote ? kNotALibraryFile : ".";
    memset(&res, 0, sizeof(res));
    CHECK(XgI_PluginLoader_Load(notALib, &res) != XG_OK);
    CHECK_EQ(res.phase, XG_APP_PLUGIN_PHASE_OPEN);
    CHECK_EQ(XgI_PluginLoader_AskLoadedCount(), before);
    std::remove(kNotALibraryFile);

    /* 正例对照：合法路径仍然能加载（⇒ 拒绝不是"一律拒绝"） */
    CHECK_EQ(XgI_PluginLoader_Load(XGUI_TEST_PLUGIN_GOOD_PATH, &res), XG_OK);
    CHECK_EQ(XgI_PluginLoader_Unload(res.pluginId), XG_OK);
    CHECK(fixtureSlotFree());
}

XG_TEST(PluginLoader, RejectExtensionConflictKeepsFirstImpl) {
    CHECK(fixtureSlotFree());
    XgI_PluginLoadResult first;
    memset(&first, 0, sizeof(first));
    CHECK_EQ(XgI_PluginLoader_Load(XGUI_TEST_PLUGIN_GOOD_PATH, &first), XG_OK);

    const void* implBefore = nullptr;
    CHECK_EQ(XgPlugin_AskExtension(kFixturePoint, &implBefore, nullptr), XG_OK);
    CHECK(implBefore != nullptr);

    /* 第二个插件抢同一个扩展点 ⇒ 插件侧拿到 XG_ALREADY_EXISTS（宿主据此拒绝） */
    DiagCapture capture;
    memset(&capture, 0, sizeof(capture));
    XgI_PluginLoadResult second;
    memset(&second, 0, sizeof(second));
    CHECK_EQ(XgDiag_SetHandler(diagHandler, &capture), XG_OK);
    const XgStatus secondStatus = XgI_PluginLoader_Load(XGUI_TEST_PLUGIN_CONFLICT_PATH, &second);
    CHECK_EQ(XgDiag_SetHandler(nullptr, nullptr), XG_OK);
    CHECK(secondStatus != XG_OK);
    CHECK_EQ(second.phase, XG_APP_PLUGIN_PHASE_REGISTER);
    CHECK_EQ(second.status, static_cast<uint32_t>(XG_ALREADY_EXISTS));

    /* 插件侧拿到的**确实是** XG_ALREADY_EXISTS（诊断通道里能看到状态码） */
    char expect[64];
    (void)std::snprintf(expect, sizeof(expect), "ext register status=%d",
                        static_cast<int>(XG_ALREADY_EXISTS));
    CHECK(captureHas(&capture, expect));

    /* 第一个实现**没有被覆盖**（公共头契约：不允许隐式覆盖） */
    const void* implAfter = nullptr;
    CHECK_EQ(XgPlugin_AskExtension(kFixturePoint, &implAfter, nullptr), XG_OK);
    CHECK(implAfter == implBefore);
    /* 被拒的插件没有进已加载表 */
    CHECK_EQ(XgI_PluginLoader_AskLoadedCount(), 1u);

    CHECK_EQ(XgI_PluginLoader_Unload(first.pluginId), XG_OK);
    CHECK(fixtureSlotFree());
}

XG_TEST(PluginLoader, HostCapabilityQueryAnswersTruthfully) {
    /* 默认掩码里含位号 0（分配器）与位号 1（诊断），不含位号 3 */
    CHECK_EQ(XgI_PluginHost_QueryCap(0), 1);
    CHECK_EQ(XgI_PluginHost_QueryCap(1), 1);
    CHECK_EQ(XgI_PluginHost_QueryCap(3), 0);
    CHECK_EQ(XgI_PluginHost_QueryCap(64), -1);  /* 位号越界 ⇒ 非法（不猜） */
    /* 改掩码 ⇒ 答案随之改变（能力位与行为必须一致） */
    const uint32_t saved = XgI_PluginHost_AskCaps();
    XgI_PluginHost_SetCaps(XG_APP_HOST_CAP_LOG);
    CHECK_EQ(XgI_PluginHost_QueryCap(0), 0);
    CHECK_EQ(XgI_PluginHost_QueryCap(1), 1);
    XgI_PluginHost_SetCaps(saved);
    CHECK_EQ(XgI_PluginHost_QueryCap(0), 1);
}

XG_TEST(PluginLoader, RejectBadParameters) {
    XgI_PluginLoadResult res;
    memset(&res, 0, sizeof(res));
    CHECK_EQ(XgI_PluginLoader_Load(nullptr, &res), XG_BAD_PARAM);
    CHECK_EQ(XgI_PluginLoader_Load(XGUI_TEST_PLUGIN_GOOD_PATH, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgI_PluginLoader_Unload(XG_HANDLE_NULL), XG_BAD_PARAM);
    /* 未加载过的插件 ⇒ XG_NOT_FOUND */
    CHECK_EQ(XgI_PluginLoader_Unload(XgHandle_Make(0x00999999u, 1u, 0u)), XG_NOT_FOUND);
    const XgPluginDesc* desc = nullptr;
    CHECK_EQ(XgI_PluginLoader_AskDesc(XgHandle_Make(0x00999999u, 1u, 0u), &desc),
             XG_NOT_FOUND);
    CHECK_EQ(XgI_PluginLoader_AskDesc(XgHandle_Make(0x00999999u, 1u, 0u), nullptr),
             XG_BAD_PARAM);
}
