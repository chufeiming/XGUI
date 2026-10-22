/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Gesture.cpp
 *  模块:   input（L5 输入与事件） / gesture（手势识别器）
 *  职责:   手势识别器的注册/注销/状态查询与指针流驱动的认领仲裁
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **手势与指针事件分工明确**：指针事件是原始输入，手势是语义化派生。二者
 *      并存——应用常要原始位置做自定义绘制，同时要标准交互。识别器观察原始指针
 *      流：本层在事件派发前把指针事件喂给识别器；识别器越过阈值即认领该手势，
 *      此后同源的指针事件被吞掉（不再送达目标），改为产出 `XG_EVENT_GESTURE_*`
 *      事件（03 篇 §9.1）。
 *
 *      **认领仲裁按注册顺序 + 独占标志**：多个识别器可能同时匹配同一串输入。
 *      规则：① 先注册者优先；② 已有认领在手时其它识别器不再认领；③ 标了
 *      `XG_GESTURE_FLAG_EXCLUSIVE` 的识别器认领后独占。其余识别器不静默失败——
 *      它们的公开状态保持 `XG_GESTURE_STATE_NONE`（未认领），可被上层查询。阈
 *      值语义按手势种类分：位移类（拖动/滑动/缩放/旋转）的 threshold 是逻辑像
 *      素；长按类的 threshold 是毫秒；<= 0 时取内核默认值。
 *
 *      **单指缩放/旋转的刻度**：缩放/旋转需要多点几何（两点距离/夹角），而冻结
 *      面没有"把触摸流喂给识别器"的入口 ⇒ 本层对缩放/旋转只做触点数与位移的判
 *      定，刻度值恒为 1000（1.0）。契约缺口见交付报告。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、input/gesture、input/event、
 *          input/internal/inputcore（同层与向下）
 *  导出:   XgGesture_Register/AskId/Unregister/AskState
 *  不变量: 手势 id 全局唯一且不复用；同一手势同一时刻至多一个识别器持有认领；
 *          识别器数量 <= 上限
 *  线程:   识别器表由互斥保护；查询为只读
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *      2026-10-23  rev2  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *============================================================================*/
#include "Input/Internal/InputCore.h"

#include <cmath>

namespace {

using xgui::input::InputState;
using xgui::input::GestureEntry;

/// 单次手势的最长时长（微秒；03 篇 A.8 的 10000 ms）。
constexpr uint64_t kMaxDurationUs = 10000u * 1000u;

/// 单次事件最多产出的手势事件数（超出的计入丢弃计数）。
constexpr int32_t kMaxPendingGestureEvents = 4;

/// 待投递的手势事件。
struct PendingGesture {
    XgEventType type = XG_EVENT_GESTURE_BEGIN;
    uint32_t    gestureId = 0u;
    int32_t     dx = 0;
    int32_t     dy = 0;
    uint8_t     state = XG_GESTURE_STATE_NONE;
};

/// 取识别器的位移阈值（像素；<= 0 取内核默认）。
float gestureSlopThreshold(const GestureEntry& g) {
    return (g.desc.threshold > 0) ? static_cast<float>(g.desc.threshold)
                                  : static_cast<float>(XG_GESTURE_THRESHOLD);
}

/// 取长按阈值（毫秒；<= 0 取内核默认）。
int32_t gestureLongPressMs(const GestureEntry& g) {
    return (g.desc.threshold > 0) ? g.desc.threshold : XG_GESTURE_LONG_PRESS_MS;
}

}  // namespace

