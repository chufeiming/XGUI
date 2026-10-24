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
#  用法：
#      python3 tools/abi.py --snapshot     # 生成基线（入库）
#      python3 tools/abi.py --check        # 与基线比对（门禁）
# =============================================================================
"""XGUI ABI 快照门禁。"""

from __future__ import annotations

import argparse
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


def build_snapshot() -> list[str]:
    """扫描公共头 ⇒ 快照记录（每行 `<相对路径>\t<种类>\t<字段…>`）。

    ⚠ **两遍**：第一遍收齐**全部**公共头的类型名（类型常定义在 A 头、用在
      B 头 ⇒ 名字表必须跨头），第二遍才抽取字段。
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
    lines: list[str] = []
    for rel in sorted(texts):
        clean = strip_comments(texts[rel])
        for item in (extract_macros(clean) + extract_enums(clean)
                     + extract_structs(clean, type_names) + extract_funcs(clean)):
            lines.append(f"{rel}\t{item}")
    return sorted(lines)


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


def check_snapshot(lines: list[str]) -> int:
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
        return 1

    uniq = check_baseline_uniqueness()
    if uniq:
        for msg in uniq:
            print(f"[abi] FAIL: {msg}", file=sys.stderr)
        return 1

    print(f"[abi] OK: no ABI drift ({len(new)} entries)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI ABI snapshot gate (G5)")
    ap.add_argument("--snapshot", action="store_true", help="write baseline")
    ap.add_argument("--check", action="store_true", help="compare against baseline")
    args = ap.parse_args()

    lines = build_snapshot()
    if args.snapshot:
        write_snapshot(lines)
        return 0
    if args.check:
        return check_snapshot(lines)
    ap.print_help()
    return 2


if __name__ == "__main__":
    sys.exit(main())
