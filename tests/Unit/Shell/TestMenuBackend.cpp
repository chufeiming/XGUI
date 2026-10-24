/*==============================================================================
 * XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestMenuBackend.cpp
 *  模块:   tests（单元测试） / shell/backend（弹出流程的宿主注入面）
 *  职责:   公共注入面（XgMenu_SetPresenter / XgMenu_SetNestedLoopProvider）的
 *          注册/注销/参数契约、公开弹出路径**真的弹出**、弹出期跨层作用域代号
 *          （epoch）的压入与配平、压入失败的失败契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **只经公共头接线**：宿主怎么用，测试就怎么用（公共面
 *      `XGUI/Shell/Backend.h` ＋ `XGUI/Shell/Menu.h`）⇒ 公共导出没接上层内
 *      注册表，这里立刻红。
 *
 *      **作用域用假引擎**：作用域引擎的**本体**住在 L0（公共面 `XGUI/Core/Scope.h`
 *      背后的实现），其命名与可用性属**别的线路权** ⇒ 本文件用一只**假引擎**
 *      （同签名：压入发代号、弹出逆序销毁登记项）把 L8 侧契约钉死：
 *      "压入在弹出之前、弹出在弹出之后、深度配平、弹出期登记项失效"。
 *      ⇒ 判据**不依赖**别的线路权 ⇒ 任何世界都绿（不制造"随别人变动而红"的
 *      脆弱判据）。
 *
 *      **每个负例都配正例**："过小被拒"的用例同时断言"拒收之后没有注册"；
 *      "未注册被拒"的用例同时断言"注册之后真的弹出"⇒ 判据能判红，也不会把
 *      "一律拒绝"这种过度实现当成通过。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、shell/internal/shellbackend、
 *          shell/internal/shellstore、core/scope、core/status、core/handle、
 *          shell/backend、shell/menu
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 7 公共注入面接线的验收用例）
 *============================================================================*/
#include <stddef.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Scope.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Backend.h"
#include "XGUI/Shell/Menu.h"

