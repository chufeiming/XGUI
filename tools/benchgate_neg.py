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
#  ── rev8（夹具升级）：自包含夹具**带真 CMakeCache.txt** ⇒ 三道产出者核验真被走到 ──
#
#  【为什么必须先升级夹具、再收紧规则（顺序不可颠倒）】
#    门禁的**产出者核验**（同源 / 构型 / 新鲜度）读的是 `<构建目录>/CMakeCache.txt`
#    ⇒ 旧夹具**不带**它 ⇒ 那三项**不可核验** ⇒ 旧契约下门禁**不阻断** ⇒
#    **"不同源 / 构型不对"这两条判据从未被测过**（判据的另一半是盲区）。
#    ⇒ 而 rev8 把"无 CMakeCache.txt"收紧为 **77（判不了）** ⇒ 旧夹具会被
#      **这条新规则打死** ⇒ **负例套件自己跑不了** ⇒ 门禁的自证能力归零。
#    ⇒ 所以：**先**把夹具做成**带真缓存的真夹具**，**后**收紧规则。
#
#  【升级后的效果（可验证）】
#    · 每个夹具的构建目录里都有 `CMakeCache.txt`（同源 + Release）⇒
#      **同源 / 构型 / 新鲜度三道校验真被走到**（不再只在"不可核验"分支打转）；
#    · "量具自证"那条负例**显式断言**输出里出现"产出者构建目录 /
#      CMAKE_BUILD_TYPE=Release / 产出者新鲜度"三行 ⇒ 升级**不是静默的**；
#    · 每个负例**独占**一个构建目录 ⇒ 夹具之间**互不串味**（一个场景写缓存、
#      另一个场景删缓存 ⇒ 判定不可复现）。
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
STATE = __STATE__                  # 轮次计数器（每轮 +1）⇒ 可造"逐轮不同"的读数
OPS_SEQ = __OPS_SEQ__              # 逐轮 ops/s（空 = 每轮都一样）
SPREAD_SEQ = __SPREAD_SEQ__        # 逐轮轮内离散度（空 = 恒为 1.00）


def round_index():
    n = 0
    if os.path.exists(STATE):
        with open(STATE) as f:
            n = int(f.read().strip() or "0")
    n += 1
    with open(STATE, "w") as f:
        f.write(str(n))
    return n


def main():
    n = round_index()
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
        if OPS_SEQ:
            ops = float(OPS_SEQ[(n - 1) % len(OPS_SEQ)])
        spread = 1.0
        if SPREAD_SEQ:
            spread = float(SPREAD_SEQ[(n - 1) % len(SPREAD_SEQ)])
        min_ns = int(iters * 1e9 / ops) if ops > 0 else 0
        med_ns = int(min_ns * 1.01)
        max_ns = int(min_ns * 1.02) if not SPREAD_SEQ else int(min_ns * (1.0 + spread / 100.0))
        trusted = "yes" if spread <= 5.0 else "NO"
        print("%s\\t%d\\t%.0f\\t%d\\t%d\\t%d\\t%.2f\\t%s"
              % (name, iters, ops, min_ns, med_ns, max_ns, spread, trusted))
    sys.stdout.flush()


