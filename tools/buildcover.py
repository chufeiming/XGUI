#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G-构建覆盖：源文件"从不被任何目标编译"必须机器可判定
#
#  为什么要有这个门禁：01 篇 §2 的门禁清单能挡住"**写错了**"，但挡不住
#  "**根本没编**"。本仓真实发生过同族事故：某架构的源码**从不被任何门禁
#  编译** ⇒ 它的编译/链接回归**永远不会被发现**；而因为其它门禁全绿 ⇒
#  **看起来一切正常**。
#
#  ⇒ "全绿"本身没有信息量：静默缺口（目标没编 / 文件被排除 / 断言恒真）的
#    表现形式恰恰就是全绿。本门禁把这一形态变成**机器可判定**。
#
#  判据（差集 = 仓库里有、但任何构建目标的编译命令里都没有的源文件）：
#    · **输入集** ＝ `src/**/*.c` + `src/**/*.cpp`（与根 CMakeLists.txt 的
#      GLOB 口径同源：分层 GLOB_RECURSE + Component + Stubs）。
#    · **证据**  ＝ 构建树里的 `compile_commands.json`（首选）或 `build.ninja`
#      的编译语句；**两者都没有 ⇒ 如实报「无法判定」（退出码 77 = SKIPPED）**，
#      **绝不**把"读不到证据"当成通过。
#    · **豁免**  ＝ `tools/buildcover_exempt.txt`（每行一条 + **理由**；豁免
#      清单为空是合法状态；无理由的豁免行本身判红）。
#
#  为什么不做"实现一份 CMake glob 的 Python 版"：那会把 CMake 的收集规则
#  **抄第二遍** ⇒ 两份规则必然漂移 ⇒ 漏编的文件照样看不见。⇒ 本门禁**只读
#  构建树的真实编译命令**；至于"为什么没进任何目标"，靠**读**根 CMakeLists.txt
#  的收集规则做**归因**（归因只影响解释，不影响判定）。
#
#  用法：
#     python3 tools/buildcover.py                     # 自动找本仓的构建树
#     python3 tools/buildcover.py --build-dir DIR     # 指定构建树
#     python3 tools/buildcover.py --json              # 机器可读输出
#
#  退出码：0 = 通过；1 = 判红；2 = 用法错误；77 = SKIPPED（证据不足，无法判定）
#
#  ── 盒式头 ────────────────────────────────────────────────────────────────
#  文件:   buildcover.py
#  模块:   tools（门禁与度量） / buildcover（构建覆盖面）
#  职责:   差集判据 —— 仓库源文件 vs 任一构建目标的编译命令（构建覆盖面门禁）
#  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
#  说明:
#      **判据只认"编译命令里出现过"**：源文件是否被某个目标编译，是构建树的
#      客观事实，读 `compile_commands.json` / `build.ninja` 即可判定；反过来
#      在 Python 里重实现一遍 CMake 的 glob 规则，等于把"收集规则"抄第二遍，
#      两份规则必然漂移 ⇒ 漏编的文件照样看不见（**量具自身失效**）。
#
#      **"读不到证据"如实报 77（SKIPPED）**：找不到构建树不是"通过"，是
#      "无法判定"。本仓约定 77 = 已登记的门禁空洞，**不得**当成绿。
#
#      **归因与判定分离**：判定只看差集（非空即红）；"为什么没进任何目标"靠读
#      根 CMakeLists.txt 的收集规则做解释（永久缺口 / 真缺口 / 疑似过期），
#      解释**不参与**判定 ⇒ 归因逻辑坏了不会把红判成绿。
#  依赖:   标准库（os/json/re/fnmatch/argparse）；只读构建树与源码树
#  导出:   main（命令行入口）；judge_coverage（判据本体，供自检调用）
#  不变量: 判定输入只有"差集是否为空"；证据不足时退出码必须是 77 而非 0
#  线程:   单线程（只读文件）
#  变更:
#      2026-10-23  rev1  初版（组员·门禁与度量组：G-构建覆盖门禁）
# =============================================================================
"""XGUI 构建覆盖面门禁：差集 = 仓库里有、任何目标都不编译的源文件。"""

from __future__ import annotations

