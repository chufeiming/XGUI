/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Clipboard.cpp
 *  模块:   platform（L1 平台抽象） / clipboard（剪贴板与数据格式协商）
 *  职责:   剪贴板数据的写入、读取、格式协商、变更通知与限额
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **内核持副本，调用方不留引用**：Qt 的 `QClipboard::mimeData()` 返回
 *      借用指针，宿主一释放就悬垂（研究篇 §12）。故 `SetData` **拷贝**数据
 *      （owned），调用方返回后即可释放自己的缓冲；`GetData` 走**两段式**
 *      （先问长度再取），出参是调用方缓冲。
 *
 *      **剪贴板是跨进程数据面，必须限额**：不设限时一个恶意应用就能让宿主
 *      分配 GB 级内存（12 篇 §3 的四类限额之一）。故单项上限 16 MiB，
 *      超限返回 `XG_RANGE`。
 *
 *      **格式只认已登记的位**：未知格式一律拒绝（04 篇 §10.1 规则 1）——
 *      透传未知格式等于把不可信数据原样塞给应用。自定义格式从
 *      `XG_CLIPBOARD_CUSTOM_BASE` 起、**仅进程内有效**（明确的降级，上层
 *      据此决定是否提供"仅内部"的自定义格式）。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/surfaceimpl、core/status、core/mem
 *  导出:   XgClipboard_SetData/GetData/AskFormats/Clear/RegisterOwner
 *  不变量: 单次数据量 <= XG_CLIPBOARD_MAX_BYTES；同一 owner 至多注册一次
 *  线程:   ctx-confined（剪贴板是进程级全局资源；访问须串行）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：剪贴板层）
 *============================================================================*/
#include "Platform/Internal/SurfaceImpl.h"

#include <string.h>

#include "XGUI/Core/Mem.h"

