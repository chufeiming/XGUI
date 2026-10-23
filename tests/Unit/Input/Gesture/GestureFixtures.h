/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   GestureFixtures.h
 *  模块:   tests（单元测试） / input（L5 输入与事件） / gesture（手势语义）
 *  职责:   手势语义用例的夹具：可控时间戳的事件构造、手势事件记录器与队列排空
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **时间必须可控**：长按/滑动/超时用例依赖事件时间戳的**相对差值**；用真实
 *      时钟则测试既慢又不确定 ⇒ 夹具一律**显式注入**时间戳（微秒）。
 *
 *      **手势事件走队列**：认领产出的 `XG_EVENT_GESTURE_*` 是**投递**到目标队列
 *      的（不是同步送达）⇒ 用例必须显式排空队列才能观测到事件序列；不排空则相
 *      同手势的 UPDATE 会被 03 篇 §4.2 的合并策略折叠掉（那是设计，不是缺陷）。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、input/internal/inputcore（白盒）
 *  导出:   命名空间 xgui_gesture_test 的夹具
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（L5 手势语义闭合）
 *============================================================================*/
#ifndef XGUI_TESTS_UNIT_INPUT_GESTURE_GESTUREFIXTURES_H
#define XGUI_TESTS_UNIT_INPUT_GESTURE_GESTUREFIXTURES_H

#include <stdint.h>
#include <string.h>

#include "../InputFixtures.h"

#include "XGUI/Input/Event.h"
#include "XGUI/Input/Gesture.h"
#include "XGUI/Input/Pointer.h"

