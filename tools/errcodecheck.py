#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G-2：错误码表格序号对账
#
#  判据：设计篇里**用 Markdown 表格列出的错误码段**，其「码值/序号」必须与
#        `include/XGUI/Core/Status.h` 的**实际宏值**一致；且表格里的序号列
#        本身**连续且无重复**。不一致 ⇒ 判红，并指名"哪个文档、哪张表、哪一行、
#        写的几、实际几"。
#
#  为什么要这条门禁（A-051 F-03 / F-05）：
#    错误码的低 16 位是**插件 ABI**：调用方按文档解码，值错一位就**语义全错
#    而且不报错**。而 `ifacecheck` 的值检查只认 `#define X v` / `X = v`，
#    **看不见 Markdown 表格里的段内序号** ⇒ F-05（结构性漏检）。
#    实测：03 篇的输入段错误码表 7 条里 **5 条**的值与 Status.h 不符，
#    而原文自称"下表与该头逐值一致"——**自称一致恰恰是最危险的形态**。
#
#  表格识别（避免误报）：
#    · 只看**真表格**（表头行 + `|---|` 分隔行 + 表体行）；
#    · 表头里必须有一列标题含「序号」——没有序号列的表（如 04 篇的
#      「失败/错误码/场景」表）**无从对账，跳过**；
#    · 只有当某行的宏名**确实是 Status.h 里的错误码**时才纳入对账
#      （散文里提到的宏、别的篇的宏常量一律不碰）。
#
#  用法：python3 tools/errcodecheck.py
#  退出码：0 = 全部一致；1 = 有不一致（门禁判红）。
# =============================================================================
"""XGUI 门禁 G-2：错误码表格序号对账。"""

from __future__ import annotations

import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STATUS_H = os.path.join(REPO, "include", "XGUI", "Core", "Status.h")
DOCS = os.path.join(REPO, "txt", "XGUI")

#: `#define XG_SEG_INPUT 0x0005`
SEG_RE = re.compile(
    r"^\s*#define\s+(XG_SEG_[A-Z0-9_]+)\s+(0[xX][0-9a-fA-F]+|\d+)", re.M)
#: `#define XG_INPUT_KEY_UNMAPPED  XG_MAKE_STATUS(XG_SEG_INPUT, 6)`
CODE_RE = re.compile(
    r"^\s*#define\s+(XG_[A-Z0-9_]+)\s+XG_MAKE_STATUS\(\s*(XG_SEG_[A-Z0-9_]+)\s*,"
    r"\s*(\d+)\s*\)", re.M)
#: 表行里的宏名（可带反引号）
MACRO_CELL_RE = re.compile(r"`?(XG_[A-Z0-9_]+)`?")
#: Markdown 表头分隔行
SEP_RE = re.compile(r"^\|[\s:\-|]+\|$")


def read_status() -> tuple[dict[str, tuple[str, int]], dict[str, int]]:
    """读 Status.h ⇒ (错误码 → (段名, 段内序号), 段名 → 段号)。"""
    with open(STATUS_H, encoding="utf-8") as f:
        text = f.read()
    segs = {m.group(1): int(m.group(2), 0) for m in SEG_RE.finditer(text)}
    codes: dict[str, tuple[str, int]] = {}
    for m in CODE_RE.finditer(text):
        codes[m.group(1)] = (m.group(2), int(m.group(3)))
    return codes, segs


def split_row(line: str) -> list[str]:
    return [c.strip() for c in line.strip().strip("|").split("|")]


def find_tables(lines: list[str]) -> list[tuple[int, list[str], list[tuple[int, list[str]]]]]:
    """扫出所有 Markdown 表格 ⇒ [(表头行号, 表头单元, [(行号, 单元), …])]。"""
    out = []
    i = 0
    while i < len(lines):
        s = lines[i].strip()
        if (s.startswith("|") and i + 1 < len(lines)
                and SEP_RE.match(lines[i + 1].strip())):
            header = split_row(s)
            body: list[tuple[int, list[str]]] = []
            j = i + 2
            while j < len(lines) and lines[j].strip().startswith("|"):
                body.append((j + 1, split_row(lines[j])))
                j += 1
            out.append((i + 1, header, body))
            i = j
        else:
            i += 1
    return out


def main() -> int:
    codes, _segs = read_status()

    problems: list[str] = []
    checked = 0
    tables_checked = 0

    for name in sorted(os.listdir(DOCS)):
        if not name.endswith(".md"):
            continue
        path = os.path.join(DOCS, name)
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
        for tline, header, body in find_tables(lines):
            # 序号列：表头里第一个含「序号」的列
            num_col = next((k for k, c in enumerate(header) if "序号" in c), None)
            if num_col is None:
                continue                      # 无从对账 ⇒ 跳过
            # 段列：表头里第一个含「段」但不含「序号」的列
            seg_col = next((k for k, c in enumerate(header)
                            if "段" in c and "序号" not in c), None)

            rows: list[tuple[int, str, int]] = []   # (行号, 宏名, 序号)
            seg_rows: list[tuple[int, str, str]] = []
            for rline, cells in body:
                macro = None
                for c in cells:
                    m = MACRO_CELL_RE.search(c)
                    if m and m.group(1) in codes:
                        macro = m.group(1)
                        break
                if macro is None:
                    continue
                if num_col >= len(cells):
                    continue
                mnum = re.match(r"^\s*(\d+)\s*$", cells[num_col])
                if not mnum:
                    continue
                rows.append((rline, macro, int(mnum.group(1))))
                if seg_col is not None and seg_col < len(cells):
                    mseg = MACRO_CELL_RE.search(cells[seg_col])
                    if mseg:
                        seg_rows.append((rline, macro, mseg.group(1)))
            if not rows:
                continue
            tables_checked += 1

            for rline, macro, num in rows:
                checked += 1
                seg, real = codes[macro]
                if num != real:
                    problems.append(
                        "%s:%d  %s：表里写段内序号 **%d**，"
                        "Status.h 实际是 **%d**（%s 段）"
                        % (name, rline, macro, num, real, seg))
            for rline, macro, seg in seg_rows:
                real_seg, _num = codes[macro]
                if seg != real_seg:
                    problems.append(
                        "%s:%d  %s：表里写段 `%s`，Status.h 实际是 `%s`"
                        % (name, rline, macro, seg, real_seg))

            # 序号列本身：连续且无重复
            seen: set[int] = set()
            for rline, macro, num in rows:
                if num in seen:
                    problems.append("%s:%d  %s：段内序号 **%d** 在同一张表里重复"
                                    % (name, rline, macro, num))
                seen.add(num)
            for prev, cur in zip(rows, rows[1:]):
                if cur[2] != prev[2] + 1:
                    problems.append(
                        "%s:%d  %s：段内序号 **%d** 与上一行（%s = %d）不连续"
                        % (name, cur[0], cur[1], cur[2], prev[1], prev[2]))

    if problems:
        print("[errcodecheck] FAIL: %d 处「错误码表格序号」与 Status.h 实际值不符"
              % len(problems), file=sys.stderr)
        for p in problems:
            print("  " + p, file=sys.stderr)
        print("[errcodecheck] 公共头是契约：错的是**设计篇的誊抄**（错误码低 16 位"
              "是插件 ABI，值错一位就语义全错且不报错）。", file=sys.stderr)
        return 1

    print("[errcodecheck] OK: 设计篇错误码表格的段内序号与 Status.h 逐值一致"
          "（对账 %d 条 / 涉及 %d 张表）" % (checked, tables_checked))
    return 0


if __name__ == "__main__":
    sys.exit(main())
