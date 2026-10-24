#!/usr/bin/env python3
# =============================================================================
#  XGUI — 工具：测试清单的抓取 / 自洽校验 / 逐条对账（manifest）
#
#  为什么要有这个工具：本仓有一条进度事实源叫"断言数只增不减"，而它的采集口是
#  测试框架 `tests/Framework/Runner.cpp` 的 `runCases()` —— 它执行完每个用例后打印
#  一行 `MANIFEST <组> <套件>.<用例名> <该用例的断言数>`，结尾再打一段汇总。
#  ★ **本仓已发生过一次真实事故**：抓清单的人把 **stdout 与 stderr 合并**重定向 ⇒
#    内核诊断行（走 stderr，`src/Core/Diag.cpp:93`）混进清单、把清单行截断 ⇒
#    读出**假的"新增/删除"**。`tests/Framework/Main.cpp` 的用法文本里写了这条纪律，
#    但纪律只靠人记 ⇒ 本工具把它**固化成机器判据**。
#
#  ── 六条自洽判据（每条都能判红，且都能被 --self 的负例单独触发）──────────────
#    V1 格式   ：每条清单行严格匹配 `MANIFEST <组> <套件>.<用例名> <非负整数>`
#    V2 无重复 ：`套件.用例名` 不得重复（口径是**带套件前缀**的，全仓裸用例名大量重名）
#    V3 条数   ：清单行数 == `suites passed + suites failed`（分组误置单列，见下）
#    V4 求和   ：逐条断言数之和 == 汇总 `assertions`（★ 最硬的一条：抓截断/污染）
#    V5 汇总段 ：`suites passed` / `suites failed` / `assertions` 三行必须都在
#    V6 污染   ：stderr 侧不得有 `MANIFEST ` 行；stdout 侧不得有 stderr 诊断形状的行
#
#  ── 关于「分组误置」（misfiled）的口径 —— 与任务书给的那条公式不一致，这里说清 ──
#    任务书给的是「清单行数 == passed + failed + **misfiled**」。但被测物不是这样：
#    `Runner.cpp:107-111` 的分组误置分支在打印 `MANIFEST` **之前**就 `continue` ⇒
#    **误置用例既不进通过/失败、也不进清单**（实测：`--group=contract` 跑 unit 二进制
#    ⇒ 清单 0 行、passed=0、failed=0、misfiled=N）。⇒ 按任务书那条公式会把
#    「误置=5、清单=0」判成**假红**（而框架自己判红的原因是 misfiled，不是条数）。
#    ⇒ 本工具按**被测物的实际语义**判定：清单行数 == passed + failed；misfiled>0
#      单列为红（框架自己的口径就是"分组误置 ⇒ 判红"，`Runner.cpp:138`）。
#    ⇒ **红绿结论与框架一致**（misfiled>0 ⇒ 红；正常跑 ⇒ 两式等价），只是理由更准。
#
#  ── 盒式头 ────────────────────────────────────────────────────────────────
#  文件:   manifest.py
#  模块:   tools（门禁与度量） / manifest（测试清单的抓取与对账）
#  职责:   抓取逐用例断言清单、校验清单自洽、把两份清单逐条对账（新增/删除/变化）
#  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
#  说明:
#      **stdout 与 stderr 必须分流**：清单走 stdout，内核诊断走 stderr ⇒ 本工具一律
#      分流落盘（`capture` 写 `<out>` 与 `<out>.stderr`），合并抓取会被 V6 抓住。
#      **自洽靠两份独立产出交叉校验**：逐条断言数之和（来自清单正文）与汇总行
#      `assertions`（来自清单结尾）是**两份独立产出** ⇒ 清单被截断或被污染时二者
#      必然对不上（V4）⇒ 这就是"清单可信"的机器判据，而不是靠人眼数行数。
#      **基线必须显式指定**：`diff --base` 是必填项，**不提供**"默认取 HEAD"的隐式
#      行为 —— 否则"本批已提交"时"现 vs HEAD"退化成空集 ⇒ 假失败。
#  依赖:   Python 3 标准库；被测物＝测试二进制（`--manifest`）及其 stdout/stderr
#  导出:   main（命令行入口）；analyze（清单自洽判定）；run_self（量具自检）
#  不变量: 不写除 `--out` 指定的清单与其 `<out>.stderr` 之外的任何文件；判据里的
#          格式串**逐字抄自被测物**（tests/Framework/Runner.cpp、tests/Framework/Runner.h、
#          src/Core/Diag.cpp），不自造占位词；`capture` 的退出码 = 清单自洽判定 ∧
#          测试二进制退出码 == 0（⇒ 有失败用例时 capture 一并报红，不伪绿）
#  线程:   单线程
#  变更:
#      2026-10-24  rev1  初版（W-MANIFEST：capture/verify/diff 三子命令 ＋ 六条自洽
#                       判据 V1–V6 ＋ --self 合成清单正例与逐判据负例）
# =============================================================================
"""XGUI 测试清单：抓取（capture）／自洽校验（verify）／逐条对账（diff）。"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys

# =============================================================================
#  判据常量 —— **逐字抄自被测物**（改这里等于改判据，必须与被测物同步）
# =============================================================================

#: 清单行的标签（tests/Framework/Runner.cpp:121 → printf("MANIFEST %s %s.%s %lld\n", …)）
MANIFEST_TAG = "MANIFEST"

#: 分组名（tests/Framework/Runner.h:64-65 → XGUI_TEST_GROUP_UNIT / XGUI_TEST_GROUP_CONTRACT）
GROUP_UNIT = "unit"
GROUP_CONTRACT = "contract"
GROUP_ALL = "all"

#: **允许出现在清单行里的分组**。"all" 只是过滤值（Runner.h:55-57）⇒ 登记时被
#: `Register()` 兜底归入 unit（Runner.cpp:208-211）⇒ 清单里不可能出现 "all"。
GROUPS_ALLOWED = (GROUP_UNIT, GROUP_CONTRACT)

#: 汇总段抬头（tests/Framework/Runner.cpp:133 → printf("\n==== xgui tests ====\n")）
SUMMARY_HEADER = "==== xgui tests ===="

#: 汇总段三行（Runner.cpp:134-136）
RE_SUMMARY_PASSED = re.compile(r"^suites passed\s*:\s*(\d+)\s*$")
RE_SUMMARY_FAILED = re.compile(r"^suites failed\s*:\s*(\d+)\s*$")
RE_SUMMARY_ASSERT = re.compile(r"^assertions\s*:\s*(\d+)\s*$")

#: 汇总段两条可选行（Runner.cpp:138 → misfiled；Runner.cpp:144 → duplicated）
RE_SUMMARY_MISFILED = re.compile(r"^misfiled\s*:\s*(\d+)\b")
RE_SUMMARY_DUPLICATED = re.compile(r"^duplicated\s*:\s*(\d+)\b")

#: 清单行的**严格**格式：MANIFEST <组> <套件>.<用例名> <非负整数>
#:   · <组>：只允许 unit / contract
#:   · <套件>.<用例名>：由 `XG_TEST` 宏的 `#suite` / `#name` 串化而来 ⇒ 必是
#:     C++ 标识符（不含空格、不含其它符号）
#:   · 断言数：Runner.cpp 用 `%lld` 打印 ⇒ 非负整数
RE_MANIFEST = re.compile(
    r"^MANIFEST (?P<group>%s) "
    r"(?P<id>[A-Za-z0-9_]+(?:\.[A-Za-z0-9_]+)+) (?P<count>\d+)$"
    % "|".join(GROUPS_ALLOWED))

#: **stderr 诊断行的形状**（src/Core/Diag.cpp:93 →
#:   fprintf(stderr, "[XGUI][%s][%s:%d][tid=%u] %s (status=0x%08X)\n", …)）
#:   ⇒ 清单（stdout）里出现这种行 ⇒ stdout 与 stderr 被合并过 ⇒ 污染。
#: ⚠ **不锚行首**（用 search 而非 match）：stdout 是块缓冲、stderr 无缓冲 ⇒ 合并抓取时
#:   stderr 那一行**可能插在 stdout 某行的中间**（那正是"把清单行截断"的形状）
#:   ⇒ 锚行首会漏判这种最典型的污染。
#: ⚠ 框架**自己**打到 stdout 的诊断是 "[XGUI][ERROR] 分组误置：…"（Runner.cpp:107）与
#:   "[XGUI][ERROR] 用例重名：…"（Runner.cpp:221），**没有** "[file:line][tid=N]" 那一段
#:   ⇒ 与本式子不混淆（不误伤）。
RE_STDERR_DIAG = re.compile(
    r"\[XGUI\]\[(?:TRACE|DEBUG|INFO|WARN|ERROR|FATAL)\]"
    r"\[[^\]]*:\d+\]\[tid=\d+\] ")

#: 退出码
RC_GREEN = 0
RC_RED = 1
RC_USAGE = 2
RC_SKIP = 77


# =============================================================================
#  判定结果容器
# =============================================================================

class Check:
    """一条判据的结果：PASS / FAIL / SKIP（SKIP = 判不了，不是绿）。"""

    __slots__ = ("cid", "title", "status", "details")

    def __init__(self, cid: str, title: str, status: str, details=None):
        self.cid = cid
        self.title = title
        self.status = status          # "PASS" | "FAIL" | "SKIP"
        self.details = list(details or [])

    @property
    def failed(self) -> bool:
        return self.status == "FAIL"

    @property
    def skipped(self) -> bool:
        return self.status == "SKIP"


class Report:
    """一次 analyze 的产物：六条判据 ＋ 读数。"""

    def __init__(self):
        self.checks = []
        self.stdout_lines = 0
        self.stderr_lines = 0
        self.manifest_lines = 0
        self.manifest_valid = 0
        self.assertion_sum = 0
        self.summary_assertions = None
        self.summary_passed = None
        self.summary_failed = None
        self.summary_misfiled = None
        self.summary_duplicated = None
        self.summary_header_seen = False

    def add(self, check: Check) -> None:
        self.checks.append(check)

    @property
    def failed_ids(self):
        return [c.cid for c in self.checks if c.failed]

    @property
    def skipped_ids(self):
        return [c.cid for c in self.checks if c.skipped]

    @property
    def is_red(self) -> bool:
        return bool(self.failed_ids)


# =============================================================================
#  解析
# =============================================================================

def _decode(raw: bytes) -> str:
    return raw.decode("utf-8", errors="replace")


def _read_text(path: str):
    """读文件；不可读 ⇒ 返回 (None, 理由)（调用方据此回 77）。"""
    try:
        with open(path, "rb") as fh:
            return _decode(fh.read()), ""
    except OSError as exc:
        return None, str(exc)


def parse_entries(text: str):
    """把清单正文切成 (lineno, group, id, count) 列表 ＋ 格式不合的行。

    ★ **候选判定放宽、格式判定收紧**：凡是以 `MANIFEST` 开头的行都算"清单行候选"
      （⇒ 被截断的行不会漏检），但必须**严格**匹配 RE_MANIFEST 才算数。
    """
    entries = []
    bad = []
    for lineno, raw in enumerate(text.splitlines(), 1):
        if not raw.startswith(MANIFEST_TAG):
            continue
        m = RE_MANIFEST.match(raw)
        if m is None:
            bad.append((lineno, raw))
        else:
            entries.append((lineno, m.group("group"), m.group("id"), int(m.group("count"))))
    return entries, bad


def parse_summary(text: str):
    """解析汇总段；缺项留 None（⇒ 由 V5 判红）。"""
    passed = failed = assertions = misfiled = duplicated = None
    header_seen = False
    for raw in text.splitlines():
        stripped = raw.strip()
        if stripped == SUMMARY_HEADER:
            header_seen = True
        m = RE_SUMMARY_PASSED.match(raw)
        if m:
            passed = int(m.group(1))
            continue
        m = RE_SUMMARY_FAILED.match(raw)
        if m:
            failed = int(m.group(1))
            continue
        m = RE_SUMMARY_ASSERT.match(raw)
        if m:
            assertions = int(m.group(1))
            continue
        m = RE_SUMMARY_MISFILED.match(raw)
        if m:
            misfiled = int(m.group(1))
            continue
        m = RE_SUMMARY_DUPLICATED.match(raw)
        if m:
            duplicated = int(m.group(1))
    return {
        "passed": passed,
        "failed": failed,
        "assertions": assertions,
        "misfiled": misfiled,
        "duplicated": duplicated,
        "header_seen": header_seen,
    }


# =============================================================================
#  六条自洽判据
# =============================================================================

def analyze(stdout_text: str, stderr_text=None) -> Report:
    """对一份清单（stdout 文本）与可选的 stderr 文本做六条判定。

    ★ 这层**不碰磁盘、不跑二进制** ⇒ `--self` 可以用合成文本逐条驱动它。
    """
    rep = Report()
    out_lines = stdout_text.splitlines()
    rep.stdout_lines = len(out_lines)
    rep.stderr_lines = len(stderr_text.splitlines()) if stderr_text is not None else 0

    entries, bad = parse_entries(stdout_text)
    # ★ **清单行数 = 候选行数**（凡以 `MANIFEST` 开头的行都算，含格式不合的）：
    #   V3 判的是"行数对不对"（少一行 / 多一行），格式是否合规由 V1 判 ⇒ 两条判据各管一件事。
    rep.manifest_lines = sum(1 for ln in out_lines if ln.startswith(MANIFEST_TAG))
    rep.manifest_valid = len(entries)
    rep.assertion_sum = sum(e[3] for e in entries)

    summary = parse_summary(stdout_text)
    rep.summary_passed = summary["passed"]
    rep.summary_failed = summary["failed"]
    rep.summary_assertions = summary["assertions"]
    rep.summary_misfiled = summary["misfiled"]
    rep.summary_duplicated = summary["duplicated"]
    rep.summary_header_seen = summary["header_seen"]

    # ── V1 格式 ───────────────────────────────────────────────────────────
    if bad:
        details = ["第 %d 行不符合 `MANIFEST <组> <套件>.<用例名> <非负整数>`：%r"
                   % (ln, raw) for ln, raw in bad[:10]]
        if len(bad) > 10:
            details.append("……共 %d 行格式不合（只列前 10 行）" % len(bad))
        rep.add(Check("V1", "格式（严格匹配）", "FAIL", details))
    else:
        rep.add(Check("V1", "格式（严格匹配）", "PASS",
                       ["%d 条清单行全部严格匹配" % len(entries)]))

    # ── V2 无重复（口径 = 套件.用例名）────────────────────────────────────
    seen = {}
    dups = []
    for lineno, _grp, cid, _cnt in entries:
        if cid in seen:
            dups.append((cid, seen[cid], lineno))
        else:
            seen[cid] = lineno
    if dups:
        details = ["重复用例「%s」：第 %d 行与第 %d 行" % (cid, a, b)
                   for cid, a, b in dups[:10]]
        if len(dups) > 10:
            details.append("……共 %d 处重复（只列前 10 处）" % len(dups))
        rep.add(Check("V2", "无重复（套件.用例名）", "FAIL", details))
    else:
        details = ["%d 个用例名互不重复" % len(seen)]
        # 框架**自己**的注册期重名校验（Runner.cpp:217-226）也会在汇总段报
        # 「duplicated : N（用例重名 ⇒ 判红）」⇒ 有它就说明清单里有重名 ⇒ 同样判红。
        if rep.summary_duplicated:
            details.append("汇总段报 duplicated = %d ⇒ 框架判定存在重名用例（判红）"
                           % rep.summary_duplicated)
            rep.add(Check("V2", "无重复（套件.用例名）", "FAIL", details))
        else:
            rep.add(Check("V2", "无重复（套件.用例名）", "PASS", details))

    # ── V3 条数交叉校验 ───────────────────────────────────────────────────
    v3_details = []
    if rep.summary_passed is None or rep.summary_failed is None:
        rep.add(Check("V3", "条数交叉校验（清单行数 == passed + failed）", "SKIP",
                      ["汇总段缺 `suites passed` / `suites failed` ⇒ 无法做条数校验"
                       "（见 V5）"]))
    else:
        v3_bad = False
        expect = rep.summary_passed + rep.summary_failed
        if rep.manifest_lines != expect:
            v3_bad = True
            v3_details.append("清单行数 %d != suites passed(%d) + suites failed(%d) = %d"
                               % (rep.manifest_lines, rep.summary_passed,
                                  rep.summary_failed, expect))
        else:
            v3_details.append("清单行数 %d == suites passed(%d) + suites failed(%d) = %d"
                               % (rep.manifest_lines, rep.summary_passed,
                                  rep.summary_failed, expect))
        # 分组误置：框架自己的口径就是「分组误置 ⇒ 判红」（Runner.cpp:138），
        # 且误置用例**不进清单**（Runner.cpp:107-111 在打印 MANIFEST 之前 continue）。
        if rep.summary_misfiled:
            v3_bad = True
            v3_details.append("分组误置 misfiled = %d ⇒ 框架自身判红"
                               "（误置用例不出现在清单里，见 Runner.cpp:107-111）"
                               % rep.summary_misfiled)
        rep.add(Check("V3", "条数交叉校验（清单行数 == passed + failed）",
                       "FAIL" if v3_bad else "PASS", v3_details))

    # ── V4 求和交叉校验（★ 最硬的一条：抓清单被截断/污染）────────────────
    if rep.summary_assertions is None:
        rep.add(Check("V4", "求和交叉校验（逐条之和 == assertions）", "SKIP",
                      ["汇总段缺 `assertions` ⇒ 无法做求和校验（见 V5）"]))
    elif rep.assertion_sum != rep.summary_assertions:
        rep.add(Check("V4", "求和交叉校验（逐条之和 == assertions）", "FAIL", [
            "逐条断言数之和 = %d != 汇总 assertions = %d（差 %+d）"
            % (rep.assertion_sum, rep.summary_assertions,
               rep.assertion_sum - rep.summary_assertions),
            "⇒ 清单与汇总**对不上** ⇒ 清单被截断 / 被污染 / 不是同一次输出",
        ]))
    else:
        rep.add(Check("V4", "求和交叉校验（逐条之和 == assertions）", "PASS",
                       ["逐条断言数之和 = %d == 汇总 assertions = %d"
                        % (rep.assertion_sum, rep.summary_assertions)]))

    # ── V5 汇总段完整性 ───────────────────────────────────────────────────
    missing = []
    if rep.summary_passed is None:
        missing.append("suites passed")
    if rep.summary_failed is None:
        missing.append("suites failed")
    if rep.summary_assertions is None:
        missing.append("assertions")
    if missing:
        rep.add(Check("V5", "汇总段完整性", "FAIL",
                      ["汇总段缺：%s ⇒ 这份清单**不是一次完整的输出**"
                       % "、".join(missing)]))
    else:
        rep.add(Check("V5", "汇总段完整性", "PASS",
                       ["三行齐全（suites passed / suites failed / assertions）"
                        + ("；抬头 `%s` 存在" % SUMMARY_HEADER if rep.summary_header_seen
                           else "；**抬头 `%s` 缺失**（非硬判据）" % SUMMARY_HEADER)]))

    # ── V6 污染检查（两个方向）────────────────────────────────────────────
    v6_details = []
    v6_bad = False
    v6_skip = False
    # V6a：stderr 侧不得有 MANIFEST 行（那次事故的形状：清单与诊断混流）
    if stderr_text is None:
        v6_details.append("V6a 未判定：无 stderr 伴生文件 ⇒ 判不了（不是绿）")
        v6_skip = True
    else:
        polluted = [(i, ln) for i, ln in enumerate(stderr_text.splitlines(), 1)
                    if ln.startswith(MANIFEST_TAG)]
        if polluted:
            v6_bad = True
            v6_details.append("V6a：stderr 里有 %d 条 `MANIFEST` 行（⇒ stdout/stderr 混流）"
                               % len(polluted))
            for i, ln in polluted[:5]:
                v6_details.append("    stderr 第 %d 行：%r" % (i, ln))
        else:
            v6_details.append("V6a：stderr 里 0 条 `MANIFEST` 行（干净）")
    # V6b：stdout 侧不得有 stderr 诊断形状的行
    diag = [(i, ln) for i, ln in enumerate(out_lines, 1) if RE_STDERR_DIAG.search(ln)]
    if diag:
        v6_bad = True
        v6_details.append("V6b：清单（stdout）里有 %d 条 stderr 诊断形状的行"
                          "（⇒ 抓取时合并了 stdout/stderr）" % len(diag))
        for i, ln in diag[:5]:
            v6_details.append("    stdout 第 %d 行：%r" % (i, ln))
    else:
        v6_details.append("V6b：清单（stdout）里 0 条 stderr 诊断形状的行（干净）")
    rep.add(Check("V6", "污染检查（stderr 混流 / stdout 被诊断污染）",
                   "FAIL" if v6_bad else ("SKIP" if v6_skip else "PASS"), v6_details))

    return rep


# =============================================================================
#  报告打印
# =============================================================================

def print_report(rep: Report, title: str) -> None:
    print("[manifest] ===== %s =====" % title)
    for c in rep.checks:
        print("[manifest] %-3s %s：%s" % (c.cid, c.title, c.status))
        for d in c.details:
            print("[manifest]      %s" % d)


def print_readout(rep: Report) -> None:
    print("[manifest]   stdout 行数 : %d" % rep.stdout_lines)
    print("[manifest]   stderr 行数 : %d" % rep.stderr_lines)
    print("[manifest]   清单行数   : %d（其中格式合规 %d）"
          % (rep.manifest_lines, rep.manifest_valid))
    print("[manifest]   逐条求和   : %d" % rep.assertion_sum)
    print("[manifest]   汇总断言数 : %s"
          % ("缺失" if rep.summary_assertions is None else rep.summary_assertions))


def print_verdict(rep: Report) -> int:
    if rep.is_red:
        print("[manifest] 判定：**红**（判红判据：%s）" % "、".join(rep.failed_ids))
        return RC_RED
    if rep.skipped_ids:
        print("[manifest] 判定：**绿**（未判定项：%s ⇒ 那一项是『判不了』，不是『判过』）"
              % "、".join(rep.skipped_ids))
    else:
        print("[manifest] 判定：**绿**")
    return RC_GREEN


# =============================================================================
#  子命令：capture
# =============================================================================

def cmd_capture(args) -> int:
    binp = args.bin
    if not os.path.isfile(binp):
        print("[manifest] 判不了（77）：找不到可执行文件 %s" % binp, file=sys.stderr)
        return RC_SKIP
    if not os.access(binp, os.X_OK):
        print("[manifest] 判不了（77）：%s 不可执行" % binp, file=sys.stderr)
        return RC_SKIP
    group = args.group
    if group is not None and group not in (GROUP_UNIT, GROUP_CONTRACT, GROUP_ALL):
        print("[manifest] 用法错（2）：未知分组 %r（允许：unit / contract / all）" % group,
              file=sys.stderr)
        return RC_USAGE

    outp = args.out
    errp = outp + ".stderr"
    cmd = [binp, "--manifest"] + ([("--group=" + group)] if group else [])
    try:
        # ★ stdout 与 stderr **分流**落盘 ⇒ 清单文件只含 stdout（纪律固化在此处）
        with open(outp, "wb") as fo, open(errp, "wb") as fe:
            proc = subprocess.run(cmd, stdout=fo, stderr=fe)
    except OSError as exc:
        print("[manifest] 判不了（77）：写不了清单文件 %s（%s）" % (outp, exc),
              file=sys.stderr)
        return RC_SKIP

    stdout_text, err1 = _read_text(outp)
    stderr_text, err2 = _read_text(errp)
    if stdout_text is None or stderr_text is None:
        print("[manifest] 判不了（77）：读不回刚写的清单（%s / %s）" % (err1, err2),
              file=sys.stderr)
        return RC_SKIP

    rep = analyze(stdout_text, stderr_text)
    print("[manifest] capture：bin=%s  out=%s  stderr=%s  group=%s"
          % (binp, outp, errp, group or "<二进制编译期默认>"))
    print_readout(rep)
    print("[manifest]   退出码     : %d" % proc.returncode)
    print_report(rep, "清单自洽校验")
    rc = print_verdict(rep)
    if proc.returncode != 0:
        print("[manifest] ⚠ 测试二进制自身退出码 = %d（≠0 ⇒ 有失败用例/分组误置/用例重名）"
              % proc.returncode)
        rc = RC_RED
    return rc


# =============================================================================
#  子命令：verify
# =============================================================================

def cmd_verify(args) -> int:
    if bool(args.bin) == bool(args.manifest):
        print("[manifest] 用法错（2）：verify 需要 --bin 或 --manifest 之一（且只给一个）",
              file=sys.stderr)
        return RC_USAGE

    if args.bin:
        binp = args.bin
        if not os.path.isfile(binp):
            print("[manifest] 判不了（77）：找不到可执行文件 %s" % binp, file=sys.stderr)
            return RC_SKIP
        if not os.access(binp, os.X_OK):
            print("[manifest] 判不了（77）：%s 不可执行" % binp, file=sys.stderr)
            return RC_SKIP
        cmd = [binp, "--manifest"]
        try:
            # ★ 分流捕获（不落盘）：stdout 与 stderr 各自一份 ⇒ V6 两个方向都能判
            proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        except OSError as exc:
            print("[manifest] 判不了（77）：跑不了 %s（%s）" % (binp, exc), file=sys.stderr)
            return RC_SKIP
        stdout_text = _decode(proc.stdout)
        stderr_text = _decode(proc.stderr)
        rep = analyze(stdout_text, stderr_text)
        print("[manifest] verify：bin=%s（实跑 --manifest，stdout/stderr 分流捕获）" % binp)
        print_readout(rep)
        print("[manifest]   退出码     : %d" % proc.returncode)
        print_report(rep, "清单自洽校验")
        rc = print_verdict(rep)
        if proc.returncode != 0:
            print("[manifest] ⚠ 测试二进制自身退出码 = %d（≠0 ⇒ 有失败用例/分组误置/用例重名）"
                  % proc.returncode)
            rc = RC_RED
        return rc

    # --manifest：读盘上的清单；stderr 伴生文件（capture 产出）存在才判 V6a
    path = args.manifest
    stdout_text, reason = _read_text(path)
    if stdout_text is None:
        print("[manifest] 判不了（77）：读不了清单文件 %s（%s）" % (path, reason),
              file=sys.stderr)
        return RC_SKIP
    side = path + ".stderr"
    stderr_text = None
    if os.path.isfile(side):
        stderr_text, reason = _read_text(side)
        if stderr_text is None:
            print("[manifest] 判不了（77）：读不了 stderr 伴生文件 %s（%s）" % (side, reason),
                  file=sys.stderr)
            return RC_SKIP
    rep = analyze(stdout_text, stderr_text)
    print("[manifest] verify：manifest=%s  stderr 伴生=%s"
          % (path, side if stderr_text is not None else "<无 ⇒ V6a 未判定>"))
    print_readout(rep)
    print_report(rep, "清单自洽校验")
    return print_verdict(rep)


# =============================================================================
#  子命令：diff
# =============================================================================

def cmd_diff(args) -> int:
    base_text, reason = _read_text(args.base)
    if base_text is None:
        print("[manifest] 判不了（77）：读不了基线清单 %s（%s）" % (args.base, reason),
              file=sys.stderr)
        return RC_SKIP
    new_text, reason = _read_text(args.new)
    if new_text is None:
        print("[manifest] 判不了（77）：读不了新清单 %s（%s）" % (args.new, reason),
              file=sys.stderr)
        return RC_SKIP

    b_entries, b_bad = parse_entries(base_text)
    n_entries, n_bad = parse_entries(new_text)
    if b_bad or n_bad:
        print("[manifest] 判定：**红**（清单格式不合 ⇒ 对账结果不可信）")
        for tag, bad in (("基线", b_bad), ("新", n_bad)):
            for ln, raw in bad[:5]:
                print("[manifest]   %s 第 %d 行：%r" % (tag, ln, raw))
        return RC_RED

    b_map = {}
    for _ln, _grp, cid, cnt in b_entries:
        b_map[cid] = cnt
    n_map = {}
    for _ln, _grp, cid, cnt in n_entries:
        n_map[cid] = cnt

    dup_base = len(b_map) != len(b_entries)
    dup_new = len(n_map) != len(n_entries)
    if dup_base or dup_new:
        print("[manifest] 判定：**红**（清单里有重复用例名 ⇒ 对账键有歧义；见 V2）")
        return RC_RED

    added = sorted(cid for cid in n_map if cid not in b_map)
    removed = sorted(cid for cid in b_map if cid not in n_map)
    changed = sorted(cid for cid in n_map
                     if cid in b_map and b_map[cid] != n_map[cid])

    print("[manifest] ===== diff =====")
    print("[manifest]   基线 : %s（清单行数 %d）" % (args.base, len(b_entries)))
    print("[manifest]   新   : %s（清单行数 %d）" % (args.new, len(n_entries)))
    print("[manifest]   新增用例 : %d 条" % len(added))
    for cid in added:
        print("[manifest]     + %s  断言数 = %d" % (cid, n_map[cid]))
    print("[manifest]   删除用例 : %d 条" % len(removed))
    for cid in removed:
        print("[manifest]     - %s  断言数 = %d" % (cid, b_map[cid]))
    print("[manifest]   断言数变化 : %d 条" % len(changed))
    for cid in changed:
        b = b_map[cid]
        a = n_map[cid]
        print("[manifest]     ~ %s  before = %d  after = %d  delta = %+d"
              % (cid, b, a, a - b))
    print("[manifest]   合计：新增 %d 条 / 删除 %d 条 / 变化 %d 条"
          % (len(added), len(removed), len(changed)))
    # ── 反向视角（new → base）：把"基线缺了哪几条"直接摆出来 ────────────────
    #   正向（base → new）里"新增"的那几条，在反向视角下就是"基线里没有" ⇒
    #   **基线缺 N 条** 与 **新清单多 N 条** 是同一件事的两个说法，两个都给 ⇒
    #   读数的人不必自己换算（换算方向搞反 ⇒ 把"基线少给"读成"新清单少给"）。
    print("[manifest]   反向视角（new → base）：新增 %d 条 / 删除 %d 条"
          % (len(removed), len(added)))
    print("[manifest]     基线缺 %d 条：新清单有、基线没有" % len(added))
    for cid in added:
        print("[manifest]       - %s  断言数 = %d" % (cid, n_map[cid]))
    print("[manifest]     基线多 %d 条：基线有、新清单没有" % len(removed))
    for cid in removed:
        print("[manifest]       + %s  断言数 = %d" % (cid, b_map[cid]))

    # 摘要自洽只作**提示**（diff 的职责是逐条对账；基线常被人为改动过摘要）
    for tag, text, entries in (("基线", base_text, b_entries), ("新", new_text, n_entries)):
        s = parse_summary(text)
        if s["assertions"] is None:
            print("[manifest]   提示：%s 清单没有 `assertions` 汇总行（不判红）" % tag)
            continue
        total = sum(e[3] for e in entries)
        if total != s["assertions"]:
            print("[manifest]   提示：%s 清单逐条之和 %d != 汇总 assertions %d"
                  "（不判红：diff 只做逐条对账）" % (tag, total, s["assertions"]))
    return RC_GREEN


# =============================================================================
#  自检（--self）：合成清单 ⇒ 正例 + 逐判据负例
# =============================================================================

_POSITIVE = """[suite] Alpha
MANIFEST unit Alpha.One 3
MANIFEST unit Alpha.Two 5
MANIFEST contract Beta.Three 2

