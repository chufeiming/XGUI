/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   layout_stubs.cpp
 *  模块:   layout（L6 布局） / stubs（骨架期桩实现）
 *  职责:   L6 布局 层公共头的**骨架期桩实现**（自动生成，勿手改）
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
 *  导出:   本文件实现的全部 L6 布局 层公共头导出函数
 *  不变量: 所有桩恒返回 XG_NOT_IMPLEMENTED（MILD）或等价的零值
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  自动生成（骨架期桩）
 *============================================================================*/

#include "XGUI/Layout/Constraint.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Grid.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Layout/Scroll.h"
#include "XGUI/Layout/Stack.h"

#include "XGUI/Core/Status.h"


#include <string.h>


#ifdef __cplusplus
extern "C" {
#endif

/* XGUI/Layout/Constraint.h */
XgStatus XgConstraint_Add(XgHandle container, const XgConstraint* c) {
    (void)container;
    (void)c;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Constraint.h */
XgStatus XgConstraint_Ask(XgHandle container, XgConstraint* buf, int32_t cap, int32_t* outCount) {
    if (buf != NULL) { memset(buf, 0, sizeof(*buf)); }
    if (outCount != NULL) { *outCount = 0; }
    (void)container;
    (void)buf;
    (void)cap;
    (void)outCount;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Constraint.h */
XgStatus XgConstraint_Clear(XgHandle container) {
    (void)container;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Constraint.h */
XgStatus XgConstraint_Remove(XgHandle container, const XgConstraint* c) {
    (void)container;
    (void)c;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Flex.h */
XgStatus XgFlex_AskItem(XgLayout layout, XgHandle child, XgFlexItem* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)layout;
    (void)child;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Flex.h */
XgStatus XgFlex_SetAlign(XgLayout layout, XgFlexAlign align) {
    (void)layout;
    (void)align;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Flex.h */
XgStatus XgFlex_SetDirection(XgLayout layout, XgFlexDirection dir) {
    (void)layout;
    (void)dir;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Flex.h */
XgStatus XgFlex_SetGap(XgLayout layout, float gap) {
    (void)layout;
    (void)gap;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Flex.h */
XgStatus XgFlex_SetItem(XgLayout layout, XgHandle child, const XgFlexItem* item) {
    (void)layout;
    (void)child;
    (void)item;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Flex.h */
XgStatus XgFlex_SetJustify(XgLayout layout, XgFlexJustify justify) {
    (void)layout;
    (void)justify;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Flex.h */
XgStatus XgFlex_SetWrap(XgLayout layout, XgFlexWrap wrap) {
    (void)layout;
    (void)wrap;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Grid.h */
XgStatus XgGrid_Attach(XgLayout layout, XgHandle child, const XgGridSpan* span) {
    (void)layout;
    (void)child;
    (void)span;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Grid.h */
XgStatus XgGrid_Detach(XgLayout layout, XgHandle child) {
    (void)layout;
    (void)child;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Grid.h */
XgStatus XgGrid_SetColumnCount(XgLayout layout, int32_t count) {
    (void)layout;
    (void)count;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Grid.h */
XgStatus XgGrid_SetColumnTrack(XgLayout layout, int32_t col, const XgGridTrack* track) {
    (void)layout;
    (void)col;
    (void)track;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Grid.h */
XgStatus XgGrid_SetGap(XgLayout layout, float gapX, float gapY) {
    (void)layout;
    (void)gapX;
    (void)gapY;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Grid.h */
XgStatus XgGrid_SetRowCount(XgLayout layout, int32_t count) {
    (void)layout;
    (void)count;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Grid.h */
XgStatus XgGrid_SetRowTrack(XgLayout layout, int32_t row, const XgGridTrack* track) {
    (void)layout;
    (void)row;
    (void)track;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Layout.h */
XgStatus XgLayout_Arrange(XgLayout layout, XgHandle widget, const XgRectF* rect) {
    (void)layout;
    (void)widget;
    (void)rect;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Layout.h */
XgStatus XgLayout_AskStats(XgLayout layout, XgLayoutStats* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)layout;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Layout.h */
XgStatus XgLayout_Dump(XgLayout layout, XgHandle container, char* buf, int32_t cap, int32_t* outBytes) {
    if (buf != NULL) { buf[0] = '\0'; }
    if (outBytes != NULL) { *outBytes = 0; }
    (void)layout;
    (void)container;
    (void)buf;
    (void)cap;
    (void)outBytes;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Layout.h */
XgStatus XgLayout_Invalidate(XgLayout layout, XgHandle widget) {
    (void)layout;
    (void)widget;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Layout.h */
XgStatus XgLayout_Measure(
    XgLayout layout,
    XgHandle widget,
    float availWidth,
    float availHeight,
    XgMeasureMode mode,
    XgMeasureResult* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)layout;
    (void)widget;
    (void)availWidth;
    (void)availHeight;
    (void)mode;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Layout.h */
XgStatus XgLayout_Solve(XgLayout layout, XgHandle container, int32_t* outUnsatisfied) {
    if (outUnsatisfied != NULL) { *outUnsatisfied = 0; }
    (void)layout;
    (void)container;
    (void)outUnsatisfied;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/LayoutMgr.h */
XgStatus XgLayoutMgr_AskKind(XgLayout layout, XgLayoutKind* out) {
    if (out != NULL) { *out = static_cast<XgLayoutKind>(0); }
    (void)layout;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/LayoutMgr.h */
XgStatus XgLayoutMgr_AskLayout(XgHandle widget, XgLayout* out) {
    if (out != NULL) { *out = 0; }
    (void)widget;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/LayoutMgr.h */
XgStatus XgLayoutMgr_Create(XgLayoutKind kind, XgLayout* out) {
    if (out != NULL) { *out = 0; }
    (void)kind;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/LayoutMgr.h */
XgStatus XgLayoutMgr_ListKinds(XgLayoutKind* buf, int32_t cap, int32_t* outCount) {
    if (buf != NULL) { *buf = static_cast<XgLayoutKind>(0); }
    if (outCount != NULL) { *outCount = 0; }
    (void)buf;
    (void)cap;
    (void)outCount;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/LayoutMgr.h */
XgStatus XgLayoutMgr_SetLayout(XgHandle widget, XgLayout layout) {
    (void)widget;
    (void)layout;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Scroll.h */
XgStatus XgScroll_AskAnchor(XgHandle scroll, XgScrollAnchor* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)scroll;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Scroll.h */
XgStatus XgScroll_AskOffset(XgHandle scroll, XgScrollAxis axis, float* out) {
    if (out != NULL) { *out = 0; }
    (void)scroll;
    (void)axis;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Scroll.h */
XgStatus XgScroll_AskRange(XgHandle scroll, XgScrollAxis axis, float* outMin, float* outMax) {
    if (outMin != NULL) { *outMin = 0; }
    if (outMax != NULL) { *outMax = 0; }
    (void)scroll;
    (void)axis;
    (void)outMin;
    (void)outMax;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Scroll.h */
XgStatus XgScroll_RestoreAnchor(XgHandle scroll, const XgScrollAnchor* anchor) {
    (void)scroll;
    (void)anchor;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Scroll.h */
XgStatus XgScroll_SetOffset(XgHandle scroll, XgScrollAxis axis, float offset) {
    (void)scroll;
    (void)axis;
    (void)offset;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Scroll.h */
XgStatus XgScroll_SetOverscan(XgHandle scroll, int32_t overscan) {
    (void)scroll;
    (void)overscan;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Scroll.h */
XgStatus XgScroll_SetRange(XgHandle scroll, XgScrollAxis axis, float min, float max) {
    (void)scroll;
    (void)axis;
    (void)min;
    (void)max;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Scroll.h */
XgStatus XgScroll_SetStrategy(XgHandle scroll, XgScrollStrategy strategy) {
    (void)scroll;
    (void)strategy;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Stack.h */
XgStatus XgStack_AskCount(XgLayout layout, int32_t* out) {
    if (out != NULL) { *out = 0; }
    (void)layout;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Stack.h */
XgStatus XgStack_AskCurrent(XgLayout layout, int32_t* out) {
    if (out != NULL) { *out = 0; }
    (void)layout;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Stack.h */
XgStatus XgStack_SetAlignment(XgLayout layout, int32_t align) {
    (void)layout;
    (void)align;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Stack.h */
XgStatus XgStack_SetCurrent(XgLayout layout, int32_t index) {
    (void)layout;
    (void)index;
    return XG_NOT_IMPLEMENTED;
}

#ifdef __cplusplus
} /* extern "C" */
#endif
