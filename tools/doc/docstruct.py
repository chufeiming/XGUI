#!/usr/bin/env python3
"""XGUI 门禁 G-文档结构：设计篇 Markdown 的**表格块**与**代码围栏**结构完整性审计。

★ 为什么需要它（AGENTS §3.3「测量的纪律」＋ §3.2「失败契约」）：
  本仓的"设计事实源"是 `txt/` 下的全部 Markdown，设计**本身**是唯一事实源 ⇒
  文档一旦被"割裂"（表格被散文拦腰截断、代码围栏少一个闭合标记），**机器读到的
  结构与作者以为的结构就不是一回事**，而且**没有任何工具报过**：
   · 表格被散文割裂后残留的那一行（**孤儿行**）⇒ 读者看到的是"一行悬空的表格"，
     渲染器则把它当普通段落 ⇒ 表头/分隔行丢失**静默**发生；
   · 代码围栏未闭合 ⇒ 后续整段正文被吞进代码块（或反过来，代码块吞掉正文）
     ⇒ **正文丢失**同样是静默的。
  ⇒ 本工具把这两类"文档损坏"从"靠人眼发现"变成**可判定**（判红 ＋ 逐条点名）。

★ 口径 R-1（表格块完整性）：
  ① **表格行候选**：不在围栏代码块内 ＋ 缩进 < 4 空格（GFM 表格最多缩进 3 空格，
     缩进 ≥4 空格是缩进代码块）＋ 去空白后以 `|` 开头。
  ② **表格块** ＝ 连续的候选行构成的极大块。
  ③ **合法** ⇔ 块内**首行是表头**且**次行是分隔行**（分隔行 ＝ 每个单元格都形如
     `:?-+:?`，至少一个 `-`）⇒ 否则判红：
     · 块只有 1 行 ⇒ **孤儿行**（表头与分隔行都丢了，或表格被散文割裂后的残行）；
     · 块 ≥2 行但次行不是分隔行 ⇒ **缺分隔行**。
  ④ **块引用（`> `）内的表格不纳入 R-1**（口径边界，见下方 L1）⇒ 但**豁免可见**：
     每次运行都会自报"块引用内表格行/块"的计数 ⇒ 不是静默关门的开关。
     ★ **例外**：块引用内**只有 1 行**的孤儿表格行由 **R-1b** 判红（见下）。

★ 口径 R-1b（**块引用内**的孤儿表格行 ⇒ 判红）：
  ① **触发面**：**块引用内**（`strip_quote` 后深度 > 0）**且不在围栏代码块内**的行，
     且它是**表格行候选**（**复用** R-1 的 `is_table_row()` 口径）。
  ② 若该行所在的**块引用表格块只有 1 行**（**无表头、无分隔行**）⇒ **判红**，
     点名「**块引用内孤儿表格行**」。
  ③ 块引用内**完整**表格（≥2 行且第 2 行是分隔行）**不判** ⇒ 维持 **L1** 语义；
     但按 L1 的既有做法**仍计数自报**（"块引用内表格行 N 行 / M 块"）。
  ★ 与 **R-3a 互不重叠**：R-3a 判"表格被**代码块**吞掉"，
     R-1b 判"表格行在**块引用**里缺结构"。

★ 口径 R-2（代码围栏配对完整性，**CommonMark 口径**）：
  ① **开围栏** ＝ 行首（≤3 空格缩进）连续 ≥3 个 `` ` `` 或 `~`，其后可有 info 串
     （info 串含反引号时按 CommonMark **不是**开围栏，只是普通文本）。
  ② **闭围栏** ＝ 与开围栏**同标记字符**、长度**不少于**开围栏、且**其后无 info 串**。
  ③ **不满足闭围栏条件的围栏行，按 CommonMark 是代码块内的普通文本**
     ⇒ **不得**改变围栏状态。
     ★ **为什么这条是硬要求**：朴素"见到围栏就取反"的开关会把**代码块内的 ```c**
       （带 info 串的**开**围栏）误当**闭**围栏 ⇒ 状态反转 ⇒ 代码块后半段被当正文
       ⇒ 把 `txt/XGUI/09_控件与样式系统设计.md` 里的 **EBNF 语法**（`| 类型名 -- ...`）
       误判成"非法表格"（**实测假阳性 2 处**：09:732 / 09:739）。
     ⇒ 真相在**量具**，不在被测物 ⇒ 判据必须按 CommonMark 写，且必须有**负例钉住它**
       （见 `--self` 的方向③）。

★ 口径 R-3（**幻影代码块吞内容** ⇒ 闭合 L2；只在 R-2 的**正确**围栏状态之上工作）：
  ① **触发面**：**围栏代码块内部**（CommonMark 口径下的真代码块）。
  ② **GFM 形状的表格** ＝ 块内存在**连续 ≥2 行**、且这些行**全部**是表格行候选
     （**复用** R-1 的 `is_table_row()` 口径）、且**第 2 行是分隔行**
     （**复用** `is_delimiter_row()` 口径）。
     ★ **为何要"连续 ≥2 行且第 2 行是分隔行"**：只看"以 `|` 开头"会把 **EBNF 语法行**
       （`| 类型名 -- 'Button'`，**不以 `|` 结尾**）误当表格行 ⇒ 而 GFM 表必须
       "**表头 + 分隔行**"才算一张表 ⇒ 用这个**形状**判据才既不漏真表、又不误伤 EBNF。
  ③ **R-3a（硬判据，判红）**：围栏块内含上述 GFM 形状的表格 ⇒ 判红，点名
     「**幻影代码块吞表格**」⇒ 报告给出**块起始行号**、**块内命中行号**、
     **被吞表格行数**。
  ④ **R-3b（参考项，只自报不判红）**：统计"围栏代码块内的 Markdown 标题行"
     （`#{1,6}` + 空格 + 非空）⇒ 计入报告的**参考项**计数（沿用 L3 的先例）。
     ★ **为何只自报**：shell 脚本里的 `## comment` 这类行**形状相同**但**不是**被吞的
       标题 ⇒ 做成硬判据会有假阳性 ⇒ 只自报、**豁免可见**（每次运行都打印该计数）。
  ⑤ **豁免机制**：`docstruct_exempt.txt`（**与本脚本同目录**），每行
     `<相对路径>:<块起始行号>` ⇒ 该代码块**跳过 R-3a**（**R-3b 计数也跳过**）。
     ★ 清单**缺失不判红**（容忍尚未创建）；**存在但行格式非法 ⇒ 判红**
       （防止"写了但写错"被静默吞掉）；每次运行自报**条目数 / 本次命中数**
       ⇒ 豁免不是静默关门。

★ 扫描面：`txt/` 下**全部** `*.md`（递归）。
  ★ **扫描面缺失不得当绿**：扫不到任何文档 ⇒ **判红并点名**（沿用 `tools/boxexports.py`
    的"恒绿而无判定 ⇒ 不判绿"防护）——"没扫到"与"扫到且干净"是两件事。

★ 工具**只读**：绝不写 `txt/` 或任何仓库文件（豁免清单也是**只读**）；`--self` 的临时
  夹具落系统临时目录并在用完后清理。

★ 本工具**自陈的漏报边界**（"未命中" ≠ "结构全对"）：
  L1 **块引用（`> `）内的表格不判**（本轮基线口径）⇒ ★ **单行孤儿**已由 **R-1b**
     判红；块引用内 **≥2 行但缺分隔行**的表格块**仍判不出来**
     （实测存量：见本文件下方"登记项"段）。
  L2 **配对完整性 ≠ 配对正确性** ⇒ **已由 R-3 闭合**（"多余围栏"造成的幻影代码块
     吞掉 GFM 表格 ⇒ **判红**）；★ R-3 的**残余**边界见 **L7**。
  L3 **只判表格块的首两行**（表头 + 分隔行）⇒ **不判**表头与分隔行的**单元格数**
     是否一致（GFM 要求一致）⇒ 单元格数不一致**判不出来**（本工具只把该计数作为
     **参考项**自报，不影响退出码）。
  L4 **不判**表格块的语义正确性（列名/数据是否对得上）、**不判**空单元格、
     **不判**表格宽度/排版。
  L5 **只判围栏配对**，**不判**围栏的 info 串是否合法（除"info 含反引号不算开围栏"
     这条 CommonMark 硬规则外）、**不判**缩进代码块（4 空格）内部的表格。
  L6 只扫 `txt/` ⇒ **其它目录**（`docs/`、`tools/`、示例 README 等）的 Markdown
     **不在判据内**。
  L7 **"幻影" ≠ "有意"**：R-3 判的是"围栏内含 GFM 形状的表格"，**不判**"这个围栏
     是不是作者**有意**用来展示 Markdown 表源码" ⇒ **有意**示例会被判红 ⇒
     合法例外必须登记进 `docstruct_exempt.txt`（豁免可见：每次运行自报条数）。
  L8 **围栏吞掉的散文仍判不出来**：R-3 只判"吞表格"，R-3b 的标题行只作参考计数
     ⇒ 一段多余围栏若吞掉的是**纯散文/纯代码**（无表格、无标题），**判不出来**。

用法：
  python3 tools/doc/docstruct.py              # 检查（默认）：只读；有问题 ⇒ 退出码 1
  python3 tools/doc/docstruct.py --self       # 量具自检（八个方向，见下）
  python3 tools/doc/docstruct.py --root DIR   # 指定树根（隔离副本复核用）
  python3 tools/doc/docstruct.py --scan-dir D # 指定扫描面（默认 txt）
  python3 tools/doc/docstruct.py --exempt F  # 指定豁免清单（默认：脚本同目录同名文件）

★ `--self` 的八个方向（**双向**且含反例方向；编号与 `--self` 实际打印的一致）：
  ① **正向**：一份**正确**的虚拟文档（正常表格 ＋ 配对围栏）⇒ 必须 **0 失真**（防误报）；
  ②a **反例 a**：虚拟文档里有**孤儿行** ⇒ 必须被抓到；
  ②b **反例 b**：虚拟文档里有**未闭合围栏** ⇒ 必须被抓到；
  ③ **反例 c（真陷阱）**：虚拟文档里有**代码块内的 ```c**（带 info 串）⇒
     **必须不被误判**；且同时断言"朴素开关在同一夹具上**确实**误判"⇒ 证明该负例
     **有判别力**（量具自证会咬：否则一个"恒绿"的反例方向等于没测）。
  ④ **正向（防误报，R-3）**：**合法**代码块内含 EBNF 风格的 `| 类型名 -- 'Button'`
     行 ⇒ **必须不被判红**（不得把 EBNF 行当表格）。
  ⑤ **反例（能判红，R-3）**：**多余围栏**造成的幻影代码块，内含一张**完整的 GFM 表**
     （表头 + 分隔行 + 数据行）⇒ **必须被判红**（点名块起始行）。
  ⑥ **自证会咬（豁免有判别力，R-3）**：同一幻影夹具在**豁免清单命中**时**必须不判红**，
     且断言"**去掉豁免行后必须又判红**"⇒ 证明豁免机制**有判别力**（不是恒绿开关）。
  ⑦ **反例（能判红，R-1b）**：块引用内 **1 行孤立**的表格行（无表头/分隔行）
     ⇒ **必须被判红**。
  ⑧ **反向（不误报，R-1b）**：块引用内的**完整**表格（表头 + 分隔行 + 数据行）
     ⇒ **必须不被判红**（L1 豁免仍然成立）。
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import sys
import tempfile
from dataclasses import dataclass, field

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_SCAN_DIR = "txt"

# ── 围栏（CommonMark）────────────────────────────────────────────────────────
# 行首 ≤3 空格缩进 + 连续 ≥3 个 ` 或 ~ + 其余部分（info 串）。
FENCE_RE = re.compile(r"^( {0,3})(`{3,}|~{3,})(.*)$")
# 分隔行单元格：`:?-+:?`（GFM 允许首尾冒号对齐；至少一个 `-`）。
DELIM_CELL_RE = re.compile(r"^:?-+:?$")
# R-3b：围栏代码块内的 Markdown 标题行（ATX 形状：`#{1,6}` + 空格 + 非空）。
HEADING_IN_FENCE_RE = re.compile(r"^ {0,3}#{1,6}[ \t]+\S")
# 豁免清单行：`<相对路径>:<块起始行号>`。
EXEMPT_LINE_RE = re.compile(r"^(?P<rel>.+):(?P<line>[0-9]+)$")
# 豁免清单文件名（**与本脚本同目录**；量具自带 ⇒ 单一事实源）。
EXEMPT_FILENAME = "docstruct_exempt.txt"


# ─────────────────────────────────────────────────────────────────────────────
# 基础判定
# ─────────────────────────────────────────────────────────────────────────────
def visual_indent(line: str) -> int:
    """行的**视觉缩进**（制表符按 4 列制表位展开）⇒ 用于判定"是不是缩进代码块"。"""
    n = 0
    for ch in line:
        if ch == " ":
            n += 1
        elif ch == "\t":
            n += 4 - (n % 4)
        else:
            break
    return n


def strip_quote(line: str) -> tuple[str, int]:
    """剥掉块引用前缀（`>` 可重复）⇒ 返回 (剩余内容, 引用深度)。"""
    depth = 0
    s = line
    while True:
        t = s.lstrip()
        if t.startswith(">"):
            depth += 1
            s = t[1:]
            if s.startswith(" "):
                s = s[1:]
        else:
            return s, depth


def split_escaped(s: str) -> list[str]:
    """按未转义的 `|` 切分 ⇒ `\\|` 不算分隔符（GFM 允许单元格内写转义竖线）。"""
    cells: list[str] = []
    cur: list[str] = []
    i = 0
    while i < len(s):
        ch = s[i]
        if ch == "\\" and i + 1 < len(s) and s[i + 1] == "|":
            cur.append("|")
            i += 2
            continue
        if ch == "|":
            cells.append("".join(cur))
            cur = []
            i += 1
            continue
        cur.append(ch)
        i += 1
    cells.append("".join(cur))
    return [c.strip() for c in cells]


def row_cells(line: str) -> list[str]:
    """取一行表格的单元格列表（去掉首尾的边框竖线）。"""
    s = line.strip()
    if s.startswith("|"):
        s = s[1:]
    if s.endswith("|") and not s.endswith("\\|"):
        s = s[:-1]
    return split_escaped(s)


def is_table_row(line: str) -> bool:
    """该行是否是**表格行候选**（不含"在不在代码块里"的判断，那由围栏状态负责）。"""
    if visual_indent(line) >= 4:
        return False                      # 缩进代码块 ⇒ 不是表格行
    s = line.strip()
    if len(s) < 2 or not s.startswith("|"):
        return False
    return s.endswith("|") or s[1:].strip() != ""


def is_delimiter_row(line: str) -> bool:
    """该行是否是**分隔行**（每个单元格都形如 `:?-+:?`）。"""
    cells = row_cells(line)
    if not cells:
        return False
    return all(DELIM_CELL_RE.match(c) for c in cells)


def _fence_scan(lines: list[str]) -> tuple[list[bool], list[tuple[int, str, int]],
                                          list[tuple[int, int, int]]]:
    """CommonMark 口径的围栏状态机（**R-2 与 R-3 共用的唯一实现**）。

    返回 (每行是否在围栏代码块内, 未闭合围栏的开围栏信息列表, 围栏代码块列表)。
    每项开围栏信息 ＝ (开围栏行号(1 基), 标记字符, 标记长度)。
    每项围栏代码块 ＝ (开围栏行号(1 基), 内容起始下标, 内容结束下标(不含))。

    ★ 关键口径：**不满足闭围栏条件的围栏行是代码块内的普通文本 ⇒ 不改变状态**
      （朴素"见到围栏就取反"的开关会在这里反转状态 ⇒ 假阳性；见文件头 R-2）。
    """
    states: list[bool] = [False] * len(lines)
    blocks: list[tuple[int, int, int]] = []
    opened: tuple[str, int, int, int] | None = None   # (字符, 长度, 行号, 内容起始下标)
    for i, line in enumerate(lines):
        m = FENCE_RE.match(line)
        if opened is not None:
            states[i] = True
            if m:
                marker = m.group(2)
                if (marker[0] == opened[0] and len(marker) >= opened[1]
                        and not m.group(3).strip()):
                    blocks.append((opened[2], opened[3], i))
                    opened = None                   # 合法的闭围栏
            # 其它围栏行（含带 info 串的）⇒ 代码块内的普通文本 ⇒ 状态不变
            continue
        if m:
            marker = m.group(2)
            info = m.group(3).strip()
            if marker[0] == "`" and "`" in info:
                # CommonMark：反引号围栏的 info 串不得含反引号 ⇒ 本行不是开围栏
                states[i] = False
                continue
            opened = (marker[0], len(marker), i + 1, i + 1)
            states[i] = True
    unclosed = [] if opened is None else [(opened[2], opened[0], opened[1])]
    if opened is not None:
        blocks.append((opened[2], opened[3], len(lines)))   # 文件末尾仍未闭合
    return states, unclosed, blocks


def fence_states(lines: list[str]) -> tuple[list[bool], list[tuple[int, str, int]]]:
    """CommonMark 口径的围栏状态机（**对外口径不变** ⇒ R-2 判据语义保持原样）。

    返回 (每行是否在围栏代码块内, 未闭合围栏的开围栏信息列表)。
    每项开围栏信息 ＝ (开围栏行号(1 基), 标记字符, 标记长度)。
    """
    states, unclosed, _blocks = _fence_scan(lines)
    return states, unclosed


# ─────────────────────────────────────────────────────────────────────────────
# 豁免清单（R-3a 的合法例外机制）
# ─────────────────────────────────────────────────────────────────────────────
@dataclass
class ExemptSet:
    """豁免清单的解析结果（`docstruct_exempt.txt`）。

    ★ **缺失不判红**（`existed=False` ⇒ 零豁免）；
    ★ **存在但行格式非法 ⇒ 判红**（`errors` 非空 ⇒ 逐条点名）。
    """
    path: str = ""
    existed: bool = False
    items: set[tuple[str, int]] = field(default_factory=set)   # (相对路径, 块起始行号)
    errors: list[tuple[int, str]] = field(default_factory=list)  # (清单行号, 原文)


def load_exemptions(path: str) -> ExemptSet:
    """读豁免清单 ⇒ ExemptSet。

    格式：每行 `<相对路径>:<块起始行号>`；`#` 开头为注释；空行忽略。
    ★ 清单**缺失** ⇒ 零豁免（**不判红**，容忍尚未创建）。
    ★ 清单**存在**但行格式非法 ⇒ 记进 `errors` ⇒ 调用方**判红**。
    """
    ex = ExemptSet(path=path)
    if not os.path.isfile(path):
        return ex
    ex.existed = True
    with open(path, encoding="utf-8") as fh:
        for lineno, raw in enumerate(fh, start=1):
            s = raw.strip()
            if not s or s.startswith("#"):
                continue
            m = EXEMPT_LINE_RE.match(s)
            if not m:
                ex.errors.append((lineno, s))
                continue
            rel = m.group("rel").strip().replace("\\", "/")
            num = int(m.group("line"))
            if num < 1 or ":" in rel:
                # 路径里再带冒号（Windows 盘符等）⇒ 判定为"格式非法"而非"写错路径"
                ex.errors.append((lineno, s))
                continue
            ex.items.add((rel, num))
    return ex


# ─────────────────────────────────────────────────────────────────────────────
# 扫描结果
# ─────────────────────────────────────────────────────────────────────────────
@dataclass
class Violation:
    """一条结构损坏（判红项）。"""
    rel: str
    line: int
    kind: str            # "非法表格" / "未闭合围栏" / "幻影代码块吞表格"
                           # / "块引用内孤儿表格行" / "豁免清单非法"
    reason: str


@dataclass
class FileReport:
    """单篇文档的扫描结果。"""
    rel: str
    tables: int = 0
    violations: list[Violation] = field(default_factory=list)
    quote_rows: int = 0          # 块引用内的表格行（口径外，但豁免可见）
    quote_blocks: int = 0        # 块引用内的表格块（口径外）
    quote_orphan_rows: int = 0   # 块引用内的孤儿表格行（R-1b：判红项）
    quote_orphan_blocks: int = 0 # 块引用内的孤儿表格块（R-1b：判红项）
    cellcount_mismatch: int = 0  # 表头/分隔行单元格数不一致（参考项，不判红）
    phantom_tables: int = 0      # R-3a：幻影代码块吞表格（判红项）
    fence_headings: int = 0      # R-3b：围栏代码块内的标题行（参考项，不判红）
    exempt_used: list[tuple[str, int]] = field(default_factory=list)


@dataclass
class Report:
    """全扫描面的汇总。"""
    docs: int = 0
    tables: int = 0
    violations: list[Violation] = field(default_factory=list)
    files: list[FileReport] = field(default_factory=list)
    quote_rows: int = 0
    quote_blocks: int = 0
    quote_orphan_rows: int = 0   # R-1b 命中行数
    quote_orphan_blocks: int = 0 # R-1b 命中块数
    cellcount_mismatch: int = 0
    phantom_tables: int = 0       # R-3a 命中总数
    fence_headings: int = 0       # R-3b 计数
    exempt_used: list[tuple[str, int]] = field(default_factory=list)
    exempt_total: int = 0         # 清单条目数
    exempt_errors: int = 0        # 清单非法行数
    exempt_path: str = ""         # 清单来源（可见 ⇒ 豁免不是静默关门）
    exempt_present: bool = False
    scan_missing: str = ""        # 扫描面缺失时的说明（非空 ⇒ 判红）


def find_phantom_tables(lines: list[str], blocks: list[tuple[int, int, int]],
                        rel: str, exempt: ExemptSet
                        ) -> tuple[list[Violation], int, list[tuple[str, int]]]:
    """R-3：找"幻影代码块吞内容"。

    返回 (R-3a 违规列表, R-3b 标题行计数, 本次**命中**的豁免键列表)。

    ★ 只在 **CommonMark 口径**的围栏块上工作（`blocks` 来自 `_fence_scan`）
      ⇒ 不会把 EBNF 语法行（块内、以 `|` 开头但**不以 `|` 结尾**）当表格。
    """
    viols: list[Violation] = []
    headings = 0
    used: list[tuple[str, int]] = []
    for start_line, c_start, c_end in blocks:
        if (rel, start_line) in exempt.items:
            used.append((rel, start_line))       # ★ 豁免命中 ⇒ 跳过 R-3a 与 R-3b
            continue
        # ── R-3a：块内连续的"表格行候选"段中，第 2 行是分隔行者 ⇒ GFM 形状的表 ──
        run: list[int] = []
        hits: list[list[int]] = []

        def flush() -> None:
            if len(run) >= 2 and is_delimiter_row(lines[run[1]]):
                hits.append(list(run))
            run.clear()

        for i in range(c_start, c_end):
            if is_table_row(lines[i]):
                run.append(i)
            else:
                flush()
        flush()
        for h in hits:
            viols.append(Violation(
                rel, start_line, "幻影代码块吞表格",
                f"围栏代码块（开围栏行 {start_line}）内含 GFM 形状的表格："
                f"命中行 {h[0] + 1}-{h[-1] + 1}，被吞表格行 {len(h)} 行"))
        # ── R-3b：块内的 Markdown 标题行（只计数，不判红） ──────────────────
        for i in range(c_start, c_end):
            if HEADING_IN_FENCE_RE.match(lines[i]):
                headings += 1
    return viols, headings, used


def quote_table_blocks(lines: list[str], states: list[bool]) -> list[list[int]]:
    """**块引用内**的表格块 ⇒ [行号下标列表, ...]（连续的表格行候选构成的极大块）。

    ★ 与 R-1 的顶层表格块**互斥**（块引用内的行不进顶层块）⇒ 维持 L1 语义。
    ★ 围栏代码块内的行**不计入**（`states[i]` 为真 ⇒ 断开块引用表格块）。
    """
    blocks: list[list[int]] = []
    run: list[int] = []
    for i, line in enumerate(lines):
        if states[i]:
            if run:
                blocks.append(run)
                run = []
            continue
        body, depth = strip_quote(line)
        if depth > 0:
            if is_table_row(body):
                run.append(i)
            else:
                if run:
                    blocks.append(run)
                    run = []
            continue
        if run:
            blocks.append(run)
            run = []
    if run:
        blocks.append(run)
    return blocks


def find_quote_orphans(lines: list[str], states: list[bool], rel: str
                       ) -> tuple[list[Violation], int, int]:
    """R-1b：块引用内的**孤儿表格行**（单行、无表头/分隔行）⇒ 判红。

    返回 (违规列表, 孤儿行数, 孤儿块数)。
    ★ 块引用内的**完整**表格（≥2 行且第 2 行是分隔行）**不判** ⇒ 维持 L1 语义。
    """
    viols: list[Violation] = []
    for block in quote_table_blocks(lines, states):
        if len(block) == 1:
            viols.append(Violation(
                rel, block[0] + 1, "块引用内孤儿表格行",
                f"块引用内的表格行孤立成块（只有 1 行，无表头/分隔行）"
                f"（第 {block[0] + 1} 行）⇒ 渲染为一行的悬空竖线文本"
                f"（须改成要点行或补全表结构）"))
    return viols, len(viols), len(viols)


def scan_file(path: str, rel: str, exempt: ExemptSet) -> FileReport:
    """扫描单篇文档。"""
    with open(path, encoding="utf-8") as fh:
        text = fh.read()
    lines = text.split("\n")
    states, unclosed, blocks = _fence_scan(lines)
    rep = FileReport(rel=rel)

    # ── R-2：围栏配对 ──────────────────────────────────────────────────────
    for lineno, marker, length in unclosed:
        rep.violations.append(Violation(
            rel, lineno, "未闭合围栏",
            f"开围栏（`{marker}` × {length}）在此行，文件结束仍未闭合"))

    # ── R-3：幻影代码块吞内容 ─────────────────────────────────────────────
    r3, headings, used = find_phantom_tables(lines, blocks, rel, exempt)
    rep.violations.extend(r3)
    rep.phantom_tables = len(r3)
    rep.fence_headings = headings
    rep.exempt_used = used

    # ── R-1：表格块 ───────────────────────────────────────────────────────
    #  顶层表格块 ＝ 连续的表格行候选构成的极大块（块引用内的不纳入判据）。
    quote_blocks = quote_table_blocks(lines, states)
    run: list[int] = []
    top_blocks: list[list[int]] = []

    def flush(r: list[int], sink: list[list[int]]) -> None:
        if r:
            sink.append(list(r))
            r.clear()

    for i, line in enumerate(lines):
        if states[i]:
            flush(run, top_blocks)
            continue
        body, depth = strip_quote(line)
        if depth > 0:
            # 块引用内：豁免（L1），但计数可见（不是静默关门）
            flush(run, top_blocks)
            continue
        if is_table_row(line):
            run.append(i)
        else:
            flush(run, top_blocks)
    flush(run, top_blocks)

    rep.quote_rows = sum(len(b) for b in quote_blocks)
    rep.quote_blocks = len(quote_blocks)

    # ── R-1b：块引用内的孤儿表格行（单行、无表头/分隔行）⇒ 判红 ──────────
    #  ★ 与 R-3a 互不重叠：R-3a 判"表格被**代码块**吞掉"，
    #    R-1b 判"表格行在**块引用**里缺结构"（块引用内的**完整**表格仍不判 ⇒ L1）。
    r1b, rep.quote_orphan_rows, rep.quote_orphan_blocks = find_quote_orphans(
        lines, states, rel)
    rep.violations.extend(r1b)

    for block in top_blocks:
        rep.tables += 1
        head = lines[block[0]]
        if len(block) == 1:
            rep.violations.append(Violation(
                rel, block[0] + 1, "非法表格",
                "孤儿行：表格块只有 1 行（表头行与分隔行缺失，或表格被散文割裂后的残行）"))
            continue
        second = lines[block[1]]
        if not is_delimiter_row(second):
            rep.violations.append(Violation(
                rel, block[0] + 1, "非法表格",
                f"缺分隔行：块内第 2 行（第 {block[1] + 1} 行）不是分隔行"))
            continue
        # L3：单元格数一致性只作**参考项**自报，不影响退出码。
        if len(row_cells(head)) != len(row_cells(second)):
            rep.cellcount_mismatch += 1
    return rep


def iter_docs(root: str, scan_dir: str) -> list[tuple[str, str]]:
    """列出扫描面内的文档 ⇒ [(绝对路径, 相对路径)]，按相对路径排序。"""
    base = os.path.join(root, scan_dir)
    out: list[tuple[str, str]] = []
    for dirpath, dirnames, filenames in os.walk(base):
        dirnames[:] = sorted(d for d in dirnames if d not in (".git", "__pycache__"))
        for fn in sorted(filenames):
            if fn.endswith(".md"):
                full = os.path.join(dirpath, fn)
                rel = os.path.relpath(full, root).replace("\\", "/")
                out.append((full, rel))
    out.sort(key=lambda x: x[1])
    return out


def scan_tree(root: str, scan_dir: str, exempt: ExemptSet) -> Report:
    """扫描整棵树。"""
    rep = Report()
    rep.exempt_path = exempt.path
    rep.exempt_present = exempt.existed
    rep.exempt_total = len(exempt.items)
    rep.exempt_errors = len(exempt.errors)
    base = os.path.join(root, scan_dir)
    if not os.path.isdir(base):
        rep.scan_missing = f"扫描面不存在：{scan_dir}/（树根 {root}）"
        return rep
    docs = iter_docs(root, scan_dir)
    if not docs:
        rep.scan_missing = f"扫描面内没有任何 *.md：{scan_dir}/（树根 {root}）"
        return rep
    for full, rel in docs:
        fr = scan_file(full, rel, exempt)
        rep.docs += 1
        rep.tables += fr.tables
        rep.quote_rows += fr.quote_rows
        rep.quote_blocks += fr.quote_blocks
        rep.quote_orphan_rows += fr.quote_orphan_rows
        rep.quote_orphan_blocks += fr.quote_orphan_blocks
        rep.cellcount_mismatch += fr.cellcount_mismatch
        rep.phantom_tables += fr.phantom_tables
        rep.fence_headings += fr.fence_headings
        rep.exempt_used.extend(fr.exempt_used)
        rep.violations.extend(fr.violations)
        rep.files.append(fr)
    return rep


def exempt_rel_path(path: str, root: str) -> str:
    """豁免清单路径 → 可读的名字（相对树根；不在树内则用绝对路径）。"""
    try:
        rel = os.path.relpath(os.path.abspath(path), os.path.abspath(root))
    except ValueError:
        return os.path.abspath(path)
    if rel.startswith(".."):
        return os.path.abspath(path)
    return rel.replace("\\", "/")


# ─────────────────────────────────────────────────────────────────────────────
# 输出
# ─────────────────────────────────────────────────────────────────────────────
def print_report(rep: Report, scan_dir: str) -> None:
    """打印扫描结论（判红时逐条点名）。"""
    if rep.scan_missing:
        print(f"[docstruct] FAIL: {rep.scan_missing}")
        print("  ⇒ 扫描面缺失**不得当绿**（'没扫到'与'扫到且干净'是两件事）")
        return
    n_table = sum(1 for v in rep.violations if v.kind == "非法表格")
    n_fence = sum(1 for v in rep.violations if v.kind == "未闭合围栏")
    n_phantom = sum(1 for v in rep.violations if v.kind == "幻影代码块吞表格")
    n_exfmt = sum(1 for v in rep.violations if v.kind == "豁免清单非法")
    if rep.violations:
        print(f"[docstruct] FAIL: {len(rep.violations)} 处结构损坏"
              f"（文档 {rep.docs} 篇 / 表格块 {rep.tables} / 非法表格 {n_table}"
              f" / 未闭合围栏 {n_fence} / 幻影吞表格 {n_phantom}"
              f" / 豁免清单非法 {n_exfmt}）")
        for v in rep.violations:
            print(f"  {v.rel}:{v.line}: {v.kind}：{v.reason}")
    else:
        print(f"[docstruct] OK: 文档 {rep.docs} 篇 / 表格块 {rep.tables}"
              f" / 非法表格 {n_table} / 未闭合围栏 {n_fence}"
              f" / 幻影吞表格 {n_phantom}（扫描面 {scan_dir}/，只读）")
    print(f"  块引用内表格（L1：完整表不判）：表格行 {rep.quote_rows} 行 / "
          f"{rep.quote_blocks} 块 ⇒ 其中孤儿行 {rep.quote_orphan_rows} 行 / "
          f"{rep.quote_orphan_blocks} 块（R-1b：判红）")
    print(f"  参考项（不判红，L3）：表头/分隔行单元格数不一致 {rep.cellcount_mismatch} 处")
    print(f"  参考项（不判红，R-3b）：围栏代码块内的 Markdown 标题行 {rep.fence_headings} 行")
    if rep.exempt_present:
        print(f"  豁免清单（R-3a）：条目 {rep.exempt_total} / 本次命中 {len(rep.exempt_used)}"
              f" / 非法行 {rep.exempt_errors}（来源 {rep.exempt_path}）")
    else:
        print(f"  豁免清单（R-3a）：未找到（条目 0 / 命中 0）⇒ 不判红"
              f"（来源 {rep.exempt_path}）")


# ─────────────────────────────────────────────────────────────────────────────
# 量具自检（七个方向）
# ─────────────────────────────────────────────────────────────────────────────
# 方向①：正确的虚拟文档（正常表格 ＋ 配对围栏）⇒ 必须 0 失真。
FIX_GOOD = """# 正确文档

