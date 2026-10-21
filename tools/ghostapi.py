#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁：幽灵 API
#
#  判据：公共头 `extern "C"` 块里声明了 Xg* 导出函数，但 src/ 下**没有同名
#        的实现**。
#
#  为什么必须机器化：XK 曾出现大量"幽灵 API"——公共头有声明、`src/` 无实现，
#  链接期才暴露；而**没有任何门禁喊疼**，因为"头写了实现没跟上"在代码评审里
#  看不出来（评审者默认实现存在）。本门禁把"声明与实现一一对应"变成硬约束。
#
#  例外：Cxx/ 封装层（纯头内联，不产生符号）、内部 `XgI*` 前缀访问器。
#
#  用法：python3 tools/ghostapi.py
# =============================================================================
"""XGUI 幽灵 API 门禁。"""

from __future__ import annotations

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cdecl  # noqa: E402  公共头解析共享库（extern "C" 块的配平扫描）

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")
SRC = os.path.join(REPO, "src")

DECL_RE = re.compile(r"\b(Xg[A-Za-z0-9_]+)\s*\([^;{]*\)\s*;")
#: 函数**定义**：`[返回类型] 名字(形参) {`，**行首锚定**。
#: ⚠ 旧的 `\b(Xg…)\s*\([^;{]*\)\s*\{`（不锚定行首）会被
#:   `if (XgFoo(x)) {` 这类**调用**骗过 —— `[^;{]*` 能跨过第一个 `)`，
#:   于是 `XgFoo(x)) {` 也会命中 ⇒ 把"从没定义过的符号"当成"已实现"。
#:   实测 src/ 里有 173 处 `if (XgXxx(...)) {` 形态的行（今天恰好都另有
#:   真定义，所以没暴露；一旦某个符号只有调用没有定义，就是**假阴性**）。
IMPL_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_ \t*]*?\b(Xg[A-Za-z0-9_]+)\s*\([^;{}]*\)\s*\{",
                     re.M | re.S)

# 内联/纯头函数（无符号）——需在公共头里显式标注
INLINE_MARK = re.compile(r"\bstatic\s+inline\b|\binline\b")

#: 层内内部访问器的**结构性**判据：`XgI` + **大写类型标签** + `_` + 方法名。
#:
#: ⚠ **不要再用 `name.startswith("XgI")`**（2026-10-21 修）：
#:   那是**前缀**匹配 ⇒ 把所有以 "XgI" 开头的**公共导出**一并误杀：
#:     XgImage_*（6）/ XgImageWidget_*（6）/ XgIme_*（7）/
#:     XgInputDevice_*（3）/ XgInteraction_*（8）/ XgItem_*（5）
#:   实测 **35 / 716 ≈ 4.9% 的公共面从不被本门禁核对**（`declared()` 只返回
#:   681 条）——且因为"从不报红"而**无人察觉**：将来任何 `XgIcon_*` /
#:   `XgItem_*` 之类的公共导出都会悄无声息地逃过幽灵检测。
#:
#:   机械核实（2026-10-21）：真正的内部访问器（`XgI<Type>_<Method>`，
#:   如 `XgIWidget_DefaultPaint`）**只存在于 src/**，公共头里 **0 个**；
#:   公共头里那 35 个 `XgI*` 全部**不是**内部访问器（`XgI` 后面是小写）。
#:   ⇒ 本判据在 src/ 侧命中 161 个真内部访问器，在公共头侧**误判 0 个**。
INTERNAL_ACCESSOR_RE = re.compile(r"^XgI(?:[A-Z][A-Za-z0-9]*)?_")


