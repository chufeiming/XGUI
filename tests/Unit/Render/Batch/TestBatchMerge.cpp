/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestBatchMerge.cpp
 *  模块:   tests（单元测试） / render（L4 渲染与合成）
 *  职责:   层次 1「命令批」的合批判据、不可合并边界与世代校验的白盒回归
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **被钉住的公共面契约**（原文引用）：
 *        · include/XGUI/Render/PaintCmd.h:188-194
 *              #define XG_PAINT_FLAG_OPAQUE (1u << 0)
 *              #define XG_PAINT_FLAG_HAS_CLIP (1u << 1)
 *              #define XG_PAINT_FLAG_SAME_STATE (1u << 2)
 *              /// 与上一条命令状态相同（批处理可合并）
 *              #define XG_PAINT_FLAG_OPAQUE_CLR (1u << 3)
 *        · include/XGUI/Render/PaintCmd.h:176
 *              uint16_t flags;  ///< 行为标志位（见 XG_PAINT_FLAG_*）
 *      ⇒ **公共面定义了批处理标志位，实现必须真的产出它**：改前全仓对
 *      `XG_PAINT_FLAG` 的引用数为 **0**（只写不读）⇒ 相邻同状态命令**从不**
 *      合并（07 篇 §6.2 层次 1「相邻命令若状态相同 ⇒ 合并为一个 draw call」）。
 *      ★ **机制口径**：该位是批处理阶段**生产**的合并许可（写进条目），
 *      **不是**合并判据的输入 ⇒ 录制方写的该位不被采信（见 Batch.h 机制自述）。
 *
 *      **判据双向，且每条边界都配反例**：合批的正例是"两条同状态相邻命令 ⇒
 *      **1** 次 draw call"；反例是"**不得**合并的场景 ⇒ 次数仍为 2。五处
 *      不可合并边界（状态栈操作 / 合成层切换 / 几何类型不同 / 材质切换 /
 *      世代校验失败）**逐条**有独立用例，且每个用例都断言**边界原因**
 *      （`XgBatch.boundary`）⇒ 边界是**可观测的事实**，不是隐含前提。
 *
 *      **白盒引用层内私有头**是本仓测试的既有做法（tests/CMakeLists.txt 的
 *      `xgui_add_test_executable` 给单元测试目标加了 `src/` 包含根）⇒ 批处理
 *      阶段是 Internal 符号（`Render/Internal/Batch.h`），计数点放在**层内
 *      可观测**的位置（批列表的 `batchCount`），**不往公共头加任何东西**。
 *------------------------------------------------------------------------------
 *  依赖:   core/mem、core/status、draw/brush、draw/color、draw/rect、
 *          render/cpuraster、render/paintcmd、render/internal/batch
 *  导出:   无（测试用例注册）
 *  不变量: 每个用例至少执行一条断言
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（层次 1 合批判据 ＋ 五处不可合并边界 ＋ §2.4 世代校验）
 *      2026-10-24  rev2  ＋ 世代失效条目独居一批的回归 ＋ 批内绘制顺序敏感用例
 *============================================================================*/
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Render/Internal/Batch.h"

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Draw/Path.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/PaintCmd.h"

