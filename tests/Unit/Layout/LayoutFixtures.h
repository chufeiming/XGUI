/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   LayoutFixtures.h
 *  模块:   tests（单元测试） / layout（L6 布局层）
 *  职责:   L6 布局层单元测试的共享夹具（假控件句柄分配与约束构造助手）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **假控件句柄用独立分区号**：L6 布局对象占分区 2、L7 控件占分区 1 ⇒ 测试
 *      用分区 30 造句柄，任何"把布局句柄当控件句柄传"的误用都会被分区检查拦下，
 *      而不是安静地指向别的对象。
 *
 *      **句柄全局唯一**：L6 的状态按句柄索引存放 ⇒ 若两个用例共用句柄就会互相
 *      污染（这是"测试偶发失败"的经典来源）。故分配器单调递增，永不复用。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、core/handle（仅公共头）
 *  导出:   无（测试夹具）
 *  不变量: fakeWidget() 返回的句柄两两不同；分区号恒为 30
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L6 布局层真实实现：清偿台账 A-042 的主体）
 *============================================================================*/
#ifndef XGUI_TESTS_UNIT_LAYOUT_LAYOUTFIXTURES_H
#define XGUI_TESTS_UNIT_LAYOUT_LAYOUTFIXTURES_H

#include <stdint.h>

#include <string.h>

#include "Framework/NoSanitizeEnum.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Layout/Constraint.h"

namespace xguitest {

/// 假控件句柄的分区号（与 L6 布局分区 2、L7 控件分区 1 区分）。
constexpr uint32_t kFakeWidgetPartition = 30u;

/// 造一个**枚举范围外**的取值（绕过编译期的枚举范围检查）。
///
/// @param[in] raw 目标原始值。
/// @return 对应枚举的越界取值。
/// @note 直接写 `static_cast<XgLayoutKind>(99)` 会被 -Wconversion 判红（"转换
///       结果未指定，因为 99 在枚举范围外"）。而测试要验证的恰恰是"收到范围外
///       的取值必须被拒"⇒ 必须能造出这样的值。枚举的底层类型是 int（4 字节，
///       与 int32_t 一致），故按位拷贝是良定义的。
/// ⚠ **必须整体 no_sanitize("undefined")**：越界枚举值按 C++ 标准就是 UB，UBSan
///   的 enum 检查会报"load of value 42, which is not a valid value for type"——
///   而本用例要验证的恰恰是"收到范围外的取值必须被拒"⇒ 这个 UB 是**被测行为
///   本身**，不是缺陷。故把产生与传递该值的代码整体排除出 UBSan（先例：
///   `tests/Unit/Widget/TestScroll.cpp` 的同名辅助函数同款写法）。
template <typename Enum>
XGUI_TEST_NO_SANITIZE_ENUM Enum outOfRangeEnum(int32_t raw) {
    Enum value = static_cast<Enum>(0);
    memcpy(&value, &raw, sizeof(value));
    return value;
}

/// 分配一个**互不相同**的假控件句柄（槽位单调递增，永不复用）。
inline XgHandle fakeWidget() {
    static uint32_t slot = 0u;
    slot += 1u;
    return XgHandle_Make(slot, static_cast<uint8_t>(1), kFakeWidgetPartition);
}

/// 构造一条"参照父容器"的等式约束（`from` 即该容器的子控件）。
///
/// @param[in] from    子控件句柄。
/// @param[in] axis    作用轴。
/// @param[in] edge    子控件的边。
/// @param[in] kind    关系类型。
/// @param[in] delta   偏移（ADD 关系用）。
/// @param[in] strength 强度（1 = 硬约束）。
/// @param[in] flags   行为标志。
/// @return 约束描述。
inline XgConstraint parentConstraint(XgHandle from, XgAxis axis, XgEdge edge,
                                     XgConstraintKind kind, float delta,
                                     float strength, uint32_t flags) {
    XgConstraint c;
    c.from = from;
    c.axis = axis;
    c.fromEdge = edge;
    c.to = XG_HANDLE_NULL;
    c.toEdge = XG_EDGE_START;
    c.kind = kind;
    c.delta = delta;
    c.ratio = 0.0f;
    c.strength = strength;
    c.flags = flags;
    return c;
}

/// 构造一条"参照兄弟"的等式约束。
inline XgConstraint siblingConstraint(XgHandle from, XgHandle to, XgAxis axis,
                                      XgEdge fromEdge, XgEdge toEdge,
                                      XgConstraintKind kind, float delta,
                                      float strength, uint32_t flags) {
    XgConstraint c;
    c.from = from;
    c.axis = axis;
    c.fromEdge = fromEdge;
    c.to = to;
    c.toEdge = toEdge;
    c.kind = kind;
    c.delta = delta;
    c.ratio = 0.0f;
    c.strength = strength;
    c.flags = flags;
    return c;
}

}  // namespace xguitest

#endif /* XGUI_TESTS_UNIT_LAYOUT_LAYOUTFIXTURES_H */
