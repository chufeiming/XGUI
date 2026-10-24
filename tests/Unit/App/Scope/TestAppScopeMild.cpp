/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestAppScopeMild.cpp
 *  模块:   tests（单元测试） / app（L9 应用与扩展） / scope（作用域登记通道）
 *  职责:   L9 登记通道的 **MILD 降级口径**判据（A-069 ⑩：MILD ⇒ 跳过该路径、流程照常）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **判据按严重级、不按单个错误码**：公共头 `include/XGUI/Core/Status.h` 明文
 *      `XG_NOT_IMPLEMENTED` / `XG_UNSUPPORTED` **一律是 MILD** ⇒ 调用方对 MILD 的正确
 *      反应是**跳过该路径**（能力探测）而不是重试或报错 ⇒ L9 的 `XgI_AppScope_Register`
 *      必须把 MILD **降级**为"流程照常"（返回 XG_OK、不登记、不上抛）；**真实失败码**
 *      原样上抛（调用方据此销毁刚建的对象）。期望行为由公共契约 `XgStatus_Severity`
 *      **决定**，本文件**不硬编码**码表 ⇒ 实现退化成"按码列举"立即红。
 *
 *      **★ 判别力（MILD 降级 ≠ 未绑定空操作）**：两条路径的**返回码都是 XG_OK** ⇒ 只断言
 *      返回码等于"没测到区别" ⇒ 判据必须能区分二者。区分口径 = **通道调用计数**：未绑定
 *      ⇒ 通道**根本没被问过**（计数 0）；MILD ⇒ 通道**被问过并回了 MILD**（计数 1）⇒
 *      另配"量具自检"同形正例（同一替身同一计数器，成功路径确实登记 ⇒ 计数 1 是**有意义
 *      的差异**而不是恒零计数器）。
 *
 *      **自足（不依赖文件注册顺序）**：每例开头显式设定前置态（解绑 + 复位替身），收尾
 *      显式解绑 + 销毁自建对象 ⇒ 本文件与其它文件的**执行顺序无关**；末例判据钉死"本
 *      文件收尾后通道是未绑定态"（进程级接线位 ⇒ 残留会被后续文件继承 ⇒ 顺序依赖）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（内部头 App/Internal/ 下的头；白盒）＋公共头 XGUI/Core/Status.h
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例结束时登记通道**未绑定**、自建 L9 对象**已销毁**（不留跨用例污染）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（A-069 ⑩：L9 侧 MILD 降级口径的判据）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "App/Internal/AppScope.h"
#include "App/Internal/AppStore.h"

namespace {

/// 通道替身要返回的码（XG_OK = 正常登记；其余 = 替身模拟的"能力缺失"或"真实失败"）。
XgStatus gChannelStatus = XG_OK;
/// 通道替身被调用的次数（证明"通道确实被问过"⇒ 不是 L9 绕过了通道）。
int gChannelCalls = 0;
/// 通道替身**引擎侧**的登记区条目数（**只有成功才登记**）⇒"未登记"的可观测证据。
int gChannelEntries = 0;
/// 通道替身最后一次被问到的句柄。
XgHandle gChannelHandle = XG_HANDLE_NULL;

/// 通道替身（脚本化）：按 `gChannelStatus` 返回；**成功才登记**。
///
/// @note **MILD ＝ 公共面回退成桩** ⇒ 引擎侧**没有登记表** ⇒ 替身不登记
///       ⇒ L9 侧的"未登记"是可观测的（登记区计数不变）。
XgStatus scriptedRegister(XgHandle h, XgScopeDestroyFn destroy, void* user) {
    (void)destroy;
    (void)user;
    gChannelCalls += 1;
    gChannelHandle = h;
    if (gChannelStatus == XG_OK) {
        gChannelEntries += 1;
    }
    return gChannelStatus;
}

/// 复位替身记录（每个用例开头调用 ⇒ 用例之间零污染）。
void resetDoubles(void) {
    gChannelStatus = XG_OK;
    gChannelCalls = 0;
    gChannelEntries = 0;
    gChannelHandle = XG_HANDLE_NULL;
}

/// 解除接线（用例收尾 ⇒ 不留跨用例污染）。
void unbindAll(void) {
    XgI_AppScope_SetRegisterFn(nullptr);
}

/// 句柄是否仍然有效（L9 槽位解析）。
bool handleAlive(XgHandle h) {
    XgAppSlot* slot = nullptr;
    return XgI_AppStore_Resolve(h, XG_APP_OBJ_NONE, &slot) == XG_OK;
}

/// 造一个 L9 对象（**通道未绑定时**创建 ⇒ 创建路径里的登记走"空操作"分支 ⇒
/// 替身计数不被污染；随后由用例显式调 `XgI_AppScope_Register`）。
XgHandle makeObject(void) {
    XgHandle h = XG_HANDLE_NULL;
    (void)XgI_AppStore_Create(XG_APP_OBJ_LOCALE, &h);
    return h;
}

/// 销毁一个 L9 对象（**容忍"已经不在了"** ⇒ 重复销毁不判红）。
void dropObject(XgHandle h) {
    (void)XgI_AppStore_Destroy(h);
}

}  // namespace

