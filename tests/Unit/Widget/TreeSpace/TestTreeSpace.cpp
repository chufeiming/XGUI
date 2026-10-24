/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestTreeSpace.cpp
 *  模块:   tests（单元测试） / widget/treespace（树的空间合成接入绘制）
 *  职责:   带**非零偏移**的像素用例：子控件定位、绝对空间裁剪、嵌套裁剪、分数缩放、
 *           绘制期重入的拒绝
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **为什么必须带偏移**：`tests/Unit/Widget/TestPanelClip.cpp` 的正负例
 *      **全部在原点** ⇒ 父偏移为 0 时"错实现"与"对实现"输出逐条相同 ⇒ 那些
 *      用例证明不了位置正确（09 篇 §3.1.1 登记的缺口）。本文件的所有场景都
 *      带**非零**父偏移或非零子项原点 ⇒ 旧行为下必红、修后必绿。
 *
 *      **判据分两层**：
 *        ① **命令流层**：断言录到的 `FILL_RECT` 的矩形落在**树空间**的预期
 *           位置、录到的 `PUSH_LAYER` 的包围盒是**绝对**裁剪矩形；
 *        ② **像素层**：断言子项色落在**正确的绝对位置**、越界处没有子项色、
 *           子项像素数**恰好**等于预期面积（面积对 ⇒ 既没漏画也没画多）。
 *      两层都断言 ⇒ "什么都没画"与"画错地方"都判红。
 *
 *      **对照成对**：同一条用例里既构造"有偏移"又构造"零偏移"两棵树，断言
 *      两者的命令流**不同** ⇒ 引擎对"父子偏移"有反应（否则两条路径同形 ⇒
 *      断言恒绿）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Widget/Panel/Style/Brush/PaintSink/CPURaster 公共头）、
 *          widget/internal/styleengine、widget/internal/widgetcore（白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（E8 批次 1：树的空间合成接入绘制的带偏移用例）
 *      2026-10-22  rev2  新增用例 7（**绘制期重入被拒**）：遍历栈与平移暂存资源
 *                      都是线程局部的复用缓冲 ⇒ 嵌套遍历会互相踩 ⇒ 引擎必须明确
 *                      拒绝（`XG_WIDGET_BUSY`）。子项绘制回调抽出 `emitLocalSquare`
 *                      （正例与重入例同口径）。
 *      2026-10-24  rev3  修 clang 专属诊断 `-Wmissing-braces`（gcc 构型**看不见**
 *                      ⇒ clang 构型编不过）。**按真实布局补齐花括号**：
 *                      `XgRectF{XgPointF origin; XgSizeF size;}` /
 *                      `XgRectI{XgPointI origin; XgSizeI size;}`
 *                      （`include/XGUI/Draw/Rect.h`）⇒ 6 处聚合初始化由**扁平**
 *                      `{x, y, w, h}` 改为**嵌套** `{{x, y}, {w, h}}`。
 *                      **语义逐项不变**（花括号省略在 C++ 里本就是同一含义：
 *                      省略号未用 `= {}` 之类的掩盖写法）。
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stdio.h>
#include <string.h>

#include <cmath>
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

/// 子项颜色（RGBA8；主题里不会出现的颜色 ⇒ "是不是子项色"无歧义）。
constexpr uint8_t kChildR = 220;
constexpr uint8_t kChildG = 30;
constexpr uint8_t kChildB = 30;

/// 逐通道容差（避开混合的舍入）。
constexpr int32_t kChannelTolerance = 2;

/// 面板内边距（逻辑像素；经样式属性 PADDING 生效）。
constexpr float kPadding = 8.0f;

/// 面板边长（逻辑像素）。
constexpr float kPanelSize = 100.0f;

/// 越界子项边长（**大于面板** ⇒ 子项必然溢出内容区）。
constexpr float kChildSize = 150.0f;

/// 宿主（根控件）边长（逻辑像素）。
constexpr float kHostSize = 200.0f;

/// 宿主里那块子项的边长（逻辑像素）。
constexpr float kSmallChildSize = 40.0f;

/// 子项的树空间位置（逻辑像素；**非零** ⇒ 旧行为下必红）。
constexpr float kChildOffsetX = 60.0f;
constexpr float kChildOffsetY = 40.0f;

/* ── 场景搭建 ─────────────────────────────────────────────────────────────── */

/// 子项绘制参数（画刷 + 边长；画刷是 borrowed ⇒ 必须活到光栅之后）。
struct ChildPaintArgs {
    const XgBrush* brush = nullptr;
    float          size = 0.0f;
};

