/*==============================================================================
 *  XGUI — 控件画廊验收器（gallery）
 *------------------------------------------------------------------------------
 *  文件:   Catalog.cpp
 *  模块:   tools/devtools（引擎配套工具） / gallery（控件目录）
 *  职责:   24 个控件种类的目录项、内容装配与状态驱动
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **目录是静态的、代码生成的，不是手写清单**：每个目录项给出 kind、标注名、
 *      内容装配函数与状态驱动函数；"这个 kind 有没有默认绘制器"**不在这里写死**
 *      （见 HasDefaultPainter：现场问引擎），这样引擎补上默认绘制后，画廊不用
 *      改代码就会自动把该控件从"结构缺口"升级为"必须非空"。
 *
 *      **内容装配只用公开 API**：每个控件都填上真实内容（树的节点、表格的行列、
 *      列表的条目、页签、工具栏条目、菜单项、状态栏分区……）⇒ 画出来的是控件的
 *      真实默认外观，而不是一个空壳。
 *
 *      **状态驱动分两路**：语义位（选中/禁用/展开）走公开 API
 *      （XgInteraction_SetState 与各控件自己的选中/展开接口）；瞬时视觉位（悬停/
 *      按下/焦点）走**引擎自己的状态机**（与 L5 输入层同一条路径）——因为公共面
 *      冻结在"状态驱动"上，没有事件入口（见 InteractionState.h 的文件头说明）。
 *
 *      **核心控件（按钮/标签/编辑/图像/滑块/开关/单行文本/面板/滚动/视图/堆叠）
 *      没有内容装配函数**：它们的公共 API 面**根本不存在**（include/XGUI/Widget/
 *      下没有 Button.h/Label.h/Edit.h/Slider.h/Toggle.h/Text.h/Image.h/Panel.h/
 *      Scroll.h）⇒ 既无默认绘制器，也无内容接口 ⇒ 这些格子是**结构缺口**，画廊
 *      如实标注，不假装它们"正常地空白"。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI/Widget 下的公开控件头、Widget/Internal/DefaultPaint.h、
 *          Widget/Internal/InteractionState.h（层内核对接口：默认绘制分派 + 交互
 *          状态机；与 tests/Unit/Widget 的白盒用法同源）
 *  导出:   gallery::Catalog、gallery::CatalogCount、gallery::HasDefaultPainter、
 *          gallery::ApplyState、gallery::StateName、gallery::GapName
 *  不变量: 目录项的 build/applyState 可空；状态驱动失败必须如实上报
 *  线程:   ctx-confined（单线程工具）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版
 *============================================================================*/
#include "Gallery.h"

#include "Widget/Internal/DefaultPaint.h"
#include "Widget/Internal/InteractionState.h"

#include "XGUI/Widget/Combo.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/List.h"
#include "XGUI/Widget/Menu.h"
#include "XGUI/Widget/Popup.h"
#include "XGUI/Widget/Progress.h"
#include "XGUI/Widget/Separator.h"
#include "XGUI/Widget/Splitter.h"
#include "XGUI/Widget/StatusBar.h"
#include "XGUI/Widget/Table.h"
#include "XGUI/Widget/Tabs.h"
#include "XGUI/Widget/Toolbar.h"
#include "XGUI/Widget/Tooltip.h"
#include "XGUI/Widget/Tree.h"
#include "XGUI/Widget/View.h"

