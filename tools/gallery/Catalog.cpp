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
 *      **核心控件的内容装配（rev2 补齐）**：本文件 rev1 说"核心控件的公共 API
 *      根本不存在"——**该结论已过期**：E3 批次把 `Label.h`/`Image.h`/`Panel.h`/
 *      `Scroll.h`/`DataView.h` 等公共头都落地了 ⇒ 本台当年没给这些控件装配
 *      内容（rev1 的目录里它们 build 为空）⇒ 它们的默认绘制器要么"未配置过"
 *      直接返回、要么本身不画 ⇒ 整行 7 格全空白。
 *      ⇒ rev2 给它们补上**真实内容**（标签设文本、图像挂真实位图、面板挂子
 *      控件、滚动容器设内容尺寸、数据视图绑数据源加列）。
 *
 *      **唯一剩下的"有意为空"是标签**：标签的默认绘制器**不渲染文本**（背景透明
 *      即返回；引擎侧无任何控件提交字形命令）⇒ 设了真实文本也画不出像素。
 *      这属"控件真的什么都不画"⇒ 按裁定走**显式豁免**（目录项的 blankReason），
 *      **不给它画无意义的装饰**（那会污染真实渲染与黄金快照）。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI/Widget 下的公开控件头、Widget/Internal/DefaultPaint.h、
 *          Widget/Internal/InteractionState.h（层内核对接口：默认绘制分派 + 交互
 *          状态机；与 tests/Unit/Widget 的白盒用法同源）、
 *          Draw/Internal/Geometry.h（`XgImageData` 的布局：解码器 ABI 要求插件
 *          往该结构里写像素，布局因此对层内与白盒验收器公布）
 *  导出:   gallery::Catalog、gallery::CatalogCount、gallery::HasDefaultPainter、
 *          gallery::ApplyState、gallery::StateName、gallery::GapName
 *  不变量: 目录项的 build/applyState 可空；状态驱动失败必须如实上报
 *  线程:   ctx-confined（单线程工具）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版
 *      2026-10-21  rev2  核心控件补内容装配（标签/图像/面板/滚动容器/数据视图）
 *                       + 装配期资源回收钩子 + 标签的"有意为空"显式豁免
 *============================================================================*/
#include "Gallery.h"

#include <string.h>

#include "Draw/Internal/Geometry.h"
#include "Widget/Internal/DefaultPaint.h"
#include "Widget/Internal/InteractionState.h"

#include "XGUI/Draw/Image.h"
#include "XGUI/Widget/Combo.h"
#include "XGUI/Widget/DataView.h"
#include "XGUI/Widget/Image.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Label.h"
#include "XGUI/Widget/List.h"
#include "XGUI/Widget/Menu.h"
#include "XGUI/Widget/Popup.h"
#include "XGUI/Widget/Progress.h"
#include "XGUI/Widget/Scroll.h"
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

/// 数据视图的单元格取文回调（真实内容：行列号取文）。
XgStatus ProvideCellText(XgDataView view, int64_t row, int32_t column, const char** outText,
                         void* user);

/// 虚拟化视图：创建视图对象并给出行数（视图是独立句柄空间，不是 XgWidget）。
///
/// ⚠ **rev2 修正**：rev1 只建了一个**游离**的 `XgView`（没绑到控件上）⇒ 数据
///   视图控件"未配置过"⇒ 默认绘制器直接返回 ⇒ 该行 7 格全空白。⇒ 现在把数据源
///   **绑到控件**、加一列、并给出单元格取文回调（真实内容，不是空壳）。
XgStatus BuildView(XgWidget w, CellAux* aux) {
    XgView view = XG_HANDLE_NULL;
    XgStatus st = XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &view);
    if (st != XG_OK) {
        return st;
    }
    st = XgView_SetItemCount(view, 100);
    if (st != XG_OK) {
        (void)XgView_Destroy(view);
        return st;
    }
    aux->h0 = view;
    st = XgDataView_SetSource(w, view);
    if (st != XG_OK) {
        return st;
    }
    XgDataViewColumnOpts spec{};
    spec.structSize = static_cast<int32_t>(sizeof(XgDataViewColumnOpts));
    spec.title = "COL";
    spec.width = 48.0f;
    int32_t index = 0;
    st = XgDataView_AddColumn(w, &spec, &index);
    if (st != XG_OK) {
        return st;
    }
    return XgDataView_SetCellProvider(w, ProvideCellText, nullptr);
}

/// 数据视图的单元格取文回调（真实内容：行列号取文）。
XgStatus ProvideCellText(XgDataView view, int64_t row, int32_t column, const char** outText,
                         void* user) {
    (void)view;
    (void)user;
    if (outText == nullptr) {
        return XG_BAD_PARAM;
    }
    static const char kCells[8][8] = {
        "A1", "A2", "A3", "A4", "B1", "B2", "B3", "B4",
    };
    const int64_t slot = (row * static_cast<int64_t>(column + 1)) % 8;
    *outText = kCells[slot];
    return XG_OK;
}

