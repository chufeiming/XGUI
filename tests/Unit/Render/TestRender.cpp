/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestRender.cpp
 *  模块:   tests（单元测试） / render（L4 渲染与合成）
 *  职责:   L4 渲染层的单元测试（命令流、光栅、场景图、渲染图、图集、后端）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **断言的是"已知像素值"，不是"看起来对"**：光栅的每个用例都给出**具体
 *      的期望字节**（如 45° 对角线在像素 (4,3) 上的覆盖率恒为 128），使
 *      "抗锯齿实现改了"这类回归**必然**变红，而不是靠人眼看图。
 *      **确定性的验证方式**：同一命令流光栅两次，逐字节比较两个目标位图；
 *      命令流本身也逐字节比较（录制 → 冻结 → 重录 → 冻结，两份命令数组
 *      必须完全相同）。
 *
 *      **白盒测试**：本文件直接引用 Render 层的 Internal 私有头
 *      （Render/Internal/Rasterizer.h）——**仅测试目标可见**，公共头与库
 *      目标永不可见（tests/CMakeLists.txt 的白盒 include 约定）。
 *
 *      **不依赖 L2 Draw 的真实实现**：Draw 层当前仍是骨架期桩，故涉及
 *      画刷/路径的用例走**内部填充源**（XgRasterPaint / XgRasterPathView），
 *      从而让本层的正确性验证不被其它层的进度阻塞；公共路径的端到端用例
 *      只用"空画刷 = 默认实色"这一条不依赖 Draw 的通道。
 *------------------------------------------------------------------------------
 *  依赖:   core/mem、core/status、draw/blend、draw/image、render（全部，含内部头）
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例至少执行一条断言
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L4 渲染层真实实现）
 *      2026-10-20  rev2  补"行前导空隙"回归用例（填充/描边各一）
 *      2026-10-23  rev3  补 **B2-2 `XgPaintSink_AskArena` 的行为用例**
 *                      （批次 2 公共面冻结）：问回来的必须是**该接收端自己的**
 *                      分配器；参数非法时**不得**写出参。
 *      2026-10-23  rev4  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Render/Internal/Rasterizer.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Blend.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Render/Backend.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/Damage.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Render/RenderGraph.h"
#include "XGUI/Render/SceneGraph.h"
#include "XGUI/Render/TextCache.h"

