#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G-码登记：错误码 ⇄ 实现侧登记表 双向对账
#
#  **要补的盲区（本批次最后一类「判据失明」）**：
#    `sigcheck` / `ghostapi` / `exportcount` / `errcodecheck` **全都看不见**
#    「**公共头加了错误码、但实现侧查表没登记**」这一类偏差 ——
#    它们对的是「头 ⇄ 头」「头 ⇄ 函数签名」「设计篇表 ⇄ 头」，
#    **不对「码 → 文本 / 严重级」**。
#    ⇒ 后果实测：`XG_APP_IO_OPEN_FAILED` 与 `XG_DRAW_IMAGE_OFFSET` 一度
#      在公共头存在、却查表落哨兵 `XG_UNKNOWN` ⇒ **宿主拿到该码时打印不出
#      任何有意义的信息**（`XgStatus_Text` 返回字面量 "XG_UNKNOWN"，
#      `XgStatus_Severity` 返回默认 SERIOUS）。
#    ⇒ 此前**只有** Core 组手写的逐码期望表（tests/Unit/Core/TestStatus.cpp）
#      看得见，而那张表**要靠人工同步** ⇒ 仍然是**人眼**。
#
#  **判据**（双向对账）：
#    J1 正向登记：公共头里的**每一个**错误码，都必须在实现侧登记表
#       （`src/Core/Status.cpp` 的 `kStatusTable`）里有**同名条目**（文本 +
#       严重级）⇒ 缺一条 ⇒ 判红并**点名该码**（查表会落哨兵 XG_UNKNOWN）。
#    J2 反向登记：登记表里的每一条，都必须在公共头有对应码 ⇒ 孤儿条目判红
#       （表里有、公共头没有 ⇒ 该条目永远不会被任何码命中 ⇒ 是死登记）。
#    J3 名称一致：登记表的**文本**必须等于「宏名去掉 `XG_` 前缀」——
#       口径取实现侧既有 81 条的现行约定（`XG_APP_IO_OPEN_FAILED` ⇒
#       `"APP_IO_OPEN_FAILED"`）⇒ 文本与宏名对不上 ⇒ 判红并点名两处文本。
#    J4 段内序号唯一：公共头内同一 (段, 段内序号) 不得出现两次
#       （契约：段内序号单调递增、**永不复用**）⇒ 判红并点名双方。
#    J5 登记表自洽：登记表的 (段, 段内序号) 不得重复；严重级必须是合法枚举
#       （XG_SEV_NONE / MILD / SERIOUS / FATAL）。
#    J6 段宏可解析：码引用的段宏必须在公共头里有定义（否则码值不可求值）。
#
#  **严重级不判「对错」**：设计篇未登记 ⇒ 无从判；本门禁只判
#  「**有没有登记**」与「**名称是否一致**」。
#
#  **零副作用**：只读两个源文件，**不构建、不写文件**（比照
#  `tools/partcheck.py` / `tools/implcheck.py` 的形态）。
#
#  用法：python3 tools/coderegcheck.py
#  退出码：0 = 双向对账通过；1 = 判红（门禁失败）。
# =============================================================================
"""XGUI 门禁 G-码登记：错误码 ⇄ 实现侧登记表 双向对账。"""

from __future__ import annotations

import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

#: **契约面**：公共头（错误码的定义处，码值与段内序号的唯一事实源）。
HEADER_REL = "include/XGUI/Core/Status.h"
#: **实现面**：错误码登记表（文本 + 严重级的唯一事实源）。
TABLE_REL = "src/Core/Status.cpp"

HEADER = os.path.join(REPO, HEADER_REL)
TABLE_SRC = os.path.join(REPO, TABLE_REL)

#: `#define XG_SEG_APP 0x0009`
SEG_RE = re.compile(
    r"^[ \t]*#[ \t]*define[ \t]+(XG_SEG_[A-Z0-9_]+)[ \t]+"
    r"(0[xX][0-9a-fA-F]+|\d+)", re.M)
#: `#define XG_APP_IO_OPEN_FAILED XG_MAKE_STATUS(XG_SEG_APP, 1)`
CODE_RE = re.compile(
    r"^[ \t]*#[ \t]*define[ \t]+(XG_[A-Z0-9_]+)[ \t]+"
    r"XG_MAKE_STATUS\(\s*(XG_SEG_[A-Z0-9_]+)\s*,\s*(\d+)\s*\)", re.M)
#: 登记表条目：{ XG_SEG_APP, 1, XG_SEV_SERIOUS, "APP_IO_OPEN_FAILED" },
ENTRY_RE = re.compile(
    r"\{\s*(XG_SEG_[A-Z0-9_]+)\s*,\s*(\d+)\s*,\s*(XG_SEV_[A-Z0-9_]+)\s*,"
    r"\s*\"([^\"]*)\"\s*\}")

