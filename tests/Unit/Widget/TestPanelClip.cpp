/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPanelClip.cpp
 *  模块:   tests（单元测试） / widget/panelclip（面板子项裁剪）
 *  职责:   面板"子项裁剪"开关的行为测试：像素级裁剪、布局几何不变、嵌套交集
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **判据必须能区分"裁剪生效"与"什么都没画"**：每个用例**同时**断言
 *      ①"内容矩形**外**没有子项色"与 ②"内容矩形**内**确实是子项色"
 *      ⇒ "整棵树没画出来"不会让判据变绿（这是本仓对"恒绿判据"的硬要求）。
 *
 *      **负例与正例同形**（E2-3 组的变异验证法）：clip=false 的用例与 clip=true
 *      的用例走**同一条路径、同一棵树**，只改裁剪开关 ⇒ 若引擎无视开关（永远
 *      裁 / 永远不裁），两条里至少有一条必红。
 *
 *      **裁剪只影响绘制**：越界子项的**分配矩形**在裁剪前后必须逐字节相同
 *      ⇒ 布局几何不变的断言独立于像素断言（像素绿了不等于几何没被动过）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Panel/Widget/Style/Brush/PaintSink/CPURaster 公共头）、
 *          widget/internal/styleengine（白盒：样式表复位）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（Panel 子项裁剪：像素级判据 + 布局几何不变 +
 *                      嵌套交集 + 内层不得放开祖先裁剪）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stdio.h>
#include <string.h>

#include <vector>

#include "Widget/Internal/StyleEngine.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Panel.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 测试常量 ─────────────────────────────────────────────────────────────── */

/// 子项颜色（RGBA8；刻意选一个主题里不会出现的颜色 ⇒ "是不是子项色"无歧义）。
constexpr uint8_t kChildR = 220;
constexpr uint8_t kChildG = 30;
constexpr uint8_t kChildB = 30;

/// 逐通道容差（避开混合的舍入；与示例层的内容像素判定同口径）。
constexpr int32_t kChannelTolerance = 2;

/// 面板内边距（逻辑像素；经样式属性 PADDING 生效）。
constexpr float kPadding = 8.0f;

/// 面板边长（逻辑像素）。
constexpr float kPanelSize = 100.0f;

/// 越界子项边长（**大于面板** ⇒ 子项必然溢出内容区）。
constexpr float kChildSize = 150.0f;

/// 宿主（根控件）边长（逻辑像素）。
constexpr float kHostSize = 200.0f;

/* ── 场景搭建 ─────────────────────────────────────────────────────────────── */

/// 子项绘制参数（画刷 + 边长；画刷是 borrowed ⇒ 必须活到光栅之后）。
struct ChildPaintArgs {
    const XgBrush* brush = nullptr;
    float          size = 0.0f;
};

/// 子项的绘制回调：铺满自己的方形（**故意超出面板内容区** ⇒ 越界子项）。
XgStatus onChildPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)w;
    if (ctx == nullptr || user == nullptr || ctx->cmdSink == nullptr) {
        return XG_BAD_PARAM;
    }
    const ChildPaintArgs* args = static_cast<const ChildPaintArgs*>(user);
    const float s = args->size;
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = XgRectI_Make(0, 0, static_cast<int32_t>(s),
                                             static_cast<int32_t>(s));
    cmd.payload.fillRect.brush = args->brush;
    return XgPaintSink_Emit(static_cast<XgPaintSink*>(ctx->cmdSink), &cmd);
}

/// 场景：一棵"宿主 → 面板 →（内面板 →）越界子项"的控件树。
struct Scenario {
    XgWidget      host = XG_HANDLE_NULL;   ///< 宿主（绘制树的根）
    XgWidget      panel = XG_HANDLE_NULL;  ///< 外层面板
    XgWidget      inner = XG_HANDLE_NULL;  ///< 内层面板（嵌套场景才有）
    XgWidget      child = XG_HANDLE_NULL;  ///< 越界子项
    XgArena*      arena = nullptr;         ///< 画刷 + 接收器的归属
    XgPaintSink*  sink = nullptr;          ///< 绘制命令接收器
    XgBrush*      brush = nullptr;         ///< 子项画刷
    ChildPaintArgs args = {};              ///< 子项绘制参数
};