namespace {

/* ── 目标位图 ──────────────────────────────────────────────────────────────── */

constexpr int32_t kTargetW = 16;
constexpr int32_t kTargetH = 16;
constexpr int32_t kStride = kTargetW * 4;

/// 测试目标位图（栈上固定缓冲 ⇒ 测试自身零分配）。
struct TestTarget {
    uint8_t buffer[kTargetH * kStride];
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

/// 取像素的 alpha（"是否被画"的事实源）。
uint8_t alphaAt(const TestTarget* target, int32_t x, int32_t y) {
    const size_t offset = static_cast<size_t>(y) * static_cast<size_t>(kStride) +
                          static_cast<size_t>(x) * 4u;
    return target->buffer[offset + 3u];
}

/* ── 诊断捕获（失效资源必须留下诊断） ─────────────────────────────────────── */

/// 诊断捕获计数。
struct DiagCapture {
    int      count;
    XgStatus lastStatus;
};

/// 诊断捕获处理器。
void captureDiag(const XgDiagRecord* record, void* user) {
    DiagCapture* capture = static_cast<DiagCapture*>(user);
    if (capture != nullptr && record != nullptr) {
        ++capture->count;
        capture->lastStatus = record->status;
    }
}

/// 开始捕获诊断。
void beginDiagCapture(DiagCapture* capture) {
    capture->count = 0;
    capture->lastStatus = XG_OK;
    (void)XgDiag_SetHandler(captureDiag, capture);
}

/// 停止捕获诊断（恢复默认输出路径）。
void endDiagCapture() {
    (void)XgDiag_SetHandler(nullptr, nullptr);
}

/* ── 图像夹具（1×1 像素 ⇒ 造 BMP ⇒ L2 解码 ⇒ L2 句柄 + 版本） ───────────── */

/** 1×1 的 32 位 BMP（自造的最小合法 BMP；像素 = 不透明红 BGRA）。
 *
 *  布局：BMP 头 14 字节（'B''M' + 文件大小 58 + 保留 0 + 像素偏移 54）
 *        ＋ DIB 头 40 字节（大小 40 / 宽 1 / 高 1 / 平面 1 / 位深 32 /
 *        压缩 0 / 图像大小 4 / 其余 0）＋ 1 个像素 BGRA。
 */
const uint8_t kOnePixelBmp[58] = {
    0x42, 0x4D,                          /* 'B''M' */
    0x3A, 0x00, 0x00, 0x00,              /* 文件大小 = 58 */
    0x00, 0x00, 0x00, 0x00,              /* 保留 1 */
    0x36, 0x00, 0x00, 0x00,              /* 像素数据偏移 = 54 */
    0x28, 0x00, 0x00, 0x00,              /* DIB 头大小 = 40 */
    0x01, 0x00, 0x00, 0x00,              /* 宽 = 1 */
    0x01, 0x00, 0x00, 0x00,              /* 高 = 1 */
    0x01, 0x00,                          /* 平面数 = 1 */
    0x20, 0x00,                          /* 位深 = 32 */
    0x00, 0x00, 0x00, 0x00,              /* 压缩 = 0 */
    0x04, 0x00, 0x00, 0x00,              /* 图像大小 = 4 */
    0x00, 0x00, 0x00, 0x00,              /* X 方向每米像素数 */
    0x00, 0x00, 0x00, 0x00,              /* Y 方向每米像素数 */
    0x00, 0x00, 0x00, 0x00,              /* 调色板条目数 */
    0x00, 0x00, 0x00, 0x00,              /* 重要颜色数 */
    0x00, 0x00, 0xFF, 0xFF               /* 像素：B=0 G=0 R=255 A=255 */
};

/// 造一张 1×1 图像（句柄 + 版本号；arena 承载解码产物）。
bool makeImage(XgArena* arena, XgImage* handle, uint32_t* version) {
    XgImageData* data = nullptr;
    if (XgImage_Decode(kOnePixelBmp, sizeof(kOnePixelBmp), nullptr, arena, &data) != XG_OK) {
        return false;
    }
    if (XgImage_Create(data, handle) != XG_OK) {
        return false;
    }
    const XgImageData* got = nullptr;
    if (XgImage_AskData(*handle, &got, version) != XG_OK) {
        return false;
    }
    return got == data;
}

/* ── 夹具 ──────────────────────────────────────────────────────────────────── */

/// 批处理夹具（arena 承载画刷；scratch 承载批数组与条目数组）。
struct BatchFixture {
    XgArena*       arena;
    XgBrush*       brush;      ///< 画刷 A（不透明品红）
    XgBrush*       brushB;     ///< 画刷 B（不透明青）——与 A **不是**同一材质
    XgBatchScratch scratch;
};

/// 初始化夹具（两个不同画刷 ⇒ 可构造"状态不同"的反例）。
bool initFixture(BatchFixture* fx) {
    memset(fx, 0, sizeof(*fx));
    if (XgArena_Create(1024u * 1024u, &fx->arena) != XG_OK) {
        return false;
    }
    const XgColor magenta = XgColor_FromRgba(255, 0, 255, 255);
    const XgColor cyan = XgColor_FromRgba(0, 255, 255, 255);
    if (XgBrush_CreateSolid(fx->arena, &magenta, &fx->brush) != XG_OK) {
        return false;
    }
    if (XgBrush_CreateSolid(fx->arena, &cyan, &fx->brushB) != XG_OK) {
        return false;
    }
    return XgBatchScratch_Init(&fx->scratch) == XG_OK;
}

/// 释放夹具（scratch 的数组走 XgMem ⇒ 必须显式释放）。
void destroyFixture(BatchFixture* fx) {
    XgBatchScratch_Release(&fx->scratch);
    if (fx->arena != nullptr) {
        XgArena_Destroy(fx->arena);
        fx->arena = nullptr;
    }
}

/* ── 命令构造 ──────────────────────────────────────────────────────────────── */

/// 构造一条填充矩形命令。
XgPaintCmd makeFillRect(int32_t x, int32_t y, int32_t w, int32_t h, const XgBrush* brush) {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = XgRectI_Make(x, y, w, h);
    cmd.payload.fillRect.brush = brush;
    return cmd;
}

/// 构造一条填充路径命令（路径指针为空即可——批处理阶段只看状态，不解引用）。
XgPaintCmd makeFillPath(const XgBrush* brush) {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_PATH;
    cmd.payload.fillPath.path = nullptr;
    cmd.payload.fillPath.brush = brush;
    return cmd;
}

/// 构造一条填充路径命令（带**真实路径** ⇒ 可被光栅）。
XgPaintCmd makeFillPathOf(const XgPath* path, const XgBrush* brush) {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_PATH;
    cmd.payload.fillPath.path = path;
    cmd.payload.fillPath.brush = brush;
    return cmd;
}

/// 构造一个矩形路径（**浮点**坐标 ⇒ 边缘可落在半像素处 ⇒ 产生分数覆盖）。
bool makeRectPath(XgArena* arena, XgPath** out, float x0, float y0, float x1, float y1) {
    XgPath* path = nullptr;
    if (out == nullptr || XgPath_Create(arena, &path) != XG_OK || path == nullptr) {
        return false;
    }
    if (XgPath_MoveTo(path, x0, y0) != XG_OK || XgPath_LineTo(path, x1, y0) != XG_OK ||
        XgPath_LineTo(path, x1, y1) != XG_OK || XgPath_LineTo(path, x0, y1) != XG_OK ||
        XgPath_Close(path) != XG_OK) {
        return false;
    }
    *out = path;
    return true;
}

/// 构造一条绘制图像命令（引用由调用方给定 ⇒ 可控地制造"材质不同/世代失效"）。
XgPaintCmd makeDrawImage(XgHandle handle, uint32_t version, int32_t x, int32_t y) {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_DRAW_IMAGE;
    cmd.payload.drawImage.ref.handle = handle;
    cmd.payload.drawImage.ref.version = version;
    cmd.payload.drawImage.ref.kind = XG_RESOURCE_IMAGE;
    cmd.payload.drawImage.dst = XgRectI_Make(x, y, 4, 4);
    cmd.payload.drawImage.src = XgRectI_Make(0, 0, 4, 4);
    cmd.payload.drawImage.brush = nullptr;
    return cmd;
}

/// 构造"空状态"（恒等变换 + SOURCE_OVER + 不透明度 1 + 无裁剪）。
///
/// ⚠ 它与"无状态栈"时的**生效状态完全一致** ⇒ 夹在两条同状态命令之间的
///   PUSH_STATE **只**能以"状态栈操作"为由打断合批（反例才站得住）。
XgPaintState makeDefaultState() {
    XgPaintState state;
    memset(&state, 0, sizeof(state));
    (void)XgMatrix3_InitIdentity(&state.transform);
    state.blend = static_cast<uint32_t>(XG_BLEND_SOURCE_OVER);
    state.opacity = 1.0f;
    return state;
}

/// 构造一个"指定混合模式"的空状态（其余与 makeDefaultState 相同）。
///
/// ⚠ **为什么需要它**：SOURCE_OVER 对**同色**源是可交换的 ⇒ 用它做"顺序敏感"
///   的夹具时正序与反序**像素相同** ⇒ 那条断言会空转（07 篇 §6.2 的合批语义
///   要求"同状态 ⇒ 可合并"，而可合并 ⇒ 同色 ⇒ 只有**非交换**混合才暴露顺序）。
XgPaintState makeStateWithBlend(uint32_t blend) {
    XgPaintState state = makeDefaultState();
    state.blend = blend;
    return state;
}

/// 构造一条压入状态命令。
XgPaintCmd makePushState(const XgPaintState* state) {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_PUSH_STATE;
    cmd.payload.state = *state;
    return cmd;
}

/// 构造一条弹出状态命令。
XgPaintCmd makePopState() {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_POP_STATE;
    return cmd;
}

/// 构造一条开层命令（包围盒宽高为 0 ⇒ 公共面所说的"不限"）。
XgPaintCmd makePushLayer(int32_t x, int32_t y, int32_t w, int32_t h) {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_PUSH_LAYER;
    cmd.payload.layer.bounds = XgRectI_Make(x, y, w, h);
    return cmd;
}

/// 构造一条关层命令。
XgPaintCmd makePopLayer() {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_POP_LAYER;
    return cmd;
}

/// 构建批列表（白盒：直接调用层内批处理阶段；check 为空 ⇒ 不做世代校验）。
XgStatus buildBatches(const XgPaintCmd* cmds, uint32_t count, XgBatchScratch* scratch,
                       XgBatchList* out) {
    XgPaintCmdStream stream;
    stream.cmds = cmds;
    stream.count = count;
    return XgBatch_Build(&stream, scratch, nullptr, nullptr, out);
}

/// 构建批列表（带资源校验回调）。
XgStatus buildBatchesChecked(const XgPaintCmd* cmds, uint32_t count, XgBatchScratch* scratch,
                             XgBatchResourceCheck check, XgBatchList* out) {
    XgPaintCmdStream stream;
    stream.cmds = cmds;
    stream.count = count;
    return XgBatch_Build(&stream, scratch, check, nullptr, out);
}

/// 构建批列表（带资源校验回调**与上下文**）。
XgStatus buildBatchesCheckedUser(const XgPaintCmd* cmds, uint32_t count, XgBatchScratch* scratch,
                                  XgBatchResourceCheck check, void* user, XgBatchList* out) {
    XgPaintCmdStream stream;
    stream.cmds = cmds;
    stream.count = count;
    return XgBatch_Build(&stream, scratch, check, user, out);
}

/// 世代校验回调上下文（"第一次调用失败、其后成功"）。
struct FailFirstCtx {
    int calls;  ///< 已调用次数
};

/// 世代校验回调：**第一次**调用判失效，其余判有效。
///
/// ⚠ **为什么需要它**：校验回调只能看见 `XgPaintRef`（句柄/版本/类型）⇒ 若要
///   让"引用完全相同"的两条命令里只有一条失效，就必须靠**调用次序**区分 ⇒
///   这正是"失效条目之后还有一条同材质命令"这一场景的构造前提。
XgStatus checkRefFailFirst(const XgPaintRef* ref, void* user) {
    FailFirstCtx* ctx = static_cast<FailFirstCtx*>(user);
    if (ref == nullptr) {
        return XG_BAD_PARAM;
    }
    if (ctx != nullptr) {
        ++ctx->calls;
        if (ctx->calls == 1) {
            return XG_STALE_HANDLE;
        }
    }
    return XG_OK;
}

/// 失效资源的句柄（批处理夹具专用；未注册 ⇒ 世代校验必然失败）。
constexpr uint64_t kStaleHandleValue = 0x7E57u;

/// 世代校验回调：kStaleHandleValue 判为失效，其余有效。
XgStatus checkRef(const XgPaintRef* ref, void* user) {
    (void)user;
    if (ref == nullptr) {
        return XG_BAD_PARAM;
    }
    if (ref->handle == static_cast<XgHandle>(kStaleHandleValue)) {
        return XG_STALE_HANDLE;
    }
    return XG_OK;
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 *  层次 1 的合批判据（正例）
 * ═══════════════════════════════════════════════════════════════════════════ */

XG_TEST(RenderBatch, SameStateAdjacentCommandsMergeIntoOneDrawCall) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    XgPaintCmd cmds[2];
    cmds[0] = makeFillRect(0, 0, 4, 4, fx.brush);
    cmds[1] = makeFillRect(4, 0, 4, 4, fx.brush);

    XgBatchList list;
    CHECK_EQ(buildBatches(cmds, 2u, &fx.scratch, &list), XG_OK);

    /* ★ 核心读数：两条**同状态相邻**命令 ⇒ **1** 次 draw call。 */
    CHECK_EQ(list.batchCount, 1u);
    CHECK_EQ(list.batches[0].itemCount, 2u);
    CHECK_EQ(list.itemCount, 2u);
    CHECK_EQ(list.mergedCount, 1u);
    CHECK_EQ(list.skippedCount, 0u);

    /* ★ 公共面的标志位被真的**写上**（且被批处理阶段当作合并许可**读**）。 */
    CHECK_EQ(list.items[0].cmd.flags & XG_PAINT_FLAG_SAME_STATE, 0u);
    CHECK_NE(list.items[1].cmd.flags & XG_PAINT_FLAG_SAME_STATE, 0u);

    /* 首批没有边界（不是被什么打断的）。 */
    CHECK_EQ(list.batches[0].boundary, static_cast<uint32_t>(XG_BATCH_BOUNDARY_NONE));

    destroyFixture(&fx);
}

/* 录制侧写入的**其它**标志位必须被保留（合批不得吃掉它们）。 */
XG_TEST(RenderBatch, RecordingFlagsOtherThanSameStateArePreserved) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    XgPaintCmd cmds[2];
    cmds[0] = makeFillRect(0, 0, 4, 4, fx.brush);
    cmds[0].flags = static_cast<uint16_t>(XG_PAINT_FLAG_OPAQUE | XG_PAINT_FLAG_HAS_CLIP);
    cmds[1] = makeFillRect(4, 0, 4, 4, fx.brush);
    cmds[1].flags = static_cast<uint16_t>(XG_PAINT_FLAG_OPAQUE_CLR);

