#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G7（UBSan 侧）：未定义行为消毒器**转硬**核验
#
#  为什么要有这个门禁：
#    `tools/asan_gate.py` 只核验"消毒器旗串**落位**"（旗在不在编译命令上），
#    它自己文件头的注释里写得很清楚：**不含**"全量套件在消毒器下无报告"这一半。
#    ⇒ 此前 UBSan 这一侧存在**两个叠加的空洞**：
#      ① **旗串没转硬**：UBSan 默认是**可恢复**模式 —— 发现 UB 只打印一行
#         "runtime error:" 然后**继续跑** ⇒ 进程退出码仍是 0 ⇒
#         **任何 UBSan 发现都不可能让测试变红**（"UBSan 在跑"与"UBSan 能判红"
#         是两件事，前者不等于后者）；
#      ② **没有编排**：门禁清单里根本没有 UBSAN 这一档 ⇒ 就算旗串补对了，
#         门禁编排也不会执行任何 UBSan 检查。
#    ⇒ 这两个洞在"跑完了、退出码 0"的表象下**完全不可见** —— 这正是本门禁
#      要防的静默失效。
#
#  本门禁防的静默失效（逐条对应）：
#    · 转硬记号被删掉（`-fno-sanitize-recover=undefined`）⇒ UBSan 退回可恢复
#      模式 ⇒ 判不了红；
#    · 转硬记号只写在**编译旗**里、链接旗没有（链接期缺消毒器运行时）；
#    · 旗串被包在恒假条件里（`if(TARGET …)`）⇒ 旗串永远不生效；
#    · 部分目标没带旗 ⇒ 覆盖面残缺 ⇒ 那些目标的缺陷照样漏过；
#    · 旗"在"但被显式关掉（`-fno-sanitize=<消毒器名>`）⇒ 最隐蔽的一种。
#
#  三层判据 + 一个判别力自检（逐层收紧；**跑不了就报 77 = SKIPPED，绝不静默通过**）：
#
#   **L1 源码层**（不需要 cmake）：根 `CMakeLists.txt` 的 `XGUI_SANITIZE` 的
#     `undefined` 分支里，`add_compile_options(…)` 与 `add_link_options(…)`
#     **都**必须含 `-fsanitize=undefined` **与** `-fno-sanitize-recover=undefined`；
#     且这两句**不得被包在条件里**（`if(TARGET …)` 恒假 ⇒ 旗串永远不生效）。
#     ⚠ 解析口径**照抄** `tools/asan_gate.py` 的 `_branch_body` / `_line_depths` /
#       `_chain_header_depth` 三段逻辑（"分支所在 if/elseif 链的**表头**深度"
#       才是"是否被包住"的判据；直接用分支行自己的深度会把每个 elseif 误判）。
#
#   **L2 探针层**（默认；需要 cmake，**一个字节都不编译**）：用 cmake 以
#     `-DXGUI_SANITIZE=undefined` **只配置**一个临时探针树，读它的
#     `compile_commands.json` ⇒ 断言两个记号**真的出现在每一条**编译命令里
#     （口径同 `asan_gate.py` 的 `judge_compile_commands`：**部分目标没带 ⇒
#     覆盖面残缺 ⇒ 那些目标的缺陷照样漏过** ⇒ 是"每一条"不是"至少一条"），
#     并核验每条**可执行文件**的链接命令同样带旗（口径同 `judge_link_flags`）。
#     ⇒ cmake 不可用 / 配置失败 / 临时根建不出来 ⇒ **77 = SKIPPED**，**绝不**
#       当成通过。
#     ⚠ **临时根建不出来时 `workdir` 是 None** ⇒ 清理临时目录**必须判空**：
#       `shutil.rmtree(None, ignore_errors=True)` 在 Python 3.14 上**照样抛
#       TypeError**（`os.lstat(None)`）⇒ 未捕获异常 ⇒ rc=1 ⇒ **伪装成"门禁
#       判红"**（假红）⇒ 而"建不出来"是**环境未就绪**，必须落到 77。
#
#   **L3 运行层**（可选，`--build-dir DIR`）：核验一个**已存在**的 UBSan 构建树：
#     跑该树里的 `xgui_contract_tests` / `xgui_unit_tests` /
#     `xgui_integration_tests`，扫描 stdout/stderr 里的 `runtime error:` 与
#     `UndefinedBehaviorSanitizer` ⇒ 有 ⇒ 判红并**逐条点名**（文件:行 + 错误
#     类型）；构建树不存在 ⇒ **77 = SKIPPED**。
#
#   **L0 判别力自检**（默认跑；`--self-check` 可单独跑）：**一个永远判红的门禁
#     和一个永远判绿的门禁，在"跑完了退出码 0"的表象下无法区分** ⇒ 本门禁
#     自带一个**已知答案**的自检：用**同一套旗串**编译并运行一个**故意含 UB**
#     的探针 TU ⇒ 断言 ① 运行时确实打印了 `runtime error:`，且 ② 进程退出码
#     **非 0**（转硬 ⇒ 遇错即止）。
#     ⚠ 判据与自检**共用同一份旗串来源**（`REQUIRED_TOKENS`）⇒ 谁削弱了判据，
#       自检立刻抓住（"尺子口径坏了必须被抓住"）。
#     ⚠ 自检还编译一个**对照组**（去掉转硬记号 ⇒ 可恢复模式）⇒ 断言对照组的
#       退出码是 0 ⇒ 证明"判红"确实是**转硬记号**带来的，不是别的偶然因素。
#     ⚠ **"环境未就绪"与"判据坏了"必须分开**（与 asan / tsan 两档**同构**）：
#       没有编译器 / 本机工具链做不出 UBSan 二进制 / 探针跑不起来 ⇒
#       **77 = SKIPPED**（不是红）；带旗却抓不住 UB、退出码仍是 0、对照组
#       不听话 ⇒ **判红**（尺子坏了是真缺陷，不能稀释成"环境未就绪"）。
#     ⚠ 探针 TU 落在 `tempfile` 临时目录里，**不进仓库**。
#
#  用法：
#     python3 tools/ubsan_gate.py                     # L1 + L2 + L0 自检（默认）
#     python3 tools/ubsan_gate.py --self-check        # 只跑判别力自检
#     python3 tools/ubsan_gate.py --build-dir DIR     # 加 L3 运行层
#     python3 tools/ubsan_gate.py --no-probe          # 只跑 L1（诊断用 ⇒ 报 77）
#
#  退出码：0 = 通过；1 = 判红；2 = 用法错误；77 = SKIPPED（ctest 的 SKIP 码）
#
#  ⚠ 本门禁**不替代**跑全量 UBSan 套件的流程（那要分钟级重编，不适合进每次
#    提交的 ctest）：本门禁保证"**这套旗子真的会让 UB 变成红灯**"，L3 则在
#    给定构建树时补上"**全量套件在消毒器下无报告**"这一半。两者缺一，
#    G7 的 UBSan 侧都是空的。
# =============================================================================
"""XGUI G7（UBSan 侧）门禁：断言 UBSan 已**转硬**且旗串真的落到编译/链接命令上。"""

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
SANITIZER = "undefined"