/// 装载一张应用样式表（`Panel { padding: Npx; }`）⇒ 面板的内容区被内缩。
///
/// @param[in]  bytes     内边距（逻辑像素）。
/// @param[out] outArena  样式表的归属（调用方负责销毁）。
/// @return XG_OK 成功。
XgStatus installPaddingStyle(float bytes, XgArena** outArena) {
    char text[64];
    (void)snprintf(text, sizeof(text), "Panel { padding: %dpx; }",
                   static_cast<int>(bytes));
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

/// 搭建场景。
///
/// @param[in,out] out     场景（调用方负责 teardownScenario 收尾）。
/// @param[in]     nested  true ⇒ 宿主 → 外层面板 → 内层面板 → 子项；
///                        false ⇒ 宿主 → 外层面板 → 子项。
/// @return XG_OK 成功。
XgStatus buildScenario(Scenario* out, bool nested) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgArena_Create(262144u, &out->arena);
    if (st != XG_OK) {
        return st;
    }
    st = XgPaintSink_Create(out->arena, &out->sink);
    if (st != XG_OK) {
        return st;
    }
    XgColor color = XgColor_FromRgba(kChildR, kChildG, kChildB, 255u);
    st = XgBrush_CreateSolid(out->arena, &color, &out->brush);
    if (st != XG_OK) {
        return st;
    }
    out->args.brush = out->brush;
    out->args.size = kChildSize;

    /* 宿主（根）→ 面板 →（内面板 →）子项。面板挂到宿主上 ⇒ 进样式引擎的
     * 绑定表 ⇒ 样式属性（PADDING）才可见。 */
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &out->host);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, out->host, &out->panel);
    if (st != XG_OK) {
        return st;
    }
    XgWidget parent = out->panel;
    if (nested) {
        st = XgWidget_Create(XG_WIDGET_KIND_PANEL, out->panel, &out->inner);
        if (st != XG_OK) {
            return st;
        }
        parent = out->inner;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &out->child);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_SetPaintHandler(out->child, onChildPaint, &out->args);
    if (st != XG_OK) {
        return st;
    }

    /* 布置：面板 100×100（内容区 = 100−2×8 = 84），子项 150×150（溢出）。 */
    const XgRectF hostRect = XgRectF_Make(0.0f, 0.0f, kHostSize, kHostSize);
    const XgRectF panelRect = XgRectF_Make(0.0f, 0.0f, kPanelSize, kPanelSize);
    const XgRectF childRect = XgRectF_Make(0.0f, 0.0f, kChildSize, kChildSize);
    st = XgWidgetCore_Arrange(out->host, &hostRect);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidgetCore_Arrange(out->panel, &panelRect);
    if (st != XG_OK) {
        return st;
    }
    if (nested) {
        const XgRectF innerRect = XgRectF_Make(0.0f, 0.0f, kChildSize, kChildSize);
        st = XgWidgetCore_Arrange(out->inner, &innerRect);
        if (st != XG_OK) {
            return st;
        }
    }
    return XgWidgetCore_Arrange(out->child, &childRect);
}

/// 拆场景（控件先拆 ⇒ 画刷随 arena 释放；样式表复位由调用方做）。
void teardownScenario(Scenario* s) {
    if (s == nullptr) {
        return;
    }
    if (s->child != XG_HANDLE_NULL) {
        (void)XgWidget_DestroyNow(s->child);
    }
    if (s->inner != XG_HANDLE_NULL) {
        (void)XgWidget_DestroyNow(s->inner);
    }
    if (s->panel != XG_HANDLE_NULL) {
        (void)XgWidget_DestroyNow(s->panel);
    }
    if (s->host != XG_HANDLE_NULL) {
        (void)XgWidget_DestroyNow(s->host);
    }
    if (s->arena != nullptr) {
        XgArena_Destroy(s->arena);
        s->arena = nullptr;
    }
}

/* ── 像素判据 ─────────────────────────────────────────────────────────────── */

/// 一次"画树 → 冻结 → 光栅"的结果。
struct PaintedFrame {
    std::vector<uint8_t> pixels;  ///< RGBA8 像素（行优先）
    int32_t              width = 0;
    int32_t              height = 0;
    int64_t              childPixels = 0;  ///< 命中子项颜色的像素数
    XgStatus             status = XG_OK;   ///< 全流程状态
};

/// 两通道之差是否在容差内。
bool channelNear(uint8_t actual, uint8_t expected) {
    const int32_t d = static_cast<int32_t>(actual) - static_cast<int32_t>(expected);
    return (d <= kChannelTolerance) && (d >= -kChannelTolerance);
}