    XgBatchList list;
    CHECK_EQ(buildBatches(cmds, 2u, &fx.scratch, &list), XG_OK);
    CHECK_EQ(list.batchCount, 1u);
    CHECK_EQ(list.items[0].cmd.flags & XG_PAINT_FLAG_OPAQUE,
             static_cast<uint32_t>(XG_PAINT_FLAG_OPAQUE));
    CHECK_EQ(list.items[0].cmd.flags & XG_PAINT_FLAG_HAS_CLIP,
             static_cast<uint32_t>(XG_PAINT_FLAG_HAS_CLIP));
    CHECK_EQ(list.items[1].cmd.flags & XG_PAINT_FLAG_OPAQUE_CLR,
             static_cast<uint32_t>(XG_PAINT_FLAG_OPAQUE_CLR));
    /* 被合并的那条额外拿到 SAME_STATE 位。 */
    CHECK_NE(list.items[1].cmd.flags & XG_PAINT_FLAG_SAME_STATE, 0u);

    destroyFixture(&fx);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  不可合并边界（逐条反例：合并不得发生 ⇒ 次数仍为 2）
 * ═══════════════════════════════════════════════════════════════════════════ */

/* 边界一：状态不同（画刷不同 ⇒ 材质不同 ⇒ 状态不同）。 */
XG_TEST(RenderBatch, DifferentBrushDoesNotMerge) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    XgPaintCmd cmds[2];
    cmds[0] = makeFillRect(0, 0, 4, 4, fx.brush);
    cmds[1] = makeFillRect(4, 0, 4, 4, fx.brushB);

