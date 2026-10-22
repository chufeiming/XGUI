#!/usr/bin/env python3
# =============================================================================
#  XGUI — G6 负例：门禁必须抓住"套件**完全缺席**"（引擎崩溃 ⇒ 盲区）
#
#  规则：把当前实测的 ops/s 与基线比对，**回退 > 15% 判红**。
#
#  ── 本脚本验的是什么 ────────────────────────────────────────────────────────
#  rev2 的门禁按"套件名集合求交"判定：
#      shared = set(base_suites) & set(cur_suites)      ← A/B 口径
#      for n in {当前各轮出现过的套件名}                 ← 降级口径
#  ⇒ **基线有、当前这一轮完全缺席**的套件**既无判定也无告警** ⇒ **静默丢弃**。
#  而"缺席"最常见的成因是**基准进程中途崩溃**（某个套件把进程弄挂）⇒
#  **引擎崩溃——最该被抓住的那类回归——恰好落在门禁的盲区里**。
#
#  ── 关键落点：`tools/benchgate.py` 的 `_run_binary` 必须**看见进程退出码** ──
#  rev2 只要"有输出"就当没事 ⇒ "部分测量"被当成"完整测量" ⇒ "缺席"因此
#  **无法被区分**出来。rev3 让非零退出码 = 部分测量，并把"缺席"变成显式判定：
#      · 基准进程**异常退出** ⇒ **判红**（引擎崩了就是回归）；
#      · 基准进程**正常退出** ⇒ 显式 **skip + "基线需重录"** 处置提示。
#
#  ── "缺席"与"作废"是两回事（本脚本分开验） ────────────────────────────────
#      · **作废**（不变量断言失败）：套件**仍在输出里**，数据行是 ops/s=0
#        ⇒ 走既有"100% 回退 ⇒ 判红"路径（**rev3 不动它**：实测它工作正常）；
#      · **缺席**：输出里**根本没有那一行** ⇒ rev2 静默丢弃 ⇒ rev3 显式判定。
#
#  用法：
#      python3 tools/benchgate_neg.py          # 跑全部负例（含量具自证）
#  退出码：0 = 全部通过；1 = 有负例失败；77 = 本机跑不了（需 POSIX 可执行脚本）
# =============================================================================
"""XGUI G6 负例验证脚本（自包含：自带假基准程序与合成基线，不依赖 C++ 构建）。"""

from __future__ import annotations

import contextlib
import io
import os
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BENCHGATE = os.path.join(REPO, "tools", "benchgate.py")

#: 负例用的套件（名字 / 迭代次数 / ops/s）。基线与"当前"用同一组值 ⇒
#: 任何判定差异都只可能来自"套件缺席 / 崩溃"，不会混入性能噪声。
SUITES = [
    ("g6_alpha", 200000, 100000000),
    ("g6_beta", 200000, 90000000),
    ("g6_gamma", 200000, 80000000),
    ("g6_delta", 200000, 70000000),
    ("g6_epsilon", 200000, 60000000),
]

#: 假基准程序（由本脚本生成，**不要**手工维护）。
#: 输出与 tools/Bench/Bench.cpp 的 printf **逐列同格式**：
#:   suite / samples / op_per_sec / min_ns / median_ns / max_ns / spread_pct / trusted
#: ⇒ 门禁的解析路径（发现二进制 → 跑 → 解析 → 比对 → 判定）**真被走到**。
FAKE_BENCH_TEMPLATE = '''#!/usr/bin/env python3
# 假基准程序（由 tools/benchgate_neg.py 生成，**不要**手工维护）。
import os
import sys

SUITES = __SUITES__
CRASH_AFTER = __CRASH_AFTER__      # 打印这么多行后异常退出（0 = 不崩）
VOID_SUITE = __VOID_SUITE__        # 该套件输出 ops/s=0 的行（模拟"测量作废"）


def main():
    filt = sys.argv[1] if len(sys.argv) > 1 else ""
    print("# XGUI benchmark")
    print("# samples=7 (min is the baseline value), warmup=2")
    print("# suite\\tsamples\\top_per_sec\\tmin_ns\\tmedian_ns\\tmax_ns\\tspread_pct\\ttrusted")
    shown = 0
    for name, iters, ops in SUITES:
        if filt and filt not in name:
            continue
        if CRASH_AFTER and shown >= CRASH_AFTER:
            # **模拟引擎崩溃**：进程在此挂掉 ⇒ 其后的套件**全部缺席**
            sys.stdout.flush()
            os._exit(139)
        shown += 1
        if name == VOID_SUITE:
            # **模拟测量作废**：不变量断言失败 ⇒ 数据行是 ops/s=0
            ops = 0.0
        min_ns = int(iters * 1e9 / ops) if ops > 0 else 0
        med_ns = int(min_ns * 1.01)
        max_ns = int(min_ns * 1.02)
        print("%s\\t%d\\t%.0f\\t%d\\t%d\\t%d\\t%.2f\\t%s"
              % (name, iters, ops, min_ns, med_ns, max_ns, 1.0, "yes"))
    sys.stdout.flush()


main()
'''


