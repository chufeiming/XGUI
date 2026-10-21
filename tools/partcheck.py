#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G-6：句柄分区号唯一性
#
#  **背景（真实事故）**：XGUI 的句柄 `XgHandle` 把**分区号**编进句柄位里
#  （partition(24) | slot(32) | gen(8)）⇒ 分区号 = 对象的**归属层**。
#  各层各自持有对象表（槽位空间互不相干），解引用路径先过**分区闸门**
#  （不等 ⇒ XG_WRONG_PARTITION），再比 slot/gen。
#  ⇒ 若两个层用了**同一个**分区号，外来句柄就能**穿过闸门**，只能靠
#    slot/gen "碰运气"不命中 ⇒ 假命中 = 静默拿到别人的对象。
#  本仓真实踩过：负责人凭印象让 L2 用分区 4，而 4 已被 L1 光标占用。
#
#  **判据**（权威来源 = `txt/XGUI/11_内存与资源管理设计.md` §6.4 的分区分配表）：
#    J1 双向对账：代码里每个分区号定义点，权威表必须以**相同的（文件, 值）**
#       登记；权威表里每一行，代码里也必须存在对应定义点。
#    J2 跨层撞号：同一分区号被**两个不同的层/模块**占用时，权威表必须登记为
#       **共享组**（共享组 ID 非空）；未登记 ⇒ 判红并**点名双方**。
#    J3 层内多分区：同一层可定义多个分区号（L7 有 1/2/20/21/0xFD/0xFE），
#       **允许**；但每一个都必须在权威表登记 ⇒ "新层忘了登记"必红。
#    J4 权威表存在且可解析（缺表 ⇒ 判红：没有权威表就等于没有分配规则）。
#    J5 分配规则自检：低号段（0..15）必须是无空洞的**前缀**（0..k 连续占满）。
#
#  **扫描口径**（不要靠文件名猜分区 ⇒ 抽**常量本身**）：
#    · 具名定义：`#define XG_*PARTITION* <整数>` 与
#      `constexpr <类型> k*Partition* = <整数>`（名字含 "partition"）；
#    · 字面量定义：`partition = <整数>`（如 `gStore.partition = 0`）与
#      `XgHandle_Make(a, b, <整数>)` 的第三参 —— 这两类**没有常量名**，
#      同样参与占用表（它们是"漏了具名常量"的现状，不是可忽略项）。
#
#  用法：python3 tools/partcheck.py
#  退出码：0 = 通过；1 = 判红（门禁失败）。
# =============================================================================
"""XGUI 门禁 G-6：句柄分区号唯一性（代码 ↔ 权威表双向对账）。"""

from __future__ import annotations

import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(REPO, "src")

#: **唯一权威来源**：句柄分区号分配表所在的设计篇与其小节。
DOC = os.path.join(REPO, "txt", "XGUI", "11_内存与资源管理设计.md")
DOC_REL = "txt/XGUI/11_内存与资源管理设计.md"
DOC_SECTION = "§6.4"

#: 权威表在设计篇里的定位标记（`tools/partcheck.py` 按它找表）。
TABLE_MARKER = "<!-- G-6:PARTITION-TABLE -->"

#: 规范十层的目录名与层号（与 depscan.py / implcheck.py 同源）。
LAYERS = ("Core", "Platform", "Draw", "Text", "Render",
          "Input", "Layout", "Widget", "Shell", "App")

#: 低号段：按层顺序分配，必须是无空洞前缀（0..15 之内）。
LOW_BAND_MAX = 15

# ── 提取器 ──────────────────────────────────────────────────────────────────
#: `#define XG_PARTITION_SURFACE 1u`
DEFINE_RE = re.compile(
    r"^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)[ \t]+(0[xX][0-9a-fA-F]+|\d+)[uUlL]*[ \t]*$",
    re.M)
#: `constexpr uint32_t kRenderPartition = 1u;`
CONST_RE = re.compile(
    r"^[ \t]*(?:constexpr|const)[ \t]+[A-Za-z_][\w:<>]*[ \t]+([A-Za-z_]\w*)"
    r"[ \t]*=[ \t]*(0[xX][0-9a-fA-F]+|\d+)[uUlL]*[ \t]*;", re.M)