/// 取像素的三个颜色通道（越界返回 false）。
bool readPixel(const PaintedFrame& frame, int32_t x, int32_t y, uint8_t* r, uint8_t* g,
               uint8_t* b) {
    if (x < 0 || y < 0 || x >= frame.width || y >= frame.height) {
        return false;
    }
    const size_t idx =
        (static_cast<size_t>(y) * static_cast<size_t>(frame.width) + static_cast<size_t>(x)) * 4u;
    *r = frame.pixels[idx + 0];
    *g = frame.pixels[idx + 1];
    *b = frame.pixels[idx + 2];
    return true;
}

/// 该像素是否是子项色。
bool pixelIsChild(const PaintedFrame& frame, int32_t x, int32_t y) {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    if (!readPixel(frame, x, y, &r, &g, &b)) {
        return false;
    }
    return channelNear(r, kChildR) && channelNear(g, kChildG) && channelNear(b, kChildB);
}

/// 画一次控件树并光栅成像素（**只画一次**，画刷借用自场景的 arena）。
///
/// @param[in]  scenario 场景（提供接收器与控件树）。
/// @param[out] out      光栅结果。
/// @return 全流程状态。
XgStatus renderScenario(Scenario* scenario, PaintedFrame* out) {
    if (scenario == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t width = static_cast<int32_t>(kHostSize);
    const int32_t height = static_cast<int32_t>(kHostSize);
    out->pixels.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0u);
    out->width = width;
    out->height = height;
    out->childPixels = 0;

    /* 视口 = 宿主矩形（设备空间）。 */
    const XgRectI viewport = XgRectI_Make(0, 0, width, height);
    XgStatus st = XgWidget_PaintTree(scenario->host, scenario->sink, &viewport);
    if (st != XG_OK) {
        out->status = st;
        return st;
    }
    XgPaintCmdStream stream;
    memset(&stream, 0, sizeof(stream));
    st = XgPaintSink_Freeze(scenario->sink, &stream);
    if (st != XG_OK) {
        out->status = st;
        return st;
    }
    XgPixmap target;
    memset(&target, 0, sizeof(target));
    target.pixels = out->pixels.data();
    target.width = width;
    target.height = height;
    target.stride = width * 4;
    target.format = XG_TEXFMT_RGBA8;
    XgRasterStats stats;
    memset(&stats, 0, sizeof(stats));
    st = XgCpuRaster_Rasterize(&stream, &target, &stats);
    if (st != XG_OK) {
        out->status = st;
        return st;
    }
    for (int32_t y = 0; y < height; ++y) {
        for (int32_t x = 0; x < width; ++x) {
            if (pixelIsChild(*out, x, y)) {
                ++out->childPixels;
            }
        }
    }
    out->status = XG_OK;
    return XG_OK;
}

}  // namespace

/* ── 正例：裁剪真的裁掉了越界子项的像素 ───────────────────────────────────── */

XG_TEST(PanelClip, ClipTrueCutsOverflowPixelsAndKeepsContentPixels) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installPaddingStyle(kPadding, &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario, false), XG_OK);
    CHECK_EQ(XgPanel_SetClipChildren(scenario.panel, true), XG_OK);

    PaintedFrame frame;
    CHECK_EQ(renderScenario(&scenario, &frame), XG_OK);

    /* 内容区 = 面板 100×100 − 四边 8 像素内边距 = (8, 8, 84, 84)。 */
    const int32_t content = static_cast<int32_t>(kPanelSize - 2.0f * kPadding);
    /* 内容区 = (8, 8) 起 84×84 ⇒ 92 是第一个落在内容区**外**的列/行。 */
    const int32_t outside = static_cast<int32_t>(kPanelSize - kPadding);

    /* ① 内容矩形**内**确实是子项色 ⇒ 树画出来了（不是"什么都没画"）。 */
    CHECK(pixelIsChild(frame, content / 2, content / 2));
    CHECK(pixelIsChild(frame, 8, 8));

    /* ② 内容矩形**外**没有子项色 ⇒ 越界部分被裁掉。 */
    CHECK(!pixelIsChild(frame, outside, outside));  /* 右下溢出 */
    CHECK(!pixelIsChild(frame, 4, 4));                      /* 左上溢出 */
    CHECK(!pixelIsChild(frame, static_cast<int32_t>(kChildSize) - 1,
                        static_cast<int32_t>(kChildSize) - 1));

    /* ③ 像素总数：子项色恰好铺满内容区（84×84）⇒ 裁剪范围精确、无溢出无空洞。 */
    CHECK_EQ(frame.childPixels, static_cast<int64_t>(content) * static_cast<int64_t>(content));

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 正例：关掉即回到原行为（负例：无视开关必红） ─────────────────────────── */

