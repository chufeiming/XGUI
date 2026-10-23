/*==============================================================================
 * XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestFocusRing.cpp
 *  模块:   tests（单元测试） / widget（L7 控件与样式）
 *  职责:   焦点环与 Tab 序（XgWidget_SetFocus / XgWidget_AskFocusOrder）、
 *          以及"控件树→像素"公共入口（XgWidget_PaintTree）的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **核心断言是"顺序与注册时刻无关"**：Tab 序必须是**文档序**（父先于
 *      子、兄弟按挂载序），而不是"谁先注册谁先念"。做法是造两棵**结构完全
 *      相同**的树，一棵按自然序注册 a11y 影子、一棵**逆序**注册 ⇒ 两棵树的
 *      Tab 序必须逐项相同。
 *      **"朗读序 == Tab 序"要当场验证**：Tab 序取文档序后，它与 a11y 朗读序
 *      （a11y 树前序）必须是同一个序列——这是 09 篇 §7.1 的要求。若引擎哪天
 *      把朗读序改回"跟随注册时刻"，这条断言会先红。
 *
 *      **PaintTree 必须证明"是薄封装"**：同一棵树分别走公共入口与层内入口
 *      （`XgWidgetCore_PaintTree`），两条命令流必须**逐条相同**——只断言
 *      "命令数 > 0"不足以排除"另写了一份遍历"。
 *
 *      **负例非空转**：每条负例都配同入口同形状的正例，断言正例成功且**状态
 *      确实变了**（焦点位真的迁移、真的被拒），不允许空断言。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Widget/A11y/Interaction/Render 公共头）、
 *          widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（L7 公共面新增三条导出的单元测试）
 *      2026-10-23  rev2  补 **B2-3 `XgWidget_PaintTreeEx` 的行为用例**
 *                      （批次 2 公共面冻结）：缩放必须**真的进到绘制上下文**
 *                      （公共头承诺"分数缩放时非整数"）、版本守卫必须拒收错
 *                      structSize、`opts == nullptr` 必须与旧入口**逐条等价**。
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Button.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 一棵被检控件树（面板 + 输入框 + 按钮 + 开关）。
struct Tree {
    XgWidget panel = XG_HANDLE_NULL;
    XgWidget edit = XG_HANDLE_NULL;
    XgWidget button = XG_HANDLE_NULL;
    XgWidget toggle = XG_HANDLE_NULL;
};

/// 造一棵被检树（**先建控件 ⇒ 子控件顺序 = 挂载序 = 文档序**）。
///
/// @param[in]  reverseRegister true = **逆序**注册 a11y 影子（考察顺序是否与
///                              注册时刻耦合）。
/// @param[out] out  树。
/// @return XG_OK 成功。
XgStatus buildTree(bool reverseRegister, Tree* out) {
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &out->panel);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_EDIT, out->panel, &out->edit);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_BUTTON, out->panel, &out->button);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_TOGGLE, out->panel, &out->toggle);
    if (st != XG_OK) {
        return st;
    }
    /* 角色登记：按钮/开关的控件层会自动登记默认角色，这里显式登记全部，
     * 以便"朗读序"与"Tab 序"在**同一集合**上比较。 */
    struct Item {
        XgWidget w;
        XgA11yRole role;
    };
    const Item items[3] = {{out->edit, XG_A11Y_ROLE_TEXT_BOX},
                           {out->button, XG_A11Y_ROLE_BUTTON},
                           {out->toggle, XG_A11Y_ROLE_TOGGLE}};
    if (reverseRegister) {
        for (int32_t i = 3; i > 0; --i) {
            (void)XgA11y_Register(items[i - 1].w, items[i - 1].role);
        }
    } else {
        for (int32_t i = 0; i < 3; ++i) {
            (void)XgA11y_Register(items[i].w, items[i].role);
        }
    }
    (void)XgA11y_Register(out->panel, XG_A11Y_ROLE_GROUP);
    return XG_OK;
}

/// 销毁一棵树（立即销毁 ⇒ 句柄随即悬空）。
void destroyTree(const Tree& tree) {
    (void)XgWidget_DestroyNow(tree.panel);
}