namespace {

/* ── 探针状态（用例内复位） ─────────────────────────────────────────────── */

int32_t  g_presenterCalls = 0;
int32_t  g_driverCalls = 0;
uint32_t g_requestStructSize = 0u;
uint32_t g_requestDepth = 0u;

int32_t  g_scopeDestroyCalls = 0;
int32_t  g_scopePushCalls = 0;
int32_t  g_scopePopCalls = 0;
uint32_t g_scopeDepthDuring = 0u;
bool     g_presenterInProgress = false;
bool     g_poppedDuringPresenter = false;
XgStatus g_scopeRegisterStatus = XG_OK;

int g_driverUserMarker = 0;

/* ── 假作用域引擎（同公共面签名：压入发代号、弹出逆序销毁登记项） ────────── */

struct FakeScopeEntry {
    XgHandle         handle;
    XgScopeDestroyFn destroy;
    void*            user;
};

enum { kFakeScopeMaxEntries = 8 };

FakeScopeEntry g_fakeEntries[kFakeScopeMaxEntries];
uint32_t       g_fakeEntryCount = 0u;
uint32_t       g_fakeDepth = 0u;
XgScopeEpoch   g_fakeEpochCounter = 0u;

/// 压入：发一个**非零**代号（0 是"无作用域"哨兵 ⇒ 内核不可能发 0）。
XgStatus fakeScopePush(XgScopeEpoch* out) {
    g_scopePushCalls += 1;
    g_fakeDepth += 1u;
    g_fakeEpochCounter += 1u;
    if (out != nullptr) {
        *out = g_fakeEpochCounter;
    }
    return XG_OK;
}

/// 弹出：**逆序**销毁本层登记项（与 L0 引擎同一契约），再退一层。
XgStatus fakeScopePop(void) {
    g_scopePopCalls += 1;
    g_poppedDuringPresenter = g_presenterInProgress;
    for (uint32_t i = g_fakeEntryCount; i > 0u; --i) {
        const FakeScopeEntry entry = g_fakeEntries[i - 1u];
        if (entry.destroy != nullptr) {
            entry.destroy(entry.handle, entry.user);
        }
    }
    g_fakeEntryCount = 0u;
    if (g_fakeDepth > 0u) {
        g_fakeDepth -= 1u;
    }
    return XG_OK;
}

/// 登记：当前**没有**作用域 ⇒ 直接成功且不登记（与 L0 引擎同一契约）。
XgStatus fakeScopeRegister(XgHandle handle, XgScopeDestroyFn destroy, void* user) {
    if (destroy == nullptr) {
        return XG_BAD_PARAM;
    }
    if (g_fakeDepth == 0u) {
        return XG_OK;
    }
    if (g_fakeEntryCount >= kFakeScopeMaxEntries) {
        return XG_OVERFLOW;
    }
    g_fakeEntries[g_fakeEntryCount].handle = handle;
    g_fakeEntries[g_fakeEntryCount].destroy = destroy;
    g_fakeEntries[g_fakeEntryCount].user = user;
    g_fakeEntryCount += 1u;
    return XG_OK;
}

/// 作用域登记项的销毁回调（引擎在作用域退出时回调它）。
void recordScopeDestroy(XgHandle handle, void* user) {
    (void)handle;
    int32_t* counter = static_cast<int32_t*>(user);
    if (counter != nullptr) {
        *counter += 1;
    }
}

void resetProbe(void) {
    g_presenterCalls = 0;
    g_driverCalls = 0;
    g_requestStructSize = 0u;
    g_requestDepth = 0u;

    g_scopeDestroyCalls = 0;
    g_scopePushCalls = 0;
    g_scopePopCalls = 0;
    g_scopeDepthDuring = 0u;
    g_presenterInProgress = false;
    g_poppedDuringPresenter = false;
    g_scopeRegisterStatus = XG_OK;

    g_driverUserMarker = 0;

    g_fakeEntryCount = 0u;
    g_fakeDepth = 0u;
    g_fakeEpochCounter = 0u;
}

/// 复位 L8 进程级状态（含作用域接线位：复位 ⇒ 回到**公共面**默认接线）。
void resetAll(void) {
    XgI_Shell_ResetAll();
    XgI_ShellScope_SetFns(nullptr, nullptr);
    resetProbe();
}

/* ── 假呈现者 / 假驱动者 ─────────────────────────────────────────────────── */

/// 呈现者：只记录被调用了几次。
XgStatus countingPresenter(void* user, XgMenu menu, XgWindow parent, int32_t x, int32_t y) {
    (void)user;
    (void)menu;
    (void)parent;
    (void)x;
    (void)y;
    g_presenterCalls += 1;
    return XG_OK;
}

/// 驱动者：记录调用次数与内核交给它的**公共**弹出请求。
XgStatus countingDriver(void* user, XgMenuPopupRequest* request) {
    (void)user;
    g_driverCalls += 1;
    if (request != nullptr) {
        g_requestStructSize = request->structSize;
        g_requestDepth = request->depth;
    }
    return XG_OK;
}

/// 呈现者：在弹出**期间**观察作用域深度，并登记一个"弹出期对象"。
///
/// @note 模拟"弹出期间在**别的层**创建并登记进作用域的对象"⇒ 作用域退出时它
///       必须失效（跨层失效的判据）。
XgStatus scopeObservingPresenter(void* user, XgMenu menu, XgWindow parent,
                                  int32_t x, int32_t y) {
    (void)user;
    (void)menu;
    (void)parent;
    (void)x;
    (void)y;
    g_presenterCalls += 1;
    g_presenterInProgress = true;
    g_scopeDepthDuring = g_fakeDepth;
    g_scopeRegisterStatus = fakeScopeRegister(XG_HANDLE_NULL, &recordScopeDestroy,
                                               &g_scopeDestroyCalls);
    g_presenterInProgress = false;
    return XG_OK;
}

/* ── 失败的假作用域引擎（失败契约用） ───────────────────────────────────── */

/// 压入失败（响亮失败：深度上限一类）。
XgStatus failingScopePush(XgScopeEpoch* out) {
    (void)out;
    g_scopePushCalls += 1;
    return XG_OVERFLOW;
}

/// 作用域引擎**未实现**（MILD：能力缺失）。
XgStatus notImplementedScopePush(XgScopeEpoch* out) {
    (void)out;
    g_scopePushCalls += 1;
    return XG_NOT_IMPLEMENTED;
}

/// 弹出（只记录次数）。
XgStatus countingScopePop(void) {
    g_scopePopCalls += 1;
    return XG_OK;
}

/// 造一个菜单 ＋ 一个假父窗口（弹出只需要"菜单存在"＋"父窗口句柄非空"）。
XgMenu makeMenu(XgWindow* parentOut) {
    XgMenu menu = XG_HANDLE_NULL;
    (void)XgMenu_Create(&menu);
    *parentOut = XgHandle_Make(70u, 1u, 2u);
    return menu;
}

}  // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、公共注入面：注册呈现者 ⇒ 弹出**真的弹出**（不再恒 XG_UNSUPPORTED）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuBackend, RegisteringAPresenterThroughThePublicSurfaceMakesThePopupHappen) {
    resetAll();
    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);
    CHECK(menu != XG_HANDLE_NULL);

    XgMenuPresenterDesc desc;
    desc.structSize = static_cast<uint32_t>(sizeof(desc));
    desc.fn = countingPresenter;
    desc.user = nullptr;
    CHECK_EQ(XgMenu_SetPresenter(&desc), XG_OK);

    /* 注册了呈现者 ⇒ **真的弹出**（此前恒 XG_UNSUPPORTED）。 */
    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_OK);
    CHECK_EQ(g_presenterCalls, 1);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 二、未注册呈现者 ⇒ 仍如实报 XG_UNSUPPORTED（不假装弹出）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuBackend, WithoutAPresenterThePopupIsStillRefused) {
    resetAll();
    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);

    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_UNSUPPORTED);
    CHECK_EQ(g_presenterCalls, 0);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 三、参数契约：`structSize` 过小 ⇒ XG_BAD_PARAM（且**不注册**）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuBackend, AStructSizeSmallerThanTheKnownFieldsIsRejected) {
    resetAll();
    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);

    XgMenuPresenterDesc desc;
    desc.structSize = static_cast<uint32_t>(sizeof(desc) - 1u);
    desc.fn = countingPresenter;
    desc.user = nullptr;
    CHECK_EQ(XgMenu_SetPresenter(&desc), XG_BAD_PARAM);

    /* 拒收 ⇒ **没有注册** ⇒ 弹出仍然被拒（不把"半截注册"当成成功）。 */
    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_UNSUPPORTED);
    CHECK_EQ(g_presenterCalls, 0);

    /* 嵌套循环驱动者：同一口径（范围判定）。 */
    XgMenuNestedLoopDesc loopDesc;
    loopDesc.structSize = static_cast<uint32_t>(sizeof(loopDesc) - 1u);
    loopDesc.fn = countingDriver;
    loopDesc.user = nullptr;
    CHECK_EQ(XgMenu_SetNestedLoopProvider(&loopDesc), XG_BAD_PARAM);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 四、参数契约：注册项为空 ⇒ XG_BAD_PARAM（两个导出同一口径）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuBackend, ANullDescIsRejectedByBothPublicExports) {
    resetAll();
    CHECK_EQ(XgMenu_SetPresenter(nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgMenu_SetNestedLoopProvider(nullptr), XG_BAD_PARAM);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 五、范围判定：`structSize` **更大** ⇒ 接受（尾部是宿主新增字段，内核忽略）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuBackend, AStructSizeLargerThanTheKnownFieldsIsAccepted) {
    resetAll();
    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);

    XgMenuPresenterDesc desc;
    desc.structSize = static_cast<uint32_t>(sizeof(desc) + 8u);
    desc.fn = countingPresenter;
    desc.user = nullptr;
    CHECK_EQ(XgMenu_SetPresenter(&desc), XG_OK);

    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_OK);
    CHECK_EQ(g_presenterCalls, 1);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 六、注销：`fn == NULL` ⇒ **不是错误**；注销后弹出回到 XG_UNSUPPORTED
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuBackend, ANullFnUnregistersThePresenterAndThePopupIsRefusedAgain) {
    resetAll();
    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);

    XgMenuPresenterDesc desc;
    desc.structSize = static_cast<uint32_t>(sizeof(desc));
    desc.fn = countingPresenter;
    desc.user = nullptr;
    CHECK_EQ(XgMenu_SetPresenter(&desc), XG_OK);
    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_OK);
    CHECK_EQ(g_presenterCalls, 1);

    /* `fn == NULL` ⇒ 注销（**不是错误**）。 */
    desc.fn = nullptr;
    desc.user = nullptr;
    CHECK_EQ(XgMenu_SetPresenter(&desc), XG_OK);

    /* 注销后 ⇒ 回到 XG_UNSUPPORTED（不残留上一次注册）。 */
    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_UNSUPPORTED);
    CHECK_EQ(g_presenterCalls, 1);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 七、公共嵌套循环驱动者 ⇒ 真的落到层内注册表（公共面 ⇒ 层内，无两套状态）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuBackend, ThePublicNestedLoopProviderReachesTheLayerRegistry) {
    resetAll();
    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);

    XgMenuNestedLoopDesc desc;
    desc.structSize = static_cast<uint32_t>(sizeof(desc));
    desc.fn = countingDriver;
    desc.user = &g_driverUserMarker;
    CHECK_EQ(XgMenu_SetNestedLoopProvider(&desc), XG_OK);

    /* 白盒：层内注册表拿到的是**同一个**回调与上下文（转调 ⇒ 没有第二套状态）。 */
    XgShellNestedLoopFn provider = nullptr;
    void* providerUser = nullptr;
    XgI_Shell_AskNestedLoopProvider(&provider, &providerUser);
    CHECK(provider == countingDriver);
    CHECK(providerUser == static_cast<void*>(&g_driverUserMarker));

    /* 弹出 ⇒ 驱动者被调用，且拿到内核构造好的**公共**弹出请求。 */
    XgMenuPresenterDesc presenterDesc;
    presenterDesc.structSize = static_cast<uint32_t>(sizeof(presenterDesc));
    presenterDesc.fn = countingPresenter;
    presenterDesc.user = nullptr;
    CHECK_EQ(XgMenu_SetPresenter(&presenterDesc), XG_OK);

    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_OK);
    CHECK_EQ(g_driverCalls, 1);
    CHECK_EQ(g_requestStructSize, static_cast<long long>(sizeof(XgMenuPopupRequest)));
    CHECK_EQ(g_requestDepth, 1u);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 八、弹出接跨层作用域代号：弹出**期间**压入一层、弹出**结束**回到原深度
 *
 * ★ 本条是"弹出期对象失效"族用例的**承重**判据：去掉 `src/Shell/Menu.cpp` 里
 *   的作用域压入调用 ⇒ 深度不涨、登记项不失效 ⇒ **本条报红**。
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuBackend, ThePopupPushesAndPopsTheCrossLayerScopeEpoch) {
    resetAll();
    /* 把层内的作用域接线位接到假引擎（同公共面签名）⇒ 验的是 L8 侧的契约：
       "压入在弹出之前、弹出在弹出之后、深度配平、弹出期登记项失效"。 */
    XgI_ShellScope_SetFns(&fakeScopePush, &fakeScopePop);

    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);

    XgMenuPresenterDesc desc;
    desc.structSize = static_cast<uint32_t>(sizeof(desc));
    desc.fn = scopeObservingPresenter;
    desc.user = nullptr;
    CHECK_EQ(XgMenu_SetPresenter(&desc), XG_OK);

    const uint32_t depthBefore = g_fakeDepth;

    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_OK);
    CHECK_EQ(g_presenterCalls, 1);

    /* 弹出**期间**：作用域确实压入了一层（跨层失效凭据）。 */
    CHECK_EQ(g_scopeDepthDuring, depthBefore + 1u);
    /* 弹出**结束**：作用域栈回到原深度（**配平**）。 */
    CHECK_EQ(g_fakeDepth, depthBefore);
    CHECK_EQ(g_scopePushCalls, 1);
    CHECK_EQ(g_scopePopCalls, 1);
    /* 弹出在**呈现者返回之后**（不是嵌套在呈现者内部）。 */
    CHECK(!g_poppedDuringPresenter);
    /* 弹出期登记进作用域的对象 ⇒ 弹出结束时失效（销毁回调被调用）。 */
    CHECK_EQ(g_scopeRegisterStatus, XG_OK);
    CHECK_EQ(g_scopeDestroyCalls, 1);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 九、失败契约：作用域压入**真实失败** ⇒ 弹出不开始（如实上抛，不假装弹出）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuBackend, AScopePushFailureStopsThePopupBeforeItStarts) {
    resetAll();
    XgI_ShellScope_SetFns(&failingScopePush, &countingScopePop);

    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);

    XgMenuPresenterDesc desc;
    desc.structSize = static_cast<uint32_t>(sizeof(desc));
    desc.fn = countingPresenter;
    desc.user = nullptr;
    CHECK_EQ(XgMenu_SetPresenter(&desc), XG_OK);

    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_OVERFLOW);
    /* 弹出不开始：呈现者没被调用（没有"假装弹出"）。 */
    CHECK_EQ(g_presenterCalls, 0);
    /* 没压入 ⇒ 不弹出（配平）。 */
    CHECK_EQ(g_scopePushCalls, 1);
    CHECK_EQ(g_scopePopCalls, 0);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * 十、降级口径：作用域引擎**能力缺失**（MILD = XG_NOT_IMPLEMENTED）⇒ 跳过该
 *   路径，弹出照常
 *
 * ⚠ 本条固化的是**降级口径**（XG_NOT_IMPLEMENTED ⇒ 不阻断弹出），与"真实失败
 *   ⇒ 弹出不开始"（第九条）是两条不同的路径 ⇒ 别把两者混成一条。
 *   ⚠ **本条现在是防御性口径**：真实作用域引擎已实现（`XgScope_Push` 只返回
 *     `XG_OK`/`XG_BAD_PARAM`/`XG_BUSY`/`XG_OVERFLOW`，**从不**返回
 *     `XG_NOT_IMPLEMENTED`）⇒ 该分支覆盖的是『作用域引擎缺失/被摘桩』的构建。
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ShellMenuBackend, WithoutAScopeEngineThePopupStillHappens) {
    resetAll();
    XgI_ShellScope_SetFns(&notImplementedScopePush, &countingScopePop);

    XgWindow parent = XG_HANDLE_NULL;
    const XgMenu menu = makeMenu(&parent);

    XgMenuPresenterDesc desc;
    desc.structSize = static_cast<uint32_t>(sizeof(desc));
    desc.fn = countingPresenter;
    desc.user = nullptr;
    CHECK_EQ(XgMenu_SetPresenter(&desc), XG_OK);

    CHECK_EQ(XgMenu_ShowContext(menu, parent, 0, 0), XG_OK);
    CHECK_EQ(g_presenterCalls, 1);
    /* 没压入 ⇒ 不弹出（配平）。 */
    CHECK_EQ(g_scopePushCalls, 1);
    CHECK_EQ(g_scopePopCalls, 0);
}