namespace {

/// 测试目标位图尺寸（像素）。
constexpr int32_t kTargetW = 16;
constexpr int32_t kTargetH = 16;
constexpr int32_t kTargetStride = kTargetW * 4;

/// 测试目标位图（栈上固定缓冲 ⇒ 测试自身零分配）。
struct TestTarget {
    uint8_t buffer[kTargetH * kTargetStride];
    XgPixmap pixmap;
};

/// 初始化目标位图（全透明清零）。
void initTarget(TestTarget* target) {
    memset(target->buffer, 0, sizeof(target->buffer));
    target->pixmap.pixels = target->buffer;
    target->pixmap.width = kTargetW;
    target->pixmap.height = kTargetH;
    target->pixmap.stride = kTargetStride;
    target->pixmap.format = XG_TEXFMT_RGBA8;
}

/// 取像素（预乘 RGBA）。
XgRasterColor pixelAt(const TestTarget* target, int32_t x, int32_t y) {
    XgRasterColor color;
    color.r = 0u;
    color.g = 0u;
    color.b = 0u;
    color.a = 0u;
    const size_t offset = static_cast<size_t>(y) * static_cast<size_t>(target->pixmap.stride) +
                          static_cast<size_t>(x) * 4u;
    color.r = target->buffer[offset];
    color.g = target->buffer[offset + 1];
    color.b = target->buffer[offset + 2];
    color.a = target->buffer[offset + 3];
    return color;
}

/// 构造实色填充源（预乘）。
XgRasterPaint solidPaint(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    XgRasterPaint paint;
    memset(&paint, 0, sizeof(paint));
    paint.color.r = r;
    paint.color.g = g;
    paint.color.b = b;
    paint.color.a = a;
    paint.gradient = nullptr;
    return paint;
}

/// 构造一条填充矩形的命令（空画刷 = 默认实色）。
XgPaintCmd makeFillRectCmd(int32_t x, int32_t y, int32_t w, int32_t h) {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect.origin.x = x;
    cmd.payload.fillRect.rect.origin.y = y;
    cmd.payload.fillRect.rect.size.width = w;
    cmd.payload.fillRect.rect.size.height = h;
    cmd.payload.fillRect.brush = nullptr;
    return cmd;
}

/// 构造一个越界的枚举值（**运行期**转换：常量越界的转换在 C++ 里是未定义
/// 的，编译器会直接判红，故用运行期值绕过——测试要的是"越界被拒绝"）。
int32_t outOfRangeValue() {
    int32_t value = 99;
    return value;
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 *  脏区（Damage）
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(Render, DamageMakeNormalizes) {
    const XgDamageRect r = XgDamage_Make(3, 4, -5, -6);
    CHECK_EQ(r.x, 3);
    CHECK_EQ(r.y, 4);
    CHECK_EQ(r.w, 0);
    CHECK_EQ(r.h, 0);
    CHECK(XgDamage_IsEmpty(&r));
}

XG_TEST(Render, DamageUnionKnown) {
    XgDamageRect a = XgDamage_Make(0, 0, 10, 10);
    XgDamageRect b = XgDamage_Make(20, 20, 5, 5);
    XgDamageRect out;
    CHECK_EQ(XgDamage_Union(&a, &b, &out), XG_OK);
    CHECK_EQ(out.x, 0);
    CHECK_EQ(out.y, 0);
    CHECK_EQ(out.w, 25);
    CHECK_EQ(out.h, 25);
}

XG_TEST(Render, DamageIntersectKnown) {
    XgDamageRect a = XgDamage_Make(0, 0, 10, 10);
    XgDamageRect b = XgDamage_Make(5, 5, 10, 10);
    XgDamageRect out;
    CHECK_EQ(XgDamage_Intersect(&a, &b, &out), XG_OK);
    CHECK_EQ(out.x, 5);
    CHECK_EQ(out.y, 5);
    CHECK_EQ(out.w, 5);
    CHECK_EQ(out.h, 5);
    /* 无交集是正常结果（不是错误）：写入空矩形。 */
    XgDamageRect c = XgDamage_Make(100, 100, 4, 4);
    CHECK_EQ(XgDamage_Intersect(&a, &c, &out), XG_OK);
    CHECK(XgDamage_IsEmpty(&out));
}

XG_TEST(Render, DamageInflateKnown) {
    XgDamageRect a = XgDamage_Make(10, 10, 4, 4);
    XgDamageRect out;
    CHECK_EQ(XgDamage_Inflate(&a, 1, 2, &out), XG_OK);
    CHECK_EQ(out.x, 9);
    CHECK_EQ(out.y, 8);
    CHECK_EQ(out.w, 6);
    CHECK_EQ(out.h, 8);
}

XG_TEST(Render, DamageMergeOverlapping) {
    XgDamageRect input[2];
    input[0] = XgDamage_Make(0, 0, 10, 10);
    input[1] = XgDamage_Make(5, 5, 10, 10);
    XgDamageRect out[4];
    uint32_t count = 0u;
    CHECK_EQ(XgDamage_Merge(input, 2u, XG_DAMAGE_MERGE_STRICT, out, 4u, &count), XG_OK);
    CHECK_EQ(count, 1u);
    CHECK_EQ(out[0].x, 0);
    CHECK_EQ(out[0].y, 0);
    CHECK_EQ(out[0].w, 15);
    CHECK_EQ(out[0].h, 15);
}

XG_TEST(Render, DamageMergeKeepsGap) {
    XgDamageRect input[2];
    input[0] = XgDamage_Make(0, 0, 10, 10);
    input[1] = XgDamage_Make(20, 20, 5, 5);
    XgDamageRect out[4];
    uint32_t count = 0u;
    CHECK_EQ(XgDamage_Merge(input, 2u, XG_DAMAGE_MERGE_STRICT, out, 4u, &count), XG_OK);
    CHECK_EQ(count, 2u);
}

XG_TEST(Render, DamageMergeFusesToBbox) {
    /* 20 个分散的小脏区 ⇒ 超过熔断阈值 ⇒ 退化为整体包围盒（07 篇 §8.1）。 */
    XgDamageRect input[20];
    for (uint32_t i = 0u; i < 20u; ++i) {
        input[i] = XgDamage_Make(static_cast<int32_t>(i) * 40, 0, 4, 4);
    }
    XgDamageRect out[4];
    uint32_t count = 0u;
    CHECK_EQ(XgDamage_Merge(input, 20u, XG_DAMAGE_MERGE_STRICT, out, 4u, &count), XG_OK);
    CHECK_EQ(count, 1u);
    CHECK_EQ(out[0].x, 0);
    CHECK_EQ(out[0].w, 19u * 40u + 4u);
}

XG_TEST(Render, DamageMergeBboxStrategy) {
    XgDamageRect input[2];
    input[0] = XgDamage_Make(0, 0, 10, 10);
    input[1] = XgDamage_Make(20, 20, 5, 5);
    XgDamageRect out[4];
    uint32_t count = 0u;
    CHECK_EQ(XgDamage_Merge(input, 2u, XG_DAMAGE_MERGE_BBOX, out, 4u, &count), XG_OK);
    CHECK_EQ(count, 1u);
    CHECK_EQ(out[0].w, 25);
    CHECK_EQ(out[0].h, 25);
}

XG_TEST(Render, DamageMergeOverflowReportsNeed) {
    XgDamageRect input[3];
    input[0] = XgDamage_Make(0, 0, 4, 4);
    input[1] = XgDamage_Make(20, 0, 4, 4);
    input[2] = XgDamage_Make(40, 0, 4, 4);
    XgDamageRect out[1];
    uint32_t count = 0u;
    CHECK_EQ(XgDamage_Merge(input, 3u, XG_DAMAGE_MERGE_STRICT, out, 1u, &count), XG_OVERFLOW);
    CHECK_EQ(count, 3u);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  命令流（PaintCmd / PaintSink）
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(Render, PaintCmdTextKnown) {
    CHECK(strcmp(XgPaintCmd_Text(XG_PAINT_CMD_FILL_RECT), "FillRect") == 0);
    CHECK(strcmp(XgPaintCmd_Text(XG_PAINT_CMD_PUSH_LAYER), "PushLayer") == 0);
    /* 越界返回哨兵串（是字面量、恒非 NULL）。 */
    const char* unknown = XgPaintCmd_Text(static_cast<XgPaintCmdType>(0x00FF));
    CHECK(unknown != nullptr);
    CHECK(strcmp(unknown, "Unknown") == 0);
}

XG_TEST(Render, PaintSinkRecordsAndFreezes) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(64u * 1024u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);

    XgPaintCmd cmd = makeFillRectCmd(1, 2, 3, 4);
    CHECK_EQ(XgPaintSink_Emit(sink, &cmd), XG_OK);
    XgPaintState state;
    memset(&state, 0, sizeof(state));
    state.opacity = 1.0f;
    CHECK_EQ(XgPaintSink_PushState(sink, &state), XG_OK);
    CHECK_EQ(XgPaintSink_PopState(sink), XG_OK);

    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    CHECK_EQ(count, 3u);

    XgPaintCmdStream stream;
    CHECK_EQ(XgPaintSink_Freeze(sink, &stream), XG_OK);
    CHECK_EQ(stream.count, 3u);
    CHECK(stream.cmds != nullptr);

    XgPaintCmd got;
    CHECK_EQ(XgPaintCmdStream_Ask(&stream, 0u, &got), XG_OK);
    CHECK_EQ(got.type, XG_PAINT_CMD_FILL_RECT);
    CHECK_EQ(got.payload.fillRect.rect.origin.x, 1);
    CHECK_EQ(got.payload.fillRect.rect.size.height, 4);
    CHECK_EQ(XgPaintCmdStream_Ask(&stream, 3u, &got), XG_RANGE);
    XgArena_Destroy(arena);
}

XG_TEST(Render, PaintSinkRejectsBadStateBalance) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(64u * 1024u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);
    /* 状态栈为空时弹状态 ⇒ XG_RANGE（绝不让"弹出不存在的状态"变成未初始化读）。 */
    CHECK_EQ(XgPaintSink_PopState(sink), XG_RANGE);
    /* 无已开启的层时结束层 ⇒ XG_RANGE。 */
    CHECK_EQ(XgPaintSink_EndLayer(sink), XG_RANGE);
    XgArena_Destroy(arena);
}

XG_TEST(Render, PaintSinkAskArenaReturnsOwningArena) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(64u * 1024u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);