    XgBatchList list;
    CHECK_EQ(buildBatches(cmds, 2u, &fx.scratch, &list), XG_OK);
    CHECK_EQ(list.batchCount, 2u);
    CHECK_EQ(list.mergedCount, 0u);
    CHECK_EQ(list.batches[1].boundary, static_cast<uint32_t>(XG_BATCH_BOUNDARY_STATE));
    /* 不可合并的那条**不得**带 SAME_STATE 位（否则判据与事实不符）。 */
    CHECK_EQ(list.items[1].cmd.flags & XG_PAINT_FLAG_SAME_STATE, 0u);

    destroyFixture(&fx);
}

/* 边界二：状态栈操作（PUSH_STATE/POP_STATE ⇒ 打断合批）。 */
XG_TEST(RenderBatch, StateCommandBreaksTheBatch) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    const XgPaintState empty = makeDefaultState();
    XgPaintCmd cmds[4];
    cmds[0] = makeFillRect(0, 0, 4, 4, fx.brush);
    cmds[1] = makePushState(&empty);
    cmds[2] = makeFillRect(4, 0, 4, 4, fx.brush);
    cmds[3] = makePopState();

    XgBatchList list;
    CHECK_EQ(buildBatches(cmds, 4u, &fx.scratch, &list), XG_OK);
    /* ⚠ 压入的**空状态**与"无状态栈"的生效状态完全一致 ⇒ 若不是状态栈操作
     *   在打断，这两条本该合并 ⇒ 次数为 2 才能证明边界真的生效。 */
    CHECK_EQ(list.batchCount, 2u);
    CHECK_EQ(list.mergedCount, 0u);
    CHECK_EQ(list.batches[1].boundary, static_cast<uint32_t>(XG_BATCH_BOUNDARY_STATE_CMD));