import argparse
import fnmatch
import json
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC_REL = "src"
CMAKE_LISTS = os.path.join(REPO, "CMakeLists.txt")
EXEMPT_FILE = os.path.join(REPO, "tools", "buildcover_exempt.txt")

#: 源文件后缀（与根 CMakeLists.txt 的 GLOB 口径一致）。
SOURCE_SUFFIXES = (".c", ".cpp")

#: 构建树里的证据文件名（按优先级）。
EVIDENCE_FILES = ("compile_commands.json", "build.ninja")


# ── 路径工具 ──────────────────────────────────────────────────────────────
def _norm(path: str) -> str:
    return os.path.normpath(path).replace("\\", "/")


def _to_repo_rel(abs_path: str, root: str) -> str | None:
    """把构建树里的绝对路径映射成**仓库相对路径**（`src/...`）。

    ⚠ 构建树里记的是**配置时**的绝对路径（WSL 侧 `/mnt/e/...`），而本脚本的
      `REPO` 在同一环境下推导 ⇒ 正常走前缀比较即可；但路径形态不一致时
      （如在 Windows 侧读 WSL 写的树）用"`/src/` 之后的尾段"兜底，
      **并要求该相对路径在仓库里真实存在** ⇒ 不会把别的树的文件算进来。
    """
    p = _norm(abs_path)
    r = _norm(root)
    if p.startswith(r + "/"):
        return p[len(r) + 1:]
    idx = p.find("/" + SRC_REL + "/")
    if idx >= 0:
        cand = p[idx + 1:]
        if os.path.isfile(os.path.join(root, cand)):
            return cand
    return None


def repo_sources(root: str = REPO) -> list[str]:
    """仓库里全部源文件（仓库相对路径，POSIX 分隔符，升序）。

    口径：`src/**/*.c` + `src/**/*.cpp` —— 与根 CMakeLists.txt 的分层
    GLOB_RECURSE 覆盖范围同源（层目录 + Component + Stubs 都在 `src/` 下）。
    """
    base = os.path.join(root, SRC_REL)
    out: list[str] = []
    for dirpath, _dirs, files in os.walk(base):
        for fn in files:
            if fn.endswith(SOURCE_SUFFIXES):
                out.append(_norm(os.path.relpath(os.path.join(dirpath, fn), root)))
    return sorted(out)


# ── 证据读取 ──────────────────────────────────────────────────────────────
def compile_command_sources(build_dir: str,
                            root: str = REPO) -> tuple[set[str], str]:
    """从 `compile_commands.json` 读出被编译的源文件集合。

    返回 (仓库相对路径集合, 口径说明)；读不到 ⇒ (空集, 失败原因)。
    """
    path = os.path.join(build_dir, "compile_commands.json")
    if not os.path.isfile(path):
        return set(), "compile_commands.json 不存在"
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError) as exc:
        return set(), "compile_commands.json 读取失败：%s" % exc
    out: set[str] = set()
    for entry in data:
        rel = _to_repo_rel(entry.get("file", ""), root)
        if rel and rel.startswith(SRC_REL + "/") and rel.endswith(SOURCE_SUFFIXES):
            out.add(rel)
    return out, "compile_commands.json"


#: build.ninja 的编译语句：`build <输出>: <规则> <输入...> [| 隐式依赖] [|| 仅序依赖]`
_NINJA_BUILD_RE = re.compile(r"^build\s+(.+?):\s*(.*)$")


def ninja_sources(build_dir: str,
                  root: str = REPO) -> tuple[set[str], str]:
    """从 `build.ninja` 的编译语句里读出被编译的源文件集合。

    ⚠ 只取**编译规则**的输入：链接规则（`*_LINKER_*`）与归档规则（`ar`）的
      输入里也有 `.o`/`.a`，不是源文件；按后缀过滤即可排除。
    ⚠ `||` 之后是**仅序依赖**（`.o` 与 phony 目标）⇒ 必须截断，否则会把
      目标文件当成源文件。
    """
    path = os.path.join(build_dir, "build.ninja")
    if not os.path.isfile(path):
        return set(), "build.ninja 不存在"
    out: set[str] = set()
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                m = _NINJA_BUILD_RE.match(line)
                if not m:
                    continue
                rule_and_inputs = m.group(2)
                rule_and_inputs = rule_and_inputs.split("||", 1)[0]
                rule_and_inputs = rule_and_inputs.split("|", 1)[0]
                tokens = rule_and_inputs.split()
                for tok in tokens[1:]:          # tokens[0] 是规则名
                    if not tok.endswith(SOURCE_SUFFIXES):
                        continue
                    rel = _to_repo_rel(tok, root)
                    if rel and rel.startswith(SRC_REL + "/"):
                        out.add(rel)
    except OSError as exc:
        return set(), "build.ninja 读取失败：%s" % exc
    return out, "build.ninja 的编译语句"


