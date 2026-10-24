/*==============================================================================
 *  XGUI — 工业级 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Brush.cpp
 *  模块:   draw（L2 绘制与几何） / brush（画刷、渐变与图案）
 *  职责:   画刷类型、渐变停靠点扩展、渐变/图案参数与画刷对象
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **停靠点数组在创建时拷贝**：公共头把 stops 标为 borrowed，但"创建时拷贝"
 *      是硬要求——渐变对象要进命令流并被重放（07 篇 §2.3），若持有调用方的
 *      指针，调用方释放后命令流里的渐变就变成悬垂指针。故拷贝进 arena。
 *      停靠点位置必须单调不减：公共头把它列为不变量。位置乱序的渐变没有
 *      唯一确定的插值结果（同一 t 会命中多个区间），故在创建时拒绝而不是
 *      "尽力而为"——静默接受会让渐变在不同后端画出不同结果。
 *
 *      **混合模式在 L2 全部接受**：L2 不持有 GPU 资源、不感知后端能力
 *      （05 篇 §1），"后端是否支持某模式"是 L4 绑定后端时的判定。故本层不会
 *      返回 XG_DRAW_UNSUPPORTED_BLEND——该码由 L4 产生，L2 只做模式值域检查。
 *
 *      **渐变的形状完全由 localToUser 决定**：与 Skia 的 SkShader 矩阵参数同构，
 *      使锥形渐变的起止角、图案的采样相位都能统一表达。
 *      只补线性渐变的读取口：光栅器目前只支持线性渐变，径向/锥形/图案的读取
 *      口目前没有消费者——加了就是死 API。故 A-039 只清偿到线性这一档，其余
 *      三档随各自的渲染能力一起追加。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/color、draw/transform、draw/blend、draw/image
 *  导出:   XgBrush_*
 *  不变量: 停靠点位置单调不减；停靠点数在 [2, XG_GRADIENT_MAX_STOPS]；
 *          画刷创建后其渐变/图案参数不可变
 *  线程:   ctx-confined（一个画刷同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L2 绘制与几何真实实现）
 *      2026-10-20  rev2  实现 XgBrush_AskLinearGradient（渐变参数读取口；清偿 A-039）
 *      2026-10-23  rev3  「说明」段数收敛：5→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *      2026-10-24  rev4  失败路径**不再写出参**（AGENTS §3.2「失败不写出参」/
 *                      01 篇 §6 出参语义表）：CreateSolid/Linear/Radial/Conical/
 *                      Pattern 用局部变量建刷、成功才交出；AskSolidColor/
 *                      AskLinearGradient 的 XG_UNSUPPORTED 路径不写 out
 *============================================================================*/
#include "XGUI/Draw/Brush.h"

#include "Draw/Internal/Geometry.h"

/// 画刷对象（不透明类型的唯一实现）。
///
/// 定义在**全局作用域**：公共头只前向声明了 `struct XgBrush`，实现必须在此
/// 补全同一个类型（放进匿名命名空间会变成另一个类型，出参类型随即对不上）。
struct XgBrush {
    XgArena*          arena;       ///< 承载停靠点副本的分配器
    XgBrushType       type;        ///< 画刷类型
    XgColor           solid;       ///< 实色（type == SOLID 时有效）
    XgBlendMode       blendMode;   ///< 混合模式
    XgSpread          spread;      ///< 停靠点扩展
    XgMatrix3         localToUser; ///< 渐变/图案局部空间 → 用户坐标
    XgGradientStop*   stops;       ///< 停靠点（arena 拷贝；渐变类型有效）
    uint32_t          stopCount;   ///< 停靠点数
    XgPointF          start;       ///< 线性渐变轴起点
    XgPointF          end;         ///< 线性渐变轴终点
    XgPointF          center;      ///< 径向/锥形渐变中心
    float             radius;      ///< 径向渐变半径
    float             startRad;    ///< 锥形渐变起始角
    float             sweepRad;    ///< 锥形渐变扫掠角
    XgHandle          image;       ///< 图案的图像句柄（borrowed）
    XgFilter          filter;      ///< 图案采样过滤器
};