    /* 正例：问回来的必须是**这个接收端自己的**分配器（批次 2 B2-2）——
     * 资源落到命令流所属的 arena ⇒ 寿命自动对齐（否则跨命令流存活期的
     * 路径/字形资源会挂在别的分配器上）。 */
    XgArena* asked = nullptr;
    CHECK_EQ(XgPaintSink_AskArena(sink, &asked), XG_OK);
    CHECK(asked == arena);
    /* 重复问 ⇒ 同一个指针（不是每次现造一个）。 */
    XgArena* askedAgain = nullptr;
    CHECK_EQ(XgPaintSink_AskArena(sink, &askedAgain), XG_OK);
    CHECK(askedAgain == asked);

    /* 负例 1：接收端为空 ⇒ 参数非法。 */
    CHECK_EQ(XgPaintSink_AskArena(nullptr, &asked), XG_BAD_PARAM);
    /* 负例 2：出参为空 ⇒ 参数非法。 */
    CHECK_EQ(XgPaintSink_AskArena(sink, nullptr), XG_BAD_PARAM);
    /* 负例 3：参数非法时**不得**写出参（否则调用方会拿到半初始化指针）。 */
    XgArena* sentinel = reinterpret_cast<XgArena*>(static_cast<uintptr_t>(0x1));
    XgArena* untouched = sentinel;
    CHECK_EQ(XgPaintSink_AskArena(nullptr, &untouched), XG_BAD_PARAM);
    CHECK(untouched == sentinel);

    XgArena_Destroy(arena);
}

XG_TEST(Render, PaintSinkFrozenIsReadOnly) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(64u * 1024u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);
    XgPaintCmd cmd = makeFillRectCmd(0, 0, 2, 2);
    CHECK_EQ(XgPaintSink_Emit(sink, &cmd), XG_OK);
    XgPaintCmdStream stream;
    CHECK_EQ(XgPaintSink_Freeze(sink, &stream), XG_OK);
    /* 冻结后不可再提交命令（宁可明确拒绝，也不产生"半冻结"状态）。 */
    CHECK_EQ(XgPaintSink_Emit(sink, &cmd), XG_READONLY);
    /* Reset 后重新变为可写。 */
    CHECK_EQ(XgPaintSink_Reset(sink), XG_OK);
    CHECK_EQ(XgPaintSink_Emit(sink, &cmd), XG_OK);
    XgArena_Destroy(arena);
}

XG_TEST(Render, PaintSinkLayerLimit) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1024u * 1024u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);
    XgDamageRect bounds = XgDamage_Make(0, 0, 10, 10);
    for (uint32_t i = 0u; i < XG_PAINT_MAX_LAYERS; ++i) {
        CHECK_EQ(XgPaintSink_BeginLayer(sink, &bounds), XG_OK);
    }
    /* 超过层数上限 ⇒ XG_RENDER_COMMAND_LIMIT。 */
    CHECK_EQ(XgPaintSink_BeginLayer(sink, &bounds), XG_RENDER_COMMAND_LIMIT);
    XgArena_Destroy(arena);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  覆盖缓冲（AlphaRuns）
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(Render, AlphaRunsInitReset) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(64u * 1024u, &arena), XG_OK);
    XgAlphaRuns runs;
    memset(&runs, 0, sizeof(runs));
    CHECK_EQ(XgAlphaRuns_Init(arena, 8u, &runs), XG_OK);
    CHECK_EQ(runs.width, 8u);
    CHECK(runs.runs != nullptr);
    CHECK(runs.alpha != nullptr);
    CHECK_EQ(XgAlphaRuns_Reset(&runs, 8u), XG_OK);
    CHECK_EQ(runs.width, 8u);
    /* 容量在 Init 时确定 ⇒ 不得放大。 */
    CHECK_EQ(XgAlphaRuns_Reset(&runs, 16u), XG_RANGE);
    CHECK_EQ(XgAlphaRuns_Init(arena, 0u, &runs), XG_BAD_PARAM);
    XgArena_Destroy(arena);
}