#: `gStore.partition = 0;` —— 无常量名的**字面量**分区
LIT_ASSIGN_RE = re.compile(
    r"\bpartition[ \t]*=[ \t]*(0[xX][0-9a-fA-F]+|\d+)")
#: `XgHandle_Make(slot, gen, 4)` —— 第三参是**字面量**分区
LIT_MAKE_RE = re.compile(
    r"XgHandle_Make\([^;()]*,[^;()]*,[ \t]*(0[xX][0-9a-fA-F]+|\d+)")

#: 常量名必须含 "partition"（大小写不敏感）才算分区号定义点。
NAME_HAS_PARTITION = re.compile(r"partition", re.I)

#: Markdown 表格分隔行
SEP_RE = re.compile(r"^\|[\s:\-|]+\|$")


def blank_comments(text: str) -> str:
    """把注释**抹成空格**（保留换行 ⇒ 行号不变）。"""
    text = re.sub(r"/\*.*?\*/",
                  lambda m: re.sub(r"[^\n]", " ", m.group(0)), text, flags=re.S)
    text = re.sub(r"//[^\n]*", lambda m: " " * len(m.group(0)), text)
    return text


def parse_int(lit: str) -> int:
    return int(lit, 0)


def layer_of(rel_path: str) -> str:
    """src/<层目录>/… ⇒ 层目录名（未知目录返回首层目录名原样）。"""
    parts = rel_path.replace("\\", "/").split("/")
    return parts[1] if len(parts) > 1 else "?"


class Site:
    """代码里的一处分区号定义点。"""

    __slots__ = ("value", "file", "line", "name", "layer", "named")

    def __init__(self, value: int, file: str, line: int, name: str | None):
        self.value = value
        self.file = file          # 相对仓库根，正斜杠
        self.line = line
        self.name = name          # None = 字面量（无常量名）
        self.layer = layer_of(file)
        self.named = name is not None

    @property
    def owner(self) -> str:
        """人类可读的占用者标识（层 / 常量名 / 位置）。"""
        tag = self.name if self.named else "<字面量>"
        return "%s / %s（%s:%d）" % (self.layer, tag, self.file, self.line)

    def __repr__(self) -> str:  # pragma: no cover - 调试用
        return "<Site %d %s:%d %s>" % (self.value, self.file, self.line, self.name)


class Row:
    """权威表里的一行登记。"""

    __slots__ = ("value", "group", "owner", "file", "line", "note", "docline")

    def __init__(self, value: int, group: str, owner: str, file: str,
                 line: int, note: str, docline: int):
        self.value = value
        self.group = group
        self.owner = owner
        self.file = file
        self.line = line
        self.note = note
        self.docline = docline

    def __repr__(self) -> str:  # pragma: no cover - 调试用
        return "<Row %d %s %s:%d>" % (self.value, self.group, self.file, self.line)


def scan_code() -> list[Site]:
    """扫 src/** ⇒ 全部分区号定义点（具名 + 字面量）。"""
    sites: list[Site] = []
    for root, dirs, files in os.walk(SRC):
        dirs[:] = [d for d in dirs if d not in (".git", "build", "__pycache__")]
        for fn in sorted(files):
            if not fn.endswith((".h", ".hpp", ".c", ".cpp", ".cc", ".cxx")):
                continue
            path = os.path.join(root, fn)
            rel = os.path.relpath(path, REPO).replace("\\", "/")
            with open(path, encoding="utf-8", errors="replace") as f:
                text = blank_comments(f.read())
            lines = text.split("\n")
            for idx, line in enumerate(lines, start=1):
                for rx, named in ((DEFINE_RE, True), (CONST_RE, True)):
                    m = rx.match(line)
                    if not m:
                        continue
                    name = m.group(1)
                    if not NAME_HAS_PARTITION.search(name):
                        continue
                    sites.append(Site(parse_int(m.group(2)), rel, idx, name))
                for rx in (LIT_ASSIGN_RE, LIT_MAKE_RE):
                    for m in rx.finditer(line):
                        sites.append(Site(parse_int(m.group(1)), rel, idx, None))
    return sites


def split_row(line: str) -> list[str]:
    return [c.strip() for c in line.strip().strip("|").split("|")]


def clean_cell(cell: str) -> str:
    return cell.replace("`", "").strip()


