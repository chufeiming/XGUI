/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Transform.cpp
 *  模块:   draw（L2 绘制与几何） / transform（仿射矩阵与变换栈）
 *  职责:   2×3 仿射矩阵的值运算，以及不可变节点链式变换栈
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **变换栈是"只追加的不可变节点链 + 整数索引栈"**：push 只写一个新节点
 *      （父指针 + 局部矩阵 + 与根的组合矩阵），pop 只把索引减一，两者都是 O(1)；
 *      节点随 Arena 作用域整体回收（11 篇 §3.2：Arena 不支持单块释放）。Qt 的
 *      QPainterState 在 save/restore 时逐字段拷贝整份状态，字段越多、嵌套越深
 *      成本越高，且配对稍不平衡就泄漏状态。
 *
 *      **组合矩阵在节点创建时算好**：combined[n] = combined[parent] ∘ local[n]，
 *      于是取栈顶是 O(1)（读栈顶节点的 combined），push 是 O(1)（一次矩阵乘 +
 *      一次节点分配）。这正是"变换栈每层都要存矩阵"时选 2×3 而非 3×3 的原因。
 *      快照 = 节点指针：节点一旦创建即不可变，故"某时刻的变换"就是那个节点；
 *      之后的任意 push/pop 都不影响它——这是"整份状态拷贝"方案给不出的性质。
 *
 *      **⚠ 冻结头的出参类型不一致（契约问题，已登记）**：`XgTransformStack_Create`
 *      与 `XgTransformStack_Snapshot` 的出参写作 `XgTransformStack*` /
 *      `XgTransformSnapshot*`，而同族 API（`XgPath_Create`/`XgBrush_CreateSolid`/
 *      `XgPen_Create`）一律是 `T`；而这两个类型是不透明类型，调用方既无法
 *      分配栈对象，也无法知道它的大小。故本实现按"出参槽写入句柄指针"处理（与同族
 *      API 的 `*out = 句柄` 语义一致），调用方需以
 *      `reinterpret_cast<XgTransformStack*>(&stack)` 传槽。待主智能体裁定。
 *      深度限额 64 层：变换栈的深度来自"save/restore 配对"，正常 GUI 嵌套
 *      远小于此；无上限会让失控的递归布局把节点链撑到内存上限（12 篇 §2.1 的
 *      深度限额）。超限返回 XG_RANGE，不做静默截断。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/rect、draw/transform
 *  导出:   XgMatrix3_*、XgTransformStack_*、XgTransformSnapshot_*
 *  不变量: 栈顶组合矩阵 == 从根到顶的局部矩阵连乘；|det| < 1e-6 的逆返回
 *          XG_DRAW_DEGENERATE；栈深 <= 64
 *  线程:   ctx-confined（一个变换栈同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L2 绘制与几何真实实现）
 *      2026-10-23  rev2  「说明」段数收敛：5→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *============================================================================*/
#include "XGUI/Draw/Transform.h"

#include <math.h>

#include "Draw/Internal/Geometry.h"

namespace {

/// 变换栈深度上限（12 篇 §2.1 的"深度"限额）。
constexpr uint32_t kMaxTransformDepth = 64;

/// 矩阵可逆性判定阈值（05 篇 §2.2 / §7.4）。
constexpr float kMatrixEpsilon = 1e-6f;

}  // namespace

/// 变换栈节点（不可变；arena 分配）。
struct XgTransformNode {
    XgTransformNode* parent;  ///< 父节点（根为 nullptr）
    XgMatrix3        local;   ///< 相对父节点的局部矩阵
    XgMatrix3        combined;///< 与根的组合矩阵
};

/// 变换栈（不可变节点链 + 索引栈；arena 分配）。
struct XgTransformStack {
    XgArena*          arena;    ///< 承载节点与索引栈的分配器
    XgTransformNode** index;    ///< 索引栈（index[0] 为根节点）
    uint32_t          depth;    ///< 已压入的节点数（不含根）
    uint32_t          capacity; ///< 索引栈容量
};

/// 变换快照（不可变节点视图）。
struct XgTransformSnapshot {
    const XgTransformNode* node;  ///< 被快照的节点
};

namespace {

/// 出参槽 → 句柄槽。
///
/// 冻结头把这两个出参写成单层指针，而类型是不透明的（调用方无法自行分配），
/// 故按"槽里放句柄"解释，与同族 API 的 `*out = 句柄` 语义保持一致。
template <typename T>
T** handleSlot(T* slot) {
    return reinterpret_cast<T**>(slot);
}

}  // namespace