namespace {

constexpr int32_t kMaxFormats = 8;
constexpr int32_t kMaxOwners = 16;

/* ── 剪贴板内容槽（owned：内核持副本） ─────────────────────────────────── */
struct ClipFormat {
    uint32_t format;
    int32_t  bytes;
    void*    data;
    bool     used;
};

/* ── 变更所有者 ─────────────────────────────────────────────────────────── */
struct ClipOwner {
    XgHandle           owner;
    XgClipboardOwnerFn fn;
    void*              user;
    bool               used;
};

struct ClipboardState {
    ClipFormat formats[kMaxFormats];
    ClipOwner  owners[kMaxOwners];
};

ClipboardState gClipboard = {};

/* 格式是否合法：已登记的格式位，或进程内自定义格式 */
bool formatKnown(uint32_t fmt) {
    const uint32_t known = XG_CLIPBOARD_TEXT | XG_CLIPBOARD_TEXT_LIST | XG_CLIPBOARD_IMAGE |
                           XG_CLIPBOARD_HTML | XG_CLIPBOARD_RTF;
    if ((fmt & known) != 0u) {
        return true;
    }
    return fmt >= static_cast<uint32_t>(XG_CLIPBOARD_CUSTOM_BASE) && fmt <= 0x0FFFu;
}

ClipFormat* findFormat(uint32_t fmt) {
    for (int32_t i = 0; i < kMaxFormats; ++i) {
        if (gClipboard.formats[i].used && gClipboard.formats[i].format == fmt) {
            return &gClipboard.formats[i];
        }
    }
    return nullptr;
}

/* 释放某个格式槽的内容（不动其它格式） */
void releaseFormat(ClipFormat* slot) {
    if (slot == nullptr) {
        return;
    }
    XgMem_Free(slot->data);
    slot->data = nullptr;
    slot->bytes = 0;
    slot->used = false;
}

/* 通知所有已注册所有者（回调在变更线程上执行） */
void notifyOwners(uint32_t formats) {
    for (int32_t i = 0; i < kMaxOwners; ++i) {
        if (gClipboard.owners[i].used && gClipboard.owners[i].fn != nullptr) {
            gClipboard.owners[i].fn(formats, gClipboard.owners[i].user);
        }
    }
}

uint32_t currentFormatMask(void) {
    uint32_t mask = 0u;
    for (int32_t i = 0; i < kMaxFormats; ++i) {
        if (gClipboard.formats[i].used) {
            mask |= gClipboard.formats[i].format;
        }
    }
    return mask;
}

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 公共 API
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgClipboard_SetData(uint32_t fmt, const void* data, int32_t bytes) {
    if (!formatKnown(fmt)) {
        return XG_BAD_PARAM;
    }
    if (bytes < 0) {
        return XG_BAD_PARAM;
    }
    if (bytes > XG_CLIPBOARD_MAX_BYTES) {
        return XG_RANGE;  /* 跨进程数据面的防炸弹闸门 */
    }
    if (data == nullptr && bytes > 0) {
        return XG_BAD_PARAM;
    }

    ClipFormat* slot = findFormat(fmt);
    if (bytes == 0) {
        /* 空数据 = 清除该格式 */
        if (slot != nullptr) {
            releaseFormat(slot);
            notifyOwners(currentFormatMask());
        }
        return XG_OK;
    }

    void* copy = nullptr;
    const XgStatus st = XgMem_Alloc(static_cast<size_t>(bytes), &copy);
    if (st != XG_OK) {
        return st;
    }
    memcpy(copy, data, static_cast<size_t>(bytes));

    if (slot == nullptr) {
        for (int32_t i = 0; i < kMaxFormats; ++i) {
            if (!gClipboard.formats[i].used) {
                slot = &gClipboard.formats[i];
                break;
            }
        }
    }
    if (slot == nullptr) {
        XgMem_Free(copy);
        return XG_RANGE;  /* 格式槽已满 */
    }
    releaseFormat(slot);
    slot->used = true;
    slot->format = fmt;
    slot->bytes = bytes;
    slot->data = copy;
    notifyOwners(currentFormatMask());
    return XG_OK;
}

XgStatus XgClipboard_GetData(uint32_t fmt, void* buf, int32_t cap, int32_t* len) {
    if (!formatKnown(fmt)) {
        return XG_BAD_PARAM;
    }
    const ClipFormat* slot = findFormat(fmt);
    if (slot == nullptr) {
        return XG_NOT_FOUND;
    }
    if (buf == nullptr) {
        if (len != nullptr) {
            *len = slot->bytes;  /* 两段式第一段：报需求长度 */
        }
        return XG_OK;
    }
    if (cap < slot->bytes) {
        if (len != nullptr) {
            *len = slot->bytes;
        }
        return XG_OVERFLOW;
    }
    memcpy(buf, slot->data, static_cast<size_t>(slot->bytes));
    if (len != nullptr) {
        *len = slot->bytes;
    }
    return XG_OK;
}

XgStatus XgClipboard_AskFormats(uint32_t* mask) {
    if (mask == nullptr) {
        return XG_BAD_PARAM;
    }
    *mask = currentFormatMask();
    return XG_OK;
}

XgStatus XgClipboard_Clear(void) {
    for (int32_t i = 0; i < kMaxFormats; ++i) {
        releaseFormat(&gClipboard.formats[i]);
    }
    notifyOwners(0u);
    return XG_OK;
}

XgStatus XgClipboard_RegisterOwner(XgHandle owner, XgClipboardOwnerFn fn, void* user) {
    if (XgHandle_IsNull(owner)) {
        return XG_BAD_PARAM;
    }
    for (int32_t i = 0; i < kMaxOwners; ++i) {
        if (gClipboard.owners[i].used && XgHandle_Equal(gClipboard.owners[i].owner, owner)) {
            if (fn == nullptr) {
                gClipboard.owners[i].used = false;  /* 传空回调 = 注销 */
                return XG_OK;
            }
            return XG_ALREADY_EXISTS;
        }
    }
    if (fn == nullptr) {
        return XG_OK;  /* 未注册过，注销是幂等空操作 */
    }
    for (int32_t i = 0; i < kMaxOwners; ++i) {
        if (!gClipboard.owners[i].used) {
            gClipboard.owners[i].used = true;
            gClipboard.owners[i].owner = owner;
            gClipboard.owners[i].fn = fn;
            gClipboard.owners[i].user = user;
            return XG_OK;
        }
    }
    return XG_RANGE;  /* 所有者槽已满 */
}

/* ───────────────────────────────────────────────────────────────────────────
 * 内部访问
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_ClipboardFormatsMask(uint32_t* mask) {
    if (mask == nullptr) {
        return XG_BAD_PARAM;
    }
    *mask = currentFormatMask();
    return XG_OK;
}
