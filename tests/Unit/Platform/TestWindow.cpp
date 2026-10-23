/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestWindow.cpp
 *  模块:   tests（单元测试） / platform（L1 平台抽象）/ window（顶层窗口）
 *  职责:   L1 窗口层的单元测试（状态机、标题、几何、线程亲和、逻辑父子、丢失迁移）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **负例必须非空转**：每条负例断言都配**同入口、同形状**的正例，并断言
 *      "状态真的变了"（错误码不同 / 出参未被写 / 状态位确实改变）——只断言
 *      "返回了某个错误码"而不验证后果的用例是假绿灯（lint L008 的同源纪律）。
 *      **窗口丢失是状态迁移**：平台销毁窗口后，句柄仍可查询，但改变平台状态
 *      的操作必须失败 ⇒ 本文件用私有入口 `XgI_WindowMarkLost` 模拟平台上报，
 *      逐条验证"可查 / 不可改"的分野。
 *
 *      **跨类误传必须判死**：窗口表**单开分区 6**（私有常量 `kWindowPartition`）
 *      ⇒ 把**表面句柄**喂给窗口 API，必须得到 XG_STALE_HANDLE（分区闸门拦下），
 *      而不是"静默命中别人的对象"。
 *      **能力缺口必须能被复现**：真实后端可以"没有 show 能力"或"报不出状态"
 *      （`Backend.h` 明确允许 op 为空）⇒ 白盒覆盖后端操作表来复现这些缺口，
 *      否则"后端做不到时内核会不会替它说谎"永远测不到。
 *
 *      **状态位只有一份来源**：`XgWindow_AskState` 与 `XgWindow_AskInfo` 两个
 *      公共出口都叫"状态位" ⇒ 必须给出**同一个**答案。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（平台公共头）、platform/internal/surfaceimpl（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例专门验证跨线程访问被拒）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L1 平台抽象真实实现：窗口层）
 *      2026-10-21  rev2  对齐负责人冻结 rev2：parent 改真句柄、窗口表单开分区 6、
 *                      补窗口枚举（AskCount/AskInfo）用例与能力位用例
 *      2026-10-22  rev3  补 P-6/P-7（后端能力缺口下的可见位与两个状态出口一致）
 *                      与 P-11（窗口丢失即释放平台侧对象）用例
 *      2026-10-23  rev4  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Platform/Internal/SurfaceImpl.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Surface.h"
#include "XGUI/Platform/Window.h"

namespace {

/* 以默认选项初始化平台（自动选择后端；无 DISPLAY 时落到离屏后端） */
XgStatus startPlatform() {
    XgPlatform_Shutdown();
    XgPlatformOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(opts));
    opts.platformName = nullptr;
    opts.appName = "xgui-window-test";
    return XgPlatform_Initialize(&opts);
}

/* 造一份合法的窗口描述（默认 640x480，标题为空） */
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

/* 平台侧的映射状态桩：恒报"最大化"——一个**内核那份副本里没有**的事实 */
XgStatus askStateMaximized(void* backend, void* native, uint32_t* state) {
    (void)backend;
    (void)native;
    if (state == nullptr) {
        return XG_BAD_PARAM;
    }
    *state = XG_WINDOW_STATE_MAXIMIZED;
    return XG_OK;
}

} // namespace

/* ── 状态机 ─────────────────────────────────────────────────────────────── */

XG_TEST(Window, CreateShowHideIsAStateMachine) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));
    CHECK(window != XG_HANDLE_NULL);

    /* 创建后处于**未映射**状态：可见位必须为 0 */
    uint32_t state = 0xFFFFFFFFu;
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, 0);

    /* 显示 ⇒ 可见位置位 */
    CHECK_EQ(XgWindow_Show(window, 0u), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, static_cast<long long>(XG_WINDOW_STATE_VISIBLE));

    /* 负例：显示标志的保留位必须为 0 ⇒ 状态不得改变（可见位仍是 1） */
    CHECK_EQ(XgWindow_Show(window, 0x1u), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, static_cast<long long>(XG_WINDOW_STATE_VISIBLE));

    /* 隐藏 ⇒ 可见位清零（与"丢失"不同：仍可再次显示） */
    CHECK_EQ(XgWindow_Hide(window), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, 0);

    /* 隐藏后仍可再次显示 */
    CHECK_EQ(XgWindow_Show(window, 0u), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, static_cast<long long>(XG_WINDOW_STATE_VISIBLE));

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    /* 销毁后句柄立即失效 */
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_STALE_HANDLE));
    XgPlatform_Shutdown();
}

