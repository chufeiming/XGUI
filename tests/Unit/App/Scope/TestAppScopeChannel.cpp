/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestAppScopeChannel.cpp
 *  模块:   tests（单元测试） / app（L9 应用与扩展） / scope（作用域登记通道）
 *  职责:   L9 登记通道与**公共作用域面**的对接判据（类型统一 ＋ 绑定点显式 ＋ 生产接线）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件只看 L9 这一段**：通道的**类型**（与公共面 `XgScope_Register` 逐字同
 *      签名）、**绑定点**（显式、可读出）、**登记动作**（确实发生）、**销毁适配器**
 *      （登记进来的对象在作用域退出时被销毁）、**生产接线**（应用初始化路径真的绑了）
 *      —— 五件事逐条钉死。生产接线一例另钉死**"首次 vs 后续"**这条真实语义差异：
 *      **本进程内首次创建**的应用实例是根对象（**不参与**作用域失效）；此后创建的实例
 *      **若在活动作用域内创建**则**参与**作用域失效（作用域退出 ⇒ 被销毁 ⇒ 句柄悬空）。
 *
 *      **替身而非引擎**（前三例）：登记通道在替身里是**公共契约同签名**的函数指针
 *      ⇒ 判据与"公共面引擎本体是否已落地"**无关** ⇒ 本文件的这三例在任何一棵树上
 *      都成立；**生产接线一例**则用**真实引擎**（`XgScope_Push` / `XgScope_Pop`）走
 *      端到端 ⇒ 它证明的是"生产路径 ⇒ 公共面 ⇒ L9 对象失效"这条链真的通了。
 *
 *      **每例自带前置复位、末例自带收尾复位**：登记通道是**进程级**接线位 ⇒ 别的用例
 *      （或生产路径）可能改过它 ⇒ 每例开头**显式**设定自己需要的前置态 ⇒ 本文件与其它
 *      文件的**执行顺序无关**（不依赖"默认态"这种可能被污染的东西）；末例收尾**显式
 *      解绑** ＋ 紧随其后的一条**复位判据** ⇒ 通道状态被显式复位，不留跨文件污染。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（内部头 App/Internal/ 下的头；白盒）＋公共头 XGUI/Core/Scope.h
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例结束时作用域栈为空；登记通道状态被显式复位（不留跨用例与跨文件污染）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-C 同构：L9 登记通道接公共作用域面的判据）
 *      2026-10-24  rev2  **C1 判据去恒真**：应用实例创建**移入活动作用域之内**，并把
 *                      "根对象不参与作用域失效"这条**恒真**断言拆成两条**可判红**的
 *                      断言——① 本进程内**首次创建**的实例 ⇒ 作用域退出后**仍存活**
 *                      （`XgApplication_Destroy` 返回 `XG_OK`）；② 首个实例销毁后
 *                      **再创建**的实例（仍在活动作用域内创建）⇒ 作用域退出后
 *                      **被销毁**（句柄解析失败 ＋ `XgApplication_Destroy` 返回
 *                      `XG_STALE_HANDLE`）⇒ "首次 vs 后续"这条真实语义差异由判据承重。
 *                      **C4 收尾复位**：末例收尾**显式解绑** ＋ 新增一条复位判据
 *                      （通道是进程级单例 ⇒ 残留态会被后续测试文件继承 ⇒ 顺序依赖）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include "App/Internal/AppScope.h"
#include "App/Internal/AppStore.h"
#include "Core/Internal/Scope.h"

#include "XGUI/App/Application.h"

