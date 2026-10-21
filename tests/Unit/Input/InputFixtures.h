/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   InputFixtures.h
 *  模块:   tests（单元测试） / input（L5 输入与事件）
 *  职责:   L5 单元测试的共用夹具：目标句柄构造、处理器记录器、事件构造与状态复位
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **目标句柄不依赖任何层的对象表**：L5 判"有效事件目标"的依据是"已登记事件
 *      处理器"，故测试用固定分区号 + 槽号造出稳定句柄——不需要 L0 对象表参与，
 *      也不需要 L7 控件存在（L5 不依赖控件）。
 *
 *      **每个用例自带复位**：L5 的状态是进程级的，用例之间必须互不污染 ⇒ 夹具
 *      提供 `resetInput()`（白盒内部入口），每个用例开头调用一次。
 *
 *      **记录器同时是"正例"的证据**：负例断言"没报错"没有意义 ⇒ 记录器记录调用
 *      次数与事件字段，用例据此断言"正例确实改变了结果"。
 *------------------------------------------------------------------------------
 *  依赖:   xgui/input（公共头）、input/internal/inputcore（白盒，仅测试可见）
 *  导出:   命名空间 xgui_input_test 的夹具
 *  不变量: 无
 *  线程:   单线程（另有一条用例专门验证跨线程访问被拒）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *============================================================================*/
#ifndef XGUI_TESTS_UNIT_INPUT_INPUTFIXTURES_H
#define XGUI_TESTS_UNIT_INPUT_INPUTFIXTURES_H

#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Input/Internal/InputCore.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/Event.h"

namespace xgui_input_test {

/// 测试用的目标分区号（L5 测试私有；与任何层的分区号都不同）。
constexpr uint32_t kTestPartition = 9u;

/// 处理器记录器：记录调用次数、事件类型、目标与文本。
struct Recorder {
    int32_t          calls = 0;
    XgEventType      lastType = XG_EVENT_NONE;
    XgHandle         lastTarget = XG_HANDLE_NULL;
    XgDispatchResult result = XG_DISPATCH_CONTINUE;
    char             lastText[16] = {0};
};

/// 造一个稳定的测试目标句柄。
inline XgHandle makeTarget(uint32_t slot) {
    return XgHandle_Make(slot, 1u, kTestPartition);
}

/// 记录器处理器（登记给目标）。
inline XgDispatchResult recordHandler(XgEvent* ev, void* user) {
    Recorder* rec = static_cast<Recorder*>(user);
    if (rec == nullptr) {
        return XG_DISPATCH_CONTINUE;
    }
    rec->calls += 1;
    rec->lastType = ev->type;
    rec->lastTarget = ev->target;
    rec->lastText[0] = '\0';
    const char* text = nullptr;
    int32_t len = 0;
    if (XgEvent_AskText(ev, &text, &len) == XG_OK && text != nullptr && len > 0 &&
        len < static_cast<int32_t>(sizeof(rec->lastText))) {
        memcpy(rec->lastText, text, static_cast<size_t>(len));
        rec->lastText[len] = '\0';
    }
    return rec->result;
}

/// 登记记录器（目标成为有效事件目标）。
inline XgStatus registerRecorder(XgHandle target, Recorder* rec) {
    return XgEventQueue_RegisterHandler(target, &recordHandler, rec);
}

/// 复位 L5 输入状态（白盒内部入口；用例之间互不污染）。
inline void resetInput() {
    xgui::input::resetForTesting();
}

/// 构造一个指针事件（屏幕坐标与局部坐标同值）。
inline XgEvent makePointerEvent(XgEventType type, XgHandle target, float x, float y) {
    XgEvent ev;
    memset(&ev, 0, sizeof(ev));
    (void)XgEvent_Init(&ev, type, target);
    ev.u.pointer.screenX = x;
    ev.u.pointer.screenY = y;
    ev.u.pointer.positionX = x;
    ev.u.pointer.positionY = y;
    ev.u.pointer.deviceId = 1u;
    return ev;
}

/// 构造一个键盘事件。
inline XgEvent makeKeyEvent(XgEventType type, XgHandle target, uint32_t key) {
    XgEvent ev;
    memset(&ev, 0, sizeof(ev));
    (void)XgEvent_Init(&ev, type, target);
    ev.u.key.key = key;
    ev.u.key.phase = (type == XG_EVENT_KEY_UP) ? XG_KEY_PHASE_UP : XG_KEY_PHASE_DOWN;
    ev.u.key.deviceId = 1u;
    return ev;
}

/// 构造一个触摸事件（单点）。
inline XgEvent makeTouchEvent(XgEventType type, XgHandle target, uint32_t id, float x, float y) {
    XgEvent ev;
    memset(&ev, 0, sizeof(ev));
    (void)XgEvent_Init(&ev, type, target);
    ev.u.touch.count = 1u;
    ev.u.touch.points[0].id = id;
    ev.u.touch.points[0].positionX = x;
    ev.u.touch.points[0].positionY = y;
    ev.u.touch.points[0].pressure = 1.0f;
    ev.u.touch.points[0].phase = (type == XG_EVENT_TOUCH_END) ? XG_TOUCH_PHASE_END
                                       : (type == XG_EVENT_TOUCH_UPDATE ? XG_TOUCH_PHASE_UPDATE
                                                                       : XG_TOUCH_PHASE_BEGIN);
    return ev;
}

}  // namespace xgui_input_test

#endif /* XGUI_TESTS_UNIT_INPUT_INPUTFIXTURES_H */
