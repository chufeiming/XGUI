#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁：接口标识符一致性
#
#  三条判据：
#
#  **A. 可解析性**：设计事实源（txt/XGUI/*.md）里引用的每个 `XG_*` 标识符，
#     必须能被解析为以下三者之一：
#       ① 公共头（include/XGUI/**）里已定义的；
#       ② **本文档自己定义**的（该篇提出的接口草案）；
#       ③ 全局白名单（版本宏、伞头宏等非契约词）。
#     否则 ⇒ 该标识符是"引用了不存在的东西"（笔误或漏实现），判红。
#
#  **B. 值一致性**：同一个标识符若在**多处**被定义（公共头 + 各设计篇），
#     其数值必须一致。枚举值即 ABI（17 篇 §2），同名不同值 = 两个不同的
#     枚举值共用一个名字 = 跨模块接口错误。判红。
#
#  **C. 类型名层一致性**（清偿 A-025）：`Xg*` **类型标识符**（`typedef struct
#     XgFoo {...} XgFoo;` / `typedef enum XgBar {...} XgBar;` / `typedef XgHandle
#     XgBaz;` 这类）也要与公共头对齐。类型没有数值，所以判据不是"值不同"，
#     而是 **同名却是不同的类型实体**。口径见下面「类型名层判定口径」一节。
#
#  为什么需要它：设计篇是"契约的散文版"。散文里写 `XG_QUEUE_OVERFLOW`，
#  代码里却是 `XG_QUEUE_FULL` —— 编译器不检查 markdown，评审时人也未必
#  逐字对。把这件事做成门禁，它就无法溜过去。
#
#  用法：python3 tools/ifacecheck.py
# =============================================================================
"""XGUI 接口标识符一致性门禁。"""

from __future__ import annotations

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cdecl  # noqa: E402  公共头解析共享库（注释剥离）

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")
DOCS = os.path.join(REPO, "txt", "XGUI")

# 全局白名单：非契约词（版本/伞头宏族）
WHITELIST = {
    "XG_OK", "XG_STATUS", "XG_STABLE", "XG_EVOLVING", "XG_INTERNAL",
    "XG_HANDLE_NULL", "XG_THREAD_INVALID", "XG_ABI_VERSION",
    "XG_VERSION_MAJOR", "XG_VERSION_MINOR", "XG_VERSION_PATCH",
    "XGUI_ABI_VERSION", "XGUI_VERSION_MAJOR", "XGUI_VERSION_MINOR",
    "XGUI_VERSION_PATCH",
}

# ── 已登记待裁定的类型名冲突（**挂账豁免**，每次运行都告警）────────────────
#   这些是判据 C 真抓出来的**真实**冲突，但根在**设计篇**（txt/ 是负责人的
#   路权，本门禁不能替他们改）。故逐条登记：(类型名, 设计篇) → 根因 + 处置。
#   ⚠ **豁免只对已登记的条目生效**：新出现的同名不同义一律判红。
#   ⚠ **豁免是挂账不是结清** —— 每次运行都把它打出来，裁定后请删除本条。
TYPE_NAME_ADJUDICATED: dict[tuple[str, str], str] = {
    ("XgEdge", "07_渲染管线与场景图设计.md"): (
        "07 篇 §渲染『活动边表 AEL』声明 struct XgEdge（x/dxdy/yTop/yBot/next），"
        "而 08 篇 §3.1 的 enum XgEdge（START/END/CENTER/BASELINE）已落进 "
        "include/XGUI/Layout/Constraint.h ⇒ 同一个 Xg* 名字在两个子系统里"
        "指两个不同的类型实体（C 的普通标识符命名空间里只能有一个）。"
        "建议：07 篇改名（如 XgAelEdge）或与 08 篇合并语义。状态：**待裁定**。"
    ),
}

IDENT = re.compile(r"\bXG_[A-Z0-9_]+\b")
# 数值：十进制或十六进制（事件枚举用 0x 形式分段编号）
NUM = r"(-?(?:0[xX][0-9a-fA-F]+|\d+))"
# 定义语境：#define X / X = 数字 / X = XG_XXX(...) / const X = 数字
DEFINE_CTX = re.compile(
    r"(?:#\s*define\s+(XG_[A-Z0-9_]+)|"
    r"\b(XG_[A-Z0-9_]+)\s*=\s*" + NUM + r"|"
    r"\b(XG_[A-Z0-9_]+)\s*=\s*(XG_[A-Z0-9_]+)\s*\()")
