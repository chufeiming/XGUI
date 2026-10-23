#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G7：消毒器（ASan/UBSan/TSan）旗串落位核验
#
#  为什么要有这个门禁：01 篇 §2 的 G7 写着"**先断言 `-fsanitize=address`
#  确已落到编译命令**（防消毒器静默失效的假绿）"—— 但仓库里**没有任何机器
#  检查**做这件事。G7 过去只靠人工跑 `tools/build_wsl.sh asan`，于是：
#    · 旗串写错位置（挂在文件头、被 `if(TARGET …)` 恒假吃掉）⇒ 消毒器**从未生效**，
#      而全量套件照样"全绿"（跑的是没带消毒器的二进制）；
#    · 旗名拼错（`-fsanitize=adress`）⇒ 同上；
#    · 旗被显式关掉（`-fno-sanitize=address`）⇒ 同上。
#  ⇒ 这三类**静默失效**在"跑完了、退出码 0"的表象下**完全不可见**。
#
#  三层判据（逐层收紧；**跑不了就报 77 = SKIPPED，绝不静默通过**）：
#
#   **L1 源码层**（不需要 cmake）：根 `CMakeLists.txt` 的 `XGUI_SANITIZE` 分支
#     里，每种消毒器都必须有 `add_compile_options(-fsanitize=…)` **与**
#     `add_link_options(-fsanitize=…)`；且这两句**不得被包在条件里**
#     （`if(TARGET …)` 恒假 ⇒ 旗串永远不生效）。**编译旗与链接旗缺一不可**：
#     只有编译旗 ⇒ 链接期没有消毒器运行时。
#
#   **L2 探针层**（默认；需要 cmake，**一个字节都不编译**）：用 cmake 以
#     `-DXGUI_SANITIZE=address` **只配置**一个临时探针树，读它生成的
#     `compile_commands.json` ⇒ 断言 `-fsanitize=address` **真的出现在每一条
#     编译命令里**（而不是"只写在 CMakeLists 里"）。
#     ⇒ 这就是 01 篇 §2 要求的那句断言：**不跑全量 ASan** 也能证明旗串
#       落到了编译命令上；跑不了（没有 cmake / 配置失败）⇒ 77，不是绿。
#
#   **L3 构建树层**（可选，`--build-dir`）：核验一个**已存在**的 ASan 构建树
#     自身（缓存里的 `XGUI_SANITIZE` / 编译命令 / 链接命令）；加 `--run-ctest`
#     时再跑该树的 ctest 并扫描 ASan 报告。
#
#  用法：
#     python3 tools/asan_gate.py                     # L1 + L2（默认）
#     python3 tools/asan_gate.py --build-dir DIR     # 加 L3
#     python3 tools/asan_gate.py --build-dir DIR --run-ctest
#     python3 tools/asan_gate.py --no-probe          # 只跑 L1（诊断用 ⇒ 报 77）
#
#  退出码：0 = 通过；1 = 判红；2 = 用法错误；77 = SKIPPED（ctest 的 SKIP 码）
#
#  ⚠ 本门禁**不替代** `tools/build_wsl.sh asan`（那才是跑全量 ASan 套件的
#    流程门禁）：本门禁只保证"**消毒器确实开着**"，不含"**全量套件在消毒器
#    下无报告**"这一半。两者缺一，G7 都是空的。
# =============================================================================
"""XGUI G7 消毒器门禁：断言消毒器旗串真的落到了编译命令上。"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CMAKE_LISTS = os.path.join(REPO, "CMakeLists.txt")

#: 四种消毒器（与 `XGUI_SANITIZE` 的取值域一致）。
SANITIZERS = ("address", "undefined", "thread", "fuzz")

#: 每种消毒器在旗串里**必须出现**的记号。
#:   ⚠ `fuzz` 的编译旗是 `-fsanitize=address,fuzzer` ⇒ "fuzzer" **不是**独立
#:     旗名（找不到 "-fsanitize=fuzzer" 这个子串）⇒ 记号按**词**取。
REQUIRED_TOKENS = {
    "address": ("-fsanitize=address",),
    "undefined": ("-fsanitize=undefined",),
    "thread": ("-fsanitize=thread",),
    "fuzz": ("-fsanitize=address", "fuzzer"),
}

DEFAULT_SANITIZER = "address"
#: L3 默认的 ASan 构建树（可用环境变量 `XGUI_ASAN_BUILD_DIR` 覆盖）。
DEFAULT_BUILD_DIR = os.environ.get(
    "XGUI_ASAN_BUILD_DIR", os.path.join(REPO, "build", "asan")
)
#: 探针**只配置不编译**；给足超时（大工程 configure 本身不便宜，但不该超时）。
PROBE_TIMEOUT = 900
#: L3 的 ctest 超时（跑全量套件，慢）。
CTEST_TIMEOUT = 3600

# ── CMake 文本解析（口径见 L1 的说明） ─────────────────────────────────────
#: 打开一个块的关键字（行首）。`elseif(`/`else(` **不**算（它们不改变块深度）。
BLOCK_OPEN = re.compile(r"^(if|foreach|while|function|macro)\s*\(")
#: 关闭一个块的关键字（行首）。
BLOCK_CLOSE = re.compile(r"^(endif|endforeach|endwhile|endfunction|endmacro)\s*\(")
#: 消毒器分支：`if(XGUI_SANITIZE STREQUAL "address")` / `elseif(...)`。
BRANCH_RE = re.compile(
    r"^(?:if|elseif)\s*\(\s*XGUI_SANITIZE\s+STREQUAL\s+\"(\w+)\"\s*\)")
#: 旗串语句。
COMPILE_OPTS_RE = re.compile(r"^add_compile_options\s*\((.*)\)\s*$")
LINK_OPTS_RE = re.compile(r"^add_link_options\s*\((.*)\)\s*$")

#: "消毒器被显式关闭"的记号。
#:   ⚠ **不是** `-fno-sanitize=` 的裸前缀：`"-fno-sanitize=" in cmd` 不会命中
#:     `-fno-sanitize-recover=undefined`（"sanitize" 后面跟的是 "-" 而不是
#:     "="）⇒ 但本门禁**显式**写出这个区分，免得后人把两串混为一谈。
#:   ⇒ 真正的"显式关闭"形如 `-fno-sanitize=address` / `-fno-sanitize=thread`。
DISABLED_RE = re.compile(r"-fno-sanitize=(?!recover=)")


# ── 临时目录（三档统一口径：建不出来 ⇒ 77，不是红、也不是绿） ──────────────
def temp_root() -> str | None:
    """临时根：`XGUI_SAN_TMPDIR` > `TMPDIR` > None（None = tempfile 的默认）。

    ⚠ **显式取根、不交给 tempfile 兜底**：`tempfile.gettempdir()` 在指定根不可用
      时会**静默回退**到 `/tmp` ⇒ 根不可用时探针树就悄悄跑到别处去了
      （跑的地方不对，比"跑不了"更难发现）⇒ 这里把根**钉死**，不可用就报 77。
    """
    for name in ("XGUI_SAN_TMPDIR", "TMPDIR"):
        v = os.environ.get(name)
        if v:
            return v
    return None


def mkdtemp_or_none(prefix: str) -> tuple[str | None, str]:
    """建临时目录。返回 (目录, 失败原因)；失败时目录为 None。

    ⚠ **建不出来 = 环境未就绪**，不是产品缺陷 ⇒ 调用方必须报 **77 = SKIPPED**。
      若放任异常抛出 ⇒ Python 以未捕获异常退出（rc=1）⇒ **伪装成"门禁判红"**
      ⇒ 噪声（每台环境未就绪的机器都挂一条与交付无关的红）。
    """
    root = temp_root()
    if root is not None and not os.path.isdir(root):
        return (None, "临时根 %s 不存在（XGUI_SAN_TMPDIR/TMPDIR）⇒ 环境未就绪" % root)
    try:
        return (tempfile.mkdtemp(prefix=prefix, dir=root), "")
    except OSError as exc:
        return (None, "临时目录建不出来（%s）⇒ 环境未就绪" % exc)


def required_tokens(sanitizer: str) -> tuple[str, ...]:
    """某消毒器在旗串里必须出现的记号。"""
    return REQUIRED_TOKENS.get(sanitizer, ("-fsanitize=" + sanitizer,))


# ── L1：源码层 ────────────────────────────────────────────────────────────
def _branch_body(lines: list[str], start: int) -> tuple[int, list[str]]:
    """返回 (分支正文结束行号不含, 正文行列表)。

    口径：分支正文 = 起始行之后、到**同层**的 `elseif(` / `else(` / `endif()`
    为止。嵌套块用局部深度计数（`if(`/`foreach(`… 各自配对）。
    ⚠ 假设：**没有"一行里同时开块与闭块"的写法**（根 CMakeLists.txt 实测
    35 个 `if` / 35 个 `endif`、8 个 `foreach` / 8 个 `endforeach`，全部成对
    独占成行）⇒ 该假设成立。
    """
    depth = 0
    body: list[str] = []
    for j in range(start + 1, len(lines)):
        s = lines[j].strip()
        if BLOCK_OPEN.match(s):
            depth += 1
            body.append(s)
            continue
        if BLOCK_CLOSE.match(s):
            if depth == 0:
                return j, body
            depth -= 1
            body.append(s)
            continue
        if depth == 0 and (s.startswith("elseif(") or s.startswith("else(")):
            return j, body
        body.append(s)
    return len(lines), body


def _line_depths(lines: list[str]) -> list[int]:
    """每行所处的块嵌套层数（进入该行时的深度）。"""
    depth = 0
    out: list[int] = []
    for ln in lines:
        out.append(depth)
        s = ln.strip()
        if BLOCK_CLOSE.match(s):
            depth = max(0, depth - 1)
        elif BLOCK_OPEN.match(s):
            depth += 1
    return out


def _chain_header_depth(lines: list[str], depths: list[int], idx: int) -> int:
    """分支所在 `if/elseif` **链**的表头所处深度。

    ⚠ **不能**直接用分支行自己的深度：`if(...)` 与它的 `elseif(...)` 是**同
    一个块**，故 elseif 行的深度天然比表头大 1 —— 直接比较会把**每一个**
    elseif 分支都误判成"被包在条件里"（假红）。
    ⇒ 做法：从分支行**往回**走，遇到未被配掉的"开块"行即为祖先块；该祖先
    就是本链的表头（`if(` 行），它的深度即链的深度（0 = 顶层）。
    """
    pending = 0
    for j in range(idx - 1, -1, -1):
        s = lines[j].strip()
        if BLOCK_CLOSE.match(s):
            pending += 1
            continue
        if BLOCK_OPEN.match(s):
            if pending > 0:
                pending -= 1
                continue
            return depths[j]
    return 0


def check_source_branches(text: str) -> list[str]:
    """L1：核验根 CMakeLists.txt 的消毒器分支。返回问题列表（空 = 通过）。"""
    problems: list[str] = []
    lines = text.split("\n")

    # 每行所处的块嵌套层数（分支自己被包在条件里 ⇒ 恒不生效）。
    outer_depth = _line_depths(lines)

    for i, ln in enumerate(lines):
        m = BRANCH_RE.match(ln.strip())
        if not m:
            continue
        san = m.group(1)
        if san not in SANITIZERS:
            continue
        if any(san == p.split("|")[0] for p in problems):
            continue  # 同名分支只判第一个
        chain_depth = _chain_header_depth(lines, outer_depth, i)
        if chain_depth != 0:
            problems.append(
                f"{san}|分支 `if(XGUI_SANITIZE STREQUAL \"{san}\")` 被包在"
                f"第 {chain_depth} 层块里 ⇒ 该分支可能恒不生效"
                f"（旗串写在条件里 = 消毒器静默失效）")
        end, body = _branch_body(lines, i)
        tokens = required_tokens(san)
        compile_line = None
        link_line = None
        nested_depth = 0
        for s in body:
            if BLOCK_OPEN.match(s):
                nested_depth += 1
                continue
            if BLOCK_CLOSE.match(s):
                nested_depth = max(0, nested_depth - 1)
                continue
            cm = COMPILE_OPTS_RE.match(s)
            if cm and compile_line is None:
                compile_line = (cm.group(1), nested_depth)
            lm = LINK_OPTS_RE.match(s)
            if lm and link_line is None:
                link_line = (lm.group(1), nested_depth)
        if compile_line is None:
            problems.append(
                f"{san}|分支里没有 `add_compile_options(-fsanitize=…)`"
                f"⇒ 消毒器旗串根本没进编译命令")
        else:
            text_args, nd = compile_line
            missing = [t for t in tokens if t not in text_args]
            if missing:
                problems.append(
                    f"{san}|`add_compile_options({text_args})` 缺记号 "
                    f"{missing} ⇒ 旗名写错或消毒器类型不对")
            if nd != 0:
                problems.append(
                    f"{san}|`add_compile_options(...)` 被包在第 {nd} 层条件里"
                    f" ⇒ 该旗串可能恒不生效（消毒器静默失效）")
        if link_line is None:
            problems.append(
                f"{san}|分支里没有 `add_link_options(-fsanitize=…)`"
                f" ⇒ 链接期没有消毒器运行时")
        else:
            text_args, nd = link_line
            missing = [t for t in tokens if t not in text_args]
            if missing:
                problems.append(
                    f"{san}|`add_link_options({text_args})` 缺记号 {missing}")
            if nd != 0:
                problems.append(
                    f"{san}|`add_link_options(...)` 被包在第 {nd} 层条件里"
                    f" ⇒ 该旗串可能恒不生效")
    for san in SANITIZERS:
        if not any(p.startswith(san + "|") for p in problems) and \
                not _has_branch(lines, san):
            problems.append(
                f"{san}|根 CMakeLists.txt 里没有 `XGUI_SANITIZE STREQUAL \"{san}\"` "
                f"分支 ⇒ 该消毒器无法被启用")
    return problems


def _has_branch(lines: list[str], sanitizer: str) -> bool:
    for ln in lines:
        m = BRANCH_RE.match(ln.strip())
        if m and m.group(1) == sanitizer:
            return True
    return False


# ── 判据本体（纯函数，供 tools/selftest.py 做单元级断言） ─────────────────
def judge_compile_commands(entries: list[tuple[str, str]],
                           tokens: tuple[str, ...]) -> tuple[bool, str]:
    """断言**每一条**编译命令都带消毒器旗。返回 (是否通过, 说明)。

    两条判据：
      ① 每个记号都必须出现在**每一条**编译命令里（部分目标没带 ⇒ 消毒器
         覆盖面不全 ⇒ 那些目标的缺陷照样漏过）；
      ② 任何一条命令里出现 `-fno-sanitize=` ⇒ 消毒器被**显式关闭** ⇒ 判红
         （旗"在"但被关掉，是最隐蔽的一种静默失效）。
    """
    if not entries:
        return (False, "构建树里读不到任何编译命令 ⇒ 无法断言旗串落位")
    missing: list[str] = []
    disabled: list[str] = []
    for name, cmd in entries:
        if not all(t in cmd for t in tokens):
            missing.append(name)
        if DISABLED_RE.search(cmd):
            disabled.append(name)
    if disabled:
        return (False, "%d 条编译命令里出现 `-fno-sanitize=<消毒器名>` ⇒ 消毒器被显式关闭：%s"
                % (len(disabled), ", ".join(disabled[:5])))
    if missing:
        return (False, "%d/%d 条编译命令**没有**消毒器旗 %s（缺 %s）"
                % (len(missing), len(entries), list(tokens),
                   ", ".join(missing[:5])))
    return (True, "%d/%d 条编译命令都带消毒器旗 %s"
            % (len(entries), len(entries), list(tokens)))


def judge_link_flags(flags: list[str],
                     tokens: tuple[str, ...]) -> tuple[bool, str]:
    """断言**每一条可执行文件**的链接命令都带消毒器旗。

    ⚠ 静态库（`ar` / `ranlib` 打出来的 `.a`）**不参与**判定：静态库没有
    "链接期"⇒ 不需要消毒器运行时；把 `ar` 命令算进来只会让"缺旗"的真问题
    被稀释在"本来就不该有旗"的条目里。
    ⚠ 只要求"**至少一条**"带旗是不够的：只给一个可执行文件加了旗 ⇒ 其余
    那些可执行文件里跑出来的缺陷**照样漏过** ⇒ 消毒器覆盖面是残缺的。
    """
    if not flags:
        return (False, "构建树里读不到任何可执行文件的链接命令 ⇒ 无法断言链接旗")
    hit = [f for f in flags if all(t in f for t in tokens)]
    if len(hit) != len(flags):
        return (False, "%d/%d 条**可执行文件**链接命令没有消毒器旗 %s"
                % (len(flags) - len(hit), len(flags), list(tokens)))
    return (True, "%d/%d 条可执行文件链接命令都带消毒器旗 %s"
            % (len(hit), len(flags), list(tokens)))


# ── 构建树读取 ────────────────────────────────────────────────────────────
def load_compile_commands(build_dir: str) -> tuple[list[tuple[str, str]], str]:
    """从构建树读出编译命令。返回 (条目列表, 口径说明)。"""
    p = os.path.join(build_dir, "compile_commands.json")
    if os.path.isfile(p):
        try:
            with open(p, encoding="utf-8") as f:
                data = json.load(f)
        except (OSError, ValueError) as exc:
            return ([], "compile_commands.json 读取失败：%s" % exc)
        out: list[tuple[str, str]] = []
        for e in data:
            cmd = e.get("command")
            if not cmd:
                cmd = " ".join(e.get("arguments") or [])
            out.append((e.get("file", "?"), cmd))
        return (out, "compile_commands.json")
    # Ninja：build.ninja 里**编译规则**的 FLAGS 行。
    # ⚠ CMake 4.x 的 Ninja 输出里，**链接规则**也带一个 `FLAGS = …` 变量
    #   （实测 build/asan：17 条 `FLAGS = -g` 全属于 CXX_EXECUTABLE_LINKER 规则）
    #   ⇒ 只看"有没有 FLAGS 行"会把**链接**旗当成**编译**旗 ⇒ 假红。
    #   ⇒ 必须按**所属规则**过滤：只有 `*COMPILER*` 规则才是编译命令。
    p = os.path.join(build_dir, "build.ninja")
    if os.path.isfile(p):
        out = []
        owner = ""
        with open(p, encoding="utf-8", errors="replace") as f:
            for ln in f:
                m = re.match(r"^build\s+\S+:\s*(\S+)", ln)
                if m:
                    owner = m.group(1)
                    continue
                m2 = re.match(r"^\s*FLAGS = (.*)$", ln)
                if m2 and "COMPILER" in owner:
                    out.append(("<%s FLAGS>" % owner, m2.group(1)))
        if out:
            return (out, "build.ninja 的编译规则 FLAGS 行")
    # Makefiles：CMakeFiles/*/flags.make。
    out = []
    cf = os.path.join(build_dir, "CMakeFiles")
    if os.path.isdir(cf):
        for root, _dirs, files in os.walk(cf):
            if "flags.make" not in files:
                continue
            with open(os.path.join(root, "flags.make"), encoding="utf-8",
                      errors="replace") as f:
                for ln in f:
                    m = re.match(r"^CXX_FLAGS = (.*)$", ln)
                    if m:
                        out.append((os.path.relpath(root, build_dir), m.group(1)))
    return (out, "CMakeFiles/*/flags.make 的 CXX_FLAGS")


def _is_archive_command(cmd: str) -> bool:
    """这条链接命令是不是"打静态库"（ar / ranlib）？"""
    toks = cmd.split()
    if not toks:
        return True
    prog = os.path.basename(toks[0])
    return (prog == "ar" or prog == "ranlib" or prog.startswith("ar-")
            or prog.startswith("llvm-ar") or prog.startswith("llvm-ranlib"))


def _ninja_link_flags(ninja_path: str) -> list[str]:
    """从 `build.ninja` 里读出**每个可执行文件**的链接旗（FLAGS + LINK_FLAGS）。

    ⚠ CMake 的 Ninja 链接规则是 `$CXX_LINKER $FLAGS $LINK_FLAGS` ⇒ 消毒器旗
      可能落在其中**任意一个**变量里 ⇒ 两个都要看，否则会"看不见旗"而误判红。
    ⚠ 链接规则**也**带 `FLAGS = …`（实测 build/asan：17 条 `FLAGS = -g` 全是
      链接规则的）⇒ 必须按**所属规则**（`*EXECUTABLE_LINKER*`）过滤。
    """
    out: list[str] = []
    current: list[str] | None = None
    with open(ninja_path, encoding="utf-8", errors="replace") as f:
        for ln in f:
            m = re.match(r"^build\s+\S+:\s*(\S+)", ln)
            if m:
                if current is not None:
                    out.append(" ".join(current))
                current = [] if "EXECUTABLE_LINKER" in m.group(1) else None
                continue
            if current is None:
                continue
            m2 = re.match(r"^\s*(?:FLAGS|LINK_FLAGS)\s*=\s*(.*)$", ln)
            if m2:
                current.append(m2.group(1))
        if current is not None:
            out.append(" ".join(current))
    return out


def load_link_flags(build_dir: str) -> list[str]:
    """读出构建树里**可执行文件**的链接命令旗。

    · **Ninja 生成器**：`build.ninja` 里 `build <exe>: CXX_EXECUTABLE_LINKER__…`
      语句与其 `LINK_FLAGS = …` 变量（**没有** LINK_FLAGS 行的可执行文件 =
      没旗 ⇒ 记成空串，让判据看得见，而不是"看不见就没问题"）。
    · **Makefiles 生成器**：`<build>/**/CMakeFiles/<target>.dir/link.txt`。
      ⚠ 子目录目标（tests / examples / tools）的 link.txt 在**子目录自己的**
      CMakeFiles 下 ⇒ 只遍历顶层 `CMakeFiles` 会漏掉**绝大多数**可执行文件
      （实测：顶层只有 3 个，全树有 20 个）⇒ 链接旗核验形同虚设。
      ⇒ 必须遍历**整棵**构建树。
    """
    out: list[str] = []
    p = os.path.join(build_dir, "build.ninja")
    if os.path.isfile(p):
        # Ninja：链接命令 = `$CXX_LINKER $FLAGS $LINK_FLAGS` ⇒ 两者都要看。
        # （**没有** LINK_FLAGS 行的可执行文件 = 没旗 ⇒ 记成空串，让判据看得见，
        #   而不是"看不见就没问题"。）
        out = _ninja_link_flags(p)
        if out:
            return out
    for root, _dirs, files in os.walk(build_dir):
        if "link.txt" not in files:
            continue
        try:
            with open(os.path.join(root, "link.txt"), encoding="utf-8",
                      errors="replace") as f:
                text = f.read()
        except OSError:
            continue
        if _is_archive_command(text):
            continue
        out.append(text)
    return out


def read_cache_sanitize(build_dir: str) -> str | None:
    """读构建树缓存里的 `XGUI_SANITIZE`（None = 读不到）。"""
    p = os.path.join(build_dir, "CMakeCache.txt")
    if not os.path.isfile(p):
        return None
    try:
        with open(p, encoding="utf-8", errors="replace") as f:
            for ln in f:
                if ln.startswith("XGUI_SANITIZE:"):
                    parts = ln.split("=", 1)
                    return parts[1].strip() if len(parts) == 2 else ""
    except OSError:
        return None
    return None


# ── L2：探针层 ────────────────────────────────────────────────────────────
def probe_compile_commands(source_dir: str, sanitizer: str,
                           workdir: str) -> tuple[str, str]:
    """配置一个临时探针树并读出其编译命令。

    返回 ("ok"|"fail"|"skip", 说明)。
      · "fail" = 配置成功但旗串没落到编译命令（**静默失效**）；
      · "skip" = 探针**跑不了**（没有 cmake / 配置失败）⇒ 如实登记，不是绿。
    """
    if not workdir:
        return ("skip", "临时目录建不出来 ⇒ 探针跑不了（环境未就绪）")
    cmake = shutil.which("cmake")
    if cmake is None:
        return ("skip", "PATH 里没有 cmake ⇒ 探针跑不了")
    argv = [cmake, "-S", source_dir, "-B", workdir,
            "-DCMAKE_BUILD_TYPE=Debug",
            "-DXGUI_SANITIZE=" + sanitizer,
            "-DXGUI_WITH_GTEST=OFF",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]
    try:
        proc = subprocess.run(argv, capture_output=True, text=True,
                              errors="replace", timeout=PROBE_TIMEOUT)
    except subprocess.TimeoutExpired:
        return ("skip", "探针配置超时（>%ds）" % PROBE_TIMEOUT)
    except OSError as exc:
        return ("skip", "探针配置无法执行：%s" % exc)
    if proc.returncode != 0:
        tail = (proc.stderr or proc.stdout or "").strip().splitlines()[-5:]
        return ("skip", "探针配置返回 %d（探针跑不了）：%s"
                % (proc.returncode, " / ".join(tail)))
    entries, how = load_compile_commands(workdir)
    return ("ok", "%d 条编译命令（口径：%s）" % (len(entries), how))


# ── L3：构建树层 ──────────────────────────────────────────────────────────
def check_build_tree(build_dir: str, sanitizer: str) -> tuple[str, str]:
    """核验一个已存在的构建树。返回 ("ok"|"fail"|"skip", 说明)。"""
    if not os.path.isdir(build_dir):
        return ("skip", "构建目录不存在：%s" % build_dir)
    cached = read_cache_sanitize(build_dir)
    if cached is None:
        return ("skip", "不是 CMake 构建树（无 CMakeCache.txt）：%s" % build_dir)
    if cached != sanitizer:
        return ("skip", "该树的 XGUI_SANITIZE=%r（不是 %r）⇒ 本层不适用"
                % (cached, sanitizer))
    entries, how = load_compile_commands(build_dir)
    flags = load_link_flags(build_dir)
    if not entries or not flags:
        # ⚠ 「跑不了≠判红」：空清单 = **判不了**（理由同 L2 层）⇒ skip，不是 fail。
        return ("skip", "构建树里读不到编译/链接命令 ⇒ 本层**判不了**"
                         "（不是旗串缺失；旗串缺失的形态是**有命令但缺旗**）")
    ok, detail = judge_compile_commands(entries, required_tokens(sanitizer))
    if not ok:
        return ("fail", "%s（口径：%s）" % (detail, how))
    ok, detail2 = judge_link_flags(flags, required_tokens(sanitizer))
    if not ok:
        return ("fail", detail2)
    return ("ok", "%s；%s" % (detail, detail2))


ASAN_REPORT_RE = re.compile(
    r"(AddressSanitizer|LeakSanitizer|ThreadSanitizer|UndefinedBehaviorSanitizer"
    r"|runtime error:|SUMMARY: \w*Sanitizer)")


def run_ctest_scan(build_dir: str) -> tuple[str, str]:
    """跑该构建树的 ctest 并扫描消毒器报告。返回 ("ok"|"fail"|"skip", 说明)。

    ⚠ **"跑不了" ≠ "干净"**：ctest 不在 PATH / 超时 / 起不来 ⇒ **skip**（⇒ 77），
      绝不返回"干净"（那会变成"静默通过"），也不返回"失败"（那是假红）。
    """
    ctest = shutil.which("ctest")
    if ctest is None:
        return ("skip", "PATH 里没有 ctest ⇒ 跑不了（不是干净）")
    try:
        proc = subprocess.run([ctest, "--test-dir", build_dir,
                               "--output-on-failure"],
                              capture_output=True, text=True, errors="replace",
                              timeout=CTEST_TIMEOUT)
    except subprocess.TimeoutExpired:
        return ("skip", "ctest 超时（>%ds）⇒ 环境未就绪" % CTEST_TIMEOUT)
    except OSError as exc:
        return ("skip", "ctest 无法执行：%s ⇒ 环境未就绪" % exc)
    out = (proc.stdout or "") + (proc.stderr or "")
    hits = [ln.strip() for ln in out.splitlines()
            if ASAN_REPORT_RE.search(ln)]
    if hits:
        return ("fail", "消毒器报告 %d 行：%s" % (len(hits), " / ".join(hits[:5])))
    if proc.returncode != 0:
        return ("fail", "ctest 返回 %d（套件本身失败）" % proc.returncode)
    return ("ok", "ctest 全绿且无消毒器报告")


# ── 主流程 ────────────────────────────────────────────────────────────────
def main() -> int:
    ap = argparse.ArgumentParser(
        prog="asan_gate.py",
        description="XGUI G7 消毒器门禁：断言消毒器旗串真的落到了编译命令上")
    ap.add_argument("--build-dir", default=None,
                    help="已存在的 ASan 构建树（L3；不给则不跑本层）")
    ap.add_argument("--sanitizer", default=DEFAULT_SANITIZER,
                    choices=list(SANITIZERS), help="消毒器类型（默认 address）")
    ap.add_argument("--no-probe", action="store_true",
                    help="只跑 L1 源码层（诊断用 ⇒ 本门禁未真正验证 ⇒ 报 77）")
    ap.add_argument("--run-ctest", action="store_true",
                    help="L3：跑该构建树的 ctest 并扫描消毒器报告")
    args = ap.parse_args()

    root = temp_root()
    if root is not None and not os.path.isdir(root):
        print("[asan] SKIPPED: 临时根 %s 不存在（XGUI_SAN_TMPDIR/TMPDIR）"
              "⇒ 本门禁**判不了**（不是绿，也不是红）" % root, file=sys.stderr)
        print("[asan] ⚠ 这是**环境未就绪**，不得视为通过。", file=sys.stderr)
        return 77
    tokens = required_tokens(args.sanitizer)
    print("[asan] G7 消毒器门禁：%s（旗串记号 %s）" % (args.sanitizer, list(tokens)))

    # ── L1 源码层 ──
    try:
        with open(CMAKE_LISTS, encoding="utf-8") as f:
            text = f.read()
    except OSError as exc:
        print("[asan] SKIPPED: 读不到根 CMakeLists.txt：%s" % exc, file=sys.stderr)
        return 77
    problems = check_source_branches(text)
    if problems:
        print("[asan] FAIL: L1 源码层 %d 处问题：" % len(problems), file=sys.stderr)
        for p in problems:
            print("  · %s" % p, file=sys.stderr)
        print("[asan] → 判红：消毒器旗串没有可靠地落到编译命令上。", file=sys.stderr)
        return 1
    print("[asan] L1 源码层：四种消毒器的编译旗与链接旗齐备，且未被条件包住")

    # ── L2 探针层 ──
    l2_state = "skipped"
    if args.no_probe:
        print("[asan] L2 探针层：按 --no-probe 跳过")
    else:
        workdir, _tmp_why = mkdtemp_or_none("xgui_asan_probe_")
        try:
            state, detail = probe_compile_commands(REPO, args.sanitizer, workdir)
            if state == "skip":
                print("[asan] L2 探针层 SKIPPED: %s" % detail)
                print("[asan] ⚠ 这是**已登记的门禁空洞**，不得视为通过。")
            else:
                entries, _how = load_compile_commands(workdir)
                lflags = load_link_flags(workdir)
                if not entries or not lflags:
                    # ⚠ **「跑不了≠判红」**：一份**空**的命令清单，可能是"这棵树没有
                    #   可编译目标"或"读到了错误的树" ⇒ 问一句「这个失败换个环境还会
                    #   发生吗？」——**不会** ⇒ 属**环境未就绪** ⇒ 报 77（SKIPPED），
                    #   **不得判红**（否则每棵干净隔离树都会挂一条与交付无关的红）。
                    #   ⇒ 真正"旗串没落到编译命令上"的形态是**有命令、但命令里缺旗**
                    #   （那由 judge_compile_commands 判红）⇒ 两者**不可混**。
                    print("[asan] L2 探针层 SKIPPED: 构建树里读不到编译/链接命令"
                          " ⇒ 本层**判不了**（不是旗串缺失）")
                    print("[asan] ⚠ 这是**环境未就绪**，不得视为通过，也不得判红。")
                else:
                    ok, jd = judge_compile_commands(entries, tokens)
                    if not ok:
                        print("[asan] L2 探针层 FAIL: %s" % jd, file=sys.stderr)
                        print("[asan] → 判红：消毒器旗串没有落到**每一条**编译命令上。"
                              "（旗串写在 CMakeLists 里 ≠ 旗串进了编译命令）",
                              file=sys.stderr)
                        return 1
                    ok2, jd2 = judge_link_flags(lflags, tokens)
                    if not ok2:
                        print("[asan] L2 探针层 FAIL: %s" % jd2, file=sys.stderr)
                        print("[asan] → 判红：链接期没有消毒器运行时。", file=sys.stderr)
                        return 1
                    l2_state = "ok"
                    print("[asan] L2 探针层：%s；%s" % (jd, jd2))
        finally:
            shutil.rmtree(workdir, ignore_errors=True)

    # ── L3 构建树层 ──
    l3_state = "not-requested"
    if args.build_dir:
        build_dir = os.path.abspath(args.build_dir)
        state, detail = check_build_tree(build_dir, args.sanitizer)
        l3_state = state
        if state == "fail":
            print("[asan] L3 构建树层 FAIL: %s" % detail, file=sys.stderr)
            print("[asan] → 判红：该构建树的消毒器旗串没有落到编译命令上。",
                  file=sys.stderr)
            return 1
        if state == "skip":
            print("[asan] L3 构建树层 SKIPPED: %s" % detail)
        else:
            print("[asan] L3 构建树层：%s" % detail)
        if args.run_ctest:
            cstate, cdetail = run_ctest_scan(build_dir)
            if cstate == "fail":
                print("[asan] L3 ctest FAIL: %s" % cdetail, file=sys.stderr)
                return 1
            if cstate == "skip":
                print("[asan] L3 ctest SKIPPED: %s" % cdetail)
                l3_state = "skip"
            else:
                print("[asan] L3 ctest：%s" % cdetail)
    elif args.run_ctest:
        print("[asan] 用法错误：--run-ctest 需要 --build-dir", file=sys.stderr)
        return 2

    # ── 结论 ──
    if l2_state != "ok":
        print("[asan] ⚠ 未真正验证编译命令（L2 未跑成）⇒ 报 77 = SKIPPED，"
              "不是绿。", file=sys.stderr)
        return 77
    if l3_state == "skip":
        print("[asan] ⚠ L3 未核验 ⇒ 报 77 = SKIPPED，不是绿。", file=sys.stderr)
        return 77
    print("[asan] OK: 消毒器旗串确实落到了编译命令与链接命令上")
    return 0


if __name__ == "__main__":
    sys.exit(main())
