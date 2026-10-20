/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Store.cpp
 *  模块:   core（L0 底座） / store（内部对象表）
 *  职责:   进程级对象表的槽位分配、世代号回收与句柄解析
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **进程级单例 + 互斥保护**：对象表是进程级的唯一可变全局状态。01 篇的
 *      "禁静态全局可变状态"规则在此有一处**刻意的例外**，理由已登记于
 *      Store.h 的文件头（GUI 对象天然属于应用而非会话）。为守住该例外，
 *      本文件对**所有**进出路径加锁，且锁粒度是"一次操作"，不跨调用持有。
 *
 *      **世代号饱和时换槽而非回绕**：见 Store.h 文件头说明。回绕会让旧句柄
 *      重新变"有效"，ABA 防护失效——这是"安静地指向了另一个对象"，比崩溃更糟。
 *------------------------------------------------------------------------------
 *  依赖:   core/internal/store
 *  导出:   XgStore_*
 *  不变量: 见 Store.h 的不变量行
 *  线程:   thread-safe
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#include "Core/Internal/Store.h"

#include <stdlib.h>
#include <string.h>

#include <mutex>

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Mem.h"

namespace {

std::mutex& storeMutex() {
    static std::mutex m;
    return m;
}

XgStore gStore;
bool     gStoreReady = false;

constexpr uint32_t kInitialCapacity = 256;
constexpr uint32_t kMaxGen = 255;  /* 8 位世代号上限；饱和后换槽 */

XgStatus storeEnsureCapacityLocked(uint32_t need) {
    if (need <= gStore.capacity) {
        return XG_OK;
    }
    uint32_t newCap = gStore.capacity == 0 ? kInitialCapacity : gStore.capacity;
    while (newCap < need) {
        newCap *= 2u;
    }
    /* 槽位表走 XgMem（注入分配器）——裸 realloc 会绕过宿主内存池，
     * 违反"宿主池无旁路"的契约（01 篇 §5）。 */
    XgSlot* newSlots = nullptr;
    XG_PROPAGATE(XgMem_Realloc(gStore.slots, sizeof(XgSlot) * newCap,
                               reinterpret_cast<void**>(&newSlots)));
    memset(newSlots + gStore.capacity, 0, sizeof(XgSlot) * (newCap - gStore.capacity));
    gStore.slots = newSlots;
    gStore.capacity = newCap;
    return XG_OK;
}

XgStatus storeEnsureFreeCapacityLocked(uint32_t need) {
    if (need <= gStore.freeCapacity) {
        return XG_OK;
    }
    uint32_t newCap = gStore.freeCapacity == 0 ? kInitialCapacity : gStore.freeCapacity;
    while (newCap < need) {
        newCap *= 2u;
    }
    uint32_t* newFree = nullptr;
    XG_PROPAGATE(XgMem_Realloc(gStore.freeList, sizeof(uint32_t) * newCap,
                               reinterpret_cast<void**>(&newFree)));
    gStore.freeList = newFree;
    gStore.freeCapacity = newCap;
    return XG_OK;
}

/// 初始化对象表（**调用方须已持有 storeMutex**）。
///
/// ⚠ 存在这个"Locked"变体，是因为 `XgStore_Create` 在**已持锁**的路径上需要
///   确保对象表已初始化，而 `XgStore_Init()` 本身会再加一次锁——非递归互斥量
///   上这是**同线程重复加锁 → 死锁**（本次实测踩中：单元测试进程挂死）。
///   教训：凡"持锁路径上调用一个自己也要加锁的公开函数"，都必须拆出
///   `_Locked` 内部变体，否则死锁在测试里表现为"挂住"而非"报错"。
XgStatus storeInitLocked() {
    if (gStoreReady) {
        return XG_OK;
    }
    memset(&gStore, 0, sizeof(gStore));
    gStore.partition = 0;
    gStoreReady = true;
    return XG_OK;
}

} // namespace