| 列 A | 列 B |
|---|---|
| 1 | 2 |

```c
int main(void) { return 0; }
```
"""

# 方向②a：孤儿行（表格被散文割裂后残留的那一行）⇒ 必须被抓到。
FIX_ORPHAN = """# 孤儿行文档

| 列 A | 列 B |
|---|---|

散文把表格拦腰截断。

| 残留行 | 值 |
"""

# 方向②b：未闭合围栏 ⇒ 必须被抓到。
FIX_UNCLOSED = """# 未闭合围栏文档

正文。

```c
int x = 1;
"""

# 方向③（真陷阱）：代码块内的 ```c（**带 info 串**）⇒ 必须**不被误判**。
#  ★ 这正是 09 篇的真陷阱形状：外层围栏是 3 反引号且**无 info 串**，
#    块内出现带 info 串的 ```c（按 CommonMark **不是**闭围栏），
#    块内还有 EBNF 风格的 `|` 行 ⇒ 朴素开关会把这些行当正文 ⇒ 假阳性。
FIX_TRAP = """# 陷阱文档

正文。

```
幻影代码块开始。

```c
| 类型名 -- 'Button'
| '.'类名 -- '.primary'

组合符 :=
| '>' -- 直接子代
```

正文结束。
"""

# 方向④（正向/防误报，R-3）：**合法**代码块内的 EBNF 风格 `|` 行 ⇒ 必须不判红。
#  ★ EBNF 行**不以 `|` 结尾** ⇒ 虽被 `is_table_row()` 认作"表格行候选"，
#    但**第 2 行不是分隔行** ⇒ 不构成 GFM 表形状 ⇒ R-3a 不得命中。
FIX_EBNF = """# EBNF 文档

```text
类型名 -- 'Button'
| '.'类名 -- '.primary'
| '>' -- 直接子代
| 名称 -- 'Button'
```

正文结束。
"""