/// 取 Tab 序的**种类序列**（句柄在两棵树之间不可比 ⇒ 比种类）。
///
/// @param[in]  root 子树根。
/// @param[out] kinds  种类序列（最多 8 项）。
/// @return 序列长度（-1 表示查询失败）。
int32_t focusOrderKinds(XgWidget root, XgWidgetKind* kinds) {
    XgWidget handles[8];
    int32_t count = 0;
    if (XgWidget_AskFocusOrder(root, handles, 8, &count) != XG_OK) {
        return -1;
    }
    for (int32_t i = 0; i < count && i < 8; ++i) {
        XgWidgetKind kind = XG_WIDGET_KIND_NONE;
        if (XgWidget_AskKind(handles[i], &kind) != XG_OK) {
            return -1;
        }
        kinds[i] = kind;
    }
    return count;
}

/// 取 a11y 朗读序的**种类序列**（a11y 树前序）。
///
/// @param[in]  root 树根。
/// @param[out] kinds  种类序列（最多 8 项）。
/// @return 序列长度（-1 表示查询失败）。
int32_t readingOrderKinds(XgWidget root, XgWidgetKind* kinds) {
    XgHandle handles[8];
    int32_t count = 0;
    if (XgA11y_AskTree(root, handles, 8, &count) != XG_OK) {
        return -1;
    }
    for (int32_t i = 0; i < count && i < 8; ++i) {
        XgWidgetKind kind = XG_WIDGET_KIND_NONE;
        if (XgWidget_AskKind(handles[i], &kind) != XG_OK) {
            return -1;
        }
        kinds[i] = kind;
    }
    return count;
}

/// 读控件的交互状态位。
uint32_t stateBits(XgWidget w) {
    uint32_t bits = 0u;
    (void)XgInteraction_AskState(w, &bits);
    return bits;
}

/// 是否持有焦点。
bool hasFocus(XgWidget w) {
    return (stateBits(w) & XG_STATE_FOCUSED) != 0u;
}

/// 两条绘制命令是否"同形"（类型 + 旗标 + 填充矩形几何；不比对绘制资源指针）。
bool sameCommand(const XgPaintCmd& a, const XgPaintCmd& b) {
    if (a.type != b.type || a.flags != b.flags) {
        return false;
    }
    if (a.type == XG_PAINT_CMD_FILL_RECT) {
        const XgRectI& ra = a.payload.fillRect.rect;
        const XgRectI& rb = b.payload.fillRect.rect;
        return ra.origin.x == rb.origin.x && ra.origin.y == rb.origin.y &&
               ra.size.width == rb.size.width && ra.size.height == rb.size.height;
    }
    return true;
}

/// 一次绘制的结果（命令流 + 计数）。
struct PaintRun {
    XgPaintCmdStream stream;
    int32_t          count;
};

/// 公共入口 `XgWidget_PaintTree` 跑一次，返回冻结后的命令流。
///
/// @param[in]  root     树根。
/// @param[in]  viewport 视口（设备空间）。
/// @param[in]  sink     绘制命令接收器（L4 的 XgPaintSink*）。
/// @param[out] out      结果。
/// @return XG_OK 成功。
XgStatus paintViaPublic(XgWidget root, const XgRectI* viewport, XgPaintSink* sink,
                        PaintRun* out) {
    memset(out, 0, sizeof(*out));
    const XgStatus st = XgWidget_PaintTree(root, sink, viewport);
    if (st != XG_OK) {
        return st;
    }
    if (XgPaintSink_Freeze(sink, &out->stream) != XG_OK) {
        return XG_STALE_HANDLE;
    }
    out->count = static_cast<int32_t>(out->stream.count);
    return XG_OK;
}

/// 层内入口 `XgWidgetCore_PaintTree` 跑一次（同一视口 ⇒ 同一裁剪）。
///
/// @param[in]  root     树根。
/// @param[in]  viewport 视口（设备空间）。
/// @param[in]  sink     绘制命令接收器（L4 的 XgPaintSink*）。
/// @param[out] out      结果。
/// @return XG_OK 成功。
XgStatus paintViaInternal(XgWidget root, const XgRectI* viewport, XgPaintSink* sink,
                          PaintRun* out) {
    memset(out, 0, sizeof(*out));
    XgRectF clip;
    memset(&clip, 0, sizeof(clip));
    if (XgRectI_ToRectF(viewport, &clip) != XG_OK) {
        return XG_BAD_PARAM;
    }
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &clip;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;
    const XgStatus st = XgWidgetCore_PaintTree(root, &ctx);
    if (st != XG_OK) {
        return st;
    }
    if (XgPaintSink_Freeze(sink, &out->stream) != XG_OK) {
        return XG_STALE_HANDLE;
    }
    out->count = static_cast<int32_t>(out->stream.count);
    return XG_OK;
}

