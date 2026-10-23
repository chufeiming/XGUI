#!/usr/bin/env python3
# =============================================================================
#  XGUI — 盒式头「说明」审计器（D-14 收敛的尺子与逐字节复核器）
# -----------------------------------------------------------------------------
#  用途：
#    1) --list     列出「说明」段数超限（D-14）的**全部**文件（plancheck 只报前几条）
#    2) --check    硬判据：存在超限文件即 rc=1（存量清零后转正）
#       --soft     只报告，不判红（存量未清零时用）
#    3) --verify A B   **逐字节复核**：A 与 B 的差异必须**只**落在盒式头的
#                 「说明」与「变更」两个字段里；其余部分必须逐字节相同
#    4) --selftest 判别力自检：证明上面三件事**能判红**（负例必须报红）
#
#  ⚠ **为什么复用 plancheck 而不是自己写一套**：
#     盒式头的「说明」段数与字段边界只有**一把尺**（tools/plancheck.py 的
#     desc_paragraphs / FIELD_LINE / BOX_END）。另写一套 ⇒ 两把尺必然漂移
#     ⇒ 会逼着人"删正文去迁就尺子"（2026-10-23 实测踩中过一次）。
#     ⇒ 本工具**只做 plancheck 做不到的三件事**：完整清单、逐字节复核、判别力自检。
#
#  ⚠ **「跑不了」≠「判红」**：--verify 遇到**缺盒式头/缺字段**的文件时报
#     "无法复核"（rc=2，退出码语义独立于红/绿），**不**把它算成"有差异"。
# =============================================================================
from __future__ import annotations

import argparse
import contextlib
import io
import os
import shutil
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import plancheck as pc  # noqa: E402  同一把尺：FIELD_LINE / BOX_END / desc_paragraphs

# 允许在 --verify 中发生差异的字段（"说明" 与 "变更"）
MUTABLE_FIELDS = ("说明", "变更")


# ─────────────────────────────────────────────────────────────────────────────
# 字段区间定位
# ─────────────────────────────────────────────────────────────────────────────
def _field_span(lines: list[str], field: str) -> tuple[int, int] | None:
    """返回某字段在盒式头里的**行区间** [start, end)。

    start = 字段行本身的下标；end = 字段结束处（下一个字段行 / 盒式头结束 / 分隔行）
    的下标（不含）。字段不存在 ⇒ None。
    """
    start = -1
    for i, ln in enumerate(lines):
        if pc.FIELD_LINE.match(ln) and f"{field}:" in ln:
            start = i
            break
    if start < 0:
        return None
    for j in range(start + 1, len(lines)):
        ln = lines[j]
        if pc.FIELD_LINE.match(ln):
            return (start, j)
        if pc.BOX_END.match(ln):
            return (start, j)
        body = ln.strip().lstrip("*").strip()
        if body and set(body) == {"-"}:
            return (start, j)          # `*------…` 分隔行 ⇒ 字段结束
        if not ln.lstrip().startswith("*"):
            return (start, j)          # 出了盒式头
    return (start, len(lines))


def _mutable_line_indices(lines: list[str]) -> set[int]:
    """盒式头里**允许**出现差异的行下标集合（说明 + 变更 两个字段的区间）。"""
    allowed: set[int] = set()
    for field in MUTABLE_FIELDS:
        span = _field_span(lines, field)
        if span is None:
            continue
        allowed.update(range(span[0], span[1]))
    return allowed


def _skeleton(lines: list[str], allowed: set[int]) -> list[tuple[int, str]]:
    """剥掉允许变动的行 ⇒ 余下的必须逐字节相同（带行号，便于定位第一处差异）。"""
    return [(i + 1, ln) for i, ln in enumerate(lines) if i not in allowed]


