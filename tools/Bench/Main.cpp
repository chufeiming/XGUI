/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   tools（性能基准） / bench（入口）
 *  职责:   性能基准进程入口：注册套件、执行、输出报告
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **只测已实现的东西**：L0 Core 已落地；L2 绘制与 L4 渲染**同样已落地**
 *      （src/Draw/、src/Render/ 下是真实实现，不是骨架桩）⇒ 三个 L2/L4 套件
 *      全部走**真实引擎路径**测量，不写演示实现。
 *
 *      **每个测量都带可核对的不变量**：只打印耗时的基准无法被核对——数字对不对、
 *      引擎有没有真的画/录，都无从判断。故每个套件的**每一次调用**都断言至少一条
 *      **可核对的不变量**（见各 op 的注释），断言失败即把该套件的测量作废
 *      （返回 0 并打印 WARN），**绝不产出假数字**。
 *
 *      **L2/L4 载荷一律走 Arena**：内核禁裸 new/delete（11 篇 / Core/Mem.h），
 *      路径/画刷/画笔/命令接收端都是"帧级中间数据"，由 Arena 承载。
 *
 *      **退出码恒为 0**：基准失败不判红，回归判定由 `tools/benchgate.py` 负责
 *      （比较基线）。让基准进程自己判红会导致"本机噪声"被误当作回归。
 *------------------------------------------------------------------------------
 *  依赖:   tools/bench、xgui（伞头 + Draw/Render 公共面）
 *  导出:   main
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W0-O130：L0 Core 基准）
 *      2026-10-20  rev2  L2/L4 承重路径套件 + 未落地套件带因跳过（W2-O100）
 *      2026-10-22  rev3  L2/L4 三套件由"跳过"改为**真实测量**（W-E）：
 *                       绘制原语 / 命令录制 / CPU 光栅。旧的跳过理由点名了
 *                       src/Stubs/draw_stubs.cpp 与 src/Stubs/render_stubs.cpp，
 *                       而**这两个文件并不存在**（src/Stubs/ 下只有
 *                       platform_stubs.cpp），且 L2/L4 早已落地 ⇒ 理由已过期。
 *      2026-10-23  rev4  **采样窗口按"每次采样 ≈ 30ms"标定**（迭代量放大）：
 *                       实测单次采样 1.3~1.7ms 的套件 spread 18%~89%（全部
 *                       不可信），≥25ms 的套件 3%~9% ⇒ 窗口太短是**量具**问题。
 *                       判据（5% 阈、离散度口径）**未动**。
 *============================================================================*/
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "Bench.h"

extern "C" {
#include "XGUI/XGUI.h"
#include "XGUI/Draw/AA.h"
#include "XGUI/Draw/Blend.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Draw/Path.h"
#include "XGUI/Draw/Pen.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Draw/Transform.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
}

