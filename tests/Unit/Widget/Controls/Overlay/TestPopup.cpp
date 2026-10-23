/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPopup.cpp
 *  模块:   tests（单元测试） / widget/popup（弹出层）
 *  职责:   弹出层控件的内容承载、放置策略、模态可见性与默认绘制断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/PopupImpl.h` 与
 *      `Widget/Internal/WidgetCore.h`（内部私有头），因而能调用默认绘制入口
 *      `XgIPopup_DefaultPaint()` 与模态拦截查询 `XgIPopup_AskBlocking()`，
 *      并把控件**布置**（Arrange）出矩形。
 *
 *      **负例为何非空转**（本文件的核心论证）：每个负例都断言**具体的错误码**
 *      与**失败后状态未被改动**。若把实现里的校验改成"恒返回无问题"，则
 *      ① `RejectsBadArguments` 会因期望 XG_BAD_PARAM 而得到 XG_OK ⇒ 失败；
 *      ② `StaleHandleIsRejected` 会因期望 XG_STALE_HANDLE 而得到 XG_OK ⇒ 失败；
 *      ③ `CrossThreadAccessIsRejected` 会因期望 XG_WRONG_THREAD 而得到 XG_OK
 *      ⇒ 失败；④ `ModalBlocksSecondPopup` 会因"已有模态弹出层可见 ⇒ XG_IN_USE"
 *      而失败；⑤ `ContentWithForeignParentIsRejected` 会因期望
 *      XG_WIDGET_REPARENTED 而失败。
 *
 *      **模态与可见性是两件事**：模态决定"弹出期间谁能被交互"，可见性决定
 *      "是否画出来"。本文件分别断言二者（`ShowHideLifecycle` 断言可见性，
 *      `ModalBlocksSecondPopup` 断言模态独占），二者被压成一个布尔时后者立刻
 *      判红。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/popup、widget/widget、widget/interaction、
 *          widget/a11y、render/paintsink、widget/internal/popupimpl、
 *          widget/internal/widgetcore
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 弹出层控件实现）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include <thread>

#include "Framework/Assert.h"
#include "Framework/NoSanitizeEnum.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Popup.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/Controls/Overlay/PopupImpl.h"
#include "Widget/Internal/WidgetCore.h"

namespace {

/// 创建一个弹出层控件并给它一个已分配的矩形（默认绘制要读到 bounds）。
XgWidget makePopup(float width, float height) {
    XgWidget w = XG_HANDLE_NULL;
    if (XgWidget_Create(XG_WIDGET_KIND_POPUP, XG_HANDLE_NULL, &w) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, width, height);
    (void)XgWidgetCore_Arrange(w, &rect);
    return w;
}

/// 造一条弹出层描述（版本化选项结构：structSize 必须与冻结头一致）。
XgPopupOpts makeOpts(XgWidget content, XgPopupPlacement placement, uint32_t flags, float x,
                     float y) {
    XgPopupOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(XgPopupOpts));
    opts.content = content;
    opts.placement = placement;
    opts.flags = flags;
    opts.x = x;
    opts.y = y;
    return opts;
}

/// 造一个"非法枚举值"：按位复制，绕开编译期的枚举取值范围检查
/// （GCC 给稠密枚举用最小位宽的底层类型，越界字面量会被 -Wconversion 拒绝）。
/// ⚠ **必须整体 no_sanitize("undefined")**：越界枚举值按 C++ 标准就是 UB，UBSan
///   的 enum 检查会报"load of value 9, which is not a valid value for type"——
///   而本用例要验证的恰恰是"收到范围外的取值必须被拒"⇒ 这个 UB 是**被测行为
///   本身**，不是缺陷。故把产生与传递该值的代码整体排除出 UBSan。
template <typename T>
XGUI_TEST_NO_SANITIZE_ENUM T invalidEnum(unsigned char raw) {
    T value = static_cast<T>(0);
    const size_t n = (sizeof(value) < sizeof(raw)) ? sizeof(value) : sizeof(raw);
    memcpy(&value, &raw, n);
    return value;
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(Popup, ContentRoundTrip) {
    XgWidget w = makePopup(200.0f, 120.0f);
    XgWidget content = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &content), XG_OK);

    CHECK_EQ(XgPopup_SetContent(w, content), XG_OK);
    XgWidget asked = XG_HANDLE_NULL;
    CHECK_EQ(XgPopup_AskContent(w, &asked), XG_OK);
    CHECK_EQ(asked, content);

    /* 内容被弹出层收编（改挂到弹出层下），但**不被销毁** */
    XgWidget parent = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_AskParent(content, &parent), XG_OK);
    CHECK_EQ(parent, w);

    /* 清空内容 */
    CHECK_EQ(XgPopup_SetContent(w, XG_HANDLE_NULL), XG_OK);
    CHECK_EQ(XgPopup_AskContent(w, &asked), XG_OK);
    CHECK_EQ(asked, XG_HANDLE_NULL);
}

XG_TEST(Popup, ShowHideLifecycle) {
    XgWidget w = makePopup(200.0f, 120.0f);
    bool visible = true;
    CHECK_EQ(XgPopup_AskVisible(w, &visible), XG_OK);
    CHECK(!visible);

    XgPopupOpts opts = makeOpts(XG_HANDLE_NULL, XG_POPUP_PLACEMENT_ABSOLUTE, 0u, 30.0f, 40.0f);
    CHECK_EQ(XgPopup_Show(w, &opts), XG_OK);
    CHECK_EQ(XgPopup_AskVisible(w, &visible), XG_OK);
    CHECK(visible);

    /* 可见 ⇒ 置位 XG_STATE_FOCUSED（浮层拿到焦点） */
    uint32_t bits = 0u;
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_FOCUSED) != 0u);

    /* 位置与放置策略 */
    float x = -1.0f;
    float y = -1.0f;
    CHECK_EQ(XgPopup_AskPosition(w, &x, &y), XG_OK);
    CHECK_NEAR(x, 30.0, 0.01);
    CHECK_NEAR(y, 40.0, 0.01);

    CHECK_EQ(XgPopup_Hide(w), XG_OK);
    CHECK_EQ(XgPopup_AskVisible(w, &visible), XG_OK);
    CHECK(!visible);
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_FOCUSED) == 0u);

    /* 幂等：未可见时 Hide 仍返回 XG_OK */
    CHECK_EQ(XgPopup_Hide(w), XG_OK);
}

XG_TEST(Popup, FlagsRoundTrip) {
    XgWidget w = makePopup(200.0f, 120.0f);
    uint32_t flags = 0u;
    CHECK_EQ(XgPopup_AskFlags(w, &flags), XG_OK);
    CHECK_EQ(flags, 0u);

    CHECK_EQ(XgPopup_SetFlags(w, XG_POPUP_FLAG_MODAL | XG_POPUP_FLAG_AUTO_CLOSE), XG_OK);
    CHECK_EQ(XgPopup_AskFlags(w, &flags), XG_OK);
    CHECK_EQ(flags, XG_POPUP_FLAG_MODAL | XG_POPUP_FLAG_AUTO_CLOSE);
}

XG_TEST(Popup, MoveToOnlyAffectsAbsoluteAndRelative) {
    XgWidget w = makePopup(200.0f, 120.0f);
    XgPopupOpts opts = makeOpts(XG_HANDLE_NULL, XG_POPUP_PLACEMENT_ABSOLUTE, 0u, 10.0f, 20.0f);
    CHECK_EQ(XgPopup_Show(w, &opts), XG_OK);

    CHECK_EQ(XgPopup_MoveTo(w, 50.0f, 60.0f), XG_OK);
    float x = -1.0f;
    float y = -1.0f;
    CHECK_EQ(XgPopup_AskPosition(w, &x, &y), XG_OK);
    CHECK_NEAR(x, 50.0, 0.01);
    CHECK_NEAR(y, 60.0, 0.01);

    /* 策略换成 POINTER ⇒ MoveTo 被忽略（不是错误） */
    XgPopupOpts pointer = makeOpts(XG_HANDLE_NULL, XG_POPUP_PLACEMENT_POINTER, 0u, 1.0f, 2.0f);
    CHECK_EQ(XgPopup_Show(w, &pointer), XG_OK);
    CHECK_EQ(XgPopup_MoveTo(w, 90.0f, 90.0f), XG_OK);
    CHECK_EQ(XgPopup_AskPosition(w, &x, &y), XG_OK);
    CHECK_NEAR(x, 1.0, 0.01);
    CHECK_NEAR(y, 2.0, 0.01);
}

XG_TEST(Popup, ModalBlocksSecondPopup) {
    XgWidget first = makePopup(200.0f, 120.0f);
    XgWidget second = makePopup(200.0f, 120.0f);

    XgPopupOpts modal = makeOpts(XG_HANDLE_NULL, XG_POPUP_PLACEMENT_ABSOLUTE,
                                  XG_POPUP_FLAG_MODAL, 0.0f, 0.0f);
    CHECK_EQ(XgPopup_Show(first, &modal), XG_OK);

    bool blocking = false;
    CHECK_EQ(XgIPopup_AskBlocking(first, &blocking), XG_OK);
    CHECK(blocking);

    /* 已有模态弹出层可见 ⇒ 第二个弹出层不得显示 */
    XgPopupOpts plain = makeOpts(XG_HANDLE_NULL, XG_POPUP_PLACEMENT_ABSOLUTE, 0u, 0.0f, 0.0f);
    CHECK_EQ(XgPopup_Show(second, &plain), XG_IN_USE);
    bool visible = true;
    CHECK_EQ(XgPopup_AskVisible(second, &visible), XG_OK);
    CHECK(!visible);

    /* 第一个收起后，第二个可以显示 */
    CHECK_EQ(XgPopup_Hide(first), XG_OK);
    CHECK_EQ(XgPopup_Show(second, &plain), XG_OK);
    CHECK_EQ(XgPopup_AskVisible(second, &visible), XG_OK);
    CHECK(visible);
}

/* ── 负例（错误路径） ─────────────────────────────────────────────────── */

XG_TEST(Popup, RejectsBadArguments) {
    XgWidget w = makePopup(200.0f, 120.0f);
    XgWidget content = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &content), XG_OK);

    /* 版本化选项结构：尺寸不符即拒收 */
    XgPopupOpts opts = makeOpts(XG_HANDLE_NULL, XG_POPUP_PLACEMENT_ABSOLUTE, 0u, 0.0f, 0.0f);
    XgPopupOpts wrong = opts;
    wrong.structSize = static_cast<int32_t>(sizeof(XgPopupOpts)) - 1;
    CHECK_EQ(XgPopup_Show(w, &wrong), XG_BAD_PARAM);
    /* 放置策略枚举非法（枚举底层类型的取值范围内，但不是合法枚举值） */
    XgPopupOpts badPlacement = opts;
    badPlacement.placement = invalidEnum<XgPopupPlacement>(9);
    CHECK_EQ(XgPopup_Show(w, &badPlacement), XG_BAD_PARAM);
    /* 未定义标志位 */
    XgPopupOpts badFlags = opts;
    badFlags.flags = 0x8000u;
    CHECK_EQ(XgPopup_Show(w, &badFlags), XG_BAD_PARAM);
    CHECK_EQ(XgPopup_SetFlags(w, 0x8000u), XG_BAD_PARAM);
    /* 出参为空 */
    CHECK_EQ(XgPopup_AskContent(w, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgPopup_AskVisible(w, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgPopup_AskFlags(w, nullptr), XG_BAD_PARAM);
    /* 空句柄 */
    bool visible = false;
    CHECK_EQ(XgPopup_AskVisible(XG_HANDLE_NULL, &visible), XG_BAD_PARAM);
    /* 种类不符的句柄 */
    XgWidget panel = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &panel), XG_OK);
    CHECK_EQ(XgPopup_AskVisible(panel, &visible), XG_BAD_PARAM);

    /* 全部失败之后：弹出层仍未显示 */
    CHECK_EQ(XgPopup_AskVisible(w, &visible), XG_OK);
    CHECK(!visible);
}

XG_TEST(Popup, ContentWithForeignParentIsRejected) {
    XgWidget w = makePopup(200.0f, 120.0f);
    XgWidget host = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &host), XG_OK);
    XgWidget content = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &content), XG_OK);
    /* 内容已属于其它父节点 ⇒ 拒绝收编 */
    CHECK_EQ(XgWidget_SetParent(content, host), XG_OK);
    CHECK_EQ(XgPopup_SetContent(w, content), XG_WIDGET_REPARENTED);

    XgWidget asked = XG_HANDLE_NULL;
    CHECK_EQ(XgPopup_AskContent(w, &asked), XG_OK);
    CHECK_EQ(asked, XG_HANDLE_NULL);  /* 失败不改状态 */
}

XG_TEST(Popup, StaleHandleIsRejected) {
    XgWidget w = makePopup(200.0f, 120.0f);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(XgWidget_RequestDestroy(w), XG_OK);
    CHECK_EQ(XgWidget_PumpDeferredDeletes(), XG_OK);

    bool visible = false;
    CHECK_EQ(XgPopup_AskVisible(w, &visible), XG_STALE_HANDLE);
    XgWidget content = XG_HANDLE_NULL;
    CHECK_EQ(XgPopup_SetContent(w, content), XG_STALE_HANDLE);
}

XG_TEST(Popup, CrossThreadAccessIsRejected) {
    XgWidget w = makePopup(200.0f, 120.0f);
    CHECK(w != XG_HANDLE_NULL);
    XgStatus observed = XG_OK;
    std::thread worker([w, &observed]() {
        bool visible = false;
        observed = XgPopup_AskVisible(w, &visible);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
}

/* ── 四件套：默认绘制 / a11y 角色 ─────────────────────────────────────── */

XG_TEST(Popup, DefaultPaintEmitsVisibleCommands) {
    XgWidget w = makePopup(200.0f, 120.0f);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 18, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);

    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.scale = 1.0f;
    CHECK_EQ(XgIPopup_DefaultPaint(w, &ctx, nullptr), XG_OK);

    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 阴影 + 背景 + 四条边框 ⇒ 至少 6 条命令（浮层必须有可见呈现） */
    CHECK(count >= 6u);
    XgArena_Destroy(arena);
}

XG_TEST(Popup, A11yRoleIsPopup) {
    XgWidget w = makePopup(200.0f, 120.0f);
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    /* 有效角色恒为 POPUP；⚠ 平台映射表（A11y.cpp 的 kRoleMap）当前没有 POPUP
     * 项 ⇒ `XgA11y_Register()` 返回 XG_A11Y_MAPPING_MISSING 且不建立影子
     * （负责人接线项，已登记）。故此处断言"选对了哪个角色"。 */
    CHECK_EQ(XgIPopup_AskRole(w, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_POPUP);
}
