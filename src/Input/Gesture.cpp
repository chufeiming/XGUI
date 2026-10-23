/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Gesture.cpp
 *  模块:   input（L5 输入与事件） / gesture（手势识别器）
 *  职责:   手势识别器的注册/注销/状态查询与指针/触摸流驱动的认领仲裁
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **认领后吞事件是契约的一部分**：手势识别器观察原始指针流（03 篇 §9.1），
 *      越过阈值即**认领**该手势，此后同源的指针事件被**吞掉**（不再送达目标），
 *      改为产出 `XG_EVENT_GESTURE_*` 事件。吞事件是 03 篇明文规定的契约而非实现
 *      细节：应用既要原始位置又要标准交互，就自己另接一路原始事件源。
 *
 *      **认领仲裁 = 优先级 + 注册序 + 三个标志位**：先按 `priority` 大者优先、同
 *      优先级先注册者优先排序；认领在手时其它识别器不再认领，`EXCLUSIVE` 独占
 *      （连 `ALLOW_COMBO` 也不许并存），`ALLOW_COMBO` 是唯一的并存例外（03 篇 §9.2）。
 *
 *      **六种手势各有真实语义**：拖动/滑动/面板平移由指针流驱动（阈值口径不同：
 *      拖动用欧氏距离、面板平移用主轴距离、滑动用速度+时长+方向），长按用时长，
 *      缩放/旋转用**触摸两点几何**（距离比 ⇒ scale 千分比，夹角差 ⇒ rotation 度
 *      ×100）。载荷一律是**增量**语义，与 03 篇 §4.2 的合并策略（scale 连乘、
 *      rotation/translation 累加）自洽。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、input/gesture、input/event、
 *          input/internal/inputcore（同层与向下）
 *  导出:   XgGesture_Register/AskId/Unregister/AskState
 *  不变量: 手势 id 全局唯一且不复用；同一手势同一时刻至多一个识别器持有认领；
 *          识别器数量 <= 上限
 *  线程:   识别器表由互斥保护；查询为只读
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *      2026-10-23  rev2  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *      2026-10-23  rev3  手势语义闭合：D1 BEGIN 可观测、D2 REQUIRES_FAIL 生效、
 *                    D3 ALLOW_COMBO 生效、D4 长按状态修正、D5 缩放/旋转改用触摸
 *                    几何、D6 滑动/面板平移独立语义、D7 触点数门禁生效
 *============================================================================*/
#include "Input/Internal/InputCore.h"

#include <cmath>