/// 标签：设**真实文本**。
///
/// ⚠ **实测**：标签的默认绘制器**不渲染文本**（背景透明即返回 ⇒ 零绘制命令），
///   且引擎侧没有任何控件提交字形命令（`src/Widget` 无 `DRAW_GLYPHS`）⇒ 设了
///   真实文本也画不出任何像素 ⇒ 该控件走**显式豁免**（见目录项 blankReason），
///   **不靠画一块装饰凑像素**。
XgStatus BuildLabel(XgWidget w, CellAux* aux) {
    (void)aux;
    return XgLabel_SetText(w, "LABEL");
}

/// 图像：造一张**真实的小位图**（棋盘）挂上去 ⇒ 格子画的是真实图像内容。
///
/// ⚠ **为什么自己造位图**：图像句柄只**借用**像素（`XgI_DrawStore_Create` 的
///   契约：句柄不拥有像素，所有权在 Arena 侧），而 `XgImageData` 在公共头里是
///   **不透明类型**⇒ 像素得自己造、自己持有。布局由 `Draw/Internal/Geometry.h`
///   对层内与白盒验收器公布（解码器 ABI 本来就要求插件往 `XgImageData*` 里写
///   像素）⇒ 本台按白盒口径用它。
XgStatus BuildImage(XgWidget w, CellAux* aux) {
    XgArena* arena = nullptr;
    XgStatus st = XgArena_Create(0, &arena);
    if (st != XG_OK) {
        return st;
    }
    aux->arena = arena;
    constexpr uint32_t kWidth = 32u;
    constexpr uint32_t kHeight = 32u;
    void* mem = nullptr;
    st = XgArena_Alloc(arena, static_cast<size_t>(kWidth) * static_cast<size_t>(kHeight) * 4u, &mem);
    if (st != XG_OK) {
        return st;
    }
    uint8_t* pixels = static_cast<uint8_t*>(mem);
    for (uint32_t y = 0; y < kHeight; ++y) {
        for (uint32_t x = 0; x < kWidth; ++x) {
            const bool light = (((x / 4u) + (y / 4u)) % 2u) == 0u;
            const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(kWidth) + x) * 4u;
            pixels[idx + 0] = light ? 214u : 46u;
            pixels[idx + 1] = light ? 168u : 74u;
            pixels[idx + 2] = light ? 64u : 140u;
            pixels[idx + 3] = 255u;  /* 不透明 ⇒ 预乘 alpha 与直通 alpha 同值 */
        }
    }
    /* ⚠ **图像数据结构体本身也必须活得比句柄久**：`XgI_DrawStore_Create` 借用的
     *   是 `XgImageData*`（不只是它指向的像素）⇒ 结构体放栈上会在 BuildImage
     *   返回后悬垂（实测症状：控件拿到的是野指针 ⇒ 绘制器按"信息无效"跳过 ⇒
     *   一条命令都不发）⇒ 结构体与像素一起放 Arena（句柄先销毁、再销毁 Arena）。 */
    XgImageData* data = nullptr;
    void* dataMem = nullptr;
    st = XgArena_Alloc(arena, sizeof(XgImageData), &dataMem);
    if (st != XG_OK) {
        return st;
    }
    data = static_cast<XgImageData*>(dataMem);
    data->arena = arena;
    data->pixels = pixels;
    data->stride = static_cast<int32_t>(kWidth * 4u);
    data->width = kWidth;
    data->height = kHeight;
    data->format = XG_TEXFMT_RGBA8;
    data->space = XG_COLORSPACE_SRGB;
    data->sourceFormat = XG_IMAGE_FORMAT_UNKNOWN;
    data->hasAlpha = true;
    XgImage image = XG_HANDLE_NULL;
    st = XgImage_Create(data, &image);
    if (st != XG_OK) {
        return st;
    }
    aux->h0 = image;
    return XgImageWidget_SetImage(w, image);
}

/// 图像：回收装配期资源（像素在 Arena 上 ⇒ 先销毁句柄、再销毁 Arena）。
XgStatus TeardownImage(XgWidget w, CellAux* aux) {
    (void)w;
    XgStatus st = XG_OK;
    if (aux->h0 != XG_HANDLE_NULL) {
        st = XgImage_Destroy(aux->h0);
        aux->h0 = XG_HANDLE_NULL;
    }
    if (aux->arena != nullptr) {
        (void)XgArena_Destroy(aux->arena);
        aux->arena = nullptr;
    }
    return st;
}

