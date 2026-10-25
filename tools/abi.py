#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G5：ABI 快照
#
#  用途：从 include/XGUI 提取四类契约生成快照，与基线逐字节比对，漂移即红。
#
#  契约四类（注释**不进快照**——避免无关文字改动造成假失败）：
#      MACRO   XG_ 前缀的常量宏
#      ENUM    枚举名 + 枚举值（值即 ABI）
#      STRUCT  结构体/联合体名 + 字段名 + **规范化后的字段类型**
#      FUNC    函数名 + 完整签名
#
#  基线路径由 XGUI_VERSION_* 宏推导，不手写——手写的基线路径会与版本漂移，
#  而漂移的基线等于没有基线。
#
#  ── STRUCT 记录的形状（2026-10-24 修：字段抽取缺陷 W-T5） ────────────────
#  记录形状固定为三列：**聚合体名 / 字段名 / 规范化类型**。
#
#  ① **字段名列只放字段名**（C 标识符），**类型列只放类型** ⇒ 结构上不可能
#     再出现"字段名与类型互换"（旧实现的老形态：把 `const char* appName;`
#     记成字段名 `const`、类型 `char* appName` ⇒ 真实字段名从快照里消失）。
#  ② **类型必须规范化**：多余空白压成单空格、星号贴类型、数组维度保留、
#     括号贴紧 ⇒ `const char*` / `char[32]` / `void*(*)(size_t size)`。
#     规范化函数**幂等**（`normalize(normalize(x)) == normalize(x)`）。
#  ③ **聚合体名**：结构体用 typedef 名（无则用 tag）；**联合体加 `union ` 前缀**
#     ⇒ 结构体↔联合体的转换也会被判红（布局语义不同）。
#  ④ **嵌套聚合体成员**（`union { ... } u;`）：父体记一条字段 `u`（类型 `union`），
#     内层字段另立一组 `<父体>.<成员名>`（联合体同前缀规则）。
#     无名成员（`union { ... };`）记为 `<anonymous-union-N>`，组名同规则。
#  ⑤ **位域**宽度并入类型列（`unsigned:3`）——位宽是 ABI 事实，必须冻结。
#
#  ── 「纯追加」判据（2026-10-25，W-GATE） ────────────────────────────────────
#
#  `--check` **只**证明「快照与当前公共面一致」⇒ 它**证明不了**「历史没被破坏」：
#  删掉一个既有枚举条目**再重拍快照** ⇒ `--check` 照样 rc=0 ⇒ 既有 ABI 被静默
#  破坏而门禁全绿（23 篇台账登记的缺口：「快照自洽」被读成「历史未破坏」）。
#
#  ⇒ `--check-append-only` 补上**历史对照面**：拿 `docs/ABI/history/` 下的**上一
#    版本**快照作基线，与**当前公共面**逐条做**集合差**：
#      · 「仅在基线中」必须为 **0**（⇒ 纯追加）；
#      · 「仅在当前中」＝ 新增条目数（合法，报告出来）；
#      · **既有条目的值被改**（枚举值 / 结构体字段类型 / 函数签名）⇒ **改写**
#        ⇒ 必须判红（比"删一行"更隐蔽：键还在，只有载荷变了）。
#
#  ★ **口径纪律**：**行数相减不算证据**（删 1 行旧条目再加 24 行新条目，总数照样
#    净增）⇒ 判定**只看逐条集合差**（键 ＋ 载荷），不看条数。
#
#  用法：
#      python3 tools/abi.py --snapshot     # 生成基线（入库）
#      python3 tools/abi.py --check        # 与基线比对（门禁）
#      python3 tools/abi.py --check-append-only   # 纯追加判据（历史对照面）
#      python3 tools/abi.py --record-history-digest  # 记录历史基线指纹（写文件）
# =============================================================================
"""XGUI ABI 快照门禁。"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cdecl  # noqa: E402  公共头解析共享库（extern "C" 块的配平扫描）

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")
ABI_DIR = os.path.join(REPO, "docs", "ABI")


# ── 版本号推导（与 XGUI.h 的宏保持同步） ──────────────────────────────────
def read_version() -> tuple[int, int, int]:
    hdr = os.path.join(INC, "XGUI", "XGUI.h")
    out = [0, 0, 0]
    with open(hdr, encoding="utf-8") as f:
        text = f.read()
    for i, key in enumerate(("MAJOR", "MINOR", "PATCH")):
        m = re.search(r"#define\s+XGUI_VERSION_%s\s+(\d+)" % key, text)
        if m:
            out[i] = int(m.group(1))
    return out[0], out[1], out[2]


def public_headers() -> list[str]:
    result = []
    for root, _dirs, files in os.walk(INC):
        for fn in files:
            if fn.endswith((".h", ".hpp")):
                result.append(os.path.join(root, fn))
    return sorted(result)


# ── 提取器 ────────────────────────────────────────────────────────────────
def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def extract_macros(text: str) -> list[str]:
    out = []
    for m in re.finditer(r"^\s*#define\s+(XG_[A-Za-z0-9_]+)([^\n]*)", text, flags=re.M):
        name, body = m.group(1), " ".join(m.group(2).split())
        # 守卫宏（_H 结尾）与函数宏的展开体不计入 ABI
        if name.endswith("_H"):
            continue
        out.append(f"MACRO\t{name}\t{body}")
    return out


def extract_enums(text: str) -> list[str]:
    out = []
    for m in re.finditer(r"typedef\s+enum\s+([A-Za-z0-9_]+)?\s*\{(.*?)\}\s*([A-Za-z0-9_]+)?\s*;",
                         text, flags=re.S):
        name = m.group(1) or m.group(3) or "<anonymous>"
        body = m.group(2)
        body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
        for em in re.finditer(r"([A-Za-z0-9_]+)\s*=\s*([^,}\n]+)", body):
            val = em.group(2).strip()
            val = re.sub(r"\(.*\)", "", val).strip()  # 去掉 XG_MAKE_STATUS(...) 展开
            out.append(f"ENUM\t{name}\t{em.group(1)}\t{val}")
    return out


# ═════════════════════════════════════════════════════════════════════════════
#  结构体/联合体字段抽取（2026-10-24 重写）
#
#  旧实现的形态（**已废弃**，留此说明以便对照）：一条正则
#      `([A-Za-z0-9_]+)\s+([A-Za-z0-9_*\s]+?)\s*;`
#  以「名字在前、类型在后」为前提 ⇒ 对 `const char* appName;` 把 `const` 当字段名、
#  把 `char* appName` 当类型；`[N]` 不在字符类里 ⇒ 数组字段**整条失配**；
#  `void* user;`（星号贴名字）同样失配。⇒ **结构体布局变化对 `--check` 不可见**。
#
#  新实现按 **C 声明文法**解析：先切出「类型说明区」，再按顶层逗号切出
#  「声明符」，最后用声明符文法定位**字段名**下标 ⇒ 字段名与类型各自唯一确定，
#  不再依赖「名字在前」这种前提。类型由**去掉字段名后的声明原文**规范化得到
#  ⇒ 保留数组维度/函数指针参数表，且规范化幂等。
# ═════════════════════════════════════════════════════════════════════════════

#: C **类型说明**关键字/限定符（出现在声明符之前 ⇒ 属于类型说明区）。
TYPE_SPEC_KEYWORDS = frozenset({
    "void", "char", "short", "int", "long", "float", "double", "signed",
    "unsigned", "bool", "_Bool", "_Complex", "const", "volatile", "restrict",
    "__restrict", "inline", "_Noreturn", "_Atomic",
})

#: 指针的**限定符**（出现在 `*` 之后）。
PTR_QUALIFIERS = frozenset({"const", "volatile", "restrict", "__restrict"})

#: 标准库引入的类型名（`stdint.h`/`stddef.h`/`stdbool.h` ⇒ 不在仓内定义）。
STD_TYPE_NAMES = frozenset({
    "int8_t", "int16_t", "int32_t", "int64_t",
    "uint8_t", "uint16_t", "uint32_t", "uint64_t",
    "int_least8_t", "int_least16_t", "int_least32_t", "int_least64_t",
    "uint_least8_t", "uint_least16_t", "uint_least32_t", "uint_least64_t",
    "int_fast8_t", "int_fast16_t", "int_fast32_t", "int_fast64_t",
    "uint_fast8_t", "uint_fast16_t", "uint_fast32_t", "uint_fast64_t",
    "intptr_t", "uintptr_t", "size_t", "ssize_t", "ptrdiff_t",
    "wchar_t", "char16_t", "char32_t", "max_align_t",
})

#: 词法记号：标识符 / 数字 / 单字符记号。
_TOKEN_RE = re.compile(r"[A-Za-z_]\w*|\d+|\S")
_ID_RE = re.compile(r"^[A-Za-z_]\w*$")

#: 规范化时**不留空格**的标点（出现在这些记号**之前**）。
_NO_SPACE_BEFORE = frozenset("*,([):]")
#: 规范化时**不留空格**的标点（出现在这些记号**之后**）。
_NO_SPACE_AFTER = frozenset("*[(,:")


def tokenize(text: str) -> list[str]:
    """把一段 C 文本切成词法记号（空白已丢弃）。"""
    return _TOKEN_RE.findall(text)


def _is_id(tok: str) -> bool:
    return bool(_ID_RE.match(tok))


def normalize_type_tokens(toks: list[str]) -> str:
    """把类型记号序列规范化成**唯一**拼写（幂等）。

    规则：空白压成单空格；星号/括号/方括号/逗号/冒号**贴紧**（星号因此
    统一贴住类型名）；记号之间只保留必要的单空格（`const char` 之类）。
    """
    out: list[str] = []
    for i, t in enumerate(toks):
        if i:
            prev = toks[i - 1]
            if t in _NO_SPACE_BEFORE or prev in _NO_SPACE_AFTER:
                pass
            else:
                out.append(" ")
        out.append(t)
    return "".join(out)


def _match_bracket(toks: list[str], start: int, end: int,
                   open_ch: str, close_ch: str) -> int:
    """`toks[start]` 是 open_ch ⇒ 返回配对 close_ch 的下标（找不到 ⇒ -1）。"""
    depth = 0
    for i in range(start, end):
        t = toks[i]
        if t == open_ch:
            depth += 1
        elif t == close_ch:
            depth -= 1
            if depth == 0:
                return i
    return -1


def collect_type_names(texts: list[str]) -> set[str]:
    """收集**全部**公共头里的类型名（typedef 名 + struct/union/enum 标签）。

    用途：C 里 `Foo bar;` 里 `Foo` 是不是类型，靠 typedef 查表判定 ⇒ 名字表
    必须**跨头**收集（类型常定义在 A 头、用在 B 头）。
    """
    names = set(STD_TYPE_NAMES)
    for text in texts:
        for m in re.finditer(r"\b(?:struct|union|enum)\s+([A-Za-z_]\w*)\s*\{", text):
            names.add(m.group(1))
        for m in re.finditer(r"\btypedef\b", text):
            nm = _typedef_declared_name(text, m.end())
            if nm:
                names.add(nm)
    return names


def _typedef_declared_name(text: str, pos: int) -> str | None:
    """`typedef` 之后声明的那个名字（函数指针 typedef ⇒ `(*NAME)` 里的 NAME）。"""
    i, depth = pos, 0
    while i < len(text):
        c = text[i]
        if c in "{(":
            depth += 1
        elif c in "})":
            depth -= 1
        elif c == ";" and depth == 0:
            break
        i += 1
    else:
        return None
    span = text[pos:i]
    m = re.search(r"\(\s*\*\s*([A-Za-z_]\w*)\s*\)", span)
    if m:
        return m.group(1)
    last = None
    depth = 0
    for t in tokenize(span):
        if t in "([{":
            depth += 1
            continue
        if t in ")]}":
            depth -= 1
            continue
        if depth == 0 and _is_id(t):
            last = t
    return last


def _iter_aggregate_defs(text: str):
    """产出 `(kind, tag, typedef_name, body_text)`（kind ∈ {struct, union}）。

    只取**有体的**定义（`typedef struct X { ... } Y;`）；无体的前向声明
    （`typedef struct X X;`）不是聚合体定义 ⇒ 跳过（但其名字进类型名表）。
    """
    for m in re.finditer(r"\btypedef\s+(struct|union)\b", text):
        kind = m.group(1)
        i = m.end()
        while i < len(text) and text[i].isspace():
            i += 1
        tag = None
        if i < len(text) and (text[i].isalpha() or text[i] == "_"):
            j = i
            while j < len(text) and (text[j].isalnum() or text[j] == "_"):
                j += 1
            tag = text[i:j]
            i = j
            while i < len(text) and text[i].isspace():
                i += 1
        if i >= len(text) or text[i] != "{":
            continue
        depth, j = 0, i
        while j < len(text):
            if text[j] == "{":
                depth += 1
            elif text[j] == "}":
                depth -= 1
                if depth == 0:
                    break
            j += 1
        if j >= len(text):
            continue
        body = text[i + 1:j]
        k = j + 1
        while k < len(text) and text[k].isspace():
            k += 1
        tname = None
        if k < len(text) and (text[k].isalpha() or text[k] == "_"):
            m2 = k
            while m2 < len(text) and (text[m2].isalnum() or text[m2] == "_"):
                m2 += 1
            tname = text[k:m2]
        yield (kind, tag, tname, body)


def _split_decls(toks: list[str]) -> list[list[str]]:
    """按**顶层** `;` 把成员声明切开（`;` 本身不入结果）。"""
    out: list[list[str]] = []
    cur: list[str] = []
    depth = 0
    for t in toks:
        if t in "([{":
            depth += 1
        elif t in ")]}":
            depth -= 1
        if t == ";" and depth == 0:
            out.append(cur)
            cur = []
            continue
        cur.append(t)
    if cur:
        out.append(cur)
    return [d for d in out if d]


def _parse_specifiers(toks: list[str], start: int, end: int, type_names: set[str]):
    """解析**类型说明区** ⇒ 返回 `(spec_tokens, 声明符起点, 聚合体)`。

    类型说明区 = 关键字 / 已知类型名 / `struct|union|enum [tag] [{体}]`。
    遇到「未知标识符且其后不是标识符或 `*`」⇒ 它就是**声明符的名字**，说明区到此为止。
    """
    spec: list[str] = []
    agg = None
    i = start
    while i < end:
        t = toks[i]
        if t in ("struct", "union", "enum"):
            spec.append(t)
            i += 1
            if i < end and _is_id(toks[i]):
                spec.append(toks[i])
                i += 1
            if i < end and toks[i] == "{":
                j = _match_bracket(toks, i, end, "{", "}")
                if j < 0:
                    break
                if t == "enum":
                    # 枚举体的取值由 ENUM 记录负责 ⇒ **不**当作聚合体成员组
                    agg = None
                else:
                    agg = (t, toks[i + 1:j])
                i = j + 1
            continue
        if t in TYPE_SPEC_KEYWORDS:
            spec.append(t)
            i += 1
            continue
        if _is_id(t):
            if t in type_names:
                spec.append(t)
                i += 1
                continue
            nxt = toks[i + 1] if i + 1 < end else None
            if nxt is not None and (_is_id(nxt) or nxt == "*"):
                # 未知标识符但其后还有记号 ⇒ 它只能是类型名
                spec.append(t)
                i += 1
                continue
            break
        break
    return spec, i, agg


def _find_name_index(toks: list[str], start: int, end: int) -> int | None:
    """按 C 声明符文法定位**字段名**的下标（找不到 ⇒ None）。

    声明符文法：`*` 前缀 → 直接声明符（标识符 或 `(` 嵌套声明符 `)`）
    → 后缀（`[维度]` / `(形参)`）。
    """
    i = start
    while i < end and toks[i] == "*":
        i += 1
        while i < end and toks[i] in PTR_QUALIFIERS:
            i += 1
    if i >= end:
        return None
    if toks[i] == "(":
        j = _match_bracket(toks, i, end, "(", ")")
        if j < 0:
            return None
        return _find_name_index(toks, i + 1, j)
    if _is_id(toks[i]):
        return i
    return None


def _parse_body(body: list[str], type_names: set[str], group: str,
                out: list[tuple[str, str, str]]) -> None:
    """把一个聚合体体的成员声明解析成 `(组名, 字段名, 规范化类型)` 记录。"""
    for decl in _split_decls(body):
        # ① 位域：`类型 名字 : 宽度` ⇒ 宽度并入类型列
        bit = None
        depth = 0
        for idx, t in enumerate(decl):
            if t in "([{":
                depth += 1
            elif t in ")]}":
                depth -= 1
            elif t == ":" and depth == 0:
                bit = decl[idx + 1:]
                decl = decl[:idx]
                break
        # ② 顶层逗号 ⇒ 多个声明符（`int a, b;`）
        segs: list[tuple[int, int]] = []
        depth, start = 0, 0
        for idx, t in enumerate(decl):
            if t in "([{":
                depth += 1
            elif t in ")]}":
                depth -= 1
            elif t == "," and depth == 0:
                segs.append((start, idx))
                start = idx + 1
        segs.append((start, len(decl)))
        # ③ 类型说明区（整条声明共用）
        spec, spec_end, agg = _parse_specifiers(decl, 0, len(decl), type_names)
        anon = 0
        for (s, e) in segs:
            dstart = spec_end if s == 0 else s
            nidx = _find_name_index(decl, dstart, e)
            if nidx is None:
                if agg is None:
                    continue          # 既无名字又不是聚合体 ⇒ 解析不出，跳过
                anon += 1
                fname = "<anonymous-%s-%d>" % (agg[0], anon)
                dcl: list[str] = []
            else:
                fname = decl[nidx]
                dcl = decl[dstart:e]
            canon = list(spec) + list(dcl)
            if nidx is not None:
                canon.pop(len(spec) + (nidx - dstart))
            ttext = normalize_type_tokens(canon)
            if bit is not None:
                ttext += ":" + normalize_type_tokens(bit)
            out.append((group, fname, ttext))
            # ④ 嵌套聚合体成员 ⇒ 内层字段另立一组
            if agg is not None:
                gname = "%s.%s" % (group, fname)
                if agg[0] == "union":
                    gname = "union " + gname
                _parse_body(agg[1], type_names, gname, out)


def extract_structs(text: str, type_names: set[str] | None = None) -> list[str]:
    """抽取结构体/联合体字段 ⇒ `STRUCT\t<聚合体名>\t<字段名>\t<规范化类型>`。"""
    names = type_names if type_names is not None else set()
    out: list[str] = []
    for kind, tag, tname, body in _iter_aggregate_defs(text):
        group = tname or tag or "<anonymous>"
        if kind == "union":
            group = "union " + group
        recs: list[tuple[str, str, str]] = []
        _parse_body(tokenize(body), names, group, recs)
        for (g, fname, ttext) in recs:
            out.append(f"STRUCT\t{g}\t{fname}\t{ttext}")
    return out


# ── 函数声明抽取 ───────────────────────────────────────────────────────────
# 判据：抽出来的必须是**函数**（有形参列表的函数声明），不是**函数指针类型**。
#
# ⚠ **函数指针 typedef 必须排除**（A-051 F-07 同源缺陷，2026-10-21 修）：
#   形态是 `typedef <返回类型> (*<名字>)(<形参>);` —— 它定义的是一个
#   **类型**，编译后**不产生任何符号**（`nm` 确认）。
#   但旧正则 `^[A-Za-z_][A-Za-z0-9_ \*]*?\b(Xg[A-Za-z0-9_]+)\s*\(([^;]*?)\)\s*;`
#   会在**返回类型名**处命中（`XgStatus` / `XgDispatchResult` 都以 `Xg` 开头），
#   把函数指针 typedef 记成"导出函数"。
#   ⇒ 实测污染 **17 条** FUNC 记录（L3 Draw 3 条 / L5 Input 1 条 / L7 Widget 13 条），
#     其中 L5 Input 层的导出数被虚报为 **48**（真实值 **47**）。
#
# 排除方式（显式两条，任一命中即判为"类型"而非"函数"）：
#   ① 声明文本含 `typedef`；
#   ② 声明符形如 `(*名字)`（裸函数指针声明，即使没写 typedef）。
FUNC_DECL_RE = re.compile(
    r"^([A-Za-z_][A-Za-z0-9_ \*]*?)\b(Xg[A-Za-z0-9_]+)\s*\(([^;{]*?)\)\s*;",
    re.M | re.S)
FUNC_PTR_RE = re.compile(r"\(\s*\*\s*[A-Za-z_][A-Za-z0-9_]*\s*\)")


def is_function_pointer_type(decl: str) -> bool:
    """判断一条声明文本是不是**函数指针类型**（而不是函数）。"""
    if "typedef" in decl:
        return True
    return bool(FUNC_PTR_RE.search(decl))


def extract_funcs(text: str) -> list[str]:
    out = []
    # 只取 extern "C" 块内的声明（公共 ABI 面）；Cxx/ 目录另行跳过
    #
    # ⚠ **必须用配平扫描**（tools/cdecl.py）：旧的正则
    #   `extern\s+"C"\s*\{(.*?)\n\}` 会在块内**第一个结构体/枚举的闭合花括号**
    #   处截断 —— 那行就在行首（`} XgViewStats;`）⇒ 该结构体**之后**的所有
    #   函数声明全部丢失。本次实测：72 个公共头只提取到 54 条 FUNC 记录
    #   （控件层几乎为零）——ABI 门禁对"函数签名"这一类形同虚设。
    #   ghostapi.py 与 gen_stubs.py 早已改用配平扫描，abi.py 是最后一处漏网。
    for block in cdecl.extern_c_blocks(text):
        for fm in FUNC_DECL_RE.finditer(block):
            decl = " ".join(fm.group(0).split())
            if is_function_pointer_type(decl):
                continue  # 函数指针 typedef 是**类型**，无符号 ⇒ 不计为导出函数
            args = " ".join(fm.group(3).split())
            out.append(f"FUNC\t{fm.group(2)}\t{args}")
    return out


# ═════════════════════════════════════════════════════════════════════════════
#  条件编译防护（2026-10-24，W-A1）
#
#  缺口（A-068 ⑨ 登记）：公共头里的 `#if` 分支此前被**完全无视** ⇒
#  两个分支的字段被混进**同一条** STRUCT 记录 ⇒ 快照描述的布局**在任何单一
#  编译配置下都不存在** ⇒ 快照说谎 ⇒ G5 门禁全部失真（假漂移/假绿）。
#
#  ── 口径（选 (c)：条件内容一律不记 ＋ 逐处点名） ──────────────────────
#  · 快照只收「**所有编译配置下都成立**」的 ABI **交集**；
#  · 落在条件分支里的记录（宏/枚举/结构体/函数/**结构体字段**）**一律不进快照**
#    ⇒ 绝不出现"把两个分支的字段混成一条记录"，也绝不出现"只在某个配置下
#      存在"却被记成 ABI 的记录；
#  · 每处被排除的地方都**点名**（文件:行号 ＋ 条件表达式 ＋ 被跳过的记录）⇒ 不静默；
#  · 公共面出现**起 ABI 作用**的条件分支 ⇒ `--check` **判红**（冻结面不许有
#    配置相关的 ABI ⇒ 必须由负责人裁决，不能由门禁默默收下一份残缺快照）。
#
#  ⚠ **为什么不是 (b)「按分支分别记录」**：那要改**快照格式**（每条记录多一维
#    「分支条件」）⇒ **既有基线整份作废** ⇒ 须重拍基线 ⇒ 违反「既有基线不得
#    因格式变更而整份作废」。将来若真要支持配置相关 ABI，正确做法是**另立**
#    按配置分开的基线文件，而不是作废现有这一份。
#
#  ⚠ **为什么不是 (a)「只取第一分支」**：第一分支本身是**任意的**
#    （`#ifdef __cplusplus` 的第一分支在 C++ 下为真、在 C 下为假）⇒ 记下来的
#    仍是「某个配置下的 ABI」却**看不出是哪个配置** ⇒ 快照继续说谎；且第二
#    分支里的真实字段被**静默漏掉** ⇒ 违反「不许静默」。
# ═════════════════════════════════════════════════════════════════════════════

#: 条件指令行（行首允许空白）。
_COND_DIRECTIVE_RE = re.compile(
    r"^[ \t]*#[ \t]*(if|ifdef|ifndef|elif|else|endif)\b[ \t]*(.*)$")

#: `#include "..."`（引号形式；本仓的项目内头都用这个形式 ⇒ 相对 include 根）。
_INCLUDE_RE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*"([^"]+)"', re.M)

#: 条件分支体里的 **ABI 宏**（`XG_` 前缀 ⇒ 进快照的那种）。
_DEFINE_XG_RE = re.compile(r"^[ \t]*#[ \t]*define[ \t]+XG_[A-Za-z0-9_]+", re.M)

#: 注释 / 字符串 / 字符字面量（扫描副本用：逐字符换空格 ⇒ **偏移不变**）。
_MASK_TOKEN_RE = re.compile(
    r"/\*.*?\*/"
    r"|//[^\n]*"
    r"|\"(?:\\.|[^\"\\\n])*\""
    r"|'(?:\\.|[^'\\\n])*'",
    re.S)


def mask_for_scan(text: str) -> str:
    """把注释与字符串/字符字面量**逐字符**换成空格（**偏移与行号不变**）。

    ⚠ 为什么要保留偏移：条件扫描要在**原文**上定位（报行号、算要屏蔽的区间）；
      若像 `strip_comments` 那样**删除**注释，偏移会漂移 ⇒ 行号与屏蔽区间都
      会指错地方。
    ⚠ 为什么要屏蔽**字符串**：C 里 `"/*"` 这样的字面量会让朴素的注释扫描把
      后面整段当成注释 ⇒ 条件指令被**误判**为在注释里。
    """
    def _blank(m: "re.Match") -> str:
        return re.sub(r"[^\n]", " ", m.group(0))
    return _MASK_TOKEN_RE.sub(_blank, text)


class _CondBody:
    """条件组的一个**分支体**（= 要屏蔽的区间 ＋ 它的条件）。"""

    __slots__ = ("kind", "expr", "line", "start", "end")

    def __init__(self, kind: str, expr: str, line: int, start: int, end: int):
        self.kind = kind        # 'if' | 'ifdef' | 'ifndef' | 'elif' | 'else'
        self.expr = expr        # 条件表达式（'else' ⇒ ''）
        self.line = line        # 分支指令所在行（1 基）
        self.start = start      # 分支体在**原文**里的起始偏移
        self.end = end          # 分支体在**原文**里的结束偏移

    @property
    def cond(self) -> str:
        """条件表达式的人类可读形态（`#if …` / `#elif …` / `#else`）。"""
        if self.kind == "else":
            return "#else"
        return "#%s %s" % (self.kind, self.expr)


class _CondGroup:
    """一个条件编译组（`#if … #endif`），含各分支与嵌套子组。"""

    __slots__ = ("kind", "expr", "line", "branches", "children", "parent",
                 "gating", "span_start", "span_end")

    def __init__(self, kind: str, expr: str, line: int, span_start: int):
        self.kind = kind        # 'if' | 'ifdef' | 'ifndef'
        self.expr = expr
        self.line = line
        self.branches: list[_CondBody] = []
        self.children: list[_CondGroup] = []
        self.parent: "_CondGroup | None" = None
        self.gating = False     # 是否"起 ABI 作用"（⇒ 其内容不进快照）
        self.span_start = span_start   # `#if` 指令行的起始偏移
        self.span_end = span_start     # `#endif` 指令行的结束偏移

    @property
    def cond(self) -> str:
        """本组的条件表达式（`#if …` / `#ifdef X` / `#ifndef X`）。"""
        return "#%s %s" % (self.kind, self.expr)


def scan_conditionals(scan: str) -> list[_CondGroup]:
    """扫描条件编译结构 ⇒ **顶层**条件组列表（嵌套子组在 `children` 里）。

    ⚠ 输入必须是 `mask_for_scan` 的产物（注释已屏蔽）⇒ 注释里的 `#if`
      不会被误当成指令。
    """
    groups: list[_CondGroup] = []
    stack: list[_CondGroup] = []
    pos = 0
    lineno = 0
    for raw in scan.split("\n"):
        lineno += 1
        line_start = pos
        pos += len(raw) + 1
        m = _COND_DIRECTIVE_RE.match(raw)
        if not m:
            continue
        kind, rest = m.group(1), m.group(2).strip()
        line_end = line_start + len(raw)
        if kind in ("if", "ifdef", "ifndef"):
            g = _CondGroup(kind, rest, lineno, line_start)
            if stack:
                g.parent = stack[-1]
                stack[-1].children.append(g)
            else:
                groups.append(g)
            stack.append(g)
            # ⚠ 分支的 kind 取**组**的指令种类 ⇒ 点名时能写出 `#ifdef X`
            #   而不是含糊的 `#if X`（`#if`/`#ifdef`/`#ifndef` 的语义不同）。
            g.branches.append(_CondBody(kind, rest, lineno, line_end, line_end))
        elif kind in ("elif", "else"):
            if not stack:
                continue
            g = stack[-1]
            g.branches[-1].end = line_start
            g.branches.append(_CondBody(kind, rest if kind == "elif" else "",
                                        lineno, line_end, line_end))
        else:  # 'endif'
            if not stack:
                continue
            g = stack.pop()
            g.branches[-1].end = line_start
            g.span_end = line_end
    # 畸形输入（`#if` 无配对 `#endif`）⇒ 视作延伸到文件末尾（**保守方向**）
    while stack:
        g = stack.pop()
        g.branches[-1].end = len(scan)
        g.span_end = len(scan)
    return groups


def _walk_groups(groups: list[_CondGroup]):
    """深度优先产出全部组（含嵌套）。"""
    for g in groups:
        yield g
        for sub in _walk_groups(g.children):
            yield sub


def _is_guard(group: _CondGroup, scan: str) -> bool:
    """这个组是**头文件守卫**（`#ifndef X` ＋ 紧跟 `#define X`）吗？

    ⚠ 守卫**不是**配置相关的 ABI：它的作用是"这个头只被包含一次"⇒ 里面的
      声明在**所有**配置下都成立 ⇒ 不该被排除。
    ⚠ 只有 `#ifndef X`（或 `#if !defined(X)`）＋ `#define X` 才是守卫；
      `#ifdef X` ＋ `#define X` 是**特性开关**（= 配置相关）⇒ 不算守卫。
    """
    macro = None
    if group.kind == "ifndef":
        macro = group.expr.strip()
    elif group.kind == "if":
        m = re.fullmatch(
            r"!\s*defined\s*(?:\(\s*([A-Za-z_]\w*)\s*\)|([A-Za-z_]\w*))",
            group.expr.strip())
        if m:
            macro = m.group(1) or m.group(2)
    if not macro or not group.branches:
        return False
    body = scan[group.branches[0].start:group.branches[0].end]
    m = re.match(r"[\s]*#[ \t]*define[ \t]+([A-Za-z_]\w*)", body)
    return bool(m) and m.group(1) == macro


def _is_scope_wrapper(scan_body: str, orig_body: str) -> bool:
    """这个分支体只是**作用域包裹**（`extern "C" {` / `}`）吗？

    ⚠ `#ifdef __cplusplus extern "C" { #endif` 是**全仓通用**的 C 链接包裹：
      它加的是**链接属性**，不是"这些声明是否存在"⇒ 里面的声明在**所有**配置
      下都成立 ⇒ **不得**被当成条件字段排除掉。
    ⚠ 同理，只有括号与空白的分支体（`}`）也不承载任何声明。

    ⚠ **两套文本各司其职**：`scan_body`（注释/字符串已屏蔽）用来判"只有括号
      与空白"；`orig_body`（原文）用来认 `extern "C"` —— 扫描副本里**字符串
      已被换成空格**，在它上面找 `"C"` 永远找不到（2026-10-24 实测踩中）。
    """
    if re.search(r'extern\s+"C"', orig_body):
        return True
    return re.fullmatch(r"[\s{}]*", scan_body) is not None


def _project_includes(orig_body: str) -> list[str]:
    """分支体里被包含的**项目内**头（相对 include 根的路径）。

    ⚠ 必须用**原文**：扫描副本里字符串字面量已被换成空格 ⇒ 头路径会被抹掉。
    """
    out: list[str] = []
    for m in _INCLUDE_RE.finditer(orig_body):
        p = m.group(1).replace("\\", "/")
        if p.startswith("XGUI/") and os.path.isfile(os.path.join(INC, p)):
            out.append(p)
    return out


def _body_is_abi_gating(scan_body: str, orig_body: str) -> bool:
    """这个分支体里有**起 ABI 作用**的内容吗（声明 / ABI 宏 / 项目内 include）？"""
    if ";" in scan_body:
        return True
    if _DEFINE_XG_RE.search(scan_body):
        return True
    return bool(_project_includes(orig_body))


def _brace_delta(body_text: str) -> int:
    """分支体的**括号净差**（`{` 减 `}`）⇒ 非 0 ⇒ 不能整段屏蔽（会破坏配平）。"""
    return body_text.count("{") - body_text.count("}")


def _mark_gating(groups: list[_CondGroup], scan: str, text: str,
                 parent_gating: bool = False):
    """自顶向下标注哪些组"起 ABI 作用"（⇒ 其内容不进快照）。

    判定顺序（**先排除良性形态**，否则会误伤全仓 98 个头）：
      ① **头文件守卫**（`#ifndef X` ＋ `#define X`）⇒ 不起 ABI 作用；
      ② **作用域包裹**（`extern "C" {` / 纯括号）⇒ 不起 ABI 作用；
      ③ 分支体里有声明 / ABI 宏 / 项目内 include ⇒ **起 ABI 作用**。
    """
    for g in groups:
        if parent_gating:
            # 已经在起 ABI 作用的组内 ⇒ 其内容同样被排除（随外层一并）
            g.gating = True
        elif _is_guard(g, scan):
            g.gating = False
        elif any(_is_scope_wrapper(scan[b.start:b.end], text[b.start:b.end])
                 for b in g.branches):
            g.gating = False
        else:
            g.gating = any(_body_is_abi_gating(scan[b.start:b.end],
                                                text[b.start:b.end])
                           for b in g.branches)
        _mark_gating(g.children, scan, text, g.gating)


def _blank_ranges(text: str, ranges: list[tuple[int, int]]) -> str:
    """把给定区间**逐字符**换成空格（保留换行 ⇒ 偏移与行号不变）。"""
    if not ranges:
        return text
    chars = list(text)
    for (s, e) in ranges:
        for k in range(max(0, s), min(e, len(chars))):
            if chars[k] != "\n":
                chars[k] = " "
    return "".join(chars)


def _extract_all(text: str, type_names: set[str]) -> list[str]:
    """一个文本里的全部 ABI 记录（宏/枚举/结构体/函数）。"""
    clean = strip_comments(text)
    return (extract_macros(clean) + extract_enums(clean)
            + extract_structs(clean, type_names) + extract_funcs(clean))


def _display_record(item: str) -> str:
    """把一条记录变成人类可读的一行（点名用）。"""
    parts = item.split("\t")
    kind = parts[0]
    if kind in ("STRUCT", "ENUM") and len(parts) >= 3:
        return "%s %s.%s" % (kind, parts[1], parts[2])
    if kind in ("MACRO", "FUNC") and len(parts) >= 2:
        return "%s %s" % (kind, parts[1])
    return item.replace("\t", " ")


def collect_snapshot() -> tuple[list[str], list[dict]]:
    """扫描公共头 ⇒ (快照记录, 条件编译发现清单)。

    ⚠ **两遍**：第一遍收齐**全部**公共头的类型名（类型常定义在 A 头、用在
      B 头 ⇒ 名字表必须跨头），第二遍才抽取字段。
    ⚠ **条件编译**：起 ABI 作用的条件分支，其内容**不进快照**（见本节口径）。
    """
    texts: dict[str, str] = {}
    for path in public_headers():
        rel = os.path.relpath(path, INC).replace("\\", "/")
        if rel.startswith("XGUI/Cxx/"):
            # C++ 封装层**不在**冻结面内（它可以自由演进）
            continue
        with open(path, encoding="utf-8") as f:
            texts[rel] = f.read()
    type_names = collect_type_names([strip_comments(t) for t in texts.values()])

    # ── 第一遍：条件编译普查（找出要屏蔽的组 ＋ 条件包含的头） ────────────
    plans: dict[str, dict] = {}
    cond_included: dict[str, str] = {}   # 被条件包含的头 ⇒ 其 ABI 依赖配置
    uncond_included: set[str] = set()    # 被**无条件**包含的头 ⇒ 其 ABI 总是成立
    for rel in sorted(texts):
        text = texts[rel]
        scan = mask_for_scan(text)
        groups = scan_conditionals(scan)
        _mark_gating(groups, scan, text)
        masked_groups: list[_CondGroup] = []
        nested_groups: list[_CondGroup] = []
        unsafe_groups: list[_CondGroup] = []
        gating_spans: list[tuple[int, int]] = []
        for g in _walk_groups(groups):
            if not g.gating:
                continue
            gating_spans.append((g.span_start, g.span_end))
            parent_gating = g.parent is not None and g.parent.gating
            if parent_gating:
                nested_groups.append(g)
                continue
            # ⚠ **括号净差 ≠ 0 ⇒ 不能整段屏蔽**（屏蔽后外层括号会失配 ⇒
            #   抽取器会把别的结构体吃进来）⇒ 此时**不屏蔽**、改为**响亮报红**：
            #   宁可让快照暂时不完整，也不能悄悄放行一条"混出来的"记录。
            if _brace_delta(scan[g.span_start:g.span_end]) != 0:
                unsafe_groups.append(g)
                continue
            masked_groups.append(g)
        # 项目内头的**包含方式**：无条件包含 ⇒ 其 ABI 在所有配置下都成立；
        # 条件包含 ⇒ 其 ABI 依赖配置 ⇒ 记录**整体**不可信。
        # ⚠ 这里判的是「该 include **所在处**是否落在起 ABI 作用的条件组内」——
        #   头文件守卫与 `extern "C"` 包裹都**不是**起 ABI 作用的组 ⇒ 它们的
        #   include 算**无条件**。
        for m in _INCLUDE_RE.finditer(text):
            p = m.group(1).replace("\\", "/")
            if not (p.startswith("XGUI/") and os.path.isfile(os.path.join(INC, p))):
                continue
            off = m.start()
            inside = any(s <= off < e for (s, e) in gating_spans)
            if inside:
                cond_included.setdefault(
                    p, "%s:%d" % (rel, text.count("\n", 0, off) + 1))
            else:
                uncond_included.add(p)
        plans[rel] = {"scan": scan, "masked": masked_groups,
                      "nested": nested_groups, "unsafe": unsafe_groups}
    # ⚠ **被无条件包含过的头 ⇒ 其 ABI 总是成立** ⇒ 不得因为别处有一次条件
    #   包含就把它的记录整体剔掉（那会误伤绝大多数头）。
    #   ⚠ 这是**一层近似**：若"无条件包含者"自己又被条件包含，仍有漏判可能
    #   （要完全正确得做传递闭包）⇒ 故此处取**保守**方向（多留、少剔）。
    cond_only = {h: site for (h, site) in cond_included.items()
                 if h not in uncond_included}

    # ── 第二遍：抽取（条件分支已屏蔽） ─────────────────────────────────────
    lines: list[str] = []
    findings: list[dict] = []
    for rel in sorted(texts):
        text = texts[rel]
        plan = plans[rel]
        masked_groups = plan["masked"]
        masked_all = _blank_ranges(text, [(g.span_start, g.span_end)
                                           for g in masked_groups])
        base = set(_extract_all(masked_all, type_names))
        # 逐处点名：**每个被屏蔽的条件分支** ⇒ 哪些记录因此**没有**进快照
        for g in masked_groups:
            for b in g.branches:
                # 变体文本：只留下**这一个分支体**，其余全部屏蔽（别的组 ＋
                # 本组的其它分支 ＋ 本组的 `#if`/`#else`/`#endif` 指令行）⇒
                # 抽到的就是该分支自己的记录 ⇒ 点名精确到分支。
                keep = [(g.span_start, b.start), (b.end, g.span_end)]
                spans = [(x.span_start, x.span_end)
                         for x in masked_groups if x is not g]
                recs = _extract_all(_blank_ranges(text, spans + keep), type_names)
                removed = [r for r in recs if r not in base]
                findings.append({
                    "kind": "cond-body", "rel": rel, "line": b.line,
                    "cond": b.cond, "nested": False,
                    "records": [_display_record(r) for r in removed],
                })
        for g in plan["nested"]:
            for b in g.branches:
                findings.append({
                    "kind": "cond-body", "rel": rel, "line": b.line,
                    "cond": b.cond, "nested": True, "records": [],
                })
        for g in plan["unsafe"]:
            findings.append({
                "kind": "cond-unsafe", "rel": rel, "line": g.line,
                "cond": g.cond, "nested": False, "records": [],
            })
        if rel in cond_only:
            findings.append({
                "kind": "cond-include", "rel": rel, "line": 0,
                "cond": "#include", "nested": False, "records": [],
                "target": rel, "site": cond_only[rel],
            })
            continue          # 条件包含 ⇒ 该头的记录**整体**不可信 ⇒ 不进快照
        clean = strip_comments(masked_all)
        for item in (extract_macros(clean) + extract_enums(clean)
                     + extract_structs(clean, type_names) + extract_funcs(clean)):
            lines.append(f"{rel}\t{item}")
    return sorted(lines), findings


def build_snapshot() -> list[str]:
    """扫描公共头 ⇒ 快照记录（每行 `<相对路径>\t<种类>\t<字段…>`）。

    ⚠ 只返回记录行（`tools/stalenum.py` 按这个口径计数）⇒ 条件编译的
      **发现清单**走 `collect_snapshot()`。
    """
    lines, _findings = collect_snapshot()
    return lines


def format_findings(findings: list[dict]) -> list[str]:
    """把条件编译的发现清单排版成**可点名**的报告行。"""
    out: list[str] = []
    out.append("[abi] FAIL: 公共面存在**配置相关的条件编译**（%d 处）——"
               % len(findings))
    out.append("[abi]        快照只收「**所有编译配置下都成立**」的 ABI 交集；"
               "条件内容一律不进快照。")
    out.append("[abi]        冻结面里的配置相关 ABI 必须由负责人裁决"
               "（不得由门禁默默收下一份残缺快照）。")
    for f in findings:
        if f.get("kind") == "cond-include":
            out.append("[abi]   %s：被**条件包含**（引入点 %s 的「%s」）"
                       "⇒ 该头的 ABI 依赖配置 ⇒ 其记录整体不进快照"
                       % (f["target"], f["site"], f["cond"]))
            continue
        if f.get("kind") == "cond-unsafe":
            out.append("[abi]   %s:%d  条件「%s」⇒ **无法安全排除**"
                       "（该条件组跨越了作用域边界，整段屏蔽会破坏括号配平）"
                       "⇒ 其内的记录**仍在快照里** ⇒ 快照不完整 ⇒ 判红"
                       % (f["rel"], f["line"], f["cond"]))
            continue
        head = "[abi]   %s:%d  条件「%s」" % (f["rel"], f["line"], f["cond"])
        if f.get("nested"):
            out.append(head + "（嵌套在起 ABI 作用的组内 ⇒ 内容已随外层一并排除"
                       " ⇒ 记录见外层）")
            continue
        recs = f["records"]
        out.append(head + " ⇒ 跳过 %d 条记录" % len(recs))
        for r in recs:
            out.append("[abi]        · %s" % r)
    return out


def baseline_path() -> str:
    major, minor, _patch = read_version()
    return os.path.join(ABI_DIR, f"XGUI_{major}.{minor}.0-abi.txt")


def write_snapshot(lines: list[str]) -> None:
    os.makedirs(ABI_DIR, exist_ok=True)
    path = baseline_path()
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))
        f.write("\n")
    print(f"[abi] snapshot written: {path} ({len(lines)} entries)")


def check_baseline_uniqueness() -> list[str]:
    """docs/ABI/ 下**必须只有一套基线**（口径：同版本名只对应一套 ABI）。

    为什么要这条门禁：ABI 基线是**按版本名**命名的 ⇒ 升 minor 后拍新基线，
    旧基线若**留在仓里**，就会出现两套基线并存 ⇒
    ① 读基线的人（人 or 工具）可能读到**旧的那套** ⇒ 对账结果取决于读了谁；
    ② 旧基线会**长期存在**，让"已升版本"这件事看起来像是没做完。
    ⇒ AGENTS.md §3.1 要求「旧基线文件**不留**」，本函数把它变成**机器可判**的。
    """
    problems: list[str] = []
    if not os.path.isdir(ABI_DIR):
        return problems
    files = sorted(f for f in os.listdir(ABI_DIR) if f.endswith("-abi.txt"))
    want = os.path.basename(baseline_path())
    for f in files:
        if f != want:
            problems.append(f"docs/ABI/{f}：与当前版本推导出的基线名「{want}」不符"
                            f"（同版本名只对应一套 ABI ⇒ 旧基线必须删除）")
    if len(files) > 1:
        problems.append(f"docs/ABI/ 下有 {len(files)} 套基线（{', '.join(files)}）⇒ 只允许一套")
    return problems


def check_snapshot(lines: list[str], findings: list[dict] | None = None) -> int:
    path = baseline_path()
    if not os.path.exists(path):
        print(f"[abi] FAIL: baseline not found: {path}", file=sys.stderr)
        print("[abi] hint: run `python3 tools/abi.py --snapshot` once to create it",
              file=sys.stderr)
        return 1
    with open(path, encoding="utf-8") as f:
        old = [ln.rstrip("\n") for ln in f if ln.strip()]
    new = [ln for ln in lines]

    old_set, new_set = set(old), set(new)
    added = sorted(new_set - old_set)
    removed = sorted(old_set - new_set)

    rc = 0
    # ⚠ **条件编译的发现先报**（它比漂移更根本：漂移是"变了"，条件编译是
    #   "快照说的 ABI 压根不是任何一个配置的 ABI"）⇒ 逐处点名，不静默。
    if findings:
        for ln in format_findings(findings):
            print(ln, file=sys.stderr)
        rc = 1

    if added or removed:
        print(f"[abi] FAIL: ABI drift detected "
              f"(+{len(added)} / -{len(removed)}) against {os.path.basename(path)}",
              file=sys.stderr)
        for ln in removed:
            print(f"  - {ln}", file=sys.stderr)
        for ln in added:
            print(f"  + {ln}", file=sys.stderr)
        print("[abi] 破坏性 ABI 变更须走 api-review 标签并同步提升 minor 版本。",
              file=sys.stderr)
        rc = 1
    else:
        uniq = check_baseline_uniqueness()
        if uniq:
            for msg in uniq:
                print(f"[abi] FAIL: {msg}", file=sys.stderr)
            rc = 1

    if rc == 0:
        print(f"[abi] OK: no ABI drift ({len(new)} entries)")
    return rc


# ═════════════════════════════════════════════════════════════════════════════
#  「纯追加」判据：历史基线 ⇒ 当前公共面的**逐条集合差**（2026-10-25，W-GATE）
#
#  为什么必须单独一个判据（而不是给 `--check` 加一条）：
#    `--check` 的比较对象是「**当前公共面** vs **当前基线文件**」⇒ 两者**同源**
#    （基线就是从公共面拍出来的）⇒ 它只能证明"快照与源码一致"，**证不了**
#    "历史没被破坏" ⇒ 删一条既有枚举再重拍快照 ⇒ 照样 rc=0。
#    ⇒ 必须引入**第三个**比较对象：**上一版本的历史快照**（`docs/ABI/history/`）。
#
#  ★ **判定只看逐条集合差，不看条数**：
#    「删 1 行旧条目 + 加 24 行新条目」的总条数照样净增 ⇒ 行数相减**不是证据**
#    ⇒ 本判据把每条记录拆成 **键（身份）＋ 载荷（值）**：
#      · 键在基线、当前没有            ⇒ **删除** ⇒ 判红（点名）。
#      · 键在两侧都在、载荷不同        ⇒ **改写** ⇒ 判红（点名，旧值⇒新值）。
#      · 键只在当前有                  ⇒ **新增** ⇒ 合法（计数并列出）。
#
#  ★ **为什么比对对象是「当前公共面（实扫）」而不是「当前基线文件」**：
#    若公共面删了一条、又把基线**重拍**了一遍 ⇒ 基线文件也跟着少一条 ⇒
#    比基线文件**看不出**任何异常 ⇒ 只有拿**历史快照**对**实扫的公共面**才能看见。
#
#  ★ **为什么只取「最近的一个」历史版本**（而不是全部历史）：
#    快照的**记录形状**随抽取器演进过（结构体字段抽取在 0.10.0 前后重写过）
#    ⇒ 与更老的快照逐条比对会产生**成千上万条假的"删除"** ⇒ 假红。
#    ⇒ 只取**版本号小于当前版本的最大者**（＝上一版本）⇒ 形状必然同代。
#    （更老的快照仍留在 `docs/ABI/history/` 里作**只读历史**，但不作判据基线。）
# ═════════════════════════════════════════════════════════════════════════════

#: 历史快照目录（**只读历史**：只放旧版本的快照，不放当前版本的基线）。
HISTORY_DIR = os.path.join(ABI_DIR, "history")

#: 判据的三个退出码（与门禁的三态纪律一致）。
RC_GREEN = 0
RC_RED = 1
RC_SKIP = 77
RC_USAGE = 2

#: 基线文件名形如 `XGUI_0.14.0-abi.txt` ⇒ 版本号从**文件名**解析。
_HISTORY_NAME_RE = re.compile(r"^XGUI_(\d+)\.(\d+)\.(\d+)-abi\.txt$")


def parse_history_name(name: str) -> tuple[int, int, int] | None:
    """从历史快照文件名解析版本号（不是历史快照 ⇒ None）。"""
    m = _HISTORY_NAME_RE.match(name)
    if not m:
        return None
    return (int(m.group(1)), int(m.group(2)), int(m.group(3)))


def history_snapshots() -> list[tuple[tuple[int, int, int], str]]:
    """列出 `docs/ABI/history/` 下的历史快照（按版本号升序）。"""
    out: list[tuple[tuple[int, int, int], str]] = []
    if not os.path.isdir(HISTORY_DIR):
        return out
    for fn in sorted(os.listdir(HISTORY_DIR)):
        ver = parse_history_name(fn)
        if ver is None:
            continue
        out.append((ver, os.path.join(HISTORY_DIR, fn)))
    out.sort(key=lambda item: item[0])
    return out


def select_history_baseline(current: tuple[int, int, int]
                            ) -> tuple[str | None, tuple[int, int, int] | None]:
    """挑「**上一版本**」的历史快照作基线 ⇒ (路径, 版本号)。

    ★ 只取**版本号严格小于当前版本**的最大者 ⇒ 形状必然同代（见上文口径）。
    ⚠ 当前版本的快照**不得**出现在历史目录里（同版本名只对应一套 ABI）⇒
      那属于"两套基线并存"⇒ 由 `check_history_layout()` 判红。
    """
    best: tuple[tuple[int, int, int], str] | None = None
    for ver, path in history_snapshots():
        if ver < current and (best is None or ver > best[0]):
            best = (ver, path)
    if best is None:
        return None, None
    return best[1], best[0]


def check_history_layout(current: tuple[int, int, int]) -> list[str]:
    """`docs/ABI/history/` 的布局判据（返回问题清单，空清单＝合规）。

    ① 当前版本的快照**不得**出现在历史目录里（同版本名只对应一套 ABI）；
    ② 文件名**必须**是 `XGUI_<版本>-abi.txt` 形态（不许混装别的快照）。

    ⚠ **"缺指纹旁证"不在这里判红**：它由 `digest_state()` 处理 ⇒ 退 **77**
      （判不了：基线完整性与"历史对照面"都不可信 ⇒ 既不是绿、也不是红）。
      ⇒ 布局判据只管**结构性**违规（⇒ 红），不管**证据缺失**（⇒ 77）。
    """
    problems: list[str] = []
    if not os.path.isdir(HISTORY_DIR):
        return problems
    for fn in sorted(os.listdir(HISTORY_DIR)):
        if not fn.endswith("-abi.txt"):
            continue
        ver = parse_history_name(fn)
        if ver is None:
            problems.append(f"docs/ABI/history/{fn}：文件名不是 `XGUI_<版本>-abi.txt` 形态")
            continue
        if ver == current:
            problems.append(
                f"docs/ABI/history/{fn}：**当前版本**的快照出现在历史目录里"
                f" ⇒ 同版本名出现两套 ABI（当前基线只许在 docs/ABI/ 下）")
    return problems


def sha256_of_file(path: str) -> str:
    """文件的 sha256（十六进制）——历史基线的指纹。"""
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def digest_state(path: str) -> tuple[str, str]:
    """历史基线的指纹状态 ⇒ (状态, 说明)；状态 ∈ {ok, missing, mismatch}。"""
    side = path + ".sha256"
    if not os.path.isfile(side):
        return "missing", f"缺指纹旁证 {os.path.basename(side)}"
    try:
        with open(side, encoding="utf-8") as f:
            recorded = f.read().split()[0].strip().lower()
    except (OSError, IndexError) as exc:
        return "mismatch", f"指纹旁证读不出来：{exc}"
    try:
        actual = sha256_of_file(path)
    except OSError as exc:
        return "mismatch", f"基线读不出来：{exc}"
    if recorded != actual:
        return "mismatch", f"期望 sha256={recorded} 实测 sha256={actual}"
    return "ok", f"sha256={actual}"


def split_record(line: str) -> tuple[tuple, str]:
    """把一条快照记录切成 **（键, 载荷）**。

    ⚠ **键＝身份，载荷＝值** ⇒ 这是"改写"与"新增"能被区分开的前提：
      · MACRO   键=(头路径, MACRO, 宏名)          载荷=宏体
      · ENUM    键=(头路径, ENUM, 枚举名, 成员名)   载荷=枚举值
      · STRUCT  键=(头路径, STRUCT, 聚合体名, 字段名) 载荷=规范化字段类型
      · FUNC    键=(头路径, FUNC, 函数名)          载荷=形参表
    ⚠ 形态**不认识**时 ⇒ 整行当键、载荷恒空 ⇒ 任何变化都算"改写"（保守方向）。
    """
    parts = line.split("\t")
    if len(parts) >= 2:
        rel, kind = parts[0], parts[1]
        if kind == "MACRO" and len(parts) >= 4:
            return (rel, kind, parts[2]), "\t".join(parts[3:])
        if kind == "ENUM" and len(parts) >= 5:
            return (rel, kind, parts[2], parts[3]), "\t".join(parts[4:])
        if kind == "STRUCT" and len(parts) >= 5:
            return (rel, kind, parts[2], parts[3]), "\t".join(parts[4:])
        if kind == "FUNC" and len(parts) >= 4:
            return (rel, kind, parts[2]), "\t".join(parts[3:])
    return (line,), ""


def compare_append_only(base_lines: list[str], cur_lines: list[str]
                        ) -> dict[str, list]:
    """逐条集合差 ⇒ {"removed": [...], "rewritten": [...], "added": [...]}。

    ⚠ **不看条数**：删 1 条 + 加 24 条 ⇒ 条数净增，但 `removed` 仍是 1 ⇒ 判红。
    """
    def _index(lines: list[str]) -> dict[tuple, tuple[str, str]]:
        out: dict[tuple, tuple[str, str]] = {}
        for ln in lines:
            key, val = split_record(ln)
            if key not in out:          # 同键多行 ⇒ 取第一行（其余忽略）
                out[key] = (val, ln)
        return out

    base = _index(base_lines)
    cur = _index(cur_lines)
    removed: list[tuple[tuple, str]] = []
    rewritten: list[tuple[tuple, str, str]] = []
    added: list[tuple[tuple, str]] = []
    for key, (bval, bline) in base.items():
        if key not in cur:
            removed.append((key, bline))
        else:
            cval, _cline = cur[key]
            if cval != bval:
                rewritten.append((key, bline, cur[key][1]))
    for key, (_cval, cline) in cur.items():
        if key not in base:
            added.append((key, cline))
    removed.sort(key=lambda item: item[1])
    rewritten.sort(key=lambda item: item[1])
    added.sort(key=lambda item: item[1])
    return {"removed": removed, "rewritten": rewritten, "added": added}


def check_append_only(baseline: str | None = None) -> int:
    """「纯追加」判据本体 ⇒ 0=绿 / 1=红（逐条点名）/ 77=判不了。

    ⚠ **判不了（77）的三种情形**（都不是绿）：
      ① 找不到历史基线（`docs/ABI/history/` 下没有更小版本的历史快照）；
      ② 历史基线**缺指纹旁证** ⇒ 基线被改动时无从发现 ⇒ 判不了；
      ③ 当前公共面**存在配置相关的条件编译** ⇒ 实扫取不到完整 ABI
        ⇒ 集合差会出现**假的"删除"** ⇒ 判不了（不是红）。
    """
    current = read_version()
    layout = check_history_layout(current)
    if layout:
        print("[abi-append] FAIL: docs/ABI/history/ 布局不合规：", file=sys.stderr)
        for msg in layout:
            print("[abi-append]   %s" % msg, file=sys.stderr)
        return RC_RED

    if baseline is None:
        baseline, _ver = select_history_baseline(current)
    if baseline is None:
        print("[abi-append] SKIP: 判不了 —— 没有历史基线"
              "（docs/ABI/history/ 下没有版本号小于当前版本 %d.%d.%d 的快照）"
              "⇒ 无历史对照面 ⇒ **证不了**纯追加（不是绿）"
              % current, file=sys.stderr)
        return RC_SKIP
    if not os.path.isfile(baseline):
        print("[abi-append] SKIP: 判不了 —— 历史基线不存在：%s" % baseline,
              file=sys.stderr)
        return RC_SKIP

    state, detail = digest_state(baseline)
    if state == "missing":
        print("[abi-append] SKIP: 判不了 —— 历史基线**缺指纹旁证**（%s）"
              " ⇒ 基线被改动时无人能喊 ⇒ 纯追加判据的证据链不完整（不是绿）"
              % detail, file=sys.stderr)
        return RC_SKIP
    if state == "mismatch":
        print("[abi-append] FAIL: 历史基线**指纹不符**（%s）"
              " ⇒ 纯追加判据的基线不可信（有人动过历史基线？）"
              % os.path.basename(baseline), file=sys.stderr)
        print("[abi-append]   %s" % detail, file=sys.stderr)
        return RC_RED

    cur_lines, findings = collect_snapshot()
    if findings:
        print("[abi-append] SKIP: 判不了 —— 当前公共面存在**配置相关的条件编译**"
              " ⇒ 实扫取不到完整 ABI ⇒ 集合差会出现假的\"删除\"（不是红）",
              file=sys.stderr)
        for ln in format_findings(findings):
            print(ln, file=sys.stderr)
        return RC_SKIP

    with open(baseline, encoding="utf-8") as f:
        base_lines = [ln.rstrip("\n") for ln in f if ln.strip()]

    diff = compare_append_only(base_lines, cur_lines)
    removed = diff["removed"]
    rewritten = diff["rewritten"]
    added = diff["added"]

    print("[abi-append] 基线：%s（上一版本历史快照）" % baseline)
    print("[abi-append] 当前：include/XGUI 实扫（%d 条）" % len(cur_lines))
    print("[abi-append] 逐条集合差：仅在基线中 %d 条 / 仅在当前中 %d 条"
          "（★ 行数相减不算证据 ⇒ 判定只看逐条集合差）"
          % (len(removed) + len(rewritten), len(added)))

    if removed or rewritten:
        print("[abi-append] FAIL: 纯追加判据**不成立**"
              "（既有 ABI 被破坏：删除 %d 条 / 改写 %d 条）"
              % (len(removed), len(rewritten)), file=sys.stderr)
        if removed:
            print("[abi-append]   删除 %d 条（既有条目在当前公共面中消失）："
                  % len(removed), file=sys.stderr)
            for _key, line in removed:
                print("[abi-append]     - %s" % line, file=sys.stderr)
        if rewritten:
            print("[abi-append]   改写 %d 条（既有条目的**值**被改 ⇒ 不是新增，"
                  "是破坏）：" % len(rewritten), file=sys.stderr)
            for _key, bline, cline in rewritten:
                print("[abi-append]     ! %s" % bline, file=sys.stderr)
                print("[abi-append]       ⇒ %s" % cline, file=sys.stderr)
        if added:
            print("[abi-append]   新增 %d 条（合法追加）" % len(added),
                  file=sys.stderr)
            for _key, line in added:
                print("[abi-append]     + %s" % line, file=sys.stderr)
        print("[abi-append] 破坏性 ABI 变更须走 api-review 标签并同步提升 minor 版本。",
              file=sys.stderr)
        return RC_RED

    print("[abi-append]   新增 %d 条（合法追加）" % len(added))
    print("[abi-append] OK: 纯追加成立（既有 ABI 一条未动；新增 %d 条）"
          % len(added))
    return RC_GREEN


def record_history_digest() -> int:
    """给「上一版本」历史快照记录指纹旁证（`<基线>.sha256`）——**会写文件**。

    ⚠ **只在负责人把旧基线挪进 `docs/ABI/history/` 之后跑一次**：
      指纹是"历史基线自此之后不可被静默改动"的旁证。
    ⚠ **已有旁证且不匹配 ⇒ 拒绝覆盖**（判红）：那说明历史基线被动过 ⇒ 须人工裁决。
    """
    current = read_version()
    baseline, ver = select_history_baseline(current)
    if baseline is None:
        print("[abi-append] FAIL: 没有历史基线可记录指纹"
              "（docs/ABI/history/ 下没有版本号小于当前版本 %d.%d.%d 的快照）"
              % current, file=sys.stderr)
        return RC_RED
    state, detail = digest_state(baseline)
    if state == "mismatch":
        print("[abi-append] FAIL: 历史基线指纹与旁证不符 ⇒ 拒绝覆盖"
              "（%s）" % detail, file=sys.stderr)
        return RC_RED
    side = baseline + ".sha256"
    if state == "ok":
        print("[abi-append] OK: 指纹旁证已存在且一致（%s）" % os.path.basename(side))
        return RC_GREEN
    digest = sha256_of_file(baseline)
    with open(side, "w", encoding="utf-8", newline="\n") as f:
        f.write("%s  %s\n" % (digest, os.path.basename(baseline)))
    print("[abi-append] 指纹已记录：%s（基线版本 %d.%d.%d）"
          % (side, ver[0], ver[1], ver[2]))
    return RC_GREEN


def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI ABI snapshot gate (G5)")
    ap.add_argument("--snapshot", action="store_true", help="write baseline")
    ap.add_argument("--check", action="store_true", help="compare against baseline")
    ap.add_argument("--check-append-only", action="store_true",
                    help="纯追加判据：历史快照 ⇒ 当前公共面的逐条集合差")
    ap.add_argument("--history-baseline", default=None,
                    help="覆盖历史基线路径（自检用；默认取最近的历史版本）")
    ap.add_argument("--record-history-digest", action="store_true",
                    help="给上一版本历史快照记录指纹旁证（写文件）")
    args = ap.parse_args()

    if args.record_history_digest:
        return record_history_digest()
    if args.check_append_only:
        return check_append_only(args.history_baseline)
    if args.snapshot and args.check:
        print("[abi] 用法错：--snapshot 与 --check 互斥", file=sys.stderr)
        return RC_USAGE

    lines, findings = collect_snapshot()
    if args.snapshot:
        # ⚠ **公共面有条件编译 ⇒ 拒绝拍快照**：此时拍出来的快照只能是"所有
        #   配置都成立的那部分"，而条件里的 ABI 会**静默消失** ⇒ 快照说谎。
        #   ⇒ 必须先由负责人裁决，再拍基线。
        if findings:
            for ln in format_findings(findings):
                print(ln, file=sys.stderr)
            print("[abi] FAIL: 公共面有条件编译 ⇒ 拒绝拍快照"
                  "（先裁决，再拍基线）。", file=sys.stderr)
            return 1
        write_snapshot(lines)
        return 0
    if args.check:
        return check_snapshot(lines, findings)
    ap.print_help()
    return RC_USAGE


if __name__ == "__main__":
    sys.exit(main())
