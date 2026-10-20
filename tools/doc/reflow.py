#!/usr/bin/env python3
# =============================================================================
#  XGUI — 设计篇章节抽取/移动工具
#
#  用途：把某篇设计文档的一个二级章节（`## N. ...`）**整段抽出来**，
#        或**合并**若干连续章节为一章。
#
#  为什么需要它：设计事实源的章节经常需要"搬家"——一段内容在复核后发现
#  归属错了层/错了篇，搬的时候必须**连标题带正文整段搬**，不能手工复制粘贴
#  （手工搬最容易漏掉章节里的子标题、交叉引用、以及章节间的续接段落）。
#
#  用法：
#     python3 tools/doc/reflow.py extract <文件> <章节号>            # 预览抽取
#     python3 tools/doc/reflow.py extract <文件> <章节号> --out <新文件> --apply
#     python3 tools/doc/reflow.py merge   <文件> <起> <止> --apply   # 合并成起章
#
#  ⚠ 工具只搬文本，**不判断归属对不对**——归属判断是人的事（26 篇 §0.2 的
#     判别流程）。
# =============================================================================
"""XGUI 设计篇章节抽取/合并工具。"""

from __future__ import annotations

import argparse
import os
import re
import sys

H2 = re.compile(r"^## (\d+)\.\s*(.*)$")


def split_sections(text: str) -> tuple[str, list[tuple[int, str, str]]]:
    """返回 (前言, [(章节号, 标题, 正文)])。"""
    lines = text.split("\n")
    idx = [i for i, ln in enumerate(lines) if H2.match(ln)]
    if not idx:
        return text, []
    head = "\n".join(lines[:idx[0]])
    sections: list[tuple[int, str, str]] = []
    for k, start in enumerate(idx):
        end = idx[k + 1] if k + 1 < len(idx) else len(lines)
        m = H2.match(lines[start])
        body = "\n".join(lines[start:end])
        sections.append((int(m.group(1)), m.group(2), body))
    return head, sections


def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI 设计篇章节抽取/合并")
    ap.add_argument("cmd", choices=["extract", "merge"])
    ap.add_argument("path")
    ap.add_argument("nums", nargs="+", type=int)
    ap.add_argument("--out", help="extract 的输出文件")
    ap.add_argument("--apply", action="store_true")
    args = ap.parse_args()

    if not os.path.exists(args.path):
        print(f"[reflow] 文件不存在: {args.path}", file=sys.stderr)
        return 1
    with open(args.path, encoding="utf-8") as f:
        text = f.read()

    head, sections = split_sections(text)
    by_num = {n: (t, b) for n, t, b in sections}

    if args.cmd == "extract":
        target = args.nums[0]
        if target not in by_num:
            print(f"[reflow] 找不到章节 {target}", file=sys.stderr)
            return 1
        title, body = by_num[target]
        print(f"[reflow] 将抽取：## {target}. {title}")
        print(f"[reflow] 长度 {len(body)} 字符")
        if not args.out:
            print("[reflow] 预览模式（加 --out <新文件> --apply 写出）")
            return 0
        if not args.apply:
            print("[reflow] 预览模式（加 --apply 写出）")
            return 0
        with open(args.out, "w", encoding="utf-8", newline="\n") as f:
            f.write(body.lstrip("\n"))
        print(f"[reflow] 已写出 {args.out}")
        return 0

    # merge
    lo, hi = min(args.nums), max(args.nums)
    picked = [s for s in sections if lo <= s[0] <= hi]
    if not picked:
        print(f"[reflow] 找不到章节 {lo}..{hi}", file=sys.stderr)
        return 1
    merged_body = "\n".join(b for _n, _t, b in picked)
    if not args.apply:
        print(f"[reflow] 将合并 {lo}..{hi}（{len(picked)} 章）为 '## {lo}. {picked[0][1]}'")
        print("[reflow] 预览模式（加 --apply 写回）")
        return 0
    new_sections: list[tuple[int, str, str]] = []
    for n, t, b in sections:
        if lo <= n <= hi:
            if n == lo:
                new_sections.append((lo, t, merged_body))
            continue
        new_sections.append((n, t, b))
    out = head + "\n" + "\n".join(b for _n, _t, b in new_sections)
    with open(args.path, "w", encoding="utf-8", newline="\n") as f:
        f.write(out)
    print(f"[reflow] 已合并 {lo}..{hi} 并写回 {args.path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
