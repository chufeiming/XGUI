#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G-4：跨层同名
#
#  判据：**不同层**的公共头里出现**同名同形**的标识符（类型名、枚举名、
#        函数名、宏）⇒ 判红，并**指名冲突双方**（层 + 头 + 行号）。
#
#  为什么要这条门禁（A-051 F-01 / F-02 的结构性落点）：
#    跨层同名**在单头编译时完全看不出来**——每个头单独编译都过；
#    只有当**两个头被同时 include**（或同一层依赖链把它们拉到一起）时，
#    编译器才报 `redeclaration of 'enum X'` / `conflicting types`。
#    ⇒ 而"同时 include"在真实工程里**必然发生**（伞头聚合全部公共头）。
#    实测两例 P0：`XgTextDirection`（L3/L9，值域还不同）、
#    `XG_RESOURCE_IMAGE`（L9/L4）——**都是硬编译错误**，且台账零登记。
#
#  「同名同形」的界定：同一个标识符名字，在两个不同层的公共头里
#  **以同一种种类**出现（类型名/枚举名/函数名/宏）⇒ 冲突。
#  同名但**不同种类**（一处是宏、一处是类型）同样是 C 的普通标识符命名空间
#  冲突（宏会吃掉后面的 typedef）⇒ 同样判红，但报告里会写明两边种类不同。
#
#  **例外**：`tools/gate-exceptions.txt` 里登记的存量（`KIND=CROSS`）
#  ⇒ **显式列出**（看得见）但**不判红**。
#
#  用法：python3 tools/crosscheck.py
#  退出码：0 = 无跨层同名；1 = 有（门禁判红）。
# =============================================================================
"""XGUI 门禁 G-4：跨层同名。"""

from __future__ import annotations

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gateexc  # noqa: E402  例外登记表读取器
import sigparse as sp  # noqa: E402  公共头解析共享库


def main() -> int:
    inv = sp.identifier_inventory()
    excs = gateexc.load()

    problems: list[tuple[str, str, list[tuple[str, str, int]]]] = []
    excepted: list[tuple[str, str, list[tuple[str, str, int]], gateexc.Exception]] = []

    for (kind, name), locs in sorted(inv.items()):
        if len(locs) < 2:
            continue
        layers = {l for _h, l, _i in locs}
        if len(layers) < 2:
            continue                      # 同层同名不归本门禁管
        entry = (kind, name, locs)
        match = next((e for e in excs
                      if e.matches(gateexc.KIND_CROSS, name,
                                   locs[0][0], locs[1][0])), None)
        if match is not None:
            excepted.append(entry + (match,))
        else:
            problems.append(entry)

    for kind, name, locs, e in excepted:
        where = "；".join("L%s %s:%d" % (l, h, i) for h, l, i in locs)
        print("[crosscheck] 已登记例外（不计红）：%s `%s` 跨层同名 —— %s（%s）"
              % (kind, name, where, e.ticket))

    if problems:
        print("[crosscheck] FAIL: %d 处「不同层的公共头里同名同形」"
              % len(problems), file=sys.stderr)
        for kind, name, locs in problems:
            print("  %s `%s`：" % (kind, name), file=sys.stderr)
            for h, l, i in locs:
                print("      L%-9s %s:%d" % (l, h, i), file=sys.stderr)
        print("[crosscheck] 跨层同名**在单头编译时看不出来**（每个头单独编译都过），"
              "只有同时 include 才炸 ⇒ 伞头聚合全部公共头时必然炸。",
              file=sys.stderr)
        return 1

    print("[crosscheck] OK: 无跨层同名（已登记例外 %d 条）" % len(excepted))
    return 0


if __name__ == "__main__":
    sys.exit(main())