/// 面板：**不装内容**，靠宿主样式给出表面。
///
/// ⚠ 面板的默认绘制器只画**样式给出的背景/边框**（读的是生效链上的样式表，见
///   `Panel.cpp` 的 `resolveStyle`）⇒ 没有宿主样式时面板是**透明容器**，画不出
///   任何像素。而"面板就是一块表面"是它的真实语义 ⇒ 画廊以**宿主的身份**给出
///   这张表（`InstallHostStyles`）⇒ 画出来的是面板的真实外观（由引擎的默认
///   绘制器绘制，**不是**本台代画装饰）。
///   ⚠ 面板**也能挂子控件**，但子控件要有 bounds 才会被绘制 ⇒ 需要跑一次布局
///     布置（面板的子控件布局是宿主的职责，且子控件会盖住面板表面）⇒ 画廊的
///     单控件格子不这么做。
XgStatus BuildPanel(XgWidget w, CellAux* aux) {
    (void)w;
    (void)aux;
    return XG_OK;
}

/* ── 宿主样式（应用层样式表） ────────────────────────────────────────────── */

/// 宿主样式表的作用域（进程级；退出时销毁）。
XgArena* gHostStyleArena = nullptr;

/// 宿主样式表句柄（安装后由样式引擎持有；本台不释放它——样式引擎自持）。
XgStyleSheet gHostStyleSheet = XG_HANDLE_NULL;

/// 装宿主样式（应用层，优先级 100）。
///
/// ⚠ **为什么画廊要装样式**：样式是**宿主**的职责（公共 API `XgStyleSheet_LoadApp`
///   就是给宿主用的）；画廊作为"宿主"给表面型控件一个表面（面板）⇒ 画出来的是
///   控件在真实宿主下的外观，而不是"空壳控件"。
/// @param[in] demoStaleExemption true = 额外给"标签"一条背景规则（**自检用**：
///        构造"声明了豁免的控件后来能画了"的真实场景 ⇒ 让"豁免过期"告警被
///        **真的触发**一次，而不是靠打印一句文字自证）。
XgStatus installHostStyles(bool demoStaleExemption) {
    if (gHostStyleArena != nullptr) {
        return XG_OK;  /* 已装（幂等） */
    }
    XgStatus st = XgArena_Create(0, &gHostStyleArena);
    if (st != XG_OK) {
        return st;
    }
    /* 面板 = 一块表面：给背景与边框（颜色取画廊画布同一族的冷灰，不喧宾夺主）。 */
    static const char kHostStyles[] =
        "Panel { background-color: #262b36; border: #4a5266; }\n";
    /* ⚠ **自检专用**：给"标签"也加一条背景 ⇒ 标签**能画出像素**了 ⇒ 它的"有意
     *   为空"豁免变成**过期豁免** ⇒ 画廊必须报出来（否则豁免机制就是新的判据
     *   失明）。只在本台自检开关下生效，常规运行不受影响。 */
    static const char kHostStylesDemo[] =
        "Panel { background-color: #262b36; border: #4a5266; }\n"
        "Label { background-color: #2b3242; }\n";
    const char* text = demoStaleExemption ? kHostStylesDemo : kHostStyles;
    st = XgStyleSheet_LoadApp(gHostStyleArena, text,
                               static_cast<int32_t>(strlen(text)), &gHostStyleSheet);
    if (st != XG_OK) {
        (void)XgArena_Destroy(gHostStyleArena);
        gHostStyleArena = nullptr;
        gHostStyleSheet = XG_HANDLE_NULL;
        return st;
    }
    return XG_OK;
}

/// 拆宿主样式（进程收尾；**必须在样式引擎关闭之后**调用，否则样式引擎手里还
/// 攥着本台的 Arena 里的表）。
void uninstallHostStyles() {
    if (gHostStyleArena != nullptr) {
        (void)XgArena_Destroy(gHostStyleArena);
        gHostStyleArena = nullptr;
    }
    gHostStyleSheet = XG_HANDLE_NULL;
}

/// 滚动容器：设内容尺寸（大于视口 ⇒ 滚动条出现）并打开竖轴的滚动条。
XgStatus BuildScroll(XgWidget w, CellAux* aux) {
    (void)aux;
    XgStatus st = XgScrollWidget_SetContentSize(w, 480.0f, 640.0f);
    if (st != XG_OK) {
        return st;
    }
    st = XgScrollWidget_SetAxisEnabled(w, XG_SCROLL_AXIS_V, true);
    if (st != XG_OK) {
        return st;
    }
    return XgScrollWidget_SetBarVisible(w, XG_SCROLL_AXIS_V, true);
}

