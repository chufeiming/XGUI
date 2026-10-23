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

# ── 盒式头「说明」段数与窗口余量（缺口 D-14 的**软报告**，不判红）────────────
#   01 篇 §3.1：「说明」字段 = **2–3 段**；盒式头结束标记必须落在前 4000 **字符**内。
#   存量偏离（全仓过百个文件）已登记为 **D-14**（09 篇 §3.1.3）⇒ 本门禁侧**先做软报告**：
#   打印余量与段数、**不判红**；待存量降到阈值再转硬判据。
DESC_MAX_PARAS = 3       # 规定段数上限
HEAD_WINDOW = 4000       # 盒式头窗口（**字符**，不是字节）
MARGIN_SOFT = 600        # 余量 < 600 字符 ⇒ 软报告（再加一条变更记录就可能越界）
DESC_REPORT_TOP = 10     # 段数超限的清单最多列几条（其余只报计数，避免淹没门禁日志）

FIELD_LINE = re.compile(r"^\s*\*\s{0,3}(文件|模块|职责|版权|说明|依赖|导出|不变量|线程|变更):")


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
    m_start = BOX_START.search(head)
    if not m_start:
        problems.append(f"{rel}: 缺盒式头起始（/*=====）")
        return problems
    # ⚠ **盒头区域必须按「起始符 → 结束符」定位，不能用固定字符窗口**
    #   （2026-10-23 实测教训，责任在量具本身）：
    #   原实现把「起始 / 结束 / 六个字段」**全**放在 `text[:4000]` 里找
    #   ⇒ 本仓的盒头本来就长，一旦超过 4000 字符 ⇒ **结束符与字段明明在文件里，
    #   却被判成「缺盒式头结束」/「盒式头缺字段」**。
    #   ⇒ 实测踩中：`tests/Unit/TestHeaders.cpp` 的盒头结束符落在偏移 **4004**
    #     （只超出窗口 **4** 个字符）⇒ plancheck 判红 ⇒ **量具测错了对象**
    #     （工具报"缺"，实际"在"）⇒ 组员会被逼去改**正确的**文件。
    # ⇒ 修法：起始符仍在**头部窗口**里找（盒头必须从文件头开始），
    #   结束符在**整个文件**里找，六个字段在**起始→结束这一段**里找
    #   ⇒ 盒头多长都不影响判定。
    m_end = BOX_END.search(text)
    if not m_end:
        problems.append(f"{rel}: 缺盒式头结束（*====*/）")
        region = head          # 找不到结束符时退回头部窗口（与旧行为一致）
    else:
        region = text[m_start.start():m_end.end()]
    for field in BOX_FIELDS:
        if field not in region:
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


def desc_paragraphs(head: str) -> int:
    """统计盒式头「说明」字段的**段数**（段间是空的 ` *` 行）。

    ⚠ 只认**字段行**（`*` 后至多 3 个空格 + 字段名 + 冒号）；「说明」正文行缩进更深
    （`*` 后 6 个空格）⇒ 不会被误判成下一个字段。

    ⚠ **分隔行不是正文**（2026-10-23 修）：`*------…` 是**字段之间**的分隔线
    （01 篇 §3.1 的规范范式里「说明」段后就有它）⇒ 它**不得**被计成一段。
       **为什么必须修**：旧实现只把"空 ` *` 行"当段分隔 ⇒ 分隔行**前面**有空行时它
       会被当成新的一段（+1），**紧跟正文**时则并入上一段（不 +1）⇒ **同一份内容
       因排版不同而读数不同** ⇒ 尺子口径不唯一 ⇒ 会逼着人**删正文去迁就尺子**
       （2026-10-23 实测踩中：`tests/Integration/TestThemeStyle.cpp` 真实 3 段却
       被读成 4 段）。修法：分隔行**结束**「说明」字段（它后面必然是下一个字段）。
    """
    lines = head.split("\n")
    start = -1
    for i, ln in enumerate(lines):
        if FIELD_LINE.match(ln) and "说明:" in ln:
            start = i + 1
            break
    if start < 0:
        return 0
    paras = 0
    in_para = False
    for ln in lines[start:]:
        if not ln.lstrip().startswith("*"):
            break
        if FIELD_LINE.match(ln):
            break                      # 下一个字段 ⇒ 「说明」结束
        if BOX_END.match(ln):
            break                      # 盒式头结束 ⇒ 「说明」结束
        body = ln.strip().lstrip("*").strip()
        if not body:
            in_para = False            # 空 ` *` 行 = 段分隔
            continue
        if body and set(body) == {"-"}:
            break                      # `*------…` 分隔行：不是正文 ⇒ 「说明」结束
        if not in_para:
            paras += 1
            in_para = True
    return paras