namespace {

using xgui::input::GestureEntry;
using xgui::input::InputState;
using xgui::input::TouchState;

/* ── 内核常量 ────────────────────────────────────────────────────────────── */

/// 单次手势的最长时长（微秒；03 篇 A.8 的 10000 ms）。
constexpr uint64_t kMaxDurationUs = 10000u * 1000u;

/// 单次事件最多产出的手势事件数（超出的计入丢弃计数）。
constexpr int32_t kMaxPendingGestureEvents = 4;

/// 滑动类：最大位移（像素；识别器 threshold<=0 时取此值）。
constexpr float kSwipeMaxDistance = 200.0f;

/// 滑动类：最小速度（逻辑像素/秒）。
constexpr float kSwipeMinSpeed = 600.0f;

/// 滑动类：最长时长（微秒）。
constexpr uint64_t kSwipeMaxDurationUs = 1000u * 1000u;

/// 滑动类：主轴分量占位移长度的下限（方向明确性；斜向乱划不算滑动）。
constexpr float kSwipeAxisRatio = 0.7f;

/// 面板平移：默认认领阈值（像素；主轴口径）。
constexpr int32_t kPanDefaultThreshold = 16;

/// 缩放：认领所需的最小刻度变化（千分比；1000 = 不变）。
constexpr int32_t kScaleClaimPerMille = 10;

/// 旋转：认领所需的最小角度变化（度 × 100；50 = 0.5 度）。
constexpr int32_t kRotationClaimCentideg = 50;

/// 缩放刻度下限（千分比；防 0 除）。
constexpr int32_t kScaleMinPerMille = 1;

/// 弧度 → 度 × 100（180/π × 100）。
constexpr float kRadToCentideg = 5729.5779513f;

/* ── 载荷与上下文 ────────────────────────────────────────────────────────── */

/// 待投递的手势事件（载荷一律为**增量**语义；见 03 篇 §4.2 的合并策略）。
struct PendingGesture {
    XgEventType type = XG_EVENT_GESTURE_BEGIN;
    uint32_t    gestureId = 0u;
    int32_t     dx = 0;
    int32_t     dy = 0;
    int32_t     scale = 1000;
    int32_t     rotation = 0;
    uint8_t     state = XG_GESTURE_STATE_NONE;
};

/// 单次事件处理期的上下文（认领仲裁 + 待投递缓冲）。
struct FeedContext {
    PendingGesture pending[kMaxPendingGestureEvents];
    uint32_t       order[xgui::input::kMaxGestureCount];  ///< 认领顺序（索引）
    uint32_t       orderCount = 0u;
    int32_t        pendingCount = 0;
    bool           claimHeld = false;      ///< 已有认领在手
    bool           exclusiveHeld = false;  ///< 有独占识别器在手
    bool           swallowed = false;       ///< 本次指针事件已被吞
    bool           dropped = false;        ///< 超出待投递上限
};

/// 触点数门禁的判定结果。
enum class PointerGate {
    Ok,       ///< 触点数在 [min, max] 区间内
    TooFew,   ///< 低于下限：暂不跟踪（等待触点数达标）
    TooMany,  ///< 高于上限：放弃本次手势
};

/// 两点几何（缩放/旋转刻度的唯一来源）。
struct TwoPointGeom {
    bool  valid = false;    ///< 是否取到两个活跃点
    float dist = 0.0f;      ///< 两点间距
    float angleRad = 0.0f;  ///< 两点连线方向（弧度）
    float primaryX = 0.0f;  ///< 主触点 x（平移增量基准）
    float primaryY = 0.0f;  ///< 主触点 y（平移增量基准）
};

/* ── 阈值与几何工具 ──────────────────────────────────────────────────────── */

/// 取识别器的位移阈值（像素；<= 0 取内核默认）。
float gestureSlopThreshold(const GestureEntry& g) {
    return (g.desc.threshold > 0) ? static_cast<float>(g.desc.threshold)
                                  : static_cast<float>(XG_GESTURE_THRESHOLD);
}

/// 取面板平移的阈值（像素；主轴口径；<= 0 取面板默认）。
int32_t gesturePanThreshold(const GestureEntry& g) {
    return (g.desc.threshold > 0) ? g.desc.threshold : kPanDefaultThreshold;
}

/// 取长按阈值（毫秒；<= 0 取内核默认）。
int32_t gestureLongPressMs(const GestureEntry& g) {
    return (g.desc.threshold > 0) ? g.desc.threshold : XG_GESTURE_LONG_PRESS_MS;
}

/// 取滑动的最大位移（像素；<= 0 取内核默认）。
float gestureSwipeMaxDistance(const GestureEntry& g) {
    return (g.desc.threshold > 0) ? static_cast<float>(g.desc.threshold) : kSwipeMaxDistance;
}

/// 事件时间戳距按下时刻的时长（微秒；倒序视作 0）。
uint64_t elapsedUs(const GestureEntry& g, const XgEvent& ev) {
    return (ev.stamp > g.downStamp) ? (ev.stamp - g.downStamp) : 0u;
}

/// 整数的绝对值（避免 <cstdlib> 的重载歧义）。
int32_t absI32(int32_t v) {
    return (v < 0) ? -v : v;
}

/// 角度归一到 [-π, π]。
float normalizeAngleRad(float a) {
    constexpr float kTwoPi = 6.28318530717958648f;
    return std::remainder(a, kTwoPi);
}

/// 触点数门禁（min/maxPointers 真正生效）。
PointerGate pointerGate(const GestureEntry& g, uint32_t pointers) {
    if (g.desc.maxPointers != 0u && pointers > g.desc.maxPointers) {
        return PointerGate::TooMany;
    }
    if (g.desc.minPointers > 0u && pointers < g.desc.minPointers) {
        return PointerGate::TooFew;
    }
    return PointerGate::Ok;
}

/// 取触摸事件里前两个活跃点的几何（间距 + 连线方向 + 主触点位置）。
TwoPointGeom twoPointGeometry(const XgTouchEvent& touch) {
    TwoPointGeom out;
    const uint32_t n = (touch.count < XG_TOUCH_MAX_POINTS)
                           ? touch.count
                           : static_cast<uint32_t>(XG_TOUCH_MAX_POINTS);
    const XgTouchPoint* a = nullptr;
    const XgTouchPoint* b = nullptr;
    for (uint32_t i = 0u; i < n; ++i) {
        const XgTouchPoint& p = touch.points[i];
        if (p.phase == XG_TOUCH_PHASE_END || p.phase == XG_TOUCH_PHASE_CANCEL) {
            continue;
        }
        if (a == nullptr) {
            a = &p;
        } else {
            b = &p;
            break;
        }
    }
    if (a == nullptr || b == nullptr) {
        return out;
    }
    const float dx = b->positionX - a->positionX;
    const float dy = b->positionY - a->positionY;
    out.dist = std::sqrt(dx * dx + dy * dy);
    out.angleRad = std::atan2(dy, dx);
    out.primaryX = a->positionX;
    out.primaryY = a->positionY;
    out.valid = true;
    return out;
}

/// 事件到达时的实时触点数（触摸事件：既有触摸状态 + 本次事件的点）。
uint32_t liveTouchCount(const TouchState& ts, const XgEvent& ev) {
    const XgTouchEvent& te = ev.u.touch;
    const uint32_t n = (te.count < XG_TOUCH_MAX_POINTS)
                           ? te.count
                           : static_cast<uint32_t>(XG_TOUCH_MAX_POINTS);
    uint32_t count = 0u;
    for (int32_t k = 0; k < ts.count; ++k) {
        const XgTouchPoint& p = ts.points[k];
        if (p.phase == XG_TOUCH_PHASE_END || p.phase == XG_TOUCH_PHASE_CANCEL) {
            continue;
        }
        bool inEvent = false;
        for (uint32_t i = 0u; i < n; ++i) {
            if (te.points[i].id == p.id) {
                inEvent = true;
                break;
            }
        }
        if (!inEvent) {
            count += 1u;
        }
    }
    for (uint32_t i = 0u; i < n; ++i) {
        const XgTouchPoint& q = te.points[i];
        if (q.phase == XG_TOUCH_PHASE_END || q.phase == XG_TOUCH_PHASE_CANCEL) {
            continue;
        }
        count += 1u;
    }
    return count;
}

/// 指针事件到达时的实时触点数（无触摸点 ⇒ 按单指指针计）。
uint32_t livePointerCount(const InputState& st) {
    return (st.touch.count > 0) ? static_cast<uint32_t>(st.touch.count) : 1u;
}

/* ── 认领仲裁 ────────────────────────────────────────────────────────────── */

/// 把一个手势事件放进待投递缓冲（超限 ⇒ 计入丢弃）。
void emitPending(FeedContext& ctx, XgEventType type, uint32_t gestureId, int32_t dx, int32_t dy,
                 int32_t scale, int32_t rotation, uint8_t state) {
    if (ctx.pendingCount >= kMaxPendingGestureEvents) {
        ctx.dropped = true;
        return;
    }
    PendingGesture& item = ctx.pending[ctx.pendingCount];
    item.type = type;
    item.gestureId = gestureId;
    item.dx = dx;
    item.dy = dy;
    item.scale = scale;
    item.rotation = rotation;
    item.state = state;
    ctx.pendingCount += 1;
}

/// 本识别器此刻能否认领（03 篇 §9.2 + ALLOW_COMBO 例外）。
bool canClaim(const FeedContext& ctx, const GestureEntry& g) {
    if (ctx.exclusiveHeld) {
        return false;  /* 独占识别器在手 ⇒ 谁都不许再认领 */
    }
    if ((g.desc.flags & XG_GESTURE_FLAG_ALLOW_COMBO) != 0u) {
        return true;  /* 允许并存：唯一的并存例外 */
    }
    return !ctx.claimHeld;  /* 有认领在手 ⇒ 其它不再认领 */
}

/// 认领（公开状态置 BEGIN + 产出 GESTURE_BEGIN）。
void claimGesture(FeedContext& ctx, GestureEntry& g, int32_t dx, int32_t dy, int32_t scale,
                  int32_t rotation, bool swallow) {
    g.active = true;
    g.state = XG_GESTURE_STATE_BEGIN;
    ctx.claimHeld = true;
    if ((g.desc.flags & XG_GESTURE_FLAG_EXCLUSIVE) != 0u) {
        ctx.exclusiveHeld = true;
    }
    if (swallow) {
        ctx.swallowed = true;
    }
    emitPending(ctx, XG_EVENT_GESTURE_BEGIN, g.id, dx, dy, scale, rotation,
                XG_GESTURE_STATE_BEGIN);
}

/// 认领顺序：优先级大者优先；同优先级先注册者优先（03 篇 §9.2）。
uint32_t buildClaimOrder(const std::vector<GestureEntry>& gestures, uint32_t* order) {
    const size_t n = gestures.size();
    for (size_t i = 0; i < n; ++i) {
        order[i] = static_cast<uint32_t>(i);
    }
    for (size_t i = 1; i < n; ++i) {
        const uint32_t cur = order[i];
        const int32_t curPrio = gestures[cur].desc.priority;
        size_t j = i;
        while (j > 0) {
            const uint32_t prev = order[j - 1];
            if (gestures[prev].desc.priority < curPrio) {
                order[j] = prev;
                j -= 1;
            } else {
                break;
            }
        }
        order[j] = cur;
    }
    return static_cast<uint32_t>(n);
}

/* ── 指针流驱动的识别 ────────────────────────────────────────────────────── */

/// 指针事件（DOWN/MOVE/UP/CANCEL）下的识别器状态推进。
void stepPointer(FeedContext& ctx, GestureEntry& g, const XgEvent& ev, uint32_t pointers) {
    const XgGestureKind kind = static_cast<XgGestureKind>(g.desc.kind);
    const bool isDown = (ev.type == XG_EVENT_POINTER_DOWN);
    const bool isUp = (ev.type == XG_EVENT_POINTER_UP);
    const bool isCancel = (ev.type == XG_EVENT_POINTER_CANCEL);

    if (isDown) {
        if (g.pressed) {
            /* 已在跟踪（多指按下）⇒ 保持原起点，只更新触点数 */
            g.curPointers = pointers;
            if (g.active) {
                ctx.swallowed = true;  /* 认领后同源指针事件继续被吞（03 篇 §9.1） */
            }
            return;
        }
        g.pressed = true;
        g.active = false;
        g.failed = false;
        g.gaveUp = false;
        g.state = XG_GESTURE_STATE_NONE;
        g.downX = ev.u.pointer.screenX;
        g.downY = ev.u.pointer.screenY;
        g.downStamp = ev.stamp;
        g.lastX = g.downX;
        g.lastY = g.downY;
        g.pointers = pointers;
        g.curPointers = pointers;
        if (pointerGate(g, pointers) == PointerGate::TooMany) {
            g.pressed = false;
            g.gaveUp = true;
        }
        return;
    }

    if (isUp || isCancel) {
        if (!g.pressed && !g.active) {
            return;
        }
        if (g.active) {
            g.state = (isCancel ? XG_GESTURE_STATE_CANCEL : XG_GESTURE_STATE_END);
            if (kind == XG_GESTURE_SCALE || kind == XG_GESTURE_ROTATE) {
                /* 触摸族手势在此收尾：认领悬空会永久阻塞其它识别器（认领不可撤销） */
                emitPending(ctx, (isCancel ? XG_EVENT_GESTURE_CANCEL : XG_EVENT_GESTURE_END), g.id,
                            0, 0, 1000, 0, g.state);
            } else {
                emitPending(ctx, (isCancel ? XG_EVENT_GESTURE_CANCEL : XG_EVENT_GESTURE_END), g.id,
                            static_cast<int32_t>(ev.u.pointer.screenX - g.lastX),
                            static_cast<int32_t>(ev.u.pointer.screenY - g.lastY), 1000, 0, g.state);
            }
        } else if (!isCancel && kind == XG_GESTURE_LONG_PRESS &&
                   elapsedUs(g, ev) >= static_cast<uint64_t>(gestureLongPressMs(g)) * 1000u &&
                   canClaim(ctx, g)) {
            /* 长按在抬起时才达标（层内无定时器 ⇒ 以抬起事件补认领） */
            claimGesture(ctx, g, static_cast<int32_t>(ev.u.pointer.screenX - g.downX),
                         static_cast<int32_t>(ev.u.pointer.screenY - g.downY), 1000, 0, false);
            g.state = XG_GESTURE_STATE_END;
            emitPending(ctx, XG_EVENT_GESTURE_END, g.id, 0, 0, 1000, 0, XG_GESTURE_STATE_END);
        } else if (g.pressed) {
            g.state = XG_GESTURE_STATE_NONE;
        }
        g.active = false;
        g.pressed = false;
        g.hasGeometry = false;
        return;
    }

    /* POINTER_MOVE */
    if (!g.pressed) {
        return;
    }

    /* 超时（03 篇 A.8：单次手势最长 10 s）⇒ 强制取消 */
    const uint64_t elapsed = elapsedUs(g, ev);
    if (elapsed > kMaxDurationUs) {
        if (g.active) {
            g.state = XG_GESTURE_STATE_CANCEL;
            emitPending(ctx, XG_EVENT_GESTURE_CANCEL, g.id, 0, 0, 1000, 0, g.state);
        }
        g.active = false;
        g.pressed = false;
        return;
    }

    /* 触点数门禁：超出上限 ⇒ 放弃本次手势（不吞事件、状态回 NONE） */
    const PointerGate gate = pointerGate(g, pointers);
    if (gate == PointerGate::TooMany) {
        g.pressed = false;
        g.active = false;
        g.gaveUp = true;
        g.state = XG_GESTURE_STATE_NONE;
        return;
    }
    if (gate == PointerGate::TooFew) {
        g.state = XG_GESTURE_STATE_NONE;
        return;
    }
    g.curPointers = pointers;

    const float dx = ev.u.pointer.screenX - g.downX;
    const float dy = ev.u.pointer.screenY - g.downY;
    const float dist = std::sqrt(dx * dx + dy * dy);

    /* 已认领 ⇒ 产 UPDATE（增量载荷）；同源指针事件继续被吞（03 篇 §9.1） */
    if (g.active) {
        g.state = XG_GESTURE_STATE_UPDATE;
        ctx.swallowed = true;
        emitPending(ctx, XG_EVENT_GESTURE_UPDATE, g.id,
                    static_cast<int32_t>(ev.u.pointer.screenX - g.lastX),
                    static_cast<int32_t>(ev.u.pointer.screenY - g.lastY), 1000, 0, g.state);
        g.lastX = ev.u.pointer.screenX;
        g.lastY = ev.u.pointer.screenY;
        return;
    }

    /* 未认领：按手势种类判定（缩放/旋转由触摸流驱动） */
    switch (kind) {
        case XG_GESTURE_LONG_PRESS: {
            if (dist > static_cast<float>(XG_GESTURE_SLOP)) {
                /* 位移已越 slop ⇒ 用户在拖动而非长按（认领作废） */
                g.pressed = false;
                g.state = XG_GESTURE_STATE_NONE;
                return;
            }
            const uint64_t needUs = static_cast<uint64_t>(gestureLongPressMs(g)) * 1000u;
            if (elapsed >= needUs && canClaim(ctx, g)) {
                claimGesture(ctx, g, static_cast<int32_t>(dx), static_cast<int32_t>(dy), 1000, 0,
                             true);
                g.lastX = ev.u.pointer.screenX;
                g.lastY = ev.u.pointer.screenY;
            }
            return;
        }
        case XG_GESTURE_SWIPE: {
            /* 失败条件（仅 REQUIRES_FAIL 下生效）：位移超阈 ⇒ 判失败，不再成功 */
            if ((g.desc.flags & XG_GESTURE_FLAG_REQUIRES_FAIL) != 0u &&
                dist > gestureSwipeMaxDistance(g)) {
                g.failed = true;
                g.pressed = false;
                g.state = XG_GESTURE_STATE_NONE;
                return;
            }
            if (dist < static_cast<float>(XG_GESTURE_SLOP)) {
                return;  /* 位移未越 slop：仍在跟踪 */
            }
            const float speed =
                (elapsed > 0u) ? (dist * 1000000.0f / static_cast<float>(elapsed)) : 0.0f;
            const float ax = std::fabs(dx);
            const float ay = std::fabs(dy);
            const float dominant = (ax > ay) ? ax : ay;
            const bool dirOk = (dist > 0.0f) && (dominant >= kSwipeAxisRatio * dist);
            const bool timeOk = (elapsed <= kSwipeMaxDurationUs);
            if (speed >= kSwipeMinSpeed && timeOk && dirOk && canClaim(ctx, g)) {
                claimGesture(ctx, g, static_cast<int32_t>(dx), static_cast<int32_t>(dy), 1000, 0,
                             true);
                g.lastX = ev.u.pointer.screenX;
                g.lastY = ev.u.pointer.screenY;
            }
            return;
        }
        case XG_GESTURE_DRAG:
        case XG_GESTURE_PAN: {
            /* 阈值口径：拖动 = 欧氏距离；面板平移 = 主轴距离 */
            const float ax = std::fabs(dx);
            const float ay = std::fabs(dy);
            const bool isPan = (kind == XG_GESTURE_PAN);
            const float metric = isPan ? ((ax > ay) ? ax : ay) : dist;
            const float threshold =
                isPan ? static_cast<float>(gesturePanThreshold(g)) : gestureSlopThreshold(g);
            if (metric >= threshold && canClaim(ctx, g)) {
                claimGesture(ctx, g, static_cast<int32_t>(dx), static_cast<int32_t>(dy), 1000, 0,
                             true);
                g.lastX = ev.u.pointer.screenX;
                g.lastY = ev.u.pointer.screenY;
            }
            return;
        }
        case XG_GESTURE_SCALE:
        case XG_GESTURE_ROTATE:
        case XG_GESTURE_NONE:
        default:
            return;  /* 缩放/旋转由触摸流驱动；NONE 不可注册 */
    }
}

/// 滚轮事件：取消尚未认领的长按（03 篇 §9.2「长按与滚动的区分」）。
void stepWheel(GestureEntry& g) {
    if (g.pressed && !g.active && g.desc.kind == XG_GESTURE_LONG_PRESS) {
        g.pressed = false;
        g.state = XG_GESTURE_STATE_NONE;
    }
}

/// 触摸事件下的识别器状态推进（缩放/旋转族；两点几何是刻度的唯一来源）。
void stepTouch(FeedContext& ctx, GestureEntry& g, const XgEvent& ev, uint32_t pointers) {
    const XgGestureKind kind = static_cast<XgGestureKind>(g.desc.kind);
    if (kind != XG_GESTURE_SCALE && kind != XG_GESTURE_ROTATE) {
        return;  /* 其它种类由指针流驱动 */
    }
    const bool isCancel = (ev.type == XG_EVENT_TOUCH_CANCEL);
    const bool isEnd = (ev.type == XG_EVENT_TOUCH_END) || isCancel;

    if (isEnd) {
        if (g.active) {
            g.state = (isCancel ? XG_GESTURE_STATE_CANCEL : XG_GESTURE_STATE_END);
            emitPending(ctx, (isCancel ? XG_EVENT_GESTURE_CANCEL : XG_EVENT_GESTURE_END), g.id, 0,
                        0, 1000, 0, g.state);
        } else {
            g.state = XG_GESTURE_STATE_NONE;
        }
        g.active = false;
        g.pressed = false;
        g.hasGeometry = false;
        return;
    }

    /* 触点数门禁 */
    const PointerGate gate = pointerGate(g, pointers);
    if (gate == PointerGate::TooMany) {
        g.pressed = false;
        g.active = false;
        g.gaveUp = true;
        g.hasGeometry = false;
        g.state = XG_GESTURE_STATE_NONE;
        return;
    }
    if (gate == PointerGate::TooFew) {
        g.pressed = false;
        g.hasGeometry = false;
        g.state = XG_GESTURE_STATE_NONE;
        return;
    }

    const TwoPointGeom geom = twoPointGeometry(ev.u.touch);
    if (!geom.valid) {
        return;  /* 活跃点不足两点：几何不可用 */
    }

    if (!g.hasGeometry) {
        /* 首次建立几何基准（此时尚不认领） */
        g.hasGeometry = true;
        g.pressed = true;
        g.prevDist = geom.dist;
        g.prevAngle = geom.angleRad;
        g.lastX = geom.primaryX;
        g.lastY = geom.primaryY;
        return;
    }

    const float scaleRatio = (g.prevDist > 0.0f) ? (geom.dist / g.prevDist) : 1.0f;
    const float angleDelta = normalizeAngleRad(geom.angleRad - g.prevAngle);
    const float tdx = geom.primaryX - g.lastX;
    const float tdy = geom.primaryY - g.lastY;
    g.prevDist = geom.dist;
    g.prevAngle = geom.angleRad;
    g.lastX = geom.primaryX;
    g.lastY = geom.primaryY;

    int32_t scaleDelta = static_cast<int32_t>(std::lround(scaleRatio * 1000.0f));
    if (scaleDelta < kScaleMinPerMille) {
        scaleDelta = kScaleMinPerMille;
    }
    if (scaleDelta > xgui::input::kScaleClamp) {
        scaleDelta = xgui::input::kScaleClamp;
    }
    const int32_t rotDelta = static_cast<int32_t>(std::lround(angleDelta * kRadToCentideg));
    const int32_t outScale = (kind == XG_GESTURE_SCALE) ? scaleDelta : 1000;
    const int32_t outRot = (kind == XG_GESTURE_ROTATE) ? rotDelta : 0;

    if (!g.active) {
        const bool scaleMoved =
            (kind == XG_GESTURE_SCALE) && (absI32(scaleDelta - 1000) >= kScaleClaimPerMille);
        const bool rotMoved =
            (kind == XG_GESTURE_ROTATE) && (absI32(rotDelta) >= kRotationClaimCentideg);
        if (!(scaleMoved || rotMoved)) {
            return;
        }
        if (!canClaim(ctx, g)) {
            return;
        }
        claimGesture(ctx, g, static_cast<int32_t>(tdx), static_cast<int32_t>(tdy), outScale, outRot,
                     false);
        return;
    }

    g.state = XG_GESTURE_STATE_UPDATE;
    emitPending(ctx, XG_EVENT_GESTURE_UPDATE, g.id, static_cast<int32_t>(tdx),
                static_cast<int32_t>(tdy), outScale, outRot, g.state);
}

}  // namespace

