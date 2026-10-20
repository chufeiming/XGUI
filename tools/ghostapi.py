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
IMPL_RE = re.compile(r"\b(Xg[A-Za-z0-9_]+)\s*\([^;{]*\)\s*\{")

# 内联/纯头函数（无符号）——需在公共头里显式标注
INLINE_MARK = re.compile(r"\bstatic\s+inline\b|\binline\b")


def declared() -> set[str]:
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
            for ret, name, args in cdecl.decls_in_blocks(text):
                if name.startswith("XgI"):
                    continue
                if INLINE_MARK.search(ret + " " + name + "(" + args + ")"):
                    continue
                out.add(name)
    return out


def implemented() -> set[str]:
    out: set[str] = set()
    for root, _dirs, files in os.walk(SRC):
        for fn in files:
            if not fn.endswith((".cpp", ".c")):
                continue
            path = os.path.join(root, fn)
            with open(path, encoding="utf-8") as f:
                text = f.read()
            for m in IMPL_RE.finditer(text):
                out.add(m.group(1))
    return out


def main() -> int:
    decl = declared()
    impl = implemented()
    missing = sorted(decl - impl)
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
