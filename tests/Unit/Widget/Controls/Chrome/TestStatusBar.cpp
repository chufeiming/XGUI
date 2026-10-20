/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestStatusBar.cpp
 *  模块:   tests（单元测试） / widget/statusbar（状态栏控件）
 *  职责:   状态栏控件的分区集合、伸缩比分配、分区矩形与错误路径的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/StatusBarImpl.h`
 *      与 `Widget/Internal/WidgetCore.h`——后者提供**布置**入口（布局引擎尚未
 *      落地；状态栏的分区矩形由控件自己按"控件宽 + 伸缩比"求解，没有矩形就没有
 *      可分配的宽度）。
 *
 *      **负例为何非空转**（E2-3 组的变异验证法）：每条负例都配一条**同形正例**——
 *      同一入口、同一参数形状，只把"非法值"换成"合法值"，断言正例成功且**状态
 *      确实变了**。若把校验改成"恒返回无问题"，正例会因状态未变而红，负例即失去
 *      判别力。
 *
 *      **伸缩比是相对权重**：断言的是"两个分区的宽度之比 = 伸缩比之比，且两者
 *      并起来等于控件宽"——这正是头注释里的不变量，而不是某个魔法数字。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（StatusBar/Widget 公共头）、widget/internal/statusbarimpl、
 *          widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 状态栏控件真实实现）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/Controls/Chrome/StatusBarImpl.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/StatusBar.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 创建一个状态栏控件（游离）。
XgWidget makeStatusBar() {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(XG_WIDGET_KIND_STATUSBAR, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 销毁一个控件（立即销毁 ⇒ 句柄随即悬空）。
void destroyWidget(XgWidget widget) {
    (void)XgWidget_DestroyNow(widget);
}

/// 造一个分区描述（structSize 正确）。
XgStatusSectionOpts makeSection(const char* text, float stretch, XgStatusAlign align) {
    XgStatusSectionOpts spec;
    memset(&spec, 0, sizeof(spec));
    spec.structSize = static_cast<int32_t>(sizeof(XgStatusSectionOpts));
    spec.text = text;
    spec.stretch = stretch;
    spec.align = align;
    return spec;
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(StatusBar, SectionsRoundTrip) {
    XgWidget widget = makeStatusBar();

    int32_t index = -1;
    XgStatusSectionOpts spec = makeSection("就绪", 2.0f, XG_STATUS_ALIGN_LEFT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);
    CHECK_EQ(index, 0);

    spec = makeSection("12:00", 1.0f, XG_STATUS_ALIGN_RIGHT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);
    CHECK_EQ(index, 1);

    int32_t count = 0;
    CHECK_EQ(XgStatusBar_AskSectionCount(widget, &count), XG_OK);
    CHECK_EQ(count, 2);

    CHECK_EQ(XgStatusBar_SetText(widget, 1, "13:30"), XG_OK);
    const char* text = nullptr;
    int32_t len = 0;
    CHECK_EQ(XgStatusBar_AskText(widget, 1, &text, &len), XG_OK);
    CHECK_EQ(len, 5);
    CHECK(text != nullptr && strcmp(text, "13:30") == 0);

    CHECK_EQ(XgStatusBar_SetStretch(widget, 0, 3.0f), XG_OK);
    float stretch = 0.0f;
    CHECK_EQ(XgStatusBar_AskStretch(widget, 0, &stretch), XG_OK);
    CHECK_NEAR(stretch, 3.0f, 0.001);
    destroyWidget(widget);
}

XG_TEST(StatusBar, RemoveSectionShiftsFollowingIndexes) {
    XgWidget widget = makeStatusBar();

    int32_t index = -1;
    XgStatusSectionOpts spec = makeSection("A", 1.0f, XG_STATUS_ALIGN_LEFT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);
    spec = makeSection("B", 1.0f, XG_STATUS_ALIGN_LEFT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);
    spec = makeSection("C", 1.0f, XG_STATUS_ALIGN_LEFT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);

    CHECK_EQ(XgStatusBar_RemoveSection(widget, 1), XG_OK);
    int32_t count = 0;
    CHECK_EQ(XgStatusBar_AskSectionCount(widget, &count), XG_OK);
    CHECK_EQ(count, 2);
    /* 删除后后续分区号前移：原 "C" 现在是 1 号 */
    const char* text = nullptr;
    CHECK_EQ(XgStatusBar_AskText(widget, 1, &text, nullptr), XG_OK);
    CHECK(text != nullptr && strcmp(text, "C") == 0);
    destroyWidget(widget);
}

XG_TEST(StatusBar, StretchRatiosSplitTheWidth) {
    XgWidget widget = makeStatusBar();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 300.0f, 20.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    int32_t index = -1;
    XgStatusSectionOpts spec = makeSection("左", 1.0f, XG_STATUS_ALIGN_LEFT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);
    spec = makeSection("右", 3.0f, XG_STATUS_ALIGN_RIGHT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);

    XgRectF left;
    XgRectF right;
    CHECK_EQ(XgStatusBar_AskSectionRect(widget, 0, &left), XG_OK);
    CHECK_EQ(XgStatusBar_AskSectionRect(widget, 1, &right), XG_OK);
    /* 伸缩比 1:3 ⇒ 宽度 75 : 225；且两者并起来等于控件宽 */
    CHECK_NEAR(left.size.width, 75.0f, 0.01);
    CHECK_NEAR(right.size.width, 225.0f, 0.01);
    CHECK_NEAR(left.size.width + right.size.width, 300.0f, 0.01);
    /* 矩形互不重叠 */
    CHECK(right.origin.x >= left.origin.x + left.size.width - 0.01f);
    destroyWidget(widget);
}

XG_TEST(StatusBar, UnlaidOutBarReportsEmptyRects) {
    XgWidget widget = makeStatusBar();
    int32_t index = -1;
    XgStatusSectionOpts spec = makeSection("A", 1.0f, XG_STATUS_ALIGN_LEFT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);
    /* 未完成布局（控件宽为 0）⇒ 空矩形 */
    XgRectF rect;
    CHECK_EQ(XgStatusBar_AskSectionRect(widget, 0, &rect), XG_OK);
    CHECK_NEAR(rect.size.width, 0.0f, 0.001);
    CHECK_NEAR(rect.size.height, 0.0f, 0.001);
    destroyWidget(widget);
}

/* ── 负例（每条都配同形正例，说明校验非空转） ─────────────────────────── */

XG_TEST(StatusBar, OutOfRangeIndexIsRejectedButValidIndexIsNot) {
    XgWidget widget = makeStatusBar();
    int32_t index = -1;
    XgStatusSectionOpts spec = makeSection("A", 1.0f, XG_STATUS_ALIGN_LEFT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);

    /* 负例：分区号越界 */
    CHECK_EQ(XgStatusBar_SetText(widget, 5, "x"), XG_RANGE);
    CHECK_EQ(XgStatusBar_RemoveSection(widget, 5), XG_RANGE);
    CHECK_EQ(XgStatusBar_AskStretch(widget, -1, nullptr), XG_BAD_PARAM);
    /* 同形正例：合法分区号必须成功**且状态确实变了**——
       若把校验改成"恒返回无问题"，本断言会因文本未变而红 ⇒ 负例非空转 */
    CHECK_EQ(XgStatusBar_SetText(widget, 0, "x"), XG_OK);
    const char* text = nullptr;
    CHECK_EQ(XgStatusBar_AskText(widget, 0, &text, nullptr), XG_OK);
    CHECK(text != nullptr && strcmp(text, "x") == 0);
    destroyWidget(widget);
}

XG_TEST(StatusBar, NegativeStretchIsRejectedButZeroIsNot) {
    XgWidget widget = makeStatusBar();
    int32_t index = -1;
    XgStatusSectionOpts spec = makeSection("A", 1.0f, XG_STATUS_ALIGN_LEFT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);

    /* 负例：负伸缩比 */
    CHECK_EQ(XgStatusBar_SetStretch(widget, 0, -1.0f), XG_BAD_PARAM);
    /* 同形正例：0 是合法值（不参与多余空间分配），且伸缩比确实变了 */
    CHECK_EQ(XgStatusBar_SetStretch(widget, 0, 0.0f), XG_OK);
    float stretch = -1.0f;
    CHECK_EQ(XgStatusBar_AskStretch(widget, 0, &stretch), XG_OK);
    CHECK_NEAR(stretch, 0.0f, 0.001);
    destroyWidget(widget);
}

XG_TEST(StatusBar, MalformedSpecAndNullTextAreRejected) {
    XgWidget widget = makeStatusBar();
    int32_t index = -1;

    /* structSize 不符 ⇒ 大声拒绝（向前兼容守卫） */
    XgStatusSectionOpts spec = makeSection("A", 1.0f, XG_STATUS_ALIGN_LEFT);
    spec.structSize = static_cast<int32_t>(sizeof(XgStatusSectionOpts)) - 4;
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_BAD_PARAM);
    /* 空指针 */
    CHECK_EQ(XgStatusBar_AddSection(widget, nullptr, &index), XG_BAD_PARAM);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, nullptr), XG_BAD_PARAM);
    /* 文本为空指针 */
    spec = makeSection("A", 1.0f, XG_STATUS_ALIGN_LEFT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);
    CHECK_EQ(XgStatusBar_SetText(widget, 0, nullptr), XG_BAD_PARAM);
    destroyWidget(widget);
}

/* ── 悬空句柄与线程亲和 ───────────────────────────────────────────────── */

XG_TEST(StatusBar, StaleHandleIsRejected) {
    XgWidget widget = makeStatusBar();
    destroyWidget(widget);
    int32_t count = 0;
    CHECK_EQ(XgStatusBar_AskSectionCount(widget, &count), XG_STALE_HANDLE);
}

XG_TEST(StatusBar, CrossThreadAccessIsRejected) {
    XgWidget widget = makeStatusBar();
    XgStatus observed = XG_OK;
    std::thread worker([widget, &observed]() {
        int32_t count = 0;
        observed = XgStatusBar_AskSectionCount(widget, &count);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
    destroyWidget(widget);
}

/* ── 四件套：默认绘制 ─────────────────────────────────────────────────── */

XG_TEST(StatusBar, DefaultPaintEmitsGeometry) {
    XgWidget widget = makeStatusBar();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 300.0f, 20.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);
    int32_t index = -1;
    XgStatusSectionOpts spec = makeSection("A", 1.0f, XG_STATUS_ALIGN_LEFT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);
    spec = makeSection("B", 1.0f, XG_STATUS_ALIGN_LEFT);
    CHECK_EQ(XgStatusBar_AddSection(widget, &spec, &index), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);
    XgRectF clip = XgRectF_Make(0.0f, 0.0f, 300.0f, 20.0f);
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &clip;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    CHECK_EQ(XgIStatusBar_DefaultPaint(widget, &ctx, nullptr), XG_OK);
    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 底色 + 分区分隔线 ⇒ 至少两条填充矩形命令 */
    CHECK(count >= 2u);
    XgArena_Destroy(arena);
    destroyWidget(widget);
}
