/*==============================================================================
 *  XGUI — 示例应用：sheet（电子表格）
 *------------------------------------------------------------------------------
 *  文件:   SheetModel.h
 *  模块:   examples（示例应用） / sheet / model（私有业务模型）
 *  职责:   稀疏单元格表 + 公式词法/语法/求值 + 依赖图 + 增量重算 + 循环检测
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **公式引擎是本示例的私有业务语义**（26 篇 §2.4 / §5.3）："`=SUM(A1:A9)` 是
 *      什么"是业务决定 ⇒ 留在 `examples/sheet`，**不进 Component、不进核心库**。
 *      同一个道理：公式语言、单元格地址规则、错误语义都是本应用自己的。
 *
 *      **全程无递归**（01 篇纪律）：词法、语法（shunting-yard 调度场法）、求值
 *      （逆波兰式 + 显式栈）、依赖图遍历（Kahn 拓扑排序）**全部迭代实现** ⇒
 *      公式嵌套深度不受调用栈限制。
 *
 *      **求值顺序由依赖图决定**：改一个单元格 ⇒ 只有**依赖它的**单元格需要重算
 *      （增量重算）；重算用 Kahn 算法在"脏子图"上做拓扑排序，**排不出顺序的
 *      就是循环引用**（循环检测与增量重算是同一套机制的两个出口）。
 *
 *      **错误码是业务级的**：不新增引擎错误码（01 篇纪律），本示例自定义
 *      `CellError` 枚举（循环引用/语法错/除零/未知函数/引用越界）。
 *------------------------------------------------------------------------------
 *  依赖:   C++ 标准库（无引擎依赖 ⇒ 业务模型与引擎解耦）
 *  导出:   sheetapp::CellCoord、sheetapp::CellType、sheetapp::CellError、
 *          sheetapp::Cell、sheetapp::Sheet、sheetapp::FormulaStats
 *  不变量: · 单元格表按 (列,行) 稀疏存储，坐标非负；
 *          · 依赖图无自环（自引用在求值时判为循环引用）；
 *          · `Recalculate()` 返回后不存在"脏但未求值"的单元格
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E5 示例批次 B4：sheet 私有业务模型）
 *      2026-10-24  rev2  删掉 `Evaluator::stats_`（**死私有字段**，clang 报
 *                      `-Wunused-private-field` ⇒ gcc 构型看不见 ⇒ clang 构型
 *                      编不过）。**先查清意图再删**：`FormulaStats` 的 6 个字段
 *                      （evaluated/dirtyBefore/circular/errors/functions/
 *                      references）**全部**在 `EvaluateCell` 里就地统计
 *                      （解析期计 functions/references、求值期计 errors/
 *                      evaluated、拓扑排序期计 circular）⇒ 求值器**不需要**
 *                      持有 stats 指针 ⇒ 属"初版遗留、从未被读"的死字段
 *                      （本仓私有嵌套类 ⇒ 无 ABI 影响）⇒ 连同构造参数一并删除。
 *                      **行为零变化**（统计值与判据逐项不变）。
 *============================================================================*/
#ifndef XGUI_EXAMPLES_SHEET_SHEETMODEL_H
#define XGUI_EXAMPLES_SHEET_SHEETMODEL_H

#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace sheetapp {

/* ── 坐标与单元格 ────────────────────────────────────────────────────────── */

/// 单元格坐标（列、行；均 0 基）。
struct CellCoord {
    int32_t col = 0;
    int32_t row = 0;

    /// 字典序（先列后行）——依赖图与排序都依赖它。
    bool operator<(const CellCoord& other) const {
        if (col != other.col) {
            return col < other.col;
        }
        return row < other.row;
    }
    /// 相等。
    bool operator==(const CellCoord& other) const {
        return col == other.col && row == other.row;
    }
    /// 不等。
    bool operator!=(const CellCoord& other) const { return !(*this == other); }
};

/// 单元格类型。
enum class CellType : int32_t {
    Empty = 0,   ///< 空
    Number = 1,  ///< 数字
    Text = 2,    ///< 文本
    Formula = 3, ///< 公式
};

/// 业务级错误码（**不新增引擎错误码**；本枚举是本示例的领域错误）。
enum class CellError : int32_t {
    None = 0,             ///< 无错
    CircularReference = 1,///< 循环引用
    ParseError = 2,       ///< 语法错误
    UnknownName = 3,      ///< 未知函数名
    DivideByZero = 4,     ///< 除零
    BadReference = 5,     ///< 引用越界
    BadArgument = 6,      ///< 参数个数/类型不对
};

/// 错误码的稳定文本（产物与断言用）。
const char* CellErrorText(CellError error);

/// 单元格（值 + 公式 + 求值结果 + 脏标记）。
struct Cell {
    CellType type = CellType::Empty;  ///< 类型
    double number = 0.0;              ///< 数字值（Number 单元格）
    std::string text;                 ///< 文本值（Text 单元格）或公式源码（Formula）
    CellError error = CellError::None;///< 求值错误
    double value = 0.0;               ///< 求值结果（数字；公式单元格用）
    std::string valueText;            ///< 求值结果（文本；公式单元格用）
    bool dirty = false;               ///< 是否需要重算
};

/// 列号 → 列名（0 ⇒ A，25 ⇒ Z，26 ⇒ AA）。
std::string ColumnName(int32_t col);

/// 坐标 → 地址文本（如 "B3"）。
std::string CellAddress(CellCoord coord);

/// 地址文本 → 坐标（解析失败返回 false）。
bool ParseCellAddress(const std::string& text, CellCoord* out);

/// 求值统计（一次重算的产出）。
struct FormulaStats {
    int32_t evaluated = 0;      ///< 本次求值的公式单元格数
    int32_t dirtyBefore = 0;    ///< 求值前的脏单元格数
    int32_t circular = 0;       ///< 判为循环引用的单元格数
    int32_t errors = 0;         ///< 求值出错（不含循环引用）的单元格数
    int32_t functions = 0;      ///< 解析到的函数调用数
    int32_t references = 0;     ///< 解析到的单元格引用数
};

/// 一次公式解析的统计（词法/语法阶段产出）。
struct ParseInfo {
    int32_t functions = 0;   ///< 函数调用数
    int32_t references = 0;  ///< 单元格引用数
    int32_t ranges = 0;      ///< 区间引用数
};

/* ── 公式引擎（私有） ────────────────────────────────────────────────────── */

class Sheet;  ///< 前置声明（函数表要取 Sheet*）

namespace detail {

/// 词法记号种类。
enum class TokKind : int32_t {
    End = 0,
    Number = 1,
    Text = 2,
    Identifier = 3,  ///< 函数名或逻辑常量
    CellRef = 4,     ///< 单元格引用
    Range = 5,       ///< 区间引用（A1:B9）
    Op = 6,          ///< 运算符
    LParen = 7,
    RParen = 8,
    Comma = 9
};

/// 词法记号。
struct Token {
    TokKind kind = TokKind::End;
    double number = 0.0;      ///< Number
    std::string text;         ///< Text / Identifier
    char op = '\0';           ///< Op
    CellCoord refBegin;       ///< CellRef / Range 的起点
    CellCoord refEnd;         ///< Range 的终点
};

/// 运算符优先级（数值越大越紧）。
int OpPrecedence(char op);

/// 求值栈上的一个值。
struct Value {
    enum class Kind : int32_t { Number, Text, Bool, Error, Range };
    Kind kind = Kind::Number;
    double number = 0.0;
    bool boolean = false;
    std::string text;
    CellError error = CellError::None;
    CellCoord rangeBegin;
    CellCoord rangeEnd;
};

/// 词法分析（迭代；产出记号序列）。
bool Lex(const std::string& formula, std::vector<Token>* out);

/** 语法分析（调度场法 ⇒ 逆波兰式；全程迭代、无递归）。
 *  @param[in]  formula 公式源码（以 '=' 开头或不含）。
 *  @param[out] out     逆波兰式记号序列。
 *  @param[out] info    解析统计（函数数/引用数）。
 *  @return true 表示语法正确。
 */
bool Parse(const std::string& formula, std::vector<Token>* out, ParseInfo* info);

/// 函数表（名字 + 实现）。
using FnPtr = Value (*)(const std::vector<Value>&, const Sheet*);
/// 查函数（找不到返回 nullptr）。
FnPtr LookupFunction(const std::string& name);

}  // namespace detail

