/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Event.cpp
 *  模块:   input（L5 输入与事件） / event（事件类型与事件数据）
 *  职责:   事件本体的初始化与读取、事件类型文本与分类、侧表旁路存储、事件池统计
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **事件是数据不是对象**：tag 判别值 + POD 联合体，无 vtable、无堆分配。
 *      派发热路径只做一次 switch，零间接。序号是事件的身份证：`XgEvent_Init`
 *      分配全局单调递增的 serial，序号用于保序、去重与诊断溯源。侧表（变长数据）
 *      以 serial 为键挂在层内侧表索引上——`XgEvent` 结构里没有指针（载荷禁指针，
 *      见 03 篇 §2.2），侧表因此不能靠事件自身携带指针，只能靠序号索引回去。
 *
 *      **侧表三条生命周期**：① 随事件一起生死（派发结束即回收）；② 派发期间有效、
 *      派发后立即失效（处理器要持有必须复制）；③ 合并时不共享（避免悬垂）。侧表
 *      空闲池必须在进程退出时归还：侧表是 `XgMem_Alloc` 出来的堆块，空闲池
 *      此前只按"超 64 条才整体归还"的策略回收 ⇒ 退出时残留整批丢失（消毒器报
 *      泄漏）。修法：空闲池的归还口抽成 `flushSidecarPoolLocked`，被淘汰
 *      （`releaseSidecarImpl`）与队列销毁（`teardownStateLocked`）共用同一条
 *      路径。限额前置：侧表分配之前先查池容量，超限返回 `XG_OOM`——不静默截断
 *      文本（截断会让 IME 提交出半个词，比失败更难查）。
 *
 *      **返回值的所有权**：本文件对外返回的裸指针一律 borrowed（仅在当前调用
 *      栈内有效，调用方禁止释放）：`XgEvent_AskText` 返回的文本指向事件内联区或
 *      侧表数据区；`XgEvent_AskSidecar` 返回的侧表视图随派发结束失效。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、core/mem、core/diag、
 *          input/event、input/internal/inputcore（同层与向下）
 *  导出:   XgEvent_Init/AskType/AskSerial/SetTarget/AskTarget/AskText/AskSidecar、
 *          XgEventType_Text/IsPointer/IsKey/IsTouch/IsIme/IsGesture、
 *          XgEventPool_AskStats
 *  不变量: 事件的 serial 全局唯一且单调递增；侧表按 serial 唯一；
 *          侧表字节数 == 载荷声明的 textBytes/composingBytes 之和
 *  线程:   事件本体无状态（immutable 语义）；侧表索引与池统计由互斥保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *      2026-10-21  rev2  抽出 flushSidecarPoolLocked（侧表空闲池的统一归还口）
 *      2026-10-23  rev3  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *      2026-10-24  rev4  XgEvent_AskText / XgEvent_AskSidecar 的失败路径**不再
 *                      写出参**（AGENTS §3.2「失败不写出参」/ 01 篇 §6 出参语义表）
 *============================================================================*/
#include "Input/Internal/InputCore.h"

#include <string.h>

#include "XGUI/Core/Diag.h"

namespace {

using xgui::input::InputState;
using xgui::input::XgEventSidecar;

/// 侧表空闲池的保留条数（超出则整体归还分配器，避免池无限膨胀）。
constexpr size_t kSidecarFreeKeep = 64u;

/// 取侧表索引条目（**调用方须已持锁**）。
XgEventSidecar* findSidecarLocked(InputState& st, uint64_t serial) {
    auto it = st.sidecars.find(serial);
    if (it == st.sidecars.end()) {
        return nullptr;
    }
    return it->second;
}

/// 释放侧表（**调用方须已持锁**）。
void releaseSidecarImpl(InputState& st, uint64_t serial) {
    auto it = st.sidecars.find(serial);
    if (it == st.sidecars.end()) {
        return;
    }
    XgEventSidecar* sc = it->second;
    st.sidecars.erase(it);
    if (st.sidecarLive > 0) {
        st.sidecarLive -= 1;
    }
    st.sidecarFree.push_back(sc);
    /* 空闲池过长 ⇒ 整体归还分配器（池字节回落，限额重新可用） */
    xgui::input::flushSidecarPoolLocked(st, kSidecarFreeKeep);
}

/// 文本是否落在"键事件内联区"（UTF-8，最长 7 字节 + NUL）。
bool isKeyTextType(XgEventType type) {
    return type == XG_EVENT_KEY_DOWN || type == XG_EVENT_KEY_UP ||
           type == XG_EVENT_KEY_REPEAT || type == XG_EVENT_TEXT_INPUT ||
           type == XG_EVENT_DEAD_KEY;
}

/// 文本是否落在"IME 侧表"（提交串 / 预编辑串）。
bool isImeTextType(XgEventType type) {
    return type == XG_EVENT_IME_PREEDIT || type == XG_EVENT_IME_COMMIT ||
           type == XG_EVENT_IME_CANDIDATES;
}

}  // namespace

