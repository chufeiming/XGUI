/*==============================================================================
 *  XGUI — 工业级自核 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestExampleModels.cpp
 *  模块:   tests（单元测试） / examples / models（示例业务契约断言）
 *  职责:   直接断言六个示例的**私有业务模型**契约（公式、撤销栈、排序、词法…）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **示例的业务模型是 header-only**（见各模型头的说明）⇒ 本用例能**直接
 *      include** 并断言其契约，不必起子进程、也不必复制一份逻辑到测试里
 *      （复制逻辑 = 测试测的是副本，不是产品）。
 *
 *      **断言必须带具体数字**（门禁 L008：恒真断言是假绿灯）——每条断言都是
 *      可核对的期望值，不是"跑得通就算过"。
 *
 *      **负例必须非空转**：每个"应当失败"的用例都断言**确实失败**且**状态未被
 *      悄悄改掉**（只断言"返回 false"会漏掉"返回 false 但顺带改了数据"的 bug）。
 *------------------------------------------------------------------------------
 *  依赖:   xgtest（断言与用例注册）+ 六个示例的私有模型头（相对路径 include）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E5 示例批次 B4）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "../../../examples/codeview/CodeLexer.h"
#include "../../../examples/ideshell/SolutionModel.h"
#include "../../../examples/ribbon/CommandRegistry.h"
#include "../../../examples/sheet/SheetModel.h"
#include "../../../examples/textpad/TextDocument.h"
#include "../../../examples/wordpad/RichDoc.h"

#include <string>

/* ── textpad：文本模型 ─────────────────────────────────────────────────── */

XG_TEST(ExampleModel, TextpadLineEndingNormalization) {
    textpad::TextDocument doc;
    doc.SetText("a\r\nb\rc\nd");
    CHECK_EQ(doc.LineCount(), 4);
    CHECK(doc.Line(0) == "a");
    CHECK(doc.Line(3) == "d");
    CHECK_EQ(doc.Length(), 7u);
    CHECK(doc.Text().find('\r') == std::string::npos);
}

XG_TEST(ExampleModel, TextpadUndoRedoRoundTrip) {
    textpad::TextDocument doc;
    doc.SetText("hello");
    CHECK(doc.InsertText(textpad::Position{0, 5}, " world"));
    CHECK(doc.Text() == "hello world");
    CHECK_EQ(doc.UndoDepth(), 1);
    CHECK(doc.Undo());
    CHECK(doc.Text() == "hello");
    CHECK_EQ(doc.RedoDepth(), 1);
    CHECK(doc.Redo());
    CHECK(doc.Text() == "hello world");
    /* 负例：没有可撤销的记录时撤销必须返回 false 且不改文本。 */
    /* 负例：撤销栈空时必须返回 false 且不改文本。 */
    CHECK(doc.Undo());
    CHECK(!doc.Undo());
    CHECK(doc.Text() == "hello");
}

XG_TEST(ExampleModel, TextpadSelectionAndImeComposition) {
    textpad::TextDocument doc;
    doc.SetText("abc");
    doc.SetSelection(textpad::TextRange{textpad::Position{0, 0}, textpad::Position{0, 2}});
    CHECK(doc.HasSelection());
    CHECK(doc.SelectedText() == "ab");
    doc.BeginComposition(textpad::Position{0, 3}, "ni");
    CHECK(doc.Composing());
    CHECK(doc.Composition() == "ni");
    doc.UpdateComposition("nihao");
    CHECK(doc.Composition() == "nihao");
    doc.UpdateComposition("你好");
    CHECK(doc.CommitComposition());
    CHECK(!doc.Composing());
    CHECK(doc.Text() == "abc你好");
    /* 负例：空组合串提交必须返回 false 且不写入任何字符。 */
    doc.BeginComposition(textpad::Position{0, 5}, "");
    CHECK(!doc.CommitComposition());
    CHECK(doc.Text() == "abc你好");
}