namespace {

/// 登记通道替身：记录"登记动作确实发生"（**公共契约同签名** ⇒ 绑定处零转型）。
int              gRegisterCalls = 0;
XgHandle         gRegisterHandle = XG_HANDLE_NULL;
XgScopeDestroyFn gRegisterDestroy = nullptr;
void*            gRegisterUser = nullptr;

XgStatus recordingRegister(XgHandle h, XgScopeDestroyFn destroy, void* user) {
    gRegisterCalls += 1;
    gRegisterHandle = h;
    gRegisterDestroy = destroy;
    gRegisterUser = user;
    return XG_OK;
}

/// 作用域引擎替身：只登记，退出作用域时按登记逆序调用销毁回调。
int              gEngineCalls = 0;
XgHandle         gEngineHandle = XG_HANDLE_NULL;
XgScopeDestroyFn gEngineDestroy = nullptr;
void*            gEngineUser = nullptr;
bool             gEngineHas = false;
int              gEnginePopCount = 0;

XgStatus engineRegister(XgHandle h, XgScopeDestroyFn destroy, void* user) {
    gEngineCalls += 1;
    gEngineHas = true;
    gEngineHandle = h;
    gEngineDestroy = destroy;
    gEngineUser = user;
    return XG_OK;
}

/// "退出作用域"：调用登记进来的销毁回调（与真实引擎同语义：逆序、一次）。
void enginePop(void) {
    gEnginePopCount += 1;
    if (!gEngineHas) {
        return;
    }
    gEngineHas = false;
    if (gEngineDestroy != nullptr) {
        gEngineDestroy(gEngineHandle, gEngineUser);
    }
}

/// 句柄是否仍然有效（L9 槽位解析）。
bool handleAlive(XgHandle h) {
    XgAppSlot* slot = nullptr;
    return XgI_AppStore_Resolve(h, XG_APP_OBJ_NONE, &slot) == XG_OK;
}

/// 复位替身记录（每个用例开头调用 ⇒ 用例之间零污染）。
void resetDoubles(void) {
    gRegisterCalls = 0;
    gRegisterHandle = XG_HANDLE_NULL;
    gRegisterDestroy = nullptr;
    gRegisterUser = nullptr;
    gEngineCalls = 0;
    gEngineHandle = XG_HANDLE_NULL;
    gEngineDestroy = nullptr;
    gEngineUser = nullptr;
    gEngineHas = false;
    gEnginePopCount = 0;
}

/// 解除接线（用例收尾 ⇒ 不留跨用例污染）。
void unbindAll(void) {
    XgI_AppScope_SetRegisterFn(nullptr);
}

}  // namespace

XG_TEST(App, ScopeChannelBindsToPublicContract) {
    resetDoubles();
    unbindAll();

    /* 复位后的态：通道**未绑定** ⇒ 登记是空操作 */
    CHECK(XgI_AppScope_AskRegisterFn() == nullptr);

    /* 显式绑定 ⇒ 通道**就是**公共面 `XgScope_Register`：
     *   两者是**同一个函数指针** ⇒ 类型同一 ⇒ 绑定处**零转型、零手写原型**。 */
    XgI_AppScope_BindPublicScope();
    CHECK(XgI_AppScope_AskRegisterFn() == &XgScope_Register);

    unbindAll();
    CHECK(XgI_AppScope_AskRegisterFn() == nullptr);
}

XG_TEST(App, ScopeRegistrationActuallyHappens) {
    resetDoubles();
    unbindAll();
    /* 通道替身用**公共契约同签名**写成 ⇒ 能直接绑上（这本身就是"类型同一"的证据） */
    XgI_AppScope_SetRegisterFn(&recordingRegister);

    XgHandle handle = XG_HANDLE_NULL;
    CHECK_EQ(XgI_AppStore_Create(XG_APP_OBJ_LOCALE, &handle), XG_OK);
    CHECK(handleAlive(handle));

    /* 登记动作**确实发生** ⇒ 替身被调用，且拿到的是对象的句柄 */
    CHECK_EQ(gRegisterCalls, 1);
    CHECK(gRegisterHandle == handle);
    /* 交给公共面的是 L9 的销毁适配器（**公共** `XgScopeDestroyFn` 类型 ⇒ 零转型） */
    CHECK(gRegisterDestroy != nullptr);
    /* L9 的销毁适配器不需要额外上下文 ⇒ user 为空 */
    CHECK(gRegisterUser == nullptr);

    unbindAll();
    (void)XgI_AppStore_Destroy(handle);
}

XG_TEST(App, ScopeRegisteredObjectIsDestroyedOnScopeExit) {
    resetDoubles();
    unbindAll();
    XgI_AppScope_SetRegisterFn(&engineRegister);

    XgHandle handle = XG_HANDLE_NULL;
    CHECK_EQ(XgI_AppStore_Create(XG_APP_OBJ_LOCALE, &handle), XG_OK);
    CHECK_EQ(gEngineCalls, 1);
    CHECK(handleAlive(handle));

    /* 作用域退出 ⇒ 登记进来的对象被销毁 ⇒ 句柄悬空 */
    enginePop();
    CHECK_EQ(gEnginePopCount, 1);
    CHECK(!handleAlive(handle));

    unbindAll();
}

