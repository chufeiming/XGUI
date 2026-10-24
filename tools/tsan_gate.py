#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G7（TSan 侧）：线程消毒器**落位 + 判别力**核验
#
#  为什么要有这个门禁：`tools/asan_gate.py` 与 `tools/ubsan_gate.py` 已经把
#  ASan / UBSan 两档的"旗串落位"变成了机器检查，但 **TSan 这一档此前完全没有
#  任何门禁**（仓内无 `tools/tsan_gate.py`）⇒ 根 `CMakeLists.txt` 里的
#  `XGUI_SANITIZE=thread` 分支写错、被条件包住、或旗名拼错，**没有任何机器
#  检查能发现** —— 而 14 篇 §10「消毒器常驻」那一格是这三档的**并集**
#  ⇒ 缺一档 ⇒ 整格只是"看起来常驻"。
#  ⇒ 本门禁补上第三档，并把三档的判据口径**拉齐**（见下）。
#
#  本门禁防的静默失效（逐条对应）：
#    · 旗名拼错（`-fsanitize=thred`）⇒ 消毒器**从未生效**，而套件照样"全绿"；
#    · 旗串被包在恒假条件里（`if(TARGET …)`）⇒ 同上；
#    · 旗"在"但被显式关掉（`-fno-sanitize=thread`）⇒ 最隐蔽的一种；
#    · 旗落位了但**判不了红**（报了竞争而进程退出码仍是 0）⇒ 门禁形同虚设。
#
#  三档统一的判据口径（ASan / UBSan / TSan **同构**）：
#    · **L0 判别力自检**（默认跑）：用**与判据同一份旗串来源**编译并运行一个
#      **故意含缺陷**的探针 ⇒ 断言它确实被抓住、且**退出码非 0**（真能判红）。
#      ⚠ 自检与判据**共用** `REQUIRED_TOKENS` ⇒ 谁削弱了判据，自检立刻抓住
#        （"尺子口径坏了必须被抓住"）。
#      ⚠ 自检还编译一个**对照组**（去掉消毒器旗）⇒ 断言对照组**抓不住**且退出码
#        是 0 ⇒ 证明"判红"确实是**消毒器旗**带来的，不是别的偶然因素；
#        ⇒ 对照组**也**报了 ⇒ 说明**环境注入了别的消毒器旗** ⇒ **判红**
#          （不是 77 —— 理由见下方"两档归类"）。
#    · **L1 源码层**（不需要 cmake）：根 `CMakeLists.txt` 的 `XGUI_SANITIZE` 分支
#      里，`add_compile_options(…)` 与 `add_link_options(…)` **都**必须含本档记号；
#      且这两句**不得被包在条件里**（`if(TARGET …)` 恒假 ⇒ 旗串永远不生效）。
#      ⚠ **编译旗与链接旗缺一不可**：只有编译旗 ⇒ 链接期没有消毒器运行时。
#    · **L2 探针层**（默认；需要 cmake，**一个字节都不编译**）：用 cmake 以
#      `-DXGUI_SANITIZE=thread` **只配置**一个临时探针树，读它生成的
#      `compile_commands.json` ⇒ 断言记号**真的出现在每一条**编译命令里，
#      并核验每条**可执行文件**的链接命令同样带旗。
#      ⇒ "旗串写在 CMakeLists 里" ≠ "旗串进了编译命令" ⇒ 这一层不可省。
#    · **L3 运行层**（可选，`--build-dir DIR`）：核验一个**已存在**的 TSan 构建树
#      自身的旗串，并跑该树里的测试可执行文件、扫描 TSan 报告。
#    · **退出码**：0 = 通过；1 = 判红；2 = 用法错误；**77 = SKIPPED**（ctest 的
#      SKIP 码）⇒ **"跑不了"绝不等于"通过"**，也绝不等于"产品有缺陷"。
#
#  ⚠ 判不了的每一条路径都必须落到 **77**，不是 0、也不是 1：
#    cmake 不可用 / 探针树建不出来 / 临时目录建不出来 / 编译器不支持 TSan /
#    TSan 运行时起不来（shadow memory 映射受限）⇒ 一律 **77 = SKIPPED**。
#    ⇒ 判红只留给**产品缺陷**：旗串写错、写偏、被关掉、判不了红。
#
#  ⚠ **两档归类**（`AGENTS.md` §3.5 第 9 条）："**跑不了**" ⇒ **77**；
#    "**跑得起来、却证明不了判据**" ⇒ **1（红）**。⇒ L0 里"**对照组（去掉
#    消毒器旗）也报了竞争**"属**后者**：探针**真的跑起来了**，而且它**确凿地
#    证明**"环境把消毒器旗注入了"（例如 `CFLAGS` 全局带 `-fsanitize=address`）
#    ⇒ 被测产物**不是**本次旗串造成的 ⇒ 本门禁**这一次自证无效**。
#    ⇒ 这与"无编译器 ⇒ 77"**性质不同**：前者是"**环境有问题，必须有人处理**"，
#      后者是"环境不具备评估条件" ⇒ 前者**判红**，降成 77 会让环境污染**静默**
#      通过 ⇒ 反而**削弱**门禁（口径与 `tools/asan_gate.py` /
#      `tools/ubsan_gate.py` **同构**）。
#
#  用法：
#     python3 tools/tsan_gate.py                     # L1 + L2 + L0 自检（默认）
#     python3 tools/tsan_gate.py --self-check        # 只跑 L0 判别力自检
#     python3 tools/tsan_gate.py --build-dir DIR     # 加 L3 运行层
#     python3 tools/tsan_gate.py --no-probe          # 只跑 L1（诊断用 ⇒ 报 77）
#
#  ⚠ 本门禁**不替代** `tools/build_wsl.sh tsan`（那才是跑全量 TSan 套件的流程
#    门禁）：本门禁只保证"**这套旗子真的开着、且真能把数据竞争变成红灯**"，
#    不含"**全量套件在 TSan 下无报告**"这一半。两者缺一，G7 的 TSan 侧都是空的。
#
#  ⚠ 临时目录：临时根由 `XGUI_SAN_TMPDIR` > `TMPDIR` **显式指定**（不交给
#    tempfile 静默兜底）⇒ 本机 `/tmp` 满时用 `XGUI_SAN_TMPDIR=/var/tmp/xgui`
#    起本门禁；根不可用 ⇒ 探针树建不出来（**建不出来 ⇒ 77**，不是红、
#    也不是绿）。
# =============================================================================
"""XGUI G7（TSan 侧）门禁：断言 TSan 旗串真落到编译/链接命令上，且真能判红。"""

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

