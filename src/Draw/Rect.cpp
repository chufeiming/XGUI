/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Rect.cpp
 *  模块:   draw（L2 绘制与几何） / rect（矩形、点、尺寸与向量）
 *  职责:   几何基元值类型（点/尺寸/向量/矩形）及其相交、包含、归一运算
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **整数与浮点两套并列，不做隐式转换**：设备空间的裁剪、脏区、相交测试
 *      必须整数精确（相邻像素会漏画或重画），用户空间的包围盒需要亚像素精度。
 *      两套之间只能显式转换——隐式转换会把 0.4px 的误差变成 0 或 1 像素的错位，
 *      这类 bug 只在缩放后才显形。
 *
 *      **浮点→整数的取整方向是"外扩"**：floor 左上 / ceil 右下，保证覆盖而非
 *      裁剪。取整方向错了，1px 边框的边缘像素会被裁掉——而这类缺陷在测试里
 *      往往表现为"边框看起来少了一像素"，极难定位。
 *
 *      **空矩形不含任何点**：宽或高不大于 0 的矩形没有内部，故 Contains 一律
 *      返回 false（否则零尺寸矩形在退化位置会"包含"自己，与命中测试的直觉相悖）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、draw/rect
 *  导出:   XgRectF_*、XgRectI_*、XgVectorF_*
 *  不变量: 构造后宽高非负；交集无交叠时为空矩形；并集为最小包围盒
 *  线程:   immutable（纯值类型）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L2 绘制与几何真实实现）
 *============================================================================*/
#include "XGUI/Draw/Rect.h"

#include <math.h>

namespace {

/// 浮点矩形的右边界。
float rectRightF(const XgRectF& r) {
    return r.origin.x + r.size.width;
}

/// 浮点矩形的下边界。
float rectBottomF(const XgRectF& r) {
    return r.origin.y + r.size.height;
}

/// 整数矩形的右边界。
int32_t rectRightI(const XgRectI& r) {
    return r.origin.x + r.size.width;
}

/// 整数矩形的下边界。
int32_t rectBottomI(const XgRectI& r) {
    return r.origin.y + r.size.height;
}

/// 浮点矩形是否非空。
bool rectNotEmptyF(const XgRectF& r) {
    return r.size.width > 0.0f && r.size.height > 0.0f;
}

/// 整数矩形是否非空。
bool rectNotEmptyI(const XgRectI& r) {
    return r.size.width > 0 && r.size.height > 0;
}

}  // namespace

