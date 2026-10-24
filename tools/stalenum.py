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
#     python3 tools/stalenum.py --build-dir D # 指定复算所用的构建目录（默认 <仓库>/build）
#
#  退出码：0 = 无判红项；1 = 有判红项（--check）；**77 = 复算不可信（--check：
#          构建树陈旧/缺失 ⇒ 该项未判定，不是绿）**；2 = 用法错误
#
#  ── 新鲜度判据（构建树是不是"当次"的）──────────────────────────────
#  断言数/套件数的"实测"来自**构建树** ⇒ 构建树一旦陈旧，那个"实测"其实是
#  **上一次的产物** ⇒ 拿它去判"文档数字陈旧"＝**量具的缺陷被报成了被测物的
#  缺陷**（本仓最贵的形态之一）⇒ 复算之前先判新鲜度：
#     · `T_bin` = 构建树里**最旧**的那个测试二进制的 mtime（旧的拖后腿 ⇒ 取最旧）；
#     · `T_src` = 仓库**构建输入**（`src/` `include/` `tests/` ＋ 任意层级的
#       `CMakeLists.txt`）里**最新**的 mtime；
#     · **当次** ⇔ `T_bin >= T_src`（构建之后没再动过源码）。
#  判据**只比 mtime** ⇒ 不依赖任何构建期标记（不改 CMake 语义）⇒ 任何人都能用
#  `ls -l --time-style=full-iso` 复核。判据不成立 ⇒ 该项复算**不可信** ⇒ 输出
#  **明确的 SKIP 理由**（写清用的哪个构建目录、为何不可信）⇒ **不判红，也不静默通过**。
#
#  ── 盒式头 ────────────────────────────────────────────────────────────────
#  文件:   stalenum.py
#  模块:   tools（门禁与度量） / stalenum（文档数字陈旧度审计）
#  职责:   审计文档里的计数型数字，与实测值对账并分级报告（只报告，不改文档）
#  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
#  说明:
#      **"一个数字对不上"与"这个数字是当前口径"是两件事**：前者可机器判定，
#      后者要靠上下文。本工具因此把结论**分三档**：能证明是"当前口径"的
#      不一致才**判红**，**复算不可信**的降级为 **SKIP（未判定，不是绿）**，
#      其余一律进"疑似陈旧"清单（让人看，不让人被红淹没）。
#      **匹配"任一实测口径"即通过**：文档里的"N 套件"可能指行为组、契约组、
#      合并二进制或全量 ⇒ 工具把各口径的实测值都列出来，命中任一即视为一致。
#
#      **量具自己也要可信**：断言数/套件数的"实测"来自**构建树** ⇒ 构建树一旦
#      陈旧，它的"实测"就是上一次的产物 ⇒ 那种情形下**不跑也不判**，只报 SKIP
#      （判据见文件头「新鲜度判据」与 `assess_build_tree()`）⇒ 量具坏了不许
#      伪装成被测物的结论。
#
#      **工具不改文档**：它是尺子，不是笔。改文档是负责人的活（本工具负责把
#      该改的地方**逐条点名**出来）。
#  依赖:   标准库；只读仓库文件；实测值来自构建树（ctest / 测试二进制）、
#          tools/abi.py、tools/gates.py、tools/selftest.py
#  导出:   main（命令行入口）；audit（审计本体，供自检调用）；
#          assess_build_tree（构建树新鲜度判定）；collect_all（实测采集 + 新鲜度）
#  不变量: 不写任何被审计的文件；每条判红项都必须附"旧值 + 实测值 + 复算命令"；
#          构建树陈旧/缺失 ⇒ 该项复算**不可信** ⇒ 不复算、不判红（降级为 SKIP）
#  线程:   单线程（只读文件 + 跑测试二进制）
#  变更:
#      2026-10-23  rev1  初版（组员·门禁与度量组：文档数字陈旧度审计）
#      2026-10-24  rev2  修死代码：abi_version 改在 int() 之前解析 ⇒ 版本号陈旧
#                   不再"结构性不可见"（判据变严；未放宽任何既有判据）
#      2026-10-24  rev3  修平台依赖缺陷（组员 W-P9 自曝 ⇒ 负责人修）：历史策略表
#                   改用 POSIX 相对路径 ＋ `classify()` 在**比较点**归一化 ⇒
#                   Windows 上「台账/冻结计划只进疑似」不再恒不命中
#                   （判定语义一字未改；只把路径形态归一）
#      2026-10-24  rev4  组员 W-S1：复算口径**可信性** —— 新增**构建树新鲜度
#                   判据**（`assess_build_tree()`：测试二进制最旧 mtime ≥ 构建
#                   输入最新 mtime 才是「当次」）＋ 陈旧/缺失 ⇒ 该项复算降级为
#                   **SKIP（未判定，不是绿）**（--check 退 77）＋ 输出显式打印
#                   所用构建目录与新鲜度判定；未放宽任何既有判据（历史记录
#                   语义一字未改）
# =============================================================================
"""XGUI 文档数字陈旧度审计：把"会过期的数字"变成可复算的对账清单。"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import time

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

#: **构建输入**（新鲜度判据的比对面）：这些目录下的文件在构建之后被改过 ⇒
#: 构建树里的产物就不是"当次"的 ⇒ 复算不可信。
#: ⚠ **不含** `tools/`、`txt/`、`docs/`：它们不参与测试二进制的编译 ⇒ 改了它们
#:   不该让复算降级（否则每次提交文档都会让复算变 SKIP ⇒ 噪声）。
BUILD_INPUT_DIRS = ("src", "include", "tests")
#: **构建系统输入**：任意层级的 `CMakeLists.txt`（改了构建规则 ⇒ 产物语义变了）。
BUILD_INPUT_FILE = "CMakeLists.txt"
#: 遍历仓库根时**要跳过**的目录（构建产物与版本库 ⇒ 不是构建输入）。
#: ★ **`.probe` 必须在这里**（2026-10-25 负责人裁定）：它是并行批次的**临时脚本仓**
#:   （`.gitignore` 已明写"不在仓库"），里面躺着**整棵仓的隔离副本** ⇒ 其中每个
#:   `CMakeLists.txt` 都会被本函数当成"构建输入"。
#:   ⚠ **实测过的危害（不是推断）**：`git archive HEAD | tar -x` 会把**所有**文件的
#:     mtime 设成 **HEAD 的提交时间** ⇒ 落在 `.probe/` 下的隔离树，其
#:     `CMakeLists.txt` 比 `src/` 的最新文件**更新 16715 秒（4.6 h）** ⇒
#:     「最新构建输入」被**临时目录**抢走 ⇒ ① 主树的复算可信度**被 `.probe` 决定**
#:     （它一变，判红/判 77 就跟着变）② 隔离树（不含 `.probe`）与主树给出
#:     **不同的判决** ⇒ 门禁自检在该条目上变成"测的是另一棵树"。
#:   ⇒ `.probe` 不是构建输入 ⇒ 必须排除（**排除它不改变任何真实构建输入**）。
_SKIP_WALK_DIRS = (".git", "__pycache__", "build", "build-release",
                   "build-asan", "node_modules", ".probe")
#: 复算所依赖的**测试二进制**（口径标签, 文件名）—— 唯一名单。
#: ⚠ 新鲜度判据与 `measure_test_binaries()` 共用这一张 ⇒ 两处口径不许漂移。
TEST_BINARY_GROUPS = (
    ("行为组", "xgui_unit_tests"),
    ("契约组", "xgui_contract_tests"),
    ("集成组", "xgui_integration_tests"),
    ("合并", "xgui_tests"),
)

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


def _mtime(path: str) -> float | None:
    """文件的 mtime（秒）；读不到 ⇒ None。"""
    try:
        return os.path.getmtime(path)
    except OSError:
        return None


def _fmt_time(ts: float | None) -> str:
    """时间戳 → 人读的形态（本地时区）；None ⇒ 「（读不到）」。"""
    if ts is None:
        return "（读不到）"
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(ts))


def newest_build_input_mtime(repo: str) -> tuple[float | None, str]:
    """构建输入里**最新**的 mtime（秒）及其路径。

    构建输入 = `src/`、`include/`、`tests/` 下的文件 ＋ 任意层级的 `CMakeLists.txt`。
    返回 (mtime, 路径)；一个都读不到 ⇒ (None, "")。

    ⚠ **不含** `tools/`、`txt/`、`docs/`：它们不参与测试二进制的编译 ⇒ 改了它们
      不该让复算降级为 SKIP（否则每次提交文档都让复算失效 ⇒ 噪声）。
    """
    best: float | None = None
    best_path = ""

    def consider(path: str):
        nonlocal best, best_path
        mt = _mtime(path)
        if mt is None:
            return
        if best is None or mt > best:
            best, best_path = mt, path

    for d in BUILD_INPUT_DIRS:
        base = os.path.join(repo, d)
        for root, dirs, files in os.walk(base):
            dirs[:] = [x for x in dirs if x not in _SKIP_WALK_DIRS]
            for fn in files:
                consider(os.path.join(root, fn))
    for root, dirs, files in os.walk(repo):
        dirs[:] = [x for x in dirs
                   if x not in _SKIP_WALK_DIRS and not x.startswith("build-")]
        for fn in files:
            if fn == BUILD_INPUT_FILE:
                consider(os.path.join(root, fn))
    return best, best_path


def _cmake_home_dir(build_dir: str) -> str:
    """构建树配置时的**源目录**（读 `CMakeCache.txt`）；读不到 ⇒ ""。

    ⚠ **只作信息展示，不参与判定**：用户显式 `--build-dir` 指向别处是**合法用法**
    （那棵树可能就是当次构建的）⇒ 路径不同不等于陈旧 ⇒ 不得据此判红或降级。
    """
    cache = os.path.join(build_dir, "CMakeCache.txt")
    try:
        with open(cache, encoding="utf-8", errors="replace") as f:
            for ln in f:
                if ln.startswith("CMAKE_HOME_DIRECTORY:"):
                    return ln.split("=", 1)[-1].strip()
    except OSError:
        return ""
    return ""


def assess_build_tree(build_dir: str, repo: str = REPO) -> dict:
    """判定构建树是不是"当次"的（**可复算**）。返回判定字典。

    判据（**时序**，只看 mtime ⇒ 不依赖任何构建期标记、不改 CMake 语义）：
      · `T_bin` = 构建树里**最旧**的那个测试二进制的 mtime（旧的拖后腿 ⇒ 取最旧）；
      · `T_src` = 仓库**构建输入**（`src/` `include/` `tests/` ＋ 任意层级
        `CMakeLists.txt`）里**最新**的 mtime；
      · **当次** ⇔ `T_bin >= T_src`（构建之后没再动过源码）。

    返回：{"verdict", "label", "reason", "criterion", "build_dir", "bin_mtime",
    "src_mtime", "binaries", "missing"}。
    ⚠ `verdict` 取值：`fresh`（当次）/ `stale`（陈旧）/ `missing`（环境未就绪）/
      `unknown`（读不到时间戳 ⇒ 判不了 ⇒ 按不可信处理）。
    """
    build_dir = os.path.abspath(build_dir)
    present: list[tuple[str, str]] = []
    missing: list[str] = []
    for _group, binary in TEST_BINARY_GROUPS:
        p = os.path.join(build_dir, "tests", binary)
        if os.path.isfile(p):
            present.append((binary, p))
        else:
            missing.append(binary)
    src_mtime, src_path = newest_build_input_mtime(repo)
    bin_mtime: float | None = None
    bin_path = ""
    for _binary, p in present:
        mt = _mtime(p)
        if mt is None:
            continue
        if bin_mtime is None or mt < bin_mtime:
            bin_mtime, bin_path = mt, p
    crit = ("当次 ⇔ 测试二进制最旧 mtime ≥ 构建输入最新 mtime；实测 二进制=%s"
            "（%s）、构建输入=%s（%s）"
            % (_fmt_time(bin_mtime),
               os.path.basename(bin_path) or "（无）",
               _fmt_time(src_mtime),
               os.path.relpath(src_path, repo) if src_path else "（无）"))
    base = {"build_dir": build_dir, "bin_mtime": bin_mtime, "src_mtime": src_mtime,
            "binaries": [b for b, _p in present], "missing": missing,
            "criterion": crit, "home_dir": _cmake_home_dir(build_dir)}
    if not present:
        base.update(verdict="missing",
                    label="构建树不可用（missing）",
                    reason="构建树不可用：%s 下找不到任何测试二进制（%s）"
                           % (build_dir, ", ".join(missing)))
        return base
    if bin_mtime is None or src_mtime is None:
        base.update(verdict="unknown",
                    label="构建树新鲜度无法判定（unknown）",
                    reason="构建树新鲜度无法判定：读不到构建输入或测试二进制的时间戳")
        return base
    if bin_mtime >= src_mtime:
        base.update(verdict="fresh", label="构建树当次（fresh）",
                    reason="构建树当次：测试二进制不早于任何构建输入（mtime 判据成立）")
        return base
    base.update(verdict="stale", label="构建树陈旧（stale）",
                reason="构建树陈旧：测试二进制最旧 mtime=%s < 构建输入最新 mtime=%s"
                       "（构建之后源码又变过 ⇒ 那个'实测'其实是上一次的产物）"
                       % (_fmt_time(bin_mtime), _fmt_time(src_mtime)))
    return base


def measure_test_binaries(build_dir: str) -> tuple[dict[str, list[tuple[str, int]]],
                                                    str, bool]:
    """跑四个测试二进制，读末行的套件数与断言数。

    返回 (类别 → [(口径标签, 值)], 复算命令, 是否全部跑绿)。
    ⚠ 跑不绿 ⇒ 读数**不可信** ⇒ 调用方须把相关结论降级为"疑似"。
    """
    out: dict[str, list[tuple[str, int]]] = {"suites": [], "assertions": []}
    cmds = []
    all_green = True
    for group, binary in TEST_BINARY_GROUPS:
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
             + len(getattr(selftest, "SKIP_CASES", []))
             + len(selftest.REGRESSIONS))
    except Exception as exc:  # noqa: BLE001
        return [], "python3 tools/selftest.py（读取失败：%s）" % exc
    return [("自检项数", n)], \
        "python3 -c \"import sys;sys.path.insert(0,'tools');import selftest;" \
        "print(len(selftest.CASES)*2+len(selftest.QUIET_CASES)" \
        "+len(getattr(selftest,'SKIP_CASES',[]))+len(selftest.REGRESSIONS))\""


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
    """采集全部实测值。返回 (类别 → [(口径,值)], 类别 → 复算命令, 类别 → 可信)。

    ⚠ **保留旧签名**（外部/自检可能按三元组调用）⇒ 内部转调 `collect_all()`。
    """
    data = collect_all(build_dir)
    return data["values"], data["commands"], data["trusted"]


def collect_all(build_dir: str) -> dict:
    """采集全部实测值 ＋ **构建树新鲜度判定**。

    返回 {"values", "commands", "trusted", "reasons", "freshness"}：
      · `values`   类别 → [(口径标签, 值)]；
      · `commands` 类别 → 复算命令；
      · `trusted`  类别 → 可信否；
      · `reasons`  类别 → **不可信的理由**（供降级为 SKIP 时点名）；
      · `freshness` `assess_build_tree()` 的判定字典。

    ★ **两档归类**（AGENTS.md §3.4/§6）：构建树陈旧/缺失 ⇒ 复算**不可信** ⇒
      该类别一律 `trusted=False` ＋ 记下理由 ⇒ 上层把相关结论降级为 **SKIP**
      （**不判红，也不静默通过**）⇒ **不跑**（跑了也不能用）。
    """
    values: dict[str, list[tuple[str, int]]] = {}
    commands: dict[str, str] = {}
    trusted: dict[str, bool] = {}
    reasons: dict[str, str] = {}

    fresh = assess_build_tree(build_dir)
    build_ready = fresh["verdict"] == "fresh"
    #: 依赖构建树的类别（其余类别的实测与构建树无关 ⇒ 照常可信）。
    build_dependent = ("suites", "assertions", "ctest_items")

    if build_ready:
        test_vals, test_cmd, green = measure_test_binaries(build_dir)
        for kind, items in test_vals.items():
            values.setdefault(kind, []).extend(items)
            commands[kind] = test_cmd
            trusted[kind] = green
            if not green:
                reasons[kind] = "测试二进制未全部跑绿 ⇒ 读数不可信"
        ct, ct_cmd = measure_ctest_items(build_dir)
        values["ctest_items"] = ct
        commands["ctest_items"] = ct_cmd
        trusted["ctest_items"] = bool(ct)
        if not ct:
            reasons["ctest_items"] = "读不到 ctest 条目数（构建树不可用）"
    else:
        for kind in build_dependent:
            values[kind] = []
            commands[kind] = ("（%s ⇒ 未复算；用当次构建树重跑本工具）"
                              % fresh["label"])
            trusted[kind] = False
            reasons[kind] = "%s ⇒ 本项复算不可信" % fresh["reason"]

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
    return {"values": values, "commands": commands, "trusted": trusted,
            "reasons": reasons, "freshness": fresh}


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
          trusted: dict[str, bool],
          reasons: dict[str, str] | None = None) -> list[dict]:
    """扫文件、找计数型数字、与实测对账。返回 findings 列表。

    每个 finding：{file, line, kind, claimed, label, verdict, actual, command,
                  trusted, skip, matched}

    ★ `reasons`（可选）＝ 各类别**不可信的理由**（例：构建树陈旧 ⇒ …）：
      当某类别的实测**不可信**时，它**本来会判红**的结论一律降级为
      **SKIP（未判定）** ⇒ **不判红，也不静默通过**（两档归类）。
      ⚠ `trusted` 仍保持**布尔**语义（自检按布尔传参）⇒ 兼容既有调用方。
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
                    # ★ **复算不可信 ⇒ 降级为 SKIP**（不是红，也不是静默通过）：
                    #   只有"本来会判红"的结论才降级；已经是"疑似"的保持原判
                    #   （**历史记录**语义一字未改：台账/冻结计划仍只进疑似）。
                    skip = False
                    if verdict == "当前口径不一致" and not trusted.get(kind, True):
                        reason = (reasons or {}).get(kind, "实测不可信")
                        verdict = "SKIP（%s ⇒ 本项复算不可信 ⇒ 未判定）" % reason
                        skip = True
                    if kind == "abi_version":
                        mm = measured[0][1] if measured else 0
                        actual = "%d.%d.%d" % (mm // 10000, (mm // 100) % 100,
                                               mm % 100)
                    else:
                        actual = ", ".join("%s=%d" % (lab, v)
                                            for lab, v in measured) or "（未复算）"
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
                        "skip": skip,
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
    if f.get("skip"):
        return False        # ★ 复算不可信 ⇒ 已降级为 SKIP（未判定，不是红）
    if f["verdict"] != "当前口径不一致":
        return False
    if not f["trusted"]:
        return False        # 实测不可信（套件非绿 / 读不到）⇒ 只报告
    return True


