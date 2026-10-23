/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AppStore.cpp
 *  模块:   app（L9 应用与扩展） / internal（层内对象表实现）
 *  职责:   L9 槽位表的分配/回收/解析、世代号推进、文本副本与资源包挂载表
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **受控的全局可变状态（文件头登记的例外）**：本文件用函数内 static 持有
 *      L9 的槽位表、挂载表与层内互斥量——与 `src/Core/Store.cpp`（L0 对象表）、
 *      `src/Widget/Widget.cpp`（L7 控件表）、
 *      `src/Shell/Internal/ShellStore.cpp` （L8 槽位表）同性质：进程级唯一、加
 *      锁保护、查询路径只读已发布的事实。
 *
 *      **世代号在"分配时"递增而不是"释放时"**：与 L0/L7/L8 语义一致。槽位回收
 *      后立即可被复用，但旧句柄因 gen 不匹配而失效（ABA 防护）。gen 回绕到 0
 *      时退役该槽位（不再放回空闲栈），而不是让世代号回绕——回绕会让旧句柄重新
 *      变"有效"，ABA 防护失效。所有堆内存走 `XgMem`：槽位表、挂载表、文本副本
 *      都经注入分配器，宿主池无旁路。释放时把指针清零 ⇒ 槽位复用时不会泄漏旧
 *      负载。
 *
 *      **进程退出必须清扫**：槽位表与挂载表都是 `XgMem_Alloc` 出来的堆块，不
 *      清扫 ⇒ 消毒器（ASan/LSan）报泄漏。故本文件用静态析构函数归还。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/appstore、core/mem、core/thread
 *  导出:   XgI_App_Lock/Unlock、XgI_AppStore_*、XgI_AppMount_*
 *  不变量: 活槽位恰有一个句柄；句柄 (partition, slot, gen) 与槽位表一致；
 *          挂载表中的句柄恒指向活槽位
 *  线程:   槽位表加锁（进程级共享）；负载内容 thread-affine
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：层内对象表与挂载表）
 *      2026-10-23  rev2  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *============================================================================*/
#include "App/Internal/AppStore.h"

#include "App/Internal/AppScope.h"

#include <string.h>

#include <mutex>

#include "XGUI/Core/Mem.h"

namespace {

/* ── 进程级 L9 槽位表（受控的全局可变状态：函数内 static + 互斥量） ────── */
struct AppStoreData {
    std::recursive_mutex mutex;  ///< 递归互斥量（见文件头说明）
    XgAppSlot* slots     = nullptr;  ///< 槽位数组
    uint32_t   count     = 0;        ///< 已用槽位数
    uint32_t   capacity  = 0;        ///< 槽位数组容量
    uint32_t*  freeList  = nullptr;  ///< 空闲槽位栈（LIFO）
    uint32_t   freeCount = 0;        ///< 空闲栈条目数
    uint32_t   freeCap   = 0;        ///< 空闲栈容量
    XgHandle*  mounts    = nullptr;  ///< 挂载表（按挂载顺序；末尾为最新）
    uint32_t   mountCount = 0;       ///< 挂载表条目数
    uint32_t   mountCap   = 0;       ///< 挂载表容量

    /// 释放一个槽位的负载（owned 堆内存）。
    void releaseSlot(XgAppSlot& slot) {
        XgMem_Free(slot.locale.language);
        XgMem_Free(slot.locale.region);
        XgMem_Free(slot.locale.script);
        slot.locale.language = nullptr;
        slot.locale.region = nullptr;
        slot.locale.script = nullptr;
        if (slot.bundle.entries != nullptr) {
            for (uint32_t i = 0; i < slot.bundle.count; ++i) {
                XgMem_Free(slot.bundle.entries[i].path);
                XgMem_Free(slot.bundle.entries[i].data);
            }
            XgMem_Free(slot.bundle.entries);
            slot.bundle.entries = nullptr;
        }
        XgMem_Free(slot.bundle.path);
        slot.bundle.path = nullptr;
        slot.bundle.count = 0;
        slot.bundle.mounted = false;
        if (slot.loop != nullptr) {
            XgLoop_Destroy(slot.loop);
            slot.loop = nullptr;
        }
    }

