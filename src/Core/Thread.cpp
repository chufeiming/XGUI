/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Thread.cpp
 *  模块:   core（L0 底座） / thread（线程标识与亲和性）
 *  职责:   线程 id 分配、名称登记与亲和断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **线程 id 用线程局部惰性分配，不读 OS 句柄**：OS 线程 id 会被复用
 *      （pthread_t / HANDLE 都不保证不复用），而本内核的亲和性记录以 id 为键，
 *      复用会导致"旧线程的亲和记录被新线程继承"这类极难排查的串扰。
 *      故 id 由内核单调分配、永不复用（代价：id 会单调增长，64 位足够）。
 *
 *      **名称存全局表 + 锁**：名称是低频写（设置一次）、高频读（诊断转储），
 *      用读写锁或普通互斥均可；此处用互斥，量级远小于诊断本身。
 *------------------------------------------------------------------------------
 *  依赖:   core/thread
 *  导出:   XgThread_Current/Main/IsMain/SetName/Name/AssertAffinity
 *  不变量: id 单调递增且不复用；名字在进程内唯一绑定到 id
 *  线程:   thread-safe
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#include "XGUI/Core/Thread.h"

#include <stdio.h>
#include <string.h>

#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>

namespace {

std::atomic<uint64_t> gNextThreadId{1};
std::atomic<XgThreadId> gMainThreadId{XG_THREAD_INVALID};

std::mutex& nameMutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<XgThreadId, std::string>& nameTable() {
    static std::unordered_map<XgThreadId, std::string> t;
    return t;
}

/// 线程局部 id（0 表示"尚未分配"）
thread_local uint64_t tThreadId = 0;
thread_local std::string tThreadName;

} // namespace

XgThreadId XgThread_Current(void) {
    if (tThreadId == 0) {
        const uint64_t id = gNextThreadId.fetch_add(1, std::memory_order_relaxed);
        tThreadId = id;
        if (gMainThreadId.load(std::memory_order_relaxed) == XG_THREAD_INVALID) {
            /* 首个进入的线程即主线程：进程入口线程总是第一个调用本函数的线程。
             * 用 CAS 保证并发下只有一方写入。 */
            uint64_t expected = XG_THREAD_INVALID;
            gMainThreadId.compare_exchange_strong(expected, id, std::memory_order_relaxed);
        }
    }
    return tThreadId;
}

XgThreadId XgThread_Main(void) {
    /* 确保主线程 id 已分配（若调用方就是主线程，此时顺带完成分配） */
    (void)XgThread_Current();
    return gMainThreadId.load(std::memory_order_relaxed);
}

bool XgThread_IsMain(XgThreadId id) {
    return id != XG_THREAD_INVALID && id == XgThread_Main();
}

XgStatus XgThread_SetName(const char* name) {
    if (name == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgThreadId id = XgThread_Current();
    tThreadName = name;
    std::lock_guard<std::mutex> lock(nameMutex());
    nameTable()[id] = tThreadName;
    return XG_OK;
}

XgStatus XgThread_Name(XgThreadId id, char* buf, int32_t cap, int32_t* len) {
    if (buf == nullptr || cap <= 0) {
        return XG_BAD_PARAM;
    }
    std::string name;
    {
        std::lock_guard<std::mutex> lock(nameMutex());
        const auto it = nameTable().find(id);
        if (it == nameTable().end()) {
            return XG_NOT_FOUND;
        }
        name = it->second;
    }
    const size_t n = name.size();
    const size_t copy = (n < static_cast<size_t>(cap) - 1u) ? n : static_cast<size_t>(cap) - 1u;
    memcpy(buf, name.c_str(), copy);
    buf[copy] = '\0';
    if (len != nullptr) {
        *len = static_cast<int32_t>(copy);
    }
    return XG_OK;
}

XgStatus XgThread_AssertAffinity(XgThreadId id) {
    if (id == XG_THREAD_INVALID) {
        /* 无亲和限制（immutable 数据）——放行 */
        return XG_OK;
    }
    if (XgThread_Current() != id) {
        return XG_WRONG_THREAD;
    }
    return XG_OK;
}
