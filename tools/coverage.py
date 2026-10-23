#!/usr/bin/env python3
# =============================================================================
#  XGUI — 覆盖矩阵统计生成器（14 篇 §11 统计段的**唯一**数字来源）
#
#  为什么要有这个工具（14 篇 §11 的自述）：
#     "统计数字须在门禁工具（tools/coverage.py）落地后由其生成，**不得手工填写**。"
#     —— 14 篇是全项目的**覆盖进度唯一事实源**（文档自述）。若统计段靠人手
#     填写，它必然与表内状态列漂移；而"唯一事实源"一旦与表内事实不一致，
#     就没有资格做事实源（后续排兵、里程碑、对外汇报都会建在错事实上）。
#     ⇒ 本工具负责**读表 → 算数字 → 写回**，人只负责状态标记。
#
#  ── 计数口径（**写死**在本文件里，不在别处另写一套） ───────────────────────
#     ① 统计范围 = **第 1–10 节**的表行。§11（统计口径）、§12（明确不做的事）
#        的表**不计入**——它们不是能力项。
#     ② 一行 = 一个能力项。每张表的**表头行**与 `|---|` **分隔行**不计。
#     ③ 状态列 = 每张表的**最后一列**，且其表头必须字面为「状态」。
#        §7.1 的中间 4 列（交互状态机 / 默认绘制 / a11y 角色 / 样式属性）是
#        **子项状态**——它们是该行总状态的细化，**不单独计项**。
#     ④ 合法状态符号集 = {●, ◐, ▲, ○, ~}。出现其它符号 ⇒ 判红
#        （避免"看起来是状态、其实是个字"的静默漂移）。
#     ⑤ 分母 = 第 1–10 节的全部能力项行，**减去**状态列为 `~` 的行
#        （按 14 篇 §11：`~` = XGUI 不打算覆盖，不计入分母，且须给出理由）。
#     ⑥ 已完成 = `●`；进行中 = `◐`；部分可用 = `▲`；未开始 = `○`。
#     ⑦ 覆盖率 = 已完成 / 能力项总数，保留 1 位小数。
#     ⑧ 分节细分 = 按第 1–10 节逐节统计上述四类（**子表计入其所属节**：
#        §7.1 / §7.2 / §7.3 都计入 §7）。
#     ⑨ **差距表（§12）的「状态 / 源行号 / 节」三列由主表派生**，不由人手填：
#        那张表镜像主表的能力项行（权威键 = **能力项名**），它若靠人手维护，
#        就会与主表**静默漂移**（实测曾出现：X11 支持、模糊测试常驻两行对不上）
#        ——而"唯一事实源"自己内部打架，就没有资格做事实源。
#        ⇒ `--write` 一并回写这三列；默认门禁模式核对它们是否与主表**逐行一致**。
#
#  ⇒ 同一棵树在任何机器上读数相同（口径不依赖机器、不依赖时间、不依赖环境）。
#
#  ── 依据索引（--evidence） ────────────────────────────────────────────────
#     工具另可打印"每节 ↔ 该节所对应公共层的导出数 / 有断言的导出数"的索引，
#     使**矩阵与仓库现状**之间有一条可复算的机器可读链。§7 对应 Widget 层、
#     §9 对应 Core 层、§10 对应"门禁工具"（无公共层 ⇒ 该列留空）。
#
#  用法：
#     python3 tools/coverage.py            # **门禁模式（默认）**：14 篇统计段必须与算出一致
#     python3 tools/coverage.py --check    # 同默认（显式别名，便于在 CI/gates 里表意）
#     python3 tools/coverage.py --print    # 打印统计摘要 + 生成的统计段（人看）
#     python3 tools/coverage.py --emit     # 只输出可粘贴的 Markdown 统计段
#     python3 tools/coverage.py --write    # 把统计段写回 14 篇（原地替换标记块）
#     python3 tools/coverage.py --check    # 门禁模式：14 篇里的统计段必须与算出一致
#     python3 tools/coverage.py --evidence # 追加打印"节 ↔ 公共层导出/断言"依据索引
#  退出码：0 = 一致；1 = 不一致（统计漂移 / 非法状态符号 / 标记缺失 / 表结构变化）。
#
#  ⚠ **默认是门禁模式而不是"打印模式"**：本仓其它静态门禁（lint/ghostapi/abi…）
#    的默认行为都是"检查并判红"，而 CMakeLists 的通用门禁循环
#    （`foreach(script IN LISTS XGUI_GATE_SCRIPTS)`）**不传任何参数** ⇒
#    默认必须是检查，否则"进了 ctest 列表"却什么也没查（假绿）。
# =============================================================================
"""XGUI 覆盖矩阵统计生成器。"""