/// 数据视图：回收装配期创建的数据源（控件是借用 ⇒ 必须在控件销毁之后回收）。
XgStatus TeardownView(XgWidget w, CellAux* aux) {
    (void)w;
    if (aux->h0 == XG_HANDLE_NULL) {
        return XG_OK;
    }
    const XgStatus st = XgView_Destroy(aux->h0);
    aux->h0 = XG_HANDLE_NULL;
    return st;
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

/// 标签"有意为空"的豁免理由（**必须**写清楚它为什么画不出像素）。
///
/// ⚠ 这条豁免是**显式**的：它进清单（逐格）、进控制台豁免表 ⇒ 可审、可推翻。
///   豁免**只豁免判据 A**（格子必须非空），不豁免判据 B（状态码必须 XG_OK）。
const char kLabelBlankReason[] =
    "标签已设真实文本，但控件默认绘制器不渲染文本（背景透明即返回；引擎侧无任何"
    "控件提交字形命令）⇒ 无字形即无像素；补画装饰会污染真实渲染 ⇒ 显式豁免";

/// 控件目录（静态、只读；行序即画廊行序）。
const ControlSpec kCatalog[] = {
    /* ── 核心控件（E3 批次：公共面已落地 ⇒ 内容装配必须跟上） ── */
    {XG_WIDGET_KIND_BUTTON, "BUTTON", nullptr, nullptr, nullptr, nullptr},
    {XG_WIDGET_KIND_LABEL, "LABEL", &BuildLabel, nullptr, nullptr, kLabelBlankReason},
    {XG_WIDGET_KIND_EDIT, "EDIT", nullptr, nullptr, nullptr, nullptr},
    {XG_WIDGET_KIND_IMAGE, "IMAGE", &BuildImage, nullptr, &TeardownImage, nullptr},
    {XG_WIDGET_KIND_SLIDER, "SLIDER", nullptr, nullptr, nullptr, nullptr},
    {XG_WIDGET_KIND_TOGGLE, "TOGGLE", nullptr, nullptr, nullptr, nullptr},
    {XG_WIDGET_KIND_TEXT, "TEXT", nullptr, nullptr, nullptr, nullptr},
    {XG_WIDGET_KIND_PANEL, "PANEL", &BuildPanel, nullptr, nullptr, nullptr},
    {XG_WIDGET_KIND_SCROLL, "SCROLL", &BuildScroll, nullptr, nullptr, nullptr},
    {XG_WIDGET_KIND_VIEW, "VIEW", &BuildView, nullptr, &TeardownView, nullptr},
    {XG_WIDGET_KIND_STACK, "STACK", nullptr, nullptr, nullptr, nullptr},
    /* ── 行为型控件（13 个：各有默认绘制器） ── */
    {XG_WIDGET_KIND_TREE, "TREE", &BuildTree, &ApplyTreeState, nullptr, nullptr},
    {XG_WIDGET_KIND_TABLE, "TABLE", &BuildTable, &ApplyTableState, nullptr, nullptr},
    {XG_WIDGET_KIND_LIST, "LIST", &BuildList, &ApplyListState, nullptr, nullptr},
    {XG_WIDGET_KIND_COMBO, "COMBO", &BuildCombo, &ApplyComboState, nullptr, nullptr},
    {XG_WIDGET_KIND_TABS, "TABS", &BuildTabs, &ApplyTabsState, nullptr, nullptr},
    {XG_WIDGET_KIND_SPLITTER, "SPLITTER", &BuildSplitter, nullptr, nullptr, nullptr},
    {XG_WIDGET_KIND_TOOLBAR, "TOOLBAR", &BuildToolbar, &ApplyToolbarState, nullptr, nullptr},
    {XG_WIDGET_KIND_MENU, "MENU", &BuildMenu, &ApplyMenuState, nullptr, nullptr},
    {XG_WIDGET_KIND_POPUP, "POPUP", &BuildPopup, nullptr, nullptr, nullptr},
    {XG_WIDGET_KIND_TOOLTIP, "TOOLTIP", &BuildTooltip, nullptr, nullptr, nullptr},
    {XG_WIDGET_KIND_STATUSBAR, "STATUSBAR", &BuildStatusBar, nullptr, nullptr, nullptr},
    {XG_WIDGET_KIND_PROGRESS, "PROGRESS", &BuildProgress, nullptr, nullptr, nullptr},
    {XG_WIDGET_KIND_SEPARATOR, "SEPARATOR", &BuildSeparator, nullptr, nullptr, nullptr},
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
    case Gap::None:             return "OK";
    case Gap::NoPainter:        return "NO_DEFAULT_PAINT";
    case Gap::Blank:            return "BLANK";
    case Gap::IntentionalBlank: return "INTENTIONAL_BLANK";
    default:                    return "?";
    }
}

/* ── 公共导出：宿主样式 ─────────────────────────────────────────────────── */

XgStatus InstallHostStyles(bool demoStaleExemption) {
    return installHostStyles(demoStaleExemption);
}

void UninstallHostStyles() {
    uninstallHostStyles();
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
