/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   InteractionState.h
 *  模块:   widget（L7 控件与样式） / internal（交互状态机与可访问树的层内契约）
 *  职责:   交互状态机转移入口、a11y 影子树旁表与两模块共享的层内接口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：公共头与库目标之外永远看不到它（17 篇 §1）。
 *      它存在的唯一理由是——`Interaction.h` 与 `A11y.h` 是**纯查询/设置面**，
 *      它们没有"指针按下""焦点移入"这类**事件入口**（公共面是冻结的，加不了），
 *      而 09 篇 §4.2 的状态转移表必须有一个**可被输入层调用的落点**。
 *      故转移表落在层内接口上：输入层（L5）命中测试后调用它们，公共面只暴露
 *      "查状态/设语义位/查统计"。
 *      **为什么状态机不放在公共头**：状态机是**事件驱动的**，而公共面是
 *      **状态驱动的**；把前者塞进公共面会让公共 ABI 随事件模型演进而破碎
 *      （每加一种输入设备就要改一次公共头）。09 篇 §4.5 的"注册而非继承"
 *      是同一条纪律的另一个侧面。
 *
 *      **a11y 影子树是"控件树的剪枝投影"，但链接由本模块持有**：兄弟模块
 *      （样式/视图）按 `WidgetCore.h` 的约定用**公开 API** 遍历控件树、各自
 *      维护旁表；本模块的旁表恰是**可访问树本体**——它必须持有**显式的
 *      父子链接**，否则 `XgA11y_ValidateTree` 无从检出"成环/断链"（恒返回
 *      无问题的校验等于没有校验）。链接的**来源**仍是控件树：注册时沿控件
 *      父链向上找"最近的在树祖先"作为 a11y 父；控件改挂时按需重挂。
 *
 *      **禁递归**：全部树遍历用显式栈（01 篇 L018）——树深由用户数据决定。
 *------------------------------------------------------------------------------
 *  依赖:   core/handle、core/status、widget/a11y、widget/interaction（仅允许向下或同层依赖）
 *  导出:   xgui::widget::*（层内接口；非公共 ABI）
 *  不变量: DISABLED 置位时 HOVERED/ACTIVE/FOCUS_VISIBLE 均未置位；
 *          FOCUS_VISIBLE 置位时 FOCUSED 必置位；INDETERMINATE 与 CHECKED 互斥；
 *          a11y 树每个节点至多一个父、父子链接双向一致
 *  线程:   thread-affine（状态与影子树归属控件所属线程；跨线程访问返回
 *          XG_WRONG_THREAD）；注册表本身由互斥量保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 交互状态机与 a11y 树真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_INTERACTIONSTATE_H
#define XGUI_WIDGET_INTERNAL_INTERACTIONSTATE_H

#include <cstdint>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"

