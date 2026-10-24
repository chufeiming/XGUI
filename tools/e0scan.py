#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G-E0：失败契约 E0 扫描器
# -----------------------------------------------------------------------------
#  文件:   e0scan.py
#  模块:   tools（门禁工具）
#  职责:   扫出「失败路径上写了出参」的违反（AGENTS §3.2 / 01 篇 §6 的 E0 通则）
#  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
# -----------------------------------------------------------------------------
#  说明:
#  本门禁只抓一件事：**失败路径上写了出参**。判据链是「出参认定 → 写出认定 →
#  失败出口建模 → 可达性 → 失败码分档」五步；写出落在失败路径上 ⇒ 报红并逐条
#  点名（文件:行号 ＋ 函数 ＋ 出参 ＋ 失败出口 ＋ 判据）。
#
#  假阳性只有三个来源，各用**结构性判据**排除：一是「成功守卫形态」（写出确在
#  `if (V == XG_OK)` 之内 ⇒ 只在成功路径发生 ⇒ 合规）；二是「两档例外」（E1
#  容量档：公共头写明 `@retval XG_OVERFLOW` 的两段式导出；E2 诊断载荷档：01 篇
#  §6 已登记的实例）⇒ 按**公共头的档位声明**放行；三是「init 型出参」档（出参
#  是**待初始化的对象** ⇒ "失败时保持调用方原值"语义不适用）⇒ **只认契约字面串**
#  `init 型出参` 才放行，散文写法**不放行**（只登记、报告）。
#
#  抓不到的形态**逐条列在下方「盲点」清单**里（未覆盖 ≠ 未报绿）：跨过程写出
#  传递、数组下标写缓冲区、三层以上成员链、非 XgStatus 返回类型、XG_PROPAGATE
#  以外的宏式提前返回、未写 `@param[out]` 的新导出等。
# -----------------------------------------------------------------------------
#  依赖:   仅 Python 标准库（不依赖仓内其它模块 ⇒ 可独立运行）
#  导出:   无（工具脚本）
#  不变量: 只读 —— **不写仓库任何文件**；退出码 0=无违规 / 1=有违规 / 2=用法错
#           / 77=判不了（树里没有 include/ ⇒ 不是绿）
#  线程:   无
# -----------------------------------------------------------------------------
#  变更:
#      2026-10-24  rev1  初版（由 build/logs/wv_c1 的一次性扫描器提升为常驻门禁）
#      2026-10-24  rev2  新增「init 型出参」档（**只认契约字面串**放行）＋ 散文
#                    写法登记项 ＋ 盲点清单补第 ⑩ 条（"init 档未建模"的留痕）
# =============================================================================
# =============================================================================
#  细则：抓什么（判据逐条）
# -----------------------------------------------------------------------------
#  用途：抓「失败路径上写了出参」的违反 —— AGENTS §3.2 / 01 篇 §6 的 **E0 通则**
#  （普通失败路径必须不写出参；调用方拿不到半写状态）。
#
#  抓什么（判据逐条）：
#    J1 出参认定  出参 = **头文件里用 `@param[out] <名>` 标注**的参数。公共头
#                  （include/**.h）与内部头（src/**.h）**同等对待**（E0 适用于
#                  全部导出面）。未标注 ⇒ **不认定**为出参 ⇒ 不检查（保守）。
#    J2 写出认定  `*p =` / `*p +=` / `*p++`（写槽位）、`p->m =` / `p->m.n =`
#                  （写结构体成员，≤2 层）、`memset/memcpy/strcpy(p, …)`（批量写）。
#    J3 失败出口  `return <非 XG_OK 表达式>`、`XG_PROPAGATE(...)`、`XG_CHECK(...)`、
#                  单行 `if (cond) return <expr>;`。`return XG_OK;` = 成功出口。
#    J4 可达性    写出 ⇒ 失败路径 ⇔ 同块后继 / 祖先块后继 / 嵌套分支内存在
#                  **未被成功守卫消解**的失败出口。★ **任何 `return` 都终止该块
#                  的剩余路径** ⇒ 写出之后的 `return XG_OK;` 之后的代码**不可达**
#                  ⇒ 不可达 ⇒ 不算失败路径（这一条是最主要的假阳性来源）。
#    J5 成功守卫  写出位于「`V == XG_OK` 的 then 分支」或「`V != XG_OK` 的 else
#                  分支」内（= 该分支里 V 恒为 XG_OK），且后续失败出口的码**正是
#                  该变量 V**、且 V 在守卫之后**未被重新赋值** ⇒ 该失败出口在写出
#                  之后**不可达** ⇒ 合规。★ 写出被成功守卫包住 ⇒ 只在成功路径发生。
#    J6 失败码分档（01 篇 §6 的两档例外，**按公共头的档位声明**放行）
#                  **E1-a 容量档**：失败码字面含 `XG_OVERFLOW` ⇒ 该出口上允许写出。
#                  **E1-b 容量档**：失败码是**传播来的状态变量**、而公共头已用
#                    `@retval XG_OVERFLOW` 把该导出写成两段式 ⇒ 放行（01 篇 §6
#                    「公共面必须写明档位」⇒ 头里的声明即契约）。
#                  **E2 诊断载荷档**：01 篇 §6 已登记的实例（见 `E2_REGISTRY`）
#                    ⇒ 该码上允许写出诊断字段；该码之外仍必须不写。
#                  **E0 通则**：其余一切失败 ⇒ 必须不写 ⇒ 报红。
#    J7 init 型出参档（负责人裁定 2026-10-24）出参是「**待初始化的对象**」时
#                  「失败时保持调用方原值」语义**不适用**（原值本无意义，可能是
#                  垃圾）⇒ 失败时**允许**写该对象的任意字段。
#                  ★ 放行**只认字面串** `init 型出参`（**不靠人读散文**）：
#                    (a) 该出参自己的 `@param[out] <名>` 段里出现该字面串；
#                    (b) 契约的 `@note`/`@warning` 段里出现该字面串**且同段点名**
#                        该出参名（整词）。
#                  两条都不满足 ⇒ **不放行** ⇒ 仍按 E0 判（"契约没写" ⇒ 通则照旧）。
#                  ★ 契约**只有散文**（"失败时该对象视为未初始化/不可用"）而**没有**
#                    字面串 ⇒ **不放行**（仍按 E0 判）**并**登记为待统一的写法项。
#
#  不抓什么（盲点逐条，**未覆盖，未报绿**）：
#    ① 跨过程写出传递（把自己的出参按址传给会写它的被调函数）—— 本轮 W-C1 亲手
#       抓到 4 处 `XgBrush_Create*` 就是这一族，扫描器抓不到，靠读码补齐；
#    ② 经**数组下标**写缓冲区出参（`buf[i] = …`）；
#    ③ **三层以上成员链**写出（`p->a->b->c = …`）；
#    ④ **非 `XgStatus` 返回类型**的导出（`void` / `bool` / `int` 返回）；
#    ⑤ `XG_PROPAGATE` / `XG_CHECK` 以外的**宏形式提前返回**；
#    ⑥ **新增导出未写 `@param[out]` 标注** ⇒ 该出参不被认定 ⇒ 漏检；
#    ⑦ 内层作用域**同名遮蔽**出参名 ⇒ 可能误判（从宽方向）。
#    ⑧ E1 档的**数值正确性**（`XG_OVERFLOW` 时写的是不是"需求数"）不在本门禁。
#    ⑨ E1-b 档里**传播状态的实际失败码**静态不可判 ⇒ 按公共头档位放行 ⇒ 若该
#       状态实际携带非 XG_OVERFLOW 码，本门禁**抓不到**（从宽方向，已声明）。
#    ⑩ **init 型出参档**：曾**未建模** ⇒ 契约明写「失败时该对象视为未初始化/
#       不可用」的导出被误判为 E0 违规（2026-10-24 裁定后**已建模**＝按契约**字面串**
#       `init 型出参` 放行）。★ **留痕**：本条保留在清单里，因为**建模**只解决了
#       「有字面串」这一半 ⇒ **残留盲点**：①契约**只有散文**（"失败时该对象不可用"）
#       而无字面串 ⇒ 仍按 E0 判（**从严**，只登记报告）；②字面串写在**别的出参**的
#       段里 ⇒ 本出参不放行（**从严**）；③「init 型出参」语义在**实现侧**被滥用
#       （把普通出参标成 init 档以逃避 E0）⇒ 本门禁**抓不到**（已声明，从宽方向）。
# =============================================================================
"""XGUI 失败契约 E0 扫描门禁。"""

