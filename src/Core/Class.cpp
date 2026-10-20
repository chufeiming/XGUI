/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Class.cpp
 *  模块:   core（L0 底座） / class（对象类枚举与亲和）
 *  职责:   对象类文本、类层次判定与对象类/亲和查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **类查询走对象表，不缓存**：对象类在对象的整个生命周期内不变，
 *      但缓存类信息需要在每次创建/销毁时维护一份镜像表，且镜像与真值不一致时
 *      会产生"类型判断错误但指针有效"的难查故障——收益远小于风险。
 *
 *      **亲和线程的返回值语义**：XG_THREAD_INVALID 表示**无亲和限制**
 *      （immutable 数据，可跨线程只读），而不是"没有这个属性"。两种含义必须
 *      区分：前者放行，后者是错误。
 *------------------------------------------------------------------------------
 *  依赖:   core/class、core/internal/store
 *  导出:   XgClass_IsWidget、XgClass_Text、XgObject_Class、XgObject_Affinity
 *  不变量: 见 Class.h 的不变量行
 *  线程:   immutable / thread-safe（经对象表内部锁）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#include "XGUI/Core/Class.h"

#include "XGUI/Core/Diag.h"

#include "Core/Internal/Store.h"

bool XgClass_IsWidget(XgClass cls) {
    return cls == XG_CLASS_WIDGET;
}

const char* XgClass_Text(XgClass cls) {
    switch (cls) {
        case XG_CLASS_INVALID:        return "INVALID";
        case XG_CLASS_OBJECT:         return "OBJECT";
        case XG_CLASS_WIDGET:         return "WIDGET";
        case XG_CLASS_ITEM:           return "ITEM";
        case XG_CLASS_WINDOW:         return "WINDOW";
        case XG_CLASS_SURFACE:        return "SURFACE";
        case XG_CLASS_LAYOUT:         return "LAYOUT";
        case XG_CLASS_STYLESHEET:     return "STYLESHEET";
        case XG_CLASS_FONT:           return "FONT";
        case XG_CLASS_IMAGE:          return "IMAGE";
        case XG_CLASS_TEXTURE:        return "TEXTURE";
        case XG_CLASS_PAINTER:        return "PAINTER";
        case XG_CLASS_CURSOR:         return "CURSOR";
        case XG_CLASS_IME_CTX:        return "IME_CTX";
        case XG_CLASS_ACCESSIBLE:     return "ACCESSIBLE";
        case XG_CLASS_TIMER:          return "TIMER";
        case XG_CLASS_APPLICATION:    return "APPLICATION";
        case XG_CLASS_ACCESSIBLE_ROLE:return "ACCESSIBLE_ROLE";
        default:                      return "XG_CLASS_UNKNOWN";
    }
}

XgStatus XgObject_Class(XgObject obj, XgClass* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgSlot* slot = nullptr;
    XG_PROPAGATE(XgStore_Resolve(obj, XG_CLASS_INVALID, &slot));
    *out = slot->cls;
    return XG_OK;
}

XgStatus XgObject_Affinity(XgObject obj, XgThreadId* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgSlot* slot = nullptr;
    XG_PROPAGATE(XgStore_Resolve(obj, XG_CLASS_INVALID, &slot));
    *out = slot->affinity;
    return XG_OK;
}