/* ── 事件本体 ────────────────────────────────────────────────────────────── */

XgStatus XgEvent_Init(XgEvent* ev, XgEventType type, XgHandle target) {
    if (ev == nullptr) {
        return XG_BAD_PARAM;
    }
    if (type == XG_EVENT_NONE) {
        return XG_BAD_PARAM;
    }
    memset(ev, 0, sizeof(*ev));
    ev->type = type;
    ev->target = target;
    ev->stamp = xgui::input::nowMicros();
    ev->serial = xgui::input::nextSerial();
    return XG_OK;
}

XgEventType XgEvent_AskType(const XgEvent* ev) {
    if (ev == nullptr) {
        return XG_EVENT_NONE;
    }
    return ev->type;
}

uint64_t XgEvent_AskSerial(const XgEvent* ev) {
    if (ev == nullptr) {
        return 0u;
    }
    return ev->serial;
}

XgStatus XgEvent_SetTarget(XgEvent* ev, XgHandle target) {
    if (ev == nullptr) {
        return XG_BAD_PARAM;
    }
    ev->target = target;
    return XG_OK;
}

XgHandle XgEvent_AskTarget(const XgEvent* ev) {
    if (ev == nullptr) {
        return XG_HANDLE_NULL;
    }
    return ev->target;
}