from __future__ import annotations

import argparse
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# ── E2 诊断载荷档注册表 ────────────────────────────────────────────────────
# 对应 01 篇 §6「已登记的两处 E2 实例」；**只登记已在公共头写明档位的导出**。
# 每项 = ((失败出口的**码表达式**, 该出口携带的诊断码), …)：
#   · 码表达式：实现里 `return <表达式>` 用的那个表达式（静态可判）；
#   · 诊断码：该表达式在运行时携带的失败码（**必须**是公共头写明的那一个）。
# ⚠ 改这张表 = 改契约 ⇒ 必须同步改 01 篇 §6，并在公共头写明（否则「头在说谎」）。
E2_REGISTRY = {
    "XgA11y_ValidateTree": (("result", "XG_A11Y_TREE_BROKEN"),),
    "XgText_Validate": (("status", "XG_TEXT_ENCODING"),),
}

# ── 「init 型出参」档（负责人裁定 2026-10-24） ──────────────────────────────
# 出参是「**待初始化的对象**」时，E0 的「失败时保持调用方原值」语义**不适用**
# （原值本无意义，可能是垃圾）⇒ 失败时**允许**写该对象的任意字段。
# ★ **前提**：契约必须**明写**「失败时该对象视为未初始化/不可用，调用方不得使用」。
# ★ **机器可识别的字面串**（已定死，门禁与契约两侧必须一致）：
#       `init 型出参`
#   ⇒ 门禁**只按字面串**识别并放行 ⇒ **不靠人读散文**（散文不能成为判据）。
# ★ 放行条件（**两条都是字面判据**，可逐条复核）：
#     (a) 该出参**自己**的 `@param[out] <名>` 段里出现该字面串；
#     (b) 契约的 `@note`/`@warning` 段里出现该字面串，**且同段点名**该出参名
#         （整词匹配）⇒ 绑定到该出参。
#   两条都不满足 ⇒ **不放行** ⇒ 仍按 E0 判（"契约没写" ⇒ 通则照旧）。
# ★ 契约**只有散文**（"失败时该对象视为未初始化/不可用"）而**没有**字面串 ⇒
#   **不放行**（仍按 E0 判）**并**登记为「写法待统一」项 ⇒ 报告给负责人。
INIT_OUT_MARKER = "init 型出参"

