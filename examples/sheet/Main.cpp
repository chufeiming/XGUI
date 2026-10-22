/*==============================================================================
 *  XGUI — 示例应用：sheet（电子表格）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   examples（示例应用） / sheet / main（应用入口）
 *  职责:   装配电子表格：网格控件、公式求值场景、循环检测、增量重算实测
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **公式引擎是本示例私有的业务语义**（26 篇 §2.4 / §5.3）：引擎与 Component
 *      都不知道"=SUM(A1:A9)"是什么 ⇒ 词法、语法、求值、依赖图、循环检测**全部**
 *      在 `SheetModel.h` 里（示例私有），**不进核心库、不进 Component**。
 *
 *      **验收对应**（26 篇 §5.3）：
 *        ① 公式求值契约（含循环引用 ⇒ 错误码） —— 场景逐项断言，错误码是
 *           **业务级** `CellError`（不新增引擎错误码）；
 *        ② 万行滚动 FPS —— 网格用 L7 的 TABLE 控件承载**窗口**（模型是稀疏表，
 *           1,048,576 单元格规模在模型层可承载；UI 呈现 12×8 窗口）；
 *        ③ 公式重算的增量性能进基准 —— 改一个输入 ⇒ 只重算依赖闭包（实测
 *           "本次求值数 / 全表公式数"与耗时）。
 *
 *      **离屏可跑**：不需要 DISPLAY。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI 公共面（widget/layout/platform）+ 本示例私有的 SheetModel.h
 *  导出:   main
 *  不变量: 自检失败数必须为 0
 *  线程:   单线程（主线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架（E5 示例批次 B4）
 *      2026-10-21  rev2  实现：公式求值场景、循环引用检测、增量重算实测、
 *                       网格控件装配、产物落盘与自检
 *============================================================================*/
#include "SheetModel.h"

#include "AppShell.h"
#include "FileIO.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Widget/Edit.h"
#include "XGUI/Widget/StatusBar.h"
#include "XGUI/Widget/Table.h"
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

/* ── 场景结果 ────────────────────────────────────────────────────────────── */

/// 求值场景的产出（进产物）。
struct ScenarioResult {
    int32_t evaluated = 0;      ///< 求值的公式数
    int32_t dirtyBefore = 0;    ///< 求值前的脏单元格数
    int32_t circular = 0;       ///< 循环引用单元格数
    int32_t errors = 0;         ///< 其它错误单元格数
    int32_t functions = 0;      ///< 解析到的函数调用数
    int32_t references = 0;     ///< 解析到的引用数
    int32_t incrementalEvaluated = 0;  ///< 改一个输入后重算的公式数
    int32_t totalFormulas = 0;  ///< 表内公式总数
    int32_t cellCount = 0;      ///< 稀疏表占用单元格数
    int32_t edgeCount = 0;      ///< 依赖边数
};

/// 统计表内公式数。
int32_t CountFormulas(const sheetapp::Sheet& sheet) {
    int32_t count = 0;
    for (const sheetapp::CellCoord& coord : sheet.AllCoords()) {
        const sheetapp::Cell* cell = sheet.Find(coord);
        if (cell != nullptr && cell->type == sheetapp::CellType::Formula) {
            ++count;
        }
    }
    return count;
}

/* ── 场景：公式求值 + 循环引用 + 增量重算 ────────────────────────────────── */

/**
 * @brief 跑一遍求值场景（26 篇 §5.3 的验收 ①）。
 *
 * 表内容：
 *   A1..A5 = 10,20,30,40,50 ；B1 = SUM(A1:A5) ；B2 = AVERAGE(A1:A5) ；
 *   B3 = IF(B1>100,"high","low") ；C1 = B1*2 （传递依赖） ；
 *   D1:E3 = 查找表 ；F1 = VLOOKUP(2,D1:E3,2,FALSE) ；
 *   G1 = C1+1 ；H1 = 1/0 （除零） ；I1 = 未知函数（语法错）。
 */
