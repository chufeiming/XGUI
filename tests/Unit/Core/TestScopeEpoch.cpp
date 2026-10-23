/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestScopeEpoch.cpp
 *  模块:   tests（单元测试） / core（L0 底座） / scope（作用域代号引擎）
 *  职责:   作用域代号引擎的判据护栏：进出、代号唯一性、嵌套、深度限额、登记与失效
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **这个引擎的全部价值在于"宿主能重新校验"**：作用域退出 ⇒ 对象被销毁 ⇒ 句柄解析
 *      返回 `XG_STALE_HANDLE` ⇒ 10 篇 §4.2 / F-17 的"嵌套结束后重新校验"才有东西可
 *      校验。本文件把"哪一次退出该失效哪些对象"逐条钉死。
 *
 *      **销毁回调是测试替身**：引擎只负责"何时调、按什么顺序调"，不负责"怎么销毁"
 *      ⇒ 替身只记录（句柄、上下文、次序）⇒ 顺序与归属可判，而真实销毁由各层负责。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（内部头 Core/Internal/Scope.h；白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例结束时作用域栈为空（复位后无残留）
 *  线程:   单线程（另有一条用例起辅助线程验证线程私有性）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：跨层作用域代号引擎的判据）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Core/Internal/Scope.h"

#include <thread>

namespace {

/// 销毁回调的记录条数上限（替身只记前若干条）。
constexpr int kMaxRecords = 64;

/// 一条销毁记录。
struct DestroyRecord {
    XgHandle handle;  ///< 被销毁的句柄
    void*    user;    ///< 登记时传入的上下文
    int      seq;     ///< 调用次序（用于验证"逆序销毁"）
};

DestroyRecord gRecords[kMaxRecords];  ///< 销毁记录
int           gRecordCount = 0;       ///< 已记录条数
int           gSeq = 0;              ///< 调用次序计数器

/// 清空销毁记录。
void resetRecords() {
    gRecordCount = 0;
    gSeq = 0;
}

/// 销毁回调替身：只记录，不真的销毁。
void recordDestroy(XgHandle h, void* user) {
    if (gRecordCount < kMaxRecords) {
        gRecords[gRecordCount].handle = h;
        gRecords[gRecordCount].user = user;
        gRecords[gRecordCount].seq = gSeq;
        gSeq += 1;
        gRecordCount += 1;
    }
}

/// 销毁回调里重入压入作用域的结果（供判据读取）。
XgStatus gReentrantPushStatus = XG_OK;

/// 销毁回调：在回调里尝试压入一层作用域（应当被拒绝）。
void reentrantDestroy(XgHandle h, void* user) {
    (void)h;
    (void)user;
    XgScopeEpoch epoch = 0;
    gReentrantPushStatus = XgI_Scope_Push(&epoch);
}

}  // namespace