# 使用语境：代码块/行内代码里出现，但不是定义
USE_CTX = re.compile(r"\b(XG_[A-Z0-9_]+)\b")


def header_defs() -> dict[str, str | None]:
    """公共头里定义的标识符 → 数值（无法求值则 None）。"""
    out: dict[str, str | None] = {}
    for root, _dirs, files in os.walk(INC):
        for fn in files:
            if not fn.endswith((".h", ".hpp")):
                continue
            with open(os.path.join(root, fn), encoding="utf-8") as f:
                text = f.read()
            for m in re.finditer(r"#\s*define\s+(XG_[A-Z0-9_]+)(?:\s*\(|\s+)([^\n]*)", text):
                name = m.group(1)
                body = (m.group(2) or "").strip()
                num = re.match(r"(-?(?:0[xX][0-9a-fA-F]+|\d+))\s*$", body)
                if num:
                    out[name] = num.group(1)
                    continue
                # 错误码形态：XG_MAKE_STATUS(<段宏>, <段内序号>)
                # ⚠ 必须解析出**段内序号**，否则头里的错误码与设计篇里声明的
                #   段内序号无法比对 —— 而"段内编号冲突"正是本门禁要抓的
                #   那一类错误（09 篇曾把 XG_A11Y_TREE_BROKEN 排到 3，
                #   而冻结契约是 2）。不解析 ⇒ 这个冲突会被漏掉。
                mk = re.match(r"XG_MAKE_STATUS\s*\(\s*XG_SEG_[A-Z0-9_]+\s*,\s*(\d+)\s*\)",
                              body)
                out[name] = mk.group(1) if mk else None
            for m in re.finditer(r"\b(XG_[A-Z0-9_]+)\s*=\s*" + NUM, text):
                out.setdefault(m.group(1), m.group(2))
    return out


def doc_defs(path: str) -> dict[str, str | None]:
    """设计篇自身定义的标识符 → 数值。"""
    out: dict[str, str | None] = {}
    with open(path, encoding="utf-8") as f:
        text = f.read()
    for m in DEFINE_CTX.finditer(text):
        if m.group(1):
            name = m.group(1)
            body = text[m.end():m.end() + 60]
            num = re.match(r"\s*" + NUM, body)
            out[name] = num.group(1) if num else None
        elif m.group(2):
            out[m.group(2)] = m.group(3)
        elif m.group(4):
            out[m.group(4)] = None
    return out


def doc_uses(path: str) -> set[str]:
    with open(path, encoding="utf-8") as f:
        text = f.read()
    # 只取"使用"：出现在代码块 / 行内代码 / 正文，但排除定义行本身
    stripped = DEFINE_CTX.sub(" ", text)
    return set(IDENT.findall(stripped))


# ── 类型名层（A-025）：类型标识符的抽取与对齐 ────────────────────────────
#
#  **为什么类型要单开一层**：判据 B（值一致性）只认 `XG_*` 数值标识符，
#  而 `Xg*` 类型名（`typedef struct XgFoo {...} XgFoo;`）**没有数值**，
#  于是"公共头里把 `XgTree` 从结构体改成枚举"这类改动**完全不可见** ——
#  编译器不检查 markdown，门禁也不看类型名 ⇒ 契约与实现各说各话。
#
#  **判定口径（三步，全部可机械判定）**：
#
#  ① **抽取** —— 什么算"一个类型标识符"？
#     公共头与设计篇里的 `typedef` 类型声明，**花括号配平扫描**：
#       `typedef struct XgFoo { ... } XgFoo;` → 名字 XgFoo，种类 struct
#       `typedef enum  XgBar { ... } XgBar;` → 名字 XgBar，种类 enum
#       `typedef XgHandle XgBaz;`            → 名字 XgBaz，种类 alias(基=XgHandle)
#     ⚠ **必须花括号配平**：`typedef struct XgEvent { ... union {...}; ... } XgEvent;`
#       的第一个 '}' 在嵌套 union 的行尾 ⇒ 用 `\{.*?\}` 会在那里截断，名字
#       取成 "payload"，`XgEvent` 整个丢失（tools/cdecl.py 记的是同一类坑）。
#
#  ② **对齐** —— 同名怎么算同、异名怎么算异？
#     按**名字**对齐（`XgFoo` 对 `XgFoo`）；异名即异，不判。
#     **种类归一化**（契约层，不是 C 层）：
#       struct —— 结构体
#       value  —— 整数值域：枚举 **或** 整数标量别名（标志位掩码）
#       object —— 对象别名：别名到另一个类型名（`typedef XgHandle XgTheme;`）
#     归一化的理由与判据 B 同源：**同一个值可以有两种字面写法** ⇒ 同一个
#     契约也可以有两种 C 写法。03 篇 §12.3 把投递标志写成
#     `typedef uint32_t XgPostFlags;` + `#define XG_POST_*`，公共头落成
#     `enum XgPostFlags { XG_POST_* }` ⇒ **同一契约**，不判红；而
#     "枚举 vs 结构体""对象别名 vs 枚举"是**真的不同义** ⇒ 判红。
#
#  ③ **同名不同义怎么判**（类型没有值 ⇒ 只能判"实体不同"）：
#     **T1 种类冲突**：设计篇说 T 是 A 类、公共头说 T 是 B 类，A ≠ B ⇒ 判红。
#     **T2 指向不同头**：设计篇把 T **声明**在公共头 H，公共头却把 T 定义在
#                       另一个头 H' ⇒ 判红。
#     **不判红（规划中）**：T 只在设计篇里出现、公共头还没有 ⇒ 规划中，
#                       不判红（那是正常状态）。
#     **只告警（T3）**：T 在公共头**内部**被多个头各自定义 ⇒ 告警不判红 ——
#                       include/ 是负责人的路权，发现冲突写进报告请其裁定。