    void releaseAll() {
        if (slots != nullptr) {
            for (uint32_t i = 0; i < count; ++i) {
                releaseSlot(slots[i]);
            }
            XgMem_Free(slots);
            slots = nullptr;
        }
        XgMem_Free(freeList);
        freeList = nullptr;
        XgMem_Free(mounts);
        mounts = nullptr;
        count = 0;
        capacity = 0;
        freeCount = 0;
        freeCap = 0;
        mountCount = 0;
        mountCap = 0;
    }
};

AppStoreData& storeData() {
    static AppStoreData data;
    return data;
}

/// 退出期清扫守卫（进程退出时把堆块归还分配器）。
///
/// **为什么需要**：L9 的槽位表、挂载表与负载都是 `XgMem_Alloc` 出来的堆块，
/// 进程退出时若不清扫，消毒器（ASan/LSan）必报泄漏——与 L0 `XgStore_Shutdown`、
/// L5 `teardownInputState`、L7 `XgWidgetCore_Shutdown` 同一类问题。
///
/// **构造点决定析构顺序（安全性关键）**：守卫在**首次分配之后**才构造（见
/// `armExitSweep`），而 Core 分配器的进程级互斥（`Mem.cpp` 的 `allocMutex()`）
/// 在**首次 `XgMem_Alloc`** 时构造 ⇒ 守卫的析构一定**早于**该互斥的析构 ⇒
/// 清扫时调用的 `XgMem_Free` 不会用到已析构的互斥。
struct ExitSweepGuard {
    ~ExitSweepGuard() {
        AppStoreData& d = storeData();
        std::lock_guard<std::recursive_mutex> lock(d.mutex);
        d.releaseAll();
    }
};

/// 在**首次分配之后**构造退出期清扫守卫（见其注释）。
void armExitSweep() {
    static ExitSweepGuard guard;
    (void)guard;
}

/// 槽位数组扩容（**限额前置**：失败响亮失败，不静默截断）。
XgStatus ensureSlotCapacity(AppStoreData& d, uint32_t need) {
    if (need <= d.capacity) {
        return XG_OK;
    }
    uint32_t newCap = (d.capacity == 0u) ? 16u : d.capacity;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    const XgStatus st =
        XgMem_Realloc(d.slots, static_cast<size_t>(newCap) * sizeof(XgAppSlot), &mem);
    if (st != XG_OK) {
        return st;
    }
    armExitSweep();  /* 首次分配之后才构造守卫（析构顺序，见其注释） */
    XgAppSlot* grown = static_cast<XgAppSlot*>(mem);
    memset(grown + d.capacity, 0, static_cast<size_t>(newCap - d.capacity) * sizeof(XgAppSlot));
    d.slots = grown;
    d.capacity = newCap;
    return XG_OK;
}

/// 空闲栈扩容。
XgStatus ensureFreeCapacity(AppStoreData& d, uint32_t need) {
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
    armExitSweep();  /* 首次分配之后才构造守卫（析构顺序，见其注释） */
    d.freeList = static_cast<uint32_t*>(mem);
    d.freeCap = newCap;
    return XG_OK;
}

/// 挂载表扩容。
XgStatus ensureMountCapacity(AppStoreData& d, uint32_t need) {
    if (need <= d.mountCap) {
        return XG_OK;
    }
    uint32_t newCap = (d.mountCap == 0u) ? 8u : d.mountCap;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Realloc(d.mounts, static_cast<size_t>(newCap) * sizeof(XgHandle), &mem);
    if (st != XG_OK) {
        return st;
    }
    armExitSweep();  /* 首次分配之后才构造守卫（析构顺序，见其注释） */
    d.mounts = static_cast<XgHandle*>(mem);
    d.mountCap = newCap;
    return XG_OK;
}

}  // namespace

/* ── 层内互斥量 ─────────────────────────────────────────────────────────── */
void XgI_App_Lock(void) {
    storeData().mutex.lock();
}

void XgI_App_Unlock(void) {
    storeData().mutex.unlock();
}