#: 旗串里**必须出现**的记号（编译旗与链接旗各一份）。
#:   ⚠ `HARD_TOKEN` 是**转硬**记号：UBSan 默认**可恢复**（打印一行就继续跑
#:     ⇒ 退出码仍 0 ⇒ 永远判不了红）；没有它，这个门禁就只是在核验"一个
#:     判不了红的消毒器开着" ⇒ 形同虚设。
REQUIRED_TOKENS = ("-fsanitize=undefined", "-fno-sanitize-recover=undefined")
HARD_TOKEN = "-fno-sanitize-recover=undefined"

#: 探针**只配置不编译**；给足超时（大工程 configure 本身不便宜）。
PROBE_TIMEOUT = 900
#: L3 单个测试可执行文件的超时。
RUN_TIMEOUT = 900
#: 自检探针的编译/运行超时。
SELFCHECK_TIMEOUT = 300

# ── CMake 文本解析（口径见 L1 的说明） ─────────────────────────────────────
#: 打开一个块的关键字（行首）。`elseif(`/`else:` **不**算（不改变块深度）。
BLOCK_OPEN = re.compile(r"^(if|foreach|while|function|macro)\s*\(")
#: 关闭一个块的关键字（行首）。
BLOCK_CLOSE = re.compile(r"^(endif|endforeach|endwhile|endfunction|endmacro)\s*\(")
#: 消毒器分支：`if(XGUI_SANITIZE STREQUAL "undefined")` / `elseif(...)`。
BRANCH_RE = re.compile(
    r"^(?:if|elseif)\s*\(\s*XGUI_SANITIZE\s+STREQUAL\s+\"(\w+)\"\s*\)")
