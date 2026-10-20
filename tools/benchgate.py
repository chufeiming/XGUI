#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G6：性能基线比对
#
#  规则：逐套件比对 `release` 构型下 `xgui_bench` 的输出与
#        `docs/BENCH/current-bench.txt`；**回退 > 15% 判红**。
#
#  两条抗噪纪律（见 txt/XGUI/13_性能基准与验收.md §4）：
#    1. 基线取**最小值**（bench 输出已按 min 给出）；
#    2. 套件自身离散度 > 5% ⇒ 该套件**不参与判定**，但在报告里显式标注
#       "不可信"——**不允许静默跳过**。
#
#  用法：
#      python3 tools/benchgate.py --record    # 记录基线
#      python3 tools/benchgate.py --check     # 门禁比对
# =============================================================================
"""XGUI 性能基线门禁（G6）。"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(REPO, "tools")
BASELINE = os.path.join(REPO, "docs", "BENCH", "current-bench.txt")

REGRESSION_LIMIT = 0.15  # 回退 15% 判红


def find_binary() -> str | None:
    """找 **release 构型**的基准二进制。

    ⚠ **绝不回退到 Debug 构建**：Debug 二进制的耗时比 release 慢数倍，
    拿它与 release 基线比较会得出"几十个百分点的假回退"——这正是
    「量具没说自己读的是哪个构建」的典型（本次实测踩中：清掉 build-release
    后，本函数静默回退到 build/xgui_bench，测出 -38.5% 的假回退）。
    ⇒ 找不到 release 二进制就报 SKIPPED（退出码 77），**不回退**。
    """
    for rel in ("build-release/xgui_bench", "build-release/tools/xgui_bench"):
        path = os.path.join(REPO, rel.replace("/", os.sep))
        if os.path.exists(path):
            return path
    return None


def run_bench() -> tuple[dict[str, float], dict[str, bool], str]:
    binary = find_binary()
    if binary is None:
        return {}, {}, ""
    proc = subprocess.run([binary], cwd=REPO, capture_output=True, text=True)
    out = proc.stdout or ""
    rates: dict[str, float] = {}
    trusted: dict[str, bool] = {}
    for line in out.splitlines():
        if line.startswith("#") or not line.strip():
            continue
        parts = line.split("\t")
        if len(parts) < 7:
            continue
        name = parts[0]
        try:
            rates[name] = float(parts[2])
        except ValueError:
            continue
        trusted[name] = parts[7].strip().lower() == "yes" if len(parts) > 7 else True
    return rates, trusted, out


def parse_baseline(text: str) -> dict[str, float]:
    rates: dict[str, float] = {}
    for line in text.splitlines():
        if line.startswith("#") or not line.strip():
            continue
        parts = line.split("\t")
        if len(parts) < 3:
            continue
        try:
            rates[parts[0]] = float(parts[2])
        except ValueError:
            continue
    return rates


def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI performance baseline gate (G6)")
    ap.add_argument("--record", action="store_true", help="record baseline")
    ap.add_argument("--check", action="store_true", help="compare against baseline")
    args = ap.parse_args()

    rates, trusted, raw = run_bench()
    if not rates:
        print("[benchgate] SKIPPED: 未找到 **release 构型**的 xgui_bench"
              "（需先 `bash tools/build_wsl.sh build release`）", file=sys.stderr)
        print("[benchgate] ⚠ 这是**已登记的门禁空洞**，不得视为通过；"
              "且**不得**回退到 Debug 构建取数（会得出假回退）。", file=sys.stderr)
        return 77  # ctest 的 SKIP 码（见 CMakeLists 的 SKIP_RETURN_CODE）

    if args.record:
        os.makedirs(os.path.dirname(BASELINE), exist_ok=True)
        with open(BASELINE, "w", encoding="utf-8", newline="\n") as f:
            f.write(raw)
        print(f"[benchgate] baseline recorded: {BASELINE} ({len(rates)} suites)")
        return 0

    if args.check:
        if not os.path.exists(BASELINE):
            print(f"[benchgate] FAIL: 基线不存在：{BASELINE}", file=sys.stderr)
            print("[benchgate] hint: 先跑一次 `python3 tools/benchgate.py --record`",
                  file=sys.stderr)
            return 1
        with open(BASELINE, encoding="utf-8") as f:
            base = parse_baseline(f.read())

        regressions = []
        skipped = []
        for name, cur in sorted(rates.items()):
            if name not in base:
                skipped.append(f"{name}: 基线无此套件（新增，跳过本轮判定）")
                continue
            if not trusted.get(name, True):
                skipped.append(f"{name}: 测量离散度 > 5%，**不可信**，本轮不参与判定")
                continue
            old = base[name]
            if old <= 0:
                skipped.append(f"{name}: 基线值非正，跳过")
                continue
            delta = (cur - old) / old
            flag = "REGRESSION" if delta < -REGRESSION_LIMIT else "ok"
            print(f"  {name}: {old:.0f} → {cur:.0f} ops/s  ({delta * 100:+.1f}%)  {flag}")
            if delta < -REGRESSION_LIMIT:
                regressions.append(f"{name}: 回退 {abs(delta) * 100:.1f}% "
                                   f"(> {REGRESSION_LIMIT * 100:.0f}%)")

        for s in skipped:
            print(f"  [skip] {s}")

        if regressions:
            print(f"[benchgate] FAIL: {len(regressions)} 个套件性能回退超阈", file=sys.stderr)
            for r in regressions:
                print(f"  {r}", file=sys.stderr)
            return 1
        print(f"[benchgate] OK: 无超阈回退（跳过 {len(skipped)} 项，原因已列明）")
        return 0

    ap.print_help()
    return 2


if __name__ == "__main__":
    sys.exit(main())