# 「散文写法」的登记字面串：契约**声称**了 init 档语义却**没有**字面串。
# ⚠ 只登记**报告**、**不放行**（从严：散文不能成为判据）。
PROSE_INIT_LITERALS = (
    "视为未初始化",
    "视为不可用",
    "未初始化/不可用",
    "未初始化、不可用",
    "未初始化／不可用",
)

# 可承载 (b) 档绑定的注释标签（契约的散文段）。
INIT_NOTE_TAGS = ("note", "warning", "remarks", "attention", "important", "details")

# `@param[out]` 段的解析：方向 + 出参名。
PARAM_SEC_RE = re.compile(r"^\s*\[\s*(in|out|inout)\s*\]\s*([A-Za-z_]\w*)")

# ── 词法 ────────────────────────────────────────────────────────────────────
def strip_comments(text: str) -> str:
    """去注释但**逐字符保留位置**（换行保留，行号不失真）。"""
    out = []
    i, n = 0, len(text)
    in_s = in_c = False
    while i < n:
        c = text[i]
        if in_s or in_c:
            if c == "\\":
                out.append("  ")
                out.append("  ")
                i += 2
                continue
            if in_s and c == '"':
                in_s = False
            if in_c and c == "'":
                in_c = False
            out.append(c)
            i += 1
            continue
        if c == '"':
            in_s = True
            out.append(c)
            i += 1
            continue
        if c == "'":
            in_c = True
            out.append(c)
            i += 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                out.append(" ")
                i += 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            out.append("  ")
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            out.append("  ")
            i += 2
            continue
        out.append(c)
        i += 1
    return "".join(out)


def split_top(s: str) -> list[str]:
    """按**顶层逗号**切分参数表（括号/方括号内不算）。"""
    res, depth, cur = [], 0, ""
    for ch in s:
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        if ch == "," and depth == 0:
            res.append(cur)
            cur = ""
        else:
            cur += ch
    if cur.strip():
        res.append(cur)
    return res


# ── 头文件解析：出参标注表 ─────────────────────────────────────────────────
DECL_RE = re.compile(r"\bXgStatus\s+(Xg\w+)\s*\(([^;{)]*)\)\s*;")
OUT_ANNOT_RE = re.compile(r"@param\s*\[out\]\s+([A-Za-z_]\w*)")


def _doc_lines(block: str) -> list[str]:
    """把契约注释块拆成行：去掉块界定符与每行前导的 `*`（保留正文原样）。"""
    out = []
    for raw in block.split("\n"):
        s = raw.strip()
        if s.startswith("/*"):
            s = s[2:].strip()
        if s.endswith("*/"):
            s = s[:-2].strip()
        s = s.lstrip("*").strip()
        out.append(s)
    return out


def doc_sections(block: str) -> list[tuple[str, str, str]]:
    """把契约块切成「标签段」。返回 [(标签名, 标签行余部, 段全文)]。

    · 标签名小写（`param` / `note` / `brief` / `retval` …）；块首没有标签的
      自由文本归入标签名 `""` 的一段。
    · **段全文 = 标签行 + 其续行**（直到下一个标签或块尾）⇒ 标记写在续行上
      也认得（不依赖"标记必须与 `@param` 同行"这种脆假设）。
    · `param` 段的余部形如 `[out] b  构建器（…）`。
    """
    secs: list[tuple[str, str, str]] = []
    tag = None
    rest = ""
    text = ""
    for line in _doc_lines(block):
        m = re.match(r"@(\w+)\b(.*)$", line)
        if m:
            if tag is not None:
                secs.append((tag, rest, text))
            tag = m.group(1).lower()
            rest = m.group(2)
            text = line
        elif tag is None:
            tag, rest, text = "", "", line
        else:
            text = text + "\n" + line
    if tag is not None:
        secs.append((tag, rest, text))
    return secs


def init_out_params(secs, outs: list[str]) -> tuple[set[str], list[str]]:
    """判定哪些出参是「init 型出参」（⇒ 失败路径上允许写）。

    返回 (放行的出参名集合, 依据说明列表)。放行**只认字面串** `init 型出参`：
      (a) 该出参自己的 `@param[out] <名>` 段里有该字面串；
      (b) 契约的 `@note`/`@warning` 段里有该字面串**且同段点名**该出参名。
    ★ 散文写法（只有"失败时该对象视为未初始化/不可用"而无字面串）**不放行**。
    """
    released: set[str] = set()
    why: list[str] = []
    for (tag, rest, text) in secs:
        if tag != "param":
            continue
        m = PARAM_SEC_RE.match(rest)
        if not m:
            continue
        direction, pname = m.group(1), m.group(2)
        if direction not in ("out", "inout") or pname not in outs:
            continue
        if INIT_OUT_MARKER in text:
            released.add(pname)
            why.append("%s：@param[%s] 段内含字面串「%s」"
                       % (pname, direction, INIT_OUT_MARKER))
    for (tag, _rest, text) in secs:
        if tag not in INIT_NOTE_TAGS or INIT_OUT_MARKER not in text:
            continue
        for pname in outs:
            if pname in released:
                continue
            if re.search(r"(?<![0-9A-Za-z_])" + re.escape(pname) + r"(?![0-9A-Za-z_])",
                          text):
                released.add(pname)
                why.append("%s：@%s 段含字面串「%s」且同段点名该出参"
                           % (pname, tag, INIT_OUT_MARKER))
    return released, why