XG_TEST(Window, CreateRejectsInvalidDescriptors) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;

    /* 正例先跑：合法描述必须成功（否则后面的负例没有对照） */
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));
    CHECK(window != XG_HANDLE_NULL);
    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));

    /* 负例：空指针 */
    CHECK_EQ(XgWindow_Create(nullptr, &window), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgWindow_Create(&desc, nullptr), static_cast<long long>(XG_BAD_PARAM));

    /* 负例：structSize 不匹配 */
    desc.structSize = 7;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_BAD_PARAM));
    desc.structSize = static_cast<int32_t>(sizeof(XgWindowDesc));

    /* 负例：负的宽高 */
    desc.width = -1;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_BAD_PARAM));
    desc.width = 640;
    desc.height = -5;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_BAD_PARAM));
    desc.height = 480;

    /* 负例：保留位（标志位/格式位）不得乱填 */
    desc.flags = 0x80000000u;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_BAD_PARAM));
    desc.flags = 0u;
    desc.surfaceFormat = 0x8000u;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_BAD_PARAM));
    desc.surfaceFormat = XG_SURFACE_FORMAT_R8G8B8A8;

    /* 负例后回到正例：同样的入口，合法输入仍然成功（状态真的变了） */
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));
    CHECK(window != XG_HANDLE_NULL);
    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

XG_TEST(Window, CreateRequiresInitializedPlatform) {
    XgPlatform_Shutdown();

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    /* 负例：平台未初始化 ⇒ 窗口无处安放（窗口是平台对象） */
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_PLATFORM_NO_BACKEND));

    /* 正例：初始化后同一入口成功 */
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));
    CHECK(window != XG_HANDLE_NULL);

    /* 平台关闭 ⇒ 窗口随之消失（句柄变悬空） */
    CHECK_EQ(XgPlatform_Shutdown(), static_cast<long long>(XG_OK));
    uint32_t state = 0u;
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_STALE_HANDLE));
}

/* ── 标题 ───────────────────────────────────────────────────────────────── */

XG_TEST(Window, TitleRoundTripsAndReportsOverflow) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 标题由内核拷贝：调用方随后释放自己的缓冲也不影响内核副本 */
    char scratch[16];
    memcpy(scratch, "xgui", 5u);
    CHECK_EQ(XgWindow_SetTitle(window, scratch), static_cast<long long>(XG_OK));

    /* 两段式第一段：只问需求长度（含结尾 NUL） */
    int32_t need = 0;
    CHECK_EQ(XgWindow_AskTitle(window, nullptr, 0, &need), static_cast<long long>(XG_OK));
    CHECK_EQ(need, 5);

    /* 负例：缓冲不足 ⇒ XG_OVERFLOW，且 *len 给出需求字节数（不写缓冲） */
    char small[2];
    memset(small, 0x7F, sizeof(small));
    int32_t reported = 0;
    CHECK_EQ(XgWindow_AskTitle(window, small, 2, &reported), static_cast<long long>(XG_OVERFLOW));
    CHECK_EQ(reported, 5);
    CHECK_EQ(small[0], 0x7F);  /* 失败路径不得写坏调用方的缓冲 */

    /* 正例：足量缓冲 ⇒ 写入并报告实际长度 */
    char buf[16];
    memset(buf, 0, sizeof(buf));
    int32_t written = 0;
    CHECK_EQ(XgWindow_AskTitle(window, buf, static_cast<int32_t>(sizeof(buf)), &written),
             static_cast<long long>(XG_OK));
    CHECK_EQ(written, 4);
    CHECK(strcmp(buf, "xgui") == 0);

    /* 负例：非法 UTF-8 被拒，且**旧标题不变**（状态真的变了） */
    const char bad[] = {static_cast<char>(0xC3), static_cast<char>(0x28), '\0'};
    CHECK_EQ(XgWindow_SetTitle(window, bad), static_cast<long long>(XG_BAD_PARAM));
    memset(buf, 0, sizeof(buf));
    CHECK_EQ(XgWindow_AskTitle(window, buf, static_cast<int32_t>(sizeof(buf)), &written),
             static_cast<long long>(XG_OK));
    CHECK(strcmp(buf, "xgui") == 0);

    /* 负例：缓冲为 0 且 buf 非空 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgWindow_AskTitle(window, buf, 0, &written), static_cast<long long>(XG_BAD_PARAM));

    /* 正例：置空标题（传空串指针 = 清空） */
    CHECK_EQ(XgWindow_SetTitle(window, nullptr), static_cast<long long>(XG_OK));
    need = 0;
    CHECK_EQ(XgWindow_AskTitle(window, nullptr, 0, &need), static_cast<long long>(XG_OK));
    CHECK_EQ(need, 1);

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

