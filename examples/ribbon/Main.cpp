/*==============================================================================
 *  XGUI — 示例应用：ribbon（Office 功能区）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   examples（示例应用） / ribbon / main（应用入口）
 *  职责:   装配 Office 功能区：标签页→分组→条目、命令状态绑定、溢出折叠、状态快照
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **机制归 Component，语义归本示例**（26 篇 §2.4）：折叠计算、命令状态
 *      绑定、溢出集合全部由 `src/Component/Ribbon` 提供；本示例定义**自己的
 *      命令语义**（"保存""粘贴""加粗"是什么是本应用的事），并把业务状态变化
 *      通过 `CommandRegistry` **发布**给组件。
 *
 *      **验收对应**（26 篇 §5.1）：
 *        ① 窄/宽两种宽度下的折叠布局黄金快照 —— 宽 1200 与窄 200 两次 Layout，
 *           可见/折叠分组数、折叠分组 id 集合、条目状态全量快照落盘并与
 *           `golden/ribbon.state` 逐字节比对（MATCH / DRIFT 如实报告）；
 *        ② 命令状态变化 ⇒ 视觉与可用性断言 —— 禁用条目 **触发被拒**（XG_BUSY，
 *           命令体不被调用）、启用后触发 **命令体被调用**（计数与 id 核对），
 *           条目状态快照逐项回读核对。
 *
 *      **离屏可跑**：不需要 DISPLAY。
 *------------------------------------------------------------------------------
 *  依赖:   Component/Ribbon（机制）+ XGUI 公共面（widget/layout/platform）
 *          + 本示例私有的 CommandRegistry.h
 *  导出:   main
 *  不变量: 自检失败数必须为 0；黄金比对漂移必须被报出
 *  线程:   单线程（主线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架（E5 示例批次 B4）
 *      2026-10-21  rev2  实现：功能区树、命令状态数据源绑定、宽/窄折叠布局、
 *                       状态快照与黄金比对、触发可用性断言
 *============================================================================*/
#include "CommandRegistry.h"

#include "Component/Ribbon/Ribbon.h"
#include "AppShell.h"
#include "FileIO.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Widget/StatusBar.h"
#include "XGUI/Widget/Widget.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifndef XGUI_RIBBON_GOLDEN
#define XGUI_RIBBON_GOLDEN ""
#endif

namespace {

/* ── 自检计数 ────────────────────────────────────────────────────────────── */

int gChecks = 0;
int gFailures = 0;

void Check(bool cond, const char* expr, const char* file, int line) {
    ++gChecks;
    if (!cond) {
        ++gFailures;
        std::printf("    FAIL %s:%d  %s\n", file, line, expr);
    }
}

#define CHECK(cond) Check((cond), #cond, __FILE__, __LINE__)

/* ── 小工具 ──────────────────────────────────────────────────────────────── */

/// 文本累加器（产物缓冲）。
class Text {
public:
    void Add(const std::string& line) {
        buffer_ += line;
        buffer_ += "\n";
    }
    void Head(const char* section) { Add(std::string("[") + section + "]"); }
    void Key(const char* key, const std::string& value) {
        Add(std::string(key) + " = " + value);
    }
    void Key(const char* key, const char* value) {
        Add(std::string(key) + " = " + (value != nullptr ? value : ""));
    }
    void Key(const char* key, int64_t value) {
        Add(std::string(key) + " = " + std::to_string(value));
    }
    void Key(const char* key, bool value) {
        Add(std::string(key) + " = " + (value ? "1" : "0"));
    }
    const std::string& Str() const { return buffer_; }

private:
    std::string buffer_;
};

/// 条目 id（供组件查询）。
const char* const kItemPaste = "item.paste";
const char* const kItemBold = "item.bold";
const char* const kItemSave = "item.save";

/* ── 命令分发（Component 的命令回调 → 本应用的命令体接口） ───────────────── */

/// 命令回调宿主（借用；生命周期覆盖 Ribbon 使用期）。
struct DispatchHost {
    ribbonapp::CommandDispatcher* dispatcher = nullptr;
};

/// Ribbon 的命令回调：记录一次触发（真实命令体留接口，26 篇 §5.1）。
XgStatus OnRibbonCommand(const char* commandId, const char* itemId, void* user) {
    DispatchHost* host = static_cast<DispatchHost*>(user);
    if (host == nullptr || host->dispatcher == nullptr) {
        return XG_BAD_PARAM;
    }
    host->dispatcher->Record(commandId != nullptr ? commandId : "",
                             itemId != nullptr ? itemId : "");
    return XG_OK;
}

/* ── 状态快照（黄金比对的比对对象） ──────────────────────────────────────── */

/// 一条条目状态（回读自组件，非声称）。
struct ItemSnapshot {
    std::string id;
    std::string kind;
    std::string commandId;
    bool enabled = false;
    bool checked = false;
    bool visible = false;
};

/// 一次折叠布局的结果。
struct FoldSnapshot {
    float availableWidth = 0.0f;
    int32_t visibleGroupCount = 0;
    int32_t overflowGroupCount = 0;
    float contentWidth = 0.0f;
    float overflowWidth = 0.0f;
    std::vector<std::string> overflowIds;
};

/// 状态快照容器。
struct StateSnapshot {
    std::vector<ItemSnapshot> items;
    FoldSnapshot wide;
    FoldSnapshot narrow;
    int32_t triggerCount = 0;
    std::string lastCommand;