XG_TEST(Render, CatchOverflowKnown) {
    /* 07 篇 §5.3 明确要求的三个值。 */
    CHECK_EQ(XgRaster_CatchOverflow(256u), 255u);
    CHECK_EQ(XgRaster_CatchOverflow(255u), 255u);
    CHECK_EQ(XgRaster_CatchOverflow(0u), 0u);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  光栅：已知像素值
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(Render, RasterFillRectKnownPixels) {
    TestTarget target;
    initTarget(&target);
    XgRasterScratch scratch;
    CHECK_EQ(XgRasterScratch_Init(&scratch), XG_OK);

    const XgRasterPaint paint = solidPaint(255u, 0u, 0u, 255u);
    const XgRectI rect = XgRectI_Make(2, 2, 4, 4);
    CHECK_EQ(XgRaster_FillRect(&target.pixmap, &rect, &paint, XG_BLEND_SOURCE_OVER,
                               nullptr, &scratch, nullptr), XG_OK);

    XgRasterColor inside = pixelAt(&target, 2, 2);
    CHECK_EQ(inside.r, 255);
    CHECK_EQ(inside.g, 0);
    CHECK_EQ(inside.b, 0);
    CHECK_EQ(inside.a, 255);
    XgRasterColor far = pixelAt(&target, 5, 5);
    CHECK_EQ(far.r, 255);
    CHECK_EQ(far.a, 255);
    XgRasterColor outside = pixelAt(&target, 1, 1);
    CHECK_EQ(outside.r, 0);
    CHECK_EQ(outside.a, 0);
    XgRasterColor outside2 = pixelAt(&target, 6, 6);
    CHECK_EQ(outside2.a, 0);
    XgRasterScratch_Release(&scratch);
}

XG_TEST(Render, RasterPremultipliedBlendKnownPixels) {
    TestTarget target;
    initTarget(&target);
    XgRasterScratch scratch;
    CHECK_EQ(XgRasterScratch_Init(&scratch), XG_OK);

    /* 底：不透明蓝。 */
    const XgRasterPaint blue = solidPaint(0u, 0u, 255u, 255u);
    const XgRectI full = XgRectI_Make(0, 0, kTargetW, kTargetH);
    CHECK_EQ(XgRaster_FillRect(&target.pixmap, &full, &blue, XG_BLEND_SOURCE_OVER,
                               nullptr, &scratch, nullptr), XG_OK);
    /* 源：50% 不透明红（预乘）。 */
    const XgRasterPaint red = solidPaint(128u, 0u, 0u, 128u);
    const XgRectI half = XgRectI_Make(0, 0, 2, 2);
    CHECK_EQ(XgRaster_FillRect(&target.pixmap, &half, &red, XG_BLEND_SOURCE_OVER,
                               nullptr, &scratch, nullptr), XG_OK);

    /* 预乘合成：co = Cs + Cb·(1−as) ⇒ r = 128，b = 255·(127/255) = 127。 */
    XgRasterColor out = pixelAt(&target, 0, 0);
    CHECK_EQ(out.r, 128);
    CHECK_EQ(out.g, 0);
    CHECK_EQ(out.b, 127);
    CHECK_EQ(out.a, 255);
    XgRasterScratch_Release(&scratch);
}

XG_TEST(Render, RasterBlendPixelModes) {
    XgRasterColor src;
    src.r = 255u;
    src.g = 0u;
    src.b = 0u;
    src.a = 255u;
    XgRasterColor dst;
    dst.r = 0u;
    dst.g = 0u;
    dst.b = 255u;
    dst.a = 255u;
    XgRasterColor out;

    /* SOURCE_OVER：不透明源完全覆盖目标。 */
    CHECK_EQ(XgRaster_BlendPixel(XG_BLEND_SOURCE_OVER, src, dst, &out), XG_OK);
    CHECK_EQ(out.r, 255);
    CHECK_EQ(out.b, 0);
    CHECK_EQ(out.a, 255);
    /* DESTINATION：目标不变。 */
    CHECK_EQ(XgRaster_BlendPixel(XG_BLEND_DESTINATION, src, dst, &out), XG_OK);
    CHECK_EQ(out.b, 255);
    /* CLEAR：全透明。 */
    CHECK_EQ(XgRaster_BlendPixel(XG_BLEND_CLEAR, src, dst, &out), XG_OK);
    CHECK_EQ(out.a, 0);
    CHECK_EQ(out.r, 0);
    /* SOURCE：源不变。 */
    CHECK_EQ(XgRaster_BlendPixel(XG_BLEND_SOURCE, src, dst, &out), XG_OK);
    CHECK_EQ(out.r, 255);
    CHECK_EQ(out.b, 0);
    /* 越界模式 ⇒ XG_BAD_PARAM。 */
    CHECK_EQ(XgRaster_BlendPixel(XG_BLEND_COUNT, src, dst, &out), XG_BAD_PARAM);
}

XG_TEST(Render, RasterDiagonalCoverageIsExact) {
    TestTarget target;
    initTarget(&target);
    XgRasterScratch scratch;
    CHECK_EQ(XgRasterScratch_Init(&scratch), XG_OK);

    /* 三角形 (0,0) → (8,0) → (0,8)：斜边是 x+y=8 的 45° 直线。 */
    XgRasterPathBuilder builder;
    CHECK_EQ(XgRasterPathBuilder_Init(&builder, &scratch, 16u), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_MoveTo(&builder, 0.0f, 0.0f), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_LineTo(&builder, 8.0f, 0.0f), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_LineTo(&builder, 0.0f, 8.0f), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_Close(&builder), XG_OK);
    XgRasterPathView view;
    CHECK_EQ(XgRasterPathBuilder_Finish(&builder, &view), XG_OK);

    const XgRasterPaint paint = solidPaint(255u, 255u, 255u, 255u);
    CHECK_EQ(XgRaster_FillPath(&target.pixmap, &view, &paint, XG_BLEND_SOURCE_OVER,
                               nullptr, &scratch, nullptr), XG_OK);

    /* 像素 (4,3) 被 45° 直线精确对半分割 ⇒ 覆盖率 128。
     * 白色是**不透明**色，按覆盖率缩放后是预乘的半透明灰（128,128,128,128）——
     * 直通色还原后仍是白色（预乘不变量 C <= A 成立）。 */
    XgRasterColor half = pixelAt(&target, 4, 3);
    CHECK_EQ(half.r, 128);
    CHECK_EQ(half.a, 128);
    /* 像素 (3,3) 完全在内侧 ⇒ 255。 */
    XgRasterColor inner = pixelAt(&target, 3, 3);
    CHECK_EQ(inner.r, 255);
    /* 像素 (5,3) 完全在外侧 ⇒ 0。 */
    XgRasterColor outer = pixelAt(&target, 5, 3);
    CHECK_EQ(outer.r, 0);
    CHECK_EQ(outer.a, 0);
    XgRasterScratch_Release(&scratch);
}

XG_TEST(Render, RasterRoundedRectCoverage) {
    TestTarget target;
    initTarget(&target);
    XgRasterScratch scratch;
    CHECK_EQ(XgRasterScratch_Init(&scratch), XG_OK);

    XgRasterPathBuilder builder;
    CHECK_EQ(XgRasterPathBuilder_Init(&builder, &scratch, 64u), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_AddRoundedRect(&builder, 0.0f, 0.0f, 16.0f, 16.0f, 4.0f, 4.0f),
             XG_OK);
    XgRasterPathView view;
    CHECK_EQ(XgRasterPathBuilder_Finish(&builder, &view), XG_OK);

    const XgRasterPaint paint = solidPaint(255u, 255u, 255u, 255u);
    CHECK_EQ(XgRaster_FillPath(&target.pixmap, &view, &paint, XG_BLEND_SOURCE_OVER,
                               nullptr, &scratch, nullptr), XG_OK);

    /* 圆心像素：完全覆盖。 */
    XgRasterColor center = pixelAt(&target, 8, 8);
    CHECK_EQ(center.r, 255);
    CHECK_EQ(center.a, 255);
    /* 圆角外侧的像素：完全不覆盖（圆角把 (0,0) 切掉了）。 */
    XgRasterColor corner = pixelAt(&target, 0, 0);
    CHECK_EQ(corner.r, 0);
    CHECK_EQ(corner.a, 0);
    /* 圆弧切过 (1,1)：部分覆盖（0 < 覆盖率 < 255）。 */
    XgRasterColor edge = pixelAt(&target, 1, 1);
    CHECK(edge.r > 0u);
    CHECK(edge.r < 255u);
    /* 圆弧内侧的像素：完全覆盖。 */
    XgRasterColor inner = pixelAt(&target, 2, 2);
    CHECK_EQ(inner.r, 255);
    CHECK_EQ(inner.a, 255);
    XgRasterScratch_Release(&scratch);
}

XG_TEST(Render, RasterStrokeKnownPixels) {
    TestTarget target;
    initTarget(&target);
    XgRasterScratch scratch;
    CHECK_EQ(XgRasterScratch_Init(&scratch), XG_OK);

    /* 水平线段 (2,4) → (6,4)，线宽 2 ⇒ 覆盖 y ∈ [3,5)、x ∈ [2,6)。 */
    XgRasterPathBuilder builder;
    CHECK_EQ(XgRasterPathBuilder_Init(&builder, &scratch, 16u), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_MoveTo(&builder, 2.0f, 4.0f), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_LineTo(&builder, 6.0f, 4.0f), XG_OK);
    XgRasterPathView view;
    CHECK_EQ(XgRasterPathBuilder_Finish(&builder, &view), XG_OK);

    const XgRasterPaint paint = solidPaint(255u, 255u, 255u, 255u);
    CHECK_EQ(XgRaster_StrokePath(&target.pixmap, &view, 2.0f, &paint, XG_BLEND_SOURCE_OVER,
                                 nullptr, &scratch, nullptr), XG_OK);

    /* 线带内部像素：完全覆盖。 */
    XgRasterColor inside = pixelAt(&target, 3, 3);
    CHECK_EQ(inside.r, 255);
    XgRasterColor inside2 = pixelAt(&target, 3, 4);
    CHECK_EQ(inside2.r, 255);
    /* 线带外侧像素：不覆盖。 */
    XgRasterColor above = pixelAt(&target, 3, 2);
    CHECK_EQ(above.r, 0);
    XgRasterColor below = pixelAt(&target, 3, 5);
    CHECK_EQ(below.r, 0);
    /* 平头端帽之外不覆盖（端点外侧一列）。 */
    XgRasterColor cap = pixelAt(&target, 1, 4);
    CHECK_EQ(cap.r, 0);
    XgRasterScratch_Release(&scratch);
}

XG_TEST(Render, RasterFillRowLeadingGap) {
    /* 回归：**行内覆盖不贴着行首**时，覆盖必须落在正确的 X 上。
     *
     * 游程编码存的是 (覆盖长度, 间隙长度) 的**相对量**，**不含行首空隙**——
     * 编码的总和恒等于"本行覆盖范围宽度"（覆盖缓冲不变式）。因此混合循环
     * 必须从**首个覆盖像素**起步；若从 colBegin 起步，整行覆盖会左移
     * 「首个覆盖像素的偏移」，且行尾覆盖被截断。
     *
     * 实测症状（修复前）：圆的填充只剩左缘 4px、三角描边只剩顶端短钩。
     *
     * 形状：直角三角形 (0,0)→(12,0)→(12,12)，斜边为 y=x ⇒ 第 6 行的覆盖
     * 从 x=6 起，而行首 x=0 无覆盖 ⇒ 正是"前导空隙非零"的场景。 */
    TestTarget target;
    initTarget(&target);
    XgRasterScratch scratch;
    CHECK_EQ(XgRasterScratch_Init(&scratch), XG_OK);

    XgRasterPathBuilder builder;
    CHECK_EQ(XgRasterPathBuilder_Init(&builder, &scratch, 16u), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_MoveTo(&builder, 0.0f, 0.0f), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_LineTo(&builder, 12.0f, 0.0f), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_LineTo(&builder, 12.0f, 12.0f), XG_OK);
    XgRasterPathView view;
    CHECK_EQ(XgRasterPathBuilder_Finish(&builder, &view), XG_OK);

    const XgRasterPaint paint = solidPaint(255u, 255u, 255u, 255u);
    CHECK_EQ(XgRaster_FillPath(&target.pixmap, &view, &paint, XG_BLEND_SOURCE_OVER,
                               nullptr, &scratch, nullptr), XG_OK);

    /* 第 6 行的覆盖区间是 x ∈ [6,12)：内部像素完全覆盖。 */
    XgRasterColor inside = pixelAt(&target, 8, 6);
    CHECK_EQ(inside.a, 255);
    XgRasterColor rightEdge = pixelAt(&target, 11, 6);
    CHECK_EQ(rightEdge.a, 255);
    /* 斜边外侧：完全不覆盖。 */
    XgRasterColor outside = pixelAt(&target, 5, 6);
    CHECK_EQ(outside.a, 0);
    /* 行首必须保持空：覆盖**不得**被搬到行首（前导空隙不得丢失）。 */
    XgRasterColor leading = pixelAt(&target, 0, 6);
    CHECK_EQ(leading.a, 0);
    XgRasterScratch_Release(&scratch);
}

XG_TEST(Render, RasterStrokeRowLeadingGap) {
    /* 回归（描边路径）：描边带在不贴行首时也必须落在正确的 X 上。
     * 闭合三角形 (0,0)→(12,0)→(12,12)→闭合，线宽 2 ⇒ 斜边 (12,12)→(0,0) 的
     * 描边带在第 6 行约覆盖 x ∈ [4.6, 8.4]，行首 x=0 无覆盖 ⇒ 触发
     * "前导空隙非零"的路径。
     * ⚠ 必须**闭合**：开路径不描闭合边，斜边就没有描边带。 */
    TestTarget target;
    initTarget(&target);
    XgRasterScratch scratch;
    CHECK_EQ(XgRasterScratch_Init(&scratch), XG_OK);

    XgRasterPathBuilder builder;
    CHECK_EQ(XgRasterPathBuilder_Init(&builder, &scratch, 16u), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_MoveTo(&builder, 0.0f, 0.0f), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_LineTo(&builder, 12.0f, 0.0f), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_LineTo(&builder, 12.0f, 12.0f), XG_OK);
    CHECK_EQ(XgRasterPathBuilder_Close(&builder), XG_OK);
    XgRasterPathView view;
    CHECK_EQ(XgRasterPathBuilder_Finish(&builder, &view), XG_OK);

    const XgRasterPaint paint = solidPaint(255u, 255u, 255u, 255u);
    CHECK_EQ(XgRaster_StrokePath(&target.pixmap, &view, 2.0f, &paint, XG_BLEND_SOURCE_OVER,
                                 nullptr, &scratch, nullptr), XG_OK);

    /* 斜边描边带中心：完全覆盖。 */
    XgRasterColor band = pixelAt(&target, 6, 6);
    CHECK_EQ(band.a, 255);
    /* 远离描边带：完全不覆盖。 */
    XgRasterColor far = pixelAt(&target, 2, 6);
    CHECK_EQ(far.a, 0);
    /* 行首必须保持空。 */
    XgRasterColor leading = pixelAt(&target, 0, 6);
    CHECK_EQ(leading.a, 0);
    XgRasterScratch_Release(&scratch);
}

XG_TEST(Render, RasterGradientKnownColors) {
    /* 线性渐变：从 (0,0) 到 (8,0)，黑 → 白。 */
    const float positions[2] = {0.0f, 1.0f};
    XgRasterColor stops[2];
    stops[0].r = 0u;
    stops[0].g = 0u;
    stops[0].b = 0u;
    stops[0].a = 255u;
    stops[1].r = 255u;
    stops[1].g = 255u;
    stops[1].b = 255u;
    stops[1].a = 255u;
    XgRasterGradient gradient;
    gradient.x0 = 0.0f;
    gradient.y0 = 0.0f;
    gradient.x1 = 8.0f;
    gradient.y1 = 0.0f;
    gradient.stopCount = 2u;
    gradient.stopPos = positions;
    gradient.stopColor = stops;

    XgRasterColor color;
    /* t = 0.5/8 = 0.0625 ⇒ 255×0.0625 = 15.9375 ⇒ 16。 */
    CHECK_EQ(XgRaster_GradientColor(&gradient, 0.5f, 0.0f, &color), XG_OK);
    CHECK_EQ(color.r, 16);
    CHECK_EQ(color.g, 16);
    CHECK_EQ(color.b, 16);
    CHECK_EQ(color.a, 255);
    /* t = 4.5/8 = 0.5625 ⇒ 255×0.5625 = 143.4375 ⇒ 143。 */
    CHECK_EQ(XgRaster_GradientColor(&gradient, 4.5f, 0.0f, &color), XG_OK);
    CHECK_EQ(color.r, 143);
    /* t = 1.0（末端）⇒ 255。 */
    CHECK_EQ(XgRaster_GradientColor(&gradient, 8.0f, 0.0f, &color), XG_OK);
    CHECK_EQ(color.r, 255);
    /* t < 0（PAD 扩展）⇒ 端点色。 */
    CHECK_EQ(XgRaster_GradientColor(&gradient, -4.0f, 0.0f, &color), XG_OK);
    CHECK_EQ(color.r, 0);
}

XG_TEST(Render, RasterClipRectLimitsOutput) {
    TestTarget target;
    initTarget(&target);
    XgRasterScratch scratch;
    CHECK_EQ(XgRasterScratch_Init(&scratch), XG_OK);

    XgClipEntry clip;
    memset(&clip, 0, sizeof(clip));
    clip.kind = XG_CLIP_RECT;
    clip.rect = XgRectI_Make(4, 4, 4, 4);

    const XgRasterPaint paint = solidPaint(255u, 255u, 255u, 255u);
    const XgRectI rect = XgRectI_Make(0, 0, kTargetW, kTargetH);
    CHECK_EQ(XgRaster_FillRect(&target.pixmap, &rect, &paint, XG_BLEND_SOURCE_OVER,
                               &clip, &scratch, nullptr), XG_OK);
    /* 裁剪矩形内：覆盖。 */
    CHECK_EQ(pixelAt(&target, 4, 4).r, 255);
    CHECK_EQ(pixelAt(&target, 7, 7).r, 255);
    /* 裁剪矩形外：不覆盖。 */
    CHECK_EQ(pixelAt(&target, 3, 3).r, 0);
    CHECK_EQ(pixelAt(&target, 8, 8).r, 0);
    XgRasterScratch_Release(&scratch);
}

XG_TEST(Render, RasterCommandStreamReplayIsBitIdentical) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(256u * 1024u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);

    XgPaintCmd cmd = makeFillRectCmd(2, 2, 8, 8);
    CHECK_EQ(XgPaintSink_Emit(sink, &cmd), XG_OK);
    XgPaintState state;
    memset(&state, 0, sizeof(state));
    state.opacity = 1.0f;
    CHECK_EQ(XgPaintSink_PushState(sink, &state), XG_OK);
    XgPaintCmd cmd2 = makeFillRectCmd(4, 4, 4, 4);
    CHECK_EQ(XgPaintSink_Emit(sink, &cmd2), XG_OK);
    CHECK_EQ(XgPaintSink_PopState(sink), XG_OK);

    XgPaintCmdStream first;
    CHECK_EQ(XgPaintSink_Freeze(sink, &first), XG_OK);
    TestTarget targetA;
    initTarget(&targetA);
    XgRasterStats stats;
    CHECK_EQ(XgCpuRaster_Rasterize(&first, &targetA.pixmap, &stats), XG_OK);
    CHECK(stats.blendedPixels > 0);

    /* 重录同一段命令 ⇒ 命令流逐字节相同 ⇒ 光栅结果逐字节相同。 */
    CHECK_EQ(XgPaintSink_Reset(sink), XG_OK);
    CHECK_EQ(XgPaintSink_Emit(sink, &cmd), XG_OK);
    CHECK_EQ(XgPaintSink_PushState(sink, &state), XG_OK);
    CHECK_EQ(XgPaintSink_Emit(sink, &cmd2), XG_OK);
    CHECK_EQ(XgPaintSink_PopState(sink), XG_OK);
    XgPaintCmdStream second;
    CHECK_EQ(XgPaintSink_Freeze(sink, &second), XG_OK);

    CHECK_EQ(first.count, second.count);
    CHECK_EQ(memcmp(first.cmds, second.cmds, sizeof(XgPaintCmd) * first.count), 0);

    TestTarget targetB;
    initTarget(&targetB);
    CHECK_EQ(XgCpuRaster_Rasterize(&second, &targetB.pixmap, nullptr), XG_OK);
    CHECK_EQ(memcmp(targetA.buffer, targetB.buffer, sizeof(targetA.buffer)), 0);

    /* 已知像素值：默认实色 = 不透明黑。 */
    XgRasterColor inside = pixelAt(&targetA, 3, 3);
    CHECK_EQ(inside.r, 0);
    CHECK_EQ(inside.g, 0);
    CHECK_EQ(inside.b, 0);
    CHECK_EQ(inside.a, 255);
    XgRasterColor outside = pixelAt(&targetA, 0, 0);
    CHECK_EQ(outside.a, 0);
    XgArena_Destroy(arena);
}

