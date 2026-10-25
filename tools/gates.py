#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁总入口
#
#  依次执行全部静态门禁并汇总。任一门禁判红 ⇒ 退出码非 0。
#  门禁清单见 txt/XGUI/01_工程与代码规范.md §2。
#
#  ⚠ **编排口径 = ctest 口径**（2026-10-22 订正）：此前本编排只有 20 项，
#    而 ctest 门禁类条目是 22 项 —— 差额的两项（`examplesnap_gate.py` 与
#    `selftest.py`）**只在 ctest 里** ⇒ "本地跑 gates.py"的覆盖面**小于** CI
#    跑 ctest 的覆盖面 ⇒ 本仓硬规则"新增门禁必须三处同步（编排 + ctest +
#    自检负例）"被破了。⇒ 现两侧**逐条一致**（由 `tools/selftest.py` 的
#    回归断言"编排 ⇄ ctest 清单逐条一致"机器盯着）。
#
#  ⚠ **SKIPPED 分两档**（2026-10-24 补，组员 W-P2）：此前收尾摘要把所有 77
#    一律写成"已登记的门禁空洞" ⇒ 把「**本次运行环境未就绪**（缺构建树 /
#    缺 Release 产出者 / 无编译器）」与「**已登记的长期空洞**」混为一谈 ⇒
#    读者会把"跑不了"当成"没做"（门禁语义被稀释，也违反 AGENTS.md §3.5
#    第 9 条"判不了就跳过 ⇒ 每条失败路径必须归入产品缺陷（红）/ 环境未就绪
#    （77）两档"的要求）。⇒ 现按**可判定依据**分档：
#      · **A 类 · 本次运行环境未就绪** —— 跑不了 ≠ 没做 ⇒ 写明"在什么前提
#        下会真跑"；
#      · **B 类 · 已登记的长期空洞** —— AGENTS.md §6 登记表**仍开口**的项
#        （或环境已就绪却仍跳过 ⇒ 门禁自身缺口；§6 未登记者会被点名建议登记）。
#    ★ 分档**不靠猜门禁的措辞**：环境前置条件由本脚本**自己核验事实**
#      （文件系统 / 工具链），登记状态由**解析 AGENTS.md §6 表**得到 ⇒
#      依据可复算，且不因别的脚本改措辞而漂移。
#    ★ SKIPPED **一律不是通过**：分档**不改变**退出码语义（77 仍是 77）。
#
#  ⚠ **编排 ⇄ ctest 清单一致性**：收尾摘要**自报**两侧条目数与差集 ⇒
#    人为删掉一条编排条目时**摘要必须报出条目数不符**（此前没有任何一处
#    会在摘要里说这件事）。判定口径**借用** `tools/selftest.py` 的解析器
#    （唯一事实源，避免两处口径漂移）；取不到解析器 ⇒ **不可判定 ⇒ 不判红**
#    （AGENTS.md §3.5 第 9 条："判不了就跳过"）。
#
#  用法：
#     python3 tools/gates.py                     # 用默认构建目录
#     python3 tools/gates.py --build-dir DIR     # 指定构建目录（示例快照门禁用）
# =============================================================================
"""XGUI 门禁总入口。"""

from __future__ import annotations

import argparse
import contextlib
import importlib.util
import io
import os
import re
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(REPO, "tools")

#: G-提交信息门禁的**扫描起点**（约定生效点）。
#:   ★ 用**一个 tag** 而不是某个 commit hash：约定生效点会随历史推进而固定，
#:     tag 的名字自带含义（`git show commitmsg-baseline` 直接看得到它指向哪）。
#:   ★ **约定之前**的提交没有 `Changed-Paths:` trailer ⇒ 不该被扫 ⇒ 起点必须显式。
#:   ★ 扫描面为空（起点就是 HEAD）⇒ 工具返回 **77（判不了）**，**不得当绿**。
COMMITMSG_BASELINE = "commitmsg-baseline"

#: 消毒器**全量套件**门禁的**档位**（三档互斥 ⇒ 一次一档）。
#:   ★ **必须与根 CMakeLists.txt 的 `XGUI_SAN_SUITE_TIER` 同档** ⇒ 两侧口径
#:     可比；改档必须**同笔**改两处（守卫
#:     `reg_san_suite_orchestration_explicit_run` 盯着"两侧档位一致"）。
SAN_SUITE_TIER = "address"

#: 消毒器全量门禁的**工作根**（隔离树 / 构建树 / 日志 / JSON 摘要的落点）。
#:   ★ 与根 CMakeLists.txt 的同名旋钮**同源**（环境变量 > 默认值）⇒ 两侧落在
#:     同一片盘上（便于一起清理）。
#:   ⚠ 工具在**每次运行**里**新建**一个子目录（`tempfile.mkdtemp`）⇒
#:     ① 读数永远新鲜（不会有陈旧产物被当成新代码）② 编排与 ctest **并发跑
#:     也不会互相踩**（各自一个目录）⇒ 代价：每次留约 0.5 GB 在盘上。
SAN_SUITE_WORK_ROOT = (os.environ.get("XGUI_SAN_SUITE_WORK_ROOT")
                       or "/var/tmp/xgui_san_suite")


def _default_build_dir() -> str:
    """默认构建目录 —— **必须与 `examplesnap_gate.py` 的默认值一致**。

    ⚠ 不是"抄一遍"：直接取 `examplesnap_gate.DEFAULT_BUILD_DIR`，免得两边
    各自漂移（抄一遍的默认值漂移 ⇒ 编排与门禁各查各的目录 ⇒ 查的不是同一棵树）。
    """
    try:
        sys.path.insert(0, TOOLS)
        import examplesnap_gate  # noqa: E402
        return examplesnap_gate.DEFAULT_BUILD_DIR
    except Exception:  # noqa: BLE001 —— 取不到就退回同样的表达式
        return os.environ.get("XGUI_XSNAP_BUILD_DIR",
                              os.path.join(REPO, "build"))


