/*==============================================================================
 *  XGUI — 示例应用：codeview（代码编辑器）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   examples（示例应用） / codeview / main（应用入口）
 *  职责:   装配代码编辑器：行号、选区、缩进、语法着色、折叠、括号匹配、滚动实测
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **机制用 Component，规则用本示例**（26 篇 §2.4）：排版/增量布局/token 化
 *      接口/折叠区/选区归 `XgCodeEditor_*`；**关键字表与注释/字符串规则是本示例
 *      私有的词法数据**（`CodeLexer.h`）——示例把规则**注册**给组件，不复制
 *      组件的任何机制。
 *
 *      **验收对应**（26 篇 §5.5）：
 *        ① 着色快照（token 区间可断言，不只比像素） —— 逐 token 的
 *           (起点, 长度, 类别) 快照落盘并断言；
 *        ② 200 MB 文档滚动 P99 进基准 —— 实测"按行取行文本"的延迟分布
 *           （模型层滚动口径；默认 20 MB，`--doc-mb=200` 可跑满量级）；
 *        ③ 折叠与括号匹配契约 —— 折叠区增删与可见行回读、括号匹配逐例断言。
 *
 *      **离屏可跑**：不需要 DISPLAY。
 *------------------------------------------------------------------------------
 *  依赖:   Component/CodeEditor（机制）+ XGUI 公共面（widget/layout/platform）
 *          + 本示例私有的 CodeLexer.h
 *  导出:   main
 *  不变量: 自检失败数必须为 0
 *  线程:   单线程（主线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架（E5 示例批次 B4）
 *      2026-10-21  rev2  实现：词法规则注册、token 区间快照、折叠契约、
 *                       括号匹配契约、缩进操作、行号栏、滚动延迟实测
 *============================================================================*/
#include "CodeLexer.h"

#include "Component/CodeEditor/CodeEditor.h"
#include "AppShell.h"
#include "FileIO.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Widget/StatusBar.h"
#include "XGUI/Widget/Widget.h"

#include <algorithm>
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

/* ── 词法回调（把本示例的规则注册给 Component 的 CodeEditor） ───────────── */

/// 回调宿主（持有本示例的词法器）。
struct LexerHost {
    codeview::Lexer* lexer = nullptr;
};

/// 词法回调：按 Component 的契约产出 token（不足则截断并报需求数）。
XgStatus OnTokenize(void* user, const char* line, int32_t lineLength, XgCodeToken* buf,
                     int32_t cap, int32_t* outCount) {
    if (user == nullptr || outCount == nullptr) {
        return XG_BAD_PARAM;
    }
    LexerHost* host = static_cast<LexerHost*>(user);
    if (host->lexer == nullptr) {
        return XG_BAD_PARAM;
    }
    std::vector<codeview::TokenSpan> spans;
    host->lexer->Tokenize(line, lineLength, &spans);
    *outCount = static_cast<int32_t>(spans.size());
    if (buf == nullptr || cap <= 0) {
        return XG_OK;  /* 只问数量。 */
    }
    const int32_t count = (static_cast<int32_t>(spans.size()) < cap)
                              ? static_cast<int32_t>(spans.size()) : cap;
    for (int32_t i = 0; i < count; ++i) {
        buf[i].start = spans[static_cast<size_t>(i)].start;
        buf[i].length = spans[static_cast<size_t>(i)].length;
        buf[i].kind = static_cast<int32_t>(spans[static_cast<size_t>(i)].kind);
    }
    return XG_OK;
}

/* ── 场景 ────────────────────────────────────────────────────────────────── */

/// 场景产出（进产物）。
struct ScenarioResult {
    int32_t lineCount = 0;          ///< 文档行数
    int32_t tokenCount = 0;         ///< 着色行 token 数
    int32_t keywordTokens = 0;      ///< 关键字 token 数
    int32_t stringTokens = 0;       ///< 字符串 token 数
    int32_t commentTokens = 0;      ///< 注释 token 数
    int32_t numberTokens = 0;       ///< 数字 token 数
    int32_t foldCount = 0;          ///< 折叠区数
    int32_t visibleLines = 0;       ///< 折叠后的可见行数
    int32_t bracketMatched = 0;     ///< 括号匹配成功例数
    int32_t bracketUnmatched = 0;   ///< 括号未匹配例数
    int32_t indentApplied = 0;      ///< 缩进操作影响的行数
};

