/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestButton.cpp
 *  模块:   tests（单元测试） / widget/basic（按钮）
 *  职责:   按钮的文本/图标值模型、点击回调生命周期与无障碍名称的断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/Controls/Basic/
 *      ButtonImpl.h`（内部私有头），因而能调用"用户激活"派发口
 *      `XgIButton_Activate()`。这不是偷懒——公共面是**纯值模型**（冻结头说
 *      明：点击回调"仅在用户交互引发时触发"），而"用户交互"由宿主/输入层驱
 *      动 ⇒ 没有层内派发口，"回调只在交互时触发"这条契约就**无法被断言**
 *      （未测过的契约等于不存在）。
 *      **负例必须与正例同入口同形状**：每个负例都紧挨一个"同入口、同形状"的
 *      正例，并断言**状态真的变了**（文本变了 / 回调计数变了 / 状态位变了），
 *      杜绝"断言恒真"的假绿灯（lint L008 辅助保证）。
 *
 *      **回调生命周期按冻结头断言**：控件持有 fn 与 user 的**借用**副本；控件
 *      销毁时**不调用**回调、**不释放** user；程序化设置**不触发**回调。
 *
 *      **图标用例走真链路**：L2 的 `XgImageData` 是不透明类型 ⇒ 造不出"假的"
 *      图像数据 ⇒ 用例自己造 2×2 的 BMP 走一遍解码器，再经 `XgImage_Create()`
 *      造出**真的**活体句柄（"句柄是不是活的"正是本组要断言的东西）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/button、widget/a11y、widget/interaction、
 *          widget/widget、draw/image、core/mem、widget/internal/buttonimpl
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 A 组：按钮测试）
 *      2026-10-21  rev2  图标源随公共头 rev4 改为 `XgImage` 句柄（假图标由
 *                      假指针改为构造句柄），并补 `SetIcon` 的参数契约用例
 *      2026-10-21  rev3  图标用例改走**真链路**（BMP 解码 ⇒ 活体句柄），
 *                      并补"悬垂句柄当场被拒且状态不变"的负例
 *      2026-10-23  rev5  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Button.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/Controls/Basic/ButtonImpl.h"

namespace {

/// 点击回调的计数袋（借用 user 的持有方是**测试**，不是控件）。
struct ClickCounter {
    int32_t calls = 0;       ///< 回调被调用的次数
    XgButton last = XG_HANDLE_NULL;  ///< 最近一次回调的按钮句柄
    void* lastUser = nullptr;        ///< 最近一次回调收到的 user
};

/// 计数袋上的点击回调（记录调用次数与回传参数）。
XgStatus onClicked(XgButton button, void* user) {
    ClickCounter* counter = static_cast<ClickCounter*>(user);
    if (counter == nullptr) {
        return XG_BAD_PARAM;
    }
    counter->calls += 1;
    counter->last = button;
    counter->lastUser = user;
    return XG_OK;
}

/// 造一个按钮（游离控件；不挂父，避免影响 a11y 树的父子链）。
XgStatus makeButton(XgButton* out) {
    return XgWidget_Create(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL, out);
}

/// 图像夹具：Arena（承载像素）+ 由解码产物造出的**活体**图像句柄。
///
/// ⚠ **为什么要真的解码**：L2 的 `XgImageData` 是**不透明类型**（公共面只给前向
/// 声明）⇒ 造不出"假的"图像数据；只有走一遍解码器才能拿到真的图像数据 ⇒ 才
/// 能造出**真的**活体句柄。而"句柄是不是活着"正是本组要断言的东西（悬垂句柄
/// 必须被当场拒绝），用构造出来的假句柄根本测不到这一点。
struct ImageFixture {
    XgArena* arena = nullptr;        ///< 承载像素的 Arena
    XgImageData* data = nullptr;     ///< 解码产物（借用；随 Arena 存活）
    XgImage handle = XG_HANDLE_NULL;  ///< 活体图像句柄（借用；调用方负责销毁）
};

/// 造一份 2×2 的 24 位 BMP（L2 内建解码器认这个格式）。
///
/// 2×2 真彩色：行字节 = ((2×24+31)/32)×4 = 8，文件长 = 54 + 8×2 = 70。
void makeBmp2x2(uint8_t* buf, size_t size) {
    if (size < 70u) {
        return;
    }
    memset(buf, 0, size);
    buf[0] = 0x42u;   /* 'B' */
    buf[1] = 0x4Du;   /* 'M' */
    buf[2] = 70u;     /* 文件大小（小端） */
    buf[10] = 54u;    /* 像素数据偏移 */
    buf[14] = 40u;    /* 信息头大小 */
    buf[18] = 2u;     /* 宽 */
    buf[22] = 2u;     /* 高 */
    buf[26] = 1u;     /* planes */
    buf[28] = 24u;    /* 每像素位数 */
    buf[34] = 16u;    /* 图像数据大小 */
    /* 像素内容任意（本组只关心"解得出真图 ⇒ 句柄是活的"） */
}

/// 造一个活体图像句柄（成功 true；Arena 与句柄由调用方销毁）。
bool makeLiveImage(ImageFixture* out) {
    uint8_t bmp[70];
    makeBmp2x2(bmp, sizeof(bmp));
    /* ⚠ Arena 的**首块下限是 64 KiB**（见 Mem.cpp 的 arenaGrow）⇒ 配额给小了
     * 任何分配都会直接 OOM，故此处给 1 MiB。 */
    if (XgArena_Create(1024u * 1024u, &out->arena) != XG_OK) {
        return false;
    }
    if (XgImage_Decode(bmp, sizeof(bmp), nullptr, out->arena, &out->data) != XG_OK) {
        XgArena_Destroy(out->arena);
        out->arena = nullptr;
        return false;
    }
    if (XgImage_Create(out->data, &out->handle) != XG_OK) {
        XgArena_Destroy(out->arena);
        out->arena = nullptr;
        return false;
    }
    return true;
}

/// 销毁夹具（**先销毁句柄、后销毁 Arena** ⇒ 不留悬垂引用）。
void destroyLiveImage(ImageFixture* fixture) {
    if (fixture->handle != XG_HANDLE_NULL) {
        (void)XgImage_Destroy(fixture->handle);
        fixture->handle = XG_HANDLE_NULL;
    }
    if (fixture->arena != nullptr) {
        XgArena_Destroy(fixture->arena);
        fixture->arena = nullptr;
    }
}

}  // namespace

/* ── 参数契约 ─────────────────────────────────────────────────────────── */

XG_TEST(Button, SetTextRejectsInvalidArguments) {
    XgButton button = XG_HANDLE_NULL;
    CHECK_EQ(makeButton(&button), XG_OK);
    CHECK(button != XG_HANDLE_NULL);

    /* 正例：合法文本被接受且文本真的变了。 */
    CHECK_EQ(XgButton_SetText(button, "Save"), XG_OK);
    const char* text = nullptr;
    int32_t len = -1;
    CHECK_EQ(XgButton_AskText(button, &text, &len), XG_OK);
    CHECK(text != nullptr && strcmp(text, "Save") == 0);
    CHECK_EQ(len, 4);

    /* 负例①：空文本指针 ⇒ XG_BAD_PARAM，且**文本未变**（同入口同形状对照）。 */
    CHECK_EQ(XgButton_SetText(button, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgButton_AskText(button, &text, &len), XG_OK);
    CHECK(text != nullptr && strcmp(text, "Save") == 0);
    CHECK_EQ(len, 4);

    /* 负例②：空句柄 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgButton_SetText(XG_HANDLE_NULL, "x"), XG_BAD_PARAM);

    /* 负例③：句柄悬空（世代号不匹配）⇒ XG_STALE_HANDLE。 */
    const XgHandle stale = XgHandle_Make(XgHandle_AskSlot(button),
                                         static_cast<uint8_t>(XgHandle_AskGen(button) + 1u), 1u);
    CHECK_EQ(XgButton_SetText(stale, "x"), XG_STALE_HANDLE);

    /* 负例④：非控件句柄（分区不符）⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgButton_SetText(static_cast<XgHandle>(0xFFFFFFFFull), "x"), XG_BAD_PARAM);

    /* 负例⑤：种类不符（不是按钮）⇒ XG_BAD_PARAM。 */
    XgWidget label = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &label), XG_OK);
    CHECK_EQ(XgButton_SetText(label, "x"), XG_BAD_PARAM);
}

XG_TEST(Button, AskTextRejectsNullOut) {
    XgButton button = XG_HANDLE_NULL;
    CHECK_EQ(makeButton(&button), XG_OK);
    /* 负例：出参为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgButton_AskText(button, nullptr, nullptr), XG_BAD_PARAM);
    /* 正例：未设置过文本时返回空串（长度 0），不是未初始化内存。 */
    const char* text = nullptr;
    int32_t len = -1;
    CHECK_EQ(XgButton_AskText(button, &text, &len), XG_OK);
    CHECK(text != nullptr && text[0] == '\0');
    CHECK_EQ(len, 0);
}

XG_TEST(Button, TextIsCopiedNotBorrowed) {
    XgButton button = XG_HANDLE_NULL;
    CHECK_EQ(makeButton(&button), XG_OK);
    char buffer[8];
    memcpy(buffer, "abc", 4);
    CHECK_EQ(XgButton_SetText(button, buffer), XG_OK);
    /* 调用方复用其缓冲区 ⇒ 控件持有的文本**不受影响**（复制持有）。 */
    memcpy(buffer, "xyz", 4);
    const char* text = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgButton_AskText(button, &text, &len), XG_OK);
    CHECK(text != nullptr && strcmp(text, "abc") == 0);
    CHECK_EQ(len, 3);
}

XG_TEST(Button, IconRoundTrips) {
    XgButton button = XG_HANDLE_NULL;
    CHECK_EQ(makeButton(&button), XG_OK);
    ImageFixture fixture;
    CHECK(makeLiveImage(&fixture));

    XgImage icon = XG_HANDLE_NULL;
    /* 正例：无图标时为空句柄。 */
    CHECK_EQ(XgButton_AskIcon(button, &icon), XG_OK);
    CHECK(icon == XG_HANDLE_NULL);
    /* 正例：活体句柄被接受，回读**同一句柄**（借用语义：控件只存值）。 */
    CHECK_EQ(XgButton_SetIcon(button, fixture.handle), XG_OK);
    CHECK_EQ(XgButton_AskIcon(button, &icon), XG_OK);
    CHECK(icon == fixture.handle);
    /* 正例：空句柄 = 清空图标（合法，不是错误），回读为空。 */
    CHECK_EQ(XgButton_SetIcon(button, XG_HANDLE_NULL), XG_OK);
    CHECK_EQ(XgButton_AskIcon(button, &icon), XG_OK);
    CHECK(icon == XG_HANDLE_NULL);
    /* 负例：出参为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgButton_AskIcon(button, nullptr), XG_BAD_PARAM);

    destroyLiveImage(&fixture);
}

XG_TEST(Button, SetIconRejectsInvalidArguments) {
    XgButton button = XG_HANDLE_NULL;
    CHECK_EQ(makeButton(&button), XG_OK);
    ImageFixture fixture;
    CHECK(makeLiveImage(&fixture));

    /* 正例：合法活体句柄被接受，且图标**真的变了**。 */
    CHECK_EQ(XgButton_SetIcon(button, fixture.handle), XG_OK);
    XgImage icon = XG_HANDLE_NULL;
    CHECK_EQ(XgButton_AskIcon(button, &icon), XG_OK);
    CHECK(icon == fixture.handle);

    /* 负例①：空控件句柄 ⇒ XG_BAD_PARAM，且**图标未变**（同入口同形状对照）。 */
    CHECK_EQ(XgButton_SetIcon(XG_HANDLE_NULL, fixture.handle), XG_BAD_PARAM);
    CHECK_EQ(XgButton_AskIcon(button, &icon), XG_OK);
    CHECK(icon == fixture.handle);

    /* 负例②：句柄悬空（世代号不匹配）⇒ XG_STALE_HANDLE，且图标未变。 */
    const XgHandle stale = XgHandle_Make(XgHandle_AskSlot(button),
                                         static_cast<uint8_t>(XgHandle_AskGen(button) + 1u), 1u);
    CHECK_EQ(XgButton_SetIcon(stale, fixture.handle), XG_STALE_HANDLE);
    CHECK_EQ(XgButton_AskIcon(button, &icon), XG_OK);
    CHECK(icon == fixture.handle);

    /* 负例③：非控件句柄（分区不符）⇒ XG_BAD_PARAM，且图标未变。 */
    CHECK_EQ(XgButton_SetIcon(static_cast<XgHandle>(0xFFFFFFFFull), fixture.handle), XG_BAD_PARAM);
    CHECK_EQ(XgButton_AskIcon(button, &icon), XG_OK);
    CHECK(icon == fixture.handle);

    /* 负例④：种类不符（不是按钮）⇒ XG_BAD_PARAM。 */
    XgWidget label = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &label), XG_OK);
    CHECK_EQ(XgButton_SetIcon(label, fixture.handle), XG_BAD_PARAM);

    destroyLiveImage(&fixture);
}

XG_TEST(Button, SetIconRejectsStaleImageHandle) {
    XgButton button = XG_HANDLE_NULL;
    CHECK_EQ(makeButton(&button), XG_OK);
    ImageFixture fixture;
    CHECK(makeLiveImage(&fixture));
    XgImage icon = XG_HANDLE_NULL;

    /* 正例（同入口同形状）：活体句柄 ⇒ XG_OK，且图标**真的变了**（空 ⇒ 有）。 */
    CHECK_EQ(XgButton_SetIcon(button, fixture.handle), XG_OK);
    CHECK_EQ(XgButton_AskIcon(button, &icon), XG_OK);
    CHECK(icon == fixture.handle);

    /* 清空 ⇒ 回到"无图标"（正例：空句柄是合法的清空动作）。 */
    CHECK_EQ(XgButton_SetIcon(button, XG_HANDLE_NULL), XG_OK);
    CHECK_EQ(XgButton_AskIcon(button, &icon), XG_OK);
    CHECK(icon == XG_HANDLE_NULL);

    /* 负例：图像句柄被销毁（⇒ 悬垂）后再设置 ⇒ XG_STALE_HANDLE，
     * 且**图标状态不变**（仍是"无图标"）——悬垂当场被拒，不推迟到绘制期。 */
    const XgImage dead = fixture.handle;
    CHECK_EQ(XgImage_Destroy(fixture.handle), XG_OK);
    fixture.handle = XG_HANDLE_NULL;  /* 已销毁：不再由夹具负责 */
    CHECK_EQ(XgButton_SetIcon(button, dead), XG_STALE_HANDLE);
    CHECK_EQ(XgButton_AskIcon(button, &icon), XG_OK);
    CHECK(icon == XG_HANDLE_NULL);

    /* 负例：分区不符的图像句柄（不是 L2 造的）⇒ 生产者的错误码**原样上抛**
     * （XG_WRONG_PARTITION），且图标状态不变。 */
    const XgImage foreign = XgHandle_Make(7u, 1u, 0u);
    CHECK_EQ(XgButton_SetIcon(button, foreign), XG_WRONG_PARTITION);
    CHECK_EQ(XgButton_AskIcon(button, &icon), XG_OK);
    CHECK(icon == XG_HANDLE_NULL);

    destroyLiveImage(&fixture);
}

/* ── 回调生命周期 ─────────────────────────────────────────────────────── */

XG_TEST(Button, ProgrammaticSetDoesNotFireClicked) {
    XgButton button = XG_HANDLE_NULL;
    CHECK_EQ(makeButton(&button), XG_OK);
    ClickCounter counter;
    CHECK_EQ(XgButton_SetClickedHandler(button, &onClicked, &counter), XG_OK);
    ImageFixture fixture;
    CHECK(makeLiveImage(&fixture));

    /* 负例：程序化设置文本/图标**不触发**点击回调（避免回环）。 */
    CHECK_EQ(XgButton_SetText(button, "Save"), XG_OK);
    CHECK_EQ(XgButton_SetIcon(button, fixture.handle), XG_OK);
    CHECK_EQ(counter.calls, 0);

    /* 正例（同入口同形状）：用户激活 ⇒ 回调**真的**被调用一次，且 user 原样回传。 */
    CHECK_EQ(XgIButton_Activate(button), XG_OK);
    CHECK_EQ(counter.calls, 1);
    CHECK(counter.last == button);
    CHECK(counter.lastUser == &counter);

    destroyLiveImage(&fixture);
}

XG_TEST(Button, DisabledButtonDoesNotFireClicked) {
    XgButton button = XG_HANDLE_NULL;
    CHECK_EQ(makeButton(&button), XG_OK);
    ClickCounter counter;
    CHECK_EQ(XgButton_SetClickedHandler(button, &onClicked, &counter), XG_OK);

    /* 负例：禁用态下用户激活**不派发**回调（冻结头不变量）。 */
    CHECK_EQ(XgInteraction_SetState(button, XG_STATE_DISABLED, true), XG_OK);
    CHECK_EQ(XgIButton_Activate(button), XG_OK);
    CHECK_EQ(counter.calls, 0);

    /* 正例：解除禁用后同一入口**真的**派发了回调。 */
    CHECK_EQ(XgInteraction_SetState(button, XG_STATE_DISABLED, false), XG_OK);
    CHECK_EQ(XgIButton_Activate(button), XG_OK);
    CHECK_EQ(counter.calls, 1);
}

XG_TEST(Button, ClearingHandlerDropsUser) {
    XgButton button = XG_HANDLE_NULL;
    CHECK_EQ(makeButton(&button), XG_OK);
    ClickCounter counter;
    CHECK_EQ(XgButton_SetClickedHandler(button, &onClicked, &counter), XG_OK);
    /* 清空回调（fn 为空 ⇒ 丢弃 user）。 */
    CHECK_EQ(XgButton_SetClickedHandler(button, nullptr, &counter), XG_OK);
    CHECK_EQ(XgIButton_Activate(button), XG_OK);
    CHECK_EQ(counter.calls, 0);
}

/* ── 无障碍语义 ───────────────────────────────────────────────────────── */

XG_TEST(Button, A11yNameFollowsText) {
    XgButton button = XG_HANDLE_NULL;
    CHECK_EQ(makeButton(&button), XG_OK);
    /* 正例：设置文本后可访问名称随之更新。 */
    CHECK_EQ(XgButton_SetText(button, "Save"), XG_OK);
    const char* name = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgA11y_AskName(button, &name, &len), XG_OK);
    CHECK(name != nullptr && strcmp(name, "Save") == 0);
    CHECK_EQ(len, 4);

    /* 负例：宿主显式设置的可访问名称**不被控件覆盖**（冻结头：显式设置优先）。 */
    CHECK_EQ(XgA11y_SetName(button, "HostName"), XG_OK);
    CHECK_EQ(XgButton_SetText(button, "Other"), XG_OK);
    CHECK_EQ(XgA11y_AskName(button, &name, &len), XG_OK);
    CHECK(name != nullptr && strcmp(name, "HostName") == 0);
}

/* ── 默认绘制与清扫 ───────────────────────────────────────────────────── */

XG_TEST(Button, DefaultPaintRejectsNullContext) {
    XgButton button = XG_HANDLE_NULL;
    CHECK_EQ(makeButton(&button), XG_OK);
    /* 负例：绘制上下文为空 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgIButton_DefaultPaint(button, nullptr, nullptr), XG_BAD_PARAM);
    /* 正例（同入口同形状）：合法上下文 ⇒ XG_OK（无命令接收器 ⇒ 无内容可提交）。 */
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(ctx));
    ctx.scale = 1.0f;
    CHECK_EQ(XgIButton_DefaultPaint(button, &ctx, nullptr), XG_OK);
}

XG_TEST(Button, ResetRegistryIsIdempotent) {
    XgButton button = XG_HANDLE_NULL;
    CHECK_EQ(makeButton(&button), XG_OK);
    CHECK_EQ(XgButton_SetText(button, "Save"), XG_OK);
    /* 正例：清扫返回 XG_OK 且**可重复调用**（幂等）。 */
    CHECK_EQ(XgIButton_ResetRegistry(), XG_OK);
    CHECK_EQ(XgIButton_ResetRegistry(), XG_OK);
    /* 清扫后既有控件的控件层状态失效（须重新创建）——文本回到初始的空串。 */
    const char* text = nullptr;
    int32_t len = -1;
    CHECK_EQ(XgButton_AskText(button, &text, &len), XG_OK);
    CHECK(text != nullptr && text[0] == '\0');
    CHECK_EQ(len, 0);
}
