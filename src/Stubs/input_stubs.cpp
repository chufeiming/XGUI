/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   input_stubs.cpp
 *  模块:   input（L5 输入与事件） / stubs（骨架期桩实现）
 *  职责:   L5 输入与事件 层公共头的**骨架期桩实现**（自动生成，勿手改）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件由 `tools/gen_stubs.py` 自动生成，请勿手工编辑。**
 *
 *      存在的理由：接口先行冻结了公共头，而实现按工作流批次推进。在实现
 *      落地之前，每个导出函数都必须**有符号**——否则它就是"幽灵 API"
 *      （公共头有声明、src 无实现，链接期才暴露）。本仓的纪律是：
 *      **骨架期的未实现 API 返回 `XG_NOT_IMPLEMENTED`（MILD 级），绝不返回
 *      伪成功**——否则并行开发期会出现"编译过、行为错"的假绿灯。
 *
 *      **出参写零值**：失败路径也必须把出参写成确定值，避免调用方在错误
 *      处理里打印到未初始化内存（01 篇 §6 的两段式失败契约精神）。
 *
 *      真实实现落地后**重新运行生成器**即可自动摘掉对应桩。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   本文件实现的全部 L5 输入与事件 层公共头导出函数
 *  不变量: 所有桩恒返回 XG_NOT_IMPLEMENTED（MILD）或等价的零值
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  自动生成（骨架期桩）
 *============================================================================*/

#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/Event.h"
#include "XGUI/Input/Gesture.h"
#include "XGUI/Input/IME.h"
#include "XGUI/Input/Keyboard.h"
#include "XGUI/Input/Pointer.h"
#include "XGUI/Input/Touch.h"

#include "XGUI/Core/Status.h"


#include <string.h>