# 方向⑤（反例/能判红，R-3）：**多余围栏**造成的幻影代码块，内含一张**完整 GFM 表**
#   （表头 + 分隔行 + 数据行）⇒ 必须被判红。
#  ★ 形状复刻 09 篇的真实缺陷：合法代码块闭合后**多出一个** ``` ⇒ 它把下面的
#    表格（以及后面的散文/代码）全吞成一个代码块。
FIX_PHANTOM = """# 幻影围栏文档

正文。

```c
int x = 1;
```
```
| 列 A | 列 B |
|---|---|
| 1 | 2 |

```text
真正要展示的代码。
```
"""

# 幻影夹具里**多余围栏**的行号（1 基）⇒ 方向⑤⑥ 断言它被点名。
PHANTOM_EXTRA_FENCE_LINE = 8
# 幻影夹具里**被吞的表格**的行号区间（1 基）。
PHANTOM_TABLE_LINES = (9, 11)

# 方向⑦（反例/能判红，R-1b）：块引用内 **1 行孤立**的表格行 ⇒ 必须被判红。
#  ★ 形状复刻真实缺陷：块引用里"引用别篇对照表中的某一行" ⇒ 渲染上是一行悬空竖线。
FIX_QUOTE_ORPHAN = """# 块引用孤儿行文档

> 对照表中的某一行：
> | `HOVERED` | 悬停 |
"""

