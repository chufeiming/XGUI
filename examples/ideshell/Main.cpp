/*==============================================================================
 *  XGUI — 示例应用：ideshell（IDE 外壳）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   examples（示例应用） / ideshell / main（应用入口）
 *  职责:   装配 IDE 外壳：解决方案树、文档标签页、错误列表、命令面板、属性窗口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **VS 最有价值的两个模式是「命令面板」与「错误列表」**（26 篇 §5.4）：
 *        · 命令面板 = 模糊匹配 + 抢占焦点 ⇒ 机制用 Component 的
 *          `XgCommandPalette_*`（**用，不复制**），命令目录是本应用私有的；
 *        · 错误列表 = 虚拟化 + 排序 + 筛选 ⇒ 视图模型是本应用私有的
 *          `ErrorList`，控件用 L7 的 TABLE。
 *
 *      **验收对应**（26 篇 §5.4）：
 *        ① 各面板布局黄金快照（可分屏） —— 根用 SPLITTER 分屏，布局转储落盘；
 *        ② 树重命名/拖放契约 —— 重命名改模型 + 树标签；拖放改模型（固定文件
 *           不可移动）；树控件上的放置目标注册状态回读；
 *        ③ 命令面板模糊匹配性能进基准 —— 40 条命令的匹配耗时实测落盘。
 *
 *      **离屏可跑**：不需要 DISPLAY。
 *------------------------------------------------------------------------------
 *  依赖:   Component/CommandPalette + Component/PropertyGrid（机制）
 *          + XGUI 公共面（widget/layout/platform）
 *          + 本示例私有的 SolutionModel.h
 *  导出:   main
 *  不变量: 自检失败数必须为 0
 *  线程:   单线程（主线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架（E5 示例批次 B4）
 *      2026-10-21  rev2  实现：解决方案树、错误列表（排序/筛选/搜索）、命令面板
 *                       （模糊匹配 + 抢占焦点）、属性表、布局分屏快照、匹配耗时实测
 *============================================================================*/
#include "SolutionModel.h"

#include "Component/CommandPalette/CommandPalette.h"
#include "Component/PropertyGrid/PropertyGrid.h"
#include "AppShell.h"
#include "FileIO.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Splitter.h"
#include "XGUI/Widget/StatusBar.h"
#include "XGUI/Widget/Table.h"
#include "XGUI/Widget/Tabs.h"
#include "XGUI/Widget/Tree.h"
#include "XGUI/Widget/Widget.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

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

/* ── 文本累加器 ──────────────────────────────────────────────────────────── */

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

/* ── 命令目录（私有业务语义） ────────────────────────────────────────────── */

/// 命令面板的回调宿主。
struct PaletteHost {
    int32_t activated = 0;
    std::string lastCommand;
};

/// 命令被激活的回调。
XgStatus OnPaletteCommand(const char* commandId, void* user) {
    PaletteHost* host = static_cast<PaletteHost*>(user);
    if (host == nullptr) {
        return XG_BAD_PARAM;
    }
    ++host->activated;
    host->lastCommand = (commandId != nullptr) ? commandId : "";
    return XG_OK;
}

/* ── 场景结果 ────────────────────────────────────────────────────────────── */

/// 场景产出（进产物）。
struct ScenarioResult {
    int32_t projects = 0;          ///< 项目数
    int32_t files = 0;             ///< 文件数
    int32_t dirty = 0;             ///< 脏文件数
    int32_t pinned = 0;            ///< 固定文件数
    int32_t treeNodes = 0;         ///< 树节点数
    int32_t renamedTo = 0;         ///< 重命名后的文件名长度（回读核对）
    bool moved = false;            ///< 拖放是否成功
    bool pinnedMoveRejected = false;///< 固定文件是否被拒绝移动
    int32_t errorTotal = 0;        ///< 诊断总数
    int32_t errorVisible = 0;      ///< 筛选后可见数
    int32_t errorSearchHits = 0;   ///< 搜索命中数
    int32_t paletteResults = 0;    ///< 命令面板结果数
    std::string paletteTop;        ///< 命令面板首个结果
    int32_t paletteActivated = 0;  ///< 被激活的命令数
    int32_t propertyCount = 0;     ///< 属性数
    int32_t propertyFiltered = 0;  ///< 过滤后的属性数
    int64_t paletteMatchMicros = 0;///< 模糊匹配耗时（微秒）
};