    /// 序列化（黄金比对用；**逐行稳定**，不含时间戳与路径）。
    std::string Serialize() const {
        Text out;
        out.Head("fold_wide");
        out.Key("available", static_cast<int64_t>(wide.availableWidth));
        out.Key("visible_groups", static_cast<int64_t>(wide.visibleGroupCount));
        out.Key("overflow_groups", static_cast<int64_t>(wide.overflowGroupCount));
        out.Key("content_width", static_cast<int64_t>(wide.contentWidth));
        out.Key("overflow_width", static_cast<int64_t>(wide.overflowWidth));
        for (const std::string& id : wide.overflowIds) {
            out.Key("overflow_id", id);
        }
        out.Head("fold_narrow");
        out.Key("available", static_cast<int64_t>(narrow.availableWidth));
        out.Key("visible_groups", static_cast<int64_t>(narrow.visibleGroupCount));
        out.Key("overflow_groups", static_cast<int64_t>(narrow.overflowGroupCount));
        out.Key("content_width", static_cast<int64_t>(narrow.contentWidth));
        out.Key("overflow_width", static_cast<int64_t>(narrow.overflowWidth));
        for (const std::string& id : narrow.overflowIds) {
            out.Key("overflow_id", id);
        }
        out.Head("items");
        for (const ItemSnapshot& item : items) {
            out.Add("item " + item.id + " kind=" + item.kind + " enabled=" +
                    (item.enabled ? "1" : "0") + " checked=" + (item.checked ? "1" : "0") +
                    " visible=" + (item.visible ? "1" : "0") + " command=" + item.commandId);
        }
        out.Head("commands");
        out.Key("trigger_count", static_cast<int64_t>(triggerCount));
        out.Key("last_command", lastCommand);
        return out.Str();
    }
};

/// 条目 kind 的稳定文本。
const char* KindText(XgRibbonItemKind kind) {
    switch (kind) {
        case XG_RIBBON_ITEM_BUTTON: return "button";
        case XG_RIBBON_ITEM_TOGGLE: return "toggle";
        case XG_RIBBON_ITEM_SEPARATOR: return "separator";
        default: return "unknown";
    }
}

/// 回读全部条目状态（**回读**，不是声称）。
void SnapshotItems(XgRibbon* ribbon, StateSnapshot* snapshot) {
    snapshot->items.clear();
    /* 条目 id 清单与建树时一一对应（顺序即建树顺序 ⇒ 快照稳定）。 */
    static const char* const kIds[] = {
        "item.paste", "item.cut", "item.copy", "item.save",
        "item.bold", "item.italic", "item.size",
        "item.align.left", "item.sep.paragraph", "item.bullet",
        "item.merge", "item.wrap",
        "item.table.insert", "item.table.pivot",
        "item.chart.column", "item.chart.line"};
    for (const char* id : kIds) {
        XgRibbonItemState state;
        std::memset(&state, 0, sizeof(state));
        if (XgRibbon_AskItemState(ribbon, id, &state) != XG_OK) {
            continue;
        }
        ItemSnapshot item;
        item.id = id;
        item.kind = KindText(state.kind);
        item.commandId = state.commandId;
        item.enabled = state.enabled;
        item.checked = state.checked;
        item.visible = state.visible;
        snapshot->items.push_back(item);
    }
}

/// 做一次折叠布局并取回溢出分组 id。
FoldSnapshot ComputeFold(XgRibbon* ribbon, float availableWidth) {
    FoldSnapshot fold;
    fold.availableWidth = availableWidth;
    XgRibbonLayout layout;
    std::memset(&layout, 0, sizeof(layout));
    if (XgRibbon_Layout(ribbon, availableWidth, &layout) != XG_OK) {
        return fold;
    }
    fold.visibleGroupCount = layout.visibleGroupCount;
    fold.overflowGroupCount = layout.overflowGroupCount;
    fold.contentWidth = layout.contentWidth;
    fold.overflowWidth = layout.overflowWidth;

    int32_t count = 0;
    /* ⚠ 数量查询（buf 传空）在组件实现里返回 **XG_OVERFLOW**（"容量不足但已写入
     *   需求数"），不是 XG_OK ⇒ 两种码都要当作"拿到数量"（组件头对此有口径
     *   不一致：注释说"可空 ⇒ 只取数量"，实现却按容量不足报溢出；已上报）。 */
    const XgStatus countStatus = XgRibbon_AskOverflowGroups(ribbon, nullptr, 0, &count);
    if ((countStatus == XG_OK || countStatus == XG_OVERFLOW) && count > 0) {
        std::vector<char> buffer(static_cast<size_t>(count) * XG_RIBBON_ID_MAX, 0);
        int32_t written = 0;
        if (XgRibbon_AskOverflowGroups(ribbon, buffer.data(), count, &written) == XG_OK) {
            for (int32_t i = 0; i < written; ++i) {
                const char* raw = buffer.data() + static_cast<size_t>(i) * XG_RIBBON_ID_MAX;
                fold.overflowIds.push_back(std::string(raw));
            }
        }
    }
    return fold;
}

/* ── 装配 ────────────────────────────────────────────────────────────────── */

/// 分组描述（建树用）。
struct GroupSpec {
    const char* id;
    const char* label;
    float width;
};

/// 条目描述（建树用）。
struct ItemSpec {
    const char* id;
    const char* label;
    XgRibbonItemKind kind;
    const char* commandId;
};

/// 一个分组及其条目。
struct GroupBuild {
    GroupSpec group;
    std::vector<ItemSpec> items;
};

/// 标签页描述。
struct TabBuild {
    const char* id;
    const char* label;
    std::vector<GroupBuild> groups;
};

/// 装配结果。
struct RibbonApp {
    XgRibbon* ribbon = nullptr;
    ribbonapp::CommandRegistry registry;
    ribbonapp::CommandDispatcher dispatcher;
    DispatchHost host;
    XgWidget root = XG_HANDLE_NULL;
    XgWidget ribbonHost = XG_HANDLE_NULL;
    XgStatusBar statusBar = XG_HANDLE_NULL;
    XgLayout layout = XG_HANDLE_NULL;
    int32_t statusSections = 0;
    int32_t childCount = 0;
};

/// 定义本应用的命令语义（数据源）。
void DefineCommands(ribbonapp::CommandRegistry* registry) {
    registry->Define("app.paste", "粘贴", false, false);
    registry->Define("app.cut", "剪切", false, false);
    registry->Define("app.copy", "复制", false, false);
    registry->Define("app.save", "保存", false, false);
    registry->Define("view.bold", "加粗", true, true);
    registry->Define("view.italic", "倾斜", true, true);
    registry->Define("view.size", "字号", true, false);
    registry->Define("para.align.left", "左对齐", true, true);
    registry->Define("para.bullet", "项目符号", true, true);
    registry->Define("cells.merge", "合并单元格", true, false);
    registry->Define("cells.wrap", "自动换行", true, true);
    registry->Define("table.insert", "插入表格", true, false);
    registry->Define("table.pivot", "数据透视表", false, false);
    registry->Define("chart.column", "柱状图", true, false);
    registry->Define("chart.line", "折线图", true, false);
}

/// 把注册表的状态**发布**给组件（数据源 → 组件的单向绑定）。
void PublishToRibbon(XgRibbon* ribbon, const ribbonapp::CommandRegistry& registry) {
    for (int32_t i = 0; i < registry.Count(); ++i) {
        const ribbonapp::CommandEntry* entry = registry.At(i);
        if (entry == nullptr) {
            continue;
        }
        (void)XgRibbon_SetCommandEnabled(ribbon, entry->id.c_str(), entry->enabled);
        if (entry->toggle) {
            (void)XgRibbon_SetCommandChecked(ribbon, entry->id.c_str(), entry->checked);
        }
    }
}

/// 建功能区树。
bool BuildRibbonTree(XgRibbon* ribbon) {
    const std::vector<TabBuild> tabs = {
        TabBuild{"home", "开始",
                 {GroupBuild{GroupSpec{"clipboard", "剪贴板", 120.0f},
                             {ItemSpec{"item.paste", "粘贴", XG_RIBBON_ITEM_BUTTON, "app.paste"},
                              ItemSpec{"item.cut", "剪切", XG_RIBBON_ITEM_BUTTON, "app.cut"},
                              ItemSpec{"item.copy", "复制", XG_RIBBON_ITEM_BUTTON, "app.copy"},
                              ItemSpec{"item.save", "保存", XG_RIBBON_ITEM_BUTTON, "app.save"}}},
                  GroupBuild{GroupSpec{"font", "字体", 180.0f},
                             {ItemSpec{"item.bold", "加粗", XG_RIBBON_ITEM_TOGGLE, "view.bold"},
                              ItemSpec{"item.italic", "倾斜", XG_RIBBON_ITEM_TOGGLE, "view.italic"},
                              ItemSpec{"item.size", "字号", XG_RIBBON_ITEM_BUTTON, "view.size"}}},
                  GroupBuild{GroupSpec{"paragraph", "段落", 140.0f},
                             {ItemSpec{"item.align.left", "左对齐", XG_RIBBON_ITEM_TOGGLE,
                                       "para.align.left"},
                              ItemSpec{"item.sep.paragraph", "", XG_RIBBON_ITEM_SEPARATOR, nullptr},
                              ItemSpec{"item.bullet", "项目符号", XG_RIBBON_ITEM_TOGGLE,
                                       "para.bullet"}}},
                  GroupBuild{GroupSpec{"cells", "单元格", 100.0f},
                             {ItemSpec{"item.merge", "合并", XG_RIBBON_ITEM_BUTTON, "cells.merge"},
                              ItemSpec{"item.wrap", "自动换行", XG_RIBBON_ITEM_TOGGLE,
                                       "cells.wrap"}}}}},
        TabBuild{"insert", "插入",
                 {GroupBuild{GroupSpec{"table", "表格", 160.0f},
                             {ItemSpec{"item.table.insert", "插入表格", XG_RIBBON_ITEM_BUTTON,
                                       "table.insert"},
                              ItemSpec{"item.table.pivot", "数据透视表", XG_RIBBON_ITEM_BUTTON,
                                       "table.pivot"}}},
                  GroupBuild{GroupSpec{"chart", "图表", 140.0f},
                             {ItemSpec{"item.chart.column", "柱状图", XG_RIBBON_ITEM_BUTTON,
                                       "chart.column"},
                              ItemSpec{"item.chart.line", "折线图", XG_RIBBON_ITEM_BUTTON,
                                       "chart.line"}}}}}};

    for (const TabBuild& tab : tabs) {
        if (XgRibbon_AddTab(ribbon, tab.id, tab.label) != XG_OK) {
            return false;
        }
        for (const GroupBuild& group : tab.groups) {
            if (XgRibbon_AddGroup(ribbon, tab.id, group.group.id, group.group.label) != XG_OK) {
                return false;
            }
            if (XgRibbon_SetGroupWidth(ribbon, group.group.id, group.group.width) != XG_OK) {
                return false;
            }
            for (const ItemSpec& item : group.items) {
                if (XgRibbon_AddItem(ribbon, group.group.id, item.id, item.label, item.kind,
                                     item.commandId) != XG_OK) {
                    return false;
                }
            }
        }
    }
    return XgRibbon_SetActiveTab(ribbon, "home") == XG_OK;
}

/// 装配 UI（功能区宿主 + 文档区 + 状态栏）。
bool BuildUi(RibbonApp* app) {
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &app->root);
    if (st != XG_OK) {
        return false;
    }
    st = XgLayoutMgr_Create(XG_LAYOUT_KIND_BOX_V, &app->layout);
    if (st != XG_OK) {
        return false;
    }
    st = XgLayoutMgr_SetLayout(app->root, app->layout);
    if (st != XG_OK) {
        return false;
    }
    /* 功能区宿主：组件把自己的绘制回调装到这里（机制在 Component）。 */
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, app->root, &app->ribbonHost);
    if (st != XG_OK) {
        return false;
    }
    st = XgRibbon_Attach(app->ribbon, app->ribbonHost);
    if (st != XG_OK) {
        return false;
    }
    /* 文档区（占位面板）。 */
    XgWidget documentArea = XG_HANDLE_NULL;
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, app->root, &documentArea);
    if (st != XG_OK) {
        return false;
    }
    /* 状态栏。 */
    st = XgWidget_Create(XG_WIDGET_KIND_STATUSBAR, app->root, &app->statusBar);
    if (st != XG_OK) {
        return false;
    }
    const char* const kSections[] = {"就绪", "剪贴板：空", "第 1 页"};
    for (int32_t i = 0; i < 3; ++i) {
        XgStatusSectionOpts opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.structSize = static_cast<int32_t>(sizeof(XgStatusSectionOpts));
        opts.text = kSections[i];
        opts.stretch = (i == 0) ? 0.0f : 1.0f;
        opts.align = XG_STATUS_ALIGN_LEFT;
        int32_t index = 0;
        st = XgStatusBar_AddSection(app->statusBar, &opts, &index);
        if (st != XG_OK) {
            return false;
        }
        ++app->statusSections;
    }
    /* 外壳子项登记（**必须登记，否则谁都没有几何**）。
     *
     * ⚠ 布局管理器只知道自己登记过的子项；子控件仅仅"挂在父控件下"并不会
     *   进入布局 ⇒ 父子都拿不到矩形 ⇒ 控件的默认绘制器全走"未完成布局"分支
     *   ⇒ **界面一个像素都画不出来**（像素黄金快照会拍到一张全空图）。
     * ⚠ 首选高度由**应用**给出：控件层目前没有内在度量（无钩子的控件度量恒
     *   0×0）⇒ 外壳件的高度只能由应用声明；引擎补齐度量后应改回 basis=0。 */
    const xgsupport::ShellSlot slots[] = {
        {app->ribbonHost, 120.0f, 0.0f},  /* 功能区（页签条 + 分组区） */
        {documentArea, 0.0f, 1.0f},        /* 文档区（伸展） */
        {app->statusBar, 20.0f, 0.0f},    /* 状态栏 */
    };
    st = xgsupport::RegisterShellSlots(app->layout, slots, 3);
    if (st != XG_OK) {
        return false;
    }

    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 1200.0f, 640.0f);
    st = XgLayout_Arrange(app->layout, app->root, &rect);
    if (st != XG_OK) {
        return false;
    }
    int32_t count = 0;
    st = XgWidget_AskChildren(app->root, nullptr, 0, &count);
    if (st != XG_OK) {
        return false;
    }
    app->childCount = count;
    return true;
}