/**
 * 重入探针（子项的绘制回调里**再画一次同一棵树**）。
 *
 * ⚠ **为什么只试一次**（`armed`）：若守卫失效，嵌套遍历会再次触发本回调 ⇒
 *   无界递归会把测试进程打崩（栈溢出 ⇒ 得不到干净的判红）。只试一次 ⇒ 守卫
 *   失效时的后果是"命令流翻倍 / 外层被截断"，可被断言精确捕获。
 */
struct ReentryProbe {
    XgWidget      root = XG_HANDLE_NULL;  ///< 被重入的树根
    XgPaintSink*  sink = nullptr;         ///< 重入时的接收器
    const XgBrush* brush = nullptr;       ///< 子项画刷
    float         size = 0.0f;            ///< 子项方形边长
    XgStatus      nestedStatus = XG_OK;   ///< 重入调用的返回值
    int32_t       calls = 0;              ///< 子项绘制回调被调用的次数
    bool          armed = true;           ///< 只试一次（见上）
};

/**
 * 在**自己的局部空间**里铺一个方形（局部原点 (0,0)）。
 *
 * ⚠ **取整口径与控件层同口径**：原点向下取整、远边向上取整（与 `Panel.cpp` 等
 *   控件的 `toDeviceRect` 逐条一致）。
 */
XgStatus emitLocalSquare(XgPaintCtx* ctx, const XgBrush* brush, float size) {
    if (ctx == nullptr || brush == nullptr || ctx->cmdSink == nullptr) {
        return XG_BAD_PARAM;
    }
    const float scale = (ctx->scale > 0.0f) ? ctx->scale : 1.0f;
    const float s = size;
    const int32_t w0 = static_cast<int32_t>(std::floor(0.0f * scale));
    const int32_t h0 = static_cast<int32_t>(std::floor(0.0f * scale));
    const int32_t w1 = static_cast<int32_t>(std::ceil(s * scale));
    const int32_t h1 = static_cast<int32_t>(std::ceil(s * scale));
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = XgRectI_Make(w0, h0, w1 - w0, h1 - h0);
    cmd.payload.fillRect.brush = brush;
    return XgPaintSink_Emit(static_cast<XgPaintSink*>(ctx->cmdSink), &cmd);
}

/**
 * 子项的绘制回调：在**自己的局部空间**里铺一个方形（局部原点 (0,0)）。
 *
 * ⚠ **这是控件的绘制契约**：控件按自己的局部原点作画 ⇒ 引擎负责把它放到
 *   树空间的正确位置（"树的空间合成接入绘制"）。
 *
 * ⚠ **与控件层同口径**：几何按 `ctx->scale` 折算到设备空间（原点向下取整、
 *   远边向上取整）——与 `Panel.cpp` 等控件的 `toDeviceRect` 逐条一致 ⇒ 分数
 *   缩放下的取整行为可被本用例核对。
 */
XgStatus onChildPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)w;
    if (ctx == nullptr || user == nullptr || ctx->cmdSink == nullptr) {
        return XG_BAD_PARAM;
    }
    const ChildPaintArgs* args = static_cast<const ChildPaintArgs*>(user);
    return emitLocalSquare(ctx, args->brush, args->size);
}

/**
 * 子项的绘制回调：**在绘制期再画一次同一棵树**（重入探针）。
 *
 * ⚠ **为什么要在绘制期重入**：遍历栈（`gPaintStack`）与本批次新增的平移暂存
 *   接收器 / 资源 Arena 都是**线程局部**的复用缓冲 ⇒ 嵌套遍历会互相踩 ⇒ 引擎
 *   必须**明确拒绝**（返回 `XG_WIDGET_BUSY`，与既有"绘制期禁改状态"同一口径）。
 *   本回调把重入调用的返回值记进探针，供断言核对。
 */
XgStatus onReentrantPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)w;
    if (ctx == nullptr || user == nullptr || ctx->cmdSink == nullptr) {
        return XG_BAD_PARAM;
    }
    ReentryProbe* probe = static_cast<ReentryProbe*>(user);
    ++probe->calls;
    if (probe->armed && probe->root != XG_HANDLE_NULL) {
        probe->armed = false;  /* 只试一次 ⇒ 守卫失效也不会无限递归 */
        XgPaintCtx nested;
        memset(&nested, 0, sizeof(nested));
        nested.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
        nested.cmdSink = probe->sink;
        nested.scale = 1.0f;
        nested.deviceScale = 1.0f;
        probe->nestedStatus = XgWidgetCore_PaintTree(probe->root, &nested);
    }
    return emitLocalSquare(ctx, probe->brush, probe->size);
}