/* ── 几何 ───────────────────────────────────────────────────────────────── */

XG_TEST(Window, BoundsAreLogicalPixels) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    int32_t x = 0;
    int32_t y = 0;
    int32_t w = 0;
    int32_t h = 0;
    CHECK_EQ(XgWindow_AskBounds(window, &x, &y, &w, &h), static_cast<long long>(XG_OK));
    CHECK_EQ(x, 10);
    CHECK_EQ(y, 20);
    CHECK_EQ(w, 640);
    CHECK_EQ(h, 480);

    /* 正例：改几何后必须被如实回报 */
    CHECK_EQ(XgWindow_SetBounds(window, -5, 7, 320, 240), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskBounds(window, &x, &y, &w, &h), static_cast<long long>(XG_OK));
    CHECK_EQ(x, -5);
    CHECK_EQ(y, 7);
    CHECK_EQ(w, 320);
    CHECK_EQ(h, 240);

    /* 负例：负宽高被拒，且**几何保持原值**（状态真的变了） */
    CHECK_EQ(XgWindow_SetBounds(window, 1, 2, -1, 10), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgWindow_SetBounds(window, 1, 2, 10, -1), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgWindow_AskBounds(window, &x, &y, &w, &h), static_cast<long long>(XG_OK));
    CHECK_EQ(x, -5);
    CHECK_EQ(w, 320);

    /* 负例：出参为空被拒 */
    CHECK_EQ(XgWindow_AskBounds(window, nullptr, &y, &w, &h), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgWindow_AskBounds(window, &x, &y, &w, nullptr), static_cast<long long>(XG_BAD_PARAM));

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

/* ── 线程亲和 ───────────────────────────────────────────────────────────── */

XG_TEST(Window, IsThreadConfined) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 正例：同线程访问成功 */
    uint32_t state = 0u;
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));

    /* 负例：跨线程访问必须被判定为错误，而不是数据竞争 */
    XgStatus crossStatus = XG_OK;
    std::thread worker([window, &crossStatus]() {
        uint32_t crossState = 0u;
        crossStatus = XgWindow_AskState(window, &crossState);
    });
    worker.join();
    CHECK_EQ(crossStatus, static_cast<long long>(XG_WRONG_THREAD));
    CHECK_NE(crossStatus, static_cast<long long>(XG_OK));

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

/* ── 逻辑父子 ───────────────────────────────────────────────────────────── */

XG_TEST(Window, LogicalChildDiesWithParent) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle parent = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &parent), static_cast<long long>(XG_OK));

    /* 逻辑父子：父窗口用**真句柄**给出（公共头 rev2：parent 是 XgHandle，64 位） */
    desc.parent = parent;
    desc.title = "child";
    XgHandle child = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &child), static_cast<long long>(XG_OK));
    CHECK(child != XG_HANDLE_NULL);
    CHECK_NE(child, parent);

    /* 父子关系必须被记录（白盒快照：公共面 XgWindowInfo 不含父字段） */
    XgWindowSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    bool foundChild = false;
    for (int32_t i = 0; i < XgI_WindowLiveCount(); ++i) {
        memset(&snap, 0, sizeof(snap));
        if (XgI_WindowSnapshot(i, &snap) != XG_OK) {
            continue;
        }
        if (XgHandle_Equal(snap.handle, child)) {
            foundChild = true;
            CHECK(XgHandle_Equal(snap.parent, parent));
        }
    }
    CHECK(foundChild);

    /* 负例：父句柄悬空 ⇒ XG_STALE_HANDLE（不猜、不挂错父） */
    desc.parent = XgHandle_Make(4242u, static_cast<uint8_t>(9), kWindowPartition);
    XgHandle orphan = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &orphan), static_cast<long long>(XG_STALE_HANDLE));
    CHECK(orphan == XG_HANDLE_NULL);

    /* 负例：父句柄是**别的对象**（表面句柄）⇒ XG_STALE_HANDLE（跨类误传判死） */
    XgSurfaceDesc sdesc;
    memset(&sdesc, 0, sizeof(sdesc));
    sdesc.structSize = static_cast<int32_t>(sizeof(XgSurfaceDesc));
    sdesc.width = 8u;
    sdesc.height = 8u;
    sdesc.format = XG_SURFACE_FORMAT_R8G8B8A8;
    sdesc.usage = XG_SURFACE_USAGE_RENDER;
    sdesc.isWindow = 0u;
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&sdesc, &surface), static_cast<long long>(XG_OK));
    desc.parent = surface;
    CHECK_EQ(XgWindow_Create(&desc, &orphan), static_cast<long long>(XG_STALE_HANDLE));
    CHECK(orphan == XG_HANDLE_NULL);
    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));

    /* 父窗口销毁 ⇒ 子窗口一并销毁（子不可 outlive 父） */
    CHECK_EQ(XgWindow_Destroy(parent), static_cast<long long>(XG_OK));
    uint32_t state = 0u;
    CHECK_EQ(XgWindow_AskState(child, &state), static_cast<long long>(XG_STALE_HANDLE));

    XgPlatform_Shutdown();
}