/// 公共入口 `XgWidget_PaintTreeEx` 跑一次，返回冻结后的命令流。
///
/// @param[in]  root     树根。
/// @param[in]  viewport 视口（设备空间）。
/// @param[in]  sink     绘制命令接收器（L4 的 XgPaintSink*）。
/// @param[in]  opts     可选参数（可空 ⇒ 等价于 `XgWidget_PaintTree`）。
/// @param[out] out      结果。
/// @return XG_OK 成功。
XgStatus paintViaPublicEx(XgWidget root, const XgRectI* viewport, XgPaintSink* sink,
                          const XgPaintTreeOpts* opts, PaintRun* out) {
    memset(out, 0, sizeof(*out));
    const XgStatus st = XgWidget_PaintTreeEx(root, sink, viewport, opts);
    if (st != XG_OK) {
        return st;
    }
    if (XgPaintSink_Freeze(sink, &out->stream) != XG_OK) {
        return XG_STALE_HANDLE;
    }
    out->count = static_cast<int32_t>(out->stream.count);
    return XG_OK;
}

/// 绘制期探针：在绘制回调里改焦点（必须被拒）。
XgStatus gPaintFocusStatus = XG_OK;
XgWidget gPaintFocusTarget = XG_HANDLE_NULL;

XgStatus onFocusProbePaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)w;
    (void)ctx;
    (void)user;
    gPaintFocusStatus = XgWidget_SetFocus(gPaintFocusTarget, true);
    return XG_OK;
}

/// 绘制期缩放探针：记录绘制回调**实际看到**的缩放（批次 2 B2-3 的行为钉子）。
///
/// ⚠ 为什么必须从**回调里**看：`XgPaintCtx.scale` 的公共头承诺是"设备缩放
///   （**分数缩放时非整数**）"⇒ 断言只能钉在"回调实际收到的值"上；
///   断言"入口返回了 XG_OK"或"结构体字段在"都是**恒真**的。
struct ScaleProbe {
    bool  called;
    float scale;
    float deviceScale;
};

XgStatus onScaleProbePaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)w;
    ScaleProbe* probe = static_cast<ScaleProbe*>(user);
    if (probe != nullptr && ctx != nullptr) {
        probe->called = true;
        probe->scale = ctx->scale;
        probe->deviceScale = ctx->deviceScale;
    }
    return XG_OK;
}

}  // namespace

/* ── Tab 序：文档序，且与注册时刻无关 ───────────────────────────────────── */

XG_TEST(FocusRing, TabOrderIsDocumentOrderIndependentOfRegistration) {
    Tree natural;
    Tree reversed;
    CHECK_EQ(buildTree(false, &natural), static_cast<long long>(XG_OK));
    CHECK_EQ(buildTree(true, &reversed), static_cast<long long>(XG_OK));

    XgWidgetKind naturalKinds[8] = {};
    XgWidgetKind reversedKinds[8] = {};
    const int32_t naturalCount = focusOrderKinds(natural.panel, naturalKinds);
    const int32_t reversedCount = focusOrderKinds(reversed.panel, reversedKinds);

    /* 正例：两棵树都取到 4 项（面板 + 三个子控件）。 */
    CHECK_EQ(naturalCount, 4);
    CHECK_EQ(reversedCount, 4);

    /* **核心断言**：注册顺序打乱 ⇒ Tab 序逐项不变。 */
    for (int32_t i = 0; i < 4; ++i) {
        CHECK_EQ(static_cast<int32_t>(reversedKinds[i]),
                 static_cast<int32_t>(naturalKinds[i]));
    }
    /* 顺序是**文档序**：父先于子，兄弟按挂载序。 */
    CHECK_EQ(static_cast<int32_t>(naturalKinds[0]),
             static_cast<int32_t>(XG_WIDGET_KIND_PANEL));
    CHECK_EQ(static_cast<int32_t>(naturalKinds[1]),
             static_cast<int32_t>(XG_WIDGET_KIND_EDIT));
    CHECK_EQ(static_cast<int32_t>(naturalKinds[2]),
             static_cast<int32_t>(XG_WIDGET_KIND_BUTTON));
    CHECK_EQ(static_cast<int32_t>(naturalKinds[3]),
             static_cast<int32_t>(XG_WIDGET_KIND_TOGGLE));

    destroyTree(natural);
    destroyTree(reversed);
}