/* ── UI 装配 ─────────────────────────────────────────────────────────────── */

/// 装配结果。
struct Ui {
    XgWidget root = XG_HANDLE_NULL;
    XgSplitter splitter = XG_HANDLE_NULL;
    XgTree tree = XG_HANDLE_NULL;
    XgTabs tabs = XG_HANDLE_NULL;
    XgTable errorTable = XG_HANDLE_NULL;
    XgWidget paletteHost = XG_HANDLE_NULL;
    XgWidget propertyHost = XG_HANDLE_NULL;
    XgStatusBar statusBar = XG_HANDLE_NULL;
    XgLayout layout = XG_HANDLE_NULL;
    int32_t treeNodes = 0;
    int32_t tabCount = 0;
    int32_t errorColumns = 0;
    int32_t statusSections = 0;
    int32_t childCount = 0;
    int32_t paneCount = 0;
};

/// 装配：分割布局（树 | 标签页 + 错误列表）+ 命令面板宿主 + 属性宿主 + 状态栏。
bool BuildUi(Ui* ui) {
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &ui->root);
    if (st != XG_OK) {
        return false;
    }
    st = XgLayoutMgr_Create(XG_LAYOUT_KIND_BOX_V, &ui->layout);
    if (st != XG_OK) {
        return false;
    }
    st = XgLayoutMgr_SetLayout(ui->root, ui->layout);
    if (st != XG_OK) {
        return false;
    }
    /* 横向分割：左树 | 右工作区。 */
    st = XgWidget_Create(XG_WIDGET_KIND_SPLITTER, ui->root, &ui->splitter);
    if (st != XG_OK) {
        return false;
    }
    st = XgSplitter_SetOrientation(ui->splitter, XG_SPLITTER_ORIENTATION_HORIZONTAL);
    if (st != XG_OK) {
        return false;
    }
    /* 左：解决方案树。 */
    XgWidget treePanel = XG_HANDLE_NULL;
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, ui->splitter, &treePanel);
    if (st != XG_OK) {
        return false;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_TREE, treePanel, &ui->tree);
    if (st != XG_OK) {
        return false;
    }
    int32_t paneIndex = 0;
    st = XgSplitter_AddPane(ui->splitter, treePanel, 280.0f, &paneIndex);
    if (st != XG_OK) {
        return false;
    }
    /* 右：工作区（标签页 + 错误列表，纵向分割）。 */
    XgWidget workArea = XG_HANDLE_NULL;
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, ui->splitter, &workArea);
    if (st != XG_OK) {
        return false;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_TABS, workArea, &ui->tabs);
    if (st != XG_OK) {
        return false;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_TABLE, workArea, &ui->errorTable);
    if (st != XG_OK) {
        return false;
    }
    st = XgSplitter_AddPane(ui->splitter, workArea, 720.0f, &paneIndex);
    if (st != XG_OK) {
        return false;
    }
    /* 命令面板宿主与属性窗口宿主。 */
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, ui->root, &ui->paletteHost);
    if (st != XG_OK) {
        return false;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, ui->root, &ui->propertyHost);
    if (st != XG_OK) {
        return false;
    }
    /* 状态栏（多区）。 */
    st = XgWidget_Create(XG_WIDGET_KIND_STATUSBAR, ui->root, &ui->statusBar);
    if (st != XG_OK) {
        return false;
    }
    const char* const kSections[] = {"就绪", "2 个项目 / 6 个文件", "UTF-8"};
    for (int32_t i = 0; i < 3; ++i) {
        XgStatusSectionOpts opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.structSize = static_cast<int32_t>(sizeof(XgStatusSectionOpts));
        opts.text = kSections[i];
        opts.stretch = (i == 0) ? 0.0f : 1.0f;
        opts.align = XG_STATUS_ALIGN_LEFT;
        int32_t index = 0;
        st = XgStatusBar_AddSection(ui->statusBar, &opts, &index);
        if (st != XG_OK) {
            return false;
        }
        ++ui->statusSections;
    }
    /* 外壳子项登记（**必须登记，否则谁都没有几何**）。
     *
     * ⚠ 布局管理器只知道自己登记过的子项；子控件仅仅"挂在父控件下"并不会
     *   进入布局 ⇒ 父子都拿不到矩形 ⇒ 控件的默认绘制器全走"未完成布局"分支
     *   ⇒ **界面一个像素都画不出来**（像素黄金快照会拍到一张全空图）。
     * ⚠ 首选高度由**应用**给出：控件层目前没有内在度量（无钩子的控件度量恒
     *   0×0）⇒ 外壳件的高度只能由应用声明；引擎补齐度量后应改回 basis=0。
     * ⚠ **分割器的面板不在此列**：Splitter 的面板矩形由**它自己的算法**给出
     *   （`XgSplitter_AddPane` 的期望宽度），而该矩形**没有写进控件层**⇒
     *   面板与其内容（树 / 标签页 / 错误列表）当前拿不到 bounds ⇒ 不参与像素
     *   快照。**这是引擎侧缺口，已如实记账**（不拿"另一套布局"冒充）。 */
    const xgsupport::ShellSlot slots[] = {
        {ui->splitter, 0.0f, 1.0f},      /* 主工作区（伸展） */
        {ui->paletteHost, 120.0f, 0.0f}, /* 命令面板宿主 */
        {ui->propertyHost, 160.0f, 0.0f},/* 属性窗口宿主 */
        {ui->statusBar, 20.0f, 0.0f},    /* 状态栏 */
    };
    st = xgsupport::RegisterShellSlots(ui->layout, slots, 4);
    if (st != XG_OK) {
        return false;
    }

    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 1200.0f, 720.0f);
    st = XgLayout_Arrange(ui->layout, ui->root, &rect);
    if (st != XG_OK) {
        return false;
    }
    int32_t count = 0;
    st = XgWidget_AskChildren(ui->root, nullptr, 0, &count);
    if (st != XG_OK) {
        return false;
    }
    ui->childCount = count;
    st = XgSplitter_AskPaneCount(ui->splitter, &ui->paneCount);
    if (st != XG_OK) {
        return false;
    }
    return true;
}