XG_TEST(ExampleModel, TextpadFindAndReplaceAll) {
    textpad::TextDocument doc;
    doc.SetText("aXbXc");
    CHECK_EQ(doc.CountMatches("X", true), 2);
    CHECK_EQ(doc.CountMatches("x", false), 2);
    CHECK_EQ(doc.CountMatches("x", true), 0);
    CHECK_EQ(doc.ReplaceAll("X", "YY", true), 2);
    CHECK(doc.Text() == "aYYbYYc");
    /* 负例：空查询串不替换任何内容。 */
    CHECK_EQ(doc.ReplaceAll("", "Z", true), 0);
    CHECK(doc.Text() == "aYYbYYc");
}

/* ── sheet：公式引擎 ──────────────────────────────────────────────────── */

XG_TEST(ExampleModel, SheetFormulaEvaluation) {
    sheetapp::Sheet sheet;
    for (int32_t i = 0; i < 5; ++i) {
        sheet.SetNumber(sheetapp::CellCoord{0, i}, 10.0 * static_cast<double>(i + 1));
    }
    CHECK(sheet.SetFormula(sheetapp::CellCoord{1, 0}, "=SUM(A1:A5)"));
    CHECK(sheet.SetFormula(sheetapp::CellCoord{1, 1}, "=AVERAGE(A1:A5)"));
    CHECK(sheet.SetFormula(sheetapp::CellCoord{1, 2}, "=IF(B1>100,\"high\",\"low\")"));
    CHECK(sheet.SetFormula(sheetapp::CellCoord{2, 0}, "=B1*2"));
    sheetapp::FormulaStats stats;
    CHECK(sheet.Recalculate(&stats));
    CHECK_EQ(stats.evaluated, 4);
    CHECK_NEAR(sheet.NumberOf(sheetapp::CellCoord{1, 0}), 150.0, 1e-9);
    CHECK_NEAR(sheet.NumberOf(sheetapp::CellCoord{1, 1}), 30.0, 1e-9);
    CHECK(sheet.DisplayOf(sheetapp::CellCoord{1, 2}) == "high");
    CHECK_NEAR(sheet.NumberOf(sheetapp::CellCoord{2, 0}), 300.0, 1e-9);
}

XG_TEST(ExampleModel, SheetCircularReferenceDetection) {
    sheetapp::Sheet sheet;
    CHECK(sheet.SetFormula(sheetapp::CellCoord{9, 0}, "=K1"));
    CHECK(sheet.SetFormula(sheetapp::CellCoord{10, 0}, "=J1"));
    sheetapp::FormulaStats stats;
    CHECK(!sheet.Recalculate(&stats));
    CHECK_EQ(stats.circular, 2);
    CHECK(sheet.DisplayOf(sheetapp::CellCoord{9, 0}) == "CIRCULAR!");
    CHECK(sheet.DisplayOf(sheetapp::CellCoord{10, 0}) == "CIRCULAR!");
}

XG_TEST(ExampleModel, SheetIncrementalRecalculateTouchesOnlyDependents) {
    sheetapp::Sheet sheet;
    sheet.SetNumber(sheetapp::CellCoord{0, 0}, 10.0);
    sheet.SetNumber(sheetapp::CellCoord{0, 1}, 20.0);
    CHECK(sheet.SetFormula(sheetapp::CellCoord{1, 0}, "=SUM(A1:A2)"));
    CHECK(sheet.SetFormula(sheetapp::CellCoord{2, 0}, "=B1*2"));
    CHECK(sheet.SetFormula(sheetapp::CellCoord{3, 0}, "=C1+1"));
    sheetapp::FormulaStats stats;
    CHECK(sheet.Recalculate(&stats));
    CHECK_EQ(stats.evaluated, 3);
    /* 改 A1 ⇒ 依赖闭包 = {B1, C1, D1}（A2 不在闭包里 ⇒ 不重算）。 */
    sheet.SetNumber(sheetapp::CellCoord{0, 0}, 100.0);
    sheetapp::FormulaStats incStats;
    CHECK(sheet.Recalculate(&incStats));
    CHECK_EQ(incStats.evaluated, 3);
    CHECK_NEAR(sheet.NumberOf(sheetapp::CellCoord{1, 0}), 120.0, 1e-9);
    CHECK_NEAR(sheet.NumberOf(sheetapp::CellCoord{2, 0}), 240.0, 1e-9);
    CHECK_NEAR(sheet.NumberOf(sheetapp::CellCoord{3, 0}), 241.0, 1e-9);
    CHECK_EQ(sheet.DirtyCount(), 0);
}