==== xgui tests ====
suites passed : 3
suites failed : 0
assertions    : 10
"""

#: 负例：(名字, 目标判据, stdout 文本, stderr 文本)
_NEGATIVES = [
    ("N1", "V1",
     """[suite] Alpha
MANIFEST unit Alpha.One 3
MANIFEST unit Alpha.Two 5
MANIFEST contract Beta.Three

==== xgui tests ====
suites passed : 3
suites failed : 0
assertions    : 8
""", None),
    ("N2", "V2",
     """[suite] Alpha
MANIFEST unit Alpha.One 3
MANIFEST unit Alpha.Two 5
MANIFEST contract Beta.Three 2
MANIFEST unit Alpha.One 0

==== xgui tests ====
suites passed : 4
suites failed : 0
assertions    : 10
""", None),
    ("N3", "V3",
     """[suite] Alpha
MANIFEST unit Alpha.One 3
MANIFEST contract Beta.Three 2

==== xgui tests ====
suites passed : 3
suites failed : 0
assertions    : 5
""", None),
    ("N4", "V4",
     """[suite] Alpha
MANIFEST unit Alpha.One 3
MANIFEST unit Alpha.Two 7
MANIFEST contract Beta.Three 2

==== xgui tests ====
suites passed : 3
suites failed : 0
assertions    : 10
""", None),
    ("N5", "V5",
     """[suite] Alpha