XG_TEST(FocusRing, ReadingOrderEqualsTabOrder) {
    Tree tree;
    CHECK_EQ(buildTree(false, &tree), static_cast<long long>(XG_OK));

    XgWidgetKind tabKinds[8] = {};
    XgWidgetKind readKinds[8] = {};
    const int32_t tabCount = focusOrderKinds(tree.panel, tabKinds);
    const int32_t readCount = readingOrderKinds(tree.panel, readKinds);

    /* 朗读序与 Tab 序必须是同一个序列（09 篇 §7.1）。 */
    CHECK_EQ(tabCount, 4);
    CHECK_EQ(readCount, tabCount);
    for (int32_t i = 0; i < tabCount && i < readCount; ++i) {
        CHECK_EQ(static_cast<int32_t>(readKinds[i]), static_cast<int32_t>(tabKinds[i]));
    }
    destroyTree(tree);
}

/* ── 两段式查询与容量不足 ───────────────────────────────────────────────── */

XG_TEST(FocusRing, AskFocusOrderTwoStageReportsCountOnly) {
    Tree tree;
    CHECK_EQ(buildTree(false, &tree), static_cast<long long>(XG_OK));

    /* 两段式：out == NULL && cap == 0 ⇒ 只把需求个数写入 count。 */
    int32_t needed = 0;
    CHECK_EQ(XgWidget_AskFocusOrder(tree.panel, nullptr, 0, &needed),
             static_cast<long long>(XG_OK));
    CHECK_EQ(needed, 4);

    /* 同入口同形状的正例：给足容量 ⇒ 取到同样的 4 项。 */
    XgWidget handles[8] = {};
    int32_t got = 0;
    CHECK_EQ(XgWidget_AskFocusOrder(tree.panel, handles, 8, &got),
             static_cast<long long>(XG_OK));
    CHECK_EQ(got, needed);
    CHECK(handles[0] != XG_HANDLE_NULL);

    /* 负例：容量不足 ⇒ 明确报溢出，且**需求个数仍然写入** count。 */
    XgWidget small[2] = {};
    int32_t required = 0;
    CHECK_EQ(XgWidget_AskFocusOrder(tree.panel, small, 2, &required),
             static_cast<long long>(XG_OVERFLOW));
    CHECK_EQ(required, 4);

    /* 负例：out 为空但 cap 非零 ⇒ 不是两段式查询 ⇒ 参数非法。 */
    int32_t ignored = 0;
    CHECK_EQ(XgWidget_AskFocusOrder(tree.panel, nullptr, 4, &ignored),
             static_cast<long long>(XG_BAD_PARAM));

    destroyTree(tree);
}

/* ── 可获焦判据：禁用与装饰 ─────────────────────────────────────────────── */

XG_TEST(FocusRing, TabOrderSkipsDisabledAndDecorative) {
    Tree tree;
    CHECK_EQ(buildTree(false, &tree), static_cast<long long>(XG_OK));

    /* 正例：四个控件都可获焦。 */
    XgWidgetKind kinds[8] = {};
    CHECK_EQ(focusOrderKinds(tree.panel, kinds), 4);

    /* 负例 1：禁用的控件不进 Tab 序。 */
    CHECK_EQ(XgInteraction_SetState(tree.button, XG_STATE_DISABLED, true),
             static_cast<long long>(XG_OK));
    CHECK_EQ(focusOrderKinds(tree.panel, kinds), 3);
    for (int32_t i = 0; i < 3; ++i) {
        CHECK_NE(static_cast<int32_t>(kinds[i]),
                 static_cast<int32_t>(XG_WIDGET_KIND_BUTTON));
    }
    /* 同入口正例：解除禁用 ⇒ 立刻回到 Tab 序。 */
    CHECK_EQ(XgInteraction_SetState(tree.button, XG_STATE_DISABLED, false),
             static_cast<long long>(XG_OK));
    CHECK_EQ(focusOrderKinds(tree.panel, kinds), 4);

    /* 负例 2：装饰性（a11y 侧标记）的控件不进 Tab 序。 */
    CHECK_EQ(XgA11y_MarkDecorative(tree.toggle), static_cast<long long>(XG_OK));
    CHECK_EQ(focusOrderKinds(tree.panel, kinds), 3);
    for (int32_t i = 0; i < 3; ++i) {
        CHECK_NE(static_cast<int32_t>(kinds[i]),
                 static_cast<int32_t>(XG_WIDGET_KIND_TOGGLE));
    }
    destroyTree(tree);
}

