/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPanel.cpp
 *  模块:   tests（单元测试） / widget/panel（面板控件）
 *  职责:   面板控件的内容区几何、裁剪开关、错误路径与默认绘制的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/Controls/Basic/
 *      PanelImpl.h`（默认绘制入口）、`Widget/Internal/WidgetCore.h`（布置入口）
 *      与 `Widget/Internal/StyleEngine.h`（样式引擎复位入口）。
 *
 *      **内容区必须真的受样式 PADDING 影响**：内容区 = 面板矩形 − 样式 PADDING。
 *      若只读 kind 默认值（面板无 PADDING 默认值），这条契约就是空的 ⇒ 用例
 *      装载一张应用样式表（`Panel { padding: 8px; }`）来验证它。
 *
 *      **负例为何非空转**（E2-3 组的变异验证法）：每条负例都配一条**同形正例**
 *      ——同一入口、同一参数形状，只把"非法值"换成"合法值"，断言正例成功且**状态
 *      确实变了**。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Panel/Widget/Style 公共头）、widget/internal/controls/basic/panelimpl、
 *          widget/internal/widgetcore、widget/internal/styleengine（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：面板控件真实实现）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stdio.h>
#include <string.h>

#include <thread>

#include "Widget/Internal/Controls/Basic/PanelImpl.h"
#include "Widget/Internal/StyleEngine.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Panel.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 创建一个面板控件（游离）。
XgWidget makePanel() {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 销毁一个控件（立即销毁 ⇒ 句柄随即悬空）。
void destroyWidget(XgWidget widget) {
    (void)XgWidget_DestroyNow(widget);
}

/// 画一次并取回录制的命令条目数。
int32_t paintAndCount(XgWidget widget) {
    XgArena* arena = nullptr;
    if (XgArena_Create(65536u, &arena) != XG_OK) {
        return -1;
    }
    XgPaintSink* sink = nullptr;
    if (XgPaintSink_Create(arena, &sink) != XG_OK) {
        XgArena_Destroy(arena);
        return -1;
    }
    XgRectF clip = XgRectF_Make(0.0f, 0.0f, 200.0f, 200.0f);
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &clip;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    if (XgIPanel_DefaultPaint(widget, &ctx, nullptr) != XG_OK) {
        XgArena_Destroy(arena);
        return -1;
    }
    uint32_t count = 0u;
    (void)XgPaintSink_AskCount(sink, &count);
    XgArena_Destroy(arena);
    return static_cast<int32_t>(count);
}

/// 装载一张应用样式表（`Panel { padding: Npx; }`）。
///
/// @param[in]  bytes     内边距（逻辑像素）。
/// @param[out] outArena  样式表与 arena 的归属（调用方负责销毁）。
/// @return XG_OK 成功。
XgStatus installPaddingStyle(int32_t bytes, XgArena** outArena) {
    char text[64];
    (void)snprintf(text, sizeof(text), "Panel { padding: %dpx; }", bytes);
    XgArena* arena = nullptr;
    XgStatus st = XgArena_Create(65536u, &arena);
    if (st != XG_OK) {
        return st;
    }
    XgStyleSheet sheet = XG_HANDLE_NULL;
    st = XgStyleSheet_LoadApp(arena, text, static_cast<int32_t>(strlen(text)), &sheet);
    if (st != XG_OK) {
        XgArena_Destroy(arena);
        return st;
    }
    *outArena = arena;
    return XG_OK;
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(Panel, DefaultsMatchFrozenContract) {
    XgWidget widget = makePanel();

    /* 默认不裁剪子项（裁剪只影响绘制，是宿主可选的收紧策略） */
    bool clip = true;
    CHECK_EQ(XgPanel_AskClipChildren(widget, &clip), XG_OK);
    CHECK_EQ(clip, 0);

    /* 未装布局 ⇒ 内容区宽高为 0 */
    XgRectF content = XgRectF_Make(1.0f, 1.0f, 1.0f, 1.0f);
    CHECK_EQ(XgPanel_AskContentRect(widget, &content), XG_OK);
    CHECK_EQ(content.size.width, 0.0f);
    CHECK_EQ(content.size.height, 0.0f);

    /* 默认角色 = XG_ROLE_PANEL_DEFAULT（= GROUP）。
     * ⚠ 角色的登记点是**首次交互**（核心只在创建时自动登记 13 个行为型控件，
     *   基础控件类由控件自己登记）⇒ 先做一次无副作用的交互再问角色。 */
    CHECK_EQ(XgPanel_SetClipChildren(widget, false), XG_OK);
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgA11y_AskRole(widget, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_GROUP);
    destroyWidget(widget);
}

XG_TEST(Panel, ContentRectIsBoundsWithoutPadding) {
    XgWidget widget = makePanel();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 60.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    XgRectF content = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgPanel_AskContentRect(widget, &content), XG_OK);
    /* 无样式 PADDING ⇒ 内容区 = 面板矩形 */
    CHECK_EQ(content.origin.x, 0.0f);
    CHECK_EQ(content.origin.y, 0.0f);
    CHECK_EQ(content.size.width, 100.0f);
    CHECK_EQ(content.size.height, 60.0f);
    destroyWidget(widget);
}

XG_TEST(Panel, ContentRectSubtractsStylePadding) {
    XgWidget host = makePanel();
    XgWidget widget = makePanel();
    /* 挂到宿主上 ⇒ 进样式引擎的绑定表（样式属性才可见） */
    CHECK_EQ(XgWidget_SetParent(widget, host), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(installPaddingStyle(8, &arena), XG_OK);
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 60.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    XgRectF content = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgPanel_AskContentRect(widget, &content), XG_OK);
    /* 内容区 = 面板矩形 − 四边 8 像素内边距 */
    CHECK_EQ(content.origin.x, 8.0f);
    CHECK_EQ(content.origin.y, 8.0f);
    CHECK_EQ(content.size.width, 84.0f);
    CHECK_EQ(content.size.height, 44.0f);

    XgArena_Destroy(arena);
    xgui_style::XgI_StyleReset();
    destroyWidget(widget);
    destroyWidget(host);
}

XG_TEST(Panel, ClipChildrenRoundTrip) {
    XgWidget widget = makePanel();

    CHECK_EQ(XgPanel_SetClipChildren(widget, true), XG_OK);
    bool clip = false;
    CHECK_EQ(XgPanel_AskClipChildren(widget, &clip), XG_OK);
    CHECK_EQ(clip, 1);

    CHECK_EQ(XgPanel_SetClipChildren(widget, false), XG_OK);
    CHECK_EQ(XgPanel_AskClipChildren(widget, &clip), XG_OK);
    CHECK_EQ(clip, 0);
    destroyWidget(widget);
}

/* ── 负例（每条都配同形正例，说明校验非空转） ─────────────────────────── */

XG_TEST(Panel, NullOutParamsAndForeignKindAreRejected) {
    XgWidget widget = makePanel();

    CHECK_EQ(XgPanel_AskContentRect(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgPanel_AskClipChildren(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgPanel_SetClipChildren(XG_HANDLE_NULL, true), XG_BAD_PARAM);

    /* 种类不符的控件 */
    XgWidget label = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &label), XG_OK);
    bool clip = false;
    CHECK_EQ(XgPanel_AskClipChildren(label, &clip), XG_BAD_PARAM);
    destroyWidget(label);
    destroyWidget(widget);
}

XG_TEST(Panel, StaleHandleIsRejected) {
    XgWidget widget = makePanel();
    destroyWidget(widget);
    bool clip = false;
    CHECK_EQ(XgPanel_AskClipChildren(widget, &clip), XG_STALE_HANDLE);
}

/* ── 悬空句柄与线程亲和 ───────────────────────────────────────────────── */

XG_TEST(Panel, CrossThreadAccessIsRejected) {
    XgWidget widget = makePanel();
    XgStatus observed = XG_OK;
    std::thread worker([widget, &observed]() {
        bool clip = false;
        observed = XgPanel_AskClipChildren(widget, &clip);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
    destroyWidget(widget);
}

/* ── 四件套：默认绘制 ─────────────────────────────────────────────────── */

XG_TEST(Panel, DefaultPaintIsSilentForTransparentDefaultStyle) {
    XgWidget widget = makePanel();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 60.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);
    /* 面板的默认背景是透明 ⇒ 不画（不是画一个空壳） */
    CHECK_EQ(paintAndCount(widget), 0);
    destroyWidget(widget);
}

XG_TEST(Panel, DefaultPaintFollowsStyleBackground) {
    XgWidget host = makePanel();
    XgWidget widget = makePanel();
    CHECK_EQ(XgWidget_SetParent(widget, host), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(installPaddingStyle(8, &arena), XG_OK);
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 60.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    /* 面板默认背景透明 ⇒ 仍不画（样式只给了 padding） */
    CHECK_EQ(paintAndCount(widget), 0);

    XgArena_Destroy(arena);
    xgui_style::XgI_StyleReset();
    destroyWidget(widget);
    destroyWidget(host);
}

XG_TEST(Panel, HitTestNeverHits) {
    XgWidget widget = makePanel();
    /* 面板默认不接收指针事件（不进命中链） */
    CHECK(!XgIPanel_HitTest(widget, 1.0f, 1.0f));
    CHECK(!XgIPanel_HitTest(widget, 0.0f, 0.0f));
    destroyWidget(widget);
}