#: 旗串语句。
COMPILE_OPTS_RE = re.compile(r"^add_compile_options\s*\((.*)\)\s*$")
LINK_OPTS_RE = re.compile(r"^add_link_options\s*\((.*)\)\s*$")

#: "消毒器被显式关闭"的记号。
#:   ⚠ **不是** `-fno-sanitize=` 的裸前缀：`"-fno-sanitize=" in cmd` 不会命中
#:     `-fno-sanitize-recover=undefined`（"sanitize" 后面跟的是 "-" 而不是
#:     "="）⇒ 但本门禁**显式**写出这个区分，免得后人把两串混为一谈。
#:   ⇒ 真正的"显式关闭"形如 `-fno-sanitize=address` / `-fno-sanitize=undefined`。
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
    """L1：核验根 CMakeLists.txt 的 `undefined` 分支。返回问题列表（空 = 通过）。"""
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
        return ["根 CMakeLists.txt 里没有 `XGUI_SANITIZE STREQUAL \"undefined\"` "
                "分支 ⇒ UBSan 构型无法被启用"]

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
                f" ⇒ 旗名写错，或**转硬记号**（{HARD_TOKEN}）被删掉了"
                f"（没有它 UBSan 只打印一行就继续跑 ⇒ 永远判不了红）")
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
                f" ⇒ 链接期缺**转硬**记号（{HARD_TOKEN}）")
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
         ⚠ `-fno-sanitize-recover=undefined`（**转硬**记号）**不是**这一类：
          它的 "sanitize" 后面跟的是 "-" ⇒ 不得被当成"显式关闭"。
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


# ── L2：探针层 ────────────────────────────────────────────────────────────
def probe_compile_commands(source_dir: str, workdir: str) -> tuple[str, str]:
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
#: 故意含 UB 的探针 TU：**有符号整数溢出**。
#:   ⚠ 选它有两个理由：① 它是**确定性**的 UB（每次都触发，不是概率性的）；
#:     ② 它**不会崩** ⇒ 在**可恢复**模式下进程会**继续跑完**并返回 0 ⇒
#:     正好用来对照"转硬 / 不转硬"两种模式的退出码差异。
#:   ⚠ 探针 TU 只落在 `tempfile` 临时目录里，**不进仓库**。
PROBE_TU = """// XGUI UBSan 判别力探针（故意含 UB）：有符号整数溢出。
#include <climits>
int main() {
    volatile int a = INT_MAX;
    volatile int b = a + 1;   // ← 有符号整数溢出：UB（UBSan: signed integer overflow）
    (void)b;
    return 0;
}
"""


def probe_flags() -> list[str]:
    """自检探针用的编译旗 —— **与判据同一份来源**。

    ⚠ 刻意**不**另写一份旗串：判据与自检共用 `REQUIRED_TOKENS` ⇒ 谁削弱了
      判据，自检立刻抓住（否则"尺子坏了"就没人喊疼）。
    """
    return list(REQUIRED_TOKENS) + ["-fno-omit-frame-pointer"]