/* ── 窗口丢失（状态迁移，不可逆） ───────────────────────────────────────── */

XG_TEST(Window, LostStateIsTerminalButStillQueryable) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    desc.title = "doomed";
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_Show(window, 0u), static_cast<long long>(XG_OK));

    /* 平台上报窗口丢失 */
    CHECK_EQ(XgI_WindowMarkLost(window), static_cast<long long>(XG_OK));

    /* 查询面照常工作（句柄仍可查） */
    uint32_t state = 0u;
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_LOST, static_cast<long long>(XG_WINDOW_STATE_LOST));
    /* 不变量：LOST 与 VISIBLE 互斥 */
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, 0);

    char buf[32];
    memset(buf, 0, sizeof(buf));
    int32_t written = 0;
    CHECK_EQ(XgWindow_AskTitle(window, buf, static_cast<int32_t>(sizeof(buf)), &written),
             static_cast<long long>(XG_OK));
    CHECK(strcmp(buf, "doomed") == 0);

    int32_t x = 0;
    int32_t y = 0;
    int32_t w = 0;
    int32_t h = 0;
    CHECK_EQ(XgWindow_AskBounds(window, &x, &y, &w, &h), static_cast<long long>(XG_OK));
    CHECK_EQ(w, 640);

    /* 改变平台状态的操作一律失败（不可复活） */
    CHECK_EQ(XgWindow_Show(window, 0u), static_cast<long long>(XG_PLATFORM_WINDOW_LOST));
    CHECK_EQ(XgWindow_Hide(window), static_cast<long long>(XG_PLATFORM_WINDOW_LOST));
    CHECK_EQ(XgWindow_SetTitle(window, "x"), static_cast<long long>(XG_PLATFORM_WINDOW_LOST));
    CHECK_EQ(XgWindow_SetBounds(window, 0, 0, 10, 10), static_cast<long long>(XG_PLATFORM_WINDOW_LOST));
    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_PLATFORM_WINDOW_LOST));

    /* 负例⇒正例的对照：同一条查询入口，状态位真的变了 */
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_LOST, static_cast<long long>(XG_WINDOW_STATE_LOST));

    XgPlatform_Shutdown();
}

/* ── 能力缺口：后端做不到时，内核不得替它说谎 ───────────────────────────── */

/* 造一份"没有 show 能力"的后端（白盒覆盖操作表；模拟真实后端的能力缺口） */
XG_TEST(Window, BackendWithoutShowNeverReportsVisible) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    /* 白盒：拷贝当前操作表，去掉 show 与状态查询（后端两样都做不到） */
    const XgBackendOps* realOps = XgI_PlatformOps();
    CHECK(realOps != nullptr);
    XgBackendOps stub = *realOps;
    stub.windowShow = nullptr;
    stub.windowAskState = nullptr;
    XgI_PlatformSetOpsForTesting(&stub);

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 后端说"做不到映射" ⇒ **明确拒绝**（XG_UNSUPPORTED），不谎报"已显示" */
    CHECK_EQ(XgWindow_Show(window, 0u), static_cast<long long>(XG_UNSUPPORTED));
    uint32_t state = 0xFFFFFFFFu;
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, 0);

    XgI_PlatformSetOpsForTesting(nullptr);
    /* 正例：后端恢复 show 能力 ⇒ `Show` 回到 XG_OK 且**真的可见**（同入口对照） */
    CHECK_EQ(XgWindow_Show(window, 0u), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, static_cast<long long>(XG_WINDOW_STATE_VISIBLE));
    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

/* ── 状态位只有一份来源：两个公共出口必须一致 ───────────────────────────── */