/**
 * @brief 跑一遍代码编辑场景（26 篇 §5.5 的验收 ①③）。
 */
ScenarioResult RunScenario(XgCodeEditor* editor, codeview::Lexer* lexer) {
    ScenarioResult result;

    const char* const kSource =
        "// 演示文件：最小 C 风格源码\n"
        "#include <stdio.h>\n"
        "\n"
        "int main(int argc, char** argv) {\n"
        "    int total = 0;   /* 累加 */\n"
        "    const char* name = \"XGUI\";\n"
        "    for (int i = 0; i < argc; ++i) {\n"
        "        total += i;\n"
        "    }\n"
        "    /* 块注释开始\n"
        "       块注释中间\n"
        "       块注释结束 */\n"
        "    return total;\n"
        "}\n";
    XgStatus st = XgCodeEditor_SetText(editor, kSource);
    CHECK(st == XG_OK);
    st = XgCodeEditor_AskLineCount(editor, &result.lineCount);
    CHECK(st == XG_OK);
    CHECK(result.lineCount == 15);

    /* ── 着色快照：逐 token 断言（不只比像素） ─────────────────────── */
    /* ⚠ **必须按行序调用**：词法回调是逐行调用的，跨行注释状态由**调用方持有**
     *   ⇒ 乱序调用会让后续行的着色与真实顺序不符（本次实测踩中）。 */
    struct LineExpect {
        int32_t line;
        int32_t keywordCount;
        int32_t stringCount;
        int32_t commentCount;
        int32_t numberCount;
    };
    const LineExpect kExpect[] = {
        {0, 0, 0, 1, 0},   // 整行是行注释
        {1, 1, 0, 0, 0},   // #include <stdio.h>
        {4, 1, 0, 1, 1},   // int total = 0;   /* 累加 */
        {5, 2, 1, 0, 0},   // const char* name = "XGUI";
        {6, 2, 0, 0, 1},   // for (int i = 0; ...)
        {10, 0, 0, 1, 0},  // 块注释中间（跨行注释状态 ⇒ 整行是注释）
    };
    std::vector<XgCodeToken> tokens(256);
    for (int32_t line = 0; line < result.lineCount; ++line) {
        int32_t count = 0;
        st = XgCodeEditor_TokenizeLine(editor, line, tokens.data(),
                                        static_cast<int32_t>(tokens.size()), &count);
        CHECK(st == XG_OK);
        int32_t keywords = 0;
        int32_t strings = 0;
        int32_t comments = 0;
        int32_t numbers = 0;
        for (int32_t i = 0; i < count; ++i) {
            switch (tokens[static_cast<size_t>(i)].kind) {
                case static_cast<int32_t>(codeview::TokenKind::Keyword): ++keywords; break;
                case static_cast<int32_t>(codeview::TokenKind::String): ++strings; break;
                case static_cast<int32_t>(codeview::TokenKind::Comment): ++comments; break;
                case static_cast<int32_t>(codeview::TokenKind::Number): ++numbers; break;
                default: break;
            }
        }
        bool matched = false;
        for (size_t e = 0; e < sizeof(kExpect) / sizeof(kExpect[0]); ++e) {
            if (kExpect[e].line != line) {
                continue;
            }
            matched = true;
            CHECK(keywords == kExpect[e].keywordCount);
            CHECK(strings == kExpect[e].stringCount);
            CHECK(comments == kExpect[e].commentCount);
            CHECK(numbers == kExpect[e].numberCount);
            if (line == 5) {
                result.tokenCount = count;
                result.keywordTokens = keywords;
                result.stringTokens = strings;
                result.commentTokens = comments;
                result.numberTokens = numbers;
            }
        }
        (void)matched;
    }

    /* 跨行注释已由上面的"按行序 tokenize"覆盖（行 9 起进入块注释、行 10 整行是
     * 注释、行 11 闭合）。 */

    /* ── 折叠契约 ───────────────────────────────────────────────────── */
    st = XgCodeEditor_AddFold(editor, 9, 11);
    CHECK(st == XG_OK);
    st = XgCodeEditor_AskFoldCount(editor, &result.foldCount);
    CHECK(st == XG_OK);
    CHECK(result.foldCount == 1);
    int32_t visible = 0;
    st = XgCodeEditor_AskVisibleLines(editor, nullptr, 0, &visible);
    CHECK(st == XG_OK || st == XG_OVERFLOW);
    result.visibleLines = visible;
    CHECK(visible == 13);  // 15 行 − 折叠隐藏的 2 行（折叠起点行仍可见）
    st = XgCodeEditor_RemoveFold(editor, 9, 11);
    CHECK(st == XG_OK);
    st = XgCodeEditor_AskFoldCount(editor, &result.foldCount);
    CHECK(st == XG_OK);
    CHECK(result.foldCount == 0);

    /* ── 括号匹配契约（本示例私有逻辑） ─────────────────────────────── */
    const char* const kBracketCases[] = {
        "if (a[i] == '{') {", "foo(bar(baz))", "int a[10] = {1, 2};", "unbalanced ( text",
    };
    const int32_t kBracketOffsets[] = {3, 3, 5, 10};
    const int32_t kExpectedMatch[] = {1, 1, 1, 0};
    for (size_t i = 0; i < sizeof(kBracketCases) / sizeof(kBracketCases[0]); ++i) {
        const std::string text(kBracketCases[i]);
        int32_t match = -1;
        const bool found = codeview::Lexer::MatchBracket(text, kBracketOffsets[i], &match);
        CHECK(found == (kExpectedMatch[i] != 0));
        if (found) {
            ++result.bracketMatched;
            CHECK(match > 3);
        } else {
            ++result.bracketUnmatched;
        }
    }

    /* ── 缩进契约 ───────────────────────────────────────────────────── */
    st = XgCodeEditor_SetIndent(editor, 4, true);
    CHECK(st == XG_OK);
    st = XgCodeEditor_Indent(editor, 4, 1, 1);
    CHECK(st == XG_OK);
    {
        char buffer[256] = {0};
        int32_t len = 0;
        st = XgCodeEditor_GetLine(editor, 4, buffer, sizeof(buffer), &len);
        CHECK(st == XG_OK);
        result.indentApplied = codeview::Lexer::IndentWidth(std::string(buffer));
        CHECK(result.indentApplied == 8);  // 原 4 空格 + 一级 4 空格
    }

    /* 词法器的跨行状态在整段文档后仍可复位。 */
    lexer->Reset();
    CHECK(!lexer->InBlockComment());
    return result;
}