XG_TEST(App, ScopeRegisterMildIsDegradedNotSwallowed) {
    /* ① 契约钉子：这两个码**确实**是 MILD（公共头的分类若变 ⇒ 本用例先红）。 */
    CHECK_EQ(XgStatus_Severity(XG_NOT_IMPLEMENTED), static_cast<long long>(XG_SEV_MILD));
    CHECK_EQ(XgStatus_Severity(XG_UNSUPPORTED), static_cast<long long>(XG_SEV_MILD));

    /* ② ★ **量具自检**（同形正例）：同一个替身、同一套计数器 ⇒ **成功路径确实登记**
     *    （人为模拟的一次"写"）⇒ ③ 里的"0"才是有意义的"未登记"，而不是恒零计数器
     *    （恒零计数器 ＝ 恒真断言 ＝ 静默缺口）。 */
    resetDoubles();
    unbindAll();
    XgHandle okHandle = makeObject();  /* 通道未绑定 ⇒ 创建路径不碰通道 */
    CHECK(handleAlive(okHandle));
    CHECK_EQ(gChannelCalls, 0);         /* 未绑定 ⇒ 通道从未被问过 */

    gChannelStatus = XG_OK;
    XgI_AppScope_SetRegisterFn(&scriptedRegister);
    CHECK_EQ(XgI_AppScope_Register(okHandle), XG_OK);
    CHECK_EQ(gChannelCalls, 1);         /* 通道确实被问过 */
    CHECK_EQ(gChannelEntries, 1);       /* ★ 登记区确实多了一条（与 ③ 形成差异） */
    CHECK(gChannelHandle == okHandle);  /* 通道拿到的是本对象的句柄 */
    dropObject(okHandle);

    /* ③ ★ **负例**：通道回 **MILD**（真实引擎永不返回 MILD ⇒ 该分支是**防御性路径**，
     *    判据必须能覆盖它）⇒ 跳过该路径、流程照常：不上抛、不登记、对象照常存活。 */
    const XgStatus mildCodes[] = { XG_NOT_IMPLEMENTED, XG_UNSUPPORTED };
    for (const XgStatus code : mildCodes) {
        resetDoubles();
        unbindAll();
        XgHandle handle = makeObject();
        CHECK_EQ(gChannelCalls, 0);

        gChannelStatus = code;
        XgI_AppScope_SetRegisterFn(&scriptedRegister);

        /* MILD ⇒ 降级为"流程照常"（返回 XG_OK，不是把能力缺失当操作失败上抛） */
        CHECK_EQ(XgI_AppScope_Register(handle), XG_OK);
        /* ★ 通道**确实被问过** ⇒ 这**不是**"未绑定 ⇒ 空操作"那条路径 */
        CHECK_EQ(gChannelCalls, 1);
        /* ★ **不登记**（与 ② 的 1 形成差异） */
        CHECK_EQ(gChannelEntries, 0);
        /* 对象**照常存活**（流程照常 ⇒ 不受作用域约束，但对象本身是好的） */
        CHECK(handleAlive(handle));

        dropObject(handle);
    }

    unbindAll();
}

