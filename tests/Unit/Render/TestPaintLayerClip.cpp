/*==============================================================================
 *  XGUI — 工业 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPaintLayerClip.cpp
 *  模块:   tests（单元测试） / render（L4 渲染与合成）
 *  职责:   合成层包围盒"宽高为 0 = 不限"的公共面契约回归测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **被钉住的公共面契约**（原文引用）：
 *        · include/XGUI/Render/PaintCmd.h:158
 *              XgRectI  bounds;  ///< 层的设备空间包围盒（宽高为 0 表示不限）
 *        · include/XGUI/Render/PaintSink.h:93
 *              @param[in]     bounds 层的设备空间包围盒（宽高为 0 表示不限）。
 *      ⇒ **宽高为 0 的层 = 不施加任何裁剪约束**，其内容必须被正常画出来。
 *      **本文件钉住的历史缺陷**：CPU 光栅曾把 0 宽高当成"空裁剪矩形"⇒
 *      层内容一个像素都画不出来 ⇒ 公共面承诺与实现行为**相反**（任何按公共头
 *      写的调用方都会拿到与承诺相反的结果）。修复后本文件即为防回归的判据。
 *
 *      **判据双向，且负例带同形状正例作对照**：
 *        · 正例：宽高为 0 的层 ⇒ 内容**被画出来**；
 *        · 负例：非空且完全在裁剪区外的层 ⇒ 内容**仍被裁掉**（不得放行）。
 *      只断言"没画"无法证明"画得出来"（恒不画也会让负例通过）⇒ 负例必须在
 *      **同一条命令流**里配一条同入口、同形状、落在层内的绘制作对照。
 *      **嵌套层是本契约最容易出错的地方**："不限"在层栈求交中是**单位元**
 *      （不施加约束），而**不是**"清空裁剪"——否则内层"不限"会**放开**外层
 *      的裁剪（越界像素被画出去）⇒ `FiniteOuterUnlimitedInner` 专门钉这一点。
 *
 *      **判红证据**：在修复前跑本文件，`UnlimitedLayerDrawsContent` 等正例
 *      **必红**（层内容一个像素都画不出来）；在修复后跑，**全绿**。
 *------------------------------------------------------------------------------
 *  依赖:   core/mem、core/status、draw/brush、draw/color、render/cpuraster、
 *          render/damage、render/paintcmd、render/paintsink
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例至少执行一条断言
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（合成层"宽高为 0 = 不限"的契约回归）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/Damage.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"

namespace {

/* ── 目标位图 ──────────────────────────────────────────────────────────────── */

constexpr int32_t kTargetW = 16;
constexpr int32_t kTargetH = 16;
constexpr int32_t kStride = kTargetW * 4;
constexpr int32_t kTailGuard = 64;  ///< 表面末尾哨兵（越界写 ⇒ 必有非零字节）

/// 测试目标位图（栈上固定缓冲 ⇒ 测试自身零分配）。
struct TestTarget {
    uint8_t buffer[kTargetH * kStride + kTailGuard];
    XgPixmap pixmap;
};

/// 初始化目标位图（全透明清零）。
void initTarget(TestTarget* target) {
    memset(target->buffer, 0, sizeof(target->buffer));
    target->pixmap.pixels = target->buffer;
    target->pixmap.width = kTargetW;
    target->pixmap.height = kTargetH;
    target->pixmap.stride = kStride;
    target->pixmap.format = XG_TEXFMT_RGBA8;
}

/// 取像素（预乘 RGBA）。
void pixelAt(const TestTarget* target, int32_t x, int32_t y, uint8_t out[4]) {
    const size_t offset = static_cast<size_t>(y) * static_cast<size_t>(kStride) +
                          static_cast<size_t>(x) * 4u;
    out[0] = target->buffer[offset];
    out[1] = target->buffer[offset + 1u];
    out[2] = target->buffer[offset + 2u];
    out[3] = target->buffer[offset + 3u];
}

/// 取像素的 alpha（"是否被画"的事实源）。
uint8_t alphaAt(const TestTarget* target, int32_t x, int32_t y) {
    uint8_t px[4];
    pixelAt(target, x, y, px);
    return px[3];
}

/// 哨兵区是否仍为全零（越界写 ⇒ 必有非零字节）。
bool guardsIntact(const TestTarget* target) {
    for (size_t i = static_cast<size_t>(kTargetH) * static_cast<size_t>(kStride);
         i < sizeof(target->buffer); ++i) {
        if (target->buffer[i] != 0u) {
            return false;
        }
    }
    return true;
}

/* ── 录制上下文 ────────────────────────────────────────────────────────────── */