/* ── 焦点环：至多一个 ───────────────────────────────────────────────────── */

XG_TEST(FocusRing, SetFocusMovesFocusFromFirstToSecond) {
    Tree tree;
    CHECK_EQ(buildTree(false, &tree), static_cast<long long>(XG_OK));

    /* 正例：授予第一个控件焦点 ⇒ 它真的持有焦点。 */
    CHECK_EQ(XgWidget_SetFocus(tree.edit, true), static_cast<long long>(XG_OK));
    CHECK(hasFocus(tree.edit));
    CHECK(!hasFocus(tree.button));

    /* 核心断言：授予第二个控件焦点 ⇒ **第一个确实失去焦点**。 */
    CHECK_EQ(XgWidget_SetFocus(tree.button, true), static_cast<long long>(XG_OK));
    CHECK(hasFocus(tree.button));
    CHECK(!hasFocus(tree.edit));

    /* 撤销焦点 ⇒ 焦点位清掉（幂等：再撤一次仍成功）。 */
    CHECK_EQ(XgWidget_SetFocus(tree.button, false), static_cast<long long>(XG_OK));
    CHECK(!hasFocus(tree.button));
    CHECK_EQ(XgWidget_SetFocus(tree.button, false), static_cast<long long>(XG_OK));
    CHECK(!hasFocus(tree.button));

    destroyTree(tree);
}

XG_TEST(FocusRing, SetFocusRejectsDisabledWidget) {
    Tree tree;
    CHECK_EQ(buildTree(false, &tree), static_cast<long long>(XG_OK));

    /* 前置：焦点在 edit 上。 */
    CHECK_EQ(XgWidget_SetFocus(tree.edit, true), static_cast<long long>(XG_OK));
    CHECK(hasFocus(tree.edit));

    /* 负例：禁用的控件不可获焦 ⇒ 明确拒绝，且**焦点没有转移**。 */
    CHECK_EQ(XgInteraction_SetState(tree.button, XG_STATE_DISABLED, true),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetFocus(tree.button, true), static_cast<long long>(XG_BAD_PARAM));
    CHECK(!hasFocus(tree.button));
    CHECK(hasFocus(tree.edit));  /* 旧焦点未被动过 */

    /* 同入口正例：解除禁用后同一个调用成功，焦点**确实迁移**。 */
    CHECK_EQ(XgInteraction_SetState(tree.button, XG_STATE_DISABLED, false),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_SetFocus(tree.button, true), static_cast<long long>(XG_OK));
    CHECK(hasFocus(tree.button));
    CHECK(!hasFocus(tree.edit));

    destroyTree(tree);
}

XG_TEST(FocusRing, SetFocusInsidePaintCallbackIsRejected) {
    Tree tree;
    CHECK_EQ(buildTree(false, &tree), static_cast<long long>(XG_OK));

    /* 前置：焦点在 edit 上；按钮的绘制回调里试图把焦点抢走。 */
    CHECK_EQ(XgWidget_SetFocus(tree.edit, true), static_cast<long long>(XG_OK));
    gPaintFocusTarget = tree.button;
    gPaintFocusStatus = XG_OK;
    CHECK_EQ(XgWidget_SetPaintHandler(tree.button, onFocusProbePaint, nullptr),
             static_cast<long long>(XG_OK));

    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 200.0f, 200.0f);
    CHECK_EQ(XgWidgetCore_Arrange(tree.button, &rect), static_cast<long long>(XG_OK));

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), static_cast<long long>(XG_OK));
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), static_cast<long long>(XG_OK));

    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &rect;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;
    CHECK_EQ(XgWidgetCore_PaintTree(tree.button, &ctx), static_cast<long long>(XG_OK));

    /* 绘制期禁改状态：回调内的焦点变更被拒，且焦点**没有迁移**。 */
    CHECK_EQ(gPaintFocusStatus, static_cast<long long>(XG_WIDGET_STATE_MUTATED));
    CHECK(!hasFocus(tree.button));
    CHECK(hasFocus(tree.edit));

    XgArena_Destroy(arena);
    destroyTree(tree);
}

/* ── 线程亲和 ────────────────────────────────────────────────────────────── */