XG_TEST(Window, AskStateAndAskInfoReportTheSameState) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    XgWindowInfo info;
    memset(&info, 0, sizeof(info));
    info.structSize = static_cast<int32_t>(sizeof(info));

    uint32_t state = 0xFFFFFFFFu;
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskInfo(0, &info), static_cast<long long>(XG_OK));
    CHECK_EQ(info.state, state);

    /* 显示后：可见位必须真的置上，且两个出口仍然一致 */
    CHECK_EQ(XgWindow_Show(window, 0u), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, static_cast<long long>(XG_WINDOW_STATE_VISIBLE));
    CHECK_EQ(XgWindow_AskInfo(0, &info), static_cast<long long>(XG_OK));
    CHECK_EQ(info.state, state);

    /* 隐藏后：可见位必须真的清掉，且两个出口仍然一致 */
    CHECK_EQ(XgWindow_Hide(window), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, 0);
    CHECK_EQ(XgWindow_AskInfo(0, &info), static_cast<long long>(XG_OK));
    CHECK_EQ(info.state, state);

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

XG_TEST(Window, StateDoesNotDivergeWhenBackendCannotShow) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    /* 白盒：后端会报状态、但**没有** show 能力（Backend.h 允许 op 为空） */
    const XgBackendOps* realOps = XgI_PlatformOps();
    CHECK(realOps != nullptr);
    XgBackendOps stub = *realOps;
    stub.windowShow = nullptr;
    XgI_PlatformSetOpsForTesting(&stub);

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 后端没有 show 能力 ⇒ 明确拒绝（XG_UNSUPPORTED），不谎报"已显示" */
    CHECK_EQ(XgWindow_Show(window, 0u), static_cast<long long>(XG_UNSUPPORTED));

    /* 平台说"没有映射" ⇒ 两个公共出口都必须说"没有映射"
       （旧实现里 AskInfo 读的是内核那份 ⇒ 会读出 VISIBLE=1 ⇒ 两出口分叉） */
    uint32_t state = 0xFFFFFFFFu;
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_VISIBLE, 0);

    XgWindowInfo info;
    memset(&info, 0, sizeof(info));
    info.structSize = static_cast<int32_t>(sizeof(info));
    CHECK_EQ(XgWindow_AskInfo(0, &info), static_cast<long long>(XG_OK));
    CHECK_EQ(info.state, state);
    CHECK_EQ(info.state & XG_WINDOW_STATE_VISIBLE, 0);

    XgI_PlatformSetOpsForTesting(nullptr);
    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

/* ── 窗口丢失即释放平台侧对象（不留滞留资源） ───────────────────────────── */

XG_TEST(Window, LostWindowReleasesBackendObject) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 平台侧对象确实存在（离屏绘制目标就在它里面） */
    void* backendObj = reinterpret_cast<void*>(0x1234);
    CHECK_EQ(XgI_WindowBackendObj(window, &backendObj), static_cast<long long>(XG_OK));
    CHECK(backendObj != nullptr);

    /* 平台上报窗口丢失 ⇒ 平台侧对象必须**当场释放**
       （丢失的窗口不再存活，且 Destroy 对已丢失窗口直接返回 ⇒ 不释放就会
       一直滞留到平台关闭） */
    CHECK_EQ(XgI_WindowMarkLost(window), static_cast<long long>(XG_OK));
    void* after = reinterpret_cast<void*>(0x1234);
    CHECK_EQ(XgI_WindowBackendObj(window, &after), static_cast<long long>(XG_OK));
    CHECK(after == nullptr);

    /* 幂等：重复上报不得**双释放**（否则会崩在重复 free 上） */
    CHECK_EQ(XgI_WindowMarkLost(window), static_cast<long long>(XG_OK));
    CHECK_EQ(XgI_WindowBackendObj(window, &after), static_cast<long long>(XG_OK));
    CHECK(after == nullptr);

    XgPlatform_Shutdown();
}

XG_TEST(Window, StateDoesNotDivergeWhenPlatformReportsUnknownFact) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    /* 白盒：平台报一个**内核那份副本里没有**的映射事实（最大化）——
       若 AskInfo 读的是内核副本，两个公共出口就会给出两个答案 */
    const XgBackendOps* realOps = XgI_PlatformOps();
    CHECK(realOps != nullptr);
    XgBackendOps stub = *realOps;
    stub.windowAskState = &askStateMaximized;
    XgI_PlatformSetOpsForTesting(&stub);

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 平台事实必须被如实报出（内核那份副本里没有它） */
    uint32_t state = 0u;
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));
    CHECK_EQ(state & XG_WINDOW_STATE_MAXIMIZED, static_cast<long long>(XG_WINDOW_STATE_MAXIMIZED));

    /* 两个公共出口必须一致（AskInfo 也走同一个合并） */
    XgWindowInfo info;
    memset(&info, 0, sizeof(info));
    info.structSize = static_cast<int32_t>(sizeof(info));
    CHECK_EQ(XgWindow_AskInfo(0, &info), static_cast<long long>(XG_OK));
    CHECK_EQ(info.state, state);
    CHECK_EQ(info.state & XG_WINDOW_STATE_MAXIMIZED, static_cast<long long>(XG_WINDOW_STATE_MAXIMIZED));

    XgI_PlatformSetOpsForTesting(nullptr);
    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