extern "C" {

XgRectF XgRectF_Make(float x, float y, float width, float height) {
    XgRectF r;
    r.origin.x = x;
    r.origin.y = y;
    r.size.width = (width > 0.0f) ? width : 0.0f;
    r.size.height = (height > 0.0f) ? height : 0.0f;
    return r;
}

XgRectI XgRectI_Make(int32_t x, int32_t y, int32_t width, int32_t height) {
    XgRectI r;
    r.origin.x = x;
    r.origin.y = y;
    r.size.width = (width > 0) ? width : 0;
    r.size.height = (height > 0) ? height : 0;
    return r;
}

bool XgRectF_IsEmpty(const XgRectF* r) {
    if (r == nullptr) {
        return true;
    }
    return !rectNotEmptyF(*r);
}

bool XgRectI_IsEmpty(const XgRectI* r) {
    if (r == nullptr) {
        return true;
    }
    return !rectNotEmptyI(*r);
}

XgStatus XgRectF_Intersect(const XgRectF* a, const XgRectF* b, XgRectF* out) {
    if (a == nullptr || b == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const float x0 = (a->origin.x > b->origin.x) ? a->origin.x : b->origin.x;
    const float y0 = (a->origin.y > b->origin.y) ? a->origin.y : b->origin.y;
    const float x1 = (rectRightF(*a) < rectRightF(*b)) ? rectRightF(*a) : rectRightF(*b);
    const float y1 = (rectBottomF(*a) < rectBottomF(*b)) ? rectBottomF(*a) : rectBottomF(*b);
    if (x1 <= x0 || y1 <= y0) {
        /* 无交集是正常的绘制结果（裁剪后为空），不是错误 */
        *out = XgRectF_Make(x0, y0, 0.0f, 0.0f);
        return XG_OK;
    }
    *out = XgRectF_Make(x0, y0, x1 - x0, y1 - y0);
    return XG_OK;
}

XgStatus XgRectI_Intersect(const XgRectI* a, const XgRectI* b, XgRectI* out) {
    if (a == nullptr || b == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t x0 = (a->origin.x > b->origin.x) ? a->origin.x : b->origin.x;
    const int32_t y0 = (a->origin.y > b->origin.y) ? a->origin.y : b->origin.y;
    const int32_t x1 = (rectRightI(*a) < rectRightI(*b)) ? rectRightI(*a) : rectRightI(*b);
    const int32_t y1 = (rectBottomI(*a) < rectBottomI(*b)) ? rectBottomI(*a) : rectBottomI(*b);
    if (x1 <= x0 || y1 <= y0) {
        *out = XgRectI_Make(x0, y0, 0, 0);
        return XG_OK;
    }
    *out = XgRectI_Make(x0, y0, x1 - x0, y1 - y0);
    return XG_OK;
}

XgStatus XgRectF_Union(const XgRectF* a, const XgRectF* b, XgRectF* out) {
    if (a == nullptr || b == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const float x0 = (a->origin.x < b->origin.x) ? a->origin.x : b->origin.x;
    const float y0 = (a->origin.y < b->origin.y) ? a->origin.y : b->origin.y;
    const float x1 = (rectRightF(*a) > rectRightF(*b)) ? rectRightF(*a) : rectRightF(*b);
    const float y1 = (rectBottomF(*a) > rectBottomF(*b)) ? rectBottomF(*a) : rectBottomF(*b);
    *out = XgRectF_Make(x0, y0, x1 - x0, y1 - y0);
    return XG_OK;
}

XgStatus XgRectI_Union(const XgRectI* a, const XgRectI* b, XgRectI* out) {
    if (a == nullptr || b == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t x0 = (a->origin.x < b->origin.x) ? a->origin.x : b->origin.x;
    const int32_t y0 = (a->origin.y < b->origin.y) ? a->origin.y : b->origin.y;
    const int32_t x1 = (rectRightI(*a) > rectRightI(*b)) ? rectRightI(*a) : rectRightI(*b);
    const int32_t y1 = (rectBottomI(*a) > rectBottomI(*b)) ? rectBottomI(*a) : rectBottomI(*b);
    *out = XgRectI_Make(x0, y0, x1 - x0, y1 - y0);
    return XG_OK;
}

bool XgRectF_Contains(const XgRectF* r, float x, float y) {
    if (r == nullptr || !rectNotEmptyF(*r)) {
        return false;
    }
    /* 闭区间：边界算在内（命中测试惯例） */
    return x >= r->origin.x && x <= rectRightF(*r) && y >= r->origin.y && y <= rectBottomF(*r);
}

bool XgRectI_Contains(const XgRectI* r, int32_t x, int32_t y) {
    if (r == nullptr || !rectNotEmptyI(*r)) {
        return false;
    }
    return x >= r->origin.x && x <= rectRightI(*r) && y >= r->origin.y && y <= rectBottomI(*r);
}

bool XgRectF_ContainsRect(const XgRectF* outer, const XgRectF* inner) {
    if (outer == nullptr || inner == nullptr) {
        return false;
    }
    if (!rectNotEmptyF(*outer) || !rectNotEmptyF(*inner)) {
        return false;
    }
    return inner->origin.x >= outer->origin.x && inner->origin.y >= outer->origin.y &&
           rectRightF(*inner) <= rectRightF(*outer) && rectBottomF(*inner) <= rectBottomF(*outer);
}

bool XgRectI_ContainsRect(const XgRectI* outer, const XgRectI* inner) {
    if (outer == nullptr || inner == nullptr) {
        return false;
    }
    if (!rectNotEmptyI(*outer) || !rectNotEmptyI(*inner)) {
        return false;
    }
    return inner->origin.x >= outer->origin.x && inner->origin.y >= outer->origin.y &&
           rectRightI(*inner) <= rectRightI(*outer) &&
           rectBottomI(*inner) <= rectBottomI(*outer);
}

bool XgRectF_Intersects(const XgRectF* a, const XgRectF* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    if (!rectNotEmptyF(*a) || !rectNotEmptyF(*b)) {
        return false;
    }
    const float x0 = (a->origin.x > b->origin.x) ? a->origin.x : b->origin.x;
    const float y0 = (a->origin.y > b->origin.y) ? a->origin.y : b->origin.y;
    const float x1 = (rectRightF(*a) < rectRightF(*b)) ? rectRightF(*a) : rectRightF(*b);
    const float y1 = (rectBottomF(*a) < rectBottomF(*b)) ? rectBottomF(*a) : rectBottomF(*b);
    return x1 > x0 && y1 > y0;
}

bool XgRectI_Intersects(const XgRectI* a, const XgRectI* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    if (!rectNotEmptyI(*a) || !rectNotEmptyI(*b)) {
        return false;
    }
    const int32_t x0 = (a->origin.x > b->origin.x) ? a->origin.x : b->origin.x;
    const int32_t y0 = (a->origin.y > b->origin.y) ? a->origin.y : b->origin.y;
    const int32_t x1 = (rectRightI(*a) < rectRightI(*b)) ? rectRightI(*a) : rectRightI(*b);
    const int32_t y1 = (rectBottomI(*a) < rectBottomI(*b)) ? rectBottomI(*a) : rectBottomI(*b);
    return x1 > x0 && y1 > y0;
}

XgStatus XgRectI_Inflate(const XgRectI* r, int32_t dx, int32_t dy, XgRectI* out) {
    if (r == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 收缩到负尺寸时归一为空矩形，不返回错误（脏区收缩是合法操作） */
    const int64_t x = static_cast<int64_t>(r->origin.x) - static_cast<int64_t>(dx);
    const int64_t y = static_cast<int64_t>(r->origin.y) - static_cast<int64_t>(dy);
    const int64_t w = static_cast<int64_t>(r->size.width) + 2 * static_cast<int64_t>(dx);
    const int64_t h = static_cast<int64_t>(r->size.height) + 2 * static_cast<int64_t>(dy);
    const int64_t cx = (x > 2147483647LL) ? 2147483647LL : ((x < -2147483648LL) ? -2147483648LL : x);
    const int64_t cy = (y > 2147483647LL) ? 2147483647LL : ((y < -2147483648LL) ? -2147483648LL : y);
    int64_t cw = (w > 2147483647LL) ? 2147483647LL : w;
    int64_t ch = (h > 2147483647LL) ? 2147483647LL : h;
    if (cw < 0) {
        cw = 0;
    }
    if (ch < 0) {
        ch = 0;
    }
    *out = XgRectI_Make(static_cast<int32_t>(cx), static_cast<int32_t>(cy),
                        static_cast<int32_t>(cw), static_cast<int32_t>(ch));
    return XG_OK;
}

XgStatus XgRectI_ToRectF(const XgRectI* r, XgRectF* out) {
    if (r == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->origin.x = static_cast<float>(r->origin.x);
    out->origin.y = static_cast<float>(r->origin.y);
    out->size.width = static_cast<float>(r->size.width);
    out->size.height = static_cast<float>(r->size.height);
    return XG_OK;
}

XgStatus XgRectF_ToRectI(const XgRectF* r, XgRectI* out) {
    if (r == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 外扩取整：floor 左上 / ceil 右下，保证覆盖而非裁剪 */
    const float left = floorf(r->origin.x);
    const float top = floorf(r->origin.y);
    const float right = ceilf(rectRightF(*r));
    const float bottom = ceilf(rectBottomF(*r));
    const double l = static_cast<double>(left);
    const double t = static_cast<double>(top);
    const double rr = static_cast<double>(right);
    const double b = static_cast<double>(bottom);
    const double w = rr - l;
    const double h = b - t;
    const double clampedW = (w > 2147483647.0) ? 2147483647.0 : ((w < 0.0) ? 0.0 : w);
    const double clampedH = (h > 2147483647.0) ? 2147483647.0 : ((h < 0.0) ? 0.0 : h);
    *out = XgRectI_Make(static_cast<int32_t>(l), static_cast<int32_t>(t),
                        static_cast<int32_t>(clampedW), static_cast<int32_t>(clampedH));
    return XG_OK;
}

XgStatus XgVectorF_Add(const XgVectorF* a, const XgVectorF* b, XgVectorF* out) {
    if (a == nullptr || b == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->x = a->x + b->x;
    out->y = a->y + b->y;
    return XG_OK;
}

XgStatus XgVectorF_Scale(const XgVectorF* a, float s, XgVectorF* out) {
    if (a == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->x = a->x * s;
    out->y = a->y * s;
    return XG_OK;
}

}  // extern "C"
