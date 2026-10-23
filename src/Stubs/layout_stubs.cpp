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

#include "XGUI/Layout/Anchor.h"
#include "XGUI/Layout/Layout.h"

#include "XGUI/Core/Status.h"


#include <string.h>


#ifdef __cplusplus
extern "C" {
#endif

/* XGUI/Layout/Anchor.h */
XgStatus XgAnchor_AskItem(XgLayout layout, XgHandle child, XgAnchorItem* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)layout;
    (void)child;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Anchor.h */
XgStatus XgAnchor_SetItem(XgLayout layout, XgHandle child, const XgAnchorItem* item) {
    (void)layout;
    (void)child;
    (void)item;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Layout.h */
XgStatus XgLayout_AskAbsolute(XgLayout layout, XgHandle child, XgRectF* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)layout;
    (void)child;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Layout.h */
XgStatus XgLayout_AskDirection(XgLayout layout, XgLayoutDirection* out) {
    if (out != NULL) { *out = static_cast<XgLayoutDirection>(0); }
    (void)layout;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Layout.h */
XgStatus XgLayout_ClearAbsolute(XgLayout layout, XgHandle child) {
    (void)layout;
    (void)child;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Layout.h */
XgStatus XgLayout_SetAbsolute(XgLayout layout, XgHandle child, const XgRectF* rect) {
    (void)layout;
    (void)child;
    (void)rect;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Layout/Layout.h */
XgStatus XgLayout_SetDirection(XgLayout layout, XgLayoutDirection dir) {
    (void)layout;
    (void)dir;
    return XG_NOT_IMPLEMENTED;
}

#ifdef __cplusplus
} /* extern "C" */
#endif
