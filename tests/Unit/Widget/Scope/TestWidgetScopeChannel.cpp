/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestWidgetScopeChannel.cpp
 *  模块:   tests（单元测试） / widget（L7 控件与样式） / scope（作用域登记通道）
 *  职责:   L7 登记通道与**公共作用域面**的对接判据（类型统一 ＋ 绑定点显式 ＋ 现状断言）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件只看 L7 这一段**：通道的**类型**（与公共面 `XgScope_Register` 逐字同
 *      签名）、**绑定点**（显式、可读出）、**登记动作**（确实发生）、**销毁适配器**
 *      （登记进来的对象在作用域退出时被销毁）—— 四件事逐条钉死。
 *
 *      **替身而非引擎**：登记通道与作用域引擎在本文件里都是**替身**（公共契约同签名
 *      的函数指针）⇒ 判据与"公共面引擎本体是否已落地"**无关**（公共面引擎本体的层内
 *      名改名属另一条工作线）⇒ 本文件的读数在任何一棵树上都成立。
 *      ★ **MILD 降级判据按严重级**：公共面被换成"**返回 MILD 的替身**"（真实引擎
 *      永不返回 MILD ⇒ 该分支是**防御性路径**，判据必须能覆盖它）⇒ L7 必须**跳过
 *      该路径**（返回 XG_OK、**不登记**）；而**非 MILD 的真实失败码必须原样上抛**
 *      ⇒ 期望行为由公共契约 `XgStatus_Severity`（**严重级**）决定，不是本文件
 *      硬编码的码表。
 *
 *      **★ 解绑态是"刻意构造的隔离态"**：生产路径已在**进程装载时**把通道接到公共面
 *      真引擎（批次 8-D）⇒ 本文件里"通道未绑定"是**用例刻意解绑**的结果，不是生产
 *      现状。该状态下登记是空操作 ⇒ 作用域退出**不会**让 L7 控件失效（句柄**仍可
 *      解析**）。⚠ 本文件的判据一律用**替身**（与公共面引擎本体是否已落地无关）
 *      ⇒ "解绑 ⇒ 登记是空操作"这条契约的**判别力**由真实引擎那一侧承担
 *      （`TestWidgetScope.cpp` 的 `ScopeUnboundRegisterLeavesNodeAlive` ＋
 *      `TestWidgetScopeRealBinding.cpp` 的生产接线用例）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（内部头 Widget/Internal/ 下的头；白盒）＋公共头 XGUI/Core/Scope.h
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例结束时通道与销毁原语**均已解绑**、待释放队列**已抽干**（不留污染）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-C：L7 登记通道接公共作用域面的判据）
 *      2026-10-24  rev2  **删掉一条恒真断言**（批次 8-D 的条件 C3）：用例
 *                      `ScopeCurrentBehaviorControlStillResolvesAfterScopeExit` 改名为
 *                      `ScopeUnboundChannelRegisterIsNoOp`（生产路径已在装载时接线 ⇒
 *                      "未绑定"不再是生产现状）；被删的 `CHECK_EQ(gRegisterCalls, 0)`
 *                      断言的替身**从未被绑定** ⇒ 计数**结构上恒为 0** ⇒ 判别力为零。
 *      2026-10-24  rev3  **MILD 降级判据补齐**（批次 8-D 收口 / P1-1）：新增
 *                      ① `ScopeRegisterSkipsWhenPublicFaceReportsMild`（MILD ⇒ 跳过
 *                      该路径 ＋ 不登记，**含量具自检**：同一替身、同一计数器，成功
 *                      路径确实登记 ⇒ "0" 是有意义的差异而不是恒零）；
 *                      ② `ScopeRegisterFollowsSeverityRuleForEveryCode`（判据按
 *                      **严重级**：期望行为由公共契约 `XgStatus_Severity` 决定 ⇒
 *                      实现退化成"按码列举"立即红）；
 *                      ③ `ScopeRegisterPropagatesRealFailureCodesVerbatim`（**反例**：
 *                      非 MILD 的真实失败码**原样上抛** ⇒ 防止"把真失败也吞了"）。
 *      2026-10-24  rev4  **收尾复位判据**（W-V-T4FIX 的跨文件污染修复）：新增末位
 *                      判据 `ScopeFileLeavesRegisterChannelUnbound`——本文件末例收尾后
 *                      **进程级**登记通道必须是"未绑定"态（否则后续文件随**链接顺序**
 *                      得到不同结果 ⇒ flaky）。
 *      2026-10-24  rev5  **用例改名**（Widget 波独立验收 W-V-E03 / P2-1）：本文件末位
 *                      判据改名 `ScopeChannelFileLeavesRegisterChannelUnbound`——
 *                      原名与 `TestWidgetScope.cpp` 的同名判据**逐字相同** ⇒ 两条用例
 *                      在注册表里**同名并存**（`Widget.ScopeFileLeavesRegisterChannelUnbound`
 *                      出现两次）⇒ 逐用例清单在该条**失去分辨率**（无法逐条对账）。
 *                      ⚠ 本框架**无重名校验**（`Framework/Runner.cpp` 的 `Register()`
 *                      只入表、不查重）⇒ 改名是本波范围内的唯一低风险处置；框架侧
 *                      加查重属独立批次（改 `tests/Framework/` 下的框架源码）。
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Widget/Internal/WidgetCore.h"
#include "Widget/Internal/WidgetScope.h"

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