/// 场景参数（几何全可配 ⇒ 正反例同形，只改偏移）。
struct Geometry {
    XgRectF host = {{0.0f, 0.0f}, {kHostSize, kHostSize}};   ///< 宿主（根）矩形
    bool    hasPanel = false;                              ///< 是否建面板
    XgRectF panel = {{0.0f, 0.0f}, {kPanelSize, kPanelSize}};  ///< 面板矩形（父坐标系）
    bool    panelClips = false;                           ///< 面板是否裁剪子项
    bool    hasInner = false;                              ///< 是否建内层面板
    XgRectF inner = {{0.0f, 0.0f}, {kChildSize, kChildSize}};  ///< 内层面板矩形（父坐标系）
    bool    innerClips = false;                           ///< 内层面板是否裁剪子项
    XgRectF child = {{0.0f, 0.0f}, {kChildSize, kChildSize}};  ///< 子项矩形（父坐标系）
    float   childSize = kChildSize;                        ///< 子项绘制的方形边长
};

/// 场景：一棵"宿主 →（面板 →（内层面板 →））子项"的控件树。
struct Scenario {
    XgWidget      host = XG_HANDLE_NULL;   ///< 宿主（绘制树的根）
    XgWidget      panel = XG_HANDLE_NULL;  ///< 外层面板
    XgWidget      inner = XG_HANDLE_NULL;  ///< 内层面板
    XgWidget      child = XG_HANDLE_NULL;  ///< 子项
    XgArena*      arena = nullptr;         ///< 画刷 + 接收器的归属
    XgPaintSink*  sink = nullptr;          ///< 绘制命令接收器
    XgBrush*      brush = nullptr;         ///< 子项画刷
    ChildPaintArgs args = {};              ///< 子项绘制参数
    bool          useReentry = false;      ///< 子项是否用"重入"绘制回调
    ReentryProbe  probe = {};              ///< 重入探针（useReentry 时有效）
};

/// 装载一张应用样式表（`Panel { padding: Npx; }`）⇒ 面板的内容区被内缩。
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

/// 搭建场景（按参数装配几何与裁剪开关）。
XgStatus buildScenario(const Geometry& geo, Scenario* out) {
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
    out->args.size = geo.childSize;

    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &out->host);
    if (st != XG_OK) {
        return st;
    }
    XgWidget parent = out->host;
    if (geo.hasPanel) {
        st = XgWidget_Create(XG_WIDGET_KIND_PANEL, out->host, &out->panel);
        if (st != XG_OK) {
            return st;
        }
        parent = out->panel;
    }
    if (geo.hasInner) {
        st = XgWidget_Create(XG_WIDGET_KIND_PANEL, parent, &out->inner);
        if (st != XG_OK) {
            return st;
        }
        parent = out->inner;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_LABEL, parent, &out->child);
    if (st != XG_OK) {
        return st;
    }
    if (out->useReentry) {
        out->probe.brush = out->brush;
        out->probe.size = geo.childSize;
        out->probe.root = out->host;
        out->probe.sink = out->sink;
        st = XgWidget_SetPaintHandler(out->child, onReentrantPaint, &out->probe);
    } else {
        st = XgWidget_SetPaintHandler(out->child, onChildPaint, &out->args);
    }
    if (st != XG_OK) {
        return st;
    }

    st = XgWidgetCore_Arrange(out->host, &geo.host);
    if (st != XG_OK) {
        return st;
    }
    if (geo.hasPanel) {
        st = XgWidgetCore_Arrange(out->panel, &geo.panel);
        if (st != XG_OK) {
            return st;
        }
        st = XgPanel_SetClipChildren(out->panel, geo.panelClips);
        if (st != XG_OK) {
            return st;
        }
    }
    if (geo.hasInner) {
        st = XgWidgetCore_Arrange(out->inner, &geo.inner);
        if (st != XG_OK) {
            return st;
        }
        st = XgPanel_SetClipChildren(out->inner, geo.innerClips);
        if (st != XG_OK) {
            return st;
        }
    }
    return XgWidgetCore_Arrange(out->child, &geo.child);
}

/// 拆场景（控件先拆 ⇒ 画刷随 arena 释放）。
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

/* ── 渲染与取样 ───────────────────────────────────────────────────────────── */

/// 一次"画树 → 冻结 → 光栅"的结果（命令流里关心的量已**拷出**）。
struct Painted {
    bool     hasFillRect = false;   ///< 是否录到过 FILL_RECT
    XgRectI  fillRect = {{0, 0}, {0, 0}};  ///< 第一条 FILL_RECT 的矩形（设备空间）
    bool     hasLayer = false;      ///< 是否录到过 PUSH_LAYER
    XgRectI  layerBounds = {{0, 0}, {0, 0}};  ///< 第一条 PUSH_LAYER 的包围盒（设备空间）
    uint32_t commandCount = 0;      ///< 命令总数
    std::vector<uint8_t> pixels;    ///< RGBA8 像素（行优先）
    int32_t  width = 0;             ///< 画布宽
    int32_t  height = 0;            ///< 画布高
    int64_t  childPixels = 0;       ///< 命中子项颜色的像素数
};

