/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPanelClipCache.cpp
 *  模块:   tests（单元测试） / widget/panelclipcache（面板样式快照缓存）
 *  职责:   面板内容区缓存的正确性判据：命中/未命中等价、逐条失效路径、零样式编译
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件测的是"缓存"这件事本身**，不是裁剪语义（裁剪语义在
 *      `TestPanelClip.cpp`）。被测对象：面板的**样式快照缓存**（内容区 +
 *      背景色 + 边框色一次解析）。
 *      **判据双向**（E2-3 组的变异验证法）：
 *        ① "命中缓存"与"未命中缓存"两条路径**必须给出同一个内容区** ⇒ 缓存
 *           不许改变可观测结果；
 *        ② "命中缓存"与"未命中缓存"两条路径**必须给出逐字节相同的像素** ⇒
 *           缓存不许"为了快而画错"。
 *
 *      **每条失效路径一条用例**（漏一条 = 渲染出过期内容区）：
 *        · 样式变更（样式表被替换 ⇒ PADDING 变了）
 *        · 几何变更（面板被重新布置 ⇒ 尺寸变了）
 *        · 样式表被卸载（回落 kind 默认值 ⇒ 无内边距）
 *        · 控件重新绑定样式引擎（产物代次变 ⇒ 缓存失效）
 *
 *      **确定性计数器是主证据**：一次绘制的样式编译入口调用次数必须为 **0**
 *      （旧实现：每帧每面板 3 次）。计数器是层内口（`XgI_StyleAskCompileCalls`），
 *      不受共享机器的负载噪声影响 ⇒ 比计时可靠。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Panel/Widget/Style/Brush/PaintSink/CPURaster 公共头）、
 *          widget/internal/styleengine（白盒：样式表复位 + 编译计数）、
 *          widget/internal/controls/basic/panelimpl（白盒：缓存命中计数）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（缓存命中/未命中等价 + 四条失效路径 + 零编译计数）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stdio.h>
#include <string.h>

#include <vector>

#include "Widget/Internal/Controls/Basic/PanelImpl.h"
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

/// 子项颜色（RGBA8；主题里不会出现的颜色 ⇒ "是不是子项色"无歧义）。
constexpr uint8_t kChildR = 220;
constexpr uint8_t kChildG = 30;
constexpr uint8_t kChildB = 30;

/// 逐通道容差。
constexpr int32_t kChannelTolerance = 2;

/// 面板边长（逻辑像素；首次布置用）。
constexpr float kPanelSize = 100.0f;

/// 重新布置后的面板边长（**故意不同** ⇒ 几何失效必须被观测到）。
constexpr float kPanelSize2 = 160.0f;

/// 越界子项边长（大于面板 ⇒ 子项必然溢出内容区）。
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
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = XgRectI_Make(0, 0, static_cast<int32_t>(args->size),
                                             static_cast<int32_t>(args->size));
    cmd.payload.fillRect.brush = args->brush;
    return XgPaintSink_Emit(static_cast<XgPaintSink*>(ctx->cmdSink), &cmd);
}

/// 场景：宿主 → 面板 → 越界子项（面板挂到宿主上 ⇒ 进样式引擎的绑定表）。
struct Scenario {
    XgWidget      host = XG_HANDLE_NULL;   ///< 宿主（绘制树的根）
    XgWidget      panel = XG_HANDLE_NULL;  ///< 面板
    XgWidget      child = XG_HANDLE_NULL;  ///< 越界子项
    XgArena*      arena = nullptr;         ///< 画刷的归属
    XgBrush*      brush = nullptr;         ///< 子项画刷
    ChildPaintArgs args = {};              ///< 子项绘制参数
};