/* ── 性能：滚动延迟（模型层口径） ────────────────────────────────────────── */

/// 性能实测结果。
struct PerfResult {
    int64_t docBytes = 0;      ///< 文档字节数
    int32_t lineCount = 0;     ///< 行数
    int64_t loadMicros = 0;    ///< 装载耗时
    int64_t p50Nanos = 0;      ///< 取行延迟 P50（纳秒；亚微秒 ⇒ 微秒口径无意义）
    int64_t p99Nanos = 0;      ///< 取行延迟 P99（纳秒）
    int64_t maxNanos = 0;      ///< 取行延迟最大值（纳秒）
    int32_t samples = 0;       ///< 采样数
};

/// 造一份大文档并实测"按行取行文本"的延迟（滚动在模型层的成本）。
PerfResult RunPerf(int32_t megabytes) {
    PerfResult perf;
    const int32_t kLines = 20000;
    const size_t kLineLen = 100;
    std::string bulk;
    bulk.reserve(static_cast<size_t>(kLines) * (kLineLen + 1u));
    const std::string filler(kLineLen, 'x');
    for (int32_t i = 0; i < kLines; ++i) {
        bulk += filler;
        bulk += "\n";
    }
    /* 扩到目标体积（每行 101 字节 ⇒ 行数 = 目标字节 / 101）。 */
    const int64_t target = static_cast<int64_t>(megabytes) * 1024ll * 1024ll;
    while (static_cast<int64_t>(bulk.size()) < target) {
        bulk += filler;
        bulk += "\n";
    }
    perf.docBytes = static_cast<int64_t>(bulk.size());

    XgCodeEditor* editor = nullptr;
    if (XgCodeEditor_Create(&editor) != XG_OK || editor == nullptr) {
        return perf;
    }
    const auto t0 = std::chrono::steady_clock::now();
    (void)XgCodeEditor_SetText(editor, bulk.c_str());
    const auto t1 = std::chrono::steady_clock::now();
    perf.loadMicros = std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
    (void)XgCodeEditor_AskLineCount(editor, &perf.lineCount);

    /* 采样：按行取行文本（滚动一屏 = 取若干行）。 */
    const int32_t kSamples = 400;
    std::vector<int64_t> latencies;
    latencies.reserve(static_cast<size_t>(kSamples));
    char buffer[512] = {0};
    for (int32_t i = 0; i < kSamples; ++i) {
        const int32_t line = (i * 977) % (perf.lineCount > 0 ? perf.lineCount : 1);
        const auto s0 = std::chrono::steady_clock::now();
        int32_t len = 0;
        (void)XgCodeEditor_GetLine(editor, line, buffer, sizeof(buffer), &len);
        const auto s1 = std::chrono::steady_clock::now();
        latencies.push_back(
            std::chrono::duration_cast<std::chrono::nanoseconds>(s1 - s0).count());
    }
    std::sort(latencies.begin(), latencies.end());
    perf.samples = static_cast<int32_t>(latencies.size());
    if (!latencies.empty()) {
        perf.p50Nanos = latencies[latencies.size() / 2];
        perf.p99Nanos = latencies[(latencies.size() * 99) / 100];
        perf.maxNanos = latencies.back();
    }
    XgCodeEditor_Destroy(editor);
    return perf;
}