    destroyFixture(&fx);
}

/* 边界三：合成层/裁剪切换（PUSH_LAYER/POP_LAYER ⇒ 打断合批）。 */
XG_TEST(RenderBatch, LayerSwitchBreaksTheBatch) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    XgPaintCmd cmds[4];
    cmds[0] = makeFillRect(0, 0, 4, 4, fx.brush);
    cmds[1] = makePushLayer(0, 0, 0, 0);  /* 宽高为 0 = "不限" ⇒ 裁剪不变 */
    cmds[2] = makeFillRect(4, 0, 4, 4, fx.brush);
    cmds[3] = makePopLayer();

    XgBatchList list;
    CHECK_EQ(buildBatches(cmds, 4u, &fx.scratch, &list), XG_OK);
    CHECK_EQ(list.batchCount, 2u);
    CHECK_EQ(list.mergedCount, 0u);
    CHECK_EQ(list.batches[1].boundary, static_cast<uint32_t>(XG_BATCH_BOUNDARY_LAYER));

    destroyFixture(&fx);
}

/* 边界四：几何类型不同（矩形与路径 ⇒ 顶点格式不同 ⇒ 无法合批）。 */
XG_TEST(RenderBatch, DifferentGeometryKindDoesNotMerge) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    XgPaintCmd cmds[2];
    cmds[0] = makeFillRect(0, 0, 4, 4, fx.brush);
    cmds[1] = makeFillPath(fx.brush);

    XgBatchList list;
    CHECK_EQ(buildBatches(cmds, 2u, &fx.scratch, &list), XG_OK);
    CHECK_EQ(list.batchCount, 2u);
    CHECK_EQ(list.mergedCount, 0u);
    CHECK_EQ(list.batches[1].boundary, static_cast<uint32_t>(XG_BATCH_BOUNDARY_GEOMETRY));

    destroyFixture(&fx);
}

/* 边界五：材质/目标切换（两个不同的资源引用 ⇒ 不是同一张纹理）。 */
XG_TEST(RenderBatch, DifferentMaterialDoesNotMerge) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    XgPaintCmd cmds[2];
    cmds[0] = makeDrawImage(XgHandle_Make(1u, 1u, 0u), 1u, 0, 0);
    cmds[1] = makeDrawImage(XgHandle_Make(2u, 1u, 0u), 1u, 4, 0);

    XgBatchList list;
    CHECK_EQ(buildBatches(cmds, 2u, &fx.scratch, &list), XG_OK);
    CHECK_EQ(list.batchCount, 2u);
    CHECK_EQ(list.mergedCount, 0u);
    CHECK_EQ(list.batches[1].boundary, static_cast<uint32_t>(XG_BATCH_BOUNDARY_MATERIAL));

    destroyFixture(&fx);
}

/* 反例的**正侧**：同一材质（同一引用）的两条图像命令**可以**合批。 */
XG_TEST(RenderBatch, SameMaterialImagesMergeIntoOneDrawCall) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    XgPaintCmd cmds[2];
    cmds[0] = makeDrawImage(XgHandle_Make(3u, 1u, 0u), 1u, 0, 0);
    cmds[1] = makeDrawImage(XgHandle_Make(3u, 1u, 0u), 1u, 4, 0);

    XgBatchList list;
    CHECK_EQ(buildBatches(cmds, 2u, &fx.scratch, &list), XG_OK);
    CHECK_EQ(list.batchCount, 1u);
    CHECK_EQ(list.mergedCount, 1u);
    CHECK_NE(list.items[1].cmd.flags & XG_PAINT_FLAG_SAME_STATE, 0u);

    destroyFixture(&fx);
}

