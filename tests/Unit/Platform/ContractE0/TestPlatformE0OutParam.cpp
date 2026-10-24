/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPlatformE0OutParam.cpp
 *  模块:   tests（单元测试） / platform（L1 平台抽象）/ E0 失败契约
 *  职责:   L1「失败不写出参（E0 通则）」的契约钉子测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      本文件钉住 **E0 通则**（AGENTS §3.2 / 01 篇 §6）：**普通失败必须不写出参**
 *      —— 失败时出参**逐字节**保持调用方传入的原样。E0 的判据是「逐字节未变」，
 *      **不是**「出参等于某个默认值」：后者正是缺陷本身的形态（把出参置 0 / 置哨兵
 *      来冒充"不写出参"）⇒ 用它当判据会让**缺陷自己满足判据**（AGENTS §3.3）
 *      ⇒ 判据必须用出参的**原始字节**与调用前逐字节 memcmp 比对。
 *
 *      **覆盖的三个入口**（都是层内导出 `XgI_` ⇒ E0 同样适用，危害与公共/内部无关）：
 *        · `XgI_PlatformPumpEvents` —— 失败时曾写 `*handled = 0`；
 *        · `XgI_WindowSnapshot`     —— 失败时曾写 `out->handle` / `out->flags`；
 *        · `XgI_BackendSelect`      —— 入口曾写 `*outEntry = nullptr`。
 *      三个入口的私有头都**已经**明写"失败时不写"（Backend.h / SurfaceImpl.h）⇒
 *      实现与头冲突 ⇒ 按 E0 修实现（头不动）。
 *
 *      **每个用例都是"负例 ＋ 同形正例"**：负例断言失败后出参逐字节未变；正例用同一
 *      入口、同一参数形状走成功路径并断言**出参确实被写了**（写前/写后两份字节快照
 *      memcmp）。正例是判据的**鉴别力证明** —— 没有它，"出参未变"可能只是因为函数
 *      压根不写（恒真）。哨兵值刻意**不等于**缺陷会写的值（否则"未变"恒真 ⇒ 无牙）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（platform 层公共头 ＋ platform/internal 白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-E0-2B：平台侧 3 处的 E0 契约钉子 ＋ 逐字节量具自检）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Platform/Internal/SurfaceImpl.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Window.h"

namespace {

/// 出参快照：保存出参的**原始字节**（不复制结构体 ⇒ 逐字节精确，无 NaN 规范化）。
template <typename T>
class OutSnapshot {
public:
    explicit OutSnapshot(const T& value) { memcpy(bytes_, &value, sizeof(T)); }
    /// 失败后调用：出参是否与调用前**逐字节相同**。
    bool unchanged(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) == 0;
    }
    /// 成功路径后调用：出参是否与调用前**逐字节不同**（证明"确实被写了"）。
    bool changed(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) != 0;
    }

private:
    unsigned char bytes_[sizeof(T)];
};

/// 哨兵值（**必须不是**缺陷实现会写的那个值，否则"出参未变"恒真 ⇒ 判据无牙）：
///   · `XgI_PlatformPumpEvents` 的缺陷实现会写 0 ⇒ 哨兵取 0x5A5A5A5A；
///   · `XgI_BackendSelect` 的缺陷实现会写 `nullptr` ⇒ 哨兵取一个**非空**假指针。
const int32_t kHandledSentinel = 0x5A5A5A5A;

/// 后端条目假指针（只作哨兵，**绝不解引用**）。
const int kBackendEntrySentinelObject = 0;

/// 平台未初始化时 `XgI_PlatformPumpEvents` 的失败码。
const XgStatus kNoBackend = XG_PLATFORM_NO_BACKEND;

/// 复位平台实例（幂等）：用例之间不共享状态。
void resetPlatform() {
    XgPlatform_Shutdown();
}

/// 以默认选项初始化平台（自动选择后端；无 DISPLAY 时落到离屏后端）。
XgStatus startPlatform() {
    resetPlatform();
    XgPlatformOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(XgPlatformOptions));
    opts.platformName = nullptr;
    opts.appName = "xgui-e0-test";
    return XgPlatform_Initialize(&opts);
}

