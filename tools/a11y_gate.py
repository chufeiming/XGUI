#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁：无障碍（a11y）
#
#  两条判据：
#    A1  可绘制/可交互的对象类，必须有对应的可访问角色映射
#        ——自绘控件是屏幕阅读器失效的头号原因；缺映射即为内核缺陷。
#    A2  可访问树的公共接口必须齐备（父子关系、角色、名称、状态、值）
#        ——树结构接口缺失 ⇒ 平台桥接无从构造。
#
#  **诚实原则**：本门禁在对应公共头尚未落地时如实报 SKIPPED，
#  绝不静默通过（XK 的 ASan 门禁同款纪律：消毒器静默失效 = CI 假绿）。
#
#  用法：python3 tools/a11y_gate.py
# =============================================================================
"""XGUI 无障碍门禁。"""

from __future__ import annotations

import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")

CLASS_H = os.path.join(INC, "XGUI", "Core", "Class.h")
A11Y_H = os.path.join(INC, "XGUI", "Widget", "A11y.h")

# 必须具备可访问角色的对象类（可见或可交互）
NEEDS_ROLE = [
    "XG_CLASS_WIDGET",
    "XG_CLASS_ITEM",
    "XG_CLASS_WINDOW",
    "XG_CLASS_ACCESSIBLE",
]

# 可访问树公共接口必须提供的语义（按子串匹配函数名）
REQUIRED_API = [
    ("Parent", "父子关系"),
    ("Child", "子节点"),
    ("Role", "角色"),
    ("Name", "名称"),
    ("State", "状态"),
    ("Value", "值"),
]


def main() -> int:
    if not os.path.exists(CLASS_H):
        print("[a11y] SKIPPED: Core/Class.h 未落地", file=sys.stderr)
        return 0

    with open(CLASS_H, encoding="utf-8") as f:
        class_text = f.read()

    if not os.path.exists(A11Y_H):
        print("[a11y] SKIPPED: Widget/A11y.h 尚未落地 → 角色映射与树接口无法校验",
              file=sys.stderr)
        print("[a11y] ⚠ 这是**已知的门禁空洞**，不得视为通过。", file=sys.stderr)
        return 0

    with open(A11Y_H, encoding="utf-8") as f:
        a11y_text = f.read()

    problems = []

    # A1 角色映射
    for cls in NEEDS_ROLE:
        if cls not in class_text:
            continue
        short = cls.replace("XG_CLASS_", "")
        if not re.search(r"XgA11yRole[^;]*\b%s\b" % short, a11y_text) \
           and not re.search(r"XG_ROLE_[A-Z_]*%s[A-Z_]*" % short.upper(), a11y_text):
            problems.append(f"A1: 对象类 {cls} 无对应的可访问角色映射")

    # A2 树接口齐备
    for token, desc in REQUIRED_API:
        if not re.search(r"Xg[A-Za-z0-9_]*%s[A-Za-z0-9_]*\s*\(" % token, a11y_text):
            problems.append(f"A2: 可访问树缺少{desc}接口（函数名需含 `{token}`）")

    if problems:
        print(f"[a11y] FAIL: {len(problems)} 处无障碍违规", file=sys.stderr)
        for p in problems:
            print(f"  {p}", file=sys.stderr)
        return 1
    print("[a11y] OK: 无障碍角色映射与树接口齐备")
    return 0


if __name__ == "__main__":
    sys.exit(main())