XG_TEST(PanelClip, ClipFalseKeepsOverflowPixelsAsBefore) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installPaddingStyle(kPadding, &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario, false), XG_OK);
    CHECK_EQ(XgPanel_SetClipChildren(scenario.panel, false), XG_OK);

    PaintedFrame frame;
    CHECK_EQ(renderScenario(&scenario, &frame), XG_OK);

    const int32_t content = static_cast<int32_t>(kPanelSize - 2.0f * kPadding);
    /* 内容区 = (8, 8) 起 84×84 ⇒ 92 是第一个落在内容区**外**的列/行。 */
    const int32_t outside = static_cast<int32_t>(kPanelSize - kPadding);

    /* 越界子项**照旧画出**：内容区外的像素仍是子项色。 */
    CHECK(pixelIsChild(frame, outside, outside));
    CHECK(pixelIsChild(frame, 4, 4));
    CHECK(pixelIsChild(frame, static_cast<int32_t>(kChildSize) - 1,
                       static_cast<int32_t>(kChildSize) - 1));
    /* 内容区**内**同样是子项色（树确实画出来了 ⇒ 不是"什么都没画"）。 */
    CHECK(pixelIsChild(frame, content / 2, content / 2));
    /* 子项色铺满自己的整个方形（150×150）⇒ 没有任何裁剪发生。 */
    CHECK_EQ(frame.childPixels,
             static_cast<int64_t>(kChildSize) * static_cast<int64_t>(kChildSize));

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 正例：裁剪只影响绘制，布局几何不变 ─────────────────────────────────── */

XG_TEST(PanelClip, ClippingDoesNotChangeTheChildLayoutRect) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installPaddingStyle(kPadding, &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario, false), XG_OK);

    /* 裁剪前：子项的分配矩形 = 它的布局矩形。 */
    XgRectF before = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgWidget_AskBounds(scenario.child, &before), XG_OK);
    CHECK_EQ(before.origin.x, 0.0f);
    CHECK_EQ(before.origin.y, 0.0f);
    CHECK_EQ(before.size.width, kChildSize);
    CHECK_EQ(before.size.height, kChildSize);

    CHECK_EQ(XgPanel_SetClipChildren(scenario.panel, true), XG_OK);
    PaintedFrame frame;
    CHECK_EQ(renderScenario(&scenario, &frame), XG_OK);

    /* 裁剪后：分配矩形**逐字段不变**（溢出部分仍占据其分配矩形）。 */
    XgRectF after = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgWidget_AskBounds(scenario.child, &after), XG_OK);
    CHECK_EQ(after.origin.x, before.origin.x);
    CHECK_EQ(after.origin.y, before.origin.y);
    CHECK_EQ(after.size.width, before.size.width);
    CHECK_EQ(after.size.height, before.size.height);
    /* 面板自身的矩形也不变（裁剪不写回布局）。 */
    XgRectF panelRect = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgWidget_AskBounds(scenario.panel, &panelRect), XG_OK);
    CHECK_EQ(panelRect.size.width, kPanelSize);
    CHECK_EQ(panelRect.size.height, kPanelSize);
    /* 且裁剪确实发生了（否则上面几条会因"没裁"而变绿 ⇒ 本用例失去意义）。 */
    const int32_t content = static_cast<int32_t>(kPanelSize - 2.0f * kPadding);
    /* 内容区 = (8, 8) 起 84×84 ⇒ 92 是第一个落在内容区**外**的列/行。 */
    const int32_t outside = static_cast<int32_t>(kPanelSize - kPadding);
    CHECK(!pixelIsChild(frame, outside, outside));
    CHECK(pixelIsChild(frame, content / 2, content / 2));

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 正例：嵌套面板的裁剪取交集（内层不得放开祖先） ─────────────────────── */

