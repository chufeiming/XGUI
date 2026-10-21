/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ShellStore.cpp
 *  模块:   shell（L8 窗口外壳） / internal（层内对象表实现）
 *  职责:   L8 槽位表的分配/回收/解析、世代号推进与文本副本
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **受控的全局可变状态（文件头登记的例外）**：本文件用**函数内 static**
 *      持有 L8 的槽位表与层内互斥量——与 `src/Core/Store.cpp`（L0 对象表）、
 *      `src/Widget/Widget.cpp`（L7 控件表）同性质：进程级唯一、加锁保护、
 *      查询路径只读已发布的事实。
 *
 *      **世代号在"分配时"递增而不是"释放时"**：与 L0 语义一致。槽位回收后
 *      立即可被复用，但旧句柄因 gen 不匹配而失效（ABA 防护）。gen 回绕到 0
 *      时**退役该槽位**（不再放回空闲栈），而不是让世代号回绕——回绕会让旧
 *      句柄重新变"有效"，ABA 防护失效。
 *
 *      **所有堆内存走 `XgMem`**：槽位表、文本副本都经注入分配器，宿主池无旁路。
 *      释放时把指针清零 ⇒ 槽位复用时 `memset` 不会泄漏旧负载。
 *------------------------------------------------------------------------------
 *  依赖:   shell/internal/shellstore、core/mem、core/thread
 *  导出:   XgI_Shell_Lock/Unlock、XgI_ShellStore_*
 *  不变量: 活槽位恰有一个句柄；句柄 (partition, slot, gen) 与槽位表一致
 *  线程:   槽位表加锁（进程级共享）；负载内容 thread-affine
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：层内对象表）
 *============================================================================*/
#include "Shell/Internal/ShellStore.h"

#include <string.h>

#include <mutex>

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellPolicy.h"

#include "XGUI/Core/Mem.h"

namespace {

/* ── 进程级 L8 槽位表（受控的全局可变状态：函数内 static + 互斥量） ────── */
struct ShellStoreData {
    ~ShellStoreData() {
        /* 静态析构期不能再走"加锁 + 取表"的路径（表正在析构）⇒ 直接操作成员。 */
        releaseAll();
    }

    std::recursive_mutex mutex;  ///< 递归互斥量（见文件头说明）
    XgShellSlot* slots     = nullptr;  ///< 槽位数组
    uint32_t     count     = 0;        ///< 已用槽位数
    uint32_t     capacity  = 0;        ///< 槽位数组容量
    uint32_t*    freeList  = nullptr;  ///< 空闲槽位栈（LIFO）
    uint32_t     freeCount = 0;        ///< 空闲栈条目数
    uint32_t     freeCap   = 0;        ///< 空闲栈容量

    void releaseAll() {
        if (slots != nullptr) {
            for (uint32_t i = 0; i < count; ++i) {
                XgMem_Free(slots[i].item.label);
                XgMem_Free(slots[i].tray.imageRef);
                XgMem_Free(slots[i].tray.tooltip);
            }
            XgMem_Free(slots);
            slots = nullptr;
        }
        XgMem_Free(freeList);
        freeList = nullptr;
        count = 0;
        capacity = 0;
        freeCount = 0;
        freeCap = 0;
    }
};

ShellStoreData& storeData() {
    static ShellStoreData data;
    return data;
}

/// 槽位数组扩容（**限额前置**：失败响亮失败，不静默截断）。
XgStatus ensureSlotCapacity(ShellStoreData& d, uint32_t need) {
    if (need <= d.capacity) {
        return XG_OK;
    }
    uint32_t newCap = (d.capacity == 0u) ? 16u : d.capacity;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Realloc(d.slots, static_cast<size_t>(newCap) * sizeof(XgShellSlot), &mem);
    if (st != XG_OK) {
        return st;
    }
    XgShellSlot* grown = static_cast<XgShellSlot*>(mem);
    memset(grown + d.capacity, 0, static_cast<size_t>(newCap - d.capacity) * sizeof(XgShellSlot));
    d.slots = grown;
    d.capacity = newCap;
    return XG_OK;
}

/// 空闲栈扩容。
XgStatus ensureFreeCapacity(ShellStoreData& d, uint32_t need) {
    if (need <= d.freeCap) {
        return XG_OK;
    }
    uint32_t newCap = (d.freeCap == 0u) ? 16u : d.freeCap;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Realloc(d.freeList, static_cast<size_t>(newCap) * sizeof(uint32_t), &mem);
    if (st != XG_OK) {
        return st;
    }
    d.freeList = static_cast<uint32_t*>(mem);
    d.freeCap = newCap;
    return XG_OK;
}

} // namespace

/* ── 层内互斥量 ─────────────────────────────────────────────────────────── */
void XgI_Shell_Lock(void) {
    storeData().mutex.lock();
}

void XgI_Shell_Unlock(void) {
    storeData().mutex.unlock();
}

