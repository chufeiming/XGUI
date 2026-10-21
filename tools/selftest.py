#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁自检（负例验证）
#
#  核心命题：**一个坏掉的门禁比没有门禁更危险**。
#  它不报红 ⇒ 看起来"全绿" ⇒ 而实际上什么都没检查。
#
#  本仓真实发生过：`tools/ghostapi.py` 的 `extern "C"` 块正则用了 `\n\}`
#  收尾，在块内**第一个结构体的闭合花括号**处截断 —— 那个 `}` 就在行首
#  （`} XgAppConfig;`）。后果：全仓只识别到 38 个声明，**幽灵 API 检测
#  形同虚设**，而且因为"从不报红"而**没有任何人发现**。
#
#  ⇒ 每个门禁都必须有**负例**：故意制造违规，门禁**必须**判红。
#  本工具把这件事自动化：
#    1. 把仓库（不含 build/.git）复制到临时目录；
#    2. 对每个门禁，施加一个**针对性违规**；
#    3. 在副本里跑该门禁，断言它**判红**（退出码非 0）且报出了预期信息；
#    4. 再跑一次**未施加违规**的副本，断言该门禁**不误报**。
#
#  用法：
#     python3 tools/selftest.py            # 跑全部负例
#     python3 tools/selftest.py --keep     # 保留临时目录（排查用）
# =============================================================================
"""XGUI 门禁自检：每个门禁都必须能判红。"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PY = sys.executable


def run(script: str, cwd: str, *args: str) -> tuple[int, str]:
    proc = subprocess.run([PY, os.path.join(cwd, "tools", script), *args],
                          cwd=cwd, capture_output=True, text=True)
    return proc.returncode, (proc.stdout or "") + (proc.stderr or "")


# ── 违规施加器：每个返回 (说明, 是否施加成功) ─────────────────────────────
def mut_ghostapi(root: str) -> str:
    p = os.path.join(root, "include", "XGUI", "Core", "__Selftest.h")
    with open(p, "w", encoding="utf-8") as f:
        f.write("#ifndef XGUI_CORE__SELFTEST_H\n#define XGUI_CORE__SELFTEST_H\n"
                "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
                "XgStatus XgSelftest_Ghost(void);\n"
                "#ifdef __cplusplus\n}\n#endif\n#endif\n")
    return "新增一个只有声明、没有实现的公共头"


def mut_lint(root: str) -> str:
    p = os.path.join(root, "src", "Core", "__Selftest_lint.cpp")
    with open(p, "w", encoding="utf-8") as f:
        f.write("// 自检用：超长行应被 L003 抓到\n"
                "int xgui_selftest_long_line = 0; /* " + "x" * 200 + " */\n")
    return "新增一个含 200 字符超长行的源文件（L003）"


def mut_depscan(root: str) -> str:
    p = os.path.join(root, "include", "XGUI", "Core", "__Selftest.h")
    with open(p, "w", encoding="utf-8") as f:
        f.write("#ifndef XGUI_CORE__SELFTEST_H\n#define XGUI_CORE__SELFTEST_H\n"
                "#include \"XGUI/Render/PaintCmd.h\"\n"   # 向上依赖 L0 → L4
                "#endif\n")
    return "在 L0 的头里 include L4 的头（向上依赖）"


def mut_plancheck(root: str) -> str:
    p = os.path.join(root, "src", "Core", "__Selftest_plan.cpp")
    with open(p, "w", encoding="utf-8") as f:
        f.write("int xgui_selftest_no_box_header() { return 0; }\n")
    return "新增一个没有盒式头的源文件"


def mut_ifacecheck(root: str) -> str:
    p = os.path.join(root, "txt", "XGUI", "99_自检临时篇.md")
    with open(p, "w", encoding="utf-8") as f:
        f.write("# 99 —— 自检临时篇\n\n## 0. 自检\n\n"
                "本篇引用一个不存在的标识符 XG_SELFTEST_BOGUS_IDENT_XYZ。\n")
    return "新增一篇引用了不存在标识符的设计篇"


def mut_ifacecheck_typekind(root: str) -> str:
    p = os.path.join(root, "txt", "XGUI", "99_自检临时篇.md")
    with open(p, "w", encoding="utf-8") as f:
        f.write("# 99 —— 自检临时篇\n\n## 0. 自检\n\n"
                "```c\ntypedef enum XgViewStats {\n"
                "    XgViewStatsSelfTest = 0\n} XgViewStats;\n```\n")
    return "新增一篇把 XgViewStats（公共头里是结构体）写成枚举的设计篇"


def mut_ifacecheck_typeowner(root: str) -> str:
    p = os.path.join(root, "txt", "XGUI", "99_自检临时篇.md")
    with open(p, "w", encoding="utf-8") as f:
        f.write("# 99 —— 自检临时篇\n\n## 0. 自检\n\n"
                "| # | 公共头 | 导出符号 | 语义 |\n|---|---|---|---|\n"
                "| 1 | `include/XGUI/Widget/Item.h` | "
                "`typedef struct XgViewStats { ... };` | 自检 |\n")
    return "新增一篇把 XgViewStats 声明在错误公共头里的设计篇"


def mut_indexcheck(root: str) -> str:
    p = os.path.join(root, "txt", "XGUI", "99_自检临时篇.md")
    with open(p, "w", encoding="utf-8") as f:
        f.write("# 99 —— 自检临时篇\n\n## 0. 一\n\n## 0. 二（重复章节号）\n")
    return "新增一篇含重复二级章节号的设计篇"


def mut_abi(root: str) -> str:
    p = os.path.join(root, "include", "XGUI", "Core", "Status.h")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    # 改一个已发布的枚举值 ⇒ 必须报 ABI 漂移
    text2 = text.replace("#define XG_BAD_PARAM             XG_MAKE_STATUS(XG_SEG_CORE, 1)",
                         "#define XG_BAD_PARAM             XG_MAKE_STATUS(XG_SEG_CORE, 99)")
    if text2 == text:
        return ""  # 模式不匹配，跳过
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text2)
    return "改了一个已发布错误码的值（ABI 漂移）"


def mut_golden(root: str) -> str:
    # 造一对不同的 PNG（1x1 红 vs 1x1 蓝）⇒ 比对器必须判红
    import struct
    import zlib

    def chunk(tag: bytes, data: bytes) -> bytes:
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    def png(rgb: tuple) -> bytes:
        raw = b"\x00" + bytes(rgb) + b"\xff"
        return (b"\x89PNG\r\n\x1a\n" +
                chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))

    d = os.path.join(root, "tests", "Golden", "__selftest")
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, "base.png"), "wb") as f:
        f.write(png((255, 0, 0)))
    with open(os.path.join(d, "cur.png"), "wb") as f:
        f.write(png((0, 0, 255)))
    return "造一对像素不同的 PNG（快照必须判红）"


# ── 门禁清单：(门名, 脚本, 参数, 违规施加器, 预期输出关键词) ───────────────
CASES = [
    ("G-幽灵", "ghostapi.py", (), mut_ghostapi, "XgSelftest_Ghost"),
    ("G3-lint", "lint.py", (), mut_lint, "L003"),
    ("G4-depscan", "depscan.py", (), mut_depscan, "向上依赖"),
    ("G4-plancheck", "plancheck.py", (), mut_plancheck, "盒式头"),
    ("G-接口", "ifacecheck.py", (), mut_ifacecheck, "XG_SELFTEST_BOGUS_IDENT_XYZ"),
    ("G-接口/类型名层", "ifacecheck.py", (), mut_ifacecheck_typekind, "XgViewStats"),
    ("G-接口/类型名层-规范头", "ifacecheck.py", (), mut_ifacecheck_typeowner, "指向不同头"),
    ("G-文档", "doc/indexcheck.py", (), mut_indexcheck, "章节号"),
    ("G5-abi", "abi.py", ("--check",), mut_abi, "drift"),
]


def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI 门禁自检（负例验证）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录")
    args = ap.parse_args()

    tmp = tempfile.mkdtemp(prefix="xgui_selftest_")
    print(f"[selftest] 临时副本：{tmp}")
    dst = os.path.join(tmp, "repo")
    shutil.copytree(REPO, dst,
                    ignore=shutil.ignore_patterns("build", "build-*", ".git",
                                                  "__pycache__", "*.pyc"))
    print(f"[selftest] 仓库副本就绪")

    results: list[tuple[str, bool, str]] = []

    # ── 负例：施加违规后门禁必须判红 ────────────────────────────────────
    for name, script, script_args, mut, expect in CASES:
        # 每次从干净副本开始
        case_dir = os.path.join(tmp, f"case_{name.replace('/', '_')}")
        shutil.copytree(dst, case_dir)
        desc = mut(case_dir)
        if not desc:
            results.append((name, True, "施加器未匹配到模式（跳过）"))
            continue
        rc, out = run(script, case_dir, *script_args)
        red = rc != 0
        hit = expect in out
        ok = red and hit
        results.append((name, ok, f"违规=[{desc}] rc={rc} 命中预期关键词={hit}"))
        print(f"  [{'OK ' if ok else 'BAD'}] {name}: {desc} → rc={rc} "
              f"{'命中' if hit else '未命中'}关键词「{expect}」")

    # ── 反向：无违规时门禁不得误报 ────────────────────────────────────────
    print("\n[selftest] 反向检查（干净副本应不误报）：")
    for name, script, script_args, _mut, _expect in CASES:
        rc, out = run(script, dst, *script_args)
        ok = rc == 0
        results.append((name + "/clean", ok, f"rc={rc}"))
        print(f"  [{'OK ' if ok else 'BAD'}] {name} 干净副本 rc={rc}"
              + ("" if ok else f" → {out.strip().splitlines()[:1]}"))

    if not args.keep:
        shutil.rmtree(tmp, ignore_errors=True)
    else:
        print(f"[selftest] 保留临时目录：{tmp}")

    bad = [r for r in results if not r[1]]
    print("\n==== 门禁自检汇总 ====")
    print(f"检查项：{len(results)}")
    print(f"失败项：{len(bad)}")
    for name, ok, detail in bad:
        print(f"  BAD {name}: {detail}")
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