def prose_init_items(secs, outs: list[str]) -> list[str]:
    """契约**只有散文**（声称 init 档语义）却**没有**字面串 ⇒ 写法待统一登记项。

    ★ **不放行**（散文不是判据）⇒ 只登记、报告，由负责人裁定写法统一。
    """
    if not outs:
        return []
    joined = "\n".join(text for (_t, _r, text) in secs)
    if INIT_OUT_MARKER in joined:
        return []
    if not any(lit in joined for lit in PROSE_INIT_LITERALS):
        return []
    return list(outs)


def param_names(sig: str) -> list[str]:
    names = []
    for p in split_top(sig):
        p = re.sub(r"\s+", " ", p.strip())
        m = re.search(r"([A-Za-z_]\w*)\s*$", p)
        if m:
            names.append(m.group(1))
    return names


def attached_comment(text: str, pos: int) -> str | None:
    """取**紧贴**声明之前的注释块（其间只允许空白）⇒ 该声明的契约注解。"""
    i = pos - 1
    while i >= 0 and text[i] in " \t\r\n":
        i -= 1
    # ⚠ 注释结束符 "*/" 的 '/' 落在 i 位、'*' 落在 i-1 位 ⇒ 判定要看 [i-1, i+1)。
    if i < 1 or text[i] != "/" or text[i - 1] != "*":
        return None
    j = text.rfind("/*", 0, i)
    if j < 0:
        return None
    return text[j:i + 1]


def parse_out_params(root: str) -> tuple[dict[str, set[str]], set[str],
                                        dict[str, set[str]], dict[str, list[str]],
                                        list[tuple[str, str, list[str]]], int]:
    """扫**全部头文件**（公共 + 内部）⇒ (出参表, E1 档声明表, init 档放行表,
    init 档放行依据, 写法待统一登记项, 头文件数)。

    · 出参表：{导出名: 出参名集合}（`@param[out]` 标注）。
    · E1 档声明表：公共头里用 `@retval XG_OVERFLOW` 写明「两段式/容量档」的导出
      （01 篇 §6：「公共面必须写明档位」⇒ 头里的声明就是该导出的档位契约）。
    · init 档放行表：{导出名: 被放行的出参名集合}（契约**字面串** `init 型出参`）。
    · init 档放行依据：{导出名: [放行理由, …]}（逐条可复核）。
    · 写法待统一登记项：[(头文件相对路径, 导出名, 出参名列表), …]
      —— ①契约**只有散文**（无字面串）却声称 init 档语义；②字面串在**别的**出参
      段里、**未绑定**到本导出的任何出参 ⇒ 两类都**不放行**，只登记报告。
    """
    table: dict[str, set[str]] = {}
    e1: set[str] = set()
    init_map: dict[str, set[str]] = {}
    init_why: dict[str, list[str]] = {}
    registry: list[tuple[str, str, list[str]]] = []
    nfiles = 0
    for base in ("include", "src"):
        top = os.path.join(root, base)
        if not os.path.isdir(top):
            continue
        for dp, _dn, fns in os.walk(top):
            for fn in sorted(fns):
                if not fn.endswith(".h"):
                    continue
                nfiles += 1
                path = os.path.join(dp, fn)
                try:
                    text = open(path, encoding="utf-8", errors="replace").read()
                except OSError:
                    continue
                rel = os.path.relpath(path, root).replace("\\", "/")
                for m in DECL_RE.finditer(text):
                    fname = m.group(1)
                    names = param_names(m.group(2))
                    if not names:
                        continue
                    block = attached_comment(text, m.start())
                    if not block:
                        continue
                    outs = OUT_ANNOT_RE.findall(block)
                    hit = {o for o in outs if o in names}
                    if hit:
                        table.setdefault(fname, set()).update(hit)
                    if "@retval XG_OVERFLOW" in block:
                        e1.add(fname)
                    if not hit:
                        continue
                    secs = doc_sections(block)
                    released, why = init_out_params(secs, sorted(hit))
                    if released:
                        init_map.setdefault(fname, set()).update(released)
                        init_why.setdefault(fname, []).extend(why)
                    else:
                        prose = prose_init_items(secs, sorted(hit))
                        if prose:
                            registry.append((rel, fname, prose))
                        elif INIT_OUT_MARKER in block:
                            registry.append((rel, fname, sorted(hit)))
    return table, e1, init_map, init_why, registry, nfiles


# ── 函数定位 ───────────────────────────────────────────────────────────────
FUNC_RE = re.compile(r"^[ \t]*XgStatus[ \t]+(Xg\w+)[ \t]*\(", re.M)


def find_functions(stripped: str) -> list[tuple[str, int, int, str, str]]:
    """返回 [(函数名, 声明行号(1 基), **函数体起始行号**, 形参串, 函数体文本)]。"""
    out = []
    for m in FUNC_RE.finditer(stripped):
        name = m.group(1)
        start_line = stripped.count("\n", 0, m.start()) + 1
        # 形参：从 '(' 到配平的 ')'
        j = stripped.index("(", m.start())
        depth = 0
        k = j
        sig_end = -1
        while k < len(stripped):
            if stripped[k] == "(":
                depth += 1
            elif stripped[k] == ")":
                depth -= 1
                if depth == 0:
                    sig_end = k
                    break
            k += 1
        if sig_end < 0:
            continue
        sig = stripped[j + 1:sig_end]
        # 函数体：从 sig_end 之后的第一个 '{' 到配平的 '}'
        b = stripped.find("{", sig_end)
        if b < 0:
            continue
        depth = 0
        e = b
        while e < len(stripped):
            if stripped[e] == "{":
                depth += 1
            elif stripped[e] == "}":
                depth -= 1
                if depth == 0:
                    break
            e += 1
        if e >= len(stripped):
            continue
        body = stripped[b + 1:e]
        body_line = stripped.count("\n", 0, b) + 1
        out.append((name, start_line, body_line, sig, body))
    return out