def fake_bench_text(suites: list[tuple[str, int, float]], crash_after: int,
                    void_suite: str | None) -> str:
    return (FAKE_BENCH_TEMPLATE
            .replace("__SUITES__", repr(suites))
            .replace("__CRASH_AFTER__", str(crash_after))
            .replace("__VOID_SUITE__", repr(void_suite)))


def fake_baseline_text(suites: list[tuple[str, int, float]]) -> str:
    """假基线文件（与真基线**同格式** ⇒ 门禁的 parse_baseline_meta 真被走到）。

    ⚠ spread 固定 1.00 / trusted=yes ⇒ 基线自身是"干净"的 ⇒ 不会因为
    "基线录制时不干净"而把判定**掩盖**成跳过（那会掩盖真正的洞）。
    """
    lines = ["# XGUI benchmark（负例用假基线）",
             "# suite\tsamples\top_per_sec\tmin_ns\tmedian_ns\tmax_ns\tspread_pct\ttrusted"]
    for name, iters, ops in suites:
        min_ns = int(iters * 1e9 / ops)
        lines.append("%s\t%d\t%.0f\t%d\t%d\t%d\t1.00\tyes"
                     % (name, iters, ops, min_ns, int(min_ns * 1.01), int(min_ns * 1.02)))
    return "\n".join(lines) + "\n"


def write_fake_bench(path: str, suites: list[tuple[str, int, float]],
                     crash_after: int, void_suite: str | None) -> str:
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(fake_bench_text(suites, crash_after, void_suite))
    os.chmod(path, 0o755)
    return path


def write_fake_baseline(path: str, suites: list[tuple[str, int, float]]) -> str:
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(fake_baseline_text(suites))
    return path


def run_gate(bench: str, baseline: str, rounds: int = 3) -> tuple[int, str]:
    """跑一次门禁（降级口径），返回 (退出码, 全部输出)。"""
    proc = subprocess.run(
        [sys.executable, BENCHGATE, "--check", "--no-ab",
         "--rounds", str(rounds), "--bench-binary", bench, "--baseline", baseline],
        cwd=REPO, capture_output=True, text=True)
    return proc.returncode, (proc.stdout or "") + (proc.stderr or "")


def run_gate_ab(base_bin: str, bench: str, baseline: str,
                rounds: int = 3) -> tuple[int, str]:
    """跑一次门禁的 **A/B 口径**（注入假基线版本二进制）。

    ⚠ 本机无 git-lfs ⇒ `git worktree` 构造基线版本会失败 ⇒ A/B 口径在本机
      **降级**。故这里在**进程内**替换 `ab_binary` / `ab_payload_guard`，
      直接走 A/B 的判定分支（不改 tools/benchgate.py 的任何行为）。
    """
    import importlib.util
    spec = importlib.util.spec_from_file_location("benchgate_neg_bg", BENCHGATE)
    mod = importlib.util.module_from_spec(spec)
    sys.modules["benchgate_neg_bg"] = mod          # @dataclass 需要登记
    spec.loader.exec_module(mod)
    mod.ab_binary = lambda build="auto": (base_bin, "负例：注入的假基线版本")
    mod.ab_payload_guard = lambda sha, suites: ({}, "ok")
    argv = sys.argv
    sys.argv = ["benchgate.py", "--check", "--rounds", str(rounds),
                "--bench-binary", bench, "--baseline", baseline]
    out, err = io.StringIO(), io.StringIO()
    try:
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = mod.main()
    finally:
        sys.argv = argv
    return rc, out.getvalue() + err.getvalue()


