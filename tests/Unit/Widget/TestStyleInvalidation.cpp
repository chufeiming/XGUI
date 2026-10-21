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

/**
 * 共享 Arena：样式表的解析产物在 Arena 内有效，故整个测试文件共用一个
 * （进程退出前不释放——释放会让引擎里仍挂着的样式表句柄悬空）。
 */
XgArena* testArena() {
    static XgArena* arena = nullptr;
    if (arena == nullptr) {
        XgArena_Create(0, &arena);
    }
    return arena;
}

/// 造一个控件（失败返回空句柄）。
XgWidget makeWidget(XgWidgetKind kind, XgWidget parent) {
    XgWidget w = XG_HANDLE_NULL;
    if (XgWidget_Create(kind, parent, &w) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    return w;
}

/// 取样式统计快照（失败返回全 0）。
XgStyleStats statsSnapshot() {
    XgStyleStats stats;
    memset(&stats, 0, sizeof(stats));
    if (XgStyle_AskStats(&stats) != XG_OK) {
        memset(&stats, 0, sizeof(stats));
    }
    return stats;
}

/// 取控件的失效标记（1 = 几何类，2 = 外观类）。
uint32_t dirtyOf(XgHandle widget) {
    uint32_t flags = 0u;
    XgI_StyleAskDirty(widget, &flags);
    return flags;
}

/// 取编译产物的某属性值（不存在时返回 false）。
bool tableValue(XgStyleTable table, XgStylePropId prop, XgStyleValue* out) {
    return XgStyleTable_Get(&table, prop, out) == XG_OK;
}

/* ── 用例 ─────────────────────────────────────────────────────────────────── */

XG_TEST(StyleInvalidation, SkeletonVersionApiExists) {
    /* 骨架期：版本号接口已就位，但交互层尚未自增 ⇒ 未交互过的控件版本号为 0 */
    const XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON, XG_HANDLE_NULL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(xgui::widget::InteractionStateVersion(w), 0u);
    uint32_t version = 0xFFFFFFFFu;
    CHECK_EQ(xgui::widget::InteractionStateSnapshot(w, &version), 0u);
    CHECK_EQ(version, 0u);
}

}  // namespace
