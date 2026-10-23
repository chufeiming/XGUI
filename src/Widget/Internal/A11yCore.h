/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   A11yCore.h
 *  模块:   widget（L7 控件与样式） / internal（无障碍核心内部接口）
 *  职责:   控件种类 → 默认可访问角色的映射，以及创建时的自动注册入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1），
 *      只在本层（Widget）内可见——门禁 depscan 会把跨层引用判红。
 *      **为什么需要"按种类自动注册"**：a11y 门禁要求"每个可见可绘制控件都有
 *      角色"（09 篇 §7.5）。若角色的指定完全依赖调用方逐个显式调用
 *      `XgA11y_Register`，则**新建控件的那一刻角色是缺的**——门禁会在控件
 *      创建后、显式注册前的窗口里判红。⇒ 控件核心在创建时按 kind 自动登记
 *      行为型控件的默认角色，调用方仍可后续显式改角色（装饰性节点除外）。
 *
 *      **只覆盖 13 个行为型控件**：基础/容器类（LABEL/BUTTON/PANEL…）的
 *      角色由调用方显式指定，**不自动注册**——自动注册会改变 a11y 树的内容，
 *      那是行为变更，不该顺手做。
 *
 *      **角色映射表必须齐全**：A11y.cpp 的 `kRoleMap` 缺一项 ⇒ 注册时以
 *      `XG_A11Y_MAPPING_MISSING` 拒绝并计入 `mappingMissing` 统计
 *      （该计数"恒应为 0"）。E2 批次追加的 6 个角色已补齐映射。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/widget、widget/a11y（仅允许向下依赖）
 *  导出:   XgIA11y_AutoRegister、XgIA11y_DefaultRoleForKind
 *  不变量: 自动注册只在控件创建后调用一次；注册失败不改变控件本身的状态；
 *          重复注册同一角色是幂等的
 *  线程:   ctx-confined（与所属控件同线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（E2 集成：创建时按 kind 自动登记默认 a11y 角色）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_A11YCORE_H
#define XGUI_WIDGET_INTERNAL_A11YCORE_H

#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 按控件种类为新创建的控件自动登记默认可访问角色。[INTERNAL]
 * @param[in] w    刚创建的控件句柄。
 * @param[in] kind 控件种类。
 * @return XgStatus 成功返回 XG_OK（**无默认角色的种类也返回 XG_OK**——
 *         表示"不注册"，a11y 树保持不变）。
 * @retval XG_BAD_PARAM 句柄无效。
 * @retval XG_A11Y_MAPPING_MISSING 该角色在平台映射表里缺失（表不全是缺陷）。
 * @note 幂等：同一控件重复调用不改变已登记的角色。
 */
XgStatus XgIA11y_AutoRegister(XgWidget w, XgWidgetKind kind);

/**
 * @brief 查询某控件种类的默认可访问角色。[INTERNAL]
 * @param[in] kind 控件种类。
 * @return 该种类的默认角色；无默认角色时返回 `XG_A11Y_ROLE_NONE`。
 */
XgA11yRole XgIA11y_DefaultRoleForKind(XgWidgetKind kind);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_A11YCORE_H */