# ── 断言小工具 ───────────────────────────────────────────────────────────────
class CheckFailed(Exception):
    pass


def expect(cond: bool, msg: str) -> None:
    if not cond:
        raise CheckFailed(msg)


def expect_in(needle: str, haystack: str, what: str) -> None:
    if needle not in haystack:
        raise CheckFailed("%s：输出里找不到 %r\n--- 输出 ---\n%s" % (what, needle, haystack))


def expect_not_in(needle: str, haystack: str, what: str) -> None:
    if needle in haystack:
        raise CheckFailed("%s：输出里不该出现 %r\n--- 输出 ---\n%s" % (what, needle, haystack))


# ── 负例 ─────────────────────────────────────────────────────────────────────
def case_crash_absent(tmp: str) -> str:
    """**坏输入**：基准进程崩溃 ⇒ 崩点之后的套件**完全缺席** ⇒ 必须判红。"""
    bench = write_fake_bench(os.path.join(tmp, "bench_crash"), SUITES, 3, None)
    baseline = write_fake_baseline(os.path.join(tmp, "base_crash.txt"), SUITES)
    rc, out = run_gate(bench, baseline)
    expect(rc == 1, "崩溃 ⇒ 缺席 ⇒ 门禁必须判红（rc=1），实际 rc=%d\n%s" % (rc, out))
    expect_in("完全缺席", out, "崩溃缺席")
    expect_in("rc=139", out, "崩溃缺席")
    for name in ("g6_delta", "g6_epsilon"):
        expect_in(name, out, "崩溃缺席")
    expect_in("FAIL", out, "崩溃缺席")
    return "崩溃 ⇒ 缺席 ⇒ 判红（rc=1，缺席套件逐条点名）"


def case_healthy_no_false_red(tmp: str) -> str:
    """**量具自证**：套件齐全（同一份脚本、不崩）⇒ **不得**复现该现象、不得误红。"""
    bench = write_fake_bench(os.path.join(tmp, "bench_ok"), SUITES, 0, None)
    baseline = write_fake_baseline(os.path.join(tmp, "base_ok.txt"), SUITES)
    rc, out = run_gate(bench, baseline)
    expect(rc == 0, "套件齐全 ⇒ 不得误红（rc=0），实际 rc=%d\n%s" % (rc, out))
    expect_not_in("REGRESSION", out, "套件齐全")
    expect_not_in("完全缺席", out, "套件齐全")
    expect_not_in("FAIL", out, "套件齐全")
    return "套件齐全 ⇒ 不误红（rc=0，无 REGRESSION / 无缺席）"


def case_renamed_absent(tmp: str) -> str:
    """**坏输入（改名/删除）**：进程**正常退出**但套件不在了 ⇒ 显式 skip + 处置提示。

    ⚠ 不得静默：输出里必须点名该套件，并给出"基线需重录"的处置提示。
    """
    fewer = [s for s in SUITES if s[0] != "g6_epsilon"]
    bench = write_fake_bench(os.path.join(tmp, "bench_renamed"), fewer, 0, None)
    baseline = write_fake_baseline(os.path.join(tmp, "base_renamed.txt"), SUITES)
    rc, out = run_gate(bench, baseline)
    expect(rc == 0, "改名 ⇒ 显式 skip（不是回退）⇒ rc=0，实际 rc=%d\n%s" % (rc, out))
    expect_in("g6_epsilon", out, "改名缺席")
    expect_in("基线需重录", out, "改名缺席")
    expect_in("完全缺席", out, "改名缺席")
    return "改名/删除 ⇒ 显式 skip + “基线需重录”处置提示（rc=0，但绝不静默）"


def case_new_suite(tmp: str) -> str:
    """**既有行为不回归**：当前有、基线没有 ⇒ 仍是"skip 并说明"。"""
    bench = write_fake_bench(os.path.join(tmp, "bench_new"), SUITES, 0, None)
    baseline = write_fake_baseline(os.path.join(tmp, "base_new.txt"), SUITES[:3])
    rc, out = run_gate(bench, baseline)
    expect(rc == 0, "新增套件 ⇒ skip ⇒ rc=0，实际 rc=%d\n%s" % (rc, out))
    for name in ("g6_delta", "g6_epsilon"):
        expect_in(name, out, "新增套件")
        expect_in("基线无此套件", out, "新增套件")
    expect_not_in("REGRESSION", out, "新增套件")
    return "新增套件 ⇒ 仍 skip 并说明（rc=0，不误红）"