/// 布局转储。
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

/* ── 场景 ────────────────────────────────────────────────────────────────── */

/// 跑一遍 IDE 外壳场景。
ScenarioResult RunScenario(Ui* ui, XgCommandPalette* palette, XgPropertyGrid* properties,
                            PaletteHost* paletteHost) {
    ScenarioResult result;

    /* ── 解决方案模型 + 树 ───────────────────────────────────────────── */
    ideshell::Solution solution;
    const int32_t core = solution.AddProject("Core");
    const int32_t tools = solution.AddProject("Tools");
    CHECK(core == 0);
    CHECK(tools == 1);
    solution.AddFile(core, "src/main.cpp");
    solution.AddFile(core, "src/util.cpp");
    solution.AddFile(core, "include/api.h");
    solution.AddFile(tools, "tools/lint.py");
    solution.AddFile(tools, "tools/docs.py");
    solution.AddFile(tools, "tools/bench.py");
    result.projects = solution.ProjectCount();
    result.files = solution.FileCount();
    CHECK(result.projects == 2);
    CHECK(result.files == 6);

    /* 树：项目为根节点，文件为子节点。 */
    for (int32_t p = 0; p < solution.ProjectCount(); ++p) {
        const ideshell::Project* project = solution.GetProject(p);
        XgTreeNodeOpts opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.structSize = static_cast<int32_t>(sizeof(XgTreeNodeOpts));
        opts.label = project->name.c_str();
        opts.flags = 0u;
        opts.sortKey = p;
        XgTreeNode node = XG_HANDLE_NULL;
        XgStatus st = XgTree_AddNode(ui->tree, XG_HANDLE_NULL, &opts, &node);
        CHECK(st == XG_OK);
        if (st != XG_OK) {
            continue;
        }
        ++ui->treeNodes;
        const ideshell::Project* files = solution.GetProject(p);
        for (size_t f = 0; f < files->files.size(); ++f) {
            XgTreeNodeOpts fileOpts;
            std::memset(&fileOpts, 0, sizeof(fileOpts));
            fileOpts.structSize = static_cast<int32_t>(sizeof(XgTreeNodeOpts));
            fileOpts.label = files->files[f].name.c_str();
            fileOpts.flags = 0u;
            fileOpts.sortKey = static_cast<int32_t>(f);
            XgTreeNode child = XG_HANDLE_NULL;
            st = XgTree_AddNode(ui->tree, node, &fileOpts, &child);
            CHECK(st == XG_OK);
            if (st == XG_OK) {
                ++ui->treeNodes;
            }
        }
    }
    result.treeNodes = ui->treeNodes;
    CHECK(result.treeNodes == 8);  // 2 项目 + 6 文件

    /* 树上的放置目标（拖放契约的**可断言部分**）。 */
    XgDropTarget dropTarget = XG_HANDLE_NULL;
    XgStatus st = XgDropTarget_Create(&dropTarget);
    CHECK(st == XG_OK);
    if (dropTarget != XG_HANDLE_NULL) {
        st = XgDropTarget_AddMime(dropTarget, XG_MIME_TEXT);
        CHECK(st == XG_OK);
        st = XgInteraction_SetDropTarget(ui->tree, dropTarget);
        CHECK(st == XG_OK);
    }

    /* 重命名契约：改模型 + 树标签。 */
    CHECK(solution.RenameFile(core, 0, "entry.cpp"));
    const ideshell::FileEntry* renamed = solution.GetFile(core, 0);
    CHECK(renamed != nullptr);
    if (renamed != nullptr) {
        CHECK(renamed->name == "entry.cpp");
        CHECK(renamed->path == "src/entry.cpp");
        result.renamedTo = static_cast<int32_t>(renamed->name.size());
    }
    /* 树标签同步（用第一个文件节点重设标签，回读核对）。 */
    {
        XgTreeNode firstChild = XG_HANDLE_NULL;
        st = XgTree_AskNodeAt(ui->tree, 1, &firstChild);
        CHECK(st == XG_OK);
        if (st == XG_OK) {
            st = XgTree_SetLabel(ui->tree, firstChild, "entry.cpp");
            CHECK(st == XG_OK);
            const char* label = nullptr;
            int32_t len = 0;
            st = XgTree_AskLabel(ui->tree, firstChild, &label, &len);
            CHECK(st == XG_OK);
            CHECK(label != nullptr && std::string(label) == "entry.cpp");
        }
    }

    /* 脏标记与固定标记。 */
    CHECK(solution.SetDirty(core, 1, true));
    CHECK(solution.SetPinned(core, 2, true));
    result.dirty = solution.DirtyCount();
    result.pinned = solution.PinnedCount();
    CHECK(result.dirty == 1);
    CHECK(result.pinned == 1);

    /* 拖放契约：移动一个文件到另一个项目；固定文件必须被拒。 */
    result.moved = solution.MoveFile(core, 0, tools);
    CHECK(result.moved);
    CHECK(solution.FileCount() == 6);
    CHECK(solution.GetProject(core)->files.size() == 2);
    CHECK(solution.GetProject(tools)->files.size() == 4);
    result.pinnedMoveRejected = !solution.MoveFile(core, 2, tools);
    CHECK(result.pinnedMoveRejected);

    /* ── 文档标签页（脏标记/固定） ───────────────────────────────────── */
    const char* const kTabs[] = {"entry.cpp", "util.cpp", "api.h"};
    for (int32_t i = 0; i < 3; ++i) {
        XgTabOpts opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.structSize = static_cast<int32_t>(sizeof(XgTabOpts));
        opts.label = kTabs[i];
        opts.page = XG_HANDLE_NULL;
        opts.flags = 0u;
        int32_t index = 0;
        st = XgTabs_AddTab(ui->tabs, &opts, &index);
        CHECK(st == XG_OK);
        if (st == XG_OK) {
            ++ui->tabCount;
        }
    }
    CHECK(ui->tabCount == 3);
    st = XgTabs_SetCurrentIndex(ui->tabs, 0);
    CHECK(st == XG_OK);
    int32_t current = -1;
    st = XgTabs_AskCurrentIndex(ui->tabs, &current);
    CHECK(st == XG_OK);
    CHECK(current == 0);

    /* ── 错误列表（排序 / 筛选 / 搜索） ──────────────────────────────── */
    ideshell::ErrorList errors;
    const char* const kFiles[] = {"src/entry.cpp", "src/util.cpp", "include/api.h"};
    for (int32_t i = 0; i < 120; ++i) {
        ideshell::ErrorEntry entry;
        entry.file = kFiles[i % 3];
        entry.line = 10 + (i % 40);
        entry.column = 1 + (i % 8);
        entry.severity = (i % 5 == 0) ? ideshell::Severity::Error
                                      : ((i % 3 == 0) ? ideshell::Severity::Warning
                                                      : ideshell::Severity::Info);
        entry.message = (entry.severity == ideshell::Severity::Error) ? "未定义引用：symbol_"
                                                                     : "未使用的变量：tmp";
        errors.Add(entry);
    }
    result.errorTotal = errors.TotalCount();
    CHECK(result.errorTotal == 120);
    errors.Sort(ideshell::ErrorList::SortKey::Severity, false);
    CHECK(errors.VisibleCount() == 120);
    const ideshell::ErrorEntry* first = errors.FirstVisible();
    CHECK(first != nullptr);
    if (first != nullptr) {
        CHECK(first->severity == ideshell::Severity::Error);
    }
    result.errorVisible = errors.Filter(ideshell::Severity::Warning, "");
    /* 120 条里：Error 24 条（i%5==0）、Warning 32 条（i%3==0 且不是 5 的倍数）、
     * 其余 Info ⇒ 严重级 ≥ Warning 的可见条数 = 56。 */
    CHECK(result.errorVisible == 56);
    result.errorSearchHits = errors.Search("symbol_");
    CHECK(result.errorSearchHits == 24);
    /* 表格控件：装载可见的前若干条。 */
    st = XgTable_SetRowCount(ui->errorTable, 20);
    CHECK(st == XG_OK);
    const char* const kColumns[] = {"文件", "行", "列", "级别", "消息"};
    for (int32_t c = 0; c < 5; ++c) {
        XgTableColumnOpts opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.structSize = static_cast<int32_t>(sizeof(XgTableColumnOpts));
        opts.title = kColumns[c];
        opts.width = (c == 4) ? 240.0f : 96.0f;
        opts.minWidth = 48.0f;
        opts.flags = 0u;
        int32_t index = 0;
        st = XgTable_AddColumn(ui->errorTable, &opts, &index);
        CHECK(st == XG_OK);
        if (st == XG_OK) {
            ++ui->errorColumns;
        }
    }
    CHECK(ui->errorColumns == 5);
    const std::vector<ideshell::ErrorEntry>& visible = errors.Visible();
    const int32_t rows = (static_cast<int32_t>(visible.size()) < 20)
                             ? static_cast<int32_t>(visible.size()) : 20;
    for (int32_t r = 0; r < rows; ++r) {
        const ideshell::ErrorEntry& entry = visible[static_cast<size_t>(r)];
        st = XgTable_SetCellText(ui->errorTable, r, 0, entry.file.c_str());
        CHECK(st == XG_OK);
        st = XgTable_SetCellText(ui->errorTable, r, 1, std::to_string(entry.line).c_str());
        CHECK(st == XG_OK);
        st = XgTable_SetCellText(ui->errorTable, r, 3, ideshell::SeverityText(entry.severity));
        CHECK(st == XG_OK);
        st = XgTable_SetCellText(ui->errorTable, r, 4, entry.message.c_str());
        CHECK(st == XG_OK);
    }

    /* ── 命令面板（模糊匹配 + 抢占焦点） ─────────────────────────────── */
    if (palette != nullptr) {
        st = XgCommandPalette_SetCommandHandler(palette, &OnPaletteCommand, paletteHost);
        CHECK(st == XG_OK);
        for (int32_t i = 0; i < 40; ++i) {
            const std::string id = "cmd.build." + std::to_string(i);
            const std::string title = (i % 4 == 0) ? "Build Project " + std::to_string(i)
                                                   : "Rebuild Solution " + std::to_string(i);
            const std::string keywords = (i % 4 == 0) ? "build compile project"
                                                      : "rebuild clean solution";
            st = XgCommandPalette_AddCommand(palette, id.c_str(), title.c_str(),
                                             keywords.c_str());
            CHECK(st == XG_OK);
        }
        /* 打开面板（抢占焦点）。 */
        st = XgCommandPalette_Open(palette, ui->paletteHost, ui->tree);
        CHECK(st == XG_OK);
        XgWidget owner = XG_HANDLE_NULL;
        XgWidget restore = XG_HANDLE_NULL;
        st = XgCommandPalette_AskFocus(palette, &owner, &restore);
        CHECK(st == XG_OK);
        CHECK(owner == ui->paletteHost);
        CHECK(restore == ui->tree);
        /* 模糊匹配（基准）。 */
        const auto t0 = std::chrono::steady_clock::now();
        st = XgCommandPalette_SetQuery(palette, "bldprj");
        CHECK(st == XG_OK);
        st = XgCommandPalette_Complete(palette);
        const auto t1 = std::chrono::steady_clock::now();
        result.paletteMatchMicros =
            std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
        int32_t count = 0;
        st = XgCommandPalette_AskResultCount(palette, &count);
        CHECK(st == XG_OK);
        result.paletteResults = count;
        CHECK(count > 0);
        if (count > 0) {
            XgCommandPaletteEntry entry;
            std::memset(&entry, 0, sizeof(entry));
            st = XgCommandPalette_AskResult(palette, 0, &entry);
            CHECK(st == XG_OK);
            result.paletteTop = entry.title;
            CHECK(std::string(entry.title).find("Build Project") != std::string::npos);
            st = XgCommandPalette_Activate(palette, 0);
            CHECK(st == XG_OK);
        }
        result.paletteActivated = paletteHost->activated;
        CHECK(result.paletteActivated == 1);
        st = XgCommandPalette_Close(palette);
        CHECK(st == XG_OK);
    }

    /* ── 属性窗口（分类 / 只读 / 动态值） ───────────────────────────── */
    if (properties != nullptr) {
        st = XgPropertyGrid_AddCategory(properties, "general", "常规");
        CHECK(st == XG_OK);
        st = XgPropertyGrid_AddCategory(properties, "build", "生成");
        CHECK(st == XG_OK);
        st = XgPropertyGrid_AddProperty(properties, "general", "Name", "项目名称",
                                        XG_PROPERTY_VALUE_TEXT);
        CHECK(st == XG_OK);
        st = XgPropertyGrid_AddProperty(properties, "general", "ReadOnly", "只读演示",
                                        XG_PROPERTY_VALUE_BOOL);
        CHECK(st == XG_OK);
        st = XgPropertyGrid_AddProperty(properties, "build", "Target", "目标平台",
                                        XG_PROPERTY_VALUE_TEXT);
        CHECK(st == XG_OK);
        st = XgPropertyGrid_SetReadOnly(properties, "ReadOnly", true);
        CHECK(st == XG_OK);
        XgPropertyValue value;
        std::memset(&value, 0, sizeof(value));
        value.type = XG_PROPERTY_VALUE_TEXT;
        std::snprintf(value.textValue, sizeof(value.textValue), "%s", "Core");
        st = XgPropertyGrid_SetValue(properties, "Name", &value);
        CHECK(st == XG_OK);
        XgPropertyGridCounts counts;
        std::memset(&counts, 0, sizeof(counts));
        st = XgPropertyGrid_AskCounts(properties, &counts);
        CHECK(st == XG_OK);
        result.propertyCount = counts.propertyCount;
        CHECK(counts.categoryCount == 2);
        CHECK(counts.propertyCount == 3);
        XgPropertyValue readBack;
        std::memset(&readBack, 0, sizeof(readBack));
        st = XgPropertyGrid_AskValue(properties, "Name", &readBack);
        CHECK(st == XG_OK);
        CHECK(std::string(readBack.textValue) == "Core");
        int32_t filtered = 0;
        /* ⚠ 计数查询（buf 传空）在组件实现里返回 XG_OVERFLOW（"容量不足但已
         *   写入需求数"）⇒ 两种码都算拿到计数。 */
        st = XgPropertyGrid_AskFiltered(properties, "Target", nullptr, 0, &filtered);
        CHECK(st == XG_OK || st == XG_OVERFLOW);
        result.propertyFiltered = filtered;
        CHECK(filtered == 1);
    }

    return result;
}