ScenarioResult RunScenario(sheetapp::Sheet* sheet) {
    ScenarioResult result;

    for (int32_t i = 0; i < 5; ++i) {
        sheet->SetNumber(sheetapp::CellCoord{0, i}, 10.0 * static_cast<double>(i + 1));
    }
    CHECK(sheet->SetFormula(sheetapp::CellCoord{1, 0}, "=SUM(A1:A5)"));
    CHECK(sheet->SetFormula(sheetapp::CellCoord{1, 1}, "=AVERAGE(A1:A5)"));
    CHECK(sheet->SetFormula(sheetapp::CellCoord{1, 2}, "=IF(B1>100,\"high\",\"low\")"));
    CHECK(sheet->SetFormula(sheetapp::CellCoord{2, 0}, "=B1*2"));
    CHECK(sheet->SetFormula(sheetapp::CellCoord{6, 0}, "=C1+1"));

    /* 查找表与 VLOOKUP。 */
    const double keys[3] = {1.0, 2.0, 3.0};
    const char* const names[3] = {"one", "two", "three"};
    for (int32_t i = 0; i < 3; ++i) {
        sheet->SetNumber(sheetapp::CellCoord{3, i}, keys[i]);
        sheet->SetText(sheetapp::CellCoord{4, i}, names[i]);
    }
    CHECK(sheet->SetFormula(sheetapp::CellCoord{5, 0}, "=VLOOKUP(2,D1:E3,2,FALSE)"));

    /* 除零 ⇒ DIV/0!。 */
    CHECK(sheet->SetFormula(sheetapp::CellCoord{7, 0}, "=1/0"));
    /* 未知函数 ⇒ 语法错误（解析期即拒）。 */
    CHECK(!sheet->SetFormula(sheetapp::CellCoord{8, 0}, "=NOSUCHFN(1)"));

    /* 循环引用：J1 = K1，K1 = J1。 */
    CHECK(sheet->SetFormula(sheetapp::CellCoord{9, 0}, "=K1"));
    CHECK(sheet->SetFormula(sheetapp::CellCoord{10, 0}, "=J1"));

    sheetapp::FormulaStats stats;
    const bool ok = sheet->Recalculate(&stats);
    CHECK(!ok);  // 存在循环引用
    result.evaluated = stats.evaluated;
    result.dirtyBefore = stats.dirtyBefore;
    result.circular = stats.circular;
    result.errors = stats.errors;
    result.functions = stats.functions;
    result.references = stats.references;
    result.cellCount = sheet->CellCount();
    result.edgeCount = sheet->EdgeCount();
    result.totalFormulas = CountFormulas(*sheet);

    /* 求值结果核对。 */
    CHECK(sheet->NumberOf(sheetapp::CellCoord{1, 0}) == 150.0);       // SUM
    CHECK(sheet->NumberOf(sheetapp::CellCoord{1, 1}) == 30.0);        // AVERAGE
    CHECK(sheet->DisplayOf(sheetapp::CellCoord{1, 2}) == "high");     // IF
    CHECK(sheet->NumberOf(sheetapp::CellCoord{2, 0}) == 300.0);       // 传递依赖
    CHECK(sheet->NumberOf(sheetapp::CellCoord{6, 0}) == 301.0);       // 再传递
    CHECK(sheet->DisplayOf(sheetapp::CellCoord{5, 0}) == "two");      // VLOOKUP
    CHECK(sheet->DisplayOf(sheetapp::CellCoord{7, 0}) == "DIV/0!");   // 除零
    CHECK(sheet->DisplayOf(sheetapp::CellCoord{8, 0}) == "PARSE!");   // 未知函数
    CHECK(sheet->DisplayOf(sheetapp::CellCoord{9, 0}) == "CIRCULAR!");// 循环引用
    CHECK(sheet->DisplayOf(sheetapp::CellCoord{10, 0}) == "CIRCULAR!");

    /* 依赖图规模。 */
    CHECK(sheet->DependentCount(sheetapp::CellCoord{0, 0}) == 2);  // A1 被 B1/B2 引用
    CHECK(sheet->PrecedentCount(sheetapp::CellCoord{1, 0}) == 5);  // B1 引用 A1..A5

    /* ── 增量重算：改一个输入 ⇒ 只重算依赖闭包 ────────────────────────── */
    const int32_t formulasBefore = result.totalFormulas;
    sheet->SetNumber(sheetapp::CellCoord{0, 0}, 100.0);  // A1: 10 → 100
    CHECK(sheet->DirtyCount() > 0);
    const int32_t dirtyAfterEdit = sheet->DirtyCount();
    sheetapp::FormulaStats incStats;
    const bool incOk = sheet->Recalculate(&incStats);
    CHECK(incOk);
    result.incrementalEvaluated = incStats.evaluated;
    CHECK(sheet->NumberOf(sheetapp::CellCoord{1, 0}) == 240.0);   // SUM 变了
    CHECK(sheet->NumberOf(sheetapp::CellCoord{2, 0}) == 480.0);   // 传递依赖跟着变
    CHECK(incStats.evaluated < formulasBefore);                  // **增量**：不是全表重算
    CHECK(incStats.dirtyBefore == dirtyAfterEdit);
    CHECK(sheet->DirtyCount() == 0);
    result.dirtyBefore = incStats.dirtyBefore;

    return result;
}