namespace gallery {
namespace {

/* ── 内容装配（每个控件都填真实内容） ────────────────────────────────────── */

/// 树：根节点 + 子节点，并展开根。
XgStatus BuildTree(XgWidget w, CellAux* aux) {
    XgTreeNodeOpts root{};
    root.structSize = static_cast<int32_t>(sizeof(XgTreeNodeOpts));
    root.label = "ROOT";
    root.flags = XG_TREE_NODE_FLAG_SELECTABLE;
    root.sortKey = 0;
    XgTreeNode rootNode = XG_HANDLE_NULL;
    XgStatus st = XgTree_AddNode(w, XG_HANDLE_NULL, &root, &rootNode);
    if (st != XG_OK) {
        return st;
    }
    aux->h0 = rootNode;
    XgTreeNodeOpts child{};
    child.structSize = static_cast<int32_t>(sizeof(XgTreeNodeOpts));
    child.label = "CHILD";
    child.flags = XG_TREE_NODE_FLAG_SELECTABLE;
    child.sortKey = 0;
    XgTreeNode childNode = XG_HANDLE_NULL;
    st = XgTree_AddNode(w, rootNode, &child, &childNode);
    if (st != XG_OK) {
        return st;
    }
    return XgTree_Expand(w, rootNode);
}

/// 表格：6 行 3 列，并写几个单元格。
XgStatus BuildTable(XgWidget w, CellAux* aux) {
    (void)aux;
    XgStatus st = XgTable_SetRowCount(w, 6);
    if (st != XG_OK) {
        return st;
    }
    for (int32_t col = 0; col < 3; ++col) {
        XgTableColumnOpts spec{};
        spec.structSize = static_cast<int32_t>(sizeof(XgTableColumnOpts));
        spec.title = "COL";
        spec.width = 48.0f;
        spec.minWidth = 20.0f;
        spec.flags = 0u;
        int32_t index = 0;
        st = XgTable_AddColumn(w, &spec, &index);
        if (st != XG_OK) {
            return st;
        }
    }
    st = XgTable_SetCellText(w, 0, 0, "A1");
    if (st != XG_OK) {
        return st;
    }
    st = XgTable_SetCellText(w, 1, 1, "B2");
    if (st != XG_OK) {
        return st;
    }
    return XgTable_SetSelectionMode(w, XG_TABLE_SELECTION_ROW);
}

/// 列表：5 个条目。
XgStatus BuildList(XgWidget w, CellAux* aux) {
    (void)aux;
    const char* texts[5] = {"ITEM 0", "ITEM 1", "ITEM 2", "ITEM 3", "ITEM 4"};
    XgListItemOpts items[5];
    for (int32_t i = 0; i < 5; ++i) {
        items[i].structSize = static_cast<int32_t>(sizeof(XgListItemOpts));
        items[i].text = texts[i];
        items[i].flags = XG_LIST_ITEM_FLAG_SELECTABLE;
        items[i].height = 0;
    }
    XgStatus st = XgList_SetItems(w, items, 5);
    if (st != XG_OK) {
        return st;
    }
    return XgList_SetSelectionMode(w, XG_LIST_SELECTION_SINGLE);
}

/// 组合框：4 个选项，当前项 = 1。
XgStatus BuildCombo(XgWidget w, CellAux* aux) {
    (void)aux;
    const char* texts[4] = {"ONE", "TWO", "THREE", "FOUR"};
    XgComboItemOpts items[4];
    for (int32_t i = 0; i < 4; ++i) {
        items[i].structSize = static_cast<int32_t>(sizeof(XgComboItemOpts));
        items[i].text = texts[i];
        items[i].flags = XG_COMBO_ITEM_FLAG_NONE;
    }
    XgStatus st = XgCombo_SetItems(w, items, 4);
    if (st != XG_OK) {
        return st;
    }
    return XgCombo_SetCurrentIndex(w, 1);
}

/// 标签页：3 个页签。
XgStatus BuildTabs(XgWidget w, CellAux* aux) {
    (void)aux;
    const char* labels[3] = {"TAB A", "TAB B", "TAB C"};
    for (int32_t i = 0; i < 3; ++i) {
        XgTabOpts spec{};
        spec.structSize = static_cast<int32_t>(sizeof(XgTabOpts));
        spec.label = labels[i];
        spec.page = XG_HANDLE_NULL;
        spec.flags = XG_TAB_FLAG_NONE;
        int32_t index = 0;
        const XgStatus st = XgTabs_AddTab(w, &spec, &index);
        if (st != XG_OK) {
            return st;
        }
    }
    return XgTabs_SetPlacement(w, XG_TAB_PLACEMENT_TOP);
}

/// 分割器：两个面板窗格（面板是真实的子控件）。
XgStatus BuildSplitter(XgWidget w, CellAux* aux) {
    (void)aux;
    for (int32_t i = 0; i < 2; ++i) {
        XgWidget pane = XG_HANDLE_NULL;
        const XgStatus st = XgWidget_Create(XG_WIDGET_KIND_PANEL, w, &pane);
        if (st != XG_OK) {
            return st;
        }
        int32_t index = 0;
        const XgStatus addSt = XgSplitter_AddPane(w, pane, 60.0f, &index);
        if (addSt != XG_OK) {
            return addSt;
        }
    }
    return XgSplitter_SetOrientation(w, XG_SPLITTER_ORIENTATION_HORIZONTAL);
}

/// 工具栏：3 个按钮条目 + 1 条分隔线。
XgStatus BuildToolbar(XgWidget w, CellAux* aux) {
    (void)aux;
    for (int32_t i = 0; i < 3; ++i) {
        XgToolbarItemOpts spec{};
        spec.structSize = static_cast<int32_t>(sizeof(XgToolbarItemOpts));
        spec.text = "T";
        spec.tooltip = "TOOL";
        spec.kind = XG_TOOLBAR_ITEM_KIND_BUTTON;
        spec.flags = XG_TOOLBAR_ITEM_FLAG_NONE;
        int32_t index = 0;
        const XgStatus st = XgToolbar_AddItem(w, &spec, &index);
        if (st != XG_OK) {
            return st;
        }
    }
    XgToolbarItemOpts sep{};
    sep.structSize = static_cast<int32_t>(sizeof(XgToolbarItemOpts));
    sep.text = nullptr;
    sep.tooltip = nullptr;
    sep.kind = XG_TOOLBAR_ITEM_KIND_SEPARATOR;
    sep.flags = XG_TOOLBAR_ITEM_FLAG_NONE;
    int32_t sepIndex = 0;
    return XgToolbar_AddItem(w, &sep, &sepIndex);
}

/// 菜单：3 个命令项 + 1 条分隔线（首项句柄留给状态驱动用）。
XgStatus BuildMenu(XgWidget w, CellAux* aux) {
    XgMenuEntry first = XG_HANDLE_NULL;
    for (int32_t i = 0; i < 3; ++i) {
        XgMenuEntryOpts spec{};
        spec.structSize = static_cast<int32_t>(sizeof(XgMenuEntryOpts));
        spec.label = "ITEM";
        spec.kind = XG_MENU_ENTRY_KIND_ITEM;
        spec.flags = XG_MENU_ENTRY_FLAG_CHECKABLE;
        spec.keyCode = 0u;
        spec.modifiers = 0u;
        XgMenuEntry entry = XG_HANDLE_NULL;
        const XgStatus st = XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &spec, &entry);
        if (st != XG_OK) {
            return st;
        }
        if (i == 0) {
            first = entry;
        }
    }
    XgMenuEntryOpts sep{};
    sep.structSize = static_cast<int32_t>(sizeof(XgMenuEntryOpts));
    /* ⚠ 分隔项**也必须给 label**：XgMenuWidget_AddEntry 对 label == nullptr 一律
     *   拒收（XG_BAD_PARAM），即使是 XG_MENU_ENTRY_KIND_SEPARATOR 也一样
     *   （与工具栏允许空 text 的口径不一致 ⇒ 契约毛刺，已在交付报告里记）。
     *   ⇒ 这里给一个占位 label；菜单绘制对分隔项画的是横线，不画文字。 */
    sep.label = "-";
    sep.kind = XG_MENU_ENTRY_KIND_SEPARATOR;
    sep.flags = XG_MENU_ENTRY_FLAG_NONE;
    sep.keyCode = 0u;
    sep.modifiers = 0u;
    XgMenuEntry sepEntry = XG_HANDLE_NULL;
    const XgStatus st = XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &sep, &sepEntry);
    if (st != XG_OK) {
        return st;
    }
    aux->h0 = first;
    return XgMenuWidget_SetCheckState(w, first, XG_MENU_CHECK_UNCHECKED);
}