/* ── 跨类误传（假命中防护） ─────────────────────────────────────────────── */
XG_TEST(Window, SurfaceHandleCannotMasqueradeAsWindow) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc sdesc;
    memset(&sdesc, 0, sizeof(sdesc));
    sdesc.structSize = static_cast<int32_t>(sizeof(XgSurfaceDesc));
    sdesc.width = 64u;
    sdesc.height = 32u;
    sdesc.format = XG_SURFACE_FORMAT_R8G8B8A8;
    sdesc.usage = XG_SURFACE_USAGE_RENDER;
    sdesc.isWindow = 0u;
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&sdesc, &surface), static_cast<long long>(XG_OK));

    XgWindowDesc wdesc;
    makeWindowDesc(&wdesc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&wdesc, &window), static_cast<long long>(XG_OK));

    /* 负例：把**表面句柄**喂给窗口 API ⇒ 必须判死（分区闸门 ⇒ 不可能假命中） */
    uint32_t state = 0u;
    CHECK_EQ(XgWindow_AskState(surface, &state), static_cast<long long>(XG_STALE_HANDLE));
    int32_t x = 0;
    int32_t y = 0;
    int32_t w = 0;
    int32_t h = 0;
    CHECK_EQ(XgWindow_AskBounds(surface, &x, &y, &w, &h), static_cast<long long>(XG_STALE_HANDLE));

    /* 负例：窗口枚举入口同样不得接受表面句柄（枚举只认窗口表） */
    int32_t live = 0;
    CHECK_EQ(XgWindow_AskCount(&live), static_cast<long long>(XG_OK));
    CHECK_EQ(live, 1);
    XgWindowInfo info;
    memset(&info, 0, sizeof(info));
    info.structSize = static_cast<int32_t>(sizeof(XgWindowInfo));
    CHECK_EQ(XgWindow_AskInfo(0, &info), static_cast<long long>(XG_OK));
    CHECK_NE(static_cast<XgHandle>(info.handle), surface);

    /* 正例：真窗口句柄同一入口成功（对照） */
    CHECK_EQ(XgWindow_AskState(window, &state), static_cast<long long>(XG_OK));

    /* 反向：窗口句柄喂给表面 API 同样判死 */
    uint32_t format = 0u;
    CHECK_EQ(XgSurface_AskFormat(window, &format), static_cast<long long>(XG_STALE_HANDLE));
    CHECK_EQ(XgSurface_AskFormat(surface, &format), static_cast<long long>(XG_OK));

    CHECK_EQ(XgWindow_Destroy(window), static_cast<long long>(XG_OK));
    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    XgPlatform_Shutdown();
}

/* ── 原生句柄（无窗口后端时的诚实语义） ─────────────────────────────────── */

XG_TEST(Window, NativeHandleIsUnavailableWithoutWindowBackend) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    /* 负例：无窗口后端 ⇒ 如实报"能力缺失"，且**不写出参**（绝不返回伪指针） */
    const void* native = reinterpret_cast<const void*>(0x1234);
    CHECK_EQ(XgWindow_AskNativeHandle(window, &native), static_cast<long long>(XG_UNSUPPORTED));
    CHECK(native == reinterpret_cast<const void*>(0x1234));

    /* 同入口的另一种失败：句柄悬空 ⇒ 错误码确实不同（状态真的变了） */
    const void* staleNative = reinterpret_cast<const void*>(0x1234);
    CHECK_EQ(XgWindow_AskNativeHandle(XG_HANDLE_NULL, &staleNative),
             static_cast<long long>(XG_STALE_HANDLE));
    CHECK(staleNative == reinterpret_cast<const void*>(0x1234));

    /* 出参为空 */
    CHECK_EQ(XgWindow_AskNativeHandle(window, nullptr), static_cast<long long>(XG_BAD_PARAM));

    /* 丢失的窗口：原生句柄随平台窗口一起消失 */
    CHECK_EQ(XgI_WindowMarkLost(window), static_cast<long long>(XG_OK));
    const void* lostNative = reinterpret_cast<const void*>(0x1234);
    CHECK_EQ(XgWindow_AskNativeHandle(window, &lostNative),
             static_cast<long long>(XG_PLATFORM_WINDOW_LOST));
    CHECK(lostNative == reinterpret_cast<const void*>(0x1234));

    XgPlatform_Shutdown();
}