# (门号, 脚本, 说明)
GATES = [
    ("G3", "lint.py", "静态检查（命名/行宽/裸分配/异常/递归/盒式头/Doxygen/公共头C纯净性/位打包）"),
    ("G4", "depscan.py", "依赖只向下"),
    ("G4", "plancheck.py", "结构（盒式头字段与形状/include 守卫/目录扇出）"),
    ("G5", "abi.py", "ABI 快照冻结（--check）"),
    # G5b ABI **纯追加**判据（与 G5 **正交**，缺了它 G5 的绿是假绿）：
    #   · G5 只核对「当前公共面 == 当前基线」⇒ **"快照自洽"被读成"历史未破坏"**
    #     —— 删掉一个既有枚举条目再**重拍快照**，G5 照样 rc=0 ⇒ 既有 ABI 被
    #     静默破坏而门禁全绿（本仓 23 篇已登记的缺口）。
    #   · G5b 比对的是「**上一版本历史快照** ⇒ 当前公共面**实扫**」的**逐条集合差**：
    #     仅在基线中 ⇒ 删除（红）；键在两侧而**载荷**不同 ⇒ 改写（红，比删一行更隐蔽）；
    #     仅在当前中 ⇒ 新增（合法）。
    #   ★ **行数相减不算证据**（删 1 条再加 24 条，总条数照样净增）⇒ 只看集合差。
    #   ★ 比对对象是**当前公共面实扫**、**不是**当前基线文件 ⇒ 重拍基线也照样被抓住。
    #   ★ 无历史基线 / 缺指纹旁证 ⇒ 77=判不了（**不得当绿**）。
    #   ⚠ **同一个脚本、不同参数** ⇒ 条目元组用第 4 个元素传参（与 G-盒式头/层内面 同口径）。
    #   ⚠ 编排侧的一致性守卫按**脚本名集合**比 ⇒ 增这一条**不破坏**该守卫。
    ("G5b", "abi.py",
     "ABI **纯追加**判据（上一版本历史快照 ⇒ 当前公共面实扫的逐条集合差；删除/改写 ⇒ 红；"
     "行数相减不算证据；无历史基线 ⇒ 77=判不了，不是绿）",
     ("--check-append-only",)),
    ("G-幽灵", "ghostapi.py", "公共头有声明、src 无实现"),
    ("G-死选项", "deadopts.py", "选项字段写了从不读"),
    ("G-a11y", "a11y_gate.py", "无障碍角色映射与树接口"),
    ("G6", "benchgate.py", "性能基线比对（同会话 A/B 紧邻配对 12 轮；中位比值 < 0.85 且过半轮次超阈才判红；未测成返回 77=SKIPPED，不是绿；**产出者陈旧 / 产出者不同源 / 构型非 Release / 判定覆盖率不足** ⇒ 一律 77=判不了，不是通过）"),
    ("G-快照", "golden.py", "黄金快照逐像素比对（容差分档；基线缺失如实报 SKIPPED）"),
    ("G-接口", "ifacecheck.py", "设计文档标识符可解析 + 同名不同值冲突"),
    ("G-导数", "exportcount.py", "设计篇声明的导出函数数 vs 公共头实际导出数"),
    ("G-签名", "sigcheck.py", "头声明签名 vs 实现定义签名逐项对账（参数个数/类型/返回值）"),
    ("G-表格序号", "errcodecheck.py", "设计篇错误码表的段内序号 vs Status.h 实际宏值"),
    ("G-码登记", "coderegcheck.py", "公共头错误码 ⇄ 实现侧登记表双向对账（每码必有登记文本+严重级）"),
    ("G-重复定义", "dupcheck.py", "公共头内同名符号被定义两次（ABI 用集合比较，对它不可见）"),
    ("G-跨层同名", "crosscheck.py", "不同层公共头同名同形标识符（同时 include 即硬编译错误）"),
    ("G-真实实现", "implcheck.py", "真实实现 vs 骨架桩：每层真实实现覆盖率 + 仍是桩的导出清单"),
    # G-骨架桩：骨架桩与公共头的**同步性**（--check）。⚠ **必须显式传 --check**：
    #   gen_stubs.py 的**默认动作是写文件**（生成/覆盖 src/Stubs/、删除过期桩）
    #   ⇒ 无参调用 = 跑一次门禁就改仓库 ⇒ 事故。
    ("G-骨架桩", "gen_stubs.py", "骨架桩与公共头同步性（--check：桩文件与公共头不同步、或有过期桩文件 ⇒ 判红并点名；只读，不写仓库）"),
    # G-E0 失败契约：⚠ **无参运行是只读扫描**（不写仓库任何文件）⇒ 可进通用循环。
    #   判据：失败路径上写了出参 ⇒ 判红并逐条点名（AGENTS §3.2 / 01 篇 §6 的 E0 通则；
    #   E1 容量档与 E2 诊断载荷档两档例外按**公共头的档位声明**放行；
    #   E3「init 型出参」档按**契约字面串** `init 型出参` 放行，散文写法不放行）。
    ("G-E0", "e0scan.py", "失败契约 E0 扫描（失败路径不得写出参；E1/E2 两档例外按公共头声明放行；E3「init 型出参」档只认契约字面串 `init 型出参` 才放行（散文写法不放行，只登记）；出参以头文件 `@param[out]` 标注为准；只读，不写仓库）"),
    ("G-文档", "doc/indexcheck.py", "设计篇索引一致 + 章节号连续 + 子章节号与父章节号一致"),
    # G-文档结构：设计篇 Markdown 的**结构完整性**（表格块 ＋ 代码围栏配对 ＋
    #   幻影代码块吞表格 ＋ 块引用内孤儿表格行）——抓的是"内容在渲染时变成了
    #   另一种东西"这一族**静默损坏**（此前没有任何机器检查盯着）。
    # ⚠ **无参运行就是判红**（同 lint/coverage 的约定）⇒ 可进通用循环。
    ("G-文档结构", "doc/docstruct.py", "设计篇 Markdown 结构完整性（表格块完整性 ＋ 代码围栏 CommonMark 配对 ＋ 幻影代码块吞表格 ＋ 块引用内孤儿表格行；只读，不写仓库）"),
    # G-盒式头「导出」字段：**两个口径都要盯**（公共面 ＋ 层内面）。
    #   · 公共面口径：token 须**全名命中**本头正文（"头在说谎"族的正面判据）。
    #   · 层内面口径：**只判虚构符号**（散文式「导出」字段 ⇒ 不要求全名命中；
    #     判据见该工具文件头的六条细则）⇒ 这一族是"小存量、但会再生"，
    #     工具的价值在**守住未来** ⇒ 必须**常驻**（否则改一次就漏一次）。
    # ⚠ 两个口径**同一个脚本、不同参数** ⇒ 条目元组允许第 4 个元素（参数列表）。
    ("G-盒式头", "boxexports.py", "盒式头「导出」字段（**公共面**口径：token 须在本头正文全名命中）"),
    ("G-盒式头/层内面", "boxexports.py",
     "盒式头「导出」字段（**层内面**口径：只判虚构符号；散文式写法不要求全名命中）",
     ("--check", "--scope", "src")),
    ("G-分区", "partcheck.py", "句柄分区号唯一性（代码 ↔ 11 篇 §6.4 权威分配表双向对账）"),
    ("G-覆盖", "coverage.py", "覆盖矩阵统计与 14 篇 §11 统计段一致（数字由工具生成，不得手工填写）"),
    ("G-构建覆盖", "buildcover.py", "构建覆盖面：仓库里有、但任何构建目标都不编译的源文件（差集非空即红并逐个点名；读不到构建树报 77=SKIPPED，不是绿；豁免清单 tools/buildcover_exempt.txt）"),
    # ↓ 以下三项此前**只在 ctest 里**（编排缺口 ⇒ 本地覆盖面 < CI 覆盖面）
    ("G-示例快照", "examplesnap_gate.py", "示例层像素黄金快照（逐像素哈希 + 尺寸 + 关键区域统计；需要构建目录里的产出器，缺则 77=SKIPPED，不是绿）"),
    ("G7", "asan_gate.py", "消毒器旗串落位核验（断言 ASan 旗真落到**每一条**编译/链接命令；探针只配置不编译；跑不了报 77=SKIPPED，不是绿）"),
    ("G-未定义行为", "ubsan_gate.py", "UBSan 转硬 + 旗串落位 + 运行层扫描；跑不了报 77=SKIPPED，不是绿"),
    ("G-线程", "tsan_gate.py", "TSan 旗串落位 + 判别力自检（故意数据竞争必须被抓住且退出码非 0）+ 运行层扫描；跑不了报 77=SKIPPED，不是绿"),
    # G7 消毒器**全量套件**流程门禁（W-SANWIRE 接线）：**必须显式传 --run**。
    #   ⚠ 本工具**默认 `--dry-run`**（只打印计划、**rc=0**）⇒ 无参调用 ⇒ 编排
    #     把它记成 "GREEN" ⇒ **假绿**（"跑了一遍 dry-run"被读成"消毒器全量
    #     复测通过"）⇒ 与根 CMakeLists.txt 的 ctest 条目**同一条纪律**
    #     （两侧都显式传 `--run` ＋ 都**不**进 `XGUI_GATE_SCRIPTS` 通用循环）。
    #   ⚠ **三档互斥**（address / undefined / thread，一次只能跑一档）⇒
    #     这里只跑一档，且**必须与 ctest 条目同档**（否则两侧读数不可比）。
    #   · "跑不了" ⇒ 工具退 77 ⇒ 编排按 A/B 两档如实登记（**不得当绿**）。
    ("G7-全量", "sanitizer_suite_gate.py",
     "消毒器**全量套件**复测（隔离树 + 插桩三证 + 全量 ctest + 诊断三分类；"
     "跑不了报 77=SKIPPED，不是绿）",
     ("--run", "--sanitizer", SAN_SUITE_TIER)),
    ("G-自检", "selftest.py", "门禁自检（负例验证：每个门禁都必须**能判红**；故意制造红灯，自身不调用本编排 ⇒ 不递归）"),
    # G-提交信息：**提交信息的 `Changed-Paths:` trailer ⇄ 该笔 diff 的文件集**。
    #   这是纪律 12（「提交信息必须与该笔实际内容逐项对应」）的**机械化**：
    #   trailer 声明的集合必须**等于**该笔 diff 的文件集（双向）。
    #   ★ 扫描起点 = **约定生效点**（一个 tag）⇒ 约定之前的提交没有 trailer，
    #     不该被扫；生效点之后的**每一笔**都必须带 trailer（缺 ⇒ 判红）。
    #   ★ 扫描面为空 ⇒ 工具返回 **77（判不了）** ⇒ **不得当绿**（本编排按 77
    #     分档成"本次环境未就绪"⇒ 如实登记，不冒充通过）。
    ("G-提交信息", "commitmsg.py",
     "提交信息 `Changed-Paths:` trailer ⇄ 该笔 diff 文件集 对账（纪律 12 机械化；扫描面为空 ⇒ 77，不是绿）",
     ("--check", "--since", COMMITMSG_BASELINE)),
    # G-清单工具自检：**工具自己的判据必须能判红**（正例绿 ＋ 每条判据各一个负例）。
    #   ★ 它**不**替代"对活清单的校验"——那是验证流水线里的事（`capture`/`diff`）。
    ("G-清单自检", "manifest.py",
     "清单工具的判别力自检（正例绿 ＋ 每条判据各一个负例必须报红）",
     ("--self",)),
]