XG_TEST(ExampleModel, SheetFormulaErrors) {
    sheetapp::Sheet sheet;
    CHECK(sheet.SetFormula(sheetapp::CellCoord{7, 0}, "=1/0"));
    CHECK(!sheet.SetFormula(sheetapp::CellCoord{8, 0}, "=NOSUCHFN(1)"));
    sheetapp::FormulaStats stats;
    (void)sheet.Recalculate(&stats);
    CHECK(sheet.DisplayOf(sheetapp::CellCoord{7, 0}) == "DIV/0!");
    CHECK(sheet.DisplayOf(sheetapp::CellCoord{8, 0}) == "PARSE!");
    CHECK_EQ(stats.errors, 2);
}

/* ── ribbon：命令注册表 ────────────────────────────────────────────────── */

XG_TEST(ExampleModel, RibbonCommandRegistryStateAndGuards) {
    ribbonapp::CommandRegistry registry;
    CHECK(registry.Define("app.save", "保存", false, false));
    CHECK(registry.Define("view.bold", "加粗", true, true));
    /* 负例：重复 id 必须被拒且不改变状态。 */
    CHECK(!registry.Define("app.save", "保存2", true, false));
    CHECK_EQ(registry.Count(), 2);
    CHECK(!registry.Enabled("app.save"));
    CHECK(registry.SetEnabled("app.save", true));
    CHECK(registry.Enabled("app.save"));
    /* 负例：非 toggle 命令不可设勾选态。 */
    CHECK(!registry.SetChecked("app.save", true));
    CHECK(!registry.Checked("app.save"));
    CHECK(registry.SetChecked("view.bold", true));
    CHECK(registry.Checked("view.bold"));
    CHECK_EQ(registry.EnabledCount(), 2);
    CHECK_EQ(registry.CheckedCount(), 1);
    /* 负例：未知命令的查询与设置都不生效。 */
    CHECK(!registry.SetEnabled("nope", true));
    CHECK(!registry.Enabled("nope"));
    CHECK(registry.Toggle("view.bold"));
    CHECK(!registry.Checked("view.bold"));
}

XG_TEST(ExampleModel, RibbonDispatcherCountsTriggers) {
    ribbonapp::CommandDispatcher dispatcher;
    CHECK_EQ(dispatcher.TriggerCount(), 0);
    dispatcher.Record("view.bold", "item.bold");
    CHECK_EQ(dispatcher.TriggerCount(), 1);
    CHECK(dispatcher.LastCommand() == "view.bold");
    CHECK(dispatcher.LastItem() == "item.bold");
}

/* ── ideshell：解决方案与错误列表 ──────────────────────────────────────── */

XG_TEST(ExampleModel, IdeshellSolutionRenameMoveAndPinned) {
    ideshell::Solution solution;
    CHECK_EQ(solution.AddProject("Core"), 0);
    CHECK_EQ(solution.AddProject("Tools"), 1);
    /* 负例：重名项目被拒。 */
    CHECK_EQ(solution.AddProject("Core"), -1);
    CHECK_EQ(solution.AddFile(0, "src/main.cpp"), 0);
    CHECK_EQ(solution.AddFile(1, "tools/lint.py"), 0);
    CHECK_EQ(solution.FileCount(), 2);
    /* 负例：重复路径被拒。 */
    CHECK_EQ(solution.AddFile(0, "src/main.cpp"), -1);
    CHECK(solution.RenameFile(0, 0, "entry.cpp"));
    const ideshell::FileEntry* file = solution.GetFile(0, 0);
    CHECK(file != nullptr);
    if (file != nullptr) {
        CHECK(file->name == "entry.cpp");
        CHECK(file->path == "src/entry.cpp");
    }
    CHECK(solution.SetPinned(0, 0, true));
    /* 负例：固定文件不可被拖放移动。 */
    CHECK(!solution.MoveFile(0, 0, 1));
    CHECK(solution.SetDirty(1, 0, true));
    CHECK_EQ(solution.DirtyCount(), 1);
    CHECK_EQ(solution.PinnedCount(), 1);
}