/* ── 枚举（白盒：公共面无窗口枚举导出，见契约缺口） ─────────────────────── */

XG_TEST(Window, EnumerationCountsLiveWindowsOnly) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    XgHandle first = XG_HANDLE_NULL;
    XgHandle second = XG_HANDLE_NULL;
    XgHandle third = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &first), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_Create(&desc, &second), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_Create(&desc, &third), static_cast<long long>(XG_OK));
    CHECK_EQ(XgI_WindowLiveCount(), 3);

    /* 公共面同口径：存活窗口数 = 3 */
    int32_t live = 0;
    CHECK_EQ(XgWindow_AskCount(&live), static_cast<long long>(XG_OK));
    CHECK_EQ(live, 3);

    /* 销毁一个 ⇒ 存活数减一（"仍有窗口存活"的权威判据） */
    CHECK_EQ(XgWindow_Destroy(second), static_cast<long long>(XG_OK));
    CHECK_EQ(XgI_WindowLiveCount(), 2);
    CHECK_EQ(XgI_WindowCount(), 2);
    CHECK_EQ(XgWindow_AskCount(&live), static_cast<long long>(XG_OK));
    CHECK_EQ(live, 2);

    /* 丢失的窗口**不再存活**（平台已销毁）：不在计数里，也不在枚举下标空间里 */
    CHECK_EQ(XgI_WindowMarkLost(third), static_cast<long long>(XG_OK));
    CHECK_EQ(XgI_WindowLiveCount(), 1);
    CHECK_EQ(XgI_WindowCount(), 2);
    CHECK_EQ(XgWindow_AskCount(&live), static_cast<long long>(XG_OK));
    CHECK_EQ(live, 1);

    /* 越界下标（内部遍历） */
    XgWindowSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    CHECK_EQ(XgI_WindowSnapshot(2, &snap), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgI_WindowSnapshot(0, &snap), static_cast<long long>(XG_OK));

    XgPlatform_Shutdown();
}

/* ── 窗口枚举（公共面 rev2：XgWindow_AskCount / XgWindow_AskInfo） ────────── */

