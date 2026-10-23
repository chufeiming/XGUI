#!/usr/bin/env python3
# =============================================================================
#  XGUI — 本地流水线摘要生成器（tools/ci/summarize.py）
#
#  为什么要有它："每次提交必须全绿"要能被**机器**读，才谈得上"接 CI"。
#  本文件把 `tools/ci.sh` 记下的每步 rc / 耗时 / 读数，收成两份：
#     · **JSON**（给程序读：CI、看板、回归分析）
#     · **key=value 文本**（给 shell / 简单脚本读：一行一个 `键=值`）
#
#  ── 三态口径（**77 不是绿**） ───────────────────────────────────────────────
#     · rc = 0        ⇒ **GREEN**（绿）
#     · rc = 77       ⇒ **SKIPPED**（判不了：门禁如实登记"我跑不了"）
#     · rc = 124      ⇒ **SKIPPED**（超时 ⇒ 判不了；**不得**当成通过）
#     · 其它非 0      ⇒ **RED**（判红）
#     · 前置步骤判红而未执行 ⇒ **SKIPPED**（判不了，不是判红、也不是通过）
#
#  ⇒ 整条流水线的退出码：**有 RED ⇒ 1**；否则**有 SKIPPED ⇒ 77**；否则 0。
#     （"零跳过"才算严格全绿 ⇒ 呼应 AGENTS.md：静默缺口的表现恰恰是全绿。）
#
#  用法：
#     python3 tools/ci/summarize.py --manifest <tsv> --json <a.json> --text <a.txt>
#                                 [--meta key=value ...]
#
#  manifest 是 TSV：name \t status \t rc \t duration_s \t log \t readings \t caveat
# =============================================================================
"""XGUI 本地流水线摘要生成器。"""

from __future__ import annotations

import argparse
import json
import os
import sys
import time

SCHEMA = "xgui-ci-summary/1"

#: ctest 步 ↔ 它的构型构建步（用于识别"级联失败"）。
BUILD_STEP_OF = {
    "debug_ctest": "debug_build",
    "release_ctest": "release_build",
    "asan_ctest": "asan_build",
    "ubsan_ctest": "ubsan_build",
    "tsan_ctest": "tsan_build",
}

#: rc → 判定。**77 与 124 一律进 SKIPPED**（判不了），绝不算绿。
VERDICT_BY_RC = {
    0: "GREEN",
    77: "SKIPPED",
    124: "SKIPPED",
}


def verdict_for(status: str, rc: int) -> str:
    if status == "NOT_RUN":
        return "NOT_RUN"
    if status == "BLOCKED":
        return "SKIPPED"
    return VERDICT_BY_RC.get(rc, "RED")


