/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Damage.cpp
 *  模块:   render（L4 渲染与合成） / damage（脏区表示与合并）
 *  职责:   设备空间脏矩形的构造、合并、求交求并与扩张
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **合并必须设熔断，这是"宁可多画，不可卡顿"的直接落地**：几百个分散的
 *      小脏区若逐个保留，合并本身会成为瓶颈，且最终覆盖面积可能接近全屏。故
 *      合并结果条目数超过 XG_RENDER_MAX_DAMAGE_RECTS 时**直接退化为整体并集
 *      包围盒**——一次全量重绘，慢一点但绝不卡顿（07 篇 §8.1）。
 *      **间隙不合并**：只有严格重叠（交集非空）的矩形才合并。相接（边界相切）
 *      不算重叠——若把"看起来相邻但实际不相邻"的区域强行并成大块，重绘面积会
 *      远大于必要，而收益为零（Damage.h 文件头的不变量）。
 *
 *      **工作缓冲放在栈上，不进堆**：脏区条目数被熔断阈值钉死在 16 以内，故
 *      合并过程用固定 17 项的栈数组即可完成，**热路径零分配**（13 篇 §8）。
 *      熔断阈值同时也是"最多需要多少工作空间"的上界，二者同源不是巧合。
 *
 *      **比较用 64 位中间量**：矩形坐标是设备像素 int32，但 x+w 可能溢出
 *      int32（超大虚拟桌面）；求交/重叠判定统一提升到 int64，避免溢出把
 *      "不相交"误判成"相交"（那会让本该剪掉的子树被画出来）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、draw/rect、render/damage
 *  导出:   XgDamage_Make/IsEmpty/Merge/Union/Intersect/Inflate/ToRectI
 *  不变量: 输出矩形的宽高恒非负；合并后条目数 <= cap（超出报 XG_OVERFLOW
 *          并写出需求数）；合并结果条目数 > XG_RENDER_MAX_DAMAGE_RECTS 时
 *          退化为 1 项整体包围盒
 *  线程:   immutable（纯值运算，无共享可变状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L4 渲染层真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  E0 失败契约：`outCount` 的写全部落在成功路径（BAD_PARAM 不写）
 *============================================================================*/
#include "XGUI/Render/Damage.h"

#include <string.h>