#: 本门禁专用的消毒器（`XGUI_SANITIZE` 的取值域之一）。
SANITIZER = "thread"

#: 旗串里**必须出现**的记号（编译旗与链接旗各一份）。
#:   ⚠ 口径与 `tools/asan_gate.py` / `tools/ubsan_gate.py` **同构**：本档没有
#:     UBSan 那种"转硬"记号（TSan 默认就以非 0 退出码收场 ⇒ 天生能判红，
#:     由 L0 自检当场证明），故记号只有一个。
REQUIRED_TOKENS = ("-fsanitize=thread",)

#: 探针**只配置不编译**；给足超时（大工程 configure 本身不便宜）。
PROBE_TIMEOUT = 900
#: L3 单个测试可执行文件的超时。
RUN_TIMEOUT = 900
#: 自检探针的编译/运行超时。
SELFCHECK_TIMEOUT = 300

# ── CMake 文本解析（口径见 L1 的说明） ─────────────────────────────────────
#: 打开一个块的关键字（行首）。`elseif(`/`else(` **不**算（不改变块深度）。
BLOCK_OPEN = re.compile(r"^(if|foreach|while|function|macro)\s*\(")
#: 关闭一个块的关键字（行首）。
BLOCK_CLOSE = re.compile(r"^(endif|endforeach|endwhile|endfunction|endmacro)\s*\(")
#: 消毒器分支：`if(XGUI_SANITIZE STREQUAL "thread")` / `elseif(...)`。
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


# ── L1：源码层 ────────────────────────────────────────────────────────────
def _branch_body(lines: list[str], start: int) -> tuple[int, list[str]]:
    """返回 (分支正文结束行号不含, 正文行列表)。

    口径：分支正文 = 起始行之后、到**同层**的 `elseif(` / `else(` / `endif()`
    为止。嵌套块用局部深度计数（`if(`/`foreach(`… 各自配对）。
    ⚠ 假设：**没有"一行里同时开块与闭块"的写法**（与 `tools/asan_gate.py`
      同一假设；根 CMakeLists.txt 实测全部成对独占成行）⇒ 该假设成立。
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


def check_source_branch(text: str) -> list[str]:
    """L1：核验根 CMakeLists.txt 的 `thread` 分支。返回问题列表（空 = 通过）。"""
    problems: list[str] = []
    lines = text.split("\n")
    outer_depth = _line_depths(lines)

    branch_idx = None
    for i, ln in enumerate(lines):
        m = BRANCH_RE.match(ln.strip())
        if m and m.group(1) == SANITIZER:
            branch_idx = i
            break
    if branch_idx is None:
        return ["根 CMakeLists.txt 里没有 `XGUI_SANITIZE STREQUAL \"thread\"` "
                "分支 ⇒ TSan 构型无法被启用"]

    chain_depth = _chain_header_depth(lines, outer_depth, branch_idx)
    if chain_depth != 0:
        problems.append(
            f"分支 `if(XGUI_SANITIZE STREQUAL \"{SANITIZER}\")` 被包在"
            f"第 {chain_depth} 层块里 ⇒ 该分支可能恒不生效"
            f"（旗串写在条件里 = 消毒器静默失效）")

    _end, body = _branch_body(lines, branch_idx)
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
        problems.append("分支里没有 `add_compile_options(-fsanitize=…)`"
                        "⇒ 消毒器旗串根本没进编译命令")
    else:
        text_args, nd = compile_line
        missing = [t for t in REQUIRED_TOKENS if t not in text_args]
        if missing:
            problems.append(
                f"`add_compile_options({text_args})` 缺记号 {missing}"
                f" ⇒ 旗名写错，或消毒器类型不对")
        if nd != 0:
            problems.append(
                f"`add_compile_options(...)` 被包在第 {nd} 层条件里"
                f" ⇒ 该旗串可能恒不生效（消毒器静默失效）")
    if link_line is None:
        problems.append("分支里没有 `add_link_options(-fsanitize=…)`"
                        " ⇒ 链接期没有消毒器运行时")
    else:
        text_args, nd = link_line
        missing = [t for t in REQUIRED_TOKENS if t not in text_args]
        if missing:
            problems.append(
                f"`add_link_options({text_args})` 缺记号 {missing}"
                f" ⇒ 链接期缺消毒器运行时")
        if nd != 0:
            problems.append(
                f"`add_link_options(...)` 被包在第 {nd} 层条件里"
                f" ⇒ 该旗串可能恒不生效")
    return problems


# ── 判据本体（纯函数，供 tools/selftest.py 做单元级断言） ─────────────────
def judge_compile_commands(entries: list[tuple[str, str]],
                           tokens: tuple[str, ...]) -> tuple[bool, str]:
    """断言**每一条**编译命令都带旗。返回 (是否通过, 说明)。

    两条判据：
      ① 每个记号都必须出现在**每一条**编译命令里（部分目标没带 ⇒ 消毒器
         覆盖面不全 ⇒ 那些目标的缺陷照样漏过）；
      ② 任何一条命令里出现 `-fno-sanitize=<消毒器名>` ⇒ 消毒器被**显式关闭**
         ⇒ 判红（旗"在"但被关掉，是最隐蔽的一种静默失效）。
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
        return (False, "%d 条编译命令里出现 `-fno-sanitize=<消毒器名>` ⇒ 消毒器被"
                       "显式关闭：%s" % (len(disabled), ", ".join(disabled[:5])))
    if missing:
        return (False, "%d/%d 条编译命令**没有**消毒器旗 %s（缺 %s）"
                % (len(missing), len(entries), list(tokens),
                   ", ".join(missing[:5])))
    return (True, "%d/%d 条编译命令都带消毒器旗 %s"
            % (len(entries), len(entries), list(tokens)))


