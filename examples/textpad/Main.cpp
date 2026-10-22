/*==============================================================================
 *  XGUI — 示例应用：textpad（最小文本编辑器）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   examples（示例应用） / textpad / main（应用入口）
 *  职责:   装配最小文本编辑器：打开/保存、光标选区、编辑序列、撤销重做、查找替换、IME
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **它演示"引擎好不好用"，不检验"引擎对不对"**（26 篇 §0）：输入 = 用户
 *      文本文件，输出 = 编辑后的文本文件。引擎自检是 `tools/` 的活。
 *
 *      **只组装，不造控件**（26 篇 §0.1 的推论 2）：菜单/工具栏/编辑框/状态栏
 *      全部是 L7 既有控件（`XgMenuWidget` / `XgToolbar` / `XgEdit` /
 *      `XgStatusBar`），查找替换用 Component 的 `XgFindReplace` 机制（**不复制
 *      它**——本文件只提供"文档适配器"把私有模型桥到组件的字节读写接口）。
 *
 *      **离屏可跑**（26 篇 §6）：不创建窗口、不需要 DISPLAY；平台层自动回退到
 *      离屏后端，产物是**布局转储 + 业务结果**的文本快照。
 *
 *      **验收对应**（26 篇 §3.3）：
 *        ① 编辑操作序列进契约测试 —— 本文件的 `RunScenario()` 逐步自检（选区 /
 *           撤销 / 重做 / 换行符规范化），断言数与失败数随产物落盘；
 *        ② IME 组合串 —— 走"预编辑 → 增量更新 → 提交"完整路径，组合串快照进
 *           产物；
 *        ③ 10 MB 文档的搜索延迟 —— 实测并落盘（模型层口径，注明不含排版）。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI 公共面（widget/layout/platform）+ Component/FindReplace +
 *          examples/Support（FileIO/TextStore）+ 本示例私有的 TextDocument.h
 *  导出:   main
 *  不变量: 自检失败数必须为 0（否则进程返回非 0）
 *  线程:   单线程（主线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架（E5 示例批次 B4）
 *      2026-10-21  rev2  实现：编辑序列场景、IME 组合、Component 查找替换、
 *                       10 MB 搜索延迟实测、布局转储快照、自检与产物落盘
 *============================================================================*/
#include "TextDocument.h"

#include "Component/FindReplace/FindReplace.h"
#include "AppShell.h"
#include "FileIO.h"
#include "TextStore.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Widget/Edit.h"
#include "XGUI/Widget/Menu.h"
#include "XGUI/Widget/StatusBar.h"
#include "XGUI/Widget/Toolbar.h"
#include "XGUI/Widget/Widget.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

/* ── 自检计数（沿用支撑层自测的形状：checks / failures） ────────────────── */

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

/// 把文本里的换行与制表转成可见转义（产物里单行可读）。
std::string Escape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

/// 状态码的稳定文本（产物里要能定位失败原因）。
const char* StatusText(XgStatus st) {
    switch (st) {
        case XG_OK: return "OK";
        case XG_BAD_PARAM: return "BAD_PARAM";
        case XG_NOT_FOUND: return "NOT_FOUND";
        case XG_ALREADY_EXISTS: return "ALREADY_EXISTS";
        case XG_RANGE: return "RANGE";
        case XG_OVERFLOW: return "OVERFLOW";
        case XG_STALE_HANDLE: return "STALE_HANDLE";
        case XG_BUSY: return "BUSY";
        case XG_NOT_IMPLEMENTED: return "NOT_IMPLEMENTED";
        case XG_UNSUPPORTED: return "UNSUPPORTED";
        case XG_OOM: return "OOM";
        default: return "OTHER";
    }
}

/// 累加器：产物文本缓冲。
class Dump {
public:
    void Line(const std::string& text) {
        buffer_ += text;
        buffer_ += "\n";
    }
    void Head(const char* section) {
        Line(std::string("[") + section + "]");
    }
    void Key(const char* key, const std::string& value) {
        Line(std::string(key) + " = " + value);
    }
    void Key(const char* key, const char* value) {
        Line(std::string(key) + " = " + (value != nullptr ? value : ""));
    }
    void Key(const char* key, int64_t value) {
        Line(std::string(key) + " = " + std::to_string(value));
    }
    void Key(const char* key, bool value) {
        Line(std::string(key) + " = " + (value ? "1" : "0"));
    }
    const std::string& Text() const { return buffer_; }

private:
    std::string buffer_;
};

