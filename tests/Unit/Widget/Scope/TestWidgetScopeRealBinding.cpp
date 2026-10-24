/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestWidgetScopeRealBinding.cpp
 *  模块:   tests（单元测试） / widget-scope（作用域通道绑定判据）
 *  职责:   钉死两件事：① L7 的登记通道绑到的是**公共面真引擎**（不是同名桩）；
 *                    ② **生产路径**确实把通道接上了（L7 控件真的参与作用域失效）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **指针同一性不足以证明"真引擎"**：`&XgScope_Register` 对"真引擎"与"同名桩"
 *      **同样成立** ⇒ 只断言指针同一的判据，在公共面回退成桩（`XgScope_Push` 返回
 *      `XG_NOT_IMPLEMENTED`）时**不会报红** ⇒ 那是静默缺口。⇒ 本文件一律用**行为**
 *      证明：公共面若是桩，作用域压入那一步就红。
 *
 *      **"绑到真引擎"与"生产路径接了线"是两件事**：前者是"绑谁"，后者是"谁去绑"。
 *      本文件两条都判：① 行为证据（作用域退出 ⇒ 控件句柄立刻悬空 ⇒ 真引擎参与了
 *      销毁）；② 生产接线的**只读面**（`XgI_WidgetScope_AskProductionWired()`）
 *      ⇒ "生产路径确实接到公共面真引擎"**可核对**，不靠注释自证。
 *      ★ **"接过了线"不等于"接对了"**（独立验收员 P1-2）：只读面证明的是"**接线
 *      动作发生过**"⇒ 必须另有一条判据钉住"**绑的就是公共面 `XgScope_Register`
 *      本体**"（不是空操作通道、不是别的通道）⇒ 该判据**自足**（自己调生产接线
 *      入口再断言）⇒ 不依赖任何其它用例的收尾状态、也不依赖文件名字典序。
 *
 *      **作用域栈按用例复位**：作用域栈是**线程私有**的进程状态 ⇒ 每个用例开头
 *      `XgI_Scope_Reset()`、结尾弹净 ⇒ 用例之间零污染（顺序无关）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（白盒：Widget/Internal/、Core/Internal/）＋公共头 XGUI/Core/Scope.h
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例结束时作用域栈已弹净、待释放队列已抽干、**登记通道已复位为
 *          "未绑定"**（进程级单例 ⇒ 收尾复位，否则跨文件污染 ⇒ 顺序依赖 ⇒ flaky）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-D：L7 作用域通道"绑到真引擎"＋"生产路径接线"判据）
 *      2026-10-24  rev2  **补"生产接线绑的是什么"判据**（批次 8-D 收口 / P1-2）：
 *                      新增 `ProductionWiringBindsPublicRegisterChannel`——**自足**
 *                      （自己调 `XgI_WidgetScope_BindProductionScope()` 再断言）⇒
 *                      通道必须是公共面 `XgScope_Register` 本体（空操作通道 ⇒ 红）
 *                      ＋ 行为证据（作用域退出 ⇒ 控件句柄悬空）。
 *      2026-10-24  rev3  **收尾复位**（W-V-T4FIX 的跨文件污染修复）：收尾由"恢复生产
 *                      接线"改为"**解绑**"（进程级单例 ⇒ 留"已绑定"态 ⇒ 后续文件随
 *                      **链接顺序**得到不同结果）；新增末位判据
 *                      `ScopeFileLeavesRegisterChannelUnbound`（收尾态必须是"未绑定"）。
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Core/Internal/Scope.h"
#include "Widget/Internal/WidgetCore.h"
#include "Widget/Internal/WidgetScope.h"

#include <type_traits>

#include "XGUI/Core/Scope.h"
#include "XGUI/Widget/Widget.h"

/* ★ 编译期证据：通道类型与公共面 `XgScope_Register` **类型同一**
 *   ⇒ 绑定处不需要任何函数指针转型（若两份声明漂移，此处直接编译失败）。 */