def probe_flags_soft() -> list[str]:
    """对照组旗串：去掉**转硬**记号 ⇒ UBSan 退回**可恢复**模式。

    ⚠ 对照组存在的意义：证明"判红"确实是**转硬记号**带来的，而不是别的
      偶然因素（编译器版本、探针写法、环境里的 ASLR……）。
    """
    return [f for f in probe_flags() if f != HARD_TOKEN]


def find_cxx() -> str | None:
    """找一个支持 `-fsanitize=undefined` 的 C++ 驱动（None = 找不到）。

    ⚠ 只认 **g++ / clang++ / c++** 这类 Unix 风格驱动：MSVC 的 `cl` 不吃
      `-fsanitize=undefined`（它用自己的 `/fsanitize=` 语法）⇒ 认它只会得到
      一个必然失败的编译 ⇒ 如实报"跑不了"，不假装验过。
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


def _probe_env() -> dict:
    """探针运行用的**净化环境**（屏蔽会改变探针退出码语义的运行时选项）。

    ⚠ **为什么必须净化**（2026-10-25 负责人裁定；组员 W-ASANFULL 实测触发）：
      本门禁的 L0 判别力自检有**两个**探针：
        · **转硬版**（`-fno-sanitize-recover=undefined`）⇒ 遇错即止 ⇒ 退出码非 0；
        · **对照组**（只带 `-fsanitize=undefined`，**可恢复**）⇒ 遇错继续 ⇒ 退出码 0。
      而 UBSan 的"遇错是否即止"**也可以**由**运行时**选项 `UBSAN_OPTIONS=halt_on_error=1`
      决定 ⇒ 若**继承**了调用者的这个选项，对照组会被打断（退出码非 0）
      ⇒ 门禁把"环境差异"读成"旗串没起作用" ⇒ **假红**。
      （实测：组员导出 `UBSAN_OPTIONS=halt_on_error=1` 后 `xgui_gate_ubsan_gate.py`
        判红；清空环境后同一构型即 PASS ⇒ 非被测物缺陷。）

    ⇒ **处置**：探针运行时把 `UBSAN_OPTIONS` 里的 `halt_on_error=1` **改写为 0**
      （其余选项原样保留；未设置则不设置 ⇒ 保持默认值）。
      ⇒ 于是"转硬/可恢复"的差异**只由编译期旗串决定** ⇒ 门禁测的正是它声称要测的东西。
    """
    env = dict(os.environ)
    raw = env.get("UBSAN_OPTIONS")
    if raw:
        env["UBSAN_OPTIONS"] = re.sub(r"halt_on_error\s*=\s*1", "halt_on_error=0", raw)
    return env


def _run_probe(exe: str) -> tuple[int | None, str]:
    """运行探针。返回 (退出码, 输出)。"""
    try:
        proc = subprocess.run([exe], capture_output=True, text=True,
                              errors="replace", timeout=SELFCHECK_TIMEOUT,
                              env=_probe_env())
    except subprocess.TimeoutExpired:
        return (None, "探针运行超时（>%ds）" % SELFCHECK_TIMEOUT)
    except OSError as exc:
        return (None, "探针无法执行：%s" % exc)
    return (proc.returncode, (proc.stdout or "") + (proc.stderr or ""))


def self_check() -> tuple[str, str]:
    """L0 判别力自检。返回 ("ok"|"fail"|"skip", 说明)。

    两条断言**合起来**才证明"这套旗子真的会让 UB 变成红灯"：
      ① 转硬版探针运行时确实打印了 `runtime error:`（UB 被抓住）；
      ② 转硬版探针的退出码**非 0**（遇错即止 ⇒ 红灯）；
      ③ 对照组（去掉转硬记号）退出码是 0（可恢复模式 ⇒ 证明差异来自转硬记号）。

    ⚠ "环境未就绪"（没有编译器 / 编译器做不出 UBSan 二进制 / 探针跑不起来）
      一律报 **skip** ⇒ 上层报 77；"判据本身坏了"（带旗却抓不住 / 抓住了
      却不红 / 对照组不听话）报 **fail** ⇒ 上层报红。两者的处置完全不同，
      **不可混**（口径与 `tools/asan_gate.py` / `tools/tsan_gate.py` 的 L0 同构）。
    """
    cxx = find_cxx()
    if cxx is None:
        return ("skip", "PATH 里没有 g++/clang++/c++ ⇒ 自检探针跑不了"
                         "（本机编译器是否支持 -fsanitize=undefined 未验证）")
    workdir, _tmp_why = mkdtemp_or_none("xgui_ubsan_selfcheck_")
    if not workdir:
        return ("skip", "临时目录建不出来 ⇒ 自检探针跑不了（环境未就绪）")
    try:
        src = os.path.join(workdir, "ubsan_probe.cpp")
        with open(src, "w", encoding="utf-8", newline="\n") as f:
            f.write(PROBE_TU)

        hard_exe = os.path.join(workdir, "probe_hard")
        ok, detail = _compile_probe(cxx, probe_flags(), src, hard_exe)
        if not ok:
            # ⚠ 探针用的是**本门禁自己的**旗串（不是仓库的）⇒ 编译失败只说明
            #   **这台机器的编译器/运行时**做不出 UBSan 二进制 ⇒ 环境未就绪
            #   ⇒ 77，**不是红**（口径与 `tools/asan_gate.py` /
            #   `tools/tsan_gate.py` 的 L0 同构）。
            return ("skip", "UBSan 探针编译失败（⇒ 本机工具链做不出 UBSan 二进制，"
                            "属环境未就绪）：%s" % detail)
        hrc, hout = _run_probe(hard_exe)
        if hrc is None:
            return ("skip", "转硬探针跑不了 ⇒ 环境未就绪：%s" % hout)
        if "runtime error:" not in hout:
            return ("fail", "转硬探针运行后**没有**打印 `runtime error:` ⇒ "
                            "UB 没被抓住（旗串根本没生效？）")
        if hrc == 0:
            return ("fail", "转硬探针退出码 = 0 ⇒ 这套旗子**不会**让 UB 变红灯"
                            "（UBSan 仍是可恢复模式：打印一行就继续跑）")

        # 对照组：去掉转硬记号 ⇒ 必须退回"可恢复"（退出码 0）。
        soft_exe = os.path.join(workdir, "probe_soft")
        ok2, detail2 = _compile_probe(cxx, probe_flags_soft(), src, soft_exe)
        if not ok2:
            return ("skip", "对照探针编译失败 ⇒ 自检无法下结论：%s" % detail2)
        src_rc, sout = _run_probe(soft_exe)
        if src_rc is None:
            return ("skip", "对照探针跑不了 ⇒ 自检无法下结论：%s" % sout)
        if src_rc != 0:
            return ("fail", "对照探针（去掉 %s）退出码 = %d（期望 0：可恢复模式）"
                            " ⇒ 本机 UBSan 的可恢复行为与预期不符，自检结论不可信"
                            % (HARD_TOKEN, src_rc))
        hit = next((ln.strip() for ln in hout.splitlines()
                    if "runtime error:" in ln), "")
        return ("ok", "故意 UB 的探针**确实被抓住**：转硬版退出码 = %d（≠0 ⇒ 红灯）、"
                      "对照组（去掉 %s）退出码 = 0 ⇒ 差异确实来自转硬记号；"
                      "探针输出：%s" % (hrc, HARD_TOKEN, hit))
    finally:
        shutil.rmtree(workdir, ignore_errors=True)


# ── L3：运行层 ────────────────────────────────────────────────────────────
#: L3 要跑的测试可执行文件。
L3_EXECUTABLES = ("xgui_contract_tests", "xgui_unit_tests", "xgui_integration_tests")

#: UBSan 报告行：`file:line:col: runtime error: <错误类型与细节>`。
REPORT_LINE_RE = re.compile(
    r"^(?P<file>[^\s:][^:]*):(?P<line>\d+):(?P<col>\d+):\s*"
    r"runtime error:\s*(?P<msg>.+)$")
#: 任何 UBSan 报告痕迹（逐行扫描用）。
REPORT_HIT_RE = re.compile(r"runtime error:|UndefinedBehaviorSanitizer")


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


def _scan_reports(text: str) -> list[str]:
    """从输出里抽出 UBSan 报告，**逐条点名**（文件:行 + 错误类型）。"""
    out: list[str] = []
    for ln in text.splitlines():
        s = ln.strip()
        if not s or not REPORT_HIT_RE.search(s):
            continue
        m = REPORT_LINE_RE.match(s)
        if m:
            out.append("%s:%s:%s · %s" % (m.group("file"), m.group("line"),
                                          m.group("col"), m.group("msg")))
        else:
            out.append(s)
    return out


def run_build_tree(build_dir: str) -> tuple[str, str]:
    """L3：跑该构建树的测试可执行文件并扫描 UBSan 报告。

    返回 ("ok"|"fail"|"skip", 说明)。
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
    tree_flags = detail if ok else "⚠ " + detail
    ok2, detail2 = judge_link_flags(flags, REQUIRED_TOKENS)
    tree_flags += "；%s" % (detail2 if ok2 else "⚠ " + detail2)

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
    if hits:
        detail = "；".join(ran) + ("；未跑：" + " / ".join(missing)
                                   if missing else "")
        return ("fail", detail + " ⇒ 发现 %d 条 UBSan 报告：%s"
                % (len(hits), " | ".join(hits[:10])))
    if unrunnable:
        # ⚠ 有可执行文件**跑不起来** ⇒ 本层**判不了** ⇒ skip（77），不是绿。
        detail = "；".join(ran) + ("；未跑：" + " / ".join(missing)
                                   if missing else "")
        return ("skip", detail + " ⇒ 以下可执行文件跑不起来 ⇒ 本层**判不了**：%s"
                % " | ".join(unrunnable[:5]))
    detail = "；".join(ran) + ("；未跑：" + " / ".join(missing)
                               if missing else "")
    return ("ok", detail + " ⇒ 无 UBSan 报告；该树旗串：%s（口径：%s）"
            % (tree_flags, how))