/// 通道替身：公共面**能力缺失**（MILD）—— 公共面回退成骨架桩时的状态。
XgStatus notImplementedRegister(XgHandle h, XgScopeDestroyFn destroy, void* user) {
    (void)h;
    (void)destroy;
    (void)user;
    return XG_NOT_IMPLEMENTED;
}

/* ── 脚本化通道替身（MILD 降级判据用）─────────────────────────────────────── */

/// 通道替身要返回的码（`XG_OK` = 正常登记；其余码 = 替身模拟的失败/能力缺失）。
XgStatus gChannelStatus = XG_OK;
/// 通道替身被调用的次数（证明"通道确实被问过"⇒ 不是 L7 绕过了通道）。
int gChannelCalls = 0;
/// 通道替身**引擎侧**的登记区条目数（**只有成功才登记**）⇒"未登记"的可观测证据。
int gChannelEntries = 0;

/// 通道替身（脚本化）：按 `gChannelStatus` 返回；**成功才登记**。
///
/// @note **MILD ＝ 公共面回退成桩** ⇒ 引擎侧**没有登记表** ⇒ 替身不登记
///       ⇒ L7 侧的"未登记"是可观测的（登记区计数不变）。
XgStatus scriptedRegister(XgHandle h, XgScopeDestroyFn destroy, void* user) {
    (void)h;
    (void)destroy;
    (void)user;
    gChannelCalls += 1;
    if (gChannelStatus == XG_OK) {
        gChannelEntries += 1;
    }
    return gChannelStatus;
}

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

/// "别的层"登记进来的对象（现状对照组）：它的销毁回调会被作用域退出真正触发。
bool gForeignDestroyed = false;

void foreignDestroy(XgHandle h, void* user) {
    (void)h;
    (void)user;
    gForeignDestroyed = true;
}

/// 销毁原语（注入给 L7 的登记通道）：解析句柄 → 释放节点。
///
/// @note **容忍"节点已经不在了"**：解析失败 ⇒ 直接返回（不重复释放）。
void destroyNode(XgHandle h, void* user) {
    (void)user;
    XgWNode* node = nullptr;
    if (XgWidgetCore_Lookup(h, &node) != XG_OK) {
        return;
    }
    XgWidgetCore_FreeNode(node);
}

/// 句柄是否仍然有效（控件节点解析）。
bool handleAlive(XgHandle h) {
    XgWNode* node = nullptr;
    return XgWidgetCore_Lookup(h, &node) == XG_OK;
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
    gForeignDestroyed = false;
    gChannelStatus = XG_OK;
    gChannelCalls = 0;
    gChannelEntries = 0;
}

/// 解绑全部接线（用例收尾 ⇒ 不留跨用例污染）。
void unbindAll(void) {
    XgI_WidgetScope_SetRegisterFn(nullptr);
    XgI_WidgetScope_SetDestroyFn(nullptr);
}

/// 抽干待释放队列（L7 的删除是两段式：摘除后内存由泵回收 ⇒ 用例收尾必须抽干）。
void pumpDeferredDeletes(void) {
    (void)XgWidgetCore_PumpDeferredDeletes();
}