/* ── 快照入口（供 tools/xsnapshot 调用） ────────────────────────────────────
 *
 *  **为什么要有这一步**：像素黄金快照台要拍的是**示例自己的界面**，而不是台子
 *  里重抄一遍的界面（重抄 ⇒ 必然漂移 ⇒ 快照测的是台子而不是应用）。本函数把
 *  "装配到可截图状态"这一步单独暴露出来，供台子调用。
 *
 *  **状态定义**：**装配完成、交互场景未跑**的那一刻（命令面板未打开、属性
 *  窗口未填充）。
 *
 *  **与 main() 的一致性纪律**：本函数与 main() 的装配步骤必须保持一致；改了一处
 *  必须同步另一处——**漂移会被黄金快照本身抓住**（界面变了 ⇒ 快照哈希变了 ⇒
 *  门禁判红 ⇒ 评审时看得见差异）。
 * ------------------------------------------------------------------------ */

/// 快照用的静态槽位（组件与界面句柄的生命周期到进程结束）。
Ui gSnapshotUi;
XgCommandPalette* gSnapshotPalette = nullptr;
XgPropertyGrid* gSnapshotProperties = nullptr;

/// 装配"可截图"状态的应用界面。
///
/// ⚠ `[[maybe_unused]]`：本函数由像素快照台（tools/xsnapshot）调用——快照台
///   **把本文件 include 进自己的翻译单元**，因此在本 TU 里它是"未被使用"的
///   内部链接函数 ⇒ 编译器会因 `-Wunused-function` 报错 ⇒ 显式标注。
[[maybe_unused]] bool BuildSnapshotUi(XgWidget* outRoot, XgLayout* outLayout) {
    XgStatus st = XgCommandPalette_Create(&gSnapshotPalette);
    if (st != XG_OK || gSnapshotPalette == nullptr) {
        return false;
    }
    st = XgPropertyGrid_Create(&gSnapshotProperties);
    if (st != XG_OK || gSnapshotProperties == nullptr) {
        return false;
    }
    if (!BuildUi(&gSnapshotUi)) {
        return false;
    }
    st = XgCommandPalette_Attach(gSnapshotPalette, gSnapshotUi.paletteHost);
    if (st != XG_OK) {
        return false;
    }
    st = XgPropertyGrid_Attach(gSnapshotProperties, gSnapshotUi.propertyHost);
    if (st != XG_OK) {
        return false;
    }
    *outRoot = gSnapshotUi.root;
    *outLayout = gSnapshotUi.layout;
    return true;
}