def case_void_still_regression(tmp: str) -> str:
    """**既有行为不回归**：测量**作废**（ops/s=0）⇒ 仍走既有的 100% 回退判红。

    ⚠ 这一条证明 rev3 **没有**动"作废"路径：作废的套件**仍在输出里** ⇒
    不算"缺席" ⇒ 不重复报，仍按 100% 回退判红。
    """
    bench = write_fake_bench(os.path.join(tmp, "bench_void"), SUITES, 0, "g6_gamma")
    baseline = write_fake_baseline(os.path.join(tmp, "base_void.txt"), SUITES)
    rc, out = run_gate(bench, baseline)
    expect(rc == 1, "作废 ⇒ 判红（rc=1），实际 rc=%d\n%s" % (rc, out))
    expect_in("g6_gamma", out, "作废")
    expect_in("-100.0%", out, "作废（应走既有的 100% 回退路径）")
    expect_in("REGRESSION", out, "作废")
    expect_not_in("g6_gamma: 库内基线有此套件", out, "作废（不应被当成缺席）")
    return "测量作废 ⇒ 仍走既有 100% 回退判红（rc=1，未被当成缺席）"


def case_ab_absent(tmp: str) -> str:
    """**A/B 口径**：基线版本有、当前版本完全缺席 ⇒ 同样必须显式判红。"""
    base_bin = write_fake_bench(os.path.join(tmp, "bench_ab_base"), SUITES, 0, None)
    cur_bin = write_fake_bench(os.path.join(tmp, "bench_ab_cur"), SUITES, 3, None)
    baseline = write_fake_baseline(os.path.join(tmp, "base_ab.txt"), SUITES)
    rc, out = run_gate_ab(base_bin, cur_bin, baseline)
    expect(rc == 1, "A/B 口径 ⇒ 缺席必须判红（rc=1），实际 rc=%d\n%s" % (rc, out))
    expect_in("完全缺席", out, "A/B 缺席")
    expect_in("rc=139", out, "A/B 缺席")
    for name in ("g6_delta", "g6_epsilon"):
        expect_in(name, out, "A/B 缺席")
    return "A/B 口径 ⇒ 缺席同样显式判红（rc=1）"


CASES = [
    ("坏输入/崩溃⇒套件完全缺席⇒判红", case_crash_absent),
    ("量具自证/套件齐全⇒不误红", case_healthy_no_false_red),
    ("坏输入/改名⇒缺席⇒显式skip+处置提示", case_renamed_absent),
    ("既有/新增套件⇒仍skip并说明", case_new_suite),
    ("既有/测量作废⇒仍走100%回退判红", case_void_still_regression),
    ("A/B口径/缺席⇒同样显式判红", case_ab_absent),
]


def main() -> int:
    if not os.path.exists(BENCHGATE):
        print("[benchgate_neg] FAIL: 找不到 %s" % BENCHGATE, file=sys.stderr)
        return 1
    if os.name == "nt":
        # 假基准程序是 POSIX 可执行脚本 ⇒ Windows 侧不具备条件。
        # ⚠ **显式打印**，免得没人知道这条负例没被验过（不得"跳过就算了"）。
        print("[benchgate_neg] ⚠ 本负例在 Windows 侧**未执行**"
              "（需要 POSIX 可执行脚本）—— 请在 WSL 侧跑。", file=sys.stderr)
        return 77
    tmp = tempfile.mkdtemp(prefix="benchgate-neg-")
    failed: list[tuple[str, str]] = []
    try:
        for title, fn in CASES:
            try:
                note = fn(tmp)
            except CheckFailed as exc:
                failed.append((title, str(exc)))
                print("[benchgate_neg] FAIL  %s" % title)
                print("    %s" % exc)
            else:
                print("[benchgate_neg] PASS  %s ⇒ %s" % (title, note))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    if failed:
        print("[benchgate_neg] FAIL: %d/%d 条负例未通过"
              % (len(failed), len(CASES)), file=sys.stderr)
        return 1
    print("[benchgate_neg] OK: %d 条负例全部通过" % len(CASES))
    return 0


if __name__ == "__main__":
    sys.exit(main())