/* ── 工作表 ──────────────────────────────────────────────────────────────── */

/// 工作表：稀疏单元格表 + 依赖图 + 重算。
class Sheet {
public:
    /* ── 写入 ──────────────────────────────────────────────────────────── */

    /// 写数字。
    void SetNumber(CellCoord coord, double value) {
        Cell cell;
        cell.type = CellType::Number;
        cell.number = value;
        cell.value = value;
        PutCell(coord, cell);
    }

    /// 写文本。
    void SetText(CellCoord coord, const std::string& value) {
        Cell cell;
        cell.type = CellType::Text;
        cell.text = value;
        cell.valueText = value;
        PutCell(coord, cell);
    }

    /**
     * @brief 写公式。
     * @param[in] coord  坐标。
     * @param[in] formula 公式源码（"=SUM(A1:A9)" 或 "SUM(A1:A9)"）。
     * @return true 表示公式**语法**正确（语义错误在求值时暴露）。
     * @note 写入即置脏 ⇒ 下次 `Recalculate()` 会重算它与所有依赖者。
     */
    bool SetFormula(CellCoord coord, const std::string& formula) {
        Cell cell;
        cell.type = CellType::Formula;
        cell.text = formula;
        ParseInfo info;
        std::vector<detail::Token> rpn;
        const bool ok = detail::Parse(formula, &rpn, &info);
        if (!ok) {
            cell.error = CellError::ParseError;
        }
        PutCell(coord, cell);
        return ok;
    }

    /* ── 读取 ──────────────────────────────────────────────────────────── */

    /// 查单元格（不存在返回 nullptr）。
    const Cell* Find(CellCoord coord) const {
        const auto it = cells_.find(coord);
        if (it == cells_.end()) {
            return nullptr;
        }
        return &it->second;
    }

    /// 单元格数（稀疏表的实际占用）。
    int32_t CellCount() const { return static_cast<int32_t>(cells_.size()); }

    /// 脏单元格数。
    int32_t DirtyCount() const {
        int32_t count = 0;
        for (const auto& entry : cells_) {
            if (entry.second.dirty) {
                ++count;
            }
        }
        return count;
    }

    /// 依赖图规模：依赖边总数。
    int32_t EdgeCount() const { return static_cast<int32_t>(precedents_.size()); }

    /// 某单元格的前置依赖数（它引用了多少个单元格）。
    int32_t PrecedentCount(CellCoord coord) const {
        const auto it = precedents_.find(coord);
        if (it == precedents_.end()) {
            return 0;
        }
        return static_cast<int32_t>(it->second.size());
    }

    /// 某单元格的直接依赖者数（多少个单元格引用了它）。
    int32_t DependentCount(CellCoord coord) const {
        const auto it = dependents_.find(coord);
        if (it == dependents_.end()) {
            return 0;
        }
        return static_cast<int32_t>(it->second.size());
    }

    /* ── 求值 ──────────────────────────────────────────────────────────── */

    /**
     * @brief 重算所有脏单元格（增量重算 + 循环检测）。
     *
     * 机制：Kahn 拓扑排序跑在"脏子图"上 ⇒ 只有依赖链上的单元格被重算；
     * **排不出顺序的脏单元格即处于循环引用中** ⇒ 标记为
     * `CellError::CircularReference`。
     *
     * @param[out] stats 本次重算统计（可空）。
     * @return true 表示没有循环引用。
     */
    bool Recalculate(FormulaStats* stats) {
        FormulaStats local;
        if (stats == nullptr) {
            stats = &local;
        }
        stats->evaluated = 0;
        stats->dirtyBefore = DirtyCount();
        stats->circular = 0;
        stats->errors = 0;
        stats->functions = 0;
        stats->references = 0;

        /* 脏集合。 */
        std::set<CellCoord> dirty;
        for (const auto& entry : cells_) {
            if (entry.second.dirty) {
                dirty.insert(entry.first);
            }
        }
        if (dirty.empty()) {
            return true;
        }

        /* 脏子图内的入度（= 脏前置依赖数）。 */
        std::map<CellCoord, int32_t> indegree;
        for (const CellCoord& coord : dirty) {
            int32_t degree = 0;
            const auto it = precedents_.find(coord);
            if (it != precedents_.end()) {
                for (const CellCoord& precedent : it->second) {
                    if (dirty.find(precedent) != dirty.end()) {
                        ++degree;
                    }
                }
            }
            indegree[coord] = degree;
        }

        /* Kahn：入度为 0 的先算。 */
        std::vector<CellCoord> ready;
        for (const auto& entry : indegree) {
            if (entry.second == 0) {
                ready.push_back(entry.first);
            }
        }
        std::set<CellCoord> done;
        while (!ready.empty()) {
            const CellCoord coord = ready.back();
            ready.pop_back();
            if (done.find(coord) != done.end()) {
                continue;
            }
            done.insert(coord);
            EvaluateCell(coord, stats);
            const auto dependentsIt = dependents_.find(coord);
            if (dependentsIt == dependents_.end()) {
                continue;
            }
            for (const CellCoord& dependent : dependentsIt->second) {
                if (dirty.find(dependent) == dirty.end()) {
                    continue;
                }
                const auto degreeIt = indegree.find(dependent);
                if (degreeIt == indegree.end()) {
                    continue;
                }
                --degreeIt->second;
                if (degreeIt->second == 0) {
                    ready.push_back(dependent);
                }
            }
        }

        /* 剩下的脏单元格 = 循环引用（或其下游）。 */
        for (const CellCoord& coord : dirty) {
            if (done.find(coord) != done.end()) {
                continue;
            }
            Cell* cell = MutableCell(coord);
            if (cell != nullptr) {
                cell->error = CellError::CircularReference;
                cell->value = 0.0;
                cell->valueText.clear();
                cell->dirty = false;
            }
            ++stats->circular;
        }
        return stats->circular == 0;
    }

    /// 单个单元格的当前值（数字）；非数字返回 0。
    double NumberOf(CellCoord coord) const {
        const Cell* cell = Find(coord);
        if (cell == nullptr) {
            return 0.0;
        }
        if (cell->type == CellType::Number) {
            return cell->number;
        }
        return cell->value;
    }

    /// 单个单元格的显示文本。
    std::string DisplayOf(CellCoord coord) const {
        const Cell* cell = Find(coord);
        if (cell == nullptr) {
            return std::string();
        }
        if (cell->error != CellError::None) {
            return std::string(CellErrorText(cell->error));
        }
        if (cell->type == CellType::Text) {
            return cell->text;
        }
        if (cell->type == CellType::Number) {
            return FormatNumber(cell->number);
        }
        if (!cell->valueText.empty()) {
            return cell->valueText;
        }
        return FormatNumber(cell->value);
    }

    /// 数字 → 显示文本（最多 6 位小数；去掉尾随零）。
    static std::string FormatNumber(double value);

    /// 公式单元格的源码（不存在或非公式返回空串）。
    std::string FormulaOf(CellCoord coord) const {
        const Cell* cell = Find(coord);
        if (cell == nullptr || cell->type != CellType::Formula) {
            return std::string();
        }
        return cell->text;
    }

    /// 全部坐标（按字典序；供产物列举）。
    std::vector<CellCoord> AllCoords() const {
        std::vector<CellCoord> coords;
        coords.reserve(cells_.size());
        for (const auto& entry : cells_) {
            coords.push_back(entry.first);
        }
        return coords;
    }

private:
    /// 取可写单元格（不存在返回 nullptr）。
    Cell* MutableCell(CellCoord coord) {
        const auto it = cells_.find(coord);
        if (it == cells_.end()) {
            return nullptr;
        }
        return &it->second;
    }