def tree_belongs_to_repo(build_dir: str, root: str = REPO) -> tuple[bool, str]:
    """核验这棵构建树**是不是本仓的**（隔离副本的树必须被排除）。

    ⚠ **为什么必须核验**：并行开发的隔离副本（`git archive` 导出的树）也会
      留下构建树；它的编译命令指向**副本的**源码 ⇒ 若拿它当本仓的证据，
      覆盖率会算成 **0** ⇒ 全仓每个文件都成"未编译" ⇒ **假红**。
      ⇒ 以 `CMakeCache.txt` 的 `CMAKE_HOME_DIRECTORY` 为准。
    """
    cache = os.path.join(build_dir, "CMakeCache.txt")
    if not os.path.isfile(cache):
        return True, "无 CMakeCache.txt（归属未核验）"
    home = ""
    try:
        with open(cache, encoding="utf-8", errors="replace") as f:
            for line in f:
                if line.startswith("CMAKE_HOME_DIRECTORY:"):
                    home = line.split("=", 1)[-1].strip()
                    break
    except OSError:
        return True, "CMakeCache.txt 读取失败（归属未核验）"
    if not home:
        return True, "CMakeCache.txt 里没有 CMAKE_HOME_DIRECTORY（归属未核验）"
    same = _norm(home) == _norm(root)
    if same:
        return True, "CMAKE_HOME_DIRECTORY == 本仓"
    # 路径形态不一致（Windows 侧读 WSL 写的树）⇒ 比尾段。
    tail = _norm(home).rstrip("/").split("/")[-1]
    rtail = _norm(root).rstrip("/").split("/")[-1]
    if tail and tail == rtail:
        return True, "CMAKE_HOME_DIRECTORY 尾段一致（%s）" % tail
    return False, "构建树属于**另一棵树**（CMAKE_HOME_DIRECTORY=%s）" % home


def evidence_mtime(build_dir: str) -> float:
    """证据文件的最后修改时间（构建树的"新鲜度"基准；读不到 ⇒ 0.0）。"""
    latest = 0.0
    for name in EVIDENCE_FILES:
        p = os.path.join(build_dir, name)
        if os.path.isfile(p):
            try:
                latest = max(latest, os.path.getmtime(p))
            except OSError:
                pass
    return latest


def find_build_tree(explicit: str | None = None,
                    root: str = REPO) -> tuple[str | None, str]:
    """定位用于判定的构建树。返回 (目录, 说明)；找不到 ⇒ (None, 原因)。

    候选顺序：
      ① `--build-dir` 显式指定（相对路径按**当前工作目录**解析）；
      ② 环境变量 `XGUI_BUILDC_OVER_BUILD_DIR`；
      ③ `<repo>/build`（本仓的主构建树）；
      ④ `<repo>/build/*/` 下**归属本仓**且最新的一棵。
    """
    if explicit:
        path = os.path.abspath(explicit)
        return path, "显式指定"
    env = os.environ.get("XGUI_BUILDC_OVER_BUILD_DIR")
    if env:
        path = os.path.abspath(env)
        return path, "环境变量 XGUI_BUILDC_OVER_BUILD_DIR"
    main = os.path.join(root, "build")
    if os.path.isfile(os.path.join(main, "build.ninja")) or \
            os.path.isfile(os.path.join(main, "compile_commands.json")):
        return main, "默认主构建树 <repo>/build"
    best = None
    base = os.path.join(root, "build")
    if os.path.isdir(base):
        for name in sorted(os.listdir(base)):
            cand = os.path.join(base, name)
            if not os.path.isdir(cand):
                continue
            if not (os.path.isfile(os.path.join(cand, "build.ninja")) or
                    os.path.isfile(os.path.join(cand, "compile_commands.json"))):
                continue
            ok, _why = tree_belongs_to_repo(cand, root)
            if not ok:
                continue
            mt = evidence_mtime(cand)
            if best is None or mt > best[0]:
                best = (mt, cand)
    if best:
        return best[1], "自动发现（<repo>/build 下归属本仓的最新构建树）"
    return None, "找不到本仓的构建树（<repo>/build 及 build/*/ 均无证据）"