XG_TEST(App, ScopeRegisterMildDiffersFromUnboundNoOp) {
    /* ★ **判别力**：两条路径的返回码**都是 XG_OK** ⇒ 只断言返回码等于"没测到区别"
     *   ⇒ 本用例把两条路径**并排**跑一遍，用**通道调用计数**把二者区分开。
     *   ⚠ 判别力来自"同一个计数器在三条路径上读出**不同**的值" ⇒ 不是恒零。 */
    resetDoubles();
    unbindAll();
    XgHandle handle = makeObject();
    CHECK(handleAlive(handle));

    /* ① **量具自检**（同形正例）：成功路径 ⇒ 通道被问过、且确实登记（计数 1 / 1）。 */
    gChannelStatus = XG_OK;
    XgI_AppScope_SetRegisterFn(&scriptedRegister);
    CHECK_EQ(XgI_AppScope_Register(handle), XG_OK);
    CHECK_EQ(gChannelCalls, 1);
    CHECK_EQ(gChannelEntries, 1);
    unbindAll();

    /* ② 路径 A：**未绑定** ⇒ 空操作（通道**根本没被问过** ⇒ 计数 0）。 */
    resetDoubles();
    unbindAll();
    CHECK_EQ(XgI_AppScope_Register(handle), XG_OK);
    CHECK_EQ(gChannelCalls, 0);
    CHECK_EQ(gChannelEntries, 0);

    /* ③ 路径 B：绑定一个回 **MILD** 的替身 ⇒ 通道**被问过**（计数 1）⇒ 与路径 A
     *   **可区分** ⇒ 证明"MILD 被降级"不是"压根没绑定"。 */
    gChannelStatus = XG_UNSUPPORTED;
    XgI_AppScope_SetRegisterFn(&scriptedRegister);
    CHECK_EQ(XgI_AppScope_Register(handle), XG_OK);
    CHECK_EQ(gChannelCalls, 1);
    CHECK_EQ(gChannelEntries, 0);

    dropObject(handle);
    unbindAll();
}

XG_TEST(App, ScopeRegisterMildKeepsStoreCreateFlowIntact) {
    /* ★ **L9 调用点层面的"流程照常"**：`XgI_AppStore_Create` 在建好槽位后调用
     *   `XgI_AppScope_Register` ⇒ 通道回 MILD 时，L9 的**创建流程必须照常走完**
     *   （对象建成、句柄可解析）；通道回真实失败码时，创建**失败且不写出参**
     *   （失败契约：失败不写出参 ⇒ 调用方拿不到半写状态）。 */

    /* ── MILD ⇒ 创建流程照常 ─────────────────────────────────────────────── */
    resetDoubles();
    unbindAll();
    gChannelStatus = XG_NOT_IMPLEMENTED;
    XgI_AppScope_SetRegisterFn(&scriptedRegister);

    XgHandle handle = XG_HANDLE_NULL;
    CHECK_EQ(XgI_AppStore_Create(XG_APP_OBJ_LOCALE, &handle), XG_OK);
    CHECK(handle != XG_HANDLE_NULL);
    CHECK(handleAlive(handle));     /* ★ 对象确实建成并存活 */
    CHECK_EQ(gChannelCalls, 1);     /* 通道确实被问过 */
    CHECK_EQ(gChannelEntries, 0);   /* 未登记（跳过该路径） */
    dropObject(handle);

    /* ── 真实失败码 ⇒ 创建失败、**不写出参** ─────────────────────────────── */
    resetDoubles();
    unbindAll();
    gChannelStatus = XG_BAD_PARAM;
    XgI_AppScope_SetRegisterFn(&scriptedRegister);

    XgHandle failed = XG_HANDLE_NULL;
    CHECK_EQ(XgI_AppStore_Create(XG_APP_OBJ_LOCALE, &failed), XG_BAD_PARAM);
    /* ★ 失败**不写出参**（调用方拿不到半写状态） */
    CHECK(failed == XG_HANDLE_NULL);
    CHECK_EQ(gChannelCalls, 1);
    CHECK_EQ(gChannelEntries, 0);

    unbindAll();
}

