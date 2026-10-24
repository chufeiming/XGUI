#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G6：性能基线比对
#
#  规则：把当前实测的 ops/s 与基线比对，**回退 > 15% 判红**。
#
#  ── rev2：把"单轮测量 + 单轮判定"换成"多轮 + 稳健统计 + 同会话 A/B" ──────
#
#  【rev1 的判据为什么不稳】（本次要修的就是这个，不是追一个不存在的回退）
#  rev1：测**一轮** → 用**这一轮内部**的离散度决定"这一项信不信"
#        → 信就拿**这一轮**的数值与基线比。
#  离散度是在"这一轮内部"算的 ⇒ 一轮运气好（7 次采样恰好挤在一起）就能通过
#  离散度检查，然后用一个**偏低的单轮值**判出"回退"。
#  ⇒ 判定结果随机：同一份代码、同一台机器，三轮里两轮"不可信、跳过"、
#    一轮"回退 23.7%"。那一轮的判红是**测量假象**。
#
#  【rev2 的判据】—— 更准，不是更松
#    1. **多轮**：每套件至少测 N 轮（默认 12，硬下限 3）。
#    2. **稳健代表值**：
#       · A/B 口径 = 各轮**配对比值**的**中位数**（median）；
#       · 降级口径 = 各轮 ops/s 的**中位数**。
#       不用单轮值（方差大 ⇒ 随机误判）；不用 best-of-N（系统性偏乐观 ⇒
#       系统性漏判，漏判比误判更危险）。
#    3. **离散度与一致性**（信任判据）：
#       · 降级口径：**每一轮**的内部离散度都必须 ≤ 5%（rev1 只看"这一轮"，
#         是判据不稳的根因），且跨轮离散度 ≤ 10%；
#       · A/B 口径：判红要**两条同时成立**——中位比值 < 0.85（幅度够）
#         **且**过半的配对轮单独看也回退超阈（**可复现**，不是孤证）；
#         判绿同理（中位 ≥ 0.85 且至多一半的轮次回退超阈）；
#         其余（各轮结论与中位数不一致，恰好各半）⇒ **跳过**并如实列出。
#       ⚠ 不用"离散度 ≤ 5%"当 A/B 的信任判据：MAD 在 8~16 个样本上自身方差
#         很大（实测同一套件 MAD 在 2.3%~11.9% 之间跳 ⇒ 阈值 5% 正好在临界
#         点上 ⇒ 判定在"判红/跳过"之间摇摆）。"中位 + 过半一致"稳定得多
#         （实测 3 轮连跑，中位稳定在 -16.5%~-19.4%，判定稳定为红）。
#    4. **同会话 A/B 交错测量**（消除机器状态漂移）：
#       库内基线是"过去某时、当时的机器状态"下录的；复测时机器上可能还并行
#       跑着别的编译 ⇒ "空闲机基线 vs 繁忙机当前值"**不可比**。
#       ⇒ 门禁在**同一次会话**里交替跑"基线版本"与"当前版本"两份二进制，
#         用**配对比值**判定：机器状态漂移对两侧**同向**作用，比值里被约掉。
#       基线版本由 `git worktree`（独立检出）+ 独立构建目录构造，
#       **不改动真仓库的工作树**。
#    5. **紧邻配对**（实测决定的关键一条）：
#       整二进制一轮要 ~1.2s，基线/当前两次测量之间隔着 ~0.6s ⇒ 机器负载
#       一变，比值就飘（实测：比值 MAD 8.7%）。改为**按套件过滤**跑
#       （`xgui_bench <套件名>`，基准程序原生支持）⇒ 两次测量只隔 ~0.2s
#       ⇒ 实测比值 MAD 降到 1~3%（同一台机器、同一份代码）。
#    6. **可比性守卫**（不可比就不参与判定，但必须**可见**）：
#       · 两侧都必须有该套件（否则"基线版本尚未实现"）；
#       · 两侧**迭代次数**必须一致（否则载荷变了）；
#       · 两侧的**基准载荷源码**必须一致（`tools/Bench/Main.cpp` 里该套件的
#         基准函数与其载荷函数；变了就说明测的不是同一件事）；
#       · 两侧的**采样方法**必须一致（`xgbench::Sample` 函数体 + 头部
#         samples/warmup/取值约定）。
#
#  ── rev3：补上"套件**完全缺席**"的静默洞（引擎崩溃 ⇒ 盲区） ──────────────
#
#  【rev2 留下的洞（实测复现）】
#  基准进程**中途崩溃**（某个套件把进程弄挂）或输出被截断时，它**已经打印**的
#  套件行是有效的，但**其后的套件全部缺席**。而 rev2 按"套件名集合求交"判定：
#      shared = set(base_suites) & set(cur_suites)      ← A/B 口径
#      for n in {当前各轮出现过的套件名}                 ← 降级口径
#  ⇒ **基线有、当前缺席**的套件**既无判定也无告警** ⇒ 静默丢弃 ⇒
#    **引擎崩溃（最该被抓住的回归）恰好落在门禁的盲区里**。
#
#  【rev3 的判据】—— 缺席必须**显式**；"缺席"与"作废"严格区分
#    · **作废**（不变量断言失败）：套件**仍在输出里**，数据行是 ops/s=0
#      ⇒ 走既有"100% 回退 ⇒ 判红"路径（**不改**：实测它工作正常）；
#    · **缺席**：输出里**根本没有那一行**
#      → 基准进程**异常退出**（崩溃/被杀）⇒ **判红**（引擎崩了就是回归；
#        性能门禁不该对崩了的引擎报绿）；
#      → 基准进程**正常退出**（套件被重命名/删除）⇒ **显式 skip + 处置提示**
#        （"基线需重录"），否则该套件的回退永远不会被看见。
#  ⚠ **关键落点**：`_run_binary` 必须**看见进程退出码**——rev2 只要有输出就当
#    "没事"，于是"部分测量"被当成"完整测量"，"缺席"因此**无法被区分**。
#
#  ── rev4：把"全部不可信 ⇒ 一个套件都判不了"从根上拆掉 ──────────────────────
#
#  【rev3 之后的事实（2026-10-23 实测）】
#  · 库内基线 `docs/BENCH/current-bench.txt` 的**每一行**都是 `trusted=NO`
#    （录制离散度 6.28%~58.94%）⇒ 门禁先查"基线自身离散度 ≤ 5%"这一条
#    ⇒ **降级口径一个套件都判不了**。
#  · A/B 口径另有一道闸：`git worktree` 构造基线版本 —— **本仓曾因
#    `.gitattributes` 给二进制挂 `filter=lfs` + 本机无 git-lfs ⇒ post-checkout
#    钩子失败 ⇒ worktree 构造失败 ⇒ A/B 整体降级**（2026-10-23 负责人处置：
#    全仓退出 Git LFS ⇒ 已实测 worktree rc=0、A/B 可用**）。
#  ⇒ **两条口径同时哑火** ⇒ 覆盖矩阵记的 ● 与现实（**零判定**）不符。
#
#  【rev4 做了三件事——**判据本身一个字没动**（5% 阈 / 离散度口径 / A/B 条件）】
#  ① **测量方法**（tools/Bench/Main.cpp）：单次采样窗口太短（1.3~1.7ms）⇒
#     固定大小的调度抖动（~0.3~0.9ms）占比 20%~60% ⇒ 5% 判据永远不达标
#     ⇒ 按"每次采样 ≈ 30ms"重新标定各套件迭代量 ⇒ 同一负载下实测 spread
#     由 18%~89% 降到 1%~9%（负载受控对照见 docs/BENCH/README.md §2.2）。
#  ② **基线文件的 spread 列口径**（`--record`）：原先把**跨轮包络**（机器漂移）
#     写进 `spread_pct`，而判据读该列时指的是**轮内离散度** ⇒ 同一个阈值套在
#     两个统计量上 ⇒ 忙碌机器上基线**恒不可信** ⇒ 改为"各轮轮内离散度的中位数"
#     （与判据同统计量、同阈值）；**跨轮漂移另记第 9 列**（可见、不参与判定）。
#  ③ **零判定显式化**：所有套件都被跳过时**必须**打印醒目告警（"没看到回退"
#     ≠ "没有回退"）—— ★ rev6 起**退出码改为 77**（"判不了" ⇒ 不得冒充"通过"；
#     判红仍会误伤"机器不干净"的环境，但**假绿**更不可接受）。
#
#  ── rev5：把"零判定"从**看不见**变成**看得见 + 有处置建议**（实测根因） ──────────
#
#  【rev4 之后的实测事实（2026-10-24，Release 构型 / 隔离副本）】
#  · 库内基线 `docs/BENCH/current-bench.txt` 是 **b521df8 时代的一次原始输出**
#    （5 个套件 / 8 列 / 采样窗口 1.3~1.7ms）⇒ 每行 `spread_pct` 6.28%~58.94%
#    ⇒ 降级口径的**第一个检查**（库内基线自身离散度 ≤ 5%）就拒掉全部套件
#    ⇒ 零判定 ⇒ 而 rev4 的退出码是 **0** ⇒ ctest 记"Passed"＝**假绿**。
#  · A/B 对照点 = "最后一次改动基线文件的提交" = **b521df8** ⇒ 该提交的**测量方法**
#    （基准载荷源码 + 迭代次数：200000/2000000/500000）与当前工作树
#    （4000000/4000000/4000000/500000/10000000）**完全不同** ⇒ 可比性守卫
#    拒掉**全部 5 个共有套件** ⇒ 零测量 ⇒ rev4 报"一轮都没跑成"，
#    却**不打印任何一条跳过原因** ⇒ 现场无从判断是"跑不动"还是"不可比"。
#  ⇒ **根因不是"环境噪声"，是"对照点停在旧测量方法上"**（锚点该随方法前移，
#    却没有前移：测量方法改了，基线没有与它同次提交重录）。
#
#  【rev5 做了三件事——**判据阈值（0.85 / 过半 / 5% / 10% / 20%）一个字没动**】
#  ① **退出顺序**：逐条判定与原因**先打印**，再决定退出码 ⇒ "不可比"不再被藏起来。
#  ② **聚合诊断**：零判定时区分两种**成因不同、处置也不同**的形态：
#     (a) 对照点不可比（测量方法变了）⇒ 处置 = "基线与测量方法**同一次提交**重录"；
#     (b) 机器/基线太脏（不可信）      ⇒ 处置 = "换低负载窗口重录"。
#  ③ **记录端口径 + 可审计性**：
#     · `spread_pct` 列 = **各轮轮内离散度的中位数**（判据读的**就是**这个统计量；
#       rev4 写的却是"典型轮的重构离散度" ⇒ 同一个 5% 阈被套在两个统计量上）；
#     · 文件头新增 `producer_sha256`（**测量方法指纹**）⇒ 事后可核"这份基线是在
#       哪套测量方法下录的"，与对照点的指纹一比即知方法是否变过（**只诊断、
#       不参与任何判定**）。
#
#  A/B 只消掉**共模**的机器状态漂移：不改 15% 阈值、不删套件、不改载荷、
#  不碰被测代码。真回退在 A/B 下照样判红（见 tools/selftest.py 的 G6 负例）。
#
#  ── rev6：「零判定」的退出码由 **0** 改为 **77**（"判不了" ≠ "通过"） ─────────
#
#  【rev5 之后的事实（2026-10-24 实测）】
#    rev5 的零判定路径**打印**了醒目告警（`⚠⚠ **零判定**`），但**退出码仍是 0**
#    ⇒ 任何把 rc=0 当"通过"的消费者（ctest / 门禁编排 / CI 摘要）都会把它
#    读成**性能达标** ⇒ 这与 AGENTS.md §3.5 第 9 条（门禁的每条失败路径必须
#    归入「产品缺陷（红）」vs「环境未就绪（77/SKIP）」两档之一）冲突：
#    **"判不了"必须报 77，不是 0**（"没测成"与"测了但一个套件都没判"是同一档）。
#
#  【rev6 只改这一条路径——其余路径一字不动】
#    · "**作出了判定**"的 0 / 1 **一字不动**（判红仍判红、判绿仍判绿）；
#    · "**跑不了**"（没有 Release 产出者 / 一轮都没测成）的 77 **一字不动**；
#    · **只有**"测了、但一个套件都没被判（零判定）"：退出码 0 ⇒ **77**，
#      并追加一行明写「本次**没有对任何套件作出判定** ⇒ 不得当作性能达标的
#      证据」。醒目告警（`⚠⚠ 零判定`）与逐条跳过原因**全部保留**（信息不丢）。
#    ⇒ 契约出口码表：**0 通过 / 1 判红 / 2 用法错 / 77 判不了（含零判定）**。
#
#  ── rev7：把「能假绿」修成「要么真判定、要么如实 77（判不了）」 ──────────────
#
#  【rev6 之后仍存在的假绿（2026-10-25 实测，主树 ctest 显示 Passed）】
#    · **假绿**：只要 `judged > 0`（哪怕只判了 **1/11** 个套件）就返回 **0**
#      ⇒ ctest 记 Passed、编排记 GREEN ⇒ **"只判了一个套件"被读成"性能达标"**。
#      rev6 的 77 只覆盖 `judged == 0` ⇒ **缺"判定覆盖率下限"**。
#    · **产出者陈旧**：`find_binary()` 只按**路径名**找二进制 ⇒ 主树
#      `build-release/xgui_bench` 是**几百个提交前**的旧产物（它自报
#      `status_lookup` 迭代 2000000，而当前方法是 4000000）⇒ "当前侧"的判定
#      其实是对**旧代码**作出的 ⇒ 7 个套件被误判成"载荷已变更"、3 个"完全缺席"、
#      只剩 1 个作出判定 ⇒ **假绿的真正来源**。
#    · **恒真断言**：零判定的聚合诊断里，"两侧指纹 ⇒ **不同**"是**写死**的
#      ⇒ 实测两侧指纹**都是** `4dfe204913c62708` 时它仍写"不同"（自相矛盾）。
#    · **归因写死**："根因（实测）：该对照点的测量方法与当前工作树不同"也是写死的
#      ⇒ 本次真实成因是"**产出者陈旧**"（两侧方法源码**相同**）⇒ 写死的归因会把
#      人指向无关提交。
#    · **缺席归因方向反了**：聚合诊断称缺席套件是"对照点版本尚未实现"，
#      实测是**当前侧产出者里没有**（产出者陈旧）⇒ 方向反了。
#
#  【rev7 做了五件事——**性能阈值（15% / 5% / 10% / 20%）一个字都没动**】
#  ① **产出者核验**（同源 / 构型 / 新鲜度）：`CMakeCache.txt` 的
#     `CMAKE_HOME_DIRECTORY`（是否本仓）+ `CMAKE_BUILD_TYPE`（必须 Release）
#     + **新鲜度**（**唯一事实源 = `tools/gatefresh.py`**，本文件**不另写**
#     一份 mtime 比较逻辑——两处漂移＝最贵的缺陷形态之一）
#     ⇒ 任一不满足 ⇒ **77（判不了）**，不是 0（假绿）、不是 1（产品缺陷）。
#  ② **判定覆盖率下限**（具名常量 `MIN_JUDGMENT_COVERAGE`，**依据写在下文**）：
#     候选套件中**作出判定**的比例不足 ⇒ **77（判不了）**，不是 0
#     ⇒ **A/B 与降级两条路径都生效**。
#  ③ **D1 恒真断言 → 真比较**：两侧指纹**真的比**，**两个方向都判**
#     （相同 ⇒ 输出**不得**说"不同"；不同 ⇒ 输出**必须**说"不同"）。
#  ④ **D2 根因归因 → 由证据推导**：至少能区分「两侧测量方法不同」与
#     「当前侧产出者陈旧/不同源」两种成因（归因逻辑**只有一处**：`diagnose_root_cause`）。
#  ⑤ **D5 缺席归因方向**：缺席套件归到**当前侧产出者缺该套件**
#     （或"当前侧载荷已变更"），**不得**再归给"对照点版本尚未实现"。
#
#  ── rev8：把「无 CMakeCache.txt ⇒ 不阻断」这条**留口**收紧为 77（判不了） ──────
#
#  【rev7 之后仍存在的假绿（2026-10-25 实测，隔离副本复算）】
#    rev7 把产出者核验（同源 / 构型 / 新鲜度）做成了硬判据，**但留了一条口**：
#    「产出者所在目录**没有** `CMakeCache.txt`」⇒ 只打一行告警（"新鲜度未核验"）
#    ⇒ **不阻断** ⇒ 退出码仍是 **0**。
#    ⇒ 实测读数：假基准（无 CMakeCache）跑完一轮 ⇒ **rc=0** ⇒ ctest 记 "Passed"
#      ⇒ 门禁编排记 GREEN ⇒ **"三项核验一项都没做"被读成"性能达标"** ⇒ **假绿**
#      （与 rev6 消掉的「零判定 ⇒ 0」、rev7 消掉的「覆盖率不足 ⇒ 0」同族）。
#
#  【rev8 的判据——**只收紧这一条路径**，其余路径一字不动】
#    · **确实没有** `CMakeCache.txt`（文件不存在）⇒ **77（判不了）**：
#      同源 / 构型 / 新鲜度三项**全部不可核验** ⇒ 不得让消费者把它读成"通过"；
#    · **有** `CMakeCache.txt` 但**内容不对**（缺 `CMAKE_HOME_DIRECTORY` /
#      构型不是 Release / 产出者陈旧）⇒ **仍走 rev7 既有的 77 分支** ⇒ 两档不混；
#    · 性能阈值（15% / 5% / 10% / 20%）、判定覆盖率下限、退出码表**一个字都没动**。
#    ⇒ 契约出口码表：**0 通过 / 1 判红 / 2 用法错 / 77 判不了**（含零判定、
#      覆盖率不足、**产出者不可核验**）。
#    ⚠ **前置条件**：本条收紧**要求负例夹具先升级**（`tools/benchgate_neg.py`
#      的自包含夹具必须带**真** `CMakeCache.txt`）⇒ 否则"自包含的负例套件"
#      会被这条新规则打死（门禁自己的负例跑不了 ⇒ 更坏）⇒ **顺序不可颠倒**。
#
#  用法：
#      python3 tools/benchgate.py --record        # 记录基线（多轮稳健聚合）
#      python3 tools/benchgate.py --check         # 门禁比对（默认走 A/B 口径）
#      python3 tools/benchgate.py --check --no-ab # 强制降级口径（与库内基线比）
# =============================================================================
"""XGUI 性能基线门禁（G6）—— 多轮 + 稳健统计 + 同会话 A/B 交错测量。"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
from dataclasses import dataclass, field
from datetime import datetime, timezone

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASELINE = os.path.join(REPO, "docs", "BENCH", "current-bench.txt")

# A/B 基线版本的构造目录（独立于真仓库的工作树；build/ 已被 .gitignore 排除）
AB_ROOT = os.path.join(REPO, "build", "bench-baseline")
AB_BUILD_DIR = os.path.join(AB_ROOT, "build")
AB_WORKTREE = os.path.join(AB_ROOT, "wt")
AB_STAMP = os.path.join(AB_ROOT, "stamp.json")

REGRESSION_LIMIT = 0.15       # 回退 15% 判红（**不放宽**）
DEFAULT_ROUNDS = 12          # 每套件测量轮数（偶数 ⇒ 配对顺序左右均衡）
MIN_ROUNDS = 3               # 硬下限：单轮判定是本门禁翻车的根因
MAX_SPREAD_PCT = 5.0         # 单轮内部离散度上限（沿用既有口径）
MAX_CROSS_SPREAD_PCT = 10.0  # 跨轮离散度上限（降级口径用）
MAX_DRIFT_MAD_PCT = 20.0     # 配对比值 MAD 的"机器漂移"上限（超过 ⇒ 测量作废）
MIN_REGRESS_FRAC = 0.50      # 判红所需：回退超阈的配对轮次占比须**过半**
MAX_REGRESS_FRAC = 0.50      # 判绿所需：回退超阈的配对轮次占比不得超过一半

#: **零判定**（测了，但**没有对任何套件作出判定**）⇒ 退出码。
#:
#: ⚠ **77 = "判不了"**（ctest 的 SKIP 码），**不是 0**：
#:   rc=0 会被任何把"退出码非零"当"失败"的消费者读成**性能达标** ⇒ 假绿。
#:   ⇒ 与 AGENTS.md §3.5 第 9 条同源：门禁的每条失败路径必须归入
#:     「产品缺陷（红）」vs「环境未就绪（77/SKIP）」两档之一。
#: ⇒ 本常量被 tools/selftest.py 的回归断言**钉死**（改回 0 ⇒ 自检立刻报红）。
ZERO_VERDICT_RC = 77

#: **判定覆盖率下限**（rev7）：**候选套件**中"实际作出判定"的比例下限。
#:
#: ⚠ **依据（为什么是这个比例）**——这不是拍脑袋的数，是**"零判定 ⇒ 77"那条
#:   纪律的连续化**：
#:   门禁的结论「**未判出**超阈回退」是对**候选套件集合**的**概括**；候选套件
#:   = 两侧（A/B）或库内基线（降级）**都有对照对象**的套件。
#:   若被判定者**不足候选集合的一半** ⇒ "**未判定**的那部分"与"**判定过**的那部分"
#:   **体量相当** ⇒ 该概括**不成立** ⇒ 「没看到回退」**不构成**「没有回退」的证据
#:   ⇒ 归入「**判不了**」(77/SKIP) 这一档。
#:   ⇒ 同一把尺量 0/1（零判定）与 1/2（半数以下）⇒ **不留"1 个套件判绿"的缝**。
#: ⚠ **不是**新的性能阈值：15% / 5% / 10% / 20% **一个字都没动**；本阈值只管
#:   "**判了多少**"，不管"判出来的数好不好"。
MIN_JUDGMENT_COVERAGE = 0.5

#: 参与「**产出者新鲜度**」判据的源码根（像素/测量影响源码）。
#: ⇒ 交给 `tools/gatefresh.py`（**唯一事实源**），本文件**不另写**一份 mtime 比较。
FRESH_SOURCE_ROOTS = ["src", "include", "tools/Bench"]


# ── 数据结构 ───────────────────────────────────────────────────────────────
@dataclass
class SuiteStat:
    """一轮测量里某个套件的读数（列与 xgui_bench 的输出逐列对应）。"""
    name: str
    iterations: int
    ops: float
    min_ns: int
    median_ns: int
    max_ns: int
    spread_pct: float
    trusted: bool


@dataclass
class Verdict:
    """某个套件的判定结果。"""
    name: str
    status: str                      # "ok" / "REGRESSION" / "skip"
    reason: str = ""                 # 跳过原因（status == "skip" 时必填）
    base: float | None = None        # 基线代表值（ops/s）
    cur: float | None = None         # 当前代表值（ops/s）
    delta: float | None = None       # 相对变化（%）
    detail: str = ""                 # 补充说明（轮次序列等）


@dataclass
class BenchRun:
    """**一次**基准程序的执行结果。

    ⚠ **退出码必须被看见**（rev3 的关键落点）：基准进程**中途崩溃**（某个套件
    把进程弄挂）或输出被截断时，它**已经打印**的套件行仍然有效，但**其后的套件
    全部缺席**。旧实现只要"有输出"就当没事 ⇒ "部分测量"被当成"完整测量" ⇒
    "缺席"因此**无法被区分**出来 ⇒ 引擎崩溃落在门禁的盲区里。
    ⇒ `crashed`（rc != 0）是"缺席"可被归因的前提。
    """
    suites: dict[str, SuiteStat] = field(default_factory=dict)
    raw: str = ""                    # 原始输出（解析用）
    err: str = ""                    # 非空 ⇒ 本次**不是**一次干净的全量测量
    rc: int = 0                      # 进程退出码
    crashed: bool = False            # rc != 0 ⇒ 进程异常退出（崩溃/被杀）


# ── 解析 ───────────────────────────────────────────────────────────────────
def parse_bench_output(text: str) -> dict[str, SuiteStat]:
    """解析一轮 xgui_bench 的输出。

    列与 tools/Bench/Bench.cpp 的 printf 一一对应：
    suite / samples / op_per_sec / min_ns / median_ns / max_ns / spread_pct / trusted
    """
    suites: dict[str, SuiteStat] = {}
    for line in text.splitlines():
        if line.startswith("#") or not line.strip():
            continue
        parts = line.split("\t")
        if len(parts) < 7:
            continue
        name = parts[0].strip()
        try:
            iterations = int(parts[1])
            ops = float(parts[2])
            min_ns = int(parts[3])
            median_ns = int(parts[4])
            max_ns = int(parts[5])
            spread = float(parts[6])
        except ValueError:
            continue
        trusted = True
        if len(parts) > 7:
            trusted = parts[7].strip().lower() == "yes"
        suites[name] = SuiteStat(name, iterations, ops, min_ns, median_ns,
                                 max_ns, spread, trusted)
    return suites


def parse_bench_header(text: str) -> dict[str, str]:
    """解析采样口径（samples / warmup / 取值约定）—— A/B 可比性守卫用。"""
    for line in text.splitlines():
        if line.startswith("# samples="):
            m = re.search(r"samples=(\d+)", line)
            w = re.search(r"warmup=(\d+)", line)
            return {
                "samples": m.group(1) if m else "",
                "warmup": w.group(1) if w else "",
                "convention": "min" if "min is the baseline value" in line else "other",
            }
    return {}


def parse_baseline(text: str) -> dict[str, float]:
    """库内基线：套件名 → 基线 ops/s（列 3）。"""
    rates: dict[str, float] = {}
    for line in text.splitlines():
        if line.startswith("#") or not line.strip():
            continue
        parts = line.split("\t")
        if len(parts) < 3:
            continue
        try:
            rates[parts[0]] = float(parts[2])
        except ValueError:
            continue
    return rates


def parse_baseline_meta(text: str) -> dict[str, dict]:
    """库内基线的完整元信息（ops/s + 录制时的离散度 + 可信标记）。

    ⚠ 列 7（`spread_pct`）的口径 = **轮内离散度**（(max-min)/min，与判据同一
    统计量、同一 5% 阈值）；列 9（`cross_round_spread_pct`，rev4 新增，可缺省）
    = **跨轮包络**（机器漂移）⇒ **只可见、不参与"可信"判定**。
    旧格式（8 列、无列 9）照样解析（列 9 缺省为 None）。
    """
    out: dict[str, dict] = {}
    for line in text.splitlines():
        if line.startswith("#") or not line.strip():
            continue
        parts = line.split("\t")
        if len(parts) < 3:
            continue
        try:
            ops = float(parts[2])
        except ValueError:
            continue
        meta = {"ops": ops, "spread": None, "trusted": None, "cross": None}
        if len(parts) > 6:
            try:
                meta["spread"] = float(parts[6])
            except ValueError:
                pass
        if len(parts) > 7:
            meta["trusted"] = parts[7].strip().lower() == "yes"
        if len(parts) > 8:
            try:
                meta["cross"] = float(parts[8])
            except ValueError:
                pass
        out[parts[0]] = meta
    return out


# ── 找二进制 / 跑一轮 ─────────────────────────────────────────────────────
def find_binary(explicit: str | None = None) -> str | None:
    """找 **release 构型**的基准二进制。

    ⚠ **绝不回退到 Debug 构建**：Debug 二进制的耗时比 release 慢数倍，
    拿它与 release 基线比较会得出"几十个百分点的假回退"。
    ⇒ 找不到 release 二进制就报 SKIPPED（退出码 77），**不回退**。
    """
    if explicit:
        return explicit if os.path.exists(explicit) else None
    rels = ["build-release/xgui_bench", "build-release/tools/xgui_bench"]
    if os.name == "nt":
        # Windows 侧没有 release 构建；但若有人手工放了 .exe/.bat，优先认它
        rels = ["build-release/xgui_bench.exe", "build-release/tools/xgui_bench.exe",
                "build-release/xgui_bench.bat", "build-release/tools/xgui_bench.bat"] + rels
    for rel in rels:
        path = os.path.join(REPO, rel.replace("/", os.sep))
        if os.path.exists(path):
            return path
    return None


# ── 产出者核验（rev7 / D4：同源 · 构型 · 新鲜度）────────────────────────────
def bench_build_dir(binary: str) -> str:
    """由基准二进制路径反推它的 **CMake 构建目录**。

    约定（与 CMake 的产物布局一致）：`xgui_bench` 落在 `<build>/`，
    `tools/xgui_bench` 落在 `<build>/tools/` ⇒ 后者的构建目录是它的**上一级**。
    """
    d = os.path.dirname(os.path.abspath(binary))
    if os.path.basename(d) == "tools":
        d = os.path.dirname(d)
    return d


def read_cmake_cache(build_dir: str) -> dict[str, str]:
    """读 `<build_dir>/CMakeCache.txt` 的键值（格式 `KEY:TYPE=VALUE`）。

    返回空字典 ⇒ **要么**该构建目录**没有** CMake 缓存文件，**要么**文件存在但
    里面**没有可解析的键值** ⇒ 两种情形的**归属**由调用方区分
    （rev8：前者 ⇒ 判不了；后者 ⇒ 走"内容不对"的既有 77 分支）。
    """
    out: dict[str, str] = {}
    path = os.path.join(build_dir, "CMakeCache.txt")
    if not os.path.exists(path):
        return out
    for line in _read_text(path).splitlines():
        if not line or line.startswith("//") or line.startswith("#"):
            continue
        key, sep, value = line.partition("=")
        if not sep:
            continue
        key = key.split(":", 1)[0].strip()
        if key:
            out[key] = value.strip()
    return out


def _same_path(a: str, b: str) -> bool:
    """两个路径是否指向同一处（解析符号链接后再比）。"""
    try:
        return os.path.realpath(a) == os.path.realpath(b)
    except OSError:
        return False


def load_gatefresh():
    """加载 `tools/gatefresh.py`（**产出者新鲜度判据的唯一事实源**）。

    ⚠ **本文件绝不另写一份 mtime 比较逻辑**：新鲜度判据一旦出现**两处实现**
      ⇒ 两处必然漂移 ⇒ 那正是本仓最贵的缺陷形态之一（"头在承诺、实现是空壳"
      的同族：判据在 A 文件里、B 文件里各活一份）。
    ⇒ 这里只做**加载**；判据本身全部委托给 `gatefresh.producer_freshness`。
    ⚠ 加载不到 ⇒ 返回 None ⇒ 调用方**如实登记"新鲜度未核验"**，绝不假装通过。
    """
    path = os.path.join(REPO, "tools", "gatefresh.py")
    if not os.path.exists(path):
        return None
    try:
        import importlib.util
        spec = importlib.util.spec_from_file_location("xgui_gatefresh", path)
        if spec is None or spec.loader is None:
            return None
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        return mod
    except Exception as exc:                       # 加载失败 ⇒ 判不了，不崩门禁
        print("[benchgate] ⚠ 无法加载 tools/gatefresh.py：%s" % exc, file=sys.stderr)
        return None


def check_producer(binary: str) -> tuple[list[str], list[str]]:
    """核验**当前侧产出者**：**同源**？**构型**？**新鲜**？

    返回 (问题列表, 证据列表)。**问题非空 ⇒ 判不了 ⇒ 77**（不是 0 假绿、
    也不是 1——1 是"产品缺陷"，产出者不可用不是产品缺陷）。

    ⚠ **为什么必须核验**：rev7 之前 `find_binary()` **只按路径名找** ⇒ 主树那个
      **几百个提交前**的旧产物会被当成"当前侧"⇒ "当前侧"的判定其实是对
      **旧代码**作出的 ⇒ 假绿的真正来源。
    ⚠ **rev8 收紧（负责人裁定，2026-10-25）**：「**没有** `CMakeCache.txt`」
      这条留口**取消** ⇒ 归入「**判不了**」(77/SKIP) 这一档 ⇒ 理由与处置
      **必须显式打印**（见下面那条 `problems`）。
      ⚠ **只针对"文件确实不存在"**："文件存在但**内容不对**"（缺
      `CMAKE_HOME_DIRECTORY` / 构型不是 Release / 产出者陈旧）⇒ **仍走下面
      既有的 77 分支** ⇒ 两档**不混**。
    """
    problems: list[str] = []
    evidence: list[str] = []
    build_dir = bench_build_dir(binary)
    cache_path = os.path.join(build_dir, "CMakeCache.txt")
    if not os.path.exists(cache_path):
        # ★ **rev8**：这条**留口**已取消 ⇒ "不可核验" ⇒ **77（判不了）**。
        #   ⚠ **为什么**：留口 ⇒ 产出者核验整条判据**可被绕过** ⇒ rc 仍是 0 ⇒
        #     ctest 记 "Passed" / 门禁编排记 GREEN ⇒ **"三项核验一项都没做"
        #     被读成"性能达标"** ⇒ **假绿**（与 rev6/rev7 消掉的两族同源）。
        #   ⚠ **本分支只覆盖"文件确实不存在"** ⇒ "文件存在但内容不对"在下面
        #     走既有的 77 分支（缺 HOME_DIRECTORY / 构型不对 / 陈旧）。
        problems.append(
            "产出者所在目录**没有 CMakeCache.txt**（%s）⇒ **同源 / 构型 / 新鲜度"
            "三项全部不可核验**（读不到 CMAKE_HOME_DIRECTORY / CMAKE_BUILD_TYPE）"
            "⇒ **判不了**（不是通过，也不是产品缺陷）" % build_dir)
        problems.append(
            "处置：产出者必须是 **CMake 构建出的 Release** 产物（其构建目录会生成 "
            "CMakeCache.txt）⇒ `bash tools/build_wsl.sh build release`；"
            "自包含 / 手工放置的基准程序**无法被本门禁核验** ⇒ 不能用它判性能")
        evidence.append("产出者构建目录：%s" % build_dir)
        evidence.append("CMakeCache.txt：**不存在** ⇒ 同源 / 构型 / 新鲜度三项"
                        "**都没核验**（产出者 %s）" % binary)
        return problems, evidence
    cache = read_cmake_cache(build_dir)

    home = cache.get("CMAKE_HOME_DIRECTORY", "")
    build_type = cache.get("CMAKE_BUILD_TYPE", "")
    evidence.append("产出者构建目录：%s" % build_dir)
    evidence.append("CMAKE_HOME_DIRECTORY=%s" % (home or "(缺)"))
    evidence.append("CMAKE_BUILD_TYPE=%s" % (build_type or "(缺)"))
    if not home:
        problems.append("产出者的 CMakeCache.txt 缺 CMAKE_HOME_DIRECTORY ⇒ "
                        "**同源性不可核验**")
    elif not _same_path(home, REPO):
        problems.append("产出者**不同源**：CMAKE_HOME_DIRECTORY=%s ≠ 本仓 %s ⇒ "
                        "它测的不是本仓的代码" % (home, REPO))
    if build_type.lower() != "release":
        problems.append("产出者**构型不对**：CMAKE_BUILD_TYPE=%s（性能基线必须"
                        "**Release**；Debug 的耗时比 release 慢数倍 ⇒ 比值毫无"
                        "意义）" % (build_type or "(未设置)"))

    # ★ **新鲜度**：判据在 `tools/gatefresh.py`（唯一事实源）——此处**只调用**。
    #   ⚠ 接缝：若该模块尚未落地（本仓并行开发中），**不得**在此另写一份
    #     mtime 比较逻辑 ⇒ 只能如实登记"**新鲜度未核验**"⇒ 判不了 ⇒ 77。
    gatefresh = load_gatefresh()
    if gatefresh is None:
        problems.append("**新鲜度未核验**：tools/gatefresh.py 不可用"
                        "（此处应调用 gatefresh.producer_freshness；"
                        "本文件**不另写**一份 mtime 比较逻辑）")
    else:
        try:
            fresh, detail = gatefresh.producer_freshness(
                binary, REPO, FRESH_SOURCE_ROOTS, build_dir=build_dir)
        except Exception as exc:
            problems.append("新鲜度判据调用失败：%s ⇒ **未核验**" % exc)
        else:
            evidence.append("产出者新鲜度：%s" % detail)
            if not fresh:
                problems.append("产出者**不是当前构建**（陈旧）：%s" % detail)
                # ⚠ `gatefresh` 的通用处置提示是**通用构型**（它服务于像素类门禁），
                #   而**本门禁只认 Release** ⇒ 必须把 Release 口径的处置**明写**出来，
                #   否则现场照着通用提示走会得到一个 **Debug** 产出者（假回退）。
                problems.append("本门禁的产出者必须是 **Release** 构型 ⇒ 处置："
                                "`bash tools/build_wsl.sh build release`")
    return problems, evidence


def _run_binary(binary: str, args: list[str] | None = None) -> BenchRun:
    """跑一次基准程序。返回 (BenchRun：套件表 / 原始输出 / 错误说明 / 退出码)。

    ⚠ **rev3 的关键落点：退出码必须被看见**。
    旧实现在"有输出"时**完全忽略** `proc.returncode` ⇒ 基准进程**中途崩溃**
    （某个套件把进程弄挂）或输出被截断时，"部分测量"被当成"完整测量"⇒
    崩溃点之后的套件**根本不在** `suites` 里 ⇒ 上层按"套件名集合求交"判定时
    把它们**静默丢弃**（无判定、无告警）⇒ 引擎崩溃落在门禁的盲区里。

    ⇒ 现在：**非零退出码 = 部分测量**（已打印的行仍有效，其后的套件**缺席**），
      错误说明里如实写明，交给上层把"缺席"变成**显式判定**。
    """
    try:
        proc = subprocess.run([binary, *(args or [])], cwd=REPO,
                              capture_output=True, text=True, timeout=900)
    except OSError as exc:
        return BenchRun({}, "", "无法执行基准程序：%s" % exc)
    except subprocess.TimeoutExpired:
        return BenchRun({}, "", "基准程序执行超时")
    out = proc.stdout or ""
    suites = parse_bench_output(out)
    if not suites:
        # 一行都没产出 ⇒ 本次**没有**任何测量（整轮作废）。
        # ⚠ rc != 0 时这仍是"崩溃"的证据（见 `crashed`），不得被当成"跑不了"。
        if proc.returncode != 0:
            return BenchRun({}, out,
                            "基准进程异常退出（rc=%d）⇒ 无任何测量输出" % proc.returncode,
                            proc.returncode, True)
        return BenchRun({}, out, "基准程序无有效输出（rc=%d）" % proc.returncode,
                        proc.returncode, False)
    if proc.returncode != 0:
        # **部分测量**：已打印的行仍然有效（照常参与判定），但其后的套件**缺席**
        # ⇒ 上层必须把"缺席"变成显式判定，绝不静默丢弃。
        return BenchRun(suites, out,
                        "基准进程异常退出（rc=%d）⇒ 测量不完整（其后的套件全部缺席）"
                        % proc.returncode,
                        proc.returncode, True)
    return BenchRun(suites, out, "", proc.returncode, False)


def run_bench_once(binary: str) -> BenchRun:
    """跑**一轮**基准（一次独立进程，跑全部套件）。"""
    return _run_binary(binary)


def run_suite_once(binary: str, suite: str
                   ) -> tuple[float | None, float | None, str]:
    """只跑**一个套件**（基准程序原生支持按名过滤）。

    这是"紧邻配对"的关键：只测一个套件 ⇒ 一次进程 ~0.2~0.4s ⇒ 基线/当前
    两次测量之间只隔 ~0.2s ⇒ 机器状态漂移对两侧**近似共模**。

    ⚠ 进程异常退出（崩溃）时本套件**没有测量** ⇒ err 非空 ⇒ 该配对轮作废
      （上层如实报告"有效配对轮次不足"，**不静默**）。
    """
    run = _run_binary(binary, [suite])
    if run.err and not run.suites:
        return None, None, run.err
    stat = run.suites.get(suite)
    if stat is None:
        return None, None, "输出中无此套件"
    return stat.ops, stat.spread_pct, ""


# ── 统计工具 ───────────────────────────────────────────────────────────────
def median(values: list[float]) -> float:
    return float(statistics.median(values))


def rel_spread(values: list[float]) -> float:
    """相对离散度（与基准框架同口径：(max - min) / min）。"""
    if not values:
        return 0.0
    lo = min(values)
    hi = max(values)
    if lo <= 0:
        return 0.0
    return (hi - lo) * 100.0 / lo


def mad_pct(values: list[float], center: float | None = None) -> float:
    """**中位绝对偏差**（相对百分比）—— 抗单轮离群的离散度量。

    为什么不用极差(max-min)：一个离群轮就能把极差放大到不可用 ⇒
    "一轮噪声 ⇒ 整个套件作废"。MAD 只看中位数附近的轮次。
    """
    if not values:
        return 0.0
    c = median(values) if center is None else center
    if c == 0:
        return 0.0
    return statistics.median([abs(v - c) for v in values]) * 100.0 / abs(c)


# ── 机器状态（负载） ───────────────────────────────────────────────────────
def machine_load() -> str:
    """读 1/5/15 分钟负载均值——并行编译会污染测量，报告里必须写明。"""
    try:
        with open("/proc/loadavg", encoding="utf-8") as f:
            parts = f.read().split()
        return "%s/%s/%s" % (parts[0], parts[1], parts[2])
    except OSError:
        return "未知"


def _utc_now() -> str:
    """UTC 时间戳（基线出处用；与本机时区无关 ⇒ 跨机器可比）。"""
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


#: 参与"测量方法指纹"的基准生产者文件（载荷 + 采样框架）。
PRODUCER_FILES = ("tools/Bench/Main.cpp", "tools/Bench/Bench.cpp")


def producer_fingerprint(texts: dict[str, str] | None = None) -> str:
    """**测量方法指纹**：`tools/Bench/{Main.cpp,Bench.cpp}` 的内容哈希。

    为什么需要它（rev5 的实测根因）：
      A/B 对照点 = "最后一次改动基线文件的提交"。若**测量方法**在那之后被改过
      （迭代量重新标定、载荷函数改名……），对照点上的二进制与当前工作树
      **测的不是同一件事** ⇒ 可比性守卫必须拒绝 ⇒ 门禁零判定。
      ⇒ 基线文件里带上"录这份基线时的测量方法指纹" ⇒ 事后可核；
        对照点上也能算出同一指纹 ⇒ 两者不等 ⇒ **当场就能说清根因**。

    ⚠ 指纹**只用于诊断与审计**，**不参与任何判定**（不新增判据、不放宽判据）。
    """
    h = hashlib.sha256()
    for rel in PRODUCER_FILES:
        body = (texts or {}).get(rel)
        if body is None:
            body = _read_text(os.path.join(REPO, rel.replace("/", os.sep)))
        h.update(rel.encode("utf-8"))
        h.update(b"\0")
        h.update(body.encode("utf-8"))
        h.update(b"\0")
    return h.hexdigest()[:16]


def producer_fingerprint_at(sha: str) -> str:
    """某个提交上的**测量方法指纹**（`git show` 取同一批文件）。"""
    texts: dict[str, str] = {}
    for rel in PRODUCER_FILES:
        texts[rel] = _git_show(sha, rel)
    return producer_fingerprint(texts)


# ── A/B：基线版本的构造 ────────────────────────────────────────────────────
def git(*args: str) -> subprocess.CompletedProcess | None:
    try:
        return subprocess.run(["git", *args], cwd=REPO, capture_output=True, text=True)
    except OSError:
        return None


def baseline_revision() -> str | None:
    """基线录制版本 = **最后一次改动基线文件**的提交。

    为什么不写死 SHA：基线重录 ⇒ 该提交自动更新 ⇒ A/B 永远对着
    "产生这份基线的代码"跑；写死则会在重录后悄悄过期（比没有 A/B 更坏）。
    """
    if not os.path.isdir(os.path.join(REPO, ".git")):
        return None
    rel = os.path.relpath(BASELINE, REPO).replace(os.sep, "/")
    proc = git("log", "-1", "--format=%H", "--", rel)
    if proc is None or proc.returncode != 0:
        return None
    return (proc.stdout or "").strip() or None


def _ab_binary_path() -> str | None:
    for name in ("xgui_bench", "xgui_bench.exe"):
        path = os.path.join(AB_BUILD_DIR, name)
        if os.path.exists(path):
            return path
    return None


def build_ab_binary(sha: str) -> tuple[bool, str]:
    """用 `git worktree` + 独立构建目录造出**基线版本**的 xgui_bench。

    ⚠ **不改动真仓库的工作树**：worktree 是独立检出，登记信息写在
      .git/worktrees/ 下，验完即撤（`git worktree remove` + `prune`）。
    """
    if shutil.which("cmake") is None:
        return False, "本机无 cmake ⇒ 无法构建基线版本"
    os.makedirs(AB_ROOT, exist_ok=True)
    git("worktree", "remove", "--force", AB_WORKTREE)
    shutil.rmtree(AB_WORKTREE, ignore_errors=True)
    shutil.rmtree(AB_BUILD_DIR, ignore_errors=True)
    proc = git("worktree", "add", "--detach", AB_WORKTREE, sha)
    if not os.path.exists(os.path.join(AB_WORKTREE, "CMakeLists.txt")):
        # ⚠ **原出处（2026-10-22 真实事故）**：本仓的 `.gitattributes` 曾给二进制挂
        #   `filter=lfs diff=lfs merge=lfs` ⇒ git-lfs 未安装时 **`post-checkout` 钩子
        #   直接失败** ⇒ `git worktree add` 报错 ⇒ **A/B 口径在本机不可用**
        #   ⇒ 性能门禁退化为"只测得到单侧"⇒ 实测不可信 ⇒ 实质恒 SKIP。
        # ⚠ **现状订正（2026-10-23，负责人处置）**：仓内 **全仓退出 Git LFS**
        #   （二进制扩展名只保留 `-text`），且 `.git/hooks/` 下由 git-lfs 安装的
        #   三个钩子已移除 ⇒ **worktree 构造现已实测通过**（`git worktree add` rc=0）。
        # ⇒ 下面这句提示**只保留"仍失败"时的通用排查方向**（钩子/磁盘/路径占用），
        #   **不再把 git-lfs 当作本机常态原因**（那会误导人往错的方向排查）。
        return False, ("worktree 构造失败（git worktree add rc=%s；"
                       "请查 post-checkout/post-merge 钩子、磁盘空间与目标路径占用；"
                       "本仓已全仓退出 Git LFS，git-lfs 不再是本机常态原因）"
                       % (proc.returncode if proc else "n/a"))
    cfg = subprocess.run(
        ["cmake", "-S", AB_WORKTREE, "-B", AB_BUILD_DIR, "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release", "-DXGUI_BUILD_TESTS=OFF",
         "-DXGUI_WITH_GTEST=OFF", "-DXGUI_SANITIZE="],
        capture_output=True, text=True)
    if cfg.returncode != 0:
        return False, "基线版本 cmake 配置失败：%s" % (cfg.stderr or cfg.stdout)[-400:]
    bld = subprocess.run(
        ["cmake", "--build", AB_BUILD_DIR, "--target", "xgui_bench", "-j", "8"],
        capture_output=True, text=True)
    binary = _ab_binary_path()
    if bld.returncode != 0 or not binary:
        return False, "基线版本编译失败：%s" % (bld.stderr or bld.stdout)[-400:]
    with open(AB_STAMP, "w", encoding="utf-8") as f:
        json.dump({"sha": sha, "binary": binary}, f, ensure_ascii=False)
    git("worktree", "remove", "--force", AB_WORKTREE)
    git("worktree", "prune")
    shutil.rmtree(AB_WORKTREE, ignore_errors=True)
    return True, "ok"


def ab_binary(build: str = "auto") -> tuple[str | None, str]:
    """取（必要时构造）基线版本的 xgui_bench。返回 (路径, 说明)。"""
    if not os.path.isdir(os.path.join(REPO, ".git")):
        return None, "当前目录不是 git 仓库 ⇒ 无基线版本可比（降级口径）"
    sha = baseline_revision()
    if not sha:
        return None, "无法确定基线录制版本（git log 失败）⇒ 降级口径"
    stamp = {}
    if os.path.exists(AB_STAMP):
        try:
            with open(AB_STAMP, encoding="utf-8") as f:
                stamp = json.load(f)
        except (OSError, ValueError):
            stamp = {}
    binary = _ab_binary_path()
    if binary and stamp.get("sha") == sha:
        return binary, "复用已构建的基线版本 %s" % sha[:12]
    if build == "never":
        return None, "未构建基线版本（--ab-build never）⇒ 降级口径"
    ok, why = build_ab_binary(sha)
    if not ok:
        return None, "%s ⇒ 降级口径" % why
    return _ab_binary_path(), "已构建基线版本 %s" % sha[:12]


# ── A/B 可比性守卫 ─────────────────────────────────────────────────────────
def _read_text(path: str) -> str:
    try:
        with open(path, encoding="utf-8") as f:
            return f.read()
    except OSError:
        return ""


def _git_show(sha: str, path: str) -> str:
    proc = git("show", "%s:%s" % (sha, path))
    if proc is None or proc.returncode != 0:
        return ""
    return proc.stdout or ""


def _func_text(text: str, name: str) -> str:
    """取出 `name(...) { ... }` 的函数源码（按花括号配平）。"""
    m = re.search(r"\b%s\s*\([^)]*\)\s*\{" % re.escape(name), text)
    if not m:
        return ""
    i = m.end() - 1
    depth = 0
    while i < len(text):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[m.start():i + 1]
        i += 1
    return ""


def _suite_bench_fn(text: str, suite: str) -> str:
    """从 `xgbench::Register("套件名", &benchFn, iters)` 里取出基准函数名。"""
    m = re.search(r'Register\(\s*"%s"\s*,\s*&(\w+)' % re.escape(suite), text)
    return m.group(1) if m else ""


def _payload_fn(text: str, bench_fn: str) -> str:
    """从基准函数体里取出它调用的载荷函数名（`xgbench::Sample(&opXxx, ...)`）。"""
    body = _func_text(text, bench_fn)
    m = re.search(r"Sample\(\s*&(\w+)", body)
    return m.group(1) if m else ""


def ab_payload_guard(base_sha: str, suites: list[str]) -> tuple[dict[str, str], str]:
    """守卫：两侧测的**必须是同一件事**。

    返回 (套件名 → 不可比原因, 全局说明)。
    """
    reasons: dict[str, str] = {}
    base_main = _git_show(base_sha, "tools/Bench/Main.cpp")
    cur_main = _read_text(os.path.join(REPO, "tools", "Bench", "Main.cpp"))
    base_bench = _git_show(base_sha, "tools/Bench/Bench.cpp")
    cur_bench = _read_text(os.path.join(REPO, "tools", "Bench", "Bench.cpp"))
    if not base_main or not cur_main:
        return reasons, "无法比对基准载荷源码（git show / 读文件失败）⇒ 未做载荷守卫"
    if _func_text(base_bench, "Sample") != _func_text(cur_bench, "Sample"):
        for name in suites:
            reasons[name] = "基准框架的采样方法（xgbench::Sample）两侧不一致 ⇒ A/B 不可比"
        return reasons, "采样方法已变更"
    for name in suites:
        fn_b = _suite_bench_fn(base_main, name)
        fn_c = _suite_bench_fn(cur_main, name)
        if not fn_b or not fn_c:
            reasons[name] = "基准载荷函数定位失败 ⇒ A/B 不可比"
            continue
        if _func_text(base_main, fn_b) != _func_text(cur_main, fn_c):
            reasons[name] = "基准载荷（%s）两侧不一致 ⇒ A/B 不可比" % fn_c
            continue
        pay_b = _payload_fn(base_main, fn_b)
        pay_c = _payload_fn(cur_main, fn_c)
        if pay_b and pay_c and _func_text(base_main, pay_b) != _func_text(cur_main, pay_c):
            reasons[name] = "基准载荷函数（%s）两侧不一致 ⇒ A/B 不可比" % pay_c
    return reasons, "ok"


# ── 测量 ───────────────────────────────────────────────────────────────────
def measure_ab_suite(base_bin: str, cur_bin: str, suite: str, rounds: int
                     ) -> tuple[list[float], list[float], list[float], list[float],
                                list[str]]:
    """**紧邻配对**测量单个套件：每轮 base(套件) ↔ cur(套件)。

    · 偶数轮先基线后当前，奇数轮先当前后基线 ⇒ 抵消"先跑的那份吃亏"
      （冷页缓存 / 频率爬坡）这类**顺序效应**；
    · 两次测量只隔 ~0.2s ⇒ 机器状态漂移对两侧**近似共模**，在比值里被约掉。

    返回 (基线各轮 ops, 当前各轮 ops, 基线各轮离散度, 当前各轮离散度, 错误)。
    """
    base_ops: list[float] = []
    cur_ops: list[float] = []
    base_spread: list[float] = []
    cur_spread: list[float] = []
    errors: list[str] = []
    for i in range(rounds):
        order = [("基线", base_bin), ("当前", cur_bin)]
        if i % 2 == 1:
            order.reverse()
        got: dict[str, tuple[float, float]] = {}
        for label, binary in order:
            ops, spread, err = run_suite_once(binary, suite)
            if err:
                errors.append("第 %d 轮 %s：%s" % (i + 1, label, err))
                continue
            got[label] = (ops, spread)
        if "基线" in got and "当前" in got:
            base_ops.append(got["基线"][0])
            cur_ops.append(got["当前"][0])
            base_spread.append(got["基线"][1])
            cur_spread.append(got["当前"][1])
    return base_ops, cur_ops, base_spread, cur_spread, errors


def measure_current(binary: str, rounds: int
                    ) -> tuple[list[dict | None], list[str], list[str]]:
    """只测当前版本：rounds 轮（每轮一次独立进程，跑全部套件）。

    返回 (各轮套件表, 整轮作废的错误, 崩溃说明)。

    ⚠ **部分测量**（进程崩溃、但已打印若干套件行）的轮次**照常计入** series
      —— 已打印的行是**有效**的测量，应当参与判定；而"其后的套件缺席"必须被
      上层变成**显式判定**（`crashes` 携带崩溃证据）。
    """
    series: list[dict | None] = []
    errors: list[str] = []
    crashes: list[str] = []
    for i in range(rounds):
        run = run_bench_once(binary)
        if run.crashed:
            crashes.append("第 %d 轮：%s" % (i + 1, run.err))
        if not run.suites:
            # 一行都没产出 ⇒ 本轮没有任何测量 ⇒ 整轮作废（如实记为错误）
            errors.append("第 %d 轮：%s" % (i + 1, run.err))
            series.append(None)
            continue
        series.append(run.suites)
    return series, errors, crashes


# ── 判定 ───────────────────────────────────────────────────────────────────
def judge_absent_suite(name: str, crash: str, ref_desc: str) -> Verdict:
    """基线有、当前测量中**完全缺席**的套件 ⇒ **显式判定**（绝不静默丢弃）。

    ⚠ 与"**作废**"严格区分（两者不是一回事，判定路径也不同）：
      · **作废**（不变量断言失败）：套件**仍在输出里**，数据行是 ops/s=0
        ⇒ 走既有"100% 回退 ⇒ 判红"路径（**不动**：实测它工作正常）；
      · **缺席**：输出里**根本没有那一行** ⇒ 旧实现按"套件名集合求交"把它
        **静默丢弃** ⇒ 引擎崩溃恰好落在门禁的盲区里 ⇒ 这里显式判定。

    缺席的两种原因也必须可区分：
      · **基准进程异常退出**（崩溃/被杀）⇒ 引擎坏了 ⇒ **判红**
        （性能门禁不该对崩了的引擎报绿）；
      · 基准进程**正常退出**、套件就是不在了（被重命名/删除）⇒ **显式 skip +
        处置提示**（"基线需重录"）—— 否则该套件的回退永远不会被看见。
    """
    if crash:
        return Verdict(
            name, "REGRESSION",
            reason="%s有此套件，但当前测量中**完全缺席**（%s）"
                   "⇒ 引擎崩溃 ⇒ 性能门禁不对崩了的引擎报绿" % (ref_desc, crash),
            detail="缺席 ≠ 作废：作废的套件**仍在输出里**（ops/s=0），走既有的"
                   " 100% 回退判红路径；这里指输出里根本没有该行")
    return Verdict(
        name, "skip",
        reason="%s有此套件，但当前测量中**完全缺席**（基准进程正常退出 ⇒ "
               "该套件被重命名或删除）⇒ **基线需重录**"
               "（否则该套件的回退永远不会被看见）" % ref_desc)


def judge_crash(crash: str) -> Verdict:
    """基准进程异常退出（崩溃）⇒ **判红**。

    为什么判红：崩溃不是"测不了"，而是**引擎坏了**——最该被抓住的那类回归。
    性能门禁对崩了的引擎报绿（"没看见回退"）＝把"测不了"当成"没退步"，
    与本仓反复禁止的"漏跑完全静默"同源。
    """
    return Verdict("(基准进程)", "REGRESSION",
                   reason="基准进程异常退出：%s ⇒ 引擎崩溃" % crash,
                   detail="崩溃 ⇒ 测量不完整：崩点之后的套件**全部缺席**"
                          "（缺席者逐条显式判定，不静默丢弃）")


def summarize_crashes(crashes: list[str]) -> str:
    """把各轮的崩溃说明汇总成一句（供判定理由引用）。"""
    if not crashes:
        return ""
    uniq = sorted({c.split("：", 1)[-1] for c in crashes})
    head = uniq[0] if len(uniq) == 1 else "；".join(uniq)
    return "%s（共 %d 轮）" % (head, len(crashes))


def judge_ab_suite(name: str, base_ops: list[float], cur_ops: list[float],
                   base_spread: list[float], cur_spread: list[float]
                   ) -> Verdict:
    """A/B 口径判定。

    判据（**更严**，不是更松）：
      · 代表值 = 各轮**配对比值**的**中位数**（抗单轮离群）；
      · 判红要**两条同时成立**：
        (1) 中位比值 < 1 - 15%（幅度够）；
        (2) **过半**的配对轮单独看也回退超阈（**可复现**，不是某一轮的孤证）；
      · 判绿要**两条同时成立**：中位比值 ≥ 1 - 15% 且至多一半的轮次回退超阈；
      · 其余（各轮结论与中位数不一致，恰好各半）⇒ **跳过**并如实列出。

    为什么用"过半一致"而不用"离散度 ≤ 5%"当信任判据（实测踩中）：
    MAD 本身在 8~16 个样本上**方差很大**——同一套件、同一台机器、同一份代码，
    实测 MAD 在 2.3%~11.9% 之间跳 ⇒ 阈值取 5% 正好落在临界点上 ⇒ 判定在
    "判红/跳过"之间摇摆（实测 3 轮里有 1 轮被跳过）。而"中位 + 过半一致"
    对同样的噪声稳定得多（实测 3 轮连跑，中位值稳定在 -16.5%~-19.4%，
    判定稳定为红）。
    """
    n = len(base_ops)
    if n < MIN_ROUNDS or len(cur_ops) < MIN_ROUNDS:
        return Verdict(name, "skip", "有效配对轮次不足 %d 轮" % MIN_ROUNDS)
    ratios: list[float] = []
    for b, c in zip(base_ops, cur_ops):
        if b <= 0:
            return Verdict(name, "skip", "基线侧读数非正")
        ratios.append(c / b)
    rep = median(ratios)
    disp = mad_pct(ratios, rep)
    delta = (rep - 1.0) * 100.0
    thresh = (1.0 - REGRESSION_LIMIT) * 100.0
    below = sum(1 for r in ratios if (r - 1.0) * 100.0 < -REGRESSION_LIMIT * 100.0)
    frac = below / float(n)
    base_rep = median(base_ops)
    cur_rep = median(cur_ops)
    detail = ("配对比值 %s（中位 %.4f ⇒ %+.1f%%；MAD %.1f%%；"
              "回退超阈轮次 %d/%d = %.0f%%）"
              % ("/".join("%.3f" % r for r in ratios), rep, delta, disp,
                 below, n, frac * 100.0))
    if disp > MAX_DRIFT_MAD_PCT:
        return Verdict(name, "skip",
                       "A/B 配对比值离散度(MAD) %.1f%% > %.0f%%（机器状态漂移）"
                       "⇒ **不可信**，本轮不参与判定"
                       % (disp, MAX_DRIFT_MAD_PCT),
                       base=base_rep, cur=cur_rep, detail=detail)
    if delta < -REGRESSION_LIMIT * 100.0 and frac > MIN_REGRESS_FRAC:
        return Verdict(name, "REGRESSION", base=base_rep, cur=cur_rep,
                       delta=delta, detail=detail)
    if delta >= -REGRESSION_LIMIT * 100.0 and frac <= MAX_REGRESS_FRAC:
        return Verdict(name, "ok", base=base_rep, cur=cur_rep,
                       delta=delta, detail=detail)
    return Verdict(name, "skip",
                   "各轮结论与中位数不一致（中位 %+.1f%%；回退超阈轮次 %d/%d）"
                   "⇒ **不可信**，本轮不参与判定" % (delta, below, n),
                   base=base_rep, cur=cur_rep, detail=detail)


def judge_stored(name: str, series: list[dict | None], stored: dict[str, dict],
                 crash: str = "") -> Verdict:
    """降级口径判定：与**库内基线**比（无基线版本可比时的唯一选择）。

    信任规则（**"全轮达标"**，比 rev1 严）：
      · 库内基线自身的离散度必须 ≤ MAX_SPREAD_PCT（录制时不干净 ⇒ 不可比）；
      · **每一轮**的内部离散度都必须 ≤ MAX_SPREAD_PCT（rev1 只看"这一轮"）；
      · 跨轮离散度 ≤ MAX_CROSS_SPREAD_PCT（机器状态漂移 ⇒ 不可信）。

    ⚠ **rev3**：**基线有、当前测量中完全缺席**的套件必须**显式判定**。
      旧实现只遍历"当前各轮出现过的套件名" ⇒ 缺席的套件**静默丢弃**（引擎崩溃
      落在门禁盲区里）。
    """
    if name not in stored:
        return Verdict(name, "skip", "基线无此套件（新增，跳过本轮判定）")
    if not any(s is not None and name in s for s in series):
        # 基线有此套件、当前各轮却**完全没有**它 ⇒ 绝不静默丢弃
        return judge_absent_suite(name, crash, "库内基线")
    base_meta = stored[name]
    base_ops = base_meta["ops"]
    if base_ops <= 0:
        return Verdict(name, "skip", "基线值非正，跳过")
    base_spread = base_meta.get("spread")
    if base_spread is not None and base_spread > MAX_SPREAD_PCT:
        return Verdict(name, "skip",
                       "库内基线自身离散度 %.2f%% > %.0f%%（录制时机器不干净）"
                       "⇒ **不可信**，不参与判定" % (base_spread, MAX_SPREAD_PCT),
                       base=base_ops)
    valid = [s for s in series if s is not None and name in s]
    if len(valid) < MIN_ROUNDS:
        return Verdict(name, "skip", "有效轮次不足 %d 轮" % MIN_ROUNDS)
    for idx, suites in enumerate(series):
        if suites is None or name not in suites:
            continue
        stat = suites[name]
        if not stat.trusted or stat.spread_pct > MAX_SPREAD_PCT:
            return Verdict(name, "skip",
                           "第 %d 轮测量离散度 %.2f%% > %.0f%%，**不可信**，"
                           "本轮不参与判定" % (idx + 1, stat.spread_pct, MAX_SPREAD_PCT))
    ops = [s[name].ops for s in valid]
    cross = rel_spread(ops)
    cur_rep = median(ops)
    detail = "各轮 %s（中位 %.0f；跨轮离散 %.1f%%）" % (
        "/".join("%.0f" % v for v in ops), cur_rep, cross)
    if cross > MAX_CROSS_SPREAD_PCT:
        return Verdict(name, "skip",
                       "跨轮离散度 %.1f%% > %.0f%%（机器状态漂移）⇒ **不可信**，"
                       "本轮不参与判定" % (cross, MAX_CROSS_SPREAD_PCT),
                       base=base_ops, cur=cur_rep, detail=detail)
    delta = (cur_rep - base_ops) * 100.0 / base_ops
    status = "REGRESSION" if delta < -REGRESSION_LIMIT * 100.0 else "ok"
    return Verdict(name, status, base=base_ops, cur=cur_rep, delta=delta, detail=detail)


# ── 记录基线 ───────────────────────────────────────────────────────────────
def record_baseline(binary: str, rounds: int, path: str | None = None) -> int:
    """记录基线：多轮测量后写**稳健聚合**（中位数）而不是某一轮的读数。

    ⚠ 聚合后的列仍然与 xgui_bench 的输出**同格式** ⇒ parse_baseline 照旧可用。

    ── rev4：`spread_pct` 列的口径订正（**判据本身未动**） ──────────────────
    **原出处（rev2）**：本函数把**跨轮包络**（所有轮里最大的 max_ns 与最小的
    min_ns 之差）写进 `spread_pct` 列；而门禁判定"库内基线自身离散度 ≤ 5%"
    时读的**就是这一列** ⇒ **同一个 5% 阈值被套在两个不同的统计量上**：
      · 轮内离散度 = (max-min)/min（一次测量内部 7 次采样的极差）——判据本意；
      · 跨轮包络   = 所有轮极值之差——**机器漂移**，判据本不指它。
    实测后果（2026-10-23，load 24~42）：跨轮包络在忙碌机器上动辄 30%~90%
    ⇒ 基线文件**每一行都是 trusted=NO** ⇒ "库内基线自身离散度"这条判据
    等于**恒不通过** ⇒ 降级口径永远判不了任何套件（门禁退化为"只测不判"）。
    （另注：仓内既有基线文件是**单次原始输出**，其 `spread_pct` 本来就是
    **轮内**离散度 ⇒ rev2 的 `--record` 产物与它**列同名、义不同**。）

    ⇒ rev4 订正为：`spread_pct` 列 = **各轮"轮内离散度"的中位数**（与判据
      同一统计量、同一阈值、同一含义）；**跨轮漂移单独记在新增的第 9 列**
      `cross_round_spread_pct`（可见、不参与"可信"判定）。
    ⇒ 判据（5% 阈、离散度口径 (max-min)/min）**一个字都没动**。
    """
    series: list[dict] = []
    for _ in range(rounds):
        run = run_bench_once(binary)
        if run.err:
            # ⚠ 崩溃（部分测量）同样**不许**录进基线：残缺的基线会把"缺席的套件"
            # 变成永远看不见的洞。
            print("[benchgate] 记录失败：%s" % run.err, file=sys.stderr)
            return 1
        series.append(run.suites)
    names = sorted(series[0].keys())
    # ⚠ **出处必须自动带上**：录基线时若不记"哪份代码 / 哪台机器 / 什么负载"，
    #   几个月后没人说得清这份数字是在什么条件下测的 ⇒ **可复现性当场丢失**。
    #   （rev2 的做法是"事后手工补一行"⇒ 迟早忘记 ⇒ 本函数改为自动写入。）
    head_sha = (git("rev-parse", "HEAD").stdout or "").strip() if git else ""
    lines = ["# XGUI benchmark（rev5 记录：%d 轮稳健聚合，代表值 = 各轮中位数）" % rounds,
             "# recorded_at=%s commit=%s machine_load=%s" % (
                 _utc_now(), head_sha or "unknown", machine_load()),
             "# 口径：spread_pct = **各轮轮内离散度的中位数**（与门禁判据同一统计量）；",
             "#       cross_round_spread_pct = 跨轮包络（机器漂移，可见但不参与可信判定）。",
             "# producer_sha256=%s（**测量方法指纹**：录这份基线时的 tools/Bench 生产者内容哈希）" % (
                 producer_fingerprint()),
             "# ⚠ 本文件同时是 **A/B 对照点的锚**（对照点 = 最后一次改动本文件的提交）",
             "#   ⇒ **测量方法一改，就必须与本文件同一次提交重录**，否则对照点停在旧方法上",
             "#   ⇒ 两侧测的不是同一件事 ⇒ 门禁零判定（详见 docs/BENCH/README.md §2.4）。",
             "# suite\tsamples\top_per_sec\tmin_ns\tmedian_ns\tmax_ns\tspread_pct\ttrusted"
             "\tcross_round_spread_pct"]
    for name in names:
        stats = [s[name] for s in series if name in s]
        if not stats:
            continue
        ops = median([st.ops for st in stats])
        # 各列取**各轮中位数**（"典型轮"）⇒ spread_pct 与判据同口径。
        min_ns = int(median([float(st.min_ns) for st in stats]))
        max_ns = int(median([float(st.max_ns) for st in stats]))
        med_ns = int(median([float(st.median_ns) for st in stats]))
        # ⚠ **rev5 口径订正**：本列必须是**各轮"轮内离散度"的中位数**（判据读的
        #   就是这个统计量：单轮内 (max-min)/min）。rev4 的实现算的是
        #   "(各轮 max 的中位数 − 各轮 min 的中位数) / 各轮 min 的中位数" ⇒ 那是
        #   **"典型轮"的重构离散度**，与判据读的统计量**不是同一个量** ⇒
        #   同一个 5% 阈值被套在两个统计量上（rev2 的老毛病换了个位置）。
        #   ⇒ 判据（5% 阈、离散度口径 (max-min)/min）**一个字都没动**，
        #     只是让**记录端**写的就是**判据端读的**那个量。
        spread = median([st.spread_pct for st in stats])
        # 跨轮包络：机器漂移（**不参与**"可信"判定，只可见）。
        lo = min(st.min_ns for st in stats)
        hi = max(st.max_ns for st in stats)
        cross = (hi - lo) * 100.0 / lo if lo > 0 else 0.0
        trusted = "yes" if spread <= MAX_SPREAD_PCT else "NO"
        lines.append("%s\t%d\t%.0f\t%d\t%d\t%d\t%.2f\t%s\t%.2f" % (
            name, stats[0].iterations, ops, min_ns, med_ns, max_ns, spread, trusted, cross))
    parent = os.path.dirname(path)
    if parent:
        os.makedirs(parent, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print("[benchgate] baseline recorded: %s (%d suites, %d rounds)"
          % (path, len(names), rounds))
    return 0


# ── rev7：归因与覆盖率 ───────────────────────────────────────────────────────
@dataclass
class RootCause:
    """门禁失效的**根因**（**由证据推导**，不是写死的一句话）。"""

    label: str          # 成因标签（机器可读）
    because: str        # 证据（实测）
    remedy: str         # 可执行处置


def classify_skips(verdicts: list["Verdict"]) -> dict[str, list["Verdict"]]:
    """按**证据**给 skip 归类（聚合诊断的归因必须由证据推导，不能写死）。

    ★ **D5**：缺席套件（基线/对照点有、**当前侧测量里没有**）归到
      `absent_current` ⇒ 归因是「**当前侧产出者**缺该套件」，
      **不是**「对照点版本尚未实现」（那个方向只对应 `cur_only`）。
    """
    buckets: dict[str, list[Verdict]] = {
        "incomparable": [],    # 两侧测的不是同一件事（守卫拒绝 / 载荷已变更）
        "absent_current": [],  # 对照点有、**当前侧产出者**里没有
        "cur_only": [],        # 当前侧有、对照点/库内基线没有 ⇒ 新增套件
        "untrusted": [],       # 测了但不可信（机器/基线太脏）
    }
    for v in verdicts:
        if v.status != "skip":
            continue
        r = v.reason
        if "完全缺席" in r:
            buckets["absent_current"].append(v)
        elif "不可比" in r or "载荷已变更" in r:
            buckets["incomparable"].append(v)
        elif "基线版本无此套件" in r or "基线无此套件" in r:
            buckets["cur_only"].append(v)
        else:
            buckets["untrusted"].append(v)
    return buckets


def judgment_coverage(verdicts: list["Verdict"], candidates: set[str]
                       ) -> tuple[float, int, int]:
    """**判定覆盖率** = 候选套件中"实际作出判定"的比例。

    返回 (覆盖率, 作出判定的候选套件数, 候选套件总数)。

    ⚠ **候选套件** = **存在对照对象**的套件（A/B：对照点侧有的；
      降级：库内基线有的）⇒ "当前侧独有的新套件"**不算**候选
      （它没有可比对象，算进去只会稀释覆盖率、掩盖真正的洞）。
    """
    if not candidates:
        return 0.0, 0, 0
    judged = sum(1 for v in verdicts if v.status != "skip" and v.name in candidates)
    return judged / float(len(candidates)), judged, len(candidates)


def diagnose_root_cause(*, producer_problems: list[str],
                         fingerprints: tuple[str, str] | None,
                         incomparable: list["Verdict"],
                         absent_current: list["Verdict"],
                         untrusted: list["Verdict"],
                         ab_sha: str) -> RootCause:
    """**由证据推导**门禁失效的根因（★ D2：不得再写死）。

    优先级（从"最硬"的证据往下走，每一级都有**独立**的证据支撑）：
      ① **当前侧产出者陈旧 / 不同源 / 构型不对** ⇒ "当前侧"的判定其实是对
         **旧代码**作出的 ⇒ 处置 = 重建 Release 产出者；
      ② **两侧测量方法指纹不同** ⇒ 两侧测的不是同一件事 ⇒ 处置 = 基线与
         测量方法**同一次提交**重录；
      ③ 守卫**逐套件**拒绝、但指纹**相同** ⇒ "方法变了"**不是**成因 ⇒
         处置 = 看逐条拒绝原因（迭代次数 / 载荷函数体 / 定位失败）；
      ④ **当前侧产出者缺该套件**（缺席）⇒ 处置 = 重建当前侧产出者；
      ⑤ 测量做了但**不可信** ⇒ 环境/基线太脏 ⇒ 处置 = 换低负载窗口重录。
    """
    if producer_problems:
        return RootCause(
            "当前侧产出者陈旧/不同源",
            "；".join(producer_problems),
            "重建 **Release** 构型的当前侧产出者 ⇒ "
            "`bash tools/build_wsl.sh build release`")
    if fingerprints is not None:
        fp_base, fp_cur = fingerprints
        if fp_base != fp_cur:
            return RootCause(
                "两侧测量方法不同",
                "对照点 %s 的测量方法指纹 = %s，当前工作树 = %s ⇒ **不同**"
                % (ab_sha[:12] if ab_sha else "?", fp_base, fp_cur),
                "把**基线文件与测量方法改动放进同一次提交**（或在测量方法改动之后"
                "用新方法重录基线再提交）⇒ 对照点才会前移")
    if incomparable:
        return RootCause(
            "守卫逐套件拒绝（两侧测量方法**相同** ⇒ 「方法变了」不是成因）",
            "可比性守卫拒掉 %d 个共有套件；两侧测量方法指纹%s"
            % (len(incomparable),
               "**相同**（⇒ 拒绝来自逐套件比较：迭代次数 / 载荷函数体 / 定位失败，"
               "见逐条原因）" if fingerprints and fingerprints[0] == fingerprints[1]
               else "未取到"),
            "看上面**逐条**的拒绝原因，按其指向处置（迭代次数或载荷不一致 ⇒ "
            "基线与测量方法同次提交重录；定位失败 ⇒ 修基准源码的套件注册）")
    if absent_current:
        return RootCause(
            "当前侧产出者缺该套件",
            "%d 个套件在对照点/库内基线里存在、**当前侧测量中完全缺席**"
            % len(absent_current),
            "重建当前侧产出者（`bash tools/build_wsl.sh build release`）并复跑；"
            "若当前源码里该套件确已删除 ⇒ 重录基线")
    if untrusted:
        return RootCause(
            "机器/基线太脏（测量不可信）",
            "%d 个套件测了但不可信（离散度/漂移超阈）" % len(untrusted),
            "换**低负载窗口**重录基线并复跑（不得靠改阈值求绿）")
    return RootCause("未归类（证据不足）",
                     "没有可归因的跳过证据", "看逐条跳过原因")


# ── 主流程 ─────────────────────────────────────────────────────────────────
def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI performance baseline gate (G6)")
    ap.add_argument("--record", action="store_true", help="record baseline")
    ap.add_argument("--check", action="store_true", help="compare against baseline")
    ap.add_argument("--rounds", type=int, default=DEFAULT_ROUNDS,
                    help="每套件测量轮数（硬下限 %d）" % MIN_ROUNDS)
    ap.add_argument("--no-ab", action="store_true",
                    help="禁用同会话 A/B（强制与库内基线比）")
    ap.add_argument("--ab-build", choices=("auto", "never"), default="auto",
                    help="是否允许为 A/B 构建基线版本（auto=需要时构建）")
    ap.add_argument("--bench-binary", default=None,
                    help="指定基准二进制（默认自动找 release 构型）")
    ap.add_argument("--baseline", default=None,
                    help="指定基线文件（--record 与 --check 均生效）")
    args = ap.parse_args()

    rounds = max(args.rounds, MIN_ROUNDS)
    binary = find_binary(args.bench_binary)
    if binary is None:
        print("[benchgate] SKIPPED: 未找到 **release 构型**的 xgui_bench"
              "（需先 `bash tools/build_wsl.sh build release`）", file=sys.stderr)
        print("[benchgate] ⚠ 这是**已登记的门禁空洞**，不得视为通过；"
              "且**不得**回退到 Debug 构建取数（会得出假回退）。", file=sys.stderr)
        return 77  # ctest 的 SKIP 码（见 CMakeLists 的 SKIP_RETURN_CODE）

    # ★ **rev7 / D4：当前侧产出者必须「同源 + 构型正确 + 是当前构建」**。
    #   否则"当前侧"的判定其实是对**旧代码**作出的 ⇒ 假绿的真正来源。
    #   ⇒ 任一不满足 ⇒ **77（判不了）**：不是 0（假绿），也不是 1（1 = 产品缺陷）。
    producer_problems, producer_evidence = check_producer(binary)
    for ev in producer_evidence:
        print("[benchgate] 产出者核验：%s" % ev)
    if producer_problems:
        print("[benchgate] 判定覆盖率：**未测**（本轮在产出者核验阶段即判不了 ⇒ "
              "没有任何套件被测量）", file=sys.stderr)
        print("[benchgate] SKIPPED: **当前侧产出者不可用** ⇒ 判不了（不是通过）",
              file=sys.stderr)
        for p in producer_problems:
            print("[benchgate]   · %s" % p, file=sys.stderr)
        print("[benchgate] 处置：重建 **Release** 构型的当前侧产出者 ⇒ "
              "`bash tools/build_wsl.sh build release`", file=sys.stderr)
        print("[benchgate] ⚠ 这是**已登记的门禁空洞**，不得视为通过。", file=sys.stderr)
        return 77

    if args.record:
        # ⚠ `--baseline` 对 `--record` 同样生效 ⇒ 负例/试验可以录到别处，
        #   **不必**覆盖仓库里的基线文件（AGENTS：临时产物不入库）。
        return record_baseline(binary, rounds, args.baseline or BASELINE)

    if not args.check:
        ap.print_help()
        return 2

    baseline_path = args.baseline or BASELINE
    if not os.path.exists(baseline_path):
        print("[benchgate] FAIL: 基线不存在：%s" % baseline_path, file=sys.stderr)
        print("[benchgate] hint: 先跑一次 `python3 tools/benchgate.py --record`",
              file=sys.stderr)
        return 1
    with open(baseline_path, encoding="utf-8") as f:
        base_text = f.read()
    stored = parse_baseline_meta(base_text)

    print("[benchgate] 轮数：%d（每套件每轮一次独立进程；代表值 = 配对比值的中位数）"
          % rounds)
    print("[benchgate] 机器负载（1/5/15 分钟）：%s" % machine_load())

    verdicts: list[Verdict] = []
    mode = "降级口径（与库内基线比）"
    ab_note = ""
    valid_rounds = 0
    crash = ""            # 崩溃说明（非空 ⇒ 基准进程异常退出 ⇒ 引擎崩了）
    ab_sha = ""           # A/B 对照点提交（空 ⇒ 没走 A/B 口径）
    candidates: set[str] = set()   # ★ rev7：候选套件（有对照对象的套件）
    ab_fingerprints: tuple[str, str] | None = None   # ★ rev7：(对照点, 当前) 指纹

    if args.no_ab:
        ab_note = "已显式禁用 A/B（--no-ab）"
    else:
        base_bin, note = ab_binary(args.ab_build)
        ab_note = note
        if base_bin:
            base_run = run_bench_once(base_bin)
            cur_run = run_bench_once(binary)
            base_suites, base_raw = base_run.suites, base_run.raw
            cur_suites, cur_raw = cur_run.suites, cur_run.raw
            for err in (base_run.err, cur_run.err):
                if err:
                    print("[benchgate] ⚠ %s" % err, file=sys.stderr)
            if not base_suites or not cur_suites:
                ab_note = "%s；A/B 测量失败 ⇒ 降级口径" % note
            elif base_run.crashed:
                # 基线版本侧进程异常退出 ⇒ 基线侧的套件集合**不完整**
                # ⇒ "共有套件"会被低估 ⇒ A/B 不可信 ⇒ 降级口径。
                ab_note = ("%s；基线版本侧进程异常退出 ⇒ A/B 不可信 ⇒ 降级口径"
                           % note)
            elif parse_bench_header(base_raw) != parse_bench_header(cur_raw):
                print("[benchgate] ⚠ A/B 失效：两侧采样口径不同"
                      "（基线 %s / 当前 %s）" % (parse_bench_header(base_raw),
                                               parse_bench_header(cur_raw)),
                      file=sys.stderr)
                ab_note = "%s；采样口径不一致 ⇒ 降级口径" % note
            else:
                sha = baseline_revision() or "?"
                ab_sha = sha
                shared = sorted(set(base_suites) & set(cur_suites))
                guard, guard_note = ab_payload_guard(sha, shared)
                if guard_note != "ok":
                    print("[benchgate] ⚠ 载荷守卫：%s" % guard_note, file=sys.stderr)
                mode = ("同会话 A/B 紧邻配对测量（基线版本 %s ↔ 当前工作树）" % sha[:12])
                print("[benchgate] A/B：基线版本 %s；共 %d 个共有套件" % (sha[:12], len(shared)))
                # ★ **rev7 / D1：两侧测量方法指纹——真的比，两个方向都判**。
                #   （rev6 之前这里**没有**；聚合诊断里那句"⇒ 不同"是**写死**的。）
                fp_base = producer_fingerprint_at(sha)
                fp_cur = producer_fingerprint()
                ab_fingerprints = (fp_base, fp_cur)
                if fp_base == fp_cur:
                    print("[benchgate] A/B 测量方法指纹：对照点 %s ↔ 当前 %s ⇒ **相同**"
                          "（两侧测的是同一件事）" % (fp_base, fp_cur))
                else:
                    print("[benchgate] A/B 测量方法指纹：对照点 %s ↔ 当前 %s ⇒ **不同**"
                          "（两侧测的不是同一件事 ⇒ 可比性守卫会拒绝）"
                          % (fp_base, fp_cur))
                for name in shared:
                    if name in guard:
                        verdicts.append(Verdict(name, "skip", guard[name]))
                        continue
                    if base_suites[name].iterations != cur_suites[name].iterations:
                        verdicts.append(Verdict(
                            name, "skip",
                            "载荷已变更（迭代次数 %d vs %d）⇒ A/B 不可比"
                            % (base_suites[name].iterations, cur_suites[name].iterations)))
                        continue
                    b_ops, c_ops, b_sp, c_sp, errs = measure_ab_suite(
                        base_bin, binary, name, rounds)
                    for err in errs:
                        print("[benchgate] ⚠ %s" % err, file=sys.stderr)
                    valid_rounds += len(b_ops)
                    verdicts.append(judge_ab_suite(name, b_ops, c_ops, b_sp, c_sp))
                for name in sorted(set(cur_suites) - set(base_suites)):
                    verdicts.append(Verdict(
                        name, "skip", "基线版本无此套件（该版本尚未实现），新增套件不参与判定"))
                # ⚠ **rev3**：**基线版本有、当前完全缺席**的套件 ⇒ 绝不静默丢弃
                #   （旧实现只判"共有套件"⇒ 缺席的套件无判定、无告警）。
                crash = cur_run.err if cur_run.crashed else ""
                absent = sorted(set(base_suites) - set(cur_suites))
                # ★ **rev7**：**候选套件** = 对照点侧有的套件（共有 + 对照点独有）
                #   ⇒ "当前侧独有的新套件"没有对照对象，**不算**候选。
                candidates = set(base_suites)
                for name in absent:
                    verdicts.append(judge_absent_suite(name, crash, "基线版本"))
                if crash and not absent:
                    verdicts.append(judge_crash(crash))
        else:
            ab_note = note

    if not verdicts:
        mode = "降级口径（与库内基线比）"
        series, errors, crashes = measure_current(binary, rounds)
        for err in errors:
            print("[benchgate] ⚠ %s" % err, file=sys.stderr)
        valid_rounds = sum(1 for s in series if s is not None)
        crash = summarize_crashes(crashes)
        if crash:
            print("[benchgate] ⚠ 基准进程异常退出：%s" % crash, file=sys.stderr)
        current_names = {n for s in series if s for n in s}
        # ⚠ **rev3**：基线里的套件在当前轮**完全缺席**时，必须**显式判定**
        #   （旧实现只遍历"当前出现过的套件名"⇒ 缺席者静默丢弃）。
        for name in sorted(current_names | set(stored)):
            verdicts.append(judge_stored(name, series, stored, crash))
        absent = sorted(set(stored) - current_names)
        # ★ **rev7**：降级口径的**候选套件** = 库内基线里有的套件
        #   （"当前侧独有的新套件"没有对照对象 ⇒ 不算候选）。
        candidates = set(stored)
        if crash and not absent:
            verdicts.append(judge_crash(crash))

    print("[benchgate] 判定口径：%s" % mode)
    if ab_note:
        print("[benchgate] A/B：%s" % ab_note)

    regressions: list[str] = []
    skipped: list[str] = []
    for v in verdicts:
        if v.status == "skip":
            skipped.append("%s: %s" % (v.name, v.reason))
            continue
        flag = "REGRESSION" if v.status == "REGRESSION" else "ok"
        if v.base is not None and v.cur is not None and v.delta is not None:
            print("  %s: %.0f → %.0f ops/s  (%+.1f%%)  %s"
                  % (v.name, v.base, v.cur, v.delta, flag))
        else:
            # **无有效测量**（套件缺席 / 测量作废）⇒ 给不出比值，只能说"没测成"。
            # ⚠ 这里原是一条 `assert`（要求必有 base/cur/delta）——rev3 起
            #   "缺席 / 崩溃"是**合法**的红色判定，故改为显式分支。
            print("  %s: %s（无有效测量）" % (v.name, flag))
        if v.reason:
            print("      %s" % v.reason)
        if v.detail:
            print("      %s" % v.detail)
        if v.name in stored and mode.startswith("同会话"):
            print("      库内基线 %.0f ops/s（录制于 %s；机器状态未知 ⇒ 仅作参考，"
                  "不参与本次判定）"
                  % (stored[v.name]["ops"], (baseline_revision() or "?")[:12]))
        if v.status == "REGRESSION":
            if v.delta is not None:
                regressions.append("%s: 回退 %.1f%% (> %.0f%%)"
                                   % (v.name, abs(v.delta), REGRESSION_LIMIT * 100))
            else:
                regressions.append("%s: %s" % (v.name, v.reason))

    for v in verdicts:
        if v.status != "skip":
            continue
        print("  [skip] %s: %s" % (v.name, v.reason))
        if v.detail:
            print("      %s" % v.detail)

    judged = len(verdicts) - len(skipped)
    # ★ **rev7 / D3：判定覆盖率**——候选套件里**实际作出判定**的比例。
    #   rev6 只覆盖 `judged == 0` ⇒ "只判了 1/11 个套件"会被当成**通过**（假绿）。
    coverage, cov_judged, cov_total = judgment_coverage(verdicts, candidates)
    print("[benchgate] 判定覆盖率：%.1f%%（候选套件 %d 个 ⇒ 实际作出判定 %d 个；"
          "下限 %.0f%% ⇒ 低于下限即「判不了」(77)）"
          % (coverage * 100.0, cov_total, cov_judged,
             MIN_JUDGMENT_COVERAGE * 100.0))

    # ★ **rev7 / D5：按证据给跳过项归类**（不再把"缺席"说成"对照点尚未实现"）。
    buckets = classify_skips(verdicts)
    incomparable = buckets["incomparable"]
    absent_cur = buckets["absent_current"]
    cur_only = buckets["cur_only"]
    untrusted = buckets["untrusted"]
    # ★ **rev7 / D2：根因由证据推导**（`diagnose_root_cause` 是**唯一**归因实现）。
    root = diagnose_root_cause(producer_problems=producer_problems,
                                fingerprints=ab_fingerprints,
                                incomparable=incomparable,
                                absent_current=absent_cur,
                                untrusted=untrusted,
                                ab_sha=ab_sha)

    if judged == 0:
        # ⚠ **零判定必须显式**（rev4）：本轮**一个套件都没判**（全部因"不可信 /
        #   不可比 / 无基线"被跳过）⇒ 「没看到回退」在这里**不等于**「没有回退」，
        #   它等于**什么都没看见**——这正是本仓反复禁止的"静默缺口表现为全绿"。
        # ⇒ 绝不静默：打印醒目的零判定告警（各项跳过原因已在上面逐条列出）。
        # ⚠ **退出码 = 77（rev6）**：不是 0。rc=0 会被消费者读成"性能达标" ⇒ 假绿。
        #   判红（1）仍会误伤"机器不干净"的环境 ⇒ 归入"判不了（77）"这一档
        #   （与"跑不了"同档：都是**没有判定**，不是"判出通过"）。
        print("[benchgate] ⚠⚠ **零判定**：本轮 %d 个套件**全部被跳过**，"
              "门禁**没有对任何套件作出判定**" % len(skipped))
        print("[benchgate] ⚠⚠ 「没看到回退」在此**不等于**「没有回退」"
              "（= 什么都没看见）⇒ 本次结果**不得**当作性能达标的证据。")
        if incomparable and valid_rounds == 0:
            print("[benchgate] ⚠ **成因 = A/B 对照点不可比**"
                  "（不是「跑不动」，是「两侧测的不是同一件事」）：")
            print("[benchgate]   对照点 = 最后一次改动 %s 的提交 %s"
                  % (os.path.relpath(BASELINE, REPO).replace(os.sep, "/"),
                     ab_sha[:12] if ab_sha else "?"))
            print("[benchgate]   全部 %d 个共有套件都被**可比性守卫**拒绝"
                  " ⇒ 本轮 **0 个套件被测量**。" % len(incomparable))
        # ★ **rev7 / D5：其余跳过项按**证据**拆开归因**（方向不再反）**：
        #   · 缺席（对照点/基线有、**当前侧测量里没有**）⇒ 归因**当前侧产出者**；
        #   · 「对照点版本尚未实现」只对应"当前侧有、对照点没有"的**新套件**。
        print("[benchgate]   跳过项构成（按**证据**归类，不是写死的）：")
        print("[benchgate]     · %d 个「**当前侧产出者缺该套件**」"
              "（对照点/库内基线有、**当前侧测量中完全缺席**）"
              " ⇒ 归因：**当前侧产出者**，**不是**「对照点版本尚未实现」"
              % len(absent_cur))
        print("[benchgate]     · %d 个「对照点版本尚未实现」"
              "（当前侧有、对照点没有 ⇒ 新增套件）⇒ 不参与判定" % len(cur_only))
        print("[benchgate]     · %d 个「不可信」（测了，但机器/基线太脏）"
              % len(untrusted))
        # ★ **rev7 / D1：两侧测量方法指纹——真的比，两个方向都判**。
        if ab_fingerprints is not None:
            fp_base, fp_cur = ab_fingerprints
            if fp_base == fp_cur:
                print("[benchgate]   测量方法指纹：对照点 %s vs 当前 %s ⇒ **相同**"
                      "（⇒ 两侧的测量方法**没有**变过 ⇒ 「方法变了」**不是**本次成因）"
                      % (fp_base, fp_cur))
            else:
                print("[benchgate]   测量方法指纹：对照点 %s vs 当前 %s ⇒ **不同**"
                      "（⇒ 确证：不是噪声，是测量方法变了）" % (fp_base, fp_cur))
        # ★ **rev7 / D2：根因**由证据推导**（不再是写死的一句话）**。
        print("[benchgate]   根因（**实测**，由证据推导）：%s" % root.label)
        print("[benchgate]   证据：%s" % root.because)
        print("[benchgate]   处置：%s" % root.remedy)

    if valid_rounds == 0 and not crash:
        # 一轮都没测成 ⇒ **如实登记自己跑不了**，绝不报"OK"（那是假绿）
        if verdicts:
            print("[benchgate] SKIPPED: 本轮 **0 个套件被测量**"
                  "（逐条原因已列出 ⇒ 不可判定）", file=sys.stderr)
        else:
            print("[benchgate] SKIPPED: 基准程序一轮都没跑成（无法判定）", file=sys.stderr)
        print("[benchgate] ⚠ 这是**已登记的门禁空洞**，不得视为通过。", file=sys.stderr)
        return 77

    if regressions:
        print("[benchgate] FAIL: %d 个套件未通过（回退超阈 / 测量作废 / 测量缺失）"
              % len(regressions), file=sys.stderr)
        for r in regressions:
            print("  %s" % r, file=sys.stderr)
        return 1
    if judged == 0:
        # ★ **零判定 ⇒ 77**（rev6）：测了，但**没有对任何套件作出判定** ⇒
        #   这是"**判不了**"，**不是**"通过" ⇒ 不得让消费者读成"性能达标"。
        #   ⚠ 位置在 `regressions` 之后：`judged == 0` 蕴含"无红"，两条路径互斥，
        #     放这里保证"判红 ⇒ 1"的优先级**一字不动**。
        print("[benchgate] SKIPPED: **零判定** —— 本次**没有对任何套件作出判定**"
              " ⇒ **不得**当作性能达标的证据（退出码 77 = 判不了，不是通过）",
              file=sys.stderr)
        return ZERO_VERDICT_RC
    if coverage < MIN_JUDGMENT_COVERAGE:
        # ★ **rev7 / D3：判定覆盖率不足 ⇒ 77（判不了），不是 0（假绿）**。
        #   rev6 的 77 只覆盖"一个都没判" ⇒ "只判了 1/11"仍会被读成**通过**。
        #   ⚠ 位置在 `regressions` 之后 ⇒ "判红 ⇒ 1"的优先级**一字不动**。
        print("[benchgate] SKIPPED: **判定覆盖率不足** —— 候选套件 %d 个中只有 %d 个"
              "作出判定（覆盖率 %.1f%% < 下限 %.0f%%）⇒ **判不了**，不是通过"
              % (cov_total, cov_judged, coverage * 100.0,
                 MIN_JUDGMENT_COVERAGE * 100.0), file=sys.stderr)
        print("[benchgate]   根因（**实测**）：%s —— %s"
              % (root.label, root.because), file=sys.stderr)
        print("[benchgate]   处置：%s" % root.remedy, file=sys.stderr)
        print("[benchgate] ⚠ 这是**已登记的门禁空洞**，不得视为通过。", file=sys.stderr)
        return 77
    print("[benchgate] OK: 无超阈回退（跳过 %d 项，原因已列明；判定覆盖率 %.1f%%）"
          % (len(skipped), coverage * 100.0))
    return 0


if __name__ == "__main__":
    sys.exit(main())