def declared() -> set[str]:
    """公共头里声明的全部导出函数。

    **判据（结构性）**：`declared()` 只扫 `include/`（公共头）⇒
    **公共头里的一切都是公共 API，都必须有实现** ⇒ **不做任何按名字前缀
    的排除**。层内内部访问器**根本不会出现在这里**（它们只在 src/ 里），
    所以"排除内部访问器"这件事**结构上就不需要做**。

    唯一保留的排除是 `inline`（**结构性**：内联函数不产生外部符号，
    不需要 src/ 里有实现；实测当前命中 0 条）。
    """
    out: set[str] = set()
    for root, _dirs, files in os.walk(INC):
        for fn in files:
            if not fn.endswith((".h", ".hpp")):
                continue
            path = os.path.join(root, fn)
            if "/Cxx/" in path.replace("\\", "/"):
                continue
            with open(path, encoding="utf-8") as f:
                text = f.read()
            # ⚠ **必须用配平扫描**（tools/cdecl.py）：旧的正则 `\n\}` 收尾会在
            # 块内**第一个结构体的闭合花括号**处截断 —— 而那个 `}` 就在行首
            # （`} XgAppConfig;`）。后果：本门禁长期只识别到 38 个声明，
            # **幽灵 API 检测形同虚设**且因"从不报红"而无人察觉。
            # cdecl.decls_in_blocks 还顺带排除了**函数指针 typedef**
            # （`typedef XgStatus (*XgFn)(...)`）——它不是函数，没有符号。
            for ret, name, args in cdecl.decls_in_blocks(cdecl.strip_comments(text)):
                if INLINE_MARK.search(ret + " " + name + "(" + args + ")"):
                    continue
                out.add(name)
    return out


def implemented() -> set[str]:
    """src/ 里**真正定义**了的导出函数名。

    判据（结构性）：**行首锚定**的函数定义（`[返回类型] 名字(形参) {`）。
    ⚠ 旧的不锚定正则会被 `if (XgFoo(x)) {` 骗过（`[^;{]*` 跨过第一个 `)`）
    ⇒ 把"只有调用、没有定义"的符号当成已实现（**假阴性**）。
    """
    out: set[str] = set()
    for root, _dirs, files in os.walk(SRC):
        for fn in files:
            if not fn.endswith((".cpp", ".c")):
                continue
            path = os.path.join(root, fn)
            with open(path, encoding="utf-8") as f:
                text = f.read()
            for m in IMPL_RE.finditer(cdecl.strip_comments(text)):
                out.add(m.group(1))
    return out


def internal_leaks() -> list[tuple[str, str]]:
    """公共头里出现了**层内内部访问器** ⇒ 内部实现泄漏进公共面。

    这**不是**幽灵 API，而是**另一个缺陷**：内部访问器按约定只该活在
    src/ 里；一旦被写进公共头，它就成了**公共 ABI**（插件可调用），
    而它的语义是内部实现细节。

    机械核实（2026-10-21）：当前公共头里的内部访问器 = **0 个**
    （`XgI` 后面是大写类型标签的才是内部访问器；`XgItem_` / `XgImage_` /
    `XgIme_` / `XgInputDevice_` / `XgInteraction_` / `XgImageWidget_`
    后面是小写 ⇒ 公共导出）。
    ⇒ 本列表**当前为空**；一旦有人往公共头里塞内部访问器，这里会报出来。
    """
    out: list[tuple[str, str]] = []
    for root, _dirs, files in os.walk(INC):
        for fn in files:
            if not fn.endswith((".h", ".hpp")):
                continue
            path = os.path.join(root, fn)
            if "/Cxx/" in path.replace("\\", "/"):
                continue
            with open(path, encoding="utf-8") as f:
                text = f.read()
            for _ret, name, _args in cdecl.decls_in_blocks(cdecl.strip_comments(text)):
                if INTERNAL_ACCESSOR_RE.match(name):
                    out.append((os.path.relpath(path, INC).replace("\\", "/"), name))
    return sorted(out)


def main() -> int:
    decl = declared()
    impl = implemented()
    missing = sorted(decl - impl)
    leaks = internal_leaks()
    if leaks:
        print(f"[ghostapi] FAIL: {len(leaks)} 个**层内内部访问器泄漏进公共面**",
              file=sys.stderr)
        for rel, name in leaks:
            print(f"  {rel}  {name}", file=sys.stderr)
        print("[ghostapi] 内部访问器按约定只该活在 src/ 里；写进公共头就等于"
              "把它变成**公共 ABI**（插件可调用），而它的语义是内部实现细节。",
              file=sys.stderr)
        return 1
    if missing:
        print(f"[ghostapi] FAIL: {len(missing)} 个幽灵 API（公共头有声明、src 无实现）",
              file=sys.stderr)
        for name in missing:
            print(f"  {name}", file=sys.stderr)
        print("[ghostapi] 骨架期实现请返回 XG_NOT_IMPLEMENTED（MILD），"
              "**绝不返回伪成功**。", file=sys.stderr)
        return 1
    print(f"[ghostapi] OK: 无幽灵 API（声明 {len(decl)} / 实现 {len(impl)}）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