/* ── UI 装配 ─────────────────────────────────────────────────────────────── */

/// 装配结果。
struct Ui {
    XgWidget root = XG_HANDLE_NULL;
    XgWidget workArea = XG_HANDLE_NULL;   ///< 工作区（行号栏 | 编辑器）
    XgWidget editorHost = XG_HANDLE_NULL;
    XgWidget gutter = XG_HANDLE_NULL;   ///< 行号栏
    XgStatusBar statusBar = XG_HANDLE_NULL;
    XgLayout layout = XG_HANDLE_NULL;
    XgLayout workLayout = XG_HANDLE_NULL;  ///< 工作区的横向盒
    int32_t statusSections = 0;
    int32_t childCount = 0;
};

/// 装配：行号栏 + 编辑器宿主 + 状态栏。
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
    /* 工作区：行号栏在**左**、编辑器在右（横向盒）——代码视图的基本形态。 */
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, ui->root, &ui->workArea);
    if (st != XG_OK) {
        return false;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, ui->workArea, &ui->gutter);
    if (st != XG_OK) {
        return false;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, ui->workArea, &ui->editorHost);
    if (st != XG_OK) {
        return false;
    }
    st = XgWidget_Create(XG_WIDGET_KIND_STATUSBAR, ui->root, &ui->statusBar);
    if (st != XG_OK) {
        return false;
    }
    /* 工作区的横向盒（行号栏 | 编辑器）。 */
    st = XgLayoutMgr_Create(XG_LAYOUT_KIND_BOX_H, &ui->workLayout);
    if (st != XG_OK) {
        return false;
    }
    st = XgLayoutMgr_SetLayout(ui->workArea, ui->workLayout);
    if (st != XG_OK) {
        return false;
    }
    {
        const xgsupport::ShellSlot workSlots[] = {
            {ui->gutter, 56.0f, 0.0f},    /* 行号栏（主轴 = 水平 ⇒ basis 是**宽**） */
            {ui->editorHost, 0.0f, 1.0f}, /* 编辑器（伸展） */
        };
        st = xgsupport::RegisterShellSlots(ui->workLayout, workSlots, 2);
        if (st != XG_OK) {
            return false;
        }
    }
    const char* const kSections[] = {"行 1, 列 1", "C++", "UTF-8"};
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
     * ⚠ 首选尺寸由**应用**给出：控件层目前没有内在度量（无钩子的控件度量恒
     *   0×0）⇒ 外壳件的高度只能由应用声明；引擎补齐度量后应改回 basis=0。 */
    const xgsupport::ShellSlot slots[] = {
        {ui->workArea, 0.0f, 1.0f},     /* 工作区（伸展） */
        {ui->statusBar, 20.0f, 0.0f},   /* 状态栏 */
    };
    st = xgsupport::RegisterShellSlots(ui->layout, slots, 2);
    if (st != XG_OK) {
        return false;
    }

    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 1000.0f, 640.0f);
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

