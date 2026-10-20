/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   draw_stubs.cpp
 *  模块:   draw（L2 绘制与几何） / stubs（骨架期桩实现）
 *  职责:   L2 绘制与几何 层公共头的**骨架期桩实现**（自动生成，勿手改）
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
 *  导出:   本文件实现的全部 L2 绘制与几何 层公共头导出函数
 *  不变量: 所有桩恒返回 XG_NOT_IMPLEMENTED（MILD）或等价的零值
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  自动生成（骨架期桩）
 *============================================================================*/

#include "XGUI/Draw/AA.h"
#include "XGUI/Draw/Blend.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Draw/Path.h"
#include "XGUI/Draw/Pen.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Draw/Transform.h"

#include "XGUI/Core/Status.h"


#include <string.h>


#ifdef __cplusplus
extern "C" {
#endif

/* XGUI/Draw/AA.h */
XgStatus XgAA_QuerySubsampleWeights(uint8_t* weights) {
    if (weights != NULL) { *weights = 0; }
    (void)weights;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/AA.h */
uint8_t XgAlpha_CatchOverflow(uint16_t a) {
    (void)a;
    return 0;
}

/* XGUI/Draw/AA.h */
uint8_t XgAlpha_Compose(uint8_t src, uint8_t dst) {
    (void)src;
    (void)dst;
    return 0;
}

/* XGUI/Draw/Blend.h */
bool XgBlend_IsNonSeparable(XgBlendMode mode) {
    (void)mode;
    return false;
}

/* XGUI/Draw/Blend.h */
bool XgBlend_IsPorterDuff(XgBlendMode mode) {
    (void)mode;
    return false;
}

/* XGUI/Draw/Blend.h */
bool XgBlend_IsSeparable(XgBlendMode mode) {
    (void)mode;
    return false;
}

/* XGUI/Draw/Blend.h */
XgStatus XgBlend_QueryFactors(XgBlendMode mode, XgBlendFactors* f) {
    if (f != NULL) { memset(f, 0, sizeof(*f)); }
    (void)mode;
    (void)f;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Blend.h */
const char* XgBlend_Text(XgBlendMode mode) {
    (void)mode;
    return NULL;
}

/* XGUI/Draw/Brush.h */
XgStatus XgBrush_AskBlendMode(const XgBrush* brush, XgBlendMode* mode) {
    if (mode != NULL) { *mode = static_cast<XgBlendMode>(0); }
    (void)brush;
    (void)mode;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Brush.h */
XgStatus XgBrush_AskSolidColor(const XgBrush* brush, XgColor* color) {
    if (color != NULL) { memset(color, 0, sizeof(*color)); }
    (void)brush;
    (void)color;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Brush.h */
XgStatus XgBrush_AskType(const XgBrush* brush, XgBrushType* type) {
    if (type != NULL) { *type = static_cast<XgBrushType>(0); }
    (void)brush;
    (void)type;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Brush.h */
XgStatus XgBrush_CreateConical(XgArena* arena, const XgConicalGradient* grad, XgBrush** out) {
    if (out != NULL) { *out = NULL; }
    (void)arena;
    (void)grad;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Brush.h */
XgStatus XgBrush_CreateLinear(XgArena* arena, const XgLinearGradient* grad, XgBrush** out) {
    if (out != NULL) { *out = NULL; }
    (void)arena;
    (void)grad;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Brush.h */
XgStatus XgBrush_CreatePattern(XgArena* arena, const XgPattern* pattern, XgBrush** out) {
    if (out != NULL) { *out = NULL; }
    (void)arena;
    (void)pattern;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Brush.h */
XgStatus XgBrush_CreateRadial(XgArena* arena, const XgRadialGradient* grad, XgBrush** out) {
    if (out != NULL) { *out = NULL; }
    (void)arena;
    (void)grad;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Brush.h */
XgStatus XgBrush_CreateSolid(XgArena* arena, const XgColor* color, XgBrush** out) {
    if (out != NULL) { *out = NULL; }
    (void)arena;
    (void)color;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Brush.h */
XgStatus XgBrush_SetBlendMode(XgBrush* brush, XgBlendMode mode) {
    (void)brush;
    (void)mode;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Color.h */
XgStatus XgColor_AskSpace(const XgColor* c, XgColorSpace* space) {
    if (space != NULL) { *space = static_cast<XgColorSpace>(0); }
    (void)c;
    (void)space;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Color.h */
bool XgColor_Equal(const XgColor* a, const XgColor* b) {
    (void)a;
    (void)b;
    return false;
}

/* XGUI/Draw/Color.h */
XgStatus XgColor_FromLinear(const XgColor* c, XgColor* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)c;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Color.h */
XgColor XgColor_FromPremul(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    (void)r;
    (void)g;
    (void)b;
    (void)a;
    return XgColor{};
}

/* XGUI/Draw/Color.h */
XgColor XgColor_FromRgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    (void)r;
    (void)g;
    (void)b;
    (void)a;
    return XgColor{};
}

/* XGUI/Draw/Color.h */
XgStatus XgColor_Lerp(const XgColor* c0, const XgColor* c1, float t, XgColorSpace space, XgColor* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)c0;
    (void)c1;
    (void)t;
    (void)space;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Color.h */
XgStatus XgColor_Premultiply(const XgColor* c, XgColor* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)c;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Color.h */
XgStatus XgColor_SetSpace(XgColor* c, XgColorSpace space) {
    if (c != NULL) { memset(c, 0, sizeof(*c)); }
    (void)c;
    (void)space;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Color.h */
XgStatus XgColor_ToLinear(const XgColor* c, XgColor* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)c;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Color.h */
XgStatus XgColor_ToStraight(const XgColor* c, XgColor* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)c;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Color.h */
XgStatus XgColor_Unpremultiply(const XgColor* c, XgColor* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)c;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Image.h */
XgStatus XgImage_AskDefaultLimits(XgDecodeLimits* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Image.h */
XgStatus XgImage_AskInfo(const XgImageData* src, XgImageInfo* info) {
    if (info != NULL) { memset(info, 0, sizeof(*info)); }
    (void)src;
    (void)info;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Image.h */
XgStatus XgImage_AskPixels(const XgImageData* src, const uint8_t** data, int32_t* stride, XgTextureFormat* format) {
    if (stride != NULL) { *stride = 0; }
    if (format != NULL) { *format = static_cast<XgTextureFormat>(0); }
    (void)src;
    (void)data;
    (void)stride;
    (void)format;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Image.h */
XgStatus XgImage_Decode(
    const void* data,
    size_t size,
    const XgDecodeLimits* limits,
    XgArena* arena,
    XgImageData** out) {
    if (out != NULL) { *out = NULL; }
    (void)data;
    (void)size;
    (void)limits;
    (void)arena;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Image.h */
XgStatus XgImage_RegisterDecoder(const XgImageDecoderVTable* vtable, void* self) {
    (void)vtable;
    (void)self;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Image.h */
XgStatus XgImage_Scale(
    XgArena* arena,
    const XgImageData* src,
    uint32_t dstW,
    uint32_t dstH,
    XgFilter filter,
    XgImageData** out) {
    if (out != NULL) { *out = NULL; }
    (void)arena;
    (void)src;
    (void)dstW;
    (void)dstH;
    (void)filter;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_AddArc(XgPath* path, float cx, float cy, float rx, float ry, float startRad, float sweepRad) {
    (void)path;
    (void)cx;
    (void)cy;
    (void)rx;
    (void)ry;
    (void)startRad;
    (void)sweepRad;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_AskPoint(const XgPath* p, uint32_t index, XgPointF* pt) {
    if (pt != NULL) { memset(pt, 0, sizeof(*pt)); }
    (void)p;
    (void)index;
    (void)pt;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_AskSegment(const XgPath* p, uint32_t index, XgPathVerb* verb, uint32_t* count) {
    if (verb != NULL) { *verb = static_cast<XgPathVerb>(0); }
    if (count != NULL) { *count = 0; }
    (void)p;
    (void)index;
    (void)verb;
    (void)count;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_AskSegmentCount(const XgPath* p, uint32_t* n) {
    if (n != NULL) { *n = 0; }
    (void)p;
    (void)n;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
uint32_t XgPath_AskVersion(const XgPath* p) {
    (void)p;
    return 0;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_Close(XgPath* path) {
    (void)path;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
bool XgPath_Contains(const XgPath* p, float x, float y) {
    (void)p;
    (void)x;
    (void)y;
    return false;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_Create(XgArena* arena, XgPath** out) {
    if (out != NULL) { *out = NULL; }
    (void)arena;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_CubicTo(XgPath* path, float c1x, float c1y, float c2x, float c2y, float x, float y) {
    (void)path;
    (void)c1x;
    (void)c1y;
    (void)c2x;
    (void)c2y;
    (void)x;
    (void)y;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
bool XgPath_Equal(const XgPath* a, const XgPath* b) {
    (void)a;
    (void)b;
    return false;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_GetBounds(const XgPath* p, XgRectF* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)p;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_GetTightBounds(const XgPath* p, XgRectF* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)p;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
uint32_t XgPath_Hash(const XgPath* p) {
    (void)p;
    return 0;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_LineTo(XgPath* path, float x, float y) {
    (void)path;
    (void)x;
    (void)y;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_MoveTo(XgPath* path, float x, float y) {
    (void)path;
    (void)x;
    (void)y;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_QuadTo(XgPath* path, float cx, float cy, float x, float y) {
    (void)path;
    (void)cx;
    (void)cy;
    (void)x;
    (void)y;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_Simplify(const XgPath* p, float eps, XgPath* dst) {
    (void)p;
    (void)eps;
    (void)dst;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_Transform(const XgPath* src, const XgMatrix3* m, XgPath* dst) {
    (void)src;
    (void)m;
    (void)dst;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Path.h */
XgStatus XgPath_Union(const XgPath* a, const XgPath* b, XgPath* dst) {
    (void)a;
    (void)b;
    (void)dst;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Pen.h */
XgStatus XgPen_AskBlendMode(const XgPen* pen, XgBlendMode* mode) {
    if (mode != NULL) { *mode = static_cast<XgBlendMode>(0); }
    (void)pen;
    (void)mode;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Pen.h */
XgStatus XgPen_AskDash(const XgPen* pen, XgDashPattern* pattern) {
    if (pattern != NULL) { memset(pattern, 0, sizeof(*pattern)); }
    (void)pen;
    (void)pattern;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Pen.h */
XgStatus XgPen_AskJoinCap(const XgPen* pen, XgLineJoin* join, XgLineCap* cap) {
    if (join != NULL) { *join = static_cast<XgLineJoin>(0); }
    if (cap != NULL) { *cap = static_cast<XgLineCap>(0); }
    (void)pen;
    (void)join;
    (void)cap;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Pen.h */
XgStatus XgPen_AskWidth(const XgPen* pen, float* width) {
    if (width != NULL) { *width = 0; }
    (void)pen;
    (void)width;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Pen.h */
XgStatus XgPen_AskWidthMode(const XgPen* pen, XgStrokeWidthMode* mode) {
    if (mode != NULL) { *mode = static_cast<XgStrokeWidthMode>(0); }
    (void)pen;
    (void)mode;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Pen.h */
XgStatus XgPen_Create(XgArena* arena, const XgStrokeOpts* opts, XgPen** out) {
    if (out != NULL) { *out = NULL; }
    (void)arena;
    (void)opts;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Pen.h */
XgStatus XgPen_SetBlendMode(XgPen* pen, XgBlendMode mode) {
    (void)pen;
    (void)mode;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Pen.h */
XgStatus XgPen_SetDash(XgPen* pen, const XgDashPattern* pattern) {
    (void)pen;
    (void)pattern;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Pen.h */
XgStatus XgPen_SetJoinCap(XgPen* pen, XgLineJoin join, XgLineCap cap) {
    (void)pen;
    (void)join;
    (void)cap;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Pen.h */
XgStatus XgPen_SetMiterLimit(XgPen* pen, float miterLimit) {
    (void)pen;
    (void)miterLimit;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Pen.h */
XgStatus XgPen_SetWidth(XgPen* pen, float width) {
    (void)pen;
    (void)width;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Pen.h */
XgStatus XgPen_SetWidthMode(XgPen* pen, XgStrokeWidthMode mode) {
    (void)pen;
    (void)mode;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Rect.h */
bool XgRectF_Contains(const XgRectF* r, float x, float y) {
    (void)r;
    (void)x;
    (void)y;
    return false;
}

/* XGUI/Draw/Rect.h */
bool XgRectF_ContainsRect(const XgRectF* outer, const XgRectF* inner) {
    (void)outer;
    (void)inner;
    return false;
}

/* XGUI/Draw/Rect.h */
XgStatus XgRectF_Intersect(const XgRectF* a, const XgRectF* b, XgRectF* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)a;
    (void)b;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Rect.h */
bool XgRectF_Intersects(const XgRectF* a, const XgRectF* b) {
    (void)a;
    (void)b;
    return false;
}

/* XGUI/Draw/Rect.h */
bool XgRectF_IsEmpty(const XgRectF* r) {
    (void)r;
    return false;
}

/* XGUI/Draw/Rect.h */
XgRectF XgRectF_Make(float x, float y, float width, float height) {
    (void)x;
    (void)y;
    (void)width;
    (void)height;
    return XgRectF{};
}

/* XGUI/Draw/Rect.h */
XgStatus XgRectF_ToRectI(const XgRectF* r, XgRectI* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)r;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Rect.h */
XgStatus XgRectF_Union(const XgRectF* a, const XgRectF* b, XgRectF* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)a;
    (void)b;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Rect.h */
bool XgRectI_Contains(const XgRectI* r, int32_t x, int32_t y) {
    (void)r;
    (void)x;
    (void)y;
    return false;
}

/* XGUI/Draw/Rect.h */
bool XgRectI_ContainsRect(const XgRectI* outer, const XgRectI* inner) {
    (void)outer;
    (void)inner;
    return false;
}

/* XGUI/Draw/Rect.h */
XgStatus XgRectI_Inflate(const XgRectI* r, int32_t dx, int32_t dy, XgRectI* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)r;
    (void)dx;
    (void)dy;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Rect.h */
XgStatus XgRectI_Intersect(const XgRectI* a, const XgRectI* b, XgRectI* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)a;
    (void)b;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Rect.h */
bool XgRectI_Intersects(const XgRectI* a, const XgRectI* b) {
    (void)a;
    (void)b;
    return false;
}

/* XGUI/Draw/Rect.h */
bool XgRectI_IsEmpty(const XgRectI* r) {
    (void)r;
    return false;
}

/* XGUI/Draw/Rect.h */
XgRectI XgRectI_Make(int32_t x, int32_t y, int32_t width, int32_t height) {
    (void)x;
    (void)y;
    (void)width;
    (void)height;
    return XgRectI{};
}

/* XGUI/Draw/Rect.h */
XgStatus XgRectI_ToRectF(const XgRectI* r, XgRectF* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)r;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Rect.h */
XgStatus XgRectI_Union(const XgRectI* a, const XgRectI* b, XgRectI* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)a;
    (void)b;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Rect.h */
XgStatus XgVectorF_Add(const XgVectorF* a, const XgVectorF* b, XgVectorF* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)a;
    (void)b;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Rect.h */
XgStatus XgVectorF_Scale(const XgVectorF* a, float s, XgVectorF* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)a;
    (void)s;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgMatrix3_Decompose(const XgMatrix3* m, XgTransformParts* parts) {
    if (parts != NULL) { memset(parts, 0, sizeof(*parts)); }
    (void)m;
    (void)parts;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
float XgMatrix3_Determinant(const XgMatrix3* m) {
    (void)m;
    return 0;
}

/* XGUI/Draw/Transform.h */
XgStatus XgMatrix3_InitIdentity(XgMatrix3* m) {
    if (m != NULL) { memset(m, 0, sizeof(*m)); }
    (void)m;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgMatrix3_Invert(const XgMatrix3* m, XgMatrix3* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)m;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgMatrix3_MakeRotate(float rad, XgMatrix3* m) {
    if (m != NULL) { memset(m, 0, sizeof(*m)); }
    (void)rad;
    (void)m;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgMatrix3_MakeScale(float sx, float sy, XgMatrix3* m) {
    if (m != NULL) { memset(m, 0, sizeof(*m)); }
    (void)sx;
    (void)sy;
    (void)m;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgMatrix3_MakeTranslate(float tx, float ty, XgMatrix3* m) {
    if (m != NULL) { memset(m, 0, sizeof(*m)); }
    (void)tx;
    (void)ty;
    (void)m;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgMatrix3_MapPoint(const XgMatrix3* m, float x, float y, float* ox, float* oy) {
    if (ox != NULL) { *ox = 0; }
    if (oy != NULL) { *oy = 0; }
    (void)m;
    (void)x;
    (void)y;
    (void)ox;
    (void)oy;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgMatrix3_MapVector(const XgMatrix3* m, float x, float y, float* ox, float* oy) {
    if (ox != NULL) { *ox = 0; }
    if (oy != NULL) { *oy = 0; }
    (void)m;
    (void)x;
    (void)y;
    (void)ox;
    (void)oy;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgMatrix3_Multiply(XgMatrix3* out, const XgMatrix3* a, const XgMatrix3* b) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)out;
    (void)a;
    (void)b;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgTransformSnapshot_AskMatrix(const XgTransformSnapshot* snap, XgMatrix3* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)snap;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgTransformStack_AskCurrent(const XgTransformStack* stack, XgMatrix3* out) {
    if (out != NULL) { memset(out, 0, sizeof(*out)); }
    (void)stack;
    (void)out;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
uint32_t XgTransformStack_AskDepth(const XgTransformStack* stack) {
    (void)stack;
    return 0;
}

/* XGUI/Draw/Transform.h */
XgStatus XgTransformStack_Create(XgArena* arena, XgTransformStack* outStack) {
    (void)arena;
    (void)outStack;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgTransformStack_Pop(XgTransformStack* stack) {
    (void)stack;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgTransformStack_Push(XgTransformStack* stack, const XgMatrix3* local) {
    (void)stack;
    (void)local;
    return XG_NOT_IMPLEMENTED;
}

/* XGUI/Draw/Transform.h */
XgStatus XgTransformStack_Snapshot(const XgTransformStack* stack, XgTransformSnapshot* snap) {
    (void)stack;
    (void)snap;
    return XG_NOT_IMPLEMENTED;
}

#ifdef __cplusplus
} /* extern "C" */
#endif
