#!/usr/bin/env python3
# =============================================================================
#  XGUI — 签名对账共享库（G-1 / G-4 / G-5 共用）
#
#  存在的理由：G-1（头声明 vs 实现定义）、G-4（跨层同名）、G-5（真实现 vs 桩）
#  三条门禁都要做同一件事——**把公共头与 src/ 里的 C 声明/定义解析成
#  可比较的结构化形式**。各写一套解析 ⇒ 三个门禁各说各话（这正是
#  A-033「extern "C" 块用正则收尾」的教训：口径不统一 ⇒ 结论不统一）。
#
#  本模块提供：
#    · strip_comments_keep_lines()  ���注释但**保留行数**（行号可追溯）
#    · typedef_map()                收集 typedef → 底层类型的映射
#    · parse_params()               形参表 → [(类型, 形参名)]（切分顶层逗号）
#    · normalize_type()             类型串归一（见下方归一规则 R1–R7）
#    · header_decls()               公共头的函数**声明**
#    · src_defs()                   src/ 的函数**定义**（含函数体）
#
#  ── 归一规则（显式实现，不靠猜） ─────────────────────────────────────────
#   R1 数组形参退化为指针：C 的数组形参即指针 ⇒ `int a[]` ≡ `int*`。
#      （`int a[10]` 同样退化为 `int*`，长度不是类型的一部分。）
#   R2 顶层 const/volatile **不参与函数类型** ⇒ 忽略之：
#      `XgHandle const` ≡ `XgHandle`；`char* const` ≡ `char*`。
#      但**指向物的 const 必须保留**：`const char*` ≢ `char*`
#      （前者是"指向只读字符"，后者是"指向可写字符"，语义不同）。
#      判据：限定词出现在**最后一个 `*` 之后** ⇒ 顶层 ⇒ 丢弃；
#            出现在 `*` 之前 ⇒ 指向物 ⇒ 保留。
#   R3 typedef 链**展开到底层类型**：`XgHandle` → `uint64_t`。
#      ⇒ 头里写 `XgHandle`、实现里写 `uint64_t` 视为**一致**（不误报）。
#      展开是**传递**的（`XgWidget` → `XgHandle` → `uint64_t`）。
#      ⚠ **函数指针 typedef 不展开**（`XgEventHandlerFn` 保持原名）：
#         它的展开形态（`XgStatus (*)(...)`）在两侧的拼写差异极大，
#         展开反而制造误报；两侧都用 typedef 名才是本仓的写法。
#   R4 空白归一：连续空白折叠为单个空格；`XgStatus *` ≡ `XgStatus*`。
#   R5 `void` 形参表 ≡ 空形参表（`f(void)` ≡ `f()`）。
#   R6 返回类型同样走 R2–R4（顶层限定忽略、typedef 展开、空白归一）。
#   R7 **不做**跨类型族的等价化（`int` ≢ `int32_t`、`unsigned` ≢ `uint32_t`）：
#      那是真差异，不该被归一吃掉。
# =============================================================================
"""XGUI 签名对账共享库。"""

from __future__ import annotations

import os
import re

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")
SRC = os.path.join(REPO, "src")

#: 冻结面之外的目录（C++ 封装层不在公共 ABI 面内）
FROZEN_EXCLUDE = ("XGUI/Cxx/",)

#: 分层目录（include/XGUI/<层>/…）
LAYERS = ("Core", "Platform", "Draw", "Text", "Render",
          "Input", "Layout", "Widget", "Shell", "App")

#: 不得当作"形参名"的 C 关键字（它们本身是类型的一部分）
TYPE_KEYWORDS = frozenset((
    "void", "char", "short", "int", "long", "float", "double",
    "signed", "unsigned", "_Bool", "bool", "const", "volatile", "restrict",
    "struct", "union", "enum", "static", "inline", "extern", "typename",
))