XG_TEST(ExampleModel, IdeshellErrorListSortFilterSearch) {
    ideshell::ErrorList errors;
    for (int32_t i = 0; i < 10; ++i) {
        ideshell::ErrorEntry entry;
        entry.file = (i % 2 == 0) ? "a.cpp" : "b.cpp";
        entry.line = 10 + i;
        entry.severity = (i % 3 == 0) ? ideshell::Severity::Error : ideshell::Severity::Warning;
        entry.message = (i % 3 == 0) ? "boom" : "meh";
        errors.Add(entry);
    }
    CHECK_EQ(errors.TotalCount(), 10);
    errors.Sort(ideshell::ErrorList::SortKey::Severity, false);
    CHECK_EQ(errors.VisibleCount(), 10);
    const ideshell::ErrorEntry* first = errors.FirstVisible();
    CHECK(first != nullptr);
    if (first != nullptr) {
        CHECK(first->severity == ideshell::Severity::Error);
    }
    CHECK_EQ(errors.Filter(ideshell::Severity::Warning, ""), 10);
    CHECK_EQ(errors.Filter(ideshell::Severity::Error, ""), 4);  // i = 0,3,6,9
    CHECK_EQ(errors.Filter(ideshell::Severity::Warning, "boom"), 4);
    CHECK_EQ(errors.Search("meh"), 6);
    /* 负例：空过滤器等于不过滤。 */
    CHECK_EQ(errors.Filter(ideshell::Severity::Info, ""), 10);
}

/* ── codeview：词法规则 ───────────────────────────────────────────────── */

XG_TEST(ExampleModel, CodeviewLexerClassifiesTokens) {
    codeview::Lexer lexer;
    lexer.SetKeywords({"int", "return", "const"});
    std::vector<codeview::TokenSpan> spans;
    lexer.Tokenize("int x = 42; // end", 18, &spans);
    int32_t keywords = 0;
    int32_t numbers = 0;
    int32_t comments = 0;
    for (const codeview::TokenSpan& span : spans) {
        switch (span.kind) {
            case codeview::TokenKind::Keyword: ++keywords; break;
            case codeview::TokenKind::Number: ++numbers; break;
            case codeview::TokenKind::Comment: ++comments; break;
            default: break;
        }
    }
    CHECK_EQ(keywords, 1);
    CHECK_EQ(numbers, 1);
    CHECK_EQ(comments, 1);
    /* 区间必须按起点升序且不重叠。 */
    for (size_t i = 1; i < spans.size(); ++i) {
        CHECK(spans[i].start >= spans[i - 1].start + spans[i - 1].length);
    }
}

XG_TEST(ExampleModel, CodeviewBlockCommentSpansLines) {
    codeview::Lexer lexer;
    std::vector<codeview::TokenSpan> spans;
    lexer.Tokenize("/* start", 8, &spans);
    CHECK(lexer.InBlockComment());
    lexer.Tokenize("middle", 6, &spans);
    int32_t comments = 0;
    for (const codeview::TokenSpan& span : spans) {
        if (span.kind == codeview::TokenKind::Comment) {
            ++comments;
        }
    }
    CHECK_EQ(comments, 1);
    lexer.Tokenize("end */ x", 8, &spans);
    CHECK(!lexer.InBlockComment());
    /* 负例：行尾恰好闭合的块注释**不**算未闭合。 */
    codeview::Lexer lexer2;
    lexer2.Tokenize("/* done */", 10, &spans);
    CHECK(!lexer2.InBlockComment());
}