/* ── 槽位表 ─────────────────────────────────────────────────────────────── */
XgStatus XgI_AppStore_Create(XgAppObjKind kind, XgHandle* out) {
    if (out == nullptr || kind == XG_APP_OBJ_NONE) {
        return XG_BAD_PARAM;
    }
    AppStoreData& d = storeData();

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

    XgAppSlot& slot = d.slots[index];
    /* 复用槽位前先清掉旧负载指针（destroy 已清零 ⇒ 此处是幂等的） */
    d.releaseSlot(slot);
    memset(&slot, 0, sizeof(slot));
    slot.kind = kind;
    slot.gen = gen;
    slot.live = true;
    slot.affinity = XgThread_Current();
    slot.locale.directionOverride = -1;

    /* 作用域登记：作用域内创建的对象 ⇒ 作用域退出即失效（10 篇 §4.2 / F-17）。
     * ⚠ 登记必须发生在**写出参之前** ⇒ 登记失败时销毁刚建的槽位并上抛错误，
     *   既不留"没被登记的对象"，也不把半写状态留给调用方（失败不写出参）。 */
    const XgHandle handle = XgHandle_Make(index, gen, XG_APP_PARTITION);
    slot.handle = handle;
    const XgStatus reg = XgI_AppScope_Register(handle);
    if (reg != XG_OK) {
        (void)XgI_AppStore_Destroy(handle);
        return reg;
    }
    *out = handle;
    return XG_OK;
}

XgStatus XgI_AppStore_Resolve(XgHandle h, XgAppObjKind expect, XgAppSlot** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_IsNull(h)) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_AskPartition(h) != XG_APP_PARTITION) {
        return XG_WRONG_PARTITION;
    }
    AppStoreData& d = storeData();
    const uint32_t index = XgHandle_AskSlot(h);
    if (index >= d.count) {
        return XG_STALE_HANDLE;
    }
    const XgAppSlot& slot = d.slots[index];
    if (!slot.live || slot.gen != XgHandle_AskGen(h)) {
        return XG_STALE_HANDLE;
    }
    if (expect != XG_APP_OBJ_NONE && slot.kind != expect) {
        return XG_BAD_PARAM;
    }
    *out = const_cast<XgAppSlot*>(&slot);
    return XG_OK;
}

XgStatus XgI_AppStore_Destroy(XgHandle h) {
    XgAppSlot* slot = nullptr;
    const XgStatus st = XgI_AppStore_Resolve(h, XG_APP_OBJ_NONE, &slot);
    if (st != XG_OK) {
        return st;
    }
    slot->live = false;

    AppStoreData& d = storeData();
    d.releaseSlot(*slot);
    if (ensureFreeCapacity(d, d.freeCount + 1u) == XG_OK) {
        d.freeList[d.freeCount] = XgHandle_AskSlot(h);
        d.freeCount += 1u;
    }
    return XG_OK;
}

uint32_t XgI_AppStore_CountKind(XgAppObjKind kind) {
    AppStoreData& d = storeData();
    uint32_t total = 0u;
    for (uint32_t i = 0; i < d.count; ++i) {
        if (d.slots[i].live && d.slots[i].kind == kind) {
            total += 1u;
        }
    }
    return total;
}

XgStatus XgI_AppStore_FindKind(XgAppObjKind kind, XgAppSlot** out) {
    if (out == nullptr || kind == XG_APP_OBJ_NONE) {
        return XG_BAD_PARAM;
    }
    AppStoreData& d = storeData();
    for (uint32_t i = 0; i < d.count; ++i) {
        if (d.slots[i].live && d.slots[i].kind == kind) {
            *out = &d.slots[i];
            return XG_OK;
        }
    }
    return XG_NOT_FOUND;
}