_KIND_STRUCT = "struct"
_KIND_VALUE = "value"
_KIND_OBJECT = "object"

_KIND_LABEL = {
    _KIND_STRUCT: "结构体",
    _KIND_VALUE: "整数值域（枚举/标量别名）",
    _KIND_OBJECT: "对象别名",
}

# 标量基类型 ⇒ 该别名落在"整数值域"；其余（XgHandle、别的类型名）⇒ "对象别名"
_SCALAR_TYPES = frozenset({
    "int", "unsigned", "long", "short", "char", "float", "double", "bool",
    "size_t", "ssize_t", "intptr_t", "uintptr_t",
    "int8_t", "int16_t", "int32_t", "int64_t",
    "uint8_t", "uint16_t", "uint32_t", "uint64_t",
})

# 设计篇里的"公共头"路径
_HDR_PATH = re.compile(r"include/XGUI/[A-Za-z0-9_/]+\.h")
# 表格单元格里**声明**了类型：`typedef enum XgFoo {`
_CELL_TYPEDEF = re.compile(r"typedef\s+(?:struct|enum)\s+(Xg[A-Za-z0-9_]+)\s*\{")
# 表格单元格里**声明**了类型（散文形态）：`` `XgFoo`（枚举，只追加） ``
_CELL_PROSE = re.compile(r"`(Xg[A-Za-z0-9_]+)`\s*[（(]\s*(?:枚举|结构体)")
# 正文形态：`` `XgFoo` 枚举（定义在 `include/XGUI/...`） ``
_PROSE_OWNER = re.compile(
    r"`(Xg[A-Za-z0-9_]+)`[^。\n]{0,60}?定义在\s*`?(include/XGUI/[A-Za-z0-9_/]+\.h)`?")


def scan_typedefs(text: str) -> list[tuple[str, str, str]]:
    """提取 text 里的 typedef 类型声明 → [(kind, name, base)]。

    kind ∈ {'struct', 'enum', 'union', 'alias'}；base 仅 alias 有值。
    ⚠ **花括号配平扫描**：见上面「类型名层判定口径」①。
    """
    out: list[tuple[str, str, str]] = []
    n = len(text)
    i = 0
    while True:
        j = text.find("typedef", i)
        if j < 0:
            break
        i = j + 7
        k = i
        while k < n and text[k] in " \t\r\n":
            k += 1
        m = re.match(r"(struct|enum|union)\b", text[k:])
        if not m:
            continue
        kw = m.group(1)
        k += m.end()
        while k < n and text[k] in " \t\r\n":
            k += 1
        tag = ""
        tm = re.match(r"[A-Za-z_][A-Za-z0-9_]*", text[k:])
        if tm:
            tag = tm.group(0)
            k += tm.end()
        while k < n and text[k] in " \t\r\n":
            k += 1
        if k >= n or text[k] != "{":
            # `typedef struct XgFoo XgFoo;` —— 同一聚合体的自别名，种类随标签
            am = re.match(r"([A-Za-z_][A-Za-z0-9_]*)\s*;", text[k:])
            if am and kw in ("struct", "enum", "union"):
                out.append(("alias", am.group(1), kw + " " + tag))
                k += am.end()
            continue
        depth = 0
        p = k
        while p < n:
            if text[p] == "{":
                depth += 1
            elif text[p] == "}":
                depth -= 1
                if depth == 0:
                    break
            p += 1
        if p >= n:
            continue                      # 未闭合 ⇒ 散文片段，不是声明
        body = text[k + 1:p]
        p += 1
        while p < n and text[p] in " \t\r\n":
            p += 1
        nm = re.match(r"[A-Za-z_][A-Za-z0-9_]*", text[p:])
        name = nm.group(0) if nm else tag
        p += nm.end() if nm else 0
        while p < n and text[p] in " \t\r\n":
            p += 1
        if p >= n or text[p] != ";":
            continue                      # 没有 ';' ⇒ 不是完整声明
        p += 1
        out.append((kw, name, body))
        i = p
    # 别名：`typedef <基类型> <名字>;`
    for m in re.finditer(r"typedef\s+([A-Za-z_][A-Za-z0-9_]*)\s+([A-Za-z_][A-Za-z0-9_]*)\s*;",
                         text):
        out.append(("alias", m.group(2), m.group(1)))
    return out


