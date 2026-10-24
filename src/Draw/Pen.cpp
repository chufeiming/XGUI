/*==============================================================================
 *  XGUI — 工业级 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Pen.cpp
 *  模块:   draw（L2 绘制与几何） / pen（画笔：线宽、线帽线接与虚线）
 *  职责:   画笔的线宽/线帽/线接/虚线参数与描边几何构造选项
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **虚线数组在设置时拷贝**：公共头标为 borrowed，但命令流要重放（07 篇
 *      §2.3），持有调用方的指针等于把悬垂指针写进命令流。拷贝进 arena。
 *      structSize 是版本守卫：描边选项是"版本化结构"，调用方必须填入
 *      sizeof(XgStrokeOpts)；不匹配即拒绝，避免旧调用方按旧布局传参时被按新
 *      布局误读（这是 ABI 演进最常见的静默损坏方式）。
 *
 *      **斜接限必须 >= 1.0**：斜接长度 = w / sin(θ/2)，限值 < 1 意味着任何
 *      角度都会退化，斜接实际不可用。
 *
 *      **混合模式在 L2 全部接受**：L2 不感知后端能力（05 篇 §1），
 *      "后端是否支持"由 L4 判定，故本层只做模式值域检查。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/blend
 *  导出:   XgPen_*
 *  不变量: 虚线数组长度为偶数且 >= 2；斜接限 >= 1.0；线宽在 [0, XG_STROKE_MAX_WIDTH]
 *  线程:   ctx-confined（一个画笔同一时刻仅一个线程使用）；画笔为 **arena-scoped**
 *          所有权（随 arena 作用域整体回收，虚线数组同属该作用域）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L2 绘制与几何真实实现）
 *      2026-10-23  rev2  「说明」段数收敛：4→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *      2026-10-24  rev3  XgPen_Create 的失败路径**不再写出参**（AGENTS §3.2
 *                      「失败不写出参」/ 01 篇 §6 出参语义表）
 *============================================================================*/
#include "XGUI/Draw/Pen.h"

#include "Draw/Internal/Geometry.h"

/// 画笔对象（不透明类型的唯一实现）。
///
/// 定义在**全局作用域**：公共头只前向声明了 `struct XgPen`，实现必须在此补全
/// 同一个类型（放进匿名命名空间会变成另一个类型，出参类型随即对不上）。
struct XgPen {
    XgArena*           arena;       ///< 承载虚线数组的分配器
    float              width;       ///< 线宽（用户坐标）
    XgStrokeWidthMode  widthMode;   ///< 宽度模式
    XgLineJoin         join;        ///< 线接方式
    XgLineCap          cap;         ///< 线帽方式
    float              miterLimit;  ///< 斜接限
    XgBlendMode        blendMode;   ///< 混合模式
    float*             dashes;      ///< 虚线数组（arena 拷贝；可为空）
    uint32_t           dashCount;   ///< 虚线数组长度
    float              dashPhase;   ///< 虚线起始相位
};

namespace {

/// 默认线宽（1 用户单位；细线的常见默认值）。
constexpr float kDefaultPenWidth = 1.0f;

}  // namespace