/* 边界六：世代校验失败（资源已失效 ⇒ 该命令独立成批并被跳过）。 */
XG_TEST(RenderBatch, GenerationFailureIsNotMergedAndIsSkipped) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    XgPaintCmd cmds[2];
    cmds[0] = makeDrawImage(XgHandle_Make(4u, 1u, 0u), 1u, 0, 0);
    cmds[1] = makeDrawImage(static_cast<XgHandle>(kStaleHandleValue), 1u, 4, 0);

    XgBatchList list;
    CHECK_EQ(buildBatchesChecked(cmds, 2u, &fx.scratch, checkRef, &list), XG_OK);
    /* ⚠ 失效的那条**不得**被裹进合法那条的批 ⇒ 次数仍为 2。 */
    CHECK_EQ(list.batchCount, 2u);
    CHECK_EQ(list.mergedCount, 0u);
    CHECK_EQ(list.batches[1].boundary, static_cast<uint32_t>(XG_BATCH_BOUNDARY_GENERATION));
    CHECK_EQ(list.skippedCount, 1u);
    CHECK_EQ(list.items[0].skip, 0u);
    CHECK_EQ(list.items[1].skip, 1u);
    /* 失效的那条**不得**带 SAME_STATE 位。 */
    CHECK_EQ(list.items[1].cmd.flags & XG_PAINT_FLAG_SAME_STATE, 0u);

    destroyFixture(&fx);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  端到端：合批**不得**改变像素产出；世代校验**不得**被合批破坏（07 篇 §2.4）
 * ═══════════════════════════════════════════════════════════════════════════ */

/* 合批前后的像素必须**逐字节相同**：同一批里的两条命令仍各自被光栅。 */
XG_TEST(RenderBatch, MergingDoesNotChangeThePixels) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    XgPaintCmd rectA = makeFillRect(0, 0, 8, 8, fx.brush);
    XgPaintCmd rectB = makeFillRect(4, 0, 8, 8, fx.brush);

    /* 对照：两条命令**分两帧**画（⇒ 两条 draw call）。 */
    TestTarget separate;
    initTarget(&separate);
    XgPaintCmdStream one[2];
    one[0].cmds = &rectA;
    one[0].count = 1u;
    one[1].cmds = &rectB;
    one[1].count = 1u;
    CHECK_EQ(XgCpuRaster_Rasterize(&one[0], &separate.pixmap, nullptr), XG_OK);
    CHECK_EQ(XgCpuRaster_Rasterize(&one[1], &separate.pixmap, nullptr), XG_OK);

    /* 同一帧：两条命令**合批**（⇒ 一次 draw call）。 */
    XgPaintCmd both[2];
    both[0] = rectA;
    both[1] = rectB;
    XgPaintCmdStream merged;
    merged.cmds = both;
    merged.count = 2u;
    TestTarget batched;
    initTarget(&batched);
    CHECK_EQ(XgCpuRaster_Rasterize(&merged, &batched.pixmap, nullptr), XG_OK);

    /* 两条命令确实合批了（否则这条断言是空转）。 */
    XgBatchList list;
    CHECK_EQ(buildBatches(both, 2u, &fx.scratch, &list), XG_OK);
    CHECK_EQ(list.batchCount, 1u);

    /* 像素逐字节相同 ⇒ 合批没有改变任何绘制语义。 */
    CHECK_EQ(memcmp(separate.buffer, batched.buffer, sizeof(batched.buffer)), 0);
    CHECK_EQ(alphaAt(&batched, 0, 0), 255u);
    CHECK_EQ(alphaAt(&batched, 6, 4), 255u);

    destroyFixture(&fx);
}

/* 资源失效后的绘制**必须仍被正确拒绝**（07 篇 §2.4），且**不得**连累同批
 * 的合法命令（合批最危险的失效形态：把"必须拒绝"的一条裹进合法的一批）。 */
XG_TEST(RenderBatch, StaleResourceIsStillRejectedAndNeighbourSurvives) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    /* 真图像 ⇒ 真句柄 + 真版本；命令钉住一个**过期**的版本 ⇒ 必须被拒。 */
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1024u * 1024u, &arena), XG_OK);
    XgImage handle = XG_HANDLE_NULL;
    uint32_t version = 0u;
    CHECK(makeImage(arena, &handle, &version));

    XgPaintCmd cmds[2];
    cmds[0] = makeFillRect(0, 0, 4, 4, fx.brush);
    cmds[1] = makeDrawImage(handle, version + 1u, 8, 8);

    DiagCapture diag;
    beginDiagCapture(&diag);
    XgPaintCmdStream stream;
    stream.cmds = cmds;
    stream.count = 2u;
    TestTarget target;
    initTarget(&target);
    const XgStatus st = XgCpuRaster_Rasterize(&stream, &target.pixmap, nullptr);
    endDiagCapture();

    /* 整帧**不失败**（"跳过而非失败"）。 */
    CHECK_EQ(st, XG_OK);
    /* 失效资源必须留下诊断，且是**世代/版本**失效的那个码。 */
    CHECK(diag.count >= 1);
    CHECK_EQ(diag.lastStatus, XG_STALE_HANDLE);
    /* 合法的那条**照画**（合批没有把它一起拒掉）。 */
    CHECK_EQ(alphaAt(&target, 1, 1), 255u);
    /* 失效资源**没有被画出来**。 */
    CHECK_EQ(alphaAt(&target, 9, 9), 0u);

    (void)XgImage_Destroy(handle);
    XgArena_Destroy(arena);
    destroyFixture(&fx);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  世代校验失败 ⇒ **独居一批**（Batch.h 的公开不变量）
 * ═══════════════════════════════════════════════════════════════════════════ */

