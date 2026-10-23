/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   LayoutStore.h
 *  模块:   layout（L6 布局） / internal（布局对象表与控件侧状态表）
 *  职责:   L6 自持的布局对象表、控件侧节点表与"一次持锁内操作"的内部工具
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **L6 自持对象表，而不是复用 L0 的对象表**（与 L7 同因）：L0 的 Store 是
 *      Core 私有头（`Core/Internal/Store.h`），而门禁 G4（depscan）明文规定
 *      "Internal 私有头只在本层内可见"——L6 无法引用它；L0 也没有公开的
 *      "创建对象"入口。故 L6 维护**自己的槽位表**，句柄位布局仍遵
 *      `XgHandle_Make`（partition|slot|gen），世代号语义与 L0 一致。
 *      **分区号取 2**：L0 对象表占 0、L7 控件表占 1 ⇒ L6 取 2。分区号互不相同
 *      才能让"把控件句柄当布局句柄传"的误用在解引用路径即被拦下，而不是安静地
 *      指向另一个对象。
 *
 *      **控件侧状态按句柄索引**：本层在控件层**之下**，看不到控件对象表 ⇒ 控件的
 *      约束图、绑定关系、几何与度量缓存由本层自己按句柄存放（与滚动状态同模式）。
 *      **静态全局可变状态是工程纪律所禁**——本表同属"按句柄索引的对象状态"一类
 *      例外（与滚动状态表同构），故按同一例外登记。用**函数内 static** 而非全局
 *      变量，是为了保证初始化顺序安全（避免静态初始化顺序 fiasco）。
 *
 *      **一次加锁做完整件事**：查找/创建条目与读写状态必须在**同一次持锁**内完成
 *      ——若分两次取锁，第二次解引用的是第一次拿到的指针，而中间映射可能重哈希
 *      ⇒ **悬空指针**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、draw/rect、layout/anchor、
 *          layout/constraint、layout/flex、layout/grid、layout/layout、
 *          layout/layoutmgr、layout/stack（仅允许向下或同层依赖）
 *  导出:   无（内部数据模型；实现见 src/Layout 下的实现文件）
 *  不变量: 活布局对象的 (slot, gen) 与槽位表一致；每个条目的 owner 线程恒为
 *          首次创建它的线程；控件节点的 boundLayout 若非空则该布局对象必然存在
 *  线程:   表本身用互斥保护；每个条目的读写限其 owner 线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *      2026-10-22  rev2  布局对象追加 trace 字段（最近一次求解的传播轨迹快照；
 *                       公共头 XgLayout_AskTrace 的读回源）
 *      2026-10-23  rev3  布局对象追加三项批次 5 的定位属性：逻辑方向
 *                       （B5-2）、锚定规格表（B5-1）、绝对定位表（B5-3）
 *      2026-10-23  rev4  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_LAYOUT_INTERNAL_LAYOUTSTORE_H
#define XGUI_LAYOUT_INTERNAL_LAYOUTSTORE_H

#include <stdint.h>

#include <mutex>
#include <unordered_map>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Layout/Anchor.h"
#include "XGUI/Layout/Constraint.h"
#include "XGUI/Layout/Flex.h"
#include "XGUI/Layout/Grid.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Layout/Stack.h"