extern "C" {

XgStatus XgPen_Create(XgArena* arena, const XgStrokeOpts* opts, XgPen** out) {
    if (arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (opts != nullptr) {
        /* 版本守卫：布局不匹配时按错误布局解析会造成静默损坏 */
        if (opts->structSize != static_cast<int32_t>(sizeof(XgStrokeOpts))) {
            return XG_BAD_PARAM;
        }
        if (opts->flags != 0u) {
            return XG_BAD_PARAM;
        }
        if (static_cast<int32_t>(opts->widthMode) < 0 ||
            static_cast<int32_t>(opts->widthMode) > XG_STROKE_WIDTH_DEVICE) {
            return XG_BAD_PARAM;
        }
        if (static_cast<int32_t>(opts->join) < 0 || static_cast<int32_t>(opts->join) > XG_JOIN_BEVEL) {
            return XG_BAD_PARAM;
        }
        if (static_cast<int32_t>(opts->cap) < 0 || static_cast<int32_t>(opts->cap) > XG_CAP_SQUARE) {
            return XG_BAD_PARAM;
        }
        if (opts->miterLimit != 0.0f && opts->miterLimit < 1.0f) {
            return XG_RANGE;
        }
    }
    void* raw = nullptr;
    XgStatus st = XgArena_Alloc(arena, sizeof(XgPen), &raw);
    if (st != XG_OK) {
        return st;
    }
    XgPen* pen = static_cast<XgPen*>(raw);
    pen->arena = arena;
    pen->width = kDefaultPenWidth;
    pen->widthMode = XG_STROKE_WIDTH_USER;
    pen->join = XG_JOIN_MITER;
    pen->cap = XG_CAP_BUTT;
    pen->miterLimit = XG_STROKE_DEFAULT_MITER_LIMIT;
    pen->blendMode = XG_BLEND_SOURCE_OVER;
    pen->dashes = nullptr;
    pen->dashCount = 0;
    pen->dashPhase = 0.0f;
    if (opts != nullptr) {
        pen->widthMode = opts->widthMode;
        pen->join = opts->join;
        pen->cap = opts->cap;
        if (opts->miterLimit != 0.0f) {
            pen->miterLimit = opts->miterLimit;
        }
    }
    *out = pen;
    return XG_OK;
}

XgStatus XgPen_SetWidth(XgPen* pen, float width) {
    if (pen == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!(width >= 0.0f) || width > XG_STROKE_MAX_WIDTH) {
        return XG_RANGE;
    }
    pen->width = width;
    return XG_OK;
}

XgStatus XgPen_AskWidth(const XgPen* pen, float* width) {
    if (pen == nullptr || width == nullptr) {
        return XG_BAD_PARAM;
    }
    *width = pen->width;
    return XG_OK;
}

XgStatus XgPen_SetWidthMode(XgPen* pen, XgStrokeWidthMode mode) {
    if (pen == nullptr) {
        return XG_BAD_PARAM;
    }
    if (static_cast<int32_t>(mode) < 0 || static_cast<int32_t>(mode) > XG_STROKE_WIDTH_DEVICE) {
        return XG_BAD_PARAM;
    }
    pen->widthMode = mode;
    return XG_OK;
}

XgStatus XgPen_AskWidthMode(const XgPen* pen, XgStrokeWidthMode* mode) {
    if (pen == nullptr || mode == nullptr) {
        return XG_BAD_PARAM;
    }
    *mode = pen->widthMode;
    return XG_OK;
}

XgStatus XgPen_SetJoinCap(XgPen* pen, XgLineJoin join, XgLineCap cap) {
    if (pen == nullptr) {
        return XG_BAD_PARAM;
    }
    if (static_cast<int32_t>(join) < 0 || static_cast<int32_t>(join) > XG_JOIN_BEVEL) {
        return XG_BAD_PARAM;
    }
    if (static_cast<int32_t>(cap) < 0 || static_cast<int32_t>(cap) > XG_CAP_SQUARE) {
        return XG_BAD_PARAM;
    }
    pen->join = join;
    pen->cap = cap;
    return XG_OK;
}

XgStatus XgPen_AskJoinCap(const XgPen* pen, XgLineJoin* join, XgLineCap* cap) {
    if (pen == nullptr || (join == nullptr && cap == nullptr)) {
        return XG_BAD_PARAM;
    }
    if (join != nullptr) {
        *join = pen->join;
    }
    if (cap != nullptr) {
        *cap = pen->cap;
    }
    return XG_OK;
}

XgStatus XgPen_SetMiterLimit(XgPen* pen, float miterLimit) {
    if (pen == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!(miterLimit >= 1.0f)) {
        return XG_RANGE;
    }
    pen->miterLimit = miterLimit;
    return XG_OK;
}

XgStatus XgPen_SetDash(XgPen* pen, const XgDashPattern* pattern) {
    if (pen == nullptr || pattern == nullptr) {
        return XG_BAD_PARAM;
    }
    if (pattern->count == 0u) {
        if (pattern->dashes != nullptr) {
            return XG_BAD_PARAM;
        }
        /* count == 0 且 dashes 为空：清除虚线（实线） */
        pen->dashes = nullptr;
        pen->dashCount = 0;
        pen->dashPhase = 0.0f;
        return XG_OK;
    }
    if (pattern->dashes == nullptr) {
        return XG_BAD_PARAM;
    }
    if ((pattern->count % 2u) != 0u || pattern->count < 2u) {
        return XG_BAD_PARAM;
    }
    for (uint32_t i = 0; i < pattern->count; ++i) {
        if (pattern->dashes[i] < 0.0f) {
            return XG_RANGE;
        }
    }
    void* raw = nullptr;
    XgStatus st = XgArena_Alloc(pen->arena, sizeof(float) * pattern->count, &raw);
    if (st != XG_OK) {
        return st;
    }
    float* dst = static_cast<float*>(raw);
    for (uint32_t i = 0; i < pattern->count; ++i) {
        dst[i] = pattern->dashes[i];
    }
    pen->dashes = dst;
    pen->dashCount = pattern->count;
    pen->dashPhase = pattern->phase;
    return XG_OK;
}

XgStatus XgPen_AskDash(const XgPen* pen, XgDashPattern* pattern) {
    if (pen == nullptr || pattern == nullptr) {
        return XG_BAD_PARAM;
    }
    pattern->dashes = pen->dashes;
    pattern->count = pen->dashCount;
    pattern->phase = pen->dashPhase;
    return XG_OK;
}

XgStatus XgPen_SetBlendMode(XgPen* pen, XgBlendMode mode) {
    if (pen == nullptr) {
        return XG_BAD_PARAM;
    }
    if (static_cast<int32_t>(mode) < 0 || static_cast<int32_t>(mode) >= XG_BLEND_COUNT) {
        return XG_BAD_PARAM;
    }
    pen->blendMode = mode;
    return XG_OK;
}

XgStatus XgPen_AskBlendMode(const XgPen* pen, XgBlendMode* mode) {
    if (pen == nullptr || mode == nullptr) {
        return XG_BAD_PARAM;
    }
    *mode = pen->blendMode;
    return XG_OK;
}

}  // extern "C"