/* ── 槽位表 ─────────────────────────────────────────────────────────────── */
XgStatus XgI_ShellStore_Create(XgShellObjKind kind, XgHandle* out) {
    if (out == nullptr || kind == XG_SHELL_OBJ_NONE) {
        return XG_BAD_PARAM;
    }
    ShellStoreData& d = storeData();

    uint32_t index = UINT32_MAX;
    uint8_t gen = 1u;
    if (d.freeCount > 0u) {
        const uint32_t candidate = d.freeList[d.freeCount - 1u];
        d.freeCount -= 1u;
        const uint16_t bumped = static_cast<uint16_t>(d.slots[candidate].gen) + 1u;
        const uint8_t next = static_cast<uint8_t>(bumped & 0xFFu);
        if (next != 0u) {
            index = candidate;
            gen = next;
        }
        /* next == 0 ⇒ 世代号回绕 ⇒ 退役该槽位（不再复用），改分配新槽 */
    }
    if (index == UINT32_MAX) {
        if (d.count == d.capacity) {
            const XgStatus st = ensureSlotCapacity(d, d.count + 1u);
            if (st != XG_OK) {
                return st;
            }
        }
        index = d.count;
        d.count += 1u;
        gen = 1u;
    }

    XgShellSlot& slot = d.slots[index];
    /* 复用槽位前先清掉旧负载指针（destroy 已清零 ⇒ 此处是幂等的） */
    XgMem_Free(slot.item.label);
    XgMem_Free(slot.tray.imageRef);
    XgMem_Free(slot.tray.tooltip);
    memset(&slot, 0, sizeof(slot));
    slot.kind = kind;
    slot.gen = gen;
    slot.live = true;
    slot.affinity = XgThread_Current();

    *out = XgHandle_Make(index, gen, XG_SHELL_PARTITION);
    return XG_OK;
}

XgStatus XgI_ShellStore_Resolve(XgHandle h, XgShellObjKind expect, XgShellSlot** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_IsNull(h)) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_AskPartition(h) != XG_SHELL_PARTITION) {
        return XG_WRONG_PARTITION;
    }
    ShellStoreData& d = storeData();
    const uint32_t index = XgHandle_AskSlot(h);
    if (index >= d.count) {
        return XG_STALE_HANDLE;
    }
    const XgShellSlot& slot = d.slots[index];
    if (!slot.live || slot.gen != XgHandle_AskGen(h)) {
        return XG_STALE_HANDLE;
    }
    if (expect != XG_SHELL_OBJ_NONE && slot.kind != expect) {
        return XG_BAD_PARAM;
    }
    *out = const_cast<XgShellSlot*>(&slot);
    return XG_OK;
}

XgStatus XgI_ShellStore_Destroy(XgHandle h) {
    XgShellSlot* slot = nullptr;
    const XgStatus st = XgI_ShellStore_Resolve(h, XG_SHELL_OBJ_NONE, &slot);
    if (st != XG_OK) {
        return st;
    }
    slot->live = false;
    XgMem_Free(slot->item.label);
    slot->item.label = nullptr;
    XgMem_Free(slot->tray.imageRef);
    slot->tray.imageRef = nullptr;
    XgMem_Free(slot->tray.tooltip);
    slot->tray.tooltip = nullptr;
    memset(&slot->menu, 0, sizeof(slot->menu));
    memset(&slot->item, 0, sizeof(slot->item));
    memset(&slot->tray, 0, sizeof(slot->tray));

    ShellStoreData& d = storeData();
    if (ensureFreeCapacity(d, d.freeCount + 1u) == XG_OK) {
        d.freeList[d.freeCount] = XgHandle_AskSlot(h);
        d.freeCount += 1u;
    }
    return XG_OK;
}

XgStatus XgI_ShellStore_Shutdown(void) {
    ShellStoreData& d = storeData();
    std::lock_guard<std::recursive_mutex> lock(d.mutex);
    d.releaseAll();
    return XG_OK;
}

uint32_t XgI_ShellStore_CountKind(XgShellObjKind kind) {
    ShellStoreData& d = storeData();
    uint32_t total = 0u;
    for (uint32_t i = 0; i < d.count; ++i) {
        if (d.slots[i].live && d.slots[i].kind == kind) {
            total += 1u;
        }
    }
    return total;
}

XgStatus XgI_ShellStore_At(XgShellObjKind kind, uint32_t index, XgShellSlot** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ShellStoreData& d = storeData();
    uint32_t seen = 0u;
    for (uint32_t i = 0; i < d.count; ++i) {
        if (!d.slots[i].live || d.slots[i].kind != kind) {
            continue;
        }
        if (seen == index) {
            *out = &d.slots[i];
            return XG_OK;
        }
        seen += 1u;
    }
    return XG_RANGE;
}

/* ── 文本副本 ───────────────────────────────────────────────────────────── */
XgStatus XgI_ShellStore_CopyText(const char* src, uint32_t maxBytes, char** out) {
    if (src == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const size_t len = strlen(src);
    if (len > static_cast<size_t>(maxBytes)) {
        return XG_RANGE;  /* 不截断：响亮失败 */
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(len + 1u, &mem);
    if (st != XG_OK) {
        return st;
    }
    char* buf = static_cast<char*>(mem);
    memcpy(buf, src, len + 1u);
    *out = buf;
    return XG_OK;
}

/* ── 测试复位 ───────────────────────────────────────────────────────────── */
void XgI_Shell_ResetAll(void) {
    XgI_Shell_Lock();
    ShellStoreData& d = storeData();
    d.releaseAll();
    XgI_ShellPolicy_Shutdown();
    XgI_Shell_ResetBackends();
    XgI_Shell_Unlock();
}
