/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestEdit.cpp
 *  模块:   tests（单元测试） / widget/basic（多行文本编辑）
 *  职责:   多行文本编辑的文本/上限/只读/换行策略与变更回调的断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/Controls/Basic/
 *      EditImpl.h`（内部私有头），因而能调用"用户编辑提交"派发口
 *      `XgIEdit_CommitText()`。
 *
 *      **与单行输入同口径**：只读被拒、超长被拒、程序化设置不触发回调、回调
 *      只在用户交互路径上派发——多行与单行是"同一份值模型 + 一条换行策略"，
 *      本文件断言的正是这份**一致性**。
 *
 *      **负例必须与正例同入口同形状**：每个负例都紧挨一个"同入口、同形状"的
 *      正例，并断言**状态真的变了**（文本变了 / 换行策略变了 / 回调计数变了）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/a11y、widget/edit、widget/interaction、
 *          widget/widget、widget/internal/editimpl
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：多行文本编辑测试）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Edit.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/Controls/Basic/EditImpl.h"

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

/// 变更回调的计数袋（借用 user 的持有方是**测试**，不是控件）。
struct ChangedCounter {
    int32_t calls = 0;        ///< 回调被调用的次数
    std::string lastText;     ///< 最近一次回调收到的文本
    void* lastUser = nullptr; ///< 最近一次回调收到的 user
};

/// 计数袋上的变更回调。
XgStatus onChanged(XgEdit edit, const char* text, void* user) {
    ChangedCounter* counter = static_cast<ChangedCounter*>(user);
    if (counter == nullptr) {
        return XG_BAD_PARAM;
    }
    counter->calls += 1;
    counter->lastText = (text != nullptr) ? text : "";
    counter->lastUser = user;
    (void)edit;
    return XG_OK;
}

/// 造一个多行文本编辑（游离控件）。
XgStatus makeEdit(XgEdit* out) {
    return XgWidget_Create(XG_WIDGET_KIND_EDIT, XG_HANDLE_NULL, out);
}

/// 取控件当前文本（测试辅助；失败返回空串）。
std::string textOf(XgEdit edit) {
    const char* text = nullptr;
    int32_t len = 0;
    if (XgEdit_AskText(edit, &text, &len) != XG_OK || text == nullptr) {
        return std::string();
    }
    return std::string(text, static_cast<size_t>(len));
}

/// 造一个**非法**的换行策略枚举值（越出枚举的值域）。
///
/// ⚠ 不能用 `static_cast`：编译器知道枚举的值域（0..2），越界转换会被
/// -Wconversion 判红 ⇒ "非法值被拒"这条契约就**根本写不出来**。这里用
/// memcpy 绕过编译期检查（位模式本身合法，运行时校验必须拒绝它）。
/// ⚠ 该越界位模式对 C++ 枚举对象而言是 UB ⇒ 本函数局部关闭 UBSan 的 enum
/// 检查（见上方宏的定义与理由）。
XGUI_TEST_NO_SANITIZE_ENUM
XgEditWrap invalidWrap() {
    const uint32_t raw = 99u;
    XgEditWrap out = XG_EDIT_WRAP_NONE;
    memcpy(&out, &raw, sizeof(out));
    return out;
}

}  // namespace

/* ── 参数契约 ─────────────────────────────────────────────────────────── */

XG_TEST(Edit, SetTextRejectsInvalidArguments) {
    XgEdit edit = XG_HANDLE_NULL;
    CHECK_EQ(makeEdit(&edit), XG_OK);
    CHECK(edit != XG_HANDLE_NULL);

    /* 正例：合法文本被接受且文本真的变了。 */
    CHECK_EQ(XgEdit_SetText(edit, "line1\nline2"), XG_OK);
    CHECK(textOf(edit) == "line1\nline2");

    /* 负例①：空文本指针 ⇒ XG_BAD_PARAM，且**文本未变**（同入口同形状对照）。 */
    CHECK_EQ(XgEdit_SetText(edit, nullptr), XG_BAD_PARAM);
    CHECK(textOf(edit) == "line1\nline2");

    /* 负例②：空句柄 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgEdit_SetText(XG_HANDLE_NULL, "x"), XG_BAD_PARAM);

    /* 负例③：句柄悬空（世代号不匹配）⇒ XG_STALE_HANDLE。 */
    const XgHandle stale = XgHandle_Make(XgHandle_AskSlot(edit),
                                         static_cast<uint8_t>(XgHandle_AskGen(edit) + 1u), 1u);
    CHECK_EQ(XgEdit_SetText(stale, "x"), XG_STALE_HANDLE);

    /* 负例④：种类不符（不是多行编辑）⇒ XG_BAD_PARAM。 */
    XgWidget label = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &label), XG_OK);
    CHECK_EQ(XgEdit_SetText(label, "x"), XG_BAD_PARAM);
}

/* ── 长度上限 ─────────────────────────────────────────────────────────── */

XG_TEST(Edit, OverlongWriteIsRejectedNotTruncated) {
    XgEdit edit = XG_HANDLE_NULL;
    CHECK_EQ(makeEdit(&edit), XG_OK);
    CHECK_EQ(XgEdit_SetMaxLength(edit, 4), XG_OK);

    /* 正例：恰好等于上限的文本被接受。 */
    CHECK_EQ(XgEdit_SetText(edit, "abcd"), XG_OK);
    CHECK(textOf(edit) == "abcd");

    /* 负例：超长写入 ⇒ XG_RANGE，且**文本长度不变**（不静默截断）。 */
    CHECK_EQ(XgEdit_SetText(edit, "abcde"), XG_RANGE);
    CHECK(textOf(edit) == "abcd");
    CHECK_EQ(textOf(edit).size(), static_cast<size_t>(4));
}

XG_TEST(Edit, TighteningMaxLengthDoesNotTruncate) {
    XgEdit edit = XG_HANDLE_NULL;
    CHECK_EQ(makeEdit(&edit), XG_OK);
    CHECK_EQ(XgEdit_SetText(edit, "abcdef"), XG_OK);
    /* 收紧上限 ⇒ **既有文本保留**（不静默丢字）。 */
    CHECK_EQ(XgEdit_SetMaxLength(edit, 3), XG_OK);
    CHECK(textOf(edit) == "abcdef");
}

/* ── 只读态（唯一事实源 = XG_STATE_READONLY） ─────────────────────────── */

XG_TEST(Edit, ReadOnlyRejectsSetText) {
    XgEdit edit = XG_HANDLE_NULL;
    CHECK_EQ(makeEdit(&edit), XG_OK);
    CHECK_EQ(XgEdit_SetText(edit, "keep"), XG_OK);

    /* 负例：只读态下 SetText ⇒ XG_READONLY，且**文本未变**。 */
    CHECK_EQ(XgInteraction_SetState(edit, XG_STATE_READONLY, true), XG_OK);
    CHECK_EQ(XgEdit_SetText(edit, "other"), XG_READONLY);
    CHECK(textOf(edit) == "keep");

    /* 负例：只读态下用户提交 ⇒ XG_READONLY，且**文本未变**。 */
    CHECK_EQ(XgIEdit_CommitText(edit, "other"), XG_READONLY);
    CHECK(textOf(edit) == "keep");

    /* 正例：解除只读后同一入口**真的**写入了新文本。 */
    CHECK_EQ(XgInteraction_SetState(edit, XG_STATE_READONLY, false), XG_OK);
    CHECK_EQ(XgEdit_SetText(edit, "other"), XG_OK);
    CHECK(textOf(edit) == "other");
}

/* ── 换行策略（行为） ─────────────────────────────────────────────────── */

XG_TEST(Edit, WrapRoundTrips) {
    XgEdit edit = XG_HANDLE_NULL;
    CHECK_EQ(makeEdit(&edit), XG_OK);
    XgEditWrap wrap = XG_EDIT_WRAP_NONE;
    /* 正例：默认按词折行。 */
    CHECK_EQ(XgEdit_AskWrap(edit, &wrap), XG_OK);
    CHECK_EQ(wrap, XG_EDIT_WRAP_WORD);

    /* 负例：出参为空 ⇒ XG_BAD_PARAM（换行策略保持不变）。 */
    CHECK_EQ(XgEdit_AskWrap(edit, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgEdit_AskWrap(edit, &wrap), XG_OK);
    CHECK_EQ(wrap, XG_EDIT_WRAP_WORD);

    /* 正例：切换策略 ⇒ 策略**真的**变了。 */
    CHECK_EQ(XgEdit_SetWrap(edit, XG_EDIT_WRAP_NONE), XG_OK);
    CHECK_EQ(XgEdit_AskWrap(edit, &wrap), XG_OK);
    CHECK_EQ(wrap, XG_EDIT_WRAP_NONE);
    CHECK_EQ(XgEdit_SetWrap(edit, XG_EDIT_WRAP_CHAR), XG_OK);
    CHECK_EQ(XgEdit_AskWrap(edit, &wrap), XG_OK);
    CHECK_EQ(wrap, XG_EDIT_WRAP_CHAR);
}

XG_TEST(Edit, InvalidWrapIsRejected) {
    XgEdit edit = XG_HANDLE_NULL;
    CHECK_EQ(makeEdit(&edit), XG_OK);
    CHECK_EQ(XgEdit_SetWrap(edit, XG_EDIT_WRAP_CHAR), XG_OK);

    /* 负例：非法枚举值 ⇒ XG_BAD_PARAM，且**策略保持不变**。 */
    CHECK_EQ(XgEdit_SetWrap(edit, invalidWrap()), XG_BAD_PARAM);
    XgEditWrap wrap = XG_EDIT_WRAP_NONE;
    CHECK_EQ(XgEdit_AskWrap(edit, &wrap), XG_OK);
    CHECK_EQ(wrap, XG_EDIT_WRAP_CHAR);
}

/* ── 回调生命周期 ─────────────────────────────────────────────────────── */

XG_TEST(Edit, ProgrammaticSetDoesNotFireChanged) {
    XgEdit edit = XG_HANDLE_NULL;
    CHECK_EQ(makeEdit(&edit), XG_OK);
    ChangedCounter counter;
    CHECK_EQ(XgEdit_SetChangedHandler(edit, &onChanged, &counter), XG_OK);

    /* 负例：程序化设置文本**不触发**变更回调（避免回环）。 */
    CHECK_EQ(XgEdit_SetText(edit, "abc"), XG_OK);
    CHECK_EQ(counter.calls, 0);

    /* 正例（同入口同形状）：用户提交**真的**派发了回调，且文本原样回传。 */
    CHECK_EQ(XgIEdit_CommitText(edit, "abcd"), XG_OK);
    CHECK_EQ(counter.calls, 1);
    CHECK(counter.lastText == "abcd");
    CHECK(counter.lastUser == &counter);
}

XG_TEST(Edit, CommitOverlongIsRejected) {
    XgEdit edit = XG_HANDLE_NULL;
    CHECK_EQ(makeEdit(&edit), XG_OK);
    ChangedCounter counter;
    CHECK_EQ(XgEdit_SetChangedHandler(edit, &onChanged, &counter), XG_OK);
    CHECK_EQ(XgEdit_SetMaxLength(edit, 3), XG_OK);
    CHECK_EQ(XgEdit_SetText(edit, "abc"), XG_OK);

    /* 负例：超长提交 ⇒ XG_RANGE，文本未变且**不派发**回调。 */
    CHECK_EQ(XgIEdit_CommitText(edit, "abcd"), XG_RANGE);
    CHECK(textOf(edit) == "abc");
    CHECK_EQ(counter.calls, 0);

    /* 正例：未超长的提交 ⇒ 真的落值并派发回调。 */
    CHECK_EQ(XgIEdit_CommitText(edit, "ab"), XG_OK);
    CHECK(textOf(edit) == "ab");
    CHECK_EQ(counter.calls, 1);
}

/* ── 默认绘制与清扫 ───────────────────────────────────────────────────── */

XG_TEST(Edit, DefaultPaintRejectsNullContext) {
    XgEdit edit = XG_HANDLE_NULL;
    CHECK_EQ(makeEdit(&edit), XG_OK);
    /* 负例：绘制上下文为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgIEdit_DefaultPaint(edit, nullptr, nullptr), XG_BAD_PARAM);
    /* 正例（同入口同形状）：合法上下文 ⇒ XG_OK。 */
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(ctx));
    ctx.scale = 1.0f;
    CHECK_EQ(XgIEdit_DefaultPaint(edit, &ctx, nullptr), XG_OK);
}

XG_TEST(Edit, ResetRegistryIsIdempotent) {
    XgEdit edit = XG_HANDLE_NULL;
    CHECK_EQ(makeEdit(&edit), XG_OK);
    CHECK_EQ(XgEdit_SetText(edit, "abc"), XG_OK);
    /* 正例：清扫返回 XG_OK 且**可重复调用**（幂等）。 */
    CHECK_EQ(XgIEdit_ResetRegistry(), XG_OK);
    CHECK_EQ(XgIEdit_ResetRegistry(), XG_OK);
    /* 清扫后既有控件的控件层状态失效（须重新创建）——文本回到初始的空串。 */
    CHECK(textOf(edit).empty());
}