def parse_doc_table() -> tuple[list[Row], list[str]]:
    """读权威表 ⇒ (登记表, 结构性错误)。"""
    problems: list[str] = []
    if not os.path.exists(DOC):
        return [], ["权威表所在的设计篇不存在：%s" % DOC_REL]

    with open(DOC, encoding="utf-8") as f:
        lines = f.read().split("\n")

    try:
        start = next(i for i, ln in enumerate(lines) if TABLE_MARKER in ln)
    except StopIteration:
        return [], ["%s 里找不到权威表定位标记 `%s`" % (DOC_REL, TABLE_MARKER)]

    # 标记之后的第一张 Markdown 表格
    header: list[str] = []
    body: list[tuple[int, list[str]]] = []
    i = start + 1
    while i < len(lines):
        s = lines[i].strip()
        if (s.startswith("|") and i + 1 < len(lines)
                and SEP_RE.match(lines[i + 1].strip())):
            header = split_row(s)
            j = i + 2
            while j < len(lines) and lines[j].strip().startswith("|"):
                body.append((j + 1, split_row(lines[j])))
                j += 1
            break
        i += 1
    if not header:
        return [], ["%s：标记之后没有可解析的 Markdown 表格" % DOC_REL]

    def col_of(word: str) -> int | None:
        for k, c in enumerate(header):
            if word in c:
                return k
        return None

    c_val = col_of("分区号")
    c_grp = col_of("共享组")
    c_own = col_of("占用者")
    c_loc = col_of("定义位置")
    c_note = col_of("备注")
    for name, k in (("分区号", c_val), ("共享组", c_grp), ("占用者", c_own),
                    ("定义位置", c_loc)):
        if k is None:
            problems.append("%s：权威表缺少「%s」列" % (DOC_REL, name))
    if problems:
        return [], problems

    rows: list[Row] = []
    for dline, cells in body:
        if len(cells) <= max(c_val, c_grp, c_own, c_loc):
            problems.append("%s:%d：权威表行列数不足" % (DOC_REL, dline))
            continue
        raw_val = clean_cell(cells[c_val])
        try:
            value = int(raw_val, 0)
        except ValueError:
            problems.append("%s:%d：分区号 `%s` 不是整数" % (DOC_REL, dline, raw_val))
            continue
        grp = clean_cell(cells[c_grp])
        if grp in ("", "-", "—", "–", "/"):
            grp = ""
        owner = clean_cell(cells[c_own])
        loc = clean_cell(cells[c_loc])
        note = clean_cell(cells[c_note]) if c_note is not None and c_note < len(cells) else ""
        m = re.match(r"^(.*?)(?::(\d+))?$", loc)
        fpath = (m.group(1) or "").replace("\\", "/").strip()
        dline_no = int(m.group(2)) if m.group(2) else 0
        if not fpath:
            problems.append("%s:%d：定义位置为空" % (DOC_REL, dline))
            continue
        rows.append(Row(value, grp, owner, fpath, dline_no, note, dline))
    return rows, problems


