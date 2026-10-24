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
#  四层判据（逐层收紧；**跑不了就报 77 = SKIPPED，绝不静默通过**）：
#
#   **L1 源码层**（不需要 cmake）：根 `CMakeLists.txt` 的 `XGUI_SANITIZE` 分支
#     里，`address` / `undefined` / `thread` **三档**都必须有
#     `add_compile_options(-fsanitize=…)` **与** `add_link_options(-fsanitize=…)`；
#     且这两句**不得被包在条件里**（`if(TARGET …)` 恒假 ⇒ 旗串永远不生效）。
#     **编译旗与链接旗缺一不可**：只有编译旗 ⇒ 链接期没有消毒器运行时。
#     ★ **`fuzz` 档不同构**（负责人裁定 2026-10-24，入口② 收窄之后）：
#     libFuzzer 运行时**自带 `main`** ⇒ `-fsanitize=fuzzer` **不得全局挂**
#     ⇒ 该档的旗串**故意拆成两段**：**ASan 全局挂**（ASan 不提供 `main` ⇒ 不与
#     任何自带 `main` 的目标冲突；且**库代码也被插桩** ⇒ 靶子里调库的那段不是
#     干净的）＋ **fuzzer 只挂 fuzz 靶子**（`tests/Fuzz/CMakeLists.txt` 用
#     `target_compile_options` / `target_link_options` 精确落位 ⇒ 不污染其它目标）。
#     ⇒ 对 `fuzz` 判的是**反向 + 落位**三条（见 `check_fuzz_scope`）：
#     **全局不得有 fuzzer 旗** ＋ **全局必须有 ASan 旗** ＋ **靶子上必须有
#     fuzzer 旗**。
#     ⚠ **本档判据曾按"分支里必须有全局编译旗＋链接旗"写** ⇒ 入口② 收窄后
#       **判红** ⇒ 那是**量具与设计漂移**（门禁问的问题不再是设计要保证的东西）
#       ⇒ 现按新设计改判据。★ **判据不是被放宽，是换了正确的问题**：
#       旧问题「分支里有全局旗吗」在收窄后**必然答否** ⇒ 恒红 ⇒ 量具失效；
#       新问题「全局误挂 fuzzer 了吗 / 全局有 ASan 吗 / 靶子上有 fuzzer 吗」
#       三条都**可证伪**且**都有牙**。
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
#   **L0 判别力自检**（默认跑；`--no-self-check` 可跳过）：**一个永远判红的门禁
#     和一个永远判绿的门禁，在"跑完了退出码 0"的表象下无法区分** ⇒ 本门禁
#     自带一个**已知答案**的自检：用**与判据同一份旗串来源**编译并运行一个
#     **故意堆越界**的探针 TU ⇒ 断言 ① 运行时确实打印了 ASan 报告（越界被
#     抓住），且 ② 进程退出码**非 0**（⇒ 测试进程会变红）。
#     ⚠ 判据与自检**共用同一份旗串来源**（`REQUIRED_TOKENS["address"]`）⇒ 谁削弱
#       了判据，自检立刻抓住（"尺子口径坏了必须被抓住"）。
#     ⚠ 自检还编译一个**对照组**（去掉消毒器旗）⇒ 断言对照组**抓不住**且退出码
#       是 0 ⇒ 证明"判红"确实是**消毒器旗**带来的，不是别的偶然因素。
#     ⚠ 探针 TU 与 `tools/watch_san.sh` 的 **address 档是同一份**（故意堆越界）
#       ⇒ 两处不会各写一套而漂移。
#     ⚠ 探针 TU 只落在 `tempfile` 临时目录里，**不进仓库**。
#     ⚠ **口径与 `tools/ubsan_gate.py` / `tools/tsan_gate.py` 同构**（三档的 L0
#       形态一致）："跑不了"（没有编译器 / 编译器不支持 / ASan 运行时起不来）
#       ⇒ **77**，绝不 0、也绝不 1。
#     ⚠ **两档归类**（AGENTS §3.5 第 9 条）在本档的落法：
#       · "跑不了" ⇒ **77**（环境**不具备评估条件**）；
#       · "跑得起来，却确凿地证明判据无效"（例如**对照组**——去掉消毒器旗的探针
#         **也**报了越界 ⇒ 说明环境注入了别的消毒器旗）⇒ **判红，不是 77**：
#         环境被污染必须有人处理，降成 77 会让它**静默**通过 ⇒ 反而削弱门禁。
#
#  用法：
#     python3 tools/asan_gate.py                     # L1 + L2 + L0 自检（默认）
#     python3 tools/asan_gate.py --build-dir DIR     # 加 L3
#     python3 tools/asan_gate.py --build-dir DIR --run-ctest
#     python3 tools/asan_gate.py --no-probe          # 只跑 L1（诊断用 ⇒ 报 77）
#     python3 tools/asan_gate.py --no-self-check     # 跳过 L0 自检（诊断用 ⇒ 报 77）
#
#  退出码：0 = 通过；1 = 判红；2 = 用法错误；77 = SKIPPED（ctest 的 SKIP 码）
#
#  ⚠ 本门禁**不替代** `tools/build_wsl.sh asan`（那才是跑全量 ASan 套件的
#    流程门禁）：本门禁只保证"**消毒器确实开着、且真能把越界变成红灯**"，不含
#    "**全量套件在消毒器下无报告**"这一半。两者缺一，G7 都是空的。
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
#: 自检探针的编译/运行超时。
SELFCHECK_TIMEOUT = 300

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
        if san == "fuzz":
            # ★ `fuzz` 档**不同构**（判据见 `check_fuzz_scope` 与文件头）：
            #   该分支**故意**不挂全局 fuzzer 旗 ⇒ 别的三档那条
            #   「分支里必须有编译旗＋链接旗」判据在此**不适用** ⇒ 直接跳过。
            #   ⚠ "全局误挂 fuzzer 旗"由 `check_fuzz_scope` 的 **F-A** 统一判
            #     （它扫**全文件**，覆盖面 ⊇ 本分支 ⇒ 在此**不重复报**，
            #     免得同一个缺陷报两遍 ⇒ 报告噪声掩盖真问题）。
            continue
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