/// 释放一个节点（**容忍"已经不在了"**）：先抽干待释放队列，再按句柄解析释放。
///
/// @note 与既有收尾写法一致（先泵、再按句柄找、找到才释放）⇒ 不会出现
///       "既在待释放队列、又被直接释放"（待释放计数会悬空）。
void releaseNode(XgHandle handle) {
    unbindAll();
    pumpDeferredDeletes();
    XgWNode* alive = nullptr;
    if (XgWidgetCore_Lookup(handle, &alive) == XG_OK) {
        XgWidgetCore_FreeNode(alive);
    }
    pumpDeferredDeletes();
}

}  // namespace

XG_TEST(Widget, ScopeChannelBindsToPublicContract) {
    resetDoubles();
    unbindAll();

    /* 默认态：通道**未绑定** ⇒ 登记是空操作（现状） */
    CHECK(XgI_WidgetScope_AskRegisterFn() == nullptr);

    /* 显式绑定 ⇒ 通道**就是**公共面 `XgScope_Register`：
     *   两者是**同一个函数指针** ⇒ 类型同一 ⇒ 绑定处**零转型、零手写原型**。 */
    XgI_WidgetScope_BindPublicScope();
    CHECK(XgI_WidgetScope_AskRegisterFn() == &XgScope_Register);

    unbindAll();
    CHECK(XgI_WidgetScope_AskRegisterFn() == nullptr);
}

XG_TEST(Widget, ScopeRegistrationActuallyHappens) {
    resetDoubles();
    unbindAll();
    /* 通道替身用**公共契约同签名**写成 ⇒ 能直接绑上（这本身就是"类型同一"的证据） */
    XgI_WidgetScope_SetRegisterFn(&recordingRegister);

    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
    CHECK(node != nullptr);
    const XgHandle handle = node->handle;

    /* 登记动作**确实发生** ⇒ 替身被调用，且拿到的是节点的句柄与节点指针 */
    CHECK_EQ(XgI_WidgetScope_Register(node), XG_OK);
    CHECK_EQ(gRegisterCalls, 1);
    CHECK(gRegisterHandle == handle);
    CHECK(gRegisterUser == static_cast<void*>(node));
    /* 交给公共面的是 L7 的销毁适配器（**公共** `XgScopeDestroyFn` 类型 ⇒ 零转型） */
    CHECK(gRegisterDestroy != nullptr);

    unbindAll();
    XgWidgetCore_FreeNode(node);
    pumpDeferredDeletes();
}

XG_TEST(Widget, ScopeRegisteredObjectIsDestroyedOnScopeExit) {
    resetDoubles();
    unbindAll();
    XgI_WidgetScope_SetRegisterFn(&engineRegister);
    XgI_WidgetScope_SetDestroyFn(&destroyNode);

    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
    CHECK(node != nullptr);
    const XgHandle handle = node->handle;
    CHECK_EQ(XgI_WidgetScope_Register(node), XG_OK);
    CHECK_EQ(gEngineCalls, 1);
    CHECK(handleAlive(handle));

    /* 作用域退出 ⇒ 登记进来的对象被销毁 ⇒ 句柄悬空 */
    enginePop();
    CHECK_EQ(gEnginePopCount, 1);
    CHECK(!handleAlive(handle));

    unbindAll();
    pumpDeferredDeletes();
}

XG_TEST(Widget, ScopeRegisterSkipsWhenPublicFaceLacksCapability) {
    /* ★ **MILD 降级**：公共面返回 `XG_NOT_IMPLEMENTED`（"能力缺失"，如公共面尚是
     *   骨架桩）⇒ L7 必须**跳过该路径**（对象照常创建、只是不受作用域约束），
     *   **不是**把"能力缺失"当"操作失败"上抛 ⇒ 否则公共面一旦回退成桩，控件就
     *   根本创建不出来（生产路径已接线 ⇒ 这个状态真实可达）。
     *   ⚠ 判别力：若实现把 MILD 原样上抛，本断言红（且控件创建路径整体失败）。 */
    resetDoubles();
    unbindAll();
    XgI_WidgetScope_SetRegisterFn(&notImplementedRegister);

    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
    CHECK(node != nullptr);
    CHECK_EQ(XgI_WidgetScope_Register(node), XG_OK);

    /* 收尾：先抽干待释放队列（节点若已被作用域退役 ⇒ 走泵回收），再释放仍活着的
       节点 ⇒ 避免"既在待释放队列、又被直接释放"（那会让待释放计数悬空）。 */
    const XgHandle handle = node->handle;
    unbindAll();
    pumpDeferredDeletes();
    XgWNode* alive = nullptr;
    if (XgWidgetCore_Lookup(handle, &alive) == XG_OK) {
        XgWidgetCore_FreeNode(alive);
    }
    pumpDeferredDeletes();
}

