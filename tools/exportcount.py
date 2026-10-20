#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""导出函数数一致性门禁：设计篇声明的「导出函数数」 vs 公共头实际导出数。

**为什么要有这个门禁（A-041）**：设计篇的接口清单里逐头写着「导出函数数」，
但**从来没有任何机器检查**——公共头一追加，数字就静默漂移。
实测两次：05 篇写 `Path 21`（实际 20）、`Brush 9`（实际 10），
都是靠组员**人工提醒**才发现的；而"表里的数量与实际不符"这条早已被记为待办
（23 篇 R003 的遗留项）。

**计数方法必须与 ABI 快照完全一致**，否则会出现"两个门禁各说各话"。
⇒ 本脚本直接 import `tools/abi.py`，复用它的 `strip_comments` 与
`extract_funcs`（配平扫描 extern "C" 块，A-033 同源缺陷的修法），
**不另写一套解析**。

用法：
    python3 tools/exportcount.py            # 检查并打印漂移
    python3 tools/exportcount.py --list     # 附带列出各头实际导出数
退出码：0 = 全部一致；1 = 有漂移（门禁判红）。
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import abi  # noqa: E402  复用 ABI 快照的提取方法（计数口径必须一致）

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")
DOCS = os.path.join(REPO, "txt", "XGUI")

# 表行里出现公共头路径
HEADER_RE = re.compile(r"`((?:include/)?XGUI/[A-Za-z0-9_/]+\.h)`")
# 计数：末列的裸整数，或正文里的「**N 个导出**」
COUNT_BARE_RE = re.compile(r"^(\d+)$")
COUNT_INLINE_RE = re.compile(r"\*\*(\d+)\s*个导出\*\*")


def actual_counts() -> dict:
    """每个公共头的实际导出函数数（口径 = ABI 快照）。"""
    out = {}
    for path in abi.public_headers():
        rel = os.path.relpath(path, INC).replace("\\", "/")
        if rel.startswith("XGUI/Cxx/"):
            continue  # C++ 封装层不在冻结面内
        with open(path, encoding="utf-8") as f:
            raw = f.read()
        clean = abi.strip_comments(raw)
        out[rel] = len(abi.extract_funcs(clean))
    return out


def declared_counts() -> list:
    """设计篇里声明的 (文档, 行号, 头, 声明数)。"""
    out = []
    if not os.path.isdir(DOCS):
        return out
    for name in sorted(os.listdir(DOCS)):
        if not name.endswith(".md"):
            continue
        path = os.path.join(DOCS, name)
        with open(path, encoding="utf-8") as f:
            lines = f.readlines()
        for no, line in enumerate(lines, 1):
            stripped = line.strip()
            # 只看**表行**（散文里提到头名时不应被当成声明）
            if not stripped.startswith("|"):
                continue
            hm = HEADER_RE.search(stripped)
            if not hm:
                continue
            header = hm.group(1)
            if header.startswith("include/"):
                header = header[len("include/"):]
            cells = [c.strip() for c in stripped.strip("|").split("|")]
            count = None
            if cells:
                cm = COUNT_BARE_RE.match(cells[-1])
                if cm:
                    count = int(cm.group(1))
            if count is None:
                im = COUNT_INLINE_RE.search(stripped)
                if im:
                    count = int(im.group(1))
            if count is None:
                continue
            out.append((name, no, header, count))
    return out


def main() -> int:
    argv = sys.argv[1:]
    actual = actual_counts()
    drift = []
    for doc, no, header, count in declared_counts():
        if header not in actual:
            continue  # 不是公共头（如设计篇里的内部头引用）⇒ 跳过
        real = actual[header]
        if real != count:
            drift.append((doc, no, header, count, real))

    if "--list" in argv:
        for header in sorted(actual):
            print("  %-44s %d" % (header, actual[header]))

    if drift:
        print("[exportcount] FAIL: %d 处「导出函数数」与公共头实际不符" % len(drift))
        for doc, no, header, count, real in drift:
            print("  %s:%d  %s  设计篇写 %d，实际 %d" % (doc, no, header, count, real))
        print("[exportcount] 修设计篇的表（公共头是契约，设计篇是誊抄），"
              "或确认公共头是否应撤回追加。")
        return 1
    print("[exportcount] OK: 设计篇声明的导出函数数与公共头实际一致"
          "（%d 个公共头）" % len(actual))
    return 0


if __name__ == "__main__":
    sys.exit(main())