namespace {

/* ── 基准载荷：静态分配，避免基准自身成为分配热点 ───────────────────────── */

/* ── 采样窗口标定（rev4：把"窗口太短"从根上修掉） ─────────────────────────
 *
 *  【为什么改——量具问题，不是被测物问题】实测（Release、load 24~42 / 36 核）：
 *    单次采样 **1.3~1.7ms** 的套件 ⇒ spread **18%~89%**（**全部不可信**）；
 *    单次采样 **≥25ms** 的套件 ⇒ spread 3%~9%。
 *  调度抖动的**绝对量级固定**（~0.3~0.9ms 一次抢占/缺页）⇒ 落在 1.5ms 的
 *  窗口里就是 20%~60% 的相对离散度 ⇒ **窗口太短 ⇒ 5% 判据永远不达标**。
 *  ⇒ 每个套件的迭代量按"单次采样 ≈ 30ms"标定（per-op 成本为 Release 实测值）。
 *
 *  【附带效果】Arena 套件的迭代量放大后，**一次采样就会走遍整个 Arena**
 *  （4M 次 × 64B = 256MB ≫ 64MB）⇒ warmup(2) 已把全部页碰过一遍
 *  ⇒ 量测期内不再有缺页中断污染 max 采样值（原先 1.5ms 窗口时被页缺失主导）。
 */
constexpr uint64_t kHandleIters = 4000000;      // 7.5ns/op ⇒ ≈30ms
constexpr uint64_t kStatusIters = 4000000;      // 7.6ns/op ⇒ ≈30ms
constexpr uint64_t kArenaIters = 4000000;       // 8.4ns/op ⇒ ≈34ms（走遍 64MB Arena）
constexpr uint64_t kMemAllocIters = 500000;     // 51ns/op ⇒ ≈25ms
constexpr uint64_t kThreadIters = 10000000;     // 2.9ns/op ⇒ ≈29ms
constexpr uint64_t kArenaResetIters = 3000000;  // 13ns/op  ⇒ ≈40ms
constexpr uint64_t kReallocIters = 250000;      // 108ns/op ⇒ ≈27ms
constexpr uint64_t kDiagIters = 4000000;        // 7.7ns/op ⇒ ≈31ms

/* ── 句柄编解码 ─────────────────────────────────────────────────────────── */
void opHandle() {
    XgHandle h = XgHandle_Make(12345u, 7u, 3u);
    volatile uint32_t slot = XgHandle_AskSlot(h);
    volatile uint8_t gen = XgHandle_AskGen(h);
    volatile uint32_t part = XgHandle_AskPartition(h);
    (void)slot;
    (void)gen;
    (void)part;
}

xgbench::Timing benchHandle() {
    return xgbench::Sample(&opHandle, kHandleIters, 7);
}

/* ── 错误码分段与文本查表 ───────────────────────────────────────────────── */
void opStatus() {
    volatile int32_t seg = XgStatus_Segment(XG_DRAW_IMAGE_DECODE);
    volatile int32_t num = XgStatus_Number(XG_DRAW_IMAGE_DECODE);
    const char* t = XgStatus_Text(XG_DRAW_IMAGE_DECODE);
    volatile size_t len = strlen(t);
    (void)seg;
    (void)num;
    (void)len;
}

xgbench::Timing benchStatus() {
    return xgbench::Sample(&opStatus, kStatusIters, 7);
}

/* ── Arena 分配 ─────────────────────────────────────────────────────────── */
XgArena* gArena = nullptr;

void opArena() {
    void* p = nullptr;
    (void)XgArena_Alloc(gArena, 64, &p);
}

xgbench::Timing benchArena() {
    if (gArena == nullptr) {
        if (XgArena_Create(64u * 1024u * 1024u, &gArena) != XG_OK) {
            gArena = nullptr;
        }
    }
    if (gArena == nullptr) {
        return xgbench::Timing{};
    }
    return xgbench::Sample(&opArena, kArenaIters, 7);
}

/* ── 通用堆分配（注入分配器路径） ───────────────────────────────────────── */
void opMemAlloc() {
    void* p = nullptr;
    (void)XgMem_Alloc(64, &p);
    XgMem_Free(p);
}

xgbench::Timing benchMemAlloc() {
    return xgbench::Sample(&opMemAlloc, kMemAllocIters, 7);
}

/* ── 线程 id 查询 ───────────────────────────────────────────────────────── */
void opThread() {
    volatile XgThreadId id = XgThread_Current();
    (void)id;
}

xgbench::Timing benchThread() {
    return xgbench::Sample(&opThread, kThreadIters, 7);
}

/* ── Arena 帧级临时数据（alloc ×N → reset） ──────────────────────────────
 *
 *  L2（路径展开、图像解码）与 L4（命令录制、光栅）的中间数据都走 Arena：
 *  "渲染帧的中间数据量大而短命……Arena 整体释放把'泄漏'从一类 bug 变成不可能"
 *  （11 篇 / Core/Mem.h 说明）。故这是 L2/L4 的**承重路径**，先测它。
 */
XgArena* gFrameArena = nullptr;

void opArenaReset() {
    void* p = nullptr;
    (void)XgArena_Alloc(gFrameArena, 256, &p);
    (void)XgArena_Alloc(gFrameArena, 256, &p);
    (void)XgArena_Alloc(gFrameArena, 256, &p);
    XgArena_Reset(gFrameArena);
}

xgbench::Timing benchArenaReset() {
    if (gFrameArena == nullptr) {
        if (XgArena_Create(16u * 1024u * 1024u, &gFrameArena) != XG_OK) {
            gFrameArena = nullptr;
        }
    }
    if (gFrameArena == nullptr) {
        return xgbench::Timing{};
    }
    return xgbench::Sample(&opArenaReset, kArenaResetIters, 7);
}

/* ── 缓冲增长（realloc） ──────────────────────────────────────────────────
 *
 *  L2/L4 的图像缓冲、命令缓冲、字形轮廓缓冲都是"边填边长"的：realloc 路径的
 *  代价（拷贝量、碎片）直接决定大图与大文本的首帧时间。
 */
void opMemRealloc() {
    void* p = nullptr;
    (void)XgMem_Alloc(64, &p);
    (void)XgMem_Realloc(p, 1024, &p);
    XgMem_Free(p);
}

xgbench::Timing benchMemRealloc() {
    return xgbench::Sample(&opMemRealloc, kReallocIters, 7);
}

/* ── 诊断输出（工具的输入流） ────────────────────────────────────────────
 *
 *  引擎配套工具的判据是"输入 = 引擎自身状态"（26 篇 §0）：诊断记录就是工具
 *  的输入流。诊断不能是慢路径——否则错误风暴会把引擎拖垮。
 */
void onDiag(const XgDiagRecord* record, void* user) {
    (void)record;
    (void)user;
}

void opDiag() {
    XgDiag_Emit(XG_DIAG_WARN, XG_BAD_PARAM, "bench", "Main.cpp", 1);
}

xgbench::Timing benchDiag() {
    (void)XgDiag_SetHandler(&onDiag, nullptr);
    return xgbench::Sample(&opDiag, kDiagIters, 7);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  L2 / L4 套件（真实测量）
 *
 *  ⚠ 下面三套件**测的是引擎**（src/Draw/、src/Render/ 的真实实现），不是
 *    演示实现。公共面（include/XGUI/ 下的头）是冻结 ABI 面，本文件**只读**。
 * ═══════════════════════════════════════════════════════════════════════════ */

/* ── 迭代次数（依据：让每轮落在 30–120 ms，与既有 L0 套件同量级） ──────────
 *
 *  基准框架每轮跑 `iterations` 次调用，取 7 轮的 min。轮时太短 ⇒ 机器抖动
 *  占比大（离散度被噪声淹没，trusted 判 NO）；太长 ⇒ 门禁跑得慢。
 *  故按**实测单次调用耗时**反推（见各套件的实测值）：
 *    · 绘制原语 ≈ 3.7 µs/次  ⇒ 25000 次 ≈ 93 ms/轮；
 *    · 命令录制 ≈ 0.30 µs/次 ⇒ 100000 次 ≈ 30 ms/轮；
 *    · CPU 光栅 ≈ 552 µs/次  ⇒ 200 次 ≈ 110 ms/轮。
 */
constexpr uint64_t kDrawIters = 25000;
constexpr uint64_t kPaintIters = 100000;
constexpr uint64_t kRasterIters = 200;

/* ── L2/L4 共享 Arena（arena-scoped 所有权；进程级单例） ───────────────────
 *
 *  用**函数内静态对象**而非全局变量：静态全局可变状态会让"谁在改它"无从追溯，
 *  且基准的并发/复入行为不可判定。
 */
struct ArenaHolder {
    XgArena* arena;
    ArenaHolder() : arena(nullptr) { (void)XgArena_Create(0u, &arena); }
    ~ArenaHolder() {
        if (arena != nullptr) {
            XgArena_Destroy(arena);
            arena = nullptr;
        }
    }
};

/// 取 L2/L4 载荷的承载 Arena（首次调用时创建，进程退出时整体释放）。
XgArena* BenchArena() {
    static ArenaHolder holder;
    return holder.arena;
}

/* ── 不变量断言计数（每个套件一份） ─────────────────────────────────────── */
struct CheckTally {
    uint32_t total;   ///< 断言总次数
    uint32_t failed;  ///< 失败次数
};

CheckTally& DrawTally() {
    static CheckTally t{0u, 0u};
    return t;
}

CheckTally& PaintTally() {
    static CheckTally t{0u, 0u};
    return t;
}

CheckTally& RasterTally() {
    static CheckTally t{0u, 0u};
    return t;
}

/// 断言并计数。
/// ⚠ 失败**只计数不中止**：中止会让基准进程崩溃，掩盖其它套件的信息；
///   作废由套件函数在采样结束后统一处理（返回 0 + 打印 WARN）。
/// ⚠ 名字**不叫 XG_CHECK**：那是内核诊断头里的"不变式断言并返回状态"
///   （include/XGUI/Core/Diag.h），语义完全不同，重名会遮蔽它。
#define XG_BENCH_ASSERT(tally, cond)           \
    do {                                      \
        ++(tally).total;                      \
        if (!(cond)) {                        \
            ++(tally).failed;                 \
        }                                     \
    } while (0)

/// 浮点近似相等（容差 0.01 用户单位；路径用 SDF16.16 定点存储，量化误差 <= 1.5e-5）。
bool NearF(float a, float b) {
    const float d = a - b;
    return (d < 0.0f ? -d : d) <= 0.01f;
}

/// 圆角矩形路径（四段三次贝塞尔逼近 1/4 圆弧；控制点全部落在矩形边界上）。
///
/// ⇒ **控制点包围盒恰为该矩形**（XgPath_GetBounds 的语义），这条性质被
///   bench_draw_primitive 当作可核对的不变量使用。
XgStatus BuildRoundedRect(XgPath* path, float x, float y, float w, float h, float r) {
    const float k = 0.5523f;  /* 三次贝塞尔逼近 1/4 圆的经典系数 */
    XgStatus st = XgPath_MoveTo(path, x + r, y);
    if (st != XG_OK) { return st; }
    st = XgPath_LineTo(path, x + w - r, y);
    if (st != XG_OK) { return st; }
    st = XgPath_CubicTo(path, x + w - r + k * r, y, x + w, y + r - k * r, x + w, y + r);
    if (st != XG_OK) { return st; }
    st = XgPath_LineTo(path, x + w, y + h - r);
    if (st != XG_OK) { return st; }
    st = XgPath_CubicTo(path, x + w, y + h - r + k * r, x + w - r + k * r, y + h, x + w - r, y + h);
    if (st != XG_OK) { return st; }
    st = XgPath_LineTo(path, x + r, y + h);
    if (st != XG_OK) { return st; }
    st = XgPath_CubicTo(path, x + r - k * r, y + h, x, y + h - r + k * r, x, y + h - r);
    if (st != XG_OK) { return st; }
    st = XgPath_LineTo(path, x, y + r);
    if (st != XG_OK) { return st; }
    st = XgPath_CubicTo(path, x, y + r - k * r, x + r - k * r, y, x + r, y);
    if (st != XG_OK) { return st; }
    return XgPath_Close(path);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  bench_draw_primitive —— L2 绘制原语（路径 / 画刷 / 混合 / 抗锯齿）
 * ═══════════════════════════════════════════════════════════════════════════ */

constexpr float kPathX = 40.0f;
constexpr float kPathY = 40.0f;
constexpr float kPathW = 300.0f;
constexpr float kPathH = 200.0f;
constexpr float kPathR = 24.0f;
/// 圆角矩形的段数：MOVE, LINE, CUBIC, LINE, CUBIC, LINE, CUBIC, LINE, CUBIC, CLOSE。
constexpr uint32_t kPathSegments = 10u;
/// 抗锯齿子扫描线权重之和（AA.h 不变式：恒为 256）。
constexpr uint32_t kAaWeightSum = 256u;

struct DrawScene {
    XgPath*  path = nullptr;        ///< 被测路径（圆角矩形）
    XgPath*  transformed = nullptr; ///< 变换派生路径
    XgPath*  simplified = nullptr;  ///< 简化派生路径
    XgBrush* solid = nullptr;       ///< 实色画刷
    XgBrush* gradient = nullptr;    ///< 线性渐变画刷
    XgPen*   pen = nullptr;         ///< 画笔
    XgMatrix3 matrix{};             ///< 变换矩阵（平移）
    XgColor  solidColor{};          ///< 实色（预乘）
    XgGradientStop stops[2]{};      ///< 渐变停靠点
    bool ready = false;
};

void InitDrawScene(DrawScene& s) {
    XgArena* arena = BenchArena();
    if (arena == nullptr) {
        return;
    }
    (void)XgPath_Create(arena, &s.path);
    (void)BuildRoundedRect(s.path, kPathX, kPathY, kPathW, kPathH, kPathR);
    (void)XgPath_Create(arena, &s.transformed);
    (void)XgPath_Create(arena, &s.simplified);

    s.solidColor = XgColor_FromRgba(220u, 80u, 40u, 255u);
    (void)XgBrush_CreateSolid(arena, &s.solidColor, &s.solid);

    s.stops[0].pos = 0.0f;
    s.stops[0].color = XgColor_FromRgba(64u, 156u, 255u, 255u);
    s.stops[1].pos = 1.0f;
    s.stops[1].color = XgColor_FromRgba(156u, 64u, 255u, 255u);
    XgLinearGradient grad{};
    grad.start = XgPointF{0.0f, 0.0f};
    grad.end = XgPointF{kPathW, kPathH};
    grad.stops = s.stops;  /* borrowed；创建时拷贝 */
    grad.stopCount = 2u;
    grad.spread = XG_SPREAD_PAD;
    (void)XgMatrix3_InitIdentity(&grad.localToUser);
    (void)XgBrush_CreateLinear(arena, &grad, &s.gradient);

    XgStrokeOpts opts{};
    opts.structSize = static_cast<int32_t>(sizeof(XgStrokeOpts));
    opts.widthMode = XG_STROKE_WIDTH_USER;
    opts.join = XG_JOIN_ROUND;
    opts.cap = XG_CAP_ROUND;
    opts.miterLimit = 4.0f;
    opts.flags = 0u;
    (void)XgPen_Create(arena, &opts, &s.pen);
    (void)XgPen_SetWidth(s.pen, 3.0f);

    (void)XgMatrix3_MakeTranslate(11.0f, 13.0f, &s.matrix);
    s.ready = true;
}

DrawScene& DrawSceneRef() {
    static DrawScene scene;
    if (!scene.ready) {
        InitDrawScene(scene);
    }
    return scene;
}

/// 一次"绘制原语"操作：路径度量 + 画刷查询 + 混合查表 + 抗锯齿查表 + 颜色换算。
///
/// **可核对的不变量（每次调用都断言）**：
///   ① 圆角矩形的控制点包围盒恰为 (kPathX, kPathY, kPathW, kPathH)；
///   ② 段数恰为 10，末段动词为 CLOSE；
///   ③ 路径自比较相等（相等的路径必得相同哈希——Path.h 的不变式）；
///   ④ 圆心在路径内、路径外一点不在路径内；
///   ⑤ 抗锯齿子扫描线权重之和 == 256，覆盖率 256 钳到 255（AA.h 不变式）；
///   ⑥ SOURCE_OVER 的 Porter-Duff 系数为 (fs=1, fb=0)（Blend.h §9.1 表）；
///   ⑦ 实色画刷读回的颜色与写入的完全一致；渐变画刷读回 2 个停靠点与轴端点；
///   ⑧ 预乘不变式：直通道 <= alpha。
void opDrawPrimitive() {
    DrawScene& s = DrawSceneRef();
    CheckTally& tally = DrawTally();

    /* ① 路径包围盒（控制点 bbox） */
    XgRectF bounds{};
    XG_BENCH_ASSERT(tally, XgPath_GetBounds(s.path, &bounds) == XG_OK);
    XG_BENCH_ASSERT(tally, NearF(bounds.origin.x, kPathX) && NearF(bounds.origin.y, kPathY) &&
                      NearF(bounds.size.width, kPathW) && NearF(bounds.size.height, kPathH));
    XgRectF tight{};
    XG_BENCH_ASSERT(tally, XgPath_GetTightBounds(s.path, &tight) == XG_OK);
    XG_BENCH_ASSERT(tally, NearF(tight.origin.x, kPathX) && NearF(tight.origin.y, kPathY) &&
                      NearF(tight.size.width, kPathW) && NearF(tight.size.height, kPathH));

    /* ② 段数与末段动词 */
    uint32_t segs = 0u;
    XG_BENCH_ASSERT(tally, XgPath_AskSegmentCount(s.path, &segs) == XG_OK);
    XG_BENCH_ASSERT(tally, segs == kPathSegments);
    XgPathVerb verb = XG_PATH_VERB_MOVE;
    uint32_t ptCount = 0u;
    XG_BENCH_ASSERT(tally, XgPath_AskSegment(s.path, segs - 1u, &verb, &ptCount) == XG_OK);
    XG_BENCH_ASSERT(tally, verb == XG_PATH_VERB_CLOSE && ptCount == 0u);
    XgPointF pt{};
    XG_BENCH_ASSERT(tally, XgPath_AskPoint(s.path, 0u, &pt) == XG_OK);
    XG_BENCH_ASSERT(tally, NearF(pt.x, kPathX + kPathR) && NearF(pt.y, kPathY));

    /* ③ 相等 ⇒ 同哈希 */
    const uint32_t hash = XgPath_Hash(s.path);
    XG_BENCH_ASSERT(tally, XgPath_Equal(s.path, s.path));
    XG_BENCH_ASSERT(tally, XgPath_Hash(s.path) == hash);

    /* ④ 命中测试 */
    XG_BENCH_ASSERT(tally, XgPath_Contains(s.path, kPathX + kPathW * 0.5f, kPathY + kPathH * 0.5f));
    XG_BENCH_ASSERT(tally, !XgPath_Contains(s.path, kPathX - 5.0f, kPathY - 5.0f));

    /* ⑤ 派生路径：变换 / 简化（派生路径的内容被整体替换，不改源路径） */
    XG_BENCH_ASSERT(tally, XgPath_Transform(s.path, &s.matrix, s.transformed) == XG_OK);
    XG_BENCH_ASSERT(tally, XgPath_Simplify(s.path, 0.25f, s.simplified) == XG_OK);
    XgRectF moved{};
    XG_BENCH_ASSERT(tally, XgPath_GetBounds(s.transformed, &moved) == XG_OK);
    XG_BENCH_ASSERT(tally, NearF(moved.origin.x, kPathX + 11.0f) &&
                      NearF(moved.origin.y, kPathY + 13.0f));

    /* ⑥ 画刷：类型 / 实色 / 渐变参数 / 混合模式 */
    XgBrushType type = XG_BRUSH_SOLID;
    XG_BENCH_ASSERT(tally, XgBrush_AskType(s.solid, &type) == XG_OK);
    XG_BENCH_ASSERT(tally, type == XG_BRUSH_SOLID);
    XgColor readColor{};
    XG_BENCH_ASSERT(tally, XgBrush_AskSolidColor(s.solid, &readColor) == XG_OK);
    XG_BENCH_ASSERT(tally, readColor.r == s.solidColor.r && readColor.g == s.solidColor.g &&
                      readColor.b == s.solidColor.b && readColor.a == s.solidColor.a);
    XgBlendMode brushBlend = XG_BLEND_SOURCE_OVER;
    XG_BENCH_ASSERT(tally, XgBrush_AskBlendMode(s.solid, &brushBlend) == XG_OK);
    XG_BENCH_ASSERT(tally, brushBlend == XG_BLEND_SOURCE_OVER);
    XgLinearGradient grad{};
    XG_BENCH_ASSERT(tally, XgBrush_AskLinearGradient(s.gradient, &grad) == XG_OK);
    XG_BENCH_ASSERT(tally, grad.stopCount == 2u);
    XG_BENCH_ASSERT(tally, NearF(grad.start.x, 0.0f) && NearF(grad.start.y, 0.0f) &&
                      NearF(grad.end.x, kPathW) && NearF(grad.end.y, kPathH));
    XG_BENCH_ASSERT(tally, grad.stops != nullptr && NearF(grad.stops[0].pos, 0.0f) &&
                      NearF(grad.stops[1].pos, 1.0f));

    /* ⑦ 混合：Porter-Duff 系数表与三个分类判定 */
    XgBlendFactors factors{};
    XG_BENCH_ASSERT(tally, XgBlend_QueryFactors(XG_BLEND_SOURCE_OVER, &factors) == XG_OK);
    XG_BENCH_ASSERT(tally, NearF(factors.fs, 1.0f) && NearF(factors.fb, 0.0f));
    XG_BENCH_ASSERT(tally, XgBlend_IsPorterDuff(XG_BLEND_SOURCE_OVER));
    XG_BENCH_ASSERT(tally, !XgBlend_IsSeparable(XG_BLEND_SOURCE_OVER));
    XG_BENCH_ASSERT(tally, !XgBlend_IsNonSeparable(XG_BLEND_SOURCE_OVER));
    XG_BENCH_ASSERT(tally, XgBlend_IsNonSeparable(XG_BLEND_HUE));
    XG_BENCH_ASSERT(tally, XgBlend_Text(XG_BLEND_SOURCE_OVER) != nullptr);

    /* ⑧ 抗锯齿：子扫描线权重之和恒为 256；覆盖率 256 钳到 255 */
    uint8_t weights[XG_AA_SUBSAMPLE_COUNT] = {0u, 0u, 0u, 0u};
    XG_BENCH_ASSERT(tally, XgAA_QuerySubsampleWeights(weights) == XG_OK);
    uint32_t sum = 0u;
    for (uint32_t i = 0u; i < XG_AA_SUBSAMPLE_COUNT; ++i) {
        sum += weights[i];
    }
    XG_BENCH_ASSERT(tally, sum == kAaWeightSum);
    XG_BENCH_ASSERT(tally, XgAlpha_CatchOverflow(256u) == 255u);
    XG_BENCH_ASSERT(tally, XgAlpha_Compose(128u, 128u) == 192u);

    /* ⑨ 颜色：预乘不变式（直通道 <= alpha） */
    const XgColor half = XgColor_FromRgba(200u, 100u, 50u, 128u);
    XG_BENCH_ASSERT(tally, half.r <= half.a && half.g <= half.a && half.b <= half.a);
    XgColor straight{};
    XG_BENCH_ASSERT(tally, XgColor_ToStraight(&half, &straight) == XG_OK);

    /* ⑩ 矩阵：复合与点映射 */
    XgMatrix3 composed{};
    XG_BENCH_ASSERT(tally, XgMatrix3_Multiply(&composed, &s.matrix, &s.matrix) == XG_OK);
    float mx = 0.0f;
    float my = 0.0f;
    XG_BENCH_ASSERT(tally, XgMatrix3_MapPoint(&s.matrix, kPathX, kPathY, &mx, &my) == XG_OK);
    XG_BENCH_ASSERT(tally, NearF(mx, kPathX + 11.0f) && NearF(my, kPathY + 13.0f));

    /* ⑪ 画笔：线宽 / 宽度模式 / 线接线帽 / 虚线（未设置虚线时 count 必为 0） */
    float penWidth = 0.0f;
    XG_BENCH_ASSERT(tally, XgPen_AskWidth(s.pen, &penWidth) == XG_OK);
    XG_BENCH_ASSERT(tally, NearF(penWidth, 3.0f));
    XgStrokeWidthMode widthMode = XG_STROKE_WIDTH_USER;
    XG_BENCH_ASSERT(tally, XgPen_AskWidthMode(s.pen, &widthMode) == XG_OK);
    XG_BENCH_ASSERT(tally, widthMode == XG_STROKE_WIDTH_USER);
    XgLineJoin join = XG_JOIN_MITER;
    XgLineCap cap = XG_CAP_BUTT;
    XG_BENCH_ASSERT(tally, XgPen_AskJoinCap(s.pen, &join, &cap) == XG_OK);
    XG_BENCH_ASSERT(tally, join == XG_JOIN_ROUND && cap == XG_CAP_ROUND);
    XgDashPattern dash{};
    XG_BENCH_ASSERT(tally, XgPen_AskDash(s.pen, &dash) == XG_OK);
    XG_BENCH_ASSERT(tally, dash.count == 0u && dash.dashes == nullptr);
}

xgbench::Timing benchDrawPrimitive() {
    CheckTally& tally = DrawTally();
    const xgbench::Timing t = xgbench::Sample(&opDrawPrimitive, kDrawIters, 7);
    if (tally.failed > 0u) {
        std::printf("#   FAIL: bench_draw_primitive 不变量失败 %u/%u 次 ⇒ 测量作废\n",
                    tally.failed, tally.total);
        return xgbench::Timing{};
    }
    std::printf("#   CHECK: bench_draw_primitive 不变量全部通过（%u 次断言）\n", tally.total);
    return t;
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  bench_paint —— L4 绘制命令录制（PaintSink → PaintCmdStream）
 * ═══════════════════════════════════════════════════════════════════════════ */

/// 模拟一屏的控件数。
constexpr uint32_t kPaintWidgets = 8u;
/// 每个控件的命令数：PUSH_STATE + FILL_RECT + FILL_PATH + POP_STATE。
constexpr uint32_t kPaintCmdsPerWidget = 4u;
/// 一帧的命令总数。
constexpr uint32_t kPaintCmds = kPaintWidgets * kPaintCmdsPerWidget;

struct PaintScene {
    XgPaintSink* sink = nullptr;  ///< 命令接收端
    XgPath*      path = nullptr;  ///< 被填充的路径
    XgBrush*     brush = nullptr; ///< 实色画刷
    XgPaintState state{};         ///< 绘制状态快照
    XgRectI      pathBounds{};    ///< 路径包围盒（设备空间）
    bool ready = false;
};

void InitPaintScene(PaintScene& s) {
    XgArena* arena = BenchArena();
    if (arena == nullptr) {
        return;
    }
    (void)XgPaintSink_Create(arena, &s.sink);
    (void)XgPath_Create(arena, &s.path);
    (void)BuildRoundedRect(s.path, 12.0f, 12.0f, 80.0f, 60.0f, 10.0f);
    const XgColor color = XgColor_FromRgba(70u, 130u, 220u, 255u);
    (void)XgBrush_CreateSolid(arena, &color, &s.brush);

    XgRectF fb{};
    (void)XgPath_GetBounds(s.path, &fb);
    s.pathBounds = XgRectI_Make(static_cast<int32_t>(fb.origin.x),
                                static_cast<int32_t>(fb.origin.y),
                                static_cast<int32_t>(fb.size.width),
                                static_cast<int32_t>(fb.size.height));

    (void)XgMatrix3_InitIdentity(&s.state.transform);
    s.state.brush = nullptr;
    s.state.pen = nullptr;
    s.state.blend = static_cast<uint32_t>(XG_BLEND_SOURCE_OVER);
    s.state.clipId = 0u;  /* 非 0 会让光栅期跳过受其约束的命令 */
    s.state.opacity = 1.0f;
    s.state.aaMode = static_cast<uint32_t>(XG_GEOM_AA_GRAY);
    s.state.flags = 0u;
    s.ready = true;
}

PaintScene& PaintSceneRef() {
    static PaintScene scene;
    if (!scene.ready) {
        InitPaintScene(scene);
    }
    return scene;
}

/// 一次"命令录制"操作：重录一帧（Reset → 逐控件发命令 → 冻结）。
///
/// ⚠ **Reset 保留已分配的容量**（PaintSink.cpp：热路径零分配）⇒ 稳态零分配。
///
/// **可核对的不变量（每次调用都断言）**：
///   ① 接收端计数 == 发出的命令数（kPaintCmds）；
///   ② 冻结后的命令流计数 == 同一数值（两条独立读数互证）；
///   ③ 回读第 0 条：类型为 PUSH_STATE，且状态里的 clipId 为 0；
///   ④ 回读第 1 条：类型为 FILL_RECT，且设备空间矩形与发出时逐字段一致。
void opPaint() {
    PaintScene& s = PaintSceneRef();
    CheckTally& tally = PaintTally();

    (void)XgPaintSink_Reset(s.sink);

    for (uint32_t w = 0u; w < kPaintWidgets; ++w) {
        const int32_t x = static_cast<int32_t>(w) * 24;
        const int32_t y = static_cast<int32_t>(w) * 12;

        XG_BENCH_ASSERT(tally, XgPaintSink_PushState(s.sink, &s.state) == XG_OK);

        XgPaintCmd cmd{};
        cmd.type = XG_PAINT_CMD_FILL_RECT;
        cmd.payload.fillRect.rect = XgRectI_Make(x, y, 20, 16);
        cmd.payload.fillRect.brush = s.brush;
        XG_BENCH_ASSERT(tally, XgPaintSink_Emit(s.sink, &cmd) == XG_OK);

        cmd.type = XG_PAINT_CMD_FILL_PATH;
        cmd.payload.fillPath.path = s.path;
        cmd.payload.fillPath.brush = s.brush;
        cmd.payload.fillPath.bounds = s.pathBounds;
        XG_BENCH_ASSERT(tally, XgPaintSink_Emit(s.sink, &cmd) == XG_OK);

        XG_BENCH_ASSERT(tally, XgPaintSink_PopState(s.sink) == XG_OK);
    }

    XgPaintCmdStream stream{};
    XG_BENCH_ASSERT(tally, XgPaintSink_Freeze(s.sink, &stream) == XG_OK);

    uint32_t sinkCount = 0u;
    XG_BENCH_ASSERT(tally, XgPaintSink_AskCount(s.sink, &sinkCount) == XG_OK);
    uint32_t streamCount = 0u;
    XG_BENCH_ASSERT(tally, XgPaintCmdStream_AskCount(&stream, &streamCount) == XG_OK);
    XG_BENCH_ASSERT(tally, sinkCount == kPaintCmds);
    XG_BENCH_ASSERT(tally, streamCount == kPaintCmds);

    XgPaintCmd first{};
    XG_BENCH_ASSERT(tally, XgPaintCmdStream_Ask(&stream, 0u, &first) == XG_OK);
    XG_BENCH_ASSERT(tally, first.type == XG_PAINT_CMD_PUSH_STATE);
    XG_BENCH_ASSERT(tally, first.payload.state.clipId == 0u);
    XG_BENCH_ASSERT(tally, first.reserved == 0u);

    XgPaintCmd second{};
    XG_BENCH_ASSERT(tally, XgPaintCmdStream_Ask(&stream, 1u, &second) == XG_OK);
    XG_BENCH_ASSERT(tally, second.type == XG_PAINT_CMD_FILL_RECT);
    XG_BENCH_ASSERT(tally, second.payload.fillRect.rect.origin.x == 0 &&
                      second.payload.fillRect.rect.origin.y == 0 &&
                      second.payload.fillRect.rect.size.width == 20 &&
                      second.payload.fillRect.rect.size.height == 16);
    XG_BENCH_ASSERT(tally, second.payload.fillRect.brush == s.brush);
}

xgbench::Timing benchPaint() {
    CheckTally& tally = PaintTally();
    const xgbench::Timing t = xgbench::Sample(&opPaint, kPaintIters, 7);
    if (tally.failed > 0u) {
        std::printf("#   FAIL: bench_paint 不变量失败 %u/%u 次 ⇒ 测量作废\n",
                    tally.failed, tally.total);
        return xgbench::Timing{};
    }
    std::printf("#   CHECK: bench_paint 不变量全部通过（%u 次断言）\n", tally.total);
    return t;
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  bench_raster_cpu —— L4 CPU 光栅（命令流 → 设备像素）
 * ═══════════════════════════════════════════════════════════════════════════ */

constexpr int32_t kRasterW = 256;
constexpr int32_t kRasterH = 256;
/// 实色矩形（与其它图形**不重叠**⇒ 其像素数可被几何面积精确核对）。
constexpr int32_t kRasterRectX = 0;
constexpr int32_t kRasterRectY = 0;
constexpr int32_t kRasterRectW = 64;
constexpr int32_t kRasterRectH = 64;
/// 圆角矩形路径（填充）。
constexpr float kRasterPathX = 80.0f;
constexpr float kRasterPathY = 10.0f;
constexpr float kRasterPathW = 90.0f;
constexpr float kRasterPathH = 80.0f;
constexpr float kRasterPathR = 16.0f;
/// 三角形路径（描边）。
constexpr float kRasterTriX = 100.0f;
constexpr float kRasterTriY = 120.0f;
constexpr float kRasterTriW = 120.0f;
constexpr float kRasterTriH = 100.0f;
/// 探针点（逐字节可核对）。
constexpr int32_t kProbeRectX = kRasterRectX + kRasterRectW / 2;  /* 32 */
constexpr int32_t kProbeRectY = kRasterRectY + kRasterRectH / 2;  /* 32 */
constexpr int32_t kProbePathX = static_cast<int32_t>(kRasterPathX + kRasterPathW * 0.5f);
constexpr int32_t kProbePathY = static_cast<int32_t>(kRasterPathY + kRasterPathH * 0.5f);
constexpr int32_t kProbeBgX = 4;   /* 背景（任何图形都没覆盖） */
constexpr int32_t kProbeBgY = 250;

struct RasterScene {
    XgArena*       arena = nullptr;
    uint8_t*       pixels = nullptr;  ///< 离屏像素缓冲（引擎分配器）
    XgPixmap       target{};          ///< 目标位图
    XgPaintSink*   sink = nullptr;    ///< 录制端
    XgPaintCmdStream stream{};        ///< 冻结后的命令流
    XgColor        rectColor{};       ///< 矩形颜色（预乘）
    XgColor        pathColor{};       ///< 圆角矩形颜色（预乘）
    XgColor        strokeColor{};     ///< 描边颜色（预乘）
    bool           attempted = false;  ///< 是否已尝试初始化
    bool           ready = false;

    /// 归还像素缓冲（引擎分配器；进程退出时执行）。
    ~RasterScene() {
        if (pixels != nullptr) {
            XgMem_Free(pixels);
            pixels = nullptr;
        }
    }
};

/// 目标位图中某点是否与给定颜色**逐字节相等**。
bool PixelIs(const XgPixmap* pm, int32_t x, int32_t y, const XgColor* color) {
    if (pm == nullptr || pm->pixels == nullptr || color == nullptr) {
        return false;
    }
    if (x < 0 || y < 0 || x >= pm->width || y >= pm->height) {
        return false;
    }
    const uint8_t* px = pm->pixels + static_cast<size_t>(y) * static_cast<size_t>(pm->stride) +
                        static_cast<size_t>(x) * 4u;
    return px[0] == color->r && px[1] == color->g && px[2] == color->b && px[3] == color->a;
}

/// 统计目标位图给定区域内与给定颜色**逐字节相等**的像素数。
int64_t CountPixels(const XgPixmap* pm, int32_t x, int32_t y, int32_t w, int32_t h,
                    const XgColor* color) {
    if (pm == nullptr || pm->pixels == nullptr || color == nullptr) {
        return -1;
    }
    int64_t n = 0;
    for (int32_t row = y; row < y + h; ++row) {
        if (row < 0 || row >= pm->height) {
            continue;
        }
        const uint8_t* base = pm->pixels + static_cast<size_t>(row) * static_cast<size_t>(pm->stride);
        for (int32_t col = x; col < x + w; ++col) {
            if (col < 0 || col >= pm->width) {
                continue;
            }
            const uint8_t* px = base + static_cast<size_t>(col) * 4u;
            if (px[0] == color->r && px[1] == color->g && px[2] == color->b &&
                px[3] == color->a) {
                ++n;
            }
        }
    }
    return n;
}

void InitRasterScene(RasterScene& s) {
    XgArena* arena = BenchArena();
    if (arena == nullptr) {
        return;
    }
    s.arena = arena;

    const size_t bytes = static_cast<size_t>(kRasterW) * static_cast<size_t>(kRasterH) * 4u;
    void* mem = nullptr;
    if (XgMem_Alloc(bytes, &mem) != XG_OK) {
        return;
    }
    s.pixels = static_cast<uint8_t*>(mem);
    std::memset(s.pixels, 0, bytes);
    s.target.pixels = s.pixels;
    s.target.width = kRasterW;
    s.target.height = kRasterH;
    s.target.stride = kRasterW * 4;
    s.target.format = XG_TEXFMT_RGBA8;

    s.rectColor = XgColor_FromRgba(200u, 40u, 30u, 255u);
    s.pathColor = XgColor_FromRgba(30u, 200u, 90u, 255u);
    s.strokeColor = XgColor_FromRgba(250u, 240u, 60u, 255u);

    XgBrush* rectBrush = nullptr;
    XgBrush* pathBrush = nullptr;
    XgBrush* strokeBrush = nullptr;
    (void)XgBrush_CreateSolid(arena, &s.rectColor, &rectBrush);
    (void)XgBrush_CreateSolid(arena, &s.pathColor, &pathBrush);
    (void)XgBrush_CreateSolid(arena, &s.strokeColor, &strokeBrush);

    XgPath* roundRect = nullptr;
    (void)XgPath_Create(arena, &roundRect);
    (void)BuildRoundedRect(roundRect, kRasterPathX, kRasterPathY, kRasterPathW, kRasterPathH,
                            kRasterPathR);
    XgPath* triangle = nullptr;
    (void)XgPath_Create(arena, &triangle);
    (void)XgPath_MoveTo(triangle, kRasterTriX, kRasterTriY);
    (void)XgPath_LineTo(triangle, kRasterTriX + kRasterTriW, kRasterTriY);
    (void)XgPath_LineTo(triangle, kRasterTriX + kRasterTriW * 0.5f, kRasterTriY + kRasterTriH);
    (void)XgPath_Close(triangle);

    XgPen* pen = nullptr;
    XgStrokeOpts opts{};
    opts.structSize = static_cast<int32_t>(sizeof(XgStrokeOpts));
    opts.widthMode = XG_STROKE_WIDTH_DEVICE;
    opts.join = XG_JOIN_ROUND;
    opts.cap = XG_CAP_ROUND;
    opts.miterLimit = 4.0f;
    opts.flags = 0u;
    (void)XgPen_Create(arena, &opts, &pen);
    (void)XgPen_SetWidth(pen, 6.0f);

    (void)XgPaintSink_Create(arena, &s.sink);

    XgPaintState state{};
    (void)XgMatrix3_InitIdentity(&state.transform);
    state.brush = nullptr;
    state.pen = nullptr;
    state.blend = static_cast<uint32_t>(XG_BLEND_SOURCE_OVER);
    state.clipId = 0u;
    state.opacity = 1.0f;
    state.aaMode = static_cast<uint32_t>(XG_GEOM_AA_GRAY);
    state.flags = 0u;
    (void)XgPaintSink_PushState(s.sink, &state);

    XgPaintCmd cmd{};
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect =
        XgRectI_Make(kRasterRectX, kRasterRectY, kRasterRectW, kRasterRectH);
    cmd.payload.fillRect.brush = rectBrush;
    (void)XgPaintSink_Emit(s.sink, &cmd);

    XgRectF pb{};
    (void)XgPath_GetBounds(roundRect, &pb);
    cmd.type = XG_PAINT_CMD_FILL_PATH;
    cmd.payload.fillPath.path = roundRect;
    cmd.payload.fillPath.brush = pathBrush;
    cmd.payload.fillPath.bounds =
        XgRectI_Make(static_cast<int32_t>(pb.origin.x), static_cast<int32_t>(pb.origin.y),
                     static_cast<int32_t>(pb.size.width), static_cast<int32_t>(pb.size.height));
    (void)XgPaintSink_Emit(s.sink, &cmd);

    XgRectF tb{};
    (void)XgPath_GetBounds(triangle, &tb);
    cmd.type = XG_PAINT_CMD_STROKE_PATH;
    cmd.payload.strokePath.path = triangle;
    cmd.payload.strokePath.pen = pen;
    cmd.payload.strokePath.brush = strokeBrush;
    cmd.payload.strokePath.bounds =
        XgRectI_Make(static_cast<int32_t>(tb.origin.x), static_cast<int32_t>(tb.origin.y),
                     static_cast<int32_t>(tb.size.width), static_cast<int32_t>(tb.size.height));
    (void)XgPaintSink_Emit(s.sink, &cmd);

    (void)XgPaintSink_PopState(s.sink);
    (void)XgPaintSink_Freeze(s.sink, &s.stream);
    s.ready = true;
}

RasterScene& RasterSceneRef() {
    static RasterScene scene;
    if (!scene.attempted) {
        scene.attempted = true;
        InitRasterScene(scene);
    }
    return scene;
}

/// 一次"CPU 光栅"操作：把冻结的命令流光栅到离屏目标位图。
///
/// ⚠ 目标位图**不清空**：光栅器的职责是"把命令画上去"，清屏是平台表面的
///   职责。实色矩形与其它图形不重叠且源为不透明 ⇒ 矩形区域的像素**逐轮恒等**
///   （Porter-Duff SOURCE_OVER 在 αs=1 时 fb=0，目标像素不参与合成）。
///
/// **可核对的不变量（每次调用都断言）**：
///   ① 光栅返回 XG_OK；
///   ② 实色矩形的覆盖像素数 **恰等于其几何面积**（64×64 = 4096）——"光栅输出
///      像素与几何面积相符"；
///   ③ 矩形中心像素逐字节等于矩形颜色；
///   ④ 圆角矩形中心像素逐字节等于其颜色（证明路径真的被填充了）；
///   ⑤ 背景探针点仍为全透明（光栅没有溢出到图形之外）；
///   ⑥ 统计量自洽：blendedPixels > 0、spanCount > 0、blendedPixels <= 总像素数。
void opRasterCpu() {
    RasterScene& s = RasterSceneRef();
    CheckTally& tally = RasterTally();

    XgRasterStats stats{};
    const XgStatus st = XgCpuRaster_Rasterize(&s.stream, &s.target, &stats);
    XG_BENCH_ASSERT(tally, st == XG_OK);
    if (st != XG_OK) {
        return;
    }

    /* ② 光栅输出像素数 == 几何面积 */
    const int64_t rectPixels =
        CountPixels(&s.target, kRasterRectX, kRasterRectY, kRasterRectW, kRasterRectH,
                    &s.rectColor);
    XG_BENCH_ASSERT(tally, rectPixels ==
                      static_cast<int64_t>(kRasterRectW) * static_cast<int64_t>(kRasterRectH));

    /* ③④⑤ 探针点逐字节核对 */
    XG_BENCH_ASSERT(tally, PixelIs(&s.target, kProbeRectX, kProbeRectY, &s.rectColor));
    XG_BENCH_ASSERT(tally, PixelIs(&s.target, kProbePathX, kProbePathY, &s.pathColor));
    const uint8_t* bg = s.target.pixels +
                        static_cast<size_t>(kProbeBgY) * static_cast<size_t>(s.target.stride) +
                        static_cast<size_t>(kProbeBgX) * 4u;
    XG_BENCH_ASSERT(tally, bg[0] == 0u && bg[1] == 0u && bg[2] == 0u && bg[3] == 0u);

    /* ⑥ 统计量自洽 */
    const int64_t totalPixels = static_cast<int64_t>(kRasterW) * static_cast<int64_t>(kRasterH);
    XG_BENCH_ASSERT(tally, stats.blendedPixels > 0 && stats.blendedPixels <= totalPixels);
    XG_BENCH_ASSERT(tally, stats.spanCount > 0);
    XG_BENCH_ASSERT(tally, stats.pixelCount > 0 && stats.pixelCount <= totalPixels);
}

xgbench::Timing benchRasterCpu() {
    CheckTally& tally = RasterTally();
    const xgbench::Timing t = xgbench::Sample(&opRasterCpu, kRasterIters, 7);
    if (tally.failed > 0u) {
        std::printf("#   FAIL: bench_raster_cpu 不变量失败 %u/%u 次 ⇒ 测量作废\n",
                    tally.failed, tally.total);
        return xgbench::Timing{};
    }
    std::printf("#   CHECK: bench_raster_cpu 不变量全部通过（%u 次断言）\n", tally.total);
    return t;
}

} // namespace

int main(int argc, char** argv) {
    std::string filter;
    if (argc > 1) {
        filter = argv[1];
    }

    xgbench::Register("core_handle_roundtrip", &benchHandle, kHandleIters);
    xgbench::Register("core_status_lookup", &benchStatus, kStatusIters);
    xgbench::Register("core_arena_alloc", &benchArena, kArenaIters);
    xgbench::Register("core_mem_alloc_free", &benchMemAlloc, kMemAllocIters);
    xgbench::Register("core_thread_current", &benchThread, kThreadIters);
    xgbench::Register("core_arena_alloc_reset", &benchArenaReset, kArenaResetIters);
    xgbench::Register("core_mem_realloc", &benchMemRealloc, kReallocIters);
    xgbench::Register("core_diag_emit", &benchDiag, kDiagIters);

    /* ── L2 / L4 套件（真实测量；走 src/Draw、src/Render 的真实实现） ────────
     *
     *  **为什么从"跳过"改成"测量"**：rev2 的跳过理由点名了
     *  src/Stubs/draw_stubs.cpp 与 src/Stubs/render_stubs.cpp，而**这两个文件
     *  并不存在**（src/Stubs/ 下只有 platform_stubs.cpp）；且 L2/L4 早已落地
     *  （src/Draw/、src/Render/ 下是真实实现，逐一统计 XG_NOT_IMPLEMENTED
     *  只剩 Path 的布尔并集与 SceneGraph 注释各一处）。⇒ "尚未落地/仅骨架桩"
     *  已过期，按纪律改为**真实测量**。
     *
     *  每个套件的每次调用都断言可核对的不变量（见各 op 的注释）；断言失败即
     *  作废该套件的测量并打印 WARN——**绝不产出无法核对的数字**。
     */
    xgbench::Register("bench_draw_primitive", &benchDrawPrimitive, kDrawIters);
    xgbench::Register("bench_paint", &benchPaint, kPaintIters);
    xgbench::Register("bench_raster_cpu", &benchRasterCpu, kRasterIters);

    const int rc = xgbench::Run(filter);

    if (gArena != nullptr) {
        XgArena_Destroy(gArena);
        gArena = nullptr;
    }
    if (gFrameArena != nullptr) {
        XgArena_Destroy(gFrameArena);
        gFrameArena = nullptr;
    }
    return rc;
}
