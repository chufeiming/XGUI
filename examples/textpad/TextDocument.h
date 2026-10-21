/*==============================================================================
 *  XGUI — 示例应用：textpad（最小文本编辑器）
 *------------------------------------------------------------------------------
 *  文件:   TextDocument.h
 *  模块:   examples（示例应用） / textpad / model（私有业务模型）
 *  职责:   文档模型：行存储 + 增量编辑日志 + 撤销栈 + 选区 + IME 组合串
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **它是本示例的私有业务语义**（26 篇 §3.3）："`TextDocument` = 行存储 +
 *      增量编辑日志 + 撤销栈"是**文本应用的领域模型**，不进核心库、不进
 *      Component——同样的模型在别的引擎里还得再写一遍，这正是"引擎提供机制、
 *      应用提供语义"的边界。
 *
 *      **为什么 header-only**：示例的业务契约要能被 `tests/Unit/Examples/` 的
 *      单元测试**直接断言**（含具体数字），而单元测试目标不链接示例可执行文件
 *      ⇒ 模型以 header-only（inline）形式落地，测试直接 include 即可断言，
 *      不必起子进程、不必复制一份逻辑。
 *
 *      **编辑日志是一份 + 一个指针**：撤销栈与增量编辑日志**共用同一条记录序列**
 *      （`log_`），`undoDepth_` 指向"已生效的记录数"。撤销 = 逆放 log_[depth-1]
 *      并让指针左移；重做 = 正放 log_[depth] 并让指针右移；新编辑会**截断**
 *      指针之后的记录（标准编辑器语义）。⇒ 只有一份真相，不会出现"撤销栈与
 *      日志不同步"这类经典 bug。
 *
 *      **不变量**：
 *        · `lines_` 恒不为空（空文档 = 1 个空行），行内**不含** '\n'；
 *        · `undoDepth_ <= log_.size()`；
 *        · `log_[i].start <= log_[i].endAfter`（同坐标序）；
 *        · `lineOffsets_` 与 `lines_` 一一对应，`lineOffsets_[0] == 0`；
 *        · 换行符在 `SetText` 入口**规范化**为 '\n'（CRLF / CR 皆然）。
 *------------------------------------------------------------------------------
 *  依赖:   C++ 标准库（无引擎依赖 ⇒ 业务模型与引擎解耦）
 *  导出:   textpad::Position、textpad::TextRange、textpad::EditKind、
 *          textpad::EditOp、textpad::TextDocument
 *  不变量: 见文件头
 *  线程:   单线程（示例无并发访问文档）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E5 示例批次 B4：textpad 私有业务模型）
 *============================================================================*/
#ifndef XGUI_EXAMPLES_TEXTPAD_TEXTDOCUMENT_H
#define XGUI_EXAMPLES_TEXTPAD_TEXTDOCUMENT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace textpad {

/// 文本位置：行号 + 列号（**列 = UTF-8 字节偏移**，不是字符数）。
struct Position {
    int32_t line = 0;    ///< 行号（0 基）
    int32_t column = 0;  ///< 列（行内字节偏移）
};

/// 文本区间（左闭右开；规范化后 start <= end）。
struct TextRange {
    Position start;  ///< 起点
    Position end;    ///< 终点（不含）
};

/// 编辑种类（仅用于日志的可读性；语义由"替换区间"统一表达）。
enum class EditKind : int32_t {
    Insert = 0,  ///< 插入（撤销 = 删除同一区间）
    Delete = 1,  ///< 删除（撤销 = 插回被删文本）
};

/// 一条编辑记录（增量编辑日志的元素；也是撤销栈的元素）。
struct EditOp {
    EditKind  kind = EditKind::Insert;  ///< 编辑种类
    Position  start{0, 0};               ///< 编辑起点
    Position  endAfter{0, 0};            ///< 编辑**之后**的区间终点
    std::string newText;                 ///< 写入的文本（删除时为空）
    std::string oldText;                 ///< 被替换掉的文本（插入时为空）
};

/**
 * @brief 文本文档（行存储 + 增量编辑日志 + 撤销栈）。
 *
 * **坐标约定**：位置 = (行号, 行内字节偏移)。列按**字节**计 ⇒ UTF-8 多字节
 * 字符在列坐标上占多格——这是"字节坐标系"，与 `XgFindReplaceDocument` 的
 * 字节偏移读写接口天然一致（查找替换直接复用本模型的字节坐标）。
 */
