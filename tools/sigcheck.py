#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G-1：签名对账（公共头声明 vs src/ 实现定义）
#
#  判据：公共头里声明的**函数签名**（返回值类型 + 每个形参的类型）与 `src/`
#        下的**函数定义签名**必须逐项一致；不一致 ⇒ 判红，并**指名**
#        是"哪个头、哪个函数、哪一处、哪一边不一样"。
#
#  为什么要这条门禁（A-051 F-04 的机器化落点）：
#    **链接能过，但参数语义错位的缺陷，编译器发现不了。**
#    例：头里 `int32_t a, int32_t b`，实现里写成 `int64_t a` ——
#        C++ 的**函数重载**规则让 `int64_t` 版本成为另一个重载；
#        若实现被 `extern "C"` 包住（或调用方按 C 链接），链接期照样过，
#        但调用方传 4 字节、实现读 8 字节 ⇒ **静默读到栈上垃圾**。
#        更常见的是：头写 `const char* text`，实现写成 `char* text` ——
#        链接过、行为错（实现可以改写调用方的只读缓冲）。
#    ⇒ 「已声明」与「已实现」必须**逐签名**对账，而不是"函数名存在即可"。
#
#  归一规则见 tools/sigparse.py 顶部（R1–R7，显式实现）：
#    R1 数组形参退化指针 / R2 顶层 const 忽略、指向物 const 保留 /
#    R3 typedef 链展开（`XgHandle` ≡ `uint64_t`）/ R4 空白归一 /
#    R5 `void` 形参表 ≡ 空表 / R6 返回类型同规则 / R7 不做跨类型族等价化。
#
#  用法：python3 tools/sigcheck.py
#  退出码：0 = 全部一致；1 = 有签名不一致（门禁判红）。
# =============================================================================
"""XGUI 门禁 G-1：头声明 vs 实现定义的签名对账。"""

from __future__ import annotations

import collections
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sigparse as sp  # noqa: E402  签名解析共享库（归一规则集中在这里）


def describe_diff(h: dict, g: dict) -> list[str]:
    """指名"哪一处不一致"（返回人类可读的差异行）。"""
    out: list[str] = []
    if h["ret"] != g["ret"]:
        out.append("返回值类型：头 `%s` ≠ 实现 `%s`（头原文 `%s` / 实现原文 `%s`）"
                   % (h["ret"], g["ret"], h["raw_ret"], g["raw_ret"]))
    if len(h["params"]) != len(g["params"]):
        out.append("形参**个数**：头 %d 个 ≠ 实现 %d 个（头 `%s` / 实现 `%s`）"
                   % (len(h["params"]), len(g["params"]),
                      h["raw_params"], g["raw_params"]))
    else:
        for i, (a, b) in enumerate(zip(h["params"], g["params"]), 1):
            if a != b:
                out.append("第 %d 个形参类型：头 `%s` ≠ 实现 `%s`" % (i, a, b))
    return out


def main() -> int:
    hdrs = sp.public_headers()
    tmap = sp.typedef_map([sp.strip_comments_keep_lines(t) for _r, t in hdrs])

    decls = sp.header_decls()
    defs = sp.src_defs(tmap)

    by_name: dict[str, list[dict]] = collections.defaultdict(list)
    for d in defs:
        by_name[d["name"]].append(d)

    problems: list[tuple[dict, dict, list[str]]] = []
    no_impl: list[dict] = []
    for h in decls:
        got = by_name.get(h["name"])
        if not got:
            no_impl.append(h)
            continue
        for g in got:
            diff = describe_diff(h, g)
            if diff:
                problems.append((h, g, diff))

    # 头里没声明、但 src 里定义了并导出符号的（内部辅助函数泄漏到 ABI 面）
    declared = {h["name"] for h in decls}
    src_only = sorted({d["name"] for d in defs} - declared)

    if problems:
        print("[sigcheck] FAIL: %d 处「头声明签名」与「实现定义签名」不一致"
              % len(problems), file=sys.stderr)
        for h, g, diff in problems:
            print("  %s:%d  %s" % (h["header"], h["line"], h["name"]), file=sys.stderr)
            print("      头: %s %s(%s)" % (h["raw_ret"], h["name"], h["raw_params"]),
                  file=sys.stderr)
            print("      实: %s:%d  %s %s(%s)"
                  % (g["src"], g["line"], g["raw_ret"], g["name"], g["raw_params"]),
                  file=sys.stderr)
            for d in diff:
                print("      差异: %s" % d, file=sys.stderr)
        print("[sigcheck] 公共头是契约：改实现去对齐头（**不要**改头的语义）。",
              file=sys.stderr)
        return 1

    print("[sigcheck] OK: 头声明与实现定义逐签名一致"
          "（头声明 %d / 实现定义 %d / 头有声明但实现缺失 %d）"
          % (len(decls), len(defs), len(no_impl)))
    if no_impl:
        print("[sigcheck] INFO: %d 个公共头声明暂未在 src/ 找到定义（幽灵 API，"
              "由 G-幽灵 门禁负责）" % len(no_impl))
    if src_only:
        print("[sigcheck] INFO: %d 个 src 符号未在公共头声明（内部辅助；"
              "含 XgI* 内部访问器约定）" % len(src_only))
    return 0


if __name__ == "__main__":
    sys.exit(main())
