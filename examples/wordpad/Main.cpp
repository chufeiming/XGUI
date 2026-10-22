/*==============================================================================
 *  XGUI — 示例应用：wordpad（文档编辑器）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   examples（示例应用） / wordpad / main（应用入口）
 *  职责:   装配文档编辑器：多标签、工具栏、富文本结构、查找替换、分页、RTF/HTML 导出
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **与纯文本文档共用底层编辑核心**（26 篇 §5.2）：纯文本编辑（光标/选区/
 *      撤销栈/查找替换）直接复用 `examples/textpad/TextDocument.h` 与 Component
 *      的 `XgFindReplace`（**不复制**）；本示例私有的只有**富文本结构**
 *      （段落 + run + 嵌入对象表）与**导出**（RTF/HTML，最小自研）。
 *
 *      **验收对应**（26 篇 §5.2）：
 *        ① 富文本排版黄金快照（中西混排 + 混排对齐） —— 导出 HTML 后逐项断言
 *           （段落对齐、run 样式、嵌入对象 img 标签），落盘 HTML/RTF 全文；
 *        ② 查找替换契约 —— 走 Component 的 FindReplace（共用编辑核心）；
 *        ③ 分页布局性能进基准 —— 大文档分页耗时实测。
 *
 *      **离屏可跑**：不需要 DISPLAY。
 *------------------------------------------------------------------------------
 *  依赖:   Component/FindReplace（机制）+ XGUI 公共面（widget/layout/platform）
 *          + examples/textpad/TextDocument.h（**共用的编辑核心**）
 *          + 本示例私有的 RichDoc.h
 *  导出:   main
 *  不变量: 自检失败数必须为 0
 *  线程:   单线程（主线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架（E5 示例批次 B4）
 *      2026-10-21  rev2  实现：富文本模型、run 契约、嵌入对象、查找替换（共用
 *                       编辑核心）、分页、RTF/HTML 导出、标签页、导出产物落盘
 *============================================================================*/
#include "RichDoc.h"

#include "../textpad/TextDocument.h"  // 共用的底层编辑核心（26 篇 §5.2）
#include "Component/FindReplace/FindReplace.h"
#include "AppShell.h"
#include "FileIO.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Widget/Edit.h"
#include "XGUI/Widget/StatusBar.h"
#include "XGUI/Widget/Tabs.h"
#include "XGUI/Widget/Toolbar.h"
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

/* ── 查找替换的文档适配器（桥到共用的编辑核心） ────────────────────────── */

/// 适配器宿主。
struct FindHost {
    textpad::TextDocument* doc = nullptr;
};

/// 问文档长度。
XgStatus AskLength(void* user, size_t* outLength) {
    FindHost* host = static_cast<FindHost*>(user);
    if (host == nullptr || host->doc == nullptr || outLength == nullptr) {
        return XG_BAD_PARAM;
    }
    *outLength = host->doc->Length();
    return XG_OK;
}