def main() -> int:
    problems: list[str] = []
    warnings: list[str] = []

    sites = scan_code()
    rows, doc_problems = parse_doc_table()
    problems.extend(doc_problems)

    # ── 概览 ────────────────────────────────────────────────────────────────
    named = [s for s in sites if s.named]
    literal = [s for s in sites if not s.named]
    print("[partcheck] 句柄分区号唯一性（G-6）")
    print("[partcheck] 权威表：%s %s" % (DOC_REL, DOC_SECTION))
    if rows:
        print("[partcheck] 代码侧分区定义点：%d 个（具名 %d / 字面量 %d）"
              % (len(sites), len(named), len(literal)))
        print("[partcheck] 权威表登记：%d 行 / %d 个分区号"
              % (len(rows), len({r.value for r in rows})))
    else:
        print("[partcheck] 代码侧分区定义点：%d 个（具名 %d / 字面量 %d）"
              % (len(sites), len(named), len(literal)))
        print("[partcheck] 权威表登记：0 行")

    if not rows and not doc_problems:
        problems.append("权威表为空：%s %s 没有登记任何分区号" % (DOC_REL, DOC_SECTION))

    # ── 占用表（代码侧） ────────────────────────────────────────────────────
    by_value: dict[int, list[Site]] = {}
    for s in sites:
        by_value.setdefault(s.value, []).append(s)
    for value in sorted(by_value):
        owners = by_value[value]
        layers = sorted({o.layer for o in owners})
        mark = "  <-- 跨层共用" if len(layers) > 1 else ""
        print("[partcheck]   分区 %-5s : %s%s" % (
            fmt_value(value),
            ", ".join("%s/%s" % (o.layer, o.name or "<字面量>") for o in owners),
            mark))

    # ── 共享组登记（权威表） ────────────────────────────────────────────────
    groups: dict[str, list[Row]] = {}
    for r in rows:
        if r.group:
            groups.setdefault(r.group, []).append(r)
    for gid in sorted(groups):
        vals = sorted({r.value for r in groups[gid]})
        print("[partcheck]   共享组 %s : 分区 %s" % (
            gid, ", ".join(fmt_value(v) for v in vals)))

    # ── J1 双向对账 ─────────────────────────────────────────────────────────
    doc_index: dict[tuple[str, int], Row] = {}
    for r in rows:
        key = (r.file, r.value)
        if key in doc_index:
            problems.append(
                "权威表重复登记：分区 %s 在 %s 有两行（%s:%d 与 %s:%d）"
                % (fmt_value(r.value), r.file, DOC_REL, doc_index[key].docline,
                   DOC_REL, r.docline))
        else:
            doc_index[key] = r

    code_index: dict[tuple[str, int], Site] = {}
    for s in sites:
        code_index.setdefault((s.file, s.value), s)

    doc_files = {r.file for r in rows}
    code_files = {s.file for s in sites}

    for s in sites:
        key = (s.file, s.value)
        if key in doc_index:
            row = doc_index[key]
            # 层目录必须与"占用者"列写的一致
            if row.owner and s.layer not in row.owner:
                problems.append(
                    "权威表 %s:%d：占用者 `%s` 与代码所在层 `%s` 不一致"
                    % (DOC_REL, row.docline, row.owner, s.layer))
            if row.line and row.line != s.line:
                warnings.append(
                    "权威表 %s:%d：分区 %s 登记的行号 %d 与实测 %d 不符（行号会漂移，"
                    "不影响判红）"
                    % (DOC_REL, row.docline, fmt_value(s.value), row.line, s.line))
            if not row.note:
                warnings.append("权威表 %s:%d：分区 %s 的备注为空"
                               % (DOC_REL, row.docline, fmt_value(s.value)))
            continue
        # 代码里有、权威表里没有
        others = sorted({r.value for r in rows if r.file == s.file})
        if others:
            problems.append(
                "分区号登记不符：%s:%d（%s）实际是 **%s**，权威表 %s %s 把该位置登记为 %s"
                % (s.file, s.line, s.name or "<字面量>", fmt_value(s.value),
                   DOC_REL, DOC_SECTION,
                   ", ".join(fmt_value(v) for v in others)))
        else:
            problems.append(
                "分区号未登记：%s:%d（%s = %s）—— 权威表 %s %s 里没有这个分区号"
                % (s.file, s.line, s.name or "<字面量>", fmt_value(s.value),
                   DOC_REL, DOC_SECTION))
            # 顺带点名该分区号在权威表里的原主（若已被别的层占用）
            for r in rows:
                if r.value == s.value:
                    problems.append(
                        "  ↳ 冲突方：分区 %s 已登记给 %s（%s:%d，%s）"
                        % (fmt_value(s.value), r.owner, r.file, r.line, r.group or "独占"))

    for r in rows:
        key = (r.file, r.value)
        if key in code_index:
            continue
        if r.file in code_files:
            actual = sorted({s.value for s in sites if s.file == r.file})
            problems.append(
                "权威表 %s:%d 登记的分区 %s（%s）在代码里不存在——该文件实际定义的是 %s"
                % (DOC_REL, r.docline, fmt_value(r.value), r.file,
                   ", ".join(fmt_value(v) for v in actual)))
        else:
            problems.append(
                "权威表 %s:%d 登记的 %s 在代码里找不到任何分区定义（文件可能已改名/删除）"
                % (DOC_REL, r.docline, r.file))
        if not os.path.exists(os.path.join(REPO, r.file)):
            problems.append("权威表 %s:%d：定义位置指向的文件不存在：%s"
                            % (DOC_REL, r.docline, r.file))

    # ── J2 跨层撞号（未登记共享组 ⇒ 判红并点名双方） ─────────────────────────
    doc_by_value: dict[int, list[Row]] = {}
    for r in rows:
        doc_by_value.setdefault(r.value, []).append(r)

    for value in sorted(by_value):
        owners = by_value[value]
        layers = {o.layer for o in owners}
        doc_rows = doc_by_value.get(value, [])
        doc_group = doc_rows[0].group if doc_rows else ""
        if len(layers) > 1 and not doc_group:
            detail_parts = []
            for o in owners:
                hit = [r for r in doc_rows if r.file == o.file]
                if hit:
                    reg = "%s（%s:%d）" % (hit[0].owner, hit[0].file, hit[0].line)
                else:
                    reg = "**未登记**"
                detail_parts.append("  · %s —— 权威表登记：%s" % (o.owner, reg))
            detail = "\n".join(detail_parts)
            problems.append(
                "分区 %s 被 **%d 个层**（%s）共用，但权威表未登记共享组"
                " ⇒ 外来句柄会穿过分区闸门：\n%s"
                % (fmt_value(value), len(layers), ", ".join(sorted(layers)), detail))
        # 权威表说共享、代码却只有一个占用者 ⇒ 登记过期
        if doc_group and len(layers) <= 1 and len(owners) <= 1:
            problems.append(
                "分区 %s 在权威表登记为共享组 %s，但代码里只剩 1 个占用者（%s）"
                " ⇒ 登记过期" % (fmt_value(value), doc_group, owners[0].owner))

    # ── J3 层内多分区（允许，但必须都已登记） ──────────────────────────────
    per_layer: dict[str, set[int]] = {}
    for s in sites:
        per_layer.setdefault(s.layer, set()).add(s.value)
    for layer in sorted(per_layer):
        vals = sorted(per_layer[layer])
        if len(vals) > 1:
            missing = [v for v in vals if v not in doc_by_value]
            print("[partcheck]   层内多分区 %-10s : %s%s"
                  % (layer, ", ".join(fmt_value(v) for v in vals),
                     "  <-- 未登记！" if missing else "（已全部登记）"))
            if missing:
                problems.append(
                    "层 %s 定义了分区 %s，但权威表里没有 ⇒ 新层忘了登记"
                    % (layer, ", ".join(fmt_value(v) for v in missing)))

    # ── J5 低号段前缀（分配规则自检） ─────────────────────────────────────
    low = sorted(v for v in by_value if v <= LOW_BAND_MAX)
    if low:
        expected = list(range(0, max(low) + 1))
        holes = [v for v in expected if v not in by_value]
        if holes:
            problems.append(
                "低号段（0..%d）出现空洞：%s 未被占用 —— 分配规则要求低号段是"
                "**无空洞前缀**（新层取下一个空闲号）"
                % (LOW_BAND_MAX, ", ".join(str(v) for v in holes)))
        else:
            print("[partcheck]   低号段 0..%d 连续占满（下一个空闲低号 = %d）"
                  % (max(low), max(low) + 1))

    # ── 汇总 ────────────────────────────────────────────────────────────────
    if literal:
        for s in literal:
            print("[partcheck] 注意：%s:%d 的分区号 %s 是**字面量**（无常量名）"
                  % (s.file, s.line, fmt_value(s.value)))

    if warnings:
        print("[partcheck] WARN %d 条：" % len(warnings))
        for w in warnings:
            print("  " + w)

    if problems:
        print("[partcheck] FAIL: %d 处分区号登记/唯一性问题" % len(problems),
              file=sys.stderr)
        for p in problems:
            print("  " + p, file=sys.stderr)
        print("[partcheck] 权威表是唯一权威来源：%s %s（改代码或改表都要同步，"
              "改完必过本门禁）。" % (DOC_REL, DOC_SECTION), file=sys.stderr)
        return 1

    print("[partcheck] OK: %d 个分区定义点与权威表逐条一致；%d 个分区号、"
          "%d 个共享组均已登记"
          % (len(sites), len(by_value), len(groups)))
    return 0


def fmt_value(v: int) -> str:
    """分区号的显示形式：十进制；高位段用十六进制（与源码写法一致）。"""
    if v >= 0xF0:
        return "0x%02X" % v
    return str(v)


if __name__ == "__main__":
    sys.exit(main())