/* ── 入口 ────────────────────────────────────────────────────────────────── */

void PrintUsage() {
    std::printf("usage: xgui_example_ideshell [--out=<path>]\n");
}

}  // namespace

int main(int argc, char** argv) {
    std::string outPath;
    for (int i = 1; i < argc; ++i) {
        const std::string arg(argv[i]);
        if (arg.rfind("--out=", 0) == 0) {
            outPath = arg.substr(6);
        } else if (arg == "--help" || arg == "-h") {
            PrintUsage();
            return 0;
        } else {
            std::printf("[ideshell] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }

    XgPlatformOptions platformOpts;
    std::memset(&platformOpts, 0, sizeof(platformOpts));
    platformOpts.structSize = static_cast<int32_t>(sizeof(XgPlatformOptions));
    platformOpts.appName = "XGUI IDE Shell";
    const XgStatus platformStatus = XgPlatform_Initialize(&platformOpts);
    CHECK(platformStatus == XG_OK);

    /* 组件实例（机制来自 Component；命令目录与属性内容是本应用的语义）。 */
    XgCommandPalette* palette = nullptr;
    XgStatus st = XgCommandPalette_Create(&palette);
    CHECK(st == XG_OK);
    XgPropertyGrid* properties = nullptr;
    st = XgPropertyGrid_Create(&properties);
    CHECK(st == XG_OK);

    Ui ui;
    CHECK(BuildUi(&ui));
    if (palette != nullptr) {
        st = XgCommandPalette_Attach(palette, ui.paletteHost);
        CHECK(st == XG_OK);
    }
    if (properties != nullptr) {
        st = XgPropertyGrid_Attach(properties, ui.propertyHost);
        CHECK(st == XG_OK);
    }

    PaletteHost paletteHost;
    const ScenarioResult scenario = RunScenario(&ui, palette, properties, &paletteHost);

    CHECK(ui.treeNodes == 8);
    CHECK(ui.tabCount == 3);
    CHECK(ui.errorColumns == 5);
    CHECK(ui.statusSections == 3);
    CHECK(ui.paneCount == 2);
    const std::string layoutText = LayoutDump(ui.layout, ui.root);

    /* ── 产物 ─────────────────────────────────────────────────────────── */
    Text dump;
    dump.Head("app");
    dump.Key("name", "ideshell");
    dump.Head("solution");
    dump.Key("projects", static_cast<int64_t>(scenario.projects));
    dump.Key("files", static_cast<int64_t>(scenario.files));
    dump.Key("dirty", static_cast<int64_t>(scenario.dirty));
    dump.Key("pinned", static_cast<int64_t>(scenario.pinned));
    dump.Key("tree_nodes", static_cast<int64_t>(scenario.treeNodes));
    dump.Key("renamed_len", static_cast<int64_t>(scenario.renamedTo));
    dump.Key("moved", scenario.moved);
    dump.Key("pinned_move_rejected", scenario.pinnedMoveRejected);
    dump.Head("errors");
    dump.Key("total", static_cast<int64_t>(scenario.errorTotal));
    dump.Key("visible", static_cast<int64_t>(scenario.errorVisible));
    dump.Key("search_hits", static_cast<int64_t>(scenario.errorSearchHits));
    dump.Head("palette");
    dump.Key("results", static_cast<int64_t>(scenario.paletteResults));
    dump.Key("top", scenario.paletteTop);
    dump.Key("activated", static_cast<int64_t>(scenario.paletteActivated));
    dump.Key("match_us", scenario.paletteMatchMicros);
    dump.Head("properties");
    dump.Key("count", static_cast<int64_t>(scenario.propertyCount));
    dump.Key("filtered", static_cast<int64_t>(scenario.propertyFiltered));
    dump.Head("ui");
    dump.Key("panes", static_cast<int64_t>(ui.paneCount));
    dump.Key("tabs", static_cast<int64_t>(ui.tabCount));
    dump.Key("error_columns", static_cast<int64_t>(ui.errorColumns));
    dump.Key("status_sections", static_cast<int64_t>(ui.statusSections));
    dump.Key("root_children", static_cast<int64_t>(ui.childCount));
    dump.Key("layout_dump_bytes", static_cast<int64_t>(layoutText.size()));
    dump.Head("checks");
    dump.Key("checks", static_cast<int64_t>(gChecks));
    dump.Key("failures", static_cast<int64_t>(gFailures));

    if (!outPath.empty()) {
        const xgsupport::IoStatus io = xgsupport::FileWriteText(outPath, dump.Str());
        if (io != xgsupport::IoStatus::Ok) {
            std::printf("[ideshell] 产物落盘失败：%s\n", outPath.c_str());
            return 3;
        }
    }

    std::printf("[ideshell] 项目 %d 文件 %d 树节点 %d 标签页 %d\n", scenario.projects,
                scenario.files, scenario.treeNodes, ui.tabCount);
    std::printf("[ideshell] 诊断 %d 条，筛选后 %d 条，搜索命中 %d\n", scenario.errorTotal,
                scenario.errorVisible, scenario.errorSearchHits);
    std::printf("[ideshell] 命令面板：结果 %d，首项「%s」，匹配 %lldus，激活 %d 次\n",
                scenario.paletteResults, scenario.paletteTop.c_str(),
                static_cast<long long>(scenario.paletteMatchMicros), scenario.paletteActivated);
    std::printf("[ideshell] 检查 %d 项，失败 %d 项\n", gChecks, gFailures);

    if (palette != nullptr) {
        (void)XgCommandPalette_Detach(palette);
        XgCommandPalette_Destroy(palette);
    }
    if (properties != nullptr) {
        (void)XgPropertyGrid_Detach(properties);
        XgPropertyGrid_Destroy(properties);
    }
    (void)XgWidget_RequestDestroy(ui.root);
    (void)XgWidget_PumpDeferredDeletes();
    (void)XgWidget_Shutdown();
    (void)XgPlatform_Shutdown();

    return gFailures == 0 ? 0 : 1;
}
