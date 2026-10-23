#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G5：ABI 快照
#
#  用途：从 include/XGUI 提取四类契约生成快照，与基线逐字节比对，漂移即红。
#
#  契约四类（注释**不进快照**——避免无关文字改动造成假失败）：
#      MACRO   XG_ 前缀的常量宏
#      ENUM    枚举名 + 枚举值（值即 ABI）
#      STRUCT  结构体名 + 字段名 + 字段偏移
#      FUNC    函数名 + 完整签名
#
#  基线路径由 XGUI_VERSION_* 宏推导，不手写——手写的基线路径会与版本漂移，
#  而漂移的基线等于没有基线。
#
#  用法：
#      python3 tools/abi.py --snapshot     # 生成基线（入库）
#      python3 tools/abi.py --check        # 与基线比对（门禁）
# =============================================================================
"""XGUI ABI 快照门禁。"""

from __future__ import annotations

import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cdecl  # noqa: E402  公共头解析共享库（extern "C" 块的配平扫描）

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")
ABI_DIR = os.path.join(REPO, "docs", "ABI")


# ── 版本号推导（与 XGUI.h 的宏保持同步） ──────────────────────────────────
def read_version() -> tuple[int, int, int]:
    hdr = os.path.join(INC, "XGUI", "XGUI.h")
    out = [0, 0, 0]
    with open(hdr, encoding="utf-8") as f:
        text = f.read()
    for i, key in enumerate(("MAJOR", "MINOR", "PATCH")):
        m = re.search(r"#define\s+XGUI_VERSION_%s\s+(\d+)" % key, text)
        if m:
            out[i] = int(m.group(1))
    return out[0], out[1], out[2]


def public_headers() -> list[str]:
    result = []
    for root, _dirs, files in os.walk(INC):
        for fn in files:
            if fn.endswith((".h", ".hpp")):
                result.append(os.path.join(root, fn))
    return sorted(result)


# ── 提取器 ────────────────────────────────────────────────────────────────
def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def extract_macros(text: str) -> list[str]:
    out = []
    for m in re.finditer(r"^\s*#define\s+(XG_[A-Za-z0-9_]+)([^\n]*)", text, flags=re.M):
        name, body = m.group(1), " ".join(m.group(2).split())
        # 守卫宏（_H 结尾）与函数宏的展开体不计入 ABI
        if name.endswith("_H"):
            continue
        out.append(f"MACRO\t{name}\t{body}")
    return out


def extract_enums(text: str) -> list[str]:
    out = []
    for m in re.finditer(r"typedef\s+enum\s+([A-Za-z0-9_]+)?\s*\{(.*?)\}\s*([A-Za-z0-9_]+)?\s*;",
                         text, flags=re.S):
        name = m.group(1) or m.group(3) or "<anonymous>"
        body = m.group(2)
        body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
        for em in re.finditer(r"([A-Za-z0-9_]+)\s*=\s*([^,}\n]+)", body):
            val = em.group(2).strip()
            val = re.sub(r"\(.*\)", "", val).strip()  # 去掉 XG_MAKE_STATUS(...) 展开
            out.append(f"ENUM\t{name}\t{em.group(1)}\t{val}")
    return out


def extract_structs(text: str) -> list[str]:
    out = []
    for m in re.finditer(r"typedef\s+struct\s+([A-Za-z0-9_]+)?\s*\{(.*?)\}\s*([A-Za-z0-9_]+)?\s*;",
                         text, flags=re.S):
        name = m.group(3) or m.group(1) or "<anonymous>"
        body = m.group(2)
        body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
        for fm in re.finditer(r"([A-Za-z0-9_]+)\s+([A-Za-z0-9_*\s]+?)\s*;", body):
            ftype = " ".join(fm.group(2).split())
            if ftype in ("struct", "union"):
                continue
            out.append(f"STRUCT\t{name}\t{fm.group(1)}\t{ftype}")
    return out


# ── 函数声明抽取 ───────────────────────────────────────────────────────────
# 判据：抽出来的必须是**函数**（有形参列表的函数声明），不是**函数指针类型**。
#
# ⚠ **函数指针 typedef 必须排除**（A-051 F-07 同源缺陷，2026-10-21 修）：
#   形态是 `typedef <返回类型> (*<名字>)(<形参>);` —— 它定义的是一个
#   **类型**，编译后**不产生任何符号**（`nm` 确认）。
#   但旧正则 `^[A-Za-z_][A-Za-z0-9_ \*]*?\b(Xg[A-Za-z0-9_]+)\s*\(([^;]*?)\)\s*;`
#   会在**返回类型名**处命中（`XgStatus` / `XgDispatchResult` 都以 `Xg` 开头），
#   把函数指针 typedef 记成"导出函数"。
#   ⇒ 实测污染 **17 条** FUNC 记录（L3 Draw 3 条 / L5 Input 1 条 / L7 Widget 13 条），
#     其中 L5 Input 层的导出数被虚报为 **48**（真实值 **47**）。
#
# 排除方式（显式两条，任一命中即判为"类型"而非"函数"）：
#   ① 声明文本含 `typedef`；
#   ② 声明符形如 `(*名字)`（裸函数指针声明，即使没写 typedef）。
FUNC_DECL_RE = re.compile(
    r"^([A-Za-z_][A-Za-z0-9_ \*]*?)\b(Xg[A-Za-z0-9_]+)\s*\(([^;{]*?)\)\s*;",
    re.M | re.S)
FUNC_PTR_RE = re.compile(r"\(\s*\*\s*[A-Za-z_][A-Za-z0-9_]*\s*\)")