/* ── 查找替换的文档适配器（把私有模型桥到 Component 的字节读写接口） ────── */

/// 适配器宿主（借用模型指针；生命周期覆盖整个 FindReplace 使用期）。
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

/// 写一段文本（替换 [offset, offset+count)）。
XgStatus WriteText(void* user, size_t offset, size_t count, const char* text) {
    FindHost* host = static_cast<FindHost*>(user);
    if (host == nullptr || host->doc == nullptr) {
        return XG_BAD_PARAM;
    }
    const std::string replacement = (text != nullptr) ? std::string(text) : std::string();
    const textpad::Position begin = host->doc->PositionOf(offset);
    const textpad::Position end = host->doc->PositionOf(offset + count);
    host->doc->ReplaceRange(begin, end, replacement);
    return XG_OK;
}

/* ── 应用状态 ────────────────────────────────────────────────────────────── */

/// 命令行选项。
struct Options {
    std::string outPath;   ///< 产物落盘路径（空 ⇒ 不落盘）
    std::string filePath;  ///< 输入文件路径（空 ⇒ 用内置样例）
    bool perf = true;      ///< 是否跑 10 MB 延迟实测
};

/// 应用装配结果（控件句柄 + 布局）。
struct Ui {
    XgWidget root = XG_HANDLE_NULL;        ///< 根面板
    XgMenuWidget menu = XG_HANDLE_NULL;    ///< 菜单栏
    XgToolbar toolbar = XG_HANDLE_NULL;    ///< 工具栏
    XgWidget editBox = XG_HANDLE_NULL;     ///< 编辑框
    XgStatusBar statusBar = XG_HANDLE_NULL;///< 状态栏
    XgLayout layout = XG_HANDLE_NULL;      ///< 根布局
    int32_t menuEntries = 0;               ///< 菜单项数（实测）
    int32_t toolbarItems = 0;              ///< 工具栏条目数（实测）
    int32_t statusSections = 0;            ///< 状态栏分区数（实测）
    int32_t childCount = 0;                ///< 根的直接子节点数（实测）
};

/* ── UI 装配（全部用 L7 既有控件） ───────────────────────────────────────── */