/* 失效条目**必须独居一批**：其后若还有一条**同状态、同类型、同材质**的命令，
 * 不得被并进失效条目所在批。
 *
 * ⚠ **为什么这条不变量要紧**：后端最自然的读法是「boundary == GENERATION ⇒
 *   这一批整批丢弃」（失效命令整条不要）⇒ 失效条目一旦与合法命令同批，
 *   **合法命令会被静默丢掉** ⇒ 一条失效资源毁掉一段画面。
 *   ★ 反过来，后继批**不得**再记 GENERATION ⇒ 否则「整批丢弃」会**再丢一次**
 *   （把合法批也丢掉）⇒ 后继批记 GENERATION_SPLIT（自身无失效条目）。
 */
XG_TEST(RenderBatch, StaleItemAloneInItsBatchAndBoundaryIsGeneration) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    /* ⚠ 两条命令的引用**完全相同**（⇒ 同材质）⇒ 若批处理阶段不切断状态，
     *   后一条会被判为"可合并"⇒ 并进失效批 ⇒ 失效条目不再独居一批。
     *   失效与不失效由**调用次序**区分（校验回调只看得到引用本身）。 */
    XgPaintCmd cmds[2];
    cmds[0] = makeDrawImage(XgHandle_Make(21u, 1u, 0u), 1u, 0, 0);
    cmds[1] = makeDrawImage(XgHandle_Make(21u, 1u, 0u), 1u, 4, 0);

    FailFirstCtx ctx;
    ctx.calls = 0;
    XgBatchList list;
    CHECK_EQ(buildBatchesCheckedUser(cmds, 2u, &fx.scratch, checkRefFailFirst, &ctx, &list),
             XG_OK);

    /* ★ 失效条目独居一批，且该批的边界记 GENERATION。 */
    CHECK_EQ(list.batchCount, 2u);
    CHECK_EQ(list.batches[0].itemCount, 1u);
    CHECK_EQ(list.batches[0].boundary, static_cast<uint32_t>(XG_BATCH_BOUNDARY_GENERATION));
    CHECK_EQ(list.items[0].skip, 1u);
    CHECK_EQ(list.skippedCount, 1u);
    /* 后一条**没有**与任何东西合并（否则它就在失效批里）。 */
    CHECK_EQ(list.mergedCount, 0u);

    /* ★ 后继批**不含**失效条目 ⇒ 「按 GENERATION 整批丢弃」不会误丢合法命令。
     *   （后继批的存在以 batchCount/itemCount 为前提 ⇒ 否则下面的读取没有对象。） */
    if (list.batchCount >= 2u && list.itemCount >= 2u) {
        CHECK_EQ(list.batches[1].itemCount, 1u);
        CHECK_EQ(list.batches[1].boundary,
                 static_cast<uint32_t>(XG_BATCH_BOUNDARY_GENERATION_SPLIT));
        CHECK_EQ(list.items[1].skip, 0u);
        CHECK_EQ(list.items[1].cmd.flags & XG_PAINT_FLAG_SAME_STATE, 0u);
    }

    destroyFixture(&fx);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  批内**绘制顺序**：合批不改变像素 ＋ 顺序真的可观测
 * ═══════════════════════════════════════════════════════════════════════════ */

/* ⚠ **合批路径 == 逐条路径**（合批不改变像素产出），且 **正序 != 反序**
 *   （证明这条用例对顺序**真的敏感** ⇒ 不是空转断言）。
 *
 * 夹具的三个必要条件（缺一不可）：
 *   ① **同一批**：两条命令必须同状态、同类型、同材质 ⇒ 才会合并 ⇒ 才会走
 *      "批内重放"这条路径（否则测的是命令流顺序，与批内重放无关）。
 *   ② **分数覆盖**：路径 A 的右边缘落在 x = 7.5（半像素）⇒ 第 7 列的覆盖率
 *      是 1/2 ⇒ 两条命令在同一像素上的**源值不同** ⇒ 顺序才有可观测后果。
 *   ③ **非交换混合**：默认的 SOURCE_OVER 对**同色**源是可交换的 ⇒ 正序与
 *      反序像素相同 ⇒ 断言会空转 ⇒ 改用 SOURCE（dst = src）⇒ 顺序直接决定
 *      像素（后画的赢）。
 * 背景另用两条不同色的矩形 ⇒ 画布非平凡（不是"空画布上画两条"）。
 */
