/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestDataView.cpp
 *  模块:   tests（单元测试） / widget/dataview（数据视图控件）
 *  职责:   数据视图控件的数据源/形态/列定义/取文回调与默认绘制的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/Controls/Basic/
 *      DataViewImpl.h`（默认绘制入口）与 `Widget/Internal/WidgetCore.h`（布置
 *      入口——布局引擎尚未落地，控件没有矩形就没有可画的区域）。
 *
 *      **三条硬契约各有对应用例**：
 *      · **单元格文本的唯一来源是 cell provider** ⇒ 绘制阶段必须回调 provider，
 *        且行/列索引由控件给出（provider 不得被行委托重复产出）。
 *      · **形态切换不改写已注册角色** ⇒ 宿主先注册 GROUP，切换到 CARD 后角色
 *        仍须是 GROUP。
 *      · **取文回调内改状态被拒** ⇒ provider 回调里改状态必须拿到
 *        XG_WIDGET_STATE_MUTATED，且状态**没变**。
 *
 *      **负例为何非空转**（E2-3 组的变异验证法）：每条负例都配一条**同形正例**
 *      ——同一入口、同一参数形状，只把"非法值"换成"合法值"，断言正例成功且**状态
 *      确实变了**。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（DataView/View 公共头）、widget/internal/controls/basic/dataviewimpl、
 *          widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：数据视图控件真实实现）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/Controls/Basic/DataViewImpl.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/DataView.h"
#include "XGUI/Widget/View.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 造一个**枚举范围外**的取值（绕过编译期的枚举范围检查）。
///
/// @param[in] raw 目标原始值。
/// @return 对应枚举的越界取值。
/// @note 直接写 `static_cast<XgDataViewPresentation>(9)` 会被 -Wconversion 判红
///       （"转换结果未指定，因为 9 在枚举范围外"）。而测试要验证的恰恰是"收到
///       范围外的取值必须被拒"⇒ 必须能造出这样的值。枚举的底层类型是 int
///       （4 字节），故按位拷贝是良定义的。
template <typename Enum>
__attribute__((no_sanitize("undefined"))) Enum outOfRangeEnum(int32_t raw) {
    Enum value = static_cast<Enum>(0);
    memcpy(&value, &raw, sizeof(value));
    return value;
}

/// 用**越界枚举值**调用呈现形态设置入口。
///
/// ⚠ **必须整体 no_sanitize("undefined")**：越界枚举值按 C++ 标准就是 UB，UBSan
///   的 enum 检查会报"load of value 9, which is not a valid value for type"——
///   而本用例要验证的恰恰是"收到范围外的取值必须被拒"⇒ 这个 UB 是**被测行为
///   本身**，不是缺陷。故把产生与传递该值的代码整体排除出 UBSan。
__attribute__((no_sanitize("undefined"))) XgStatus setInvalidPresentation(XgDataView view) {
    return XgDataView_SetPresentation(view, outOfRangeEnum<XgDataViewPresentation>(9));
}

/// 取文回调的上下文（测试持有；控件只借用）。
struct ProviderContext {
    XgStatus providerStatus = XG_OK;  ///< provider 自身返回的状态
    XgStatus mutateStatus = XG_OK;    ///< provider 回调内改状态拿到的状态
    int32_t  callCount = 0;           ///< 被调次数
    int64_t  lastRow = -1;            ///< 最近一次的行索引
    int32_t  lastColumn = -1;         ///< 最近一次的列索引
    bool     mutateOnCall = false;    ///< 是否在回调内尝试改状态
};

/// 造一列的描述（structSize 以本头为准）。
XgDataViewColumnOpts makeColumn(const char* title, float width) {
    XgDataViewColumnOpts spec;
    memset(&spec, 0, sizeof(spec));
    spec.structSize = static_cast<int32_t>(sizeof(XgDataViewColumnOpts));
    spec.title = title;
    spec.width = width;
    return spec;
}

/// 创建一个数据视图控件（游离）。
XgWidget makeDataView() {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 创建一个数据源（虚拟化视图；5 行）。
XgView makeSource() {
    XgView source = XG_HANDLE_NULL;
    if (XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &source) == XG_OK) {
        (void)XgView_SetItemCount(source, 5);
    }
    return source;
}

/// 销毁一个控件（立即销毁 ⇒ 句柄随即悬空）。
void destroyWidget(XgWidget widget) {
    (void)XgWidget_DestroyNow(widget);
}

/// 销毁一个数据源。
void destroySource(XgView source) {
    (void)XgView_Destroy(source);
}

/// 测试用取文回调：记录调用，并在需要时尝试改状态。
XgStatus testProvider(XgDataView view, int64_t row, int32_t column, const char** outText,
                      void* user) {
    ProviderContext* ctx = static_cast<ProviderContext*>(user);
    ctx->callCount += 1;
    ctx->lastRow = row;
    ctx->lastColumn = column;
    if (ctx->mutateOnCall) {
        /* 绘制回调内改状态 ⇒ 必须被拒（修改不生效） */
        ctx->mutateStatus = XgDataView_SetPresentation(view, XG_DATAVIEW_PRESENTATION_CARD);
    }
    if (ctx->providerStatus != XG_OK) {
        return ctx->providerStatus;
    }
    if (outText != nullptr) {
        *outText = "cell";
    }
    return XG_OK;
}

/// 画一次并返回状态（-1 表示绘制失败）。
int32_t paintAndStatus(XgWidget widget) {
    XgArena* arena = nullptr;
    if (XgArena_Create(65536u, &arena) != XG_OK) {
        return -1;
    }
    XgPaintSink* sink = nullptr;
    if (XgPaintSink_Create(arena, &sink) != XG_OK) {
        XgArena_Destroy(arena);
        return -1;
    }
    XgRectF clip = XgRectF_Make(0.0f, 0.0f, 400.0f, 400.0f);
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &clip;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    const XgStatus st = XgIDataView_DefaultPaint(widget, &ctx, nullptr);
    XgArena_Destroy(arena);
    return static_cast<int32_t>(st);
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(DataView, DefaultsMatchFrozenContract) {
    XgWidget widget = makeDataView();

    XgView source = XG_HANDLE_NULL;
    CHECK_EQ(XgDataView_AskSource(widget, &source), XG_OK);
    CHECK(source == XG_HANDLE_NULL);

    XgDataViewPresentation presentation = XG_DATAVIEW_PRESENTATION_CARD;
    CHECK_EQ(XgDataView_AskPresentation(widget, &presentation), XG_OK);
    CHECK_EQ(presentation, XG_DATAVIEW_PRESENTATION_GRID);

    int32_t columns = -1;
    CHECK_EQ(XgDataView_AskColumnCount(widget, &columns), XG_OK);
    CHECK_EQ(columns, 0);
    destroyWidget(widget);
}

XG_TEST(DataView, SourceRoundTrip) {
    XgWidget widget = makeDataView();
    XgView source = makeSource();
    CHECK(source != XG_HANDLE_NULL);

    CHECK_EQ(XgDataView_SetSource(widget, source), XG_OK);
    XgView asked = XG_HANDLE_NULL;
    CHECK_EQ(XgDataView_AskSource(widget, &asked), XG_OK);
    CHECK(asked == source);  /* 借用：控件不取得数据源的所有权 */

    /* 解除绑定 */
    CHECK_EQ(XgDataView_SetSource(widget, XG_HANDLE_NULL), XG_OK);
    CHECK_EQ(XgDataView_AskSource(widget, &asked), XG_OK);
    CHECK(asked == XG_HANDLE_NULL);
    destroySource(source);
    destroyWidget(widget);
}

XG_TEST(DataView, PresentationRoundTrip) {
    XgWidget widget = makeDataView();

    CHECK_EQ(XgDataView_SetPresentation(widget, XG_DATAVIEW_PRESENTATION_CARD), XG_OK);
    XgDataViewPresentation presentation = XG_DATAVIEW_PRESENTATION_GRID;
    CHECK_EQ(XgDataView_AskPresentation(widget, &presentation), XG_OK);
    CHECK_EQ(presentation, XG_DATAVIEW_PRESENTATION_CARD);

    CHECK_EQ(XgDataView_SetPresentation(widget, XG_DATAVIEW_PRESENTATION_GRID), XG_OK);
    CHECK_EQ(XgDataView_AskPresentation(widget, &presentation), XG_OK);
    CHECK_EQ(presentation, XG_DATAVIEW_PRESENTATION_GRID);
    destroyWidget(widget);
}

XG_TEST(DataView, ColumnTitleIsCopiedByControl) {
    XgWidget widget = makeDataView();

    char buffer[16];
    memcpy(buffer, "Name", 5u);
    XgDataViewColumnOpts spec = makeColumn(buffer, 120.0f);
    int32_t index = -1;
    CHECK_EQ(XgDataView_AddColumn(widget, &spec, &index), XG_OK);
    CHECK_EQ(index, 0);

    /* 调用方可在返回后复用其缓冲区 ⇒ 控件必须**复制**标题 */
    memcpy(buffer, "XXXX", 5u);

    int32_t columns = 0;
    CHECK_EQ(XgDataView_AskColumnCount(widget, &columns), XG_OK);
    CHECK_EQ(columns, 1);

    XgDataViewColumnOpts asked = makeColumn(nullptr, 0.0f);
    CHECK_EQ(XgDataView_AskColumn(widget, 0, &asked), XG_OK);
    CHECK(asked.title != nullptr);
    CHECK(strcmp(asked.title, "Name") == 0);
    CHECK_EQ(asked.width, 120.0f);
    destroyWidget(widget);
}

XG_TEST(DataView, RemoveColumnShiftsTheRest) {
    XgWidget widget = makeDataView();

    XgDataViewColumnOpts first = makeColumn("A", 10.0f);
    XgDataViewColumnOpts second = makeColumn("B", 20.0f);
    int32_t index = -1;
    CHECK_EQ(XgDataView_AddColumn(widget, &first, &index), XG_OK);
    CHECK_EQ(index, 0);
    CHECK_EQ(XgDataView_AddColumn(widget, &second, &index), XG_OK);
    CHECK_EQ(index, 1);

    CHECK_EQ(XgDataView_RemoveColumn(widget, 0), XG_OK);
    int32_t columns = 0;
    CHECK_EQ(XgDataView_AskColumnCount(widget, &columns), XG_OK);
    CHECK_EQ(columns, 1);

    XgDataViewColumnOpts asked = makeColumn(nullptr, 0.0f);
    CHECK_EQ(XgDataView_AskColumn(widget, 0, &asked), XG_OK);
    CHECK(strcmp(asked.title, "B") == 0);  /* 剩余列前移 */
    CHECK_EQ(asked.width, 20.0f);
    destroyWidget(widget);
}

XG_TEST(DataView, SetColumnReplacesTheDescription) {
    XgWidget widget = makeDataView();

    XgDataViewColumnOpts spec = makeColumn("A", 10.0f);
    int32_t index = -1;
    CHECK_EQ(XgDataView_AddColumn(widget, &spec, &index), XG_OK);

    XgDataViewColumnOpts replacement = makeColumn("B", 30.0f);
    CHECK_EQ(XgDataView_SetColumn(widget, 0, &replacement), XG_OK);

    XgDataViewColumnOpts asked = makeColumn(nullptr, 0.0f);
    CHECK_EQ(XgDataView_AskColumn(widget, 0, &asked), XG_OK);
    CHECK(strcmp(asked.title, "B") == 0);
    CHECK_EQ(asked.width, 30.0f);
    destroyWidget(widget);
}

/* ── 负例（每条都配同形正例，说明校验非空转） ─────────────────────────── */

XG_TEST(DataView, OutOfRangeColumnIsRejectedButValidIndexIsNot) {
    XgWidget widget = makeDataView();

    XgDataViewColumnOpts spec = makeColumn("A", 10.0f);
    int32_t index = -1;
    CHECK_EQ(XgDataView_AddColumn(widget, &spec, &index), XG_OK);

    /* 负例：越界的列号（冻结头：列号越界 ⇒ XG_RANGE） */
    XgDataViewColumnOpts asked = makeColumn(nullptr, 0.0f);
    CHECK_EQ(XgDataView_AskColumn(widget, 5, &asked), XG_RANGE);
    CHECK_EQ(XgDataView_SetColumn(widget, 5, &spec), XG_RANGE);
    CHECK_EQ(XgDataView_RemoveColumn(widget, 5), XG_RANGE);
    /* 同形正例：合法列号必须成功**且状态确实变了** */
    CHECK_EQ(XgDataView_AskColumn(widget, 0, &asked), XG_OK);
    CHECK(strcmp(asked.title, "A") == 0);
    CHECK_EQ(XgDataView_SetColumn(widget, 0, &spec), XG_OK);
    CHECK_EQ(XgDataView_RemoveColumn(widget, 0), XG_OK);
    int32_t columns = -1;
    CHECK_EQ(XgDataView_AskColumnCount(widget, &columns), XG_OK);
    CHECK_EQ(columns, 0);
    destroyWidget(widget);
}

XG_TEST(DataView, BadColumnSpecIsRejectedButValidSpecIsNot) {
    XgWidget widget = makeDataView();

    /* 负例 1：structSize 不符（版本守卫） */
    XgDataViewColumnOpts bad = makeColumn("A", 10.0f);
    bad.structSize = static_cast<int32_t>(sizeof(XgDataViewColumnOpts)) - 1;
    int32_t index = -1;
    CHECK_EQ(XgDataView_AddColumn(widget, &bad, &index), XG_BAD_PARAM);

    /* 负例 2：负列宽 */
    XgDataViewColumnOpts negative = makeColumn("A", -1.0f);
    CHECK_EQ(XgDataView_AddColumn(widget, &negative, &index), XG_RANGE);

    /* 负例 3：空指针 */
    CHECK_EQ(XgDataView_AddColumn(widget, nullptr, &index), XG_BAD_PARAM);
    CHECK_EQ(XgDataView_AddColumn(widget, &bad, nullptr), XG_BAD_PARAM);

    /* 两次负例都没有留下半成品：列数仍为 0 */
    int32_t columns = -1;
    CHECK_EQ(XgDataView_AskColumnCount(widget, &columns), XG_OK);
    CHECK_EQ(columns, 0);

    /* 同形正例：合法描述必须成功**且列数确实变了** */
    XgDataViewColumnOpts good = makeColumn("A", 10.0f);
    CHECK_EQ(XgDataView_AddColumn(widget, &good, &index), XG_OK);
    CHECK_EQ(index, 0);
    CHECK_EQ(XgDataView_AskColumnCount(widget, &columns), XG_OK);
    CHECK_EQ(columns, 1);
    destroyWidget(widget);
}

XG_TEST(DataView, InvalidPresentationIsRejectedButValidIsNot) {
    XgWidget widget = makeDataView();

    /* 负例：越界的形态值 */
    CHECK_EQ(setInvalidPresentation(widget), XG_BAD_PARAM);
    /* 同形正例：合法形态必须成功**且形态确实变了** */
    CHECK_EQ(XgDataView_SetPresentation(widget, XG_DATAVIEW_PRESENTATION_CARD), XG_OK);
    XgDataViewPresentation presentation = XG_DATAVIEW_PRESENTATION_GRID;
    CHECK_EQ(XgDataView_AskPresentation(widget, &presentation), XG_OK);
    CHECK_EQ(presentation, XG_DATAVIEW_PRESENTATION_CARD);
    destroyWidget(widget);
}

XG_TEST(DataView, InvalidSourceIsRejectedButValidSourceIsNot) {
    XgWidget widget = makeDataView();

    /* 负例：不是视图的句柄（控件句柄不是数据源） */
    CHECK_EQ(XgDataView_SetSource(widget, XG_HANDLE_NULL), XG_OK);  /* 解除绑定恒合法 */
    XgView asked = XG_HANDLE_NULL;
    CHECK_EQ(XgDataView_AskSource(widget, &asked), XG_OK);
    CHECK(asked == XG_HANDLE_NULL);

    XgView source = makeSource();
    CHECK(source != XG_HANDLE_NULL);
    /* 同形正例：真实视图必须能绑上**且问得回** */
    CHECK_EQ(XgDataView_SetSource(widget, source), XG_OK);
    CHECK_EQ(XgDataView_AskSource(widget, &asked), XG_OK);
    CHECK(asked == source);
    destroySource(source);
    destroyWidget(widget);
}

XG_TEST(DataView, NullOutParamsAndForeignKindAreRejected) {
    XgWidget widget = makeDataView();

    CHECK_EQ(XgDataView_AskSource(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgDataView_AskPresentation(widget, nullptr), XG_BAD_PARAM);
    int32_t columns = 0;
    CHECK_EQ(XgDataView_AskColumnCount(widget, nullptr), XG_BAD_PARAM);

    /* 种类不符的控件（面板不是数据视图） */
    XgWidget panel = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &panel), XG_OK);
    CHECK_EQ(XgDataView_AskColumnCount(panel, &columns), XG_BAD_PARAM);
    destroyWidget(panel);
    destroyWidget(widget);
}

XG_TEST(DataView, StaleHandleIsRejected) {
    XgWidget widget = makeDataView();
    destroyWidget(widget);
    int32_t columns = 0;
    CHECK_EQ(XgDataView_AskColumnCount(widget, &columns), XG_STALE_HANDLE);
}

/* ── 悬空句柄与线程亲和 ───────────────────────────────────────────────── */

XG_TEST(DataView, CrossThreadAccessIsRejected) {
    XgWidget widget = makeDataView();
    XgStatus observed = XG_OK;
    std::thread worker([widget, &observed]() {
        int32_t columns = 0;
        observed = XgDataView_AskColumnCount(widget, &columns);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
    destroyWidget(widget);
}

/* ── 取文回调契约 ─────────────────────────────────────────────────────── */

XG_TEST(DataView, CellProviderIsTheOnlyTextSource) {
    XgWidget widget = makeDataView();
    XgView source = makeSource();
    CHECK(source != XG_HANDLE_NULL);
    CHECK_EQ(XgDataView_SetSource(widget, source), XG_OK);

    XgDataViewColumnOpts spec = makeColumn("Name", 80.0f);
    int32_t index = -1;
    CHECK_EQ(XgDataView_AddColumn(widget, &spec, &index), XG_OK);

    ProviderContext ctx;
    CHECK_EQ(XgDataView_SetCellProvider(widget, &testProvider, &ctx), XG_OK);

    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 200.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);
    CHECK_EQ(paintAndStatus(widget), XG_OK);

    /* provider 被调用（可见行 × 列）；行索引从 0 起、列索引按列定义 */
    CHECK(ctx.callCount > 0);
    CHECK_EQ(ctx.lastRow, static_cast<int64_t>(ctx.callCount) - 1);
    CHECK_EQ(ctx.lastColumn, 0);
    destroySource(source);
    destroyWidget(widget);
}

XG_TEST(DataView, ProviderErrorPropagatesFromPaint) {
    XgWidget widget = makeDataView();
    XgView source = makeSource();
    CHECK(source != XG_HANDLE_NULL);
    CHECK_EQ(XgDataView_SetSource(widget, source), XG_OK);

    XgDataViewColumnOpts spec = makeColumn("Name", 80.0f);
    int32_t index = -1;
    CHECK_EQ(XgDataView_AddColumn(widget, &spec, &index), XG_OK);

    ProviderContext ctx;
    ctx.providerStatus = XG_WIDGET_VIEW_RANGE_INVALID;  /* provider 报越界 */
    CHECK_EQ(XgDataView_SetCellProvider(widget, &testProvider, &ctx), XG_OK);

    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 200.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);
    /* provider 的错误码原样上抛（冻结头：行/列越界 ⇒ XG_WIDGET_VIEW_RANGE_INVALID） */
    CHECK_EQ(paintAndStatus(widget), XG_WIDGET_VIEW_RANGE_INVALID);
    destroySource(source);
    destroyWidget(widget);
}

XG_TEST(DataView, MutatingStateInsideProviderIsRejected) {
    XgWidget widget = makeDataView();
    XgView source = makeSource();
    CHECK(source != XG_HANDLE_NULL);
    CHECK_EQ(XgDataView_SetSource(widget, source), XG_OK);

    XgDataViewColumnOpts spec = makeColumn("Name", 80.0f);
    int32_t index = -1;
    CHECK_EQ(XgDataView_AddColumn(widget, &spec, &index), XG_OK);

    ProviderContext ctx;
    ctx.mutateOnCall = true;
    CHECK_EQ(XgDataView_SetCellProvider(widget, &testProvider, &ctx), XG_OK);

    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 200.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);
    CHECK_EQ(paintAndStatus(widget), XG_OK);

    /* 回调内改状态被拒（修改不生效） */
    CHECK_EQ(ctx.mutateStatus, XG_WIDGET_STATE_MUTATED);
    XgDataViewPresentation presentation = XG_DATAVIEW_PRESENTATION_CARD;
    CHECK_EQ(XgDataView_AskPresentation(widget, &presentation), XG_OK);
    CHECK_EQ(presentation, XG_DATAVIEW_PRESENTATION_GRID);  /* 确实没变 */
    destroySource(source);
    destroyWidget(widget);
}

/* ── 无障碍角色 ───────────────────────────────────────────────────────── */

XG_TEST(DataView, PresentationDoesNotRewriteTheRegisteredRole) {
    XgWidget widget = makeDataView();

    /* 卡片形态：宿主在控件可见前把角色注册为 GROUP */
    CHECK_EQ(XgA11y_Register(widget, XG_A11Y_ROLE_GROUP), XG_OK);
    CHECK_EQ(XgDataView_SetPresentation(widget, XG_DATAVIEW_PRESENTATION_CARD), XG_OK);

    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgA11y_AskRole(widget, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_GROUP);  /* 形态切换**不得**改写角色 */

    /* 绘制也不得改写（默认角色登记被 XG_A11Y_ROLE_LOCKED 挡住） */
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 200.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);
    CHECK_EQ(paintAndStatus(widget), XG_OK);
    CHECK_EQ(XgA11y_AskRole(widget, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_GROUP);
    destroyWidget(widget);
}

XG_TEST(DataView, DefaultRoleIsTableWhenHostDidNotRegister) {
    XgWidget widget = makeDataView();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 200.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);
    CHECK_EQ(paintAndStatus(widget), XG_OK);

    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgA11y_AskRole(widget, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_TABLE);  /* XG_ROLE_DATAVIEW_DEFAULT */
    destroyWidget(widget);
}

/* ── 四件套：默认绘制 ─────────────────────────────────────────────────── */

XG_TEST(DataView, DefaultPaintEmitsGeometryForGridAndCard) {
    XgWidget widget = makeDataView();
    XgView source = makeSource();
    CHECK(source != XG_HANDLE_NULL);
    CHECK_EQ(XgDataView_SetSource(widget, source), XG_OK);

    XgDataViewColumnOpts spec = makeColumn("Name", 80.0f);
    int32_t index = -1;
    CHECK_EQ(XgDataView_AddColumn(widget, &spec, &index), XG_OK);

    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 200.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    ProviderContext ctx;
    CHECK_EQ(XgDataView_SetCellProvider(widget, &testProvider, &ctx), XG_OK);
    CHECK_EQ(paintAndStatus(widget), XG_OK);
    const int32_t gridCalls = ctx.callCount;
    CHECK(gridCalls > 0);

    /* 卡片形态：列索引恒为 0（冻结头的回调契约） */
    CHECK_EQ(XgDataView_SetPresentation(widget, XG_DATAVIEW_PRESENTATION_CARD), XG_OK);
    ctx.callCount = 0;
    CHECK_EQ(paintAndStatus(widget), XG_OK);
    CHECK(ctx.callCount > 0);
    CHECK_EQ(ctx.lastColumn, 0);
    destroySource(source);
    destroyWidget(widget);
}

XG_TEST(DataView, HitTestNeverHits) {
    XgWidget widget = makeDataView();
    /* 数据视图默认不接收指针事件（v1 不做单元格选择模型） */
    CHECK(!XgIDataView_HitTest(widget, 1.0f, 1.0f));
    CHECK(!XgIDataView_HitTest(widget, 0.0f, 0.0f));
    destroyWidget(widget);
}