# ── 主流程 ────────────────────────────────────────────────────────────────
def _read_cmake_lists() -> str | None:
    try:
        with open(CMAKE_LISTS, encoding="utf-8") as f:
            return f.read()
    except OSError:
        return None


def main() -> int:
    ap = argparse.ArgumentParser(
        prog="ubsan_gate.py",
        description="XGUI G7（UBSan 侧）门禁：断言 UBSan 已转硬且旗串真落到命令上")
    ap.add_argument("--build-dir", default=None,
                    help="已存在的 UBSan 构建树（L3 运行层；不给则不跑本层）")
    ap.add_argument("--self-check", action="store_true",
                    help="只跑 L0 判别力自检（故意含 UB 的探针）")
    ap.add_argument("--no-probe", action="store_true",
                    help="只跑 L1 源码层（诊断用 ⇒ 本门禁未真正验证 ⇒ 报 77）")
    ap.add_argument("--no-self-check", action="store_true",
                    help="跳过 L0 判别力自检（诊断用 ⇒ 报 77，不是绿）")
    args = ap.parse_args()

    root = temp_root()
    if root is not None and not os.path.isdir(root):
        print("[ubsan] SKIPPED: 临时根 %s 不存在（XGUI_SAN_TMPDIR/TMPDIR）"
              "⇒ 本门禁**判不了**（不是绿，也不是红）" % root, file=sys.stderr)
        print("[ubsan] ⚠ 这是**环境未就绪**，不得视为通过。", file=sys.stderr)
        return 77
    if args.self_check and (args.build_dir or args.no_probe):
        print("[ubsan] 用法错误：--self-check 不能与 --build-dir/--no-probe 同用",
              file=sys.stderr)
        return 2

    print("[ubsan] G7（UBSan 侧）门禁：旗串记号 %s" % list(REQUIRED_TOKENS))

    # ── L0 判别力自检（单独模式） ──
    if args.self_check:
        state, detail = self_check()
        if state == "skip":
            print("[ubsan] L0 判别力自检 SKIPPED: %s" % detail)
            print("[ubsan] ⚠ 这是**已登记的门禁空洞**，不得视为通过。",
                  file=sys.stderr)
            return 77
        if state == "fail":
            print("[ubsan] L0 判别力自检 FAIL: %s" % detail, file=sys.stderr)
            print("[ubsan] → 判红：这套旗子**不会**让 UB 变成红灯 ⇒ "
                  "UBSan 门禁是空的。", file=sys.stderr)
            return 1
        print("[ubsan] L0 判别力自检：%s" % detail)
        print("[ubsan] OK: UBSan 已转硬 ⇒ UB 会变成红灯")
        return 0

    # ── L1 源码层 ──
    text = _read_cmake_lists()
    if text is None:
        print("[ubsan] SKIPPED: 读不到根 CMakeLists.txt", file=sys.stderr)
        return 77
    problems = check_source_branch(text)
    if problems:
        print("[ubsan] FAIL: L1 源码层 %d 处问题：" % len(problems), file=sys.stderr)
        for p in problems:
            print("  · %s" % p, file=sys.stderr)
        print("[ubsan] → 判红：UBSan 旗串没有可靠地落到编译/链接命令上。",
              file=sys.stderr)
        return 1
    print("[ubsan] L1 源码层：undefined 分支的编译旗与链接旗都含 %s 与 %s，"
          "且未被条件包住" % (REQUIRED_TOKENS[0], HARD_TOKEN))

    # ── L2 探针层 ──
    l2_state = "skipped"
    if args.no_probe:
        print("[ubsan] L2 探针层：按 --no-probe 跳过")
    else:
        workdir, _tmp_why = mkdtemp_or_none("xgui_ubsan_probe_")
        try:
            state, detail = probe_compile_commands(REPO, workdir)
            if state == "skip":
                print("[ubsan] L2 探针层 SKIPPED: %s" % detail)
                print("[ubsan] ⚠ 这是**已登记的门禁空洞**，不得视为通过。")
            else:
                entries, _how = load_compile_commands(workdir)
                lflags = load_link_flags(workdir)
                if not entries or not lflags:
                    # ⚠ **「跑不了≠判红」**：空的命令清单 = **判不了**（可能是"这棵树
                    #   没有可编译目标"或"读到了错误的树"）⇒ **换个环境还会发生吗？**
                    #   不会 ⇒ 属**环境未就绪** ⇒ 报 77（SKIPPED），**不得判红**。
                    #   ⇒ "旗串没落到编译命令上"的真形态是**有命令、但命令里缺旗**
                    #   （由 judge_compile_commands 判红）⇒ 两者**不可混**。
                    print("[ubsan] L2 探针层 SKIPPED: 构建树里读不到编译/链接命令"
                          " ⇒ 本层**判不了**（不是旗串缺失）")
                    print("[ubsan] ⚠ 这是**环境未就绪**，不得视为通过，也不得判红。")
                else:
                    ok, jd = judge_compile_commands(entries, REQUIRED_TOKENS)
                    if not ok:
                        print("[ubsan] L2 探针层 FAIL: %s" % jd, file=sys.stderr)
                        print("[ubsan] → 判红：旗串没有落到**每一条**编译命令上。"
                              "（旗串写在 CMakeLists 里 ≠ 旗串进了编译命令）",
                              file=sys.stderr)
                        return 1
                    ok2, jd2 = judge_link_flags(lflags, REQUIRED_TOKENS)
                    if not ok2:
                        print("[ubsan] L2 探针层 FAIL: %s" % jd2, file=sys.stderr)
                        print("[ubsan] → 判红：链接期没有消毒器运行时/转硬记号。",
                              file=sys.stderr)
                        return 1
                    l2_state = "ok"
                    print("[ubsan] L2 探针层：%s；%s" % (jd, jd2))
        finally:
            # ⚠ **必须判 `workdir` 为空**：`shutil.rmtree(None, ignore_errors=True)`
            #   在 Python 3.14 上**照样抛 TypeError**（`os.lstat(None)`）⇒ 若临时
            #   目录建不出来（根存在但不可写 / 空间耗尽），这里会抛未捕获异常 ⇒
            #   Python 以 rc=1 退出 ⇒ **伪装成"门禁判红"**（假红）⇒ 而"建不出来"
            #   是**环境未就绪**，必须落到 77。
            #   ⇒ 口径与 `tools/asan_gate.py` / `tools/tsan_gate.py` 的 L2 守卫一致。
            if workdir:
                shutil.rmtree(workdir, ignore_errors=True)

    # ── L0 判别力自检（默认跑） ──
    l0_state = "skipped"
    if args.no_self_check:
        print("[ubsan] L0 判别力自检：按 --no-self-check 跳过")
    else:
        state, detail = self_check()
        l0_state = state
        if state == "fail":
            print("[ubsan] L0 判别力自检 FAIL: %s" % detail, file=sys.stderr)
            print("[ubsan] → 判红：这套旗子**不会**让 UB 变成红灯 ⇒ "
                  "UBSan 门禁是空的。", file=sys.stderr)
            return 1
        if state == "skip":
            print("[ubsan] L0 判别力自检 SKIPPED: %s" % detail)
        else:
            print("[ubsan] L0 判别力自检：%s" % detail)

    # ── L3 运行层 ──
    l3_state = "not-requested"
    if args.build_dir:
        build_dir = os.path.abspath(args.build_dir)
        state, detail = run_build_tree(build_dir)
        l3_state = state
        if state == "fail":
            print("[ubsan] L3 运行层 FAIL: %s" % detail, file=sys.stderr)
            print("[ubsan] → 判红：UBSan 构建树的套件里**有**未定义行为报告。",
                  file=sys.stderr)
            return 1
        if state == "skip":
            print("[ubsan] L3 运行层 SKIPPED: %s" % detail)
        else:
            print("[ubsan] L3 运行层：%s" % detail)
    else:
        # ⚠ **如实登记**：本层没跑 ≠ 本层没问题（"跑不了"与"没问题"是两件事）。
        print("[ubsan] L3 运行层：未提供构建树 ⇒ 本层**未核验**"
              "（加 --build-dir DIR 才跑：跑套件并扫描 UBSan 报告）")

    # ── 结论 ──
    if l2_state != "ok":
        print("[ubsan] ⚠ 未真正验证编译命令（L2 未跑成）⇒ 报 77 = SKIPPED，"
              "不是绿。", file=sys.stderr)
        return 77
    if l0_state != "ok":
        print("[ubsan] ⚠ 判别力自检未跑成 ⇒ 报 77 = SKIPPED，不是绿。",
              file=sys.stderr)
        return 77
    if l3_state == "skip":
        print("[ubsan] ⚠ L3 未核验 ⇒ 报 77 = SKIPPED，不是绿。", file=sys.stderr)
        return 77
    print("[ubsan] OK: UBSan 已转硬（%s）且旗串落到了编译与链接命令上"
          % HARD_TOKEN)
    return 0


if __name__ == "__main__":
    sys.exit(main())
