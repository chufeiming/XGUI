#!/usr/bin/env python3
# =============================================================================
#  XGUI — plancheck 软报告的「已知答案」自检（量具的量具）
#
#  核心命题：**一把读数口径不唯一的尺子比没有尺子更危险**。
#  2026-10-23 实测踩中：`desc_paragraphs()` 只把"空 ` *` 行"当段分隔 ⇒
#  ` *------…` **分隔行**若前面有空行就被当成新的一段（+1）、紧跟正文时则并入
#  上一段（不 +1）⇒ **同一份内容因排版不同而读数不同** ⇒ 会逼着人**删正文去迁就
#  尺子**（差点发生：负责人差点把集成层用例的说明段删到"读数好看"）。
#
#  ⇒ 本文件用**构造的盒式头**（不依赖仓库内容）钉死尺子的口径：
#    · 段数怎么算；
#    · 分隔行**不是**正文（两种排版读数必须一致）。
#  ⇒ 任何对 `desc_paragraphs()` 的改动都必须让这里**变红**，否则尺子被改坏了。
#
#  用法：python3 tools/planck_selftest.py     # 退出码 0 = 尺子口径正确
# =============================================================================
"""plancheck 的「说明」段数口径自检（已知答案）。"""

import importlib.util
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PLANCHECK = os.path.join(HERE, "plancheck.py")

spec = importlib.util.spec_from_file_location("plancheck", PLANCHECK)
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)


def box(desc_body: str, tail: str = " *  依赖:   core/status\n") -> str:
    return ("/*==============================================================================\n"
            " *  文件:   X.cpp\n"
            " *  说明:\n" + desc_body + tail +
            " *============================================================================*/\n")


def separator() -> str:
    return " * " + "-" * 78 + "\n"


fails = []


def expect(name, got, want):
    ok = got == want
    print(f"[selftest] {name}: got={got} want={want} -> {'OK' if ok else 'FAIL'}")
    if not ok:
        fails.append(name)


# ① 5 段（段间是空的 ` *` 行）
five = box(" *      A\n *\n *      B\n *\n *      C\n *\n *      D\n *\n *      E\n")
expect("desc_paragraphs(5 段)", m.desc_paragraphs(five), 5)

# ② 3 段
three = box(" *      A\n *\n *      B\n *\n *      C\n")
expect("desc_paragraphs(3 段)", m.desc_paragraphs(three), 3)

# ③ 1 段（无空 ` *` 行）
one = box(" *      A\n *      B\n")
expect("desc_paragraphs(1 段)", m.desc_paragraphs(one), 1)

# ④ 正文里出现 "依赖:" 字样但缩进更深 ⇒ **不得**被当成字段行
tricky = box(" *      A\n *      依赖:   文字里的说明\n *\n *      B\n")
expect("desc_paragraphs(正文含「依赖:」)", m.desc_paragraphs(tricky), 2)

# ⑤ 结束标记位置 = 其起始字符（不是行首）
head = box(" *      A\n")
pos = m.end_marker_pos(head)
expect("end_marker_pos(前一个字符是空格)", head[pos - 1:pos], " ")
expect("end_marker_pos(指向 *==== 起始)", head[pos:pos + 2], "*=")

# ⑥ 结束标记缺失 ⇒ -1
expect("end_marker_pos(缺失)", m.end_marker_pos("/*=====\n *  说明:\n"), -1)

# ⑦ 软报告只报偏离：合规盒式头（3 段、余量充足）不进清单
probe = os.path.join("/tmp", "__planck_probe.h")
with open(probe, "w", encoding="utf-8") as f:
    f.write(box(" *      A\n *\n *      B\n *\n *      C\n"))
soft = m.check_box_soft([probe])
expect("check_box_soft(合规文件不进清单)", len(soft), 0)
with open(probe, "w", encoding="utf-8") as f:
    f.write(box(" *      A\n *\n *      B\n *\n *      C\n *\n *      D\n *\n *      E\n"))
soft = m.check_box_soft([probe])
expect("check_box_soft(5 段文件进清单)", len(soft), 1)
expect("check_box_soft(段数读数)", soft[0][1], 5)

# ⑧ 分隔行**前面有空行** ⇒ 不得被计成一段
sep_blank = box(" *      A\n *\n *      B\n *\n" + separator())
expect("desc_paragraphs(分隔行前有空行)", m.desc_paragraphs(sep_blank), 2)

# ⑨ 分隔行**紧跟正文** ⇒ 同样不得被计成一段（两种排版读数必须一致）
sep_tight = box(" *      A\n *\n *      B\n" + separator())
expect("desc_paragraphs(分隔行紧跟正文)", m.desc_paragraphs(sep_tight), 2)

# ⑩ 同一份内容、两种排版 ⇒ **必须**读出同一个数（口径唯一的直接判据）
expect("desc_paragraphs(两种排版读数一致)",
       m.desc_paragraphs(sep_blank), m.desc_paragraphs(sep_tight))

print(f"[selftest] FAIL={len(fails)}")
sys.exit(1 if fails else 0)