XG_TEST(App, ScopeProductionPathBindsPublicScope) {
    resetDoubles();
    unbindAll();
    XgI_Scope_Reset();
    XgI_App_ResetAll();

    /* ★ **生产接线**（L9 相对 L7 的唯一差异）：先**解绑** ⇒ 随后的"已绑定"只可能
     *   是**生产路径自己绑的**（不是别的用例留下的残留）。 */
    CHECK(XgI_AppScope_AskRegisterFn() == nullptr);

    XgAppConfig config;
    memset(&config, 0, sizeof(config));
    config.structSize = static_cast<int32_t>(sizeof(XgAppConfig));

    /* ── ① **本进程内首次创建**的应用实例（**根对象**） ──────────────────────
     *   实例是在**活动作用域之内**创建的，但此刻通道**未绑定** ⇒
     *   `XgI_AppScope_Register` 走"未绑定 ⇒ 空操作"分支 ⇒ 实例**不被登记**
     *   ⇒ **不参与**作用域失效 ⇒ 作用域退出后**仍存活**。
     *   ⚠ **本条不是恒真断言**：若把生产绑定点挪到 `XgI_AppStore_Create` **之前**
     *     （实例建成之前），通道在实例创建时**已绑定** ⇒ 实例被登记 ⇒ 作用域退出时
     *     被销毁 ⇒ 本条与 ② 一起变红。 */
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgScope_Push(&epoch), XG_OK);
    XgApplication appFirst = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &appFirst), XG_OK);

    /* 应用初始化路径 ⇒ 通道绑到了**公共面**（**同一个函数指针**） */
    CHECK(XgI_AppScope_AskRegisterFn() == &XgScope_Register);

    CHECK_EQ(XgScope_Pop(), XG_OK);
    /* ① 判据：首次创建的实例（根对象）**不参与**作用域失效 ⇒ 作用域退出后**仍存活**
     *   ⇒ 销毁**成功**（`XG_OK`，不是 `XG_STALE_HANDLE`）。 */
    CHECK(handleAlive(appFirst));
    CHECK_EQ(XgApplication_Destroy(appFirst), XG_OK);

    /* ── ② 首个实例销毁后**再创建**的第二个实例 ────────────────────────────
     *   通道是**进程级**接线位 ⇒ 首次创建时绑定、此后**不再解除** ⇒ 本次创建时
     *   通道**已绑定** ⇒ 实例**被登记** ⇒ **参与**作用域失效。 */
    XgScopeEpoch epoch2 = 0;
    CHECK_EQ(XgScope_Push(&epoch2), XG_OK);
    XgApplication appSecond = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &appSecond), XG_OK);
    CHECK(handleAlive(appSecond));

    /* 端到端（**真实引擎**）：作用域内创建的 L9 对象 ⇒ 作用域退出即失效 */
    XgHandle handle = XG_HANDLE_NULL;
    CHECK_EQ(XgI_AppStore_Create(XG_APP_OBJ_LOCALE, &handle), XG_OK);
    CHECK(handleAlive(handle));

    CHECK_EQ(XgScope_Pop(), XG_OK);
    /* ② 判据：此后创建的实例**参与**作用域失效 ⇒ 作用域退出后**被销毁**
     *   （槽位与事件循环一并释放 ⇒ 宿主句柄随即悬空 ⇒ 销毁返回 `XG_STALE_HANDLE`）。 */
    CHECK(!handleAlive(appSecond));
    CHECK_EQ(XgApplication_Destroy(appSecond), XG_STALE_HANDLE);
    CHECK(!handleAlive(handle));

    XgI_Scope_Reset();

    /* ★ **收尾显式复位**（C4）：登记通道是**进程级单例** ⇒ 残留的"已绑定"态会被
     *   **后续测试文件**继承 ⇒ 任何"在活动作用域内创建应用实例"的用例会随**文件
     *   链接顺序**得到不同结果（顺序依赖 ⇒ 潜在 flaky）⇒ 收尾**必须显式解绑**。 */
    unbindAll();
}

/* ★ **跨文件污染守卫**（C4）：登记通道是**进程级单例** ⇒ 末例（生产接线）收尾**必须**
 *   已把通道复位（解绑）⇒ 否则残留的"已绑定"态会被**后续测试文件**继承。
 *   ⚠ 本例**刻意不做前置复位**（它要读的正是末例收尾后残留的态）⇒ 它**紧随**末例
 *     （同一编译单元内的用例按登记顺序执行 ⇒ 读到的就是末例的收尾态）。
 *   ⚠ 本条**不是恒真断言**：末例若漏了解绑 ⇒ 通道仍指着公共面 ⇒ 本条变红。 */
XG_TEST(App, ScopeChannelStateResetAfterProductionPath) {
    CHECK(XgI_AppScope_AskRegisterFn() == nullptr);
}