/// 搭建场景。
XgStatus buildScenario(Scenario* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgArena_Create(262144u, &out->arena);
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

    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &out->host);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, out->host, &out->panel);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_LABEL, out->panel, &out->child);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_SetPaintHandler(out->child, onChildPaint, &out->args);
    if (st != XG_OK) {
        return st;
    }
    st = XgPanel_SetClipChildren(out->panel, true);
    if (st != XG_OK) {
        return st;
    }
    const XgRectF hostRect = XgRectF_Make(0.0f, 0.0f, kHostSize, kHostSize);
    st = XgWidgetCore_Arrange(out->host, &hostRect);
    if (st != XG_OK) {
        return st;
    }
    const XgRectF panelRect = XgRectF_Make(0.0f, 0.0f, kPanelSize, kPanelSize);
    st = XgWidgetCore_Arrange(out->panel, &panelRect);
    if (st != XG_OK) {
        return st;
    }
    const XgRectF childRect = XgRectF_Make(0.0f, 0.0f, kChildSize, kChildSize);
    return XgWidgetCore_Arrange(out->child, &childRect);
}

/// 拆场景（控件先拆 ⇒ 画刷随 arena 释放）。
void teardownScenario(Scenario* s) {
    if (s == nullptr) {
        return;
    }
    if (s->child != XG_HANDLE_NULL) {
        (void)XgWidget_DestroyNow(s->child);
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

/// 装载一张应用样式表（覆盖生效链的应用层 ⇒ 触发增量失效）。
///
/// @param[in]  text     样式表文本。
/// @param[out] outArena 样式表的归属（调用方负责销毁）。
/// @return XG_OK 成功。
XgStatus installStyle(const char* text, XgArena** outArena) {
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

/* ── 像素判据 ─────────────────────────────────────────────────────────────── */

/// 一次"画树 → 冻结 → 光栅"的结果。
struct PaintedFrame {
    std::vector<uint8_t> pixels;  ///< RGBA8 像素（行优先）
    int32_t              width = 0;
    int32_t              height = 0;
    int64_t              childPixels = 0;  ///< 命中子项颜色的像素数
};

/// 两通道之差是否在容差内。
bool channelNear(uint8_t actual, uint8_t expected) {
    const int32_t d = static_cast<int32_t>(actual) - static_cast<int32_t>(expected);
    return (d <= kChannelTolerance) && (d >= -kChannelTolerance);
}

/// 该像素是否是子项色。
bool pixelIsChild(const PaintedFrame& frame, int32_t x, int32_t y) {
    if (x < 0 || y < 0 || x >= frame.width || y >= frame.height) {
        return false;
    }
    const size_t idx =
        (static_cast<size_t>(y) * static_cast<size_t>(frame.width) + static_cast<size_t>(x)) * 4u;
    return channelNear(frame.pixels[idx + 0], kChildR) &&
           channelNear(frame.pixels[idx + 1], kChildG) &&
           channelNear(frame.pixels[idx + 2], kChildB);
}

/// 画一次控件树并光栅成像素（**每次新建接收器** ⇒ 帧之间互不污染）。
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

    XgArena* sinkArena = nullptr;
    XgStatus st = XgArena_Create(262144u, &sinkArena);
    if (st != XG_OK) {
        return st;
    }
    XgPaintSink* sink = nullptr;
    st = XgPaintSink_Create(sinkArena, &sink);
    if (st != XG_OK) {
        XgArena_Destroy(sinkArena);
        return st;
    }
    const XgRectI viewport = XgRectI_Make(0, 0, width, height);
    XgPaintCmdStream stream;
    memset(&stream, 0, sizeof(stream));
    st = XgWidget_PaintTree(scenario->host, sink, &viewport);
    if (st == XG_OK) {
        st = XgPaintSink_Freeze(sink, &stream);
    }
    if (st == XG_OK) {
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
    }
    XgArena_Destroy(sinkArena);
    if (st != XG_OK) {
        return st;
    }
    for (int32_t y = 0; y < height; ++y) {
        for (int32_t x = 0; x < width; ++x) {
            if (pixelIsChild(*out, x, y)) {
                ++out->childPixels;
            }
        }
    }
    return XG_OK;
}

/// 两帧像素是否逐字节相同。
bool framesIdentical(const PaintedFrame& a, const PaintedFrame& b) {
    if (a.width != b.width || a.height != b.height) {
        return false;
    }
    return a.pixels == b.pixels;
}

}  // namespace

/* ── 判据 ①：命中与未命中给出同一个内容区（缓存不改可观测结果） ─────────── */

XG_TEST(PanelClipCache, WarmAndColdCacheAgreeOnTheContentRect) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installStyle("Panel { padding: 8px; }", &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario), XG_OK);

    /* 第一次查询 = 冷（未命中 ⇒ 重算并回填）。 */
    XgRectF cold = XgRectF_Make(-1.0f, -1.0f, -1.0f, -1.0f);
    CHECK_EQ(XgPanel_AskContentRect(scenario.panel, &cold), XG_OK);
    CHECK_EQ(cold.origin.x, 8.0f);
    CHECK_EQ(cold.origin.y, 8.0f);
    CHECK_EQ(cold.size.width, kPanelSize - 16.0f);
    CHECK_EQ(cold.size.height, kPanelSize - 16.0f);

    int64_t hits = 0;
    int64_t misses = 0;
    CHECK_EQ(XgIPanel_AskCacheStats(&hits, &misses), XG_OK);
    const int64_t missesAfterCold = misses;

    /* 第二次查询 = 热（命中 ⇒ 直接复用缓存）。 */
    XgRectF warm = XgRectF_Make(-1.0f, -1.0f, -1.0f, -1.0f);
    CHECK_EQ(XgPanel_AskContentRect(scenario.panel, &warm), XG_OK);
    CHECK_EQ(XgIPanel_AskCacheStats(&hits, &misses), XG_OK);

    /* 两条路径给出**同一个**内容区（逐字段）。 */
    CHECK_EQ(warm.origin.x, cold.origin.x);
    CHECK_EQ(warm.origin.y, cold.origin.y);
    CHECK_EQ(warm.size.width, cold.size.width);
    CHECK_EQ(warm.size.height, cold.size.height);
    /* 且第二次**确实命中了缓存**（否则本用例只是"两次都重算"的平凡通过）。 */
    CHECK(hits > 0);
    CHECK_EQ(misses, missesAfterCold);

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 判据 ②：命中与未命中给出逐字节相同的像素（不许"为了快而画错"） ─────── */