XG_TEST(PanelClip, NestedPanelsIntersectTheAncestorClip) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installPaddingStyle(kPadding, &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario, true), XG_OK);
    /* 外面板裁剪；内面板**也**裁剪（内容区比外面板的大 ⇒ 若取并集就会放大）。 */
    CHECK_EQ(XgPanel_SetClipChildren(scenario.panel, true), XG_OK);
    CHECK_EQ(XgPanel_SetClipChildren(scenario.inner, true), XG_OK);

    PaintedFrame frame;
    CHECK_EQ(renderScenario(&scenario, &frame), XG_OK);

    const int32_t content = static_cast<int32_t>(kPanelSize - 2.0f * kPadding);
    /* 内容区 = (8, 8) 起 84×84 ⇒ 92 是第一个落在内容区**外**的列/行。 */
    const int32_t outside = static_cast<int32_t>(kPanelSize - kPadding);
    /* 交集 = 外面板的内容区（84×84）⇒ 内层面板更大的内容区**放不大**它。 */
    CHECK_EQ(frame.childPixels, static_cast<int64_t>(content) * static_cast<int64_t>(content));
    CHECK(pixelIsChild(frame, content / 2, content / 2));
    CHECK(!pixelIsChild(frame, outside, outside));
    CHECK(!pixelIsChild(frame, 4, 4));

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 负例：内层面板关闭裁剪也**不能**放开祖先的裁剪 ─────────────────────── */

XG_TEST(PanelClip, InnerPanelCannotOpenTheAncestorClip) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installPaddingStyle(kPadding, &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario, true), XG_OK);
    /* 外面板裁剪；内面板**不**裁剪 ⇒ 内层不得"放开"祖先的裁剪。 */
    CHECK_EQ(XgPanel_SetClipChildren(scenario.panel, true), XG_OK);
    CHECK_EQ(XgPanel_SetClipChildren(scenario.inner, false), XG_OK);

    PaintedFrame frame;
    CHECK_EQ(renderScenario(&scenario, &frame), XG_OK);

    const int32_t content = static_cast<int32_t>(kPanelSize - 2.0f * kPadding);
    /* 内容区 = (8, 8) 起 84×84 ⇒ 92 是第一个落在内容区**外**的列/行。 */
    const int32_t outside = static_cast<int32_t>(kPanelSize - kPadding);
    /* 祖先的裁剪仍然生效 ⇒ 越界像素依然被裁掉。 */
    CHECK(!pixelIsChild(frame, outside, outside));
    CHECK(!pixelIsChild(frame, 4, 4));
    /* 且不是"什么都没画"。 */
    CHECK(pixelIsChild(frame, content / 2, content / 2));
    CHECK_EQ(frame.childPixels, static_cast<int64_t>(content) * static_cast<int64_t>(content));

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 负例：裁剪开关是"每面板"的，不是全局的 ─────────────────────────────── */

XG_TEST(PanelClip, ClipAppliesPerPanelNotGlobally) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installPaddingStyle(kPadding, &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario, false), XG_OK);
    /* 宿主不裁剪、面板裁剪 ⇒ 宿主这一层的兄弟不受影响（本树里即：面板自己
     * 的绘制不受自己的内容区裁剪——面板的背景/边框仍完整可见）。 */
    CHECK_EQ(XgPanel_SetClipChildren(scenario.host, false), XG_OK);
    CHECK_EQ(XgPanel_SetClipChildren(scenario.panel, true), XG_OK);

    PaintedFrame frame;
    CHECK_EQ(renderScenario(&scenario, &frame), XG_OK);

    const int32_t content = static_cast<int32_t>(kPanelSize - 2.0f * kPadding);
    /* 内容区 = (8, 8) 起 84×84 ⇒ 92 是第一个落在内容区**外**的列/行。 */
    const int32_t outside = static_cast<int32_t>(kPanelSize - kPadding);
    CHECK(pixelIsChild(frame, content / 2, content / 2));
    CHECK(!pixelIsChild(frame, outside, outside));
    /* 裁剪只对**子项**生效：面板自己的绘制命令在裁剪之外（不在层内）⇒
     * 面板的背景/边框不被自己的内容区裁掉 ⇒ (1,1) 处是面板自己的颜色
     * （或透明），**绝不是子项色**（子项覆盖了 (0,0)-(150,150)）。 */
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    CHECK(readPixel(frame, 1, 1, &r, &g, &b));
    CHECK(!pixelIsChild(frame, 1, 1));
    /* 面板自己的边框区（内容区之外、面板矩形之内）同样不是子项色。 */
    CHECK(!pixelIsChild(frame, outside, outside));

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}