# ── 环境前置条件探针 ─────────────────────────────────────────────────────
#   每个探针返回 (状态, 未满足说明, 真跑前提)：
#       状态 ∈ {"满足", "未满足", "不可判定"}
#   ★ 只做**事实核验**（文件系统 / 工具链），**不猜门禁的输出文本** ⇒
#     结论可复算，且不因别的脚本改措辞而漂移。
#   ★ 没有探针的门禁（纯静态分析）⇒ 前置条件恒"满足" ⇒ 它若跳过，
#     就**不是**环境问题（归 B 档：门禁自身缺口）。

_PROBE_OK = "满足"
_PROBE_NO = "未满足"
_PROBE_NA = "不可判定"


def _probe_release_bench(ctx):
    """G6 性能门禁：需要 **release 构型**的 `xgui_bench`（benchgate 不回退 Debug）。

    ⚠ 候选落位与 `tools/benchgate.py` 的 `find_binary()` 同口径（不另抄一份
      规则：抄一份就会两边漂移）。
    """
    rels = ["build-release/xgui_bench", "build-release/tools/xgui_bench"]
    if os.name == "nt":
        rels = ["build-release/xgui_bench.exe", "build-release/tools/xgui_bench.exe",
                "build-release/xgui_bench.bat", "build-release/tools/xgui_bench.bat"] + rels
    for rel in rels:
        if os.path.isfile(os.path.join(REPO, rel.replace("/", os.sep))):
            return (_PROBE_OK, "",
                    "Release 构型产出 xgui_bench：tools/build_wsl.sh build release")
    return (_PROBE_NO,
            "本次环境缺 Release 构型产出器（%s 均不存在）" % "、".join(rels[:2]),
            "Release 构型产出 xgui_bench：tools/build_wsl.sh build release")


