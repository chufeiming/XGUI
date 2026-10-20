/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   tools（性能基准） / bench（入口）
 *  职责:   性能基准进程入口：注册套件、执行、输出报告
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **只测已实现的东西**：当前 L0 Core 已落地，故首版基准覆盖句柄编解码、
 *      错误码查表、Arena 分配、对象表创建/销毁、线程 id 查询五项。
 *      事件派发、布局求解、文本整形等套件随对应层落地**逐批加入**——
 *      基准套件必须与产品代码同源，不能为"看起来有基准"而写演示实现。
 *
 *      **未落地的套件先登记、后实现**：L2 绘制与 L4 渲染目前只有骨架桩
 *      （src/Stubs 下的桩一律返回 XG_NOT_IMPLEMENTED），故相关套件以
 *      `RegisterSkipped` **带原因登记**——测桩没有意义（桩的耗时是桩的耗时，
 *      不是引擎的耗时），而"没登记"与"退化"无法区分。故：**跳过必须可见**。
 *
 *      **退出码恒为 0**：基准失败不判红，回归判定由 `tools/benchgate.py` 负责
 *      （比较基线）。让基准进程自己判红会导致"本机噪声"被误当作回归。
 *------------------------------------------------------------------------------
 *  依赖:   tools/bench、xgui（伞头）
 *  导出:   main
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W0-O130：L0 Core 基准）
 *      2026-10-20  rev2  L2/L4 承重路径套件 + 未落地套件带因跳过（W2-O100）
 *============================================================================*/
#include <cstdio>
#include <cstring>
#include <string>

#include "Bench.h"

extern "C" {
#include "XGUI/XGUI.h"
}

namespace {

/* ── 基准载荷：静态分配，避免基准自身成为分配热点 ───────────────────────── */
constexpr uint64_t kIters = 2000000;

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
    return xgbench::Sample(&opHandle, kIters, 7);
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
    return xgbench::Sample(&opStatus, kIters, 7);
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
    return xgbench::Sample(&opArena, 200000, 7);
}

/* ── 通用堆分配（注入分配器路径） ───────────────────────────────────────── */
void opMemAlloc() {
    void* p = nullptr;
    (void)XgMem_Alloc(64, &p);
    XgMem_Free(p);
}

xgbench::Timing benchMemAlloc() {
    return xgbench::Sample(&opMemAlloc, 500000, 7);
}

/* ── 线程 id 查询 ───────────────────────────────────────────────────────── */
void opThread() {
    volatile XgThreadId id = XgThread_Current();
    (void)id;
}

xgbench::Timing benchThread() {
    return xgbench::Sample(&opThread, kIters, 7);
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
    return xgbench::Sample(&opArenaReset, 100000, 7);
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
    return xgbench::Sample(&opMemRealloc, 200000, 7);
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
    return xgbench::Sample(&opDiag, 200000, 7);
}

} // namespace

int main(int argc, char** argv) {
    std::string filter;
    if (argc > 1) {
        filter = argv[1];
    }

    xgbench::Register("core_handle_roundtrip", &benchHandle, kIters);
    xgbench::Register("core_status_lookup", &benchStatus, kIters);
    xgbench::Register("core_arena_alloc", &benchArena, 200000);
    xgbench::Register("core_mem_alloc_free", &benchMemAlloc, 500000);
    xgbench::Register("core_thread_current", &benchThread, kIters);
    xgbench::Register("core_arena_alloc_reset", &benchArenaReset, 100000);
    xgbench::Register("core_mem_realloc", &benchMemRealloc, 200000);
    xgbench::Register("core_diag_emit", &benchDiag, 200000);

    /* ── 已登记但**尚未落地**的套件（跳过并说明原因） ───────────────────
     *
     *  纪律：套件清单**先登记、后实现**。只登记已实现的套件，会让"这个套件
     *  退化了"与"这个套件从没存在过"无法区分——而两者都是回归。跳过必须
     *  **带原因**且在报告里可见，**不允许静默跳过**（13 篇 §4 同款纪律）。
     *  另：**不测桩**——骨架桩一律返回 XG_NOT_IMPLEMENTED，测它测的是桩，
     *  不是引擎。
     */
    xgbench::RegisterSkipped(
        "bench_draw_primitive",
        "L2 绘制原语（画刷/路径/混合/抗锯齿）尚未落地：src/Stubs/draw_stubs.cpp "
        "全部返回 XG_NOT_IMPLEMENTED，测桩无意义");
    xgbench::RegisterSkipped(
        "bench_paint",
        "L4 绘制命令录制尚未落地：render 层仅骨架桩"
        "（src/Stubs/render_stubs.cpp 返回 XG_NOT_IMPLEMENTED）");
    xgbench::RegisterSkipped(
        "bench_raster_cpu",
        "L4 CPU 光栅尚未落地：CPURaster 仅骨架桩，且无离屏表面可出像素");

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
