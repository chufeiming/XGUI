#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G4：结构检查（plancheck）
#
#  检查项：
#    L007  盒式头**字段齐全**（每个源文件的盒式头必须含全部规定字段）
#    L011  盒式头**形状**（`/*=====` 开头、`*====*/` 结尾；`╔═╗` 双线盒亦自洽）
#    L014  include 守卫：形态互斥（#pragma once 与 #ifndef 不并存、也不皆无）、
#          守卫名按路径派生、跨头唯一
#    目录扇出：同目录同类实现文件数超阈告警
#
#  用法：python3 tools/plancheck.py
# =============================================================================
"""XGUI 结构门禁。"""

from __future__ import annotations

import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")
SRC = os.path.join(REPO, "src")
TESTS = os.path.join(REPO, "tests")

# 盒式头必含字段（顺序固定，见 01 篇 §3.1）
BOX_FIELDS = ["文件:", "模块:", "职责:", "版权:", "说明:", "依赖:", "导出:",
              "不变量:", "线程:", "变更:"]

BOX_START = re.compile(r"^/\*=+\s*$", re.M)
BOX_END = re.compile(r"^\s*\*=+\*/\s*$", re.M)
PRAGMA_ONCE = re.compile(r"^\s*#\s*pragma\s+once", re.M)
IFNDEF = re.compile(r"^\s*#\s*ifndef\s+([A-Za-z0-9_]+)", re.M)
DEFINE = re.compile(r"^\s*#\s*define\s+([A-Za-z0-9_]+)\s*$", re.M)

DIR_SOFT = 8
DIR_HARD = 12


def source_files() -> list[str]:
    out = []
    for base in (SRC, TESTS):
        for root, _dirs, files in os.walk(base):
            for fn in files:
                if fn.endswith((".h", ".hpp", ".cpp", ".c")):
                    out.append(os.path.join(root, fn))
    return sorted(out)


def header_files() -> list[str]:
    out = []
    for root, _dirs, files in os.walk(INC):
        for fn in files:
            if fn.endswith((".h", ".hpp")):
                out.append(os.path.join(root, fn))
    return sorted(out)


def check_box(path: str, text: str) -> list[str]:
    rel = os.path.relpath(path, REPO).replace("\\", "/")
    problems = []
    head = text[:4000]
    if not BOX_START.search(head):
        problems.append(f"{rel}: 缺盒式头起始（/*=====）")
        return problems
    if not BOX_END.search(head):
        problems.append(f"{rel}: 缺盒式头结束（*====*/）")
    for field in BOX_FIELDS:
        if field not in head:
            problems.append(f"{rel}: 盒式头缺字段「{field}」")
    return problems


def check_guard(path: str, text: str) -> list[str]:
    rel = os.path.relpath(path, INC).replace("\\", "/")
    problems = []
    has_pragma = bool(PRAGMA_ONCE.search(text))
    m = IFNDEF.search(text)
    if has_pragma and m:
        problems.append(f"{rel}: #pragma once 与 #ifndef 守卫并存（形态互斥）")
    elif not has_pragma and not m:
        problems.append(f"{rel}: 无 include 守卫")
    elif m:
        # 守卫名 = `XGUI_` + **相对 include/XGUI/ 的路径**（分隔符换 `_`、全大写）
        #        + 扩展名大写（`_H` / `_HPP`）。
        #   例：XGUI/Core/Status.h → XGUI_CORE_STATUS_H
        #       XGUI/Cxx/Core.hpp    → XGUI_CXX_CORE_HPP
        #   ⚠ 基准目录是 include/XGUI/（**不是** include/）——否则会算出
        #     `XGUI_XGUI_CORE_STATUS_H` 这种多前缀的错名（本次实测踩中）。
        module_root = os.path.join(INC, "XGUI")
        rel_mod = os.path.relpath(path, module_root).replace("\\", "/")
        stem, ext = os.path.splitext(rel_mod)
        expected = ("XGUI_" + re.sub(r"[^A-Za-z0-9]", "_", stem).upper()
                    + ext.upper().replace(".", "_"))
        if m.group(1) != expected:
            problems.append(f"{rel}: 守卫名 {m.group(1)} 非路径派生（期望 {expected}）")
    return problems


def check_dir_fanout() -> list[str]:
    problems = []
    counts: dict[str, int] = {}
    for path in source_files():
        d = os.path.dirname(path)
        counts[d] = counts.get(d, 0) + 1
    for d, n in sorted(counts.items()):
        if n > DIR_HARD:
            problems.append(f"{os.path.relpath(d, REPO)}: 同类实现 {n} 个 > 硬阈 {DIR_HARD}，"
                            f"必须建聚合子目录")
        elif n > DIR_SOFT:
            problems.append(f"[soft] {os.path.relpath(d, REPO)}: 同类实现 {n} 个 > 软阈 {DIR_SOFT}")
    return problems


def check_guard_uniqueness(headers: list[str]) -> list[str]:
    seen: dict[str, str] = {}
    problems = []
    for path in headers:
        with open(path, encoding="utf-8") as f:
            text = f.read()
        m = IFNDEF.search(text)
        if not m:
            continue
        name = m.group(1)
        if name in seen:
            problems.append(f"{os.path.relpath(path, REPO)}: 守卫名 {name} 与 "
                            f"{os.path.relpath(seen[name], REPO)} 重复")
        else:
            seen[name] = path
    return problems


def main() -> int:
    problems: list[str] = []
    for path in source_files():
        with open(path, encoding="utf-8") as f:
            text = f.read()
        problems += check_box(path, text)

    headers = header_files()
    for path in headers:
        with open(path, encoding="utf-8") as f:
            text = f.read()
        problems += check_guard(path, text)
    problems += check_guard_uniqueness(headers)
    problems += check_dir_fanout()

    hard = [p for p in problems if not p.startswith("[soft]")]
    soft = [p for p in problems if p.startswith("[soft]")]

    for p in soft:
        print(f"[plancheck] {p}")
    if hard:
        print(f"[plancheck] FAIL: {len(hard)} 处结构违规", file=sys.stderr)
        for p in hard:
            print(f"  {p}", file=sys.stderr)
        return 1
    print(f"[plancheck] OK: 结构合规（soft 告警 {len(soft)} 条）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