# ── 块结构 ─────────────────────────────────────────────────────────────────
CTRL_RE = re.compile(r"^(?:else\s*)?(?:(if|for|while|switch)\s*\((.*)\))?$", re.S)
IF_RETURN_RE = re.compile(r"^if\s*\((.*)\)\s*return\s+([^;]+)$", re.S)


class Block:
    __slots__ = ("bid", "parent", "items", "kind", "cond", "line")

    def __init__(self, bid, parent, kind, cond, line):
        self.bid = bid
        self.parent = parent
        self.items = []
        self.kind = kind
        self.cond = cond
        self.line = line


def build_blocks(body: str, body_line: int):
    """把函数体切成块树；items 里 stmt/exit/if 三类。"""
    blocks = {0: Block(0, None, "func", None, body_line)}
    stack = [0]
    cur: list[str] = []
    cur_line = body_line
    stmt_open = False   # 本语句是否已出现首个非空白字符（用于记录**起始行**）
    line = body_line
    i, n = 0, len(body)
    nid = 1

    def flush_stmt():
        nonlocal cur, stmt_open
        text = "".join(cur).strip()
        cur = []
        stmt_open = False
        if text:
            blocks[stack[-1]].items.append({"kind": "stmt", "text": text, "line": cur_line})

    while i < n:
        c = body[i]
        if c == "\n":
            line += 1
            cur.append("\n")
            i += 1
            continue
        if c in "\"'":
            q = c
            cur.append(c)
            i += 1
            while i < n:
                if body[i] == "\\":
                    cur.append(body[i:i + 2])
                    i += 2
                    continue
                cur.append(body[i])
                if body[i] == q:
                    i += 1
                    break
                if body[i] == "\n":
                    line += 1
                i += 1
            continue
        if c == "{":
            head = "".join(cur).strip()
            cur = []
            m = CTRL_RE.match(head)
            kind, cond = "plain", None
            if m and (m.group(1) or head.strip() == "else"):
                kind = m.group(1) or "else"
                cond = m.group(2) if m.group(2) is not None else (
                    "ELSE" if head.strip() == "else" else "")
            newid = nid
            nid += 1
            nb = Block(newid, stack[-1], kind, cond, line)
            blocks[newid] = nb
            top = blocks[stack[-1]]
            if kind == "else" and top.items and top.items[-1]["kind"] == "if":
                top.items[-1]["else_bid"] = newid
            else:
                top.items.append({"kind": "if", "text": head, "line": line,
                                  "cond": cond, "then_bid": newid, "else_bid": None})
            stack.append(newid)
            cur_line = line
            i += 1
            continue
        if c == "}":
            flush_stmt()
            if len(stack) > 1:
                stack.pop()
            i += 1
            continue
        if c == ";":
            flush_stmt()
            i += 1
            continue
        if not stmt_open and not c.isspace():
            cur_line = line
            stmt_open = True
        cur.append(c)
        i += 1
    flush_stmt()
    return blocks


# ── 语义判定 ───────────────────────────────────────────────────────────────
GUARD_OK_EXACT = (
    re.compile(r"^\(?\s*([A-Za-z_]\w*)\s*==\s*XG_OK\s*\)?$"),
    re.compile(r"^\(?\s*XG_OK\s*==\s*([A-Za-z_]\w*)\s*\)?$"),
    re.compile(r"^\(?\s*XG_SUCCEEDED\s*\(\s*([A-Za-z_]\w*)\s*\)\s*\)?$"),
)
GUARD_NOK_EXACT = (
    re.compile(r"^\(?\s*([A-Za-z_]\w*)\s*!=\s*XG_OK\s*\)?$"),
    re.compile(r"^\(?\s*XG_OK\s*!=\s*([A-Za-z_]\w*)\s*\)?$"),
    re.compile(r"^\(?\s*!\s*XG_SUCCEEDED\s*\(\s*([A-Za-z_]\w*)\s*\)\s*\)?$"),
)
PROPAGATE_RE = re.compile(r"^XG_PROPAGATE\s*\((.*)\)$", re.S)
CHECK_RE = re.compile(r"^XG_CHECK\s*\((.*)\)$", re.S)
RETURN_RE = re.compile(r"^return\b(.*)$", re.S)
ASSIGN_RE = re.compile(r"^\s*([A-Za-z_]\w*)\s*(?:[-+*/%^&|]|<<|>>)?=(?!=)")
LITERAL_STATUS_RE = re.compile(r"^XG_[A-Z0-9_]+$")


def is_ok_code(code: str) -> bool:
    c = code.strip().rstrip(";").strip()
    c = re.sub(r"\(\s*XgStatus\s*\)", "", c).strip()
    while len(c) >= 2 and c[0] == "(" and c[-1] == ")":
        c = c[1:-1].strip()
    return c == "XG_OK"