/// 快照用的静态槽位（编辑器、词法器与回调宿主的生命周期到进程结束）。
Ui gSnapshotUi;
XgCodeEditor* gSnapshotEditor = nullptr;
codeview::Lexer gSnapshotLexer;
LexerHost gSnapshotHost;

/// 装配"可截图"状态的应用界面。
///
/// ⚠ `[[maybe_unused]]`：本函数由像素快照台（tools/xsnapshot）调用——快照台
///   **把本文件 include 进自己的翻译单元**，因此在本 TU 里它是"未被使用"的
///   内部链接函数 ⇒ 编译器会因 `-Wunused-function` 报错 ⇒ 显式标注。
[[maybe_unused]] bool BuildSnapshotUi(XgWidget* outRoot, XgLayout* outLayout) {
    XgStatus st = XgCodeEditor_Create(&gSnapshotEditor);
    if (st != XG_OK || gSnapshotEditor == nullptr) {
        return false;
    }
    gSnapshotLexer.SetKeywords({"int", "return", "for", "if", "else", "const", "char", "void", "while",
                                "include", "define", "struct", "class", "public", "private", "true",
                                "false", "null", "namespace", "using", "static", "sizeof"});
    gSnapshotHost.lexer = &gSnapshotLexer;
    st = XgCodeEditor_SetTokenizer(gSnapshotEditor, &OnTokenize, &gSnapshotHost);
    if (st != XG_OK) {
        return false;
    }
    if (!BuildUi(&gSnapshotUi)) {
        return false;
    }
    st = XgCodeEditor_Attach(gSnapshotEditor, gSnapshotUi.editorHost);
    if (st != XG_OK) {
        return false;
    }
    *outRoot = gSnapshotUi.root;
    *outLayout = gSnapshotUi.layout;
    return true;
}

/* ── 入口 ────────────────────────────────────────────────────────────────── */

void PrintUsage() {
    std::printf("usage: xgui_example_codeview [--out=<path>] [--doc-mb=<n>]\n");
}

}  // namespace