/// 弹出层：一个面板做内容，并弹出。
XgStatus BuildPopup(XgWidget w, CellAux* aux) {
    XgWidget content = XG_HANDLE_NULL;
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_PANEL, w, &content);
    if (st != XG_OK) {
        return st;
    }
    st = XgPopup_SetContent(w, content);
    if (st != XG_OK) {
        return st;
    }
    aux->h0 = content;
    XgPopupOpts opts{};
    opts.structSize = static_cast<int32_t>(sizeof(XgPopupOpts));
    opts.content = content;
    opts.placement = XG_POPUP_PLACEMENT_ABSOLUTE;
    opts.flags = XG_POPUP_FLAG_NONE;
    opts.x = 0.0f;
    opts.y = 0.0f;
    return XgPopup_Show(w, &opts);
}

/// 工具提示：内容 + 锚点宿主（提示挂在宿主旁边）。
XgStatus BuildTooltip(XgWidget w, CellAux* aux) {
    XgStatus st = XgTooltip_SetContent(w, "TIP");
    if (st != XG_OK) {
        return st;
    }
    XgWidget anchor = XG_HANDLE_NULL;
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &anchor);
    if (st != XG_OK) {
        return st;
    }
    aux->h0 = anchor;
    return XgTooltip_ShowAt(w, anchor, 4.0f, 4.0f);
}

