/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestTextLine.cpp
 *  模块:   tests（单元测试） / widget/basic（单行文本输入）
 *  职责:   单行文本输入的文本/上限/只读/密码态与变更回调的断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/Controls/Basic/
 *      TextLineImpl.h`（内部私有头），因而能调用"用户编辑提交"派发口
 *      `XgITextLine_CommitText()` 与呈现文本入口 `XgITextLine_DisplayText()`。
 *
 *      **密码态必须被证明**：断言"朗读路径（a11y 名称/值）拿到的是**掩码**、
 *      而 `XgTextLine_AskText()` 拿到的是**明文**"——朗读明文密码是信息泄漏
 *      （负责人裁定，2026-10-21），这条契约不能只写在文档里。
 *
 *      **负例必须与正例同入口同形状**：每个负例都紧挨一个"同入口、同形状"的
 *      正例，并断言**状态真的变了**（文本长度变了 / 回调计数变了 / 状态位变了）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/a11y、widget/interaction、widget/textline、
 *          widget/widget、widget/internal/textlineimpl
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：单行文本输入测试）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/TextLine.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/Controls/Basic/TextLineImpl.h"

namespace {

/// 变更回调的计数袋（借用 user 的持有方是**测试**，不是控件）。
struct ChangedCounter {
    int32_t calls = 0;       ///< 回调被调用的次数
    std::string lastText;    ///< 最近一次回调收到的文本
    void* lastUser = nullptr;///< 最近一次回调收到的 user
};

/// 计数袋上的变更回调。
XgStatus onChanged(XgTextLine line, const char* text, void* user) {
    ChangedCounter* counter = static_cast<ChangedCounter*>(user);
    if (counter == nullptr) {
        return XG_BAD_PARAM;
    }
    counter->calls += 1;
    counter->lastText = (text != nullptr) ? text : "";
    counter->lastUser = user;
    (void)line;
    return XG_OK;
}

/// 造一个单行文本输入（游离控件）。
XgStatus makeLine(XgTextLine* out) {
    return XgWidget_Create(XG_WIDGET_KIND_TEXT, XG_HANDLE_NULL, out);
}

/// 取控件当前文本（测试辅助；失败返回空串）。
std::string textOf(XgTextLine line) {
    const char* text = nullptr;
    int32_t len = 0;
    if (XgTextLine_AskText(line, &text, &len) != XG_OK || text == nullptr) {
        return std::string();
    }
    return std::string(text, static_cast<size_t>(len));
}

}  // namespace

/* ── 参数契约 ─────────────────────────────────────────────────────────── */

XG_TEST(TextLine, SetTextRejectsInvalidArguments) {
    XgTextLine line = XG_HANDLE_NULL;
    CHECK_EQ(makeLine(&line), XG_OK);
    CHECK(line != XG_HANDLE_NULL);

    /* 正例：合法文本被接受且文本真的变了。 */
    CHECK_EQ(XgTextLine_SetText(line, "abc"), XG_OK);
    CHECK(textOf(line) == "abc");

    /* 负例①：空文本指针 ⇒ XG_BAD_PARAM，且**文本未变**（同入口同形状对照）。 */
    CHECK_EQ(XgTextLine_SetText(line, nullptr), XG_BAD_PARAM);
    CHECK(textOf(line) == "abc");

    /* 负例②：空句柄 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgTextLine_SetText(XG_HANDLE_NULL, "x"), XG_BAD_PARAM);

    /* 负例③：句柄悬空（世代号不匹配）⇒ XG_STALE_HANDLE。 */
    const XgHandle stale = XgHandle_Make(XgHandle_AskSlot(line),
                                         static_cast<uint8_t>(XgHandle_AskGen(line) + 1u), 1u);
    CHECK_EQ(XgTextLine_SetText(stale, "x"), XG_STALE_HANDLE);

    /* 负例④：种类不符（不是单行输入）⇒ XG_BAD_PARAM。 */
    XgWidget label = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &label), XG_OK);
    CHECK_EQ(XgTextLine_SetText(label, "x"), XG_BAD_PARAM);
}

/* ── 长度上限 ─────────────────────────────────────────────────────────── */

XG_TEST(TextLine, OverlongWriteIsRejectedNotTruncated) {
    XgTextLine line = XG_HANDLE_NULL;
    CHECK_EQ(makeLine(&line), XG_OK);
    CHECK_EQ(XgTextLine_SetMaxLength(line, 4), XG_OK);

    /* 正例：恰好等于上限的文本被接受（长度 4）。 */
    CHECK_EQ(XgTextLine_SetText(line, "abcd"), XG_OK);
    CHECK(textOf(line) == "abcd");
    const size_t before = textOf(line).size();

    /* 负例：超长写入 ⇒ XG_RANGE，且**文本长度不变**（不静默截断）。 */
    CHECK_EQ(XgTextLine_SetText(line, "abcde"), XG_RANGE);
    CHECK_EQ(textOf(line).size(), before);
    CHECK(textOf(line) == "abcd");

    /* 负例：负数上限 ⇒ XG_BAD_PARAM，且上限保持不变。 */
    CHECK_EQ(XgTextLine_SetMaxLength(line, -1), XG_BAD_PARAM);
    int32_t limit = -1;
    CHECK_EQ(XgTextLine_AskMaxLength(line, &limit), XG_OK);
    CHECK_EQ(limit, 4);
}

XG_TEST(TextLine, TighteningMaxLengthDoesNotTruncate) {
    XgTextLine line = XG_HANDLE_NULL;
    CHECK_EQ(makeLine(&line), XG_OK);
    /* 先不限长，写入 6 字节。 */
    CHECK_EQ(XgTextLine_SetText(line, "abcdef"), XG_OK);
    CHECK(textOf(line) == "abcdef");

    /* 收紧上限到 3 ⇒ **既有文本保留**（不静默丢字）。 */
    CHECK_EQ(XgTextLine_SetMaxLength(line, 3), XG_OK);
    CHECK(textOf(line) == "abcdef");

    /* 正例：后续写入受新上限约束。 */
    CHECK_EQ(XgTextLine_SetText(line, "abc"), XG_OK);
    CHECK(textOf(line) == "abc");
}

/* ── 只读态（唯一事实源 = XG_STATE_READONLY） ─────────────────────────── */

XG_TEST(TextLine, ReadOnlyRejectsSetText) {
    XgTextLine line = XG_HANDLE_NULL;
    CHECK_EQ(makeLine(&line), XG_OK);
    CHECK_EQ(XgTextLine_SetText(line, "keep"), XG_OK);

    /* 负例：只读态下 SetText ⇒ XG_READONLY，且**文本未变**。 */
    CHECK_EQ(XgInteraction_SetState(line, XG_STATE_READONLY, true), XG_OK);
    CHECK_EQ(XgTextLine_SetText(line, "other"), XG_READONLY);
    CHECK(textOf(line) == "keep");

    /* 负例：只读态下用户提交 ⇒ XG_READONLY，且**文本未变**。 */
    CHECK_EQ(XgITextLine_CommitText(line, "other"), XG_READONLY);
    CHECK(textOf(line) == "keep");

    /* 正例：解除只读后同一入口**真的**写入了新文本。 */
    CHECK_EQ(XgInteraction_SetState(line, XG_STATE_READONLY, false), XG_OK);
    CHECK_EQ(XgTextLine_SetText(line, "other"), XG_OK);
    CHECK(textOf(line) == "other");
}

/* ── 密码态：值是明文、朗读是掩码 ─────────────────────────────────────── */

XG_TEST(TextLine, PasswordMasksA11yButKeepsPlaintextValue) {
    XgTextLine line = XG_HANDLE_NULL;
    CHECK_EQ(makeLine(&line), XG_OK);
    CHECK_EQ(XgTextLine_SetText(line, "secret"), XG_OK);

    /* 正例①：非密码态 ⇒ 朗读路径与程序化读取**都是明文**。 */
    const char* name = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgA11y_AskName(line, &name, &len), XG_OK);
    CHECK(name != nullptr && strcmp(name, "secret") == 0);

    /* 打开密码态 ⇒ 呈现/朗读文本换成掩码。 */
    CHECK_EQ(XgTextLine_SetPassword(line, true), XG_OK);
    bool password = false;
    CHECK_EQ(XgTextLine_AskPassword(line, &password), XG_OK);
    CHECK(password);

    /* 正例②：程序化读取**仍是明文**（值归值，显示归显示）。 */
    CHECK(textOf(line) == "secret");

    /* 负例（对照）：朗读路径拿到的是**掩码**，不是明文 —— 朗读明文即信息泄漏。 */
    CHECK_EQ(XgA11y_AskName(line, &name, &len), XG_OK);
    CHECK(name != nullptr && strcmp(name, "secret") != 0);
    CHECK(name != nullptr && strcmp(name, "******") == 0);
    CHECK_EQ(len, 6);
    const char* value = nullptr;
    CHECK_EQ(XgA11y_AskValue(line, &value, &len), XG_OK);
    CHECK(value != nullptr && strcmp(value, "******") == 0);
    /* 呈现文本（宿主排版用）同样是掩码。 */
    const char* display = nullptr;
    CHECK_EQ(XgITextLine_DisplayText(line, &display, &len), XG_OK);
    CHECK(display != nullptr && strcmp(display, "******") == 0);

    /* 正例③：关掉密码态 ⇒ 朗读路径恢复明文（且确实变了）。 */
    CHECK_EQ(XgTextLine_SetPassword(line, false), XG_OK);
    CHECK_EQ(XgA11y_AskName(line, &name, &len), XG_OK);
    CHECK(name != nullptr && strcmp(name, "secret") == 0);
}

XG_TEST(TextLine, PasswordMaskCoversCodePointsNotBytes) {
    XgTextLine line = XG_HANDLE_NULL;
    CHECK_EQ(makeLine(&line), XG_OK);
    /* "中" 是 3 字节 UTF-8 ⇒ 掩码按**码点**给一个字符。 */
    CHECK_EQ(XgTextLine_SetText(line, "中a"), XG_OK);
    CHECK_EQ(XgTextLine_SetPassword(line, true), XG_OK);
    const char* display = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgITextLine_DisplayText(line, &display, &len), XG_OK);
    CHECK(display != nullptr && strcmp(display, "**") == 0);
    CHECK_EQ(len, 2);
    /* 明文仍是 4 字节（值归值）。 */
    CHECK_EQ(textOf(line).size(), static_cast<size_t>(4));
}

/* ── 回调生命周期 ─────────────────────────────────────────────────────── */

XG_TEST(TextLine, ProgrammaticSetDoesNotFireChanged) {
    XgTextLine line = XG_HANDLE_NULL;
    CHECK_EQ(makeLine(&line), XG_OK);
    ChangedCounter counter;
    CHECK_EQ(XgTextLine_SetChangedHandler(line, &onChanged, &counter), XG_OK);

    /* 负例：程序化设置文本**不触发**变更回调（避免回环）。 */
    CHECK_EQ(XgTextLine_SetText(line, "abc"), XG_OK);
    CHECK_EQ(counter.calls, 0);

    /* 正例（同入口同形状）：用户提交**真的**派发了回调，且文本原样回传。 */
    CHECK_EQ(XgITextLine_CommitText(line, "abcd"), XG_OK);
    CHECK_EQ(counter.calls, 1);
    CHECK(counter.lastText == "abcd");
    CHECK(counter.lastUser == &counter);
}

XG_TEST(TextLine, CommitWithSameTextDoesNotFireChanged) {
    XgTextLine line = XG_HANDLE_NULL;
    CHECK_EQ(makeLine(&line), XG_OK);
    ChangedCounter counter;
    CHECK_EQ(XgTextLine_SetChangedHandler(line, &onChanged, &counter), XG_OK);
    CHECK_EQ(XgTextLine_SetText(line, "abc"), XG_OK);

    /* 负例：提交**未变化**的文本 ⇒ 不是"变更" ⇒ 不派发回调。 */
    CHECK_EQ(XgITextLine_CommitText(line, "abc"), XG_OK);
    CHECK_EQ(counter.calls, 0);
    CHECK(textOf(line) == "abc");

    /* 正例：提交变化的文本 ⇒ 回调**真的**被调用。 */
    CHECK_EQ(XgITextLine_CommitText(line, "abcd"), XG_OK);
    CHECK_EQ(counter.calls, 1);
}

XG_TEST(TextLine, CommitOverlongIsRejected) {
    XgTextLine line = XG_HANDLE_NULL;
    CHECK_EQ(makeLine(&line), XG_OK);
    ChangedCounter counter;
    CHECK_EQ(XgTextLine_SetChangedHandler(line, &onChanged, &counter), XG_OK);
    CHECK_EQ(XgTextLine_SetMaxLength(line, 3), XG_OK);
    CHECK_EQ(XgTextLine_SetText(line, "abc"), XG_OK);

    /* 负例：超长提交 ⇒ XG_RANGE，文本未变且**不派发**回调。 */
    CHECK_EQ(XgITextLine_CommitText(line, "abcd"), XG_RANGE);
    CHECK(textOf(line) == "abc");
    CHECK_EQ(counter.calls, 0);

    /* 正例：未超长的提交 ⇒ 真的落值并派发回调。 */
    CHECK_EQ(XgITextLine_CommitText(line, "ab"), XG_OK);
    CHECK(textOf(line) == "ab");
    CHECK_EQ(counter.calls, 1);
}

/* ── 默认绘制与清扫 ───────────────────────────────────────────────────── */

XG_TEST(TextLine, DefaultPaintRejectsNullContext) {
    XgTextLine line = XG_HANDLE_NULL;
    CHECK_EQ(makeLine(&line), XG_OK);
    /* 负例：绘制上下文为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgITextLine_DefaultPaint(line, nullptr, nullptr), XG_BAD_PARAM);
    /* 正例（同入口同形状）：合法上下文 ⇒ XG_OK。 */
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(ctx));
    ctx.scale = 1.0f;
    CHECK_EQ(XgITextLine_DefaultPaint(line, &ctx, nullptr), XG_OK);
}

XG_TEST(TextLine, ResetRegistryIsIdempotent) {
    XgTextLine line = XG_HANDLE_NULL;
    CHECK_EQ(makeLine(&line), XG_OK);
    CHECK_EQ(XgTextLine_SetText(line, "abc"), XG_OK);
    /* 正例：清扫返回 XG_OK 且**可重复调用**（幂等）。 */
    CHECK_EQ(XgITextLine_ResetRegistry(), XG_OK);
    CHECK_EQ(XgITextLine_ResetRegistry(), XG_OK);
    /* 清扫后既有控件的控件层状态失效（须重新创建）——文本回到初始的空串。 */
    CHECK(textOf(line).empty());
}