/// 两通道之差是否在容差内。
bool channelNear(uint8_t actual, uint8_t expected) {
    const int32_t d = static_cast<int32_t>(actual) - static_cast<int32_t>(expected);
    return (d <= kChannelTolerance) && (d >= -kChannelTolerance);
}

/// 该像素是否是子项色。
bool pixelIsChild(const Painted& frame, int32_t x, int32_t y) {
    if (x < 0 || y < 0 || x >= frame.width || y >= frame.height) {
        return false;
    }
    const size_t idx =
        (static_cast<size_t>(y) * static_cast<size_t>(frame.width) + static_cast<size_t>(x)) * 4u;
    return channelNear(frame.pixels[idx + 0], kChildR) &&
           channelNear(frame.pixels[idx + 1], kChildG) &&
           channelNear(frame.pixels[idx + 2], kChildB);
}

/// 画一次控件树并光栅成像素（命令流里关心的量一并拷出）。
///
/// @param[in]  scenario 场景（提供接收器与控件树）。
/// @param[in]  scale    设备缩放（分数缩放用例用）。
/// @param[out] out      渲染结果。
/// @return 全流程状态。
XgStatus renderScenario(Scenario* scenario, float scale, Painted* out) {
    if (scenario == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t width = static_cast<int32_t>(kHostSize * scale);
    const int32_t height = static_cast<int32_t>(kHostSize * scale);
    out->pixels.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0u);
    out->width = width;
    out->height = height;
    out->childPixels = 0;

    /* 白盒入口：公共面的 `XgWidget_PaintTree` 把 scale 固定为 1 ⇒ 分数缩放
     * 用例必须直接驱动层内入口（它与公共入口**逐条同源**，只是 scale 不同）。 */
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = scenario->sink;
    ctx.scale = scale;
    ctx.deviceScale = scale;
    const XgRectI viewport = XgRectI_Make(0, 0, width, height);
    XgRectF viewportF;
    (void)XgRectI_ToRectF(&viewport, &viewportF);
    ctx.clip = &viewportF;

    XgStatus st = XgWidgetCore_PaintTree(scenario->host, &ctx);
    if (st != XG_OK) {
        return st;
    }
    XgPaintCmdStream stream;
    memset(&stream, 0, sizeof(stream));
    st = XgPaintSink_Freeze(scenario->sink, &stream);
    if (st != XG_OK) {
        return st;
    }
    out->commandCount = stream.count;
    for (uint32_t i = 0u; i < stream.count; ++i) {
        const XgPaintCmd& cmd = stream.cmds[i];
        if (cmd.type == XG_PAINT_CMD_FILL_RECT && !out->hasFillRect) {
            out->hasFillRect = true;
            out->fillRect = cmd.payload.fillRect.rect;
        }
        if (cmd.type == XG_PAINT_CMD_PUSH_LAYER && !out->hasLayer) {
            out->hasLayer = true;
            out->layerBounds = cmd.payload.layer.bounds;
        }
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

/// 矩形是否逐字段相等（设备空间）。
bool rectEq(const XgRectI& a, const XgRectI& b) {
    return a.origin.x == b.origin.x && a.origin.y == b.origin.y &&
           a.size.width == b.size.width && a.size.height == b.size.height;
}

}  // namespace

/* ── 用例 1：子控件带非零偏移 ⇒ 被画在树空间的正确位置 ───────────────────── */

XG_TEST(TreeSpace, ChildAtNonZeroOffsetIsPaintedAtItsTreePosition) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installPaddingStyle(kPadding, &styleArena), XG_OK);

    /* 场景 A：子项的 bounds 原点 = (60,40)（**父坐标系**）⇒ 树空间位置
     * = (60,40)。 */
    Geometry geoA;
    geoA.child = XgRectF_Make(kChildOffsetX, kChildOffsetY, kSmallChildSize, kSmallChildSize);
    geoA.childSize = kSmallChildSize;
    Scenario scenarioA;
    CHECK_EQ(buildScenario(geoA, &scenarioA), XG_OK);
    Painted frameA;
    CHECK_EQ(renderScenario(&scenarioA, 1.0f, &frameA), XG_OK);

    /* ① 命令流层：子项的矩形落在**树空间**的位置（不是画布原点）。 */
    CHECK(frameA.hasFillRect);
    CHECK_EQ(frameA.fillRect.origin.x, static_cast<int64_t>(kChildOffsetX));
    CHECK_EQ(frameA.fillRect.origin.y, static_cast<int64_t>(kChildOffsetY));
    CHECK_EQ(frameA.fillRect.size.width, static_cast<int64_t>(kSmallChildSize));
    CHECK_EQ(frameA.fillRect.size.height, static_cast<int64_t>(kSmallChildSize));

    /* ② 像素层：子项色落在 (60,40)-(99,79)；画布原点**不是**子项色。 */
    CHECK(pixelIsChild(frameA, 60, 40));
    CHECK(pixelIsChild(frameA, 99, 79));
    CHECK(!pixelIsChild(frameA, 59, 40));
    CHECK(!pixelIsChild(frameA, 60, 39));
    CHECK(!pixelIsChild(frameA, 0, 0));
    CHECK(!pixelIsChild(frameA, 100, 40));
    /* 子项色恰好铺满 40×40 ⇒ 既没漏画也没画多。 */
    CHECK_EQ(frameA.childPixels,
             static_cast<int64_t>(kSmallChildSize) * static_cast<int64_t>(kSmallChildSize));

    /* ③ 对照组：同一棵树，只把子项的 bounds 原点改成 (0,0) ⇒ 命令流**必须
     * 不同** ⇒ 证明引擎对"父子偏移"有反应（否则两条路径同形 ⇒ 断言恒绿）。 */
    Geometry geoB = geoA;
    geoB.child = XgRectF_Make(0.0f, 0.0f, kSmallChildSize, kSmallChildSize);
    Scenario scenarioB;
    CHECK_EQ(buildScenario(geoB, &scenarioB), XG_OK);
    Painted frameB;
    CHECK_EQ(renderScenario(&scenarioB, 1.0f, &frameB), XG_OK);
    CHECK(frameB.hasFillRect);
    CHECK_EQ(frameB.fillRect.origin.x, 0);
    CHECK_EQ(frameB.fillRect.origin.y, 0);
    CHECK(!rectEq(frameA.fillRect, frameB.fillRect));

    teardownScenario(&scenarioB);
    teardownScenario(&scenarioA);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 用例 2：面板裁剪按**绝对空间**生效 ──────────────────────────────────── */