static_assert(std::is_same<XgWidgetScopeChannelFn, decltype(&XgScope_Register)>::value,
              "通道类型必须与公共 XgScope_Register 逐字同类型（零转型的前提）");

namespace {

/// 用例收尾：把**进程级**登记通道复位成"**未绑定**"态。
///
/// ★ **为什么不是"恢复生产接线"**：登记通道是**进程级单例** ⇒ 若本文件收尾时留下
///   "已绑定"态，后续测试文件（按链接顺序）会继承它 ⇒ "在活动作用域内创建控件/实例"
///   的用例会随**文件链接顺序**得到不同结果（顺序依赖 ⇒ 潜在 flaky）。
///   （独立验收员 W-V-T4FIX 实测：带残留 ⇒ 通道 BOUND ⇒ 实例 DEAD。）
///   ⇒ 收尾必须复位；"生产接线绑的是什么"由 `ProductionWiringBindsPublicRegisterChannel`
///   在**用例内部**判定（自足），不依赖收尾状态。
void leaveChannelUnbound(void) {
    XgI_WidgetScope_SetRegisterFn(nullptr);
    XgI_WidgetScope_SetDestroyFn(nullptr);
}

}  // namespace

XG_TEST(WidgetScope, ChannelTypeIsIdenticalToPublicContract) {
    /* 运行时再验一次：绑定后读回的通道就是公共 `XgScope_Register` 本体。 */
    XgI_WidgetScope_BindPublicScope();
    CHECK(XgI_WidgetScope_AskRegisterFn() == &XgScope_Register);
    XgI_WidgetScope_SetRegisterFn(nullptr);
    CHECK(XgI_WidgetScope_AskRegisterFn() == nullptr);
    leaveChannelUnbound();
}

XG_TEST(WidgetScope, PublicScopeIsRealEngineNotSameNamedStub) {
    /* ★ **本用例是"公共面是真引擎"的判据**（不是"指针同一"那种弱判据）：
     *   公共面若是**同名桩**，`XgScope_Push` 返回 `XG_NOT_IMPLEMENTED` ⇒ 下一步
     *   立刻红 ⇒ 公共面回退成桩**必然被抓住**（静默缺口被堵住）。 */
    XgI_Scope_Reset();
    XgI_WidgetScope_BindPublicScope();
    CHECK(XgI_WidgetScope_AskRegisterFn() == &XgScope_Register);

    XgScopeEpoch epoch = XG_SCOPE_NO_EPOCH;
    CHECK_EQ(XgScope_Push(&epoch), XG_OK);  /* ★ 桩 ⇒ 恒红 */

    /* 建一个 L7 节点（内部创建路径）⇒ 登记进作用域 ⇒ 作用域退出时销毁。 */
    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
    CHECK(node != nullptr);
    const XgHandle handle = node->handle;

    /* L7 登记 ⇒ 走绑定面 ⇒ 落进**真引擎**的登记表。 */
    CHECK_EQ(XgI_WidgetScope_Register(node), XG_OK);

    /* 作用域退出 ⇒ 真引擎回调销毁 ⇒ 句柄立刻悬空。 */
    CHECK_EQ(XgScope_Pop(), XG_OK);
    XgWNode* looked = nullptr;
    CHECK(XgWidgetCore_Lookup(handle, &looked) != XG_OK);

    (void)XgWidgetCore_PumpDeferredDeletes();
    XgI_Scope_Reset();
    leaveChannelUnbound();
}