XG_TEST(Widget, ScopeUnboundChannelRegisterIsNoOp) {
    /* ★ 本用例判的是"**解绑态**下登记是空操作"（解绑 = 本用例刻意构造的隔离态；
     *   生产路径已在装载时接线，见 `TestWidgetScopeRealBinding.cpp`）。
     *   ⚠ 判别力说明：本用例的引擎是**替身** ⇒ "L7 的登记没进登记表"这件事
     *   在替身上**无法被观察到**（替身只能被通道触达，而通道此刻是空的）⇒
     *   真正带判别力的对照是下面两条："对照组对象**确实被销毁**"＋
     *   "L7 控件**仍可解析**"；真实引擎那一侧的同契约判据见
     *   `TestWidgetScope.cpp` 的 `ScopeUnboundRegisterLeavesNodeAlive`。 */
    resetDoubles();
    unbindAll();

    /* 解绑态第一半：通道**未绑定**（本用例刻意解绑） */
    CHECK(XgI_WidgetScope_AskRegisterFn() == nullptr);

    /* 对照组：**别的层**在同一个作用域里登记了一个对象（直接进引擎替身，
     *   不经过 L7 的通道）⇒ 它会真的被作用域退出销毁。 */
    (void)engineRegister(XG_HANDLE_NULL, &foreignDestroy, nullptr);
    CHECK_EQ(gEngineCalls, 1);

    XgWNode* node = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
    CHECK(node != nullptr);
    const XgHandle handle = node->handle;

    /* L7 的登记是**空操作**（不失败、也不登记）⇒ L7 控件没有进入作用域的登记表。
     * ⚠ 此处**不再**断言"通道替身的登记计数为 0"：该替身在本用例里**从未被绑定**
     *   ⇒ 它的计数**结构上恒为 0** ⇒ 断言它是 0 属于**恒真断言（静默缺口）**
     *   （读起来像在证明"登记是空操作"，实际判别力为零）⇒ 已删除。 */
    CHECK_EQ(XgI_WidgetScope_Register(node), XG_OK);

    /* 作用域退出：对照组对象**确实被销毁**（⇒ 这次作用域退出是真的，不是空转） */
    enginePop();
    CHECK_EQ(gEnginePopCount, 1);
    CHECK(gForeignDestroyed);

    /* ★ 同一次作用域退出**没有**让 L7 控件失效（句柄**仍可解析**）⇒
     *   L7 的登记确实没有落到作用域的登记表里。 */
    CHECK(handleAlive(handle));

    /* 收尾：先抽干待释放队列（节点若被引擎替身退役 ⇒ 走泵回收），再释放仍活着的
       节点 ⇒ 避免"既在待释放队列、又被直接释放"（待释放计数会悬空）。 */
    unbindAll();
    pumpDeferredDeletes();
    XgWNode* alive = nullptr;
    if (XgWidgetCore_Lookup(handle, &alive) == XG_OK) {
        XgWidgetCore_FreeNode(alive);
    }
    pumpDeferredDeletes();
}

/* ── MILD 降级（按严重级判定）─────────────────────────────────────────────── */