def check_fuzz_scope(root_text: str, fuzz_text: str) -> list[str]:
    """L1 扩展：**`fuzz` 档**的旗串作用域判据。返回问题列表（空 = 通过）。

    ★ **`fuzz` 档与其它三档不同构**（负责人裁定 2026-10-24）：libFuzzer 运行时
      **自带 `main`** ⇒ `-fsanitize=fuzzer` **不得全局挂** ⇒ 旗串**故意拆两段**：
      ASan 全局挂（不提供 `main` ⇒ 不冲突；且库代码也被插桩）＋ fuzzer 只挂靶子。
      ⇒ 本函数判**三条**（每条都**可证伪**、都有牙）：

      **F-A 全局不得挂 fuzzer 旗** —— 根 `CMakeLists.txt` 里任何一处
          `add_compile_options(…fuzzer…)` / `add_link_options(…fuzzer…)` ⇒ 判红
          （⇒ 自带 `main` 的目标链接期撞 `main` ⇒ **整个构型构建失败**
          ⇒ 这条入口此前一直是**构造性坏**的）。
      **F-B 全局必须有 ASan 旗** —— 打开 fuzz 档的那个块（条件里带 `fuzz` 的
          `if(…)`）必须有 `add_compile_options(-fsanitize=address…)` **与**
          `add_link_options(-fsanitize=address…)`
          ⇒ 否则**库代码不被插桩** ⇒ 靶子里调库的那段漏检。
      **F-C 靶子上必须有 fuzzer 旗** —— `tests/Fuzz/CMakeLists.txt` 必须有
          `target_compile_options(…fuzzer…)` **与** `target_link_options(…fuzzer…)`
          ⇒ 否则靶子**没有 libFuzzer 运行时、也没有 `main`**
          ⇒ 链接期只报 "undefined reference to main"（使用者看不懂真正的原因）。
    """
    problems: list[str] = []

    # ── F-A：全局不得挂 fuzzer 旗 ──
    for m in re.finditer(
            r"^[ \t]*(add_compile_options|add_link_options)[ \t]*\((.*?)\)",
            root_text, re.M | re.S):
        if "fuzzer" in m.group(2):
            problems.append(
                "fuzz|根 CMakeLists.txt 里出现全局 `%s(%s)`"
                " ⇒ fuzzer 旗**不得全局挂**（libFuzzer 自带 `main` ⇒ 自带 `main` "
                "的目标链接期撞 `main` ⇒ 整个构型构建失败）"
                % (m.group(1), " ".join(m.group(2).split())))

    # ── F-B：打开 fuzz 档的块里必须有全局 ASan 旗 ──
    root_lines = root_text.split("\n")
    fuzz_blocks = 0
    for i, ln in enumerate(root_lines):
        s = ln.strip()
        if not s.startswith("if(") or "fuzz" not in s.lower():
            continue
        fuzz_blocks += 1
        _end, body = _branch_body(root_lines, i)
        cm = None
        lm = None
        for b in body:
            c = COMPILE_OPTS_RE.match(b)
            if c and cm is None and "-fsanitize=address" in c.group(1):
                cm = c.group(1)
            l = LINK_OPTS_RE.match(b)
            if l and lm is None and "-fsanitize=address" in l.group(1):
                lm = l.group(1)
        if cm is None:
            problems.append(
                "fuzz|打开 fuzz 档的块 `%s` 里没有全局 "
                "`add_compile_options(-fsanitize=address…)`"
                " ⇒ **库代码不被插桩** ⇒ 靶子里调库的那段漏检" % s)
        if lm is None:
            problems.append(
                "fuzz|打开 fuzz 档的块 `%s` 里没有全局 "
                "`add_link_options(-fsanitize=address…)`"
                " ⇒ 链接期没有 ASan 运行时" % s)
    if fuzz_blocks == 0:
        problems.append(
            "fuzz|根 CMakeLists.txt 里找不到条件里带 `fuzz` 的 `if(…)` 块"
            " ⇒ 无法核验 fuzz 档的旗串作用域（入口② 是否还在？）")

    # ── F-C：靶子上必须有 fuzzer 旗 ──
    for kw, what in (("target_compile_options", "编译旗"),
                     ("target_link_options", "链接旗")):
        found = False
        for m in re.finditer(r"%s[ \t]*\((.*?)\)" % kw, fuzz_text, re.S):
            if "fuzzer" in m.group(1):
                found = True
                break
        if not found:
            problems.append(
                "fuzz|tests/Fuzz/CMakeLists.txt 里没有 `%s(…fuzzer…)`"
                " ⇒ 靶子**没有 libFuzzer 运行时、也没有 `main`**"
                " ⇒ 链接期只报 \"undefined reference to main\""
                "（使用者看不懂真正的原因）" % what)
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