XG_TEST(Render, RasterIsDeterministicAcrossRuns) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(256u * 1024u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);
    XgPaintCmd cmd = makeFillRectCmd(1, 1, 6, 6);
    CHECK_EQ(XgPaintSink_Emit(sink, &cmd), XG_OK);
    XgPaintCmdStream stream;
    CHECK_EQ(XgPaintSink_Freeze(sink, &stream), XG_OK);

    TestTarget a;
    TestTarget b;
    initTarget(&a);
    initTarget(&b);
    CHECK_EQ(XgCpuRaster_Rasterize(&stream, &a.pixmap, nullptr), XG_OK);
    CHECK_EQ(XgCpuRaster_Rasterize(&stream, &b.pixmap, nullptr), XG_OK);
    CHECK_EQ(memcmp(a.buffer, b.buffer, sizeof(a.buffer)), 0);
    XgArena_Destroy(arena);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  场景图（SceneGraph）
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(Render, SceneGraphClipIntersection) {
    XgHandle graph = XG_HANDLE_NULL;
    CHECK_EQ(XgSceneGraph_Create(&graph), XG_OK);
    XgHandle child = XG_HANDLE_NULL;
    CHECK_EQ(XgSceneGraph_AppendChild(graph, XG_SCENE_NODE_CONTENT, &child), XG_OK);

    XgClipEntry clip;
    memset(&clip, 0, sizeof(clip));
    clip.kind = XG_CLIP_RECT;
    clip.rect = XgRectI_Make(0, 0, 100, 100);
    CHECK_EQ(XgSceneGraph_SetClip(graph, &clip), XG_OK);

    clip.rect = XgRectI_Make(10, 10, 50, 50);
    CHECK_EQ(XgSceneGraph_SetClip(child, &clip), XG_OK);

    XgClipEntry resolved;
    CHECK_EQ(XgSceneGraph_ResolveClip(child, &resolved), XG_OK);
    CHECK_EQ(resolved.kind, XG_CLIP_RECT);
    CHECK_EQ(resolved.rect.origin.x, 10);
    CHECK_EQ(resolved.rect.origin.y, 10);
    CHECK_EQ(resolved.rect.size.width, 50);
    CHECK_EQ(resolved.rect.size.height, 50);

    /* 交集为空 ⇒ kind = XG_CLIP_NONE（整棵子树跳过）。 */
    clip.rect = XgRectI_Make(200, 200, 10, 10);
    CHECK_EQ(XgSceneGraph_SetClip(child, &clip), XG_OK);
    CHECK_EQ(XgSceneGraph_ResolveClip(child, &resolved), XG_OK);
    CHECK_EQ(resolved.kind, XG_CLIP_NONE);

    CHECK_EQ(XgSceneGraph_Destroy(graph), XG_OK);
    /* 销毁后句柄悬空。 */
    CHECK_EQ(XgSceneGraph_SetOpacity(graph, 1.0f), XG_STALE_HANDLE);
}