def normalize_code(code: str) -> str:
    c = code.strip().rstrip(";").strip()
    while len(c) >= 2 and c[0] == "(" and c[-1] == ")":
        c = c[1:-1].strip()
    return c


def branch_guard(cond: str | None, is_then: bool) -> str | None:
    """该分支内被保证成立的「V == XG_OK」⇒ 返回 V；否则 None。

    ⚠ **只认整条条件就是成功测试**（可带括号）⇒ 复合条件（如 `st == XG_OK && x`）
    **不**当守卫 ⇒ 宁可多报不可漏报（抑制错了会漏掉真违规）。
    """
    if not cond:
        return None
    c = cond.strip()
    for rx in GUARD_OK_EXACT:
        m = rx.match(c)
        if m:
            return m.group(1) if is_then else None
    for rx in GUARD_NOK_EXACT:
        m = rx.match(c)
        if m:
            return None if is_then else m.group(1)
    return None


def classify_stmt(item) -> None:
    """把 stmt 细分为 exit（失败/成功出口）或普通语句。"""
    text = item["text"]
    m = RETURN_RE.match(text)
    if m:
        item["kind"] = "exit"
        item["code"] = m.group(1).strip().rstrip(";").strip()
        item["ok"] = is_ok_code(item["code"])
        return
    m = PROPAGATE_RE.match(text)
    if m:
        item["kind"] = "exit"
        item["code"] = m.group(1).strip()
        item["ok"] = False
        item["macro"] = "XG_PROPAGATE"
        return
    m = CHECK_RE.match(text)
    if m:
        inner = m.group(1)
        parts = split_top(inner)
        code = parts[1] if len(parts) > 1 else ""
        item["kind"] = "exit"
        item["code"] = code.strip()
        item["ok"] = False
        item["macro"] = "XG_CHECK"
        return
    m = IF_RETURN_RE.match(text)
    if m:
        item["kind"] = "exit"
        item["code"] = m.group(2).strip()
        item["ok"] = is_ok_code(item["code"])
        item["cond"] = m.group(1)
        item["macro"] = "if-return"
        return


def find_writes(text: str, outs: list[str]) -> list[tuple[str, str]]:
    """在语句文本里找出对出参的写。返回 [(出参名, 写出片段)]。"""
    hits = []
    for p in outs:
        pats = [
            (r"(?<![\w.])" + re.escape(p) + r"\s*(?:->\s*[A-Za-z_]\w*){1,2}\s*"
             r"(?:=(?!=)|\+=|-=|\*=|/=|%=|^=|&=|\|=|<<=|>>=|\+\+|--)", "成员写"),
            (r"(?<![\w.])\*\s*" + re.escape(p) + r"\s*"
             r"(?:=(?!=)|\+=|-=|\*=|/=|%=|^=|&=|\|=|<<=|>>=|\+\+|--)", "槽位写"),
            (r"\b(?:memset|memcpy|memmove|strcpy|strncpy|wcscpy)\s*\(\s*"
             + re.escape(p) + r"\b", "批量写"),
        ]
        for pat, kind in pats:
            mm = re.search(pat, text)
            if mm:
                frag = mm.group(0).strip()
                hits.append((p, "%s：%s" % (kind, frag)))
                break
    return hits


def scan_block(blocks, bid, start, guards, fname, stmts, out, rule, e1set):
    """扫描块 bid 中第 start 项**之后**可达的失败出口（写出不在任何子分支里）。

    ★ 返回 True = **本块的剩余路径在此终止**（撞到一条 `return`）⇒ 调用方
      **不得**再往上走祖先链（写出之后的代码已不可达 ⇒ 不在失败路径上）。
    """
    b = blocks[bid]
    for j in range(start, len(b.items)):
        it = b.items[j]
        if it["kind"] == "exit":
            if not it.get("ok"):
                cls = classify_exit(it, fname, guards, stmts, e1set)
                if cls:
                    out.append((it, cls, rule))
            return True          # 任何 return 都终止本块路径
        elif it["kind"] == "if":
            # 分支里的 return 不终止**本块**（兄弟分支仍可达）⇒ 继续往下扫。
            if it.get("then_bid") is not None:
                scan_block(blocks, it["then_bid"], 0, guards, fname, stmts, out, rule,
                           e1set)
            if it.get("else_bid") is not None:
                scan_block(blocks, it["else_bid"], 0, guards, fname, stmts, out, rule,
                           e1set)
    return False


def classify_exit(it, fname, guards, stmts, e1set):
    """给失败出口分档：'E0'（违规）/ 'E1' / 'E2'；None = 被成功守卫消解（不可达）。"""
    code = it["code"]
    norm = normalize_code(code)
    for gv, gline in guards:
        if norm == gv and not reassigned_after(gv, gline, stmts):
            return None
    if "XG_OVERFLOW" in code:
        return "E1"                                   # E1-a：码字面就是 XG_OVERFLOW
    entries = E2_REGISTRY.get(fname)
    if entries and any(norm == expr for expr, _diag in entries):
        return "E2"                                   # E2：已登记的诊断载荷档
    # E1-b：码是**传播来的状态变量**，而公共头已把该导出写成两段式（@retval
    # XG_OVERFLOW）⇒ 该状态的静态不可判部分按容量档放行（依据：01 篇 §6
    # 「公共面必须写明档位」⇒ 头里的档位声明就是契约）。
    if LITERAL_STATUS_RE.match(norm) is None and fname in e1set:
        return "E1"
    return "E0"