/// 读一段文本。
XgStatus ReadText(void* user, size_t offset, size_t count, char* out) {
    FindHost* host = static_cast<FindHost*>(user);
    if (host == nullptr || host->doc == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const std::string& all = host->doc->Text();
    if (offset > all.size()) {
        return XG_RANGE;
    }
    const size_t n = (count > all.size() - offset) ? all.size() - offset : count;
    if (n > 0) {
        std::memcpy(out, all.data() + offset, n);
    }
    return XG_OK;
}

/// 写一段文本。
XgStatus WriteText(void* user, size_t offset, size_t count, const char* text) {
    FindHost* host = static_cast<FindHost*>(user);
    if (host == nullptr || host->doc == nullptr) {
        return XG_BAD_PARAM;
    }
    const std::string replacement = (text != nullptr) ? std::string(text) : std::string();
    host->doc->ReplaceRange(host->doc->PositionOf(offset),
                            host->doc->PositionOf(offset + count), replacement);
    return XG_OK;
}

/* ── 场景结果 ────────────────────────────────────────────────────────────── */

/// 场景产出。
struct ScenarioResult {
    int32_t paragraphs = 0;      ///< 段落数
    int32_t runs = 0;            ///< run 数
    int32_t objects = 0;         ///< 嵌入对象数
    int32_t pages = 0;           ///< 分页数
    int32_t replaceCount = 0;    ///< 替换次数
    int32_t findHits = 0;        ///< 查找命中数
    int32_t htmlBytes = 0;       ///< HTML 导出字节数
    int32_t rtfBytes = 0;        ///< RTF 导出字节数
    int32_t charCount = 0;       ///< 纯文本字符数
    int64_t paginateMicros = 0;  ///< 分页耗时（微秒）
};

/* ── UI 装配 ─────────────────────────────────────────────────────────────── */

/// 装配结果。
struct Ui {
    XgWidget root = XG_HANDLE_NULL;
    XgTabs tabs = XG_HANDLE_NULL;
    XgToolbar toolbar = XG_HANDLE_NULL;
    XgWidget editArea = XG_HANDLE_NULL;
    XgStatusBar statusBar = XG_HANDLE_NULL;
    XgLayout layout = XG_HANDLE_NULL;
    int32_t tabCount = 0;
    int32_t toolbarItems = 0;
    int32_t statusSections = 0;
    int32_t childCount = 0;
};

/// 装配：工具栏 + 多标签 + 编辑区 + 状态栏。
bool BuildUi(Ui* ui, const std::string& initialText) {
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
    /* 工具栏。 */
    st = XgWidget_Create(XG_WIDGET_KIND_TOOLBAR, ui->root, &ui->toolbar);
    if (st != XG_OK) {
        return false;
    }
    const char* const kTools[] = {"新建", "打开", "保存", "查找", "导出 HTML", "导出 RTF"};
    for (const char* label : kTools) {
        XgToolbarItemOpts opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.structSize = static_cast<int32_t>(sizeof(XgToolbarItemOpts));
        opts.text = label;
        opts.tooltip = label;
        opts.kind = XG_TOOLBAR_ITEM_KIND_BUTTON;
        opts.flags = XG_TOOLBAR_ITEM_FLAG_NONE;
        int32_t index = 0;
        st = XgToolbar_AddItem(ui->toolbar, &opts, &index);
        if (st != XG_OK) {
            return false;
        }
        ++ui->toolbarItems;
    }
    /* 多标签。 */
    st = XgWidget_Create(XG_WIDGET_KIND_TABS, ui->root, &ui->tabs);
    if (st != XG_OK) {
        return false;
    }
    const char* const kTabs[] = {"文档 1", "文档 2", "文档 3"};
    for (const char* label : kTabs) {
        XgTabOpts opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.structSize = static_cast<int32_t>(sizeof(XgTabOpts));
        opts.label = label;
        opts.page = XG_HANDLE_NULL;
        opts.flags = 0u;
        int32_t index = 0;
        st = XgTabs_AddTab(ui->tabs, &opts, &index);
        if (st != XG_OK) {
            return false;
        }
        ++ui->tabCount;
    }
    /* 编辑区。 */
    st = XgWidget_Create(XG_WIDGET_KIND_EDIT, ui->root, &ui->editArea);
    if (st != XG_OK) {
        return false;
    }
    st = XgEdit_SetText(ui->editArea, initialText.c_str());
    if (st != XG_OK) {
        return false;
    }
    /* 状态栏。 */
    st = XgWidget_Create(XG_WIDGET_KIND_STATUSBAR, ui->root, &ui->statusBar);
    if (st != XG_OK) {
        return false;
    }
    const char* const kSections[] = {"第 1 页", "3 段", "UTF-8"};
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
     *   0×0）⇒ 外壳件的高度只能由应用声明；引擎补齐度量后应改回 basis=0。 */
    const xgsupport::ShellSlot slots[] = {
        {ui->toolbar, 32.0f, 0.0f},    /* 工具栏 */
        {ui->tabs, 28.0f, 0.0f},       /* 文档标签页 */
        {ui->editArea, 0.0f, 1.0f},    /* 编辑区（伸展） */
        {ui->statusBar, 20.0f, 0.0f},  /* 状态栏 */
    };
    st = xgsupport::RegisterShellSlots(ui->layout, slots, 4);
    if (st != XG_OK) {
        return false;
    }

    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 900.0f, 640.0f);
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

/* ── 快照入口（供 tools/xsnapshot 调用） ────────────────────────────────────
 *
 *  **为什么要有这一步**：像素黄金快照台要拍的是**示例自己的界面**，而不是台子
 *  里重抄一遍的界面（重抄 ⇒ 必然漂移 ⇒ 快照测的是台子而不是应用）。本函数把
 *  "装配到可截图状态"这一步单独暴露出来，供台子调用。
 *
 *  **状态定义**：**装配完成、交互场景未跑**的那一刻。
 *
 *  **与 main() 的一致性纪律**：本函数与 main() 的装配步骤必须保持一致；改了一处
 *  必须同步另一处——**漂移会被黄金快照本身抓住**（界面变了 ⇒ 快照哈希变了 ⇒
 *  门禁判红 ⇒ 评审时看得见差异）。
 * ------------------------------------------------------------------------ */

/// 快照用的静态槽位（界面句柄的生命周期到进程结束）。
Ui gSnapshotUi;
std::string gSnapshotDocText;

/// 装配"可截图"状态的应用界面。
///
/// ⚠ `[[maybe_unused]]`：本函数由像素快照台（tools/xsnapshot）调用——快照台
///   **把本文件 include 进自己的翻译单元**，因此在本 TU 里它是"未被使用"的
///   内部链接函数 ⇒ 编译器会因 `-Wunused-function` 报错 ⇒ 显式标注。
[[maybe_unused]] bool BuildSnapshotUi(XgWidget* outRoot, XgLayout* outLayout) {
    /* 固定文本 ⇒ 快照与外部输入无关（可复现）。 */
    gSnapshotDocText = "Rich text sample.\nSecond paragraph.\n";
    if (!BuildUi(&gSnapshotUi, gSnapshotDocText)) {
        return false;
    }
    *outRoot = gSnapshotUi.root;
    *outLayout = gSnapshotUi.layout;
    return true;
}

/* ── 场景 ────────────────────────────────────────────────────────────────── */

/// 跑一遍文档编辑场景。
ScenarioResult RunScenario(wordpad::RichDoc* doc, textpad::TextDocument* core,
                            XgFindReplace* finder, FindHost* host) {
    ScenarioResult result;

    /* ── 富文本结构：段落 + run + 嵌入对象 ─────────────────────────── */
    const int32_t p0 = doc->AddParagraph("Hello 世界，这是一段中西混排的文本。",
                                          wordpad::Align::Left);
    const int32_t p1 = doc->AddParagraph("第二段：居中显示的标题", wordpad::Align::Center);
    const int32_t p2 = doc->AddParagraph("Third paragraph in English.", wordpad::Align::Justify);
    CHECK(p0 == 0);
    CHECK(p1 == 1);
    CHECK(p2 == 2);
    result.paragraphs = doc->ParagraphCount();
    CHECK(result.paragraphs == 3);

    /* run 的坐标系是**字符数**：第 0 段前 5 个字符是 "Hello"。 */
    wordpad::CharStyle bold;
    bold.bold = true;
    bold.sizePt = 14;
    CHECK(doc->AddRun(p0, 0, 5, bold));
    wordpad::CharStyle italic;
    italic.italic = true;
    CHECK(doc->AddRun(p0, 6, 2, italic));  // "世界"
    wordpad::CharStyle underline;
    underline.underline = true;
    CHECK(doc->AddRun(p2, 0, 5, underline));
    result.runs = doc->RunCount();
    CHECK(result.runs == 3);

    /* 越界与重叠必须被拒（run 契约）。 */
    CHECK(!doc->AddRun(p0, 0, 999, bold));   // 越界
    CHECK(!doc->AddRun(p0, 3, 4, bold));     // 与已有 run 重叠
    CHECK(doc->RunCount() == 3);

    /* 嵌入对象（图片）。 */
    const int32_t objectId = doc->AddObject("image", "assets/logo.png", 64, 64);
    CHECK(objectId == 0);
    CHECK(doc->AttachObject(p1, objectId));
    result.objects = doc->ObjectCount();
    CHECK(result.objects == 1);

    /* ── 查找替换（**共用底层编辑核心**：textpad 的 TextDocument + Component） ── */
    core->SetText(doc->PlainText());
    if (finder != nullptr && host != nullptr) {
        XgFindReplaceOptions opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.matchCase = true;
        opts.wholeWord = false;
        opts.useRegex = false;
        XgStatus st = XgFindReplace_SetOptions(finder, &opts);
        CHECK(st == XG_OK);
        st = XgFindReplace_SetQuery(finder, "paragraph", "P");
        CHECK(st == XG_OK);
        /* 先查后替（顺序反了就会出现"替换完再查当然查不到"的假失败）。 */
        XgFindReplaceMatch match;
        std::memset(&match, 0, sizeof(match));
        st = XgFindReplace_FindNext(finder, 0, &match);
        CHECK(st == XG_OK);
        result.findHits = 1;
        int32_t replaced = 0;
        st = XgFindReplace_ReplaceAll(finder, "P", &replaced);
        CHECK(st == XG_OK);
        result.replaceCount = replaced;
        CHECK(replaced == 1);
        CHECK(core->Text().find("Third P in English.") != std::string::npos);
    }
    result.charCount = wordpad::RichDoc::CharCount(core->Text());

    /* ── 分页 ───────────────────────────────────────────────────────── */
    const int32_t kLinesPerPage = 2;
    result.pages = doc->Paginate(kLinesPerPage);
    CHECK(result.pages == 2);  // 3 段、每页 2 行 ⇒ 2 页
    CHECK(doc->Paginate(0) == 0);
    const std::vector<int32_t> pageCounts = doc->PageParagraphCounts(kLinesPerPage);
    CHECK(pageCounts.size() == 2);
    if (pageCounts.size() == 2) {
        CHECK(pageCounts[0] == 2);
        CHECK(pageCounts[1] == 1);
    }

    /* ── 导出（RTF/HTML；只出不进） ─────────────────────────────────── */
    const std::string html = doc->ExportHtml();
    const std::string rtf = doc->ExportRtf();
    result.htmlBytes = static_cast<int32_t>(html.size());
    result.rtfBytes = static_cast<int32_t>(rtf.size());
    CHECK(html.find("<!DOCTYPE html>") != std::string::npos);
    CHECK(html.find("text-align:center") != std::string::npos);
    CHECK(html.find("font-weight:bold") != std::string::npos);
    CHECK(html.find("font-style:italic") != std::string::npos);
    CHECK(html.find("text-decoration:underline") != std::string::npos);
    CHECK(html.find("<img src=\"assets/logo.png\"") != std::string::npos);
    CHECK(html.find("&lt;") == std::string::npos);  // 文本里没有需要转义的尖括号
    CHECK(rtf.find("{\\rtf1") == 0);
    CHECK(rtf.find("\\qc") != std::string::npos);   // 居中
    CHECK(rtf.find("\\qj") != std::string::npos);   // 两端对齐
    CHECK(rtf.find("\\b ") != std::string::npos);    // 加粗
    CHECK(rtf.find("\\i ") != std::string::npos);    // 倾斜
    CHECK(rtf.find("\\par") != std::string::npos);

    /* ── 分页性能 ───────────────────────────────────────────────────── */
    wordpad::RichDoc big;
    for (int32_t i = 0; i < 2000; ++i) {
        big.AddParagraph("第 " + std::to_string(i) + " 段：performance probe paragraph.");
    }
    const auto t0 = std::chrono::steady_clock::now();
    const int32_t bigPages = big.Paginate(40);
    const auto t1 = std::chrono::steady_clock::now();
    result.paginateMicros =
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
    CHECK(bigPages == 50);  // 2000 段 / 每页 40 段
    return result;
}

/* ── 入口 ────────────────────────────────────────────────────────────────── */

void PrintUsage() {
    std::printf("usage: xgui_example_wordpad [--out=<path>]\n");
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
            std::printf("[wordpad] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }

    XgPlatformOptions platformOpts;
    std::memset(&platformOpts, 0, sizeof(platformOpts));
    platformOpts.structSize = static_cast<int32_t>(sizeof(XgPlatformOptions));
    platformOpts.appName = "XGUI WordPad";
    const XgStatus platformStatus = XgPlatform_Initialize(&platformOpts);
    CHECK(platformStatus == XG_OK);

    /* ── 模型 ─────────────────────────────────────────────────────────── */
    wordpad::RichDoc doc;
    textpad::TextDocument core;  // 共用的底层编辑核心
    XgFindReplace* finder = nullptr;
    XgStatus st = XgFindReplace_Create(&finder);
    CHECK(st == XG_OK);
    FindHost host;
    host.doc = &core;
    XgFindReplaceDocument adapter;
    std::memset(&adapter, 0, sizeof(adapter));
    adapter.structSize = static_cast<int32_t>(sizeof(XgFindReplaceDocument));
    adapter.user = &host;
    adapter.askLength = &AskLength;
    adapter.readText = &ReadText;
    adapter.writeText = &WriteText;
    st = XgFindReplace_SetDocument(finder, &adapter);
    CHECK(st == XG_OK);

    const ScenarioResult scenario = RunScenario(&doc, &core, finder, &host);

    /* ── UI ───────────────────────────────────────────────────────────── */
    Ui ui;
    CHECK(BuildUi(&ui, doc.PlainText()));
    CHECK(ui.tabCount == 3);
    CHECK(ui.toolbarItems == 6);
    CHECK(ui.statusSections == 3);
    CHECK(ui.childCount == 4);
    const std::string layoutText = LayoutDump(ui.layout, ui.root);

    /* ── 产物 ─────────────────────────────────────────────────────────── */
    Text dump;
    dump.Head("app");
    dump.Key("name", "wordpad");
    dump.Head("model");
    dump.Key("paragraphs", static_cast<int64_t>(scenario.paragraphs));
    dump.Key("runs", static_cast<int64_t>(scenario.runs));
    dump.Key("objects", static_cast<int64_t>(scenario.objects));
    dump.Key("plain_chars", static_cast<int64_t>(scenario.charCount));
    dump.Head("find");
    dump.Key("hits", static_cast<int64_t>(scenario.findHits));
    dump.Key("replaced", static_cast<int64_t>(scenario.replaceCount));
    dump.Head("page");
    dump.Key("pages", static_cast<int64_t>(scenario.pages));
    dump.Key("paginate_us", scenario.paginateMicros);
    dump.Head("export");
    dump.Key("html_bytes", static_cast<int64_t>(scenario.htmlBytes));
    dump.Key("rtf_bytes", static_cast<int64_t>(scenario.rtfBytes));
    dump.Head("ui");
    dump.Key("tabs", static_cast<int64_t>(ui.tabCount));
    dump.Key("toolbar_items", static_cast<int64_t>(ui.toolbarItems));
    dump.Key("status_sections", static_cast<int64_t>(ui.statusSections));
    dump.Key("root_children", static_cast<int64_t>(ui.childCount));
    dump.Key("layout_dump_bytes", static_cast<int64_t>(layoutText.size()));
    dump.Head("checks");
    dump.Key("checks", static_cast<int64_t>(gChecks));
    dump.Key("failures", static_cast<int64_t>(gFailures));

    /* 导出物另存（供人工复核；不是门禁）。 */
    if (!outPath.empty()) {
        const std::string base = outPath.substr(0, outPath.find_last_of('/'));
        const std::string stem = outPath.substr(outPath.find_last_of('/') + 1);
        const std::string htmlPath = base + "/" + stem + ".html";
        const std::string rtfPath = base + "/" + stem + ".rtf";
        (void)xgsupport::FileWriteText(htmlPath, doc.ExportHtml());
        (void)xgsupport::FileWriteText(rtfPath, doc.ExportRtf());
        const xgsupport::IoStatus io = xgsupport::FileWriteText(outPath, dump.Str());
        if (io != xgsupport::IoStatus::Ok) {
            std::printf("[wordpad] 产物落盘失败：%s\n", outPath.c_str());
            return 3;
        }
    }

    std::printf("[wordpad] 段落 %d，run %d，嵌入对象 %d\n", scenario.paragraphs, scenario.runs,
                scenario.objects);
    std::printf("[wordpad] 查找替换：命中 %d 替换 %d；分页 %d 页（分页耗时 %lldus）\n",
                scenario.findHits, scenario.replaceCount, scenario.pages,
                static_cast<long long>(scenario.paginateMicros));
    std::printf("[wordpad] 导出：HTML %d 字节，RTF %d 字节\n", scenario.htmlBytes,
                scenario.rtfBytes);
    std::printf("[wordpad] 检查 %d 项，失败 %d 项\n", gChecks, gFailures);

    if (finder != nullptr) {
        XgFindReplace_Destroy(finder);
    }
    (void)XgWidget_RequestDestroy(ui.root);
    (void)XgWidget_PumpDeferredDeletes();
    (void)XgWidget_Shutdown();
    (void)XgPlatform_Shutdown();

    return gFailures == 0 ? 0 : 1;
}