/// 布局转储（几何快照）。
std::string LayoutDump(XgLayout layout, XgWidget container) {
    int32_t needed = 0;
    (void)XgLayout_Dump(layout, container, nullptr, 0, &needed);
    if (needed <= 0) {
        return std::string();
    }
    std::vector<char> buffer(static_cast<size_t>(needed) + 1u, 0);
    int32_t bytes = 0;
    (void)XgLayout_Dump(layout, container, buffer.data(), static_cast<int32_t>(buffer.size()),
                        &bytes);
    return std::string(buffer.data(), static_cast<size_t>(bytes < 0 ? 0 : bytes));
}

/* ── 快照入口（供 tools/xsnapshot 调用） ────────────────────────────────────
 *
 *  **为什么要有这一步**：像素黄金快照台要拍的是**示例自己的界面**，而不是台子
 *  里重抄一遍的界面（重抄 ⇒ 必然漂移 ⇒ 快照测的是台子而不是应用）。本函数把
 *  "装配到可截图状态"这一步单独暴露出来，供台子调用。
 *
 *  **状态定义**：**装配完成、交互场景未跑**的那一刻（命令状态为默认态：粘贴/
 *  剪切/复制/保存 不可用）。
 *
 *  **与 main() 的一致性纪律**：本函数与 main() 的装配步骤必须保持一致；改了一处
 *  必须同步另一处——**漂移会被黄金快照本身抓住**（界面变了 ⇒ 快照哈希变了 ⇒
 *  门禁判红 ⇒ 评审时看得见差异）。
 * ------------------------------------------------------------------------ */