def is_skip(f: dict) -> bool:
    """是否"SKIP"档（**复算不可信 ⇒ 未判定**：不判红，也不静默通过）。"""
    return bool(f.get("skip"))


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
    skips = [f for f in findings if is_skip(f)]
    suspects = [f for f in findings if not is_red(f) and not is_skip(f)]
    out.append("[stalenum] 判红项（当前口径自相矛盾）：%d" % len(reds))
    for f in reds:
        out.append("  · %s:%d  %s：文档写 %s，实测 %s"
                   % (f["file"], f["line"], f["label"], f["claimed_text"],
                      f["actual"]))
        out.append("      复算命令：%s" % f["command"])
        out.append("      原文：%s" % f["matched"])
    out.append("[stalenum] [skip] 复算不可信项（未判定 ⇒ 不判红，也不静默通过）：%d"
               % len(skips))
    for f in skips:
        out.append("  · %s:%d  %s：文档写 %s，实测 %s —— %s"
                   % (f["file"], f["line"], f["label"], f["claimed_text"],
                      f["actual"], f["verdict"]))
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
                    help="判红模式（有「当前口径不一致」⇒ 退出码 1；"
                         "复算不可信 ⇒ 退出码 77=未判定）")
    ap.add_argument("--scan", action="append", default=None,
                    help="只扫指定文件（可重复）")
    ap.add_argument("--build-dir", default=os.path.join(REPO, "build"),
                    help="复算所用的构建目录（默认 <仓库>/build）")
    ap.add_argument("--json", action="store_true", help="机器可读输出")
    args = ap.parse_args(argv)

    files = ([os.path.abspath(p) for p in args.scan] if args.scan
             else default_files())
    build_dir = os.path.abspath(args.build_dir)
    data = collect_all(build_dir)
    fresh = data["freshness"]
    findings = audit(files, data["values"], data["commands"], data["trusted"],
                     data["reasons"])
    reds = [f for f in findings if is_red(f)]
    skips = [f for f in findings if is_skip(f)]

    if args.json:
        print(json.dumps({"red": len(reds), "skipped": len(skips),
                          "suspect": len(findings) - len(reds) - len(skips),
                          "build_dir": build_dir,
                          "freshness": {k: v for k, v in fresh.items()},
                          "findings": findings},
                         ensure_ascii=False, indent=2))
    else:
        fresh_ok = fresh["verdict"] == "fresh"
        print("[stalenum] 复算构建目录：%s" % build_dir)
        print("[stalenum] 构建树新鲜度：%s%s"
              % (fresh["label"],
                 "⇒ 复算可信" if fresh_ok
                 else "⇒ 复算不可信 ⇒ 本项降级为 SKIP（未判定，不是红，也不是绿）"))
        print("[stalenum] 新鲜度判据：%s" % fresh["criterion"])
        if not fresh_ok:
            downgraded = [LABELS.get(k, k)
                          for k in ("suites", "assertions", "ctest_items")
                          if not data["trusted"].get(k, True)]
            print("[stalenum] [skip] %s ⇒ 本项复算不可信 ⇒ 降级为 SKIP 的口径：%s"
                  % (fresh["label"], "、".join(downgraded) or "（无）"))
        if fresh.get("home_dir"):
            print("[stalenum] 构建树配置源目录：%s（与本仓库不同也不等于陈旧 ⇒"
                  "只作信息展示）" % fresh["home_dir"])
        for ln in render(findings):
            print(ln)
        print("[stalenum] 复算口径：%s" % "；".join(
            "%s ⇒ %s" % (LABELS.get(k, k), cmd)
            for k, cmd in sorted(data["commands"].items())))
        print("[stalenum] 本工具**只报告不改文档**；文档订正由负责人执行。")
    if args.check and reds:
        print("[stalenum] RED：%d 项「当前口径不一致」（文档数字已过期）" % len(reds))
        return 1
    if args.check and (skips or fresh["verdict"] != "fresh"):
        print("[stalenum] [skip] %s ⇒ 本项复算不可信 ⇒ %d 项未判定"
              "（不是红，也不是绿）" % (fresh["label"], len(skips)))
        return 77
    return 0


if __name__ == "__main__":
    sys.exit(main())