XgStatus XgStore_Init(void) {
    std::lock_guard<std::mutex> lock(storeMutex());
    return storeInitLocked();
}

XgStatus XgStore_Shutdown(void) {
    std::lock_guard<std::mutex> lock(storeMutex());
    XgMem_Free(gStore.slots);
    XgMem_Free(gStore.freeList);
    memset(&gStore, 0, sizeof(gStore));
    gStoreReady = false;
    return XG_OK;
}

XgStatus XgStore_Create(XgClass cls, XgThreadId affinity, XgHandle* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(storeMutex());
    if (!gStoreReady) {
        XG_PROPAGATE(storeInitLocked());
    }

    uint32_t slot = 0;
    if (gStore.freeCount > 0) {
        slot = gStore.freeList[--gStore.freeCount];
    } else {
        XgStatus st = storeEnsureCapacityLocked(gStore.count + 1u);
        if (st != XG_OK) {
            return st;
        }
        slot = gStore.count++;
        gStore.slots[slot].gen = 0;
    }

    XgSlot& s = gStore.slots[slot];
    /* 世代号饱和 → 换槽（不复用该槽），见文件头说明 */
    if (s.gen >= kMaxGen) {
        XgStatus st = storeEnsureCapacityLocked(gStore.count + 1u);
        if (st != XG_OK) {
            /* 回滚：从 free-list 弹回的槽位需归还 */
            if (slot < gStore.count && !s.live) {
                XgStatus st2 = storeEnsureFreeCapacityLocked(gStore.freeCount + 1u);
                if (st2 == XG_OK) {
                    gStore.freeList[gStore.freeCount++] = slot;
                }
            }
            return st;
        }
        slot = gStore.count++;
        s = gStore.slots[slot];
        s.gen = 0;
    }

    s.gen = static_cast<uint8_t>(s.gen + 1u);
    s.cls = cls;
    s.partition = gStore.partition;
    s.affinity = affinity;
    s.live = true;
    gStore.liveCount++;

    *out = XgHandle_Make(slot, s.gen, s.partition);
    return XG_OK;
}

XgStatus XgStore_Destroy(XgHandle h) {
    std::lock_guard<std::mutex> lock(storeMutex());
    if (!gStoreReady) {
        return XG_STALE_HANDLE;
    }
    const uint32_t slot = XgHandle_AskSlot(h);
    if (slot >= gStore.count) {
        return XG_STALE_HANDLE;
    }
    XgSlot& s = gStore.slots[slot];
    if (!s.live || s.gen != XgHandle_AskGen(h) || s.partition != XgHandle_AskPartition(h)) {
        return XG_STALE_HANDLE;
    }
    s.live = false;
    gStore.liveCount--;

    XgStatus st = storeEnsureFreeCapacityLocked(gStore.freeCount + 1u);
    if (st == XG_OK) {
        gStore.freeList[gStore.freeCount++] = slot;
    }
    return XG_OK;
}

XgStatus XgStore_Resolve(XgHandle h, XgClass expect, const XgSlot** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(storeMutex());
    if (!gStoreReady) {
        return XG_STALE_HANDLE;
    }
    if (XgHandle_IsNull(h)) {
        return XG_BAD_PARAM;
    }
    const uint32_t slot = XgHandle_AskSlot(h);
    if (slot >= gStore.count) {
        return XG_STALE_HANDLE;
    }
    const XgSlot& s = gStore.slots[slot];
    if (!s.live || s.gen != XgHandle_AskGen(h)) {
        return XG_STALE_HANDLE;
    }
    if (s.partition != XgHandle_AskPartition(h)) {
        return XG_WRONG_PARTITION;
    }
    if (expect != XG_CLASS_INVALID && s.cls != expect) {
        return XG_BAD_PARAM;
    }
    *out = &s;
    return XG_OK;
}

uint32_t XgStore_Count(void) {
    std::lock_guard<std::mutex> lock(storeMutex());
    return gStore.liveCount;
}