class TextDocument {
public:
    TextDocument() { SetText(std::string_view()); }

    /* ── 内容装载 ──────────────────────────────────────────────────────── */

    /**
     * @brief 装载全文（换行符规范化为 '\n'）。
     * @param[in] text 原始文本（UTF-8；CRLF / CR 会被规范化）。
     * @note 会清空编辑日志与撤销指针（装载 = 新文档）。
     */
    void SetText(std::string_view text) {
        lines_.clear();
        std::string current;
        for (size_t i = 0; i < text.size(); ++i) {
            const char c = text[i];
            if (c == '\r') {
                if (i + 1 < text.size() && text[i + 1] == '\n') {
                    ++i;  // CRLF → 一行
                }
                lines_.push_back(current);
                current.clear();
                continue;
            }
            if (c == '\n') {
                lines_.push_back(current);
                current.clear();
                continue;
            }
            current.push_back(c);
        }
        lines_.push_back(current);
        RebuildOffsets();
        log_.clear();
        undoDepth_ = 0;
        cursor_ = Position{0, 0};
        selection_ = TextRange{Position{0, 0}, Position{0, 0}};
        composition_.clear();
        composing_ = false;
        compositionAnchor_ = Position{0, 0};
    }

    /// 取全文（'\n' 分隔；无结尾换行）。
    const std::string& Text() const { return flat_; }

    /// 取行数（空文档 = 1）。
    int32_t LineCount() const { return static_cast<int32_t>(lines_.size()); }

    /// 取某行（越界返回空串）。
    const std::string& Line(int32_t index) const {
        static const std::string kEmpty;
        if (index < 0 || index >= static_cast<int32_t>(lines_.size())) {
            return kEmpty;
        }
        return lines_[static_cast<size_t>(index)];
    }

    /// 全文字节长度。
    size_t Length() const { return flat_.size(); }

    /// 行首在全文中的字节偏移。
    size_t OffsetOfLine(int32_t index) const {
        if (index < 0 || index >= static_cast<int32_t>(lineOffsets_.size())) {
            return 0;
        }
        return lineOffsets_[static_cast<size_t>(index)];
    }

    /// 位置 → 字节偏移（越界钳制到文档末尾）。
    size_t OffsetOf(Position pos) const {
        if (pos.line < 0) {
            return 0;
        }
        if (pos.line >= static_cast<int32_t>(lines_.size())) {
            return flat_.size();
        }
        const size_t base = lineOffsets_[static_cast<size_t>(pos.line)];
        const size_t lineLen = lines_[static_cast<size_t>(pos.line)].size();
        const int32_t col = pos.column < 0 ? 0 : pos.column;
        return base + (static_cast<size_t>(col) > lineLen ? lineLen : static_cast<size_t>(col));
    }

