#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G-5：真实实现 vs 骨架桩（每层覆盖率）
#
#  判据：把公共头的每个导出函数分成三类——
#            · **真实实现**：在**非** src/Stubs/ 的实现文件里有定义，
#              且函数体**不是** `return XG_NOT_IMPLEMENTED;`
#            · **骨架桩**：定义在 src/Stubs/ 里，或函数体形如
#              `return XG_NOT_IMPLEMENTED;`
#            · **未实现**：公共头有声明，src/ 无任何定义（幽灵 API）
#        并给出**每层的真实实现覆盖率**。
#
#  为什么要这条门禁（A-051 F-06）：
#    **"真实实现"与"骨架桩"不可区分** ⇒ Text/Input/Shell/App 四层
#    "看起来已实现"（`ghostapi` 看不见桩，因为桩**就是**实现）。
#    而骨架期的纪律恰恰是"桩必须返回 `XG_NOT_IMPLEMENTED`（MILD 级），
#    **绝不返回伪成功**" ⇒ 桩**不是缺陷**，但**桩冒充真实现**是缺陷。
#
#  桩的识别（按优先级，**用脚本实测**，不靠文件名猜）：
#    ① 桩集中在 `src/Stubs/<layer>_stubs.cpp`；
#    ② 函数体形如 `return XG_NOT_IMPLEMENTED;`。
#  ⇒ 判红条件：**伪实现** —— 桩却写在**非** src/Stubs/ 的实现文件里
#    （这类文件在目录视图里"看起来已实现"，实则一行没干）。
#    已登记存量见 `tools/gate-exceptions.txt`（`KIND=FAKEIMPL`）。
#
#  用法：python3 tools/implcheck.py            # 覆盖率表 + 仍是桩的导出清单
#        python3 tools/implcheck.py --layers   # 只出覆盖率表
#  退出码：0 = 无伪实现；1 = 有伪实现（门禁判红）。
# =============================================================================
"""XGUI 门禁 G-5：真实实现 vs 骨架桩覆盖率。"""

from __future__ import annotations

import collections
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gateexc  # noqa: E402  例外登记表读取器
import sigparse as sp  # noqa: E402  公共头/src 解析共享库

LAYER_ORDER = ("Core", "Platform", "Draw", "Text", "Render",
               "Input", "Layout", "Widget", "Shell", "App")


def main() -> int:
    argv = sys.argv[1:]
    hdrs = sp.public_headers()
    tmap = sp.typedef_map([sp.strip_comments_keep_lines(t) for _r, t in hdrs])

    decls = sp.header_decls()
    defs = sp.src_defs(tmap)
    excs = gateexc.load()

    by_name: dict[str, list[dict]] = collections.defaultdict(list)
    for d in defs:
        by_name[d["name"]].append(d)

    # ── 逐个导出分类 ────────────────────────────────────────────────────
    stats: dict[str, dict] = {
        k: {"export": 0, "real": 0, "stub": 0, "missing": 0, "stubs": []}
        for k in LAYER_ORDER
    }
    stats["(伞头)"] = {"export": 0, "real": 0, "stub": 0, "missing": 0, "stubs": []}

    fake_impls: list[tuple[dict, gateexc.Exception | None]] = []

    for h in decls:
        layer = h["layer"]
        if layer not in stats:
            stats[layer] = {"export": 0, "real": 0, "stub": 0, "missing": 0, "stubs": []}
        st = stats[layer]
        st["export"] += 1

        got = by_name.get(h["name"], [])
        # 真实实现：定义在**非** src/Stubs/ 的文件里，且函数体**不是**桩
        reals = [d for d in got
                 if not d["in_stub_dir"] and not sp.is_stub_body(d["body"])]
        # 伪实现：定义在**非** src/Stubs/ 的文件里，但函数体**是**桩
        fakes = [d for d in got
                 if not d["in_stub_dir"] and sp.is_stub_body(d["body"])]
        if reals:
            st["real"] += 1
        elif got:
            st["stub"] += 1
            st["stubs"].append(h["name"])
        else:
            st["missing"] += 1
        # 伪实现检查**独立于分类**（哪怕同一个导出在别处有真实现，
        # 这个文件里的桩仍然是"冒充真实现"）
        for d in fakes:
            match = next((e for e in excs
                          if e.matches(gateexc.KIND_FAKEIMPL, h["name"], d["src"])),
                         None)
            fake_impls.append((d, match))

    # ── 覆盖率表 ────────────────────────────────────────────────────────
    print("[implcheck] 每层真实实现覆盖率")
    print("  %-10s %6s %8s %8s %8s %10s"
          % ("层", "导出", "真实实现", "骨架桩", "未实现", "真实实现覆盖率"))
    tot = {"export": 0, "real": 0, "stub": 0, "missing": 0}
    for layer in list(LAYER_ORDER) + ["(伞头)"]:
        st = stats.get(layer)
        if not st or st["export"] == 0:
            continue
        for k in tot:
            tot[k] += st[k]
        pct = (100.0 * st["real"] / st["export"]) if st["export"] else 0.0
        print("  %-10s %6d %8d %8d %8d %9.1f%%"
              % (layer, st["export"], st["real"], st["stub"], st["missing"], pct))
    pct = (100.0 * tot["real"] / tot["export"]) if tot["export"] else 0.0
    print("  %-10s %6d %8d %8d %8d %9.1f%%"
          % ("合计", tot["export"], tot["real"], tot["stub"], tot["missing"], pct))

    # ── 仍是桩的导出清单（排兵依据） ────────────────────────────────────
    if "--layers" not in argv:
        print("\n[implcheck] 仍是骨架桩的导出（按层；这是下一批排兵的依据）：")
        for layer in list(LAYER_ORDER) + ["(伞头)"]:
            st = stats.get(layer)
            if not st or not st["stubs"]:
                continue
            names = sorted(st["stubs"])
            print("  L%-9s %3d 个：%s"
                  % (layer, len(names), ", ".join(names)))

    # ── 伪实现判红 ──────────────────────────────────────────────────────
    unexcepted = [(d, e) for d, e in fake_impls if e is None]
    for d, e in fake_impls:
        if e is not None:
            print("[implcheck] 已登记例外（不计红）：`%s` 的桩写在 %s:%d —— %s"
                  % (d["name"], d["src"], d["line"], e.ticket))

    sys.stdout.flush()      # 报告先落 stdout，判红信息再落 stderr（免得串行错位）
    if unexcepted:
        print("[implcheck] FAIL: %d 处**伪实现**（骨架期桩写在非 src/Stubs/ 的"
              "实现文件里 ⇒ 该文件在目录视图里\"看起来已实现\"，实则一行没干）"
              % len(unexcepted), file=sys.stderr)
        for d, _e in unexcepted:
            print("  %s:%d  %s  ← 函数体是 `return XG_NOT_IMPLEMENTED;`"
                  % (d["src"], d["line"], d["name"]), file=sys.stderr)
        print("[implcheck] 骨架期的桩**不是缺陷**（纪律要求桩返回 "
              "XG_NOT_IMPLEMENTED，绝不伪成功）；缺陷是**桩冒充真实现**。",
              file=sys.stderr)
        return 1

    print("\n[implcheck] OK: 无伪实现（桩全部待在 src/Stubs/ 里）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