XG_TEST(TreeSpace, PanelClipIsAppliedInAbsoluteSpace) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installPaddingStyle(kPadding, &styleArena), XG_OK);

    /* 宿主(0,0,200×200) → 面板(bounds=(60,40) 100×100，裁剪，padding 8)
     * → 子项(bounds=(0,0) 150×150，越界)。 */
    Geometry geo;
    geo.hasPanel = true;
    geo.panelClips = true;
    geo.panel = XgRectF_Make(kChildOffsetX, kChildOffsetY, kPanelSize, kPanelSize);
    Scenario scenario;
    CHECK_EQ(buildScenario(geo, &scenario), XG_OK);
    Painted frame;
    CHECK_EQ(renderScenario(&scenario, 1.0f, &frame), XG_OK);

    /* ① 命令流层：子项的矩形落在树空间 (60,40)（面板原点）。 */
    CHECK(frame.hasFillRect);
    CHECK_EQ(frame.fillRect.origin.x, static_cast<int64_t>(kChildOffsetX));
    CHECK_EQ(frame.fillRect.origin.y, static_cast<int64_t>(kChildOffsetY));

    /* ② 命令流层：裁剪层包围盒是**绝对**矩形 —— 面板内容区 = 面板原点 +
     * padding = (68,48) 起 84×84（**不是**面板局部空间的 (8,8)）。 */
    CHECK(frame.hasLayer);
    CHECK_EQ(frame.layerBounds.origin.x, static_cast<int64_t>(kChildOffsetX + kPadding));
    CHECK_EQ(frame.layerBounds.origin.y, static_cast<int64_t>(kChildOffsetY + kPadding));
    CHECK_EQ(frame.layerBounds.size.width, static_cast<int64_t>(kPanelSize - 2.0f * kPadding));
    CHECK_EQ(frame.layerBounds.size.height, static_cast<int64_t>(kPanelSize - 2.0f * kPadding));

    /* ③ 像素层：子项色只出现在绝对矩形 (68,48)-(151,131) 内。 */
    CHECK(pixelIsChild(frame, 68, 48));
    CHECK(pixelIsChild(frame, 151, 131));
    CHECK(!pixelIsChild(frame, 67, 48));
    CHECK(!pixelIsChild(frame, 68, 47));
    CHECK(!pixelIsChild(frame, 60, 40));  /* 面板原点：不在内容区里 */
    CHECK(!pixelIsChild(frame, 152, 48));
    CHECK(!pixelIsChild(frame, 149, 149));
    /* 子项色恰好铺满内容区（84×84）⇒ 裁剪范围精确、无溢出无空洞。 */
    CHECK_EQ(frame.childPixels,
             static_cast<int64_t>(kPanelSize - 2.0f * kPadding) *
                 static_cast<int64_t>(kPanelSize - 2.0f * kPadding));

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 用例 3：子项自身带偏移时，裁剪仍按绝对空间 ──────────────────────────── */