XG_TEST(App, ScopeRegisterFollowsSeverityRuleForEveryCode) {
    /* ★ 判据 = **按严重级**（公共契约的 `XgStatus_Severity`）⇒ 本用例的**期望行为
     *   由公共契约自己决定**（不硬编码"哪些码是 MILD"）⇒ 契约分类若变，本用例自动
     *   跟随；实现的"按码列举"退化 ⇒ 在任何**非** `XG_NOT_IMPLEMENTED` 的 MILD 码上
     *   **红**。同时覆盖**非 MILD** 的真实失败码 ⇒ 防止"把真失败也吞了"。 */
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
        XgHandle handle = makeObject();

        gChannelStatus = code;
        XgI_AppScope_SetRegisterFn(&scriptedRegister);

        const XgStatus got = XgI_AppScope_Register(handle);
        if (mild) {
            CHECK_EQ(got, XG_OK);           /* MILD ⇒ 跳过该路径（不上抛） */
        } else {
            CHECK_EQ(got, code);            /* 真实失败码 ⇒ **原样上抛** */
        }
        CHECK_EQ(gChannelCalls, 1);         /* 通道确实被问过 */
        CHECK_EQ(gChannelEntries, 0);       /* 未登记（MILD 与真失败都不登记） */

        dropObject(handle);
    }
    unbindAll();
}

XG_TEST(App, ScopeRegisterPropagatesRealFailureCodesVerbatim) {
    /* ★ **反例**（防止"把真失败也吞了"）：**非 MILD** 的真实失败码必须**原样上抛**
     *   ⇒ 调用方才能按契约释放刚建的对象并上抛错误（失败契约 §3.2）。 */
    const XgStatus failures[] = { XG_BAD_PARAM, XG_RANGE, XG_BUSY, XG_OVERFLOW };
    for (const XgStatus code : failures) {
        /* 契约钉子：这些码**不是** MILD（若公共头改判 ⇒ 本用例先红 ⇒ 那是公共面
         *   的裁定变化，不是本实现的自由度）。 */
        CHECK(XgStatus_Severity(code) != XG_SEV_MILD);

        resetDoubles();
        unbindAll();
        XgHandle handle = makeObject();

        gChannelStatus = code;
        XgI_AppScope_SetRegisterFn(&scriptedRegister);

        /* 真实失败 ⇒ **原样上抛**（不降级、不吞掉）⇒ 调用方负责释放对象。 */
        CHECK_EQ(XgI_AppScope_Register(handle), code);
        CHECK_EQ(gChannelCalls, 1);
        CHECK_EQ(gChannelEntries, 0);   /* 失败 ⇒ 未登记 */

        dropObject(handle);
    }
    unbindAll();
}

XG_TEST(App, ScopeMildFileLeavesRegisterChannelUnbound) {
    /* ★ **收尾态判据**（跨文件污染护栏）：本文件末例收尾后，**进程级**登记通道必须
     *   处于"**未绑定**"态 ⇒ 否则后续文件（按链接顺序）会继承"已绑定"态 ⇒ "在活动
     *   作用域内创建应用实例"的用例会随**文件链接顺序**得到不同结果（flaky 隐患）。
     *   ⚠ 本用例**必须排在本文件最后**（它判的正是"上一例收尾后的状态"）。 */
    CHECK(XgI_AppScope_AskRegisterFn() == nullptr);
}