def contract_kind(kind: str, base: str) -> str:
    """把 C 层的 typedef 归一化成**契约种类**（见口径 ②）。

    ⚠ **纯语法判定，不做跨源类型解析**：设计篇看不到公共头的类型表，
    公共头也看不到设计篇的 —— 若按"基类型实际是什么"解析，同一个名字在
    两边会算出不同种类（假红）。故只用**本处字面**：
      `typedef struct XgFoo {...} XgFoo;` / `typedef struct XgFoo XgFoo;` → struct
      `typedef enum  XgBar {...} XgBar;` / `typedef enum  XgBar XgBar;` → enum
      `typedef uint32_t XgBaz;`（标量基类型）                            → value
      `typedef XgHandle XgQux;`（别的类型名 ⇒ 名义/不透明句柄）          → object
    """
    if kind == "struct":
        return _KIND_STRUCT
    if kind == "enum":
        return _KIND_VALUE
    if kind == "union":
        return _KIND_STRUCT          # 聚合体（union 与 struct 同类）
    if base.startswith("struct "):
        return _KIND_STRUCT
    if base.startswith("enum "):
        return _KIND_VALUE
    if base.startswith("union "):
        return _KIND_STRUCT
    return _KIND_VALUE if base in _SCALAR_TYPES else _KIND_OBJECT


def header_types() -> tuple[dict[str, list[tuple[str, str]]], set[str]]:
    """公共头里的类型 → (类型 → [(相对头路径, 契约种类)], 全部头路径)。

    `XGUI/Cxx/` 不在冻结面内（与 tools/abi.py 一致）⇒ 不参与。
    """
    types: dict[str, list[tuple[str, str]]] = {}
    paths: set[str] = set()
    for root, _dirs, files in os.walk(INC):
        for fn in sorted(files):
            if not fn.endswith((".h", ".hpp")):
                continue
            path = os.path.join(root, fn)
            rel = os.path.relpath(path, INC).replace("\\", "/")
            if rel.startswith("XGUI/Cxx/"):
                continue
            paths.add(rel)
            with open(path, encoding="utf-8") as f:
                clean = cdecl.strip_comments(f.read())
            for kind, name, base in scan_typedefs(clean):
                # ⚠ **不要用 `not name.startswith("Xg")`**（2026-10-21 改）：
                #   那是**按名字前缀**过滤 ⇒ 将来任何**不叫 Xg 前缀**的公共
                #   类型都会对"类型名层"检查**完全隐形**。
                #   结构性判据：**凡在公共头里定义的类型，一律纳入对账**
                #   （公共头是冻结面，类型名就是契约的一部分）。
                #   实测：该过滤当前命中 0 个类型名 ⇒ 改成结构判据**零行为变化**。
                if kind == "union":
                    continue
                types.setdefault(name, []).append((rel, contract_kind(kind, base)))
    return types, paths


def doc_types(path: str) -> dict[str, list[str]]:
    """设计篇里**声明**的类型 → 类型 → [契约种类, ...]。"""
    with open(path, encoding="utf-8") as f:
        clean = cdecl.strip_comments(f.read())
    out: dict[str, list[str]] = {}
    for kind, name, base in scan_typedefs(clean):
        # 同上：结构性判据（公共头里的类型一律纳入），不做名字前缀过滤
        if kind == "union":
            continue
        out.setdefault(name, []).append(contract_kind(kind, base))
    return out


