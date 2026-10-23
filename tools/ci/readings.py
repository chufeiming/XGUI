#!/usr/bin/env python3
# =============================================================================
#  XGUI — 本地流水线读数提取器（tools/ci/readings.py）
#
#  为什么要有它：`tools/ci.sh` 负责**编排**（跑步骤、记 rc、分类绿/红/判不了），
#  但"关键读数"（套件数 / 断言数 / 消毒器命中数 / 门禁绿红分布）藏在各家工具
#  自己的输出格式里 ⇒ 若在 bash 里用 grep 硬抠，等于把每种输出格式抄一遍
#  （抄一遍 = 迟早漂移）。
#  ⇒ 本文件把"日志 → 读数"的映射**集中一处**，流水线只消费它的输出。
#
#  ⚠ **本文件不判定任何东西**：它只抠读数，不产出绿/红结论。
#     判据在各家门禁里（`tools/gates.py` / ctest / 消毒器模式集），
#     本文件**不得**新增阈值、也不得改写既有判据的结论。
#
#  用法：
#     python3 tools/ci/readings.py --kind ctest --log <日志> --out <读数文件>
#
#  读数文件 = **JSON 对象**（一行）⇒ 摘要器直接合并。
#  已存在的 key=value 行（步骤自己写的，如 `cmake_build_dir=...`）会被**保留**。
# =============================================================================
"""XGUI 本地流水线读数提取器。"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys

# ── ctest ────────────────────────────────────────────────────────────────────
#: ctest 末行：`100% tests passed, 0 tests failed out of 43`
RE_CTEST_SUMMARY = re.compile(r"(\d+)% tests passed, (\d+) tests failed out of (\d+)")
#: 「did not run」清单：`\t 12 - xgui_gate_benchgate (Skipped)`
RE_CTEST_NOTRUN = re.compile(
    r"^\s+\d+\s+-\s+(?P<name>\S+)\s+\((?P<why>[^)]*)\)\s*$", re.M)
#: 自研测试框架的汇总块（每个测试可执行文件一份）。
#: ⚠ `ctest -V` 会给每行加 `NN: ` 前缀 ⇒ 正则必须容许该前缀。
RE_ASSERTIONS = re.compile(r"^(?:\d+:\s+)?assertions\s*:\s*(\d+)\s*$", re.M)
RE_SUITES_PASSED = re.compile(r"^(?:\d+:\s+)?suites passed\s*:\s*(\d+)\s*$", re.M)
RE_SUITES_FAILED = re.compile(r"^(?:\d+:\s+)?suites failed\s*:\s*(\d+)\s*$", re.M)

# ── 门禁编排 ────────────────────────────────────────────────────────────────
RE_GATE_RESULT = re.compile(r"=>\s*(GREEN|RED|SKIPPED)\b")
RE_GATE_SUMMARY = re.compile(r"^门禁结果：.*$", re.M)

# ── 模糊测试 ────────────────────────────────────────────────────────────────
#: 实际行形如：`[XGUI-FUZZ] target=style TOTAL seeds=3 cases=147 mutations=144
#:                applied=144 input=144 semantic=84 violations=0 decodeFail=0 unexpected=0`
#: ⇒ cases 与 violations 之间还有别的字段 ⇒ 用非贪婪 `.*?` 跨过。
RE_FUZZ_TOTAL = re.compile(
    r"\[XGUI-FUZZ\]\s+target=(?P<target>\S+)\s+TOTAL\s+seeds=(?P<seeds>\d+)\s+"
    r"cases=(?P<cases>\d+)\b.*?violations=(?P<viol>\d+)")
RE_FUZZ_RESULT = re.compile(r"\[XGUI-FUZZ\]\s+RESULT\s+(?P<res>PASS|FAIL)")
#: 判据自证模式：`[XGUI-FUZZ] selfcheck target=style negative=PASS enginePairs=PASS ...`
#: ⇒ `negative=PASS` 表示"**故意注入的违规被抓住了**"（这才是自证的读数）。
RE_FUZZ_SELFCHECK = re.compile(
    r"\[XGUI-FUZZ\]\s+selfcheck\s+target=(?P<target>\S+)\s+negative=(?P<neg>\S+)")
RE_FUZZ_MUTPROOF = re.compile(
    r"\[XGUI-FUZZ\]\s+selfcheck\s+mutationProof=(?P<res>\S+)")

# ── 性能门禁 ────────────────────────────────────────────────────────────────
RE_BENCH_VERDICT = re.compile(r"^\s{2}(?P<name>\S+):\s+(?P<base>\d+)\s*→\s*(?P<cur>\d+)\s+ops/s",
                               re.M)
RE_BENCH_SKIP = re.compile(r"^\s{2}\[skip\]\s+(?P<name>\S+):", re.M)
RE_BENCH_MODE = re.compile(r"^判定口径：(?P<mode>.+)$", re.M)
RE_BENCH_AB = re.compile(r"^A/B：(?P<note>.+)$", re.M)

# ── 消毒器扫描 ──────────────────────────────────────────────────────────────
RE_HITS = re.compile(r"^hits=(?P<n>-?\d+)\s*$", re.M)


def _read(path: str) -> str:
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            return fh.read()
    except OSError:
        return ""


def _load_existing(out_path: str) -> dict:
    """把已有的 key=value 行读进来（步骤自己写的读数，勿丢）。"""
    out = {}
    if not os.path.exists(out_path):
        return out
    for line in _read(out_path).splitlines():
        if "=" not in line:
            continue
        key, _, val = line.partition("=")
        key = key.strip()
        if key:
            out[key] = val.strip()
    return out


def parse_ctest(text: str) -> dict:
    out = {}
    summaries = RE_CTEST_SUMMARY.findall(text)
    if summaries:
        _pct, failed, total = summaries[-1]
        failed = int(failed)
        total = int(total)
        notrun = RE_CTEST_NOTRUN.findall(text)
        skipped = len([m for m in notrun if "Skip" in m[1] or "Not Run" in m[1]])
        out["tests_total"] = total
        out["tests_failed"] = failed
        out["tests_skipped"] = skipped
        out["tests_passed"] = max(total - failed - skipped, 0)
    else:
        # ⚠ **没有汇总行 = 一条测试都没跑**（ctest 对"没匹配到测试"仍返回 0）
        #   ⇒ 这是**静默缺口**，必须显式报出来（不得当作"全绿且 0 条"）。
        out["tests_total"] = 0
        out["tests_failed"] = 0
        out["tests_skipped"] = 0
        out["tests_passed"] = 0
        out["no_summary_line"] = 1
    out["assertions_total"] = sum(int(m) for m in RE_ASSERTIONS.findall(text))
    out["cases_passed_total"] = sum(int(m) for m in RE_SUITES_PASSED.findall(text))
    out["cases_failed_total"] = sum(int(m) for m in RE_SUITES_FAILED.findall(text))
    return out


def parse_gates(text: str) -> dict:
    out = {}
    results = RE_GATE_RESULT.findall(text)
    out["gates_total"] = len(results)
    out["gates_green"] = results.count("GREEN")
    out["gates_red"] = results.count("RED")
    out["gates_skipped"] = results.count("SKIPPED")
    summary = RE_GATE_SUMMARY.findall(text)
    if summary:
        out["gates_summary"] = summary[-1].strip()
    return out


def parse_fuzz(text: str) -> dict:
    out = {}
    # ⚠ 用 finditer 而不是 findall：模式里有命名组 ⇒ findall 给的是**元组**，
    #   按名字取会炸（TypeError: tuple indices must be integers）。
    totals = list(RE_FUZZ_TOTAL.finditer(text))
    out["fuzz_targets"] = len(totals)
    out["fuzz_cases_total"] = sum(int(m.group("cases")) for m in totals)
    out["fuzz_violations_total"] = sum(int(m.group("viol")) for m in totals)
    out["fuzz_seeds_total"] = sum(int(m.group("seeds")) for m in totals)
    results = RE_FUZZ_RESULT.findall(text)
    out["fuzz_result"] = results[-1] if results else "n/a"
    # 判据自证模式的读数：negative=**不是** PASS ⇒ 注入的违规**没被抓住** ⇒ 判红。
    selfchecks = list(RE_FUZZ_SELFCHECK.finditer(text))
    out["fuzz_selfcheck_targets"] = len(selfchecks)
    out["fuzz_selfcheck_negative_not_passed"] = len(
        [m for m in selfchecks if m.group("neg") != "PASS"])
    mutproof = RE_FUZZ_MUTPROOF.findall(text)
    out["fuzz_mutation_proof"] = mutproof[-1] if mutproof else "n/a"
    return out


def parse_bench(text: str) -> dict:
    out = {}
    out["bench_verdicts"] = len(RE_BENCH_VERDICT.findall(text))
    out["bench_skipped"] = len(RE_BENCH_SKIP.findall(text))
    mode = RE_BENCH_MODE.findall(text)
    if mode:
        out["bench_mode"] = mode[-1].strip()
    ab = RE_BENCH_AB.findall(text)
    if ab:
        out["bench_ab_note"] = ab[-1].strip()
    # ⚠ 门禁**自报**"零判定" ⇒ 它一个套件都没判 ⇒ 必须让摘要看见。
    out["bench_zero_verdicts"] = 1 if "零判定" in text else 0
    return out


def parse_scan(text: str) -> dict:
    out = {}
    hits = RE_HITS.findall(text)
    if hits:
        out["hits"] = int(hits[-1])
    scanned = re.findall(r"^scanned_log=(?P<p>.+)$", text, re.M)
    if scanned:
        out["scanned_log"] = scanned[-1].strip()
    return out


PARSERS = {
    "ctest": parse_ctest,
    "gates": parse_gates,
    "fuzz": parse_fuzz,
    "bench": parse_bench,
    "scan": parse_scan,
}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="XGUI 本地流水线读数提取器")
    ap.add_argument("--kind", required=True, choices=sorted(PARSERS))
    ap.add_argument("--log", default="")
    ap.add_argument("--out", required=True)
    args = ap.parse_args(argv)

    data = _load_existing(args.out)
    text = _read(args.log) if args.log else ""
    data.update(PARSERS[args.kind](text))

    try:
        with open(args.out, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(json.dumps(data, ensure_ascii=False, sort_keys=True) + "\n")
    except OSError as exc:
        print("[readings] 写读数文件失败：%s" % exc, file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