def _manifest_bin_names(manifest: str):
    """从黄金快照清单里取产出者名（`{bin:NAME}` 占位符）—— 与 golden.py 同源。

    ⚠ 清单不可读 ⇒ 返回 None（**不可判定**，不许猜）。
    """
    names: list[str] = []
    try:
        with open(manifest, encoding="utf-8") as f:
            for line in f:
                if not line.strip() or line.lstrip().startswith("#"):
                    continue
                parts = line.rstrip("\n").split("\t")
                if len(parts) < 5:
                    continue
                for m in re.finditer(r"\{bin:([A-Za-z0-9_.\-]+)\}", parts[4]):
                    if m.group(1) not in names:
                        names.append(m.group(1))
    except OSError:
        return None
    return names


def _producer_freshness(binary: str, producer_src_rel: str) -> tuple[bool, str]:
    """产出器是否与当前源码同步（判据**唯一事实源** = `tools/gatefresh.py`）。

    ⚠ **拿不到判据 ⇒ 不判红**：import 失败 ⇒ 视为"不可判定" ⇒ 返回 (True, "")
    ⇒ 交给门禁自己判（门禁内部会再判一次 ⇒ 口径仍同源，且**不会**因为编排层
    拿不到模块就把门禁判成红）。
    ⇒ 与既有纪律同族：「不可判定 ⇒ 不判红」。
    """
    if TOOLS not in sys.path:
        sys.path.insert(0, TOOLS)
    try:
        import gatefresh  # noqa: E402
    except Exception:  # noqa: BLE001 —— 判据不可用 ⇒ 不判红
        return (True, "")
    try:
        return gatefresh.producer_freshness(
            binary, REPO, ["src", "include", producer_src_rel],
            build_dir=os.path.dirname(binary))
    except Exception:  # noqa: BLE001 —— 同上
        return (True, "")


def _golden_producer_path(bin_dir: str, names: list[str]) -> str | None:
    """在构建树里找黄金快照产出器（返回路径，找不到返回 None）。"""
    cands = []
    for name in names:
        cands.append(name)
        if os.name == "nt":
            cands.append(name + ".exe")
    for cand in cands:
        path = os.path.join(bin_dir, cand)
        if os.path.isfile(path):
            return path
    if os.path.isdir(bin_dir):
        for entry in sorted(os.listdir(bin_dir)):
            for cand in cands:
                path = os.path.join(bin_dir, entry, cand)
                if os.path.isfile(path):
                    return path
    return None


def _probe_golden_producer(ctx):
    """黄金快照门禁：需要**构建树里的产出器**（否则每个场景都判不了）。

    ⚠ **口径统一（2026-10-25 负责人）**：产出器目录**必须**是编排本次使用的
    构建目录（`ctx["build_dir"]`）⇒ 编排与 ctest **查同一棵树**
    （此前本探针读 `XGUI_GOLDEN_BIN_DIR` 环境变量、默认 `<repo>/build`，
      而 ctest 条目传 `${CMAKE_BINARY_DIR}` ⇒ 两边各查各的 ⇒ 口径漂移）。
    ⚠ **产出器陈旧 ⇒ 判不了**：陈旧产出器产出的是**旧代码**的渲染 ⇒ 与基线比出
    的差异**不携带当前源码的信息**（实测：主树那两条"红"实为陈旧产物造成的假红
    ⇒ 用新鲜构建树复跑即全绿）⇒ 归入"**环境未就绪**"（_PROBE_NO ⇒ A 档 ⇒
    门禁报 77），**不是**产品缺陷。
    """
    manifest = os.path.join(REPO, "tests", "Golden", "manifest.txt")
    names = _manifest_bin_names(manifest)
    if not names:
        return (_PROBE_NA,
                "黄金快照清单不可读或没有 {bin:...} 产出器 ⇒ 前置条件无法判定", "")
    bin_dir = ctx.get("build_dir") or _default_build_dir()
    path = _golden_producer_path(bin_dir, names)
    if path is None:
        return (_PROBE_NO,
                "本次环境缺黄金快照产出器（%s 下无 %s）" % (bin_dir, "、".join(names)),
                "构建树里有黄金快照产出器（先构建本仓：tools/build_wsl.sh test）")
    fresh, why = _producer_freshness(path, "tools/drawbench")
    if not fresh:
        return (_PROBE_NO,
                "黄金快照产出器**陈旧**（%s）⇒ 本门禁**判不了**（如实 77，不是判红）"
                % why,
                "产出器与当前源码同步（重建：tools/build_wsl.sh test）")
    return (_PROBE_OK, "",
            "构建树里有黄金快照产出器（%s）" % path)