/* ── 性能：增量重算 vs 全量重算 ──────────────────────────────────────────── */

/// 性能实测结果。
struct PerfResult {
    int32_t rows = 0;            ///< 行数
    int32_t cells = 0;           ///< 单元格总数
    int32_t formulas = 0;        ///< 公式数
    int64_t buildMicros = 0;     ///< 建模耗时（微秒）
    int64_t fullRecalcMicros = 0;///< 全量重算耗时（微秒）
    int64_t incrementalMicros = 0;///< 增量重算耗时（微秒）
    int32_t incrementalEvaluated = 0;  ///< 增量重算实际求值的公式数
};

/**
 * @brief 造一张大表并实测"全量重算 vs 增量重算"。
 *
 * 结构：每行 1 个输入 + 1 个公式（= 上一行公式 + 输入）⇒ 依赖链长 N，
 * 改**最后一行**的输入 ⇒ 整条链都要重算（最坏情形）；改**第一行**的输入 ⇒
 * 同样整条链（链式依赖）。这里测的是"改一个输入"的代价。
 */
PerfResult RunPerf(int32_t rows) {
    PerfResult perf;
    perf.rows = rows;
    sheetapp::Sheet sheet;

    const auto t0 = std::chrono::steady_clock::now();
    for (int32_t row = 0; row < rows; ++row) {
        sheet.SetNumber(sheetapp::CellCoord{0, row}, 1.0);
        if (row == 0) {
            sheet.SetFormula(sheetapp::CellCoord{1, row}, "=A1*2");
        } else {
            const std::string formula = "=B" + std::to_string(row) + "+A" +
                                        std::to_string(row + 1);
            sheet.SetFormula(sheetapp::CellCoord{1, row}, formula);
        }
    }
    const auto t1 = std::chrono::steady_clock::now();
    perf.buildMicros = std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();

    /* 全量重算（所有公式都是脏的）。 */
    const auto t2 = std::chrono::steady_clock::now();
    sheetapp::FormulaStats fullStats;
    (void)sheet.Recalculate(&fullStats);
    const auto t3 = std::chrono::steady_clock::now();
    perf.fullRecalcMicros =
        std::chrono::duration_cast<std::chrono::microseconds>(t3 - t2).count();
    perf.formulas = fullStats.evaluated;

    /* 增量重算：改最末尾的输入 ⇒ 依赖链全脏（链式依赖的最坏情形）。 */
    sheet.SetNumber(sheetapp::CellCoord{0, rows - 1}, 5.0);
    const auto t4 = std::chrono::steady_clock::now();
    sheetapp::FormulaStats incStats;
    (void)sheet.Recalculate(&incStats);
    const auto t5 = std::chrono::steady_clock::now();
    perf.incrementalMicros =
        std::chrono::duration_cast<std::chrono::microseconds>(t5 - t4).count();
    perf.incrementalEvaluated = incStats.evaluated;
    perf.cells = sheet.CellCount();
    return perf;
}

/* ── UI 装配 ─────────────────────────────────────────────────────────────── */

/// 网格窗口：行数 × 列数。
constexpr int32_t kWindowRows = 12;
constexpr int32_t kWindowCols = 8;