XG_TEST(RenderBatch, BatchReplayOrderIsObservableAndMergingKeepsPixels) {
    BatchFixture fx;
    CHECK(initFixture(&fx));

    /* 路径夹具：A 的右边缘在 x = 7.5（**分数覆盖**）⇒ 第 7 列半覆盖；
     *   B 的边缘全在整数处 ⇒ 第 7 列全覆盖。两者在 x ∈ [4, 7.5) 重叠。 */
    XgPath* pathA = nullptr;
    XgPath* pathB = nullptr;
    CHECK(makeRectPath(fx.arena, &pathA, 2.0f, 2.0f, 7.5f, 10.0f));
    CHECK(makeRectPath(fx.arena, &pathB, 4.0f, 2.0f, 10.0f, 10.0f));

    /* 路径的画刷（白色不透明）⇒ 与背景的画刷不同 ⇒ 材质不同 ⇒ 各自成批。 */
    const XgColor white = XgColor_FromRgba(255, 255, 255, 255);
    XgBrush* pathBrush = nullptr;
    CHECK_EQ(XgBrush_CreateSolid(fx.arena, &white, &pathBrush), XG_OK);

    /* 状态：SOURCE（非交换）＋ 恒等变换 ＋ 不透明度 1。 */
    const XgPaintState sourceState = makeStateWithBlend(static_cast<uint32_t>(XG_BLEND_SOURCE));

    XgPaintCmd bgField = makeFillRect(0, 0, kTargetW, kTargetH, fx.brush);
    XgPaintCmd bgBand = makeFillRect(0, 12, kTargetW, 4, fx.brushB);
    XgPaintCmd pathACmd = makeFillPathOf(pathA, pathBrush);
    XgPaintCmd pathBCmd = makeFillPathOf(pathB, pathBrush);

    /* ① 正序（两条路径**合批** ⇒ 一次 draw call 内两条命令）。 */
    XgPaintCmd forward[6];
    forward[0] = bgField;
    forward[1] = bgBand;
    forward[2] = makePushState(&sourceState);
    forward[3] = pathACmd;
    forward[4] = pathBCmd;
    forward[5] = makePopState();
    XgPaintCmdStream forwardStream;
    forwardStream.cmds = forward;
    forwardStream.count = 6u;
    TestTarget batched;
    initTarget(&batched);
    CHECK_EQ(XgCpuRaster_Rasterize(&forwardStream, &batched.pixmap, nullptr), XG_OK);

    /* ★ 两条路径确实**合批**（否则下面的断言与批内重放无关 ⇒ 空转）。 */
    XgBatchList list;
    CHECK_EQ(buildBatches(forward, 6u, &fx.scratch, &list), XG_OK);
    CHECK_EQ(list.batchCount, 3u);
    CHECK_EQ(list.mergedCount, 1u);
    if (list.batchCount >= 3u) {
        CHECK_EQ(list.batches[2].itemCount, 2u);
    }

    /* ② 逐条路径（每条命令各自一次 draw call ⇒ 同一张画布上依次画）。 */
    XgPaintCmd bgOnly[2];
    bgOnly[0] = bgField;
    bgOnly[1] = bgBand;
    XgPaintCmd pathAOnly[3];
    pathAOnly[0] = makePushState(&sourceState);
    pathAOnly[1] = pathACmd;
    pathAOnly[2] = makePopState();
    XgPaintCmd pathBOnly[3];
    pathBOnly[0] = makePushState(&sourceState);
    pathBOnly[1] = pathBCmd;
    pathBOnly[2] = makePopState();
    TestTarget separate;
    initTarget(&separate);
    XgPaintCmdStream bgStream;
    bgStream.cmds = bgOnly;
    bgStream.count = 2u;
    XgPaintCmdStream aStream;
    aStream.cmds = pathAOnly;
    aStream.count = 3u;
    XgPaintCmdStream bStream;
    bStream.cmds = pathBOnly;
    bStream.count = 3u;
    CHECK_EQ(XgCpuRaster_Rasterize(&bgStream, &separate.pixmap, nullptr), XG_OK);
    CHECK_EQ(XgCpuRaster_Rasterize(&aStream, &separate.pixmap, nullptr), XG_OK);
    CHECK_EQ(XgCpuRaster_Rasterize(&bStream, &separate.pixmap, nullptr), XG_OK);

    /* ★ 合批**不改变**像素产出（合批路径 == 逐条路径）。 */
    CHECK_EQ(memcmp(separate.buffer, batched.buffer, sizeof(batched.buffer)), 0);

    /* ③ 反序（同一批，但两条命令的次序颠倒 ⇒ 像素必须不同）。 */
    XgPaintCmd reversed[6];
    reversed[0] = bgField;
    reversed[1] = bgBand;
    reversed[2] = makePushState(&sourceState);
    reversed[3] = pathBCmd;
    reversed[4] = pathACmd;
    reversed[5] = makePopState();
    XgPaintCmdStream reversedStream;
    reversedStream.cmds = reversed;
    reversedStream.count = 6u;
    TestTarget reversedTarget;
    initTarget(&reversedTarget);
    CHECK_EQ(XgCpuRaster_Rasterize(&reversedStream, &reversedTarget.pixmap, nullptr), XG_OK);

    /* ★ 正序 != 反序 ⇒ 这条用例对顺序**真的敏感**（不是空转断言）。 */
    CHECK_NE(memcmp(batched.buffer, reversedTarget.buffer, sizeof(batched.buffer)), 0);

    /* ★ 差异**定位**在分数覆盖的那一列（第 7 列）：正序后画的是全覆盖的 B
     *   ⇒ alpha 255；反序后画的是半覆盖的 A ⇒ alpha 128（覆盖率的 1/2）。
     *   ⇒ 差异可归因，不是"哪儿不一样"的噪声。 */
    CHECK_EQ(alphaAt(&batched, 7, 5), 255u);
    CHECK_EQ(alphaAt(&reversedTarget, 7, 5), 128u);
    /* 背景仍在（未被路径覆盖处）⇒ 画布非平凡。 */
    CHECK_EQ(alphaAt(&batched, 0, 14), 255u);

    destroyFixture(&fx);
}
