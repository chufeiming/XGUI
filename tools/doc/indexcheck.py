#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁：设计篇结构一致性
#
#  四条判据：
#
#  **A. 文档索引一致**：00 篇《总纲与架构设计》末尾的"文档索引"表列出的每个
#     篇号/文件名，必须与 `txt/XGUI/` 下**实际存在**的文件一一对应。
#     索引缺项 ⇒ 有设计事实源没被登记；索引多项 ⇒ 文件被删了但索引还在。
#
#  **B. 章节号连续**：每篇的二级标题（`## N. ...`）的 N 必须从 0 或 1 起
#     **连续递增且不重复**。子章节（`### N.M`）的 N 必须落在某个存在的
#     二级章节内。
#
#  **C. 子章节号 vs 父章节号**：子章节（`### N.M ...`）的**编号前缀 N 必须
#     等于它所挂的那个二级章节的号**（`## N.` 之下只能有 `### N.x`）。
#     ⇒ 抓的是"**编号错位**"：`## 4.` 之下出现 `### 5.1`（子章节号比父章节
#     号大 1），或 `## 14.` 之下整段挂着 `### 13.1`（沿用旧号的存量）。
#
#     ⚠ **B 抓不到这一类**：B 只问"父章节 N **存在**吗"，不问"**是不是这个**
#     父章节"——文档里只要**别处**存在 `## 5.`，`## 4.` 底下的 `### 5.1`
#     照样通过 B。⇒ B 与 C 是两条独立判据，缺 C 则这一类偏差**全绿**。
#
#  **D. 编号标题不得为空**：带编号的标题（`## N.` / `### N.M`）其**标题文字**
#     不得为空（不得只剩一个编号）。
#     ⇒ 抓的是"**标题被截断**"：A/B/C 三条**全部只问编号、不问标题文字**
#     ⇒ 一条编号正确但标题为空的标题行可以**全绿**穿过本门禁。
#     ⚠ **这不是假想**：2026-10-22 实测——本仓的附录小节重挂编号时，脚本把
#     `### 13.1 路径` 改写成了 `### 14.1 `（标题被吞）⇒ **21 个章节标题全部
#     消失**，而 A/B/C **一条都没红**（C 只比编号前缀，编号是对的）。
#     ⇒ 缺 D 则"标题被吞"这一类**内容丢失**完全无机器防线。
#
#  **为什么必须有**：本仓的"设计事实源"有 27 篇，交叉引用极密。改一次章节号
#  就要同步所有引用——手工做必然漏（本次实测：26 篇重排后残留了 4 个重复
#  章节号与 3 个失效的旧章节，**没有任何工具报过**；同一篇里还出现过
#  `## 14.` 之下挂着 `### 13.1` 的**编号错位**——B 同样抓不到；以及
#  `### 14.1 ` 这种**标题被吞**的 21 处——A/B/C 同样抓不到）。
#
#  用法：python3 tools/doc/indexcheck.py
# =============================================================================
"""XGUI 设计篇结构一致性门禁。"""

from __future__ import annotations

import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DOCS = os.path.join(REPO, "txt", "XGUI")
MASTER = "00_总纲与架构设计.md"

H2 = re.compile(r"^## (\d+)\.\s*(.*)$")
# 子章节号是**点分数字路径**（`### 3.2`；全仓另有 1 处 `### 3.2.1`）。
# ⇒ 捕获**完整**编号串，判定用它的**第一段**（= 所属章节号）。
H3 = re.compile(r"^### (\d+(?:\.\d+)+)\s*(.*)$")
INDEX_ROW = re.compile(r"^\|\s*(\d{2})\s*\|")