XG_TEST(TreeSpace, ClippedChildKeepsAbsoluteClipWhenItHasItsOwnOffset) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installPaddingStyle(kPadding, &styleArena), XG_OK);

    /* 同上，但子项的 bounds 原点 = (10,10)（父坐标系）⇒ 子项的树空间位置 =
     * (70,50)。 */
    Geometry geo;
    geo.hasPanel = true;
    geo.panelClips = true;
    geo.panel = XgRectF_Make(kChildOffsetX, kChildOffsetY, kPanelSize, kPanelSize);
    geo.child = XgRectF_Make(10.0f, 10.0f, kChildSize, kChildSize);
    Scenario scenario;
    CHECK_EQ(buildScenario(geo, &scenario), XG_OK);
    Painted frame;
    CHECK_EQ(renderScenario(&scenario, 1.0f, &frame), XG_OK);

    /* ① 子项的矩形落在树空间 (70,50)（面板原点 + 子项自身原点）。 */
    CHECK(frame.hasFillRect);
    CHECK_EQ(frame.fillRect.origin.x, static_cast<int64_t>(kChildOffsetX + 10.0f));
    CHECK_EQ(frame.fillRect.origin.y, static_cast<int64_t>(kChildOffsetY + 10.0f));

    /* ② 裁剪层包围盒仍是面板内容区的**绝对**矩形 (68,48,84×84)。 */
    CHECK(frame.hasLayer);
    CHECK_EQ(frame.layerBounds.origin.x, static_cast<int64_t>(kChildOffsetX + kPadding));
    CHECK_EQ(frame.layerBounds.origin.y, static_cast<int64_t>(kChildOffsetY + kPadding));
    CHECK_EQ(frame.layerBounds.size.width, static_cast<int64_t>(kPanelSize - 2.0f * kPadding));
    CHECK_EQ(frame.layerBounds.size.height, static_cast<int64_t>(kPanelSize - 2.0f * kPadding));

    /* ③ 像素层：子项色被裁在 (70,50)-(151,131) ∩ 内容区 ⇒ 82×82。 */
    CHECK(pixelIsChild(frame, 70, 50));
    CHECK(pixelIsChild(frame, 151, 50));
    CHECK(!pixelIsChild(frame, 69, 50));
    CHECK(!pixelIsChild(frame, 70, 49));
    CHECK(!pixelIsChild(frame, 152, 50));
    CHECK_EQ(frame.childPixels, static_cast<int64_t>(82) * static_cast<int64_t>(82));

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 用例 4：嵌套裁剪「内层不得放开祖先」 ────────────────────────────────── */

XG_TEST(TreeSpace, NestedPanelCannotOpenTheAncestorClip) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installPaddingStyle(kPadding, &styleArena), XG_OK);

    /* 宿主 → 外层面板(60,40 100×100，裁剪) → 内层面板(0,0 150×150，**不裁剪**)
     * → 子项(0,0 150×150)。内层面板比外层面板大 ⇒ 若取并集就会"放开"祖先。 */
    Geometry geo;
    geo.hasPanel = true;
    geo.panelClips = true;
    geo.panel = XgRectF_Make(kChildOffsetX, kChildOffsetY, kPanelSize, kPanelSize);
    geo.hasInner = true;
    geo.innerClips = false;
    geo.inner = XgRectF_Make(0.0f, 0.0f, kChildSize, kChildSize);
    Scenario scenario;
    CHECK_EQ(buildScenario(geo, &scenario), XG_OK);
    Painted frame;
    CHECK_EQ(renderScenario(&scenario, 1.0f, &frame), XG_OK);

    /* 祖先的内容区（绝对）= (68,48) 起 84×84 ⇒ 子项色被裁在里面。 */
    const int64_t expected = static_cast<int64_t>(kPanelSize - 2.0f * kPadding) *
                             static_cast<int64_t>(kPanelSize - 2.0f * kPadding);
    CHECK_EQ(frame.childPixels, expected);
    CHECK(pixelIsChild(frame, 68, 48));
    CHECK(pixelIsChild(frame, 151, 131));
    CHECK(!pixelIsChild(frame, 67, 48));
    CHECK(!pixelIsChild(frame, 68, 47));
    CHECK(!pixelIsChild(frame, 152, 132));

    /* 对照：内层面板**也**裁剪（它的内容区更大）⇒ 结果**逐条相同**
     * ⇒ 内层无论如何都放不大祖先的裁剪。 */
    Geometry geoInner = geo;
    geoInner.innerClips = true;
    Scenario scenarioInner;
    CHECK_EQ(buildScenario(geoInner, &scenarioInner), XG_OK);
    Painted frameInner;
    CHECK_EQ(renderScenario(&scenarioInner, 1.0f, &frameInner), XG_OK);
    CHECK_EQ(frameInner.childPixels, expected);

    teardownScenario(&scenarioInner);
    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 用例 5：分数缩放下的取整行为 ────────────────────────────────────────── */