XG_TEST(PanelClipCache, WarmAndColdCacheProduceIdenticalPixels) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installStyle("Panel { padding: 8px; }", &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario), XG_OK);

    PaintedFrame cold;
    CHECK_EQ(renderScenario(&scenario, &cold), XG_OK);
    /* 冷帧必须真的画了东西（否则"两帧相同"是空转）。 */
    CHECK(cold.childPixels > 0);

    PaintedFrame warm;
    CHECK_EQ(renderScenario(&scenario, &warm), XG_OK);

    CHECK(framesIdentical(cold, warm));
    CHECK_EQ(cold.childPixels, warm.childPixels);

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 失效路径 ①：样式变更（样式表被替换 ⇒ PADDING 变了） ─────────────────── */

XG_TEST(PanelClipCache, StyleChangeInvalidatesTheCachedContentRect) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installStyle("Panel { padding: 8px; }", &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario), XG_OK);

    XgRectF before = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgPanel_AskContentRect(scenario.panel, &before), XG_OK);
    CHECK_EQ(before.origin.x, 8.0f);
    CHECK_EQ(before.size.width, kPanelSize - 16.0f);

    /* 换一张应用样式表（**同样的路径**，只改内边距）⇒ 样式产物重编译 ⇒
     * 产物代次 +1 ⇒ 缓存必须失效。 */
    XgArena* styleArena2 = nullptr;
    CHECK_EQ(installStyle("Panel { padding: 20px; }", &styleArena2), XG_OK);

    XgRectF after = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgPanel_AskContentRect(scenario.panel, &after), XG_OK);
    CHECK_EQ(after.origin.x, 20.0f);
    CHECK_EQ(after.origin.y, 20.0f);
    CHECK_EQ(after.size.width, kPanelSize - 40.0f);
    CHECK_EQ(after.size.height, kPanelSize - 40.0f);

    /* 像素也跟着变（越界子项被裁得更狠 ⇒ 子项像素变少）。 */
    PaintedFrame frame;
    CHECK_EQ(renderScenario(&scenario, &frame), XG_OK);
    CHECK_EQ(frame.childPixels, static_cast<int64_t>(kPanelSize - 40.0f) *
                                  static_cast<int64_t>(kPanelSize - 40.0f));

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    XgArena_Destroy(styleArena2);
    xgui_style::XgI_StyleReset();
}