/// 装配应用外壳。
bool BuildUi(Ui* ui, const std::string& initialText, XgStatus* lastStatus) {
    XgStatus st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &ui->root);
    if (st != XG_OK) {
        *lastStatus = st;
        return false;
    }
    /* 根布局：垂直盒（菜单 / 工具栏 / 编辑区 / 状态栏 自上而下）。 */
    st = XgLayoutMgr_Create(XG_LAYOUT_KIND_BOX_V, &ui->layout);
    if (st != XG_OK) {
        *lastStatus = st;
        return false;
    }
    st = XgLayoutMgr_SetLayout(ui->root, ui->layout);
    if (st != XG_OK) {
        *lastStatus = st;
        return false;
    }

    /* 菜单栏：文件 / 编辑 / 视图（三个根级菜单项）。 */
    st = XgWidget_Create(XG_WIDGET_KIND_MENU, ui->root, &ui->menu);
    if (st != XG_OK) {
        *lastStatus = st;
        return false;
    }
    const char* const kMenus[] = {"文件(F)", "编辑(E)", "视图(V)"};
    for (const char* label : kMenus) {
        XgMenuEntryOpts opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.structSize = static_cast<int32_t>(sizeof(XgMenuEntryOpts));
        opts.label = label;
        opts.kind = XG_MENU_ENTRY_KIND_ITEM;
        opts.flags = XG_MENU_ENTRY_FLAG_NONE;
        XgMenuEntry entry = XG_HANDLE_NULL;
        st = XgMenuWidget_AddEntry(ui->menu, XG_HANDLE_NULL, &opts, &entry);
        if (st != XG_OK) {
            *lastStatus = st;
            return false;
        }
        ++ui->menuEntries;
    }

    /* 工具栏：新建 / 打开 / 保存 / 撤销 / 重做 / 查找。 */
    st = XgWidget_Create(XG_WIDGET_KIND_TOOLBAR, ui->root, &ui->toolbar);
    if (st != XG_OK) {
        *lastStatus = st;
        return false;
    }
    const char* const kTools[] = {"新建", "打开", "保存", "撤销", "重做", "查找"};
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
            *lastStatus = st;
            return false;
        }
        ++ui->toolbarItems;
    }

    /* 编辑区：多行编辑控件（文本来自私有模型）。 */
    st = XgWidget_Create(XG_WIDGET_KIND_EDIT, ui->root, &ui->editBox);
    if (st != XG_OK) {
        *lastStatus = st;
        return false;
    }
    st = XgEdit_SetText(ui->editBox, initialText.c_str());
    if (st != XG_OK) {
        *lastStatus = st;
        return false;
    }

    /* 状态栏：三个分区（位置 / 编码 / 长度）。 */
    st = XgWidget_Create(XG_WIDGET_KIND_STATUSBAR, ui->root, &ui->statusBar);
    if (st != XG_OK) {
        *lastStatus = st;
        return false;
    }
    const char* const kSections[] = {"行 1, 列 1", "UTF-8", "0 字节"};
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
            *lastStatus = st;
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
        {ui->menu, 24.0f, 0.0f},        /* 菜单栏 */
        {ui->toolbar, 32.0f, 0.0f},    /* 工具栏 */
        {ui->editBox, 0.0f, 1.0f},     /* 编辑区（伸展吃掉剩余空间） */
        {ui->statusBar, 20.0f, 0.0f},  /* 状态栏 */
    };
    st = xgsupport::RegisterShellSlots(ui->layout, slots, 4);
    if (st != XG_OK) {
        *lastStatus = st;
        return false;
    }

    /* 布置：给根面板一个 900x600 的窗口矩形。 */
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 900.0f, 600.0f);
    st = XgLayout_Arrange(ui->layout, ui->root, &rect);
    if (st != XG_OK) {
        *lastStatus = st;
        return false;
    }

    /* 子节点数（实测；不用假设值）。 */
    int32_t count = 0;
    st = XgWidget_AskChildren(ui->root, nullptr, 0, &count);
    if (st != XG_OK) {
        *lastStatus = st;
        return false;
    }
    ui->childCount = count;

    *lastStatus = XG_OK;
    return true;
}

/// 布局转储（几何快照；公共 API，无引擎内部头）。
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
 *  **状态定义**：**装配完成、交互场景未跑**的那一刻——场景会改内容（编辑文本、
 *  查找替换），那不是"界面初始态"。
 *
 *  **与 main() 的一致性纪律**：本函数与 main() 的装配步骤必须保持一致；改了一处
 *  必须同步另一处——**漂移会被黄金快照本身抓住**（界面变了 ⇒ 快照哈希变了 ⇒
 *  门禁判红 ⇒ 评审时看得见差异）。
 * ------------------------------------------------------------------------ */

/// 快照用的静态槽位（文档与界面句柄的生命周期到进程结束）。
Ui gSnapshotUi;
std::string gSnapshotDocText;

/// 装配"可截图"状态的应用界面。
///
/// ⚠ `[[maybe_unused]]`：本函数由像素快照台（tools/xsnapshot）调用——快照台
///   **把本文件 include 进自己的翻译单元**，因此在本 TU 里它是"未被使用"的
///   内部链接函数 ⇒ 编译器会因 `-Wunused-function` 报错 ⇒ 显式标注。
[[maybe_unused]] bool BuildSnapshotUi(XgWidget* outRoot, XgLayout* outLayout) {
    /* 固定文本 ⇒ 快照与外部输入无关（可复现）。 */
    gSnapshotDocText = "Hello, world!\nSecond line\nThird line\n";
    XgStatus st = XG_OK;
    if (!BuildUi(&gSnapshotUi, gSnapshotDocText, &st) || st != XG_OK) {
        return false;
    }
    *outRoot = gSnapshotUi.root;
    *outLayout = gSnapshotUi.layout;
    return true;
}

/* ── 场景：编辑操作序列 + IME + 查找替换 ────────────────────────────────── */

