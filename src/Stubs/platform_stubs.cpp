/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   platform_stubs.cpp
 *  模块:   platform（L1 平台抽象） / stubs（骨架期桩实现）
 *  职责:   L1 平台抽象 层公共头的**骨架期桩实现**（自动生成，勿手改）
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
 *  导出:   本文件实现的全部 L1 平台抽象 层公共头导出函数
 *  不变量: 所有桩恒返回 XG_NOT_IMPLEMENTED（MILD）或等价的零值
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  自动生成（骨架期桩）
 *============================================================================*/

#include "XGUI/Platform/Clipboard.h"
#include "XGUI/Platform/Cursor.h"
#include "XGUI/Platform/Display.h"
#include "XGUI/Platform/HiDpi.h"
#include "XGUI/Platform/InputDevice.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Surface.h"
#include "XGUI/Platform/Theme.h"
#include "XGUI/Platform/Window.h"

#include "XGUI/Core/Status.h"


#include <string.h>


#ifdef __cplusplus
extern "C" {
#endif

/* XGUI/Platform/Clipboard.h */
XgStatus XgClipboard_AskFormats(uint32_t* mask) {
    if (mask != NULL) { *mask = 0; }
    (void)mask;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Clipboard.h */
XgStatus XgClipboard_Clear(void) {
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Clipboard.h */
XgStatus XgClipboard_GetData(uint32_t fmt, void* buf, int32_t cap, int32_t* len) {
    if (len != NULL) { *len = 0; }
    (void)fmt;
    (void)buf;
    (void)cap;
    (void)len;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Clipboard.h */
XgStatus XgClipboard_RegisterOwner(XgHandle owner, XgClipboardOwnerFn fn, void* user) {
    (void)owner;
    (void)fn;
    (void)user;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Clipboard.h */
XgStatus XgClipboard_SetData(uint32_t fmt, const void* data, int32_t bytes) {
    (void)fmt;
    (void)data;
    (void)bytes;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Cursor.h */
XgStatus XgCursor_AskCurrent(XgHandle* out) {
    if (out != NULL) { *out = 0; }
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Cursor.h */
XgStatus XgCursor_Create(const XgCursorDesc* desc, XgHandle* out) {
    if (out != NULL) { *out = 0; }
    (void)desc;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Cursor.h */
XgStatus XgCursor_Destroy(XgHandle cursor) {
    (void)cursor;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Cursor.h */
XgStatus XgCursor_Set(XgHandle cursor) {
    (void)cursor;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Display.h */
XgStatus XgDisplay_AskGeneration(XgDisplay display, uint64_t* gen) {
    if (gen != NULL) { *gen = 0; }
    (void)display;
    (void)gen;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Display.h */
XgStatus XgDisplay_AskGeometry(XgDisplay display, int32_t* x, int32_t* y, int32_t* width, int32_t* height) {
    if (x != NULL) { *x = 0; }
    if (y != NULL) { *y = 0; }
    if (width != NULL) { *width = 0; }
    if (height != NULL) { *height = 0; }
    (void)display;
    (void)x;
    (void)y;
    (void)width;
    (void)height;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Display.h */
XgStatus XgDisplay_AskName(XgDisplay display, char* buf, int32_t cap, int32_t* len) {
    if (buf != NULL) { buf[0] = '\0'; }
    if (len != NULL) { *len = 0; }
    (void)display;
    (void)buf;
    (void)cap;
    (void)len;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Display.h */
XgStatus XgDisplay_AskRefreshRate(XgDisplay display, float* out) {
    if (out != NULL) { *out = 0; }
    (void)display;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Display.h */
XgStatus XgDisplay_AskScaleFactor(XgDisplay display, float* out) {
    if (out != NULL) { *out = 0; }
    (void)display;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Display.h */
XgStatus XgDisplay_AskWorkArea(XgDisplay display, int32_t* x, int32_t* y, int32_t* width, int32_t* height) {
    if (x != NULL) { *x = 0; }
    if (y != NULL) { *y = 0; }
    if (width != NULL) { *width = 0; }
    if (height != NULL) { *height = 0; }
    (void)display;
    (void)x;
    (void)y;
    (void)width;
    (void)height;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/HiDpi.h */
XgStatus XgHiDpi_AskPixelRatio(XgHandle window, float* out) {
    if (out != NULL) { *out = 0; }
    (void)window;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/HiDpi.h */
XgStatus XgHiDpi_AskScaleFactor(XgHandle window, float* out) {
    if (out != NULL) { *out = 0; }
    (void)window;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/HiDpi.h */
XgStatus XgHiDpi_AskTransform(XgHandle window, XgDeviceTransform* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)window;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/HiDpi.h */
XgStatus XgHiDpi_MapToLogical(XgHandle window, float inX, float inY, float* outX, float* outY) {
    if (outX != NULL) { *outX = 0; }
    if (outY != NULL) { *outY = 0; }
    (void)window;
    (void)inX;
    (void)inY;
    (void)outX;
    (void)outY;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/HiDpi.h */
XgStatus XgHiDpi_MapToPhysical(XgHandle window, float inX, float inY, float* outX, float* outY) {
    if (outX != NULL) { *outX = 0; }
    if (outY != NULL) { *outY = 0; }
    (void)window;
    (void)inX;
    (void)inY;
    (void)outX;
    (void)outY;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/HiDpi.h */
XgStatus XgHiDpi_RoundScale(float raw, uint32_t mode, float* out) {
    if (out != NULL) { *out = 0; }
    (void)raw;
    (void)mode;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/InputDevice.h */
XgStatus XgInputDevice_AskCount(int32_t* n) {
    if (n != NULL) { *n = 0; }
    (void)n;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/InputDevice.h */
XgStatus XgInputDevice_AskGeneration(uint64_t* gen) {
    if (gen != NULL) { *gen = 0; }
    (void)gen;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/InputDevice.h */
XgStatus XgInputDevice_AskInfo(int32_t index, XgInputDeviceInfo* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)index;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Platform.h */
XgStatus XgPlatform_AskBackendName(char* buf, int32_t cap, int32_t* len) {
    if (buf != NULL) { buf[0] = '\0'; }
    if (len != NULL) { *len = 0; }
    (void)buf;
    (void)cap;
    (void)len;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Platform.h */
XgStatus XgPlatform_AskCaps(uint32_t* caps) {
    if (caps != NULL) { *caps = 0; }
    (void)caps;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Platform.h */
XgStatus XgPlatform_AskDisplay(int32_t index, XgDisplayDesc* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)index;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Platform.h */
XgStatus XgPlatform_AskDisplayCount(int32_t* n) {
    if (n != NULL) { *n = 0; }
    (void)n;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Platform.h */
XgStatus XgPlatform_DumpDiagnostics(char* buf, int32_t cap, int32_t* len) {
    if (buf != NULL) { buf[0] = '\0'; }
    if (len != NULL) { *len = 0; }
    (void)buf;
    (void)cap;
    (void)len;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Platform.h */
bool XgPlatform_HasCap(uint32_t cap) {
    (void)cap;
    return false;
}

/* XGUI/Platform/Platform.h */
XgStatus XgPlatform_Initialize(const XgPlatformOptions* opts) {
    (void)opts;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Platform.h */
XgStatus XgPlatform_Shutdown(void) {
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Surface.h */
XgStatus XgSurface_AskFormat(XgHandle surface, uint32_t* format) {
    if (format != NULL) { *format = 0; }
    (void)surface;
    (void)format;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Surface.h */
XgStatus XgSurface_AskLost(XgHandle surface, bool* lost) {
    if (lost != NULL) { *lost = 0; }
    (void)surface;
    (void)lost;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Surface.h */
XgStatus XgSurface_AskNativeHandle(XgHandle surface, const void** out) {
    (void)surface;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Surface.h */
XgStatus XgSurface_Create(const XgSurfaceDesc* desc, XgHandle* out) {
    if (out != NULL) { *out = 0; }
    (void)desc;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Surface.h */
XgStatus XgSurface_Destroy(XgHandle surface) {
    (void)surface;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Surface.h */
XgStatus XgSurface_Present(XgHandle surface, uint32_t flags) {
    (void)surface;
    (void)flags;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Theme.h */
XgStatus XgTheme_AskFont(XgHandle theme, const XgThemeFont* request, XgThemeFont* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)theme;
    (void)request;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Theme.h */
XgStatus XgTheme_AskGeneration(XgHandle theme, uint64_t* gen) {
    if (gen != NULL) { *gen = 0; }
    (void)theme;
    (void)gen;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Theme.h */
XgStatus XgTheme_AskIcon(
    XgHandle theme,
    uint32_t iconId,
    XgThemeIconInfo* info,
    void* rgba,
    int32_t cap,
    int32_t* written) {
    if (info != NULL) { memset(info, 0, sizeof(*info)); }
    if (written != NULL) { *written = 0; }
    (void)theme;
    (void)iconId;
    (void)info;
    (void)rgba;
    (void)cap;
    (void)written;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Theme.h */
XgStatus XgTheme_AskPalette(XgHandle theme, XgPalette* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)theme;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Theme.h */
XgStatus XgTheme_AskPixelMetric(XgHandle theme, uint32_t metric, int32_t* out) {
    if (out != NULL) { *out = 0; }
    (void)theme;
    (void)metric;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Theme.h */
XgStatus XgTheme_Refresh(XgHandle theme) {
    (void)theme;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Window.h */
XgStatus XgWindow_AskBounds(XgHandle window, int32_t* x, int32_t* y, int32_t* width, int32_t* height) {
    if (x != NULL) { *x = 0; }
    if (y != NULL) { *y = 0; }
    if (width != NULL) { *width = 0; }
    if (height != NULL) { *height = 0; }
    (void)window;
    (void)x;
    (void)y;
    (void)width;
    (void)height;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Window.h */
XgStatus XgWindow_AskNativeHandle(XgHandle window, const void** out) {
    (void)window;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Window.h */
XgStatus XgWindow_AskState(XgHandle window, uint32_t* state) {
    if (state != NULL) { *state = 0; }
    (void)window;
    (void)state;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Window.h */
XgStatus XgWindow_AskTitle(XgHandle window, char* buf, int32_t cap, int32_t* len) {
    if (buf != NULL) { buf[0] = '\0'; }
    if (len != NULL) { *len = 0; }
    (void)window;
    (void)buf;
    (void)cap;
    (void)len;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Window.h */
XgStatus XgWindow_Create(const XgWindowDesc* desc, XgHandle* out) {
    if (out != NULL) { *out = 0; }
    (void)desc;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Window.h */
XgStatus XgWindow_Destroy(XgHandle window) {
    (void)window;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Window.h */
XgStatus XgWindow_Hide(XgHandle window) {
    (void)window;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Window.h */
XgStatus XgWindow_SetBounds(XgHandle window, int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)window;
    (void)x;
    (void)y;
    (void)width;
    (void)height;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Window.h */
XgStatus XgWindow_SetTitle(XgHandle window, const char* utf8) {
    (void)window;
    (void)utf8;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Platform/Window.h */
XgStatus XgWindow_Show(XgHandle window, uint32_t flags) {
    (void)window;
    (void)flags;
    return XG_NOT_IMPLEMENTED;
}

#ifdef __cplusplus
} /* extern "C" */
#endif