#: 不得当作"返回类型"的语句关键字（`if (XgFoo(x)) {` 长得像函数定义）
STMT_KEYWORDS = frozenset((
    "if", "for", "while", "switch", "return", "do", "else", "case",
    "default", "break", "continue", "goto", "sizeof", "catch", "new", "delete",
))

_IDENT = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")


# ── 注释剥离（保留行数） ──────────────────────────────────────────────────
def strip_comments_keep_lines(text: str) -> str:
    """去注释但**保留行数**（否则行号会漂移，门禁报告的"哪一行"就废了）。"""
    def _blank(m: re.Match) -> str:
        return "\n" * m.group(0).count("\n")
    text = re.sub(r"/\*.*?\*/", _blank, text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


# ── typedef 收集 ──────────────────────────────────────────────────────────
#: 函数指针 typedef：`typedef <ret> (*<Name>)(<args>);`
_FN_TYPEDEF_RE = re.compile(
    r"typedef\s+[^;{}]*?\(\s*\*\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)\s*\(([^;]*?)\)\s*;")
#: 带花括号的 typedef：`typedef struct X {…} X;` / `typedef enum X {…} X;`
_BRACE_TYPEDEF_RE = re.compile(
    r"typedef\s+(struct|union|enum)\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{[^}]*\}"
    r"\s*([A-Za-z_][A-Za-z0-9_]*)\s*;")
#: 普通对象 typedef：`typedef <base> <Name>;`
_OBJ_TYPEDEF_RE = re.compile(
    r"typedef\s+([A-Za-z_][A-Za-z0-9_ \t*]*?)\s+([A-Za-z_][A-Za-z0-9_]*)\s*;")


def typedef_map(texts: list[str]) -> dict[str, str]:
    """收集所有 `typedef 名 → 底层类型` 的映射。

    函数指针 typedef **不收进映射**（R3：保持原名，不展开）。
    """
    out: dict[str, str] = {}
    fn_names: set[str] = set()
    for text in texts:
        for m in _FN_TYPEDEF_RE.finditer(text):
            fn_names.add(m.group(1))
        for m in _BRACE_TYPEDEF_RE.finditer(text):
            kind, tag, name = m.group(1), m.group(2), m.group(3)
            if name in fn_names:
                continue
            out[name] = "%s %s" % (kind, tag)
        for m in _OBJ_TYPEDEF_RE.finditer(text):
            base, name = m.group(1), m.group(2)
            if name in fn_names:
                continue
            out[name] = " ".join(base.split())
    return out


# ── 类型归一 ──────────────────────────────────────────────────────────────
def _tokens(s: str) -> list[str]:
    """切词：`*` 并入前一个词（`char * text` → `char*` / `text`）。"""
    raw = re.findall(r"[A-Za-z_][A-Za-z0-9_]*|\*|\(|\)|\[|\]|,|[^\s]", s)
    toks: list[str] = []
    for t in raw:
        if t == "*":
            if toks:
                toks[-1] = toks[-1] + "*"
            else:
                toks.append("*")
        else:
            toks.append(t)
    return toks


def _split_top_level(s: str, sep: str = ",") -> list[str]:
    """按**顶层**分隔符切分（跳过括号/方括号内的分隔符）。"""
    out: list[str] = []
    depth = 0
    cur: list[str] = []
    for ch in s:
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        if ch == sep and depth == 0:
            out.append("".join(cur))
            cur = []
        else:
            cur.append(ch)
    out.append("".join(cur))
    return out


def split_type_and_name(param: str) -> tuple[str, str | None]:
    """把一个形参拆成 (类型, 形参名)。

    判据（不靠猜）：
      · 只有 1 个词 ⇒ 整个就是类型（`int32_t`、`XgStatus*`）；
      · ≥2 个词且末词是**标识符**且**不在关键字表**里 ⇒ 末词是形参名；
      · 末词是关键字（`int`/`unsigned`…）⇒ 没有形参名（`unsigned int`）。
    """
    toks = _tokens(param)
    if not toks:
        return "", None
    if len(toks) >= 2 and _IDENT.fullmatch(toks[-1]) and toks[-1] not in TYPE_KEYWORDS:
        return " ".join(toks[:-1]), toks[-1]
    return " ".join(toks), None


def _strip_top_level_qualifiers(type_str: str) -> str:
    """R2：丢弃顶层 const/volatile，保留指向物的 const/volatile。"""
    toks = _tokens(type_str)
    last_star = -1
    for i, t in enumerate(toks):
        if t.endswith("*"):
            last_star = i
    keep = [t for i, t in enumerate(toks)
            if not (t in ("const", "volatile", "restrict") and i > last_star)]
    return " ".join(keep)


def _resolve_typedef(type_str: str, tmap: dict[str, str]) -> str:
    """R3：把类型串里的 typedef 名展开成底层类型（传递展开）。"""
    toks = _tokens(type_str)
    out: list[str] = []
    for t in toks:
        base = t.rstrip("*")
        stars = t[len(base):]
        seen = 0
        while base in tmap and seen < 16:
            base = tmap[base].strip()
            seen += 1
        out.append(base + stars)
    return " ".join(out)


def normalize_type(type_str: str, tmap: dict[str, str]) -> str:
    """把一个类型串归一成**可比较**的规范形式（R2–R4、R7）。"""
    s = " ".join(type_str.split())
    if not s:
        return ""
    s = _resolve_typedef(s, tmap)
    s = _strip_top_level_qualifiers(s)
    s = " ".join(s.split())
    return s


def normalize_params(args: str, tmap: dict[str, str]) -> list[str]:
    """R1/R2/R3/R5：形参表 → 归一后的类型列表。"""
    args = " ".join(args.split())
    if args in ("", "void"):
        return []                      # R5：`f(void)` ≡ `f()`
    out: list[str] = []
    for raw in _split_top_level(args):
        raw = raw.strip()
        if not raw:
            continue
        # R1：数组形参退化为指针
        if "[" in raw:
            head = raw.split("[", 1)[0]
            type_str, _name = split_type_and_name(head)
            type_str = type_str + "*"
        else:
            type_str, _name = split_type_and_name(raw)
        out.append(normalize_type(type_str, tmap))
    return out


# ── 公共头声明 ────────────────────────────────────────────────────────────
#: 函数声明：`[返回类型] 名字(形参);`（行首锚定；`{` 排除 ⇒ 不吃进定义）
_HDR_DECL_RE = re.compile(
    r"^([A-Za-z_][A-Za-z0-9_ \t*]*?)\b(Xg[A-Za-z0-9_]+)\s*\(([^;{}]*?)\)\s*;",
    re.M | re.S)


def public_headers() -> list[tuple[str, str]]:
    """返回 [(相对路径, 全文)]，已剔除冻结面之外的目录。"""
    out: list[tuple[str, str]] = []
    for root, _dirs, files in os.walk(INC):
        for fn in sorted(files):
            if not fn.endswith((".h", ".hpp")):
                continue
            path = os.path.join(root, fn)
            rel = os.path.relpath(path, INC).replace("\\", "/")
            if any(rel.startswith(p) for p in FROZEN_EXCLUDE):
                continue
            with open(path, encoding="utf-8") as f:
                out.append((rel, f.read()))
    return sorted(out)


def layer_of(rel: str) -> str:
    """相对路径 → 层名（`XGUI/Input/Pointer.h` → `Input`）。

    伞头 `XGUI/XGUI.h` 归到「(伞头)」——它不属于任何一层，
    覆盖率表里单列，免得把伞头的导出算到某层头上。
    """
    parts = rel.split("/")
    if len(parts) == 2 and parts[0] == "XGUI":
        return "(伞头)"
    if len(parts) >= 2 and parts[0] == "XGUI":
        return parts[1]
    return "(root)"


def header_decls() -> list[dict]:
    """公共头里的函数**声明**。

    返回 [{header, line, name, ret, params, raw_params}]。
    归一后的 ret/params 供 G-1 对账；raw_params 供报告展示。
    """
    hdrs = public_headers()
    tmap = typedef_map([strip_comments_keep_lines(t) for _r, t in hdrs])
    out: list[dict] = []
    for rel, raw in hdrs:
        text = strip_comments_keep_lines(raw)
        for m in _HDR_DECL_RE.finditer(text):
            ret_raw, name, args = m.group(1), m.group(2), m.group(3)
            if "typedef" in m.group(0):
                continue               # 函数指针 typedef 是类型，不是函数
            if ret_raw.strip().split(" ")[0] in STMT_KEYWORDS:
                continue
            line = text.count("\n", 0, m.start()) + 1
            out.append({
                "header": rel,
                "line": line,
                "layer": layer_of(rel),
                "name": name,
                "ret": normalize_type(ret_raw, tmap),
                "params": normalize_params(args, tmap),
                "raw_ret": " ".join(ret_raw.split()),
                "raw_params": " ".join(args.split()),
            })
    return out


# ── src 定义 ──────────────────────────────────────────────────────────────
#: 函数定义：`[返回类型] 名字(形参) {`
_SRC_DEF_RE = re.compile(
    r"^([A-Za-z_][A-Za-z0-9_ \t*]*?)\b(Xg[A-Za-z0-9_]+)\s*\(([^;{}]*?)\)\s*\{",
    re.M | re.S)

#: 骨架期桩的函数体标志（统一返回 XG_NOT_IMPLEMENTED）
STUB_MARK = "return XG_NOT_IMPLEMENTED"


def source_files() -> list[tuple[str, str]]:
    """返回 [(相对路径, 全文)]，src/ 下全部 .cpp/.c。"""
    out: list[tuple[str, str]] = []
    for root, _dirs, files in os.walk(SRC):
        for fn in sorted(files):
            if not fn.endswith((".cpp", ".c")):
                continue
            path = os.path.join(root, fn)
            rel = os.path.relpath(path, REPO).replace("\\", "/")
            with open(path, encoding="utf-8") as f:
                out.append((rel, f.read()))
    return sorted(out)


def _match_brace(text: str, open_idx: int) -> int:
    """返回与 text[open_idx] 配对的右花括号下标（找不到则返回 -1）。"""
    depth = 0
    i = open_idx
    n = len(text)
    while i < n:
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def src_defs(tmap: dict[str, str] | None = None) -> list[dict]:
    """src/ 里的函数**定义**（含函数体，用于识别桩）。

    返回 [{src, line, name, ret, params, raw_ret, raw_params, body, in_stub_dir}]。
    """
    if tmap is None:
        hdrs = public_headers()
        tmap = typedef_map([strip_comments_keep_lines(t) for _r, t in hdrs])
    out: list[dict] = []
    for rel, raw in source_files():
        text = strip_comments_keep_lines(raw)
        for m in _SRC_DEF_RE.finditer(text):
            ret_raw, name, args = m.group(1), m.group(2), m.group(3)
            first = ret_raw.strip().split(" ")[0] if ret_raw.strip() else ""
            if first in STMT_KEYWORDS:
                continue               # `if (XgFoo(x)) {` 长得像定义
            close = _match_brace(text, m.end() - 1)
            body = text[m.end():close] if close > 0 else ""
            line = text.count("\n", 0, m.start()) + 1
            out.append({
                "src": rel,
                "line": line,
                "layer": rel.split("/")[1] if rel.count("/") >= 2 else "(root)",
                "name": name,
                "ret": normalize_type(ret_raw, tmap),
                "params": normalize_params(args, tmap),
                "raw_ret": " ".join(ret_raw.split()),
                "raw_params": " ".join(args.split()),
                "body": body,
                "in_stub_dir": "/Stubs/" in rel,
            })
    return out


def is_stub_body(body: str) -> bool:
    """G-5：函数体是否形如 `return XG_NOT_IMPLEMENTED;`（骨架期桩）。"""
    return STUB_MARK in body


# ── 标识符清单（G-3 同头重复 / G-4 跨层同名 共用） ─────────────────────────
# 标识符种类：
#   MACRO   宏            #define NAME
#   TYPEDEF 类型别名      typedef ... NAME;（含函数指针 typedef）
#   TAG     结构/联合/枚举标签  struct X / union X / enum X
#   ENUMER  枚举成员常量   enum X { XG_A = 1, … }
#   FUNC    函数名
KIND_MACRO = "MACRO"
KIND_TYPEDEF = "TYPEDEF"
KIND_TAG = "TAG"
KIND_ENUMER = "ENUMER"
KIND_FUNC = "FUNC"

_TAG_RE = re.compile(r"\b(?:struct|union|enum)\s+([A-Za-z_][A-Za-z0-9_]*)\s*[{;]")
_FN_PTR_TYPEDEF_RE = re.compile(r"\(\s*\*\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)")


def _typedef_statements(text: str) -> list[tuple[str, str, int]]:
    """扫出所有 typedef 语句 ⇒ [(名字, 语句文本, 起始行号)]。

    名字的取法（不靠猜）：
      · 函数指针 typedef ⇒ 取 `(*NAME)` 里的 NAME；
      · 其余 ⇒ 取语句**最后一个**标识符（`typedef struct X {…} X;` 的别名是 X）。
    """
    out: list[tuple[str, str, int]] = []
    for m in re.finditer(r"\btypedef\b", text):
        i = m.end()
        depth = 0
        while i < len(text):
            c = text[i]
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
            elif c == ";" and depth == 0:
                break
            i += 1
        stmt = text[m.end():i]
        fm = _FN_PTR_TYPEDEF_RE.search(stmt)
        if fm:
            out.append((fm.group(1), stmt, text.count("\n", 0, m.start()) + 1))
            continue
        ids = re.findall(r"[A-Za-z_][A-Za-z0-9_]*", stmt)
        if ids:
            out.append((ids[-1], stmt, text.count("\n", 0, m.start()) + 1))
    return out


def identifier_inventory() -> dict[tuple[str, str], list[tuple[str, str, int]]]:
    """公共头里的标识符清单 ⇒ {(种类, 名字): [(头, 层, 行号), …]}。"""
    inv: dict[tuple[str, str], list[tuple[str, str, int]]] = {}

    def add(kind: str, name: str, header: str, layer: str, line: int) -> None:
        inv.setdefault((kind, name), []).append((header, layer, line))

    for rel, raw in public_headers():
        text = strip_comments_keep_lines(raw)
        layer = layer_of(rel)
        for i, line in enumerate(text.splitlines(), 1):
            m = re.match(r"^\s*#define\s+([A-Za-z_][A-Za-z0-9_]*)", line)
            if m:
                add(KIND_MACRO, m.group(1), rel, layer, i)
        for name, _stmt, line in _typedef_statements(text):
            add(KIND_TYPEDEF, name, rel, layer, line)
        for m in _TAG_RE.finditer(text):
            add(KIND_TAG, m.group(1), rel, layer, text.count("\n", 0, m.start()) + 1)
        for m in re.finditer(r"\b(?:typedef\s+)?enum\s+[A-Za-z_][A-Za-z0-9_]*\s*\{([^}]*)\}",
                             text):
            for em in re.finditer(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*(?:=[^,}]*)?(?=,|$)",
                                  m.group(1)):
                name = em.group(1)
                if name in ("enum", "struct", "union"):
                    continue
                add(KIND_ENUMER, name, rel, layer,
                    text.count("\n", 0, m.start()) + 1)
    for d in header_decls():
        add(KIND_FUNC, d["name"], d["header"], d["layer"], d["line"])
    return inv