# 方向⑧（反向/不误报，R-1b）：块引用内的**完整**表格 ⇒ 必须不被判红（L1 仍成立）。
FIX_QUOTE_FULL = """# 块引用完整表文档

> | 列 A | 列 B |
> |---|---|
> | 1 | 2 |
"""


def naive_states(lines: list[str]) -> list[bool]:
    """**朴素开关**（见到围栏就取反）—— 只用于自检里证明负例有判别力。

    ★ 这不是判据口径；它是"如果没有按 CommonMark 写会怎样"的**对照实现**。
    """
    states: list[bool] = [False] * len(lines)
    cur = False
    for i, line in enumerate(lines):
        if FENCE_RE.match(line):
            cur = not cur
        states[i] = cur
    return states


def scan_text_as(text: str, states: list[bool]) -> tuple[int, list[Violation]]:
    """按给定的围栏状态扫描一段文本 ⇒ (表格块数, 违规列表)。"""
    lines = text.split("\n")
    rep = FileReport(rel="<fixture>")
    run: list[int] = []
    blocks: list[list[int]] = []
    for i, line in enumerate(lines):
        if states[i]:
            if run:
                blocks.append(run)
                run = []
            continue
        body, depth = strip_quote(line)
        if depth > 0:
            if run:
                blocks.append(run)
                run = []
            continue
        if is_table_row(line):
            run.append(i)
        else:
            if run:
                blocks.append(run)
                run = []
    if run:
        blocks.append(run)
    for block in blocks:
        rep.tables += 1
        if len(block) == 1:
            rep.violations.append(Violation(
                "<fixture>", block[0] + 1, "非法表格", "孤儿行"))
        elif not is_delimiter_row(lines[block[1]]):
            rep.violations.append(Violation(
                "<fixture>", block[0] + 1, "非法表格", "缺分隔行"))
    return rep.tables, rep.violations