def load_readings(path: str) -> dict:
    if not path or path == "-" or not os.path.exists(path):
        return {}
    try:
        with open(path, "r", encoding="utf-8") as fh:
            data = json.load(fh)
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def caveats_for(name: str, rc: int, verdict: str, readings: dict) -> list:
    """把"工具自报但退出码没体现"的情况显式提出来（**不改判据，只补可见性**）。"""
    out = []
    if rc == 77:
        out.append("门禁自报「判不了」（SKIPPED）⇒ 不得视为通过")
    if rc == 124:
        out.append("超时 ⇒ 判不了（不得视为通过）")
    if readings.get("no_summary_line"):
        out.append("ctest 没有产出汇总行 ⇒ 一条测试都没跑（静默缺口，不得当作通过）")
    if readings.get("bench_zero_verdicts"):
        out.append("性能门禁自报「零判定」⇒ 未对任何套件作出判定"
                   "（不得当作性能达标的证据）")
    try:
        hits = int(readings.get("hits", 0))
    except (TypeError, ValueError):
        hits = 0
    if hits > 0:
        out.append("消毒器报告命中 %d 处 ⇒ 判红" % hits)
    if readings.get("fuzz_result") == "FAIL":
        out.append("模糊测试驱动自报 RESULT FAIL")
    if readings.get("fuzz_violations_total"):
        out.append("模糊测试记录到违规 %s 处" % readings["fuzz_violations_total"])
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="XGUI 本地流水线摘要生成器")
    ap.add_argument("--manifest", required=True)
    ap.add_argument("--json", dest="json_path", required=True)
    ap.add_argument("--text", dest="text_path", required=True)
    ap.add_argument("--meta", action="append", default=[])
    args = ap.parse_args(argv)

    meta = {}
    for item in args.meta:
        key, _, val = item.partition("=")
        if key:
            meta[key] = val

    steps = []
    totals = {"green": 0, "red": 0, "skipped": 0, "blocked": 0,
              "not_run": 0, "total": 0}
    try:
        with open(args.manifest, "r", encoding="utf-8") as fh:
            lines = fh.read().splitlines()
    except OSError as exc:
        print("[summarize] 读 manifest 失败：%s" % exc, file=sys.stderr)
        return 2

    for line in lines:
        if not line.strip():
            continue
        parts = line.split("\t")
        while len(parts) < 7:
            parts.append("")
        name, status, rc_s, dur_s, log, readings_path, caveat = parts[:7]
        try:
            rc = int(rc_s)
        except ValueError:
            rc = -1
        try:
            dur = int(dur_s)
        except ValueError:
            dur = 0
        verdict = verdict_for(status, rc)
        readings = load_readings(readings_path)
        cav = list(caveats_for(name, rc, verdict, readings))
        if caveat and caveat not in cav:
            cav.insert(0, caveat)
        step = {
            "name": name,
            "status": status,
            "rc": rc,
            "verdict": verdict,
            "duration_s": dur,
            "log": log,
            "readings": readings,
            "caveats": cav,
        }
        steps.append(step)
        totals["total"] += 1
        if status == "NOT_RUN":
            totals["not_run"] += 1
        elif status == "BLOCKED":
            totals["blocked"] += 1
            totals["skipped"] += 1
        elif verdict == "GREEN":
            totals["green"] += 1
        elif verdict == "SKIPPED":
            totals["skipped"] += 1
        else:
            totals["red"] += 1

    if totals["red"] > 0:
        status = "RED"
        exit_code = 1
    elif totals["skipped"] > 0:
        status = "GREEN_WITH_SKIPS"
        exit_code = 77
    else:
        status = "GREEN"
        exit_code = 0

    # ── 级联失败的显式标注 ────────────────────────────────────────────────
    # ctest 步判红、而**它的构型构建步**也判红 ⇒ 本步的失败多半是**级联**
    # （可执行文件没建出来 ⇒ ctest 报"找不到可执行文件"）⇒ 必须写明，
    # 否则复核者会去查测试代码，而真因在构建日志里。
    by_name = {s["name"]: s for s in steps}
    for s in steps:
        build_name = BUILD_STEP_OF.get(s["name"])
        if not build_name or s["verdict"] != "RED":
            continue
        build_step = by_name.get(build_name)
        if build_step and build_step["verdict"] in ("RED", "SKIPPED"):
            s["caveats"].append(
                "对应构型的构建步 %s 判红 ⇒ 本步的失败是**级联**"
                "（可执行文件缺失），真因见 %s 的日志"
                % (build_name, build_step["log"]))

    summary = {
        "schema": SCHEMA,
        "generated_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "meta": meta,
        "status": status,
        "exit_code": exit_code,
        "totals": totals,
        "steps": steps,
        "green_steps": [s["name"] for s in steps if s["verdict"] == "GREEN"],
        "red_steps": [s["name"] for s in steps if s["verdict"] == "RED"],
        "skipped_steps": [s["name"] for s in steps if s["verdict"] == "SKIPPED"],
        "not_run_steps": [s["name"] for s in steps if s["verdict"] == "NOT_RUN"],
    }

    try:
        with open(args.json_path, "w", encoding="utf-8", newline="\n") as fh:
            json.dump(summary, fh, ensure_ascii=False, indent=2, sort_keys=True)
            fh.write("\n")
    except OSError as exc:
        print("[summarize] 写 JSON 失败：%s" % exc, file=sys.stderr)
        return 2

    lines = [
        "schema=%s" % SCHEMA,
        "status=%s" % status,
        "exit_code=%d" % exit_code,
    ]
    for key in sorted(meta):
        lines.append("meta.%s=%s" % (key, meta[key]))
    for key in sorted(totals):
        lines.append("totals.%s=%d" % (key, totals[key]))
    for s in steps:
        base = "step.%s" % s["name"]
        lines.append("%s.status=%s" % (base, s["status"]))
        lines.append("%s.rc=%d" % (base, s["rc"]))
        lines.append("%s.verdict=%s" % (base, s["verdict"]))
        lines.append("%s.duration_s=%d" % (base, s["duration_s"]))
        for key in sorted(s["readings"]):
            lines.append("%s.readings.%s=%s" % (base, key, s["readings"][key]))
        for i, cav in enumerate(s["caveats"]):
            lines.append("%s.caveat.%d=%s" % (base, i, cav))
    try:
        with open(args.text_path, "w", encoding="utf-8", newline="\n") as fh:
            fh.write("\n".join(lines) + "\n")
    except OSError as exc:
        print("[summarize] 写文本失败：%s" % exc, file=sys.stderr)
        return 2

    print("exit_code=%d" % exit_code)
    return 0


if __name__ == "__main__":
    sys.exit(main())