def is_function_pointer_type(decl: str) -> bool:
    """判断一条声明文本是不是**函数指针类型**（而不是函数）。"""
    if "typedef" in decl:
        return True
    return bool(FUNC_PTR_RE.search(decl))


def extract_funcs(text: str) -> list[str]:
    out = []
    # 只取 extern "C" 块内的声明（公共 ABI 面）；Cxx/ 目录另行跳过
    #
    # ⚠ **必须用配平扫描**（tools/cdecl.py）：旧的正则
    #   `extern\s+"C"\s*\{(.*?)\n\}` 会在块内**第一个结构体/枚举的闭合花括号**
    #   处截断 —— 那行就在行首（`} XgViewStats;`）⇒ 该结构体**之后**的所有
    #   函数声明全部丢失。本次实测：72 个公共头只提取到 54 条 FUNC 记录
    #   （控件层几乎为零）——ABI 门禁对"函数签名"这一类形同虚设。
    #   ghostapi.py 与 gen_stubs.py 早已改用配平扫描，abi.py 是最后一处漏网。
    for block in cdecl.extern_c_blocks(text):
        for fm in FUNC_DECL_RE.finditer(block):
            decl = " ".join(fm.group(0).split())
            if is_function_pointer_type(decl):
                continue  # 函数指针 typedef 是**类型**，无符号 ⇒ 不计为导出函数
            args = " ".join(fm.group(3).split())
            out.append(f"FUNC\t{fm.group(2)}\t{args}")
    return out


def build_snapshot() -> list[str]:
    lines: list[str] = []
    for path in public_headers():
        rel = os.path.relpath(path, INC).replace("\\", "/")
        if rel.startswith("XGUI/Cxx/"):
            # C++ 封装层**不在**冻结面内（它可以自由演进）
            continue
        with open(path, encoding="utf-8") as f:
            raw = f.read()
        clean = strip_comments(raw)
        for item in (extract_macros(clean) + extract_enums(clean)
                     + extract_structs(clean) + extract_funcs(clean)):
            lines.append(f"{rel}\t{item}")
    return sorted(lines)


def baseline_path() -> str:
    major, minor, _patch = read_version()
    return os.path.join(ABI_DIR, f"XGUI_{major}.{minor}.0-abi.txt")


def write_snapshot(lines: list[str]) -> None:
    os.makedirs(ABI_DIR, exist_ok=True)
    path = baseline_path()
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))
        f.write("\n")
    print(f"[abi] snapshot written: {path} ({len(lines)} entries)")


def check_baseline_uniqueness() -> list[str]:
    """docs/ABI/ 下**必须只有一套基线**（口径：同版本名只对应一套 ABI）。

    为什么要这条门禁：ABI 基线是**按版本名**命名的 ⇒ 升 minor 后拍新基线，
    旧基线若**留在仓里**，就会出现两套基线并存 ⇒
    ① 读基线的人（人 or 工具）可能读到**旧的那套** ⇒ 对账结果取决于读了谁；
    ② 旧基线会**长期存在**，让"已升版本"这件事看起来像是没做完。
    ⇒ AGENTS.md §3.1 要求「旧基线文件**不留**」，本函数把它变成**机器可判**的。
    """
    problems: list[str] = []
    if not os.path.isdir(ABI_DIR):
        return problems
    files = sorted(f for f in os.listdir(ABI_DIR) if f.endswith("-abi.txt"))
    want = os.path.basename(baseline_path())
    for f in files:
        if f != want:
            problems.append(f"docs/ABI/{f}：与当前版本推导出的基线名「{want}」不符"
                            f"（同版本名只对应一套 ABI ⇒ 旧基线必须删除）")
    if len(files) > 1:
        problems.append(f"docs/ABI/ 下有 {len(files)} 套基线（{', '.join(files)}）⇒ 只允许一套")
    return problems


def check_snapshot(lines: list[str]) -> int:
    path = baseline_path()
    if not os.path.exists(path):
        print(f"[abi] FAIL: baseline not found: {path}", file=sys.stderr)
        print("[abi] hint: run `python3 tools/abi.py --snapshot` once to create it",
              file=sys.stderr)
        return 1
    with open(path, encoding="utf-8") as f:
        old = [ln.rstrip("\n") for ln in f if ln.strip()]
    new = [ln for ln in lines]

    old_set, new_set = set(old), set(new)
    added = sorted(new_set - old_set)
    removed = sorted(old_set - new_set)

    if added or removed:
        print(f"[abi] FAIL: ABI drift detected "
              f"(+{len(added)} / -{len(removed)}) against {os.path.basename(path)}",
              file=sys.stderr)
        for ln in removed:
            print(f"  - {ln}", file=sys.stderr)
        for ln in added:
            print(f"  + {ln}", file=sys.stderr)
        print("[abi] 破坏性 ABI 变更须走 api-review 标签并同步提升 minor 版本。",
              file=sys.stderr)
        return 1

    uniq = check_baseline_uniqueness()
    if uniq:
        for msg in uniq:
            print(f"[abi] FAIL: {msg}", file=sys.stderr)
        return 1

    print(f"[abi] OK: no ABI drift ({len(new)} entries)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI ABI snapshot gate (G5)")
    ap.add_argument("--snapshot", action="store_true", help="write baseline")
    ap.add_argument("--check", action="store_true", help="compare against baseline")
    args = ap.parse_args()

    lines = build_snapshot()
    if args.snapshot:
        write_snapshot(lines)
        return 0
    if args.check:
        return check_snapshot(lines)
    ap.print_help()
    return 2


if __name__ == "__main__":
    sys.exit(main())