# ── L0：判别力自检（阳性对照） ────────────────────────────────────────────
#: 故意**堆越界**的探针 TU：与 `tools/watch_san.sh` 的 **address 档同一份**。
#:   ⚠ 选它有两个理由：① 它是**确定性**的越界（每次都触发，不是概率性的）；
#:     ② 它**不带消毒器时不会崩** —— glibc 的 `malloc(8)` 可用区是 24 字节 ⇒
#:     `p[8]` 仍落在合法区内 ⇒ 对照组（去掉消毒器旗）**跑完并返回 0** ⇒
#:     正好用来对照"带旗 / 不带旗"两种模式的退出码差异。
#:   ⚠ 探针 TU 只落在 `tempfile` 临时目录里，**不进仓库**。
PROBE_TU = """// XGUI ASan 判别力探针（故意堆越界）：malloc(8) 后写 p[8]。
#include <cstdlib>
int main() {
    char* p = static_cast<char*>(std::malloc(8));
    p[8] = 'x';   /* 越界 1 字节 ⇒ ASan 必报 */
    std::free(p);
    return 0;
}
"""

#: ASan 报告的判别记号（L0 探针用；口径同 `tools/watch_san.sh` 的 address 档）。
PROBE_REPORT_RE = re.compile(
    r"ERROR: AddressSanitizer|AddressSanitizer:DEADLYSIGNAL"
    r"|SUMMARY: AddressSanitizer")