# ── CMake 收集规则（只用于**归因**，不参与判定） ────────────────────────────
def collect_dirs(cmake_text: str) -> tuple[list[str], list[str]]:
    """从根 CMakeLists.txt 读出 CMake **收集**源文件的目录。

    返回 (递归收集的目录, 单层收集的目录)，元素是仓库相对路径。
    ⚠ **只用于解释**（"为什么没进任何目标"）；判定只看差集 ⇒ 这里的解析
      漂移**不会**把红判成绿。
    """
    recursive: list[str] = []
    flat: list[str] = []

    layers: list[str] = []
    m = re.search(r"set\s*\(\s*XGUI_LAYERS\s+([^)]*)\)", cmake_text)
    if m:
        layers = m.group(1).split()
    for layer in layers:
        recursive.append("%s/%s" % (SRC_REL, layer))

    # 形如 file(GLOB_RECURSE var CONFIGURE_DEPENDS "${XGUI_SRC_DIR}/Component/*.cpp" ...)
    for gm in re.finditer(r"file\s*\(\s*GLOB(_RECURSE)?\s+(.*?)\)", cmake_text, re.S):
        is_rec = bool(gm.group(1))
        body = gm.group(2)
        for pm in re.finditer(r'"([^"]+)"', body):
            pat = pm.group(1)
            pat = pat.replace("${XGUI_SRC_DIR}", SRC_REL)
            pat = pat.replace("${CMAKE_CURRENT_SOURCE_DIR}", ".")
            if "${" in pat:
                continue                      # 变量拼出来的（如 ${layer_dir}）⇒ 已由 XGUI_LAYERS 覆盖
            if "*" not in pat:
                continue
            base_dir = pat.split("*", 1)[0].rstrip("/")
            if not base_dir or base_dir == ".":
                continue
            (recursive if is_rec else flat).append(base_dir)
    return sorted(set(recursive)), sorted(set(flat))


def classify(rel_path: str,
             recursive_dirs: list[str],
             flat_dirs: list[str]) -> tuple[str, str]:
    """归因：某个源文件**为什么**没进任何目标。

    返回 (类别, 说明)：
      · `not_collected`      —— 目录**不在** CMake 的收集范围 ⇒ 永久缺口；
      · `collected_recursive` —— 目录被**递归**收集（只差构建树没它）；
      · `collected_flat`     —— 目录被**单层**收集（只差构建树没它）。
    """
    for d in recursive_dirs:
        if rel_path.startswith(d + "/"):
            return "collected_recursive", d
    for d in flat_dirs:
        if rel_path.startswith(d + "/"):
            if rel_path.count("/") == d.count("/") + 1:
                return "collected_flat", d
            return "not_collected", d + "（单层收集：只有直接子文件被收）"
    return "not_collected", "不在任何收集目录内"


# ── 豁免清单 ──────────────────────────────────────────────────────────────
def load_exemptions(path: str) -> tuple[list[tuple[str, str, int]], list[str]]:
    """读豁免清单。返回 (条目, 无理由的坏行)。

    格式：`<路径或通配> # 理由`（也接受 `::` 分隔）；空行与纯注释行忽略。
    ⚠ **豁免必须逐条给理由**（本仓既有豁免台账 `tools/gate-exceptions.txt`
      的同一条纪律）⇒ 没理由的行**本身判红**（否则"加一行就把门禁关掉"）。
    """
    entries: list[tuple[str, str, int]] = []
    bad: list[str] = []
    if not os.path.isfile(path):
        return entries, bad
    with open(path, encoding="utf-8", errors="replace") as f:
        for lineno, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            pattern, reason = line, ""
            for sep in ("#", "::"):
                if sep in line:
                    pattern, reason = line.split(sep, 1)
                    break
            pattern = pattern.strip()
            reason = reason.strip()
            if not pattern:
                continue
            if not reason:
                bad.append("tools/buildcover_exempt.txt:%d 豁免行缺理由：%s"
                           % (lineno, pattern))
                continue
            entries.append((pattern, reason, lineno))
    return entries, bad