namespace xgui {
namespace layout {

/// L6 自持对象表的分区号（L0 对象表 = 0，L7 控件表 = 1 ⇒ L6 = 2）。
constexpr uint32_t kLayoutPartition = 2u;

/// Stack 对齐的组合编码（Stack.h 的 align 是裸 int32，无枚举 ⇒ 本层定义）。
/// 低 4 位 = 水平对齐，高 4 位 = 垂直对齐；每组取值：
/// 0 = 起始边、1 = 居中、2 = 终止边、3 = 拉伸填满。
constexpr int32_t kStackAlignVShift   = 4;
constexpr int32_t kStackAlignStart    = 0;
constexpr int32_t kStackAlignCenter   = 1;
constexpr int32_t kStackAlignEnd      = 2;
constexpr int32_t kStackAlignStretch  = 3;
/// 默认对齐：四边钉到容器（完全叠放，见 Stack.h 的 @note）。
constexpr int32_t kStackAlignDefault =
    kStackAlignStretch | (kStackAlignStretch << kStackAlignVShift);

/// 取 Stack 对齐的某一轴分量。
inline int32_t stackAlignPart(int32_t align, int32_t shift) {
    return (align >> shift) & 0x0F;
}

/// 一个子项在管理器上的登记项（Flex / Grid 共用同一张表）。
struct ChildEntry {
    XgHandle   child = XG_HANDLE_NULL;          ///< 子控件句柄
    XgFlexItem flex = {0.0f, 1.0f, 0.0f, 0, XG_FLEX_ALIGN_AUTO};  ///< Flex 属性
    XgGridSpan span = {0, 0, 1, 1};             ///< Grid 占位
};

/// 度量缓存条目（键 = 控件 + 可用宽高 + 模式 + 度量版本号，见 08 篇 §6.1）。
struct MeasureCacheEntry {
    XgHandle       widget = XG_HANDLE_NULL;
    float          availWidth = 0.0f;
    float          availHeight = 0.0f;
    XgMeasureMode  mode = XG_MEASURE_PREFERRED;
    uint64_t       version = 0u;
    XgMeasureResult result = {0.0f, 0.0f, -1.0f};
};

/// 布局管理器对象（L6 自持对象表的一项）。
struct LayoutObject {
    XgHandle     handle = XG_HANDLE_NULL;      ///< 本对象句柄
    XgLayoutKind kind = XG_LAYOUT_KIND_STACK;  ///< 管理器种类
    XgThreadId   owner = 0u;                   ///< 亲和线程（thread-affine）
    XgHandle     boundWidget = XG_HANDLE_NULL; ///< 绑定的控件（SetLayout）

    /* Flex 属性 */
    XgFlexDirection direction = XG_FLEX_ROW;
    XgFlexWrap    wrap = XG_FLEX_WRAP_NONE;
    XgFlexJustify justify = XG_FLEX_JUSTIFY_START;
    XgFlexAlign   align = XG_FLEX_ALIGN_AUTO;
    float         gap = 0.0f;

    /* Grid 属性 */
    int32_t columnCount = 0;
    int32_t rowCount = 0;
    float   gapX = 0.0f;
    float   gapY = 0.0f;
    std::vector<XgGridTrack> columnTracks;  ///< 列轨道（长度 = columnCount）
    std::vector<XgGridTrack> rowTracks;     ///< 行轨道（长度 = rowCount）

    /* Stack 属性 */
    int32_t stackAlign = kStackAlignDefault;
    int32_t stackCurrent = -1;  ///< 当前页索引（-1 = 无当前页）

    /* 逻辑方向（B5-2）：**只影响水平轴**的"逻辑边"解释（08 篇 §8）。
     * 默认 LTR ⇒ 既有行为逐位不变；切成 RTL 后 START=右、END=左。 */
    XgLayoutDirection layoutDirection = XG_LAYOUT_DIRECTION_LTR;

    /* 锚定规格表（B5-1）：子控件句柄 → 锚定规格。**锚定是约束图的一种形状**
     * （08 篇 §4.1）：求解时展开成两条约束边，与 Flex/Grid 同源。 */
    std::unordered_map<XgHandle, XgAnchorItem> anchorItems;

    /* 绝对定位表（B5-3）：子控件句柄 → 矩形（**父容器坐标系**）。
     * 绝对定位的子项不参与流式排列，但**仍是该布局的子项**。 */
    std::unordered_map<XgHandle, XgRectF> absoluteItems;

    /* 子项登记（登记顺序即排列顺序） */
    std::vector<ChildEntry> children;

