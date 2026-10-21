/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ShellMenuModel.cpp
 *  模块:   shell（L8 窗口外壳） / internal（菜单模型只读视图实现）
 *  职责:   菜单项遍历、按标识查找、快照/标签读取与确定性文本转储
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **转储是确定性的**：项树按**插入序深度优先**遍历，输出格式固定 ⇒ 同一
 *      串命令两次转储**逐字节相同**（确定性验收的证据来源）。
 *
 *      **两段式读取**：先传 buf=NULL/cap=0 取需求长度，再传足量缓冲取值；
 *      缓冲不足返回 XG_OVERFLOW 并把**需求字节数**（含结尾 NUL）写进 *len。
 *
 *      **遍历一律迭代**：项树深度受限但兄弟数不定 ⇒ 用父链/兄链上溯代替
 *      递归（禁递归纪律）。
 *------------------------------------------------------------------------------
 *  依赖:   shell/internal/shellmenumodel、shell/internal/shellstore、
 *          core/thread
 *  导出:   XgI_ShellMenu_*
 *  不变量: 转储顺序 = 插入序深度优先；每行对应且仅对应一个菜单项
 *  线程:   与所属菜单同线程（跨线程访问由解析路径拒绝）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：菜单模型只读视图）
 *============================================================================*/
#include "Shell/Internal/ShellMenuModel.h"

#include <string.h>

#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Thread.h"

namespace {

/* ── 文本缓冲写入器（两段式：先算长度，再取值） ───────────────────────── */
struct TextSink {
    char*   buf;
    int32_t cap;
    int32_t len;
};

void sinkBegin(TextSink& sink, char* buf, int32_t cap) {
    sink.buf = buf;
    sink.cap = cap;
    sink.len = 0;
}

void sinkAppendChar(TextSink& sink, char c) {
    if (sink.buf != nullptr && sink.len + 1 < sink.cap) {
        sink.buf[sink.len] = c;
    }
    sink.len += 1;
}

void sinkAppend(TextSink& sink, const char* text) {
    if (text == nullptr) {
        return;
    }
    const size_t n = strlen(text);
    if (sink.buf != nullptr && sink.len + static_cast<int32_t>(n) < sink.cap) {
        memcpy(sink.buf + sink.len, text, n);
    }
    sink.len += static_cast<int32_t>(n);
}

void sinkAppendUint(TextSink& sink, uint32_t value) {
    char digits[12];
    int32_t n = 0;
    if (value == 0u) {
        digits[n] = '0';
        n = 1;
    }
    while (value > 0u && n < 12) {
        digits[n] = static_cast<char>('0' + static_cast<int32_t>(value % 10u));
        value /= 10u;
        n += 1;
    }
    while (n > 0) {
        n -= 1;
        sinkAppendChar(sink, digits[n]);
    }
}

/// 解析菜单项槽位（不校验线程亲和：调用方已持有层内互斥量）。
XgShellSlot* itemSlotOf(XgMenuItem item) {
    XgShellSlot* slot = nullptr;
    if (XgI_ShellStore_Resolve(item, XG_SHELL_OBJ_MENU_ITEM, &slot) != XG_OK) {
        return nullptr;
    }
    return slot;
}

/// 解析菜单槽位（不校验线程亲和：调用方已持有层内互斥量）。
XgShellSlot* menuSlotOf(XgMenu menu) {
    XgShellSlot* slot = nullptr;
    if (XgI_ShellStore_Resolve(menu, XG_SHELL_OBJ_MENU, &slot) != XG_OK) {
        return nullptr;
    }
    return slot;
}

/// 把项树转储进 sink（插入序深度优先）。
void dumpItems(const XgShellSlot* menuSlot, TextSink& sink) {
    XgMenuItem cur = menuSlot->menu.firstRoot;
    while (cur != XG_HANDLE_NULL) {
        XgShellSlot* slot = itemSlotOf(cur);
        if (slot == nullptr) {
            return;
        }
        sinkAppendUint(sink, slot->item.depth);
        sinkAppendChar(sink, ' ');
        sinkAppendUint(sink, slot->item.id);
        sinkAppendChar(sink, ' ');
        sinkAppendUint(sink, slot->item.keyCode);
        sinkAppendChar(sink, ' ');
        sinkAppendUint(sink, slot->item.mods);
        sinkAppendChar(sink, ' ');
        uint32_t flags = 0u;
        if (slot->item.stateFn != nullptr) {
            flags |= 1u;
        }
        if (slot->item.hasShortcut) {
            flags |= 2u;
        }
        sinkAppendUint(sink, flags);
        sinkAppendChar(sink, ' ');
        sinkAppend(sink, slot->item.label);
        sinkAppendChar(sink, '\n');
        cur = XgI_ShellMenu_NextItem(cur);
    }
}

} // namespace

XgMenuItem XgI_ShellMenu_NextItem(XgMenuItem cur) {
    XgShellSlot* slot = itemSlotOf(cur);
    if (slot == nullptr) {
        return XG_HANDLE_NULL;
    }
    if (slot->item.firstChild != XG_HANDLE_NULL) {
        return slot->item.firstChild;
    }
    XgMenuItem node = cur;
    while (node != XG_HANDLE_NULL) {
        XgShellSlot* current = itemSlotOf(node);
        if (current == nullptr) {
            return XG_HANDLE_NULL;
        }
        if (current->item.nextSibling != XG_HANDLE_NULL) {
            return current->item.nextSibling;
        }
        node = current->item.parent;
    }
    return XG_HANDLE_NULL;
}

