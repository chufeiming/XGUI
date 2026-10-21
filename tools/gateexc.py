#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁例外登记表读取器（G-3 / G-4 / G-5 共用）
#
#  为什么单独一个模块：三条新门禁都要"看得见已登记存量、但不算新的红"，
#  各写一套解析 ⇒ 口径迟早分叉 ⇒ 同一个缺陷在两条门禁里一个红一个不红。
#
#  登记表：`tools/gate-exceptions.txt`
#  格式：`<KIND> <SYMBOL> <FILE1> <FILE2> <登记出处>`
#     KIND=DUP / CROSS / FAKEIMPL
# =============================================================================
"""XGUI 门禁例外登记表。"""

from __future__ import annotations

import os
import re

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXC_FILE = os.path.join(REPO, "tools", "gate-exceptions.txt")

KIND_DUP = "DUP"
KIND_CROSS = "CROSS"
KIND_FAKEIMPL = "FAKEIMPL"


class Exception:
    """一条已登记例外。"""

    __slots__ = ("kind", "symbol", "file1", "file2", "ticket")

    def __init__(self, kind: str, symbol: str, file1: str, file2: str, ticket: str):
        self.kind = kind
        self.symbol = symbol
        self.file1 = file1
        self.file2 = file2
        self.ticket = ticket

    def matches(self, kind: str, symbol: str, file1: str = "", file2: str = "") -> bool:
        if self.kind != kind or self.symbol != symbol:
            return False
        if self.file1 and file1 and self.file1 != file1:
            return False
        if self.file2 and file2 and self.file2 != "-":
            if file2 and self.file2 != file2:
                return False
        return True

    def __repr__(self) -> str:  # pragma: no cover - 调试用
        return "<Exception %s %s %s %s %s>" % (
            self.kind, self.symbol, self.file1, self.file2, self.ticket)


def load() -> list[Exception]:
    """读例外登记表（文件不存在 ⇒ 空表，门禁照样跑）。"""
    out: list[Exception] = []
    if not os.path.exists(EXC_FILE):
        return out
    with open(EXC_FILE, encoding="utf-8") as f:
        for raw in f:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            parts = re.split(r"\s+", line)
            if len(parts) < 4:
                continue
            kind, symbol, file1, file2 = parts[0], parts[1], parts[2], parts[3]
            ticket = " ".join(parts[4:]) if len(parts) > 4 else ""
            out.append(Exception(kind, symbol, file1, file2, ticket))
    return out