#: 登记表的定位标记（实现侧的唯一事实源数组）。
TABLE_MARK = "constexpr StatusEntry kStatusTable[] ="

#: 合法的严重级枚举（**不判严重级是否恰当**，只判它是不是一个合法枚举值）。
VALID_SEVERITIES = ("XG_SEV_NONE", "XG_SEV_MILD", "XG_SEV_SERIOUS", "XG_SEV_FATAL")


class HeaderCode:
    """公共头里的一个错误码。"""

    __slots__ = ("name", "seg", "num", "line")

    def __init__(self, name: str, seg: str, num: int, line: int):
        self.name = name
        self.seg = seg
        self.num = num
        self.line = line

    @property
    def expected_text(self) -> str:
        """按实现侧既有口径推出的应有文本：**宏名去掉 `XG_` 前缀**。"""
        return self.name[3:] if self.name.startswith("XG_") else self.name

    def __repr__(self) -> str:  # pragma: no cover - 调试用
        return "<HeaderCode %s = %s/%d>" % (self.name, self.seg, self.num)


class Entry:
    """实现侧登记表里的一条。"""

    __slots__ = ("seg", "num", "sev", "text", "line")

    def __init__(self, seg: str, num: int, sev: str, text: str, line: int):
        self.seg = seg
        self.num = num
        self.sev = sev
        self.text = text
        self.line = line

    @property
    def key(self) -> tuple[str, int]:
        return (self.seg, self.num)

    def __repr__(self) -> str:  # pragma: no cover - 调试用
        return "<Entry %s/%d %s %r>" % (self.seg, self.num, self.sev, self.text)


def _line_of(text: str, pos: int) -> int:
    """字符偏移 → 行号（1 起）。"""
    return text.count("\n", 0, pos) + 1


def parse_header(path: str) -> tuple[list[HeaderCode], dict[str, int], list[str]]:
    """读公共头 ⇒ (错误码列表, 段宏 → 段号, 解析问题)。"""
    problems: list[str] = []
    with open(path, encoding="utf-8") as f:
        text = f.read()
    segs = {m.group(1): int(m.group(2), 0) for m in SEG_RE.finditer(text)}
    codes: list[HeaderCode] = []
    for m in CODE_RE.finditer(text):
        codes.append(HeaderCode(m.group(1), m.group(2), int(m.group(3)),
                                _line_of(text, m.start())))
    if not codes:
        problems.append("%s 里没有解析到任何错误码（`XG_MAKE_STATUS(段, 序号)` 形态）"
                        % HEADER_REL)
    return codes, segs, problems


def parse_table(path: str) -> tuple[list[Entry], list[str]]:
    """读实现侧登记表 ⇒ (条目列表, 解析问题)。"""
    problems: list[str] = []
    with open(path, encoding="utf-8") as f:
        text = f.read()
    mark = text.find(TABLE_MARK)
    if mark < 0:
        problems.append("%s 里找不到登记表标记 `%s`" % (TABLE_REL, TABLE_MARK))
        return [], problems
    brace = text.find("{", mark)
    end = text.find("};", brace)
    if brace < 0 or end < 0:
        problems.append("%s 里登记表数组的花括号不配平" % TABLE_REL)
        return [], problems
    body = text[brace:end]
    entries: list[Entry] = []
    for m in ENTRY_RE.finditer(body):
        entries.append(Entry(m.group(1), int(m.group(2)), m.group(3), m.group(4),
                            _line_of(text, brace + m.start())))
    if not entries:
        problems.append("%s 的登记表里没有解析到任何条目" % TABLE_REL)
    return entries, problems