XG_TEST(FocusRing, CrossThreadAccessIsRejected) {
    Tree tree;
    CHECK_EQ(buildTree(false, &tree), static_cast<long long>(XG_OK));

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), static_cast<long long>(XG_OK));
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 200);

    XgStatus focusStatus = XG_OK;
    XgStatus orderStatus = XG_OK;
    XgStatus paintStatus = XG_OK;
    std::thread worker([tree, sink, &viewport, &focusStatus, &orderStatus, &paintStatus]() {
        focusStatus = XgWidget_SetFocus(tree.edit, true);
        XgWidget handles[8] = {};
        int32_t count = 0;
        orderStatus = XgWidget_AskFocusOrder(tree.panel, handles, 8, &count);
        paintStatus = XgWidget_PaintTree(tree.panel, sink, &viewport);
    });
    worker.join();

    /* 负例：控件不属于当前线程 ⇒ 三个导出都报线程不符。 */
    CHECK_EQ(focusStatus, static_cast<long long>(XG_WRONG_THREAD));
    CHECK_EQ(orderStatus, static_cast<long long>(XG_WRONG_THREAD));
    CHECK_EQ(paintStatus, static_cast<long long>(XG_WRONG_THREAD));

    /* 同入口同形状的正例：本线程调用成功，且焦点**确实**落在控件上。 */
    CHECK_EQ(XgWidget_SetFocus(tree.edit, true), static_cast<long long>(XG_OK));
    CHECK(hasFocus(tree.edit));
    XgWidget handles[8] = {};
    int32_t count = 0;
    CHECK_EQ(XgWidget_AskFocusOrder(tree.panel, handles, 8, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 4);
    CHECK_EQ(XgWidget_PaintTree(tree.panel, sink, &viewport), static_cast<long long>(XG_OK));

    XgArena_Destroy(arena);
    destroyTree(tree);
}

/* ── 控件树 → 像素：公共入口与层内入口逐条相同 ─────────────────────────── */
XG_TEST(FocusRing, PaintTreeMatchesInternalEntryCommandByCommand) {
    Tree tree;
    CHECK_EQ(buildTree(false, &tree), static_cast<long long>(XG_OK));

    /* 给树几何（无 bounds ⇒ 默认绘制器不画 ⇒ 命令为空 ⇒ 测不出差别）。 */
    const XgRectF panelRect = XgRectF_Make(0.0f, 0.0f, 200.0f, 200.0f);
    const XgRectF buttonRect = XgRectF_Make(10.0f, 20.0f, 80.0f, 30.0f);
    CHECK_EQ(XgWidgetCore_Arrange(tree.panel, &panelRect), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidgetCore_Arrange(tree.button, &buttonRect), static_cast<long long>(XG_OK));
    CHECK_EQ(XgButton_SetText(tree.button, "OK"), static_cast<long long>(XG_OK));

    const XgRectI viewport = XgRectI_Make(0, 0, 200, 200);

    XgArena* arenaA = nullptr;
    XgArena* arenaB = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arenaA), static_cast<long long>(XG_OK));
    CHECK_EQ(XgArena_Create(65536u, &arenaB), static_cast<long long>(XG_OK));
    XgPaintSink* sinkA = nullptr;
    XgPaintSink* sinkB = nullptr;
    CHECK_EQ(XgPaintSink_Create(arenaA, &sinkA), static_cast<long long>(XG_OK));
    CHECK_EQ(XgPaintSink_Create(arenaB, &sinkB), static_cast<long long>(XG_OK));

    PaintRun publicRun;
    PaintRun internalRun;
    CHECK_EQ(paintViaPublic(tree.panel, &viewport, sinkA, &publicRun),
             static_cast<long long>(XG_OK));
    CHECK_EQ(paintViaInternal(tree.panel, &viewport, sinkB, &internalRun),
             static_cast<long long>(XG_OK));

    /* 产出的命令**非空**（否则"逐条相同"是空集上的恒真）。 */
    CHECK(publicRun.count > 0);
    CHECK_EQ(publicRun.count, internalRun.count);

    /* **逐条相同** ⇒ 公共入口确实是层内入口的薄封装。 */
    for (int32_t i = 0; i < publicRun.count && i < internalRun.count; ++i) {
        XgPaintCmd a;
        XgPaintCmd b;
        memset(&a, 0, sizeof(a));
        memset(&b, 0, sizeof(b));
        CHECK_EQ(XgPaintCmdStream_Ask(&publicRun.stream, static_cast<uint32_t>(i), &a),
                 static_cast<long long>(XG_OK));
        CHECK_EQ(XgPaintCmdStream_Ask(&internalRun.stream, static_cast<uint32_t>(i), &b),
                 static_cast<long long>(XG_OK));
        CHECK(sameCommand(a, b));
    }

    XgArena_Destroy(arenaA);
    XgArena_Destroy(arenaB);
    destroyTree(tree);
}

