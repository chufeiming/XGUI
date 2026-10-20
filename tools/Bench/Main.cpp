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

    const int rc = xgbench::Run(filter);

    if (gArena != nullptr) {
        XgArena_Destroy(gArena);
        gArena = nullptr;
    }
    return rc;
}