namespace {

/// 熔断阈值：合并后条目数超过它就退化为整体包围盒（07 篇 §8.1）。
constexpr uint32_t kFuseLimit = XG_RENDER_MAX_DAMAGE_RECTS;

/// 工作缓冲容量：熔断阈值 + 1（多出的那一项用于探测"本该熔断却没熔断"的越界）。
constexpr uint32_t kWorkCap = XG_RENDER_MAX_DAMAGE_RECTS + 1u;

/// 矩形是否为空（宽或高不大于 0）。
bool rectEmpty(const XgDamageRect* r) {
    return r->w <= 0 || r->h <= 0;
}

/// 矩形的右边界（64 位中间量，避免 x+w 溢出 int32）。
int64_t rectRight(const XgDamageRect* r) {
    return static_cast<int64_t>(r->x) + static_cast<int64_t>(r->w);
}

/// 矩形的下边界（64 位中间量，避免 y+h 溢出 int32）。
int64_t rectBottom(const XgDamageRect* r) {
    return static_cast<int64_t>(r->y) + static_cast<int64_t>(r->h);
}

/// 两个矩形是否严格重叠（相接不算重叠）。
bool rectsOverlap(const XgDamageRect* a, const XgDamageRect* b) {
    const int64_t ax1 = rectRight(a);
    const int64_t ay1 = rectBottom(a);
    const int64_t bx1 = rectRight(b);
    const int64_t by1 = rectBottom(b);
    return static_cast<int64_t>(a->x) < bx1 && static_cast<int64_t>(b->x) < ax1 &&
           static_cast<int64_t>(a->y) < by1 && static_cast<int64_t>(b->y) < ay1;
}

/// 求两矩形的并集包围盒（调用方保证两者都非空）。
XgDamageRect rectUnion(const XgDamageRect* a, const XgDamageRect* b) {
    int64_t x0 = a->x;
    int64_t y0 = a->y;
    int64_t x1 = rectRight(a);
    int64_t y1 = rectBottom(a);
    if (static_cast<int64_t>(b->x) < x0) {
        x0 = b->x;
    }
    if (static_cast<int64_t>(b->y) < y0) {
        y0 = b->y;
    }
    if (rectRight(b) > x1) {
        x1 = rectRight(b);
    }
    if (rectBottom(b) > y1) {
        y1 = rectBottom(b);
    }
    XgDamageRect out;
    out.x = static_cast<int32_t>(x0);
    out.y = static_cast<int32_t>(y0);
    out.w = static_cast<int32_t>(x1 - x0);
    out.h = static_cast<int32_t>(y1 - y0);
    return out;
}

/// 严格小于比较（排序键：先 y 后 x，再以宽高打破平局）。
bool rectLess(const XgDamageRect* a, const XgDamageRect* b) {
    if (a->y != b->y) {
        return a->y < b->y;
    }
    if (a->x != b->x) {
        return a->x < b->x;
    }
    if (a->w != b->w) {
        return a->w < b->w;
    }
    return a->h < b->h;
}

/// 按 (y, x, w, h) 排序——**排序是为了确定性**：同一组输入必须产出同一组
/// 输出（逐位可复现是渲染黄金快照的前提，13 篇 §8）。
void sortRects(XgDamageRect* rects, uint32_t count) {
    for (uint32_t i = 1u; i < count; ++i) {
        const XgDamageRect key = rects[i];
        uint32_t j = i;
        while (j > 0u && rectLess(&key, &rects[j - 1u])) {
            rects[j] = rects[j - 1u];
            --j;
        }
        rects[j] = key;
    }
}

/// 在工作缓冲上做"严格重叠则合并"的迭代扫描，直到无法再合并。
/// 返回合并后的条目数（恒 <= kWorkCap）。
uint32_t mergeOverlapping(XgDamageRect* work, uint32_t count) {
    bool changed = true;
    while (changed && count > 1u) {
        changed = false;
        for (uint32_t i = 0u; i < count && !changed; ++i) {
            for (uint32_t j = i + 1u; j < count; ++j) {
                if (!rectsOverlap(&work[i], &work[j])) {
                    continue;
                }
                work[i] = rectUnion(&work[i], &work[j]);
                /* 删除第 j 项：与末尾交换后缩短（顺序不重要——已排序过，
                 * 合并结果再排序即可）。 */
                work[j] = work[count - 1u];
                --count;
                changed = true;
                break;
            }
        }
    }
    return count;
}

} // namespace

XgDamageRect XgDamage_Make(int32_t x, int32_t y, int32_t w, int32_t h) {
    XgDamageRect r;
    r.x = x;
    r.y = y;
    r.w = (w > 0) ? w : 0;
    r.h = (h > 0) ? h : 0;
    return r;
}

bool XgDamage_IsEmpty(const XgDamageRect* r) {
    if (r == nullptr) {
        return true;
    }
    return r->w <= 0 || r->h <= 0;
}