XG_TEST(Render, SceneGraphLayerMerge) {
    XgHandle graph = XG_HANDLE_NULL;
    CHECK_EQ(XgSceneGraph_Create(&graph), XG_OK);
    XgHandle layerA = XG_HANDLE_NULL;
    XgHandle layerB = XG_HANDLE_NULL;
    CHECK_EQ(XgSceneGraph_AppendChild(graph, XG_SCENE_NODE_LAYER, &layerA), XG_OK);
    CHECK_EQ(XgSceneGraph_AppendChild(graph, XG_SCENE_NODE_LAYER, &layerB), XG_OK);

    const XgDamageRect damageA = XgDamage_Make(0, 0, 10, 10);
    const XgDamageRect damageB = XgDamage_Make(20, 0, 10, 10);
    CHECK_EQ(XgSceneGraph_AddDamage(layerA, &damageA), XG_OK);
    CHECK_EQ(XgSceneGraph_AddDamage(layerB, &damageB), XG_OK);

    XgLayerDesc layers[4];
    uint32_t count = 0u;
    CHECK_EQ(XgSceneGraph_ResolveLayers(graph, layers, 4u, &count), XG_OK);
    /* 两个连续兄弟层合并为一个离屏目标（07 篇 §3.5）。 */
    CHECK_EQ(count, 1u);
    CHECK_EQ(layers[0].bounds.origin.x, 0);
    CHECK_EQ(layers[0].bounds.origin.y, 0);
    CHECK_EQ(layers[0].bounds.size.width, 30);
    CHECK_EQ(layers[0].bounds.size.height, 10);
    CHECK_EQ(XgSceneGraph_Destroy(graph), XG_OK);
}