from __future__ import annotations

import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DOC = os.path.join(REPO, "txt", "XGUI", "14_功能覆盖矩阵.md")

# ── 统计范围（口径 ①） ────────────────────────────────────────────────────
SECTION_FIRST = 1
SECTION_LAST = 10

# ── 合法状态符号集（口径 ④） ──────────────────────────────────────────────
GLYPH_DONE = "●"        # 完成并有断言
GLYPH_WIP = "◐"         # 进行中
GLYPH_PARTIAL = "▲"     # 部分可用（子项未完成）
GLYPH_NONE = "○"        # 未开始
GLYPH_SKIP = "~"        # 不打算覆盖（不计入分母）
LEGAL_GLYPHS = (GLYPH_DONE, GLYPH_WIP, GLYPH_PARTIAL, GLYPH_NONE, GLYPH_SKIP)

# ── 统计段标记（口径：工具只改标记块内的内容，不碰设计正文） ──────────────
BEGIN_MARK = "<!-- coverage:begin -->"
END_MARK = "<!-- coverage:end -->"

# ── 每节对应的公共层（--evidence 用；§10 是门禁工具层，无公共层） ──────────
SECTION_LAYER = {
    1: "Input",
    2: "Platform",
    3: "Draw",
    4: "Text",
    5: "Render",
    6: "Layout",
    7: "Widget",
    8: "App",
    9: "Core",
    10: None,
}

_HEAD_RE = re.compile(r"^##\s+(\d+)\s*[.、]\s*(.*)$")
_SEP_RE = re.compile(r"^[\s|:\-]+$")


class DocError(Exception):
    """文档结构与口径不符（⇒ 门禁判红，不静默降级）。"""


# ── 解析 ──────────────────────────────────────────────────────────────────
def split_row(line: str) -> list[str]:
    """Markdown 表行 → 单元格列表（去掉首尾的 `|`）。"""
    s = line.strip()
    if s.startswith("|"):
        s = s[1:]
    if s.endswith("|"):
        s = s[:-1]
    return [c.strip() for c in s.split("|")]


def parse_doc(text: str) -> tuple[list[dict], list[dict]]:
    """返回 (各节的能力项, 解析告警)。

    能力项条目：{section, title, table, name, status, line}
    """
    lines = text.splitlines()
    section = None
    section_title = ""
    table_no = 0
    items: list[dict] = []
    problems: list[dict] = []
    i = 0
    while i < len(lines):
        raw = lines[i]
        stripped = raw.strip()
        m = _HEAD_RE.match(stripped)
        if m:
            section = int(m.group(1))
            section_title = m.group(2).strip()
            i += 1
            continue
        if not stripped.startswith("|"):
            i += 1
            continue
        # ── 收集一张表 ────────────────────────────────────────────────────
        block: list[tuple[int, str]] = []
        while i < len(lines) and lines[i].strip().startswith("|"):
            block.append((i + 1, lines[i]))
            i += 1
        if len(block) < 2:
            continue
        header = split_row(block[0][1])
        sep = split_row(block[1][1])
        if not all(_SEP_RE.match(c) and "-" in c for c in sep):
            problems.append({"line": block[1][0],
                             "msg": "第 %d 行不是表分隔行（`|---|`）" % block[1][0]})
            continue
        table_no += 1
        # 口径 ①：第 1–10 节之外的表（§11 统计段自身、§12 明确不做的事）**不计项**，
        # 也不要求它们有「状态」列——它们不是能力项表。
        if section is None or not (SECTION_FIRST <= section <= SECTION_LAST):
            continue
        if not header or header[-1] != "状态":
            problems.append({"line": block[0][0],
                             "msg": "表头最后一列不是「状态」（实为「%s」）⇒ 状态列定位失效"
                                    % (header[-1] if header else "")})
            continue
        for lineno, line in block[2:]:
            cells = split_row(line)
            if len(cells) != len(header):
                problems.append({"line": lineno,
                                 "msg": "表行列数 %d ≠ 表头列数 %d" % (len(cells), len(header))})
                continue
            if not cells[-1]:
                problems.append({"line": lineno, "msg": "状态列为空"})
                continue
            if cells[-1] not in LEGAL_GLYPHS:
                problems.append({"line": lineno,
                                 "msg": "状态列「%s」不是合法状态符号（合法集：%s）"
                                        % (cells[-1], "".join(LEGAL_GLYPHS))})
                continue
            items.append({
                "section": section,
                "title": section_title,
                "table": table_no,
                "name": cells[0],
                "status": cells[-1],
                "line": lineno,
            })
    return items, problems