XG_TEST(Widget, ScopeRegisterSkipsWhenPublicFaceReportsMild) {
    /* ★ **MILD 降级**（契约原文：公共头 `include/XGUI/Core/Status.h:21-25` —
     *   「MILD 级的语义是"能力缺失"而非"操作失败"：XG_NOT_IMPLEMENTED /
     *    XG_UNSUPPORTED 一律是 MILD——调用方对这两者的正确反应是**跳过该路径**
     *    （能力探测），而不是重试或报错」）⇒ L7 必须**跳过该路径**（返回 XG_OK、
     *   **不登记**），**不是**把"能力缺失"当"操作失败"上抛。
     *   ⚠ 判别力：实现若按**单个错误码**列举（只认 `XG_NOT_IMPLEMENTED`），则在
     *     `XG_UNSUPPORTED` 上**红**（阳性对照已实跑，见交付报告）。 */

    /* ① 契约钉子：这两个码**确实**是 MILD（公共头的分类若变 ⇒ 本用例先红）。 */
    CHECK_EQ(XgStatus_Severity(XG_NOT_IMPLEMENTED), static_cast<long long>(XG_SEV_MILD));
    CHECK_EQ(XgStatus_Severity(XG_UNSUPPORTED), static_cast<long long>(XG_SEV_MILD));

    /* ② ★ **量具自检**（同形正例）：同一个替身、同一套计数器 ⇒ **成功路径确实
     *    登记**（人为模拟的一次"写"）⇒ ③ 里的"0"才是有意义的"未登记"，而不是
     *    一个恒零的计数器（恒零计数器＝恒真断言＝静默缺口）。 */
    resetDoubles();
    unbindAll();
    gChannelStatus = XG_OK;
    XgI_WidgetScope_SetRegisterFn(&scriptedRegister);

    XgWNode* okNode = nullptr;
    CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &okNode), XG_OK);
    CHECK(okNode != nullptr);
    const XgHandle okHandle = okNode->handle;
    CHECK_EQ(XgI_WidgetScope_Register(okNode), XG_OK);
    CHECK_EQ(gChannelCalls, 1);    /* 通道确实被问过 */
    CHECK_EQ(gChannelEntries, 1);  /* ★ 登记区确实多了一条（比对出现差异） */
    releaseNode(okHandle);

    /* ③ ★ **负例**：公共面被换成"返回 MILD 的替身"（真实引擎永不返回 MILD ⇒
     *    该分支是**防御性路径**；判据必须能覆盖它）⇒ 跳过该路径、**不登记**。 */
    const XgStatus mildCodes[] = { XG_NOT_IMPLEMENTED, XG_UNSUPPORTED };
    for (const XgStatus code : mildCodes) {
        resetDoubles();
        unbindAll();
        gChannelStatus = code;
        XgI_WidgetScope_SetRegisterFn(&scriptedRegister);

        XgWNode* node = nullptr;
        CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
        CHECK(node != nullptr);
        const XgHandle handle = node->handle;

        /* MILD ⇒ 跳过该路径（不上抛）⇒ 控件照常创建（不受作用域约束）。 */
        CHECK_EQ(XgI_WidgetScope_Register(node), XG_OK);
        CHECK_EQ(gChannelCalls, 1);    /* 通道确实被问过（不是绕过了通道） */
        CHECK_EQ(gChannelEntries, 0);  /* ★ **不登记**（与 ② 的 1 形成差异） */

        releaseNode(handle);
    }
}