/// 录制上下文（arena 承载 sink 与画刷 ⇒ 生命周期同 arena）。
struct Recording {
    XgArena*    arena;
    XgPaintSink* sink;
    XgBrush*    brush;
};

/// 初始化录制上下文（画刷 = 不透明品红 ⇒ 与"未绘制"一眼可辨）。
bool initRecording(Recording* rec) {
    if (XgArena_Create(1024u * 1024u, &rec->arena) != XG_OK) {
        return false;
    }
    if (XgPaintSink_Create(rec->arena, &rec->sink) != XG_OK) {
        return false;
    }
    const XgColor magenta = XgColor_FromRgba(255, 0, 255, 255);
    if (XgBrush_CreateSolid(rec->arena, &magenta, &rec->brush) != XG_OK) {
        return false;
    }
    return true;
}

/// 构造一条填充矩形的命令（画刷为 borrowed 指针，生命周期同 arena）。
XgPaintCmd makeFillRectCmd(int32_t x, int32_t y, int32_t w, int32_t h,
                           const XgBrush* brush) {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect.origin.x = x;
    cmd.payload.fillRect.rect.origin.y = y;
    cmd.payload.fillRect.rect.size.width = w;
    cmd.payload.fillRect.rect.size.height = h;
    cmd.payload.fillRect.brush = brush;
    return cmd;
}

/// 开一层（包围盒 = 设备空间矩形；宽高为 0 即公共面所说的"不限"）。
XgStatus beginLayer(Recording* rec, int32_t x, int32_t y, int32_t w, int32_t h) {
    const XgDamageRect bounds = XgDamage_Make(x, y, w, h);
    return XgPaintSink_BeginLayer(rec->sink, &bounds);
}

