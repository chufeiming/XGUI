/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestToggle.cpp
 *  模块:   tests（单元测试） / widget/basic（开关/复选/单选）
 *  职责:   开关的勾选态单一存储、互斥取消、标签与回调的断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/Controls/Basic/
 *      ToggleImpl.h`（内部私有头），因而能调用"用户激活"派发口
 *      `XgIToggle_Activate()`。
 *      **"勾选态的唯一存储"必须被证明**：外部经 `XgInteraction_SetState()`
 *      直写 `XG_STATE_CHECKED` 时，勾选态**随之改变**（单一存储的必然结果），
 *      但**不**触发 RADIO 互斥、**不**触发回调——这两条是控件层语义。
 *
 *      **互斥必须被证明**：置 RADIO 勾选后，同父兄弟控件的勾选态**确实被取消**
 *      （不是"看起来取消了"）。
 *
 *      **负例必须与正例同入口同形状**：每个负例都紧挨一个"同入口、同形状"的
 *      正例，并断言**状态真的变了**。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/a11y、widget/interaction、widget/toggle、
 *          widget/widget、widget/internal/toggleimpl
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：开关测试）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Toggle.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/Controls/Basic/ToggleImpl.h"

namespace {

/// **故意**构造越界枚举值的辅助函数：局部关闭 UBSan 的 enum 检查。
///
/// 理由：C++ 标准规定枚举对象**只能**持有其值域内的值 ⇒ "非法枚举值被拒"这条
/// 契约在纯 C++ 里**无法被合法地测到**（而公共面是纯 C ABI，C 侧可以传任意
/// 整数）。本辅助函数用 memcpy 造出越界的位模式来验证**运行期校验**，其 UB
/// 是**有意且局部**的 ⇒ 只在这一个函数上关闭 enum 消毒器，不影响其它断言。
#if defined(__GNUC__)
#define XGUI_TEST_NO_SANITIZE_ENUM __attribute__((no_sanitize("undefined")))
#else
#define XGUI_TEST_NO_SANITIZE_ENUM
#endif

/// 勾选态回调的计数袋（借用 user 的持有方是**测试**，不是控件）。
struct ToggledCounter {
    int32_t calls = 0;                     ///< 回调被调用的次数
    XgToggleCheckState last = XG_TOGGLE_CHECK_UNCHECKED;  ///< 最近一次回调的勾选态
    void* lastUser = nullptr;              ///< 最近一次回调收到的 user
};

/// 计数袋上的勾选态回调。
XgStatus onToggled(XgToggle toggle, XgToggleCheckState state, void* user) {
    ToggledCounter* counter = static_cast<ToggledCounter*>(user);
    if (counter == nullptr) {
        return XG_BAD_PARAM;
    }
    counter->calls += 1;
    counter->last = state;
    counter->lastUser = user;
    (void)toggle;
    return XG_OK;
}

/// 造一个开关（游离控件）。
XgStatus makeToggle(XgToggle* out) {
    return XgWidget_Create(XG_WIDGET_KIND_TOGGLE, XG_HANDLE_NULL, out);
}

/// 造一个面板（用作单选按钮的共同父控件）。
XgStatus makePanel(XgWidget* out) {
    return XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, out);
}

/// 造一个**非法**的勾选态枚举值（越出枚举的值域）。
///
/// ⚠ 不能用 `static_cast`：编译器知道枚举的值域（0..2），越界转换会被
/// -Wconversion 判红 ⇒ "非法值被拒"这条契约就**根本写不出来**。这里用
/// memcpy 绕过编译期检查（位模式本身合法，运行时校验必须拒绝它）。
/// ⚠ 该越界位模式对 C++ 枚举对象而言是 UB（枚举只许持有值域内的值）⇒ 本函数
/// 局部关闭 UBSan 的 enum 检查（见上方宏的定义与理由）。
XGUI_TEST_NO_SANITIZE_ENUM
XgToggleCheckState invalidCheckState() {
    const uint32_t raw = 99u;
    XgToggleCheckState out = XG_TOGGLE_CHECK_UNCHECKED;
    memcpy(&out, &raw, sizeof(out));
    return out;
}

}  // namespace

/* ── 勾选态：唯一存储 = 交互状态位 ────────────────────────────────────── */

XG_TEST(Toggle, CheckStateRoundTrips) {
    XgToggle toggle = XG_HANDLE_NULL;
    CHECK_EQ(makeToggle(&toggle), XG_OK);
    XgToggleCheckState check = XG_TOGGLE_CHECK_INDETERMINATE;

    /* 正例：默认未勾选。 */
    CHECK_EQ(XgToggle_AskCheckState(toggle, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_UNCHECKED);

    /* 正例：置为已勾选 ⇒ 真的变了。 */
    CHECK_EQ(XgToggle_SetCheckState(toggle, XG_TOGGLE_CHECK_CHECKED), XG_OK);
    CHECK_EQ(XgToggle_AskCheckState(toggle, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_CHECKED);

    /* 正例：置为未定 ⇒ **已勾选被取消**（二者互斥）。 */
    CHECK_EQ(XgToggle_SetCheckState(toggle, XG_TOGGLE_CHECK_INDETERMINATE), XG_OK);
    CHECK_EQ(XgToggle_AskCheckState(toggle, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_INDETERMINATE);
    uint32_t bits = XG_STATE_NONE;
    CHECK_EQ(XgInteraction_AskState(toggle, &bits), XG_OK);
    CHECK((bits & XG_STATE_CHECKED) == 0u);

    /* 正例：置为未勾选 ⇒ 真的变了。 */
    CHECK_EQ(XgToggle_SetCheckState(toggle, XG_TOGGLE_CHECK_UNCHECKED), XG_OK);
    CHECK_EQ(XgToggle_AskCheckState(toggle, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_UNCHECKED);

    /* 负例：非法枚举值 ⇒ XG_BAD_PARAM，且勾选态**未变**。 */
    CHECK_EQ(XgToggle_SetCheckState(toggle, invalidCheckState()), XG_BAD_PARAM);
    CHECK_EQ(XgToggle_AskCheckState(toggle, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_UNCHECKED);

    /* 负例：出参为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgToggle_AskCheckState(toggle, nullptr), XG_BAD_PARAM);
}

XG_TEST(Toggle, ExternalStateWriteChangesCheckStateWithoutCallback) {
    XgToggle toggle = XG_HANDLE_NULL;
    CHECK_EQ(makeToggle(&toggle), XG_OK);
    ToggledCounter counter;
    CHECK_EQ(XgToggle_SetToggledHandler(toggle, &onToggled, &counter), XG_OK);

    /* 外部直写状态位 ⇒ 勾选态**随之改变**（单一存储的必然结果）。 */
    CHECK_EQ(XgInteraction_SetState(toggle, XG_STATE_CHECKED, true), XG_OK);
    XgToggleCheckState check = XG_TOGGLE_CHECK_UNCHECKED;
    CHECK_EQ(XgToggle_AskCheckState(toggle, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_CHECKED);

    /* 负例：低层入口**不触发**回调（回调是控件层语义）。 */
    CHECK_EQ(counter.calls, 0);

    /* 正例：受控入口**真的**触发了回调（且状态真的变了）。 */
    CHECK_EQ(XgToggle_SetCheckState(toggle, XG_TOGGLE_CHECK_UNCHECKED), XG_OK);
    CHECK_EQ(counter.calls, 1);
    CHECK_EQ(counter.last, XG_TOGGLE_CHECK_UNCHECKED);
    CHECK(counter.lastUser == &counter);
}

/* ── 单选互斥（同父 + RADIO 角色） ─────────────────────────────────────── */

XG_TEST(Toggle, RadioMutualExclusionUnchecksSibling) {
    XgWidget panel = XG_HANDLE_NULL;
    CHECK_EQ(makePanel(&panel), XG_OK);
    XgToggle first = XG_HANDLE_NULL;
    XgToggle second = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_TOGGLE, panel, &first), XG_OK);
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_TOGGLE, panel, &second), XG_OK);
    /* 单选按钮的角色必须**先于**第一次 XgToggle_* 调用登记（角色创建后不可变）。 */
    CHECK_EQ(XgA11y_Register(first, XG_ROLE_RADIO_DEFAULT), XG_OK);
    CHECK_EQ(XgA11y_Register(second, XG_ROLE_RADIO_DEFAULT), XG_OK);

    XgToggleCheckState check = XG_TOGGLE_CHECK_UNCHECKED;

    /* 正例：勾选第一个 ⇒ 它真的被勾选了。 */
    CHECK_EQ(XgToggle_SetCheckState(first, XG_TOGGLE_CHECK_CHECKED), XG_OK);
    CHECK_EQ(XgToggle_AskCheckState(first, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_CHECKED);

    /* 负例（对照）：第二个**没有**被勾选（互斥只取消已勾选的兄弟）。 */
    CHECK_EQ(XgToggle_AskCheckState(second, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_UNCHECKED);

    /* 正例：勾选第二个 ⇒ 第一个的勾选态**真的被取消**。 */
    CHECK_EQ(XgToggle_SetCheckState(second, XG_TOGGLE_CHECK_CHECKED), XG_OK);
    CHECK_EQ(XgToggle_AskCheckState(second, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_CHECKED);
    CHECK_EQ(XgToggle_AskCheckState(first, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_UNCHECKED);
}

XG_TEST(Toggle, NonRadioSiblingsAreNotMutuallyExclusive) {
    XgWidget panel = XG_HANDLE_NULL;
    CHECK_EQ(makePanel(&panel), XG_OK);
    XgToggle first = XG_HANDLE_NULL;
    XgToggle second = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_TOGGLE, panel, &first), XG_OK);
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_TOGGLE, panel, &second), XG_OK);
    XgToggleCheckState check = XG_TOGGLE_CHECK_UNCHECKED;

    /* 正例：勾选第一个（TOGGLE 角色 ⇒ 非单选）。 */
    CHECK_EQ(XgToggle_SetCheckState(first, XG_TOGGLE_CHECK_CHECKED), XG_OK);
    CHECK_EQ(XgToggle_AskCheckState(first, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_CHECKED);

    /* 负例（对照）：非 RADIO 的兄弟**不被**互斥取消（各自独立）。 */
    CHECK_EQ(XgToggle_SetCheckState(second, XG_TOGGLE_CHECK_CHECKED), XG_OK);
    CHECK_EQ(XgToggle_AskCheckState(first, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_CHECKED);
    CHECK_EQ(XgToggle_AskCheckState(second, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_CHECKED);
}

/* ── 标签 ─────────────────────────────────────────────────────────────── */

XG_TEST(Toggle, LabelRoundTrips) {
    XgToggle toggle = XG_HANDLE_NULL;
    CHECK_EQ(makeToggle(&toggle), XG_OK);
    const char* label = nullptr;
    int32_t len = -1;

    /* 正例：设置标签 ⇒ 读回同一文本（复制持有）。 */
    CHECK_EQ(XgToggle_SetLabel(toggle, "Enable"), XG_OK);
    CHECK_EQ(XgToggle_AskLabel(toggle, &label, &len), XG_OK);
    CHECK(label != nullptr && strcmp(label, "Enable") == 0);
    CHECK_EQ(len, 6);

    /* 负例：空文本指针 ⇒ XG_BAD_PARAM，且**标签未变**（同入口同形状对照）。 */
    CHECK_EQ(XgToggle_SetLabel(toggle, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgToggle_AskLabel(toggle, &label, &len), XG_OK);
    CHECK(label != nullptr && strcmp(label, "Enable") == 0);

    /* 负例：出参为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgToggle_AskLabel(toggle, nullptr, nullptr), XG_BAD_PARAM);
}

/* ── 用户激活与回调 ───────────────────────────────────────────────────── */

XG_TEST(Toggle, ActivateTogglesAndFiresCallback) {
    XgToggle toggle = XG_HANDLE_NULL;
    CHECK_EQ(makeToggle(&toggle), XG_OK);
    ToggledCounter counter;
    CHECK_EQ(XgToggle_SetToggledHandler(toggle, &onToggled, &counter), XG_OK);
    XgToggleCheckState check = XG_TOGGLE_CHECK_UNCHECKED;

    /* 正例：用户激活 ⇒ 真的变成已勾选，且回调被派发。 */
    CHECK_EQ(XgIToggle_Activate(toggle), XG_OK);
    CHECK_EQ(XgToggle_AskCheckState(toggle, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_CHECKED);
    CHECK_EQ(counter.calls, 1);
    CHECK_EQ(counter.last, XG_TOGGLE_CHECK_CHECKED);

    /* 正例：再次激活 ⇒ 真的变回未勾选，且回调再次被派发。 */
    CHECK_EQ(XgIToggle_Activate(toggle), XG_OK);
    CHECK_EQ(XgToggle_AskCheckState(toggle, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_UNCHECKED);
    CHECK_EQ(counter.calls, 2);
}

XG_TEST(Toggle, DisabledToggleDoesNotFireCallback) {
    XgToggle toggle = XG_HANDLE_NULL;
    CHECK_EQ(makeToggle(&toggle), XG_OK);
    ToggledCounter counter;
    CHECK_EQ(XgToggle_SetToggledHandler(toggle, &onToggled, &counter), XG_OK);

    /* 负例：禁用态下用户激活**不派发**回调，勾选态也**未变**。 */
    CHECK_EQ(XgInteraction_SetState(toggle, XG_STATE_DISABLED, true), XG_OK);
    CHECK_EQ(XgIToggle_Activate(toggle), XG_OK);
    CHECK_EQ(counter.calls, 0);
    XgToggleCheckState check = XG_TOGGLE_CHECK_CHECKED;
    CHECK_EQ(XgToggle_AskCheckState(toggle, &check), XG_OK);
    CHECK_EQ(check, XG_TOGGLE_CHECK_UNCHECKED);

    /* 正例：解除禁用后同一入口**真的**派发了回调。 */
    CHECK_EQ(XgInteraction_SetState(toggle, XG_STATE_DISABLED, false), XG_OK);
    CHECK_EQ(XgIToggle_Activate(toggle), XG_OK);
    CHECK_EQ(counter.calls, 1);
}

/* ── 默认绘制与清扫 ───────────────────────────────────────────────────── */

XG_TEST(Toggle, DefaultPaintRejectsNullContext) {
    XgToggle toggle = XG_HANDLE_NULL;
    CHECK_EQ(makeToggle(&toggle), XG_OK);
    /* 负例：绘制上下文为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgIToggle_DefaultPaint(toggle, nullptr, nullptr), XG_BAD_PARAM);
    /* 正例（同入口同形状）：合法上下文 ⇒ XG_OK。 */
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(ctx));
    ctx.scale = 1.0f;
    CHECK_EQ(XgIToggle_DefaultPaint(toggle, &ctx, nullptr), XG_OK);
}

XG_TEST(Toggle, ResetRegistryIsIdempotent) {
    XgToggle toggle = XG_HANDLE_NULL;
    CHECK_EQ(makeToggle(&toggle), XG_OK);
    CHECK_EQ(XgToggle_SetLabel(toggle, "Enable"), XG_OK);
    /* 正例：清扫返回 XG_OK 且**可重复调用**（幂等）。 */
    CHECK_EQ(XgIToggle_ResetRegistry(), XG_OK);
    CHECK_EQ(XgIToggle_ResetRegistry(), XG_OK);
    /* 清扫后既有控件的控件层状态失效（须重新创建）——标签回到初始的空串。 */
    const char* label = nullptr;
    int32_t len = -1;
    CHECK_EQ(XgToggle_AskLabel(toggle, &label, &len), XG_OK);
    CHECK(label != nullptr && label[0] == '\0');
    CHECK_EQ(len, 0);
}