namespace xgui {
namespace widget {

/// 层内私有对象的分区号（Core 对象表用 0；L7 控件表用 1 ⇒ 本分区取 2）。
///
/// **为什么拖放目标要另立分区**：拖放目标不是控件，没有控件槽位；但它仍要
/// 以句柄对外暴露（`XgDropTarget` = `XgHandle`）。沿用控件的分区号 1 会让
/// 拖放目标句柄与控件句柄**共享槽位号空间**——某处把拖放目标误当控件用时
/// 可能静默解析到另一个对象。独立分区 ⇒ 误用直接被分区检查拦下。
constexpr uint32_t kInternalPartition = 2u;

/// 取控件的交互状态位（供 a11y 状态映射用；控件无效时返回 0）。
///
/// @param[in] w 控件句柄。
/// @return 状态位掩码（见 XG_STATE_*）。
uint32_t InteractionStateBits(XgWidget w);

/// 取控件的交互状态**版本号**（单调计数；每次状态位真的改变时 +1）。
///
/// @param[in] w 控件句柄。
/// @return 版本号（无状态项时返回 0）。
/// @note **兄弟模块失效通知协议（A-048）的一端**：样式引擎用它判定"编译产物
///       看到的交互状态是否已经过期"。**纯读**，不回调任何模块 ⇒ 无锁序环。
uint32_t InteractionStateVersion(XgWidget w);

/// 取控件的交互状态快照（状态位掩码 + 版本号；**一次锁内一致读取**）。
///
/// @param[in]  w         控件句柄。
/// @param[out] versionOut 版本号（**可空**：为空时只取状态位掩码）。
/// @return 状态位掩码（见 XG_STATE_*）。
/// @note 掩码与版本号必须在**同一次持锁**内读出：分两次读会出现"掩码是旧的、
///       版本是新的"撕裂读 ⇒ 版本被判为已同步而漏掉失效。
uint32_t InteractionStateSnapshot(XgWidget w, uint32_t* versionOut);

/* ── 交互状态机（09 篇 §4.2 的转移表） ─────────────────────────────────────
 *
 *  转移由**输入层**在命中测试后调用；每条转移都自带"强制规则"守卫：
 *  DISABLED 置位时交互转移不生效，BUSY 置位时 T3/T4 被吞。
 * -------------------------------------------------------------------------- */

/// T1：指针进入控件 ⇒ +HOVERED。
XgStatus InteractionPointerEnter(XgWidget w);

/// T2：指针离开控件 ⇒ -HOVERED。
XgStatus InteractionPointerLeave(XgWidget w);

/// T3 + T6：指针按下 ⇒ +ACTIVE、+FOCUSED（**不置 FOCUS_VISIBLE**）。
///
/// @param[in] w      控件句柄。
/// @param[in] nowMs 事件时刻（毫秒；用于 PRESSED 保持计时）。
XgStatus InteractionPointerDown(XgWidget w, uint64_t nowMs);

/// T4 / T5：指针抬起。
///
/// @param[in] w      控件句柄。
/// @param[in] inside true = 仍在控件内（T4：-ACTIVE +PRESSED）；false = 已移出（T5：-ACTIVE）。
/// @param[in] nowMs 事件时刻（毫秒）。
XgStatus InteractionPointerUp(XgWidget w, bool inside, uint64_t nowMs);

/// T7：焦点移入。
///
/// @param[in] w           控件句柄。
/// @param[in] viaKeyboard true = 键盘导航（同时置 FOCUS_VISIBLE）；false = 指针/程序聚焦。
XgStatus InteractionFocusIn(XgWidget w, bool viaKeyboard);

/// T8：焦点移出 ⇒ -FOCUSED、-FOCUS_VISIBLE。
XgStatus InteractionFocusOut(XgWidget w);

/// T13：手势认领拖动 ⇒ +DRAGGING。
XgStatus InteractionDragClaim(XgWidget w);

/// T14：拖动结束 ⇒ -DRAGGING。
XgStatus InteractionDragEnd(XgWidget w);

/// T15：拖放悬停其上 ⇒ +DROP_TARGET。
XgStatus InteractionDropHover(XgWidget w);

/// 拖放离开 ⇒ -DROP_TARGET。
XgStatus InteractionDropLeave(XgWidget w);

/// T11：勾选态切换（与 INDETERMINATE 互斥）。
XgStatus InteractionSetChecked(XgWidget w, bool on);

/// T11：三态未定切换（与 CHECKED 互斥）。
XgStatus InteractionSetIndeterminate(XgWidget w, bool on);

/// T12：列表选中态切换。
XgStatus InteractionSetSelected(XgWidget w, bool on);

/// T16：展开态切换。
XgStatus InteractionSetExpanded(XgWidget w, bool on);

/// 时间推进：PRESSED 满 `XG_PRESSED_HOLD_MS` 后自动清除（T4 的"短暂高亮"）。
///
/// @param[in] nowMs 当前时刻（毫秒；单调递增）。
XgStatus InteractionTick(uint64_t nowMs);

/// 投递一次放置：调用控件绑定的落点回调。
///
/// @param[in] w        控件句柄。
/// @param[in] mimeType 数据类型标识（可空）。
/// @param[in] data     数据载荷（可空）。
/// @param[in] bytes    载荷字节数。
XgStatus InteractionDeliverDrop(XgWidget w, const char* mimeType, const void* data,
                                int32_t bytes);

/// 手势被仲裁拒绝（计入统计）。
///
/// @param[in] gestureId 手势 id。
XgStatus InteractionGestureRejected(uint32_t gestureId);

/* ── a11y 影子树（层内接口） ──────────────────────────────────────────────── */

/// [INTERNAL][TEST-ONLY] 直接改写影子树的一条父子边（**不做一致性维护**）。
///
/// @param[in] w                  影子节点对应的控件句柄。
/// @param[in] parent             目标父节点句柄（XG_HANDLE_NULL = 置为根）。
/// @param[in] linkInParentChildren true = 同时把本节点追加进父节点的子链。
/// @return XG_OK 成功；XG_A11Y_NOT_REGISTERED 该控件没有影子。
/// @warning **仅供测试构造损坏的树**：它绕过一致性维护，因此可以造出
///          "父链断裂""成环""同一子节点被挂两次"三类缺陷，用来验证
///          `XgA11y_ValidateTree` 真的能检出问题——一个恒返回"无问题"的
///          校验等于没有校验。
XgStatus A11yDebugSetEdge(XgWidget w, XgHandle parent, bool linkInParentChildren);

}  // namespace widget
}  // namespace xgui

#endif /* XGUI_WIDGET_INTERNAL_INTERACTIONSTATE_H */