# ─────────────────────────────────────────────────────────────────────────────
# --verify
# ─────────────────────────────────────────────────────────────────────────────
def verify_pair(old_path: str, new_path: str) -> int:
    """逐字节复核：返回 0 = 通过（差异只在允许字段内）；1 = 有越界差异；2 = 无法复核。"""
    try:
        with open(old_path, encoding="utf-8") as f:
            old_lines = f.read().split("\n")
        with open(new_path, encoding="utf-8") as f:
            new_lines = f.read().split("\n")
    except OSError as exc:
        print(f"[boxaudit] 无法读取：{exc}", file=sys.stderr)
        return 2

    old_allowed = _mutable_line_indices(old_lines)
    new_allowed = _mutable_line_indices(new_lines)
    if not old_allowed or not new_allowed:
        print("[boxaudit] 无法复核：文件缺盒式头或缺「说明」/「变更」字段"
              "（旧文件缺字段 ⇒ 请先补齐盒式头再复核）", file=sys.stderr)
        return 2

    old_skel = _skeleton(old_lines, old_allowed)
    new_skel = _skeleton(new_lines, new_allowed)
    if len(old_skel) != len(new_skel):
        print(f"[boxaudit] FAIL: 盒外正文行数不同（{len(old_skel)} → {len(new_skel)}）"
              "⇒ 差异越出了「说明」/「变更」两个字段", file=sys.stderr)
        for (ln, txt), (ln2, txt2) in zip(old_skel, new_skel):
            if txt != txt2:
                print(f"[boxaudit]   首个差异：旧第 {ln} 行 vs 新第 {ln2} 行", file=sys.stderr)
                print(f"[boxaudit]   旧: {txt}", file=sys.stderr)
                print(f"[boxaudit]   新: {txt2}", file=sys.stderr)
                break
        else:
            print(f"[boxaudit]   多出/缺少的行在旧第 {len(old_skel)+1} 行之后", file=sys.stderr)
        return 1

    for (ln, txt), (_ln2, txt2) in zip(old_skel, new_skel):
        if txt != txt2:
            print(f"[boxaudit] FAIL: 盒外正文第 {ln} 行不同 ⇒ 差异越出了"
                  "「说明」/「变更」两个字段", file=sys.stderr)
            print(f"[boxaudit]   旧: {txt}", file=sys.stderr)
            print(f"[boxaudit]   新: {txt2}", file=sys.stderr)
            return 1
    print(f"[boxaudit] OK: 差异只落在 {('/'.join(MUTABLE_FIELDS))} 字段内"
          f"（盒外正文 {len(old_skel)} 行逐字节相同）")
    return 0


# ─────────────────────────────────────────────────────────────────────────────
# --list / --check
# ─────────────────────────────────────────────────────────────────────────────
def collect() -> list[tuple[str, int, int]]:
    paths = pc.source_files() + pc.header_files()
    return pc.check_box_soft(paths)


def do_list() -> int:
    rows = collect()
    over = sorted([t for t in rows if t[1] > pc.DESC_MAX_PARAS], key=lambda t: (-t[1], t[0]))
    tight = sorted([t for t in rows if 0 <= t[2] < pc.MARGIN_SOFT], key=lambda t: t[2])
    print(f"[boxaudit] 「说明」段数 > {pc.DESC_MAX_PARAS} 的文件：{len(over)} 个"
          f"（口径与 tools/plancheck.py 完全一致：同一把尺）")
    for rel, paras, margin in over:
        print(f"[boxaudit]   {rel}: 「说明」{paras} 段（窗口余量 {margin} 字符）")
    if tight:
        print(f"[boxaudit] 盒式头窗口余量 < {pc.MARGIN_SOFT} 的文件：{len(tight)} 个")
        for rel, _paras, margin in tight:
            print(f"[boxaudit]   {rel}: 余量 {margin} 字符")
    return 0


def do_check(soft: bool) -> int:
    rows = collect()
    over = [t for t in rows if t[1] > pc.DESC_MAX_PARAS]
    if soft:
        print(f"[boxaudit] 「说明」段数 > {pc.DESC_MAX_PARAS} 的文件：{len(over)} 个（soft，不判红）")
        for rel, paras, _margin in sorted(over, key=lambda t: (-t[1], t[0])):
            print(f"[boxaudit]   {rel}: 「说明」{paras} 段")
        return 0
    if over:
        print(f"[boxaudit] FAIL: {len(over)} 个文件的「说明」段数 > {pc.DESC_MAX_PARAS}"
              f"（D-14 尚未清零）", file=sys.stderr)
        for rel, paras, _margin in sorted(over, key=lambda t: (-t[1], t[0])):
            print(f"[boxaudit]   {rel}: 「说明」{paras} 段", file=sys.stderr)
        return 1
    print(f"[boxaudit] OK: 全部文件的「说明」段数 <= {pc.DESC_MAX_PARAS}")
    return 0