XG_TEST(FocusRing, PaintTreeRejectsBadParameters) {
    Tree tree;
    CHECK_EQ(buildTree(false, &tree), static_cast<long long>(XG_OK));

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), static_cast<long long>(XG_OK));
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 200);

    /* 负例 1：没有接收器 ⇒ 参数非法（不是"画了个空壳"）。 */
    CHECK_EQ(XgWidget_PaintTree(tree.panel, nullptr, &viewport),
             static_cast<long long>(XG_BAD_PARAM));
    /* 负例 2：根句柄为空 ⇒ 参数非法。 */
    CHECK_EQ(XgWidget_PaintTree(XG_HANDLE_NULL, sink, &viewport),
             static_cast<long long>(XG_BAD_PARAM));

    /* 同入口同形状的正例：同样的参数形状，合法时成功。 */
    CHECK_EQ(XgWidget_PaintTree(tree.panel, sink, &viewport),
             static_cast<long long>(XG_OK));

    /* 负例 3：根句柄悬空 ⇒ 世代号不匹配。 */
    XgWidget stale = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &stale),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_DestroyNow(stale), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidget_PaintTree(stale, sink, &viewport),
             static_cast<long long>(XG_STALE_HANDLE));

    XgArena_Destroy(arena);
    destroyTree(tree);
}

/* ── 批次 2 B2-3：带缩放的绘制入口（公共面新增） ─────────────────────────── */

XG_TEST(FocusRing, PaintTreeExCarriesScaleIntoPaintContext) {
    Tree tree;
    CHECK_EQ(buildTree(false, &tree), static_cast<long long>(XG_OK));
    /* 无 bounds ⇒ 默认绘制器不画 ⇒ 回调不会被调用 ⇒ 探针测不到（先给几何）。 */
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 200.0f, 200.0f);
    CHECK_EQ(XgWidgetCore_Arrange(tree.button, &rect), static_cast<long long>(XG_OK));

    ScaleProbe probe;
    memset(&probe, 0, sizeof(probe));
    CHECK_EQ(XgWidget_SetPaintHandler(tree.button, onScaleProbePaint, &probe),
             static_cast<long long>(XG_OK));

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), static_cast<long long>(XG_OK));
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 300, 300);

    /* ① 分数缩放必须**真的进到绘制上下文**（公共头承诺"分数缩放时非整数"）；
     *    `deviceScale <= 0` ⇒ 跟随 `scale`（公共头写明的缺省语义）。 */
    XgPaintTreeOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(XgPaintTreeOpts));
    opts.scale = 1.5f;
    opts.deviceScale = 0.0f;
    CHECK_EQ(XgWidget_PaintTreeEx(tree.button, sink, &viewport, &opts),
             static_cast<long long>(XG_OK));
    CHECK(probe.called);
    CHECK_NEAR(probe.scale, 1.5, 1e-6);
    CHECK_NEAR(probe.deviceScale, 1.5, 1e-6);

    /* ② `deviceScale` 显式给出时**不得**被 `scale` 覆盖。 */
    memset(&probe, 0, sizeof(probe));
    opts.deviceScale = 2.0f;
    CHECK_EQ(XgWidget_PaintTreeEx(tree.button, sink, &viewport, &opts),
             static_cast<long long>(XG_OK));
    CHECK(probe.called);
    CHECK_NEAR(probe.scale, 1.5, 1e-6);
    CHECK_NEAR(probe.deviceScale, 2.0, 1e-6);

    /* ③ `scale <= 0` 视为 1.0（公共头写明的缺省语义 ⇒ 不得出现 0 倍缩放）。 */
    memset(&probe, 0, sizeof(probe));
    opts.scale = 0.0f;
    opts.deviceScale = 0.0f;
    CHECK_EQ(XgWidget_PaintTreeEx(tree.button, sink, &viewport, &opts),
             static_cast<long long>(XG_OK));
    CHECK(probe.called);
    CHECK_NEAR(probe.scale, 1.0, 1e-6);
    CHECK_NEAR(probe.deviceScale, 1.0, 1e-6);

    XgArena_Destroy(arena);
    destroyTree(tree);
}