/// 快照用的静态槽位（功能区实例与命令回调宿主的生命周期到进程结束）。
RibbonApp gSnapshotApp;

/// 装配"可截图"状态的应用界面。
///
/// ⚠ `[[maybe_unused]]`：本函数由像素快照台（tools/xsnapshot）调用——快照台
///   **把本文件 include 进自己的翻译单元**，因此在本 TU 里它是"未被使用"的
///   内部链接函数 ⇒ 编译器会因 `-Wunused-function` 报错 ⇒ 显式标注。
[[maybe_unused]] bool BuildSnapshotUi(XgWidget* outRoot, XgLayout* outLayout) {
    DefineCommands(&gSnapshotApp.registry);
    XgStatus st = XgRibbon_Create(&gSnapshotApp.ribbon);
    if (st != XG_OK || gSnapshotApp.ribbon == nullptr) {
        return false;
    }
    gSnapshotApp.host.dispatcher = &gSnapshotApp.dispatcher;
    st = XgRibbon_SetCommandHandler(gSnapshotApp.ribbon, &OnRibbonCommand, &gSnapshotApp.host);
    if (st != XG_OK) {
        return false;
    }
    if (!BuildRibbonTree(gSnapshotApp.ribbon)) {
        return false;
    }
    /* 状态绑定（默认态）——与 main() 同一路径。 */
    PublishToRibbon(gSnapshotApp.ribbon, gSnapshotApp.registry);
    if (!BuildUi(&gSnapshotApp)) {
        return false;
    }
    *outRoot = gSnapshotApp.root;
    *outLayout = gSnapshotApp.layout;
    return true;
}

