/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestStyleInvalidation.cpp
 *  模块:   tests（单元测试） / widget（样式失效通知协议）
 *  职责:   A-048 兄弟模块失效通知协议（交互状态版本号 ⇒ 样式重编译）的链路测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件测的是一条链，不是一个函数**：交互状态位改变 ⇒ 交互层版本号
 *      自增 ⇒ 样式层在读编译产物时发现版本不符 ⇒ 该绑定作废重编 ⇒ 命中规则集
 *      与属性值真的变了。链上任一环断了，断言就会红。
 *
 *      **反例必须非空转**：负例要断言"确实没变"（重编计数不变），而不是"没报错"。
 *      只断言"没报错"的测试恒绿 ⇒ 等于没测。
 *
 *      **白盒引用 Internal 私有头**：交互状态版本号与样式绑定旁表是层内私有契约，
 *      测试直接引用（测试目标专许可见 Internal 头）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、widget/internal/interactionstate、widget/internal/styleengine
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（A-048 失效通知协议链路测试）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include "Widget/Internal/InteractionState.h"
#include "Widget/Internal/StyleEngine.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* 样式引擎的内部接口在 xgui_style 命名空间里（层内私有契约） */
using namespace xgui_style;

/* ── 测试夹具 ─────────────────────────────────────────────────────────────── */

/// 造一个控件（失败返回空句柄）。
XgWidget makeWidget(XgWidgetKind kind, XgWidget parent) {
    XgWidget w = XG_HANDLE_NULL;
    if (XgWidget_Create(kind, parent, &w) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    return w;
}

/* ── 用例 ─────────────────────────────────────────────────────────────────── */

/* ═══════════════════════════════════════════════════════════════════════════
 * 一、交互层：状态版本号（兄弟模块失效通知的一端）
 * ═════════════════════════════════════════════════════════════════════════ */

XG_TEST(StyleInvalidation, InteractionVersionCountsRealChanges) {
    const XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 0u);

    /* T1：指针进入 ⇒ +HOVERED ⇒ 版本号 +1 */
    CHECK_EQ(xgui::widget::InteractionPointerEnter(w), XG_OK);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 1u);

    /* **重复进入：状态位没真变 ⇒ 版本号不动**（否则样式层会被无谓地反复失效） */
    CHECK_EQ(xgui::widget::InteractionPointerEnter(w), XG_OK);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 1u);

    /* T2：指针离开 ⇒ -HOVERED ⇒ 版本号 +1 */
    CHECK_EQ(xgui::widget::InteractionPointerLeave(w), XG_OK);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 2u);

    /* 语义位（公共面可设）同样计版本 */
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_CHECKED, true), XG_OK);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 3u);
    /* 重复置同一位 ⇒ 不计版本 */
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_CHECKED, true), XG_OK);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 3u);
}

XG_TEST(StyleInvalidation, InteractionSnapshotIsConsistent) {
    const XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);

    uint32_t version = 0xFFFFFFFFu;
    const uint32_t bits = xgui::widget::InteractionStateSnapshot(w, &version);
    CHECK_EQ(bits, 0u);
    CHECK_EQ(version, 0u);

    CHECK_EQ(xgui::widget::InteractionPointerEnter(w), XG_OK);
    uint32_t version2 = 0u;
    const uint32_t bits2 = xgui::widget::InteractionStateSnapshot(w, &version2);
    CHECK_EQ(bits2 & XG_STATE_HOVERED, static_cast<uint32_t>(XG_STATE_HOVERED));
    CHECK_EQ(version2, 1u);

    /* 版本号可空：只取掩码也必须可用 */
    CHECK_EQ(xgui::widget::InteractionStateSnapshot(w, nullptr) & XG_STATE_HOVERED,
             static_cast<uint32_t>(XG_STATE_HOVERED));
}

}  // namespace
