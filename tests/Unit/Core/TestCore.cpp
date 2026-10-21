/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestCore.cpp
 *  模块:   tests（单元测试） / core（L0 底座）
 *  职责:   L0 Core 契约的单元测试（状态码/句柄/内存/线程/对象表）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **测"坏路径"比测"好路径"更重要**：GUI 内核的线上事故几乎全部来自
 *      边界条件（空句柄、错线程、容量不足、配额超限）。本文件刻意把重心放在
 *      错误码与失败语义上，而非"正常流程能跑通"。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、core/internal/store（仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/XGUI.h"

extern "C" {
#include "Core/Internal/Store.h"
}

namespace {

/// 创建一个测试对象（经内部对象表），返回句柄；失败返回 XG_HANDLE_NULL。
XgHandle makeObject(XgClass cls) {
    XgHandle h = XG_HANDLE_NULL;
    if (XgStore_Create(cls, XG_THREAD_INVALID, &h) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    return h;
}

} // namespace

/* ── 状态码 ─────────────────────────────────────────────────────────────── */

XG_TEST(Core, StatusOkIsZero) {
    CHECK_EQ(XG_OK, 0);
    CHECK(XG_SUCCEEDED(XG_OK));
    CHECK(!XG_SUCCEEDED(XG_BAD_PARAM));
}

XG_TEST(Core, StatusSegmentRoundTrip) {
    const XgStatus st = XG_DRAW_IMAGE_DECODE;
    CHECK_EQ(XgStatus_Segment(st), static_cast<long long>(XG_SEG_DRAW));
    CHECK_EQ(XgStatus_Number(st), 3);
}

XG_TEST(Core, StatusSeverityPolicy) {
    /* 能力缺失 = MILD：调用方应"跳过该路径"，而不是报错重试 */
    CHECK_EQ(XgStatus_Severity(XG_NOT_IMPLEMENTED), static_cast<long long>(XG_SEV_MILD));
    CHECK_EQ(XgStatus_Severity(XG_UNSUPPORTED), static_cast<long long>(XG_SEV_MILD));
    /* 真实失败 = SERIOUS */
    CHECK_EQ(XgStatus_Severity(XG_BAD_PARAM), static_cast<long long>(XG_SEV_SERIOUS));
    /* OOM = FATAL：内核状态不可信 */
    CHECK_EQ(XgStatus_Severity(XG_OOM), static_cast<long long>(XG_SEV_FATAL));
    CHECK_EQ(XgStatus_Severity(XG_OK), static_cast<long long>(XG_SEV_NONE));
}

XG_TEST(Core, StatusTextNeverNull) {
    /* 诊断路径上不得再失败：文本恒非 NULL */
    CHECK(XgStatus_Text(XG_OK) != nullptr);
    CHECK(XgStatus_Text(XG_BAD_PARAM) != nullptr);
    /* 未登记码 → 哨兵文本 */
    const char* unknown = XgStatus_Text(XG_MAKE_STATUS(0x0FFE, 0x7FFF));
    CHECK(unknown != nullptr);
    CHECK(std::string(unknown) == std::string("XG_UNKNOWN"));
}

XG_TEST(Core, StatusUnregisteredDefaultsSerious) {
    /* 未登记码不得被判为温和——那等于替漏登记的代码路径开脱 */
    CHECK_EQ(XgStatus_Severity(XG_MAKE_STATUS(0x0FFE, 1234)),
             static_cast<long long>(XG_SEV_SERIOUS));
}

/* ── 句柄 ───────────────────────────────────────────────────────────────── */

XG_TEST(Core, HandleRoundTrip) {
    const XgHandle h = XgHandle_Make(0x12345678u, 0x9Au, 0x000ABCDEu);
    CHECK_EQ(XgHandle_AskSlot(h), 0x12345678u);
    CHECK_EQ(XgHandle_AskGen(h), 0x9Au);
    CHECK_EQ(XgHandle_AskPartition(h), 0x000ABCDEu);
}

XG_TEST(Core, HandleNullIsZero) {
    CHECK(XgHandle_IsNull(XG_HANDLE_NULL));
    CHECK(!XgHandle_IsNull(XgHandle_Make(1u, 1u, 0u)));
}

XG_TEST(Core, HandleEqualIncludesGeneration) {
    const XgHandle a = XgHandle_Make(7u, 1u, 0u);
    const XgHandle b = XgHandle_Make(7u, 2u, 0u);
    /* 同槽不同世代 ⇒ 不等（ABA 防护的语义基础） */
    CHECK(!XgHandle_Equal(a, b));
    CHECK(XgHandle_Equal(a, XgHandle_Make(7u, 1u, 0u)));
}

/* ── 对象表 ─────────────────────────────────────────────────────────────── */

XG_TEST(Core, StoreCreateResolveDestroy) {
    const XgHandle h = makeObject(XG_CLASS_OBJECT);
    CHECK(!XgHandle_IsNull(h));

    XgClass cls = XG_CLASS_INVALID;
    CHECK_EQ(XgObject_Class(h, &cls), static_cast<long long>(XG_OK));
    CHECK_EQ(static_cast<long long>(cls), static_cast<long long>(XG_CLASS_OBJECT));

    CHECK_EQ(XgStore_Destroy(h), static_cast<long long>(XG_OK));
}

XG_TEST(Core, StoreStaleHandleDetected) {
    const XgHandle h = makeObject(XG_CLASS_OBJECT);
    CHECK_EQ(XgStore_Destroy(h), static_cast<long long>(XG_OK));

    /* 悬空句柄必须被**判为错误**，而不是 UB */
    XgClass cls = XG_CLASS_INVALID;
    CHECK_EQ(XgObject_Class(h, &cls), static_cast<long long>(XG_STALE_HANDLE));
}

XG_TEST(Core, StoreAbaProtection) {
    /* 删除后槽位被复用 ⇒ 旧句柄必然失配 */
    const XgHandle old = makeObject(XG_CLASS_OBJECT);
    CHECK_EQ(XgStore_Destroy(old), static_cast<long long>(XG_OK));
    const XgHandle fresh = makeObject(XG_CLASS_OBJECT);

    XgClass cls = XG_CLASS_INVALID;
    CHECK_EQ(XgObject_Class(old, &cls), static_cast<long long>(XG_STALE_HANDLE));
    CHECK_EQ(XgObject_Class(fresh, &cls), static_cast<long long>(XG_OK));
}

XG_TEST(Core, StoreClassMismatchRejected) {
    const XgHandle h = makeObject(XG_CLASS_OBJECT);
    const XgSlot* slot = nullptr;
    CHECK_EQ(XgStore_Resolve(h, XG_CLASS_WIDGET, &slot),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgStore_Resolve(h, XG_CLASS_OBJECT, &slot), static_cast<long long>(XG_OK));
    XgStore_Destroy(h);
}

/* ── 内存与 Arena ───────────────────────────────────────────────────────── */

XG_TEST(Core, MemAllocFree) {
    void* p = nullptr;
    CHECK_EQ(XgMem_Alloc(64, &p), static_cast<long long>(XG_OK));
    CHECK(p != nullptr);
    XgMem_Free(p);
}

XG_TEST(Core, MemAllocZeroSize) {
    void* p = reinterpret_cast<void*>(0x1);
    CHECK_EQ(XgMem_Alloc(0, &p), static_cast<long long>(XG_OK));
    CHECK(p == nullptr);
}

XG_TEST(Core, MemAllocNullOutRejected) {
    CHECK_EQ(XgMem_Alloc(16, nullptr), static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(Core, ArenaAllocAndReset) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), static_cast<long long>(XG_OK));
    CHECK(arena != nullptr);