XgStatus XgEvent_AskText(const XgEvent* ev, const char** out, int32_t* len) {
    if (ev == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6）：不在入口把 *len 预置 0
     *   ⇒ 任何 XG_NOT_FOUND 路径上 len 都保持调用方原值（"长度 0"与"没有文本"
     *   对调用方不可区分 ⇒ 那正是要消灭的半写状态）。 */
    if (isKeyTextType(ev->type)) {
        if (ev->u.key.text[0] == '\0') {
            return XG_NOT_FOUND;
        }
        const size_t n = strlen(ev->u.key.text);
        *out = ev->u.key.text;
        if (len != nullptr) {
            *len = static_cast<int32_t>(n);
        }
        return XG_OK;
    }
    if (!isImeTextType(ev->type)) {
        return XG_NOT_FOUND;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    XgEventSidecar* sc = findSidecarLocked(st, ev->serial);
    if (sc == nullptr) {
        return XG_NOT_FOUND;
    }
    /* 侧表布局：提交串在前、预编辑串在后（长度由载荷声明） */
    const uint32_t textBytes = ev->u.ime.textBytes;
    const uint32_t composingBytes = ev->u.ime.composingBytes;
    if (textBytes > 0u && textBytes <= sc->bytes) {
        *out = reinterpret_cast<const char*>(sc->data);
        if (len != nullptr) {
            *len = static_cast<int32_t>(textBytes);
        }
        return XG_OK;
    }
    if (composingBytes > 0u && composingBytes <= sc->bytes) {
        *out = reinterpret_cast<const char*>(sc->data);
        if (len != nullptr) {
            *len = static_cast<int32_t>(composingBytes);
        }
        return XG_OK;
    }
    return XG_NOT_FOUND;
}

XgStatus XgEvent_AskSidecar(const XgEvent* ev, const void** data, int32_t* bytes) {
    if (ev == nullptr || data == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6）：不预置 *bytes = 0
     *   ⇒ XG_NOT_FOUND 路径上 bytes 保持调用方原值。 */
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    XgEventSidecar* sc = findSidecarLocked(st, ev->serial);
    if (sc == nullptr) {
        return XG_NOT_FOUND;
    }
    *data = static_cast<const void*>(sc->data);
    if (bytes != nullptr) {
        *bytes = static_cast<int32_t>(sc->bytes);
    }
    return XG_OK;
}

/* ── 事件类型文本与分类 ─────────────────────────────────────────────────── */

const char* XgEventType_Text(XgEventType t) {
    switch (t) {
        case XG_EVENT_NONE:                return "NONE";
        case XG_EVENT_OBJECT_DESTROYED:    return "OBJECT_DESTROYED";
        case XG_EVENT_PROPERTY_CHANGED:    return "PROPERTY_CHANGED";
        case XG_EVENT_CHILD_ADDED:         return "CHILD_ADDED";
        case XG_EVENT_CHILD_REMOVED:       return "CHILD_REMOVED";
        case XG_EVENT_PARENT_CHANGED:      return "PARENT_CHANGED";
        case XG_EVENT_FOCUS_IN:            return "FOCUS_IN";
        case XG_EVENT_FOCUS_OUT:           return "FOCUS_OUT";
        case XG_EVENT_THEME_CHANGED:       return "THEME_CHANGED";
        case XG_EVENT_SCALE_CHANGED:       return "SCALE_CHANGED";
        case XG_EVENT_POINTER_ENTER:       return "POINTER_ENTER";
        case XG_EVENT_POINTER_LEAVE:       return "POINTER_LEAVE";
        case XG_EVENT_POINTER_MOVE:        return "POINTER_MOVE";
        case XG_EVENT_POINTER_DOWN:        return "POINTER_DOWN";
        case XG_EVENT_POINTER_UP:          return "POINTER_UP";
        case XG_EVENT_POINTER_BUTTON:      return "POINTER_BUTTON";
        case XG_EVENT_POINTER_WHEEL:       return "POINTER_WHEEL";
        case XG_EVENT_POINTER_CANCEL:      return "POINTER_CANCEL";
        case XG_EVENT_KEY_DOWN:            return "KEY_DOWN";
        case XG_EVENT_KEY_UP:              return "KEY_UP";
        case XG_EVENT_KEY_REPEAT:          return "KEY_REPEAT";
        case XG_EVENT_TEXT_INPUT:          return "TEXT_INPUT";
        case XG_EVENT_DEAD_KEY:            return "DEAD_KEY";
        case XG_EVENT_TOUCH_BEGIN:         return "TOUCH_BEGIN";
        case XG_EVENT_TOUCH_UPDATE:        return "TOUCH_UPDATE";
        case XG_EVENT_TOUCH_END:           return "TOUCH_END";
        case XG_EVENT_TOUCH_CANCEL:        return "TOUCH_CANCEL";
        case XG_EVENT_PEN_ENTER:           return "PEN_ENTER";
        case XG_EVENT_PEN_MOVE:            return "PEN_MOVE";
        case XG_EVENT_PEN_LEAVE:           return "PEN_LEAVE";
        case XG_EVENT_PEN_PRESSURE:        return "PEN_PRESSURE";
        case XG_EVENT_GESTURE_BEGIN:       return "GESTURE_BEGIN";
        case XG_EVENT_GESTURE_UPDATE:      return "GESTURE_UPDATE";
        case XG_EVENT_GESTURE_END:         return "GESTURE_END";
        case XG_EVENT_GESTURE_CANCEL:      return "GESTURE_CANCEL";
        case XG_EVENT_IME_PREEDIT:         return "IME_PREEDIT";
        case XG_EVENT_IME_COMMIT:          return "IME_COMMIT";
        case XG_EVENT_IME_CANDIDATES:      return "IME_CANDIDATES";
        case XG_EVENT_IME_CONTEXT_CHANGED: return "IME_CONTEXT_CHANGED";
        case XG_EVENT_SCROLL:              return "SCROLL";
        case XG_EVENT_SCROLL_END:          return "SCROLL_END";
        case XG_EVENT_WINDOW_RESIZED:      return "WINDOW_RESIZED";
        case XG_EVENT_WINDOW_EXPOSED:      return "WINDOW_EXPOSED";
        case XG_EVENT_WINDOW_CLOSE_REQ:    return "WINDOW_CLOSE_REQ";
        case XG_EVENT_WINDOW_ENTER:        return "WINDOW_ENTER";
        case XG_EVENT_WINDOW_LEAVE:        return "WINDOW_LEAVE";
        case XG_EVENT_WINDOW_LOST:         return "WINDOW_LOST";
        case XG_EVENT_TIMER:               return "TIMER";
        case XG_EVENT_ASYNC_COMPLETE:      return "ASYNC_COMPLETE";
        case XG_EVENT_WIDGET_DESTROY:      return "WIDGET_DESTROY";
        case XG_EVENT_PLUGIN_BASE:         return "PLUGIN_BASE";
        default:                           return "XG_EVENT_UNKNOWN";
    }
}

bool XgEventType_IsPointer(XgEventType t) {
    const uint32_t v = static_cast<uint32_t>(t);
    return v >= 0x0100u && v <= 0x01FFu;
}

bool XgEventType_IsKey(XgEventType t) {
    const uint32_t v = static_cast<uint32_t>(t);
    return v >= 0x0200u && v <= 0x02FFu;
}

bool XgEventType_IsTouch(XgEventType t) {
    const uint32_t v = static_cast<uint32_t>(t);
    return v >= 0x0300u && v <= 0x03FFu;
}

bool XgEventType_IsIme(XgEventType t) {
    const uint32_t v = static_cast<uint32_t>(t);
    return v >= 0x0500u && v <= 0x05FFu;
}

bool XgEventType_IsGesture(XgEventType t) {
    const uint32_t v = static_cast<uint32_t>(t);
    return v >= 0x0400u && v <= 0x04FFu;
}

/* ── 事件池统计 ──────────────────────────────────────────────────────────── */

XgStatus XgEventPool_AskStats(XgEventPoolStats* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    out->poolBytes = st.poolBytes;
    out->poolCapacity = st.poolCapacity;
    out->liveEvents = st.liveEvents;
    out->sidecarBytes = st.sidecarBytes;
    out->sidecarLive = st.sidecarLive;
    out->allocCount = st.allocCount;
    out->freeCount = st.freeCount;
    return XG_OK;
}

/* ── 层内：侧表旁路存储 ──────────────────────────────────────────────────── */

namespace xgui {
namespace input {

void flushSidecarPoolLocked(InputState& st, size_t keep) {
    if (st.sidecarFree.size() <= keep) {
        return;
    }
    for (XgEventSidecar* dead : st.sidecarFree) {
        const int64_t bytes = static_cast<int64_t>(sizeof(XgEventSidecar)) +
                              static_cast<int64_t>(dead->capacity);
        st.sidecarBytes -= bytes;
        st.freeCount += 1;
        XgMem_Free(dead);
    }
    st.sidecarFree.clear();
}

XgStatus attachSidecar(XgEvent* ev, const char* data, uint32_t bytes) {
    if (ev == nullptr || (data == nullptr && bytes != 0u)) {
        return XG_BAD_PARAM;
    }
    InputState& st = inputState();
    std::lock_guard<std::mutex> lock(st.mutex);

    /* 同一事件重复挂接 ⇒ 旧的先回收（不泄漏） */
    releaseSidecarLocked(ev->serial);

    uint32_t padded = ((bytes + kSidecarGranularity - 1u) / kSidecarGranularity) *
                      kSidecarGranularity;
    if (padded == 0u) {
        padded = kSidecarGranularity;
    }

    /* 优先复用空闲侧表（容量足够即可） */
    XgEventSidecar* sc = nullptr;
    for (auto it = st.sidecarFree.begin(); it != st.sidecarFree.end(); ++it) {
        if ((*it)->capacity >= padded) {
            sc = *it;
            st.sidecarFree.erase(it);
            break;
        }
    }
    if (sc == nullptr) {
        /* 限额前置：分配之前先查池容量 */
        const int64_t need = static_cast<int64_t>(sizeof(XgEventSidecar)) +
                             static_cast<int64_t>(padded);
        if (st.poolBytes + st.sidecarBytes + need > st.poolCapacity) {
            return XG_OOM;
        }
        void* raw = nullptr;
        XG_PROPAGATE(XgMem_Alloc(static_cast<size_t>(need), &raw));
        sc = static_cast<XgEventSidecar*>(raw);
        sc->capacity = padded;
        sc->data = reinterpret_cast<uint8_t*>(sc + 1);
        st.sidecarBytes += need;
        st.allocCount += 1;
    }
    if (bytes > 0u && data != nullptr) {
        memcpy(sc->data, data, bytes);
    }
    sc->bytes = bytes;
    sc->refs = 1u;
    st.sidecars[ev->serial] = sc;
    st.sidecarLive += 1;
    return XG_OK;
}

void releaseSidecar(const XgEvent* ev) {
    if (ev == nullptr) {
        return;
    }
    InputState& st = inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    releaseSidecarImpl(st, ev->serial);
}

void releaseSidecarLocked(uint64_t serial) {
    InputState& st = inputState();
    releaseSidecarImpl(st, serial);
}

}  // namespace input
}  // namespace xgui