XgStatus XgI_AppStore_CopyText(const char* src, uint32_t maxBytes, char** out) {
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

/* ── 挂载表 ─────────────────────────────────────────────────────────────── */
XgStatus XgI_AppMount_Attach(XgHandle bundle) {
    XgAppSlot* slot = nullptr;
    const XgStatus st = XgI_AppStore_Resolve(bundle, XG_APP_OBJ_BUNDLE, &slot);
    if (st != XG_OK) {
        return st;
    }
    AppStoreData& d = storeData();
    for (uint32_t i = 0; i < d.mountCount; ++i) {
        if (d.mounts[i] == bundle) {
            return XG_ALREADY_EXISTS;
        }
    }
    if (d.mountCount >= XG_APP_MAX_MOUNTS) {
        return XG_RANGE;  /* 挂载数超限：响亮失败，不静默丢弃 */
    }
    const XgStatus cap = ensureMountCapacity(d, d.mountCount + 1u);
    if (cap != XG_OK) {
        return cap;
    }
    d.mounts[d.mountCount] = bundle;
    d.mountCount += 1u;
    slot->bundle.mounted = true;
    return XG_OK;
}

XgStatus XgI_AppMount_Detach(XgHandle bundle) {
    XgAppSlot* slot = nullptr;
    const XgStatus st = XgI_AppStore_Resolve(bundle, XG_APP_OBJ_BUNDLE, &slot);
    if (st != XG_OK) {
        return st;
    }
    AppStoreData& d = storeData();
    for (uint32_t i = 0; i < d.mountCount; ++i) {
        if (d.mounts[i] == bundle) {
            for (uint32_t j = i + 1u; j < d.mountCount; ++j) {
                d.mounts[j - 1u] = d.mounts[j];
            }
            d.mountCount -= 1u;
            slot->bundle.mounted = false;
            return XG_OK;
        }
    }
    return XG_NOT_FOUND;
}

uint32_t XgI_AppMount_Count(void) {
    return storeData().mountCount;
}

bool XgI_AppMount_IsMounted(XgHandle bundle) {
    AppStoreData& d = storeData();
    for (uint32_t i = 0; i < d.mountCount; ++i) {
        if (d.mounts[i] == bundle) {
            return true;
        }
    }
    return false;
}

XgStatus XgI_AppMount_BundleAt(uint32_t index, XgHandle* bundle) {
    if (bundle == nullptr) {
        return XG_BAD_PARAM;
    }
    AppStoreData& d = storeData();
    if (index >= d.mountCount) {
        return XG_RANGE;
    }
    *bundle = d.mounts[index];
    return XG_OK;
}

XgStatus XgI_AppMount_EntryAt(XgHandle bundle, uint32_t index, const char** path,
                              const uint8_t** data, uint32_t* bytes, uint32_t* kind) {
    if (path == nullptr || data == nullptr) {
        return XG_BAD_PARAM;
    }
    XgAppSlot* slot = nullptr;
    const XgStatus st = XgI_AppStore_Resolve(bundle, XG_APP_OBJ_BUNDLE, &slot);
    if (st != XG_OK) {
        return st;
    }
    if (index >= slot->bundle.count) {
        return XG_RANGE;
    }
    const XgAppBundleEntry& entry = slot->bundle.entries[index];
    *path = entry.path;
    *data = entry.data;
    if (bytes != nullptr) {
        *bytes = entry.bytes;
    }
    if (kind != nullptr) {
        *kind = entry.kind;
    }
    return XG_OK;
}

XgStatus XgI_AppMount_Lookup(const char* path, const uint8_t** data, uint32_t* bytes,
                             uint32_t* kind) {
    if (path == nullptr || data == nullptr) {
        return XG_BAD_PARAM;
    }
    AppStoreData& d = storeData();
    /* 后挂载优先：倒序扫描挂载表 */
    for (uint32_t i = d.mountCount; i > 0u; --i) {
        XgAppSlot* slot = nullptr;
        if (XgI_AppStore_Resolve(d.mounts[i - 1u], XG_APP_OBJ_BUNDLE, &slot) != XG_OK) {
            continue;
        }
        for (uint32_t e = 0; e < slot->bundle.count; ++e) {
            const XgAppBundleEntry& entry = slot->bundle.entries[e];
            if (entry.path == nullptr || strcmp(entry.path, path) != 0) {
                continue;
            }
            *data = entry.data;
            if (bytes != nullptr) {
                *bytes = entry.bytes;
            }
            if (kind != nullptr) {
                *kind = entry.kind;
            }
            return XG_OK;
        }
    }
    return XG_NOT_FOUND;
}

/* ── 清扫与测试复位 ─────────────────────────────────────────────────────── */
XgStatus XgI_AppStore_Shutdown(void) {
    AppStoreData& d = storeData();
    std::lock_guard<std::recursive_mutex> lock(d.mutex);
    d.releaseAll();
    return XG_OK;
}

void XgI_App_ResetAll(void) {
    XgI_App_Lock();
    AppStoreData& d = storeData();
    d.releaseAll();
    XgI_App_Unlock();
}