XG_TEST(Window, PublicEnumerationReportsLiveWindows) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    desc.title = "first";
    XgHandle first = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &first), static_cast<long long>(XG_OK));

    desc.title = "second";
    desc.flags = XG_WINDOW_FLAG_RESIZABLE;
    XgHandle second = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &second), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_Show(second, 0u), static_cast<long long>(XG_OK));

    int32_t live = 0;
    CHECK_EQ(XgWindow_AskCount(&live), static_cast<long long>(XG_OK));
    CHECK_EQ(live, 2);

    /* 快照内容必须与窗口实际状态一致（值拷贝，不含标题） */
    XgWindowInfo info;
    memset(&info, 0, sizeof(info));
    info.structSize = static_cast<int32_t>(sizeof(XgWindowInfo));
    CHECK_EQ(XgWindow_AskInfo(0, &info), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<XgHandle>(info.handle), first);
    CHECK_EQ(info.flags, 0);
    CHECK_EQ(info.state & XG_WINDOW_STATE_VISIBLE, 0);
    CHECK_EQ(info.x, 10);
    CHECK_EQ(info.y, 20);
    CHECK_EQ(info.width, 640);
    CHECK_EQ(info.height, 480);

    memset(&info, 0, sizeof(info));
    info.structSize = static_cast<int32_t>(sizeof(XgWindowInfo));
    CHECK_EQ(XgWindow_AskInfo(1, &info), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<XgHandle>(info.handle), second);
    CHECK_EQ(info.flags, static_cast<long long>(XG_WINDOW_FLAG_RESIZABLE));
    CHECK_EQ(info.state & XG_WINDOW_STATE_VISIBLE,
             static_cast<long long>(XG_WINDOW_STATE_VISIBLE));

    /* 负例：index 越界 ⇒ XG_RANGE，且**不写** out（不静默返回最后一个） */
    XgWindowInfo guarded;
    memset(&guarded, 0x5A, sizeof(guarded));
    guarded.structSize = static_cast<int32_t>(sizeof(XgWindowInfo));
    const uint8_t marker = 0x5Au;
    CHECK_EQ(XgWindow_AskInfo(2, &guarded), static_cast<long long>(XG_RANGE));
    CHECK_EQ(guarded.state & 0xFFu, marker);  /* 出参未被写 */
    CHECK_EQ(guarded.width, static_cast<int32_t>(0x5A5A5A5A));

    /* 负例：负下标同样越界 */
    CHECK_EQ(XgWindow_AskInfo(-1, &guarded), static_cast<long long>(XG_RANGE));

    /* 负例：structSize 不匹配 ⇒ XG_BAD_PARAM（且不写 out） */
    XgWindowInfo badSize;
    memset(&badSize, 0x5A, sizeof(badSize));
    badSize.structSize = 3;
    CHECK_EQ(XgWindow_AskInfo(0, &badSize), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(badSize.state & 0xFFu, marker);

    /* 负例：出参为空 */
    CHECK_EQ(XgWindow_AskInfo(0, nullptr), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgWindow_AskCount(nullptr), static_cast<long long>(XG_BAD_PARAM));

    /* 正例：回到合法输入同一入口仍成功（状态真的变了） */
    memset(&info, 0, sizeof(info));
    info.structSize = static_cast<int32_t>(sizeof(XgWindowInfo));
    CHECK_EQ(XgWindow_AskInfo(0, &info), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<XgHandle>(info.handle), first);

    /* 销毁一个 ⇒ 枚举空间随之收缩，旧的最后一个下标立即越界 */
    CHECK_EQ(XgWindow_Destroy(second), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWindow_AskCount(&live), static_cast<long long>(XG_OK));
    CHECK_EQ(live, 1);
    XgWindowInfo afterDestroy;
    memset(&afterDestroy, 0, sizeof(afterDestroy));
    afterDestroy.structSize = static_cast<int32_t>(sizeof(XgWindowInfo));
    CHECK_EQ(XgWindow_AskInfo(1, &afterDestroy), static_cast<long long>(XG_RANGE));

    XgPlatform_Shutdown();
}

/* ── 能力位：离屏后端没有真实窗口后端 ───────────────────────────────────── */

XG_TEST(Window, OffscreenBackendPublishesNoNativeWindowCapability) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    /* 能力位是"能不能"的**查询**（不是错误路径反推）：
       离屏后端没有真实窗口后端 ⇒ 不得发布 XG_PLATFORM_CAP_WINDOW_NATIVE。 */
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_WINDOW_NATIVE));
    uint32_t caps = 0u;
    CHECK_EQ(XgPlatform_AskCaps(&caps), static_cast<long long>(XG_OK));
    CHECK_EQ(caps & XG_PLATFORM_CAP_WINDOW_NATIVE, 0);
    /* 对照：离屏后端确实发布了它**有**的那一位 */
    CHECK(XgPlatform_HasCap(XG_PLATFORM_CAP_SURFACE_OFFSCREEN));

    XgPlatform_Shutdown();
}

/* ── 诊断快照 ───────────────────────────────────────────────────────────── */

XG_TEST(Window, DiagnosticsListWindowsAndSurfaces) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgWindowDesc desc;
    makeWindowDesc(&desc);
    desc.title = "diag-window";
    XgHandle window = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &window), static_cast<long long>(XG_OK));

    XgSurfaceDesc sdesc;
    memset(&sdesc, 0, sizeof(sdesc));
    sdesc.structSize = static_cast<int32_t>(sizeof(XgSurfaceDesc));
    sdesc.width = 16u;
    sdesc.height = 8u;
    sdesc.format = XG_SURFACE_FORMAT_R8G8B8A8;
    sdesc.usage = XG_SURFACE_USAGE_RENDER;
    sdesc.isWindow = 0u;
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&sdesc, &surface), static_cast<long long>(XG_OK));

    char dump[2048];
    memset(dump, 0, sizeof(dump));
    int32_t len = 0;
    CHECK_EQ(XgPlatform_DumpDiagnostics(dump, static_cast<int32_t>(sizeof(dump)), &len),
             static_cast<long long>(XG_OK));
    CHECK(len > 0);
    /* 公共头承诺诊断含"窗口列表与状态、表面列表与丢失状态、输入设备列表" */
    CHECK(strstr(dump, "windows:") != nullptr);
    CHECK(strstr(dump, "diag-window") != nullptr);
    CHECK(strstr(dump, "surfaces:") != nullptr);
    CHECK(strstr(dump, "input devices:") != nullptr);

    XgPlatform_Shutdown();
}
