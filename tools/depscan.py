#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G4：依赖方向扫描（depscan）
#
#  规则：**依赖只允许向下**。层序见 txt/XGUI/00_总纲与架构设计.md §3。
#        L0 Core → L1 Platform → L2 Draw → L3 Text → L4 Render →
#        L5 Input → L6 Layout → L7 Widget → L8 Shell → L9 App
#
#  例外（与设计文档一致）：
#        · 伞头 XGUI.h 人人可用（它只聚合 L0 契约）；
#        · 同层内自由互引；
#        · Cxx/ 封装层只能依赖公共头的 C API 面，不参与层序；
#        · Internal/ 私有头只在本层内可见。
#
#  违规 ⇒ exit 1，并在 stderr 打印 (文件, 依赖, 方向) 三元组。
#
#  用法：python3 tools/depscan.py
# =============================================================================
"""XGUI 依赖方向门禁。"""

from __future__ import annotations

import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")
SRC = os.path.join(REPO, "src")

# 层序（数字越大越靠上）
LAYERS = ["Core", "Platform", "Draw", "Text", "Render", "Input",
          "Layout", "Widget", "Shell", "App"]
LAYER_INDEX = {name: i for i, name in enumerate(LAYERS)}

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)


def layer_of(path: str) -> int:
    rel = os.path.relpath(path, INC).replace("\\", "/")
    if rel.startswith("XGUI/Cxx/"):
        return -1
    parts = rel.split("/")
    if len(parts) >= 2 and parts[0] == "XGUI":
        return LAYER_INDEX.get(parts[1], -1)
    return -1


def target_layer(include_path: str) -> tuple[int, str]:
    """返回 (层号, 头路径)；非 XGUI 公共头返回 (-1, 原路径)。"""
    if not include_path.startswith("XGUI/"):
        return -1, include_path
    parts = include_path.split("/")
    if len(parts) >= 2:
        return LAYER_INDEX.get(parts[1], -1), include_path
    return -1, include_path


def scan_public_headers() -> list[tuple[str, str, int, int]]:
    """公共头之间不得出现向上依赖。"""
    violations = []
    for root, _dirs, files in os.walk(INC):
        for fn in files:
            if not fn.endswith((".h", ".hpp")):
                continue
            path = os.path.join(root, fn)
            with open(path, encoding="utf-8") as f:
                text = f.read()
            src_layer = layer_of(path)
            for inc in INCLUDE_RE.findall(text):
                tgt_layer, tgt = target_layer(inc)
                if tgt_layer < 0 or src_layer < 0:
                    continue
                if tgt_layer > src_layer:
                    violations.append((os.path.relpath(path, REPO), tgt,
                                       src_layer, tgt_layer))
    return violations


def scan_internal() -> list[tuple[str, str, int, int]]:
    """src/ 内只能 include 公共头与本层 Internal 头。"""
    violations = []
    for root, _dirs, files in os.walk(SRC):
        for fn in files:
            if not fn.endswith((".h", ".cpp")):
                continue
            path = os.path.join(root, fn)
            with open(path, encoding="utf-8") as f:
                text = f.read()
            rel = os.path.relpath(path, SRC).replace("\\", "/")
            own_layer_name = rel.split("/")[0]
            own_layer = LAYER_INDEX.get(own_layer_name, -1)
            if own_layer < 0:
                continue
            for inc in INCLUDE_RE.findall(text):
                if inc.startswith("XGUI/"):
                    tgt_layer, tgt = target_layer(inc)
                    if tgt_layer >= 0 and tgt_layer > own_layer:
                        violations.append((os.path.relpath(path, REPO), tgt,
                                           own_layer, tgt_layer))
                elif inc.startswith("Core/") or "/" in inc:
                    # Internal 私有头：必须属于本层
                    tgt_layer_name = inc.split("/")[0]
                    tgt_layer = LAYER_INDEX.get(tgt_layer_name, -1)
                    if tgt_layer >= 0 and tgt_layer != own_layer:
                        violations.append((os.path.relpath(path, REPO), inc,
                                           own_layer, tgt_layer))
    return violations


def main() -> int:
    violations = scan_public_headers() + scan_internal()
    if violations:
        print("[depscan] FAIL: 向上依赖（依赖只允许向下）", file=sys.stderr)
        for path, tgt, src_layer, tgt_layer in violations:
            print(f"  {path}: 依赖 {tgt} "
                  f"(L{src_layer} → L{tgt_layer}，向上)", file=sys.stderr)
        print(f"[depscan] 共 {len(violations)} 处违规", file=sys.stderr)
        return 1
    print("[depscan] OK: 依赖方向合规（只向下）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