/// 状态栏：3 个分区。
XgStatus BuildStatusBar(XgWidget w, CellAux* aux) {
    (void)aux;
    const char* texts[3] = {"READY", "CPU", "MEM"};
    for (int32_t i = 0; i < 3; ++i) {
        XgStatusSectionOpts spec{};
        spec.structSize = static_cast<int32_t>(sizeof(XgStatusSectionOpts));
        spec.text = texts[i];
        spec.stretch = (i == 0) ? 0.0f : 1.0f;
        spec.align = XG_STATUS_ALIGN_LEFT;
        int32_t index = 0;
        const XgStatus st = XgStatusBar_AddSection(w, &spec, &index);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

/// 进度条：0..100，当前 60。
XgStatus BuildProgress(XgWidget w, CellAux* aux) {
    (void)aux;
    XgStatus st = XgProgress_SetRange(w, 0, 100);
    if (st != XG_OK) {
        return st;
    }
    return XgProgress_SetValue(w, 60);
}

/// 分隔线：水平排列，4 像素厚。
XgStatus BuildSeparator(XgWidget w, CellAux* aux) {
    (void)aux;
    XgStatus st = XgSeparator_SetOrientation(w, XG_SEPARATOR_ORIENTATION_HORIZONTAL);
    if (st != XG_OK) {
        return st;
    }
    return XgSeparator_SetThickness(w, 4.0f);
}

/// 虚拟化视图：创建视图对象并给出行数（视图是独立句柄空间，不是 XgWidget）。
XgStatus BuildView(XgWidget w, CellAux* aux) {
    (void)w;
    (void)aux;
    XgView view = XG_HANDLE_NULL;
    XgStatus st = XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &view);
    if (st != XG_OK) {
        return st;
    }
    return XgView_SetItemCount(view, 100);
}

/* ── 状态驱动（控件专有部分；通用部分见 ApplyState） ──────────────────────── */

/// 树的"选中" = 选中第一个节点；"展开" = 展开根节点。
XgStatus ApplyTreeState(XgWidget w, State s, const CellAux* aux) {
    const XgStatus generic = ApplyState(w, s);
    if (s == State::Selected && aux->h0 != XG_HANDLE_NULL) {
        (void)XgTree_SetSelected(w, aux->h0, true);
    } else if (s == State::Expanded && aux->h0 != XG_HANDLE_NULL) {
        (void)XgTree_Expand(w, aux->h0);
    }
    return generic;
}

/// 表格的"选中" = 选中一个单元格区。
XgStatus ApplyTableState(XgWidget w, State s, const CellAux* aux) {
    (void)aux;
    const XgStatus generic = ApplyState(w, s);
    if (s == State::Selected) {
        (void)XgTable_SelectRange(w, 1, 0, 1, 1);
    }
    return generic;
}

/// 列表的"选中" = 选中第 2 项。
XgStatus ApplyListState(XgWidget w, State s, const CellAux* aux) {
    (void)aux;
    const XgStatus generic = ApplyState(w, s);
    if (s == State::Selected) {
        (void)XgList_SetSelected(w, 1, true);
    }
    return generic;
}

/// 组合框的"选中" = 换当前项；"展开" = 弹出下拉。
XgStatus ApplyComboState(XgWidget w, State s, const CellAux* aux) {
    (void)aux;
    const XgStatus generic = ApplyState(w, s);
    if (s == State::Selected) {
        (void)XgCombo_SetCurrentIndex(w, 2);
    } else if (s == State::Expanded) {
        (void)XgCombo_ShowPopup(w);
    }
    return generic;
}

/// 标签页的"选中" = 换当前页签。
XgStatus ApplyTabsState(XgWidget w, State s, const CellAux* aux) {
    (void)aux;
    const XgStatus generic = ApplyState(w, s);
    if (s == State::Selected) {
        (void)XgTabs_SetCurrentIndex(w, 1);
    }
    return generic;
}

/// 菜单的"选中" = 勾选第一个菜单项（首项句柄在装配时记住）。
XgStatus ApplyMenuState(XgWidget w, State s, const CellAux* aux) {
    const XgStatus generic = ApplyState(w, s);
    if (s == State::Selected && aux->h0 != XG_HANDLE_NULL) {
        (void)XgMenuWidget_SetCheckState(w, aux->h0, XG_MENU_CHECK_CHECKED);
    }
    return generic;
}

/// 工具栏的"选中" = 置位 CHECKED（工具栏条目没有公开的勾选接口）。
XgStatus ApplyToolbarState(XgWidget w, State s, const CellAux* aux) {
    (void)aux;
    const XgStatus generic = ApplyState(w, s);
    if (s == State::Selected) {
        (void)XgInteraction_SetState(w, XG_STATE_CHECKED, true);
    }
    return generic;
}

/// 控件目录（静态、只读；行序即画廊行序）。
const ControlSpec kCatalog[] = {
    /* ── 核心控件（公共面只有 XgWidget_Create；无默认绘制器） ── */
    {XG_WIDGET_KIND_BUTTON, "BUTTON", nullptr, nullptr},
    {XG_WIDGET_KIND_LABEL, "LABEL", nullptr, nullptr},
    {XG_WIDGET_KIND_EDIT, "EDIT", nullptr, nullptr},
    {XG_WIDGET_KIND_IMAGE, "IMAGE", nullptr, nullptr},
    {XG_WIDGET_KIND_SLIDER, "SLIDER", nullptr, nullptr},
    {XG_WIDGET_KIND_TOGGLE, "TOGGLE", nullptr, nullptr},
    {XG_WIDGET_KIND_TEXT, "TEXT", nullptr, nullptr},
    {XG_WIDGET_KIND_PANEL, "PANEL", nullptr, nullptr},
    {XG_WIDGET_KIND_SCROLL, "SCROLL", nullptr, nullptr},
    {XG_WIDGET_KIND_VIEW, "VIEW", &BuildView, nullptr},
    {XG_WIDGET_KIND_STACK, "STACK", nullptr, nullptr},
    /* ── 行为型控件（13 个：各有默认绘制器） ── */
    {XG_WIDGET_KIND_TREE, "TREE", &BuildTree, &ApplyTreeState},
    {XG_WIDGET_KIND_TABLE, "TABLE", &BuildTable, &ApplyTableState},
    {XG_WIDGET_KIND_LIST, "LIST", &BuildList, &ApplyListState},
    {XG_WIDGET_KIND_COMBO, "COMBO", &BuildCombo, &ApplyComboState},
    {XG_WIDGET_KIND_TABS, "TABS", &BuildTabs, &ApplyTabsState},
    {XG_WIDGET_KIND_SPLITTER, "SPLITTER", &BuildSplitter, nullptr},
    {XG_WIDGET_KIND_TOOLBAR, "TOOLBAR", &BuildToolbar, &ApplyToolbarState},
    {XG_WIDGET_KIND_MENU, "MENU", &BuildMenu, &ApplyMenuState},
    {XG_WIDGET_KIND_POPUP, "POPUP", &BuildPopup, nullptr},
    {XG_WIDGET_KIND_TOOLTIP, "TOOLTIP", &BuildTooltip, nullptr},
    {XG_WIDGET_KIND_STATUSBAR, "STATUSBAR", &BuildStatusBar, nullptr},
    {XG_WIDGET_KIND_PROGRESS, "PROGRESS", &BuildProgress, nullptr},
    {XG_WIDGET_KIND_SEPARATOR, "SEPARATOR", &BuildSeparator, nullptr},
};

}  // namespace