#: ASan **运行时自己起不来**的形态 ⇒ 这是**环境未就绪**（77），不是"尺子坏了"（红）。
#:   ⚠ 判别口径与 `tools/tsan_gate.py` 的 `RUNTIME_FATAL_RE` 同构：先把"运行时
#:     起不来（环境）"与"尺子坏了（红）"分开，否则受限环境会挂一条与交付无关
#:     的红（"红的含义被稀释"）。
PROBE_RUNTIME_FATAL_RE = re.compile(
    r"ASan runtime does not come first|Shadow memory range interleaves"
    r"|failed to mmap|CHECK failed|AddressSanitizer failed to allocate")


def probe_flags() -> list[str]:
    """自检探针用的编译旗 —— **与判据同一份来源**。

    ⚠ 刻意**不**另写一份旗串：判据与自检共用 `REQUIRED_TOKENS["address"]`
      ⇒ 谁削弱了判据，自检立刻抓住（否则"尺子坏了"就没人喊疼）。
    """
    return list(required_tokens(DEFAULT_SANITIZER)) + ["-fno-omit-frame-pointer"]


def probe_flags_control() -> list[str]:
    """对照组旗串：**去掉**消毒器旗 ⇒ 越界应当**不被**抓住。

    ⚠ 对照组存在的意义：证明"抓住越界"确实是**消毒器旗**带来的，而不是别的
      偶然因素（编译器版本、探针写法、环境里注入的 CFLAGS……）。
    """
    tokens = required_tokens(DEFAULT_SANITIZER)
    return [f for f in probe_flags() if f not in tokens]