XgStatus XgDamage_Union(const XgDamageRect* a, const XgDamageRect* b, XgDamageRect* out) {
    if (a == nullptr || b == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (rectEmpty(a)) {
        *out = *b;
        return XG_OK;
    }
    if (rectEmpty(b)) {
        *out = *a;
        return XG_OK;
    }
    *out = rectUnion(a, b);
    return XG_OK;
}

XgStatus XgDamage_Intersect(const XgDamageRect* a, const XgDamageRect* b, XgDamageRect* out) {
    if (a == nullptr || b == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const int64_t x0 = (static_cast<int64_t>(a->x) > b->x) ? a->x : b->x;
    const int64_t y0 = (static_cast<int64_t>(a->y) > b->y) ? a->y : b->y;
    const int64_t x1 = (rectRight(a) < rectRight(b)) ? rectRight(a) : rectRight(b);
    const int64_t y1 = (rectBottom(a) < rectBottom(b)) ? rectBottom(a) : rectBottom(b);
    if (x1 <= x0 || y1 <= y0) {
        /* 无交集是**正常结果**（不是错误）：写入空矩形。 */
        *out = XgDamage_Make(static_cast<int32_t>(x0), static_cast<int32_t>(y0), 0, 0);
        return XG_OK;
    }
    out->x = static_cast<int32_t>(x0);
    out->y = static_cast<int32_t>(y0);
    out->w = static_cast<int32_t>(x1 - x0);
    out->h = static_cast<int32_t>(y1 - y0);
    return XG_OK;
}

XgStatus XgDamage_Inflate(const XgDamageRect* r, int32_t dx, int32_t dy, XgDamageRect* out) {
    if (r == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const int64_t x0 = static_cast<int64_t>(r->x) - dx;
    const int64_t y0 = static_cast<int64_t>(r->y) - dy;
    const int64_t x1 = static_cast<int64_t>(r->x) + r->w + dx;
    const int64_t y1 = static_cast<int64_t>(r->y) + r->h + dy;
    if (x1 <= x0 || y1 <= y0) {
        *out = XgDamage_Make(static_cast<int32_t>(x0), static_cast<int32_t>(y0), 0, 0);
        return XG_OK;
    }
    out->x = static_cast<int32_t>(x0);
    out->y = static_cast<int32_t>(y0);
    out->w = static_cast<int32_t>(x1 - x0);
    out->h = static_cast<int32_t>(y1 - y0);
    return XG_OK;
}

XgStatus XgDamage_ToRectI(const XgDamageRect* r, XgRectI* out) {
    if (r == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->origin.x = r->x;
    out->origin.y = r->y;
    out->size.width = (r->w > 0) ? r->w : 0;
    out->size.height = (r->h > 0) ? r->h : 0;
    return XG_OK;
}

XgStatus XgDamage_Merge(const XgDamageRect* rects, uint32_t count,
                         XgDamageMergeStrategy strategy,
                         XgDamageRect* out, uint32_t cap, uint32_t* outCount) {
    if (out == nullptr || outCount == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **出参写一律落在成功路径**（E0 通则）：`rects` 为空是**普通失败** ⇒
       不得写 `*outCount`（公共头只声明 `XG_OVERFLOW` 档写需求数，见 Damage.h）。 */
    if (count == 0u) {
        *outCount = 0u;  /* 成功路径：0 条 */
        return XG_OK;
    }
    if (rects == nullptr) {
        return XG_BAD_PARAM;
    }
    *outCount = 0u;  /* 成功路径的初值（下面的非空路径会覆写成真实条数） */

    /* 步骤 1：丢弃空矩形，并累计整体包围盒（熔断时直接用它）。 */
    XgDamageRect work[kWorkCap];
    uint32_t workCount = 0u;
    bool haveBox = false;
    XgDamageRect box = XgDamage_Make(0, 0, 0, 0);
    uint32_t nonEmpty = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        if (rectEmpty(&rects[i])) {
            continue;
        }
        ++nonEmpty;
        if (!haveBox) {
            box = rects[i];
            haveBox = true;
        } else {
            box = rectUnion(&box, &rects[i]);
        }
        if (workCount < kWorkCap) {
            work[workCount] = rects[i];
            ++workCount;
        }
    }
    if (nonEmpty == 0u) {
        return XG_OK;
    }

    if (strategy == XG_DAMAGE_MERGE_BBOX) {
        /* BBOX 策略：直接取并集包围盒（最保守，重绘面积最大）。 */
        if (cap < 1u) {
            *outCount = 1u;
            return XG_OVERFLOW;
        }
        out[0] = box;
        *outCount = 1u;
        return XG_OK;
    }

    /* 步骤 2：条目数超过熔断阈值 ⇒ 退化为整体包围盒（宁可多画，不可卡顿）。 */
    if (nonEmpty > kFuseLimit) {
        if (cap < 1u) {
            *outCount = 1u;
            return XG_OVERFLOW;
        }
        out[0] = box;
        *outCount = 1u;
        return XG_OK;
    }

    /* 步骤 3：排序（确定性）+ 严格重叠合并。 */
    sortRects(work, workCount);
    workCount = mergeOverlapping(work, workCount);
    sortRects(work, workCount);

    /* 步骤 4：写出。条目数超出调用方容量 ⇒ 报溢出并写出需求数。 */
    const uint32_t writeCount = (workCount < cap) ? workCount : cap;
    for (uint32_t i = 0u; i < writeCount; ++i) {
        out[i] = work[i];
    }
    *outCount = workCount;
    if (workCount > cap) {
        return XG_OVERFLOW;
    }
    return XG_OK;
}