def reassigned_after(var: str, line: int, stmts) -> bool:
    """守卫之后该变量是否被重新赋值（⇒ 守卫相关性失效）。"""
    for st in stmts:
        if st["line"] <= line:
            continue
        m = ASSIGN_RE.match(st["text"])
        if m and m.group(1) == var:
            return True
        if re.search(r"\b" + re.escape(var) + r"\s*(\+\+|--)\b", st["text"]):
            return True
    return False


def analyse(fname, body_line, sig, body, outs, e1set, init_outs=None):
    """返回 ([(写出行号, 出参, 写出片段, 失败出口行号, 失败码文本, 判据)],
             [(写出行号, 出参, 写出片段), …])。

    第二项是**被 init 型出参档放行**的写出（仅供报告，不判红）。
    ★ `init_outs` = 该导出里被放行的出参名（契约**字面串** `init 型出参` 明写）
      ⇒ 对它们的写出**不判 E0**（失败时允许写任意字段）。
      放行是**逐出参**的 ⇒ 同一导出里的其它出参**照旧**按 E0 判。
    """
    init_outs = init_outs or set()
    released: list[tuple[int, str, str]] = []
    blocks = build_blocks(body, body_line)
    stmts = []
    for b in blocks.values():
        for it in b.items:
            if it["kind"] == "stmt":
                classify_stmt(it)
                stmts.append(it)
    results = []
    for b in blocks.values():
        for idx, it in enumerate(b.items):
            if it["kind"] != "stmt":
                continue
            writes = find_writes(it["text"], outs)
            if not writes:
                continue
            # 写出所在块的活动守卫链（向上收集）
            guards = []
            cur_block = b
            while True:
                parent = cur_block.parent
                if parent is None:
                    break
                link = None
                for pit in blocks[parent].items:
                    if pit["kind"] == "if" and (pit.get("then_bid") == cur_block.bid
                                               or pit.get("else_bid") == cur_block.bid):
                        link = pit
                        break
                if link is None:
                    break
                is_then = link.get("then_bid") == cur_block.bid
                gv = branch_guard(link.get("cond"), is_then)
                if gv:
                    guards.append((gv, link["line"]))
                cur_block = blocks[parent]
            hits = []
            terminated = scan_block(blocks, b.bid, idx + 1, guards, fname, stmts, hits,
                                    "E0-同块后继失败出口", e1set)
            if not terminated:
                scan_ancestors(blocks, b.bid, guards, fname, stmts, hits,
                               "E0-祖先块后继失败出口", e1set)
            for (pname, frag) in writes:
                if pname in init_outs:
                    released.append((it["line"], pname, frag))
                    continue
                for (xit, cls, rule) in hits:
                    if cls != "E0":
                        continue
                    results.append((it["line"], pname, frag, xit["line"],
                                    xit["code"], rule))
                    break
    return results, released


def scan_ancestors(blocks, bid, guards, fname, stmts, out, rule, e1set):
    """写出位于块 bid 内 ⇒ 经祖先链可达的失败出口。"""
    cur = blocks[bid]
    g = list(guards)
    while True:
        parent = blocks.get(cur.parent) if cur.parent is not None else None
        if parent is None:
            break
        link = None
        for pit in parent.items:
            if pit["kind"] == "if" and (pit.get("then_bid") == cur.bid
                                       or pit.get("else_bid") == cur.bid):
                link = pit
                break
        if link is None:
            break
        is_then = link.get("then_bid") == cur.bid
        gv = branch_guard(link.get("cond"), is_then)
        if gv:
            g = g + [(gv, link["line"])]
        done = scan_block(blocks, parent.bid, parent.items.index(link) + 1, g, fname,
                          stmts, out, rule, e1set)
        if done:
            break            # 父块路径在此终止 ⇒ 再往上不可达
        cur = parent


# ── 扫描入口 ───────────────────────────────────────────────────────────────
def scan_tree(root: str) -> tuple[list[dict], dict]:
    (out_map, e1set, init_map, init_why,
     registry, nheaders) = parse_out_params(root)
    src = os.path.join(root, "src")
    findings: list[dict] = []
    stats = {"files": 0, "defs": 0, "with_out": 0, "scanned": 0, "no_map": 0,
             "init_params": 0, "init_writes": 0}
    if not os.path.isdir(src):
        return findings, stats
    for dp, _dn, fns in os.walk(src):
        for fn in sorted(fns):
            if not fn.endswith((".cpp", ".c")):
                continue
            path = os.path.join(dp, fn)
            stats["files"] += 1
            try:
                raw = open(path, encoding="utf-8", errors="replace").read()
            except OSError:
                continue
            stripped = strip_comments(raw)
            for (name, fline, body_line, sig, body) in find_functions(stripped):
                stats["defs"] += 1
                names = param_names(sig)
                outs = sorted(out_map.get(name, set()) & set(names))
                if not outs:
                    if name not in out_map:
                        stats["no_map"] += 1
                    continue
                stats["with_out"] += 1
                stats["scanned"] += 1
                init_outs = sorted(init_map.get(name, set()) & set(names))
                rel = os.path.relpath(path, root).replace("\\", "/")
                res, released = analyse(name, body_line, sig, body, outs, e1set,
                                        init_outs)
                stats["init_params"] += len(init_outs)
                stats["init_writes"] += len(released)
                for (wline, pname, frag, eline, ecode, rule) in res:
                    findings.append({
                        "file": rel, "line": wline, "func": name, "param": pname,
                        "write": frag, "exit_line": eline, "exit_code": ecode,
                        "rule": rule,
                    })
    stats["headers"] = nheaders
    stats["init_map"] = init_map
    stats["init_why"] = init_why
    stats["registry"] = registry
    return findings, stats