def judge_link_flags(flags: list[str],
                     tokens: tuple[str, ...]) -> tuple[bool, str]:
    """断言**每一条可执行文件**的链接命令都带旗。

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
    # ⚠ CMake 的 Ninja 输出里，**链接规则**也带一个 `FLAGS = …` 变量 ⇒ 只看
    #   "有没有 FLAGS 行"会把**链接**旗当成**编译**旗 ⇒ 假红。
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
    ⚠ 链接规则**也**带 `FLAGS = …` ⇒ 必须按**所属规则**（`*EXECUTABLE_LINKER*`）
      过滤。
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
      语句与其 `FLAGS` / `LINK_FLAGS` 变量（**没有**旗的可执行文件 = 记成空串，
      让判据看得见，而不是"看不见就没问题"）。
    · **Makefiles 生成器**：`<build>/**/CMakeFiles/<target>.dir/link.txt`
      ⇒ 必须遍历**整棵**构建树（子目录目标的 link.txt 在**子目录自己的**
      CMakeFiles 下 ⇒ 只看顶层会漏掉绝大多数可执行文件）。
    """
    out: list[str] = []
    p = os.path.join(build_dir, "build.ninja")
    if os.path.isfile(p):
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


# ── L2：探针层 ────────────────────────────────────────────────────────────
def probe_compile_commands(source_dir: str, workdir: str) -> tuple[str, str]:
    """配置一个临时探针树并读出其编译命令。

    返回 ("ok"|"fail"|"skip", 说明)。
      · "fail" = 配置成功但旗串没落到编译命令（**静默失效**）；
      · "skip" = 探针**跑不了**（没有 cmake / 配置失败）⇒ 如实登记，不是绿。
    """
    cmake = shutil.which("cmake")
    if cmake is None:
        return ("skip", "PATH 里没有 cmake ⇒ 探针跑不了")
    argv = [cmake, "-S", source_dir, "-B", workdir,
            "-DCMAKE_BUILD_TYPE=Debug",
            "-DXGUI_SANITIZE=" + SANITIZER,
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


# ── L0：判别力自检（阳性对照） ────────────────────────────────────────────
#: 故意含**数据竞争**的探针 TU：两个线程无同步地改同一个全局。
#:   ⚠ 选它有两个理由：① 它是**确定性**的数据竞争（每次都触发，不是概率性的）；
#:     ② 它**不会崩** ⇒ 探针进程能正常跑完并由 TSan 收尾给出非 0 退出码。
#:   ⚠ 探针 TU 只落在 `tempfile` 临时目录里，**不进仓库**。
PROBE_TU = """// XGUI TSan 判别力探针（故意含数据竞争）：两个线程无同步地改同一个全局。
#include <thread>
static volatile int g_counter = 0;
static void bump() {
    for (int i = 0; i < 100000; ++i) { g_counter += 1; }   // ← 无同步 ⇒ 数据竞争
}
int main() {
    std::thread a(bump), b(bump);
    a.join();
    b.join();
    return 0;
}
"""

#: TSan 报告的判别记号（与 `tools/watch_san.sh` 的 thread 档同一套口径）。
REPORT_HIT_RE = re.compile(
    r"WARNING: ThreadSanitizer|SUMMARY: ThreadSanitizer|FATAL: ThreadSanitizer"
    r"|ThreadSanitizer: data race")
#: ★ **良性**的 TSan 输出，**不是**竞争报告。
#:   某些宿主（实测：WSL2 的高熵 ASLR，`/proc/sys/kernel/randomize_va_space` = 2）上，
#:   TSan **每次**启动都会先打印这一行，然后**自行 re-exec** 成固定地址空间再正常跑：
#:       ==NNNN==WARNING: ThreadSanitizer: memory layout is incompatible,
#:       possibly due to high-entropy ASLR.
#:       Re-execing with fixed virtual address space.
#:   ⇒ 它对"这个二进制到底插没插桩"**零信息量** ⇒ 绝不能被当成"竞争报告"。
#:   ⚠ 不滤掉它的实测后果：`tools/tsan_gate.py --build-dir DIR` 的 **L3 运行层**
#:     会在**完全干净**的 TSan 构建树上**判红**（退出码 1），报告内容全是这一行。
BENIGN_RE = re.compile(
    r"memory layout is incompatible, possibly due to high-entropy ASLR")
#: TSan **运行时自己起不来**的形态（shadow memory 映射受限 / rlimit 太小）
#:   ⇒ 这是**环境未就绪**（77），不是"旗串没生效"（红）。
#:   ⚠ 实测（WSL，`ulimit -v 2097152`）TSan 打印的是
#:     "WARNING: Program is run with limited virtual address space, which
#:      wouldn't work with ThreadSanitizer." ＋ "ERROR: ThreadSanitizer
#:      setrlimit() failed 22"，**退出码 66 但没有竞争报告** ⇒ 只认"竞争报告"
#:     会把它误判成"尺子坏了"（红）⇒ 必须先认这一族"运行时起不来"。
RUNTIME_FATAL_RE = re.compile(
    r"FATAL: ThreadSanitizer|unexpected memory mapping|failed to mmap"
    r"|hard rlimit|CHECK failed|limited virtual address space"
    r"|setrlimit\(\) failed|Shadow memory range interleaves")


def probe_flags() -> list[str]:
    """自检探针用的编译旗 —— **与判据同一份来源**。

    ⚠ 刻意**不**另写一份旗串：判据与自检共用 `REQUIRED_TOKENS` ⇒ 谁削弱了
      判据，自检立刻抓住（否则"尺子坏了"就没人喊疼）。
    """
    return list(REQUIRED_TOKENS) + ["-fno-omit-frame-pointer"]


def probe_flags_control() -> list[str]:
    """对照组旗串：**去掉**消毒器旗 ⇒ 数据竞争应当**不被**抓住。

    ⚠ 对照组存在的意义：证明"抓住竞争"确实是**消毒器旗**带来的，而不是别的
      偶然因素（编译器版本、探针写法、环境里注入的 CFLAGS……）。
    """
    return [f for f in probe_flags() if f not in REQUIRED_TOKENS]


def find_cxx() -> str | None:
    """找一个支持 `-fsanitize=thread` 的 C++ 驱动（None = 找不到）。

    ⚠ 只认 **g++ / clang++ / c++** 这类 Unix 风格驱动：MSVC 的 `cl` 不吃
      `-fsanitize=thread`（它用自己的 `/fsanitize=` 语法）⇒ 认它只会得到
      一个必然失败的编译 ⇒ 如实报"跑不了"，不假装验过。
    ⚠ ⚠ **TSan 需要 PIE 可执行文件**：工具链默认不开 PIE 时链接会失败 ⇒
      那属于**环境未就绪**（报 77），不是仓库的旗串写错。
    """
    env = os.environ.get("CXX")
    if env:
        exe = shutil.which(env) or (env if os.path.isfile(env) else None)
        if exe:
            return exe
    for name in ("g++", "clang++", "c++"):
        exe = shutil.which(name)
        if exe:
            return exe
    return None


def _compile_probe(cxx: str, flags: list[str], src: str, exe: str) -> tuple[bool, str]:
    """编译探针。返回 (是否成功, 说明)。"""
    argv = [cxx, "-O0", "-g", *flags, src, "-o", exe]
    try:
        proc = subprocess.run(argv, capture_output=True, text=True,
                              errors="replace", timeout=SELFCHECK_TIMEOUT)
    except subprocess.TimeoutExpired:
        return (False, "探针编译超时（>%ds）" % SELFCHECK_TIMEOUT)
    except OSError as exc:
        return (False, "探针编译无法执行：%s" % exc)
    if proc.returncode != 0:
        tail = (proc.stderr or proc.stdout or "").strip().splitlines()[-4:]
        return (False, "探针编译返回 %d：%s" % (proc.returncode, " / ".join(tail)))
    return (True, "编译旗 %s" % " ".join(flags))


def _run_probe(exe: str) -> tuple[int | None, str]:
    """运行探针。返回 (退出码, 输出)。"""
    try:
        proc = subprocess.run([exe], capture_output=True, text=True,
                              errors="replace", timeout=SELFCHECK_TIMEOUT)
    except subprocess.TimeoutExpired:
        return (None, "探针运行超时（>%ds）" % SELFCHECK_TIMEOUT)
    except OSError as exc:
        return (None, "探针无法执行：%s" % exc)
    return (proc.returncode, (proc.stdout or "") + (proc.stderr or ""))


def self_check() -> tuple[str, str]:
    """L0 判别力自检。返回 ("ok"|"fail"|"skip", 说明)。

    三条断言**合起来**才证明"这套旗子真的能把数据竞争变成红灯"：
      ① 带旗的探针运行时确实打印了 TSan 竞争报告（竞争被抓住）；
      ② 带旗的探针的退出码**非 0**（⇒ 测试进程会变红）；
      ③ 对照组（去掉消毒器旗）**抓不住**且退出码是 0（⇒ 差异确实来自旗串）。

    ⚠ "环境未就绪"（没有编译器 / 编译器不支持 TSan / TSan 运行时起不来）一律
      报 **skip** ⇒ 上层报 77；"判据本身坏了"（带旗却抓不住 / 抓住了却不红 /
      **对照组也报了竞争**）报 **fail** ⇒ 上层报红。两者的处置完全不同，**不可混**。
    ⚠ **对照组（去掉消毒器旗）也报了竞争 ⇒ 判红（不是 77）**：探针**真的跑起来
      了**，而且它**确凿地证明**"环境把消毒器旗注入了"⇒ 本门禁**这一次自证
      无效** ⇒ 归"**环境有问题，必须有人处理**"那档 ⇒ 判红（降成 77 会让环境
      污染**静默**通过 ⇒ 反而削弱门禁）；口径与 `tools/asan_gate.py` /
      `tools/ubsan_gate.py` **同构**。
    """
    cxx = find_cxx()
    if cxx is None:
        return ("skip", "PATH 里没有 g++/clang++/c++ ⇒ 自检探针跑不了"
                         "（本机编译器是否支持 -fsanitize=thread 未验证）")
    workdir, why = mkdtemp_or_none("xgui_tsan_selfcheck_")
    if workdir is None:
        return ("skip", why)
    try:
        src = os.path.join(workdir, "tsan_probe.cpp")
        with open(src, "w", encoding="utf-8", newline="\n") as f:
            f.write(PROBE_TU)

        san_exe = os.path.join(workdir, "probe_tsan")
        ok, detail = _compile_probe(cxx, probe_flags(), src, san_exe)
        if not ok:
            # ⚠ 探针用的是**本门禁自己的**旗串（不是仓库的）⇒ 编译失败只说明
            #   **这台机器的编译器/运行时**做不出 TSan 二进制（工具链缺 PIE、
            #   libtsan 缺失……）⇒ 环境未就绪 ⇒ 77，**不是红**。
            return ("skip", "TSan 探针编译失败（⇒ 本机工具链做不出 TSan 二进制，"
                            "属环境未就绪）：%s" % detail)
        rc, out = _run_probe(san_exe)
        if rc is None:
            return ("skip", "TSan 探针跑不了：%s" % out)
        # ⚠ **判定顺序**：先看"抓住没有"，再看"是不是环境起不来" ——
        #   ① 抓到了 ⇒ 继续（退出码非 0 ⇒ 判红能力成立）；
        #   ② 没抓到 ⇒ 才去分辨"运行时起不来（环境）" vs "尺子坏了（红）"。
        #   ⇒ 反过来会把"受限地址空间下 TSan 自己起不来"误判成"尺子坏了"。
        if not _has_report(out):
            if RUNTIME_FATAL_RE.search(out):
                return ("skip", "TSan **运行时自己起不来**（shadow memory 映射受限 / "
                                "rlimit 太小）⇒ 环境未就绪：%s"
                        % _first_hit(out, RUNTIME_FATAL_RE))
            return ("fail", "带消毒器旗的探针运行后**没有**打印 TSan 竞争报告 ⇒ "
                            "数据竞争没被抓住（旗串根本没生效？）")
        if rc == 0:
            return ("fail", "带消毒器旗的探针退出码 = 0 ⇒ 这套旗子**不会**让数据"
                            "竞争变成红灯（门禁形同虚设）")

        # 对照组：去掉消毒器旗 ⇒ 必须**抓不住**（否则"抓住"不是旗串带来的）。
        ctl_exe = os.path.join(workdir, "probe_control")
        ok2, detail2 = _compile_probe(cxx, probe_flags_control(), src, ctl_exe)
        if not ok2:
            return ("skip", "对照探针编译失败 ⇒ 自检无法下结论：%s" % detail2)
        crc, cout = _run_probe(ctl_exe)
        if crc is None:
            return ("skip", "对照探针跑不了 ⇒ 自检无法下结论：%s" % cout)
        if _has_report(cout):
            # ⚠ 对照组（去掉消毒器旗）**也**报了竞争 ⇒ "抓住竞争"**不是**本旗串
            #   带来的 ⇒ 本门禁**证明不了**旗串有判别力 ⇒ **判红**（不是"跳过"）：
            #   探针**真的跑起来了**，且它**确凿地证明**"环境注入了别的消毒器旗"
            #   ⇒ 本次自证**无效** ⇒ 属"**环境有问题，必须有人处理**"那档，
            #   **不可**归到 77（否则环境污染会**静默**通过 ⇒ 反而削弱门禁）。
            return ("fail", "对照组（去掉消毒器旗）**也**报了竞争 ⇒ 抓住竞争的"
                            "不是本旗串（环境可能注入了别的消毒器旗）⇒ 本门禁"
                            "证明不了旗串有判别力")
        hit = _first_hit(out, REPORT_HIT_RE)
        return ("ok", "故意数据竞争的探针**确实被抓住**：带旗版退出码 = %d"
                      "（≠0 ⇒ 红灯）、对照组（去掉消毒器旗）退出码 = %d 且"
                      "**无**竞争报告 ⇒ 差异确实来自旗串；探针输出：%s"
                % (rc, crc, hit))
    finally:
        shutil.rmtree(workdir, ignore_errors=True)


def _first_hit(text: str, pattern: re.Pattern[str]) -> str:
    """输出里第一条命中 `pattern` 的行（裁短，便于放进一行摘要）。

    ⚠ **跳过良性行**（高熵 ASLR 布局提示）：否则"探针输出"里引用的会是那行
      良性提示，而不是真正的竞争报告 ⇒ 证据行会**误导**人。
    """
    for ln in text.splitlines():
        if _is_benign(ln):
            continue
        if pattern.search(ln):
            return ln.strip()[:200]
    return ""


# ── L3：运行层 ────────────────────────────────────────────────────────────
#: L3 要跑的测试可执行文件。
L3_EXECUTABLES = ("xgui_contract_tests", "xgui_unit_tests", "xgui_integration_tests")


def _find_executables(build_dir: str, names: tuple[str, ...]) -> dict[str, str]:
    """在构建树里找测试可执行文件。返回 {名字: 路径}。"""
    found: dict[str, str] = {}
    for name in names:
        for cand in (name, name + ".exe"):
            hits = []
            for root, dirs, files in os.walk(build_dir):
                dirs[:] = [d for d in dirs if d not in ("CMakeFiles", ".git")]
                if cand in files:
                    hits.append(os.path.join(root, cand))
            if hits:
                # 取最新修改的那个（构建树里可能有旧副本）
                hits.sort(key=lambda p: os.path.getmtime(p), reverse=True)
                found[name] = hits[0]
                break
    return found


def _is_benign(line: str) -> bool:
    """这一行是不是 TSan 的**良性**输出（高熵 ASLR 布局提示），而不是竞争报告。"""
    return bool(BENIGN_RE.search(line))


def _has_report(text: str) -> bool:
    """输出里有没有**真**的 TSan 报告（良性的 ASLR 布局提示**不算**）。

    ⚠ 为什么要有这个函数：`REPORT_HIT_RE` 里的 `WARNING: ThreadSanitizer` 会把
      良性的布局提示一并匹配上 ⇒ 用它判"抓住没有"在某些宿主上**恒真** ⇒
      量具失去判别力。⇒ 判"是不是真报告"必须**先把良性行剔掉**。
    """
    for ln in text.splitlines():
        s = ln.strip()
        if s and not _is_benign(s) and REPORT_HIT_RE.search(s):
            return True
    return False


def _scan_reports(text: str) -> list[str]:
    """从输出里抽出 TSan 报告，**逐条点名**。

    ⚠ **滤掉良性行**（高熵 ASLR 布局提示）：它每个进程都会打印，与"有没有插桩"
      无关 ⇒ 留着会让**干净的**树被判红（实测：L3 运行层曾因此在零竞争的树上
      退出码 1）。
    """
    out: list[str] = []
    for ln in text.splitlines():
        s = ln.strip()
        if s and not _is_benign(s) and REPORT_HIT_RE.search(s):
            out.append(s[:300])
    return out


def run_ctest_scan(build_dir: str) -> tuple[str, str]:
    """跑该构建树的 ctest 并扫描 TSan 报告。返回 ("ok"|"fail"|"skip", 说明)。

    ⚠ **"跑不了" ≠ "通过"**：ctest 不在 PATH / 超时 / 起不来 ⇒ **skip**（⇒ 77），
      绝不返回"干净"（否则就是静默通过）。
    """
    ctest = shutil.which("ctest")
    if ctest is None:
        return ("skip", "PATH 里没有 ctest ⇒ 跑不了（不是干净）")
    try:
        proc = subprocess.run([ctest, "--test-dir", build_dir,
                               "--output-on-failure"],
                              capture_output=True, text=True, errors="replace",
                              timeout=RUN_TIMEOUT)
    except subprocess.TimeoutExpired:
        return ("skip", "ctest 超时（>%ds）⇒ 环境未就绪" % RUN_TIMEOUT)
    except OSError as exc:
        return ("skip", "ctest 无法执行：%s ⇒ 环境未就绪" % exc)
    out = (proc.stdout or "") + (proc.stderr or "")
    hits = _scan_reports(out)
    if hits:
        return ("fail", "TSan 报告 %d 行：%s" % (len(hits), " / ".join(hits[:5])))
    if proc.returncode != 0:
        return ("fail", "ctest 返回 %d（套件本身失败）" % proc.returncode)
    return ("ok", "ctest 全绿且无 TSan 报告")


def run_build_tree(build_dir: str) -> tuple[str, str]:
    """L3：跑该构建树的测试可执行文件并扫描 TSan 报告。

    返回 ("ok"|"fail"|"skip", 说明)。
    ⚠ **跑不了 ⇒ skip（77）**：构建树不存在 / 不是 CMake 树 / 档位不对 /
      读不到命令清单 / 可执行文件跑不起来 ⇒ 都是**环境未就绪**。
    ⚠ **套件在 TSan 下失败 ⇒ fail（红）**：那不是"跑不了"，是**真缺陷信号**。
    """
    if not os.path.isdir(build_dir):
        return ("skip", "构建目录不存在：%s" % build_dir)
    cached = read_cache_sanitize(build_dir)
    if cached is None:
        return ("skip", "不是 CMake 构建树（无 CMakeCache.txt）：%s" % build_dir)
    if cached != SANITIZER:
        return ("skip", "该树的 XGUI_SANITIZE=%r（不是 %r）⇒ 本层不适用"
                % (cached, SANITIZER))

    entries, how = load_compile_commands(build_dir)
    flags = load_link_flags(build_dir)
    if not entries or not flags:
        # ⚠ 「跑不了≠判红」：空清单 = **判不了**（理由同 L2 层）⇒ skip，不是 fail。
        return ("skip", "构建树里读不到编译/链接命令 ⇒ 本层**判不了**"
                         "（不是旗串缺失；旗串缺失的形态是**有命令但缺旗**）")
    ok, detail = judge_compile_commands(entries, REQUIRED_TOKENS)
    if not ok:
        return ("fail", "%s（口径：%s）" % (detail, how))
    ok2, detail2 = judge_link_flags(flags, REQUIRED_TOKENS)
    if not ok2:
        return ("fail", detail2)
    tree_flags = "%s；%s" % (detail, detail2)

    exes = _find_executables(build_dir, L3_EXECUTABLES)
    if not exes:
        return ("skip", "该树里找不到 %s ⇒ 本层跑不了"
                % " / ".join(L3_EXECUTABLES))
    missing = [n for n in L3_EXECUTABLES if n not in exes]
    hits: list[str] = []
    unrunnable: list[str] = []
    ran: list[str] = []
    for name, path in exes.items():
        try:
            proc = subprocess.run([path], capture_output=True, text=True,
                                  errors="replace", timeout=RUN_TIMEOUT)
        except subprocess.TimeoutExpired:
            unrunnable.append("%s: 运行超时（>%ds）" % (name, RUN_TIMEOUT))
            continue
        except OSError as exc:
            unrunnable.append("%s: 无法执行（%s）" % (name, exc))
            continue
        out = (proc.stdout or "") + (proc.stderr or "")
        found = _scan_reports(out)
        ran.append("%s（退出码 %d，报告 %d 条）" % (name, proc.returncode,
                                                 len(found)))
        for f in found:
            hits.append("%s: %s" % (name, f))
        if proc.returncode != 0 and not found:
            # ⚠ 退出码非 0 却**没有** TSan 报告 ⇒ 不是"跑不了"，是**套件在
            #   TSan 下真的失败了**（缺陷信号）⇒ 判红。
            hits.append("%s: 退出码 %d 且无 TSan 报告 ⇒ 套件在 TSan 下失败"
                        % (name, proc.returncode))
    tail = ("；未跑：" + " / ".join(missing)) if missing else ""
    if hits:
        return ("fail", "%s%s ⇒ 发现 %d 条 TSan 报告/失败：%s"
                % ("；".join(ran), tail, len(hits), " | ".join(hits[:10])))
    if unrunnable:
        # ⚠ 有可执行文件**跑不起来** ⇒ 本层**判不了** ⇒ skip（77），不是绿。
        return ("skip", "%s%s ⇒ 以下可执行文件跑不起来 ⇒ 本层**判不了**：%s"
                % ("；".join(ran), tail, " | ".join(unrunnable[:5])))
    return ("ok", "%s%s ⇒ 无 TSan 报告；该树旗串：%s"
            % ("；".join(ran), tail, tree_flags))


# ── 主流程 ────────────────────────────────────────────────────────────────
def _read_cmake_lists() -> str | None:
    try:
        with open(CMAKE_LISTS, encoding="utf-8") as f:
            return f.read()
    except OSError:
        return None


def main() -> int:
    ap = argparse.ArgumentParser(
        prog="tsan_gate.py",
        description="XGUI G7（TSan 侧）门禁：断言 TSan 旗串真落到命令上，且真能判红")
    ap.add_argument("--build-dir", default=None,
                    help="已存在的 TSan 构建树（L3 运行层；不给则不跑本层）")
    ap.add_argument("--self-check", action="store_true",
                    help="只跑 L0 判别力自检（故意含数据竞争的探针）")
    ap.add_argument("--no-probe", action="store_true",
                    help="只跑 L1（诊断用 ⇒ 报 77，不是绿）")
    ap.add_argument("--no-self-check", action="store_true",
                    help="跳过 L0 判别力自检（诊断用 ⇒ 报 77，不是绿）")
    ap.add_argument("--run-ctest", action="store_true",
                    help="L3：跑该构建树的 ctest 并扫描 TSan 报告")
    args = ap.parse_args()

    root = temp_root()
    if root is not None and not os.path.isdir(root):
        print("[tsan] SKIPPED: 临时根 %s 不存在（XGUI_SAN_TMPDIR/TMPDIR）"
              "⇒ 本门禁**判不了**（不是绿，也不是红）" % root, file=sys.stderr)
        print("[tsan] ⚠ 这是**环境未就绪**，不得视为通过。", file=sys.stderr)
        return 77
    if args.self_check and (args.build_dir or args.no_probe):
        print("[tsan] 用法错误：--self-check 不能与 --build-dir/--no-probe 同用",
              file=sys.stderr)
        return 2
    if args.run_ctest and not args.build_dir:
        print("[tsan] 用法错误：--run-ctest 需要 --build-dir", file=sys.stderr)
        return 2

    print("[tsan] G7（TSan 侧）门禁：旗串记号 %s" % list(REQUIRED_TOKENS))

    # ── L0 判别力自检（单独模式） ──
    if args.self_check:
        state, detail = self_check()
        if state == "skip":
            print("[tsan] L0 判别力自检 SKIPPED: %s" % detail)
            print("[tsan] ⚠ 这是**已登记的门禁空洞**，不得视为通过。",
                  file=sys.stderr)
            return 77
        if state == "fail":
            print("[tsan] L0 判别力自检 FAIL: %s" % detail, file=sys.stderr)
            print("[tsan] → 判红：这套旗子**不会**让数据竞争变成红灯 ⇒ "
                  "TSan 门禁是空的。", file=sys.stderr)
            return 1
        print("[tsan] L0 判别力自检：%s" % detail)
        print("[tsan] OK: TSan 旗串真能把数据竞争变成红灯")
        return 0

    # ── L1 源码层 ──
    text = _read_cmake_lists()
    if text is None:
        print("[tsan] SKIPPED: 读不到根 CMakeLists.txt", file=sys.stderr)
        return 77
    problems = check_source_branch(text)
    if problems:
        print("[tsan] FAIL: L1 源码层 %d 处问题：" % len(problems), file=sys.stderr)
        for p in problems:
            print("  · %s" % p, file=sys.stderr)
        print("[tsan] → 判红：TSan 旗串没有可靠地落到编译/链接命令上。",
              file=sys.stderr)
        return 1
    print("[tsan] L1 源码层：thread 分支的编译旗与链接旗都含 %s，且未被条件包住"
          % REQUIRED_TOKENS[0])

    # ── L2 探针层 ──
    l2_state = "skipped"
    if args.no_probe:
        print("[tsan] L2 探针层：按 --no-probe 跳过")
    else:
        workdir, why = mkdtemp_or_none("xgui_tsan_probe_")
        if workdir is None:
            print("[tsan] L2 探针层 SKIPPED: %s" % why)
            print("[tsan] ⚠ 这是**环境未就绪**，不得视为通过，也不得判红。")
        else:
            try:
                state, detail = probe_compile_commands(REPO, workdir)
                if state == "skip":
                    print("[tsan] L2 探针层 SKIPPED: %s" % detail)
                    print("[tsan] ⚠ 这是**已登记的门禁空洞**，不得视为通过。")
                else:
                    entries, _how = load_compile_commands(workdir)
                    lflags = load_link_flags(workdir)
                    if not entries or not lflags:
                        # ⚠ **「跑不了≠判红」**：一份**空**的命令清单，可能是"这棵
                        #   树没有可编译目标"或"读到了错误的树" ⇒ 问一句「这个失败
                        #   换个环境还会发生吗？」——**不会** ⇒ 属**环境未就绪** ⇒
                        #   报 77（SKIPPED），**不得判红**（否则每棵干净隔离树都
                        #   会挂一条与交付无关的红）。
                        #   ⇒ 真正"旗串没落到编译命令上"的形态是**有命令、但命令
                        #   里缺旗**（那由 judge_compile_commands 判红）⇒ 两者
                        #   **不可混**。
                        print("[tsan] L2 探针层 SKIPPED: 构建树里读不到编译/链接命令"
                              " ⇒ 本层**判不了**（不是旗串缺失）")
                        print("[tsan] ⚠ 这是**环境未就绪**，不得视为通过，也不得判红。")
                    else:
                        ok, jd = judge_compile_commands(entries, REQUIRED_TOKENS)
                        if not ok:
                            print("[tsan] L2 探针层 FAIL: %s" % jd, file=sys.stderr)
                            print("[tsan] → 判红：旗串没有落到**每一条**编译命令上。"
                                  "（旗串写在 CMakeLists 里 ≠ 旗串进了编译命令）",
                                  file=sys.stderr)
                            return 1
                        ok2, jd2 = judge_link_flags(lflags, REQUIRED_TOKENS)
                        if not ok2:
                            print("[tsan] L2 探针层 FAIL: %s" % jd2, file=sys.stderr)
                            print("[tsan] → 判红：链接期没有消毒器运行时。",
                                  file=sys.stderr)
                            return 1
                        l2_state = "ok"
                        print("[tsan] L2 探针层：%s；%s" % (jd, jd2))
            finally:
                shutil.rmtree(workdir, ignore_errors=True)

    # ── L0 判别力自检（默认跑） ──
    l0_state = "skipped"
    if args.no_self_check:
        print("[tsan] L0 判别力自检：按 --no-self-check 跳过")
    else:
        state, detail = self_check()
        l0_state = state
        if state == "fail":
            print("[tsan] L0 判别力自检 FAIL: %s" % detail, file=sys.stderr)
            print("[tsan] → 判红：这套旗子**不会**让数据竞争变成红灯 ⇒ "
                  "TSan 门禁是空的。", file=sys.stderr)
            return 1
        if state == "skip":
            print("[tsan] L0 判别力自检 SKIPPED: %s" % detail)
        else:
            print("[tsan] L0 判别力自检：%s" % detail)

    # ── L3 运行层 ──
    l3_state = "not-requested"
    if args.build_dir:
        build_dir = os.path.abspath(args.build_dir)
        if args.run_ctest:
            state, detail = run_ctest_scan(build_dir)
        else:
            state, detail = run_build_tree(build_dir)
        l3_state = state
        if state == "fail":
            print("[tsan] L3 运行层 FAIL: %s" % detail, file=sys.stderr)
            print("[tsan] → 判红：TSan 构建树的套件里**有**竞争报告/失败。",
                  file=sys.stderr)
            return 1
        if state == "skip":
            print("[tsan] L3 运行层 SKIPPED: %s" % detail)
        else:
            print("[tsan] L3 运行层：%s" % detail)
    else:
        # ⚠ **如实登记**：本层没跑 ≠ 本层没问题（"跑不了"与"没问题"是两件事）。
        print("[tsan] L3 运行层：未提供构建树 ⇒ 本层**未核验**"
              "（加 --build-dir DIR 才跑：跑套件并扫描 TSan 报告）")

    # ── 结论 ──
    if l2_state != "ok":
        print("[tsan] ⚠ 未真正验证编译命令（L2 未跑成）⇒ 报 77 = SKIPPED，"
              "不是绿。", file=sys.stderr)
        return 77
    if l0_state != "ok":
        print("[tsan] ⚠ 判别力自检未跑成 ⇒ 报 77 = SKIPPED，不是绿。",
              file=sys.stderr)
        return 77
    if l3_state == "skip":
        print("[tsan] ⚠ L3 未核验 ⇒ 报 77 = SKIPPED，不是绿。", file=sys.stderr)
        return 77
    print("[tsan] OK: TSan 旗串落到了编译与链接命令上，且真能把数据竞争变成红灯")
    return 0


if __name__ == "__main__":
    sys.exit(main())