XG_TEST(WidgetScope, ProductionPathWiresPublicScopeAndControlDiesWithScope) {
    /* ① **生产接线事实**（只读面）：`src/Widget/Widget.cpp` 的静态初始化确实经由
     *    规定的接线入口把通道接到了公共面真引擎 ⇒ "谁去绑"这件事**可核对**。 */
    CHECK(XgI_WidgetScope_AskProductionWired());

    /* ② 恢复生产接线（其它用例可能显式解绑过 ⇒ 生产路径只负责"接一次"，
     *    用例负责把状态恢复到生产态）⇒ 通道此刻指向公共面真引擎。 */
    XgI_WidgetScope_BindPublicScope();
    CHECK(XgI_WidgetScope_AskRegisterFn() == &XgScope_Register);

    /* ③ **兑现事实**：作用域内创建的控件 ⇒ 作用域退出 ⇒ **句柄立刻悬空**
     *    （这才是"L7 真正参与作用域失效"的判据；退役态 ⇒ 内存延后释放）。 */
    XgI_Scope_Reset();
    XgScopeEpoch epoch = XG_SCOPE_NO_EPOCH;
    CHECK_EQ(XgScope_Push(&epoch), XG_OK);

    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget), XG_OK);

    CHECK_EQ(XgScope_Pop(), XG_OK);
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(widget, &state), static_cast<long long>(XG_STALE_HANDLE));

    (void)XgWidgetCore_PumpDeferredDeletes();
    XgI_Scope_Reset();
    leaveChannelUnbound();
}

XG_TEST(WidgetScope, ProductionWiringBindsPublicRegisterChannel) {
    /* ★ **判据"生产接线绑的是什么"**（独立验收员 P1-2）：
     *   `XgI_WidgetScope_AskProductionWired()` 只证明"**接线动作发生过**"，不证明
     *   "**接对了**" ⇒ 验收员实测：把生产接线改成"绑空操作通道、但标志照旧置真"
     *   ⇒ 全套件全绿 ⇒ 本用例补上"接对了"这一维。
     *   ★ **自足**：本用例自己调生产接线入口 ⇒ 状态由本用例确定 ⇒ 不依赖任何其它
     *     用例的收尾状态、也不依赖文件名字典序（验收员指出两新文件的收尾状态
     *     不一致 ⇒ 靠文件名字典序的隐式依赖）。 */

    /* ① 生产接线入口（进程装载时由生产路径调用；这里显式再调一次 ⇒ 状态确定）。 */
    XgI_WidgetScope_BindProductionScope();

    /* ② ★ 判别力核心：通道**就是**公共面 `XgScope_Register` 本体（零转型 ⇒ 同一
     *    函数指针）⇒ 若生产接线被改绑成空操作通道/别的通道 ⇒ 此断言**红**。 */
    CHECK(XgI_WidgetScope_AskRegisterFn() == &XgScope_Register);

    /* ③ 行为证据（同形正例）：绑到公共面 ⇒ 作用域退出真的让 L7 控件失效
     *    （空操作通道下控件会**存活** ⇒ 此断言同样红 ⇒ 两条证据互为补充）。 */
    XgI_Scope_Reset();
    XgScopeEpoch epoch = XG_SCOPE_NO_EPOCH;
    CHECK_EQ(XgScope_Push(&epoch), XG_OK);

    XgWidget widget = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &widget), XG_OK);

    CHECK_EQ(XgScope_Pop(), XG_OK);
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    CHECK_EQ(XgWidget_AskState(widget, &state), static_cast<long long>(XG_STALE_HANDLE));

    (void)XgWidgetCore_PumpDeferredDeletes();
    XgI_Scope_Reset();
    leaveChannelUnbound();
}

XG_TEST(WidgetScope, ScopeFileLeavesRegisterChannelUnbound) {
    /* ★ **收尾态判据**（跨文件污染护栏）：本文件末例收尾后，**进程级**登记通道必须
     *   处于"**未绑定**"态 ⇒ 否则后续文件（按链接顺序）会继承"已绑定"态 ⇒ "在活动
     *   作用域内创建控件/实例"的用例会随**文件链接顺序**得到不同结果（flaky 隐患；
     *   独立验收员 W-V-T4FIX 实测：带残留 ⇒ 通道 BOUND ⇒ 实例 DEAD）。
     *   ⚠ 本用例**必须排在本文件最后**（它判的正是"上一例收尾后的状态"）。 */
    CHECK(XgI_WidgetScope_AskRegisterFn() == nullptr);
}