def doc_type_owners(path: str) -> dict[str, set[str]]:
    """设计篇把类型**声明**在哪个公共头 → 类型 → {相对头路径, ...}。

    ⚠ **只认"声明"，不认"引用"**：接口清单表里 `XgHandle` / `XgStatus` 这类
    基础类型出现在签名中，是**引用**别的头的类型，不是本头拥有的类型 ——
    若按"引用"判，03 篇的接口清单表会凭空多出 247 处假红。
    """
    with open(path, encoding="utf-8") as f:
        text = f.read()
    out: dict[str, set[str]] = {}

    def add(name: str, hdr: str) -> None:
        out.setdefault(name, set()).add(hdr[len("include/"):])

    # ① 接口清单表：| # | 公共头 | 导出符号（签名草案） | 语义 |
    cur = None
    for ln in text.splitlines():
        if not ln.lstrip().startswith("|"):
            cur = None
            continue
        cells = [c.strip() for c in ln.strip().strip("|").split("|")]
        if len(cells) < 2:
            continue
        if not cells[0] or set(cells[0]) <= set("-: "):
            continue
        hp = _HDR_PATH.search(cells[1])
        if hp:
            cur = hp.group(0)
        if not cur:
            continue
        for cell in cells[2:]:
            for dm in _CELL_TYPEDEF.finditer(cell):
                add(dm.group(1), cur)
            for pm in _CELL_PROSE.finditer(cell):
                add(pm.group(1), cur)

    # ② 正文："`XgFoo` 枚举（定义在 `include/XGUI/...`）"
    for m in _PROSE_OWNER.finditer(text):
        add(m.group(1), m.group(2))
    return out


