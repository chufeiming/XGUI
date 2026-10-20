#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁：接口标识符一致性
#
#  两条判据：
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

    if problems or conflicts:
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
        return 1

    print(f"[ifacecheck] OK: 设计文档标识符全部可解析且无值冲突"
          f"（公共头 {len(headers)} 个 / 契约文档 {len(contract_files)} 篇"
          f" / 台账豁免 {len(doc_files) - len(contract_files)} 篇）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