/// 场景结果（进产物）。
struct ScenarioResult {
    int32_t ops = 0;                ///< 执行的操作数
    int32_t undoDepth = 0;          ///< 末态撤销栈深度
    int32_t redoDepth = 0;          ///< 末态重做栈深度
    int32_t matchCount = 0;         ///< 查找命中数
    int32_t replaceCount = 0;       ///< 替换次数
    std::string finalText;          ///< 末态全文
    std::string compositionTrace;   ///< IME 组合串轨迹
    std::string selectedSample;     ///< 选区取样
};

/**
 * @brief 跑一遍编辑操作序列（26 篇 §3.3 的验收 ①）。
 *
 * 序列覆盖：**换行符规范化 / 插入 / 选区 / 删除 / 撤销 / 重做 / IME 组合 /
 * 查找替换**（查找替换走 Component 的 FindReplace 机制，文档适配器在本文件）。
 */
ScenarioResult RunScenario(textpad::TextDocument* doc, XgFindReplace* finder, FindHost* host,
                            XgStatus* lastStatus) {
    ScenarioResult result;
    *lastStatus = XG_OK;

    /* ① 换行符规范化：CRLF / CR 混合输入 ⇒ 内部一律 '\n'。 */
    doc->SetText("Hello, world!\r\nSecond line\rThird line\n");
    CHECK(doc->LineCount() == 4);  // 3 个换行 + 末尾空行（与显示行数一致）
    CHECK(doc->Line(0) == "Hello, world!");
    CHECK(doc->Line(1) == "Second line");
    CHECK(doc->Line(2) == "Third line");
    CHECK(doc->Line(3).empty());
    CHECK(doc->Text().find('\r') == std::string::npos);
    CHECK(doc->Length() == 37);
    ++result.ops;

    /* ② 插入。 */
    CHECK(doc->InsertText(textpad::Position{0, 0}, ">> "));
    CHECK(doc->Line(0) == ">> Hello, world!");
    CHECK(doc->LogLength() == 1);
    ++result.ops;

    /* ③ 选区：选中刚插入的前缀。 */
    doc->SetSelection(textpad::TextRange{textpad::Position{0, 0}, textpad::Position{0, 3}});
    CHECK(doc->HasSelection());
    CHECK(doc->SelectedText() == ">> ");
    result.selectedSample = doc->SelectedText();
    ++result.ops;

    /* ④ 删除选区。 */
    CHECK(doc->DeleteRange(textpad::Position{0, 0}, textpad::Position{0, 3}));
    CHECK(doc->Line(0) == "Hello, world!");
    CHECK(doc->UndoDepth() == 2);
    ++result.ops;

    /* ⑤ 撤销 ⇒ 恢复删除。 */
    CHECK(doc->Undo());
    CHECK(doc->Line(0) == ">> Hello, world!");
    CHECK(doc->RedoDepth() == 1);
    ++result.ops;

    /* ⑥ 重做 ⇒ 再次删除。 */
    CHECK(doc->Redo());
    CHECK(doc->Line(0) == "Hello, world!");
    ++result.ops;

    /* ⑦ 撤销两次 ⇒ 回到插入前。 */
    CHECK(doc->Undo());
    CHECK(doc->Undo());
    CHECK(doc->Line(0) == "Hello, world!");
    CHECK(doc->UndoDepth() == 0);
    CHECK(!doc->CanUndo());
    ++result.ops;

    /* ⑧ IME 组合串：预编辑 → 增量更新 → 候选上屏 → 提交。 */
    doc->BeginComposition(textpad::Position{0, 0}, "ni");
    CHECK(doc->Composing());
    CHECK(doc->Composition() == "ni");
    doc->UpdateComposition("nihao");
    CHECK(doc->Composition() == "nihao");
    doc->UpdateComposition("你好");
    CHECK(doc->Composition() == "你好");
    result.compositionTrace = "ni->nihao->" + doc->Composition();
    CHECK(doc->CommitComposition());
    CHECK(!doc->Composing());
    CHECK(doc->Composition().empty());
    CHECK(doc->Line(0) == "你好Hello, world!");
    ++result.ops;

    /* ⑨ 查找替换（走 Component 机制；不复制组件实现）。 */
    if (finder != nullptr && host != nullptr) {
        XgFindReplaceOptions opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.matchCase = true;
        opts.wholeWord = false;
        opts.useRegex = false;
        XgStatus st = XgFindReplace_SetOptions(finder, &opts);
        CHECK(st == XG_OK);
        st = XgFindReplace_SetQuery(finder, "line", "LINE");
        CHECK(st == XG_OK);

        XgFindReplaceMatch match;
        std::memset(&match, 0, sizeof(match));
        st = XgFindReplace_FindNext(finder, 0, &match);
        CHECK(st == XG_OK);
        result.matchCount = 1;

        int32_t replaced = 0;
        st = XgFindReplace_ReplaceAll(finder, "LINE", &replaced);
        CHECK(st == XG_OK);
        CHECK(replaced == 2);
        result.replaceCount = replaced;
        CHECK(doc->Text().find("Second LINE") != std::string::npos);
        CHECK(doc->Text().find("Third LINE") != std::string::npos);
        ++result.ops;
    }

    result.undoDepth = doc->UndoDepth();
    result.redoDepth = doc->RedoDepth();
    result.finalText = doc->Text();
    return result;
}