XG_TEST(Render, SceneGraphRejectsBadParams) {
    XgHandle graph = XG_HANDLE_NULL;
    CHECK_EQ(XgSceneGraph_Create(nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgSceneGraph_Create(&graph), XG_OK);
    /* ⚠ **失败不写出参**（E0 通则）：用**非空哨兵**当初值 ⇒ 断言才不是恒真
       （初值若是空句柄，"没被写"与"被写成空句柄"分不开）。 */
    const XgHandle kChildSentinel = XgHandle_Make(4242u, 9u, 9u);
    XgHandle child = kChildSentinel;
    CHECK_EQ(XgSceneGraph_AppendChild(graph,
                                      static_cast<XgSceneNodeType>(outOfRangeValue()), &child),
             XG_BAD_PARAM);
    /* 出参**逐字节未变**（memcmp 全字节，不是"值没变就算"） */
    CHECK(memcmp(&child, &kChildSentinel, sizeof(child)) == 0);
    CHECK_EQ(XgSceneGraph_Destroy(graph), XG_OK);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  渲染图（RenderGraph）
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(Render, RenderGraphPassSplitAndBarriers) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(256u * 1024u, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);

    XgPaintCmd cmd = makeFillRectCmd(0, 0, 4, 4);
    CHECK_EQ(XgPaintSink_Emit(sink, &cmd), XG_OK);
    const XgDamageRect bounds = XgDamage_Make(0, 0, 16, 16);
    CHECK_EQ(XgPaintSink_BeginLayer(sink, &bounds), XG_OK);
    XgPaintCmd cmd2 = makeFillRectCmd(2, 2, 4, 4);
    CHECK_EQ(XgPaintSink_Emit(sink, &cmd2), XG_OK);
    CHECK_EQ(XgPaintSink_EndLayer(sink), XG_OK);
    XgPaintCmdStream stream;
    CHECK_EQ(XgPaintSink_Freeze(sink, &stream), XG_OK);

    XgRenderGraph* graph = nullptr;
    CHECK_EQ(XgRenderGraph_Create(arena, &graph), XG_OK);
    const XgRectI target = XgRectI_Make(0, 0, 16, 16);
    CHECK_EQ(XgRenderGraph_Build(graph, &stream, &target), XG_OK);

    uint32_t passCount = 0u;
    CHECK_EQ(XgRenderGraph_AskPassCount(graph, &passCount), XG_OK);
    /* 场景 pass → 离屏 pass → 合成 pass → 场景 pass。 */
    CHECK_EQ(passCount, 4u);

    XgPassKind kind = XG_PASS_NONE;
    XgRectI boundsOut = XgRectI_Make(0, 0, 0, 0);
    CHECK_EQ(XgRenderGraph_AskPass(graph, 0u, &kind, &boundsOut), XG_OK);
    CHECK_EQ(kind, XG_PASS_SCENE);
    CHECK_EQ(XgRenderGraph_AskPass(graph, 1u, &kind, &boundsOut), XG_OK);
    CHECK_EQ(kind, XG_PASS_OFFSCREEN);
    CHECK_EQ(XgRenderGraph_AskPass(graph, 2u, &kind, &boundsOut), XG_OK);
    CHECK_EQ(kind, XG_PASS_COMPOSITE);
    CHECK_EQ(XgRenderGraph_AskPass(graph, 4u, &kind, &boundsOut), XG_RANGE);

    /* 离屏层目标被写、随后被合成读 ⇒ 恰好一道状态屏障。 */
    uint32_t barriers = 0u;
    CHECK_EQ(XgRenderGraph_ResolveBarriers(graph, &barriers), XG_OK);
    CHECK_EQ(barriers, 1u);
    XgArena_Destroy(arena);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  字形图集（TextCache）
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(Render, TextAtlasShelfAllocation) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(256u * 1024u, &arena), XG_OK);
    XgTextAtlas* atlas = nullptr;
    CHECK_EQ(XgTextAtlas_Create(arena, 64u, XG_ATLAS_SHELF, &atlas), XG_OK);

    XgAtlasEntry entry;
    CHECK_EQ(XgTextAtlas_Reserve(atlas, 8u, 8u, 100u, &entry), XG_OK);
    CHECK_EQ(entry.x, 0u);
    CHECK_EQ(entry.y, 0u);
    CHECK_EQ(entry.w, 8u);
    CHECK_EQ(entry.h, 8u);
    CHECK_EQ(entry.key, 100u);
    CHECK_EQ(XgTextAtlas_Reserve(atlas, 8u, 8u, 101u, &entry), XG_OK);
    CHECK_EQ(entry.x, 8u);
    CHECK_EQ(entry.y, 0u);

    uint32_t count = 0u;
    CHECK_EQ(XgTextAtlas_AskCount(atlas, &count), XG_OK);
    CHECK_EQ(count, 2u);

    /* 同键复用：至多出现一次。 */
    CHECK_EQ(XgTextAtlas_Reserve(atlas, 8u, 8u, 100u, &entry), XG_OK);
    CHECK_EQ(XgTextAtlas_AskCount(atlas, &count), XG_OK);
    CHECK_EQ(count, 2u);

    /* 显式失效：槽位归还分配器，条目可再查询。 */
    CHECK_EQ(XgTextAtlas_Invalidate(atlas, 100u), XG_OK);
    CHECK_EQ(XgTextAtlas_AskCount(atlas, &count), XG_OK);
    CHECK_EQ(count, 1u);
    CHECK_EQ(XgTextAtlas_AskEntry(atlas, 100u, &entry), XG_NOT_FOUND);
    CHECK_EQ(XgTextAtlas_Invalidate(atlas, 100u), XG_NOT_FOUND);

    /* 清空（设备丢失后重建图集时调用）。 */
    CHECK_EQ(XgTextAtlas_Clear(atlas), XG_OK);
    CHECK_EQ(XgTextAtlas_AskCount(atlas, &count), XG_OK);
    CHECK_EQ(count, 0u);
    XgArena_Destroy(arena);
}