def in_scope(item: dict) -> bool:
    """口径 ①：只有第 1–10 节计入。"""
    return item["section"] is not None and SECTION_FIRST <= item["section"] <= SECTION_LAST


# ── 差距表（§12）解析与交叉核对（口径 ⑨） ────────────────────────────────
GAP_TABLE_KEYS = ("清单号", "能力项", "归入类别")


def parse_gap_table(text: str) -> tuple[list[dict], list[dict]]:
    """解析「差距表」——镜像主表能力项行的那张表。

    它的表头最后一列是「归入类别」而不是「状态」⇒ **口径 ③ 的能力项表识别会跳过它**
    （这是事实，不是 bug）⇒ 它的状态列若靠人手填就无人核对 ⇒ 本函数补上这一层。

    返回 (行列表, 结构告警)。行 = {name, status, line, sec, src_line}
    """
    lines = text.splitlines()
    rows: list[dict] = []
    problems: list[dict] = []
    i = 0
    while i < len(lines):
        if not lines[i].strip().startswith("|"):
            i += 1
            continue
        block: list[tuple[int, str]] = []
        while i < len(lines) and lines[i].strip().startswith("|"):
            block.append((i + 1, lines[i]))
            i += 1
        if len(block) < 2:
            continue
        header = split_row(block[0][1])
        if not all(k in "".join(header) for k in GAP_TABLE_KEYS):
            continue
        if "状态" not in header:
            problems.append({"line": block[0][0], "msg": "差距表缺少「状态」列"})
            continue
        idx_name = next(j for j, h in enumerate(header) if "能力项" in h)
        idx_status = header.index("状态")
        idx_sec = header.index("节") if "节" in header else None
        idx_src = header.index("源行号") if "源行号" in header else None
        for lineno, line in block[2:]:
            cells = split_row(line)
            if len(cells) != len(header):
                problems.append({"line": lineno,
                                 "msg": "差距表行列数 %d ≠ 表头列数 %d"
                                        % (len(cells), len(header))})
                continue
            rows.append({
                "name": cells[idx_name],
                "status": cells[idx_status],
                "line": lineno,
                "sec": cells[idx_sec] if idx_sec is not None else "",
                "src_line": cells[idx_src] if idx_src is not None else "",
            })
    return rows, problems


def main_index(items: list[dict]) -> tuple[dict, list[dict]]:
    """按**能力项名**建主表索引（权威键 = 能力项名，不靠行号）。

    同一个能力项名在主表出现多次且状态不一致 ⇒ 歧义 ⇒ 记为问题（不猜）。
    """
    idx: dict[str, dict] = {}
    ambig: list[dict] = []
    for it in items:
        if not in_scope(it):
            continue
        name = it["name"]
        prev = idx.get(name)
        if prev is None:
            idx[name] = it
        elif prev["status"] != it["status"]:
            ambig.append({"line": it["line"],
                          "msg": "能力项「%s」在主表里出现多次且状态不一致（%s / %s）"
                                 % (name, prev["status"], it["status"])})
    return idx, ambig


def cross_check_gap(items: list[dict], gap_rows: list[dict]) -> list[dict]:
    """差距表的「状态」必须与主表同名能力项**逐行一致**（口径 ⑨）。"""
    idx, problems = main_index(items)
    for row in gap_rows:
        if row["status"] not in LEGAL_GLYPHS:
            problems.append({"line": row["line"],
                             "msg": "差距表状态列「%s」不是合法状态符号（合法集：%s）"
                                    % (row["status"], "".join(LEGAL_GLYPHS))})
            continue
        main = idx.get(row["name"])
        if main is None:
            problems.append({"line": row["line"],
                             "msg": "差距表的能力项「%s」在主表 §1–§10 里找不到"
                                    % row["name"]})
            continue
        if main["status"] != row["status"]:
            problems.append({"line": row["line"],
                             "msg": "差距表状态「%s」与主表「%s」的「%s」不一致"
                                    "（差距表的状态列应由主表派生，不该手填）"
                                    % (row["status"], row["name"], main["status"])})
    return problems


