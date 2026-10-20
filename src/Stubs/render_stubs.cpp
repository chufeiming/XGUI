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
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/Damage.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Render/RenderGraph.h"
#include "XGUI/Render/SceneGraph.h"
#include "XGUI/Render/TextCache.h"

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

/* XGUI/Render/CPURaster.h */
XgStatus XgAlphaRuns_Init(XgArena* arena, uint32_t width, XgAlphaRuns* runs) {
    if (runs != NULL) { memset(runs, 0, sizeof(*runs)); }
    (void)arena;
    (void)width;
    (void)runs;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/CPURaster.h */
XgStatus XgAlphaRuns_Reset(XgAlphaRuns* runs, uint32_t width) {
    if (runs != NULL) { memset(runs, 0, sizeof(*runs)); }
    (void)runs;
    (void)width;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/CPURaster.h */
XgStatus XgCpuRaster_BlitSpan(
    XgPixmap* target,
    int32_t x,
    int32_t y,
    uint32_t width,
    const uint8_t* alpha,
    const XgBrush* brush,
    XgBlendMode blend,
    const XgClipEntry* clip) {
    if (target != NULL) { memset(target, 0, sizeof(*target)); }
    (void)target;
    (void)x;
    (void)y;
    (void)width;
    (void)alpha;
    (void)brush;
    (void)blend;
    (void)clip;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/CPURaster.h */
XgStatus XgCpuRaster_Rasterize(const XgPaintCmdStream* stream, XgPixmap* target, XgRasterStats* stats) {
    if (target != NULL) { memset(target, 0, sizeof(*target)); }
    if (stats != NULL) { memset(stats, 0, sizeof(*stats)); }
    (void)stream;
    (void)target;
    (void)stats;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/Damage.h */
XgStatus XgDamage_Inflate(const XgDamageRect* r, int32_t dx, int32_t dy, XgDamageRect* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)r;
    (void)dx;
    (void)dy;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/Damage.h */
XgStatus XgDamage_Intersect(const XgDamageRect* a, const XgDamageRect* b, XgDamageRect* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)a;
    (void)b;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/Damage.h */
bool XgDamage_IsEmpty(const XgDamageRect* r) {
    (void)r;
    return false;
}

/* XGUI/Render/Damage.h */
XgDamageRect XgDamage_Make(int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    return XgDamageRect{};
}

/* XGUI/Render/Damage.h */
XgStatus XgDamage_Merge(
    const XgDamageRect* rects,
    uint32_t count,
    XgDamageMergeStrategy strategy,
    XgDamageRect* out,
    uint32_t cap,
    uint32_t* outCount) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    if (outCount != NULL) { *outCount = 0; }
    (void)rects;
    (void)count;
    (void)strategy;
    (void)out;
    (void)cap;
    (void)outCount;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/Damage.h */
XgStatus XgDamage_ToRectI(const XgDamageRect* r, XgRectI* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)r;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/Damage.h */
XgStatus XgDamage_Union(const XgDamageRect* a, const XgDamageRect* b, XgDamageRect* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)a;
    (void)b;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/PaintCmd.h */
XgStatus XgPaintCmdStream_Ask(const XgPaintCmdStream* stream, uint32_t index, XgPaintCmd* cmd) {
    if (cmd != NULL) { memset(cmd, 0, sizeof(*cmd)); }
    (void)stream;
    (void)index;
    (void)cmd;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/PaintCmd.h */
XgStatus XgPaintCmdStream_AskCount(const XgPaintCmdStream* stream, uint32_t* n) {
    if (n != NULL) { *n = 0; }
    (void)stream;
    (void)n;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/PaintCmd.h */
const char* XgPaintCmd_Text(XgPaintCmdType type) {
    (void)type;
    return NULL;
}

/* XGUI/Render/PaintSink.h */
XgStatus XgPaintSink_AskCount(const XgPaintSink* sink, uint32_t* n) {
    if (n != NULL) { *n = 0; }
    (void)sink;
    (void)n;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/PaintSink.h */
XgStatus XgPaintSink_BeginLayer(XgPaintSink* sink, const XgDamageRect* bounds) {
    (void)sink;
    (void)bounds;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/PaintSink.h */
XgStatus XgPaintSink_Create(XgArena* arena, XgPaintSink** out) {
    if (out != NULL) { *out = NULL; }
    (void)arena;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/PaintSink.h */
XgStatus XgPaintSink_Emit(XgPaintSink* sink, const XgPaintCmd* cmd) {
    (void)sink;
    (void)cmd;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/PaintSink.h */
XgStatus XgPaintSink_EndLayer(XgPaintSink* sink) {
    (void)sink;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/PaintSink.h */
XgStatus XgPaintSink_Freeze(XgPaintSink* sink, XgPaintCmdStream* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)sink;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/PaintSink.h */
XgStatus XgPaintSink_PopState(XgPaintSink* sink) {
    (void)sink;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/PaintSink.h */
XgStatus XgPaintSink_PushState(XgPaintSink* sink, const XgPaintState* state) {
    (void)sink;
    (void)state;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/PaintSink.h */
XgStatus XgPaintSink_Reset(XgPaintSink* sink) {
    (void)sink;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/RenderGraph.h */
XgStatus XgRenderGraph_AskPass(const XgRenderGraph* graph, uint32_t index, XgPassKind* kind, XgRectI* bounds) {
    if (kind != NULL) { *kind = static_cast<XgPassKind>(0); }
    if (bounds != NULL) { memset(bounds, 0, sizeof(*bounds)); }
    (void)graph;
    (void)index;
    (void)kind;
    (void)bounds;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/RenderGraph.h */
XgStatus XgRenderGraph_AskPassCount(const XgRenderGraph* graph, uint32_t* count) {
    if (count != NULL) { *count = 0; }
    (void)graph;
    (void)count;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/RenderGraph.h */
XgStatus XgRenderGraph_Build(XgRenderGraph* graph, const XgPaintCmdStream* stream, const XgRectI* bounds) {
    (void)graph;
    (void)stream;
    (void)bounds;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/RenderGraph.h */
XgStatus XgRenderGraph_Create(XgArena* arena, XgRenderGraph** out) {
    if (out != NULL) { *out = NULL; }
    (void)arena;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/RenderGraph.h */
XgStatus XgRenderGraph_ResolveBarriers(XgRenderGraph* graph, uint32_t* count) {
    if (count != NULL) { *count = 0; }
    (void)graph;
    (void)count;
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

/* XGUI/Render/TextCache.h */
XgStatus XgTextAtlas_AskCount(const XgTextAtlas* atlas, uint32_t* count) {
    if (count != NULL) { *count = 0; }
    (void)atlas;
    (void)count;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/TextCache.h */
XgStatus XgTextAtlas_AskEntry(const XgTextAtlas* atlas, uint32_t key, XgAtlasEntry* entry) {
    if (entry != NULL) { memset(entry, 0, sizeof(*entry)); }
    (void)atlas;
    (void)key;
    (void)entry;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/TextCache.h */
XgStatus XgTextAtlas_Clear(XgTextAtlas* atlas) {
    (void)atlas;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/TextCache.h */
XgStatus XgTextAtlas_Create(XgArena* arena, uint32_t size, XgAtlasStrategy strategy, XgTextAtlas** out) {
    if (out != NULL) { *out = NULL; }
    (void)arena;
    (void)size;
    (void)strategy;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/TextCache.h */
XgStatus XgTextAtlas_Invalidate(XgTextAtlas* atlas, uint32_t key) {
    (void)atlas;
    (void)key;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Render/TextCache.h */
XgStatus XgTextAtlas_Reserve(XgTextAtlas* atlas, uint32_t w, uint32_t h, uint32_t key, XgAtlasEntry* rect) {
    if (rect != NULL) { memset(rect, 0, sizeof(*rect)); }
    (void)atlas;
    (void)w;
    (void)h;
    (void)key;
    (void)rect;
    return XG_NOT_IMPLEMENTED;
}

#ifdef __cplusplus
} /* extern "C" */
#endif