    void* p = nullptr;
    CHECK_EQ(XgArena_Alloc(arena, 100, &p), static_cast<long long>(XG_OK));
    CHECK(p != nullptr);

    size_t used = 0;
    size_t peak = 0;
    XgArena_AskUsage(arena, &used, &peak);
    CHECK(used >= 100);

    XgArena_Reset(arena);
    XgArena_AskUsage(arena, &used, &peak);
    CHECK(used < 100);

    XgArena_Destroy(arena);
}

XG_TEST(Core, ArenaQuotaEnforced) {
    XgArena* arena = nullptr;
    /* 配额是防炸弹输入的第一道闸门：超限必须**拒绝**，不能无限增长 */
    CHECK_EQ(XgArena_Create(1024, &arena), static_cast<long long>(XG_OK));

    void* p = nullptr;
    XgStatus st = XG_OK;
    for (int i = 0; i < 1000; ++i) {
        st = XgArena_Alloc(arena, 64, &p);
        if (st != XG_OK) {
            break;
        }
    }
    CHECK_EQ(st, static_cast<long long>(XG_OOM));

    XgArena_Destroy(arena);
}

XG_TEST(Core, ArenaSetCapacityRejectsShrinkBelowUsage) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0, &arena), static_cast<long long>(XG_OK));
    void* p = nullptr;
    CHECK_EQ(XgArena_Alloc(arena, 4096, &p), static_cast<long long>(XG_OK));
    /* 下调到低于当前用量会破坏活指针语义 ⇒ 拒绝 */
    CHECK_EQ(XgArena_SetCapacity(arena, 16), static_cast<long long>(XG_RANGE));
    XgArena_Destroy(arena);
}

/* ── 线程 ───────────────────────────────────────────────────────────────── */

XG_TEST(Core, ThreadIdStable) {
    const XgThreadId a = XgThread_Current();
    const XgThreadId b = XgThread_Current();
    CHECK(a != XG_THREAD_INVALID);
    CHECK_EQ(a, b);
}

XG_TEST(Core, ThreadMainIsCurrentOnMainThread) {
    CHECK(XgThread_IsMain(XgThread_Main()));
    CHECK(XgThread_IsMain(XgThread_Current()));
}

XG_TEST(Core, ThreadAffinityAssertion) {
    CHECK_EQ(XgThread_AssertAffinity(XgThread_Current()), static_cast<long long>(XG_OK));
    /* 无亲和限制的哨兵必须放行（immutable 数据） */
    CHECK_EQ(XgThread_AssertAffinity(XG_THREAD_INVALID), static_cast<long long>(XG_OK));
    /* 错的线程必须是**可判定的错误**，不是 UB */
    CHECK_EQ(XgThread_AssertAffinity(XgThread_Current() + 1),
             static_cast<long long>(XG_WRONG_THREAD));
}

XG_TEST(Core, ThreadNameRoundTrip) {
    CHECK_EQ(XgThread_SetName("xguitest"), static_cast<long long>(XG_OK));
    char buf[64] = {0};
    int32_t len = 0;
    CHECK_EQ(XgThread_Name(XgThread_Current(), buf, static_cast<int32_t>(sizeof(buf)), &len),
             static_cast<long long>(XG_OK));
    CHECK(std::string(buf) == std::string("xguitest"));
    CHECK_EQ(len, 8);
}

/* ── 版本 ───────────────────────────────────────────────────────────────── */

XG_TEST(Core, VersionMatchesMacros) {
    int32_t major = -1;
    int32_t minor = -1;
    int32_t patch = -1;
    XgVersion_Ask(&major, &minor, &patch);
    CHECK_EQ(major, XGUI_VERSION_MAJOR);
    CHECK_EQ(minor, XGUI_VERSION_MINOR);
    CHECK_EQ(patch, XGUI_VERSION_PATCH);
}
