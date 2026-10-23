/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ImageStore.cpp
 *  模块:   draw（L2 绘制与几何） / internal（图像句柄表实现）
 *  职责:   L2 图像句柄表的槽位分配/回收/解析、世代号推进与退出期清扫
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **受控的全局可变状态（文件头登记的例外）**：本文件用函数内 static
 *      持有 L2 的图像句柄表（槽位数组 + 空闲栈）与层内互斥量——与
 *      `src/Core/Store.cpp`（L0 对象表）、`src/Widget/Widget.cpp`（L7 控件表）、
 *      `src/Shell/Internal/ShellStore.cpp`（L8 槽位表）、
 *      `src/App/Internal/AppStore.cpp`（L9 槽位表）同性质：进程级唯一、加锁保护、
 *      查询路径只读已发布的事实。唯一性：一个进程只有一个图像句柄表。
 *
 *      **世代号在"分配时"递增而不是"释放时"**：与 L0/L7/L8/L9 语义一致。槽位回收
 *      后立即可被复用，但旧句柄因 gen 不匹配而失效（ABA 防护）。gen 回绕到 0 时
 *      退役该槽位（不再放回空闲栈），而不是让世代号回绕——回绕会让旧句柄
 *      重新变"有效"，ABA 防护失效。
 *      所有堆内存走 `XgMem`：槽位表与空闲栈都经注入分配器，宿主池无旁路。
 *
 *      **进程退出必须清扫**：槽位表与空闲栈都是 `XgMem_Alloc` 出来的堆块，不清扫
 *      ⇒ 消毒器（ASan/LSan）报泄漏。故本文件用静态析构函数归还（守卫见下）。
 *      句柄不拥有像素：槽位只存 `const XgImageData*`（borrowed）⇒ 清扫时无需
 *      （也不得）释放像素——像素归 `data` 的 Arena 所有。
 *------------------------------------------------------------------------------
 *  依赖:   draw/internal/imagestore、core/handle、core/mem、core/thread
 *  导出:   XgI_DrawStore_*
 *  不变量: 活槽位恰有一个句柄；句柄 (partition, slot, gen) 与槽位表一致；
 *          活句柄数 == 已用槽位数 - 空闲槽位数；每槽 gen 在 [1,255]
 *  线程:   句柄表加锁（进程级共享）；句柄内容 thread-affine
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L2 图像句柄生产者：句柄表 + 退出期清扫）
 *      2026-10-23  rev2  「说明」段数收敛：5→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *============================================================================*/
#include "Draw/Internal/ImageStore.h"

#include <string.h>

#include <mutex>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

namespace {

/* ── 进程级 L2 图像句柄表（受控的全局可变状态：文件头登记的例外） ────────── */
struct ImageStoreData {
    std::mutex        mutex;     ///< 层内互斥量（进程级共享）
    XgDrawImageSlot*  slots     = nullptr;  ///< 槽位数组
    uint32_t          count     = 0u;       ///< 已用槽位数
    uint32_t          capacity  = 0u;       ///< 槽位数组容量
    uint32_t*         freeList  = nullptr;  ///< 空闲槽位栈（LIFO）
    uint32_t          freeCount = 0u;       ///< 空闲栈条目数
    uint32_t          freeCap   = 0u;       ///< 空闲栈容量
    uint32_t          liveCount = 0u;       ///< 活句柄数
};

ImageStoreData& storeData() {
    static ImageStoreData data;
    return data;
}

/// 归还句柄表的全部堆内存并复位计数（**唯一的释放路径**）。
///
/// 进程退出清扫与测试复位共用它 ⇒ 不存在"两条路径行为不一致"。
/// 槽位里的像素是**借用**的 ⇒ 此处**不**触碰像素，只归还表自身的堆块。
void releaseAll(ImageStoreData& d) {
    XgMem_Free(d.slots);
    d.slots = nullptr;
    XgMem_Free(d.freeList);
    d.freeList = nullptr;
    d.count = 0u;
    d.capacity = 0u;
    d.freeCount = 0u;
    d.freeCap = 0u;
    d.liveCount = 0u;
}

/// 退出期清扫守卫（进程退出时把堆块归还分配器）。
///
/// **为什么需要**：L2 的槽位表与空闲栈都是 `XgMem_Alloc` 出来的堆块，进程退出时
/// 若不清扫，消毒器（ASan/LSan）必报泄漏——与 L0 `XgStore_Shutdown`、L5
/// `teardownInputState`、L7 `XgWidgetCore_Shutdown`、L9 `XgI_AppStore_Shutdown`
/// 同一类问题。
///
/// **构造点决定析构顺序（安全性关键）**：守卫在**首次分配之后**才构造（见
/// `armExitSweep`），而 Core 分配器的进程级互斥（`Mem.cpp` 的 `allocMutex()`）
/// 在**首次 `XgMem_Alloc`** 时构造 ⇒ 守卫的析构一定**早于**该互斥的析构 ⇒
/// 清扫时调用的 `XgMem_Free` 不会用到已析构的互斥。
struct ExitSweepGuard {
    ~ExitSweepGuard() {
        ImageStoreData& d = storeData();
        std::lock_guard<std::mutex> lock(d.mutex);
        releaseAll(d);
    }
};

/// 在**首次分配之后**构造退出期清扫守卫（见其注释）。
void armExitSweep() {
    static ExitSweepGuard guard;
    (void)guard;
}

/// 槽位数组扩容（**限额前置**：失败响亮失败，不静默截断）。
XgStatus ensureSlotCapacity(ImageStoreData& d, uint32_t need) {
    if (need <= d.capacity) {
        return XG_OK;
    }
    uint32_t newCap = (d.capacity == 0u) ? 16u : d.capacity;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    const XgStatus st =
        XgMem_Realloc(d.slots, static_cast<size_t>(newCap) * sizeof(XgDrawImageSlot), &mem);
    if (st != XG_OK) {
        return st;
    }
    armExitSweep();  /* 首次分配之后才构造守卫（析构顺序，见其注释） */
    XgDrawImageSlot* grown = static_cast<XgDrawImageSlot*>(mem);
    memset(grown + d.capacity, 0,
           static_cast<size_t>(newCap - d.capacity) * sizeof(XgDrawImageSlot));
    d.slots = grown;
    d.capacity = newCap;
    return XG_OK;
}

/// 空闲栈扩容。
XgStatus ensureFreeCapacity(ImageStoreData& d, uint32_t need) {
    if (need <= d.freeCap) {
        return XG_OK;
    }
    uint32_t newCap = (d.freeCap == 0u) ? 16u : d.freeCap;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    const XgStatus st =
        XgMem_Realloc(d.freeList, static_cast<size_t>(newCap) * sizeof(uint32_t), &mem);
    if (st != XG_OK) {
        return st;
    }
    armExitSweep();  /* 首次分配之后才构造守卫（析构顺序，见其注释） */
    d.freeList = static_cast<uint32_t*>(mem);
    d.freeCap = newCap;
    return XG_OK;
}

/// 解析句柄为槽位并校验线程亲和（**调用方须已持有层内互斥量**）。
///
/// @param[in]  h     句柄。
/// @param[out] out   槽位指针（**borrowed**；失败时不写）。
/// @return XgStatus 成功返回 XG_OK。
XgStatus resolveLocked(ImageStoreData& d, XgHandle h, XgDrawImageSlot** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_IsNull(h)) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_AskPartition(h) != XG_DRAW_PARTITION) {
        return XG_WRONG_PARTITION;
    }
    const uint32_t index = XgHandle_AskSlot(h);
    if (index >= d.count) {
        return XG_STALE_HANDLE;
    }
    XgDrawImageSlot& slot = d.slots[index];
    if (!slot.live || slot.gen != XgHandle_AskGen(h)) {
        return XG_STALE_HANDLE;
    }
    if (slot.affinity != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    *out = &slot;
    return XG_OK;
}

}  // namespace