def write_gap_table(text: str, items: list[dict]) -> str:
    """把差距表的「源行号 / 节 / 状态」三列**回写成主表的值**（口径 ⑨）。"""
    idx, _ambig = main_index(items)
    lines = text.splitlines(keepends=True)
    out: list[str] = []
    i = 0
    n = len(lines)
    while i < n:
        if not lines[i].strip().startswith("|"):
            out.append(lines[i])
            i += 1
            continue
        block: list[tuple[int, str]] = []
        while i < n and lines[i].strip().startswith("|"):
            block.append((i + 1, lines[i]))
            i += 1
        header = split_row(block[0][1]) if block else []
        if not all(k in "".join(header) for k in GAP_TABLE_KEYS) or "状态" not in header:
            out.extend(l for _, l in block)
            continue
        idx_name = next(j for j, h in enumerate(header) if "能力项" in h)
        idx_status = header.index("状态")
        idx_sec = header.index("节") if "节" in header else None
        idx_src = header.index("源行号") if "源行号" in header else None
        out.append(block[0][1])
        for _lineno, line in block[1:]:
            cells = split_row(line)
            if len(cells) != len(header) or cells[idx_name] not in idx:
                out.append(line)
                continue
            main = idx[cells[idx_name]]
            if idx_status is not None:
                cells[idx_status] = main["status"]
            if idx_sec is not None:
                cells[idx_sec] = "§%d" % main["section"]
            if idx_src is not None:
                cells[idx_src] = str(main["line"])
            out.append("| " + " | ".join(cells) + " |\n")
    return "".join(out)


# ── 统计 ──────────────────────────────────────────────────────────────────
def tally(items: list[dict]) -> dict:
    """口径 ⑤–⑧。"""
    scoped = [it for it in items if in_scope(it)]
    denom = [it for it in scoped if it["status"] != GLYPH_SKIP]
    counts = {
        GLYPH_DONE: sum(1 for it in denom if it["status"] == GLYPH_DONE),
        GLYPH_WIP: sum(1 for it in denom if it["status"] == GLYPH_WIP),
        GLYPH_PARTIAL: sum(1 for it in denom if it["status"] == GLYPH_PARTIAL),
        GLYPH_NONE: sum(1 for it in denom if it["status"] == GLYPH_NONE),
    }
    per_section: dict[int, dict] = {}
    for it in denom:
        sec = it["section"]
        st = per_section.setdefault(sec, {"total": 0, GLYPH_DONE: 0, GLYPH_WIP: 0,
                                          GLYPH_PARTIAL: 0, GLYPH_NONE: 0, "title": it["title"]})
        st["total"] += 1
        st[it["status"]] += 1
    total = len(denom)
    rate = (100.0 * counts[GLYPH_DONE] / total) if total else 0.0
    return {
        "total": total,
        "excluded": len(scoped) - len(denom),
        "counts": counts,
        "rate": rate,
        "per_section": per_section,
    }


def render_block(stats: dict) -> str:
    """生成 §11 的统计段（标记之间的内容，**不含**标记本身）。"""
    c = stats["counts"]
    out: list[str] = []
    out.append("> 本段由 `tools/coverage.py` 生成（落盘：`python3 tools/coverage.py --write`）。")
    out.append("> **不得手工填写**——手工填的数字会与表内状态列漂移，而本篇是覆盖进度的")
    out.append("> **唯一事实源**。计数口径见本节上文的「统计口径定义」。")
    out.append("")
    out.append("| 指标 | 值 |")
    out.append("|---|---|")
    out.append("| 能力项总数 | %d |" % stats["total"])
    out.append("| 已完成 `●` | %d |" % c[GLYPH_DONE])
    out.append("| 进行中 `◐` | %d |" % c[GLYPH_WIP])
    out.append("| 部分可用 `▲` | %d |" % c[GLYPH_PARTIAL])
    out.append("| 未开始 `○` | %d |" % c[GLYPH_NONE])
    out.append("| 覆盖率（已完成 / 总数） | %.1f%% |" % stats["rate"])
    if stats["excluded"]:
        out.append("| 不计入分母（状态列 `~`） | %d |" % stats["excluded"])
    out.append("")
    out.append("**分节细分**")
    out.append("")
    out.append("| 节 | 能力项 | `●` | `◐` | `▲` | `○` |")
    out.append("|---|---|---|---|---|---|")
    tt = td = tw = tp = tn = 0
    for sec in sorted(stats["per_section"]):
        st = stats["per_section"][sec]
        tt += st["total"]
        td += st[GLYPH_DONE]
        tw += st[GLYPH_WIP]
        tp += st[GLYPH_PARTIAL]
        tn += st[GLYPH_NONE]
        out.append("| §%d %s | %d | %d | %d | %d | %d |"
                   % (sec, st["title"], st["total"], st[GLYPH_DONE], st[GLYPH_WIP],
                      st[GLYPH_PARTIAL], st[GLYPH_NONE]))
    out.append("| **合计** | **%d** | **%d** | **%d** | **%d** | **%d** |"
               % (tt, td, tw, tp, tn))
    return "\n".join(out)