def check_e2_registry(root: str) -> list[str]:
    """E2 注册表自检：登记项必须仍存在于树里（否则注册表腐坏 ⇒ 判红）。

    ⚠ **只在完整 XGUI 树上做**：合成迷你树（自检用）里根本没有那些导出 ⇒
      判不了 ⇒ **跳过**（不得当红，也不得当绿）。
    """
    problems = []
    if not os.path.isfile(os.path.join(root, "include", "XGUI", "Core", "Status.h")):
        return problems
    for fname, entries in E2_REGISTRY.items():
        found = False
        for base in ("include", "src"):
            top = os.path.join(root, base)
            if not os.path.isdir(top):
                continue
            for dp, _dn, fns in os.walk(top):
                for fn in fns:
                    if not fn.endswith((".h", ".cpp", ".c")):
                        continue
                    path = os.path.join(dp, fn)
                    try:
                        text = open(path, encoding="utf-8", errors="replace").read()
                    except OSError:
                        continue
                    if fname not in text:
                        continue
                    if all(diag in text and expr in text for expr, diag in entries):
                        found = True
                        break
                if found:
                    break
            if found:
                break
        if not found:
            problems.append("E2 注册项 %s（%s）在树中不存在 ⇒ 注册表腐坏"
                            % (fname, "/".join("%s⇒%s" % (e, d) for e, d in entries)))
    return problems


def main() -> int:
    ap = argparse.ArgumentParser(prog="e0scan.py",
                                 description="失败契约 E0 扫描门禁（AGENTS §3.2 / 01 篇 §6）")
    ap.add_argument("--list", action="store_true", help="只列清单（判定与无参一致）")
    ap.add_argument("--root", default=REPO, help="待扫描的树（默认：仓库根）")
    args = ap.parse_args()

    root = os.path.abspath(args.root)
    if not os.path.isdir(os.path.join(root, "include")):
        print("[e0scan] SKIPPED: %s 下没有 include/ ⇒ 判不了（不是绿）" % root,
              file=sys.stderr)
        return 77

    findings, stats = scan_tree(root)
    registry_problems = check_e2_registry(root)

    if not args.list:
        print("[e0scan] 扫描树：%s" % root)
        print("[e0scan] 口径：出参 = 头文件 `@param[out]` 标注；失败码分档 E0/E1/E2"
              "（01 篇 §6）＋ E3「init 型出参」档（**只认契约字面串** `init 型出参`）")
        print("[e0scan] 覆盖：头文件 %d 个；XgStatus 定义 %d 个；带出参 %d 个；"
              "头里查无出参标注 %d 个"
              % (stats.get("headers", 0), stats["defs"], stats["with_out"],
                 stats["no_map"]))
        print("[e0scan] init 型出参档：放行出参 %d 个（契约字面串命中）；"
              "据此放行的写出 %d 处 ⇒ 这些写出**不判 E0**"
              % (stats.get("init_params", 0), stats.get("init_writes", 0)))
        for fname, whys in sorted(stats.get("init_why", {}).items()):
            for why in whys:
                print("[e0scan] init 放行：%s — %s" % (fname, why))
    for f in findings:
        print("%s:%d\t%s\t出参=%s\t写出=%s\t失败出口@%d\t%s\t%s"
              % (f["file"], f["line"], f["func"], f["param"], f["write"],
                 f["exit_line"], f["exit_code"], f["rule"]))
    registry = stats.get("registry", [])
    for (rel, fname, params) in registry:
        print("[e0scan] NOTE 写法待统一：%s — %s（出参 %s）"
              "：契约**未用字面串** `init 型出参`（或字面串未绑定到该出参）"
              " ⇒ 本门禁**不放行**（仍按 E0 判）⇒ 请按裁定改用字面串明写"
              % (rel, fname, ",".join(params)), file=sys.stderr)
    if registry_problems:
        for p in registry_problems:
            print("[e0scan] FAIL: %s" % p, file=sys.stderr)
    if not args.list:
        if findings:
            files = len({f["file"] for f in findings})
            print("[e0scan] FAIL: E0 违规 %d 处（分布在 %d 个文件）"
                  % (len(findings), files), file=sys.stderr)
        else:
            print("[e0scan] OK: 未发现 E0 违规（写出均不在失败路径上）")
        print("[e0scan] 盲点（未覆盖，未报绿）：①跨过程写出传递 ②数组下标写缓冲区"
              " ③三层以上成员链 ④非 XgStatus 返回类型 ⑤XG_PROPAGATE/XG_CHECK 以外"
              "的宏式提前返回 ⑥新增导出漏写 @param[out] ⑦同名遮蔽 ⑧E1 数值正确性"
              " ⑨传播状态失败码静态不可判 ⑩init 型出参档（曾未建模⇒现已按契约**字面串**"
              " `init 型出参` 放行；**残留**：散文写法不放行（只登记报告）＋字面串"
              "未绑定到该出参时不放行 ＋实现侧滥用 init 档逃避 E0 本门禁抓不到）")
        if registry:
            print("[e0scan] 写法待统一登记项：%d 条（散文写法或字面串未绑定 ⇒ "
                  "不放行）" % len(registry))
    if registry_problems:
        return 1
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