    /// 写入单元格并更新依赖图（增量重算的入口）。
    void PutCell(CellCoord coord, const Cell& cell) {
        /* 先摘掉旧依赖边。 */
        const auto oldPrecedents = precedents_.find(coord);
        if (oldPrecedents != precedents_.end()) {
            for (const CellCoord& precedent : oldPrecedents->second) {
                const auto dependentIt = dependents_.find(precedent);
                if (dependentIt == dependents_.end()) {
                    continue;
                }
                std::vector<CellCoord>& list = dependentIt->second;
                for (size_t i = 0; i < list.size(); ++i) {
                    if (list[i] == coord) {
                        list.erase(list.begin() + static_cast<int64_t>(i));
                        break;
                    }
                }
            }
            precedents_.erase(oldPrecedents);
        }

        cells_[coord] = cell;
        Cell& stored = cells_[coord];
        stored.dirty = false;

        /* 重建依赖边（公式单元格才有）。 */
        if (stored.type == CellType::Formula) {
            ParseInfo info;
            std::vector<detail::Token> rpn;
            if (detail::Parse(stored.text, &rpn, &info)) {
                std::set<CellCoord> refs;
                for (const detail::Token& token : rpn) {
                    if (token.kind == detail::TokKind::CellRef) {
                        refs.insert(token.refBegin);
                    } else if (token.kind == detail::TokKind::Range) {
                        CollectRangeCells(token.refBegin, token.refEnd, &refs);
                    }
                }
                std::vector<CellCoord> edges(refs.begin(), refs.end());
                precedents_[coord] = edges;
                for (const CellCoord& precedent : edges) {
                    dependents_[precedent].push_back(coord);
                }
            }
        }
        /* ⚠ **置脏必须沿依赖图传递**：改了 A1 ⇒ 引用它的公式脏 ⇒ 引用那些公式的
         *   公式也脏（传递闭包）。只标直接依赖者是最常见的"增量重算漏算"bug。 */
        MarkDirty(coord);
    }

    /// 沿依赖图传递置脏（迭代 BFS；无递归）。
    void MarkDirty(CellCoord start) {
        std::vector<CellCoord> stack;
        stack.push_back(start);
        std::set<CellCoord> seen;
        while (!stack.empty()) {
            const CellCoord coord = stack.back();
            stack.pop_back();
            if (!seen.insert(coord).second) {
                continue;
            }
            Cell* cell = MutableCell(coord);
            if (cell != nullptr && cell->type == CellType::Formula) {
                cell->dirty = true;
            }
            const auto dependentIt = dependents_.find(coord);
            if (dependentIt == dependents_.end()) {
                continue;
            }
            for (const CellCoord& dependent : dependentIt->second) {
                stack.push_back(dependent);
            }
        }
    }

    /// 区间内的单元格（**上限保护**：单区间最多 65536 格）。
    static void CollectRangeCells(CellCoord begin, CellCoord end,
                                  std::set<CellCoord>* out) {
        const int32_t colFirst = (begin.col < end.col) ? begin.col : end.col;
        const int32_t colLast = (begin.col < end.col) ? end.col : begin.col;
        const int32_t rowFirst = (begin.row < end.row) ? begin.row : end.row;
        const int32_t rowLast = (begin.row < end.row) ? end.row : begin.row;
        int32_t budget = 65536;
        for (int32_t row = rowFirst; row <= rowLast && budget > 0; ++row) {
            for (int32_t col = colFirst; col <= colLast && budget > 0; ++col) {
                out->insert(CellCoord{col, row});
                --budget;
            }
        }
    }

    /// 求值单个公式单元格。
    void EvaluateCell(CellCoord coord, FormulaStats* stats);

    /// 求值器（迭代求值 RPN）。
    class Evaluator {
    public:
        Evaluator(const Sheet* sheet) : sheet_(sheet) {}
        /// 求值一个公式单元格的 RPN。
        detail::Value Eval(const std::vector<detail::Token>& rpn, CellCoord origin);

    private:
        const Sheet* sheet_ = nullptr;
    };

    std::map<CellCoord, Cell> cells_;             ///< 稀疏单元格表
    std::map<CellCoord, std::vector<CellCoord>> precedents_;  ///< 坐标 → 它引用的单元格
    std::map<CellCoord, std::vector<CellCoord>> dependents_;   ///< 坐标 → 引用它的单元格
};

/* ═══════════════════════════════════════════════════════════════════════════
 *  实现（header-only：模型以 inline 形式落地，单元测试可直接 include 断言）
 * ═══════════════════════════════════════════════════════════════════════════ */

/// 错误码文本。
inline const char* CellErrorText(CellError error) {
    switch (error) {
        case CellError::None: return "OK";
        case CellError::CircularReference: return "CIRCULAR!";
        case CellError::ParseError: return "PARSE!";
        case CellError::UnknownName: return "NAME?";
        case CellError::DivideByZero: return "DIV/0!";
        case CellError::BadReference: return "REF!";
        case CellError::BadArgument: return "VALUE!";
        default: return "ERR!";
    }
}

/// 列号 → 列名。
inline std::string ColumnName(int32_t col) {
    if (col < 0) {
        return std::string();
    }
    std::string name;
    int32_t value = col;
    do {
        name.insert(name.begin(), static_cast<char>('A' + (value % 26)));
        value = value / 26 - 1;
    } while (value >= 0);
    return name;
}

/// 坐标 → 地址文本。
inline std::string CellAddress(CellCoord coord) {
    return ColumnName(coord.col) + std::to_string(coord.row + 1);
}

/// 地址文本 → 坐标。
inline bool ParseCellAddress(const std::string& text, CellCoord* out) {
    if (out == nullptr || text.empty()) {
        return false;
    }
    size_t i = 0;
    int32_t col = 0;
    bool anyCol = false;
    while (i < text.size() && text[i] == '$') {
        ++i;
    }
    while (i < text.size() && text[i] >= 'A' && text[i] <= 'Z') {
        col = col * 26 + (text[i] - 'A' + 1);
        anyCol = true;
        ++i;
    }
    if (!anyCol) {
        return false;
    }
    while (i < text.size() && text[i] == '$') {
        ++i;
    }
    if (i >= text.size() || text[i] < '0' || text[i] > '9') {
        return false;
    }
    int32_t row = 0;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
        row = row * 10 + (text[i] - '0');
        ++i;
    }
    if (i != text.size() || row <= 0) {
        return false;
    }
    out->col = col - 1;
    out->row = row - 1;
    return true;
}

/// 数字 → 显示文本。
inline std::string Sheet::FormatNumber(double value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.6f", value);
    std::string text(buffer);
    if (text.find('.') != std::string::npos) {
        while (!text.empty() && text.back() == '0') {
            text.pop_back();
        }
        if (!text.empty() && text.back() == '.') {
            text.pop_back();
        }
    }
    if (text == "-0") {
        text = "0";
    }
    return text;
}

