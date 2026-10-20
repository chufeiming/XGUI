#!/usr/bin/env python3
# =============================================================================
#  XGUI — 公共头解析共享库
#
#  存在的理由：多个门禁都需要"提取公共头里 `extern "C"` 块中的声明"。
#  而**用正则的 `\n\}` 收尾 extern 块是错的**——块内第一个结构体/枚举定义的
#  闭合花括号就在行首（`} XgAppConfig;`），非贪婪匹配会在那里截断，
#  导致"几百个声明只解析出几十个"。
#
#  ⚠ **这个 bug 真实发生过**：
#    · `tools/gen_stubs.py` 首发时只解析出 34/477 个桩；
#    · `tools/ghostapi.py` 因此长期**只识别到 38 个声明**，
#      幽灵 API 检测形同虚设（且因为"没报红"而没人发现）。
#  两处都改成**花括号配平扫描**。
#
#  本模块提供：
#    · `extern_c_blocks(text)` → 块内容列表（配平扫描）
#    · `strip_comments(text)` → 去注释
#    · `decls_in_blocks(text)` → [(返回类型, 函数名, 参数表)]
# =============================================================================
"""XGUI 公共头解析共享库。"""

from __future__ import annotations

import re

EXTERN_C = re.compile(r'extern\s+"C"\s*\{')
# 声明：行首的返回类型 + 名字 + 参数表 + ';'
DECL = re.compile(
    r"^[A-Za-z_][A-Za-z0-9_ \*]*?\b(Xg[A-Za-z0-9_]+)\s*\(([^;{]*?)\)\s*;",
    re.M | re.S)


def strip_comments(text: str) -> str:
    """去掉块注释与行注释。"""
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def extern_c_blocks(text: str) -> list[str]:
    """提取所有 `extern "C" { ... }` 块的**内容**（花括号配平）。

    ⚠ 不可用 `\\{.*?\\n\\}`：块内第一个结构体的 `}` 就在行首，会被提前截断。
    """
    blocks: list[str] = []
    for m in EXTERN_C.finditer(text):
        i = m.end() - 1  # 指向 '{'
        depth = 0
        start = i + 1
        while i < len(text):
            if text[i] == "{":
                depth += 1
            elif text[i] == "}":
                depth -= 1
                if depth == 0:
                    blocks.append(text[start:i])
                    break
            i += 1
    return blocks


def decls_in_blocks(text: str) -> list[tuple[str, str, str]]:
    """返回 [(返回类型, 函数名, 参数表)]，跳过函数指针 typedef。"""
    out: list[tuple[str, str, str]] = []
    for blk in extern_c_blocks(text):
        for dm in DECL.finditer(blk):
            decl = " ".join(dm.group(0).split())
            if "typedef" in decl:
                continue  # 函数指针 typedef 是类型定义，没有符号
            name = dm.group(1)
            args = " ".join(dm.group(2).split())
            head = decl[: decl.index(name)]
            ret = re.sub(r"\b(static|inline|extern)\b", "", head).strip()
            out.append((ret, name, args))
    return out