def main() -> int:
    problems: list[str] = []

    if not os.path.isdir(DOCS):
        print("[indexcheck] SKIPPED: txt/XGUI 不存在")
        return 0

    files = sorted(f for f in os.listdir(DOCS) if f.endswith(".md"))
    fileset = set(files)

    # ── A. 索引一致性 ──
    master_path = os.path.join(DOCS, MASTER)
    if os.path.exists(master_path):
        with open(master_path, encoding="utf-8") as f:
            master = f.read()
        # 只取"文档索引"那张表（在"## 7. 文档索引"之后）
        idx_section = master.split("## 7. 文档索引", 1)
        if len(idx_section) == 2:
            table = idx_section[1]
            listed: set[str] = set()
            for row in table.splitlines():
                m = INDEX_ROW.match(row)
                if not m:
                    continue
                cells = [c.strip() for c in row.strip().strip("|").split("|")]
                if len(cells) < 2:
                    continue
                # 索引表第二列是**标题**（不带 .md），按**篇号前缀**匹配文件
                num = cells[0]
                hit = [fn for fn in files if fn.startswith(num + "_")]
                if len(hit) == 1:
                    listed.add(hit[0])
                elif len(hit) > 1:
                    problems.append(f"索引篇号 {num} 匹配到多个文件：{hit}")
                else:
                    problems.append(
                        f"索引列出的篇号 {num}（{cells[1]}）在 txt/XGUI/ 下无对应文件")
            for name in sorted(fileset - listed - {MASTER}):
                problems.append(f"`{name}` 未被 00 篇的文档索引登记")
        else:
            problems.append("00 篇找不到「## 7. 文档索引」章节")

    # ── B. 章节号连续性 ──
    for name in files:
        path = os.path.join(DOCS, name)
        with open(path, encoding="utf-8") as f:
            lines = f.read().split("\n")
        h2nums: list[int] = []
        for ln in lines:
            m = H2.match(ln)
            if m:
                h2nums.append(int(m.group(1)))
        seen: set[int] = set()
        dup = sorted({n for n in h2nums if n in seen or seen.add(n)})  # type: ignore[func-returns-value]
        if dup:
            problems.append(f"{name}: 二级章节号重复：{dup}")
        if h2nums:
            # 允许从 0 或 1 起，但必须连续
            start = min(h2nums)
            expect = list(range(start, start + len(h2nums)))
            if h2nums != expect:
                problems.append(
                    f"{name}: 二级章节号不连续（实际 {h2nums[:6]}…，期望 {expect[:6]}…）")
        # 子章节必须落在某个存在的二级章节内（B），且**编号前缀必须与它所挂的
        # 那个父章节一致**（C）。
        #   ⚠ B 与 C 是两条独立判据：B 只问"父章节 N **存在**吗"，不问"**是不是
        #     这个**父章节"——文档里只要别处存在 `## 5.`，`## 4.` 底下的
        #     `### 5.1` 照样通过 B。⇒ 缺 C 则"编号错位"这一类偏差全绿。
        h2set = set(h2nums)
        cur_h2: int | None = None
        for lineno, ln in enumerate(lines, 1):
            m2 = H2.match(ln)
            if m2:
                cur_h2 = int(m2.group(1))
                # ── D. 编号标题不得为空 ──
                if not m2.group(2).strip():
                    problems.append(f"{name}:{lineno}: 二级章节 `## {cur_h2}.` 的标题为空"
                                    f"（只剩编号，标题文字被截断）")
                continue
            m = H3.match(ln)
            if not m:
                continue
            number = m.group(1)                 # 形如 "3.2" / "3.2.1"
            title = m.group(2)
            # ── D. 编号标题不得为空 ──
            #   ⚠ A/B/C 三条**只问编号、不问标题文字** ⇒ 一条"编号正确但标题为空"
            #     的标题行可以全绿穿过本门禁（2026-10-22 实测：附录小节重挂编号
            #     时标题被吞，21 处全绿通过）。
            if not title.strip():
                problems.append(f"{name}:{lineno}: 子章节 `### {number}` 的标题为空"
                                f"（只剩编号，标题文字被截断）")
            prefix = int(number.split(".")[0])  # 编号路径的第一段 = 所属章节号
            if prefix not in h2set:
                problems.append(f"{name}:{lineno}: 子章节 `### {number}` "
                                f"的父章节 {prefix} 不存在")
            if cur_h2 is None:
                problems.append(f"{name}:{lineno}: 子章节 `### {number}` "
                                f"出现在任何二级章节之前")
            elif prefix != cur_h2:
                problems.append(
                    f"{name}:{lineno}: 子章节 `### {number}` 的编号前缀 {prefix} "
                    f"与父章节 `## {cur_h2}.` 不符"
                    f"（子章节号必须挂在**同号**父章节下）")

    if problems:
        print(f"[indexcheck] FAIL: {len(problems)} 处结构不一致", file=sys.stderr)
        for p in problems:
            print(f"  {p}", file=sys.stderr)
        return 1
    print(f"[indexcheck] OK: {len(files)} 篇设计篇的索引与章节号均自洽")
    return 0


if __name__ == "__main__":
    sys.exit(main())