namespace detail {

/// 运算符优先级。
inline int OpPrecedence(char op) {
    switch (op) {
        case '=': case '<': case '>': return 1;   // 比较
        case '+': case '-': return 2;             // 加减
        case '*': case '/': return 3;             // 乘除
        case '^': return 4;                       // 幂
        case '~': return 5;                       // 一元负号
        default: return 0;
    }
}

/// 是否为标识符字符。
inline bool IsIdentStart(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

/// 是否为标识符续字符。
inline bool IsIdentPart(char c) {
    return IsIdentStart(c) || (c >= '0' && c <= '9');
}

/// 字母序列 → 列号（0 基）。
inline bool LettersToColumn(const std::string& letters, int32_t* out) {
    if (letters.empty()) {
        return false;
    }
    int32_t col = 0;
    for (const char c : letters) {
        if (c < 'A' || c > 'Z') {
            return false;
        }
        col = col * 26 + (c - 'A' + 1);
    }
    *out = col - 1;
    return true;
}

/// 词法分析。
inline bool Lex(const std::string& formula, std::vector<Token>* out) {
    if (out == nullptr) {
        return false;
    }
    out->clear();
    size_t i = 0;
    /* 跳过前导 '='（公式本体）。 */
    while (i < formula.size() && (formula[i] == ' ' || formula[i] == '\t')) {
        ++i;
    }
    if (i < formula.size() && formula[i] == '=') {
        ++i;
    }
    while (i < formula.size()) {
        const char c = formula[i];
        if (c == ' ' || c == '\t') {
            ++i;
            continue;
        }
        /* 数字。 */
        if (c >= '0' && c <= '9') {
            size_t start = i;
            while (i < formula.size() && formula[i] >= '0' && formula[i] <= '9') {
                ++i;
            }
            if (i < formula.size() && formula[i] == '.') {
                ++i;
                while (i < formula.size() && formula[i] >= '0' && formula[i] <= '9') {
                    ++i;
                }
            }
            Token token;
            token.kind = TokKind::Number;
            token.number = std::strtod(formula.substr(start, i - start).c_str(), nullptr);
            out->push_back(token);
            continue;
        }
        /* 文本串。 */
        if (c == '"') {
            ++i;
            std::string text;
            bool closed = false;
            while (i < formula.size()) {
                if (formula[i] == '"') {
                    if (i + 1 < formula.size() && formula[i + 1] == '"') {
                        text.push_back('"');
                        i += 2;
                        continue;
                    }
                    ++i;
                    closed = true;
                    break;
                }
                text.push_back(formula[i]);
                ++i;
            }
            if (!closed) {
                return false;
            }
            Token token;
            token.kind = TokKind::Text;
            token.text = text;
            out->push_back(token);
            continue;
        }
        /* 标识符：可能是函数名、逻辑常量或单元格引用。 */
        if (IsIdentStart(c)) {
            size_t start = i;
            while (i < formula.size() && IsIdentPart(formula[i])) {
                ++i;
            }
            const std::string word = formula.substr(start, i - start);
            /* 单元格引用？字母 + 数字。 */
            size_t letterCount = 0;
            while (letterCount < word.size() && word[letterCount] >= 'A' &&
                   word[letterCount] <= 'Z') {
                ++letterCount;
            }
            const bool hasDigits = letterCount < word.size();
            int32_t col = 0;
            if (hasDigits && letterCount > 0 && letterCount <= 3) {
                bool allDigits = true;
                for (size_t k = letterCount; k < word.size(); ++k) {
                    if (word[k] < '0' || word[k] > '9') {
                        allDigits = false;
                        break;
                    }
                }
                if (allDigits && LettersToColumn(word.substr(0, letterCount), &col)) {
                    Token token;
                    token.kind = TokKind::CellRef;
                    token.refBegin.col = col;
                    token.refBegin.row = std::atoi(word.substr(letterCount).c_str()) - 1;
                    token.refEnd = token.refBegin;
                    /* 区间：A1:B9 ⇒ **只出一个记号**（先出 CellRef 再出 Range 会
                     *   让求值栈多压一个值 ⇒ 函数实参整体错位；本次实测踩中）。 */
                    bool pushed = false;
                    if (i < formula.size() && formula[i] == ':') {
                        size_t save = i;
                        ++i;
                        while (i < formula.size() && formula[i] == '$') {
                            ++i;
                        }
                        size_t colStart = i;
                        while (i < formula.size() && formula[i] >= 'A' && formula[i] <= 'Z') {
                            ++i;
                        }
                        size_t colEnd = i;
                        while (i < formula.size() && formula[i] >= '0' && formula[i] <= '9') {
                            ++i;
                        }
                        int32_t col2 = 0;
                        if (colEnd > colStart && LettersToColumn(
                                formula.substr(colStart, colEnd - colStart), &col2)) {
                            Token range;
                            range.kind = TokKind::Range;
                            range.refBegin = token.refBegin;
                            range.refEnd.col = col2;
                            range.refEnd.row = std::atoi(formula.substr(colEnd).c_str()) - 1;
                            out->push_back(range);
                            pushed = true;
                        } else {
                            i = save;
                        }
                    }
                    if (!pushed) {
                        out->push_back(token);
                    }
                    continue;
                }
            }
            Token token;
            token.kind = TokKind::Identifier;
            token.text = word;
            out->push_back(token);
            continue;
        }
        /* 运算符与分隔符。 */
        if (c == '(' || c == ')' || c == ',' || c == '+' || c == '-' || c == '*' || c == '/' ||
            c == '^' || c == '&' || c == '=' || c == '<' || c == '>') {
            Token token;
            if (c == '(') {
                token.kind = TokKind::LParen;
            } else if (c == ')') {
                token.kind = TokKind::RParen;
            } else if (c == ',') {
                token.kind = TokKind::Comma;
            } else {
                token.kind = TokKind::Op;
                token.op = c;
                /* 双字符比较符：<> / <= / >=。 */
                if (i + 1 < formula.size() && formula[i + 1] == '=' &&
                    (c == '<' || c == '>' || c == '=')) {
                    token.op = (c == '=') ? '=' : c;
                    if (c != '=') {
                        token.text = std::string(1, c) + "=";
                        ++i;
                    }
                } else if (c == '<' && i + 1 < formula.size() && formula[i + 1] == '>') {
                    token.op = '<';
                    token.text = "<>";
                    ++i;
                }
            }
            out->push_back(token);
            ++i;
            continue;
        }
        return false;  /* 非法字符。 */
    }
    Token end;
    end.kind = TokKind::End;
    out->push_back(end);
    return true;
}

/// 语法分析（调度场法 ⇒ 逆波兰式；全程迭代）。
inline bool Parse(const std::string& formula, std::vector<Token>* out, ParseInfo* info) {
    if (out == nullptr) {
        return false;
    }
    std::vector<Token> tokens;
    if (!Lex(formula, &tokens)) {
        return false;
    }
    out->clear();
    if (info != nullptr) {
        info->functions = 0;
        info->references = 0;
        info->ranges = 0;
    }

    struct OpEntry {
        char op = '\0';
        std::string func;
    };
    std::vector<OpEntry> opStack;
    std::vector<std::string> pendingFuncs;  ///< 待绑定到左括号的函数名
    struct Frame {
        bool isFunc = false;
        int32_t commas = 0;
        std::string funcName;
    };
    std::vector<Frame> frames;
    bool prevWasOperand = false;

    for (size_t i = 0; i < tokens.size(); ++i) {
        const Token& token = tokens[i];
        switch (token.kind) {
            case TokKind::Number:
            case TokKind::Text:
                out->push_back(token);
                prevWasOperand = true;
                break;
            case TokKind::CellRef:
                out->push_back(token);
                if (info != nullptr) {
                    ++info->references;
                }
                prevWasOperand = true;
                break;
            case TokKind::Range:
                out->push_back(token);
                if (info != nullptr) {
                    ++info->ranges;
                    ++info->references;
                }
                prevWasOperand = true;
                break;
            case TokKind::Identifier: {
                /* 函数名（后面紧跟 '('）还是逻辑常量。 */
                const bool isCall = (i + 1 < tokens.size() &&
                                     tokens[i + 1].kind == TokKind::LParen);
                if (isCall) {
                    if (LookupFunction(token.text) == nullptr) {
                        return false;
                    }
                    if (info != nullptr) {
                        ++info->functions;
                    }
                    /* ⚠ 函数名**单独**存一份：运算符栈里只放运算符与 '('，
                     *   否则 ')' 收尾时函数名已被 '(' 覆盖 ⇒ 函数调用被误判。 */
                    pendingFuncs.push_back(token.text);
                    prevWasOperand = false;
                } else {
                    if (token.text == "TRUE" || token.text == "FALSE") {
                        Token literal;
                        literal.kind = TokKind::Number;
                        literal.number = (token.text == "TRUE") ? 1.0 : 0.0;
                        out->push_back(literal);
                        prevWasOperand = true;
                    } else {
                        return false;  /* 未知名称。 */
                    }
                }
                break;
            }
            case TokKind::Op: {
                char op = token.op;
                if (op == '-' && !prevWasOperand) {
                    op = '~';  /* 一元负号。 */
                }
                while (!opStack.empty() && opStack.back().op != '(' &&
                       OpPrecedence(opStack.back().op) >= OpPrecedence(op)) {
                    Token popped;
                    popped.kind = TokKind::Op;
                    popped.op = opStack.back().op;
                    out->push_back(popped);
                    opStack.pop_back();
                }
                OpEntry entry;
                entry.op = op;
                opStack.push_back(entry);
                prevWasOperand = false;
                break;
            }
            case TokKind::LParen: {
                /* 若是函数调用的左括号 ⇒ 取出一个待绑定的函数名。 */
                OpEntry paren;
                paren.op = '(';
                paren.func.clear();
                opStack.push_back(paren);
                Frame frame;
                frame.isFunc = !pendingFuncs.empty();
                frame.commas = 0;
                if (frame.isFunc) {
                    frame.funcName = pendingFuncs.back();
                    pendingFuncs.pop_back();
                }
                frames.push_back(frame);
                prevWasOperand = false;
                break;
            }
            case TokKind::Comma: {
                while (!opStack.empty() && opStack.back().op != '(') {
                    Token popped;
                    popped.kind = TokKind::Op;
                    popped.op = opStack.back().op;
                    out->push_back(popped);
                    opStack.pop_back();
                }
                if (!frames.empty() && frames.back().isFunc) {
                    ++frames.back().commas;
                }
                prevWasOperand = false;
                break;
            }
            case TokKind::RParen: {
                while (!opStack.empty() && opStack.back().op != '(') {
                    Token popped;
                    popped.kind = TokKind::Op;
                    popped.op = opStack.back().op;
                    out->push_back(popped);
                    opStack.pop_back();
                }
                if (opStack.empty()) {
                    return false;  /* 括号不配对。 */
                }
                opStack.pop_back();  /* 弹出 '(' */
                if (frames.empty()) {
                    return false;
                }
                const Frame frame = frames.back();
                frames.pop_back();
                if (frame.isFunc) {
                    Token call;
                    call.kind = TokKind::Identifier;
                    call.text = frame.funcName;
                    call.number = static_cast<double>(frame.commas + 1);
                    out->push_back(call);
                }
                prevWasOperand = true;
                break;
            }
            case TokKind::End:
                /* ⚠ **剩余运算符必须全部出栈**（否则 "=A1*2" 这类顶层二元运算
                 *   的运算符留在栈上 ⇒ 收尾判定"栈非空"⇒ 整条公式被判为语法错；
                 *   本次实测踩中：B1*2 / 1/0 全部解析失败）。 */
                while (!opStack.empty()) {
                    Token popped;
                    popped.kind = TokKind::Op;
                    popped.op = opStack.back().op;
                    out->push_back(popped);
                    opStack.pop_back();
                }
                break;
        }
    }
    if (!frames.empty() || !opStack.empty()) {
        return false;  /* 括号/运算符不配对。 */
    }
    return true;
}

/* ── 函数库（24 个） ─────────────────────────────────────────────────────── */

/// 取参数的数值（文本 ⇒ 0；错误 ⇒ 透传）。
inline bool ArgNumber(const Value& value, double* out) {
    if (value.kind == Value::Kind::Number) {
        *out = value.number;
        return true;
    }
    if (value.kind == Value::Kind::Bool) {
        *out = value.boolean ? 1.0 : 0.0;
        return true;
    }
    return false;
}

/// 取参数的文本。
inline bool ArgText(const Value& value, std::string* out) {
    if (value.kind == Value::Kind::Text) {
        *out = value.text;
        return true;
    }
    if (value.kind == Value::Kind::Number) {
        *out = Sheet::FormatNumber(value.number);
        return true;
    }
    if (value.kind == Value::Kind::Bool) {
        *out = value.boolean ? "TRUE" : "FALSE";
        return true;
    }
    return false;
}

/// 值的真值（数字非零 / TRUE / 非空文本）。
inline bool Truthy(const Value& value) {
    if (value.kind == Value::Kind::Number) {
        return value.number != 0.0;
    }
    if (value.kind == Value::Kind::Bool) {
        return value.boolean;
    }
    if (value.kind == Value::Kind::Text) {
        return !value.text.empty();
    }
    return false;
}

/// 错误值。
inline Value MakeError(CellError error) {
    Value value;
    value.kind = Value::Kind::Error;
    value.error = error;
    return value;
}

/// 数值结果。
inline Value MakeNumber(double number) {
    Value value;
    value.kind = Value::Kind::Number;
    value.number = number;
    return value;
}

/// 收集参数中的数字（区间展开；公式单元格取其求值结果）。
inline void CollectNumbers(const std::vector<Value>& args, const Sheet* sheet,
                           std::vector<double>* out) {
    for (const Value& arg : args) {
        if (arg.kind == Value::Kind::Range) {
            if (sheet == nullptr) {
                continue;
            }
            const int32_t colFirst = (arg.rangeBegin.col < arg.rangeEnd.col) ? arg.rangeBegin.col
                                                                             : arg.rangeEnd.col;
            const int32_t colLast = (arg.rangeBegin.col < arg.rangeEnd.col) ? arg.rangeEnd.col
                                                                            : arg.rangeBegin.col;
            const int32_t rowFirst = (arg.rangeBegin.row < arg.rangeEnd.row) ? arg.rangeBegin.row
                                                                            : arg.rangeEnd.row;
            const int32_t rowLast = (arg.rangeBegin.row < arg.rangeEnd.row) ? arg.rangeEnd.row
                                                                            : arg.rangeBegin.row;
            int32_t budget = 65536;
            for (int32_t row = rowFirst; row <= rowLast && budget > 0; ++row) {
                for (int32_t col = colFirst; col <= colLast && budget > 0; ++col) {
                    const Cell* cell = sheet->Find(CellCoord{col, row});
                    if (cell != nullptr) {
                        if (cell->type == CellType::Number) {
                            out->push_back(cell->number);
                        } else if (cell->type == CellType::Formula &&
                                   cell->error == CellError::None) {
                            out->push_back(cell->value);
                        }
                    }
                    --budget;
                }
            }
            continue;
        }
        double number = 0.0;
        if (ArgNumber(arg, &number)) {
            out->push_back(number);
        }
    }
}

/// 函数的实现表项。
struct FnEntry {
    const char* name;
    FnPtr fn;
};

/// SUM。
inline Value FnSum(const std::vector<Value>& args, const Sheet* sheet) {
    std::vector<double> numbers;
    CollectNumbers(args, sheet, &numbers);
    double total = 0.0;
    for (const double number : numbers) {
        total += number;
    }
    return MakeNumber(total);
}

/// AVERAGE。
inline Value FnAverage(const std::vector<Value>& args, const Sheet* sheet) {
    std::vector<double> numbers;
    CollectNumbers(args, sheet, &numbers);
    if (numbers.empty()) {
        return MakeError(CellError::DivideByZero);
    }
    double total = 0.0;
    for (const double number : numbers) {
        total += number;
    }
    return MakeNumber(total / static_cast<double>(numbers.size()));
}

/// COUNT（只数数字）。
inline Value FnCount(const std::vector<Value>& args, const Sheet* sheet) {
    std::vector<double> numbers;
    CollectNumbers(args, sheet, &numbers);
    return MakeNumber(static_cast<double>(numbers.size()));
}

/// COUNTA（数非空）。
inline Value FnCountA(const std::vector<Value>& args, const Sheet* sheet) {
    int32_t count = 0;
    for (const Value& arg : args) {
        if (arg.kind == Value::Kind::Range) {
            if (sheet == nullptr) {
                continue;
            }
            const int32_t colFirst = (arg.rangeBegin.col < arg.rangeEnd.col) ? arg.rangeBegin.col
                                                                             : arg.rangeEnd.col;
            const int32_t colLast = (arg.rangeBegin.col < arg.rangeEnd.col) ? arg.rangeEnd.col
                                                                            : arg.rangeBegin.col;
            const int32_t rowFirst = (arg.rangeBegin.row < arg.rangeEnd.row) ? arg.rangeBegin.row
                                                                            : arg.rangeEnd.row;
            const int32_t rowLast = (arg.rangeBegin.row < arg.rangeEnd.row) ? arg.rangeEnd.row
                                                                            : arg.rangeBegin.row;
            int32_t budget = 65536;
            for (int32_t row = rowFirst; row <= rowLast && budget > 0; ++row) {
                for (int32_t col = colFirst; col <= colLast && budget > 0; ++col) {
                    const Cell* cell = sheet->Find(CellCoord{col, row});
                    if (cell != nullptr && cell->type != CellType::Empty) {
                        ++count;
                    }
                    --budget;
                }
            }
            continue;
        }
        if (arg.kind != Value::Kind::Error) {
            ++count;
        }
    }
    return MakeNumber(static_cast<double>(count));
}

/// MIN。
inline Value FnMin(const std::vector<Value>& args, const Sheet* sheet) {
    std::vector<double> numbers;
    CollectNumbers(args, sheet, &numbers);
    if (numbers.empty()) {
        return MakeNumber(0.0);
    }
    double best = numbers[0];
    for (const double number : numbers) {
        if (number < best) {
            best = number;
        }
    }
    return MakeNumber(best);
}

/// MAX。
inline Value FnMax(const std::vector<Value>& args, const Sheet* sheet) {
    std::vector<double> numbers;
    CollectNumbers(args, sheet, &numbers);
    if (numbers.empty()) {
        return MakeNumber(0.0);
    }
    double best = numbers[0];
    for (const double number : numbers) {
        if (number > best) {
            best = number;
        }
    }
    return MakeNumber(best);
}

/// IF。
inline Value FnIf(const std::vector<Value>& args, const Sheet*) {
    if (args.size() < 2 || args.size() > 3) {
        return MakeError(CellError::BadArgument);
    }
    if (args[0].kind == Value::Kind::Error) {
        return args[0];
    }
    if (!Truthy(args[0])) {
        if (args.size() == 3) {
            return args[2];
        }
        return MakeNumber(0.0);
    }
    return args[1];
}

/// AND。
inline Value FnAnd(const std::vector<Value>& args, const Sheet*) {
    for (const Value& arg : args) {
        if (arg.kind == Value::Kind::Error) {
            return arg;
        }
        if (!Truthy(arg)) {
            return MakeNumber(0.0);
        }
    }
    return MakeNumber(1.0);
}

/// OR。
inline Value FnOr(const std::vector<Value>& args, const Sheet*) {
    for (const Value& arg : args) {
        if (arg.kind == Value::Kind::Error) {
            return arg;
        }
        if (Truthy(arg)) {
            return MakeNumber(1.0);
        }
    }
    return MakeNumber(0.0);
}

/// NOT。
inline Value FnNot(const std::vector<Value>& args, const Sheet*) {
    if (args.size() != 1) {
        return MakeError(CellError::BadArgument);
    }
    if (args[0].kind == Value::Kind::Error) {
        return args[0];
    }
    return MakeNumber(Truthy(args[0]) ? 0.0 : 1.0);
}

/// ABS。
inline Value FnAbs(const std::vector<Value>& args, const Sheet*) {
    double number = 0.0;
    if (args.size() != 1 || !ArgNumber(args[0], &number)) {
        return MakeError(CellError::BadArgument);
    }
    return MakeNumber(number < 0.0 ? -number : number);
}

/// ROUND。
inline Value FnRound(const std::vector<Value>& args, const Sheet*) {
    if (args.size() < 1 || args.size() > 2) {
        return MakeError(CellError::BadArgument);
    }
    double number = 0.0;
    double digits = 0.0;
    if (!ArgNumber(args[0], &number)) {
        return MakeError(CellError::BadArgument);
    }
    if (args.size() == 2 && !ArgNumber(args[1], &digits)) {
        return MakeError(CellError::BadArgument);
    }
    double scale = 1.0;
    for (int32_t i = 0; i < static_cast<int32_t>(digits); ++i) {
        scale *= 10.0;
    }
    for (int32_t i = 0; i > static_cast<int32_t>(digits); --i) {
        scale /= 10.0;
    }
    const double scaled = number * scale;
    const double rounded = (scaled < 0.0) ? -std::floor(-scaled + 0.5) : std::floor(scaled + 0.5);
    return MakeNumber(rounded / scale);
}

/// SQRT。
inline Value FnSqrt(const std::vector<Value>& args, const Sheet*) {
    double number = 0.0;
    if (args.size() != 1 || !ArgNumber(args[0], &number)) {
        return MakeError(CellError::BadArgument);
    }
    if (number < 0.0) {
        return MakeError(CellError::BadArgument);
    }
    return MakeNumber(std::sqrt(number));
}

/// MOD。
inline Value FnMod(const std::vector<Value>& args, const Sheet*) {
    double a = 0.0;
    double b = 0.0;
    if (args.size() != 2 || !ArgNumber(args[0], &a) || !ArgNumber(args[1], &b)) {
        return MakeError(CellError::BadArgument);
    }
    if (b == 0.0) {
        return MakeError(CellError::DivideByZero);
    }
    return MakeNumber(a - std::floor(a / b) * b);
}

/// POWER。
inline Value FnPower(const std::vector<Value>& args, const Sheet*) {
    double a = 0.0;
    double b = 0.0;
    if (args.size() != 2 || !ArgNumber(args[0], &a) || !ArgNumber(args[1], &b)) {
        return MakeError(CellError::BadArgument);
    }
    return MakeNumber(std::pow(a, b));
}

/// INT。
inline Value FnInt(const std::vector<Value>& args, const Sheet*) {
    double number = 0.0;
    if (args.size() != 1 || !ArgNumber(args[0], &number)) {
        return MakeError(CellError::BadArgument);
    }
    return MakeNumber(std::floor(number));
}

/// LEN。
inline Value FnLen(const std::vector<Value>& args, const Sheet*) {
    std::string text;
    if (args.size() != 1 || !ArgText(args[0], &text)) {
        return MakeError(CellError::BadArgument);
    }
    return MakeNumber(static_cast<double>(text.size()));
}

/// CONCATENATE。
inline Value FnConcat(const std::vector<Value>& args, const Sheet*) {
    std::string text;
    for (const Value& arg : args) {
        std::string piece;
        if (!ArgText(arg, &piece)) {
            return MakeError(CellError::BadArgument);
        }
        text += piece;
    }
    Value value;
    value.kind = Value::Kind::Text;
    value.text = text;
    return value;
}

/// UPPER。
inline Value FnUpper(const std::vector<Value>& args, const Sheet*) {
    std::string text;
    if (args.size() != 1 || !ArgText(args[0], &text)) {
        return MakeError(CellError::BadArgument);
    }
    for (char& c : text) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    Value value;
    value.kind = Value::Kind::Text;
    value.text = text;
    return value;
}

/// LOWER。
inline Value FnLower(const std::vector<Value>& args, const Sheet*) {
    std::string text;
    if (args.size() != 1 || !ArgText(args[0], &text)) {
        return MakeError(CellError::BadArgument);
    }
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    Value value;
    value.kind = Value::Kind::Text;
    value.text = text;
    return value;
}

/// TRIM。
inline Value FnTrim(const std::vector<Value>& args, const Sheet*) {
    std::string text;
    if (args.size() != 1 || !ArgText(args[0], &text)) {
        return MakeError(CellError::BadArgument);
    }
    const size_t begin = text.find_first_not_of(' ');
    if (begin == std::string::npos) {
        text.clear();
    } else {
        const size_t end = text.find_last_not_of(' ');
        text = text.substr(begin, end - begin + 1);
    }
    Value value;
    value.kind = Value::Kind::Text;
    value.text = text;
    return value;
}

/// LEFT。
inline Value FnLeft(const std::vector<Value>& args, const Sheet*) {
    std::string text;
    double count = 0.0;
    if (args.size() < 1 || args.size() > 2 || !ArgText(args[0], &text)) {
        return MakeError(CellError::BadArgument);
    }
    if (args.size() == 2 && !ArgNumber(args[1], &count)) {
        return MakeError(CellError::BadArgument);
    }
    if (count < 0.0) {
        return MakeError(CellError::BadArgument);
    }
    const size_t take = (static_cast<size_t>(count) < text.size())
                            ? static_cast<size_t>(count) : text.size();
    Value value;
    value.kind = Value::Kind::Text;
    value.text = text.substr(0, take);
    return value;
}

/// RIGHT。
inline Value FnRight(const std::vector<Value>& args, const Sheet*) {
    std::string text;
    double count = 0.0;
    if (args.size() < 1 || args.size() > 2 || !ArgText(args[0], &text)) {
        return MakeError(CellError::BadArgument);
    }
    if (args.size() == 2 && !ArgNumber(args[1], &count)) {
        return MakeError(CellError::BadArgument);
    }
    if (count < 0.0) {
        return MakeError(CellError::BadArgument);
    }
    const size_t take = (static_cast<size_t>(count) < text.size())
                            ? static_cast<size_t>(count) : text.size();
    Value value;
    value.kind = Value::Kind::Text;
    value.text = text.substr(text.size() - take, take);
    return value;
}

/// MID。
inline Value FnMid(const std::vector<Value>& args, const Sheet*) {
    std::string text;
    double start = 0.0;
    double count = 0.0;
    if (args.size() != 3 || !ArgText(args[0], &text) || !ArgNumber(args[1], &start) ||
        !ArgNumber(args[2], &count)) {
        return MakeError(CellError::BadArgument);
    }
    if (start < 1.0 || count < 0.0) {
        return MakeError(CellError::BadArgument);
    }
    const size_t begin = static_cast<size_t>(start) - 1u;
    if (begin >= text.size()) {
        Value empty;
        empty.kind = Value::Kind::Text;
        return empty;
    }
    const size_t take = (static_cast<size_t>(count) < text.size() - begin)
                            ? static_cast<size_t>(count) : text.size() - begin;
    Value value;
    value.kind = Value::Kind::Text;
    value.text = text.substr(begin, take);
    return value;
}

/// ISBLANK。
inline Value FnIsBlank(const std::vector<Value>& args, const Sheet* sheet) {
    if (args.size() != 1) {
        return MakeError(CellError::BadArgument);
    }
    if (args[0].kind == Value::Kind::Range) {
        if (sheet == nullptr) {
            return MakeError(CellError::BadArgument);
        }
        const Cell* cell = sheet->Find(args[0].rangeBegin);
        return MakeNumber((cell == nullptr || cell->type == CellType::Empty) ? 1.0 : 0.0);
    }
    return MakeNumber(0.0);
}

/// COUNTIF（数值相等 / 文本前缀，文本比较不区分大小写）。
inline Value FnCountIf(const std::vector<Value>& args, const Sheet* sheet) {
    if (args.size() != 2 || sheet == nullptr) {
        return MakeError(CellError::BadArgument);
    }
    if (args[0].kind != Value::Kind::Range) {
        return MakeError(CellError::BadArgument);
    }
    double criteriaNumber = 0.0;
    const bool numeric = ArgNumber(args[1], &criteriaNumber);
    std::string criteriaText;
    if (!numeric) {
        if (!ArgText(args[1], &criteriaText)) {
            return MakeError(CellError::BadArgument);
        }
    }
    int32_t count = 0;
    const int32_t colFirst = (args[0].rangeBegin.col < args[0].rangeEnd.col)
                                 ? args[0].rangeBegin.col : args[0].rangeEnd.col;
    const int32_t colLast = (args[0].rangeBegin.col < args[0].rangeEnd.col)
                                ? args[0].rangeEnd.col : args[0].rangeBegin.col;
    const int32_t rowFirst = (args[0].rangeBegin.row < args[0].rangeEnd.row)
                                 ? args[0].rangeBegin.row : args[0].rangeEnd.row;
    const int32_t rowLast = (args[0].rangeBegin.row < args[0].rangeEnd.row)
                                ? args[0].rangeEnd.row : args[0].rangeBegin.row;
    int32_t budget = 65536;
    for (int32_t row = rowFirst; row <= rowLast && budget > 0; ++row) {
        for (int32_t col = colFirst; col <= colLast && budget > 0; ++col) {
            const Cell* cell = sheet->Find(CellCoord{col, row});
            if (cell == nullptr) {
                continue;
            }
            if (numeric && cell->type == CellType::Number && cell->number == criteriaNumber) {
                ++count;
                continue;
            }
            if (!numeric && cell->type == CellType::Text) {
                std::string lowered = cell->text;
                for (char& c : lowered) {
                    if (c >= 'A' && c <= 'Z') {
                        c = static_cast<char>(c - 'A' + 'a');
                    }
                }
                std::string loweredCriteria = criteriaText;
                for (char& c : loweredCriteria) {
                    if (c >= 'A' && c <= 'Z') {
                        c = static_cast<char>(c - 'A' + 'a');
                    }
                }
                if (lowered.compare(0, loweredCriteria.size(), loweredCriteria) == 0) {
                    ++count;
                }
            }
        }
        --budget;
    }
    return MakeNumber(static_cast<double>(count));
}

/// VLOOKUP（精确匹配；未命中 ⇒ #N/A 语义用 BadReference 近似）。
inline Value FnVLookup(const std::vector<Value>& args, const Sheet* sheet) {
    if (args.size() < 3 || args.size() > 4 || sheet == nullptr) {
        return MakeError(CellError::BadArgument);
    }
    if (args[1].kind != Value::Kind::Range) {
        return MakeError(CellError::BadArgument);
    }
    double lookup = 0.0;
    const bool numeric = ArgNumber(args[0], &lookup);
    std::string lookupText;
    if (!numeric && !ArgText(args[0], &lookupText)) {
        return MakeError(CellError::BadArgument);
    }
    double index = 0.0;
    if (!ArgNumber(args[2], &index) || index < 1.0) {
        return MakeError(CellError::BadArgument);
    }
    const int32_t colFirst = (args[1].rangeBegin.col < args[1].rangeEnd.col)
                                 ? args[1].rangeBegin.col : args[1].rangeEnd.col;
    const int32_t colLast = (args[1].rangeBegin.col < args[1].rangeEnd.col)
                                ? args[1].rangeEnd.col : args[1].rangeBegin.col;
    const int32_t rowFirst = (args[1].rangeBegin.row < args[1].rangeEnd.row)
                                 ? args[1].rangeBegin.row : args[1].rangeEnd.row;
    const int32_t rowLast = (args[1].rangeBegin.row < args[1].rangeEnd.row)
                                ? args[1].rangeEnd.row : args[1].rangeBegin.row;
    const int32_t wanted = static_cast<int32_t>(index) - 1;
    int32_t budget = 65536;
    for (int32_t row = rowFirst; row <= rowLast && budget > 0; ++row) {
        const Cell* key = sheet->Find(CellCoord{colFirst, row});
        if (key == nullptr) {
            continue;
        }
        bool hit = false;
        if (numeric && key->type == CellType::Number) {
            hit = (key->number == lookup);
        } else if (!numeric && key->type == CellType::Text) {
            hit = (key->text == lookupText);
        }
        if (hit) {
            if (colFirst + wanted > colLast) {
                return MakeError(CellError::BadReference);
            }
            const Cell* result = sheet->Find(CellCoord{colFirst + wanted, row});
            if (result == nullptr) {
                return MakeError(CellError::BadReference);
            }
            if (result->type == CellType::Text) {
                Value value;
                value.kind = Value::Kind::Text;
                value.text = result->text;
                return value;
            }
            return MakeNumber(result->number);
        }
        --budget;
    }
    return MakeError(CellError::BadReference);
}

/// 函数表。
inline const FnEntry* FunctionTable(int32_t* count) {
    static const FnEntry kFunctions[] = {
        {"SUM", &FnSum},         {"AVERAGE", &FnAverage}, {"COUNT", &FnCount},
        {"COUNTA", &FnCountA},   {"MIN", &FnMin},         {"MAX", &FnMax},
        {"IF", &FnIf},           {"AND", &FnAnd},         {"OR", &FnOr},
        {"NOT", &FnNot},         {"ABS", &FnAbs},         {"ROUND", &FnRound},
        {"SQRT", &FnSqrt},       {"MOD", &FnMod},         {"POWER", &FnPower},
        {"INT", &FnInt},         {"LEN", &FnLen},         {"CONCATENATE", &FnConcat},
        {"UPPER", &FnUpper},     {"LOWER", &FnLower},     {"TRIM", &FnTrim},
        {"LEFT", &FnLeft},       {"RIGHT", &FnRight},     {"MID", &FnMid},
        {"ISBLANK", &FnIsBlank}, {"COUNTIF", &FnCountIf}, {"VLOOKUP", &FnVLookup},
    };
    *count = static_cast<int32_t>(sizeof(kFunctions) / sizeof(kFunctions[0]));
    return kFunctions;
}

/// 查函数。
inline FnPtr LookupFunction(const std::string& name) {
    int32_t count = 0;
    const FnEntry* table = FunctionTable(&count);
    for (int32_t i = 0; i < count; ++i) {
        if (name == table[i].name) {
            return table[i].fn;
        }
    }
    return nullptr;
}

}  // namespace detail

/* ── 求值器 ──────────────────────────────────────────────────────────────── */

/// 求值单个公式单元格。
inline void Sheet::EvaluateCell(CellCoord coord, FormulaStats* stats) {
    Cell* cell = MutableCell(coord);
    if (cell == nullptr || cell->type != CellType::Formula) {
        return;
    }
    ParseInfo info;
    std::vector<detail::Token> rpn;
    if (!detail::Parse(cell->text, &rpn, &info)) {
        cell->error = CellError::ParseError;
        cell->value = 0.0;
        cell->valueText.clear();
        cell->dirty = false;
        if (stats != nullptr) {
            ++stats->errors;
        }
        return;
    }
    if (stats != nullptr) {
        stats->functions += info.functions;
        stats->references += info.references;
    }
    Evaluator evaluator(this);
    const detail::Value result = evaluator.Eval(rpn, coord);
    if (result.kind == detail::Value::Kind::Error) {
        cell->error = result.error;
        cell->value = 0.0;
        cell->valueText.clear();
        if (stats != nullptr) {
            ++stats->errors;
        }
    } else {
        cell->error = CellError::None;
        if (result.kind == detail::Value::Kind::Text) {
            cell->valueText = result.text;
            cell->value = 0.0;
        } else if (result.kind == detail::Value::Kind::Bool) {
            cell->value = result.boolean ? 1.0 : 0.0;
            cell->valueText = result.boolean ? "TRUE" : "FALSE";
        } else {
            cell->value = result.number;
            cell->valueText.clear();
        }
    }
    cell->dirty = false;
    if (stats != nullptr) {
        ++stats->evaluated;
    }
}

/// 求值逆波兰式（显式栈；无递归）。
inline detail::Value Sheet::Evaluator::Eval(const std::vector<detail::Token>& rpn,
                                            CellCoord origin) {
    std::vector<detail::Value> stack;
    for (const detail::Token& token : rpn) {
        switch (token.kind) {
            case detail::TokKind::Number: {
                detail::Value value;
                value.kind = detail::Value::Kind::Number;
                value.number = token.number;
                stack.push_back(value);
                break;
            }
            case detail::TokKind::Text: {
                detail::Value value;
                value.kind = detail::Value::Kind::Text;
                value.text = token.text;
                stack.push_back(value);
                break;
            }
            case detail::TokKind::CellRef: {
                detail::Value value;
                if (token.refBegin == origin) {
                    /* 自引用 ⇒ 循环引用。 */
                    value.kind = detail::Value::Kind::Error;
                    value.error = CellError::CircularReference;
                    stack.push_back(value);
                    break;
                }
                const Cell* cell = sheet_->Find(token.refBegin);
                if (cell == nullptr) {
                    value.kind = detail::Value::Kind::Number;
                    value.number = 0.0;
                } else if (cell->error != CellError::None) {
                    value.kind = detail::Value::Kind::Error;
                    value.error = cell->error;
                } else if (cell->type == CellType::Text) {
                    value.kind = detail::Value::Kind::Text;
                    value.text = cell->text;
                } else if (cell->type == CellType::Number) {
                    value.kind = detail::Value::Kind::Number;
                    value.number = cell->number;
                } else {
                    value.kind = detail::Value::Kind::Number;
                    value.number = cell->value;
                }
                stack.push_back(value);
                break;
            }
            case detail::TokKind::Range: {
                detail::Value value;
                value.kind = detail::Value::Kind::Range;
                value.rangeBegin = token.refBegin;
                value.rangeEnd = token.refEnd;
                stack.push_back(value);
                break;
            }
            case detail::TokKind::Op: {
                if (stack.size() < 2u) {
                    detail::Value error;
                    error.kind = detail::Value::Kind::Error;
                    error.error = CellError::ParseError;
                    return error;
                }
                const detail::Value right = stack.back();
                stack.pop_back();
                const detail::Value left = stack.back();
                stack.pop_back();
                if (left.kind == detail::Value::Kind::Error) {
                    stack.push_back(left);
                    break;
                }
                if (right.kind == detail::Value::Kind::Error) {
                    stack.push_back(right);
                    break;
                }
                if (token.op == '~') {
                    double number = 0.0;
                    if (!detail::ArgNumber(left, &number)) {
                        detail::Value error;
                        error.kind = detail::Value::Kind::Error;
                        error.error = CellError::BadArgument;
                        stack.push_back(error);
                        break;
                    }
                    stack.push_back(detail::MakeNumber(-number));
                    break;
                }
                double a = 0.0;
                double b = 0.0;
                if (!detail::ArgNumber(left, &a) || !detail::ArgNumber(right, &b)) {
                    detail::Value error;
                    error.kind = detail::Value::Kind::Error;
                    error.error = CellError::BadArgument;
                    stack.push_back(error);
                    break;
                }
                detail::Value result;
                switch (token.op) {
                    case '+': result = detail::MakeNumber(a + b); break;
                    case '-': result = detail::MakeNumber(a - b); break;
                    case '*': result = detail::MakeNumber(a * b); break;
                    case '/':
                        if (b == 0.0) {
                            result = detail::MakeError(CellError::DivideByZero);
                        } else {
                            result = detail::MakeNumber(a / b);
                        }
                        break;
                    case '^': result = detail::MakeNumber(std::pow(a, b)); break;
                    case '=':
                        result = detail::MakeNumber((a == b) ? 1.0 : 0.0);
                        break;
                    case '<':
                        result = detail::MakeNumber((a < b) ? 1.0 : 0.0);
                        break;
                    case '>':
                        result = detail::MakeNumber((a > b) ? 1.0 : 0.0);
                        break;
                    default:
                        result = detail::MakeError(CellError::ParseError);
                        break;
                }
                stack.push_back(result);
                break;
            }
            case detail::TokKind::Identifier: {
                const detail::FnPtr fn = detail::LookupFunction(token.text);
                if (fn == nullptr) {
                    detail::Value error;
                    error.kind = detail::Value::Kind::Error;
                    error.error = CellError::UnknownName;
                    return error;
                }
                const size_t argc = static_cast<size_t>(token.number);
                if (stack.size() < argc) {
                    detail::Value error;
                    error.kind = detail::Value::Kind::Error;
                    error.error = CellError::ParseError;
                    return error;
                }
                std::vector<detail::Value> args(stack.end() - static_cast<int64_t>(argc),
                                                stack.end());
                stack.erase(stack.end() - static_cast<int64_t>(argc), stack.end());
                detail::Value result = fn(args, sheet_);
                if (result.kind == detail::Value::Kind::Error &&
                    result.error == CellError::None) {
                    result.error = CellError::BadArgument;
                }
                stack.push_back(result);
                break;
            }
            case detail::TokKind::LParen:
            case detail::TokKind::RParen:
            case detail::TokKind::Comma:
            case detail::TokKind::End:
                break;
        }
    }
    if (stack.empty()) {
        detail::Value error;
        error.kind = detail::Value::Kind::Error;
        error.error = CellError::ParseError;
        return error;
    }
    return stack.back();
}

}  // namespace sheetapp

#endif /* XGUI_EXAMPLES_SHEET_SHEETMODEL_H */