# ─────────────────────────────────────────────────────────────────────────────
# --selftest（判别力自检：负例必须报红）
# ─────────────────────────────────────────────────────────────────────────────
def _make_sample_with_paragraphs(path: str, paras: int) -> None:
    """造一个盒式头合规、但「说明」有指定段数的样本文件。

    ⚠ 段与段之间**必须有空的 ` *` 行**——尺子（plancheck.desc_paragraphs）按
    "空 ` *` 行"分段 ⇒ 没有分隔行时 N 行正文只算 **1 段**。
    """
    chunks = []
    for i in range(paras):
        chunks.append(f" *      第 {i + 1} 段正文。")
    body = "\n *\n".join(chunks)
    text = (
        "/*==============================================================================\n"
        " *  XGUI — 盒式头样本\n"
        " *-----------------------------------------------------------------------------\n"
        " *  文件:   Sample.cpp\n"
        " *  模块:   sample（样本）\n"
        " *  职责:   供 boxaudit 自检用\n"
        " *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0\n"
        " *-----------------------------------------------------------------------------\n"
        " *  说明:\n"
        f"{body}\n"
        " *-----------------------------------------------------------------------------\n"
        " *  依赖:   无\n"
        " *  导出:   无\n"
        " *  不变量: 无\n"
        " *  线程:   无\n"
        " *-----------------------------------------------------------------------------\n"
        " *  变更:\n"
        " *      2026-10-23  rev1  初版（自检样本）\n"
        " *=============================================================================*/\n"
        "int main() { return 0; }\n"
    )
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def do_selftest() -> int:
    fails = 0
    tmp = tempfile.mkdtemp(prefix="boxaudit_selftest_")

    def quiet(fn, *args) -> int:
        """静默调用：负例**本来就会打印红字**，自检里那些红字是**预期**的，
        直接打出来会让自检日志看起来像失败 ⇒ 收进缓冲区。"""
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
            return fn(*args)

    try:
        # ① 段数判据必须能判红：4 段 ⇒ 违规；3 段 ⇒ 合规
        over = os.path.join(tmp, "over.cpp")
        ok = os.path.join(tmp, "ok.cpp")
        _make_sample_with_paragraphs(over, pc.DESC_MAX_PARAS + 1)
        _make_sample_with_paragraphs(ok, pc.DESC_MAX_PARAS)
        head = open(over, encoding="utf-8").read()[:pc.HEAD_WINDOW]
        if pc.desc_paragraphs(head) <= pc.DESC_MAX_PARAS:
            print("[boxaudit][selftest] FAIL: 超限样本未被尺子读出超限")
            fails += 1
        head_ok = open(ok, encoding="utf-8").read()[:pc.HEAD_WINDOW]
        if pc.desc_paragraphs(head_ok) != pc.DESC_MAX_PARAS:
            print("[boxaudit][selftest] FAIL: 合规样本段数读数不对")
            fails += 1

        # ② 逐字节复核：只改「说明」⇒ 通过
        only_desc = os.path.join(tmp, "only_desc.cpp")
        _make_sample_with_paragraphs(only_desc, 4)
        text = open(only_desc, encoding="utf-8").read()
        open(only_desc, "w", encoding="utf-8").write(text.replace("第 1 段正文。", "第 1 段正文（改）。"))
        if quiet(verify_pair, over, only_desc) != 0:
            print("[boxaudit][selftest] FAIL: 只改「说明」被误判为越界差异")
            fails += 1

        # ③ 逐字节复核：只改「变更」⇒ 通过
        only_chg = os.path.join(tmp, "only_chg.cpp")
        _make_sample_with_paragraphs(only_chg, 4)
        text = open(only_chg, encoding="utf-8").read()
        open(only_chg, "w", encoding="utf-8").write(text.replace("rev1  初版", "rev2  再版"))
        if quiet(verify_pair, over, only_chg) != 0:
            print("[boxaudit][selftest] FAIL: 只改「变更」被误判为越界差异")
            fails += 1

        # ④ 逐字节复核：改**盒外正文** ⇒ 必须报红（阳性对照）
        body_changed = os.path.join(tmp, "body.cpp")
        _make_sample_with_paragraphs(body_changed, 4)
        text = open(body_changed, encoding="utf-8").read()
        open(body_changed, "w", encoding="utf-8").write(text.replace("return 0;", "return 1;"))
        if quiet(verify_pair, over, body_changed) == 0:
            print("[boxaudit][selftest] FAIL: 盒外正文改动未被复核器抓到（判据恒真！）")
            fails += 1

        # ⑤ 缺盒式头的文件 ⇒ "无法复核"（rc=2），**不得**当成"有差异"
        nobox = os.path.join(tmp, "nobox.cpp")
        with open(nobox, "w", encoding="utf-8") as f:
            f.write("int main() { return 0; }\n")
        if quiet(verify_pair, nobox, nobox) != 2:
            print("[boxaudit][selftest] FAIL: 缺盒式头未被报为「无法复核」")
            fails += 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    if fails:
        print(f"[boxaudit][selftest] FAIL: {fails} 项自检未通过", file=sys.stderr)
        return 1
    print("[boxaudit][selftest] OK: 5 项判别力自检全部通过")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(prog="boxaudit.py",
                                 description="盒式头「说明」审计器（D-14 尺子 + 逐字节复核器）")
    ap.add_argument("--list", action="store_true", help="列出全部超限文件")
    ap.add_argument("--check", action="store_true", help="硬判据：存在超限即 rc=1")
    ap.add_argument("--soft", action="store_true", help="只报告不判红")
    ap.add_argument("--verify", nargs=2, metavar=("OLD", "NEW"),
                    help="逐字节复核：差异只许落在「说明」/「变更」字段")
    ap.add_argument("--selftest", action="store_true", help="判别力自检（负例必须报红）")
    args = ap.parse_args()

    if args.selftest:
        return do_selftest()
    if args.verify:
        return verify_pair(args.verify[0], args.verify[1])
    if args.check:
        return do_check(soft=args.soft)
    if args.list:
        return do_list()
    ap.print_help()
    return 0


if __name__ == "__main__":
    sys.exit(main())