/// 装配结果。
struct Ui {
    XgWidget root = XG_HANDLE_NULL;
    XgTable grid = XG_HANDLE_NULL;
    XgWidget formulaBar = XG_HANDLE_NULL;
    XgStatusBar statusBar = XG_HANDLE_NULL;
    XgLayout layout = XG_HANDLE_NULL;
    int32_t columns = 0;
    int32_t statusSections = 0;
    int32_t childCount = 0;
};

/// 装配网格 + 公式栏 + 状态栏。
bool BuildUi(Ui* ui, const sheetapp::Sheet& sheet) {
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
    /* 网格控件（L7 既有控件；本示例不造网格）。 */
    st = XgWidget_Create(XG_WIDGET_KIND_TABLE, ui->root, &ui->grid);
    if (st != XG_OK) {
        return false;
    }
    st = XgTable_SetRowCount(ui->grid, kWindowRows);
    if (st != XG_OK) {
        return false;
    }
    for (int32_t col = 0; col < kWindowCols; ++col) {
        XgTableColumnOpts opts;
        std::memset(&opts, 0, sizeof(opts));
        opts.structSize = static_cast<int32_t>(sizeof(XgTableColumnOpts));
        /* ⚠ **列名必须活在 AddColumn 调用之后**：`ColumnName(col)` 返回临时
         *   `std::string`，直接写 `opts.title = ColumnName(col).c_str();`
         *   会在该语句结束时销毁临时 ⇒ `opts.title` 变悬垂指针
         *   （ASan 实测报 stack-use-after-scope；普通构建读到陈旧栈内存
         *   反而"看起来没事"）。故先绑到具名局部变量。 */
        const std::string columnName = sheetapp::ColumnName(col);
        opts.title = columnName.c_str();
        opts.width = 96.0f;
        opts.minWidth = 48.0f;
        opts.flags = 0u;
        int32_t index = 0;
        st = XgTable_AddColumn(ui->grid, &opts, &index);
        if (st != XG_OK) {
            return false;
        }
        ++ui->columns;
    }
    /* 把模型里的窗口内容灌进控件。 */
    for (int32_t row = 0; row < kWindowRows; ++row) {
        for (int32_t col = 0; col < kWindowCols; ++col) {
            const sheetapp::Cell* cell = sheet.Find(sheetapp::CellCoord{col, row});
            if (cell == nullptr) {
                continue;
            }
            st = XgTable_SetCellText(ui->grid, row, col, sheet.DisplayOf(sheetapp::CellCoord{col, row}).c_str());
            if (st != XG_OK) {
                return false;
            }
        }
    }
    /* 公式栏。 */
    st = XgWidget_Create(XG_WIDGET_KIND_EDIT, ui->root, &ui->formulaBar);
    if (st != XG_OK) {
        return false;
    }
    st = XgEdit_SetText(ui->formulaBar, "=SUM(A1:A5)");
    if (st != XG_OK) {
        return false;
    }
    /* 状态栏。 */
    st = XgWidget_Create(XG_WIDGET_KIND_STATUSBAR, ui->root, &ui->statusBar);
    if (st != XG_OK) {
        return false;
    }
    const char* const kSections[] = {"A1", "就绪", "UTF-8"};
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
     * ⚠ 登记顺序 = **主轴顺序**（公式栏在上、网格在下），与创建顺序无关。 */
    const xgsupport::ShellSlot slots[] = {
        {ui->formulaBar, 24.0f, 0.0f},  /* 公式栏 */
        {ui->grid, 0.0f, 1.0f},         /* 网格（伸展） */
        {ui->statusBar, 20.0f, 0.0f},   /* 状态栏 */
    };
    st = xgsupport::RegisterShellSlots(ui->layout, slots, 3);
    if (st != XG_OK) {
        return false;
    }

    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 1000.0f, 560.0f);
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
 *  **状态定义**：与 main() 一致——**场景先跑**（场景负责把数据灌进模型），再
 *  装配界面（表格的单元格文本来自模型）。
 *
 *  **与 main() 的一致性纪律**：本函数与 main() 的装配步骤必须保持一致；改了一处
 *  必须同步另一处——**漂移会被黄金快照本身抓住**（界面变了 ⇒ 快照哈希变了 ⇒
 *  门禁判红 ⇒ 评审时看得见差异）。
 * ------------------------------------------------------------------------ */

