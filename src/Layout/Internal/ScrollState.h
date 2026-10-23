/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ScrollState.h
 *  模块:   layout（L6 布局） / internal（滚动状态表内部数据模型）
 *  职责:   滚动容器的状态结构、状态表与"一次持锁内操作"的内部工具
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1），
 *      只在本层（Layout）内可见。
 *      **为什么状态按句柄索引**：本层在控件层**之下**，看不到控件对象表 ⇒
 *      滚动状态由本层自己按句柄索引存放。容器销毁时由控件层调用公共入口
 *      `XgScroll_Release()` 清理（跨层只能走**公共头**——Internal 私有头
 *      本层外不可见，depscan 会判红）。
 *
 *      **静态全局可变状态是工程纪律所禁**——Core 的对象表是唯一已登记例外；
 *      本表同属"按句柄索引的对象状态"一类（与 L7 的控件表同构），故按同一
 *      例外登记（23 篇台账 R007）。用**函数内 static** 而非全局变量，是为了
 *      保证初始化顺序安全（避免静态初始化顺序 fiasco）。
 *
 *      **一次加锁做完整件事**：查找/创建条目与读写状态必须在**同一次持锁**内
 *      完成——若分两次取锁，第二次解引用的是第一次拿到的指针，而中间映射可能
 *      重哈希 ⇒ **悬空指针**。
 *------------------------------------------------------------------------------
 *  依赖:   core/handle、core/thread、layout/scroll（仅允许向下依赖）
 *  导出:   无（内部数据模型；实现见 src/Layout/Scroll.cpp）
 *  不变量: offset ∈ [min, max]；min <= max；owner 线程恒为首次设置它的线程
 *  线程:   状态表本身用互斥保护；每个条目的读写限其 owner 线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 滚动容器真实实现：清偿台账 A-042 的第一步）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_LAYOUT_INTERNAL_SCROLLSTATE_H
#define XGUI_LAYOUT_INTERNAL_SCROLLSTATE_H

#include <stdint.h>

#include <mutex>
#include <unordered_map>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Layout/Scroll.h"

namespace xgui {
namespace layout {

/// 单轴的滚动状态。
struct AxisState {
    float min = 0.0f;     ///< 最小偏移（逻辑像素）
    float max = 0.0f;     ///< 最大偏移（逻辑像素）
    float offset = 0.0f;  ///< 当前偏移（恒 ∈ [min, max]）
};

/// 一个滚动容器的状态。
struct ScrollState {
    AxisState       axis[2] = {AxisState(), AxisState()}; ///< H / V 两轴
    int32_t         overscan = 2;                          ///< 虚拟化窗口余量
    XgScrollStrategy strategy = XG_SCROLL_STRATEGY_FIXED;  ///< 估算策略
    XgScrollAnchor  anchor = {-1, 0.0f};                   ///< 当前锚点
    float           anchorMax = 0.0f;                      ///< 记录锚点时的最大偏移
    XgThreadId      owner = 0u;                             ///< 拥有线程（thread-affine）
};

/// 滚动状态表（进程级；互斥保护）。
struct ScrollRegistry {
    std::mutex                                mutex;
    std::unordered_map<XgHandle, ScrollState> states;
};

/// 状态表单例（函数内 static ⇒ 初始化顺序安全）。
inline ScrollRegistry& scrollRegistry() {
    static ScrollRegistry reg;
    return reg;
}

/// 轴 → 下标。
inline int scrollAxisIndex(XgScrollAxis axis) {
    return (axis == XG_SCROLL_AXIS_V) ? 1 : 0;
}

/// 夹到 [lo, hi]。
inline float scrollClamp(float v, float lo, float hi) {
    if (v < lo) { return lo; }
    if (v > hi) { return hi; }
    return v;
}

/// 在**一次持锁**内取出句柄的状态并执行操作。
///
/// @param[in] create 为真时**不存在则创建**（并把拥有线程记为当前线程）。
/// @param[in] fn    对状态的读写操作（在锁内执行）。
template <typename Fn>
XgStatus withScrollState(XgHandle scroll, XgScrollAxis axis, bool create, Fn fn) {
    if (XgHandle_IsNull(scroll) || (axis != XG_SCROLL_AXIS_H && axis != XG_SCROLL_AXIS_V)) {
        return XG_BAD_PARAM;
    }
    ScrollRegistry& reg = scrollRegistry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(scroll);
    if (it == reg.states.end()) {
        if (!create) {
            return XG_BAD_PARAM;  /* 该句柄不是滚动容器 */
        }
        ScrollState fresh;
        fresh.owner = XgThread_Current();
        it = reg.states.emplace(scroll, fresh).first;
    }
    ScrollState& state = it->second;
    if (state.owner != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    return fn(state);
}

}  // namespace layout
}  // namespace xgui

#endif /* XGUI_LAYOUT_INTERNAL_SCROLLSTATE_H */