/* ── 失效路径 ②：几何变更（面板被重新布置 ⇒ 尺寸变了） ───────────────────── */

XG_TEST(PanelClipCache, GeometryChangeInvalidatesTheCachedContentRect) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installStyle("Panel { padding: 8px; }", &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario), XG_OK);

    XgRectF before = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgPanel_AskContentRect(scenario.panel, &before), XG_OK);
    CHECK_EQ(before.size.width, kPanelSize - 16.0f);

    /* 重新布置（**同一条路径**，只改尺寸）⇒ 内容区必须跟着变。 */
    const XgRectF panelRect = XgRectF_Make(0.0f, 0.0f, kPanelSize2, kPanelSize2);
    CHECK_EQ(XgWidgetCore_Arrange(scenario.panel, &panelRect), XG_OK);

    XgRectF after = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgPanel_AskContentRect(scenario.panel, &after), XG_OK);
    CHECK_EQ(after.origin.x, 8.0f);
    CHECK_EQ(after.size.width, kPanelSize2 - 16.0f);
    CHECK_EQ(after.size.height, kPanelSize2 - 16.0f);

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 失效路径 ③：样式表被卸载（回落 kind 默认值 ⇒ 无内边距） ─────────────── */

XG_TEST(PanelClipCache, StyleSheetRemovalFallsBackToNoPadding) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installStyle("Panel { padding: 8px; }", &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario), XG_OK);

    XgRectF before = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgPanel_AskContentRect(scenario.panel, &before), XG_OK);
    CHECK_EQ(before.origin.x, 8.0f);

    /* 卸掉生效链上的样式表 ⇒ PADDING 不再生效 ⇒ 内容区 = 面板矩形。 */
    xgui_style::XgI_StyleReset();

    XgRectF after = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgPanel_AskContentRect(scenario.panel, &after), XG_OK);
    CHECK_EQ(after.origin.x, 0.0f);
    CHECK_EQ(after.origin.y, 0.0f);
    CHECK_EQ(after.size.width, kPanelSize);
    CHECK_EQ(after.size.height, kPanelSize);

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
}

/* ── 失效路径 ④：控件重新绑定样式引擎（产物代次变 ⇒ 缓存失效） ───────────── */

XG_TEST(PanelClipCache, StyleRebindInvalidatesTheCachedContentRect) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installStyle("Panel { padding: 8px; }", &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario), XG_OK);

    XgRectF before = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgPanel_AskContentRect(scenario.panel, &before), XG_OK);
    CHECK_EQ(before.origin.x, 8.0f);

    /* 改挂到**另一个**父控件（bounds 不被归零 ⇒ 只考察"样式重绑定"这一条
     * 失效路径）⇒ 控件层重新喂样式快照 ⇒ 样式引擎重编译该绑定 ⇒ 产物代次
     * +1 ⇒ 缓存必须失效（即使内边距的值恰好没变，判据也不能靠"值相同"蒙混）。 */
    XgWidget host2 = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &host2), XG_OK);
    CHECK_EQ(XgWidget_SetParent(scenario.panel, host2), XG_OK);

    int64_t hits = 0;
    int64_t misses = 0;
    CHECK_EQ(XgIPanel_AskCacheStats(&hits, &misses), XG_OK);
    const int64_t missesBefore = misses;

    XgRectF after = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgPanel_AskContentRect(scenario.panel, &after), XG_OK);
    CHECK_EQ(XgIPanel_AskCacheStats(&hits, &misses), XG_OK);
    /* 重绑定确实让缓存失效了一次（未命中计数 +1）。 */
    CHECK(misses > missesBefore);
    /* 值仍然正确（重绑定不改变内边距）。 */
    CHECK_EQ(after.origin.x, 8.0f);
    CHECK_EQ(after.size.width, kPanelSize - 16.0f);

    (void)XgWidget_DestroyNow(host2);
    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 性能判据（确定性计数器）：一次绘制的样式编译入口调用次数 = 0 ─────────── */