    /* 度量缓存与统计 */
    std::vector<MeasureCacheEntry> measureCache;
    XgLayoutStats stats = {};
    /* 最近一次求解的传播轨迹（**单次**快照，每次 Solve 开始时清零重计）。 */
    XgLayoutTrace trace = {};
};

/// 控件在 L6 侧的节点状态（按句柄索引；L6 看不到 L7 的控件对象表）。
struct WidgetNode {
    XgHandle   handle = XG_HANDLE_NULL;
    XgThreadId owner = 0u;                          ///< 亲和线程
    XgLayout   boundLayout = XG_HANDLE_NULL;        ///< 绑定的布局管理器
    std::vector<XgConstraint> constraints;          ///< 作为**容器**时的约束图
    XgMeasureResult measured = {0.0f, 0.0f, -1.0f}; ///< 最近一次度量结果
    bool       hasMeasured = false;                 ///< measured 是否有效
    XgRectF    bounds = {{0.0f, 0.0f}, {0.0f, 0.0f}}; ///< 最近一次布置矩形
    bool       hasArranged = false;                 ///< 是否**已被布置过**（几何可回读）
    bool       dirty = true;                        ///< 几何失效标记
    uint64_t   measureVersion = 1u;                 ///< 度量版本号（失效时递增）
};

/// L6 的句柄表（布局对象 + 控件侧节点）。
struct LayoutRegistry {
    std::mutex                                  mutex;
    std::unordered_map<XgHandle, LayoutObject> layouts;
    std::unordered_map<XgHandle, WidgetNode>   widgets;
    std::vector<uint32_t>                       freeSlots;  ///< 空闲槽位（后进先出）
    std::vector<uint32_t>                       slotGen;    ///< 每槽位的世代号
    uint32_t                                    nextSlot = 0u;
};

/// 句柄表单例（函数内 static ⇒ 初始化顺序安全）。
inline LayoutRegistry& layoutRegistry() {
    static LayoutRegistry reg;
    return reg;
}

/// 布局句柄是否属于本层分区（不是 ⇒ 一定是误用，不是"悬空"）。
inline bool isLayoutHandle(XgHandle h) {
    return !XgHandle_IsNull(h) && XgHandle_AskPartition(h) == kLayoutPartition;
}

/// 在**一次持锁**内对句柄表执行复合操作。
///
/// 复合操作（度量 / 布置 / 求解）需要**同时**访问布局对象表与控件节点表 ⇒ 必须
/// 一次持锁完成：若分两次取锁，第二次解引用的是第一次拿到的指针，而中间映射
/// 可能重哈希 ⇒ 悬空指针。
///
/// @param[in] fn 回调，收到句柄表引用（**表已加锁**，回调内不得再次加锁）。
template <typename Fn>
XgStatus withRegistry(Fn fn) {
    LayoutRegistry& reg = layoutRegistry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    return fn(reg);
}

/// 在**已持锁**的前提下取出布局对象（不取锁）。
///
/// @param[in]  reg    句柄表（调用方持锁；非 const 是因为对象可能被改写）。
/// @param[in]  layout 布局句柄.
/// @param[out] out    布局对象指针（失败时不写）。
/// @return XG_OK 成功；XG_BAD_PARAM 句柄非法（非本层分区）；XG_STALE_HANDLE
///         句柄悬空；XG_WRONG_THREAD 亲和线程不符。
inline XgStatus lookupLayoutLocked(LayoutRegistry& reg, XgLayout layout,
                                   LayoutObject** out) {
    if (!isLayoutHandle(layout)) {
        return XG_BAD_PARAM;
    }
    auto it = reg.layouts.find(layout);
    if (it == reg.layouts.end()) {
        return XG_STALE_HANDLE;  /* 句柄悬空（从未创建或已被回收） */
    }
    LayoutObject& obj = it->second;
    if (obj.owner != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    *out = &obj;
    return XG_OK;
}

/// 在**已持锁**的前提下取出控件节点（可按需创建；不取锁）。
///
/// @param[in]  reg    句柄表（调用方持锁；非 const 是因为节点可能被创建）。
/// @param[in]  widget 控件句柄。
/// @param[in]  create 为真时**不存在则创建**（拥有线程记为当前线程）。
/// @param[out] out    节点指针（失败时不写）。
inline XgStatus lookupWidgetLocked(LayoutRegistry& reg, XgHandle widget,
                                   bool create, WidgetNode** out) {
    if (XgHandle_IsNull(widget)) {
        return XG_BAD_PARAM;
    }
    auto it = reg.widgets.find(widget);
    if (it == reg.widgets.end()) {
        if (!create) {
            return XG_BAD_PARAM;  /* 该控件在本层尚无状态 */
        }
        WidgetNode fresh;
        fresh.handle = widget;
        fresh.owner = XgThread_Current();
        it = reg.widgets.emplace(widget, fresh).first;
    }
    WidgetNode& node = it->second;
    if (node.owner != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    *out = &node;
    return XG_OK;
}

/// 取容器的子控件顺序：管理器登记优先，其后是约束图登记（去重保序）。
///
/// @param[in]  reg       句柄表（调用方持锁）。
/// @param[in]  container 容器控件句柄。
/// @param[out] out       子控件句柄序列（追加）。
/// @note 约束图口径：`to == XG_HANDLE_NULL` 的约束表示"参照父容器"，其 `from`
///       即该容器的子控件。
inline void collectChildren(const LayoutRegistry& reg, XgHandle container,
                            std::vector<XgHandle>& out) {
    auto nodeIt = reg.widgets.find(container);
    if (nodeIt == reg.widgets.end()) {
        return;
    }
    const WidgetNode& node = nodeIt->second;
    if (!XgHandle_IsNull(node.boundLayout)) {
        auto objIt = reg.layouts.find(node.boundLayout);
        if (objIt != reg.layouts.end()) {
            for (const ChildEntry& entry : objIt->second.children) {
                bool seen = false;
                for (XgHandle known : out) {
                    if (known == entry.child) {
                        seen = true;
                        break;
                    }
                }
                if (!seen) {
                    out.push_back(entry.child);
                }
            }
        }
    }
    for (const XgConstraint& c : node.constraints) {
        if (!XgHandle_IsNull(c.to)) {
            continue;  /* 非父参照 ⇒ 不是"父子关系" */
        }
        bool seen = false;
        for (XgHandle known : out) {
            if (known == c.from) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            out.push_back(c.from);
        }
    }
}

/// 取布局管理器的子项序列：管理器登记优先，其后是绑定容器的约束图登记。
///
/// @param[in]  reg 句柄表（调用方持锁）。
/// @param[in]  obj 布局管理器对象。
/// @param[out] out 子控件句柄序列（追加）。
/// @note 与 collectChildren 的差别：本函数以**管理器**为口径（管理器未绑定
///       控件时仍有已登记的子项）；collectChildren 以**容器**为口径。
inline void collectManagerChildren(const LayoutRegistry& reg, const LayoutObject& obj,
                                   std::vector<XgHandle>& out) {
    for (const ChildEntry& entry : obj.children) {
        bool seen = false;
        for (XgHandle known : out) {
            if (known == entry.child) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            out.push_back(entry.child);
        }
    }
    if (XgHandle_IsNull(obj.boundWidget)) {
        return;
    }
    auto nodeIt = reg.widgets.find(obj.boundWidget);
    if (nodeIt == reg.widgets.end()) {
        return;
    }
    for (const XgConstraint& c : nodeIt->second.constraints) {
        if (!XgHandle_IsNull(c.to)) {
            continue;  /* 非父参照 ⇒ 不是"父子关系" */
        }
        bool seen = false;
        for (XgHandle known : out) {
            if (known == c.from) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            out.push_back(c.from);
        }
    }
}

/// 取控件的父容器（约束图登记优先，其次管理器登记；无父则 XG_HANDLE_NULL）。
inline XgHandle findParent(const LayoutRegistry& reg, XgHandle widget) {
    for (const auto& entry : reg.widgets) {
        const WidgetNode& node = entry.second;
        for (const XgConstraint& c : node.constraints) {
            if (XgHandle_IsNull(c.to) && c.from == widget) {
                return node.handle;
            }
        }
        if (!XgHandle_IsNull(node.boundLayout)) {
            auto objIt = reg.layouts.find(node.boundLayout);
            if (objIt != reg.layouts.end()) {
                for (const ChildEntry& child : objIt->second.children) {
                    if (child.child == widget) {
                        return node.handle;
                    }
                }
            }
        }
    }
    return XG_HANDLE_NULL;
}

/// 判断某控件是否为该布局管理器**管辖的子项**。
///
/// @param[in] reg   句柄表（调用方持锁）。
/// @param[in] obj   布局管理器对象。
/// @param[in] child 待判定的控件句柄。
/// @return true 表示是该布局的子项。
/// @note 两个来源都算：① 管理器登记的子项（Flex 的 SetItem / Grid 的 Attach）；
///       ② 绑定容器的**约束图**里登记的子项（`to == 父容器` 的约束，其 `from`
///       即子项——Stack 的子项只有这个来源）。
inline bool isChildOfLayout(const LayoutRegistry& reg, const LayoutObject& obj,
                             XgHandle child) {
    if (XgHandle_IsNull(child)) {
        return false;
    }
    for (const ChildEntry& entry : obj.children) {
        if (entry.child == child) {
            return true;
        }
    }
    if (XgHandle_IsNull(obj.boundWidget)) {
        return false;
    }
    auto nodeIt = reg.widgets.find(obj.boundWidget);
    if (nodeIt == reg.widgets.end()) {
        return false;
    }
    for (const XgConstraint& c : nodeIt->second.constraints) {
        if (XgHandle_IsNull(c.to) && c.from == child) {
            return true;
        }
    }
    return false;
}

/// 布局管理器是否可承载 Flex 属性（FLEX / BOX_H / BOX_V 共用 Flex 语义）。
inline bool isFlexKind(XgLayoutKind kind) {
    return kind == XG_LAYOUT_KIND_FLEX || kind == XG_LAYOUT_KIND_BOX_H
        || kind == XG_LAYOUT_KIND_BOX_V;
}

/// 取控件绑定的布局管理器（未绑定或已失效 ⇒ nullptr）。
///
/// @param[in] reg  句柄表（调用方持锁）。
/// @param[in] node 控件节点。
/// @return 绑定的管理器指针（nullptr = 无）。
inline const LayoutObject* boundLayoutOf(const LayoutRegistry& reg, const WidgetNode& node) {
    if (XgHandle_IsNull(node.boundLayout)) {
        return nullptr;
    }
    auto it = reg.layouts.find(node.boundLayout);
    if (it == reg.layouts.end()) {
        return nullptr;
    }
    return &it->second;
}

/// 该子项是否被设为**绝对定位**（B5-3）。
inline bool isAbsoluteChild(const LayoutObject& obj, XgHandle child) {
    return obj.absoluteItems.find(child) != obj.absoluteItems.end();
}

/// 取子项的绝对定位矩形（未设置 ⇒ false，出参不写）。
inline bool absoluteRectOf(const LayoutObject& obj, XgHandle child, XgRectF* out) {
    auto it = obj.absoluteItems.find(child);
    if (it == obj.absoluteItems.end()) {
        return false;
    }
    if (out != nullptr) {
        *out = it->second;
    }
    return true;
}

/// 布局是否处于 RTL（水平轴的逻辑边翻转：START=右、END=左）。
inline bool isRtlLayout(const LayoutObject& obj) {
    return obj.layoutDirection == XG_LAYOUT_DIRECTION_RTL;
}

}  // namespace layout
}  // namespace xgui

#endif /* XGUI_LAYOUT_INTERNAL_LAYOUTSTORE_H */
