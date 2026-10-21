/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestLabel.cpp
 *  模块:   tests（单元测试） / widget/basic（标签）
 *  职责:   标签的文本/换行值模型、无障碍名称与默认绘制的断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/Controls/Basic/
 *      LabelImpl.h`（内部私有头），因而能调用层内入口 `XgILabel_DefaultPaint()`
 *      与 `XgILabel_ResetRegistry()`。
 *
 *      **负例必须与正例同入口同形状**：每个负例都紧挨一个"同入口、同形状"的
 *      正例，并断言**状态真的变了**（文本变了 / 换行标志变了 / 名称变了），
 *      杜绝"断言恒真"的假绿灯（lint L008 辅助保证）。
 *
 *      **对齐不在本文件断言**：对齐是**样式属性**（`XG_STYLE_PROP_TEXT_ALIGN`），
 *      不是控件 API ⇒ 控件层没有"设置对齐"的入口，测试也不该去找一个。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/a11y、widget/label、widget/widget、
 *          widget/internal/labelimpl
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：标签测试）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Label.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/Controls/Basic/LabelImpl.h"

namespace {

/// 造一个标签（游离控件；不挂父，避免影响 a11y 树的父子链）。
XgStatus makeLabel(XgLabel* out) {
    return XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, out);
}

}  // namespace

/* ── 参数契约 ─────────────────────────────────────────────────────────── */

XG_TEST(Label, SetTextRejectsInvalidArguments) {
    XgLabel label = XG_HANDLE_NULL;
    CHECK_EQ(makeLabel(&label), XG_OK);
    CHECK(label != XG_HANDLE_NULL);

    /* 正例：合法文本被接受且文本真的变了。 */
    CHECK_EQ(XgLabel_SetText(label, "Hello"), XG_OK);
    const char* text = nullptr;
    int32_t len = -1;
    CHECK_EQ(XgLabel_AskText(label, &text, &len), XG_OK);
    CHECK(text != nullptr && strcmp(text, "Hello") == 0);
    CHECK_EQ(len, 5);

    /* 负例①：空文本指针 ⇒ XG_BAD_PARAM，且**文本未变**（同入口同形状对照）。 */
    CHECK_EQ(XgLabel_SetText(label, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgLabel_AskText(label, &text, &len), XG_OK);
    CHECK(text != nullptr && strcmp(text, "Hello") == 0);
    CHECK_EQ(len, 5);

    /* 负例②：空句柄 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLabel_SetText(XG_HANDLE_NULL, "x"), XG_BAD_PARAM);

    /* 负例③：句柄悬空（世代号不匹配）⇒ XG_STALE_HANDLE。 */
    const XgHandle stale = XgHandle_Make(XgHandle_AskSlot(label),
                                         static_cast<uint8_t>(XgHandle_AskGen(label) + 1u), 1u);
    CHECK_EQ(XgLabel_SetText(stale, "x"), XG_STALE_HANDLE);

    /* 负例④：种类不符（不是标签）⇒ XG_BAD_PARAM。 */
    XgWidget button = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, &button), XG_OK);
    CHECK_EQ(XgLabel_SetText(button, "x"), XG_BAD_PARAM);
}

XG_TEST(Label, AskTextRejectsNullOut) {
    XgLabel label = XG_HANDLE_NULL;
    CHECK_EQ(makeLabel(&label), XG_OK);
    /* 负例：出参为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgLabel_AskText(label, nullptr, nullptr), XG_BAD_PARAM);
    /* 正例：未设置过文本时返回空串（长度 0），不是未初始化内存。 */
    const char* text = nullptr;
    int32_t len = -1;
    CHECK_EQ(XgLabel_AskText(label, &text, &len), XG_OK);
    CHECK(text != nullptr && text[0] == '\0');
    CHECK_EQ(len, 0);
}

XG_TEST(Label, TextIsCopiedNotBorrowed) {
    XgLabel label = XG_HANDLE_NULL;
    CHECK_EQ(makeLabel(&label), XG_OK);
    char buffer[8];
    memcpy(buffer, "abc", 4);
    CHECK_EQ(XgLabel_SetText(label, buffer), XG_OK);
    /* 调用方复用其缓冲区 ⇒ 控件持有的文本**不受影响**（复制持有）。 */
    memcpy(buffer, "xyz", 4);
    const char* text = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgLabel_AskText(label, &text, &len), XG_OK);
    CHECK(text != nullptr && strcmp(text, "abc") == 0);
    CHECK_EQ(len, 3);
}

/* ── 换行（行为） ─────────────────────────────────────────────────────── */

XG_TEST(Label, WrapRoundTrips) {
    XgLabel label = XG_HANDLE_NULL;
    CHECK_EQ(makeLabel(&label), XG_OK);
    bool wrap = true;
    /* 正例：默认不换行。 */
    CHECK_EQ(XgLabel_AskWrap(label, &wrap), XG_OK);
    CHECK(!wrap);

    /* 负例：出参为空 ⇒ XG_BAD_PARAM（换行标志保持不变）。 */
    CHECK_EQ(XgLabel_AskWrap(label, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgLabel_AskWrap(label, &wrap), XG_OK);
    CHECK(!wrap);

    /* 正例：打开换行 ⇒ 标志**真的**变了。 */
    CHECK_EQ(XgLabel_SetWrap(label, true), XG_OK);
    CHECK_EQ(XgLabel_AskWrap(label, &wrap), XG_OK);
    CHECK(wrap);

    /* 正例：关闭换行 ⇒ 标志**真的**变了。 */
    CHECK_EQ(XgLabel_SetWrap(label, false), XG_OK);
    CHECK_EQ(XgLabel_AskWrap(label, &wrap), XG_OK);
    CHECK(!wrap);
}

/* ── 无障碍语义 ───────────────────────────────────────────────────────── */

XG_TEST(Label, A11yNameFollowsText) {
    XgLabel label = XG_HANDLE_NULL;
    CHECK_EQ(makeLabel(&label), XG_OK);
    /* 正例：设置文本后可访问名称随之更新（标签必须能被屏幕阅读器读到）。 */
    CHECK_EQ(XgLabel_SetText(label, "Title"), XG_OK);
    const char* name = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgA11y_AskName(label, &name, &len), XG_OK);
    CHECK(name != nullptr && strcmp(name, "Title") == 0);
    CHECK_EQ(len, 5);

    /* 负例：宿主显式设置的可访问名称**不被控件覆盖**（显式设置优先）。 */
    CHECK_EQ(XgA11y_SetName(label, "HostName"), XG_OK);
    CHECK_EQ(XgLabel_SetText(label, "Other"), XG_OK);
    CHECK_EQ(XgA11y_AskName(label, &name, &len), XG_OK);
    CHECK(name != nullptr && strcmp(name, "HostName") == 0);
}

/* ── 默认绘制与清扫 ───────────────────────────────────────────────────── */

XG_TEST(Label, DefaultPaintRejectsNullContext) {
    XgLabel label = XG_HANDLE_NULL;
    CHECK_EQ(makeLabel(&label), XG_OK);
    /* 负例：绘制上下文为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgILabel_DefaultPaint(label, nullptr, nullptr), XG_BAD_PARAM);
    /* 正例（同入口同形状）：合法上下文 ⇒ XG_OK。 */
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(ctx));
    ctx.scale = 1.0f;
    CHECK_EQ(XgILabel_DefaultPaint(label, &ctx, nullptr), XG_OK);
}

XG_TEST(Label, ResetRegistryIsIdempotent) {
    XgLabel label = XG_HANDLE_NULL;
    CHECK_EQ(makeLabel(&label), XG_OK);
    CHECK_EQ(XgLabel_SetText(label, "Title"), XG_OK);
    /* 正例：清扫返回 XG_OK 且**可重复调用**（幂等）。 */
    CHECK_EQ(XgILabel_ResetRegistry(), XG_OK);
    CHECK_EQ(XgILabel_ResetRegistry(), XG_OK);
    /* 清扫后既有控件的控件层状态失效（须重新创建）——文本回到初始的空串。 */
    const char* text = nullptr;
    int32_t len = -1;
    CHECK_EQ(XgLabel_AskText(label, &text, &len), XG_OK);
    CHECK(text != nullptr && text[0] == '\0');
    CHECK_EQ(len, 0);
}
