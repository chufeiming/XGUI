/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   render_stubs.cpp
 *  模块:   render（L4 渲染） / stubs（骨架期桩实现）
 *  职责:   L4 渲染 层公共头的**骨架期桩实现**（自动生成，勿手改）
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
 *  导出:   本文件实现的全部 L4 渲染 层公共头导出函数
 *  不变量: 所有桩恒返回 XG_NOT_IMPLEMENTED（MILD）或等价的零值
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  自动生成（骨架期桩）
 *============================================================================*/

#include "XGUI/Render/Backend.h"
#include "XGUI/Render/SceneGraph.h"

#include "XGUI/Core/Status.h"


#include <string.h>


#ifdef __cplusplus
extern "C" {
#endif

/* XGUI/Render/Backend.h */
XgStatus XgBackend_NotifyDeviceLost(XgHandle backend, XgDeviceLostReason reason) {
    (void)backend;
    (void)reason;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/Backend.h */
XgStatus XgBackend_QueryCaps(XgHandle backend, XgBackendCaps* caps) {
    if (caps != NULL) { *caps = 0; }
    (void)backend;
    (void)caps;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/Backend.h */
XgStatus XgBackend_QueryGpuTiming(XgHandle backend, XgGpuTiming* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)backend;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/Backend.h */
XgStatus XgBackend_RebuildResources(XgHandle backend) {
    (void)backend;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/Backend.h */
XgStatus XgBackend_SetPresentMode(XgHandle backend, XgPresentMode mode) {
    (void)backend;
    (void)mode;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/Backend.h */
XgStatus XgBackend_SubmitFrame(XgHandle backend, XgRenderGraph* graph, const XgRectI* target) {
    (void)backend;
    (void)graph;
    (void)target;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/SceneGraph.h */
XgStatus XgSceneGraph_AddDamage(XgHandle node, const XgDamageRect* rect) {
    (void)node;
    (void)rect;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/SceneGraph.h */
XgStatus XgSceneGraph_AppendChild(XgHandle parent, XgSceneNodeType type, XgHandle* child) {
    if (child != NULL) { *child = 0; }
    (void)parent;
    (void)type;
    (void)child;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/SceneGraph.h */
XgStatus XgSceneGraph_Create(XgHandle* out) {
    if (out != NULL) { *out = 0; }
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/SceneGraph.h */
XgStatus XgSceneGraph_Destroy(XgHandle graph) {
    (void)graph;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/SceneGraph.h */
XgStatus XgSceneGraph_MarkDirty(XgHandle node) {
    (void)node;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/SceneGraph.h */
XgStatus XgSceneGraph_ResolveClip(XgHandle node, XgClipEntry* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)node;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/SceneGraph.h */
XgStatus XgSceneGraph_ResolveLayers(XgHandle graph, XgLayerDesc* out, uint32_t cap, uint32_t* count) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    if (count != NULL) { *count = 0; }
    (void)graph;
    (void)out;
    (void)cap;
    (void)count;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/SceneGraph.h */
XgStatus XgSceneGraph_SetClip(XgHandle node, const XgClipEntry* clip) {
    (void)node;
    (void)clip;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/SceneGraph.h */
XgStatus XgSceneGraph_SetOpacity(XgHandle node, float opacity) {
    (void)node;
    (void)opacity;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/SceneGraph.h */
XgStatus XgSceneGraph_SetTransform(XgHandle node, const XgMatrix3* transform) {
    (void)node;
    (void)transform;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/SceneGraph.h */
XgStatus XgSceneGraph_SetVisible(XgHandle node, bool visible) {
    (void)node;
    (void)visible;
    return XG_NOT_IMPLEMENTED;
}

#ifdef __cplusplus
} /* extern "C" */
#endif