def is_exempt(rel_path: str, entries: list[tuple[str, str, int]]) -> str | None:
    """该文件是否被豁免（返回豁免理由，未豁免 ⇒ None）。"""
    for pattern, reason, _lineno in entries:
        if fnmatch.fnmatch(rel_path, pattern):
            return reason
    return None


# ── 判据本体（纯函数，供自检调用） ───────────────────────────────────────
def judge_coverage(repo_files: list[str],
                   compiled: set[str],
                   tree_stamp: float,
                   root: str = REPO,
                   recursive_dirs: list[str] | None = None,
                   flat_dirs: list[str] | None = None,
                   exemptions: list[tuple[str, str, int]] | None = None,
                   ) -> dict:
    """判据本体：算差集并归因。

    返回字典：
      `missing`   —— 永久缺口（目录不在收集范围 ⇒ 永远不会被编译）；
      `real_gap`  —— 真缺口（目录被收集，但**新鲜**的构建树里没有它）；
      `stale`     —— 疑似过期（目录被收集，但构建树比该文件还旧 ⇒ 重跑
                      configure 后会自动纳入 ⇒ **不是**缺口）；
      `exempt`    —— 被豁免的文件（附理由）。
    ⚠ 判定只看 `missing` + `real_gap` 是否为空；`stale` **不参与**判定
      （它有确定解释：构建树过期，不是覆盖缺口）。
    """
    recursive_dirs = recursive_dirs or []
    flat_dirs = flat_dirs or []
    exemptions = exemptions or []
    res = {"missing": [], "real_gap": [], "stale": [], "exempt": []}
    for rel in repo_files:
        if rel in compiled:
            continue
        reason = is_exempt(rel, exemptions)
        if reason is not None:
            res["exempt"].append((rel, reason))
            continue
        kind, where = classify(rel, recursive_dirs, flat_dirs)
        if kind == "not_collected":
            res["missing"].append((rel, where))
            continue
        path = os.path.join(root, rel)
        try:
            mtime = os.path.getmtime(path)
        except OSError:
            mtime = 0.0
        if tree_stamp and mtime > tree_stamp:
            res["stale"].append((rel, where))
        else:
            res["real_gap"].append((rel, where))
    return res


# ── 主流程 ────────────────────────────────────────────────────────────────
def collect(build_dir: str | None,
            root: str = REPO) -> tuple[dict, list[str], str]:
    """跑一遍判据。返回 (判定结果, 日志行, 证据说明)。"""
    log: list[str] = []
    repo_files = repo_sources(root)
    log.append("[buildcover] 仓库源文件：%d（口径 src/**/*.c + src/**/*.cpp）"
               % len(repo_files))

    tree, why = find_build_tree(build_dir, root)
    if tree is None:
        log.append("[buildcover] SKIPPED：%s ⇒ **无法判定**（不是通过）" % why)
        return {}, log, ""
    if not os.path.isdir(tree):
        log.append("[buildcover] SKIPPED：构建目录不存在：%s ⇒ **无法判定**" % tree)
        return {}, log, ""

    ok, belong = tree_belongs_to_repo(tree, root)
    if not ok:
        log.append("[buildcover] SKIPPED：%s ⇒ **无法判定**（不是通过）" % belong)
        return {}, log, ""

    compiled: set[str] = set()
    origin = ""
    cc, cc_why = compile_command_sources(tree, root)
    if cc:
        compiled, origin = cc, "compile_commands.json"
    else:
        nn, nn_why = ninja_sources(tree, root)
        if nn:
            compiled, origin = nn, "build.ninja 的编译语句"
        else:
            log.append("[buildcover] SKIPPED：构建树里没有可读证据"
                       "（%s / %s）⇒ **无法判定**（不是通过）" % (cc_why, nn_why))
            return {}, log, ""

    stamp = evidence_mtime(tree)
    log.append("[buildcover] 证据：%s（%s）" % (origin, tree))
    log.append("[buildcover] 构建树归属：%s" % belong)
    if stamp:
        import time as _time
        log.append("[buildcover] 证据时间戳：%s"
                   % _time.strftime("%Y-%m-%d %H:%M:%S", _time.localtime(stamp)))
    log.append("[buildcover] 被编译：%d / %d" % (len(compiled & set(repo_files)),
                                                len(repo_files)))

    cmake_text = ""
    if os.path.isfile(CMAKE_LISTS):
        with open(CMAKE_LISTS, encoding="utf-8", errors="replace") as f:
            cmake_text = f.read()
    recursive_dirs, flat_dirs = collect_dirs(cmake_text)
    entries, bad = load_exemptions(EXEMPT_FILE)
    res = judge_coverage(repo_files, compiled, stamp, root,
                         recursive_dirs, flat_dirs, entries)
    res["bad_exemptions"] = bad
    res["repo_count"] = len(repo_files)
    res["compiled_count"] = len(compiled & set(repo_files))
    res["tree"] = tree
    res["origin"] = origin
    return res, log, origin