def self_test() -> bool:
    """量具自检（八个方向）⇒ 返回是否全绿。"""
    ok = True
    tmpdir = tempfile.mkdtemp(prefix="xgui_docstruct_")
    try:
        def check3(name: str, text: str, exempt: ExemptSet | None = None
                  ) -> tuple[int, list[Violation], int, int]:
            """全判据检查 ⇒ (表格块数, 违规列表, R-3b 标题行计数, 豁免命中数)。"""
            lines = text.split("\n")
            states, unclosed, blocks = _fence_scan(lines)
            tables, viols = scan_text_as(text, states)
            for lineno, marker, length in unclosed:
                viols.append(Violation(name, lineno, "未闭合围栏",
                                       f"开围栏 `{marker}`×{length} 未闭合"))
            ex = exempt if exempt is not None else ExemptSet()
            r3, headings, used = find_phantom_tables(lines, blocks, name, ex)
            viols.extend(r3)
            r1b, _o_rows, _o_blocks = find_quote_orphans(lines, states, name)
            viols.extend(r1b)
            return tables, viols, headings, len(used)

        def check(name: str, text: str) -> tuple[int, list[Violation]]:
            tables, viols, _h, _u = check3(name, text)
            return tables, viols

        # ── 方向①：正向（防误报）───────────────────────────────────────────
        tables, viols = check("good.md", FIX_GOOD)
        if viols:
            print(f"  SELFTEST FAIL: 方向① 正确文档被判为有缺陷 -> {viols}")
            ok = False
        elif tables != 1:
            print(f"  SELFTEST FAIL: 方向① 正确文档的表格块数应为 1，实测 {tables}")
            ok = False
        else:
            print("  SELFTEST ok: 方向① 正确文档 → 0 失真（表格块 1 / 违规 0）"
                  "（判据不误报）")

        # ── 方向②a：孤儿行（防漏报）────────────────────────────────────────
        _, viols = check("orphan.md", FIX_ORPHAN)
        hits = [v for v in viols if v.kind == "非法表格" and "孤儿行" in v.reason]
        if not hits:
            print(f"  SELFTEST FAIL: 方向②a 孤儿行未被抓到 -> {viols}")
            ok = False
        else:
            print(f"  SELFTEST ok: 方向②a 孤儿行被抓到（行 {hits[0].line} / "
                  f"违规 {len(viols)}）（判据有牙）")

        # ── 方向②b：未闭合围栏（防漏报）────────────────────────────────────
        _, viols = check("unclosed.md", FIX_UNCLOSED)
        hits = [v for v in viols if v.kind == "未闭合围栏"]
        if not hits:
            print(f"  SELFTEST FAIL: 方向②b 未闭合围栏未被抓到 -> {viols}")
            ok = False
        elif hits[0].line != 5:
            print(f"  SELFTEST FAIL: 方向②b 未闭合围栏的行号应为 5（开围栏行），"
                  f"实测 {hits[0].line}")
            ok = False
        else:
            print(f"  SELFTEST ok: 方向②b 未闭合围栏被抓到（开围栏行 {hits[0].line}）"
                  "（判据有牙）")

        # ── 方向③：代码块内的 ```c ⇒ 必须 0 误判（且负例有判别力）─────────
        tables, viols = check("trap.md", FIX_TRAP)
        if viols:
            print(f"  SELFTEST FAIL: 方向③ 代码块内的 ```c 被误判 -> {viols}")
            ok = False
        else:
            print("  SELFTEST ok: 方向③ 代码块内的 ```c → 0 误判"
                  "（CommonMark 口径：带 info 串的围栏行是块内普通文本，不改状态）")
        # ★ 量具自证会咬：同一夹具在**朴素开关**下必须**确实误判**
        #   ⇒ 否则方向③是个"恒绿"的负例，等于没测。
        naive = naive_states(FIX_TRAP.split("\n"))
        _, naive_viols = scan_text_as(FIX_TRAP, naive)
        if not naive_viols:
            print("  SELFTEST FAIL: 方向③ 夹具在朴素开关下**没有**误判"
                  " ⇒ 该负例无判别力（量具自证不成立）")
            ok = False
        else:
            print(f"  SELFTEST ok: 方向③ 夹具在朴素开关下确实误判 {len(naive_viols)} 处"
                  " ⇒ 该负例有判别力（量具会咬人）")

        # ── 方向④：合法代码块内的 EBNF `|` 行 ⇒ 必须 0 误判（R-3）─────────
        _, viols, headings, _ = check3("ebnf.md", FIX_EBNF)
        if viols:
            print(f"  SELFTEST FAIL: 方向④ 合法 EBNF 代码块被判为有缺陷 -> {viols}")
            ok = False
        else:
            print("  SELFTEST ok: 方向④ 合法代码块内的 EBNF `|` 行 → 0 误判"
                  "（EBNF 行虽为表格行候选，但第 2 行非分隔行 ⇒ 不构成 GFM 表形状）")

        # ── 方向⑤：多余围栏造成的幻影代码块吞掉完整 GFM 表 ⇒ 必须判红 ───────
        _, viols, _h, _u = check3("phantom.md", FIX_PHANTOM)
        hits = [v for v in viols if v.kind == "幻影代码块吞表格"]
        if not hits:
            print(f"  SELFTEST FAIL: 方向⑤ 幻影代码块吞表格未被抓到 -> {viols}")
            ok = False
        elif hits[0].line != PHANTOM_EXTRA_FENCE_LINE:
            print(f"  SELFTEST FAIL: 方向⑤ 点名的块起始行应为 "
                  f"{PHANTOM_EXTRA_FENCE_LINE}，实测 {hits[0].line}")
            ok = False
        else:
            print(f"  SELFTEST ok: 方向⑤ 幻影代码块吞表格被抓到"
                  f"（块起始行 {hits[0].line} / 命中行 {PHANTOM_TABLE_LINES[0]}"
                  f"-{PHANTOM_TABLE_LINES[1]}）（判据有牙）")

        # ── 方向⑥：豁免命中 ⇒ 不判红；去掉豁免 ⇒ 必须又判红（豁免有判别力）──
        ex = ExemptSet(path="<self>", existed=True,
                       items={("phantom.md", PHANTOM_EXTRA_FENCE_LINE)})
        _, viols, _h, used = check3("phantom.md", FIX_PHANTOM, ex)
        if viols:
            print(f"  SELFTEST FAIL: 方向⑥ 豁免命中后仍被判红 -> {viols}")
            ok = False
        elif used != 1:
            print(f"  SELFTEST FAIL: 方向⑥ 豁免命中数应为 1，实测 {used}")
            ok = False
        else:
            print("  SELFTEST ok: 方向⑥ 豁免命中 → 不判红（豁免生效，命中 1 条）")
        _, viols2, _h, _u = check3("phantom.md", FIX_PHANTOM)
        if not [v for v in viols2 if v.kind == "幻影代码块吞表格"]:
            print("  SELFTEST FAIL: 方向⑥ 去掉豁免后**未**判红"
                  " ⇒ 豁免是恒绿开关（无判别力）")
            ok = False
        else:
            print("  SELFTEST ok: 方向⑥ 去掉豁免 → 又判红"
                  " ⇒ 豁免机制有判别力（不是恒绿开关）")

        # ── 方向⑦：块引用内的孤儿表格行 ⇒ 必须判红（R-1b）──────────────────
        qrows = [strip_quote(l)[0] for l in FIX_QUOTE_ORPHAN.split("\n")
                 if strip_quote(l)[1] > 0 and is_table_row(strip_quote(l)[0])]
        _, viols, _h, _u = check3("quoteorphan.md", FIX_QUOTE_ORPHAN)
        hits = [v for v in viols if v.kind == "块引用内孤儿表格行"]
        if len(qrows) != 1:
            print(f"  SELFTEST FAIL: 方向⑦ 夹具的块引用内表格行应为 1 行，实测 {len(qrows)}"
                  " ⇒ 反例无效")
            ok = False
        elif not hits:
            print(f"  SELFTEST FAIL: 方向⑦ 块引用内孤儿表格行未被抓到 -> {viols}")
            ok = False
        elif hits[0].line != 4:
            print(f"  SELFTEST FAIL: 方向⑦ 点名的行号应为 4，实测 {hits[0].line}")
            ok = False
        else:
            print(f"  SELFTEST ok: 方向⑦ 块引用内孤儿表格行被抓到（行 {hits[0].line}）"
                  "（判据有牙）")

        # ── 方向⑧：块引用内的**完整**表格 ⇒ 必须不判红（R-1b / L1 仍成立）───
        qrows = [strip_quote(l)[0] for l in FIX_QUOTE_FULL.split("\n")
                 if strip_quote(l)[1] > 0 and is_table_row(strip_quote(l)[0])]
        _, viols, _h, _u = check3("quotefull.md", FIX_QUOTE_FULL)
        if viols:
            print(f"  SELFTEST FAIL: 方向⑧ 块引用内的完整表格被判为有缺陷 -> {viols}")
            ok = False
        elif len(qrows) < 2 or not is_delimiter_row(qrows[1]):
            print(f"  SELFTEST FAIL: 方向⑧ 夹具的块引用内表格不完整（缺表头/分隔行）"
                  f" ⇒ 反例无效")
            ok = False
        else:
            print("  SELFTEST ok: 方向⑧ 块引用内的完整表格 → 不判红"
                  "（L1 豁免仍然成立：完整表不判、且不算孤儿行）")
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)
    return ok


