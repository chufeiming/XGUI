#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G-3：公共头内重复定义
#
#  判据：公共头里**同一个符号被定义两次** ⇒ 判红，并指名是"哪个头、哪个符号、
#        哪两行"。
#
#  为什么要这条门禁（A-051 F-07）：
#    **ABI 快照门禁对重复定义是不可见的**——它用**集合比较**
#    （`old_set` vs `new_set`），而重复定义的两条记录**值完全相同** ⇒
#    集合里只有一份 ⇒ 漂移检测看不见它。
#    实测：`Status.h` 的 A11y 段有 202/203 与 204/205 **完全重复**的一对，
#    而 ABI 快照 2532 条里只有 2530 个唯一值——**门禁全绿，缺陷就在里面**。
#
#  「定义」的界定（显式，不靠猜）：
#    MACRO   宏定义（`#define NAME`）
#    TYPEDEF 类型别名（`typedef … NAME;`，含函数指针 typedef）
#    TAG     struct / union / enum 标签
#    ENUMER  枚举成员常量
#    FUNC    函数名
#  ⇒ 同一头里同一个名字出现两次 ⇒ 判红。
#
#  **例外**：`tools/gate-exceptions.txt` 里登记的存量（`KIND=DUP`）
#  ⇒ **显式列出**（看得见）但**不判红**。
#
#  用法：python3 tools/dupcheck.py
#  退出码：0 = 无重复定义；1 = 有（门禁判红）。
# =============================================================================
"""XGUI 门禁 G-3：公共头内重复定义。"""

from __future__ import annotations

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gateexc  # noqa: E402  例外登记表读取器
import sigparse as sp  # noqa: E402  公共头解析共享库


def main() -> int:
    inv = sp.identifier_inventory()
    excs = gateexc.load()

    problems: list[tuple[str, str, list[tuple[str, int]]]] = []
    excepted: list[tuple[str, str, list[tuple[str, int]], gateexc.Exception]] = []

    for (kind, name), locs in sorted(inv.items()):
        if len(locs) < 2:
            continue
        headers = {h for h, _l, _i in locs}
        if len(headers) != 1:
            continue                      # 跨头同名归 G-4 跨层同名门禁管
        header = locs[0][0]
        hits = [(h, i) for h, _l, i in locs]
        entry = (kind, name, hits)
        match = next((e for e in excs
                      if e.matches(gateexc.KIND_DUP, name, header, header)), None)
        if match is not None:
            excepted.append(entry + (match,))
        else:
            problems.append(entry)

    for kind, name, hits, e in excepted:
        print("[dupcheck] 已登记例外（不计红）：%s `%s` 在 %s 的 %s 行重复 —— %s"
              % (kind, name, hits[0][0],
                 "、".join(str(i) for _h, i in hits), e.ticket))

    if problems:
        print("[dupcheck] FAIL: %d 处「公共头内同名符号被定义两次」"
              % len(problems), file=sys.stderr)
        for kind, name, hits in problems:
            print("  %s `%s`：%s 第 %s 行"
                  % (kind, name, hits[0][0],
                     "、".join(str(i) for _h, i in hits)), file=sys.stderr)
        print("[dupcheck] 公共头是契约：重复定义会让「同名不同值」变成「同名同值」"
              "——**值相同更危险**，因为 ABI 门禁用集合比较，对它不可见。",
              file=sys.stderr)
        return 1

    print("[dupcheck] OK: 公共头内无重复定义"
          "（已登记例外 %d 条）" % len(excepted))
    return 0


if __name__ == "__main__":
    sys.exit(main())