XG_TEST(Core, ScopePushPopBasics) {
    XgI_Scope_Reset();
    CHECK_EQ(XgI_Scope_Depth(), 0);
    CHECK_EQ(XgI_Scope_Current(), XG_SCOPE_NO_EPOCH);

    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), XG_OK);
    CHECK(epoch != XG_SCOPE_NO_EPOCH);
    CHECK_EQ(XgI_Scope_Depth(), 1);
    CHECK_EQ(XgI_Scope_Current(), epoch);

    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK_EQ(XgI_Scope_Depth(), 0);
    CHECK_EQ(XgI_Scope_Current(), XG_SCOPE_NO_EPOCH);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopePushRejectsNullOut) {
    XgI_Scope_Reset();
    /* 失败不写出参：空指针直接判红，且栈不变 */
    CHECK_EQ(XgI_Scope_Push(nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgI_Scope_Depth(), 0);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopeEpochIsUniquePerScope) {
    XgI_Scope_Reset();
    XgScopeEpoch first = 0;
    XgScopeEpoch second = 0;
    CHECK_EQ(XgI_Scope_Push(&first), XG_OK);
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK_EQ(XgI_Scope_Push(&second), XG_OK);
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    /* 代号是失效凭据 ⇒ 撞号会让两个作用域的对象互相误伤 ⇒ 必须唯一 */
    CHECK(first != second);
    CHECK(first != XG_SCOPE_NO_EPOCH);
    CHECK(second != XG_SCOPE_NO_EPOCH);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopeNestedRestoresParentEpoch) {
    XgI_Scope_Reset();
    XgScopeEpoch outer = 0;
    XgScopeEpoch inner = 0;
    CHECK_EQ(XgI_Scope_Push(&outer), XG_OK);
    CHECK_EQ(XgI_Scope_Push(&inner), XG_OK);
    CHECK_EQ(XgI_Scope_Depth(), 2);
    CHECK_EQ(XgI_Scope_Current(), inner);
    CHECK(inner != outer);
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    /* 内层退出 ⇒ 回到外层代号（外层的对象还不该失效） */
    CHECK_EQ(XgI_Scope_Depth(), 1);
    CHECK_EQ(XgI_Scope_Current(), outer);
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK_EQ(XgI_Scope_Current(), XG_SCOPE_NO_EPOCH);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopeDepthLimitFailsLoudly) {
    XgI_Scope_Reset();
    XgScopeEpoch epoch = 0;
    for (uint32_t i = 0; i < XG_SCOPE_MAX_DEPTH; ++i) {
        CHECK_EQ(XgI_Scope_Push(&epoch), XG_OK);
    }
    CHECK_EQ(XgI_Scope_Depth(), XG_SCOPE_MAX_DEPTH);
    const XgScopeEpoch before = XgI_Scope_Current();
    XgScopeEpoch overflow = 0;
    /* 超限 ⇒ 响亮失败（XG_OVERFLOW），且栈与当前代号都不变 */
    CHECK_EQ(XgI_Scope_Push(&overflow), XG_OVERFLOW);
    CHECK_EQ(XgI_Scope_Depth(), XG_SCOPE_MAX_DEPTH);
    CHECK_EQ(XgI_Scope_Current(), before);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopePopWithoutPushFails) {
    XgI_Scope_Reset();
    /* 没有作用域可弹 ⇒ 响亮失败（不静默吞掉） */
    CHECK_EQ(XgI_Scope_Pop(), XG_BAD_PARAM);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopeRegisterInvalidatesOnPop) {
    XgI_Scope_Reset();
    resetRecords();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), XG_OK);
    int marker = 7;
    CHECK_EQ(XgI_Scope_Register(XG_HANDLE_NULL, &recordDestroy, &marker), XG_OK);
    CHECK_EQ(XgI_Scope_RegisteredCount(), 1);
    CHECK_EQ(gRecordCount, 0);
    /* 作用域退出 ⇒ 登记的对象失效（销毁回调被调用） */
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK_EQ(gRecordCount, 1);
    CHECK(gRecords[0].user == &marker);
    CHECK_EQ(XgI_Scope_RegisteredCount(), 0);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopeRegisterOutsideScopeIsNoop) {
    XgI_Scope_Reset();
    resetRecords();
    int marker = 3;
    /* 没有作用域 ⇒ 登记是空操作（对象不受任何作用域约束） */
    CHECK_EQ(XgI_Scope_Register(XG_HANDLE_NULL, &recordDestroy, &marker), XG_OK);
    CHECK_EQ(XgI_Scope_RegisteredCount(), 0);
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), XG_OK);
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK_EQ(gRecordCount, 0);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopeNestedOnlyInnerInvalidated) {
    XgI_Scope_Reset();
    resetRecords();
    XgScopeEpoch outer = 0;
    XgScopeEpoch inner = 0;
    int outerMarker = 1;
    int innerMarker = 2;
    CHECK_EQ(XgI_Scope_Push(&outer), XG_OK);
    CHECK_EQ(XgI_Scope_Register(XG_HANDLE_NULL, &recordDestroy, &outerMarker), XG_OK);
    CHECK_EQ(XgI_Scope_Push(&inner), XG_OK);
    CHECK_EQ(XgI_Scope_Register(XG_HANDLE_NULL, &recordDestroy, &innerMarker), XG_OK);
    /* 内层退出 ⇒ 只失效内层创建的对象 */
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK_EQ(gRecordCount, 1);
    CHECK(gRecords[0].user == &innerMarker);
    /* 外层退出 ⇒ 外层创建的对象才失效 */
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK_EQ(gRecordCount, 2);
    CHECK(gRecords[1].user == &outerMarker);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopeRegisterDestroysInReverseOrder) {
    XgI_Scope_Reset();
    resetRecords();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), XG_OK);
    int first = 10;
    int second = 20;
    int third = 30;
    CHECK_EQ(XgI_Scope_Register(XG_HANDLE_NULL, &recordDestroy, &first), XG_OK);
    CHECK_EQ(XgI_Scope_Register(XG_HANDLE_NULL, &recordDestroy, &second), XG_OK);
    CHECK_EQ(XgI_Scope_Register(XG_HANDLE_NULL, &recordDestroy, &third), XG_OK);
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    CHECK_EQ(gRecordCount, 3);
    /* 逆序销毁（后创建的先销毁 ⇒ 子先于父 ⇒ 父的子树拆除不会碰到已释放的子） */
    CHECK(gRecords[0].user == &third);
    CHECK(gRecords[1].user == &second);
    CHECK(gRecords[2].user == &first);
    CHECK(gRecords[0].seq < gRecords[1].seq);
    CHECK(gRecords[1].seq < gRecords[2].seq);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopeRegisterLimitFailsLoudly) {
    XgI_Scope_Reset();
    resetRecords();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), XG_OK);
    int marker = 1;
    /* 填满登记区（循环体内**不**逐条断言：那是把"断言数"当进度指标灌水 ⇒
     * 进度事实源必须如实 ⇒ 只断言"填满前不失败"与"填满后响亮失败"）。 */
    XgStatus st = XG_OK;
    for (uint32_t i = 0; i < XG_SCOPE_MAX_REGISTRY; ++i) {
        st = XgI_Scope_Register(XG_HANDLE_NULL, &recordDestroy, &marker);
        if (st != XG_OK) {
            break;
        }
    }
    CHECK_EQ(st, XG_OK);
    CHECK_EQ(XgI_Scope_RegisteredCount(), XG_SCOPE_MAX_REGISTRY);
    /* 登记区已满 ⇒ 响亮失败且**未登记**（调用方据此销毁刚建的对象） */
    CHECK_EQ(XgI_Scope_Register(XG_HANDLE_NULL, &recordDestroy, &marker), XG_OVERFLOW);
    CHECK_EQ(XgI_Scope_RegisteredCount(), XG_SCOPE_MAX_REGISTRY);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopeRegisterRejectsNullDestroy) {
    XgI_Scope_Reset();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), XG_OK);
    /* 销毁回调为空 ⇒ 参数非法（不得登记一个"没人负责销毁"的对象） */
    CHECK_EQ(XgI_Scope_Register(XG_HANDLE_NULL, nullptr, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgI_Scope_RegisteredCount(), 0);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopeIsThreadPrivate) {
    XgI_Scope_Reset();
    XgScopeEpoch mainEpoch = 0;
    CHECK_EQ(XgI_Scope_Push(&mainEpoch), XG_OK);

    XgScopeEpoch otherEpoch = 0;
    uint32_t otherDepth = 99u;
    XgScopeEpoch otherCurrent = 99u;
    std::thread worker([&]() {
        otherDepth = XgI_Scope_Depth();
        otherCurrent = XgI_Scope_Current();
        (void)XgI_Scope_Push(&otherEpoch);
        (void)XgI_Scope_Pop();
    });
    worker.join();

    /* 别的线程看不到本线程的作用域（作用域是线程私有的栈帧） */
    CHECK_EQ(otherDepth, 0);
    CHECK_EQ(otherCurrent, XG_SCOPE_NO_EPOCH);
    CHECK(otherEpoch != XG_SCOPE_NO_EPOCH);
    /* 代号进程内唯一 ⇒ 两个线程的作用域不会撞号 */
    CHECK(otherEpoch != mainEpoch);
    /* 本线程的作用域不受别的线程影响 */
    CHECK_EQ(XgI_Scope_Depth(), 1);
    CHECK_EQ(XgI_Scope_Current(), mainEpoch);
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    XgI_Scope_Reset();
}

XG_TEST(Core, ScopeResetClearsStack) {
    XgI_Scope_Reset();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), XG_OK);
    CHECK_EQ(XgI_Scope_Depth(), 1);
    XgI_Scope_Reset();
    CHECK_EQ(XgI_Scope_Depth(), 0);
    CHECK_EQ(XgI_Scope_Current(), XG_SCOPE_NO_EPOCH);
}

XG_TEST(Core, ScopeRejectsReentrantPushInsideDestroy) {
    XgI_Scope_Reset();
    gReentrantPushStatus = XG_OK;
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgI_Scope_Push(&epoch), XG_OK);
    int marker = 5;
    CHECK_EQ(XgI_Scope_Register(XG_HANDLE_NULL, &reentrantDestroy, &marker), XG_OK);
    CHECK_EQ(XgI_Scope_Pop(), XG_OK);
    /* 销毁回调里重入压入 ⇒ 拒绝（XG_BUSY），且作用域栈没有被回调破坏 */
    CHECK_EQ(gReentrantPushStatus, XG_BUSY);
    CHECK_EQ(XgI_Scope_Depth(), 0);
    CHECK_EQ(XgI_Scope_Current(), XG_SCOPE_NO_EPOCH);
    XgI_Scope_Reset();
}