def main() -> int:
    headers = header_defs()
    problems: list[str] = []
    conflicts: list[str] = []
    all_defs: dict[str, list[tuple[str, str | None]]] = {}

    if os.path.isdir(DOCS):
        doc_files = sorted(f for f in os.listdir(DOCS) if f.endswith(".md"))
    else:
        doc_files = []

    # **台账豁免**：审计台账（23 篇）是**历史记录**，不是契约。它必然引用
    #   "曾经写错、后来被订正"的标识符（如 XG_QUEUE_OVERFLOW）——那些名字
    #   在契约里**本来就不该存在**，否则才是缺陷。
    #   故台账既**不参与可解析性检查**，也**不进入定义集合**
    #   （否则会把错误的历史名洗成"合法定义"，掩盖真实冲突）。
    def is_ledger(fn: str) -> bool:
        return "台账" in fn

    contract_files = [f for f in doc_files if not is_ledger(f)]

    # 文档集整体是契约：某篇使用的标识符，可以由**任一篇**提出
    # （例：04 篇引用 03 篇提出的事件类型 —— 这是合法的跨篇引用）。
    doc_defined: dict[str, str | None] = {}
    per_doc: dict[str, dict[str, str | None]] = {}
    for fn in contract_files:
        local = doc_defs(os.path.join(DOCS, fn))
        per_doc[fn] = local
        for name, val in local.items():
            all_defs.setdefault(name, []).append((fn, val))
            # 同名不同值：先记下，稍后统一判冲突（不能在此处覆盖）
            doc_defined.setdefault(name, val)

    known = set(headers) | set(doc_defined) | WHITELIST

    for fn in contract_files:
        used = doc_uses(os.path.join(DOCS, fn))
        missing = sorted(u for u in used if u not in known and not u.endswith("_"))
        if missing:
            problems.append((fn, missing))

    # 公共头里的定义也要进冲突表
    for name, val in headers.items():
        all_defs.setdefault(name, []).append(("include/", val))

    # 值一致性
    for name, places in sorted(all_defs.items()):
        # ⚠ **必须按数值比较，不能按字面串比较**：设计篇常写 `0x0010`，
        #   公共头常写 `0x00000010`——**同一个值**，字面不同。字面比较会把
        #   "同一枚举值的不同书写格式"误判为冲突，淹没真冲突。
        vals = set()
        for _f, v in places:
            if v is None:
                continue
            try:
                vals.add(int(v, 0))
            except ValueError:
                vals.add(v)
        if len(vals) > 1:
            detail = ", ".join(f"{f}={v}" for f, v in places if v is not None)
            conflicts.append(f"{name}: 多处定义且数值不同（{detail}）")

    # ── 判据 C：类型名层一致性（A-025）──────────────────────────────────
    # 台账同样豁免：它记的是"曾经写错、后来订正"的历史名，不是契约。
    hdr_types, hdr_paths = header_types()
    doc_kind: dict[str, list[tuple[str, str]]] = {}
    doc_owner: dict[str, list[tuple[str, str]]] = {}
    for fn in contract_files:
        p = os.path.join(DOCS, fn)
        for name, kinds in doc_types(p).items():
            for k in kinds:
                doc_kind.setdefault(name, []).append((fn, k))
        for name, owners in doc_type_owners(p).items():
            for o in sorted(owners):
                doc_owner.setdefault(name, []).append((fn, o))

    type_conflicts: list[str] = []
    type_warnings: list[str] = []

    # T1 种类冲突：同名却是不同的类型实体
    for name in sorted(set(doc_kind) & set(hdr_types)):
        for dfn, dk in doc_kind[name]:
            for hrel, hk in hdr_types[name]:
                if dk == hk:
                    continue
                msg = (f"{name}: 种类冲突 —— {dfn} 说是{_KIND_LABEL[dk]}，"
                       f"公共头 {hrel} 说是{_KIND_LABEL[hk]}")
                reason = TYPE_NAME_ADJUDICATED.get((name, dfn))
                if reason:
                    type_warnings.append(f"{msg}\n      ↳ 已登记待裁定（豁免）：{reason}")
                else:
                    type_conflicts.append(msg)

    # T2 指向不同头：设计篇把类型声明在 H，公共头却定义在 H'
    for name in sorted(set(doc_owner) & set(hdr_types)):
        owners = sorted({h for h, _k in hdr_types[name]})
        for dfn, dh in doc_owner[name]:
            # 钉到的公共头还不存在 ⇒ 规划中（头还没落地），不判
            if dh not in hdr_paths:
                continue
            if dh in owners:
                continue
            msg = (f"{name}: 指向不同头 —— {dfn} 声明在 {dh}，"
                   f"公共头实际定义在 {', '.join(owners)}")
            reason = TYPE_NAME_ADJUDICATED.get((name, dfn))
            if reason:
                type_warnings.append(f"{msg}\n      ↳ 已登记待裁定（豁免）：{reason}")
            else:
                type_conflicts.append(msg)

    # T3 公共头内部同名多定义 ⇒ 只告警（include/ 是负责人的路权）
    for name in sorted(hdr_types):
        places = hdr_types[name]
        if len(places) > 1:
            type_warnings.append(
                f"{name}: 公共头内部被定义 {len(places)} 次（"
                + ", ".join(sorted({h for h, _k in places})) + "）")

    if problems or conflicts or type_conflicts:
        if problems:
            print(f"[ifacecheck] FAIL: {len(problems)} 篇设计文档引用了无法解析的标识符",
                  file=sys.stderr)
            for fn, missing in problems:
                print(f"  {fn}:", file=sys.stderr)
                for m in missing:
                    print(f"      {m}", file=sys.stderr)
            print("[ifacecheck] 这些标识符既不在公共头、也不在本篇定义 ⇒ "
                  "是笔误或漏实现。", file=sys.stderr)
        if conflicts:
            print(f"[ifacecheck] FAIL: {len(conflicts)} 个标识符存在同名不同值",
                  file=sys.stderr)
            for c in conflicts:
                print(f"  {c}", file=sys.stderr)
            print("[ifacecheck] 枚举值即 ABI —— 同名不同值等于两个枚举共用一个名字。",
                  file=sys.stderr)
        if type_conflicts:
            print(f"[ifacecheck] FAIL: {len(type_conflicts)} 个类型名存在同名不同义",
                  file=sys.stderr)
            for c in type_conflicts:
                print(f"  {c}", file=sys.stderr)
            print("[ifacecheck] 类型没有数值 —— 同名不同义 = 同一个名字在设计篇与"
                  "公共头里指向了不同的类型实体（种类不同 / 归属的头不同）。",
                  file=sys.stderr)
        return 1

    for w in type_warnings:
        print(f"[ifacecheck] WARN: {w}")
    print(f"[ifacecheck] OK: 设计文档标识符全部可解析且无值冲突"
          f"（公共头 {len(headers)} 个 / 契约文档 {len(contract_files)} 篇"
          f" / 台账豁免 {len(doc_files) - len(contract_files)} 篇）")
    print(f"[ifacecheck] OK: 类型名层一致（公共头类型 {len(hdr_types)} 个"
          f" / 契约文档类型 {len(doc_kind)} 个）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
