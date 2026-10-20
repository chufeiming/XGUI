/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   app_stubs.cpp
 *  模块:   app（L9 应用与扩展） / stubs（骨架期桩实现）
 *  职责:   L9 应用与扩展 层公共头的**骨架期桩实现**（自动生成，勿手改）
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
 *  导出:   本文件实现的全部 L9 应用与扩展 层公共头导出函数
 *  不变量: 所有桩恒返回 XG_NOT_IMPLEMENTED（MILD）或等价的零值
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  自动生成（骨架期桩）
 *============================================================================*/

#include "XGUI/App/Application.h"
#include "XGUI/App/Locale.h"
#include "XGUI/App/Loop.h"
#include "XGUI/App/Plugin.h"
#include "XGUI/App/Resource.h"

#include "XGUI/Core/Status.h"


#include <string.h>


#ifdef __cplusplus
extern "C" {
#endif

/* XGUI/App/Application.h */
XgStatus XgApplication_AskConfig(XgApplication app, XgAppConfig* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)app;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Application.h */
XgStatus XgApplication_AskLoop(XgApplication app, XgLoop** out) {
    if (out != NULL) { *out = NULL; }
    (void)app;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Application.h */
XgStatus XgApplication_Create(const XgAppConfig* config, XgApplication* out) {
    if (out != NULL) { *out = 0; }
    (void)config;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Application.h */
XgStatus XgApplication_Destroy(XgApplication app) {
    (void)app;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Application.h */
XgStatus XgApplication_ProcessEvents(XgApplication app) {
    (void)app;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Application.h */
XgStatus XgApplication_SetConfig(XgApplication app, const XgAppConfig* config) {
    (void)app;
    (void)config;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_AskCalendar(XgLocale locale, const char* language, const char** out) {
    (void)locale;
    (void)language;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_AskCaretPolicy(XgLocale locale, const char* language, int32_t* out) {
    if (out != NULL) { *out = 0; }
    (void)locale;
    (void)language;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_AskCurrent(XgLocale locale, XgLocaleDesc* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)locale;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_AskDirection(XgLocale locale, int32_t* direction) {
    if (direction != NULL) { *direction = 0; }
    (void)locale;
    (void)direction;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_AskGeneration(XgLocale locale, uint64_t* generation) {
    if (generation != NULL) { *generation = 0; }
    (void)locale;
    (void)generation;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_AskInputProfile(XgLocale locale, const char* language, XgLocaleDesc* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)locale;
    (void)language;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_AskMissing(XgLocale locale, const char* key, bool* found) {
    if (found != NULL) { *found = 0; }
    (void)locale;
    (void)key;
    (void)found;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_AskPluralCategory(XgLocale locale, const char* language, double n, int32_t* out) {
    if (out != NULL) { *out = 0; }
    (void)locale;
    (void)language;
    (void)n;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_AskTextStretch(XgLocale locale, const char* language, int32_t* out) {
    if (out != NULL) { *out = 0; }
    (void)locale;
    (void)language;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_ClearDirectionOverride(XgLocale locale) {
    (void)locale;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_Close(XgLocale locale) {
    (void)locale;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_FormatDateTime(
    XgLocale locale,
    int32_t y,
    int32_t m,
    int32_t d,
    int32_t h,
    int32_t mi,
    int32_t s,
    const char* style,
    char* buf,
    int32_t cap,
    int32_t* len) {
    if (buf != NULL) { buf[0] = '\0'; }
    if (len != NULL) { *len = 0; }
    (void)locale;
    (void)y;
    (void)m;
    (void)d;
    (void)h;
    (void)mi;
    (void)s;
    (void)style;
    (void)buf;
    (void)cap;
    (void)len;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_FormatNumber(
    XgLocale locale,
    double value,
    const char* style,
    char* buf,
    int32_t cap,
    int32_t* len) {
    if (buf != NULL) { buf[0] = '\0'; }
    if (len != NULL) { *len = 0; }
    (void)locale;
    (void)value;
    (void)style;
    (void)buf;
    (void)cap;
    (void)len;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_Open(const XgLocaleDesc* desc, XgLocale* out) {
    if (out != NULL) { *out = 0; }
    (void)desc;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_RegisterChangeCallback(XgLocale locale, XgLocaleChangedFn fn, void* user) {
    (void)locale;
    (void)fn;
    (void)user;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_SetCurrent(XgLocale locale, const char* language) {
    (void)locale;
    (void)language;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Locale.h */
XgStatus XgLocale_SetDirection(XgLocale locale, int32_t direction) {
    (void)locale;
    (void)direction;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Loop.h */
XgStatus XgLoop_Create(XgLoop** out) {
    if (out != NULL) { *out = NULL; }
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Loop.h */
void XgLoop_Destroy(XgLoop* loop) {
    (void)loop;
}

/* XGUI/App/Loop.h */
XgStatus XgLoop_ProcessEvents(XgLoop* loop, int32_t maxEvents, int32_t* processed) {
    if (processed != NULL) { *processed = 0; }
    (void)loop;
    (void)maxEvents;
    (void)processed;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Loop.h */
XgStatus XgLoop_ProcessOnce(XgLoop* loop, int32_t timeoutMs, XgLoopResult* result) {
    if (result != NULL) { *result = static_cast<XgLoopResult>(0); }
    (void)loop;
    (void)timeoutMs;
    (void)result;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Loop.h */
XgStatus XgLoop_Quit(XgLoop* loop) {
    (void)loop;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Loop.h */
bool XgLoop_QuitRequested(XgLoop* loop) {
    (void)loop;
    return false;
}

/* XGUI/App/Loop.h */
XgStatus XgLoop_Run(XgLoop* loop) {
    (void)loop;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Plugin.h */
XgStatus XgPlugin_AskCapability(XgPluginId plugin, uint32_t* caps) {
    if (caps != NULL) { *caps = 0; }
    (void)plugin;
    (void)caps;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Plugin.h */
XgStatus XgPlugin_AskExtension(XgExtensionPoint point, const void** impl, uint32_t* implSize) {
    if (implSize != NULL) { *implSize = 0; }
    (void)point;
    (void)impl;
    (void)implSize;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Plugin.h */
XgStatus XgPlugin_RegisterCapability(XgPluginId plugin, uint32_t caps) {
    (void)plugin;
    (void)caps;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Plugin.h */
XgStatus XgPlugin_RegisterExtension(XgPluginId plugin, XgExtensionPoint point, const void* impl, uint32_t implSize) {
    (void)plugin;
    (void)point;
    (void)impl;
    (void)implSize;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Resource.h */
XgStatus XgResource_Close(XgResourceBundle bundle) {
    (void)bundle;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Resource.h */
const void* XgResource_Find(const char* path, XgResourceKind* kind) {
    if (kind != NULL) { *kind = static_cast<XgResourceKind>(0); }
    (void)path;
    (void)kind;
    return NULL;
}

/* XGUI/App/Resource.h */
XgStatus XgResource_Mount(XgResourceBundle bundle) {
    (void)bundle;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Resource.h */
XgStatus XgResource_Open(const char* path, XgResourceBundle* out) {
    if (out != NULL) { *out = 0; }
    (void)path;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Resource.h */
XgStatus XgResource_ReadBytes(const char* path, void* buf, int32_t cap, int32_t* len) {
    if (len != NULL) { *len = 0; }
    (void)path;
    (void)buf;
    (void)cap;
    (void)len;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/App/Resource.h */
XgStatus XgResource_Unmount(XgResourceBundle bundle) {
    (void)bundle;
    return XG_NOT_IMPLEMENTED;
}

#ifdef __cplusplus
} /* extern "C" */
#endif