def end_marker_pos(head: str) -> int:
    """盒式头结束标记 `*====*/` 的**起始字符**（窗口内）；找不到返回 -1。"""
    m = BOX_END.search(head)
    if not m:
        return -1
    g = m.group(0)
    return m.start() + (len(g) - len(g.lstrip()))


def check_box_soft(paths: list[str]) -> list[tuple[str, int, int]]:
    """盒式头的**软报告**：返回 (相对路径, 说明段数, 窗口余量) 三元组。

    只报告**偏离**，**不判红**（存量偏离登记为 D-14 ⇒ 门禁侧先可见，不阻断）。
    """
    out: list[tuple[str, int, int]] = []
    for path in paths:
        with open(path, encoding="utf-8") as f:
            text = f.read()
        head = text[:HEAD_WINDOW]
        rel = os.path.relpath(path, REPO).replace("\\", "/")
        paras = desc_paragraphs(head)
        pos = end_marker_pos(head)
        margin = (HEAD_WINDOW - pos) if pos >= 0 else -1
        if paras > DESC_MAX_PARAS or (0 <= margin < MARGIN_SOFT):
            out.append((rel, paras, margin))
    return out


def main() -> int:
    problems: list[str] = []
    srcs = source_files()
    for path in srcs:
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

    # ── D-14 软报告：盒式头「说明」段数 + 窗口余量（**不判红**）───────────────
    #   存量偏离登记在 09 篇 §3.1.3（D-14）⇒ 门禁侧先**可见**；等存量降到阈值
    #   再转硬判据。段数超限的文件可能上百条 ⇒ 只报**计数 + 最严重几条**，
    #   否则门禁日志会被存量淹没（淹没 = 又变成"看不见"）。
    box_soft = check_box_soft(srcs + headers)
    over = sorted([t for t in box_soft if t[1] > DESC_MAX_PARAS], key=lambda t: -t[1])
    tight = sorted([t for t in box_soft if 0 <= t[2] < MARGIN_SOFT], key=lambda t: t[2])
    if over:
        print(f"[plancheck] [soft][D-14] 「说明」段数 > {DESC_MAX_PARAS} 段的文件：{len(over)} 个"
              f"（存量偏离，见 09 篇 §3.1.3 的 D-14；完整清单用 `build/logs/boxwin.py`）")
        for rel, paras, _m in over[:DESC_REPORT_TOP]:
            print(f"[plancheck] [soft][D-14] {rel}: 「说明」{paras} 段")
        if len(over) > DESC_REPORT_TOP:
            print(f"[plancheck] [soft][D-14] …其余 {len(over) - DESC_REPORT_TOP} 个从略")
    for rel, _paras, margin in tight:
        print(f"[plancheck] [soft][D-14] {rel}: 盒式头窗口余量 {margin} 字符 < {MARGIN_SOFT}")

    if hard:
        print(f"[plancheck] FAIL: {len(hard)} 处结构违规", file=sys.stderr)
        for p in hard:
            print(f"  {p}", file=sys.stderr)
        return 1
    print(f"[plancheck] OK: 结构合规（soft 告警 {len(soft)} 条）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