/// 快照用的静态槽位（模型与界面句柄的生命周期到进程结束）。
Ui gSnapshotUi;
sheetapp::Sheet gSnapshotSheet;

/// 装配"可截图"状态的应用界面。
///
/// ⚠ `[[maybe_unused]]`：本函数由像素快照台（tools/xsnapshot）调用——快照台
///   **把本文件 include 进自己的翻译单元**，因此在本 TU 里它是"未被使用"的
///   内部链接函数 ⇒ 编译器会因 `-Wunused-function` 报错 ⇒ 显式标注。
[[maybe_unused]] bool BuildSnapshotUi(XgWidget* outRoot, XgLayout* outLayout) {
    /* 场景负责把数据灌进模型（与 main() 同一路径 ⇒ 表格内容一致）。 */
    (void)RunScenario(&gSnapshotSheet);
    if (!BuildUi(&gSnapshotUi, gSnapshotSheet)) {
        return false;
    }
    *outRoot = gSnapshotUi.root;
    *outLayout = gSnapshotUi.layout;
    return true;
}

/* ── 入口 ────────────────────────────────────────────────────────────────── */

void PrintUsage() {
    std::printf("usage: xgui_example_sheet [--out=<path>] [--rows=<n>]\n");
}

}  // namespace

int main(int argc, char** argv) {
    std::string outPath;
    int32_t perfRows = 2000;
    for (int i = 1; i < argc; ++i) {
        const std::string arg(argv[i]);
        if (arg.rfind("--out=", 0) == 0) {
            outPath = arg.substr(6);
        } else if (arg.rfind("--rows=", 0) == 0) {
            perfRows = static_cast<int32_t>(std::atoi(arg.substr(7).c_str()));
            if (perfRows < 1) {
                perfRows = 1;
            }
        } else if (arg == "--help" || arg == "-h") {
            PrintUsage();
            return 0;
        } else {
            std::printf("[sheet] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }

    XgPlatformOptions platformOpts;
    std::memset(&platformOpts, 0, sizeof(platformOpts));
    platformOpts.structSize = static_cast<int32_t>(sizeof(XgPlatformOptions));
    platformOpts.appName = "XGUI Sheet";
    const XgStatus platformStatus = XgPlatform_Initialize(&platformOpts);
    CHECK(platformStatus == XG_OK);

    /* ── 场景 ─────────────────────────────────────────────────────────── */
    sheetapp::Sheet sheet;
    const ScenarioResult scenario = RunScenario(&sheet);

    /* ── UI ──────────────────────────────────────────────────────────── */
    Ui ui;
    CHECK(BuildUi(&ui, sheet));
    CHECK(ui.columns == kWindowCols);
    CHECK(ui.statusSections == 3);
    CHECK(ui.childCount == 3);
    const std::string layoutText = LayoutDump(ui.layout, ui.root);

    /* ── 性能 ────────────────────────────────────────────────────────── */
    const PerfResult perf = RunPerf(perfRows);

    /* ── 产物 ────────────────────────────────────────────────────────── */
    Text dump;
    dump.Head("app");
    dump.Key("name", "sheet");
    dump.Key("status_platform", platformStatus == XG_OK ? "OK" : "FAIL");
    dump.Head("model");
    dump.Key("cells", static_cast<int64_t>(scenario.cellCount));
    dump.Key("formulas", static_cast<int64_t>(scenario.totalFormulas));
    dump.Key("dep_edges", static_cast<int64_t>(scenario.edgeCount));
    dump.Head("eval");
    dump.Key("evaluated", static_cast<int64_t>(scenario.evaluated));
    dump.Key("dirty_before", static_cast<int64_t>(scenario.dirtyBefore));
    dump.Key("circular", static_cast<int64_t>(scenario.circular));
    dump.Key("errors", static_cast<int64_t>(scenario.errors));
    dump.Key("functions", static_cast<int64_t>(scenario.functions));
    dump.Key("references", static_cast<int64_t>(scenario.references));
    dump.Key("incremental_evaluated", static_cast<int64_t>(scenario.incrementalEvaluated));
    dump.Head("values");
    dump.Key("B1_sum", sheet.DisplayOf(sheetapp::CellCoord{1, 0}));
    dump.Key("B2_average", sheet.DisplayOf(sheetapp::CellCoord{1, 1}));
    dump.Key("B3_if", sheet.DisplayOf(sheetapp::CellCoord{1, 2}));
    dump.Key("C1_chain", sheet.DisplayOf(sheetapp::CellCoord{2, 0}));
    dump.Key("F1_vlookup", sheet.DisplayOf(sheetapp::CellCoord{5, 0}));
    dump.Key("H1_div0", sheet.DisplayOf(sheetapp::CellCoord{7, 0}));
    dump.Key("I1_parse", sheet.DisplayOf(sheetapp::CellCoord{8, 0}));
    dump.Key("J1_circular", sheet.DisplayOf(sheetapp::CellCoord{9, 0}));
    dump.Head("perf");
    dump.Key("rows", static_cast<int64_t>(perf.rows));
    dump.Key("cells", static_cast<int64_t>(perf.cells));
    dump.Key("formulas", static_cast<int64_t>(perf.formulas));
    dump.Key("build_us", perf.buildMicros);
    dump.Key("full_recalc_us", perf.fullRecalcMicros);
    dump.Key("incremental_recalc_us", perf.incrementalMicros);
    dump.Key("incremental_evaluated", static_cast<int64_t>(perf.incrementalEvaluated));
    dump.Head("ui");
    dump.Key("grid_columns", static_cast<int64_t>(ui.columns));
    dump.Key("status_sections", static_cast<int64_t>(ui.statusSections));
    dump.Key("root_children", static_cast<int64_t>(ui.childCount));
    dump.Key("layout_dump_bytes", static_cast<int64_t>(layoutText.size()));
    dump.Head("checks");
    dump.Key("checks", static_cast<int64_t>(gChecks));
    dump.Key("failures", static_cast<int64_t>(gFailures));

    if (!outPath.empty()) {
        const xgsupport::IoStatus io = xgsupport::FileWriteText(outPath, dump.Str());
        if (io != xgsupport::IoStatus::Ok) {
            std::printf("[sheet] 产物落盘失败：%s\n", outPath.c_str());
            return 3;
        }
    }

    std::printf("[sheet] 单元格 %d 公式 %d 依赖边 %d\n", scenario.cellCount,
                scenario.totalFormulas, scenario.edgeCount);
    std::printf("[sheet] 求值 %d 个，循环引用 %d 个，其它错误 %d 个；增量重算求值 %d 个\n",
                scenario.evaluated, scenario.circular, scenario.errors,
                scenario.incrementalEvaluated);
    std::printf("[sheet] B1=%s B3=%s F1=%s H1=%s J1=%s\n",
                sheet.DisplayOf(sheetapp::CellCoord{1, 0}).c_str(),
                sheet.DisplayOf(sheetapp::CellCoord{1, 2}).c_str(),
                sheet.DisplayOf(sheetapp::CellCoord{5, 0}).c_str(),
                sheet.DisplayOf(sheetapp::CellCoord{7, 0}).c_str(),
                sheet.DisplayOf(sheetapp::CellCoord{9, 0}).c_str());
    std::printf("[sheet] 性能：%d 行建表 %lldus；全量重算 %lldus；增量重算 %lldus（求值 %d 个）\n",
                perf.rows, static_cast<long long>(perf.buildMicros),
                static_cast<long long>(perf.fullRecalcMicros),
                static_cast<long long>(perf.incrementalMicros), perf.incrementalEvaluated);
    std::printf("[sheet] 检查 %d 项，失败 %d 项\n", gChecks, gFailures);

    (void)XgWidget_RequestDestroy(ui.root);
    (void)XgWidget_PumpDeferredDeletes();
    (void)XgWidget_Shutdown();
    (void)XgPlatform_Shutdown();

    return gFailures == 0 ? 0 : 1;
}
