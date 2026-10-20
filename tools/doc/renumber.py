#!/usr/bin/env python3
# =============================================================================
#  XGUI — 设计篇章节重编号工具
#
#  用途：把某篇设计文档的二级章节号（`## N. ...`）归一为**连续且从 0 或 1 起**，
#        并同步修正文中对二级章节号的交叉引用（`§N`、`§N.M`）。
#
#  为什么需要它：设计篇之间**互相引用章节号**（"见 08 篇 §5"）。插入或删除
#  一个章节后，所有后续章节号都要顺延，而**文中引用也要跟着改**——手工做
# 必然漏（漏掉的引用会静默指向错误的章节，是最难发现的一类文档缺陷）。
#
#  用法：
#     python3 tools/doc/renumber.py <文件>            # 预览（不改）
#     python3 tools/doc/renumber.py <文件> --apply    # 执行
#
#  ⚠ 工具本身**不改语义**：它只搬数字。搬完请人读一遍——
#     "§5 的内容还在 §5 吗"只有人能判断。
# =============================================================================
"""XGUI 设计篇章节重编号工具。"""

from __future__ import annotations

import argparse
import os
import re
import sys

H2 = re.compile(r"^(## )(\d+)(\.\s*)(.*)$")
REF = re.compile(r"§(\d+)(?!\.)")   # 只匹配二级章节引用（`§N`），不动 `§N.M`


def renumber(text: str) -> tuple[str, list[str]]:
    """返回 (新文本, 变更说明列表)。"""
    lines = text.split("\n")
    h2_idx = [i for i, ln in enumerate(lines) if H2.match(ln)]

    # 旧号 → 新号（保持相对顺序，连续）
    old_nums = [int(H2.match(lines[i]).group(2)) for i in h2_idx]
    start = min(old_nums) if old_nums else 0
    mapping: dict[int, int] = {}
    for k, old in enumerate(old_nums):
        mapping[old] = start + k

    notes: list[str] = []
    if list(mapping.keys()) != list(mapping.values()):
        notes.append(f"章节号重排：{old_nums} → {[mapping[o] for o in old_nums]}")

    for i in h2_idx:
        m = H2.match(lines[i])
        newnum = mapping[int(m.group(2))]
        lines[i] = f"{m.group(1)}{newnum}{m.group(3)}{m.group(4)}"

    out = "\n".join(lines)

    # 同步修正正文中的二级章节引用
    def fix_ref(m: re.Match) -> str:
        old = int(m.group(1))
        if old in mapping and mapping[old] != old:
            return f"§{mapping[old]}"
        return m.group(0)

    new_out = REF.sub(fix_ref, out)
    if new_out != out:
        notes.append("已同步正文中的二级章节引用（§N）")
    return new_out, notes


def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI 设计篇章节重编号")
    ap.add_argument("path", help="设计篇路径")
    ap.add_argument("--apply", action="store_true", help="实际写回（默认只预览）")
    args = ap.parse_args()

    if not os.path.exists(args.path):
        print(f"[renumber] 文件不存在: {args.path}", file=sys.stderr)
        return 1
    with open(args.path, encoding="utf-8") as f:
        text = f.read()

    new_text, notes = renumber(text)
    if not notes:
        print("[renumber] 无需改动（章节号已连续）")
        return 0
    for n in notes:
        print(f"[renumber] {n}")
    if not args.apply:
        print("[renumber] 预览模式（加 --apply 写回）")
        return 0
    with open(args.path, "w", encoding="utf-8", newline="\n") as f:
        f.write(new_text)
    print(f"[renumber] 已写回 {args.path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
