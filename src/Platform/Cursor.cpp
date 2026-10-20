/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Cursor.cpp
 *  模块:   platform（L1 平台抽象） / cursor（光标形态与当前光标）
 *  职责:   光标的创建、销毁、设置与当前光标查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **光标形态是平台资源，但形状枚举是跨平台的**：Win32 用 `SetCursor`，
 *      X11 用 `XDefineCursor`，Wayland 用 `wl_pointer.set_cursor`，Cocoa 用
 *      `NSCursor`（20 篇 §5）。四条路径的共同点是"平台提供形状"，故 L1 用
 *      "形状枚举 + 可选自定义图像"表达，不泄漏平台类型。
 *
 *      **自定义图像需能力位**：本批次不发布 `XG_PLATFORM_CAP_CURSOR_CUSTOM`，
 *      故带图像句柄的创建请求返回 MILD 级的 `XG_UNSUPPORTED`——调用方据此
 *      "跳过自定义图像"这条路径，而不是拿到一个画不出图像的光标。
 *
 *      **当前光标是进程级全局状态**：同一时刻至多一个光标为当前光标；销毁
 *      当前光标自动恢复平台默认（`XG_HANDLE_NULL`），不留悬空引用。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/surfaceimpl、core/status、core/handle、core/thread、core/mem
 *  导出:   XgCursor_Create/Destroy/Set/AskCurrent
 *  不变量: 同一时刻至多一个光标为当前光标；槽位世代号不复用
 *  线程:   ctx-confined（当前光标是进程级全局状态；访问须串行）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：光标层）
 *============================================================================*/
#include "Platform/Internal/SurfaceImpl.h"

#include <string.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

namespace {

constexpr uint32_t kInitialCapacity = 8u;
constexpr uint8_t  kMaxGen = 255u;

/* ── 光标槽位 ───────────────────────────────────────────────────────────── */
struct CursorSlot {
    uint32_t   shape;
    uint32_t   hotX;
    uint32_t   hotY;
    uint8_t    gen;
    bool       used;
    XgThreadId owner;
};

struct CursorTable {
    CursorSlot* slots;
    uint32_t    capacity;
    uint32_t    highWater;
};

CursorTable gCursors = {nullptr, 0u, 0u};

/* 当前光标（进程级全局状态） */
XgHandle gCurrentCursor = XG_HANDLE_NULL;

XgStatus ensureCapacity(uint32_t need) {
    if (need <= gCursors.capacity) {
        return XG_OK;
    }
    uint32_t cap = gCursors.capacity == 0u ? kInitialCapacity : gCursors.capacity;
    while (cap < need) {
        cap *= 2u;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Realloc(gCursors.slots,
                                       sizeof(CursorSlot) * static_cast<size_t>(cap), &mem);
    if (st != XG_OK) {
        return st;
    }
    memset(static_cast<char*>(mem) + sizeof(CursorSlot) * static_cast<size_t>(gCursors.capacity),
           0, sizeof(CursorSlot) * static_cast<size_t>(cap - gCursors.capacity));
    gCursors.slots = static_cast<CursorSlot*>(mem);
    gCursors.capacity = cap;
    return XG_OK;
}

CursorSlot* findSlot(XgHandle handle) {
    if (XgHandle_IsNull(handle)) {
        return nullptr;
    }
    if (XgHandle_AskPartition(handle) != XG_PARTITION_CURSOR) {
        return nullptr;
    }
    const uint32_t index = XgHandle_AskSlot(handle);
    if (index >= gCursors.capacity) {
        return nullptr;
    }
    CursorSlot* slot = &gCursors.slots[index];
    if (!slot->used || slot->gen != XgHandle_AskGen(handle)) {
        return nullptr;
    }
    return slot;
}

XgStatus resolve(XgHandle handle, CursorSlot** out) {
    CursorSlot* slot = findSlot(handle);
    if (slot == nullptr) {
        return XG_STALE_HANDLE;
    }
    const XgStatus affinity = XgThread_AssertAffinity(slot->owner);
    if (affinity != XG_OK) {
        return affinity;
    }
    *out = slot;
    return XG_OK;
}

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 公共 API
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgCursor_Create(const XgCursorDesc* desc, XgHandle* out) {
    if (desc == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (desc->structSize != static_cast<int32_t>(sizeof(XgCursorDesc))) {
        return XG_BAD_PARAM;
    }
    if (desc->shape > XG_CURSOR_SHAPE_SIZE_ALL) {
        return XG_BAD_PARAM;
    }
    if (desc->imageHandle != 0u) {
        /* 本批次不发布 XG_PLATFORM_CAP_CURSOR_CUSTOM：自定义图像不可用（MILD） */
        return XG_UNSUPPORTED;
    }

    uint32_t index = gCursors.highWater;
    for (uint32_t i = 0; i < gCursors.highWater; ++i) {
        if (!gCursors.slots[i].used && gCursors.slots[i].gen < kMaxGen) {
            index = i;
            break;
        }
    }
    if (index == gCursors.highWater) {
        const XgStatus st = ensureCapacity(index + 1u);
        if (st != XG_OK) {
            return st;
        }
        gCursors.highWater = index + 1u;
    }
    CursorSlot* slot = &gCursors.slots[index];
    slot->gen = static_cast<uint8_t>(slot->gen + 1u);
    slot->used = true;
    slot->shape = desc->shape;
    slot->hotX = desc->hotX;
    slot->hotY = desc->hotY;
    slot->owner = XgThread_Current();
    *out = XgHandle_Make(index, slot->gen, XG_PARTITION_CURSOR);
    return XG_OK;
}

XgStatus XgCursor_Destroy(XgHandle cursor) {
    CursorSlot* slot = nullptr;
    const XgStatus st = resolve(cursor, &slot);
    if (st != XG_OK) {
        return st;
    }
    if (XgHandle_Equal(gCurrentCursor, cursor)) {
        gCurrentCursor = XG_HANDLE_NULL;  /* 销毁当前光标 ⇒ 恢复平台默认 */
    }
    slot->used = false;
    return XG_OK;
}

XgStatus XgCursor_Set(XgHandle cursor) {
    if (XgHandle_IsNull(cursor)) {
        gCurrentCursor = XG_HANDLE_NULL;  /* 传空句柄 = 恢复平台默认光标 */
        return XG_OK;
    }
    CursorSlot* slot = nullptr;
    const XgStatus st = resolve(cursor, &slot);
    if (st != XG_OK) {
        return st;
    }
    gCurrentCursor = cursor;
    return XG_OK;
}

XgStatus XgCursor_AskCurrent(XgHandle* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = gCurrentCursor;
    return XG_OK;
}