/* ── 层内句柄表 ─────────────────────────────────────────────────────────── */
XgStatus XgI_DrawStore_Create(const XgImageData* data, XgHandle* out) {
    if (data == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    ImageStoreData& d = storeData();
    std::lock_guard<std::mutex> lock(d.mutex);

    if (d.liveCount >= XG_DRAW_MAX_IMAGES) {
        return XG_OOM;  /* 句柄表配额：响亮失败，不静默丢弃 */
    }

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

    XgDrawImageSlot& slot = d.slots[index];
    memset(&slot, 0, sizeof(slot));
    slot.gen = gen;
    slot.live = true;
    slot.affinity = XgThread_Current();
    slot.version = XG_DRAW_IMAGE_VERSION_INITIAL;
    slot.data = data;  /* 借用：句柄不拥有像素 */
    slot.handle = XgHandle_Make(index, gen, XG_DRAW_PARTITION);

    *out = slot.handle;
    d.liveCount += 1u;
    return XG_OK;
}

XgStatus XgI_DrawStore_Ask(XgHandle h, const XgImageData** outData, uint32_t* outVersion) {
    if (outData == nullptr) {
        return XG_BAD_PARAM;
    }
    ImageStoreData& d = storeData();
    std::lock_guard<std::mutex> lock(d.mutex);

    XgDrawImageSlot* slot = nullptr;
    const XgStatus st = resolveLocked(d, h, &slot);
    if (st != XG_OK) {
        return st;
    }
    *outData = slot->data;
    if (outVersion != nullptr) {
        *outVersion = slot->version;
    }
    return XG_OK;
}

XgStatus XgI_DrawStore_Destroy(XgHandle h) {
    ImageStoreData& d = storeData();
    std::lock_guard<std::mutex> lock(d.mutex);

    XgDrawImageSlot* slot = nullptr;
    const XgStatus st = resolveLocked(d, h, &slot);
    if (st != XG_OK) {
        return st;
    }
    slot->live = false;
    slot->data = nullptr;  /* 断链：借用指针不再可达 */
    d.liveCount -= 1u;

    const uint32_t index = XgHandle_AskSlot(h);
    if (ensureFreeCapacity(d, d.freeCount + 1u) == XG_OK) {
        d.freeList[d.freeCount] = index;
        d.freeCount += 1u;
    }
    return XG_OK;
}

uint32_t XgI_DrawStore_Count(void) {
    ImageStoreData& d = storeData();
    std::lock_guard<std::mutex> lock(d.mutex);
    return d.liveCount;
}

XgStatus XgI_DrawStore_Shutdown(void) {
    ImageStoreData& d = storeData();
    std::lock_guard<std::mutex> lock(d.mutex);
    releaseAll(d);
    return XG_OK;
}