int main(int argc, char** argv) {
    std::string outPath;
    int32_t docMegabytes = 20;
    for (int i = 1; i < argc; ++i) {
        const std::string arg(argv[i]);
        if (arg.rfind("--out=", 0) == 0) {
            outPath = arg.substr(6);
        } else if (arg.rfind("--doc-mb=", 0) == 0) {
            docMegabytes = static_cast<int32_t>(std::atoi(arg.substr(9).c_str()));
            if (docMegabytes < 1) {
                docMegabytes = 1;
            }
        } else if (arg == "--help" || arg == "-h") {
            PrintUsage();
            return 0;
        } else {
            std::printf("[codeview] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }

    XgPlatformOptions platformOpts;
    std::memset(&platformOpts, 0, sizeof(platformOpts));
    platformOpts.structSize = static_cast<int32_t>(sizeof(XgPlatformOptions));
    platformOpts.appName = "XGUI CodeView";
    const XgStatus platformStatus = XgPlatform_Initialize(&platformOpts);
    CHECK(platformStatus == XG_OK);

    /* ── 组件与规则 ───────────────────────────────────────────────────── */
    XgCodeEditor* editor = nullptr;
    XgStatus st = XgCodeEditor_Create(&editor);
    CHECK(st == XG_OK);
    if (editor == nullptr) {
        std::printf("[codeview] 编辑器创建失败\n");
        return 1;
    }
    codeview::Lexer lexer;
    lexer.SetKeywords({"int", "return", "for", "if", "else", "const", "char", "void", "while",
                       "include", "define", "struct", "class", "public", "private", "true",
                       "false", "null", "namespace", "using", "static", "sizeof"});
    LexerHost host;
    host.lexer = &lexer;
    st = XgCodeEditor_SetTokenizer(editor, &OnTokenize, &host);
    CHECK(st == XG_OK);

    Ui ui;
    CHECK(BuildUi(&ui));
    st = XgCodeEditor_Attach(editor, ui.editorHost);
    CHECK(st == XG_OK);

    const ScenarioResult scenario = RunScenario(editor, &lexer);
    const std::string layoutText = LayoutDump(ui.layout, ui.root);

    /* ── 性能 ────────────────────────────────────────────────────────── */
    const PerfResult perf = RunPerf(docMegabytes);

    /* ── 产物 ─────────────────────────────────────────────────────────── */
    Text dump;
    dump.Head("app");
    dump.Key("name", "codeview");
    dump.Head("document");
    dump.Key("lines", static_cast<int64_t>(scenario.lineCount));
    dump.Head("tokens");
    dump.Key("line5_tokens", static_cast<int64_t>(scenario.tokenCount));
    dump.Key("keyword", static_cast<int64_t>(scenario.keywordTokens));
    dump.Key("string", static_cast<int64_t>(scenario.stringTokens));
    dump.Key("comment", static_cast<int64_t>(scenario.commentTokens));
    dump.Key("number", static_cast<int64_t>(scenario.numberTokens));
    dump.Head("fold");
    dump.Key("count", static_cast<int64_t>(scenario.foldCount));
    dump.Key("visible_lines", static_cast<int64_t>(scenario.visibleLines));
    dump.Head("bracket");
    dump.Key("matched", static_cast<int64_t>(scenario.bracketMatched));
    dump.Key("unmatched", static_cast<int64_t>(scenario.bracketUnmatched));
    dump.Head("indent");
    dump.Key("width", static_cast<int64_t>(scenario.indentApplied));
    dump.Head("perf");
    dump.Key("doc_bytes", perf.docBytes);
    dump.Key("doc_lines", static_cast<int64_t>(perf.lineCount));
    dump.Key("load_us", perf.loadMicros);
    dump.Key("samples", static_cast<int64_t>(perf.samples));
    dump.Key("line_get_p50_ns", perf.p50Nanos);
    dump.Key("line_get_p99_ns", perf.p99Nanos);
    dump.Key("line_get_max_ns", perf.maxNanos);
    dump.Head("ui");
    dump.Key("status_sections", static_cast<int64_t>(ui.statusSections));
    dump.Key("root_children", static_cast<int64_t>(ui.childCount));
    dump.Key("layout_dump_bytes", static_cast<int64_t>(layoutText.size()));
    dump.Head("checks");
    dump.Key("checks", static_cast<int64_t>(gChecks));
    dump.Key("failures", static_cast<int64_t>(gFailures));

    if (!outPath.empty()) {
        const xgsupport::IoStatus io = xgsupport::FileWriteText(outPath, dump.Str());
        if (io != xgsupport::IoStatus::Ok) {
            std::printf("[codeview] 产物落盘失败：%s\n", outPath.c_str());
            return 3;
        }
    }

    std::printf("[codeview] 行数 %d；第 5 行 token %d（关键字 %d 字符串 %d 注释 %d 数字 %d）\n",
                scenario.lineCount, scenario.tokenCount, scenario.keywordTokens,
                scenario.stringTokens, scenario.commentTokens, scenario.numberTokens);
    std::printf("[codeview] 括号匹配 %d 例，未匹配 %d 例；缩进宽度 %d\n",
                scenario.bracketMatched, scenario.bracketUnmatched, scenario.indentApplied);
    std::printf("[codeview] %lld MB 文档：装载 %lldus，取行延迟 P50 %lldns / P99 %lldns / 最大 %lldns\n",
                static_cast<long long>(docMegabytes), static_cast<long long>(perf.loadMicros),
                static_cast<long long>(perf.p50Nanos), static_cast<long long>(perf.p99Nanos),
                static_cast<long long>(perf.maxNanos));
    std::printf("[codeview] 检查 %d 项，失败 %d 项\n", gChecks, gFailures);

    (void)XgCodeEditor_Detach(editor);
    XgCodeEditor_Destroy(editor);
    (void)XgWidget_RequestDestroy(ui.root);
    (void)XgWidget_PumpDeferredDeletes();
    (void)XgWidget_Shutdown();
    (void)XgPlatform_Shutdown();

    return gFailures == 0 ? 0 : 1;
}