XG_TEST(Render, TextAtlasRejectsBadSize) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(64u * 1024u, &arena), XG_OK);
    XgTextAtlas* atlas = nullptr;
    /* 非 2 的幂 ⇒ XG_RANGE。 */
    CHECK_EQ(XgTextAtlas_Create(arena, 63u, XG_ATLAS_SHELF, &atlas), XG_RANGE);
    /* 超出上限 ⇒ XG_RANGE。 */
    CHECK_EQ(XgTextAtlas_Create(arena, XG_RENDER_MAX_ATLAS_SIZE * 2u, XG_ATLAS_SHELF, &atlas),
             XG_RANGE);
    /* 未实现的分配策略 ⇒ XG_UNSUPPORTED（能力探测友好，绝不静默换策略）。 */
    CHECK_EQ(XgTextAtlas_Create(arena, 64u, XG_ATLAS_SKYLINE, &atlas), XG_UNSUPPORTED);
    XgArena_Destroy(arena);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  后端（Backend）
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(Render, BackendDeviceLostIsStateMigration) {
    XgHandle backend = XG_HANDLE_NULL;
    CHECK_EQ(XgRenderBackend_Create(&backend), XG_OK);

    XgBackendCaps caps = 0u;
    CHECK_EQ(XgBackend_QueryCaps(backend, &caps), XG_OK);
    CHECK((caps & XG_BACKEND_CAP_BLEND_ALL) != 0u);
    /* CPU 光栅没有 GPU 时间戳 ⇒ 能力缺失（MILD），不得用 CPU 等待去凑。 */
    XgGpuTiming timing;
    CHECK_EQ(XgBackend_QueryGpuTiming(backend, &timing), XG_UNSUPPORTED);

    CHECK_EQ(XgBackend_SetPresentMode(backend, XG_PRESENT_MAILBOX), XG_OK);
    CHECK_EQ(XgBackend_SetPresentMode(backend, static_cast<XgPresentMode>(outOfRangeValue())),
             XG_BAD_PARAM);

    /* 设备丢失：不是崩溃，是状态迁移。 */
    CHECK_EQ(XgBackend_NotifyDeviceLost(backend, XG_DEVICE_LOST_ADAPTER_GONE), XG_OK);
    CHECK_EQ(XgBackend_QueryGpuTiming(backend, &timing), XG_UNSUPPORTED);
    CHECK_EQ(XgBackend_RebuildResources(backend), XG_OK);
    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
    /* 销毁后句柄悬空。 */
    CHECK_EQ(XgBackend_QueryCaps(backend, &caps), XG_STALE_HANDLE);
}