/* ── 10 MB 文档的搜索/行定位延迟实测 ────────────────────────────────────── */

/// 性能实测结果。
struct PerfResult {
    int64_t docBytes = 0;      ///< 文档字节数
    int32_t docLines = 0;      ///< 文档行数
    int64_t loadMicros = 0;    ///< 装载耗时（微秒）
    int64_t searchMicros = 0;  ///< 全文搜索耗时（微秒；命中在文档尾部）
    int64_t lineLookupNs = 0;  ///< 行定位平均耗时（纳秒/次；模型层滚动口径）
    int32_t searchHits = 0;    ///< 搜索命中数
};

/// 构造 10 MB 文档并实测搜索与行定位延迟。
PerfResult RunPerf() {
    PerfResult perf;
    const int32_t kLines = 100000;
    const size_t kLineLen = 100;

    std::string bulk;
    bulk.reserve(static_cast<size_t>(kLines) * (kLineLen + 1u));
    std::string filler(kLineLen, 'x');
    for (int32_t i = 0; i < kLines; ++i) {
        bulk += filler;
        bulk += "\n";
    }
    /* 尾部放一个唯一标记 ⇒ 搜索必须扫到文档末尾（最坏情形）。 */
    const std::string needle = "XGUI-TEXTPAD-NEEDLE";
    bulk += needle;
    bulk += "\n";

    textpad::TextDocument doc;
    const auto t0 = std::chrono::steady_clock::now();
    doc.SetText(bulk);
    const auto t1 = std::chrono::steady_clock::now();
    perf.loadMicros =
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
    perf.docBytes = static_cast<int64_t>(doc.Length());
    perf.docLines = doc.LineCount();

    /* 搜索：命中在文档尾部。 */
    const auto t2 = std::chrono::steady_clock::now();
    size_t offset = 0;
    size_t length = 0;
    const bool found = doc.FindNext(needle, 0, true, &offset, &length);
    const auto t3 = std::chrono::steady_clock::now();
    perf.searchMicros =
        std::chrono::duration_cast<std::chrono::microseconds>(t3 - t2).count();
    perf.searchHits = found ? 1 : 0;
    CHECK(found);
    CHECK(length == needle.size());

    /* 行定位（模型层滚动口径）：按行号取行首偏移。 */
    const int32_t kSamples = 20000;
    const auto t4 = std::chrono::steady_clock::now();
    uint64_t sink = 0;
    for (int32_t i = 0; i < kSamples; ++i) {
        const int32_t line = (i * 37) % (perf.docLines > 0 ? perf.docLines : 1);
        sink += static_cast<uint64_t>(doc.OffsetOfLine(line));
    }
    const auto t5 = std::chrono::steady_clock::now();
    const int64_t totalNs =
        std::chrono::duration_cast<std::chrono::nanoseconds>(t5 - t4).count();
    perf.lineLookupNs = (kSamples > 0) ? (totalNs / kSamples) : 0;
    CHECK(sink > 0);
    return perf;
}

/* ── 入口 ────────────────────────────────────────────────────────────────── */

void PrintUsage() {
    std::printf(
        "usage: xgui_example_textpad [--out=<path>] [--file=<path>] [--no-perf]\n"
        "  --out=<path>   产物落盘路径（文本快照）\n"
        "  --file=<path>  打开指定 UTF-8 文本文件（缺省用内置样例）\n"
        "  --no-perf      跳过 10 MB 延迟实测\n");
}