def _tree_belongs_to_repo(tree: str) -> tuple[bool, str]:
    """核验构建树**是不是本仓的**（与 `tools/buildcover.py` 同口径）。

    ⚠ 隔离副本留下的构建树指向**副本的**源码 ⇒ 拿它当本仓证据会得出假红 ⇒
      以 `CMakeCache.txt` 的 `CMAKE_HOME_DIRECTORY` 为准。
    """
    cache = os.path.join(tree, "CMakeCache.txt")
    if not os.path.isfile(cache):
        return True, ""
    home = ""
    try:
        with open(cache, encoding="utf-8", errors="replace") as f:
            for line in f:
                if line.startswith("CMAKE_HOME_DIRECTORY:"):
                    home = line.split("=", 1)[-1].strip()
                    break
    except OSError:
        return True, ""
    if not home:
        return True, ""
    norm = lambda p: p.replace("\\", "/").rstrip("/")  # noqa: E731
    if norm(home) == norm(REPO):
        return True, ""
    tail = norm(home).split("/")[-1]
    if tail and tail == norm(REPO).split("/")[-1]:
        return True, ""
    return False, "构建树属于**另一棵树**（CMAKE_HOME_DIRECTORY=%s）" % home


def _probe_build_tree(ctx):
    """构建覆盖面门禁：需要**本仓的构建树**（compile_commands.json / build.ninja）。

    ⚠ 候选顺序与 `tools/buildcover.py` 的 `find_build_tree()` 同口径。
    """
    marks = ("build.ninja", "compile_commands.json")
    main = os.path.join(REPO, "build")
    if any(os.path.isfile(os.path.join(main, m)) for m in marks):
        ok, why = _tree_belongs_to_repo(main)
        if ok:
            return (_PROBE_OK, "", "存在本仓的构建树（%s）" % main)
        return (_PROBE_NO,
                "本次环境的构建树**不属于本仓**：%s ⇒ 不能当本仓的证据" % why,
                "存在**本仓的**构建树（<repo>/build 或 build/*/）")
    if os.path.isdir(main):
        for entry in sorted(os.listdir(main)):
            cand = os.path.join(main, entry)
            if os.path.isdir(cand) and any(
                    os.path.isfile(os.path.join(cand, m)) for m in marks):
                ok, _why = _tree_belongs_to_repo(cand)
                if ok:
                    return (_PROBE_OK, "", "存在本仓的构建树（%s）" % cand)
    return (_PROBE_NO,
            "本次环境缺构建树（<repo>/build 及 build/*/ 均无 build.ninja / "
            "compile_commands.json 证据）",
            "存在本仓的构建树（<repo>/build 或 build/*/）")


def _probe_examplesnap(ctx):
    """示例快照门禁：需要**构建目录**（产出器在其中）。"""
    build_dir = ctx.get("build_dir") or ""
    if not build_dir:
        return (_PROBE_NA, "未指定构建目录 ⇒ 前置条件无法判定", "")
    if not os.path.isdir(build_dir):
        return (_PROBE_NO,
                "本次环境缺示例产出器所在构建目录：%s（目录不存在）" % build_dir,
                "构建目录存在且其中有示例产出器（tools/build_wsl.sh test）")
    cands = [os.path.join(build_dir, "xsnapshot", "xgui_examplesnap"),
             os.path.join(build_dir, "tools", "xsnapshot", "xgui_examplesnap")]
    for cand in cands:
        if os.path.isfile(cand):
            fresh, why = _producer_freshness(cand, "tools/xsnapshot")
            if not fresh:
                return (_PROBE_NO,
                        "示例产出器**陈旧**（%s）⇒ 本门禁**判不了**（如实 77，不是判红）"
                        % why,
                        "产出器与当前源码同步（重建：tools/build_wsl.sh test）")
            return (_PROBE_OK, "", "构建目录存在且其中有示例产出器（%s）" % cand)
    if shutil.which("cmake") is None:
        return (_PROBE_NO,
                "构建目录存在但无示例产出器，且本机无 cmake 现场构建：%s" % build_dir,
                "构建目录存在且其中有示例产出器（tools/build_wsl.sh test）")
    return (_PROBE_OK, "",
            "构建目录存在（示例产出器可现场构建）：%s" % build_dir)


def _probe_toolchain(ctx):
    """消毒器三档门禁：需要 **cmake + 可用 C++ 编译器**（要现场配置/编译探针树）。"""
    if shutil.which("cmake") is None:
        return (_PROBE_NO, "本次环境缺 cmake（消毒器门禁要现场配置探针树）",
                "本机有 cmake + 可用 C++ 编译器")
    if not any(shutil.which(c) for c in ("cc", "gcc", "clang", "c++", "g++", "clang++")):
        return (_PROBE_NO, "本次环境缺 C++ 编译器（消毒器门禁要现场编译探针）",
                "本机有 cmake + 可用 C++ 编译器")
    return (_PROBE_OK, "", "本机有 cmake + 可用 C++ 编译器")


