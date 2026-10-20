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
BASELINE = os.path.join(REPO, "tools", "deadopts-baseline.txt")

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
            # 读模式：`opts->field` / `opts.field`
            pat = re.compile(r"(?:->|\.)\s*%s\b" % re.escape(field))
            if not pat.search(text):
                problems.append(f"{struct}.{field}")

    # 基线机制：骨架期的"已声明未读取"是**已知且合理**的（实现尚未落地），
    # 但它不能成为常态。故用基线文件登记**当前**的存量，新增项才判红——
    # 这与 XK 的 deadopts-baseline.txt 同一思路。
    known: set[str] = set()
    if os.path.exists(BASELINE):
        with open(BASELINE, encoding="utf-8") as f:
            known = {ln.strip() for ln in f if ln.strip() and not ln.startswith("#")}

    if "--record" in sys.argv:
        with open(BASELINE, "w", encoding="utf-8", newline="\n") as f:
            f.write("# XGUI 死选项基线：骨架期已声明未读取的存量登记。\n")
            f.write("# 新增项（不在本表内）即为门禁判红对象。\n")
            f.write("# 格式：<结构体>.<字段>\n")
            for p in sorted(problems):
                f.write(p + "\n")
        print(f"[deadopts] 基线已记录：{BASELINE}（{len(problems)} 项）")
        return 0

    new = [p for p in problems if p not in known]
    stale = [p for p in known if p not in problems]

    if stale:
        print(f"[deadopts] 基线中有 {len(stale)} 项已不再死（可从基线移除）：")
        for p in sorted(stale)[:20]:
            print(f"    {p}")

    if new:
        print(f"[deadopts] FAIL: {len(new)} 个新增死选项（公共头有字段、src 从未读取）",
              file=sys.stderr)
        for p in sorted(new):
            print(f"  {p}", file=sys.stderr)
        print("[deadopts] 要么实现它，要么从公共头删除——"
              "**留着不读等于骗宿主**。", file=sys.stderr)
        print("[deadopts] 若确属骨架期存量，请运行 "
              "`python3 tools/deadopts.py --record` 更新基线。", file=sys.stderr)
        return 1
    print(f"[deadopts] OK: 无新增死选项（存量 {len(problems)} 项已在基线登记）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
