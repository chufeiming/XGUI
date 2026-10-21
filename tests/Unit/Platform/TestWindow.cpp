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
 *
 *      **窗口丢失是状态迁移**：平台销毁窗口后，句柄仍可查询，但改变平台状态
 *      的操作必须失败 ⇒ 本文件用私有入口 `XgI_WindowMarkLost` 模拟平台上报，
 *      逐条验证"可查 / 不可改"的分野。
 *
 *      **跨类误传必须判死**：窗口表与表面表同属分区 1（共享组 G-1）⇒ 槽位
 *      空间必须不相交。用例把**表面句柄**喂给窗口 API，必须得到
 *      XG_STALE_HANDLE（而不是"静默命中别人的对象"）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（平台公共头）、platform/internal/surfaceimpl（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例专门验证跨线程访问被拒）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L1 平台抽象真实实现：窗口层）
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
    desc->parent = 0u;
    desc->surfaceFormat = XG_SURFACE_FORMAT_R8G8B8A8;
}

/* 短句柄：公共头 XgWindowDesc::parent 是 uint32_t，装不下 64 位句柄 */
uint32_t shortId(XgHandle handle) {
    return static_cast<uint32_t>(handle & 0xFFFFFFFFu);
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

    /* 逻辑父子：父窗口以"短句柄"给出（公共头字段是 uint32_t） */
    desc.parent = shortId(parent);
    desc.title = "child";
    XgHandle child = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &child), static_cast<long long>(XG_OK));
    CHECK(child != XG_HANDLE_NULL);
    CHECK_NE(child, parent);

    /* 父子关系必须被记录（白盒：公共面无"查父窗口"导出） */
    XgWindowSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    CHECK_EQ(XgI_WindowSnapshot(1, &snap), static_cast<long long>(XG_OK));
    CHECK(XgHandle_Equal(snap.parent, parent));

    /* 负例：父短句柄不存在 ⇒ XG_STALE_HANDLE（不猜、不挂错父） */
    desc.parent = 0xDEADBEEFu;
    XgHandle orphan = XG_HANDLE_NULL;
    CHECK_EQ(XgWindow_Create(&desc, &orphan), static_cast<long long>(XG_STALE_HANDLE));
    CHECK(orphan == XG_HANDLE_NULL);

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

    /* 负例：把**表面句柄**喂给窗口 API ⇒ 必须判死（槽位空间不相交 ⇒ 不可能假命中） */
    uint32_t state = 0u;
    CHECK_EQ(XgWindow_AskState(surface, &state), static_cast<long long>(XG_STALE_HANDLE));
    int32_t x = 0;
    int32_t y = 0;
    int32_t w = 0;
    int32_t h = 0;
    CHECK_EQ(XgWindow_AskBounds(surface, &x, &y, &w, &h), static_cast<long long>(XG_STALE_HANDLE));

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

    /* 销毁一个 ⇒ 存活数减一（"仍有窗口存活"的权威判据） */
    CHECK_EQ(XgWindow_Destroy(second), static_cast<long long>(XG_OK));
    CHECK_EQ(XgI_WindowLiveCount(), 2);
    CHECK_EQ(XgI_WindowCount(), 2);

    /* 丢失的窗口**不再存活**（平台已销毁），但仍可被枚举到 */
    CHECK_EQ(XgI_WindowMarkLost(third), static_cast<long long>(XG_OK));
    CHECK_EQ(XgI_WindowLiveCount(), 1);
    CHECK_EQ(XgI_WindowCount(), 2);

    /* 越界下标 */
    XgWindowSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    CHECK_EQ(XgI_WindowSnapshot(2, &snap), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgI_WindowSnapshot(0, &snap), static_cast<long long>(XG_OK));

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
