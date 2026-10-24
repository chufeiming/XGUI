/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestAppScope.cpp
 *  模块:   tests（单元测试） / app（L9 应用与扩展） / scope（作用域登记）
 *  职责:   L9 对象表的"作用域内创建 ⇒ 作用域退出即失效"链路护栏
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件把 L9 层接到真实的 L0 作用域引擎上**（白盒：测试可直接引用
 *      `Core/Internal/Scope.h` 与 `App/Internal/` 下的头）⇒ 验证的是**整条链路**
 *      （作用域退出 → 引擎回调 → L9 槽位销毁 → 句柄悬空），而不是层内某个孤立函数。
 *
 *      **判据的落点是"宿主能重新校验"**：失效的观测口径是 `XgI_AppStore_Resolve`
 *      返回 `XG_STALE_HANDLE`（10 篇 §4.2 / F-17：嵌套结束后必须重新校验）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（内部头 App/Internal/ 下的头、Core/Internal/Scope.h；白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例结束时作用域栈为空；本文件不改动 L9 的其它全局状态
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：L9 作用域登记链路的判据）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "App/Internal/AppScope.h"
#include "App/Internal/AppStore.h"
#include "Core/Internal/Scope.h"

namespace {

/// 把 L9 层接到真实的 L0 作用域引擎上（批次 6 公共面落地后由 L9 初始化路径做）。
void bindEngine() {
    XgI_AppScope_SetRegisterFn(&XgScope_Register);
}

/// 解除接线（用于验证"未绑定 ⇒ 登记是空操作"）。
void unbindEngine() {
    XgI_AppScope_SetRegisterFn(nullptr);
}

/// 句柄是否仍然有效（L9 槽位解析）。
bool handleAlive(XgHandle h) {
    XgAppSlot* slot = nullptr;
    return XgI_AppStore_Resolve(h, XG_APP_OBJ_NONE, &slot) == XG_OK;
}

}  // namespace

XG_TEST(App, ScopeObjectCreatedInsideScopeIsInvalidated) {
    XgI_Scope_Reset();
    bindEngine();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgScope_Push(&epoch), XG_OK);

    XgHandle handle = XG_HANDLE_NULL;
    CHECK_EQ(XgI_AppStore_Create(XG_APP_OBJ_LOCALE, &handle), XG_OK);
    CHECK(handleAlive(handle));

    /* 作用域退出 ⇒ 该作用域内创建的对象全部失效 */
    CHECK_EQ(XgScope_Pop(), XG_OK);
    CHECK(!handleAlive(handle));

    XgI_Scope_Reset();
}

XG_TEST(App, ScopeObjectCreatedOutsideScopeStaysValid) {
    XgI_Scope_Reset();
    bindEngine();
    XgHandle handle = XG_HANDLE_NULL;
    CHECK_EQ(XgI_AppStore_Create(XG_APP_OBJ_LOCALE, &handle), XG_OK);
    CHECK(handleAlive(handle));

    /* 作用域外创建的对象 ⇒ 不受任何作用域约束 */
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgScope_Push(&epoch), XG_OK);
    CHECK_EQ(XgScope_Pop(), XG_OK);
    CHECK(handleAlive(handle));

    CHECK_EQ(XgI_AppStore_Destroy(handle), XG_OK);
    XgI_Scope_Reset();
}

XG_TEST(App, ScopeNestedOnlyInnerObjectInvalidated) {
    XgI_Scope_Reset();
    bindEngine();
    XgScopeEpoch outer = 0;
    XgScopeEpoch inner = 0;
    CHECK_EQ(XgScope_Push(&outer), XG_OK);

    XgHandle outerHandle = XG_HANDLE_NULL;
    CHECK_EQ(XgI_AppStore_Create(XG_APP_OBJ_LOCALE, &outerHandle), XG_OK);

    CHECK_EQ(XgScope_Push(&inner), XG_OK);
    XgHandle innerHandle = XG_HANDLE_NULL;
    CHECK_EQ(XgI_AppStore_Create(XG_APP_OBJ_LOCALE, &innerHandle), XG_OK);

    /* 内层退出 ⇒ 只失效内层创建的对象 */
    CHECK_EQ(XgScope_Pop(), XG_OK);
    CHECK(!handleAlive(innerHandle));
    CHECK(handleAlive(outerHandle));

    /* 外层退出 ⇒ 外层创建的对象才失效 */
    CHECK_EQ(XgScope_Pop(), XG_OK);
    CHECK(!handleAlive(outerHandle));

    XgI_Scope_Reset();
}

XG_TEST(App, ScopeUnboundRegisterLeavesObjectAlive) {
    XgI_Scope_Reset();
    unbindEngine();
    XgScopeEpoch epoch = 0;
    CHECK_EQ(XgScope_Push(&epoch), XG_OK);

    XgHandle handle = XG_HANDLE_NULL;
    CHECK_EQ(XgI_AppStore_Create(XG_APP_OBJ_LOCALE, &handle), XG_OK);

    /* 未绑定登记通道 ⇒ 登记是空操作（冻结窗口内不引入半成品的失效路径） */
    CHECK_EQ(XgScope_Pop(), XG_OK);
    CHECK(handleAlive(handle));

    CHECK_EQ(XgI_AppStore_Destroy(handle), XG_OK);
    /* ★ 收尾**解绑**（不是 bind）：登记通道是**进程级单例** ⇒ 若在此留下"已绑定"态，
     *   后续测试文件里"在活动作用域内创建应用实例"的用例会随**文件链接顺序**得到
     *   不同结果（顺序依赖 ⇒ 潜在 flaky）⇒ 收尾必须把通道复位成进程起点的"未绑定"态。
     *   （独立验收员 W-V-T4FIX 查出：末例收尾写的是 `bindEngine()` ⇒ 跨文件污染。） */
    unbindEngine();
    XgI_Scope_Reset();
}