def find_cxx() -> str | None:
    """找一个支持 `-fsanitize=address` 的 C++ 驱动（None = 找不到）。

    ⚠ 只认 **g++ / clang++ / c++** 这类 Unix 风格驱动：MSVC 的 `cl` 不吃
      `-fsanitize=address`（它用自己的 `/fsanitize=` 语法）⇒ 认它只会得到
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


def _first_hit(text: str, pattern: re.Pattern[str]) -> str:
    """输出里第一条命中 `pattern` 的行（裁短，便于放进一行摘要）。"""
    for ln in text.splitlines():
        if pattern.search(ln):
            return ln.strip()[:200]
    return ""


def self_check() -> tuple[str, str]:
    """L0 判别力自检。返回 ("ok"|"fail"|"skip", 说明)。

    三条断言**合起来**才证明"这套旗子真的能把越界变成红灯"：
      ① 带旗的探针运行时确实打印了 ASan 报告（越界被抓住）；
      ② 带旗的探针的退出码**非 0**（⇒ 测试进程会变红）；
      ③ 对照组（去掉消毒器旗）**抓不住**且退出码是 0（⇒ 差异确实来自旗串）。

    ⚠ "环境未就绪"（没有编译器 / 编译器不支持 ASan / ASan 运行时起不来）一律
      报 **skip** ⇒ 上层报 77；"判据本身坏了"（带旗却抓不住 / 抓住了却不红）
      报 **fail** ⇒ 上层报红。两者的处置完全不同，**不可混**。
    """
    cxx = find_cxx()
    if cxx is None:
        return ("skip", "PATH 里没有 g++/clang++/c++ ⇒ 自检探针跑不了"
                         "（本机编译器是否支持 -fsanitize=address 未验证）")
    workdir, why = mkdtemp_or_none("xgui_asan_selfcheck_")
    if workdir is None:
        return ("skip", why)
    try:
        src = os.path.join(workdir, "asan_probe.cpp")
        with open(src, "w", encoding="utf-8", newline="\n") as f:
            f.write(PROBE_TU)

        san_exe = os.path.join(workdir, "probe_asan")
        ok, detail = _compile_probe(cxx, probe_flags(), src, san_exe)
        if not ok:
            # ⚠ 探针用的是**本门禁自己的**旗串（不是仓库的）⇒ 编译失败只说明
            #   **这台机器的编译器/运行时**做不出 ASan 二进制 ⇒ 环境未就绪
            #   ⇒ 77，**不是红**。
            return ("skip", "ASan 探针编译失败（⇒ 本机工具链做不出 ASan 二进制，"
                            "属环境未就绪）：%s" % detail)
        rc, out = _run_probe(san_exe)
        if rc is None:
            return ("skip", "ASan 探针跑不了：%s" % out)
        # ⚠ **判定顺序**：先看"抓住没有"，再看"是不是环境起不来" ——
        #   ① 抓到了 ⇒ 继续（退出码非 0 ⇒ 判红能力成立）；
        #   ② 没抓到 ⇒ 才去分辨"运行时起不来（环境）" vs "尺子坏了（红）"。
        if not PROBE_REPORT_RE.search(out):
            if PROBE_RUNTIME_FATAL_RE.search(out):
                return ("skip", "ASan **运行时自己起不来** ⇒ 环境未就绪：%s"
                        % _first_hit(out, PROBE_RUNTIME_FATAL_RE))
            return ("fail", "带消毒器旗的探针运行后**没有**打印 ASan 报告 ⇒ "
                            "越界没被抓住（旗串根本没生效？）")
        if rc == 0:
            return ("fail", "带消毒器旗的探针退出码 = 0 ⇒ 这套旗子**不会**让越界"
                            "变成红灯（门禁形同虚设）")

        # 对照组：去掉消毒器旗 ⇒ 必须**抓不住**（否则"抓住"不是旗串带来的）。
        ctl_exe = os.path.join(workdir, "probe_control")
        ok2, detail2 = _compile_probe(cxx, probe_flags_control(), src, ctl_exe)
        if not ok2:
            return ("skip", "对照探针编译失败 ⇒ 自检无法下结论：%s" % detail2)
        crc, cout = _run_probe(ctl_exe)
        if crc is None:
            return ("skip", "对照探针跑不了 ⇒ 自检无法下结论：%s" % cout)
        if PROBE_REPORT_RE.search(cout):
            # ⚠ 对照组（去掉消毒器旗）**也**报了越界 ⇒ "抓住越界"**不是**本旗串
            #   带来的 ⇒ 本门禁**证明不了**旗串有判别力 ⇒ **判红**（不是"跳过"）：
            #   "判不了"在这里是"判据被破坏"，不能归到 77（否则一条真缺陷被
            #   稀释成"环境未就绪"）。
            return ("fail", "对照组（去掉消毒器旗）**也**报了越界 ⇒ 抓住越界的"
                            "不是本旗串（环境可能注入了别的消毒器旗）⇒ 本门禁"
                            "证明不了旗串有判别力")
        if crc != 0:
            return ("fail", "对照探针（去掉消毒器旗）退出码 = %d（期望 0：没有"
                            "消毒器就不该有红灯）⇒ 本机环境不干净，自检结论不可信"
                            % crc)
        hit = _first_hit(out, PROBE_REPORT_RE)
        return ("ok", "故意堆越界的探针**确实被抓住**：带旗版退出码 = %d"
                      "（≠0 ⇒ 红灯）、对照组（去掉消毒器旗）退出码 = %d 且"
                      "**无**ASan 报告 ⇒ 差异确实来自旗串；探针输出：%s"
                % (rc, crc, hit))
    finally:
        shutil.rmtree(workdir, ignore_errors=True)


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
    ap.add_argument("--no-self-check", action="store_true",
                    help="跳过 L0 判别力自检（诊断用 ⇒ 报 77，不是绿）")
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
    # ★ `fuzz` 档的旗串作用域判据（与其它三档**不同构** ⇒ 单独一层）：
    #   全局不得挂 fuzzer 旗 ＋ 全局必须有 ASan 旗 ＋ 靶子上必须有 fuzzer 旗。
    fuzz_path = os.path.join(REPO, "tests", "Fuzz", "CMakeLists.txt")
    try:
        with open(fuzz_path, encoding="utf-8") as f:
            fuzz_text = f.read()
    except OSError as exc:
        problems.append(
            "fuzz|读不到 %s：%s ⇒ 无法核验 fuzzer 旗是否精确落位在靶子上"
            % (fuzz_path, exc))
    else:
        problems.extend(check_fuzz_scope(text, fuzz_text))
    if problems:
        print("[asan] FAIL: L1 源码层 %d 处问题：" % len(problems), file=sys.stderr)
        for p in problems:
            print("  · %s" % p, file=sys.stderr)
        print("[asan] → 判红：消毒器旗串没有可靠地落到编译命令上。", file=sys.stderr)
        return 1
    print("[asan] L1 源码层：address/undefined/thread 三档的编译旗与链接旗齐备、"
          "且未被条件包住；fuzz 档按「全局不挂 fuzzer 旗 ＋ 全局挂 ASan 旗 ＋ "
          "靶子上挂 fuzzer 旗」核验通过")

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
            # ⚠ **必须判 `workdir` 为空**：`shutil.rmtree(None, ignore_errors=True)`
            #   在 Python 3.14 上**照样抛 TypeError**（`os.lstat(None)`）⇒ 若临时
            #   目录建不出来（根存在但不可写 / 空间耗尽），这里会抛未捕获异常 ⇒
            #   Python 以 rc=1 退出 ⇒ **伪装成"门禁判红"**（假红）⇒ 而"建不出来"
            #   是**环境未就绪**，必须落到 77。
            #   ⇒ 口径与 `tools/tsan_gate.py` 的 L2 守卫一致。
            if workdir:
                shutil.rmtree(workdir, ignore_errors=True)

    # ── L0 判别力自检（默认跑） ──
    # ⚠ 位置**在 L2 之后**：L2 的"显式关闭"判红必须先于 L0 ⇒ 否则 selftest 的
    #   "G7/消毒器被显式关掉"负例会先撞上 L0 的环境判定（77），把一条**真红**
    #   稀释成"环境未就绪"⇒ 红的含义被稀释。
    l0_state = "skipped"
    if args.no_self_check:
        print("[asan] L0 判别力自检：按 --no-self-check 跳过")
    else:
        state, detail = self_check()
        l0_state = state
        if state == "fail":
            print("[asan] L0 判别力自检 FAIL: %s" % detail, file=sys.stderr)
            print("[asan] → 判红：这套旗子**不会**让越界变成红灯 ⇒ "
                  "消毒器门禁是空的。", file=sys.stderr)
            return 1
        if state == "skip":
            print("[asan] L0 判别力自检 SKIPPED: %s" % detail)
        else:
            print("[asan] L0 判别力自检：%s" % detail)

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
    if l0_state != "ok":
        print("[asan] ⚠ 判别力自检未跑成 ⇒ 报 77 = SKIPPED，不是绿。",
              file=sys.stderr)
        return 77
    if l3_state == "skip":
        print("[asan] ⚠ L3 未核验 ⇒ 报 77 = SKIPPED，不是绿。", file=sys.stderr)
        return 77
    # ⚠ 这一行**刻意保持与 L0 引入前逐字节一致**（判据：默认模式输出除新增的
    #   L0 段外必须逐字节一致 ⇒ 结论行不许顺手改文案）。
    print("[asan] OK: 消毒器旗串确实落到了编译命令与链接命令上")
    return 0


if __name__ == "__main__":
    sys.exit(main())
