#!/usr/bin/env python3
# =============================================================================
#  XGUI — 工具：文档数字陈旧度审计（stalenum）
#
#  为什么要有这个工具：本仓有一条硬教训 —— **会过期的数字写进文档＝自造缺陷**
#  （断言数 / 套件数 / 符号数 / 条目数）⇒ 一律改成"以实测为准"＋给出复算命令。
#  而 README.md 与设计篇里**仍有**具体数字（如「991 套件 / 62764 断言」
#  「ABI 快照 2645 条」「ctest 43 项」「门禁 23 项」）⇒ **文档正在腐化**，
#  而**没有任何机器会喊疼**（这正是"全绿没有信息量"的另一种形态）。
#
#  本工具**只报告、不改文档**（改文档是负责人的活）：
#    · **能复算的数字**（套件/断言/ABI 条目/ABI 版本/ctest 条目/门禁编排项数/
#      公共头数/自检项数）⇒ 与实测**不一致**时**点名**（文件 + 行 + 旧值 +
#      实测值 + 复算命令）；
#    · **不能复算的数字**（设计意图 / 目标值 / 举例 / 历史轮次读数）⇒ **不判红**，
#      但列进"疑似陈旧"清单让人看。
#
#  判定分两档（红 / 疑似），红档的判据是**显式**的、可复算的：
#    ① 行的**显式作废标记**（已作废 / 不得再引用 / 此前 / 当时 …）⇒ 疑似；
#    ② 行内带**日期**（该读数是那一天测的）⇒ 疑似；
#    ③ 行内带**当前口径标记**（当前 / 现有 / 目前 / 最新 / 口径 …）⇒ **判红**；
#    ④ README.md / AGENTS.md（对外事实文件）⇒ 所在**条目块**没有日期 ⇒ 判红；
#    ⑤ 台账篇 / 冻结计划篇（**历史记录，改它等于篡改决策链**）⇒ 疑似；
#    ⑥ 其余设计篇 ⇒ 无当前口径标记时**疑似**（口径不明 ⇒ 不猜）。
#
#  用法：
#     python3 tools/stalenum.py               # 打印完整审计报告（退出码 0）
#     python3 tools/stalenum.py --check       # 判红模式（有"当前口径不一致"⇒ 退出码 1）
#     python3 tools/stalenum.py --scan FILE   # 只扫指定文件（自检用）
#     python3 tools/stalenum.py --json        # 机器可读输出
#
#  退出码：0 = 无判红项；1 = 有判红项（--check）；2 = 用法错误
#
#  ── 盒式头 ────────────────────────────────────────────────────────────────
#  文件:   stalenum.py
#  模块:   tools（门禁与度量） / stalenum（文档数字陈旧度审计）
#  职责:   审计文档里的计数型数字，与实测值对账并分级报告（只报告，不改文档）
#  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
#  说明:
#      **"一个数字对不上"与"这个数字是当前口径"是两件事**：前者可机器判定，
#      后者要靠上下文。本工具因此把结论**分两档**：能证明是"当前口径"的
#      不一致才**判红**，其余一律进"疑似陈旧"清单（让人看，不让人被红淹没）。
#
#      **匹配"任一实测口径"即通过**：文档里的"N 套件"可能指行为组、契约组、
#      合并二进制或全量 ⇒ 工具把各口径的实测值都列出来，命中任一即视为
#      一致（避免把"口径不同"误判成"数字过期"）。
#
#      **工具不改文档**：它是尺子，不是笔。改文档是负责人的活（本工具负责把
#      该改的地方**逐条点名**出来）。
#  依赖:   标准库；只读仓库文件；实测值来自构建树（ctest / 测试二进制）、
#          tools/abi.py、tools/gates.py、tools/selftest.py
#  导出:   main（命令行入口）；audit（审计本体，供自检调用）
#  不变量: 不写任何被审计的文件；每条判红项都必须附"旧值 + 实测值 + 复算命令"
#  线程:   单线程（只读文件 + 跑测试二进制）
#  变更:
#      2026-10-23  rev1  初版（组员·门禁与度量组：文档数字陈旧度审计）
#      2026-10-24  rev2  修死代码：abi_version 改在 int() 之前解析 ⇒ 版本号陈旧
#                   不再"结构性不可见"（判据变严；未放宽任何既有判据）
#      2026-10-24  rev3  修平台依赖缺陷（组员 W-P9 自曝 ⇒ 负责人修）：历史策略表
#                   改用 POSIX 相对路径 ＋ `classify()` 在**比较点**归一化 ⇒
#                   Windows 上「台账/冻结计划只进疑似」不再恒不命中
#                   （判定语义一字未改；只把路径形态归一）
# =============================================================================
"""XGUI 文档数字陈旧度审计：把"会过期的数字"变成可复算的对账清单。"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(REPO, "tools")
sys.path.insert(0, TOOLS)

#: 默认扫描对象（可配置）：对外事实文件 + 设计事实源。
DEFAULT_FILES = ("README.md", "AGENTS.md")
DEFAULT_DIRS = (os.path.join("txt", "XGUI"),)

#: **历史记录**策略文件：台账 = 决策链（改它等于篡改决策链）；冻结计划 = 阶段快照。
#: ⇒ 这两篇里的计数**只报告不判红**。
#: ⚠ **必须写成 POSIX 形态的相对路径**（**不可**用 `os.path.join` 构造）：
#:   `audit()` 把 `rel` 归一成正斜杠 ⇒ 若本表用平台分隔符构造，则 Windows 上
#:   得到 `txt\XGUI\…` ⇒ 与归一化后的 `rel` **永不相等** ⇒ 「台账/冻结计划只进
#:   疑似」这条策略**恒不命中**（历史读数被当成当前口径判红）。
HISTORICAL_FILES = (
    "txt/XGUI/23_审计迭代台账.md",
    "txt/XGUI/18_接口先行与头文件冻结计划.md",
)

#: **对外事实文件**：其计数默认按"当前口径"对待（无日期块 ⇒ 判红）。
LIVE_FILES = ("README.md", "AGENTS.md")

#: 行内"显式作废"标记（该读数已被声明作废 ⇒ 疑似，不判红）。
VOID_MARKERS = ("已作废", "作废", "不得再引用", "不得引用", "不再代表",
                "历史读数", "已过时", "此前", "当时", "原为", "旧读数",
                "旧基线", "过时")
#: 行内"当前口径"标记（该读数声称是现状 ⇒ 不一致即判红）。
#: ⚠ **只收"自称现状"的词**：像"口径"这种词会出现在"门禁口径""统计口径"里
#:   （**描述**口径，不是**声称**当前）⇒ 收进来会把台账的历史行误判成红。
CURRENCY_MARKERS = ("当前", "现有", "目前", "最新", "现在", "截至", "现状",
                     "入库")
#: 日期（该读数是那一天测的 ⇒ 疑似，不判红）。
DATE_RE = re.compile(r"\d{4}-\d{2}-\d{2}")
#: **性能基准语境**：行内出现这些词 ⇒ 该行的"套件/断言"指的是**基准套件**，
#: 不是测试套件 ⇒ 与测试套件实测值对账必然对不上 ⇒ 不判红（只报告）。
BENCH_MARKERS = ("基准", "性能", "bench", "Bench", "BENCH", "ops/s", "吞吐")
#: 计数型数字的**最小合理值**：单个用例的断言增量（"+9 断言"）不是"总套件数"
#: ⇒ 小于该阈值的数字不作计数声明处理（避免把增量/失败数当成总量）。
MIN_COUNT = 10

#: 计数型数字的**形态**。每条 = (类别, 正则)。正则捕获组 1 = 数字。
#: ⚠ 类别名即"实测口径"的名字；一个数字命中任一实测口径即视为一致。
CLAIM_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("suites", re.compile(r"(\d[\d,]*)\s*(?:个)?\s*套件")),
    ("suites", re.compile(r"套件\s*(?:数)?\s*[:：]?\s*(\d[\d,]*)")),
    ("assertions", re.compile(r"(\d[\d,]*)\s*(?:条)?\s*断言")),
    ("assertions", re.compile(r"断言\s*(?:数)?\s*[:：]?\s*(\d[\d,]*)")),
    ("abi_entries", re.compile(r"ABI\s*快照\s*(\d[\d,]*)\s*条")),
    ("abi_entries", re.compile(r"ABI\s*(\d[\d,]*)\s*条")),
    ("abi_version", re.compile(r"ABI\s*版本\s*(\d+\.\d+\.\d+)")),
    ("ctest_items", re.compile(r"ctest\s*(?:-N\s*)?(\d[\d,]*)\s*(?:项|个|条目)")),
    ("ctest_items", re.compile(r"(?:当前)?条目数(?:目)?\s*(?:为|是|＝|=)\s*(\d[\d,]*)")),
    ("ctest_items", re.compile(r"(\d[\d,]*)\s*项\s*ctest")),
    ("gate_items", re.compile(r"门禁(?:类)?\s*(?:编排)?\s*(?:的)?\s*(\d[\d,]*)\s*(?:项|个|条目)")),
    ("gate_items", re.compile(r"(\d[\d,]*)\s*项(?:静态)?门禁")),
    ("gate_items", re.compile(r"(\d[\d,]*)\s*个\s*门禁类(?:条目|项)")),
    ("gate_items", re.compile(r"编排\s*(?:了)?\s*(\d[\d,]*)\s*项")),
    ("public_headers", re.compile(r"公共头\s*(\d[\d,]*)\s*个")),
    ("public_headers", re.compile(r"(\d[\d,]*)\s*个\s*(?:C\s*头|公共头)")),
    ("selftest_items", re.compile(r"(\d[\d,]*)\s*项\s*/\s*0\s*失败")),
)

#: 类别 → 实测值提供者（返回 (口径标签, 值) 列表 + 复算命令）。
#: ⚠ 复算命令必须**能被人原样敲一遍复现**（本仓度量纪律）。
def _run(cmd: list[str], cwd: str | None = None) -> tuple[int, str]:
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True,
                           errors="replace", timeout=900)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return 127, str(exc)
    return p.returncode, (p.stdout or "") + (p.stderr or "")


def measure_test_binaries(build_dir: str) -> tuple[dict[str, list[tuple[str, int]]],
                                                    str, bool]:
    """跑四个测试二进制，读末行的套件数与断言数。

    返回 (类别 → [(口径标签, 值)], 复算命令, 是否全部跑绿)。
    ⚠ 跑不绿 ⇒ 读数**不可信** ⇒ 调用方须把相关结论降级为"疑似"。
    """
    out: dict[str, list[tuple[str, int]]] = {"suites": [], "assertions": []}
    cmds = []
    all_green = True
    for group, binary in (("行为组", "xgui_unit_tests"),
                          ("契约组", "xgui_contract_tests"),
                          ("集成组", "xgui_integration_tests"),
                          ("合并", "xgui_tests")):
        exe = os.path.join(build_dir, "tests", binary)
        work = os.path.join(build_dir, "tests", "run_%s" % group)
        if not os.path.isfile(exe):
            continue
        cwd = work if os.path.isdir(work) else os.path.dirname(exe)
        rc, text = _run([exe], cwd=cwd)
        cmds.append("(cd %s && %s)" % (os.path.relpath(cwd, REPO), binary))
        if rc != 0:
            all_green = False
        suites = re.search(r"suites passed\s*:\s*(\d+)", text)
        asserts = re.search(r"assertions\s*:\s*(\d+)", text)
        if suites:
            out["suites"].append(("%s(%s)" % (group, binary), int(suites.group(1))))
        if asserts:
            out["assertions"].append(("%s(%s)" % (group, binary), int(asserts.group(1))))
    return out, "; ".join(cmds), all_green


def measure_ctest_items(build_dir: str) -> tuple[list[tuple[str, int]], str]:
    """`ctest -N` 的条目总数。"""
    rc, text = _run(["ctest", "--test-dir", build_dir, "-N"])
    if rc != 0:
        return [], "ctest --test-dir %s -N（失败：%s）" % (
            os.path.relpath(build_dir, REPO), text.strip().splitlines()[-1:] or "?")
    m = re.search(r"Total Tests:\s*(\d+)", text)
    if not m:
        return [], "ctest --test-dir %s -N（未读到 Total Tests）" % build_dir
    return [("ctest 条目总数", int(m.group(1)))], \
        "ctest --test-dir %s -N" % os.path.relpath(build_dir, REPO)


def measure_gate_items() -> tuple[list[tuple[str, int]], str]:
    """`tools/gates.py` 的编排条目数。"""
    try:
        import gates  # noqa: E402
        n = len(gates.GATES)
    except Exception as exc:  # noqa: BLE001
        return [], "python3 tools/gates.py（读取失败：%s）" % exc
    return [("门禁编排条目", n)], "python3 tools/gates.py（自报「编排条目：N 项」）"


def measure_selftest_items() -> tuple[list[tuple[str, int]], str]:
    """`tools/selftest.py` 的自检项数（负例 + 干净副本 + 专项 + 回归断言）。"""
    try:
        import selftest  # noqa: E402
        n = (len(selftest.CASES) * 2 + len(selftest.QUIET_CASES)
             + len(selftest.REGRESSIONS))
    except Exception as exc:  # noqa: BLE001
        return [], "python3 tools/selftest.py（读取失败：%s）" % exc
    return [("自检项数", n)], \
        "python3 -c \"import sys;sys.path.insert(0,'tools');import selftest;" \
        "print(len(selftest.CASES)*2+len(selftest.QUIET_CASES)+len(selftest.REGRESSIONS))\""


def measure_abi() -> tuple[dict[str, list[tuple[str, int]]], str]:
    """ABI 快照条目数与 ABI 版本号（口径同 `tools/abi.py`）。"""
    out: dict[str, list[tuple[str, int]]] = {"abi_entries": [], "abi_version": []}
    try:
        import abi  # noqa: E402
        entries = len(abi.build_snapshot())
        major, minor, patch = abi.read_version()
    except Exception as exc:  # noqa: BLE001
        return out, "python3 tools/abi.py --check（读取失败：%s）" % exc
    out["abi_entries"].append(("ABI 快照条目", entries))
    out["abi_version"].append(("ABI 版本", major * 10000 + minor * 100 + patch))
    return out, "python3 tools/abi.py --check"


def measure_public_headers() -> tuple[list[tuple[str, int]], str]:
    """公共头计数（C 头 / C++ 封装头 / 合计）。"""
    inc = os.path.join(REPO, "include")
    c_headers = 0
    cpp_headers = 0
    for root, _dirs, files in os.walk(inc):
        for fn in files:
            if fn.endswith(".hpp"):
                cpp_headers += 1
            elif fn.endswith(".h"):
                c_headers += 1
    return ([("C 公共头", c_headers), ("C++ 封装头", cpp_headers),
             ("公共头合计", c_headers + cpp_headers)],
            "python3 -c \"import os;print(sum(1 for r,d,f in os.walk('include') "
            "for x in f if x.endswith('.h')))\"")


def collect_measurements(build_dir: str) -> tuple[dict[str, list[tuple[str, int]]],
                                                 dict[str, str], dict[str, bool]]:
    """采集全部实测值。返回 (类别 → [(口径,值)], 类别 → 复算命令, 类别 → 可信)。"""
    values: dict[str, list[tuple[str, int]]] = {}
    commands: dict[str, str] = {}
    trusted: dict[str, bool] = {}

    test_vals, test_cmd, green = measure_test_binaries(build_dir)
    for kind, items in test_vals.items():
        values.setdefault(kind, []).extend(items)
        commands[kind] = test_cmd
        trusted[kind] = green

    ct, ct_cmd = measure_ctest_items(build_dir)
    values["ctest_items"] = ct
    commands["ctest_items"] = ct_cmd
    trusted["ctest_items"] = bool(ct)

    gi, gi_cmd = measure_gate_items()
    values["gate_items"] = gi
    commands["gate_items"] = gi_cmd
    trusted["gate_items"] = bool(gi)

    st, st_cmd = measure_selftest_items()
    values["selftest_items"] = st
    commands["selftest_items"] = st_cmd
    trusted["selftest_items"] = bool(st)

    ab, ab_cmd = measure_abi()
    for kind, items in ab.items():
        values[kind] = items
        commands[kind] = ab_cmd
        trusted[kind] = bool(items)

    ph, ph_cmd = measure_public_headers()
    values["public_headers"] = ph
    commands["public_headers"] = ph_cmd
    trusted["public_headers"] = bool(ph)
    return values, commands, trusted


# ── 文本归一化与上下文 ─────────────────────────────────────────────────────
def normalize(line: str) -> str:
    """去掉 markdown 强调/反引号与全角括号，让正则不必为排版写一堆分支。"""
    out = line.replace("**", "").replace("`", "")
    out = out.replace("（", "(").replace("）", ")")
    out = out.replace("：", ":").replace("＝", "=").replace("，", ",")
    out = out.replace("、", ",").replace("～", "-")
    return out


def block_of(lines: list[str], index: int) -> list[str]:
    """取该行所属的"条目块"（同一列表项 / 段落）。

    口径：以 `- ` / `* ` / 标题开头的行**另起一块**，缩进续行属于同一块，
    空行结束一块。⇒ README 的"当前状态"里每个 bullet 各自成块 ⇒ 某一条 bullet
    里的历史读数**不会**把同一节里别的 bullet 一起豁免。
    ⚠ **列表项的首行属于该块**：`- **构型实测**（2026-10-22 重录…）` 与它下面的
      续行是**同一条读数** ⇒ 首行里的日期必须能把整条 item 标成历史。
    """
    start = index
    while start > 0:
        prev = lines[start - 1]
        if not prev.strip():
            break
        if re.match(r"^#{1,6}\s", prev):
            break
        if re.match(r"^\s*[-*+]\s", prev):
            start -= 1          # 列表项首行属于同一块
            break
        if re.match(r"^\S", prev):
            break                # 非缩进的普通文本行 ⇒ 另起一块
        start -= 1
    end = index
    while end + 1 < len(lines):
        nxt = lines[end + 1]
        if not nxt.strip():
            break
        if re.match(r"^\s*[-*+]\s", nxt) or re.match(r"^#{1,6}\s", nxt):
            break
        end += 1
    return lines[start:end + 1]


def classify(rel_path: str, line: str, block: list[str]) -> str:
    """把一条"不一致"分成**判红**与**疑似**。返回分类标签。"""
    norm = normalize(line)
    # ⚠ **比较用的路径必须归一化成 POSIX 形态**：归一化只放在调用点是不够的
    #   —— `classify()` 是**可被直接调用**的入口（负例套件就是这么用的）⇒
    #   传入 Windows 形态的反斜杠路径时，「台账/冻结计划只进疑似」这条策略
    #   会**静默失效**（历史读数被当成当前口径判红）⇒ 归一化放在**比较点**。
    rel_norm = rel_path.replace("\\", "/")
    if any(m in norm for m in VOID_MARKERS):
        return "疑似陈旧（该行已声明作废）"
    if DATE_RE.search(norm):
        return "疑似陈旧（该读数是 %s 那天测的）" % DATE_RE.search(norm).group(0)
    if any(m in norm for m in BENCH_MARKERS):
        return "疑似陈旧（口径不同：性能基准套件，与测试套件不是同一个数）"
    if rel_norm in HISTORICAL_FILES:
        # ⚠ **台账/冻结计划的策略优先于"当前口径"标记**：台账里写"当前已到
        #   40 条目"指的是**那一轮**的当前，不是今天的当前 ⇒ 台账永远不判红。
        return "疑似陈旧（历史记录：台账/冻结计划，改它等于篡改决策链）"
    if any(m in norm for m in CURRENCY_MARKERS):
        return "当前口径不一致"
    if rel_norm in LIVE_FILES:
        if any(DATE_RE.search(normalize(b)) for b in block):
            return "疑似陈旧（该条目块是历史轮次的读数）"
        return "当前口径不一致"
    return "疑似陈旧（口径不明：设计篇里的计数未标当前口径）"


# ── 审计本体 ──────────────────────────────────────────────────────────────
def audit(files: list[str],
          values: dict[str, list[tuple[str, int]]],
          commands: dict[str, str],
          trusted: dict[str, bool]) -> list[dict]:
    """扫文件、找计数型数字、与实测对账。返回 findings 列表。

    每个 finding：{file, line, kind, claimed, label, verdict, actual, command,
                  matched}
    """
    findings: list[dict] = []
    seen: set[tuple[str, int, str, int]] = set()
    for path in files:
        if not os.path.isfile(path):
            continue
        rel = os.path.relpath(path, REPO).replace("\\", "/")
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = f.read().split("\n")
        for i, raw in enumerate(lines):
            norm = normalize(raw)
            for kind, pattern in CLAIM_PATTERNS:
                for m in pattern.finditer(norm):
                    text = m.group(1)
                    # ⚠ **版本号必须先于 int() 单独解析**（"0.9.0" 不是十进制整数）。
                    #   历史缺陷（2026-10-24 rev2 修）：先 int(text) ⇒ "0.9.0" 抛
                    #   ValueError ⇒ continue ⇒ 下面的 abi_version 分支**永远不可达**
                    #   ⇒ "文档写的 ABI 版本 ≠ 公共头实际版本"**结构性不可见**
                    #   （文档写 0.9.0、实测 0.10.0 也无人喊疼）。
                    if kind == "abi_version":
                        parts = text.split(".")
                        if len(parts) != 3:
                            continue
                        claimed = (int(parts[0]) * 10000 + int(parts[1]) * 100
                                   + int(parts[2]))
                    else:
                        try:
                            claimed = int(text.replace(",", ""))
                        except ValueError:
                            continue
                        # ⚠ **小于阈值的数字不作计数声明**：单个用例的断言增量
                        #   （"+9 断言"）、失败数（"0 失败"）都不是"总量" ⇒
                        #   拿它们去对账必然对不上 ⇒ 只会制造噪声。
                        if claimed < MIN_COUNT:
                            continue
                    key = (rel, i + 1, kind, claimed)
                    if key in seen:
                        continue          # 同一条声明可能被多个形态命中 ⇒ 去重
                    seen.add(key)
                    measured = values.get(kind, [])
                    if measured and any(v == claimed for _lab, v in measured):
                        continue                    # 命中任一实测口径 ⇒ 一致
                    verdict = classify(rel, raw, block_of(lines, i))
                    if kind == "abi_version":
                        mm = measured[0][1] if measured else 0
                        actual = "%d.%d.%d" % (mm // 10000, (mm // 100) % 100,
                                               mm % 100)
                    else:
                        actual = ", ".join("%s=%d" % (lab, v)
                                            for lab, v in measured) or "（无法复算）"
                    findings.append({
                        "file": rel,
                        "line": i + 1,
                        "kind": kind,
                        "label": LABELS.get(kind, kind),
                        "claimed": claimed,
                        "claimed_text": text,
                        "verdict": verdict,
                        "actual": actual,
                        "command": commands.get(kind, "（无）"),
                        "trusted": trusted.get(kind, True),
                        "matched": raw.strip()[:120],
                    })
    return findings


LABELS = {
    "suites": "套件数",
    "assertions": "断言数",
    "abi_entries": "ABI 快照条目数",
    "abi_version": "ABI 版本号",
    "ctest_items": "ctest 条目数",
    "gate_items": "门禁编排条目数",
    "public_headers": "公共头数",
    "selftest_items": "门禁自检项数",
}


def is_red(f: dict) -> bool:
    """是否"判红"档。"""
    if f["verdict"] != "当前口径不一致":
        return False
    if not f["trusted"]:
        return False        # 实测不可信（套件非绿 / 读不到）⇒ 只报告
    return True


def default_files() -> list[str]:
    out = [os.path.join(REPO, p) for p in DEFAULT_FILES]
    for d in DEFAULT_DIRS:
        ddir = os.path.join(REPO, d)
        if os.path.isdir(ddir):
            for fn in sorted(os.listdir(ddir)):
                if fn.endswith(".md"):
                    out.append(os.path.join(ddir, fn))
    return out


def render(findings: list[dict]) -> list[str]:
    out: list[str] = []
    reds = [f for f in findings if is_red(f)]
    suspects = [f for f in findings if not is_red(f)]
    out.append("[stalenum] 判红项（当前口径自相矛盾）：%d" % len(reds))
    for f in reds:
        out.append("  · %s:%d  %s：文档写 %s，实测 %s"
                   % (f["file"], f["line"], f["label"], f["claimed_text"],
                      f["actual"]))
        out.append("      复算命令：%s" % f["command"])
        out.append("      原文：%s" % f["matched"])
    out.append("[stalenum] 疑似陈旧项（不判红，供人核对）：%d" % len(suspects))
    for f in suspects:
        out.append("  · %s:%d  %s：文档写 %s，实测 %s —— %s"
                   % (f["file"], f["line"], f["label"], f["claimed_text"],
                      f["actual"], f["verdict"]))
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="XGUI 文档数字陈旧度审计")
    ap.add_argument("--check", action="store_true",
                    help="判红模式（有「当前口径不一致」⇒ 退出码 1）")
    ap.add_argument("--scan", action="append", default=None,
                    help="只扫指定文件（可重复）")
    ap.add_argument("--build-dir", default=os.path.join(REPO, "build"),
                    help="构建目录（用于实测 ctest 条目数与套件/断言数）")
    ap.add_argument("--json", action="store_true", help="机器可读输出")
    args = ap.parse_args(argv)

    files = ([os.path.abspath(p) for p in args.scan] if args.scan
             else default_files())
    values, commands, trusted = collect_measurements(os.path.abspath(args.build_dir))
    findings = audit(files, values, commands, trusted)
    reds = [f for f in findings if is_red(f)]

    if args.json:
        print(json.dumps({"red": len(reds), "suspect": len(findings) - len(reds),
                          "findings": findings}, ensure_ascii=False, indent=2))
    else:
        for ln in render(findings):
            print(ln)
        print("[stalenum] 复算口径：%s" % "；".join(
            "%s ⇒ %s" % (LABELS.get(k, k), cmd) for k, cmd in sorted(commands.items())))
        print("[stalenum] 本工具**只报告不改文档**；文档订正由负责人执行。")
    if args.check and reds:
        print("[stalenum] RED：%d 项「当前口径不一致」（文档数字已过期）" % len(reds))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