/// 冻结并光栅化整条命令流到目标位图。
XgStatus rasterize(Recording* rec, TestTarget* target) {
    XgPaintCmdStream stream;
    if (XgPaintSink_Freeze(rec->sink, &stream) != XG_OK) {
        return XG_BAD_PARAM;
    }
    XgRasterStats stats;
    memset(&stats, 0, sizeof(stats));
    return XgCpuRaster_Rasterize(&stream, &target->pixmap, &stats);
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 *  合成层包围盒的公共面契约（"宽高为 0 = 不限"）
 * ═══════════════════════════════════════════════════════════════════════════ */

/* 正例：宽高为 0 的层 = 不限 ⇒ 层内容**必须被画出来**。
 *
 * ⚠ 这一条在修复前**必红**：旧实现把 0 宽高当"空裁剪矩形"⇒ 层内容一个像素
 *   都画不出来 ⇒ 与公共面承诺**相反**。 */
XG_TEST(PaintLayerClip, UnlimitedLayerDrawsContent) {
    TestTarget target;
    initTarget(&target);
    Recording rec;
    CHECK(initRecording(&rec));

    /* 层包围盒宽高为 0 ⇒ 公共面承诺"不限" ⇒ 不施加任何裁剪约束。 */
    CHECK_EQ(beginLayer(&rec, 0, 0, 0, 0), XG_OK);
    const XgPaintCmd cmd = makeFillRectCmd(2, 2, 4, 4, rec.brush);
    CHECK_EQ(XgPaintSink_Emit(rec.sink, &cmd), XG_OK);
    CHECK_EQ(XgPaintSink_EndLayer(rec.sink), XG_OK);
    CHECK_EQ(rasterize(&rec, &target), XG_OK);

    /* 层内：必须被画出来（alpha = 255）。 */
    CHECK_EQ(alphaAt(&target, 2, 2), 255u);
    CHECK_EQ(alphaAt(&target, 3, 4), 255u);
    CHECK_EQ(alphaAt(&target, 5, 5), 255u);
    /* 颜色也必须是画刷的那个颜色（证明"画出来的正是这条填充命令"）。 */
    uint8_t px[4];
    pixelAt(&target, 2, 2, px);
    CHECK_EQ(px[0], 255u);
    CHECK_EQ(px[1], 0u);
    CHECK_EQ(px[2], 255u);
    /* 填充矩形之外：仍未被写（"不限"≠"到处乱涂"）。 */
    CHECK_EQ(alphaAt(&target, 0, 0), 0u);
    CHECK_EQ(alphaAt(&target, 8, 8), 0u);
    CHECK(guardsIntact(&target));

    XgArena_Destroy(rec.arena);
}

/* 正例的变体：判定"不限"的是**尺寸**，不是原点。
 *
 * ⚠ 旧实现会把 (5,5,0,0) 当成"位于 (5,5) 的空矩形"⇒ 仍然一个像素都不画。 */
XG_TEST(PaintLayerClip, UnlimitedLayerIgnoresOrigin) {
    TestTarget target;
    initTarget(&target);
    Recording rec;
    CHECK(initRecording(&rec));

    /* 原点非零、但宽高为 0 ⇒ 仍是"不限"。 */
    CHECK_EQ(beginLayer(&rec, 5, 5, 0, 0), XG_OK);
    const XgPaintCmd cmd = makeFillRectCmd(0, 0, 2, 2, rec.brush);
    CHECK_EQ(XgPaintSink_Emit(rec.sink, &cmd), XG_OK);
    CHECK_EQ(XgPaintSink_EndLayer(rec.sink), XG_OK);
    CHECK_EQ(rasterize(&rec, &target), XG_OK);

    CHECK_EQ(alphaAt(&target, 0, 0), 255u);
    CHECK_EQ(alphaAt(&target, 1, 1), 255u);
    XgArena_Destroy(rec.arena);
}

/* 负例：非空且**完全在裁剪区外**的层 ⇒ 内容**仍被裁掉**。
 *
 * ⚠ 这一条**双向**：同一条命令流里，配一条"同入口、同形状、落在层内"的
 *   绘制作对照（必须画出来）⇒ 若实现退化成"层永远不裁剪"，对照会红；
 *   若实现退化成"层永远裁掉一切"，本条的负例也会红。 */
XG_TEST(PaintLayerClip, NonEmptyLayerOutsideStillClipped) {
    TestTarget target;
    initTarget(&target);
    Recording rec;
    CHECK(initRecording(&rec));

    /* 负例：层包围盒 (0,0,4,4)，填充矩形 (8,8,4,4) **完全在其外**。 */
    CHECK_EQ(beginLayer(&rec, 0, 0, 4, 4), XG_OK);
    const XgPaintCmd outside = makeFillRectCmd(8, 8, 4, 4, rec.brush);
    CHECK_EQ(XgPaintSink_Emit(rec.sink, &outside), XG_OK);
    CHECK_EQ(XgPaintSink_EndLayer(rec.sink), XG_OK);

    /* 对照：同样入口、同样形状（4×4），但层包围盒 (0,0,16,16) 罩住了它
     * ⇒ 必须画出来。⚠ 位置取 (0,0,4,4) ⇒ 与负例的落点**不重叠**，
     *   两个判据才能各自独立地判红。 */
    CHECK_EQ(beginLayer(&rec, 0, 0, 16, 16), XG_OK);
    const XgPaintCmd inside = makeFillRectCmd(0, 0, 4, 4, rec.brush);
    CHECK_EQ(XgPaintSink_Emit(rec.sink, &inside), XG_OK);
    CHECK_EQ(XgPaintSink_EndLayer(rec.sink), XG_OK);

    CHECK_EQ(rasterize(&rec, &target), XG_OK);

    /* 负例的判据：完全在裁剪区外的像素一个都没画。 */
    CHECK_EQ(alphaAt(&target, 8, 8), 0u);
    CHECK_EQ(alphaAt(&target, 11, 11), 0u);
    /* 对照的判据：层内的同形状绘制画出来了（证明上面的"没画"不是恒不画）。 */
    CHECK_EQ(alphaAt(&target, 0, 0), 255u);
    CHECK_EQ(alphaAt(&target, 3, 3), 255u);
    XgArena_Destroy(rec.arena);
}

/* 嵌套：外层"不限" + 内层有限 ⇒ 内层的有限约束**仍然生效**。 */
XG_TEST(PaintLayerClip, FiniteInnerUnderUnlimitedOuter) {
    TestTarget target;
    initTarget(&target);
    Recording rec;
    CHECK(initRecording(&rec));

    CHECK_EQ(beginLayer(&rec, 0, 0, 0, 0), XG_OK);   /* 外层：不限 */
    CHECK_EQ(beginLayer(&rec, 0, 0, 4, 4), XG_OK);   /* 内层：有限 */
    const XgPaintCmd inside = makeFillRectCmd(0, 0, 4, 4, rec.brush);
    CHECK_EQ(XgPaintSink_Emit(rec.sink, &inside), XG_OK);
    const XgPaintCmd outside = makeFillRectCmd(8, 8, 4, 4, rec.brush);
    CHECK_EQ(XgPaintSink_Emit(rec.sink, &outside), XG_OK);
    CHECK_EQ(XgPaintSink_EndLayer(rec.sink), XG_OK);
    CHECK_EQ(XgPaintSink_EndLayer(rec.sink), XG_OK);

    CHECK_EQ(rasterize(&rec, &target), XG_OK);

    /* 内层范围内：画出来。 */
    CHECK_EQ(alphaAt(&target, 0, 0), 255u);
    CHECK_EQ(alphaAt(&target, 3, 3), 255u);
    /* 内层范围外：被内层裁掉（外层不限**不能**把它放行）。 */
    CHECK_EQ(alphaAt(&target, 8, 8), 0u);
    XgArena_Destroy(rec.arena);
}

/* 嵌套：外层有限 + 内层"不限" ⇒ 外层的裁剪**不得被内层放开**。
 *
 * ⚠ 这是本契约最容易出错的一格："不限"在层栈求交中是**单位元**（不施加
 *   约束），而**不是**"清空裁剪"。若实现把内层"不限"当成"无裁剪"，
 *   (8,8) 会被画出来 ⇒ 本用例**必红**。 */
XG_TEST(PaintLayerClip, FiniteOuterUnlimitedInner) {
    TestTarget target;
    initTarget(&target);
    Recording rec;
    CHECK(initRecording(&rec));

    CHECK_EQ(beginLayer(&rec, 0, 0, 4, 4), XG_OK);   /* 外层：有限 (0,0,4,4) */
    CHECK_EQ(beginLayer(&rec, 0, 0, 0, 0), XG_OK);   /* 内层：不限 */
    const XgPaintCmd inside = makeFillRectCmd(0, 0, 4, 4, rec.brush);
    CHECK_EQ(XgPaintSink_Emit(rec.sink, &inside), XG_OK);
    const XgPaintCmd outside = makeFillRectCmd(8, 8, 4, 4, rec.brush);
    CHECK_EQ(XgPaintSink_Emit(rec.sink, &outside), XG_OK);
    CHECK_EQ(XgPaintSink_EndLayer(rec.sink), XG_OK);
    CHECK_EQ(XgPaintSink_EndLayer(rec.sink), XG_OK);

    CHECK_EQ(rasterize(&rec, &target), XG_OK);

    /* 外层范围内：画出来。 */
    CHECK_EQ(alphaAt(&target, 0, 0), 255u);
    CHECK_EQ(alphaAt(&target, 3, 3), 255u);
    /* 外层范围外：仍被外层裁掉（内层"不限"**不得**放开它）。 */
    CHECK_EQ(alphaAt(&target, 8, 8), 0u);
    XgArena_Destroy(rec.arena);
}

/* 出栈：内层结束后，外层的裁剪**必须恢复**。 */
XG_TEST(PaintLayerClip, PopLayerRestoresOuterClip) {
    TestTarget target;
    initTarget(&target);
    Recording rec;
    CHECK(initRecording(&rec));

    CHECK_EQ(beginLayer(&rec, 0, 0, 8, 8), XG_OK);   /* 外层：(0,0,8,8) */
    const XgPaintCmd control = makeFillRectCmd(0, 0, 2, 2, rec.brush);
    CHECK_EQ(XgPaintSink_Emit(rec.sink, &control), XG_OK);
    CHECK_EQ(beginLayer(&rec, 4, 4, 4, 4), XG_OK);   /* 内层：(4,4,4,4) */
    const XgPaintCmd inInner = makeFillRectCmd(4, 4, 2, 2, rec.brush);
    CHECK_EQ(XgPaintSink_Emit(rec.sink, &inInner), XG_OK);
    const XgPaintCmd outOfInner = makeFillRectCmd(0, 4, 2, 2, rec.brush);
    CHECK_EQ(XgPaintSink_Emit(rec.sink, &outOfInner), XG_OK);
    CHECK_EQ(XgPaintSink_EndLayer(rec.sink), XG_OK);
    /* 内层已出栈 ⇒ 只剩外层 (0,0,8,8) 的约束。 */
    const XgPaintCmd outOfOuter = makeFillRectCmd(8, 0, 2, 2, rec.brush);
    CHECK_EQ(XgPaintSink_Emit(rec.sink, &outOfOuter), XG_OK);
    CHECK_EQ(XgPaintSink_EndLayer(rec.sink), XG_OK);

    CHECK_EQ(rasterize(&rec, &target), XG_OK);

    /* 外层内、内层外：画出来。 */
    CHECK_EQ(alphaAt(&target, 0, 0), 255u);
    /* 内层内：画出来。 */
    CHECK_EQ(alphaAt(&target, 4, 4), 255u);
    /* 外层内但内层外：被内层裁掉。 */
    CHECK_EQ(alphaAt(&target, 0, 4), 0u);
    /* 外层外：出栈后仍被外层裁掉。 */
    CHECK_EQ(alphaAt(&target, 8, 0), 0u);
    XgArena_Destroy(rec.arena);
}