/* ── 入口 ────────────────────────────────────────────────────────────────── */

void PrintUsage() {
    std::printf(
        "usage: xgui_example_ribbon [--out=<path>] [--golden=<path>] [--record-golden=<path>]\n"
        "  --out=<path>            产物落盘路径（文本快照）\n"
        "  --golden=<path>         黄金快照路径（默认用构建期内置路径）\n"
        "  --record-golden=<path>  **重录**黄金快照（显式操作；录完请人工复核差异）\n");
}

}  // namespace

int main(int argc, char** argv) {
    std::string outPath;
    std::string goldenPath = XGUI_RIBBON_GOLDEN;
    std::string recordPath;
    for (int i = 1; i < argc; ++i) {
        const std::string arg(argv[i]);
        if (arg.rfind("--out=", 0) == 0) {
            outPath = arg.substr(6);
        } else if (arg.rfind("--golden=", 0) == 0) {
            goldenPath = arg.substr(9);
        } else if (arg.rfind("--record-golden=", 0) == 0) {
            recordPath = arg.substr(16);
        } else if (arg == "--help" || arg == "-h") {
            PrintUsage();
            return 0;
        } else {
            std::printf("[ribbon] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }

    /* ── 平台 ─────────────────────────────────────────────────────────── */
    XgPlatformOptions platformOpts;
    std::memset(&platformOpts, 0, sizeof(platformOpts));
    platformOpts.structSize = static_cast<int32_t>(sizeof(XgPlatformOptions));
    platformOpts.appName = "XGUI Ribbon";
    const XgStatus platformStatus = XgPlatform_Initialize(&platformOpts);
    CHECK(platformStatus == XG_OK);

    /* ── 应用装配 ─────────────────────────────────────────────────────── */
    RibbonApp app;
    DefineCommands(&app.registry);
    CHECK(app.registry.Count() == 15);

    XgStatus st = XgRibbon_Create(&app.ribbon);
    CHECK(st == XG_OK);
    if (app.ribbon == nullptr) {
        std::printf("[ribbon] 功能区创建失败\n");
        return 1;
    }
    app.host.dispatcher = &app.dispatcher;
    st = XgRibbon_SetCommandHandler(app.ribbon, &OnRibbonCommand, &app.host);
    CHECK(st == XG_OK);
    CHECK(BuildRibbonTree(app.ribbon));

    XgRibbonCounts counts;
    std::memset(&counts, 0, sizeof(counts));
    st = XgRibbon_AskCounts(app.ribbon, &counts);
    CHECK(st == XG_OK);
    CHECK(counts.tabCount == 2);
    CHECK(counts.groupCount == 6);
    CHECK(counts.itemCount == 16);

    /* ── 状态绑定：默认态（粘贴/剪切/复制/保存 不可用） ───────────────── */
    PublishToRibbon(app.ribbon, app.registry);
    XgRibbonItemState itemState;
    std::memset(&itemState, 0, sizeof(itemState));
    st = XgRibbon_AskItemState(app.ribbon, kItemPaste, &itemState);
    CHECK(st == XG_OK);
    CHECK(!itemState.enabled);
    CHECK(std::string(itemState.commandId) == "app.paste");

    /* 禁用条目触发 ⇒ 被拒（XG_BUSY）且命令体**不被调用**（可用性断言）。 */
    const int32_t triggersBefore = app.dispatcher.TriggerCount();
    st = XgRibbon_Trigger(app.ribbon, kItemPaste);
    CHECK(st == XG_BUSY);
    CHECK(app.dispatcher.TriggerCount() == triggersBefore);

    /* ── 业务状态变化 ⇒ 重新发布 ⇒ 条目可用性变化 ───────────────────── */
    CHECK(app.registry.SetEnabled("app.paste", true));
    CHECK(app.registry.SetEnabled("app.save", true));
    PublishToRibbon(app.ribbon, app.registry);
    std::memset(&itemState, 0, sizeof(itemState));
    st = XgRibbon_AskItemState(app.ribbon, kItemPaste, &itemState);
    CHECK(st == XG_OK);
    CHECK(itemState.enabled);
    std::memset(&itemState, 0, sizeof(itemState));
    st = XgRibbon_AskItemState(app.ribbon, kItemSave, &itemState);
    CHECK(st == XG_OK);
    CHECK(itemState.enabled);

    /* 两态命令：勾选态变化 ⇒ 回读一致。 */
    CHECK(app.registry.SetChecked("view.bold", true));
    PublishToRibbon(app.ribbon, app.registry);
    std::memset(&itemState, 0, sizeof(itemState));
    st = XgRibbon_AskItemState(app.ribbon, kItemBold, &itemState);
    CHECK(st == XG_OK);
    CHECK(itemState.checked);
    CHECK(itemState.enabled);
    CHECK(itemState.kind == XG_RIBBON_ITEM_TOGGLE);

    /* 启用后触发 ⇒ 命令体被调用（命令 id 与条目 id 都核对）。 */
    st = XgRibbon_Trigger(app.ribbon, kItemBold);
    CHECK(st == XG_OK);
    CHECK(app.dispatcher.TriggerCount() == triggersBefore + 1);
    CHECK(app.dispatcher.LastCommand() == "view.bold");
    CHECK(app.dispatcher.LastItem() == kItemBold);

    /* ── 折叠布局：宽 / 窄 ───────────────────────────────────────────── */
    const float kWideWidth = 1200.0f;
    const float kNarrowWidth = 200.0f;
    StateSnapshot snapshot;
    snapshot.wide = ComputeFold(app.ribbon, kWideWidth);
    snapshot.narrow = ComputeFold(app.ribbon, kNarrowWidth);

    CHECK(snapshot.wide.visibleGroupCount == 4);
    CHECK(snapshot.wide.overflowGroupCount == 0);
    CHECK(snapshot.wide.contentWidth == 540.0f);
    CHECK(snapshot.wide.overflowWidth == 0.0f);

    CHECK(snapshot.narrow.visibleGroupCount == 1);
    CHECK(snapshot.narrow.overflowGroupCount == 3);
    CHECK(snapshot.narrow.contentWidth == 120.0f);
    CHECK(snapshot.narrow.overflowWidth == 420.0f);
    CHECK(snapshot.narrow.overflowIds.size() == 3);
    if (snapshot.narrow.overflowIds.size() == 3) {
        CHECK(snapshot.narrow.overflowIds[0] == "font");
        CHECK(snapshot.narrow.overflowIds[1] == "paragraph");
        CHECK(snapshot.narrow.overflowIds[2] == "cells");
    }
    /* 可见 + 折叠 == 该标签页分组总数（组件不变量）。 */
    CHECK(snapshot.wide.visibleGroupCount + snapshot.wide.overflowGroupCount == 4);
    CHECK(snapshot.narrow.visibleGroupCount + snapshot.narrow.overflowGroupCount == 4);

    SnapshotItems(app.ribbon, &snapshot);
    CHECK(snapshot.items.size() == 16);
    snapshot.triggerCount = app.dispatcher.TriggerCount();
    snapshot.lastCommand = app.dispatcher.LastCommand();

    /* ── UI 装配 ─────────────────────────────────────────────────────── */
    CHECK(BuildUi(&app));
    CHECK(app.statusSections == 3);
    CHECK(app.childCount == 3);
    const std::string layoutText = LayoutDump(app.layout, app.root);

    /* ── 黄金快照比对 ────────────────────────────────────────────────── */
    const std::string stateText = snapshot.Serialize();
    if (!recordPath.empty()) {
        /* 重录：显式操作。录完必须人工复核差异（否则"漂移"会被悄悄吃掉）。 */
        const xgsupport::IoStatus io = xgsupport::FileWriteText(recordPath, stateText);
        CHECK(io == xgsupport::IoStatus::Ok);
        std::printf("[ribbon] 已重录黄金快照：%s\n", recordPath.c_str());
    }
    std::string goldenText;
    bool goldenFound = false;
    bool goldenMatch = false;
    if (!goldenPath.empty()) {
        const xgsupport::IoStatus io = xgsupport::FileReadText(goldenPath, goldenText);
        goldenFound = (io == xgsupport::IoStatus::Ok);
        if (goldenFound) {
            goldenMatch = (goldenText == stateText);
        }
    }
    CHECK(goldenFound);
    CHECK(goldenMatch);

    /* ── 产物 ─────────────────────────────────────────────────────────── */
    Text dump;
    dump.Head("app");
    dump.Key("name", "ribbon");
    dump.Key("status_platform", platformStatus == XG_OK ? "OK" : "FAIL");
    dump.Head("tree");
    dump.Key("tabs", static_cast<int64_t>(counts.tabCount));
    dump.Key("groups", static_cast<int64_t>(counts.groupCount));
    dump.Key("items", static_cast<int64_t>(counts.itemCount));
    dump.Head("fold");
    dump.Key("wide_visible", static_cast<int64_t>(snapshot.wide.visibleGroupCount));
    dump.Key("wide_overflow", static_cast<int64_t>(snapshot.wide.overflowGroupCount));
    dump.Key("narrow_visible", static_cast<int64_t>(snapshot.narrow.visibleGroupCount));
    dump.Key("narrow_overflow", static_cast<int64_t>(snapshot.narrow.overflowGroupCount));
    for (const std::string& id : snapshot.narrow.overflowIds) {
        dump.Key("narrow_overflow_id", id);
    }
    dump.Head("commands");
    dump.Key("defined", static_cast<int64_t>(app.registry.Count()));
    dump.Key("enabled", static_cast<int64_t>(app.registry.EnabledCount()));
    dump.Key("checked", static_cast<int64_t>(app.registry.CheckedCount()));
    dump.Key("trigger_count", static_cast<int64_t>(app.dispatcher.TriggerCount()));
    dump.Key("last_command", app.dispatcher.LastCommand());
    dump.Head("golden");
    dump.Key("path", goldenPath);
    dump.Key("found", goldenFound);
    dump.Key("match", goldenMatch);
    dump.Head("state");
    dump.Add(stateText);
    dump.Head("ui");
    dump.Key("status_sections", static_cast<int64_t>(app.statusSections));
    dump.Key("root_children", static_cast<int64_t>(app.childCount));
    dump.Key("layout_dump_bytes", static_cast<int64_t>(layoutText.size()));
    dump.Head("checks");
    dump.Key("checks", static_cast<int64_t>(gChecks));
    dump.Key("failures", static_cast<int64_t>(gFailures));

    if (!outPath.empty()) {
        const xgsupport::IoStatus io = xgsupport::FileWriteText(outPath, dump.Str());
        if (io != xgsupport::IoStatus::Ok) {
            std::printf("[ribbon] 产物落盘失败：%s\n", outPath.c_str());
            return 3;
        }
    }

    std::printf("[ribbon] 标签页=%d 分组=%d 条目=%d\n", counts.tabCount, counts.groupCount,
                counts.itemCount);
    std::printf("[ribbon] 宽 %d：可见 %d 折叠 %d；窄 %d：可见 %d 折叠 %d\n",
                static_cast<int32_t>(kWideWidth), snapshot.wide.visibleGroupCount,
                snapshot.wide.overflowGroupCount, static_cast<int32_t>(kNarrowWidth),
                snapshot.narrow.visibleGroupCount, snapshot.narrow.overflowGroupCount);
    std::printf("[ribbon] 黄金快照：%s\n", !goldenFound ? "MISSING" : (goldenMatch ? "MATCH" : "DRIFT"));
    std::printf("[ribbon] 检查 %d 项，失败 %d 项\n", gChecks, gFailures);

    /* ── 收尾 ─────────────────────────────────────────────────────────── */
    if (app.ribbon != nullptr) {
        (void)XgRibbon_Detach(app.ribbon);
        XgRibbon_Destroy(app.ribbon);
    }
    (void)XgWidget_RequestDestroy(app.root);
    (void)XgWidget_PumpDeferredDeletes();
    (void)XgWidget_Shutdown();
    (void)XgPlatform_Shutdown();

    return gFailures == 0 ? 0 : 1;
}
