#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁：死选项（写了从不读）
#
#  判据：公共头里 `*Opts` 结构体的某个字段，在 src/ 中**从未被读取**。
#
#  为什么重要：GUI 内核的选项结构体是"能力开关"的载体。字段写了不读，等于
#  宿主以为该选项生效、实际被静默忽略——这是最难排查的一类 API 缺陷
#  （"我明明设了这个选项！"）。Qt 的 `*Options` 就有大量这类字段。
#
#  用法：python3 tools/deadopts.py
# =============================================================================
"""XGUI 死选项门禁。"""

from __future__ import annotations

import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")
SRC = os.path.join(REPO, "src")

OPTS_STRUCT = re.compile(r"typedef\s+struct\s+([A-Za-z0-9_]*Opts)\s*\{(.*?)\}\s*([A-Za-z0-9_]+)?\s*;",
                          re.S)
FIELD = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[[^\]]*\])?\s*;")


def opts_fields() -> dict[str, set[str]]:
    out: dict[str, set[str]] = {}
    for root, _dirs, files in os.walk(INC):
        for fn in files:
            if not fn.endswith((".h", ".hpp")):
                continue
            path = os.path.join(root, fn)
            if "/Cxx/" in path.replace("\\", "/"):
                continue
            with open(path, encoding="utf-8") as f:
                text = f.read()
            text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
            for m in OPTS_STRUCT.finditer(text):
                name = m.group(1)
                body = m.group(2)
                fields = set()
                for fm in FIELD.finditer(body):
                    fname = fm.group(1)
                    if fname in ("struct", "union", "int32_t", "uint32_t", "int64_t",
                                 "uint64_t", "double", "float", "bool", "void"):
                        continue
                    fields.add(fname)
                if fields:
                    out[name] = fields
    return out


def src_text() -> str:
    buf = []
    for root, _dirs, files in os.walk(SRC):
        for fn in files:
            if fn.endswith((".cpp", ".c", ".h", ".hpp")):
                with open(os.path.join(root, fn), encoding="utf-8") as f:
                    buf.append(f.read())
    return "\n".join(buf)


def main() -> int:
    opts = opts_fields()
    if not opts:
        print("[deadopts] OK: 当前无 *Opts 结构体（尚无死选项可查）")
        return 0
    text = src_text()
    problems = []
    for struct, fields in sorted(opts.items()):
        for field in sorted(fields):
            # 读模式：`opts->field` / `opts.field` / `->field` / `.field`
            pat = re.compile(r"(?:->|\.)\s*%s\b" % re.escape(field))
            if not pat.search(text):
                problems.append(f"{struct}.{field}")
    if problems:
        print(f"[deadopts] FAIL: {len(problems)} 个死选项（公共头有字段、src 从未读取）",
              file=sys.stderr)
        for p in problems:
            print(f"  {p}", file=sys.stderr)
        print("[deadopts] 要么实现它，要么从公共头删除——"
              "**留着不读等于骗宿主**。", file=sys.stderr)
        return 1
    print(f"[deadopts] OK: 无死选项（检查 {len(opts)} 个 *Opts 结构）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