/// 造一份合法的窗口描述（默认 640x480）。
void makeWindowDesc(XgWindowDesc* desc) {
    memset(desc, 0, sizeof(*desc));
    desc->structSize = static_cast<int32_t>(sizeof(XgWindowDesc));
    desc->title = nullptr;
    desc->x = 10;
    desc->y = 20;
    desc->width = 640;
    desc->height = 480;
    desc->flags = 0u;
    desc->parent = XG_HANDLE_NULL;
    desc->surfaceFormat = XG_SURFACE_FORMAT_R8G8B8A8;
}

/// 平台侧状态查询桩：**报错**（不是"问不到"）⇒ 合并状态如实上报该错误码。
/// ⚠ 这正是"快照写了一半才发现平台报错"那条失败路径的触发点。
XgStatus askStateFails(void* backend, void* native, uint32_t* state) {
    (void)backend;
    (void)native;
    (void)state;
    return XG_PLATFORM_BACKEND_FAIL;
}

}  // namespace

/* ── XgI_PlatformPumpEvents ─────────────────────────────────────────────── */

XG_TEST(PlatformE0, PumpEventsKeepsOutParamWhenNoBackend) {
    /* 失败路径：平台未初始化 ⇒ XG_PLATFORM_NO_BACKEND ⇒ **不写** `handled`。 */
    resetPlatform();
    int32_t handled = kHandledSentinel;
    const OutSnapshot<int32_t> snap(handled);
    CHECK_EQ(XgI_PlatformPumpEvents(0, &handled), static_cast<long long>(kNoBackend));
    CHECK(snap.unchanged(handled));  /* 逐字节未变（缺陷实现会写 0 ⇒ 判据有牙） */
    CHECK_EQ(handled, static_cast<long long>(kHandledSentinel));
}

XG_TEST(PlatformE0, PumpEventsWritesOutParamOnSuccess) {
    /* 同形正例：平台已初始化 ⇒ 成功路径**确实写出** `handled`（本例 0 个事件）。 */
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    int32_t handled = kHandledSentinel;
    const OutSnapshot<int32_t> snap(handled);
    CHECK_EQ(XgI_PlatformPumpEvents(0, &handled), static_cast<long long>(XG_OK));
    CHECK(snap.changed(handled));   /* 出参被写了 ⇒ 判据不是恒真 */
    CHECK_EQ(handled, 0);

    resetPlatform();
}

/* ── XgI_WindowSnapshot ──────────────────────────────────────────────────── */

XG_TEST(PlatformE0, WindowSnapshotKeepsOutParamWhenBackendFails) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 白盒：后端的状态查询**报错** ⇒ 合并状态失败 ⇒ 快照整体不得被写。 */
    const XgBackendOps* realOps = XgI_PlatformOps();
    CHECK(realOps != nullptr);
    XgBackendOps stub = *realOps;
    stub.windowAskState = &askStateFails;
    XgI_PlatformSetOpsForTesting(&stub);

    /* 哨兵：整个结构体填 0xA5（缺陷实现会写 handle/flags ⇒ 逐字节必然不同）。 */
    XgWindowSnapshot snapOut;
    memset(&snapOut, 0xA5, sizeof(snapOut));
    const OutSnapshot<XgWindowSnapshot> snap(snapOut);
    CHECK_EQ(XgI_WindowSnapshot(0, &snapOut), static_cast<long long>(XG_PLATFORM_BACKEND_FAIL));
    CHECK(snap.unchanged(snapOut));  /* 整个结构体逐字节未变 */

    XgI_PlatformSetOpsForTesting(nullptr);
    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    resetPlatform();
}