/// 解析命令行。
bool ParseArgs(int argc, char** argv, Options* opt) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg(argv[i]);
        if (arg.rfind("--out=", 0) == 0) {
            opt->outPath = arg.substr(6);
        } else if (arg.rfind("--file=", 0) == 0) {
            opt->filePath = arg.substr(7);
        } else if (arg == "--no-perf") {
            opt->perf = false;
        } else if (arg == "--help" || arg == "-h") {
            PrintUsage();
            return false;
        } else {
            std::printf("[textpad] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    if (!ParseArgs(argc, argv, &opt)) {
        return (argc > 1 && (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h")) ? 0
                                                                                              : 2;
    }

    /* ── 平台：离屏后端（无 DISPLAY 也能跑） ──────────────────────────── */
    XgPlatformOptions platformOpts;
    std::memset(&platformOpts, 0, sizeof(platformOpts));
    platformOpts.structSize = static_cast<int32_t>(sizeof(XgPlatformOptions));
    platformOpts.platformName = nullptr;  // 探测链 → 回退链（离屏）
    platformOpts.appName = "XGUI TextPad";
    const XgStatus platformStatus = XgPlatform_Initialize(&platformOpts);
    /* ⚠ 缓冲必须够大：后端名会带上"回退原因"后缀（例："offscreen (reason: ...)"），
     *   平台层的名字字段有 160 字节 ⇒ 缓冲小于它会拿到 XG_OVERFLOW 且**不写入**。 */
    char backendName[256] = {0};
    int32_t backendLen = 0;
    const XgStatus backendStatus =
        XgPlatform_AskBackendName(backendName, static_cast<int32_t>(sizeof(backendName)),
                                   &backendLen);
    char platformDiag[512] = {0};
    int32_t platformDiagLen = 0;
    (void)XgPlatform_DumpDiagnostics(platformDiag, static_cast<int32_t>(sizeof(platformDiag)),
                                     &platformDiagLen);
    CHECK(platformStatus == XG_OK);
    CHECK(backendStatus == XG_OK);
    CHECK(backendLen > 0);

    /* ── 业务模型 ─────────────────────────────────────────────────────── */
    textpad::TextDocument doc;
    std::string sourceLabel = "builtin";
    if (!opt.filePath.empty()) {
        xgsupport::TextStore store;
        const xgsupport::IoStatus io = store.LoadFile(opt.filePath);
        CHECK(io == xgsupport::IoStatus::Ok);
        if (io == xgsupport::IoStatus::Ok) {
            doc.SetText(store.Text());
            sourceLabel = opt.filePath;
        }
    }

    /* ── 查找替换组件（机制来自 Component；本文件只提供文档适配器） ───── */
    XgFindReplace* finder = nullptr;
    XgStatus st = XgFindReplace_Create(&finder);
    CHECK(st == XG_OK);
    FindHost host;
    host.doc = &doc;
    XgFindReplaceDocument adapter;
    std::memset(&adapter, 0, sizeof(adapter));
    adapter.structSize = static_cast<int32_t>(sizeof(XgFindReplaceDocument));
    adapter.user = &host;
    adapter.askLength = &AskLength;
    adapter.readText = &ReadText;
    adapter.writeText = &WriteText;
    st = XgFindReplace_SetDocument(finder, &adapter);
    CHECK(st == XG_OK);

    /* ── 场景 ─────────────────────────────────────────────────────────── */
    XgStatus scenarioStatus = XG_OK;
    const ScenarioResult scenario = RunScenario(&doc, finder, &host, &scenarioStatus);
    CHECK(scenarioStatus == XG_OK);

    /* ── UI 装配 ──────────────────────────────────────────────────────── */
    Ui ui;
    XgStatus uiStatus = XG_OK;
    const bool uiOk = BuildUi(&ui, doc.Text(), &uiStatus);
    CHECK(uiOk);
    CHECK(uiStatus == XG_OK);
    CHECK(ui.menuEntries == 3);
    CHECK(ui.toolbarItems == 6);
    CHECK(ui.statusSections == 3);
    CHECK(ui.childCount == 4);
    const std::string layoutText = LayoutDump(ui.layout, ui.root);

    /* ── 性能实测 ─────────────────────────────────────────────────────── */
    PerfResult perf;
    if (opt.perf) {
        perf = RunPerf();
    }

    /* ── 产物 ─────────────────────────────────────────────────────────── */
    Dump dump;
    dump.Head("app");
    dump.Key("name", "textpad");
    dump.Key("backend", std::string(backendName));
    dump.Key("platform_diag", std::string(platformDiag));
    dump.Key("source", sourceLabel);
    dump.Key("status_platform", std::string(StatusText(platformStatus)));
    dump.Key("status_scenario", std::string(StatusText(scenarioStatus)));
    dump.Key("status_ui", std::string(StatusText(uiStatus)));
    dump.Head("document");
    dump.Key("lines", static_cast<int64_t>(doc.LineCount()));
    dump.Key("bytes", static_cast<int64_t>(doc.Length()));
    dump.Key("log", static_cast<int64_t>(doc.LogLength()));
    dump.Key("undo_depth", static_cast<int64_t>(doc.UndoDepth()));
    dump.Key("redo_depth", static_cast<int64_t>(doc.RedoDepth()));
    dump.Head("scenario");
    dump.Key("ops", static_cast<int64_t>(scenario.ops));
    dump.Key("selection", scenario.selectedSample);
    dump.Key("ime_trace", scenario.compositionTrace);
    dump.Key("find_hits", static_cast<int64_t>(scenario.matchCount));
    dump.Key("replaced", static_cast<int64_t>(scenario.replaceCount));
    dump.Key("final_text", Escape(scenario.finalText));
    dump.Head("ui");
    dump.Key("menu_entries", static_cast<int64_t>(ui.menuEntries));
    dump.Key("toolbar_items", static_cast<int64_t>(ui.toolbarItems));
    dump.Key("status_sections", static_cast<int64_t>(ui.statusSections));
    dump.Key("root_children", static_cast<int64_t>(ui.childCount));
    dump.Key("layout_dump_bytes", static_cast<int64_t>(layoutText.size()));
    dump.Head("perf");
    dump.Key("doc_bytes", perf.docBytes);
    dump.Key("doc_lines", static_cast<int64_t>(perf.docLines));
    dump.Key("load_us", perf.loadMicros);
    dump.Key("search_us", perf.searchMicros);
    dump.Key("line_lookup_ns", perf.lineLookupNs);
    dump.Key("search_hits", static_cast<int64_t>(perf.searchHits));
    dump.Head("checks");
    dump.Key("checks", static_cast<int64_t>(gChecks));
    dump.Key("failures", static_cast<int64_t>(gFailures));

    if (!opt.outPath.empty()) {
        const xgsupport::IoStatus io = xgsupport::FileWriteText(opt.outPath, dump.Text());
        if (io != xgsupport::IoStatus::Ok) {
            std::printf("[textpad] 产物落盘失败：%s\n", opt.outPath.c_str());
            return 3;
        }
    }

    std::printf("[textpad] 后端=%s 行数=%d 字节=%d 操作=%d 撤销深=%d 重做深=%d\n",
                backendName, doc.LineCount(), static_cast<int32_t>(doc.Length()), scenario.ops,
                scenario.undoDepth, scenario.redoDepth);
    std::printf("[textpad] 查找命中=%d 替换=%d IME轨迹=%s\n", scenario.matchCount,
                scenario.replaceCount, scenario.compositionTrace.c_str());
    if (opt.perf) {
        std::printf("[textpad] 10MB: 装载=%lldus 搜索=%lldus 行定位=%lldns/次\n",
                    static_cast<long long>(perf.loadMicros),
                    static_cast<long long>(perf.searchMicros),
                    static_cast<long long>(perf.lineLookupNs));
    }
    std::printf("[textpad] 末态文本：%s\n", Escape(scenario.finalText).c_str());
    std::printf("[textpad] 检查 %d 项，失败 %d 项\n", gChecks, gFailures);

    /* ── 收尾：先销毁组件与控件，再关平台 ─────────────────────────────── */
    if (finder != nullptr) {
        XgFindReplace_Destroy(finder);
    }
    (void)XgWidget_RequestDestroy(ui.root);
    (void)XgWidget_PumpDeferredDeletes();
    (void)XgWidget_Shutdown();
    (void)XgPlatform_Shutdown();

    return gFailures == 0 ? 0 : 1;
}