XG_TEST(ExampleModel, CodeviewBracketMatchingSkipsLiterals) {
    int32_t match = -1;
    CHECK(codeview::Lexer::MatchBracket("foo(bar(baz))", 3, &match));
    CHECK_EQ(match, 12);
    CHECK(codeview::Lexer::MatchBracket("int a[10] = {1, 2};", 5, &match));
    CHECK_EQ(match, 8);
    /* 字面量里的括号不参与配对。 */
    CHECK(codeview::Lexer::MatchBracket("if (a == '{') {", 3, &match));
    CHECK_EQ(match, 12);
    /* 负例：未闭合的括号不得给出匹配。 */
    CHECK(!codeview::Lexer::MatchBracket("unbalanced ( text", 10, &match));
    /* 负例：非括号位置不得给出匹配。 */
    CHECK(!codeview::Lexer::MatchBracket("abc", 1, &match));
}

XG_TEST(ExampleModel, CodeviewIndentWidth) {
    CHECK_EQ(codeview::Lexer::IndentWidth("    x"), 4);
    CHECK_EQ(codeview::Lexer::IndentWidth("\t\tx"), 8);
    CHECK_EQ(codeview::Lexer::IndentWidth("x"), 0);
}

/* ── wordpad：富文本模型 ──────────────────────────────────────────────── */

XG_TEST(ExampleModel, WordpadRunContractAndEmbedding) {
    wordpad::RichDoc doc;
    const int32_t p0 = doc.AddParagraph("Hello 世界", wordpad::Align::Left);
    const int32_t p1 = doc.AddParagraph("居中标题", wordpad::Align::Center);
    CHECK_EQ(doc.ParagraphCount(), 2);
    wordpad::CharStyle bold;
    bold.bold = true;
    CHECK(doc.AddRun(p0, 0, 5, bold));
    CHECK_EQ(doc.RunCount(), 1);
    /* 负例：越界与重叠的 run 必须被拒，且不改变已有 run。 */
    CHECK(!doc.AddRun(p0, 0, 99, bold));
    CHECK(!doc.AddRun(p0, 3, 4, bold));
    CHECK_EQ(doc.RunCount(), 1);
    const int32_t objectId = doc.AddObject("image", "a.png", 32, 32);
    CHECK_EQ(objectId, 0);
    CHECK(doc.AttachObject(p1, objectId));
    /* 负例：挂不存在的对象必须被拒。 */
    CHECK(!doc.AttachObject(p1, 99));
    CHECK_EQ(doc.ObjectCount(), 1);
    /* 字符数（不是字节数）："Hello 世界" = 8 个字符 / 13 字节。 */
    CHECK_EQ(wordpad::RichDoc::CharCount("Hello 世界"), 8);
}

XG_TEST(ExampleModel, WordpadPaginationAndExport) {
    wordpad::RichDoc doc;
    doc.AddParagraph("一", wordpad::Align::Left);
    doc.AddParagraph("二", wordpad::Align::Center);
    doc.AddParagraph("三", wordpad::Align::Justify);
    CHECK_EQ(doc.Paginate(2), 2);
    CHECK_EQ(doc.Paginate(40), 1);
    /* 负例：非法的每页行数不得给出页数。 */
    CHECK_EQ(doc.Paginate(0), 0);
    const std::vector<int32_t> counts = doc.PageParagraphCounts(2);
    CHECK_EQ(static_cast<int32_t>(counts.size()), 2);
    if (counts.size() == 2) {
        CHECK_EQ(counts[0], 2);
        CHECK_EQ(counts[1], 1);
    }
    const std::string html = doc.ExportHtml();
    CHECK(html.find("text-align:center") != std::string::npos);
    CHECK(html.find("text-align:justify") != std::string::npos);
    const std::string rtf = doc.ExportRtf();
    CHECK(rtf.find("{\\rtf1") == 0);
    CHECK(rtf.find("\\qc") != std::string::npos);
    CHECK(rtf.find("\\qj") != std::string::npos);
}