XG_TEST(PanelClipCache, WarmFramePerformsZeroStyleSheetCompiles) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installStyle("Panel { padding: 8px; }", &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario), XG_OK);

    /* 预热一帧（建立缓存；首帧含一次性的绑定与编译，不计入读数）。 */
    PaintedFrame warmup;
    CHECK_EQ(renderScenario(&scenario, &warmup), XG_OK);

    const int64_t before = xgui_style::XgI_StyleAskCompileCalls();
    PaintedFrame frame;
    CHECK_EQ(renderScenario(&scenario, &frame), XG_OK);
    const int64_t after = xgui_style::XgI_StyleAskCompileCalls();

    /* **确定性计数器**：热帧的样式编译入口调用次数必须为 0
     * （旧实现：每帧每面板 3 次 ⇒ 本场景至少 3 次）。 */
    CHECK_EQ(after - before, 0);

    /* 且这一帧确实画出了东西（否则"零编译"可能是"什么都没画"）。 */
    CHECK(frame.childPixels > 0);

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 性能判据（计数器 + 缓存命中）：热帧既零编译也命中缓存 ───────────────── */

XG_TEST(PanelClipCache, WarmFrameHitsTheCacheAndCompilesNothing) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installStyle("Panel { padding: 8px; }", &styleArena), XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario), XG_OK);

    PaintedFrame warmup;
    CHECK_EQ(renderScenario(&scenario, &warmup), XG_OK);

    int64_t hits = 0;
    int64_t misses = 0;
    CHECK_EQ(XgIPanel_AskCacheStats(&hits, &misses), XG_OK);
    const int64_t hitsBefore = hits;

    PaintedFrame frame;
    CHECK_EQ(renderScenario(&scenario, &frame), XG_OK);

    CHECK_EQ(XgIPanel_AskCacheStats(&hits, &misses), XG_OK);
    /* 热帧命中了缓存（命中计数增加 ⇒ 走的是"复用"路径而不是"重算"）。 */
    CHECK(hits > hitsBefore);

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 负例：面板的默认绘制也走缓存 ⇒ 背景色变更必须生效 ───────────────────── */

XG_TEST(PanelClipCache, StyleChangeUpdatesTheCachedBackgroundColor) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installStyle("Panel { padding: 8px; background-color: #204060; }", &styleArena),
             XG_OK);

    Scenario scenario;
    CHECK_EQ(buildScenario(&scenario), XG_OK);

    PaintedFrame before;
    CHECK_EQ(renderScenario(&scenario, &before), XG_OK);
    /* 面板背景色生效 ⇒ 画布上有非子项色的像素（背景本身）。 */
    int64_t backgroundPixels = 0;
    for (int32_t y = 0; y < before.height; ++y) {
        for (int32_t x = 0; x < before.width; ++x) {
            if (!pixelIsChild(before, x, y) && before.pixels[
                    (static_cast<size_t>(y) * static_cast<size_t>(before.width) +
                     static_cast<size_t>(x)) * 4u + 3u] != 0u) {
                ++backgroundPixels;
            }
        }
    }
    CHECK(backgroundPixels > 0);

    /* 换一张样式表（**只改背景色**）⇒ 缓存必须失效 ⇒ 新背景色生效。 */
    XgArena* styleArena2 = nullptr;
    CHECK_EQ(installStyle("Panel { padding: 8px; background-color: #602040; }", &styleArena2),
             XG_OK);

    PaintedFrame after;
    CHECK_EQ(renderScenario(&scenario, &after), XG_OK);
    /* 背景色变了 ⇒ 两帧**不相同**（否则说明缓存把旧颜色冻住了）。 */
    CHECK(!framesIdentical(before, after));
    /* 子项裁剪范围没变（内边距没变）⇒ 子项像素数相同。 */
    CHECK_EQ(before.childPixels, after.childPixels);

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    XgArena_Destroy(styleArena2);
    xgui_style::XgI_StyleReset();
}