XG_TEST(Widget, ScopeRegisterFollowsSeverityRuleForEveryCode) {
    /* ★ 判据 = **按严重级**（公共契约的 `XgStatus_Severity`）⇒ 本用例的**期望
     *   行为由公共契约自己决定**（不硬编码"哪些码是 MILD"）⇒ 契约分类若变，本用例
     *   自动跟随；实现的"按码列举"退化 ⇒ 在任何**非** `XG_NOT_IMPLEMENTED` 的 MILD
     *   码上**红**。
     *   ★ 同时覆盖**非 MILD** 的真实失败码 ⇒ 防止"把真失败也吞了"。 */
    const XgStatus codes[] = {
        /* MILD 侧（"能力缺失"族） */
        XG_NOT_IMPLEMENTED,
        XG_UNSUPPORTED,
        XG_PLATFORM_SCALE_UNSUPPORTED,
        XG_PLATFORM_THEME_UNAVAILABLE,
        XG_PLATFORM_CURSOR_UNAVAILABLE,
        XG_PLATFORM_CLIPBOARD_UNAVAILABLE,
        XG_PLATFORM_DISPLAY_CHANGED,
        XG_PLATFORM_VSYNC_UNAVAILABLE,
        XG_DRAW_UNSUPPORTED_BLEND,
        XG_TEXT_FONT_UNSUPPORTED,
        XG_RENDER_NO_BATCH,
        XG_RENDER_DEVICE_RESET,
        XG_INPUT_IME_UNSUPPORTED,
        XG_WIDGET_STATE_MUTATED,
        XG_WIDGET_BUSY,
        XG_WIDGET_KIND_LOCKED,
        XG_WIDGET_HOOK_CONFLICT,
        XG_WIDGET_VIEW_RANGE_INVALID,
        XG_A11Y_UNSUPPORTED,
        XG_A11Y_NOT_REGISTERED,
        XG_A11Y_ROLE_LOCKED,
        /* 非 MILD 侧（真实失败族） */
        XG_BAD_PARAM,
        XG_OOM,
        XG_OVERFLOW,
        XG_IN_USE,
        XG_RANGE,
        XG_BUSY,
    };
    for (const XgStatus code : codes) {
        const bool mild = (XgStatus_Severity(code) == XG_SEV_MILD);
        resetDoubles();
        unbindAll();
        gChannelStatus = code;
        XgI_WidgetScope_SetRegisterFn(&scriptedRegister);

        XgWNode* node = nullptr;
        CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
        CHECK(node != nullptr);
        const XgHandle handle = node->handle;

        const XgStatus got = XgI_WidgetScope_Register(node);
        if (mild) {
            CHECK_EQ(got, XG_OK);            /* MILD ⇒ 跳过该路径（不上抛） */
        } else {
            CHECK_EQ(got, code);             /* 真实失败码 ⇒ **原样上抛** */
        }
        CHECK_EQ(gChannelCalls, 1);          /* 通道确实被问过 */
        CHECK_EQ(gChannelEntries, 0);        /* 未登记（MILD 与真失败都不登记） */

        releaseNode(handle);
    }
}

XG_TEST(Widget, ScopeRegisterPropagatesRealFailureCodesVerbatim) {
    /* ★ **反例**（防止"把真失败也吞了"）：**非 MILD** 的真实失败码必须**原样上抛**
     *   ⇒ 调用方才能按契约释放刚建的对象并上抛错误（失败契约 §3.2）。 */
    const XgStatus failures[] = { XG_BAD_PARAM, XG_RANGE, XG_BUSY, XG_OVERFLOW };
    for (const XgStatus code : failures) {
        /* 契约钉子：这些码**不是** MILD（若公共头改判 ⇒ 本用例先红 ⇒ 那是公共面
         *   的裁定变化，不是本实现的自由度）。 */
        CHECK(XgStatus_Severity(code) != XG_SEV_MILD);

        resetDoubles();
        unbindAll();
        gChannelStatus = code;
        XgI_WidgetScope_SetRegisterFn(&scriptedRegister);

        XgWNode* node = nullptr;
        CHECK_EQ(XgWidgetCore_CreateNode(XG_WIDGET_KIND_BUTTON, false, &node), XG_OK);
        CHECK(node != nullptr);
        const XgHandle handle = node->handle;

        /* 真实失败 ⇒ **原样上抛**（不降级、不吞掉）⇒ 调用方负责释放节点。 */
        CHECK_EQ(XgI_WidgetScope_Register(node), code);
        CHECK_EQ(gChannelCalls, 1);
        CHECK_EQ(gChannelEntries, 0);  /* 失败 ⇒ 未登记 */

        releaseNode(handle);
    }
}

XG_TEST(Widget, ScopeChannelFileLeavesRegisterChannelUnbound) {
    /* ★ **收尾态判据**（跨文件污染护栏）：本文件末例收尾后，**进程级**登记通道必须
     *   处于"**未绑定**"态 ⇒ 否则后续文件（按链接顺序）会继承"已绑定"态 ⇒ "在活动
     *   作用域内创建控件/实例"的用例会随**文件链接顺序**得到不同结果（flaky 隐患；
     *   独立验收员 W-V-T4FIX 实测：带残留 ⇒ 通道 BOUND ⇒ 实例 DEAD）。
     *   ⚠ 本用例**必须排在本文件最后**（它判的正是"上一例收尾后的状态"）。 */
    CHECK(XgI_WidgetScope_AskRegisterFn() == nullptr);
}