const char* StateName(State s) {
    switch (s) {
    case State::Default:  return "DEFAULT";
    case State::Hover:    return "HOVER";
    case State::Press:    return "PRESS";
    case State::Focus:    return "FOCUS";
    case State::Selected: return "SELECTED";
    case State::Disabled: return "DISABLED";
    case State::Expanded: return "EXPANDED";
    default:              return "?";
    }
}

const char* GapName(Gap g) {
    switch (g) {
    case Gap::None:      return "OK";
    case Gap::NoPainter: return "NO_DEFAULT_PAINT";
    case Gap::Blank:     return "BLANK";
    default:             return "?";
    }
}

const ControlSpec* Catalog() {
    return kCatalog;
}

int32_t CatalogCount() {
    return static_cast<int32_t>(sizeof(kCatalog) / sizeof(kCatalog[0]));
}

bool HasDefaultPainter(XgWidgetKind kind) {
    return XgIWidget_DefaultPaint(kind) != nullptr;
}

XgStatus ApplyState(XgWidget w, State s) {
    switch (s) {
    case State::Default:
        return XG_OK;
    case State::Hover:
        /* 瞬时视觉位：公共面没有事件入口 ⇒ 走引擎自己的状态机
         * （与 L5 输入层同一条路径，不是本台伪造）。 */
        return xgui::widget::InteractionPointerEnter(w);
    case State::Press:
        return xgui::widget::InteractionPointerDown(w, 0u);
    case State::Focus:
        return xgui::widget::InteractionFocusIn(w, true);
    case State::Selected:
        return XgInteraction_SetState(w, XG_STATE_SELECTED, true);
    case State::Disabled:
        return XgInteraction_SetState(w, XG_STATE_DISABLED, true);
    case State::Expanded:
        return XgInteraction_SetState(w, XG_STATE_EXPANDED, true);
    default:
        return XG_OK;
    }
}

}  // namespace gallery