main()
'''


def fake_bench_text(suites: list[tuple[str, int, float]], crash_after: int,
                    void_suite: str | None, state: str = "",
                    ops_seq: list[float] | None = None,
                    spread_seq: list[float] | None = None) -> str:
    return (FAKE_BENCH_TEMPLATE
            .replace("__SUITES__", repr(suites))
            .replace("__CRASH_AFTER__", str(crash_after))
            .replace("__VOID_SUITE__", repr(void_suite))
            .replace("__STATE__", repr(state))
            .replace("__OPS_SEQ__", repr(ops_seq or []))
            .replace("__SPREAD_SEQ__", repr(spread_seq or [])))


def fake_baseline_text(suites: list[tuple[str, int, float]],
                       spreads: list[float] | None = None) -> str:
    """假基线文件（与真基线**同格式** ⇒ 门禁的 parse_baseline_meta 真被走到）。

    ⚠ spread 固定 1.00 / trusted=yes ⇒ 基线自身是"干净"的 ⇒ 不会因为
    "基线录制时不干净"而把判定**掩盖**成跳过（那会掩盖真正的洞）。
    ⚠ `spreads` 给出时**逐套件**指定离散度 ⇒ 用来造"**部分**套件不可判定"
      的场景（判定覆盖率被压到下限以下 ⇒ 门禁必须报 77，而不是假绿）。
    """
    lines = ["# XGUI benchmark（负例用假基线）",
             "# suite\tsamples\top_per_sec\tmin_ns\tmedian_ns\tmax_ns\tspread_pct\ttrusted"]
    for i, (name, iters, ops) in enumerate(suites):
        spread = 1.00 if spreads is None else float(spreads[i])
        trusted = "yes" if spread <= 5.0 else "NO"
        min_ns = int(iters * 1e9 / ops)
        lines.append("%s\t%d\t%.0f\t%d\t%d\t%d\t%.2f\t%s"
                     % (name, iters, ops, min_ns, int(min_ns * 1.01),
                        int(min_ns * (1.0 + spread / 100.0)), spread, trusted))
    return "\n".join(lines) + "\n"


def bench_build_dir(binary: str) -> str:
    """假基准的 **CMake 构建目录**（与 `tools/benchgate.py` 的同名函数**同口径**）。

    ⚠ 必须与门禁**完全同口径** ⇒ 否则夹具写的 `CMakeCache.txt` 落错目录 ⇒
      门禁读不到 ⇒ 产出者核验**不可核验** ⇒ 夹具就白写了。
    """
    d = os.path.dirname(os.path.abspath(binary))
    if os.path.basename(d) == "tools":
        d = os.path.dirname(d)
    return d


def case_dir(tmp: str, name: str) -> str:
    """每个负例**独占**一个构建目录 ⇒ 夹具之间**互不串味**。

    ⚠ **为什么必须独占**：产出者核验读的是**构建目录里的** `CMakeCache.txt`
      ⇒ 共用一个目录 ⇒ 一个场景写缓存、另一个场景删缓存 ⇒ 互相污染 ⇒
      判定**不可复现**（负例失牙）。
    """
    d = os.path.join(tmp, name)
    os.makedirs(d, exist_ok=True)
    return d


def write_fake_bench(path: str, suites: list[tuple[str, int, float]],
                     crash_after: int, void_suite: str | None,
                     ops_seq: list[float] | None = None,
                     spread_seq: list[float] | None = None,
                     cmake_cache: bool = True,
                     cmake_home: str | None = None,
                     cmake_build_type: str = "Release") -> str:
    """写一份**假基准程序**；默认**同时**在它的构建目录里放一份**真**缓存。

    ⚠ **rev8 夹具升级**：默认 `cmake_cache=True` ⇒ 每个夹具都带
      `CMakeCache.txt`（同源 + Release）⇒ **同源 / 构型 / 新鲜度三道校验
      真被走到**（旧夹具不带 ⇒ 那三项**不可核验** ⇒ 判据的另一半是盲区）。
    ⚠ `cmake_cache=False` ⇒ **故意不带**缓存 ⇒ 专门用来验
      「无 `CMakeCache.txt` ⇒ 77（判不了）」这条新规则。
    """
    state = path + ".state"
    if os.path.exists(state):
        os.remove(state)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(fake_bench_text(suites, crash_after, void_suite, state,
                                ops_seq, spread_seq))
    os.chmod(path, 0o755)
    if cmake_cache:
        write_fake_cmake_cache(bench_build_dir(path),
                               REPO if cmake_home is None else cmake_home,
                               cmake_build_type)
    return path


def write_fake_baseline(path: str, suites: list[tuple[str, int, float]],
                        spreads: list[float] | None = None) -> str:
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(fake_baseline_text(suites, spreads))
    return path


def write_fake_cmake_cache(build_dir: str, home: str,
                           build_type: str = "Release") -> str:
    """在 `build_dir` 写一份 **CMakeCache.txt**（只放门禁真的读的那两项）。

    ⚠ **为什么需要它**：门禁的**产出者核验**（同源 / 构型 / 新鲜度）读的就是
      `<build_dir>/CMakeCache.txt` ⇒ 夹具不带它 ⇒ 那三项**不可核验** ⇒
      **测不到**"不同源 / 构型不对"这两条 ⇒ 这里**造**一份 ⇒ 让它们**真被走到**。
      ⇒ rev8 起，这条**从"只有两个用例带"升级为"每个夹具都带"**。
    ⚠ 只写**门禁真的读**的两项（`CMAKE_HOME_DIRECTORY` / `CMAKE_BUILD_TYPE`）
      ⇒ 夹具不依赖 CMake 的完整缓存格式。
    """
    os.makedirs(build_dir, exist_ok=True)
    path = os.path.join(build_dir, "CMakeCache.txt")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# 本文件由 tools/benchgate_neg.py 生成（负例夹具），"
                "**不要**手工维护。\n")
        f.write("CMAKE_HOME_DIRECTORY:INTERNAL=%s\n" % home)
        f.write("CMAKE_BUILD_TYPE:STRING=%s\n" % build_type)
    return path


def run_gate(bench: str, baseline: str, rounds: int = 3) -> tuple[int, str]:
    """跑一次门禁（降级口径），返回 (退出码, 全部输出)。"""
    proc = subprocess.run(
        [sys.executable, BENCHGATE, "--check", "--no-ab",
         "--rounds", str(rounds), "--bench-binary", bench, "--baseline", baseline],
        cwd=REPO, capture_output=True, text=True)
    return proc.returncode, (proc.stdout or "") + (proc.stderr or "")


def run_gate_ab(base_bin: str, bench: str, baseline: str,
                rounds: int = 3, guard_reject: bool = False,
                fp_base: str | None = None, fp_cur: str | None = None
                ) -> tuple[int, str]:
    """跑一次门禁的 **A/B 口径**（注入假基线版本二进制）。

    ⚠ **原出处（当时的原因，已不成立）**：本机无 git-lfs ⇒ `git worktree` 构造
      基线版本会失败 ⇒ A/B 口径在本机**降级**。故这里在**进程内**替换
      `ab_binary` / `ab_payload_guard`，直接走 A/B 的判定分支
      （不改 tools/benchgate.py 的任何行为）。
    ⚠ **现状订正（2026-10-23，负责人处置：全仓退出 Git LFS）**：worktree 构造
      **已实测通过**（`git worktree add` rc=0）⇒ 上面那条"本机降级"的理由
      **不再是事实**。但**注入的理由仍然成立、且更强**：本负例套件必须**自包含**
      ——不依赖 C++ 构建、不依赖 git worktree、不依赖任何一个真实套件 ⇒ 才能在
      任意机器上以固定读数验证判定分支。⇒ 注入**保留**，只订正其**理由**。
    ⚠ `fp_base` / `fp_cur`：**注入两侧的测量方法指纹** ⇒ 用来验证 D1 的
      **双向可判**（相同 ⇒ 输出**不得**说"不同"；不同 ⇒ 必须说"不同"）。
      ⇒ 这是"注入"而不是"造读数"：门禁的**比较逻辑**（真比较）仍被真走到。
    """
    import importlib.util
    spec = importlib.util.spec_from_file_location("benchgate_neg_bg", BENCHGATE)
    mod = importlib.util.module_from_spec(spec)
    sys.modules["benchgate_neg_bg"] = mod          # @dataclass 需要登记
    spec.loader.exec_module(mod)
    mod.ab_binary = lambda build="auto": (base_bin, "负例：注入的假基线版本")
    if guard_reject:
        # ⚠ 注入"**对照点不可比**"：可比性守卫拒掉**全部**共有套件
        #   （真实成因 = 对照点上的测量方法与当前工作树不同 ⇒ 两侧测的不是同一件事）。
        def _reject(sha, suites):
            return ({n: "基准载荷（%s）两侧不一致 ⇒ A/B 不可比" % n for n in suites}, "ok")
        mod.ab_payload_guard = _reject
    else:
        mod.ab_payload_guard = lambda sha, suites: ({}, "ok")
    if fp_base is not None:
        mod.producer_fingerprint_at = lambda sha, _v=fp_base: _v
    if fp_cur is not None:
        mod.producer_fingerprint = lambda _v=fp_cur: _v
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
    d = case_dir(tmp, "crash")
    bench = write_fake_bench(os.path.join(d, "xgui_bench"), SUITES, 3, None)
    baseline = write_fake_baseline(os.path.join(d, "base.txt"), SUITES)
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
    d = case_dir(tmp, "healthy")
    bench = write_fake_bench(os.path.join(d, "xgui_bench"), SUITES, 0, None)
    baseline = write_fake_baseline(os.path.join(d, "base.txt"), SUITES)
    rc, out = run_gate(bench, baseline)
    expect(rc == 0, "套件齐全 ⇒ 不得误红（rc=0），实际 rc=%d\n%s" % (rc, out))
    expect_not_in("REGRESSION", out, "套件齐全")
    expect_not_in("完全缺席", out, "套件齐全")
    expect_not_in("FAIL", out, "套件齐全")
    # ★ **夹具升级的可验证性**：产出者核验必须**真被走到**（不是"不可核验"分支）。
    #   ⚠ 没有这三条断言 ⇒ "夹具带了缓存"这件事就是**静默**的 ⇒ 哪天有人把
    #     缓存写歪了目录，门禁照样"通过"（不可核验 ⇒ 旧契约不阻断）⇒ 负例失牙。
    expect_in("产出者构建目录", out, "夹具升级：产出者核验必须真被走到")
    expect_in("CMAKE_HOME_DIRECTORY=", out, "夹具升级：同源必须真被核验")
    expect_in("CMAKE_BUILD_TYPE=Release", out, "夹具升级：构型必须真被核验")
    expect_in("产出者新鲜度", out, "夹具升级：新鲜度必须真被核验")
    return "套件齐全 ⇒ 不误红（rc=0，无 REGRESSION / 无缺席）＋ 产出者三道核验真被走到"


def case_renamed_absent(tmp: str) -> str:
    """**坏输入（改名/删除）**：进程**正常退出**但套件不在了 ⇒ 显式 skip + 处置提示。

    ⚠ 不得静默：输出里必须点名该套件，并给出"基线需重录"的处置提示。
    """
    fewer = [s for s in SUITES if s[0] != "g6_epsilon"]
    d = case_dir(tmp, "renamed")
    bench = write_fake_bench(os.path.join(d, "xgui_bench"), fewer, 0, None)
    baseline = write_fake_baseline(os.path.join(d, "base.txt"), SUITES)
    rc, out = run_gate(bench, baseline)
    expect(rc == 0, "改名 ⇒ 显式 skip（不是回退）⇒ rc=0，实际 rc=%d\n%s" % (rc, out))
    expect_in("g6_epsilon", out, "改名缺席")
    expect_in("基线需重录", out, "改名缺席")
    expect_in("完全缺席", out, "改名缺席")
    return "改名/删除 ⇒ 显式 skip + “基线需重录”处置提示（rc=0，但绝不静默）"


def case_new_suite(tmp: str) -> str:
    """**既有行为不回归**：当前有、基线没有 ⇒ 仍是"skip 并说明"。"""
    d = case_dir(tmp, "new_suite")
    bench = write_fake_bench(os.path.join(d, "xgui_bench"), SUITES, 0, None)
    baseline = write_fake_baseline(os.path.join(d, "base.txt"), SUITES[:3])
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
    d = case_dir(tmp, "void")
    bench = write_fake_bench(os.path.join(d, "xgui_bench"), SUITES, 0, "g6_gamma")
    baseline = write_fake_baseline(os.path.join(d, "base.txt"), SUITES)
    rc, out = run_gate(bench, baseline)
    expect(rc == 1, "作废 ⇒ 判红（rc=1），实际 rc=%d\n%s" % (rc, out))
    expect_in("g6_gamma", out, "作废")
    expect_in("-100.0%", out, "作废（应走既有的 100% 回退路径）")
    expect_in("REGRESSION", out, "作废")
    expect_not_in("g6_gamma: 库内基线有此套件", out, "作废（不应被当成缺席）")
    return "测量作废 ⇒ 仍走既有 100% 回退判红（rc=1，未被当成缺席）"


def case_ab_absent(tmp: str) -> str:
    """**A/B 口径**：基线版本有、当前版本完全缺席 ⇒ 同样必须显式判红。"""
    d = case_dir(tmp, "ab_absent")
    base_bin = write_fake_bench(os.path.join(d, "bench_ab_base"), SUITES, 0, None)
    cur_bin = write_fake_bench(os.path.join(d, "bench_ab_cur"), SUITES, 3, None)
    baseline = write_fake_baseline(os.path.join(d, "base.txt"), SUITES)
    rc, out = run_gate_ab(base_bin, cur_bin, baseline)
    expect(rc == 1, "A/B 口径 ⇒ 缺席必须判红（rc=1），实际 rc=%d\n%s" % (rc, out))
    expect_in("完全缺席", out, "A/B 缺席")
    expect_in("rc=139", out, "A/B 缺席")
    for name in ("g6_delta", "g6_epsilon"):
        expect_in(name, out, "A/B 缺席")
    return "A/B 口径 ⇒ 缺席同样显式判红（rc=1）"


def case_ab_incomparable_diagnosed(tmp: str) -> str:
    """**对照点不可比 ⇒ 必须看得见**：A/B 的可比性守卫拒掉**全部**套件时，
    门禁必须（a）**逐条打印拒绝原因**、（b）报 **77（不可判定）** 而不是 0（假绿）。

    ⚠ 这条是 rev5 的**回归锁**：rev4 把"早退"放在"逐条打印"**之前** ⇒
    对照点不可比时只报"一轮都没跑成"，**不打印任何一条原因** ⇒
    现场无从分辨是"跑不动"还是"测的不是同一件事"。
    """
    d = case_dir(tmp, "ab_incomparable")
    base_bin = write_fake_bench(os.path.join(d, "bench_incmp_base"), SUITES, 0, None)
    cur_bin = write_fake_bench(os.path.join(d, "bench_incmp_cur"), SUITES, 0, None)
    baseline = write_fake_baseline(os.path.join(d, "base.txt"), SUITES)
    rc, out = run_gate_ab(base_bin, cur_bin, baseline, guard_reject=True)
    expect(rc == 77,
           "对照点不可比 ⇒ 不可判定 ⇒ 必须报 77（不是 0 假绿），实际 rc=%d\n%s" % (rc, out))
    expect_in("不可比", out, "对照点不可比（逐条原因）")
    expect_in("对照点不可比", out, "对照点不可比（聚合诊断）")
    expect_not_in("REGRESSION", out, "对照点不可比（不可比不是回退）")
    return "对照点不可比 ⇒ 逐条打印原因 + 报 77（不可判定），不是假绿"


def case_record_uses_criterion_statistic(tmp: str) -> str:
    """**记录端写的就是判据端读的那个量**：`--record` 的 `spread_pct` 列必须是
    **各轮轮内离散度的中位数**（判据读的统计量），不是"典型轮的重构离散度"。

    ⚠ 夹具刻意造出"两者不等"的读数（逐轮 ops/s 与逐轮离散度都不同）：
       旧口径会记成 30.00%/NO，新口径记成 4.00%/yes ⇒ **有判别力**
       （若夹具只造一种读数，这条断言会恒真 ⇒ 负例失牙）。
    """
    # 三轮：min_ns = 100 / 200 / 300（ops/s 随之不同），离散度 = 4% / 30% / 4%
    ops_seq = [200000.0 * 1e9 / 100.0, 200000.0 * 1e9 / 200.0, 200000.0 * 1e9 / 300.0]
    d = case_dir(tmp, "record")
    bench = write_fake_bench(os.path.join(d, "xgui_bench"), SUITES, 0, None,
                              ops_seq=ops_seq, spread_seq=[4.0, 30.0, 4.0])
    out_path = os.path.join(d, "recorded_base.txt")
    proc = subprocess.run(
        [sys.executable, BENCHGATE, "--record", "--rounds", "3",
         "--bench-binary", bench, "--baseline", out_path],
        cwd=REPO, capture_output=True, text=True)
    expect(proc.returncode == 0,
           "--record 应当成功，实际 rc=%d\n%s" % (proc.returncode, proc.stdout))
    expect(os.path.exists(out_path), "--record 没有产出基线文件")
    with open(out_path, encoding="utf-8") as f:
        text = f.read()
    rows = [ln.split("\t") for ln in text.splitlines()
            if ln.strip() and not ln.startswith("#")]
    expect(bool(rows), "录出的基线文件里没有数据行")
    for row in rows:
        name = row[0]
        spread = float(row[6])
        trusted = row[7].strip()
        # 各轮离散度 = 4 / 30 / 4 ⇒ 中位数 = 4.00 ⇒ trusted 必为 yes
        expect(abs(spread - 4.0) < 1e-6,
               "%s 的 spread_pct 应为各轮轮内离散度的中位数 4.00，实际 %.2f" % (name, spread))
        expect(trusted == "yes",
               "%s 的 trusted 应由 4.00 ≤ 5%% 推出 yes，实际 %s" % (name, trusted))
    expect_in("producer_sha256", text, "基线文件必须自带测量方法指纹（可审计）")
    return "--record 的 spread 列 = 各轮轮内离散度的中位数（= 判据读的统计量）"


def case_zero_judgment_is_loud(tmp: str) -> str:
    """**零判定必须醒目**：所有套件都因"不可信"被跳过 ⇒ 门禁必须打印
    「⚠⚠ **零判定**」告警 ⇒ 不得静默报绿。

    ⚠ 退出码按**现行契约**为 **77**（"零判定"＝**判不了**，不是"通过"；
      改成 0 ⇒ ctest 记 Passed ⇒ 假绿）。
    """
    d = case_dir(tmp, "zero_judgment")
    bench = write_fake_bench(os.path.join(d, "xgui_bench"), SUITES, 0, None,
                              spread_seq=[30.0])
    baseline = write_fake_baseline(os.path.join(d, "base.txt"), SUITES)
    rc, out = run_gate(bench, baseline)
    expect(rc == 77, "零判定 ⇒ 退出码必须是 77（判不了，不是通过），实际 rc=%d\n%s" % (rc, out))
    expect_in("零判定", out, "零判定（必须醒目）")
    expect_not_in("REGRESSION", out, "零判定（不可信不是回退）")
    return "零判定 ⇒ 醒目告警 + rc=77（判不了；不假红，也不静默假绿）"


def case_coverage_floor_is_77(tmp: str) -> str:
    """**判定覆盖率不足 ⇒ 77**（"判不了"），**不得**报 0（假绿）。

    ⚠ 这是 rev7 的核心缺陷：**旧规则**只判 `judged > 0` ⇒ 只要**判了一个**
      套件就返回 0 ⇒ ctest 记 Passed ⇒ **假绿**。
    ⇒ 夹具刻意造出"**部分**套件可判定"：基线里 1 个套件干净（可判定）、
      其余的 `spread_pct=30%`（被"库内基线自身离散度 > 5%"拒掉 ⇒ 不可判定）
      ⇒ 覆盖率被压到下限以下 ⇒ 必须 **77**。
    ⚠ **双向对照**：同一份夹具、基线**全干净** ⇒ 覆盖率 100% ⇒ 必须 rc=0
      ⇒ 证明这条判据**有判别力**（不是恒红）。
    """
    d = case_dir(tmp, "coverage_floor")
    bench = write_fake_bench(os.path.join(d, "xgui_bench"), SUITES, 0, None)
    spreads = [1.00] + [30.00] * (len(SUITES) - 1)
    base_part = write_fake_baseline(os.path.join(d, "base_part.txt"),
                                     SUITES, spreads)
    rc, out = run_gate(bench, base_part)
    expect(rc == 77,
           "覆盖率不足 ⇒ 退出码必须是 77（判不了，不是通过），实际 rc=%d\n%s" % (rc, out))
    expect_in("判定覆盖率", out, "覆盖率不足（必须自报实测覆盖率）")
    expect_in("判定覆盖率不足", out, "覆盖率不足（必须点名这条判据）")
    expect_not_in("REGRESSION", out, "覆盖率不足（不可信不是回退 ⇒ 不假红）")
    # 双向对照：全干净的基线 ⇒ 覆盖率 100% ⇒ 必须 rc=0（否则这条判据恒红）
    base_clean = write_fake_baseline(os.path.join(d, "base_clean.txt"), SUITES)
    rc2, out2 = run_gate(bench, base_clean)
    expect(rc2 == 0,
           "基线全干净 ⇒ 覆盖率 100%% ⇒ 必须 rc=0，实际 rc=%d\n%s" % (rc2, out2))
    expect_not_in("判定覆盖率不足", out2, "全干净（不得误报覆盖率不足）")
    return "判定覆盖率不足 ⇒ 报 77（判不了，不是假绿）；全干净 ⇒ 仍 rc=0（有判别力）"


def case_producer_stale_is_77(tmp: str) -> str:
    """**产出者陈旧 ⇒ 77**（判不了），**不得**拿旧代码去比（更不得报 0）。

    ⚠ 夹具造一份 **CMakeCache.txt**（同源 + Release）⇒ 让"同源/构型"两项
      **可核验**；再把基准程序的 mtime 拨到**远古** ⇒ `tools/gatefresh.py`
      的新鲜度判据判它"陈旧" ⇒ 门禁必须报 **77**。
    ⚠ **双向对照**：mtime 拨回"现在" ⇒ 不陈旧 ⇒ 门禁照常判定 ⇒ rc=0
      ⇒ 证明这条判据**有判别力**（不是恒红）。
    """
    d = case_dir(tmp, "producer_stale")
    bench = write_fake_bench(os.path.join(d, "xgui_bench"), SUITES, 0, None)
    # ⚠ 缓存由 `write_fake_bench` **自动**写入（同源 + Release）⇒ 夹具升级后
    #   "同源 / 构型"两项**可核验** ⇒ 只剩"新鲜度"这一道要拨 mtime 去触发。
    baseline = write_fake_baseline(os.path.join(d, "base.txt"), SUITES)
    os.utime(bench, (1.0, 1.0))               # 远古 ⇒ 必然比源码旧
    rc, out = run_gate(bench, baseline)
    expect(rc == 77,
           "产出者陈旧 ⇒ 退出码必须是 77（判不了，不是通过），实际 rc=%d\n%s" % (rc, out))
    expect_in("陈旧", out, "产出者陈旧（必须点名成因）")
    expect_in("不是当前构建", out, "产出者陈旧（必须说清不是当前构建）")
    expect_not_in("REGRESSION", out, "产出者陈旧（陈旧不是回退 ⇒ 不假红）")
    os.utime(bench, None)                     # 拨回现在 ⇒ 不陈旧
    rc2, out2 = run_gate(bench, baseline)
    expect(rc2 == 0,
           "产出者不陈旧 ⇒ 门禁照常判定 ⇒ 必须 rc=0，实际 rc=%d\n%s" % (rc2, out2))
    expect_not_in("陈旧", out2, "产出者不陈旧（不得误报陈旧）")
    return "产出者陈旧 ⇒ 77（判不了，不是假绿）；不陈旧 ⇒ 仍 rc=0（有判别力）"


def case_producer_foreign_origin_is_77(tmp: str) -> str:
    """**产出者不同源 ⇒ 77**（它测的不是本仓的代码 ⇒ 判不了）。

    ⚠ `CMakeCache.txt` 的 `CMAKE_HOME_DIRECTORY` **不是本仓** ⇒ 门禁必须
      报 **77**（不是 0、不是 1）且**点名**「不同源」。
    ⚠ **双向对照**：指回本仓 ⇒ 不算不同源 ⇒ 必须 rc=0 ⇒ 有判别力。
    """
    d = case_dir(tmp, "producer_foreign")
    bench = write_fake_bench(os.path.join(d, "xgui_bench"), SUITES, 0, None)
    # ⚠ 缓存由 `write_fake_bench` 自动写入（同源）⇒ 这里**覆盖**成"别人家的仓"
    #   ⇒ 让"不同源"这一条**真被走到**。
    write_fake_cmake_cache(d, os.path.join(tmp, "someone-elses-repo"), "Release")
    baseline = write_fake_baseline(os.path.join(d, "base.txt"), SUITES)
    rc, out = run_gate(bench, baseline)
    expect(rc == 77,
           "产出者不同源 ⇒ 退出码必须是 77，实际 rc=%d\n%s" % (rc, out))
    expect_in("不同源", out, "产出者不同源（必须点名成因）")
    expect_not_in("REGRESSION", out, "产出者不同源（不是回退）")
    write_fake_cmake_cache(d, REPO, "Release")          # 双向对照：指回本仓
    rc2, out2 = run_gate(bench, baseline)
    expect(rc2 == 0,
           "产出者同源 ⇒ 必须 rc=0，实际 rc=%d\n%s" % (rc2, out2))
    expect_not_in("不同源", out2, "产出者同源（不得误报不同源）")
    return "产出者不同源 ⇒ 77；同源 ⇒ 仍 rc=0（有判别力）"


def case_no_cmake_cache_is_77(tmp: str) -> str:
    """**产出者无 `CMakeCache.txt` ⇒ 77**（判不了），**不得**报 0（假绿）。

    ⚠ **这是本轮收紧的那一条**：旧规则对"没有 `CMakeCache.txt`"**不阻断**
      （只打一行告警）⇒ 退出码仍是 **0** ⇒ ctest 记 "Passed" ⇒ 门禁编排记
      GREEN ⇒ **"同源 / 构型 / 新鲜度三项一项都没核验"被读成"性能达标"** ⇒
      **假绿**（与 rev6 消掉的「零判定 ⇒ 0」、rev7 消掉的「覆盖率不足 ⇒ 0」同族）。
    ⇒ 夹具**故意不带** `CMakeCache.txt` ⇒ 门禁必须报 **77** 且**点名**成因
      （"没有 CMakeCache.txt ⇒ 三项不可核验 ⇒ 判不了"）＋ 给出**可执行处置**。
    ⚠ **双向对照**：同一份夹具、**补上** `CMakeCache.txt`（同源 + Release）
      ⇒ 必须 rc=0 且**真正作出判定**（输出里有判定覆盖率行）⇒ 证明这条判据
      **有判别力**（不是恒 77）。
    ⚠ **不与"内容不对"混**：本用例只管"**文件确实不存在**"；"文件存在但
      缺 `CMAKE_HOME_DIRECTORY` / 构型不是 Release"⇒ 走既有的 77 分支。
    """
    d = case_dir(tmp, "no_cmake_cache")
    bench = write_fake_bench(os.path.join(d, "xgui_bench"), SUITES, 0, None,
                              cmake_cache=False)
    baseline = write_fake_baseline(os.path.join(d, "base.txt"), SUITES)
    rc, out = run_gate(bench, baseline)
    expect(rc == 77,
           "无 CMakeCache.txt ⇒ 退出码必须是 77（判不了，不是通过），实际 rc=%d\n%s"
           % (rc, out))
    expect_in("CMakeCache.txt", out, "无 CMakeCache（必须点名成因）")
    expect_in("判不了", out, "无 CMakeCache（必须说清是「判不了」）")
    expect_in("build release", out, "无 CMakeCache（必须给出可执行处置）")
    expect_not_in("REGRESSION", out, "无 CMakeCache（不可核验不是回退 ⇒ 不假红）")
    # 双向对照：补上缓存（同源 + Release + 新鲜）⇒ 必须照常判定 ⇒ rc=0
    write_fake_cmake_cache(d, REPO, "Release")
    rc2, out2 = run_gate(bench, baseline)
    expect(rc2 == 0,
           "有 CMakeCache（同源/Release/新鲜）⇒ 必须 rc=0，实际 rc=%d\n%s" % (rc2, out2))
    expect_in("判定覆盖率", out2, "有 CMakeCache（必须真正作出判定）")
    expect_not_in("没有 CMakeCache.txt", out2, "有 CMakeCache（不得误报无缓存）")
    return ("无 CMakeCache ⇒ 报 77（判不了，点名成因）；补上缓存 ⇒ 仍 rc=0 "
            "并真正作出判定（有判别力）")


def case_fingerprint_bidirectional(tmp: str) -> str:
    """**D1 双向**：两侧指纹**相同** ⇒ 输出**不得**说"不同"；**不同** ⇒ 必须说"不同"。

    ⚠ 旧实现里那句"⇒ 不同"是**写死**的 ⇒ 两侧指纹相同时它仍写"不同"
      （自相矛盾）⇒ **恒真断言** ⇒ 静默缺口。
    ⇒ 这里**注入**两侧的指纹值 ⇒ 两个方向都**真被走到**。
    """
    d = case_dir(tmp, "fingerprint")
    base_bin = write_fake_bench(os.path.join(d, "bench_fp_base"), SUITES, 0, None)
    cur_bin = write_fake_bench(os.path.join(d, "bench_fp_cur"), SUITES, 0, None)
    baseline = write_fake_baseline(os.path.join(d, "base.txt"), SUITES)
    # 方向 1：两侧**相同** ⇒ 输出**不得**出现「不同」
    _rc1, out1 = run_gate_ab(base_bin, cur_bin, baseline, guard_reject=True,
                              fp_base="FP_SAME", fp_cur="FP_SAME")
    expect_in("相同", out1, "指纹相同（必须说相同）")
    expect_not_in("不同", out1, "指纹相同（**不得**出现「不同」）")
    # 方向 2：两侧**不同** ⇒ 输出**必须**出现「不同」
    _rc2, out2 = run_gate_ab(base_bin, cur_bin, baseline, guard_reject=True,
                              fp_base="FP_BASE", fp_cur="FP_CUR")
    expect_in("不同", out2, "指纹不同（必须说不同）")
    return "指纹相同 ⇒ 输出不含「不同」；指纹不同 ⇒ 输出含「不同」（双向可判）"


CASES = [
    ("坏输入/崩溃⇒套件完全缺席⇒判红", case_crash_absent),
    ("量具自证/套件齐全⇒不误红", case_healthy_no_false_red),
    ("坏输入/改名⇒缺席⇒显式skip+处置提示", case_renamed_absent),
    ("既有/新增套件⇒仍skip并说明", case_new_suite),
    ("既有/测量作废⇒仍走100%回退判红", case_void_still_regression),
    ("A/B口径/缺席⇒同样显式判红", case_ab_absent),
    ("新/A/B对照点不可比⇒逐条原因+报77（不假绿）", case_ab_incomparable_diagnosed),
    ("新/--record写的spread列=判据读的统计量", case_record_uses_criterion_statistic),
    ("新/零判定⇒必须醒目告警（不得静默）", case_zero_judgment_is_loud),
    ("新/判定覆盖率不足⇒报77（部分判定≠通过）", case_coverage_floor_is_77),
    ("新/产出者陈旧⇒报77（不是旧代码的比值）", case_producer_stale_is_77),
    ("新/产出者不同源⇒报77（不是本仓的代码）", case_producer_foreign_origin_is_77),
    ("新/产出者无CMakeCache⇒报77（三项不可核验⇒判不了）", case_no_cmake_cache_is_77),
    ("新/测量方法指纹双向可判（相同不得说不同）", case_fingerprint_bidirectional),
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