XgStatus XgGesture_Register(const XgGestureRecognizerDesc* desc) {
    if (desc == nullptr) {
        return XG_BAD_PARAM;
    }
    if (desc->structSize != static_cast<int32_t>(sizeof(XgGestureRecognizerDesc))) {
        return XG_BAD_PARAM;
    }
    if (desc->reserved != 0) {
        return XG_BAD_PARAM;  /* 保留字段必须为 0 */
    }
    if (desc->kind < XG_GESTURE_DRAG || desc->kind > XG_GESTURE_PAN) {
        return XG_RANGE;
    }
    if (desc->threshold < 0) {
        return XG_RANGE;
    }
    if (desc->maxPointers != 0u && desc->minPointers > desc->maxPointers) {
        return XG_RANGE;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (st.gestures.size() >= xgui::input::kMaxGestureCount) {
        return XG_OVERFLOW;
    }
    GestureEntry entry;
    entry.id = st.nextGestureId;
    st.nextGestureId += 1u;
    entry.desc = *desc;
    entry.state = XG_GESTURE_STATE_NONE;
    st.gestures.push_back(entry);
    st.lastGestureId = entry.id;
    return XG_OK;
}

XgStatus XgGesture_AskId(uint32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (st.lastGestureId == 0u) {
        return XG_NOT_FOUND;
    }
    *out = st.lastGestureId;
    return XG_OK;
}

XgStatus XgGesture_Unregister(uint32_t gestureId) {
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    for (size_t i = 0; i < st.gestures.size(); ++i) {
        if (st.gestures[i].id == gestureId) {
            st.gestures.erase(st.gestures.begin() + static_cast<ptrdiff_t>(i));
            return XG_OK;
        }
    }
    return XG_NOT_FOUND;
}

XgStatus XgGesture_AskState(uint32_t gestureId, uint8_t* state) {
    if (state == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    for (const GestureEntry& g : st.gestures) {
        if (g.id == gestureId) {
            *state = g.state;
            return XG_OK;
        }
    }
    return XG_NOT_FOUND;
}

namespace xgui {
namespace input {

bool feedGesture(const XgEvent& ev) {
    const bool isDown = (ev.type == XG_EVENT_POINTER_DOWN);
    const bool isMove = (ev.type == XG_EVENT_POINTER_MOVE);
    const bool isUp = (ev.type == XG_EVENT_POINTER_UP);
    const bool isCancel = (ev.type == XG_EVENT_POINTER_CANCEL);
    if (!isDown && !isMove && !isUp && !isCancel) {
        return false;
    }

    PendingGesture pending[kMaxPendingGestureEvents];
    int32_t pendingCount = 0;
    bool swallowed = false;
    bool dropped = false;

    {
        InputState& st = inputState();
        std::lock_guard<std::mutex> lock(st.mutex);

        /* 认领在握（已认领的识别器未结束前，其它识别器不得再认领） */
        bool claimHeld = false;
        bool exclusiveHeld = false;
        for (const GestureEntry& g : st.gestures) {
            if (!g.active) {
                continue;
            }
            claimHeld = true;
            if ((g.desc.flags & XG_GESTURE_FLAG_EXCLUSIVE) != 0u) {
                exclusiveHeld = true;
            }
        }

        for (GestureEntry& g : st.gestures) {
            if (isDown) {
                g.pressed = true;
                g.active = false;
                g.state = XG_GESTURE_STATE_NONE;
                g.downX = ev.u.pointer.screenX;
                g.downY = ev.u.pointer.screenY;
                g.downStamp = ev.stamp;
                g.pointers = (st.touch.count > 0) ? static_cast<uint32_t>(st.touch.count) : 1u;
                continue;
            }
            if (isUp || isCancel) {
                if (!g.pressed) {
                    continue;
                }
                if (g.active) {
                    g.state = (isCancel ? XG_GESTURE_STATE_CANCEL : XG_GESTURE_STATE_END);
                    if (pendingCount < kMaxPendingGestureEvents) {
                        PendingGesture& item = pending[pendingCount];
                        item.type = (isCancel ? XG_EVENT_GESTURE_CANCEL : XG_EVENT_GESTURE_END);
                        item.gestureId = g.id;
                        item.dx = static_cast<int32_t>(ev.u.pointer.screenX - g.downX);
                        item.dy = static_cast<int32_t>(ev.u.pointer.screenY - g.downY);
                        item.state = g.state;
                        pendingCount += 1;
                    } else {
                        dropped = true;
                    }
                } else {
                    g.state = XG_GESTURE_STATE_NONE;
                }
                g.pressed = false;
                g.active = false;
                continue;
            }

            /* POINTER_MOVE */
            if (!g.pressed) {
                continue;
            }
            const uint32_t pointers = (st.touch.count > 0) ? static_cast<uint32_t>(st.touch.count) : 1u;
            if (pointers < g.desc.minPointers ||
                (g.desc.maxPointers != 0u && pointers > g.desc.maxPointers)) {
                g.pressed = false;
                g.state = XG_GESTURE_STATE_NONE;
                continue;
            }
            if (ev.stamp > g.downStamp && (ev.stamp - g.downStamp) > kMaxDurationUs) {
                g.state = XG_GESTURE_STATE_CANCEL;
                g.active = false;
                g.pressed = false;
                continue;
            }

            const float dx = ev.u.pointer.screenX - g.downX;
            const float dy = ev.u.pointer.screenY - g.downY;
            const float dist = std::sqrt(dx * dx + dy * dy);

            if (g.desc.kind == XG_GESTURE_LONG_PRESS) {
                const uint64_t elapsed = (ev.stamp > g.downStamp) ? (ev.stamp - g.downStamp) : 0u;
                const uint64_t needUs =
                    static_cast<uint64_t>(gestureLongPressMs(g)) * 1000u;
                if (elapsed >= needUs && !claimHeld && !exclusiveHeld) {
                    g.active = true;
                    g.state = XG_GESTURE_STATE_UPDATE;
                    claimHeld = true;
                    swallowed = true;
                    if (pendingCount < kMaxPendingGestureEvents) {
                        PendingGesture& item = pending[pendingCount];
                        item.type = XG_EVENT_GESTURE_BEGIN;
                        item.gestureId = g.id;
                        item.dx = static_cast<int32_t>(dx);
                        item.dy = static_cast<int32_t>(dy);
                        item.state = g.state;
                        pendingCount += 1;
                    } else {
                        dropped = true;
                    }
                }
                continue;
            }

            if (g.active) {
                g.state = XG_GESTURE_STATE_UPDATE;
                if (pendingCount < kMaxPendingGestureEvents) {
                    PendingGesture& item = pending[pendingCount];
                    item.type = XG_EVENT_GESTURE_UPDATE;
                    item.gestureId = g.id;
                    item.dx = static_cast<int32_t>(dx);
                    item.dy = static_cast<int32_t>(dy);
                    item.state = g.state;
                    pendingCount += 1;
                } else {
                    dropped = true;
                }
                continue;
            }

            if (dist > static_cast<float>(XG_GESTURE_SLOP)) {
                g.state = XG_GESTURE_STATE_BEGIN;
            }
            if (dist >= gestureSlopThreshold(g) && !claimHeld && !exclusiveHeld) {
                g.active = true;
                g.state = XG_GESTURE_STATE_UPDATE;
                claimHeld = true;
                swallowed = true;
                if (pendingCount < kMaxPendingGestureEvents) {
                    PendingGesture& item = pending[pendingCount];
                    item.type = XG_EVENT_GESTURE_BEGIN;
                    item.gestureId = g.id;
                    item.dx = static_cast<int32_t>(dx);
                    item.dy = static_cast<int32_t>(dy);
                    item.state = g.state;
                    pendingCount += 1;
                } else {
                    dropped = true;
                }
            }
        }
        if (dropped) {
            st.stats.rejectedCount += 1;
        }
    }

    /* 锁外投递手势事件（避免在持锁路径上回调上层） */
    for (int32_t i = 0; i < pendingCount; ++i) {
        XgEvent gev;
        if (XgEvent_Init(&gev, pending[i].type, ev.target) != XG_OK) {
            continue;
        }
        gev.u.gesture.gestureId = pending[i].gestureId;
        gev.u.gesture.scale = 1000;
        gev.u.gesture.rotation = 0;
        gev.u.gesture.translationX = pending[i].dx;
        gev.u.gesture.translationY = pending[i].dy;
        gev.u.gesture.state = pending[i].state;
        gev.origin = ev.origin;
        (void)postEvent(ev.target, &gev, XG_POST_DEFAULT);
    }
    return swallowed;
}

}  // namespace input
}  // namespace xgui
