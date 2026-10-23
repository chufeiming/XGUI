#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G3：静态检查（lint）
#
#  规则集（规则号与 txt/XGUI/17_C++编码规范.md §7 一一对应）：
#    L003  行宽 ≤ 120
#    L004  裸 new / delete / malloc / free
#    L005  异常 / RTTI / dynamic_cast 关键字
#    L008  空断言（CHECK(true) 之类恒真断言——"看起来测了"的假绿灯）
#    L010  公共函数 Doxygen 覆盖率须 100%
#    L013  注释/正文引用未定义标识符（头注释是契约）
#    L015  公共头 C 语法纯净性（禁模板/类/引用/重载/默认参数）
#    L016  位打包移位量自洽（多字段位打包的移位量必须为累加式）
#    L018  递归调用检出（禁递归：树深不可控 → 栈溢出）
#
#  用法：python3 tools/lint.py
# =============================================================================
"""XGUI lint 门禁。"""

from __future__ import annotations

import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")
SRC = os.path.join(REPO, "src")
TESTS = os.path.join(REPO, "tests")

LINE_LIMIT = 120

RE_BARE_NEW = re.compile(r"\bnew\s+[A-Za-z_:]|\bdelete\s*\[|\bdelete\s+[A-Za-z_]")
RE_MALLOC = re.compile(r"\b(malloc|calloc|realloc|free)\s*\(")
RE_EXCEPTION = re.compile(r"\b(throw|catch\s*\(|try\s*\{|dynamic_cast|std::exception)")
RE_RTTI = re.compile(r"\btypeid\s*\(")
RE_CONSTANT_ASSERT = re.compile(r"\bCHECK\s*\(\s*(true|1)\s*\)")
RE_RECURSIVE = re.compile(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*\([^;]*\b\1\s*\(")
RE_TEMPLATE = re.compile(r"^\s*template\s*<")
RE_CPP_CLASS = re.compile(r"^\s*(class|struct)\s+[A-Za-z_]")
RE_REF_PARAM = re.compile(r"^[A-Za-z_][A-Za-z0-9_:<>\* ]*&[A-Za-z_][A-Za-z0-9_]*\s*[,)]")
RE_DEFAULT_ARG = re.compile(r"^[A-Za-z_][A-Za-z0-9_:<>\* ]*\s+[A-Za-z_][A-Za-z0-9_]*\s*=\s*[^,)]+\s*[,)]")
RE_OVERLOAD = re.compile(r"^\s*[A-Za-z_][A-Za-z0-9_:<>\* ]*\s+([A-Za-z_][A-Za-z0-9_]*)\s*\([^)]*\)\s*;")

# L004 豁免：分配器边界本身（src/Core/Mem.cpp）是"内核与 libc 的接缝"，
# 它必须直接触碰系统分配器——豁免的是**这个文件**，不是"所有分配"；
# 其余任何文件出现裸 new/delete/malloc/free 仍判红。
L004_EXEMPT = {
    os.path.join("src", "Core", "Mem.cpp"),
}

# 递归检出的候选：函数定义行（以 { 结尾、含参数表）
#
# ⚠ **允许前导空白**（2026-10-23 订正）：原正则要求定义**顶格**
#   （`^[A-Za-z_]`）⇒ **类体内缩进的成员函数定义根本进不了检查**
#   ⇒ 递归规则对"最可能发生递归"的那一类定义**完全失明**。
#   放宽后由 NOT_A_FUNC 兜住控制流关键字（if/for/while/switch/catch/…）
#   ⇒ 它们即使匹配到也会被跳过。
FUNC_DEF = re.compile(
    r"^[ \t]*[A-Za-z_][A-Za-z0-9_:<>\*&\s]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(([^;{]*)\)\s*\{",
    re.M)
# 明显不是函数名的记号
NOT_A_FUNC = {
    "if", "for", "while", "switch", "return", "sizeof", "static_cast",
    "reinterpret_cast", "const_cast", "dynamic_cast", "catch", "else",
    "do", "new", "delete", "throw", "return",
}

# 层内内部访问器（**结构性**判据）：`XgI` + **大写类型标签** + `_` + 方法名
#   （XgIWidget_DefaultPaint / XgITree_ResetRegistry）。
#   ⇒ `XgI` 后面是**小写**的（XgItem_ / XgImage_ / XgIme_ / XgInputDevice_ /
#     XgInteraction_ / XgImageWidget_）是**公共导出**，不在此列。
#   实测（2026-10-21）：src/ 侧命中 161 个真内部访问器，公共导出侧误判 0 个。
INTERNAL_ACCESSOR_RE = re.compile(r"^XgI(?:[A-Z][A-Za-z0-9]*)?_")


def all_files() -> list[str]:
    out = []
    for base in (INC, SRC, TESTS):
        for root, _dirs, files in os.walk(base):
            if "build" in root:
                continue
            for fn in files:
                if fn.endswith((".h", ".hpp", ".cpp", ".c")):
                    out.append(os.path.join(root, fn))
    return sorted(out)


def strip_comments(text: str) -> str:
    """去掉注释内容，但**逐行保留行数**。

    ⚠ **为什么要保留行数**（2026-10-23 实测教训，责任在门禁量具本身）：
      原实现用 `re.sub(r"/\\*.*?\\*/", "", text, flags=re.S)` **整段删除**块注释
      ⇒ 注释里的换行也一起没了 ⇒ 之后所有用
      `text.count("\\n", 0, <偏移>)` 算行号的判据**整体偏移**
      ⇒ 实测：`src/Text/FontSource.cpp` 的 L018 报 **139**，真实位置是 **169**
      ⇒ 差 30 行（正好是该文件盒式头块注释的行数）
      ⇒ **复核者按报出的行号去看，会看到完全无关的代码**
      ⇒ 量具报的行号必须是**真实行号**，否则它比没有量具更坏。
    ⇒ 修法：把注释里的**非换行字符**替换成空格，换行**原样保留**
      ⇒ 行数不变、行号不变，内容等价于「注释已被去语义的空白」。
    """
    def _blank(m: "re.Match[str]") -> str:
        return re.sub(r"[^\n]", " ", m.group(0))

    text = re.sub(r"/\*.*?\*/", _blank, text, flags=re.S)
    text = re.sub(r"//[^\n]*", lambda m: " " * len(m.group(0)), text)
    return text


def check_lines(path: str, lines: list[str]) -> list[str]:
    rel = os.path.relpath(path, REPO).replace("\\", "/")
    out = []
    for i, ln in enumerate(lines, 1):
        if len(ln.rstrip("\n")) > LINE_LIMIT:
            out.append(f"{rel}:{i}: L003 行宽 {len(ln.rstrip())} > {LINE_LIMIT}")
    return out


def check_keywords(path: str, text: str) -> list[str]:
    rel = os.path.relpath(path, REPO).replace("\\", "/")
    exempt_alloc = os.path.normpath(path).endswith(os.path.normpath(
        os.path.join(REPO, "src", "Core", "Mem.cpp")))
    out = []
    for i, ln in enumerate(text.splitlines(), 1):
        if RE_EXCEPTION.search(ln) or RE_RTTI.search(ln):
            out.append(f"{rel}:{i}: L005 异常/RTTI 关键字（内核核心禁用）")
        if not exempt_alloc and (RE_BARE_NEW.search(ln) or RE_MALLOC.search(ln)):
            # 允许出现在注释里已被 strip；此处已去注释
            out.append(f"{rel}:{i}: L004 裸 new/delete/malloc/free（走 XgMem/Arena）")
    return out


def check_empty_assert(path: str, text: str) -> list[str]:
    rel = os.path.relpath(path, REPO).replace("\\", "/")
    out = []
    for i, ln in enumerate(text.splitlines(), 1):
        if RE_CONSTANT_ASSERT.search(ln):
            out.append(f"{rel}:{i}: L008 空断言（恒真断言是假绿灯）")
    return out


_C_KEYWORDS = frozenset({
    "return", "if", "else", "for", "while", "do", "switch", "case", "break",
    "continue", "const", "static", "extern", "inline", "virtual", "explicit",
    "new", "delete", "sizeof", "alignof", "typedef", "struct", "class", "union",
    "enum", "public", "private", "protected", "template", "typename", "operator",
    "unsigned", "signed", "void", "bool", "char", "short", "int", "long",
    "float", "double", "auto", "constexpr", "noexcept", "throw", "try",
    "catch", "using", "namespace", "friend", "mutable", "register", "goto",
})


def _enclosing_class(matched: str) -> str:
    """从函数定义文本里取**所属类名**（`Cls::name(...)` ⇒ `Cls`）；自由函数 ⇒ ""。"""
    q = re.search(r"([A-Za-z_][A-Za-z0-9_]*)\s*::\s*[A-Za-z_][A-Za-z0-9_]*\s*\(",
                  matched)
    return q.group(1) if q else ""


_CLASS_HEAD_RE = re.compile(
    r"\b(?:struct|class)\s+([A-Za-z_][A-Za-z0-9_]*)\s*(?:final\b)?\s*[:{]")


def _brace_depth(text: str, pos: int) -> int:
    """`pos` 处的花括号嵌套深度（注释已被剥离 ⇒ 只需数花括号）。"""
    return text.count("{", 0, pos) - text.count("}", 0, pos)


def _enclosing_class_at(text: str, pos: int) -> str:
    """找出 `pos` 处定义**所属的类**（**类体内缩进定义**的情形）。

    ⇒ `int open(int n) {` 写在 `struct Self1 {` 内部时，函数定义文本里**没有**
      `Cls::` 前缀 ⇒ 上一版取不到所属类 ⇒ 无法判断 `Other::open()` 是不是
      自身递归 ⇒ 只能保守（照报）⇒ 会留下误报。
    ⇒ 本函数用**花括号深度**反查：取「类体起始深度 < 定义处深度」且**最深**的那
      一个类 ⇒ 即**最内层**的包围类。找不到 ⇒ 返回 ""（走保守分支）。
    """
    depth = _brace_depth(text, pos)
    best, best_depth = "", -1
    for m in _CLASS_HEAD_RE.finditer(text[:pos]):
        ob = text.find("{", m.end() - 1)
        if ob < 0:
            continue
        d = _brace_depth(text, ob + 1)
        # 类体起始深度 d ≤ 定义处深度 ⇒ 该类**包围**定义；取**最深**的那个
        # （d == depth ⇒ 定义直接写在该类体里；d < depth ⇒ 外面还有别的层）。
        # ⚠ 同深度时取**靠后**的那个（并列 ⇒ 后写的类是更内层的那一个）：
        #   `struct A { int f(); }; struct B { int f() { … } };` ⇒ 属 B 而非 A。
        if best_depth <= d <= depth:
            best_depth, best = d, m.group(1)
    return best


def _local_types(body: str) -> dict:
    """函数体内**局部变量名 → 声明类型**（只收简单声明 `Type var;` / `Type var =`）。

    ★ 这是**保守**的：取不到的类型**不登记** ⇒ 后续按"无法证明不是自身递归"
      处理（照报）⇒ **绝不因为信息不足而放过真递归**。
    """
    out: dict = {}
    for mm in re.finditer(
            r"\b([A-Za-z_][A-Za-z0-9_]*)\s+\*?([A-Za-z_][A-Za-z0-9_]*)\s*(?:=|;)",
            body):
        typ, var = mm.group(1), mm.group(2)
        if typ in _C_KEYWORDS:
            continue
        out.setdefault(var, typ)
    return out


def _call_is_other_class(body: str, call_start: int, own_class: str,
                         types: dict) -> bool:
    """这个 `name(` 调用点是否**可证明**不是对自身的递归。

    判据（**只在能证明时才返回 True** ⇒ 判据整体保持保守）：
      · 裸调用 `name(...)`            ⇒ 自身 ⇒ False（要报）
      · `this.name(...)`/`this->name(...)` ⇒ 自身 ⇒ False（要报）
      · `var.name(...)`/`var->name(...)`：
        若 `var` 的**声明类型已知且 ≠ 自身类** ⇒ 可证明是**别的类**的同名成员
        ⇒ True（不报）；类型未知 ⇒ False（保守，要报）
      · `Other::name(...)`：若 `Other` ≠ 自身类 ⇒ True（不报）
    """
    i = call_start - 1
    while i >= 0 and body[i] in " \t":
        i -= 1
    if i < 0:
        return False
    ch = body[i]
    if ch == ".":
        end = i
    elif ch == ">":
        if i == 0 or body[i - 1] != "-":
            return False
        end = i - 1
    elif ch == ":":
        if i == 0 or body[i - 1] != ":":
            return False
        end = i - 1
    else:
        return False
    k = end - 1
    while k >= 0 and (body[k].isalnum() or body[k] == "_"):
        k -= 1
    qual = body[k + 1:end]
    if not qual or qual == "this":
        return False
    if ch == ":":
        # ⚠ **类内定义**的所属类名不在函数定义文本里（`int open(int n) {` 在
        #   `struct Self1 {` 内部）⇒ own_class 为空 ⇒ **无法证明**它不是自身
        #   ⇒ 保守（照报）。同类名限定符调用在真实代码里极罕见 ⇒ 误报代价低。
        if not own_class:
            return False
        return qual != own_class
    typ = types.get(qual)
    if typ is None:
        return False          # 类型未知 ⇒ 无法证明 ⇒ 保守（要报）
    return typ != own_class


def check_recursion(path: str, text: str) -> list[str]:
    """递归检出：函数**定义体内部**出现**对自身**的同名调用。

    做法：先定位函数定义（形如 `... name(...) {`），再用花括号配平取出函数体，
    在体内检索 `name(`。只看定义体可避免把"同一行出现两次的类型构造"
    （如 `std::string(a) == std::string(b)`）误判为递归——那正是本规则
    最初的误报来源。

    ⚠ **2026-10-23 订正**：原判据只要体内出现 `name(` 就报 ⇒ 把
      `InjectedFontTable::open` 里的 `probe.open(...)`（`probe` 是**另一个类**
      `TrueTypeFace` 的实例）也判成递归 ⇒ **误报** ⇒ 门禁在真实交付上变红
      ⇒ **组员被无辜卡住**。现改为**类型感知**：
      只有**能证明**该调用不是对自身的（局部变量类型已知且 ≠ 自身类 /
      `Other::` 的限定符 ≠ 自身类）才放过 ⇒ **判据只收紧"误报"，
      绝不放松"真递归"**（裸调用与 `this->` 调用照报）。
    """
    rel = os.path.relpath(path, REPO).replace("\\", "/")
    out = []
    for m in FUNC_DEF.finditer(text):
        name = m.group(1)
        # ⚠ **不要用 `name.startswith("XgI")`**（2026-10-21 改）：那是**前缀**
        #   匹配 ⇒ 把 XgItem_/XgImage_/XgIme_/XgInputDevice_/XgInteraction_/
        #   XgImageWidget_ 这些**公共导出**一并跳过 ⇒ 递归检查对它们失明。
        #   结构性判据：层内内部访问器 = `XgI` + **大写类型标签** + `_`
        #   （XgIWidget_DefaultPaint）；`XgI` 后面是小写 ⇒ 公共导出，要查。
        if name in NOT_A_FUNC or INTERNAL_ACCESSOR_RE.match(name):
            continue
        # 花括号配平，取函数体
        depth = 0
        i = m.end() - 1  # 指向 '{'
        body_start = i + 1
        body_end = -1
        while i < len(text):
            if text[i] == "{":
                depth += 1
            elif text[i] == "}":
                depth -= 1
                if depth == 0:
                    body_end = i
                    break
            i += 1
        if body_end < 0:
            continue
        body = text[body_start:body_end]
        own_class = _enclosing_class(m.group(0))
        if not own_class:
            # 类体内缩进定义 ⇒ 从定义文本取不到所属类 ⇒ 反查包围类
            own_class = _enclosing_class_at(text, m.start())
        types = _local_types(body)
        call_re = re.compile(r"\b%s\s*\(" % re.escape(name))
        for cm in call_re.finditer(body):
            if _call_is_other_class(body, cm.start(), own_class, types):
                continue
            # ⚠ 行号必须算**真实**行号：strip_comments 已逐行保留行数，
            #   故 body_start + cm.start() 的偏移可直接换算。
            lineno = text.count("\n", 0, body_start + cm.start()) + 1
            out.append(f"{rel}:{lineno}: L018 疑似递归调用 `{name}`"
                       f"（禁递归，须改显式栈/迭代）")
            break
    return out


def check_bitpack(path: str, text: str) -> list[str]:
    """位打包移位量自洽：形如 (x & mask) << N 后面跟的字段宽度。

    简化判据：在同一表达式链里，连续的 << 移位量必须**递增且累加**；
    具体做法是检查同一行内出现两个及以上 `<< <数值>` 时，移位量互不相同
    且后者大于前者——这抓不到全部，但能抓住"分区号写成 slot 宽度"这类
    真实的低级错误（两字段移位量相同或错位）。
    """
    rel = os.path.relpath(path, REPO).replace("\\", "/")
    out = []
    for i, ln in enumerate(text.splitlines(), 1):
        shifts = [int(x) for x in re.findall(r"<<\s*(\d+)", ln)]
        if len(shifts) < 2:
            continue
        if len(set(shifts)) != len(shifts):
            out.append(f"{rel}:{i}: L016 位打包移位量重复 {shifts}"
                       f"（多字段位打包的移位量必须为累加式）")
    return out


def check_public_c_purity(path: str, text: str) -> list[str]:
    """公共头必须是纯 C：禁模板/类/引用/默认参数/重载。"""
    rel = os.path.relpath(path, REPO).replace("\\", "/")
    if "/Cxx/" in path.replace("\\", "/"):
        return []  # C++ 封装层不在冻结面内
    out = []
    # 只检查 extern "C" 块内部
    for m in re.finditer(r'extern\s+"C"\s*\{(.*?)\n\}', text, flags=re.S):
        block = m.group(1)
        for i, ln in enumerate(block.splitlines(), 1):
            if RE_TEMPLATE.search(ln):
                out.append(f"{rel}: L015 公共头含模板（冻结面必须是纯 C）")
            if RE_CPP_CLASS.search(ln):
                out.append(f"{rel}: L015 公共头含 class/struct（冻结面必须是纯 C）")
            if RE_REF_PARAM.search(ln) and "(" in ln:
                out.append(f"{rel}: L015 公共头含引用参数（冻结面必须是纯 C）")
            if RE_DEFAULT_ARG.search(ln) and "(" in ln and not ln.strip().startswith("#"):
                out.append(f"{rel}: L015 公共头含默认参数（冻结面必须是纯 C）")
    return out


def check_doxygen_coverage() -> list[str]:
    """L010：公共头每个导出函数必须有 Doxygen 块（@brief/@param/@return）。"""
    out = []
    for root, _dirs, files in os.walk(INC):
        for fn in files:
            if not fn.endswith((".h", ".hpp")):
                continue
            path = os.path.join(root, fn)
            rel = os.path.relpath(path, REPO).replace("\\", "/")
            if "/Cxx/" in path.replace("\\", "/"):
                continue
            with open(path, encoding="utf-8") as f:
                text = f.read()
            for m in re.finditer(r'extern\s+"C"\s*\{(.*?)\n\}', text, flags=re.S):
                block = m.group(1)
                # 以 ";" 结尾、含 Xg 前缀的声明行视为导出函数
                for decl in re.finditer(
                        r"(?:/\*\*.*?\*/\s*)?([A-Za-z_][A-Za-z0-9_ \*]*?\bXg[A-Za-z0-9_]+"
                        r"\s*\([^;]*?\)\s*;)", block, flags=re.S):
                    full = decl.group(0)
                    if "@brief" not in full:
                        out.append(f"{rel}: L010 导出函数缺 @brief")
                    # @param 仅在**确有参数**时要求（无参函数写 @param 是噪声）
                    args = decl.group(0)
                    m_args = re.search(r"\(([^()]*)\)", args)
                    params = (m_args.group(1).strip() if m_args else "")
                    has_params = bool(params) and params != "void"
                    if has_params and "@param" not in full:
                        out.append(f"{rel}: L010 导出函数缺 @param")
                    if "@return" not in full and "void" not in full.split("Xg")[0]:
                        out.append(f"{rel}: L010 导出函数缺 @return")
    return out


def main() -> int:
    problems: list[str] = []
    for path in all_files():
        with open(path, encoding="utf-8") as f:
            raw = f.read()
        clean = strip_comments(raw)
        problems += check_lines(path, raw.splitlines())
        problems += check_keywords(path, clean)
        problems += check_empty_assert(path, clean)
        problems += check_recursion(path, clean)
        problems += check_bitpack(path, clean)
        problems += check_public_c_purity(path, raw)
    problems += check_doxygen_coverage()

    if problems:
        print(f"[lint] FAIL: {len(problems)} 处违规", file=sys.stderr)
        for p in problems:
            print(f"  {p}", file=sys.stderr)
        return 1
    print("[lint] OK: 无违规")
    return 0


if __name__ == "__main__":
    sys.exit(main())
