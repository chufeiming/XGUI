/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   tools（引擎配套工具） / memdash（内存看板）
 *  职责:   内存看板的命令行入口：周期采样并输出机器可解析的 JSON
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **看板只经公共面取数**：`XgMem_Stats` / `XgArena_AskUsage` ⇒ 看板显示的
 *      就是宿主能拿到的同一组数（另造一套口径 ⇒ 看板与公共面打架时没人知道该
 *      信谁）。
 *
 *      **输出是 JSON Lines（每行一个对象）**：一行一个采样点 ⇒ 既能被人读
 *      （键名自解释），也能被脚本逐行消费（`jq -c` / `python -c` 皆可）。
 *
 *      **可中断且不留半截产物**：Ctrl-C 立即干净退出（退出码 130）；采样只往
 *      stdout 写整行 ⇒ 行要么完整要么不存在。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/core/mem（公共头）、tools/memdash/MemDash.h
 *  导出:   main
 *  不变量: 采样不修改引擎状态（--arena 模式下的 Arena 分配除外）
 *  线程:   单线程（采样与自检皆单线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（W-B 组：内存看板可运行形态）
 *============================================================================*/
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "XGUI/Core/Mem.h"

#include "MemDash.h"

namespace {

/// Ctrl-C 标志（信号处理里只改这个标志 ⇒ 干净退出）。
volatile std::sig_atomic_t gStop = 0;

void onInterrupt(int /*signal*/) {
    gStop = 1;
}

/// 打印用法。
void printUsage(const char* argv0) {
    std::printf(
        "用法: %s [--once] [--selftest] [--arena] [--interval=<ms>] [--duration=<s>]\n"
        "  --once              只采一次并输出一行 JSON 后退出\n"
        "  --selftest          跑口径自检（判据能红时退出码非 0）\n"
        "  --arena             附带一个内部 Arena（每轮往里放 4 KiB）\n"
        "  --interval=<ms>     采样间隔（默认 1000）\n"
        "  --duration=<s>      运行时长（默认 0 = 一直跑到 Ctrl-C）\n"
        "输出: JSON Lines（每行一个采样对象，键名稳定）\n",
        argv0);
}

/// 解析形如 `--key=value` 的参数；命中返回 true 并把值写入 out。
bool matchOption(const char* arg, const char* key, std::string* out) {
    const size_t len = std::strlen(key);
    if (std::strncmp(arg, key, len) != 0) {
        return false;
    }
    if (arg[len] != '=') {
        return false;
    }
    if (out != nullptr) {
        *out = arg + len + 1;
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    bool once = false;
    bool selftest = false;
    bool withArena = false;
    long intervalMs = 1000;
    long durationSec = 0;

    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        std::string value;
        if (std::strcmp(arg, "--once") == 0) {
            once = true;
        } else if (std::strcmp(arg, "--selftest") == 0) {
            selftest = true;
        } else if (std::strcmp(arg, "--arena") == 0) {
            withArena = true;
        } else if (matchOption(arg, "--interval", &value)) {
            intervalMs = std::strtol(value.c_str(), nullptr, 10);
            if (intervalMs < 10) {
                intervalMs = 10;
            }
        } else if (matchOption(arg, "--duration", &value)) {
            durationSec = std::strtol(value.c_str(), nullptr, 10);
            if (durationSec < 0) {
                durationSec = 0;
            }
        } else if (std::strcmp(arg, "--help") == 0 || std::strcmp(arg, "-h") == 0) {
            printUsage(argv[0]);
            return 0;
        } else {
            std::fprintf(stderr, "未知参数: %s\n", arg);
            printUsage(argv[0]);
            return 2;
        }
    }

    if (selftest) {
        std::vector<memdash::Check> checks;
        const int failures = memdash::runSelfCheck(&checks);
        for (const memdash::Check& c : checks) {
            std::printf("{\"check\":\"%s\",\"ok\":%s,\"detail\":\"%s\"}\n", c.name.c_str(),
                        c.ok ? "true" : "false", c.detail.c_str());
        }
        std::printf("{\"mode\":\"selftest\",\"checks\":%d,\"failures\":%d}\n",
                    static_cast<int>(checks.size()), failures);
        return (failures == 0) ? 0 : 1;
    }

    std::signal(SIGINT, onInterrupt);
    std::signal(SIGTERM, onInterrupt);

    XgArena* arena = nullptr;
    if (withArena) {
        if (XgArena_Create(0, &arena) != XG_OK) {
            std::fprintf(stderr, "memdash: 无法创建 Arena\n");
            return 1;
        }
    }

    const int64_t startedMs = memdash::nowMs();
    int round = 0;
    int rc = 0;
    /* Arena 模式的用量上限：常驻看板不能自己长成一个泄漏源 ⇒ 超过上限就复位
     * （复位后已交出的指针全部失效——本工具不保留任何 Arena 指针）。 */
    constexpr size_t kArenaCapBytes = 1u << 20;
    while (gStop == 0) {
        if (arena != nullptr) {
            /* 每轮往 Arena 里放 4 KiB ⇒ 看板的 Arena 用量/峰值是**动**的 */
            void* scratch = nullptr;
            if (XgArena_Alloc(arena, 4096, &scratch) == XG_OK && scratch != nullptr) {
                std::memset(scratch, 0x5A, 4096);
            }
            size_t used = 0;
            size_t peak = 0;
            XgArena_AskUsage(arena, &used, &peak);
            if (used > kArenaCapBytes) {
                XgArena_Reset(arena);
            }
        }
        const memdash::Sample sample = memdash::takeSample(arena);
        std::printf("%s\n", memdash::toJson(sample).c_str());
        std::fflush(stdout);
        round += 1;
        if (once) {
            break;
        }
        if (durationSec > 0 &&
            (memdash::nowMs() - startedMs) >= static_cast<int64_t>(durationSec) * 1000) {
            break;
        }
        /* 分片睡眠 ⇒ Ctrl-C 能在 100 ms 内被响应（不会睡满整个间隔） */
        long slept = 0;
        while (slept < intervalMs && gStop == 0) {
            const long slice = (intervalMs - slept > 100) ? 100 : (intervalMs - slept);
            std::this_thread::sleep_for(std::chrono::milliseconds(slice));
            slept += slice;
        }
    }

    if (arena != nullptr) {
        XgArena_Destroy(arena);
    }
    if (gStop != 0) {
        std::fprintf(stderr, "memdash: 已中断（采样 %d 轮）\n", round);
        rc = 130;
    }
    return rc;
}