def main() -> int:
    problems: list[str] = []

    for path in (HEADER, TABLE_SRC):
        if not os.path.exists(path):
            print("[coderegcheck] FAIL: 找不到 %s" % os.path.relpath(path, REPO),
                  file=sys.stderr)
            return 1

    codes, segs, hdr_problems = parse_header(HEADER)
    entries, tbl_problems = parse_table(TABLE_SRC)
    problems.extend(hdr_problems)
    problems.extend(tbl_problems)

    print("[coderegcheck] 错误码 ⇄ 实现侧登记表 双向对账（G-码登记）")
    print("[coderegcheck] 契约面：%s" % HEADER_REL)
    print("[coderegcheck] 实现面：%s（kStatusTable）" % TABLE_REL)
    print("[coderegcheck] 公共头错误码：%d 条 / 实现侧登记：%d 条"
          % (len(codes), len(entries)))

    # ── J6 段宏可解析 ───────────────────────────────────────────────────────
    for c in codes:
        if c.seg not in segs:
            problems.append(
                "%s:%d  %s：引用了未定义的段宏 `%s` ⇒ 码值不可求值"
                % (HEADER_REL, c.line, c.name, c.seg))

    # ── J4 段内序号唯一（公共头内不得复用） ─────────────────────────────────
    by_key: dict[tuple[str, int], list[HeaderCode]] = {}
    for c in codes:
        by_key.setdefault((c.seg, c.num), []).append(c)
    for key, group in sorted(by_key.items()):
        if len(group) > 1:
            names = "、".join("%s（%s:%d）" % (g.name, HEADER_REL, g.line)
                              for g in group)
            problems.append(
                "段内序号复用：%s 段第 %d 号被 **%d 个码**占用（%s）"
                " ⇒ 契约是「段内序号单调递增、**永不复用**」"
                % (key[0], key[1], len(group), names))

    # ── J5 登记表自洽 ───────────────────────────────────────────────────────
    tbl_by_key: dict[tuple[str, int], list[Entry]] = {}
    for e in entries:
        tbl_by_key.setdefault(e.key, []).append(e)
        if e.sev not in VALID_SEVERITIES:
            problems.append(
                "%s:%d  登记表条目（%s 段 %d 号）的严重级 `%s` 不是合法枚举"
                "（应为 %s 之一）"
                % (TABLE_REL, e.line, e.seg, e.num, e.sev,
                   " / ".join(VALID_SEVERITIES)))
    for key, group in sorted(tbl_by_key.items()):
        if len(group) > 1:
            problems.append(
                "登记表自身不自洽：%s 段第 %d 号登记了 **%d 次**（%s）"
                % (key[0], key[1], len(group),
                   "、".join("%s:%d" % (TABLE_REL, e.line) for e in group)))

    # ── J1 正向：公共头每个码都要在登记表里有同名条目 ───────────────────────
    matched = 0
    for c in codes:
        group = tbl_by_key.get((c.seg, c.num))
        if not group:
            problems.append(
                "**公共头有码、实现侧登记表没有登记**：%s（%s 段第 %d 号，%s:%d）"
                " ⇒ 查表落哨兵文本 \"XG_UNKNOWN\" + 默认严重级 SERIOUS，"
                "宿主打印不出任何有意义的信息"
                % (c.name, c.seg, c.num, HEADER_REL, c.line))
            continue
        matched += 1
        e = group[0]
        # ── J3 名称一致 ─────────────────────────────────────────────────────
        if e.text != c.expected_text:
            problems.append(
                "名称不一致：%s（%s 段第 %d 号）在登记表里的文本是 \"%s\"，"
                "但按口径（宏名去 `XG_` 前缀）应为 \"%s\"（%s:%d）"
                % (c.name, c.seg, c.num, e.text, c.expected_text,
                   TABLE_REL, e.line))
        if e.seg != c.seg:
            problems.append(
                "段不一致：%s 在公共头属 %s 段，登记表却登记在 %s 段（%s:%d）"
                % (c.name, c.seg, e.seg, TABLE_REL, e.line))

    # ── J2 反向：登记表每条都要在公共头有对应码 ─────────────────────────────
    for key, group in sorted(tbl_by_key.items()):
        if key in by_key:
            continue
        e = group[0]
        problems.append(
            "**实现侧登记表有、公共头没有对应码**：%s 段第 %d 号，文本 \"%s\""
            "（%s:%d）⇒ 该条目永远不会被任何码命中（死登记）"
            % (e.seg, e.num, e.text, TABLE_REL, e.line))

    # ── 汇总 ────────────────────────────────────────────────────────────────
    if problems:
        print("[coderegcheck] FAIL: %d 处「公共头 ⇄ 实现侧登记表」不一致"
              % len(problems), file=sys.stderr)
        for p in problems:
            print("  " + p, file=sys.stderr)
        print("[coderegcheck] 公共头加了码、实现侧必须跟上登记（文本 + 严重级）；"
              "漏登记的码在宿主侧只会打印出哨兵 \"XG_UNKNOWN\"。", file=sys.stderr)
        return 1

    print("[coderegcheck] OK: 公共头 %d 个错误码与实现侧登记表 %d 条**双向**对账一致"
          "（逐码对账 %d 条）" % (len(codes), len(entries), matched))
    print("[coderegcheck]   · 公共头每个码都有同名登记条目（文本 + 严重级）")
    print("[coderegcheck]   · 登记表每条都对应公共头里的一个码（无死登记）")
    print("[coderegcheck]   · 登记文本 == 宏名去 `XG_` 前缀；段内序号无复用")
    return 0


if __name__ == "__main__":
    sys.exit(main())