# ─────────────────────────────────────────────────────────────────────────────
# CLI
# ─────────────────────────────────────────────────────────────────────────────
def default_exempt_path() -> str:
    """豁免清单的默认位置：**与本脚本同目录**（量具自带 ⇒ 单一事实源）。"""
    return os.path.join(os.path.dirname(os.path.abspath(__file__)), EXEMPT_FILENAME)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="XGUI 设计篇 Markdown 结构完整性门禁（表格块 + 代码围栏 + 幻影代码块；只读）")
    ap.add_argument("--self", action="store_true",
                    help="量具自检（八个方向：正向 + 孤儿行 + 未闭合围栏 + 代码块内 ```c"
                         " + EBNF 不误报 + 幻影吞表判红 + 豁免有判别力"
                         " + 块引用孤儿行判红 + 块引用完整表不误报）")
    ap.add_argument("--root", default=REPO_ROOT,
                    help="树根（默认：仓库根）")
    ap.add_argument("--scan-dir", default=DEFAULT_SCAN_DIR,
                    help="扫描面（相对树根；默认 txt）")
    ap.add_argument("--exempt", default=None,
                    help=f"豁免清单路径（默认：脚本同目录的 {EXEMPT_FILENAME}）")
    args = ap.parse_args(argv)

    if args.self:
        print("[docstruct] SELFTEST: 量具自检（八个方向）")
        if self_test():
            print("[docstruct] SELFTEST OK: 八个方向全绿")
            return 0
        print("[docstruct] SELFTEST FAIL: 见上方逐条输出")
        return 1

    root = os.path.abspath(args.root)
    exempt_path = os.path.abspath(args.exempt) if args.exempt else default_exempt_path()
    exempt = load_exemptions(exempt_path)
    rep = scan_tree(root, args.scan_dir, exempt)
    # ★ 豁免清单**存在但格式非法** ⇒ 判红（防止"写了但写错"被静默吞掉）。
    for lineno, text in exempt.errors:
        rep.violations.append(Violation(
            exempt_rel_path(exempt_path, root), lineno, "豁免清单非法",
            f"豁免行格式非法：{text!r}（期望 `<相对路径>:<块起始行号>`）"))
    print_report(rep, args.scan_dir)
    return 1 if (rep.violations or rep.scan_missing) else 0


if __name__ == "__main__":
    sys.exit(main())