#ifdef __cplusplus
extern "C" {
#endif

/* XGUI/Input/Dispatcher.h */
int64_t XgEventQueue_AskCount(void) {
    return 0;
}

/* XGUI/Input/Dispatcher.h */
XgStatus XgEventQueue_AskMergeStats(XgMergeStats* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Dispatcher.h */
XgStatus XgEventQueue_Dispatch(XgHandle target, XgEvent* event) {
    if (event != NULL) { memset(event, 0, sizeof(*event)); }
    (void)target;
    (void)event;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Dispatcher.h */
XgStatus XgEventQueue_DispatchPhase(XgHandle target, XgEvent* event, XgDispatchPhase phase) {
    if (event != NULL) { memset(event, 0, sizeof(*event)); }
    (void)target;
    (void)event;
    (void)phase;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Dispatcher.h */
XgStatus XgEventQueue_Post(XgHandle target, XgEvent* event, XgPostFlags flags) {
    if (event != NULL) { memset(event, 0, sizeof(*event)); }
    (void)target;
    (void)event;
    (void)flags;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Dispatcher.h */
XgStatus XgEventQueue_PostToThread(XgThreadId tid, XgEvent* event, XgPostFlags flags) {
    if (event != NULL) { memset(event, 0, sizeof(*event)); }
    (void)tid;
    (void)event;
    (void)flags;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Dispatcher.h */
XgStatus XgEventQueue_RegisterHandler(XgHandle target, XgEventHandlerFn fn, void* user) {
    (void)target;
    (void)fn;
    (void)user;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Dispatcher.h */
XgStatus XgEventQueue_SetLimits(int64_t queueLimit, int64_t poolCapacity) {
    (void)queueLimit;
    (void)poolCapacity;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Dispatcher.h */
XgStatus XgEventQueue_SetTrace(bool enabled) {
    (void)enabled;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Dispatcher.h */
XgStatus XgEventQueue_UnregisterHandler(XgHandle target) {
    (void)target;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Event.h */
XgStatus XgEventPool_AskStats(XgEventPoolStats* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Event.h */
bool XgEventType_IsGesture(XgEventType t) {
    (void)t;
    return false;
}

/* XGUI/Input/Event.h */
bool XgEventType_IsIme(XgEventType t) {
    (void)t;
    return false;
}

/* XGUI/Input/Event.h */
bool XgEventType_IsKey(XgEventType t) {
    (void)t;
    return false;
}

/* XGUI/Input/Event.h */
bool XgEventType_IsPointer(XgEventType t) {
    (void)t;
    return false;
}

/* XGUI/Input/Event.h */
bool XgEventType_IsTouch(XgEventType t) {
    (void)t;
    return false;
}

/* XGUI/Input/Event.h */
const char* XgEventType_Text(XgEventType t) {
    (void)t;
    return NULL;
}

/* XGUI/Input/Event.h */
uint64_t XgEvent_AskSerial(const XgEvent* ev) {
    (void)ev;
    return 0;
}

/* XGUI/Input/Event.h */
XgStatus XgEvent_AskSidecar(const XgEvent* ev, const void** data, int32_t* bytes) {
    if (bytes != NULL) { *bytes = 0; }
    (void)ev;
    (void)data;
    (void)bytes;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Event.h */
XgHandle XgEvent_AskTarget(const XgEvent* ev) {
    (void)ev;
    return (XgHandle)0;
}

/* XGUI/Input/Event.h */
XgStatus XgEvent_AskText(const XgEvent* ev, const char** out, int32_t* len) {
    if (len != NULL) { *len = 0; }
    (void)ev;
    (void)out;
    (void)len;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Event.h */
XgEventType XgEvent_AskType(const XgEvent* ev) {
    (void)ev;
    return (XgEventType)0;
}

/* XGUI/Input/Event.h */
XgStatus XgEvent_Init(XgEvent* ev, XgEventType type, XgHandle target) {
    if (ev != NULL) { memset(ev, 0, sizeof(*ev)); }
    (void)ev;
    (void)type;
    (void)target;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Event.h */
XgStatus XgEvent_SetTarget(XgEvent* ev, XgHandle target) {
    if (ev != NULL) { memset(ev, 0, sizeof(*ev)); }
    (void)ev;
    (void)target;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Gesture.h */
XgStatus XgGesture_AskId(uint32_t* out) {
    if (out != NULL) { *out = 0; }
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Gesture.h */
XgStatus XgGesture_AskState(uint32_t gestureId, uint8_t* state) {
    if (state != NULL) { *state = 0; }
    (void)gestureId;
    (void)state;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Gesture.h */
XgStatus XgGesture_Register(const XgGestureRecognizerDesc* desc) {
    (void)desc;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Gesture.h */
XgStatus XgGesture_Unregister(uint32_t gestureId) {
    (void)gestureId;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/IME.h */
XgStatus XgIme_AskCaps(XgImeContext ctx, uint32_t* caps) {
    if (caps != NULL) { *caps = 0; }
    (void)ctx;
    (void)caps;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/IME.h */
XgStatus XgIme_AskPreedit(XgImeContext ctx, const char** out, int32_t* len) {
    if (len != NULL) { *len = 0; }
    (void)ctx;
    (void)out;
    (void)len;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/IME.h */
XgStatus XgIme_AskState(XgImeContext ctx, XgImeState* out) {
    if (out != NULL) { *out = static_cast<XgImeState>(0); }
    (void)ctx;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/IME.h */
XgStatus XgIme_Cancel(XgImeContext ctx) {
    (void)ctx;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/IME.h */
XgStatus XgIme_Commit(XgImeContext ctx, const char* text, int32_t len) {
    (void)ctx;
    (void)text;
    (void)len;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/IME.h */
XgStatus XgIme_SetFocus(XgImeContext ctx, XgHandle target) {
    (void)ctx;
    (void)target;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/IME.h */
XgStatus XgIme_SynthesizeText(const XgKeyEvent* keyEv, const char** out, int32_t* len) {
    if (len != NULL) { *len = 0; }
    (void)keyEv;
    (void)out;
    (void)len;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Keyboard.h */
XgStatus XgKeyboard_AskRepeat(int32_t* delayMs, int32_t* rateHz) {
    if (delayMs != NULL) { *delayMs = 0; }
    if (rateHz != NULL) { *rateHz = 0; }
    (void)delayMs;
    (void)rateHz;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Keyboard.h */
XgStatus XgKeyboard_AskState(uint32_t key, uint8_t* state) {
    if (state != NULL) { *state = 0; }
    (void)key;
    (void)state;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Keyboard.h */
bool XgKeyboard_IsModifier(uint32_t key) {
    (void)key;
    return false;
}

/* XGUI/Input/Keyboard.h */
XgStatus XgKeyboard_MapKey(uint32_t nativeCode, uint32_t* key, uint32_t* modifiers) {
    if (key != NULL) { *key = 0; }
    if (modifiers != NULL) { *modifiers = 0; }
    (void)nativeCode;
    (void)key;
    (void)modifiers;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Pointer.h */
XgStatus XgPointer_AskButtons(uint32_t* mask) {
    if (mask != NULL) { *mask = 0; }
    (void)mask;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Pointer.h */
XgStatus XgPointer_AskCapture(XgHandle* out) {
    if (out != NULL) { *out = 0; }
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Pointer.h */
XgStatus XgPointer_AskHovered(XgHandle* out) {
    if (out != NULL) { *out = 0; }
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Pointer.h */
XgStatus XgPointer_AskPosition(float* outX, float* outY) {
    if (outX != NULL) { *outX = 0; }
    if (outY != NULL) { *outY = 0; }
    (void)outX;
    (void)outY;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Pointer.h */
XgStatus XgPointer_SetCapture(XgHandle target) {
    (void)target;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Touch.h */
XgStatus XgTouch_AskPoint(int32_t index, XgTouchPoint* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)index;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Touch.h */
XgStatus XgTouch_AskPointCount(int32_t* out) {
    if (out != NULL) { *out = 0; }
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Input/Touch.h */
XgStatus XgTouch_SetMaxPoints(int32_t max) {
    (void)max;
    return XG_NOT_IMPLEMENTED;
}

#ifdef __cplusplus
} /* extern "C" */
#endif