XG_TEST(PlatformE0, WindowSnapshotWritesOutParamOnSuccess) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 同形正例：后端正常 ⇒ 成功路径**确实写出**整份快照。 */
    XgWindowSnapshot snapOut;
    memset(&snapOut, 0xA5, sizeof(snapOut));
    const OutSnapshot<XgWindowSnapshot> snap(snapOut);
    CHECK_EQ(XgI_WindowSnapshot(0, &snapOut), static_cast<long long>(XG_OK));
    CHECK(snap.changed(snapOut));   /* 整个结构体确实被写了 */
    CHECK(XgHandle_Equal(snapOut.handle, window));

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    resetPlatform();
}

/* ── XgI_BackendSelect ──────────────────────────────────────────────────── */

XG_TEST(PlatformE0, BackendSelectKeepsOutParamWhenNoMatch) {
    /* 失败路径：后端名不存在 ⇒ XG_PLATFORM_NO_BACKEND ⇒ **不写** `outEntry`。 */
    const XgBackendEntry* entry =
        reinterpret_cast<const XgBackendEntry*>(&kBackendEntrySentinelObject);
    const OutSnapshot<const XgBackendEntry*> snap(entry);
    char reason[192];
    reason[0] = '\0';
    CHECK_EQ(XgI_BackendSelect("no-such-backend", 0u, &entry, reason,
                                static_cast<int32_t>(sizeof(reason))),
             static_cast<long long>(XG_PLATFORM_NO_BACKEND));
    CHECK(snap.unchanged(entry));   /* 指针逐字节未变（缺陷实现会写 nullptr） */
    CHECK(entry == reinterpret_cast<const XgBackendEntry*>(&kBackendEntrySentinelObject));
}

XG_TEST(PlatformE0, BackendSelectWritesOutParamOnSuccess) {
    /* 同形正例：选中离屏后端 ⇒ 成功路径**确实写出** `outEntry`。 */
    const XgBackendEntry* entry =
        reinterpret_cast<const XgBackendEntry*>(&kBackendEntrySentinelObject);
    const OutSnapshot<const XgBackendEntry*> snap(entry);
    char reason[192];
    reason[0] = '\0';
    CHECK_EQ(XgI_BackendSelect("offscreen", 0u, &entry, reason,
                                static_cast<int32_t>(sizeof(reason))),
             static_cast<long long>(XG_OK));
    CHECK(snap.changed(entry));     /* 出参被写了 ⇒ 判据不是恒真 */
    CHECK(entry != nullptr);
    CHECK(entry != reinterpret_cast<const XgBackendEntry*>(&kBackendEntrySentinelObject));
}

/* ── 量具自检：逐字节比对本身必须能分辨"写了 / 没写" ────────────────────── */

XG_TEST(PlatformE0, ByteCompareDetectsChange) {
    /* ★ 没有这一条，"出参未变"可能只是**量具恒真**（比对器坏了也判绿）⇒
     *   这里对**已改**的缓冲区做一次比对，必须报告"变了" ⇒ 量具有鉴别力。 */
    int32_t scalar = kHandledSentinel;
    const OutSnapshot<int32_t> snapScalar(scalar);
    CHECK(snapScalar.unchanged(scalar));   /* 没动 ⇒ 报"未变" */
    CHECK(!snapScalar.changed(scalar));    /* 没动 ⇒ 不得报"变了" */
    scalar = 0;                            /* 改成缺陷实现会写的那个值 */
    CHECK(!snapScalar.unchanged(scalar));  /* 动了 ⇒ 必须报"变了" */
    CHECK(snapScalar.changed(scalar));

    /* 结构体出参同样验证一遍（快照是结构体 ⇒ 量具必须按整块比对）。 */
    XgWindowSnapshot snapOut;
    memset(&snapOut, 0xA5, sizeof(snapOut));
    const OutSnapshot<XgWindowSnapshot> snapStruct(snapOut);
    CHECK(snapStruct.unchanged(snapOut));
    memset(&snapOut, 0x5A, sizeof(snapOut));  /* 改一个字节 */
    CHECK(!snapStruct.unchanged(snapOut));
    CHECK(snapStruct.changed(snapOut));
}