MANIFEST unit Alpha.One 3
MANIFEST unit Alpha.Two 5
MANIFEST contract Beta.Three 2

==== xgui tests ====
suites passed : 3
assertions    : 10
""", None),
    ("N6a", "V6",
     _POSITIVE,
     """[XGUI][WARN][/path/src/Render/TextCache.cpp:194][tid=1] text atlas (status=0x00000009)
MANIFEST unit Alpha.One 3
"""),
    ("N6b", "V6",
     """[suite] Alpha
MANIFEST unit Alpha.One 3
MANIFEST unit Alpha.Two 5
MANIFEST contract Beta.Three 2
[XGUI][FATAL][/path/src/Render/Backend.cpp:372][tid=1] device lost (status=0x00040001)

==== xgui tests ====
suites passed : 3
suites failed : 0
assertions    : 10
""", None),
    ("N7", "V3",
     """[suite] Alpha
MANIFEST unit Alpha.One 3

==== xgui tests ====
suites passed : 1
suites failed : 0
assertions    : 3
misfiled      : 5  (分组误置 ⇒ 判红)
""", None),
]


def run_self() -> int:
    """量具自检：正例判绿 ＋ 每条判据各一个负例（逐条点名，必须都报红）。"""
    print("[manifest] ===== 自检（合成清单，不依赖任何二进制）=====")

    pos = analyze(_POSITIVE, "")
    pos_ok = not pos.is_red
    print("[manifest]   正例（合成清单）：预期绿 / 实际%s（失败判据：%s）"
          % ("绿" if pos_ok else "红", "、".join(pos.failed_ids) or "无"))
    if not pos_ok:
        for c in pos.checks:
            if c.failed:
                for d in c.details:
                    print("[manifest]        %s：%s" % (c.cid, d))

    all_ok = pos_ok
    hits = 0
    for name, target, out_text, err_text in _NEGATIVES:
        rep = analyze(out_text, err_text)
        fired = rep.failed_ids
        hit = target in fired
        if hit:
            hits += 1
        all_ok = all_ok and hit
        print("[manifest]   负例 %-3s · %s：预期红 / 实际红%s（实际命中判据：%s）"
              % (name, target, "" if hit else "（**没命中目标判据**）",
                 "、".join(fired) or "无"))
        if not hit:
            for c in rep.checks:
                for d in c.details:
                    print("[manifest]        %s(%s)：%s" % (c.cid, c.status, d))

    print("[manifest] 自检结论：正例 %s ＋ 负例 %d/%d 命中目标判据 ⇒ %s"
          % ("绿" if pos_ok else "红", hits, len(_NEGATIVES),
             "量具可信" if all_ok else "**量具不可信**"))
    if not all_ok:
        print("[manifest] ⚠ 自检失败 ⇒ 本工具的判据有漏洞，不许拿去判别人")
        return RC_RED
    return RC_GREEN


# =============================================================================
#  入口
# =============================================================================

def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="manifest.py",
        description="XGUI 测试清单：抓取 / 自洽校验 / 逐条对账",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="退出码：0=绿  1=红  2=用法错  77=判不了（文件不存在/不可读）")
    p.add_argument("--self", action="store_true",
                   help="量具自检：合成清单 ⇒ 正例 + 每条判据各一个负例")
    sub = p.add_subparsers(dest="cmd")

    c = sub.add_parser("capture", help="实跑测试二进制并抓清单（stdout/stderr 分流）")
    c.add_argument("--bin", required=True, help="测试二进制（如 .../tests/xgui_unit_tests）")
    c.add_argument("--out", required=True, help="清单输出文件（stderr 另存 <out>.stderr）")
    c.add_argument("--group", default=None,
                   help="只跑某分组（unit / contract / all）；缺省用二进制编译期默认")

    v = sub.add_parser("verify", help="校验一份清单的自洽性")
    v.add_argument("--bin", help="实跑该二进制并校验它刚产出的清单")
    v.add_argument("--manifest", help="校验盘上的清单文件（stderr 伴生 <file>.stderr 存在才判 V6a）")

    d = sub.add_parser("diff", help="两份清单逐条对账（新增 / 删除 / 断言数变化）")
    d.add_argument("--base", required=True, help="基线清单（**必填**：不默认取 HEAD）")
    d.add_argument("--new", required=True, help="新清单")
    return p


def main(argv=None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.self:
        return run_self()
    if not args.cmd:
        parser.print_help()
        return RC_USAGE
    if args.cmd == "capture":
        return cmd_capture(args)
    if args.cmd == "verify":
        return cmd_verify(args)
    if args.cmd == "diff":
        return cmd_diff(args)
    parser.print_help()
    return RC_USAGE


if __name__ == "__main__":
    sys.exit(main())