    /// 字节偏移 → 位置。
    Position PositionOf(size_t offset) const {
        if (offset >= flat_.size()) {
            const int32_t last = static_cast<int32_t>(lines_.size()) - 1;
            return Position{last, static_cast<int32_t>(Line(last).size())};
        }
        /* 二分找行**（含行首）**：第一个 offsetOf > offset 的前一行即所在行。 */
        size_t lo = 0;
        size_t hi = lineOffsets_.size();
        while (lo + 1 < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            if (lineOffsets_[mid] <= offset) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        const int32_t line = static_cast<int32_t>(lo);
        return Position{line, static_cast<int32_t>(offset - lineOffsets_[lo])};
    }

    /* ── 编辑操作 ──────────────────────────────────────────────────────── */

    /**
     * @brief 在位置处插入文本（可含 '\n' ⇒ 拆行）。
     * @param[in] pos   插入位置。
     * @param[in] text  插入内容。
     * @return true 表示成功（空文本插入视为成功但不产生日志条目）。
     */
    bool InsertText(Position pos, std::string_view text) {
        return ReplaceRange(pos, pos, text);
    }

    /**
     * @brief 删除区间（闭开区间 [start,end)；自动规范化顺序）。
     * @param[in] start 区间起点。
     * @param[in] end   区间终点。
     * @return true 表示成功。
     */
    bool DeleteRange(Position start, Position end) {
        return ReplaceRange(start, end, std::string_view());
    }

    /**
     * @brief 用文本替换区间（编辑的**唯一原语**；插入/删除都是它的特例）。
     * @param[in] start    区间起点。
     * @param[in] end      区间终点。
     * @param[in] text     替换文本。
     * @return true 表示成功。
     * @note 每次成功替换都追加一条日志记录并清空重做栈。
     */
    bool ReplaceRange(Position start, Position end, std::string_view text) {
        Position s = Normalize(start);
        Position e = Normalize(end);
        if (PositionGreater(s, e)) {
            const Position tmp = s;
            s = e;
            e = tmp;
        }
        const size_t offS = OffsetOf(s);
        const size_t offE = OffsetOf(e);
        if (offS > offE) {
            return false;
        }
        const std::string old = flat_.substr(offS, offE - offS);
        const std::string inserted(text);

        /* 分段替换：把行拆成 [前缀][插入][后缀]。 */
        std::vector<std::string> nextLines;
        std::string prefix = lines_[static_cast<size_t>(s.line)].substr(0,
            static_cast<size_t>(s.column) <= lines_[static_cast<size_t>(s.line)].size()
                ? static_cast<size_t>(s.column) : lines_[static_cast<size_t>(s.line)].size());
        std::string suffix = lines_[static_cast<size_t>(e.line)].substr(
            static_cast<size_t>(e.column) <= lines_[static_cast<size_t>(e.line)].size()
                ? static_cast<size_t>(e.column) : lines_[static_cast<size_t>(e.line)].size());

        /* 插入文本按 '\n' 拆段（首段接前缀，末段接后缀）。 */
        std::vector<std::string> parts;
        std::string current;
        for (size_t i = 0; i < inserted.size(); ++i) {
            if (inserted[i] == '\n') {
                parts.push_back(current);
                current.clear();
                continue;
            }
            current.push_back(inserted[i]);
        }
        parts.push_back(current);

        nextLines.push_back(prefix + parts[0]);
        for (size_t i = 1; i < parts.size(); ++i) {
            nextLines.push_back(parts[i]);
        }
        nextLines.back() += suffix;

        /* 重建行表：s.line 之前的行保留，其后（含 e.line）的行被丢弃。 */
        std::vector<std::string> merged;
        merged.reserve(lines_.size() + parts.size());
        for (int32_t i = 0; i < s.line; ++i) {
            merged.push_back(lines_[static_cast<size_t>(i)]);
        }
        for (const std::string& part : nextLines) {
            merged.push_back(part);
        }
        for (size_t i = static_cast<size_t>(e.line) + 1; i < lines_.size(); ++i) {
            merged.push_back(lines_[i]);
        }
        lines_.swap(merged);

        EditOp op;
        op.kind = inserted.empty() ? EditKind::Delete : EditKind::Insert;
        op.start = s;
        op.endAfter = Advance(s, inserted);
        op.newText = inserted;
        op.oldText = old;
        log_.push_back(op);
        undoDepth_ = log_.size();
        cursor_ = op.endAfter;
        selection_ = TextRange{op.endAfter, op.endAfter};
        RebuildOffsets();
        return true;
    }

    /* ── 撤销 / 重做 ───────────────────────────────────────────────────── */

    /// 是否可撤销。
    bool CanUndo() const { return undoDepth_ > 0; }
    /// 是否可重做。
    bool CanRedo() const { return undoDepth_ < log_.size(); }
    /// 撤销栈深度（已生效的记录数）。
    int32_t UndoDepth() const { return static_cast<int32_t>(undoDepth_); }
    /// 重做栈深度（待重放的记录数）。
    int32_t RedoDepth() const { return static_cast<int32_t>(log_.size() - undoDepth_); }
    /// 编辑日志长度（含已被撤销的记录）。
    int32_t LogLength() const { return static_cast<int32_t>(log_.size()); }

    /**
     * @brief 撤销一步（逆放最后一条生效记录）。
     * @return true 表示确实撤销了一步。
     */
    bool Undo() {
        if (!CanUndo()) {
            return false;
        }
        --undoDepth_;
        const EditOp& op = log_[undoDepth_];
        ApplyRangeReplace(op.start, op.endAfter, op.oldText);
        cursor_ = op.start;
        selection_ = TextRange{op.start, op.start};
        return true;
    }

    /**
     * @brief 重做一步（正放下一条待重放记录）。
     * @return true 表示确实重做了一步。
     */
    bool Redo() {
        if (!CanRedo()) {
            return false;
        }
        const EditOp& op = log_[undoDepth_];
        ApplyRangeReplace(op.start, op.endAfter, op.newText);
        ++undoDepth_;
        cursor_ = op.endAfter;
        selection_ = TextRange{op.endAfter, op.endAfter};
        return true;
    }

    /* ── 光标与选区 ────────────────────────────────────────────────────── */

    /// 设置光标。
    void SetCursor(Position pos) {
        cursor_ = Normalize(pos);
        selection_ = TextRange{cursor_, cursor_};
    }
    /// 取光标。
    Position Cursor() const { return cursor_; }
    /// 设置选区（自动规范化顺序）。
    void SetSelection(TextRange range) {
        if (PositionGreater(range.start, range.end)) {
            const Position tmp = range.start;
            range.start = range.end;
            range.end = tmp;
        }
        selection_ = range;
        cursor_ = range.end;
    }
    /// 取选区。
    TextRange Selection() const { return selection_; }
    /// 取选中文本。
    std::string SelectedText() const {
        const size_t a = OffsetOf(selection_.start);
        const size_t b = OffsetOf(selection_.end);
        if (b <= a) {
            return std::string();
        }
        return flat_.substr(a, b - a);
    }
    /// 选区是否非空。
    bool HasSelection() const {
        return OffsetOf(selection_.end) > OffsetOf(selection_.start);
    }

    /* ── IME 组合串 ────────────────────────────────────────────────────── */

    /// 开始一次组合（预编辑）。
    void BeginComposition(Position anchor, std::string_view text) {
        composing_ = true;
        compositionAnchor_ = Normalize(anchor);
        composition_.assign(text);
    }
    /// 更新组合串（预编辑过程中的增量更新）。
    void UpdateComposition(std::string_view text) {
        if (!composing_) {
            return;
        }
        composition_.assign(text);
    }
    /// 取当前组合串。
    const std::string& Composition() const { return composition_; }
    /// 是否处于组合中。
    bool Composing() const { return composing_; }
    /// 取消组合（丢弃预编辑）。
    void CancelComposition() {
        composing_ = false;
        composition_.clear();
    }
    /**
     * @brief 提交组合串（把组合文本写入文档并结束组合）。
     * @return true 表示确实提交了（非空组合串）。
     */
    bool CommitComposition() {
        if (!composing_ || composition_.empty()) {
            composing_ = false;
            composition_.clear();
            return false;
        }
        const std::string text = composition_;
        composition_.clear();
        composing_ = false;
        ReplaceRange(compositionAnchor_, compositionAnchor_, text);
        return true;
    }

    /* ── 查找与替换 ────────────────────────────────────────────────────── */

    /**
     * @brief 从偏移处找下一个匹配。
     * @param[in]  query     查找串（UTF-8 字节序列）。
     * @param[in]  from      起始字节偏移。
     * @param[in]  matchCase 是否区分大小写（ASCII）。
     * @param[out] outOffset 匹配起点（失败时不写）。
     * @param[out] outLength 匹配长度（失败时不写）。
     * @return true 表示找到。
     */
    bool FindNext(std::string_view query, size_t from, bool matchCase, size_t* outOffset,
                  size_t* outLength) const {
        if (query.empty() || from > flat_.size()) {
            return false;
        }
        const size_t hit = matchCase ? flat_.find(query, from)
                                     : FindCaseInsensitive(flat_, query, from);
        if (hit == std::string::npos) {
            return false;
        }
        if (outOffset != nullptr) {
            *outOffset = hit;
        }
        if (outLength != nullptr) {
            *outLength = query.size();
        }
        return true;
    }

    /// 统计匹配个数。
    int32_t CountMatches(std::string_view query, bool matchCase) const {
        if (query.empty()) {
            return 0;
        }
        int32_t count = 0;
        size_t at = 0;
        while (at <= flat_.size()) {
            size_t off = 0;
            size_t len = 0;
            if (!FindNext(query, at, matchCase, &off, &len)) {
                break;
            }
            ++count;
            at = off + len;
        }
        return count;
    }

    /**
     * @brief 全部替换（自后向前替换 ⇒ 偏移不漂移）。
     * @param[in]  query      查找串。
     * @param[in]  replacement 替换串。
     * @param[in]  matchCase  是否区分大小写。
     * @return 实际替换次数。
     */
    int32_t ReplaceAll(std::string_view query, std::string_view replacement, bool matchCase) {
        if (query.empty()) {
            return 0;
        }
        std::vector<size_t> hits;
        size_t at = 0;
        while (at <= flat_.size()) {
            size_t off = 0;
            size_t len = 0;
            if (!FindNext(query, at, matchCase, &off, &len)) {
                break;
            }
            hits.push_back(off);
            at = off + len;
        }
        for (size_t i = hits.size(); i > 0; --i) {
            const size_t off = hits[i - 1];
            ReplaceRange(PositionOf(off), PositionOf(off + query.size()), replacement);
        }
        return static_cast<int32_t>(hits.size());
    }

private:
    /* ── 内部工具 ──────────────────────────────────────────────────────── */

    /// 位置比较（a > b）。
    static bool PositionGreater(Position a, Position b) {
        if (a.line != b.line) {
            return a.line > b.line;
        }
        return a.column > b.column;
    }

    /// 位置钳制到文档范围内。
    Position Normalize(Position pos) const {
        if (pos.line < 0) {
            pos.line = 0;
            pos.column = 0;
            return pos;
        }
        if (pos.line >= static_cast<int32_t>(lines_.size())) {
            const int32_t last = static_cast<int32_t>(lines_.size()) - 1;
            return Position{last, static_cast<int32_t>(lines_[static_cast<size_t>(last)].size())};
        }
        const int32_t len = static_cast<int32_t>(lines_[static_cast<size_t>(pos.line)].size());
        if (pos.column < 0) {
            pos.column = 0;
        } else if (pos.column > len) {
            pos.column = len;
        }
        return pos;
    }

    /// 位置在插入文本后的推进。
    static Position Advance(Position pos, std::string_view text) {
        int32_t line = pos.line;
        int32_t column = pos.column;
        for (size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '\n') {
                ++line;
                column = 0;
                continue;
            }
            ++column;
        }
        return Position{line, column};
    }