def render(res: dict) -> list[str]:
    """把判定结果渲染成人读的清单。"""
    out: list[str] = []
    missing = res.get("missing", [])
    real_gap = res.get("real_gap", [])
    stale = res.get("stale", [])
    exempt = res.get("exempt", [])
    bad = res.get("bad_exemptions", [])
    for rel, where in missing:
        out.append("  · [永久缺口] %s —— 目录**不在** CMake 的收集范围（%s）"
                   " ⇒ 无论重跑多少次 configure 都不会被任何目标编译"
                   % (rel, where))
    for rel, where in real_gap:
        out.append("  · [真缺口]   %s —— %s 属被收集目录，但**新鲜的**构建树里"
                   "没有它的编译命令 ⇒ 它从不被任何目标编译" % (rel, where))
    for rel, where in stale:
        out.append("  · [疑似过期] %s —— %s 属被收集目录，构建树比该文件还旧"
                   " ⇒ 重跑 configure 后会自动纳入（**不是**覆盖缺口）"
                   % (rel, where))
    for rel, reason in exempt:
        out.append("  · [已豁免]   %s —— %s" % (rel, reason))
    for line in bad:
        out.append("  · [豁免违规] %s" % line)
    if stale:
        out.append("[buildcover] 疑似过期 %d 个（构建树过期所致 ⇒ 不判红，"
                   "但请重跑 configure 后复核）" % len(stale))
    if exempt:
        out.append("[buildcover] 已豁免 %d 个（豁免清单：tools/buildcover_exempt.txt）"
                   % len(exempt))
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="XGUI 构建覆盖面门禁（G-构建覆盖）")
    ap.add_argument("--build-dir", default=None,
                    help="构建树目录（默认自动定位本仓的主构建树）")
    ap.add_argument("--json", action="store_true", help="机器可读输出")
    args = ap.parse_args(argv)

    res, log, _origin = collect(args.build_dir)
    if not res:
        for ln in log:
            print(ln)
        print("[buildcover] SKIPPED（证据不足，无法判定）—— 不得视为通过")
        return 77

    red = bool(res.get("missing") or res.get("real_gap") or res.get("bad_exemptions"))
    if args.json:
        print(json.dumps({
            "repo_count": res.get("repo_count", 0),
            "compiled_count": res.get("compiled_count", 0),
            "missing": res.get("missing", []),
            "real_gap": res.get("real_gap", []),
            "stale": res.get("stale", []),
            "exempt": res.get("exempt", []),
            "red": red,
        }, ensure_ascii=False, indent=2))
    else:
        for ln in log:
            print(ln)
        for ln in render(res):
            print(ln)
        n_red = len(res.get("missing", [])) + len(res.get("real_gap", []))
        n_bad = len(res.get("bad_exemptions", []))
        if red:
            if n_red:
                print("[buildcover] RED：%d 个源文件从不被任何目标编译"
                      "（差集 = 仓库里有、任何构建目标都不编译）" % n_red)
            if n_bad:
                print("[buildcover] RED：%d 条豁免行缺理由"
                      "（豁免必须逐条给理由，否则加一行就能把门禁静默关掉）"
                      % n_bad)
        else:
            print("[buildcover] OK：构建覆盖面完整（差集 0）")
    return 1 if red else 0


if __name__ == "__main__":
    sys.exit(main())