namespace xgui_gesture_test {

using xgui_input_test::makeTarget;
using xgui_input_test::resetInput;

/// 事件日志：分别统计指针事件与手势事件，并记下手势事件的类型/状态/刻度序列。
struct EventLog {
    int32_t     total = 0;      ///< 到达处理器的事件总数
    int32_t     pointers = 0;   ///< 到达处理器的指针事件数
    int32_t     touches = 0;    ///< 到达处理器的触摸事件数
    int32_t     gestures = 0;   ///< 到达处理器的手势事件数
    XgEventType lastGesture = XG_EVENT_NONE;
    uint8_t     lastGestureState = 0xFFu;
    int32_t     lastScale = 0;
    int32_t     lastRotation = 0;
    int32_t     lastTranslationX = 0;
    int32_t     lastTranslationY = 0;
    XgEventType types[16] = {};   ///< 手势事件类型序列
    uint8_t     states[16] = {};  ///< 手势事件状态序列
    int32_t     count = 0;        ///< 已记录的手势事件数
};

/// 记录器处理器：统计到达的事件并记下手势事件载荷。
inline XgDispatchResult logHandler(XgEvent* ev, void* user) {
    EventLog* log = static_cast<EventLog*>(user);
    if (log == nullptr) {
        return XG_DISPATCH_CONTINUE;
    }
    log->total += 1;
    if (XgEventType_IsPointer(ev->type)) {
        log->pointers += 1;
    }
    if (XgEventType_IsTouch(ev->type)) {
        log->touches += 1;
    }
    if (XgEventType_IsGesture(ev->type)) {
        log->gestures += 1;
        log->lastGesture = ev->type;
        log->lastGestureState = ev->u.gesture.state;
        log->lastScale = ev->u.gesture.scale;
        log->lastRotation = ev->u.gesture.rotation;
        log->lastTranslationX = ev->u.gesture.translationX;
        log->lastTranslationY = ev->u.gesture.translationY;
        if (log->count < 16) {
            log->types[log->count] = ev->type;
            log->states[log->count] = ev->u.gesture.state;
            log->count += 1;
        }
    }
    return XG_DISPATCH_CONTINUE;
}

/// 登记记录器（目标成为有效事件目标 ⇒ 事件才会真正送达）。
inline XgStatus registerLog(XgHandle target, EventLog* log) {
    return XgEventQueue_RegisterHandler(target, &logHandler, log);
}

/// 排空事件队列（把手势事件真正派发给目标 ⇒ 可观测）。
inline void drainQueue() {
    (void)xgui::input::pumpQueue();
}

/// 构造带显式时间戳的指针事件（屏幕坐标与局部坐标同值）。
inline XgEvent stampedPointer(XgEventType type, XgHandle target, float x, float y, uint64_t stamp) {
    XgEvent ev;
    memset(&ev, 0, sizeof(ev));
    (void)XgEvent_Init(&ev, type, target);
    ev.stamp = stamp;
    ev.u.pointer.screenX = x;
    ev.u.pointer.screenY = y;
    ev.u.pointer.positionX = x;
    ev.u.pointer.positionY = y;
    ev.u.pointer.deviceId = 1u;
    ev.u.pointer.button = XG_POINTER_BUTTON_LEFT;
    ev.u.pointer.buttons = XG_POINTER_BUTTON_LEFT;
    return ev;
}

/// 造一个触摸点（坐标即逻辑像素）。
inline XgTouchPoint touchPoint(uint32_t id, float x, float y) {
    XgTouchPoint p;
    memset(&p, 0, sizeof(p));
    p.id = id;
    p.positionX = x;
    p.positionY = y;
    p.pressure = 1.0f;
    p.isPrimary = (id == 1u) ? 1u : 0u;
    return p;
}

/// 构造带显式时间戳的多点触摸事件（相位按事件类型给出）。
inline XgEvent stampedTouch(XgEventType type, XgHandle target, const XgTouchPoint* points,
                            uint32_t count, uint64_t stamp) {
    XgEvent ev;
    memset(&ev, 0, sizeof(ev));
    (void)XgEvent_Init(&ev, type, target);
    ev.stamp = stamp;
    ev.u.touch.count = static_cast<uint8_t>(count);
    uint8_t phase = XG_TOUCH_PHASE_BEGIN;
    if (type == XG_EVENT_TOUCH_UPDATE) {
        phase = XG_TOUCH_PHASE_UPDATE;
    } else if (type == XG_EVENT_TOUCH_END) {
        phase = XG_TOUCH_PHASE_END;
    } else if (type == XG_EVENT_TOUCH_CANCEL) {
        phase = XG_TOUCH_PHASE_CANCEL;
    }
    for (uint32_t i = 0; i < count && i < XG_TOUCH_MAX_POINTS; ++i) {
        ev.u.touch.points[i] = points[i];
        ev.u.touch.points[i].phase = phase;
        ev.u.touch.points[i].pressure = 1.0f;
    }
    return ev;
}

/// 造一个手势识别器描述。
inline XgGestureRecognizerDesc gestureDesc(int32_t kind, uint32_t minPointers, uint32_t maxPointers,
                                           int32_t threshold, int32_t priority, uint32_t flags) {
    XgGestureRecognizerDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.structSize = static_cast<int32_t>(sizeof(XgGestureRecognizerDesc));
    desc.kind = kind;
    desc.minPointers = minPointers;
    desc.maxPointers = maxPointers;
    desc.threshold = threshold;
    desc.priority = priority;
    desc.flags = flags;
    desc.reserved = 0;
    return desc;
}

/// 注册一个识别器并取回 id。
inline XgStatus registerGesture(const XgGestureRecognizerDesc& desc, uint32_t* id) {
    const XgStatus rc = XgGesture_Register(&desc);
    if (rc != XG_OK) {
        return rc;
    }
    return XgGesture_AskId(id);
}

/// 读回识别器的公开状态（查询失败返回 0xFF）。
inline uint8_t askState(uint32_t id) {
    uint8_t state = 0xFFu;
    (void)XgGesture_AskState(id, &state);
    return state;
}

}  // namespace xgui_gesture_test

#endif /* XGUI_TESTS_UNIT_INPUT_GESTURE_GESTUREFIXTURES_H */