XG_TEST(TreeSpace, FractionalScaleRoundsTheTreeOffsetConsistently) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installPaddingStyle(kPadding, &styleArena), XG_OK);

    /* 缩放 1.5：子项的树空间位置 (60,40) ⇒ 设备空间 (90,60)；子项的方形
     * 40×40 ⇒ 设备空间 60×60（floor 取原点 / ceil 取远边）。 */
    const float scale = 1.5f;
    Geometry geo;
    geo.child = XgRectF_Make(kChildOffsetX, kChildOffsetY, kSmallChildSize, kSmallChildSize);
    geo.childSize = kSmallChildSize;
    Scenario scenario;
    CHECK_EQ(buildScenario(geo, &scenario), XG_OK);
    Painted frame;
    CHECK_EQ(renderScenario(&scenario, scale, &frame), XG_OK);

    CHECK(frame.hasFillRect);
    CHECK_EQ(frame.fillRect.origin.x, static_cast<int64_t>(90));
    CHECK_EQ(frame.fillRect.origin.y, static_cast<int64_t>(60));
    CHECK_EQ(frame.fillRect.size.width, static_cast<int64_t>(60));
    CHECK_EQ(frame.fillRect.size.height, static_cast<int64_t>(60));

    /* 像素层：子项色落在设备空间 (90,60)-(149,119)。 */
    CHECK(pixelIsChild(frame, 90, 60));
    CHECK(pixelIsChild(frame, 149, 119));
    CHECK(!pixelIsChild(frame, 89, 60));
    CHECK(!pixelIsChild(frame, 90, 59));
    CHECK(!pixelIsChild(frame, 150, 60));
    CHECK_EQ(frame.childPixels, static_cast<int64_t>(60) * static_cast<int64_t>(60));

    teardownScenario(&scenario);

    /* ② 取整口径：树空间偏移 61 × 1.5 = 91.5 ⇒ **向下取整** = 91（与
     * `toDeviceRect` 的原点口径一致：局部原点在 (0,0) 时逐位相同）。 */
    Geometry geoFrac;
    geoFrac.child = XgRectF_Make(61.0f, kChildOffsetY, kSmallChildSize, kSmallChildSize);
    geoFrac.childSize = kSmallChildSize;
    Scenario scenarioFrac;
    CHECK_EQ(buildScenario(geoFrac, &scenarioFrac), XG_OK);
    Painted frameFrac;
    CHECK_EQ(renderScenario(&scenarioFrac, scale, &frameFrac), XG_OK);
    CHECK(frameFrac.hasFillRect);
    CHECK_EQ(frameFrac.fillRect.origin.x, static_cast<int64_t>(91));
    CHECK_EQ(frameFrac.fillRect.origin.y, static_cast<int64_t>(60));
    /* 像素层：子项色从设备空间 x=91 起（**向下取整** ⇒ 不是 92）⇒ 远边 151。 */
    CHECK(pixelIsChild(frameFrac, 91, 60));
    CHECK(pixelIsChild(frameFrac, 150, 60));
    CHECK(!pixelIsChild(frameFrac, 90, 60));
    CHECK(!pixelIsChild(frameFrac, 151, 60));

    teardownScenario(&scenarioFrac);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 用例 6：绘制不改动分配矩形（树的空间合成只影响绘制） ────────────────── */