XG_TEST(FocusRing, PaintTreeExRejectsWrongStructSize) {
    Tree tree;
    CHECK_EQ(buildTree(false, &tree), static_cast<long long>(XG_OK));
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 200.0f, 200.0f);
    CHECK_EQ(XgWidgetCore_Arrange(tree.button, &rect), static_cast<long long>(XG_OK));

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), static_cast<long long>(XG_OK));
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), static_cast<long long>(XG_OK));
    const XgRectI viewport = XgRectI_Make(0, 0, 200, 200);

    XgPaintTreeOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(XgPaintTreeOpts)) - 4;
    opts.scale = 1.5f;
    /* 版本守卫：**宁可拒绝，不猜**（公共头明写 structSize 不等即 XG_BAD_PARAM）
     * —— 否则一份布局不同的参数结构会被按旧布局解释 ⇒ 静默越界读。 */
    CHECK_EQ(XgWidget_PaintTreeEx(tree.button, sink, &viewport, &opts),
             static_cast<long long>(XG_BAD_PARAM));

    /* 同入口同形状的正例：structSize 对了就该成功（否则"守卫"就是"一律拒绝"）。 */
    opts.structSize = static_cast<int32_t>(sizeof(XgPaintTreeOpts));
    CHECK_EQ(XgWidget_PaintTreeEx(tree.button, sink, &viewport, &opts),
             static_cast<long long>(XG_OK));

    XgArena_Destroy(arena);
    destroyTree(tree);
}

XG_TEST(FocusRing, PaintTreeExWithNullOptsMatchesPaintTree) {
    Tree tree;
    CHECK_EQ(buildTree(false, &tree), static_cast<long long>(XG_OK));
    const XgRectF panelRect = XgRectF_Make(0.0f, 0.0f, 200.0f, 200.0f);
    const XgRectF buttonRect = XgRectF_Make(10.0f, 20.0f, 80.0f, 30.0f);
    CHECK_EQ(XgWidgetCore_Arrange(tree.panel, &panelRect), static_cast<long long>(XG_OK));
    CHECK_EQ(XgWidgetCore_Arrange(tree.button, &buttonRect), static_cast<long long>(XG_OK));
    CHECK_EQ(XgButton_SetText(tree.button, "OK"), static_cast<long long>(XG_OK));

    const XgRectI viewport = XgRectI_Make(0, 0, 200, 200);

    XgArena* arenaA = nullptr;
    XgArena* arenaB = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arenaA), static_cast<long long>(XG_OK));
    CHECK_EQ(XgArena_Create(65536u, &arenaB), static_cast<long long>(XG_OK));
    XgPaintSink* sinkA = nullptr;
    XgPaintSink* sinkB = nullptr;
    CHECK_EQ(XgPaintSink_Create(arenaA, &sinkA), static_cast<long long>(XG_OK));
    CHECK_EQ(XgPaintSink_Create(arenaB, &sinkB), static_cast<long long>(XG_OK));

    PaintRun legacyRun;
    PaintRun exRun;
    CHECK_EQ(paintViaPublic(tree.panel, &viewport, sinkA, &legacyRun),
             static_cast<long long>(XG_OK));
    CHECK_EQ(paintViaPublicEx(tree.panel, &viewport, sinkB, nullptr, &exRun),
             static_cast<long long>(XG_OK));

    /* `opts == nullptr` ⇒ 与旧入口**逐条等价**（公共头承诺"不改变任何既有行为"）。
     * 先断言命令非空 ⇒ 否则"逐条相同"是空集上的恒真。 */
    CHECK(legacyRun.count > 0);
    CHECK_EQ(legacyRun.count, exRun.count);
    for (int32_t i = 0; i < legacyRun.count && i < exRun.count; ++i) {
        XgPaintCmd a;
        XgPaintCmd b;
        memset(&a, 0, sizeof(a));
        memset(&b, 0, sizeof(b));
        CHECK_EQ(XgPaintCmdStream_Ask(&legacyRun.stream, static_cast<uint32_t>(i), &a),
                 static_cast<long long>(XG_OK));
        CHECK_EQ(XgPaintCmdStream_Ask(&exRun.stream, static_cast<uint32_t>(i), &b),
                 static_cast<long long>(XG_OK));
        CHECK(sameCommand(a, b));
    }

    XgArena_Destroy(arenaA);
    XgArena_Destroy(arenaB);
    destroyTree(tree);
}