# ── 标记块读写 ────────────────────────────────────────────────────────────
def extract_block(text: str) -> tuple[int, int, str] | None:
    """返回 (begin_idx, end_idx, 块内容)；块内容**不含**标记行本身。"""
    lines = text.splitlines(keepends=True)
    b = e = None
    for idx, line in enumerate(lines):
        if BEGIN_MARK in line:
            b = idx
        elif END_MARK in line:
            e = idx
    if b is None or e is None or e <= b:
        return None
    return b, e, "".join(lines[b + 1:e])


def write_block(text: str, block: str) -> str:
    lines = text.splitlines(keepends=True)
    span = extract_block(text)
    if span is None:
        raise DocError("14 篇里找不到统计段标记（%s / %s）" % (BEGIN_MARK, END_MARK))
    b, e, _old = span
    new = "".join(lines[:b + 1]) + block + "\n" + "".join(lines[e:])
    return new


# ── 依据索引（--evidence） ────────────────────────────────────────────────
def evidence_index() -> list[dict]:
    """每节对应的公共层：导出数 / 真实实现数 / 有断言（测试引用）的导出数。

    只做**索引**，不做判定——状态判定由人依据具体断言做出，本工具不猜。
    """
    try:
        sys.path.insert(0, os.path.join(REPO, "tools"))
        import sigparse as sp  # noqa: E402
    except Exception as exc:  # noqa: BLE001
        return [{"layer": None, "note": "sigparse 不可用：%s" % exc}]

    decls = sp.header_decls()
    by_layer: dict[str, list[str]] = {}
    for d in decls:
        by_layer.setdefault(d["layer"], []).append(d["name"])

    # 收集 tests/ 与 examples/ 全文
    corpus: list[str] = []
    for base in ("tests", "examples"):
        top = os.path.join(REPO, base)
        for root, dirs, files in os.walk(top):
            dirs[:] = [x for x in dirs if x not in (".git", "__pycache__")]
            for fn in files:
                if fn.endswith((".cpp", ".h", ".hpp")):
                    with open(os.path.join(root, fn), encoding="utf-8", errors="replace") as f:
                        corpus.append(f.read())
    blob = "\n".join(corpus)

    out: list[dict] = []
    for sec in sorted(SECTION_LAYER):
        layer = SECTION_LAYER[sec]
        if layer is None:
            out.append({"section": sec, "layer": None, "exports": 0, "asserted": 0,
                        "note": "工程与质量节：依据是门禁工具，非公共层导出"})
            continue
        names = by_layer.get(layer, [])
        asserted = sum(1 for n in names if re.search(r"\b%s\b" % re.escape(n), blob))
        out.append({"section": sec, "layer": layer, "exports": len(names),
                    "asserted": asserted,
                    "note": "导出被 tests/ 或 examples/ 引用即计为「有断言」"})
    return out


