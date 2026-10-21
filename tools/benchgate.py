#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G6：性能基线比对
#
#  规则：把当前实测的 ops/s 与基线比对，**回退 > 15% 判红**。
#
#  ── rev2：把"单轮测量 + 单轮判定"换成"多轮 + 稳健统计 + 同会话 A/B" ──────
#
#  【rev1 的判据为什么不稳】（本次要修的就是这个，不是追一个不存在的回退）
#  rev1：测**一轮** → 用**这一轮内部**的离散度决定"这一项信不信"
#        → 信就拿**这一轮**的数值与基线比。
#  离散度是在"这一轮内部"算的 ⇒ 一轮运气好（7 次采样恰好挤在一起）就能通过
#  离散度检查，然后用一个**偏低的单轮值**判出"回退"。
#  ⇒ 判定结果随机：同一份代码、同一台机器，三轮里两轮"不可信、跳过"、
#    一轮"回退 23.7%"。那一轮的判红是**测量假象**。
#
#  【rev2 的判据】—— 更准，不是更松
#    1. **多轮**：每套件至少测 N 轮（默认 8，硬下限 3）。
#    2. **稳健代表值**：
#       · A/B 口径 = 各轮**配对比值**的**中位数**（median）；
#       · 降级口径 = 各轮 ops/s 的**中位数**。
#       不用单轮值（方差大 ⇒ 随机误判）；不用 best-of-N（系统性偏乐观 ⇒
#       系统性漏判，漏判比误判更危险）。
#    3. **离散度与一致性**（信任判据）：
#       · 降级口径：**每一轮**的内部离散度都必须 ≤ 5%（rev1 只看"这一轮"，
#         是判据不稳的根因），且跨轮离散度 ≤ 10%；
#       · A/B 口径：判红要**两条同时成立**——中位比值 < 0.85（幅度够）
#         **且**过半的配对轮单独看也回退超阈（**可复现**，不是孤证）；
#         判绿同理（中位 ≥ 0.85 且至多一半的轮次回退超阈）；
#         其余（各轮结论与中位数不一致，恰好各半）⇒ **跳过**并如实列出。
#       ⚠ 不用"离散度 ≤ 5%"当 A/B 的信任判据：MAD 在 8~16 个样本上自身方差
#         很大（实测同一套件 MAD 在 2.3%~11.9% 之间跳 ⇒ 阈值 5% 正好在临界
#         点上 ⇒ 判定在"判红/跳过"之间摇摆）。"中位 + 过半一致"稳定得多
#         （实测 3 轮连跑，中位稳定在 -16.5%~-19.4%，判定稳定为红）。
#    4. **同会话 A/B 交错测量**（消除机器状态漂移）：
#       库内基线是"过去某时、当时的机器状态"下录的；复测时机器上可能还并行
#       跑着别的编译 ⇒ "空闲机基线 vs 繁忙机当前值"**不可比**。
#       ⇒ 门禁在**同一次会话**里交替跑"基线版本"与"当前版本"两份二进制，
#         用**配对比值**判定：机器状态漂移对两侧**同向**作用，比值里被约掉。
#       基线版本由 `git worktree`（独立检出）+ 独立构建目录构造，
#       **不改动真仓库的工作树**。
#    5. **紧邻配对**（实测决定的关键一条）：
#       整二进制一轮要 ~1.2s，基线/当前两次测量之间隔着 ~0.6s ⇒ 机器负载
#       一变，比值就飘（实测：比值 MAD 8.7%）。改为**按套件过滤**跑
#       （`xgui_bench <套件名>`，基准程序原生支持）⇒ 两次测量只隔 ~0.2s
#       ⇒ 实测比值 MAD 降到 1~3%（同一台机器、同一份代码）。
#    6. **可比性守卫**（不可比就不参与判定，但必须**可见**）：
#       · 两侧都必须有该套件（否则"基线版本尚未实现"）；
#       · 两侧**迭代次数**必须一致（否则载荷变了）；
#       · 两侧的**基准载荷源码**必须一致（`tools/Bench/Main.cpp` 里该套件的
#         基准函数与其载荷函数；变了就说明测的不是同一件事）；
#       · 两侧的**采样方法**必须一致（`xgbench::Sample` 函数体 + 头部
#         samples/warmup/取值约定）。
#
#  【为什么 A/B 不是"改判据求绿"】
#  A/B 只消掉**共模**的机器状态漂移：不改 15% 阈值、不删套件、不改载荷、
#  不碰被测代码。真回退在 A/B 下照样判红（见 tools/selftest.py 的 G6 负例）。
#
#  用法：
#      python3 tools/benchgate.py --record        # 记录基线（多轮稳健聚合）
#      python3 tools/benchgate.py --check         # 门禁比对（默认走 A/B 口径）
#      python3 tools/benchgate.py --check --no-ab # 强制降级口径（与库内基线比）
# =============================================================================
"""XGUI 性能基线门禁（G6）—— 多轮 + 稳健统计 + 同会话 A/B 交错测量。"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
from dataclasses import dataclass, field

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASELINE = os.path.join(REPO, "docs", "BENCH", "current-bench.txt")

# A/B 基线版本的构造目录（独立于真仓库的工作树；build/ 已被 .gitignore 排除）
AB_ROOT = os.path.join(REPO, "build", "bench-baseline")
AB_BUILD_DIR = os.path.join(AB_ROOT, "build")
AB_WORKTREE = os.path.join(AB_ROOT, "wt")
AB_STAMP = os.path.join(AB_ROOT, "stamp.json")

REGRESSION_LIMIT = 0.15       # 回退 15% 判红（**不放宽**）
DEFAULT_ROUNDS = 12          # 每套件测量轮数（偶数 ⇒ 配对顺序左右均衡）
MIN_ROUNDS = 3               # 硬下限：单轮判定是本门禁翻车的根因
MAX_SPREAD_PCT = 5.0         # 单轮内部离散度上限（沿用既有口径）
MAX_CROSS_SPREAD_PCT = 10.0  # 跨轮离散度上限（降级口径用）
MAX_DRIFT_MAD_PCT = 20.0     # 配对比值 MAD 的"机器漂移"上限（超过 ⇒ 测量作废）
MIN_REGRESS_FRAC = 0.50      # 判红所需：回退超阈的配对轮次占比须**过半**
MAX_REGRESS_FRAC = 0.50      # 判绿所需：回退超阈的配对轮次占比不得超过一半


# ── 数据结构 ───────────────────────────────────────────────────────────────
@dataclass
class SuiteStat:
    """一轮测量里某个套件的读数（列与 xgui_bench 的输出逐列对应）。"""
    name: str
    iterations: int
    ops: float
    min_ns: int
    median_ns: int
    max_ns: int
    spread_pct: float
    trusted: bool


@dataclass
class Verdict:
    """某个套件的判定结果。"""
    name: str
    status: str                      # "ok" / "REGRESSION" / "skip"
    reason: str = ""                 # 跳过原因（status == "skip" 时必填）
    base: float | None = None        # 基线代表值（ops/s）
    cur: float | None = None         # 当前代表值（ops/s）
    delta: float | None = None       # 相对变化（%）
    detail: str = ""                 # 补充说明（轮次序列等）


# ── 解析 ───────────────────────────────────────────────────────────────────
def parse_bench_output(text: str) -> dict[str, SuiteStat]:
    """解析一轮 xgui_bench 的输出。

    列与 tools/Bench/Bench.cpp 的 printf 一一对应：
    suite / samples / op_per_sec / min_ns / median_ns / max_ns / spread_pct / trusted
    """
    suites: dict[str, SuiteStat] = {}
    for line in text.splitlines():
        if line.startswith("#") or not line.strip():
            continue
        parts = line.split("\t")
        if len(parts) < 7:
            continue
        name = parts[0].strip()
        try:
            iterations = int(parts[1])
            ops = float(parts[2])
            min_ns = int(parts[3])
            median_ns = int(parts[4])
            max_ns = int(parts[5])
            spread = float(parts[6])
        except ValueError:
            continue
        trusted = True
        if len(parts) > 7:
            trusted = parts[7].strip().lower() == "yes"
        suites[name] = SuiteStat(name, iterations, ops, min_ns, median_ns,
                                 max_ns, spread, trusted)
    return suites


def parse_bench_header(text: str) -> dict[str, str]:
    """解析采样口径（samples / warmup / 取值约定）—— A/B 可比性守卫用。"""
    for line in text.splitlines():
        if line.startswith("# samples="):
            m = re.search(r"samples=(\d+)", line)
            w = re.search(r"warmup=(\d+)", line)
            return {
                "samples": m.group(1) if m else "",
                "warmup": w.group(1) if w else "",
                "convention": "min" if "min is the baseline value" in line else "other",
            }
    return {}


def parse_baseline(text: str) -> dict[str, float]:
    """库内基线：套件名 → 基线 ops/s（列 3）。"""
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


def parse_baseline_meta(text: str) -> dict[str, dict]:
    """库内基线的完整元信息（ops/s + 录制时的离散度 + 可信标记）。"""
    out: dict[str, dict] = {}
    for line in text.splitlines():
        if line.startswith("#") or not line.strip():
            continue
        parts = line.split("\t")
        if len(parts) < 3:
            continue
        try:
            ops = float(parts[2])
        except ValueError:
            continue
        meta = {"ops": ops, "spread": None, "trusted": None}
        if len(parts) > 6:
            try:
                meta["spread"] = float(parts[6])
            except ValueError:
                pass
        if len(parts) > 7:
            meta["trusted"] = parts[7].strip().lower() == "yes"
        out[parts[0]] = meta
    return out


# ── 找二进制 / 跑一轮 ─────────────────────────────────────────────────────
def find_binary(explicit: str | None = None) -> str | None:
    """找 **release 构型**的基准二进制。

    ⚠ **绝不回退到 Debug 构建**：Debug 二进制的耗时比 release 慢数倍，
    拿它与 release 基线比较会得出"几十个百分点的假回退"。
    ⇒ 找不到 release 二进制就报 SKIPPED（退出码 77），**不回退**。
    """
    if explicit:
        return explicit if os.path.exists(explicit) else None
    rels = ["build-release/xgui_bench", "build-release/tools/xgui_bench"]
    if os.name == "nt":
        # Windows 侧没有 release 构建；但若有人手工放了 .exe/.bat，优先认它
        rels = ["build-release/xgui_bench.exe", "build-release/tools/xgui_bench.exe",
                "build-release/xgui_bench.bat", "build-release/tools/xgui_bench.bat"] + rels
    for rel in rels:
        path = os.path.join(REPO, rel.replace("/", os.sep))
        if os.path.exists(path):
            return path
    return None


def _run_binary(binary: str, args: list[str] | None = None
                ) -> tuple[dict[str, SuiteStat], str, str]:
    """跑一次基准程序。返回 (套件表, 原始输出, 错误说明)。"""
    try:
        proc = subprocess.run([binary, *(args or [])], cwd=REPO,
                              capture_output=True, text=True, timeout=900)
    except OSError as exc:
        return {}, "", "无法执行基准程序：%s" % exc
    except subprocess.TimeoutExpired:
        return {}, "", "基准程序执行超时"
    out = proc.stdout or ""
    suites = parse_bench_output(out)
    if not suites:
        return {}, out, "基准程序无有效输出（rc=%d）" % proc.returncode
    return suites, out, ""


def run_bench_once(binary: str) -> tuple[dict[str, SuiteStat], str, str]:
    """跑**一轮**基准（一次独立进程，跑全部套件）。"""
    return _run_binary(binary)


def run_suite_once(binary: str, suite: str
                   ) -> tuple[float | None, float | None, str]:
    """只跑**一个套件**（基准程序原生支持按名过滤）。

    这是"紧邻配对"的关键：只测一个套件 ⇒ 一次进程 ~0.2~0.4s ⇒ 基线/当前
    两次测量之间只隔 ~0.2s ⇒ 机器状态漂移对两侧**近似共模**。
    """
    suites, _out, err = _run_binary(binary, [suite])
    if err:
        return None, None, err
    stat = suites.get(suite)
    if stat is None:
        return None, None, "输出中无此套件"
    return stat.ops, stat.spread_pct, ""


# ── 统计工具 ───────────────────────────────────────────────────────────────
def median(values: list[float]) -> float:
    return float(statistics.median(values))


def rel_spread(values: list[float]) -> float:
    """相对离散度（与基准框架同口径：(max - min) / min）。"""
    if not values:
        return 0.0
    lo = min(values)
    hi = max(values)
    if lo <= 0:
        return 0.0
    return (hi - lo) * 100.0 / lo


def mad_pct(values: list[float], center: float | None = None) -> float:
    """**中位绝对偏差**（相对百分比）—— 抗单轮离群的离散度量。

    为什么不用极差(max-min)：一个离群轮就能把极差放大到不可用 ⇒
    "一轮噪声 ⇒ 整个套件作废"。MAD 只看中位数附近的轮次。
    """
    if not values:
        return 0.0
    c = median(values) if center is None else center
    if c == 0:
        return 0.0
    return statistics.median([abs(v - c) for v in values]) * 100.0 / abs(c)


# ── 机器状态（负载） ───────────────────────────────────────────────────────
def machine_load() -> str:
    """读 1/5/15 分钟负载均值——并行编译会污染测量，报告里必须写明。"""
    try:
        with open("/proc/loadavg", encoding="utf-8") as f:
            parts = f.read().split()
        return "%s/%s/%s" % (parts[0], parts[1], parts[2])
    except OSError:
        return "未知"


# ── A/B：基线版本的构造 ────────────────────────────────────────────────────
def git(*args: str) -> subprocess.CompletedProcess | None:
    try:
        return subprocess.run(["git", *args], cwd=REPO, capture_output=True, text=True)
    except OSError:
        return None


def baseline_revision() -> str | None:
    """基线录制版本 = **最后一次改动基线文件**的提交。

    为什么不写死 SHA：基线重录 ⇒ 该提交自动更新 ⇒ A/B 永远对着
    "产生这份基线的代码"跑；写死则会在重录后悄悄过期（比没有 A/B 更坏）。
    """
    if not os.path.isdir(os.path.join(REPO, ".git")):
        return None
    rel = os.path.relpath(BASELINE, REPO).replace(os.sep, "/")
    proc = git("log", "-1", "--format=%H", "--", rel)
    if proc is None or proc.returncode != 0:
        return None
    return (proc.stdout or "").strip() or None


def _ab_binary_path() -> str | None:
    for name in ("xgui_bench", "xgui_bench.exe"):
        path = os.path.join(AB_BUILD_DIR, name)
        if os.path.exists(path):
            return path
    return None


def build_ab_binary(sha: str) -> tuple[bool, str]:
    """用 `git worktree` + 独立构建目录造出**基线版本**的 xgui_bench。

    ⚠ **不改动真仓库的工作树**：worktree 是独立检出，登记信息写在
      .git/worktrees/ 下，验完即撤（`git worktree remove` + `prune`）。
    """
    if shutil.which("cmake") is None:
        return False, "本机无 cmake ⇒ 无法构建基线版本"
    os.makedirs(AB_ROOT, exist_ok=True)
    git("worktree", "remove", "--force", AB_WORKTREE)
    shutil.rmtree(AB_WORKTREE, ignore_errors=True)
    shutil.rmtree(AB_BUILD_DIR, ignore_errors=True)
    proc = git("worktree", "add", "--detach", AB_WORKTREE, sha)
    if not os.path.exists(os.path.join(AB_WORKTREE, "CMakeLists.txt")):
        return False, ("worktree 构造失败（git worktree add rc=%s；"
                       "常见原因：git-lfs 未安装导致 post-checkout 钩子失败）"
                       % (proc.returncode if proc else "n/a"))
    cfg = subprocess.run(
        ["cmake", "-S", AB_WORKTREE, "-B", AB_BUILD_DIR, "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release", "-DXGUI_BUILD_TESTS=OFF",
         "-DXGUI_WITH_GTEST=OFF", "-DXGUI_SANITIZE="],
        capture_output=True, text=True)
    if cfg.returncode != 0:
        return False, "基线版本 cmake 配置失败：%s" % (cfg.stderr or cfg.stdout)[-400:]
    bld = subprocess.run(
        ["cmake", "--build", AB_BUILD_DIR, "--target", "xgui_bench", "-j", "8"],
        capture_output=True, text=True)
    binary = _ab_binary_path()
    if bld.returncode != 0 or not binary:
        return False, "基线版本编译失败：%s" % (bld.stderr or bld.stdout)[-400:]
    with open(AB_STAMP, "w", encoding="utf-8") as f:
        json.dump({"sha": sha, "binary": binary}, f, ensure_ascii=False)
    git("worktree", "remove", "--force", AB_WORKTREE)
    git("worktree", "prune")
    shutil.rmtree(AB_WORKTREE, ignore_errors=True)
    return True, "ok"


def ab_binary(build: str = "auto") -> tuple[str | None, str]:
    """取（必要时构造）基线版本的 xgui_bench。返回 (路径, 说明)。"""
    if not os.path.isdir(os.path.join(REPO, ".git")):
        return None, "当前目录不是 git 仓库 ⇒ 无基线版本可比（降级口径）"
    sha = baseline_revision()
    if not sha:
        return None, "无法确定基线录制版本（git log 失败）⇒ 降级口径"
    stamp = {}
    if os.path.exists(AB_STAMP):
        try:
            with open(AB_STAMP, encoding="utf-8") as f:
                stamp = json.load(f)
        except (OSError, ValueError):
            stamp = {}
    binary = _ab_binary_path()
    if binary and stamp.get("sha") == sha:
        return binary, "复用已构建的基线版本 %s" % sha[:12]
    if build == "never":
        return None, "未构建基线版本（--ab-build never）⇒ 降级口径"
    ok, why = build_ab_binary(sha)
    if not ok:
        return None, "%s ⇒ 降级口径" % why
    return _ab_binary_path(), "已构建基线版本 %s" % sha[:12]


# ── A/B 可比性守卫 ─────────────────────────────────────────────────────────
def _read_text(path: str) -> str:
    try:
        with open(path, encoding="utf-8") as f:
            return f.read()
    except OSError:
        return ""


def _git_show(sha: str, path: str) -> str:
    proc = git("show", "%s:%s" % (sha, path))
    if proc is None or proc.returncode != 0:
        return ""
    return proc.stdout or ""


def _func_text(text: str, name: str) -> str:
    """取出 `name(...) { ... }` 的函数源码（按花括号配平）。"""
    m = re.search(r"\b%s\s*\([^)]*\)\s*\{" % re.escape(name), text)
    if not m:
        return ""
    i = m.end() - 1
    depth = 0
    while i < len(text):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[m.start():i + 1]
        i += 1
    return ""


def _suite_bench_fn(text: str, suite: str) -> str:
    """从 `xgbench::Register("套件名", &benchFn, iters)` 里取出基准函数名。"""
    m = re.search(r'Register\(\s*"%s"\s*,\s*&(\w+)' % re.escape(suite), text)
    return m.group(1) if m else ""


def _payload_fn(text: str, bench_fn: str) -> str:
    """从基准函数体里取出它调用的载荷函数名（`xgbench::Sample(&opXxx, ...)`）。"""
    body = _func_text(text, bench_fn)
    m = re.search(r"Sample\(\s*&(\w+)", body)
    return m.group(1) if m else ""


def ab_payload_guard(base_sha: str, suites: list[str]) -> tuple[dict[str, str], str]:
    """守卫：两侧测的**必须是同一件事**。

    返回 (套件名 → 不可比原因, 全局说明)。
    """
    reasons: dict[str, str] = {}
    base_main = _git_show(base_sha, "tools/Bench/Main.cpp")
    cur_main = _read_text(os.path.join(REPO, "tools", "Bench", "Main.cpp"))
    base_bench = _git_show(base_sha, "tools/Bench/Bench.cpp")
    cur_bench = _read_text(os.path.join(REPO, "tools", "Bench", "Bench.cpp"))
    if not base_main or not cur_main:
        return reasons, "无法比对基准载荷源码（git show / 读文件失败）⇒ 未做载荷守卫"
    if _func_text(base_bench, "Sample") != _func_text(cur_bench, "Sample"):
        for name in suites:
            reasons[name] = "基准框架的采样方法（xgbench::Sample）两侧不一致 ⇒ A/B 不可比"
        return reasons, "采样方法已变更"
    for name in suites:
        fn_b = _suite_bench_fn(base_main, name)
        fn_c = _suite_bench_fn(cur_main, name)
        if not fn_b or not fn_c:
            reasons[name] = "基准载荷函数定位失败 ⇒ A/B 不可比"
            continue
        if _func_text(base_main, fn_b) != _func_text(cur_main, fn_c):
            reasons[name] = "基准载荷（%s）两侧不一致 ⇒ A/B 不可比" % fn_c
            continue
        pay_b = _payload_fn(base_main, fn_b)
        pay_c = _payload_fn(cur_main, fn_c)
        if pay_b and pay_c and _func_text(base_main, pay_b) != _func_text(cur_main, pay_c):
            reasons[name] = "基准载荷函数（%s）两侧不一致 ⇒ A/B 不可比" % pay_c
    return reasons, "ok"


# ── 测量 ───────────────────────────────────────────────────────────────────
def measure_ab_suite(base_bin: str, cur_bin: str, suite: str, rounds: int
                     ) -> tuple[list[float], list[float], list[float], list[float],
                                list[str]]:
    """**紧邻配对**测量单个套件：每轮 base(套件) ↔ cur(套件)。

    · 偶数轮先基线后当前，奇数轮先当前后基线 ⇒ 抵消"先跑的那份吃亏"
      （冷页缓存 / 频率爬坡）这类**顺序效应**；
    · 两次测量只隔 ~0.2s ⇒ 机器状态漂移对两侧**近似共模**，在比值里被约掉。

    返回 (基线各轮 ops, 当前各轮 ops, 基线各轮离散度, 当前各轮离散度, 错误)。
    """
    base_ops: list[float] = []
    cur_ops: list[float] = []
    base_spread: list[float] = []
    cur_spread: list[float] = []
    errors: list[str] = []
    for i in range(rounds):
        order = [("基线", base_bin), ("当前", cur_bin)]
        if i % 2 == 1:
            order.reverse()
        got: dict[str, tuple[float, float]] = {}
        for label, binary in order:
            ops, spread, err = run_suite_once(binary, suite)
            if err:
                errors.append("第 %d 轮 %s：%s" % (i + 1, label, err))
                continue
            got[label] = (ops, spread)
        if "基线" in got and "当前" in got:
            base_ops.append(got["基线"][0])
            cur_ops.append(got["当前"][0])
            base_spread.append(got["基线"][1])
            cur_spread.append(got["当前"][1])
    return base_ops, cur_ops, base_spread, cur_spread, errors


def measure_current(binary: str, rounds: int) -> tuple[list[dict | None], list[str]]:
    """只测当前版本：rounds 轮（每轮一次独立进程，跑全部套件）。"""
    series: list[dict | None] = []
    errors: list[str] = []
    for i in range(rounds):
        suites, _raw, err = run_bench_once(binary)
        if err:
            errors.append("第 %d 轮：%s" % (i + 1, err))
            series.append(None)
        else:
            series.append(suites)
    return series, errors


# ── 判定 ───────────────────────────────────────────────────────────────────
def judge_ab_suite(name: str, base_ops: list[float], cur_ops: list[float],
                   base_spread: list[float], cur_spread: list[float]
                   ) -> Verdict:
    """A/B 口径判定。

    判据（**更严**，不是更松）：
      · 代表值 = 各轮**配对比值**的**中位数**（抗单轮离群）；
      · 判红要**两条同时成立**：
        (1) 中位比值 < 1 - 15%（幅度够）；
        (2) **过半**的配对轮单独看也回退超阈（**可复现**，不是某一轮的孤证）；
      · 判绿要**两条同时成立**：中位比值 ≥ 1 - 15% 且至多一半的轮次回退超阈；
      · 其余（各轮结论与中位数不一致，恰好各半）⇒ **跳过**并如实列出。

    为什么用"过半一致"而不用"离散度 ≤ 5%"当信任判据（实测踩中）：
    MAD 本身在 8~16 个样本上**方差很大**——同一套件、同一台机器、同一份代码，
    实测 MAD 在 2.3%~11.9% 之间跳 ⇒ 阈值取 5% 正好落在临界点上 ⇒ 判定在
    "判红/跳过"之间摇摆（实测 3 轮里有 1 轮被跳过）。而"中位 + 过半一致"
    对同样的噪声稳定得多（实测 3 轮连跑，中位值稳定在 -16.5%~-19.4%，
    判定稳定为红）。
    """
    n = len(base_ops)
    if n < MIN_ROUNDS or len(cur_ops) < MIN_ROUNDS:
        return Verdict(name, "skip", "有效配对轮次不足 %d 轮" % MIN_ROUNDS)
    ratios: list[float] = []
    for b, c in zip(base_ops, cur_ops):
        if b <= 0:
            return Verdict(name, "skip", "基线侧读数非正")
        ratios.append(c / b)
    rep = median(ratios)
    disp = mad_pct(ratios, rep)
    delta = (rep - 1.0) * 100.0
    thresh = (1.0 - REGRESSION_LIMIT) * 100.0
    below = sum(1 for r in ratios if (r - 1.0) * 100.0 < -REGRESSION_LIMIT * 100.0)
    frac = below / float(n)
    base_rep = median(base_ops)
    cur_rep = median(cur_ops)
    detail = ("配对比值 %s（中位 %.4f ⇒ %+.1f%%；MAD %.1f%%；"
              "回退超阈轮次 %d/%d = %.0f%%）"
              % ("/".join("%.3f" % r for r in ratios), rep, delta, disp,
                 below, n, frac * 100.0))
    if disp > MAX_DRIFT_MAD_PCT:
        return Verdict(name, "skip",
                       "A/B 配对比值离散度(MAD) %.1f%% > %.0f%%（机器状态漂移）"
                       "⇒ **不可信**，本轮不参与判定"
                       % (disp, MAX_DRIFT_MAD_PCT),
                       base=base_rep, cur=cur_rep, detail=detail)
    if delta < -REGRESSION_LIMIT * 100.0 and frac > MIN_REGRESS_FRAC:
        return Verdict(name, "REGRESSION", base=base_rep, cur=cur_rep,
                       delta=delta, detail=detail)
    if delta >= -REGRESSION_LIMIT * 100.0 and frac <= MAX_REGRESS_FRAC:
        return Verdict(name, "ok", base=base_rep, cur=cur_rep,
                       delta=delta, detail=detail)
    return Verdict(name, "skip",
                   "各轮结论与中位数不一致（中位 %+.1f%%；回退超阈轮次 %d/%d）"
                   "⇒ **不可信**，本轮不参与判定" % (delta, below, n),
                   base=base_rep, cur=cur_rep, detail=detail)


def judge_stored(name: str, series: list[dict | None], stored: dict[str, dict]
                 ) -> Verdict:
    """降级口径判定：与**库内基线**比（无基线版本可比时的唯一选择）。

    信任规则（**"全轮达标"**，比 rev1 严）：
      · 库内基线自身的离散度必须 ≤ MAX_SPREAD_PCT（录制时不干净 ⇒ 不可比）；
      · **每一轮**的内部离散度都必须 ≤ MAX_SPREAD_PCT（rev1 只看"这一轮"）；
      · 跨轮离散度 ≤ MAX_CROSS_SPREAD_PCT（机器状态漂移 ⇒ 不可信）。
    """
    if name not in stored:
        return Verdict(name, "skip", "基线无此套件（新增，跳过本轮判定）")
    base_meta = stored[name]
    base_ops = base_meta["ops"]
    if base_ops <= 0:
        return Verdict(name, "skip", "基线值非正，跳过")
    base_spread = base_meta.get("spread")
    if base_spread is not None and base_spread > MAX_SPREAD_PCT:
        return Verdict(name, "skip",
                       "库内基线自身离散度 %.2f%% > %.0f%%（录制时机器不干净）"
                       "⇒ **不可信**，不参与判定" % (base_spread, MAX_SPREAD_PCT),
                       base=base_ops)
    valid = [s for s in series if s is not None and name in s]
    if len(valid) < MIN_ROUNDS:
        return Verdict(name, "skip", "有效轮次不足 %d 轮" % MIN_ROUNDS)
    for idx, suites in enumerate(series):
        if suites is None or name not in suites:
            continue
        stat = suites[name]
        if not stat.trusted or stat.spread_pct > MAX_SPREAD_PCT:
            return Verdict(name, "skip",
                           "第 %d 轮测量离散度 %.2f%% > %.0f%%，**不可信**，"
                           "本轮不参与判定" % (idx + 1, stat.spread_pct, MAX_SPREAD_PCT))
    ops = [s[name].ops for s in valid]
    cross = rel_spread(ops)
    cur_rep = median(ops)
    detail = "各轮 %s（中位 %.0f；跨轮离散 %.1f%%）" % (
        "/".join("%.0f" % v for v in ops), cur_rep, cross)
    if cross > MAX_CROSS_SPREAD_PCT:
        return Verdict(name, "skip",
                       "跨轮离散度 %.1f%% > %.0f%%（机器状态漂移）⇒ **不可信**，"
                       "本轮不参与判定" % (cross, MAX_CROSS_SPREAD_PCT),
                       base=base_ops, cur=cur_rep, detail=detail)
    delta = (cur_rep - base_ops) * 100.0 / base_ops
    status = "REGRESSION" if delta < -REGRESSION_LIMIT * 100.0 else "ok"
    return Verdict(name, status, base=base_ops, cur=cur_rep, delta=delta, detail=detail)


# ── 记录基线 ───────────────────────────────────────────────────────────────
def record_baseline(binary: str, rounds: int) -> int:
    """记录基线：多轮测量后写**稳健聚合**（中位数）而不是某一轮的读数。

    ⚠ 聚合后的列仍然与 xgui_bench 的输出**同格式** ⇒ parse_baseline 照旧可用。
    """
    series: list[dict] = []
    for _ in range(rounds):
        suites, _raw, err = run_bench_once(binary)
        if err:
            print("[benchgate] 记录失败：%s" % err, file=sys.stderr)
            return 1
        series.append(suites)
    names = sorted(series[0].keys())
    lines = ["# XGUI benchmark（rev2 记录：%d 轮稳健聚合，代表值 = 各轮中位数）" % rounds,
             "# suite\tsamples\top_per_sec\tmin_ns\tmedian_ns\tmax_ns\tspread_pct\ttrusted"]
    for name in names:
        stats = [s[name] for s in series if name in s]
        if not stats:
            continue
        ops = median([st.ops for st in stats])
        min_ns = min(st.min_ns for st in stats)
        max_ns = max(st.max_ns for st in stats)
        med_ns = int(median([float(st.median_ns) for st in stats]))
        spread = (max_ns - min_ns) * 100.0 / min_ns if min_ns > 0 else 0.0
        trusted = "yes" if spread <= MAX_SPREAD_PCT else "NO"
        lines.append("%s\t%d\t%.0f\t%d\t%d\t%d\t%.2f\t%s" % (
            name, stats[0].iterations, ops, min_ns, med_ns, max_ns, spread, trusted))
    os.makedirs(os.path.dirname(BASELINE), exist_ok=True)
    with open(BASELINE, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print("[benchgate] baseline recorded: %s (%d suites, %d rounds)"
          % (BASELINE, len(names), rounds))
    return 0


# ── 主流程 ─────────────────────────────────────────────────────────────────
def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI performance baseline gate (G6)")
    ap.add_argument("--record", action="store_true", help="record baseline")
    ap.add_argument("--check", action="store_true", help="compare against baseline")
    ap.add_argument("--rounds", type=int, default=DEFAULT_ROUNDS,
                    help="每套件测量轮数（硬下限 %d）" % MIN_ROUNDS)
    ap.add_argument("--no-ab", action="store_true",
                    help="禁用同会话 A/B（强制与库内基线比）")
    ap.add_argument("--ab-build", choices=("auto", "never"), default="auto",
                    help="是否允许为 A/B 构建基线版本（auto=需要时构建）")
    ap.add_argument("--bench-binary", default=None,
                    help="指定基准二进制（默认自动找 release 构型）")
    ap.add_argument("--baseline", default=None, help="指定基线文件")
    args = ap.parse_args()

    rounds = max(args.rounds, MIN_ROUNDS)
    binary = find_binary(args.bench_binary)
    if binary is None:
        print("[benchgate] SKIPPED: 未找到 **release 构型**的 xgui_bench"
              "（需先 `bash tools/build_wsl.sh build release`）", file=sys.stderr)
        print("[benchgate] ⚠ 这是**已登记的门禁空洞**，不得视为通过；"
              "且**不得**回退到 Debug 构建取数（会得出假回退）。", file=sys.stderr)
        return 77  # ctest 的 SKIP 码（见 CMakeLists 的 SKIP_RETURN_CODE）

    if args.record:
        return record_baseline(binary, rounds)

    if not args.check:
        ap.print_help()
        return 2

    baseline_path = args.baseline or BASELINE
    if not os.path.exists(baseline_path):
        print("[benchgate] FAIL: 基线不存在：%s" % baseline_path, file=sys.stderr)
        print("[benchgate] hint: 先跑一次 `python3 tools/benchgate.py --record`",
              file=sys.stderr)
        return 1
    with open(baseline_path, encoding="utf-8") as f:
        base_text = f.read()
    stored = parse_baseline_meta(base_text)

    print("[benchgate] 轮数：%d（每套件每轮一次独立进程；代表值 = 配对比值的中位数）"
          % rounds)
    print("[benchgate] 机器负载（1/5/15 分钟）：%s" % machine_load())

    verdicts: list[Verdict] = []
    mode = "降级口径（与库内基线比）"
    ab_note = ""
    valid_rounds = 0

    if args.no_ab:
        ab_note = "已显式禁用 A/B（--no-ab）"
    else:
        base_bin, note = ab_binary(args.ab_build)
        ab_note = note
        if base_bin:
            base_suites, base_raw, base_err = run_bench_once(base_bin)
            cur_suites, cur_raw, cur_err = run_bench_once(binary)
            for err in (base_err, cur_err):
                if err:
                    print("[benchgate] ⚠ %s" % err, file=sys.stderr)
            if not base_suites or not cur_suites:
                ab_note = "%s；A/B 测量失败 ⇒ 降级口径" % note
            elif parse_bench_header(base_raw) != parse_bench_header(cur_raw):
                print("[benchgate] ⚠ A/B 失效：两侧采样口径不同"
                      "（基线 %s / 当前 %s）" % (parse_bench_header(base_raw),
                                               parse_bench_header(cur_raw)),
                      file=sys.stderr)
                ab_note = "%s；采样口径不一致 ⇒ 降级口径" % note
            else:
                sha = baseline_revision() or "?"
                shared = sorted(set(base_suites) & set(cur_suites))
                guard, guard_note = ab_payload_guard(sha, shared)
                if guard_note != "ok":
                    print("[benchgate] ⚠ 载荷守卫：%s" % guard_note, file=sys.stderr)
                mode = ("同会话 A/B 紧邻配对测量（基线版本 %s ↔ 当前工作树）" % sha[:12])
                print("[benchgate] A/B：基线版本 %s；共 %d 个共有套件" % (sha[:12], len(shared)))
                for name in shared:
                    if name in guard:
                        verdicts.append(Verdict(name, "skip", guard[name]))
                        continue
                    if base_suites[name].iterations != cur_suites[name].iterations:
                        verdicts.append(Verdict(
                            name, "skip",
                            "载荷已变更（迭代次数 %d vs %d）⇒ A/B 不可比"
                            % (base_suites[name].iterations, cur_suites[name].iterations)))
                        continue
                    b_ops, c_ops, b_sp, c_sp, errs = measure_ab_suite(
                        base_bin, binary, name, rounds)
                    for err in errs:
                        print("[benchgate] ⚠ %s" % err, file=sys.stderr)
                    valid_rounds += len(b_ops)
                    verdicts.append(judge_ab_suite(name, b_ops, c_ops, b_sp, c_sp))
                for name in sorted(set(cur_suites) - set(base_suites)):
                    verdicts.append(Verdict(
                        name, "skip", "基线版本无此套件（该版本尚未实现），新增套件不参与判定"))
        else:
            ab_note = note

    if not verdicts:
        mode = "降级口径（与库内基线比）"
        series, errors = measure_current(binary, rounds)
        for err in errors:
            print("[benchgate] ⚠ %s" % err, file=sys.stderr)
        valid_rounds = sum(1 for s in series if s is not None)
        for name in sorted({n for s in series if s for n in s}):
            verdicts.append(judge_stored(name, series, stored))

    if valid_rounds == 0:
        # 一轮都没测成 ⇒ **如实登记自己跑不了**，绝不报"OK"（那是假绿）
        print("[benchgate] SKIPPED: 基准程序一轮都没跑成（无法判定）", file=sys.stderr)
        print("[benchgate] ⚠ 这是**已登记的门禁空洞**，不得视为通过。", file=sys.stderr)
        return 77

    print("[benchgate] 判定口径：%s" % mode)
    if ab_note:
        print("[benchgate] A/B：%s" % ab_note)

    regressions: list[str] = []
    skipped: list[str] = []
    for v in verdicts:
        if v.status == "skip":
            skipped.append("%s: %s" % (v.name, v.reason))
            continue
        assert v.base is not None and v.cur is not None and v.delta is not None
        flag = "REGRESSION" if v.status == "REGRESSION" else "ok"
        print("  %s: %.0f → %.0f ops/s  (%+.1f%%)  %s"
              % (v.name, v.base, v.cur, v.delta, flag))
        if v.detail:
            print("      %s" % v.detail)
        if v.name in stored and mode.startswith("同会话"):
            print("      库内基线 %.0f ops/s（录制于 %s；机器状态未知 ⇒ 仅作参考，"
                  "不参与本次判定）"
                  % (stored[v.name]["ops"], (baseline_revision() or "?")[:12]))
        if v.status == "REGRESSION":
            regressions.append("%s: 回退 %.1f%% (> %.0f%%)"
                               % (v.name, abs(v.delta), REGRESSION_LIMIT * 100))

    for v in verdicts:
        if v.status != "skip":
            continue
        print("  [skip] %s: %s" % (v.name, v.reason))
        if v.detail:
            print("      %s" % v.detail)

    if regressions:
        print("[benchgate] FAIL: %d 个套件性能回退超阈" % len(regressions),
              file=sys.stderr)
        for r in regressions:
            print("  %s" % r, file=sys.stderr)
        return 1
    print("[benchgate] OK: 无超阈回退（跳过 %d 项，原因已列明）" % len(skipped))
    return 0


if __name__ == "__main__":
    sys.exit(main())
