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
 *      存在的理由：接口先行冻结了公共头，而实现按工作流批次推进。在实现
 *      落地之前，每个导出函数都必须有符号——否则它就是"幽灵 API"
 *      （公共头有声明、src 无实现，链接期才暴露）。本仓的纪律是：
 *      骨架期的未实现 API 返回 `XG_NOT_IMPLEMENTED`（MILD 级），绝不返回
 *      伪成功——否则并行开发期会出现"编译过、行为错"的假绿灯。
 *
 *      **出参写零值**：失败路径也必须把出参写成确定值，避免调用方在错误
 *      处理里打印到未初始化内存（01 篇 §6 的两段式失败契约精神）。
 *      真实实现落地后重新运行生成器即可自动摘掉对应桩。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   本文件实现的全部 L1 平台抽象 层公共头导出函数
 *  不变量: 所有桩恒返回 XG_NOT_IMPLEMENTED（MILD）或等价的零值
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  自动生成（骨架期桩）
 *      2026-10-23  rev2  「说明」段数收敛：4→2 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *============================================================================*/

#include "XGUI/Platform/Window.h"

#include "XGUI/Core/Status.h"


#include <string.h>


#ifdef __cplusplus
extern "C" {
#endif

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