extern "C" {

XgStatus XgMatrix3_InitIdentity(XgMatrix3* m) {
    if (m == nullptr) {
        return XG_BAD_PARAM;
    }
    m->m00 = 1.0f;
    m->m01 = 0.0f;
    m->m02 = 0.0f;
    m->m10 = 0.0f;
    m->m11 = 1.0f;
    m->m12 = 0.0f;
    return XG_OK;
}

XgStatus XgMatrix3_MakeTranslate(float tx, float ty, XgMatrix3* m) {
    if (m == nullptr) {
        return XG_BAD_PARAM;
    }
    m->m00 = 1.0f;
    m->m01 = 0.0f;
    m->m02 = tx;
    m->m10 = 0.0f;
    m->m11 = 1.0f;
    m->m12 = ty;
    return XG_OK;
}

XgStatus XgMatrix3_MakeScale(float sx, float sy, XgMatrix3* m) {
    if (m == nullptr) {
        return XG_BAD_PARAM;
    }
    m->m00 = sx;
    m->m01 = 0.0f;
    m->m02 = 0.0f;
    m->m10 = 0.0f;
    m->m11 = sy;
    m->m12 = 0.0f;
    return XG_OK;
}

XgStatus XgMatrix3_MakeRotate(float rad, XgMatrix3* m) {
    if (m == nullptr) {
        return XG_BAD_PARAM;
    }
    const float c = cosf(rad);
    const float s = sinf(rad);
    m->m00 = c;
    m->m01 = -s;
    m->m02 = 0.0f;
    m->m10 = s;
    m->m11 = c;
    m->m12 = 0.0f;
    return XG_OK;
}

XgStatus XgMatrix3_Multiply(XgMatrix3* out, const XgMatrix3* a, const XgMatrix3* b) {
    if (out == nullptr || a == nullptr || b == nullptr) {
        return XG_BAD_PARAM;
    }
    XgMatrix3 r;
    xgdraw::mulMatrix(*a, *b, &r);
    *out = r;
    return XG_OK;
}

XgStatus XgMatrix3_Invert(const XgMatrix3* m, XgMatrix3* out) {
    if (m == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const float det = xgdraw::mulMatrixDet(*m);
    if (!(det > kMatrixEpsilon) && !(det < -kMatrixEpsilon)) {
        /* 奇异判定只做一次行列式比较，不做"先除后判"——1/0 会让 inf 参与运算 */
        return XG_DRAW_DEGENERATE;
    }
    const float inv = 1.0f / det;
    XgMatrix3 r;
    r.m00 = m->m11 * inv;
    r.m01 = -m->m01 * inv;
    r.m02 = 0.0f;
    r.m10 = -m->m10 * inv;
    r.m11 = m->m00 * inv;
    r.m12 = 0.0f;
    r.m02 = -(r.m00 * m->m02 + r.m01 * m->m12);
    r.m12 = -(r.m10 * m->m02 + r.m11 * m->m12);
    *out = r;
    return XG_OK;
}

XgStatus XgMatrix3_MapPoint(const XgMatrix3* m, float x, float y, float* ox, float* oy) {
    if (m == nullptr || ox == nullptr || oy == nullptr) {
        return XG_BAD_PARAM;
    }
    xgdraw::mapPoint(*m, x, y, ox, oy);
    return XG_OK;
}

XgStatus XgMatrix3_MapVector(const XgMatrix3* m, float x, float y, float* ox, float* oy) {
    if (m == nullptr || ox == nullptr || oy == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 向量忽略平移分量 */
    *ox = m->m00 * x + m->m01 * y;
    *oy = m->m10 * x + m->m11 * y;
    return XG_OK;
}

float XgMatrix3_Determinant(const XgMatrix3* m) {
    if (m == nullptr) {
        return 0.0f;
    }
    return xgdraw::mulMatrixDet(*m);
}

XgStatus XgMatrix3_Decompose(const XgMatrix3* m, XgTransformParts* parts) {
    if (m == nullptr || parts == nullptr) {
        return XG_BAD_PARAM;
    }
    const float det = xgdraw::mulMatrixDet(*m);
    if (!(det > kMatrixEpsilon) && !(det < -kMatrixEpsilon)) {
        return XG_DRAW_DEGENERATE;
    }
    /* 分解按 T ∘ R ∘ S ∘ Sh 约定：先取第一列长度作 sx，再由列内积求错切，
     * 最后由第二列长度反推 sy（QR 型分解，与 Skia 的 decompose 同构）。 */
    const float sx = sqrtf(m->m00 * m->m00 + m->m10 * m->m10);
    if (!(sx > 0.0f)) {
        return XG_DRAW_DEGENERATE;
    }
    const float shearX = (m->m00 * m->m01 + m->m10 * m->m11) / (sx * sx);
    const float col1 = sqrtf(m->m01 * m->m01 + m->m11 * m->m11);
    const float sy = col1 / sqrtf(1.0f + shearX * shearX);
    const float rot = atan2f(m->m10, m->m00);

    parts->translate.x = m->m02;
    parts->translate.y = m->m12;
    parts->rotate = rot;
    parts->scale.x = sx;
    parts->scale.y = sy;
    parts->shear.x = shearX;
    parts->shear.y = 0.0f;
    return XG_OK;
}

XgStatus XgTransformStack_Create(XgArena* arena, XgTransformStack* outStack) {
    if (arena == nullptr || outStack == nullptr) {
        return XG_BAD_PARAM;
    }
    XgTransformStack* impl = nullptr;
    void* raw = nullptr;
    XgStatus st = XgArena_Alloc(arena, sizeof(XgTransformStack), &raw);
    if (st != XG_OK) {
        return st;
    }
    impl = static_cast<XgTransformStack*>(raw);
    impl->arena = arena;
    impl->depth = 0;
    impl->capacity = kMaxTransformDepth + 1u;

    void* idxRaw = nullptr;
    st = XgArena_Alloc(arena, sizeof(XgTransformNode*) * impl->capacity, &idxRaw);
    if (st != XG_OK) {
        return st;
    }
    impl->index = static_cast<XgTransformNode**>(idxRaw);

    void* nodeRaw = nullptr;
    st = XgArena_Alloc(arena, sizeof(XgTransformNode), &nodeRaw);
    if (st != XG_OK) {
        return st;
    }
    XgTransformNode* root = static_cast<XgTransformNode*>(nodeRaw);
    root->parent = nullptr;
    XgMatrix3 id;
    (void)XgMatrix3_InitIdentity(&id);
    root->local = id;
    root->combined = id;
    impl->index[0] = root;

    *handleSlot(outStack) = impl;
    return XG_OK;
}

XgStatus XgTransformStack_Push(XgTransformStack* stack, const XgMatrix3* local) {
    if (stack == nullptr || local == nullptr) {
        return XG_BAD_PARAM;
    }
    if (stack->depth >= kMaxTransformDepth) {
        return XG_RANGE;
    }
    void* raw = nullptr;
    XgStatus st = XgArena_Alloc(stack->arena, sizeof(XgTransformNode), &raw);
    if (st != XG_OK) {
        return st;
    }
    XgTransformNode* node = static_cast<XgTransformNode*>(raw);
    node->parent = stack->index[stack->depth];
    node->local = *local;
    xgdraw::mulMatrix(node->parent->combined, *local, &node->combined);
    stack->index[stack->depth + 1u] = node;
    stack->depth += 1u;
    return XG_OK;
}

XgStatus XgTransformStack_Pop(XgTransformStack* stack) {
    if (stack == nullptr) {
        return XG_BAD_PARAM;
    }
    if (stack->depth == 0) {
        return XG_RANGE;
    }
    /* 节点不释放：随 arena 作用域整体回收（11 篇 §3.2） */
    stack->depth -= 1u;
    return XG_OK;
}

XgStatus XgTransformStack_AskCurrent(const XgTransformStack* stack, XgMatrix3* out) {
    if (stack == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = stack->index[stack->depth]->combined;
    return XG_OK;
}

uint32_t XgTransformStack_AskDepth(const XgTransformStack* stack) {
    if (stack == nullptr) {
        return 0;
    }
    return stack->depth;
}

XgStatus XgTransformStack_Snapshot(const XgTransformStack* stack, XgTransformSnapshot* snap) {
    if (stack == nullptr || snap == nullptr) {
        return XG_BAD_PARAM;
    }
    void* raw = nullptr;
    XgStatus st = XgArena_Alloc(stack->arena, sizeof(XgTransformSnapshot), &raw);
    if (st != XG_OK) {
        return st;
    }
    XgTransformSnapshot* impl = static_cast<XgTransformSnapshot*>(raw);
    impl->node = stack->index[stack->depth];
    *handleSlot(snap) = impl;
    return XG_OK;
}

XgStatus XgTransformSnapshot_AskMatrix(const XgTransformSnapshot* snap, XgMatrix3* out) {
    if (snap == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = snap->node->combined;
    return XG_OK;
}

}  // extern "C"