def _probe_san_suite(ctx):
    """消毒器**全量套件**门禁：需要 cmake + ctest + git + 可用 C++ 编译器 ＋ 够用的盘。

    ⚠ 口径与 `tools/sanitizer_suite_gate.py` 自己的工具链核验**对齐**
      （它逐个核 cmake / ctest / git / 编译器 ⇒ 缺一即退 77）⇒ 编排的
      "环境未就绪"分档（A 档）才不会与工具自己的退出码**分叉**。
    """
    missing = [t for t in ("cmake", "ctest", "git") if shutil.which(t) is None]
    if missing:
        return (_PROBE_NO,
                "本次环境缺工具链：%s（消毒器全量门禁要现场构建 ＋ 跑全量 ctest）"
                % "、".join(missing),
                "本机有 cmake + ctest + git + 可用 C++ 编译器")
    if not any(shutil.which(c) for c in ("cc", "gcc", "clang", "c++", "g++", "clang++")):
        return (_PROBE_NO, "本次环境缺 C++ 编译器（消毒器全量门禁要现场构建消毒器构型）",
                "本机有 cmake + ctest + git + 可用 C++ 编译器")
    root = ctx.get("san_suite_work_root") or SAN_SUITE_WORK_ROOT
    try:
        os.makedirs(root, exist_ok=True)
        free = shutil.disk_usage(root).free
    except OSError:
        free = None
    if free is not None and free < 2 * 1024 ** 3:
        return (_PROBE_NO,
                "本次环境的工作根剩余空间 %d MB < 2 GB（工具契约：不足即退 77）"
                % (free // (1024 ** 2)),
                "工作根剩余空间 ≥ 2 GB")
    return (_PROBE_OK, "", "本机有 cmake + ctest + git + 可用 C++ 编译器 ＋ 盘够用")


def _probe_none(ctx):
    """无环境前置条件的门禁（纯静态分析）⇒ 前置条件恒满足。"""
    return (_PROBE_OK, "", "")


ENV_PROBES = {
    "benchgate.py": _probe_release_bench,
    "golden.py": _probe_golden_producer,
    "buildcover.py": _probe_build_tree,
    "examplesnap_gate.py": _probe_examplesnap,
    "asan_gate.py": _probe_toolchain,
    "ubsan_gate.py": _probe_toolchain,
    "tsan_gate.py": _probe_toolchain,
    "sanitizer_suite_gate.py": _probe_san_suite,
}


def probe_env(script: str, ctx: dict) -> tuple[str, str, str]:
    """核验某门禁的**环境前置条件**。返回 (状态, 未满足说明, 真跑前提)。"""
    probe = ENV_PROBES.get(script, _probe_none)
    try:
        return probe(ctx)
    except Exception:  # noqa: BLE001 —— 探针坏了 ⇒ 不可判定，不许崩编排
        return (_PROBE_NA, "环境前置条件探针异常 ⇒ 不可判定", "")


# ── AGENTS.md §6「已登记的门禁空洞」登记表 ───────────────────────────────
#   ★ 登记表**只存在于文档里** ⇒ 这里**解析文档**而不是在代码里另抄一份 ⇒
#     文档改了摘要跟着改（不会两处漂移）。
#   ★ 表里非门禁行（"仓库无 CI" / "`XGUI_WITH_GTEST` 离线开关"）**不计入**
#     —— 它们不是编排里的门禁脚本。
#   ★ "已清偿" ⇒ 该洞已还清 ⇒ **不再是**长期空洞；其余 ⇒ 仍开口。


def _md_plain(text: str) -> str:
    """去掉 Markdown 强调符（`**` 与 `` ` ``）⇒ 摘要里好读。"""
    return text.replace("**", "").replace("`", "").strip()


def parse_hole_registry(root: str) -> dict:
    """解析 AGENTS.md §6 表 ⇒ {脚本: {标题, 状态, 清偿条件, 仍开口}}。

    ⚠ 解析不出来（文件缺失 / 表格变形）⇒ 返回空表 ⇒ 摘要如实写"登记表不可读"，
      **不猜**。
    """
    path = os.path.join(root, "AGENTS.md")
    try:
        with open(path, encoding="utf-8") as f:
            text = f.read()
    except OSError:
        return {}
    registry: dict = {}
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped.startswith("|"):
            continue
        cells = [c.strip() for c in stripped.strip("|").split("|")]
        if len(cells) < 3:
            continue
        hole, status, cure = cells[0], cells[1], cells[2]
        m = re.search(r"xgui_gate_([A-Za-z0-9_]+)", hole)
        if not m:
            continue
        registry[m.group(1) + ".py"] = {
            "标题": _md_plain(hole),
            "状态": _md_plain(status),
            "清偿条件": _md_plain(cure),
            "仍开口": "已清偿" not in status,
        }
    return registry


# ── 编排 ⇄ ctest 清单核对 ───────────────────────────────────────────────
#   ★ 口径**唯一事实源 = `tools/selftest.py`**（它就是盯着这条的回归断言）
#     ⇒ 这里借用它的解析器，不另抄一份（抄一份 ⇒ 两处口径漂移）。
#   ★ 取不到解析器 ⇒ **不可判定 ⇒ 不判红**（§3.5 第 9 条）。


def _load_selftest_parser(root: str):
    """借用 `tools/selftest.py` 的 ctest 清单解析器。

    ⚠ 用 importlib 只**取它的函数**，不跑它的自检流程 ⇒ 无副作用；
      导入期的模块级输出（Windows 侧的一条提示）被静默吞掉。
    """
    path = os.path.join(root, "tools", "selftest.py")
    if not os.path.isfile(path):
        return None
    try:
        spec = importlib.util.spec_from_file_location(
            "xgui_gates_selftest_parser", path)
        if spec is None or spec.loader is None:
            return None
        mod = importlib.util.module_from_spec(spec)
        sys.modules[spec.name] = mod
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                spec.loader.exec_module(mod)
        finally:
            sys.modules.pop(spec.name, None)
        return mod
    except Exception:  # noqa: BLE001 —— 量具取不到就"不可判定"，不许崩编排
        return None


def ctest_gate_scripts(root: str):
    """ctest 门禁类条目集合。返回 (集合 | None, 说明)。"""
    mod = _load_selftest_parser(root)
    if mod is None or not hasattr(mod, "ctest_gate_scripts"):
        return None, "取不到 tools/selftest.py 的清单解析器"
    scripts: set = set()
    for rel in ("CMakeLists.txt", os.path.join("tests", "CMakeLists.txt")):
        path = os.path.join(root, rel)
        if not os.path.isfile(path):
            continue
        try:
            with open(path, encoding="utf-8") as f:
                text = f.read()
        except OSError:
            continue
        scripts |= set(mod.ctest_gate_scripts(text))
    return scripts, ""


# ── 门禁自报的跳过原因 ───────────────────────────────────────────────────


def extract_skip_reason(stdout: str, stderr: str) -> str:
    """取门禁**自报**的跳过原因（原文摘录，一行）。

    ★ 优先挑"SKIPPED: 原因"形态的行 ⇒ 不会把"⚠ 这是已登记的门禁空洞"这类
      **警示语**当成原因。
    """
    cands: list[str] = []
    for stream in (stdout or "", stderr or ""):
        for line in stream.splitlines():
            s = line.strip()
            if s and "SKIP" in s:
                cands.append(s)
    if not cands:
        return ""
    ranked = sorted(cands,
                     key=lambda s: (0 if re.search(r"SKIP\w*\s*[：:]", s) else 1, -len(s)))
    return ranked[0]


# ── 收尾摘要 ─────────────────────────────────────────────────────────────


def _classify(script: str, state: str, registry: dict) -> tuple[str, str]:
    """给一个 SKIPPED 项定档。返回 (档位, 判定依据)。

    ★ 判定顺序（依据可复算）：
      ① 该门禁在 AGENTS.md §6 登记表里**仍开口** ⇒ B 档（已登记的长期空洞）；
      ② 否则环境前置条件**确实未满足** ⇒ A 档（本次运行环境未就绪）；
      ③ 否则（环境就绪却仍跳过）⇒ B 档（门禁自身缺口，非环境问题）。
    """
    entry = registry.get(script)
    if entry and entry["仍开口"]:
        return ("B", "AGENTS.md §6 登记为**未清偿**（%s）⇒ 属**已登记的长期空洞**"
                % entry["状态"])
    if state == _PROBE_NO:
        return ("A", "本次环境前置条件**确实未满足** ⇒ 属**本次运行环境未就绪**"
                     "（跑不了 ≠ 没做；但仍不得视为通过）")
    return ("B", "环境前置条件已满足却仍跳过 ⇒ 属**门禁自身缺口**（非环境问题）")


def _print_skip_item(item: dict) -> None:
    print("    · [%s] %s" % (item["code"], item["script"]))
    if item["reason"]:
        print("        本次原因（门禁自报）：%s" % item["reason"])
    print("        可判定依据：%s" % item["依据"])
    if item["环境事实"]:
        print("        本次环境事实：%s" % item["环境事实"])
    if item["真跑前提"]:
        print("        真跑前提：%s" % item["真跑前提"])
    if item["清偿条件"]:
        print("        清偿条件（AGENTS.md §6）：%s" % item["清偿条件"])
    print("        登记状态（AGENTS.md §6）：%s" % item["登记状态"])


def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI 静态门禁总入口")
    ap.add_argument("--build-dir", default=None,
                    help="构建目录（示例快照门禁用；默认与 examplesnap_gate.py 一致）")
    args = ap.parse_args()
    build_dir = os.path.abspath(args.build_dir or _default_build_dir())

    registry = parse_hole_registry(REPO)
    ctx = {"build_dir": build_dir,
           "san_suite_work_root": SAN_SUITE_WORK_ROOT}

    failed = []
    skipped = []
    print("=" * 68)
    print("XGUI 静态门禁")
    print("=" * 68)
    print(f"编排条目：{len(GATES)} 项（口径与 ctest 门禁类条目逐条一致；核对结果见收尾摘要）")
    for entry in GATES:
        code, script, desc = entry[0], entry[1], entry[2]
        print(f"  · [{code}] {script} —— {desc}")
    print(f"构建目录：{build_dir}")
    for entry in GATES:
        code, script, desc = entry[0], entry[1], entry[2]
        # ★ 条目元组的**可选第 4 个元素**＝ 该门禁的**额外参数**。
        #   用途：同一个脚本、**不同口径**（例：`boxexports.py` 的公共面口径与
        #   层内面口径）⇒ 没有参数就没法在编排里把两个口径都跑到。
        #   ⚠ 编排 ⇄ ctest 的**一致性判据是集合**（脚本名集合）⇒ 同一脚本出现
        #     两次**不破坏**该判据（两侧都按"去重后的脚本名"比对）。
        extra = list(entry[3]) if len(entry) > 3 and entry[3] else []
        path = os.path.join(TOOLS, script)
        gate_args = [sys.executable, path]
        if extra:
            gate_args.extend(extra)
        elif script == "abi.py":
            gate_args.append("--check")
        elif script == "benchgate.py":
            gate_args.append("--check")
        elif script == "golden.py":
            gate_args.append("--check")
        elif script == "coverage.py":
            gate_args.append("--check")
        elif script == "gen_stubs.py":
            # ⚠ **必须显式传 --check**：gen_stubs.py 的**默认动作是写文件**
            #   （生成/覆盖 src/Stubs/、删除过期桩文件）⇒ 无参调用 ⇒ 跑一次门禁
            #   就**改仓库** ⇒ 事故。与 abi.py / golden.py / benchgate.py 同理。
            gate_args.append("--check")
        elif script == "examplesnap_gate.py":
            # ⚠ 必须显式传 --check（三模式互斥）与 --build-dir（产出器在构建树里）；
            #   ⚠ **不得**改成"缺构建目录 = 硬失败"——examplesnap_gate.py 的约定是
            #   **缺构建目录 ⇒ 77 = SKIPPED**（如实登记，不得视为通过）。
            gate_args += ["--check", "--build-dir", build_dir]
        print(f"\n>>> [{code}] {script} — {desc}")
        # ★ **两个像素门禁必须查同一棵树**（2026-10-25 负责人）：golden.py 读的是
        #   `XGUI_GOLDEN_BIN_DIR` 环境变量，examplesnap_gate.py 读的是 `--build-dir`
        #   ⇒ 若不统一，两个门禁会各查各的目录（口径漂移 ⇒ 结论不可比）。
        #   ⇒ 编排的 `--build-dir` 是**单一旋钮**，两条像素门禁都用它。
        child_env = None
        if script == "golden.py":
            child_env = dict(os.environ)
            child_env["XGUI_GOLDEN_BIN_DIR"] = build_dir
        elif script == "sanitizer_suite_gate.py":
            # ⚠ **工作根用环境变量传**（工具自己每次**新建**一个子目录）⇒ 与
            #   根 CMakeLists.txt 的 ctest 条目**同一口径**（同一片盘 ＋ 都不落
            #   仓库内 ⇒ 自检拷贝量与"最新构建输入"都不被污染）。
            child_env = dict(os.environ)
            child_env["XGUI_SAN_SUITE_TMPDIR"] = SAN_SUITE_WORK_ROOT
            # ★ **TMPDIR 一并指到工作根**（与 ctest 条目同口径）：系统 `/tmp`
            #   被占满 ⇒ 编译器写不出临时文件 ⇒ 构建失败 ⇒ 门禁退 77
            #   ⇒ 判不了（不是红，但也没有凭据）⇒ 门禁的临时文件必须自给自足。
            child_env["TMPDIR"] = SAN_SUITE_WORK_ROOT
        try:
            proc = subprocess.run(gate_args, cwd=REPO, capture_output=True,
                                  text=True, env=child_env)
        except Exception as exc:  # noqa: BLE001
            print(f"    ERROR: {exc}", file=sys.stderr)
            failed.append((code, script))
            continue
        out = (proc.stdout or "").strip()
        err = (proc.stderr or "").strip()
        if out:
            for ln in out.splitlines():
                print(f"    {ln}")
        if proc.returncode == 77:
            # 77 = ctest 的 SKIP 码：门禁**如实报告自己跑不了**（如基线未生成）。
            # ⚠ 绝不能把 SKIPPED 当成通过——返回 0 会在 ctest 里显示 "Passed"，
            #   那是"SKIPPED 冒充通过"的假绿，本仓明令禁止。
            item = _make_skip_item(code, script, extract_skip_reason(out, err),
                                   registry, ctx)
            skipped.append(item)
            print("    => SKIPPED（%s；**不得视为通过**）" % item["档位提示"])
        elif proc.returncode != 0:
            if err:
                for ln in err.splitlines():
                    print(f"    {ln}", file=sys.stderr)
            failed.append((code, script))
            print(f"    => RED")
        else:
            if "SKIPPED" in out or "SKIPPED" in err:
                item = _make_skip_item(code, script, extract_skip_reason(out, err),
                                       registry, ctx)
                skipped.append(item)
                print("    => SKIPPED（%s；**不得视为通过**）" % item["档位提示"])
            else:
                print("    => GREEN")

    # ── 编排 ⇄ ctest 清单核对（收尾摘要必须自报条目数）────────────────────
    ctest_set, why = ctest_gate_scripts(REPO)
    mine = {entry[1] for entry in GATES}
    integrity_ok = True
    if ctest_set is None:
        integrity_msg = ("编排核对：**不可判定**（%s）⇒ 不判红" % why)
    else:
        only_mine = sorted(mine - ctest_set)
        only_ctest = sorted(ctest_set - mine)
        integrity_ok = not only_mine and not only_ctest
        if integrity_ok:
            integrity_msg = ("编排核对：编排 %d 项 ⇄ ctest 门禁类 %d 项 ⇒ **逐条一致** ✓"
                             % (len(mine), len(ctest_set)))
        else:
            integrity_msg = (
                "编排核对：编排 %d 项 ⇄ ctest 门禁类 %d 项 ⇒ **条目数不符 / 清单不一致**"
                "（只在编排=%s；只在 ctest=%s）" % (len(mine), len(ctest_set),
                                                only_mine, only_ctest))

    bucket_a = [it for it in skipped if it["档"] == "A"]
    bucket_b = [it for it in skipped if it["档"] == "B"]

    print("\n" + "=" * 68)
    if failed:
        print(f"门禁结果：{len(failed)} 项判红 —— "
              + ", ".join(f"[{c}] {s}" for c, s in failed))
    elif skipped:
        print(f"门禁结果：全绿，但 {len(skipped)} 项 SKIPPED —— "
              "**下列各项一律不得视为通过**（按 A/B 两档列明）")
    else:
        print("门禁结果：全绿")
    if skipped:
        print("-" * 68)
        print("▸ A 类 · 本次运行环境未就绪（**跑不了 ≠ 没做**）：%d 项" % len(bucket_a))
        for item in bucket_a:
            _print_skip_item(item)
        print("▸ B 类 · 已登记的长期空洞 / 门禁自身缺口：%d 项" % len(bucket_b))
        for item in bucket_b:
            _print_skip_item(item)
        print("-" * 68)
    print(integrity_msg)
    if not integrity_ok:
        print("⚠ 编排 ⇄ ctest 门禁清单不一致 ⇒ 编排自身判红"
              "（口径硬规则：新增门禁必须三处同步，见 AGENTS.md §3.5）。")
    if skipped:
        print("⚠ SKIPPED **一律不得视为通过**"
              "（ctest 里显示 Skipped，不是 Passed；「跑不了」≠「通过」）。")
    print("=" * 68)
    return 1 if (failed or not integrity_ok) else 0


def _make_skip_item(code: str, script: str, reason: str,
                    registry: dict, ctx: dict) -> dict:
    """组装一个 SKIPPED 项的摘要条目（含分档与可判定依据）。"""
    state, unmet, precondition = probe_env(script, ctx)
    bucket, basis = _classify(script, state, registry)
    entry = registry.get(script)
    if entry:
        if entry["仍开口"]:
            reg_state = "登记为**未清偿**：%s ⇒ 长期口径未销号" % entry["状态"]
            # ⚠ 「清偿条件」只对**仍开口**的洞有意义（已清偿的洞，它的清偿条件
            #   是"当初怎么还的"⇒ 印在这里会误导读者以为还没还）。
            cure = entry["清偿条件"]
        else:
            reg_state = "记为**已清偿** ⇒ 长期空洞已还清（本次跳过**不是**长期空洞）"
            cure = ""
    else:
        reg_state = ("**未登记**该门禁 ⇒ 本次按%s计" % ("环境未就绪" if bucket == "A"
                                                          else "门禁自身缺口"))
        cure = ""
    if state == _PROBE_NO:
        env_fact = unmet
    elif state == _PROBE_OK:
        env_fact = "环境前置条件**已满足** ⇒ 本次跳过**不是**环境问题"
    else:
        env_fact = "环境前置条件**不可判定**（%s）" % unmet
    if bucket == "A":
        tip = "本次因环境未就绪跳过；不是门禁缺失"
    else:
        tip = "已登记的长期空洞 / 门禁自身缺口"
    return {
        "code": code,
        "script": script,
        "reason": reason,
        "档": bucket,
        "档位提示": tip,
        "依据": basis,
        "环境事实": env_fact,
        "真跑前提": precondition,
        "清偿条件": cure,
        "登记状态": reg_state,
    }


if __name__ == "__main__":
    sys.exit(main())