XgStatus XgGesture_Register(const XgGestureRecognizerDesc* desc) {
    if (desc == nullptr) {
        return XG_BAD_PARAM;
    }
    if (desc->structSize != static_cast<int32_t>(sizeof(XgGestureRecognizerDesc))) {
        return XG_BAD_PARAM;
    }
    if (desc->reserved != 0) {
        return XG_BAD_PARAM;  /* 保留字段必须为 0 */
    }
    if (desc->kind < XG_GESTURE_DRAG || desc->kind > XG_GESTURE_PAN) {
        return XG_RANGE;
    }
    if (desc->threshold < 0) {
        return XG_RANGE;
    }
    if (desc->maxPointers != 0u && desc->minPointers > desc->maxPointers) {
        return XG_RANGE;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (st.gestures.size() >= xgui::input::kMaxGestureCount) {
        return XG_OVERFLOW;
    }
    GestureEntry entry;
    entry.id = st.nextGestureId;
    st.nextGestureId += 1u;
    entry.desc = *desc;
    entry.state = XG_GESTURE_STATE_NONE;
    st.gestures.push_back(entry);
    st.lastGestureId = entry.id;
    return XG_OK;
}

XgStatus XgGesture_AskId(uint32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (st.lastGestureId == 0u) {
        return XG_NOT_FOUND;
    }
    *out = st.lastGestureId;
    return XG_OK;
}

XgStatus XgGesture_Unregister(uint32_t gestureId) {
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    for (size_t i = 0; i < st.gestures.size(); ++i) {
        if (st.gestures[i].id == gestureId) {
            st.gestures.erase(st.gestures.begin() + static_cast<ptrdiff_t>(i));
            return XG_OK;
        }
    }
    return XG_NOT_FOUND;
}

XgStatus XgGesture_AskState(uint32_t gestureId, uint8_t* state) {
    if (state == nullptr) {
        return XG_BAD_PARAM;
    }
    InputState& st = xgui::input::inputState();
    std::lock_guard<std::mutex> lock(st.mutex);
    for (const GestureEntry& g : st.gestures) {
        if (g.id == gestureId) {
            *state = g.state;
            return XG_OK;
        }
    }
    return XG_NOT_FOUND;
}

namespace xgui {
namespace input {

bool feedGesture(const XgEvent& ev) {
    const bool isPointer = (ev.type == XG_EVENT_POINTER_DOWN) ||
                           (ev.type == XG_EVENT_POINTER_MOVE) ||
                           (ev.type == XG_EVENT_POINTER_UP) ||
                           (ev.type == XG_EVENT_POINTER_CANCEL);
    const bool isWheel = (ev.type == XG_EVENT_POINTER_WHEEL);
    const bool isTouch = (ev.type == XG_EVENT_TOUCH_BEGIN) ||
                         (ev.type == XG_EVENT_TOUCH_UPDATE) ||
                         (ev.type == XG_EVENT_TOUCH_END) ||
                         (ev.type == XG_EVENT_TOUCH_CANCEL);
    if (!isPointer && !isWheel && !isTouch) {
        return false;
    }

    FeedContext ctx;

    {
        InputState& st = inputState();
        std::lock_guard<std::mutex> lock(st.mutex);

        /* 认领在握（已认领的识别器未结束前，其它识别器不得再认领） */
        for (const GestureEntry& g : st.gestures) {
            if (!g.active) {
                continue;
            }
            ctx.claimHeld = true;
            if ((g.desc.flags & XG_GESTURE_FLAG_EXCLUSIVE) != 0u) {
                ctx.exclusiveHeld = true;
            }
        }

        /* 认领顺序：优先级大者优先；同优先级先注册者优先 */
        ctx.orderCount = buildClaimOrder(st.gestures, ctx.order);
        const uint32_t pointers =
            isTouch ? liveTouchCount(st.touch, ev) : livePointerCount(st);

        for (uint32_t i = 0u; i < ctx.orderCount; ++i) {
            GestureEntry& g = st.gestures[ctx.order[i]];
            if (isTouch) {
                stepTouch(ctx, g, ev, pointers);
            } else if (isWheel) {
                stepWheel(g);
            } else {
                stepPointer(ctx, g, ev, pointers);
            }
        }
        if (ctx.dropped) {
            st.stats.rejectedCount += 1;
        }
    }

    /* 锁外投递手势事件（避免在持锁路径上回调上层） */
    for (int32_t i = 0; i < ctx.pendingCount; ++i) {
        XgEvent gev;
        if (XgEvent_Init(&gev, ctx.pending[i].type, ev.target) != XG_OK) {
            continue;
        }
        gev.u.gesture.gestureId = ctx.pending[i].gestureId;
        gev.u.gesture.scale = ctx.pending[i].scale;
        gev.u.gesture.rotation = ctx.pending[i].rotation;
        gev.u.gesture.translationX = ctx.pending[i].dx;
        gev.u.gesture.translationY = ctx.pending[i].dy;
        gev.u.gesture.state = ctx.pending[i].state;
        gev.origin = ev.origin;
        (void)postEvent(ev.target, &gev, XG_POST_DEFAULT);
    }
    return ctx.swallowed;
}

}  // namespace input
}  // namespace xgui