XgMenuItem XgI_ShellMenu_FindById(XgMenu menu, XgMenuItemId id) {
    const XgShellSlot* menuSlot = menuSlotOf(menu);
    if (menuSlot == nullptr) {
        return XG_HANDLE_NULL;
    }
    XgMenuItem cur = menuSlot->menu.firstRoot;
    while (cur != XG_HANDLE_NULL) {
        XgShellSlot* slot = itemSlotOf(cur);
        if (slot == nullptr) {
            return XG_HANDLE_NULL;
        }
        if (slot->item.id == id) {
            return cur;
        }
        cur = XgI_ShellMenu_NextItem(cur);
    }
    return XG_HANDLE_NULL;
}

XgStatus XgI_ShellMenu_AskItem(XgMenuItem item, XgShellItemInfo* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgShellSlot* slot = itemSlotOf(item);
    if (slot == nullptr) {
        return XG_STALE_HANDLE;
    }
    const XgStatus affinity = XgThread_AssertAffinity(slot->affinity);
    if (affinity != XG_OK) {
        return affinity;
    }
    uint32_t children = 0u;
    XgMenuItem child = slot->item.firstChild;
    while (child != XG_HANDLE_NULL) {
        children += 1u;
        const XgShellSlot* childSlot = itemSlotOf(child);
        if (childSlot == nullptr) {
            break;
        }
        child = childSlot->item.nextSibling;
    }
    out->id = slot->item.id;
    out->keyCode = slot->item.keyCode;
    out->mods = slot->item.mods;
    out->depth = slot->item.depth;
    out->childCount = children;
    out->hasShortcut = slot->item.hasShortcut;
    out->hasStateFn = (slot->item.stateFn != nullptr);
    out->hasParent = (slot->item.parent != XG_HANDLE_NULL);
    return XG_OK;
}

XgStatus XgI_ShellMenu_AskLabel(XgMenuItem item, char* buf, int32_t cap, int32_t* len) {
    if (buf != nullptr && cap == 0) {
        return XG_BAD_PARAM;
    }
    const XgShellSlot* slot = itemSlotOf(item);
    if (slot == nullptr) {
        return XG_STALE_HANDLE;
    }
    const XgStatus affinity = XgThread_AssertAffinity(slot->affinity);
    if (affinity != XG_OK) {
        return affinity;
    }
    const char* text = (slot->item.label != nullptr) ? slot->item.label : "";
    const int32_t required = static_cast<int32_t>(strlen(text));
    if (buf == nullptr || cap == 0) {
        if (len != nullptr) {
            *len = required;
        }
        return XG_OK;
    }
    if (cap < required + 1) {
        if (len != nullptr) {
            *len = required + 1;
        }
        return XG_OVERFLOW;
    }
    memcpy(buf, text, static_cast<size_t>(required) + 1u);
    if (len != nullptr) {
        *len = required;
    }
    return XG_OK;
}

XgStatus XgI_ShellMenu_Count(XgMenu menu, uint32_t* count) {
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgShellSlot* slot = menuSlotOf(menu);
    if (slot == nullptr) {
        return XG_STALE_HANDLE;
    }
    const XgStatus affinity = XgThread_AssertAffinity(slot->affinity);
    if (affinity != XG_OK) {
        return affinity;
    }
    *count = slot->menu.itemCount;
    return XG_OK;
}

XgStatus XgI_ShellMenu_RootCount(XgMenu menu, uint32_t* count) {
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgShellSlot* slot = menuSlotOf(menu);
    if (slot == nullptr) {
        return XG_STALE_HANDLE;
    }
    const XgStatus affinity = XgThread_AssertAffinity(slot->affinity);
    if (affinity != XG_OK) {
        return affinity;
    }
    *count = slot->menu.rootCount;
    return XG_OK;
}

XgStatus XgI_ShellMenu_Dump(XgMenu menu, char* buf, int32_t cap, int32_t* len) {
    if (buf != nullptr && cap == 0) {
        return XG_BAD_PARAM;
    }
    const XgShellSlot* menuSlot = menuSlotOf(menu);
    if (menuSlot == nullptr) {
        return XG_STALE_HANDLE;
    }
    const XgStatus affinity = XgThread_AssertAffinity(menuSlot->affinity);
    if (affinity != XG_OK) {
        return affinity;
    }

    TextSink counter;
    sinkBegin(counter, nullptr, 0);
    dumpItems(menuSlot, counter);
    const int32_t required = counter.len;

    if (buf == nullptr || cap == 0) {
        if (len != nullptr) {
            *len = required;
        }
        return XG_OK;
    }
    if (cap < required + 1) {
        if (len != nullptr) {
            *len = required + 1;
        }
        return XG_OVERFLOW;
    }
    TextSink out;
    sinkBegin(out, buf, cap);
    dumpItems(menuSlot, out);
    buf[out.len] = '\0';
    if (len != nullptr) {
        *len = out.len;
    }
    return XG_OK;
}