XG_TEST(TreeSpace, TreeSpaceCompositionDoesNotChangeTheLayoutRects) {
    XgArena* styleArena = nullptr;
    CHECK_EQ(installPaddingStyle(kPadding, &styleArena), XG_OK);

    Geometry geo;
    geo.hasPanel = true;
    geo.panelClips = true;
    geo.panel = XgRectF_Make(kChildOffsetX, kChildOffsetY, kPanelSize, kPanelSize);
    geo.child = XgRectF_Make(10.0f, 10.0f, kChildSize, kChildSize);
    Scenario scenario;
    CHECK_EQ(buildScenario(geo, &scenario), XG_OK);

    XgRectF childBefore = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    XgRectF panelBefore = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgWidget_AskBounds(scenario.child, &childBefore), XG_OK);
    CHECK_EQ(XgWidget_AskBounds(scenario.panel, &panelBefore), XG_OK);

    Painted frame;
    CHECK_EQ(renderScenario(&scenario, 1.0f, &frame), XG_OK);

    /* 绘制后：分配矩形**逐字段不变**（平移与裁剪都只发生在绘制期）。 */
    XgRectF childAfter = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    XgRectF panelAfter = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_EQ(XgWidget_AskBounds(scenario.child, &childAfter), XG_OK);
    CHECK_EQ(XgWidget_AskBounds(scenario.panel, &panelAfter), XG_OK);
    CHECK_EQ(childAfter.origin.x, childBefore.origin.x);
    CHECK_EQ(childAfter.origin.y, childBefore.origin.y);
    CHECK_EQ(childAfter.size.width, childBefore.size.width);
    CHECK_EQ(childAfter.size.height, childBefore.size.height);
    CHECK_EQ(panelAfter.origin.x, panelBefore.origin.x);
    CHECK_EQ(panelAfter.origin.y, panelBefore.origin.y);
    CHECK_EQ(panelAfter.size.width, panelBefore.size.width);
    CHECK_EQ(panelAfter.size.height, panelBefore.size.height);
    /* 且绘制确实发生了（否则上面几条会因"没画"而变绿 ⇒ 本用例失去意义）。 */
    CHECK(frame.hasFillRect);
    CHECK(pixelIsChild(frame, 70, 50));

    teardownScenario(&scenario);
    XgArena_Destroy(styleArena);
    xgui_style::XgI_StyleReset();
}

/* ── 用例 7：绘制期重入被拒（嵌套遍历不得互相踩） ────────────────────────── */

XG_TEST(TreeSpace, ReentrantPaintIsRejectedAndTheOuterPaintSurvives) {
    /* 子项的绘制回调里**再画一次同一棵树**（重入）⇒ 引擎必须明确拒绝。 */
    Geometry geo;
    geo.child = XgRectF_Make(kChildOffsetX, kChildOffsetY, kSmallChildSize, kSmallChildSize);
    geo.childSize = kSmallChildSize;
    Scenario scenario;
    scenario.useReentry = true;
    CHECK_EQ(buildScenario(geo, &scenario), XG_OK);

    Painted frame;
    CHECK_EQ(renderScenario(&scenario, 1.0f, &frame), XG_OK);

    /* ① 重入调用被**明确拒绝**（不是静默画一半）：`XG_WIDGET_BUSY`。 */
    CHECK_EQ(scenario.probe.nestedStatus, XG_WIDGET_BUSY);
    /* ② 拒绝发生在**遍历之前** ⇒ 子项的绘制回调只被调用一次。 */
    CHECK_EQ(scenario.probe.calls, 1);

    /* ③ 外层遍历**没有被截断**：子项照常画在自己的树空间位置、面积完整。 */
    CHECK(frame.hasFillRect);
    CHECK_EQ(frame.fillRect.origin.x, static_cast<int64_t>(kChildOffsetX));
    CHECK_EQ(frame.fillRect.origin.y, static_cast<int64_t>(kChildOffsetY));
    CHECK(pixelIsChild(frame, static_cast<int32_t>(kChildOffsetX),
                       static_cast<int32_t>(kChildOffsetY)));
    CHECK(!pixelIsChild(frame, 0, 0));
    CHECK_EQ(frame.childPixels,
             static_cast<int64_t>(kSmallChildSize) * static_cast<int64_t>(kSmallChildSize));

    /* ④ 对照组：同样的几何、**不发起重入** ⇒ 命令流与像素**逐项相同**
     * ⇒ 重入尝试既没有被放行（命令不翻倍），也没有改变正常绘制。 */
    Scenario plain;
    CHECK_EQ(buildScenario(geo, &plain), XG_OK);
    Painted framePlain;
    CHECK_EQ(renderScenario(&plain, 1.0f, &framePlain), XG_OK);
    CHECK_EQ(frame.commandCount, framePlain.commandCount);
    CHECK(rectEq(frame.fillRect, framePlain.fillRect));
    CHECK_EQ(frame.childPixels, framePlain.childPixels);

    teardownScenario(&plain);
    teardownScenario(&scenario);
}