namespace {
/// 校验并拷贝停靠点。
XgStatus brushCopyStops(XgBrush* b, const XgGradientStop* stops, uint32_t count) {
    if (count < 2u || count > XG_GRADIENT_MAX_STOPS) {
        return XG_RANGE;
    }
    if (stops == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 位置必须单调不减：否则同一 t 会命中多个区间，渐变结果不确定 */
    for (uint32_t i = 1; i < count; ++i) {
        if (stops[i].pos < stops[i - 1u].pos) {
            return XG_RANGE;
        }
    }
    void* raw = nullptr;
    XgStatus st = XgArena_Alloc(b->arena, sizeof(XgGradientStop) * count, &raw);
    if (st != XG_OK) {
        return st;
    }
    XgGradientStop* dst = static_cast<XgGradientStop*>(raw);
    for (uint32_t i = 0; i < count; ++i) {
        dst[i] = stops[i];
    }
    b->stops = dst;
    b->stopCount = count;
    return XG_OK;
}

}  // namespace

extern "C" {

XgStatus XgBrush_CreateSolid(XgArena* arena, const XgColor* color, XgBrush** out) {
    if (arena == nullptr || color == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    void* raw = nullptr;
    XgStatus st = XgArena_Alloc(arena, sizeof(XgBrush), &raw);
    if (st != XG_OK) {
        return st;
    }
    XgBrush* b = static_cast<XgBrush*>(raw);
    b->arena = arena;
    b->type = XG_BRUSH_SOLID;
    b->solid = *color;
    b->blendMode = XG_BLEND_SOURCE_OVER;
    b->spread = XG_SPREAD_PAD;
    (void)XgMatrix3_InitIdentity(&b->localToUser);
    b->stops = nullptr;
    b->stopCount = 0;
    b->start.x = 0.0f;
    b->start.y = 0.0f;
    b->end.x = 0.0f;
    b->end.y = 0.0f;
    b->center.x = 0.0f;
    b->center.y = 0.0f;
    b->radius = 0.0f;
    b->startRad = 0.0f;
    b->sweepRad = 0.0f;
    b->image = XG_HANDLE_NULL;
    b->filter = XG_FILTER_BILINEAR;
    *out = b;
    return XG_OK;
}

XgStatus XgBrush_CreateLinear(XgArena* arena, const XgLinearGradient* grad, XgBrush** out) {
    if (arena == nullptr || grad == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgColor c = XgColor_FromRgba(0, 0, 0, 255);
    /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6）：先用**局部变量**把刷子建好，
     *   全部步骤成功后才一次性交给调用方 ⇒ 任何中途失败（停靠点非法等）都不会
     *   让调用方拿到"半成品"指针。 */
    XgBrush* b = nullptr;
    XgStatus st = XgBrush_CreateSolid(arena, &c, &b);
    if (st != XG_OK) {
        return st;
    }
    b->type = XG_BRUSH_LINEAR;
    b->start = grad->start;
    b->end = grad->end;
    b->spread = grad->spread;
    b->localToUser = grad->localToUser;
    st = brushCopyStops(b, grad->stops, grad->stopCount);
    if (st != XG_OK) {
        return st;
    }
    *out = b;
    return XG_OK;
}

XgStatus XgBrush_CreateRadial(XgArena* arena, const XgRadialGradient* grad, XgBrush** out) {
    if (arena == nullptr || grad == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!(grad->radius > 0.0f)) {
        return XG_DRAW_DEGENERATE;
    }
    XgColor c = XgColor_FromRgba(0, 0, 0, 255);
    /* ⚠ **失败不写出参**（AGENTS §3.2）：局部变量建 ⇒ 失败时 out 保持原值。 */
    XgBrush* b = nullptr;
    XgStatus st = XgBrush_CreateSolid(arena, &c, &b);
    if (st != XG_OK) {
        return st;
    }
    b->type = XG_BRUSH_RADIAL;
    b->center = grad->center;
    b->radius = grad->radius;
    b->spread = grad->spread;
    b->localToUser = grad->localToUser;
    st = brushCopyStops(b, grad->stops, grad->stopCount);
    if (st != XG_OK) {
        return st;
    }
    *out = b;
    return XG_OK;
}

XgStatus XgBrush_CreateConical(XgArena* arena, const XgConicalGradient* grad, XgBrush** out) {
    if (arena == nullptr || grad == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (grad->sweepRad == 0.0f) {
        return XG_DRAW_DEGENERATE;
    }
    XgColor c = XgColor_FromRgba(0, 0, 0, 255);
    /* ⚠ **失败不写出参**（AGENTS §3.2）：局部变量建 ⇒ 失败时 out 保持原值。 */
    XgBrush* b = nullptr;
    XgStatus st = XgBrush_CreateSolid(arena, &c, &b);
    if (st != XG_OK) {
        return st;
    }
    b->type = XG_BRUSH_CONICAL;
    b->center = grad->center;
    b->startRad = grad->startRad;
    b->sweepRad = grad->sweepRad;
    b->spread = grad->spread;
    b->localToUser = grad->localToUser;
    st = brushCopyStops(b, grad->stops, grad->stopCount);
    if (st != XG_OK) {
        return st;
    }
    *out = b;
    return XG_OK;
}

XgStatus XgBrush_CreatePattern(XgArena* arena, const XgPattern* pattern, XgBrush** out) {
    if (arena == nullptr || pattern == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgColor c = XgColor_FromRgba(0, 0, 0, 255);
    /* ⚠ **失败不写出参**（AGENTS §3.2）：局部变量建 ⇒ 失败时 out 保持原值。 */
    XgBrush* b = nullptr;
    XgStatus st = XgBrush_CreateSolid(arena, &c, &b);
    if (st != XG_OK) {
        return st;
    }
    b->type = XG_BRUSH_PATTERN;
    b->image = pattern->image;
    b->localToUser = pattern->localToUser;
    b->spread = pattern->spread;
    b->filter = pattern->filter;
    *out = b;
    return XG_OK;
}

XgStatus XgBrush_SetBlendMode(XgBrush* brush, XgBlendMode mode) {
    if (brush == nullptr) {
        return XG_BAD_PARAM;
    }
    if (static_cast<int32_t>(mode) < 0 || static_cast<int32_t>(mode) >= XG_BLEND_COUNT) {
        return XG_BAD_PARAM;
    }
    /* L2 不感知后端能力，故此处不返回 XG_DRAW_UNSUPPORTED_BLEND（由 L4 判定） */
    brush->blendMode = mode;
    return XG_OK;
}

XgStatus XgBrush_AskBlendMode(const XgBrush* brush, XgBlendMode* mode) {
    if (brush == nullptr || mode == nullptr) {
        return XG_BAD_PARAM;
    }
    *mode = brush->blendMode;
    return XG_OK;
}

XgStatus XgBrush_AskType(const XgBrush* brush, XgBrushType* type) {
    if (brush == nullptr || type == nullptr) {
        return XG_BAD_PARAM;
    }
    *type = brush->type;
    return XG_OK;
}

XgStatus XgBrush_AskSolidColor(const XgBrush* brush, XgColor* color) {
    if (brush == nullptr || color == nullptr) {
        return XG_BAD_PARAM;
    }
    if (brush->type != XG_BRUSH_SOLID) {
        /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6）：XG_UNSUPPORTED 只表示"这个
         *   画刷没有实色"，**不承载诊断载荷** ⇒ 出参保持调用方原值。
         *   （写"透明色"当占位 ⇒ 调用方无法区分"透明"与"没有实色"。） */
        return XG_UNSUPPORTED;
    }
    *color = brush->solid;
    return XG_OK;
}

XgStatus XgBrush_AskLinearGradient(const XgBrush* brush, XgLinearGradient* out) {
    if (brush == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (brush->type != XG_BRUSH_LINEAR) {
        /* 非本类型画刷 ⇒ XG_UNSUPPORTED（MILD 级，调用方据此跳过该路径）。
         * ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6）：该码不是载荷载体 ⇒ out 保持
         *   调用方原值，**不**置中性值。
         * ✅ 公共面已订正（include/XGUI/Draw/Brush.h rev3，2026-10-24）：改为「失败时不写
         *   out（E0 档）」⇒ 本实现与公共面**现已一致**（此前属"头在说谎"那一族，已清偿）。 */
        return XG_UNSUPPORTED;
    }
    /* 停靠点按**存储原样**返回：颜色是预乘色，本层不做任何色彩空间转换。 */
    out->start = brush->start;
    out->end = brush->end;
    out->stops = brush->stops;  /* borrowed：指向画刷内部副本，禁止释放/修改 */
    out->stopCount = brush->stopCount;
    out->spread = brush->spread;
    out->localToUser = brush->localToUser;
    return XG_OK;
}

}  // extern "C"