# ── 主流程 ────────────────────────────────────────────────────────────────
def main() -> int:
    argv = sys.argv[1:]
    if "--help" in argv or "-h" in argv:
        print(__doc__)
        return 0
    emit = "--emit" in argv
    write = "--write" in argv
    do_print = "--print" in argv
    want_evidence = "--evidence" in argv

    if not os.path.exists(DOC):
        print("[coverage] FAIL: 找不到 14 篇：%s" % DOC, file=sys.stderr)
        return 1
    with open(DOC, encoding="utf-8") as f:
        text = f.read()

    items, problems = parse_doc(text)

    # ── 口径 ⑨：差距表（§12）与主表的交叉核对 ────────────────────────────
    gap_rows, gap_problems = parse_gap_table(text)
    cross_problems = cross_check_gap(items, gap_rows)
    gap_all = gap_problems + cross_problems

    for p in problems:
        print("[coverage] FAIL: %s:%d %s" % (os.path.basename(DOC), p["line"], p["msg"]),
              file=sys.stderr)
    if problems:
        print("[coverage] %d 处结构问题 ⇒ 判红（不静默降级）" % len(problems), file=sys.stderr)
        return 1

    stats = tally(items)
    block = render_block(stats)

    if emit:
        print(block)
        return 0

    if write:
        try:
            new_text = write_block(text, block)
            new_text = write_gap_table(new_text, items)
        except DocError as exc:
            print("[coverage] FAIL: %s" % exc, file=sys.stderr)
            return 1
        with open(DOC, "w", encoding="utf-8", newline="\n") as f:
            f.write(new_text)
        print("[coverage] 已把统计段写回 %s" % os.path.relpath(DOC, REPO))
        if gap_all:
            for p in gap_all:
                print("[coverage] 修正 %s:%d %s" % (os.path.basename(DOC), p["line"], p["msg"]),
                      file=sys.stderr)
            print("[coverage] 差距表已按主表派生回写（状态 / 源行号 / 节 三列）", file=sys.stderr)
        print(block)
        return 0

    # ── 打印统计摘要（人看；--print 时额外打印生成的统计段） ────────────────
    c = stats["counts"]
    print("[coverage] 14 篇功能覆盖矩阵 —— 统计（口径见 tools/coverage.py 头注）")
    print("  能力项总数 : %d" % stats["total"])
    print("  已完成 ●   : %d" % c[GLYPH_DONE])
    print("  进行中 ◐   : %d" % c[GLYPH_WIP])
    print("  部分可用 ▲ : %d" % c[GLYPH_PARTIAL])
    print("  未开始 ○   : %d" % c[GLYPH_NONE])
    print("  覆盖率     : %.1f%%" % stats["rate"])
    if stats["excluded"]:
        print("  不计分母 ~ : %d" % stats["excluded"])
    print("  分节细分   :")
    for sec in sorted(stats["per_section"]):
        st = stats["per_section"][sec]
        print("    §%-2d %-28s 项=%-3d ●=%-3d ◐=%-3d ▲=%-3d ○=%d"
              % (sec, st["title"][:28], st["total"], st[GLYPH_DONE], st[GLYPH_WIP],
                 st[GLYPH_PARTIAL], st[GLYPH_NONE]))

    if want_evidence:
        print("\n[coverage] 依据索引（每节 ↔ 公共层导出/断言）：")
        for row in evidence_index():
            if row.get("layer") is None:
                print("    §%-2d %s" % (row["section"], row.get("note", "")))
            else:
                print("    §%-2d %-10s 导出=%-4d 被 tests/examples 引用=%-4d"
                      % (row["section"], row["layer"], row["exports"], row["asserted"]))

    if do_print:
        print("\n[coverage] 生成的统计段：")
        print(block)
        return 0

    # ── 门禁判定（默认模式）：14 篇里的统计段必须与本工具算出的完全一致 ──────
    span = extract_block(text)
    if span is None:
        print("[coverage] FAIL: 14 篇里找不到统计段标记（%s / %s）"
              % (BEGIN_MARK, END_MARK), file=sys.stderr)
        return 1
    _b, _e, current = span
    if current.strip() != block.strip():
        print("[coverage] FAIL: 14 篇 §11 的统计段与本工具算出的**不一致**"
              "（手工填写，或改了状态列之后忘了重跑 --write）", file=sys.stderr)
        print("--- 文档里现存的统计段 ---", file=sys.stderr)
        print(current.rstrip(), file=sys.stderr)
        print("--- 本工具算出的统计段 ---", file=sys.stderr)
        print(block, file=sys.stderr)
        return 1
    print("\n[coverage] OK: 14 篇 §11 统计段与本工具算出的完全一致")

    # ── 口径 ⑨ 的门禁：差距表的状态列必须与主表逐行一致 ────────────────────
    if gap_all:
        for p in gap_all:
            print("[coverage] FAIL: %s:%d %s" % (os.path.basename(DOC), p["line"], p["msg"]),
                  file=sys.stderr)
        print("[coverage] %d 处差距表漂移 ⇒ 判红"
              "（修法：python3 tools/coverage.py --write 让三列由主表派生）"
              % len(gap_all), file=sys.stderr)
        return 1
    print("[coverage] OK: 差距表（%d 行）的状态列与主表逐行一致" % len(gap_rows))
    return 0

if __name__ == "__main__":
    sys.exit(main())