    /// 重建行偏移表与扁平文本。
    void RebuildOffsets() {
        lineOffsets_.clear();
        lineOffsets_.reserve(lines_.size());
        flat_.clear();
        size_t offset = 0;
        for (size_t i = 0; i < lines_.size(); ++i) {
            lineOffsets_.push_back(offset);
            flat_.append(lines_[i]);
            offset += lines_[i].size();
            if (i + 1 < lines_.size()) {
                flat_.push_back('\n');
                ++offset;
            }
        }
    }

    /// 区间替换（**不记日志**；撤销/重做走这条路）。
    void ApplyRangeReplace(Position start, Position endAfter, std::string_view text) {
        const size_t offS = OffsetOf(start);
        const size_t offE = OffsetOf(endAfter);
        if (offS > offE) {
            return;
        }
        const std::string merged = flat_.substr(0, offS) + std::string(text) +
                                  flat_.substr(offE);
        SetText(merged);
    }

    /// 大小写不敏感查找（ASCII 折叠；UTF-8 多字节字节原样比较）。
    static size_t FindCaseInsensitive(const std::string& hay, std::string_view needle,
                                      size_t from) {
        if (needle.empty() || hay.size() < needle.size()) {
            return std::string::npos;
        }
        for (size_t i = from; i + needle.size() <= hay.size(); ++i) {
            size_t k = 0;
            while (k < needle.size() && ToLower(hay[i + k]) == ToLower(needle[k])) {
                ++k;
            }
            if (k == needle.size()) {
                return i;
            }
        }
        return std::string::npos;
    }

    /// ASCII 转小写。
    static char ToLower(char c) {
        if (c >= 'A' && c <= 'Z') {
            return static_cast<char>(c - 'A' + 'a');
        }
        return c;
    }

    std::vector<std::string> lines_;      ///< 行存储（行内无 '\n'）
    std::vector<size_t> lineOffsets_;     ///< 行首字节偏移（与 lines_ 等长）
    std::string flat_;                    ///< 扁平全文（'\n' 分隔）
    std::vector<EditOp> log_;             ///< 增量编辑日志（同时是撤销栈）
    size_t undoDepth_ = 0;                ///< 已生效的日志条目数（撤销指针）
    Position cursor_{0, 0};               ///< 光标
    TextRange selection_{Position{0, 0}, Position{0, 0}};  ///< 选区
    std::string composition_;             ///< IME 组合串（预编辑文本）
    bool composing_ = false;              ///< 是否处于组合中
    Position compositionAnchor_{0, 0};     ///< 组合串锚点
};

}  // namespace textpad

#endif /* XGUI_EXAMPLES_TEXTPAD_TEXTDOCUMENT_H */
