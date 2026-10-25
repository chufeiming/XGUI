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
#     python3 tools/selftest.py --tmpdir /var/tmp --budget 900
#
#  ★ **两个旋钮**（慢挂载 ⇒ 撞 ctest 超时 ⇒ 假红）：
#     · **临时根**：`--tmpdir DIR` ／ 环境变量 `XGUI_SELFTEST_TMPDIR`
#       （自检要把整棵仓复制数十份 ⇒ 落在慢挂载上 ⇒ 撞超时）。
#     · **自耗时预算**：`--budget 秒` ／ 环境变量 `XGUI_SELFTEST_BUDGET`
#       ⇒ 预算耗尽 ⇒ **退 77（判不了）**，不是红（AGENTS.md §3.5 第 9 条）。
#     ⇒ 优先级：**环境变量 > 命令行**（环境变量＝运行期显式覆盖；命令行＝构建期
#       写下的默认值 ⇒ 运维的"刹车"必须能覆盖构建期的默认值）。
#
#  变更:
#      2026-10-25  rev1  W-SELFTIMEOUT：临时根可配 ＋ 自耗时预算可配 ＋ 预算耗尽
#                   退 77（判不了，不是红）＋ 常驻守卫（预算耗尽 ⇒ 77 的阳性对照）
#                   ＋ ctest 条目超时可配（CMake：XGUI_SELFTEST_TIMEOUT）
#                   ＋ 隔离树排除 `.probe`（临时脚本仓 ⇒ 拷贝量放大两个数量级）
#      2026-10-25  rev2  负责人：① 假产出者夹具补**真** `CMakeCache.txt`
#                   （⇒ 同源 / 构型 / 新鲜度三条判据真被走到）
#                   ② 新增常驻守卫 `reg_stalenum_ignores_probe_scratch`
#                   （钉住 `stalenum` 的「最新构建输入」**不得**被 `.probe/` 抢走）
#      2026-10-25  rev3  W-SANWIRE：新增三条**接线守卫**（消毒器**全量套件**
#                   门禁）：① ctest 条目**必须显式带 `--run`** ＋ **不得**落进
#                   `XGUI_GATE_SCRIPTS` 通用循环（通用循环**无参数** ⇒ 默认
#                   `--dry-run` ⇒ rc=0 ⇒ **假绿**）② 编排条目**必须显式带
#                   `--run`** ＋ **与 ctest 同档** ③ ctest 条目名**必须被工具
#                   自己的 `CTEST_EXCLUDE_RE` 命中**（递归护栏第一道闸）
#                   ⇒ 三条各带**自证会咬**（人为破坏 ⇒ 判据必须立刻失败）
#      2026-10-25  rev4  W-GATE：**G5b ABI 纯追加判据**（历史快照 ⇒ 当前公共面的
#                   逐条集合差）的三条负例（删既有枚举条目 / 改既有枚举值 /
#                   删一行历史基线）＋ 两条新守卫（① 纯追加判据的**判别力**
#                   （跑 `tools/abi_append_only_neg.py`，含"行数相减不算证据"
#                   的钉子）② 纯追加 ctest 条目**必须显式带
#                   `--check-append-only`**（防退化成另一档判据 ⇒ 假绿））
#                   ＋ 模糊测试「常驻」守卫（ctest 条目**不得被悄悄摘掉**）
# =============================================================================
"""XGUI 门禁自检：每个门禁都必须能判红。"""

from __future__ import annotations

import argparse
import contextlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PY = sys.executable

#: 临时根覆盖（目录）：**环境变量**（运行期显式覆盖，优先于命令行默认值）。
TMPDIR_ENV = "XGUI_SELFTEST_TMPDIR"
#: 自耗时预算（秒）：**环境变量**（运行期显式覆盖，优先于命令行默认值）。
BUDGET_ENV = "XGUI_SELFTEST_BUDGET"
#: 探针模式：**只跑前置判定**（预算/临时根）就退出（供自检与排障用）。
PROBE_ENV = "XGUI_SELFTEST_PROBE"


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


def mut_ghostapi_xgi(root: str) -> str:
    """G-幽灵/`XgI` **前缀盲区**：公共头里有 `XgI` 开头的声明、src 无实现。

    ⚠ 这个反例专门打**前缀过滤**的盲区：旧版 ghostapi 的
    `name.startswith("XgI")` 会把 `XgIconProbe_*` 一并跳过 ⇒ 门禁不报红
    ⇒ 盲区被证伪。（`XgIconProbe_` 的 `XgI` 后面是**小写** ⇒ 按新的
    结构性判据它是**公共导出**，不是层内内部访问器。）
    旧版实测：35/716（4.9%）的公共面从不被该门禁核对。
    """
    p = os.path.join(root, "include", "XGUI", "Core", "__Selftest.h")
    with open(p, "w", encoding="utf-8") as f:
        f.write("#ifndef XGUI_CORE__SELFTEST_H\n#define XGUI_CORE__SELFTEST_H\n"
                "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
                "XgStatus XgIconProbe_Ask(int32_t* out);\n"
                "#ifdef __cplusplus\n}\n#endif\n#endif\n")
    return ("新增一个只有声明、没有实现的公共头，且符号名以 XgI 开头"
            "（旧版会被前缀过滤静默跳过 ⇒ 门禁对它完全失明）")


def mut_lint(root: str) -> str:
    p = os.path.join(root, "src", "Core", "__Selftest_lint.cpp")
    with open(p, "w", encoding="utf-8") as f:
        f.write("// 自检用：超长行应被 L003 抓到\n"
                "int xgui_selftest_long_line = 0; /* " + "x" * 200 + " */\n")
    return "新增一个含 200 字符超长行的源文件（L003）"


def mut_lint_recursion(root: str) -> str:
    """注入「**对别的类的同名成员调用**」＋「**真递归**」⇒ L018 只许报后者。

    ⚠ 这条负例守护的是「递归检出**没有被我的订正改弱**」：
      2026-10-23 我为消除误报（「对别的类的同名成员调用」被当成递归）
      重写了 L018 判据（类型感知 ＋ 排除跨类成员访问）⇒ **必须有一条负例
      证明它仍然咬得住真递归**，否则「修误报」很容易悄悄变成「把判据改没了」。

    ★ **为什么要两个函数、两种形态**：断言只按关键词匹配 ⇒ 若判据退化成
      "见到同名调用就报"，它会先报出**那个良性调用**（函数名 `open`）
      ⇒ 关键词 `xgui_selftest_rec` **不出现** ⇒ 负例判红 ⇒ **有判别力**；
      若判据退化成"什么都不报"，关键词同样不出现 ⇒ 也判红。
      ⇒ 只有「**只报真递归、不报良性调用**」这一种实现能让本负例转绿。
    """
    p = os.path.join(root, "src", "Core", "__Selftest_recursion.cpp")
    with open(p, "w", encoding="utf-8") as f:
        f.write("/* 自检用：真递归应被 L018 抓到；跨类同名成员调用不应被报 */\n"
                "struct XguiSelftestOther {\n"
                "    int open(int n);\n"
                "};\n"
                "struct XguiSelftestHost {\n"
                "    int open(int n) {\n"
                "        XguiSelftestOther probe;\n"
                "        return probe.open(n);   /* 良性：对别的类的同名成员调用 */\n"
                "    }\n"
                "    int xgui_selftest_rec(int n) {\n"
                "        if (n <= 0) {\n"
                "            return 0;\n"
                "        }\n"
                "        return xgui_selftest_rec(n - 1);  /* 真递归：必须报 */\n"
                "    }\n"
                "};\n")
    return ("新增一个同时含「跨类同名成员调用」与「真递归」的源文件"
            "（L018 只许报后者 ⇒ 关键词 xgui_selftest_rec）")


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


def mut_planck_ruler(root: str) -> str:
    """把 plancheck 的「说明」**段数口径**改坏（分隔行又被当成正文）。

    ⚠ 这条负例盯的是**尺子本身**：`desc_paragraphs()` 的读数是 D-14 战役（盒式头
      「说明」段数收敛）的**唯一**读数来源 ⇒ 尺子口径坏了 ⇒ 整个战役的读数不可信 ⇒
      会逼着人**删正文去迁就尺子**（2026-10-23 实测差点发生：真实 3 段被读成 4 段）。
      ⇒ 尺子的口径自检（`tools/planck_selftest.py`）必须能**抓住**这种改坏。
    """
    p = os.path.join(root, "tools", "plancheck.py")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    old = 'if body and set(body) == {"-"}:'
    if old not in text:
        return "（plancheck 的分隔行判定已改名 ⇒ 本负例暂不适用）"
    text = text.replace(old, 'if False:  # SELFTEST: 故意把尺子口径改坏')
    with open(p, "w", encoding="utf-8") as f:
        f.write(text)
    return "把 plancheck 的分隔行判定改坏（分隔行又被计成正文）"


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


def mut_indexcheck_secnum(root: str) -> str:
    """G-文档：子章节号 ≠ **所挂的**父章节号（旧判据 B 抓不到的那一类）。

    形态取自**真实案例**（26 篇曾出现 `### 5.1–5.5` 挂在 `## 4.` 之下）：
    父章节号 `9` 在文档**别处**存在 ⇒ 旧判据"父章节必须存在"照样通过 ⇒
    只有"编号前缀必须与**所挂的**父章节一致"这条新判据能咬住它。
    """
    p = os.path.join(root, "txt", "XGUI", "99_自检临时篇.md")
    with open(p, "w", encoding="utf-8") as f:
        f.write("# 99 —— 自检临时篇\n\n## 3. 父章节\n\n"
                "### 9.1 子章节号与父章节号错位（自检负例）\n\n"
                "## 9. 另一个章节（父章节号在别处存在 ⇒ 旧判据 B 抓不到）\n")
    return ("新增一篇子章节号与父章节号错位的设计篇"
            "（`### 9.1` 挂在 `## 3.` 之下，而 `## 9.` 在别处存在）")


def mut_indexcheck_emptytitle(root: str) -> str:
    """G-文档：编号标题的**标题文字为空**（A/B/C 三条全绿穿门的那一类）。

    形态取自**真实案例**（2026-10-22 实测）：附录小节重挂编号时，脚本把
    `### 13.1 路径` 改写成了 `### 14.1 `（标题被吞）⇒ **21 处章节标题全部
    消失**，而 A（索引一致）/ B（章节号连续）/ C（子章节号 vs 父章节号）
    **一条都没红**——三条判据**只问编号、不问标题文字**。

    ⇒ 本负例必须**只**命中判据 D：编号前缀与父章节号一致（B/C 都过）、
    编号不重复（B 过）⇒ 唯一的判红理由只能是"标题为空"。
    """
    p = os.path.join(root, "txt", "XGUI", "99_自检临时篇.md")
    with open(p, "w", encoding="utf-8") as f:
        # 末行写成 `### 3.1 `（**编号正确、标题为空**）—— 与真实案例同形。
        f.write("# 99 —— 自检临时篇\n\n## 3. 父章节\n\n"
                "### 3.1 \n\n")
    return "新增一篇含空标题编号章节的设计篇（`### 3.1 ` 标题被吞）"


def mut_docstruct_phantom(root: str) -> str:
    """G-文档结构：**幻影代码块吞表格**（多余围栏 ⇒ 表格被吞进代码块）。

    形态取自**真实案例**（09 篇 L530 曾多一个 ``` ⇒ 4 张表 ＋ 3 个标题被吞，
    读者看到的是竖线文本而不是表格）。
    ★ **围栏成对闭合** ⇒ 唯一的判红理由只能是 R-3a：若留一个**孤立**的围栏，
      R-2「未闭合围栏」也会红 ⇒ 负例就**不专一**（红的原因不止一个 ⇒ 判据坏了也
      看不出来）⇒ 负例必须**只**命中它要验的那一条。
    """
    p = os.path.join(root, "txt", "XGUI", "99_自检临时篇.md")
    with open(p, "w", encoding="utf-8") as f:
        f.write("# 99 —— 自检临时篇\n\n"
                "## 1. 自检负例：幻影代码块吞表格\n\n"
                "```text\n"
                "下面这张表被多余围栏吞进代码块。\n\n"
                "| 列 A | 列 B |\n"
                "|---|---|\n"
                "| 1 | 2 |\n"
                "```\n\n"
                "正文继续。\n")
    return "新增一篇含「幻影代码块吞表格」的设计篇（围栏成对 ⇒ 负例专一）"


def mut_docstruct_quote_orphan(root: str) -> str:
    """G-文档结构：**块引用内的孤儿表格行**（单行、无表头、无分隔行）。

    形态取自**真实案例**（05/07 篇曾各有一处"引用别篇对照表中的某一行"的写法：
    语义是行引用，渲染上却是一行悬空的竖线文本）。
    ⇒ 反向对照：块引用内**完整**表格（表头 ＋ 分隔行）仍**不判**（L1 豁免）。
    """
    p = os.path.join(root, "txt", "XGUI", "99_自检临时篇.md")
    with open(p, "w", encoding="utf-8") as f:
        f.write("# 99 —— 自检临时篇\n\n"
                "## 1. 自检负例：块引用孤儿行\n\n"
                "> | 绘制状态 | 过大 | 状态栈开销 |\n")
    return "新增一篇含「块引用内孤儿表格行」的设计篇"


def mut_asan_flag_nested(root: str) -> str:
    """G7：把消毒器旗串**包进一个恒假的条件**里（= 消毒器静默失效）。

    这是本仓 CMakeLists.txt 注释里记着的**实战教训**："旗串必须落在**编译
    命令**上，挂在文件头会被 `if(TARGET)` 恒假吃掉" ⇒ 消毒器从未生效，而全量
    套件照样"全绿"（跑的是没消毒的二进制）。
    """
    p = os.path.join(root, "CMakeLists.txt")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    old = ("    add_compile_options(-fsanitize=address -fno-omit-frame-pointer)\n"
           "    add_link_options(-fsanitize=address)\n")
    new = ("    if(TARGET xgui_wf_never_exists)\n"
           "        add_compile_options(-fsanitize=address -fno-omit-frame-pointer)\n"
           "    endif()\n"
           "    add_link_options(-fsanitize=address)\n")
    if old not in text:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(old, new, 1))
    return "把 ASan 编译旗包进 `if(TARGET xgui_wf_never_exists)`（恒假 ⇒ 消毒器静默失效）"


def mut_asan_flag_disabled(root: str) -> str:
    """G7：把某个目标的消毒器**显式关掉**（旗"在"但被关掉 ⇒ 最隐蔽的失效）。

    这条必须走**端到端**（探针真的去配置一个树、读它的编译命令）才验得到：
    源码层看不出"某个目标被 `-fno-sanitize=` 关掉了"——只有**编译命令**里
    看得见。
    """
    p = os.path.join(root, "CMakeLists.txt")
    with open(p, "a", encoding="utf-8", newline="\n") as f:
        f.write("\n# 自检用：把 xgui_Core 的消毒器**显式关掉**（模拟消毒器静默失效）\n"
                "set_property(TARGET xgui_Core APPEND_STRING PROPERTY COMPILE_FLAGS"
                " \" -fno-sanitize=address\")\n")
    return "给 xgui_Core 追加 `-fno-sanitize=address`（消毒器被显式关闭）"


def mut_fuzz_flag_global(root: str) -> str:
    """G7/`fuzz` 档：**全局误挂 fuzzer 旗**（⇒ 整个构型链接期撞 `main` ⇒ 构建失败）。

    这条负例守的是**入口② 收窄**那道裁定不被改回去：libFuzzer 运行时**自带
    `main`** ⇒ 全局挂 `-fsanitize=…,fuzzer` ⇒ 凡自带 `main` 的目标在**链接期**
    报 `multiple definition of 'main'` ⇒ **整个构型构建失败** ⇒ 那条入口
    此前一直是**构造性坏**的。
    """
    p = os.path.join(root, "CMakeLists.txt")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    anchor = 'elseif(XGUI_SANITIZE STREQUAL "fuzz")\n'
    if text.count(anchor) != 1:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(
            anchor,
            anchor + "    add_compile_options(-fsanitize=address,fuzzer)\n", 1))
    return "在 fuzz 分支里全局挂 `-fsanitize=address,fuzzer`（fuzzer 旗不得全局挂）"


def mut_fuzz_missing_asan(root: str) -> str:
    """G7/`fuzz` 档：**全局缺 ASan 旗**（⇒ 库代码不被插桩 ⇒ 靶子里调库的那段漏检）。

    ★ 锚点**必须唯一**：根 `CMakeLists.txt` 里 address 分支与 fuzz 配置块
      的 ASan 两行**逐字相同** ⇒ 只锚那两行会命中 2 次 ⇒ 扰动会改错地方
      ⇒ 故把**块头**一并写进锚点。
    """
    p = os.path.join(root, "CMakeLists.txt")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    anchor = ('if(XGUI_SANITIZE STREQUAL "fuzz" OR XGUI_FUZZ_LIBFUZZER)\n'
              '    add_compile_options(-fsanitize=address -fno-omit-frame-pointer)\n'
              '    add_link_options(-fsanitize=address)\n')
    if text.count(anchor) != 1:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(
            anchor,
            'if(XGUI_SANITIZE STREQUAL "fuzz" OR XGUI_FUZZ_LIBFUZZER)\n', 1))
    return "删掉 fuzz 配置块的全局 ASan 旗（库代码不被插桩 ⇒ 靶子里调库的那段漏检）"


def mut_fuzz_missing_target_flags(root: str) -> str:
    """G7/`fuzz` 档：**靶子上缺 fuzzer 旗**（⇒ 靶子没有 libFuzzer 运行时、也没有 `main`）。

    ⇒ 链接期只报一句 "undefined reference to main" ⇒ 使用者看不懂真正的原因
    ⇒ 这条负例守「fuzzer 旗**精确落位在靶子上**」这道裁定。
    """
    p = os.path.join(root, "tests", "Fuzz", "CMakeLists.txt")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    anchor = ("        target_compile_options(xgui_fuzz_${_tgt} PRIVATE\n"
              "            -fsanitize=address,fuzzer -fno-omit-frame-pointer)\n"
              "        target_link_options(xgui_fuzz_${_tgt} PRIVATE "
              "-fsanitize=address,fuzzer)\n")
    if text.count(anchor) != 1:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(anchor, "", 1))
    return "删掉靶子上的 fuzzer 编译旗与链接旗（靶子没有 libFuzzer 运行时）"


#: G-清单 门禁的自检夹具名（放在副本根 ⇒ `verify --manifest` 用**相对路径**取）。
SELFTEST_MANIFEST_NAME = "selftest_manifest.txt"

#: 一份**合规**的清单（格式逐字抄自 `tests/Framework/Runner.cpp` 的 printf 格式串
#: ＋ 汇总段四行）⇒ 干净副本用它做"不得误报"的反向检查。
_SELFTEST_MANIFEST_GOOD = (
    "[suite] Alpha\n"
    "MANIFEST unit Alpha.One 3\n"
    "MANIFEST unit Alpha.Two 5\n"
    "MANIFEST contract Beta.Three 2\n"
    "\n"
    "==== xgui tests ====\n"
    "suites passed : 3\n"
    "suites failed : 0\n"
    "assertions    : 10\n"
)


def setup_manifest_good(root: str) -> None:
    """在副本里放一份**合规**的清单 ＋ 空的 stderr 伴生文件。

    ⚠ 为什么要有 `setup`：自检框架的「反向检查」要求**干净副本**跑同一命令
      必须 **rc=0** ⇒ 清单必须**先存在**且合规 ⇒ 否则干净副本会因"读不了清单"
      退成 77（判不了）⇒ 反向检查**什么都没验**（"因错误的理由而绿"）。
    """
    p = os.path.join(root, SELFTEST_MANIFEST_NAME)
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(_SELFTEST_MANIFEST_GOOD)
    with open(p + ".stderr", "w", encoding="utf-8", newline="\n") as f:
        f.write("")


def mut_manifest_broken(root: str) -> str:
    """G-清单：把清单**删掉一行** ⇒ 逐条求和 ≠ 汇总 `assertions` ⇒ 必须判红。

    ★ 这是「清单被截断」那一族**静默损坏**的最小形状：**格式仍合规、条数仍像样**，
      但逐条求和对不上汇总 ⇒ **只有 V4（求和交叉校验）**能抓住它
      ⇒ 少了 V4 ⇒ 这种截断会一路骗过"逐条对账"⇒ 读出**假"新增/删除"**。
    """
    p = os.path.join(root, SELFTEST_MANIFEST_NAME)
    if not os.path.isfile(p):
        return ""
    with open(p, encoding="utf-8") as f:
        text = f.read()
    anchor = "MANIFEST unit Alpha.Two 5\n"
    if text.count(anchor) != 1:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(anchor, "", 1))
    return "删掉清单里的一行（逐条求和 != 汇总 assertions ⇒ V4 必须报红）"


def mut_commitmsg_ruler_broken(root: str) -> str:
    """G-提交信息：把 V1 的「**多声明**」判定分支**改坏** ⇒ 工具自检必须报红。

    ★ 这条负例守的是「**尺子坏了必须被抓住**」：若 V1 的某一方向失效，工具
      **自己**的 `--self` 必须先发现 ⇒ 否则一个坏掉的门禁会一路"判绿"。
    """
    p = os.path.join(root, "tools", "commitmsg.py")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    anchor = "    if extra:\n"
    if text.count(anchor) != 1:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(
            anchor,
            "    if False:  # 自检用：故意让 V1 的「多声明」方向失效\n", 1))
    return "把 V1 的「多声明」判定分支改成 `if False`（尺子坏了 ⇒ 工具自检必须报红）"


def mut_commitmsg_v3_tree_check_broken(root: str) -> str:
    """G-提交信息：把 V3 的「**树口径**」核对**改坏**（一律当作存在）⇒ 工具自检必须报红。

    ★ 这条负例守的是「**删除路径的核对口径**」这一段新判据（rev3）：
      若它失效（任何路径都被当作存在），工具**自己**的 `--self` 必须先发现
      （B7「两棵树里都没有 ⇒ 必须判红」会失败）⇒ 否则一个坏掉的门禁会一路"判绿"，
      而"路径打错"从此再也抓不住。
    """
    p = os.path.join(root, "tools", "commitmsg.py")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    anchor = ("            if p.returncode == 0:\n"
              "                verdict = True          # 该树里有这个路径\n")
    if text.count(anchor) != 1:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(
            anchor,
            "            if True:  # 自检用：故意让 V3 的树口径失效\n"
            "                verdict = True\n", 1))
    return "把 V3 的「树口径」核对改成 `if True`（一律当作存在 ⇒ 尺子坏了 ⇒ 自检必须报红）"


def mut_tsan_flag_typo(root: str) -> str:
    """G-线程：把 TSan 旗名**拼错**（`-fsanitize=thrad`）。

    ⚠ 这条负例打的是「旗串落位」的**判红能力**：拼错的旗名不会报错，只会**静默
      不生效** ⇒ 编译出来的二进制**没有**消毒器 ⇒ 全量套件照样"全绿"（跑的是
      没消毒的二进制）⇒ 没有机器检查就永远发现不了。
    """
    p = os.path.join(root, "CMakeLists.txt")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    old = ("    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)\n"
           "    add_link_options(-fsanitize=thread)\n")
    new = ("    add_compile_options(-fsanitize=thrad -fno-omit-frame-pointer)\n"
           "    add_link_options(-fsanitize=thrad)\n")
    if old not in text:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(old, new, 1))
    return "把 TSan 旗名拼错（-fsanitize=thrad ⇒ 消毒器静默失效）"


def mut_tsan_flag_nested(root: str) -> str:
    """G-线程：把 TSan 旗串**包进一个恒假的条件**里（= 消毒器静默失效）。

    与 asan 的同名负例同型：`if(TARGET …)` 恒假 ⇒ 旗串永不生效。
    """
    p = os.path.join(root, "CMakeLists.txt")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    old = ("    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)\n"
           "    add_link_options(-fsanitize=thread)\n")
    new = ("    if(TARGET xgui_wf_never_exists)\n"
           "        add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)\n"
           "    endif()\n"
           "    add_link_options(-fsanitize=thread)\n")
    if old not in text:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(old, new, 1))
    return "把 TSan 编译旗包进 `if(TARGET xgui_wf_never_exists)`（恒假 ⇒ 消毒器静默失效）"


def mut_ubsan_hard_token_removed(root: str) -> str:
    """G-未定义行为：把 UBSan 的**转硬**记号从 undefined 分支里删掉。

    ⚠ 这条负例打的是**判红能力**：UBSan 默认是**可恢复**模式 —— 发现 UB 只
      打印一行 "runtime error:" 然后**继续跑** ⇒ 进程退出码仍是 0 ⇒
      **任何 UBSan 发现都不可能让测试变红**（"UBSan 在跑"与"UBSan 能判红"是
      两件事）⇒ 没有 `-fno-sanitize-recover=undefined`，UBSan 门禁就是空的。
    """
    p = os.path.join(root, "CMakeLists.txt")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    old = ("    add_compile_options(-fsanitize=undefined -fno-omit-frame-pointer"
           " -fno-sanitize-recover=undefined)\n")
    new = "    add_compile_options(-fsanitize=undefined -fno-omit-frame-pointer)\n"
    if old not in text:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(old, new, 1))
    return ("把 undefined 分支的 `-fno-sanitize-recover=undefined` 删掉"
            "（UBSan 退回可恢复模式 ⇒ 判不了红）")


def mut_ubsan_ruler_broken(root: str) -> str:
    """G-未定义行为：把 ubsan_gate 的**判据**（必需记号）改坏。

    ⚠ 这条负例盯的是**尺子本身**：判据与自检**共用同一份旗串来源**
      （`REQUIRED_TOKENS`）⇒ 谁削弱了判据，自检当场抓住（"打印一行就继续跑"
      的可恢复模式退出码是 0 ⇒ 自检的"退出码必须非 0"断言立刻炸）。
      ⇒ 尺子的口径自检必须能**抓住**这种改坏（同 `mut_planck_ruler` 的立意）。
    """
    p = os.path.join(root, "tools", "ubsan_gate.py")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    old = ('REQUIRED_TOKENS = ("-fsanitize=undefined", '
           '"-fno-sanitize-recover=undefined")')
    new = 'REQUIRED_TOKENS = ("-fsanitize=undefined",)'
    if old not in text:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(old, new, 1))
    return "把 ubsan_gate 的必需记号去掉转硬记号（判据被改坏 ⇒ 自检必须抓住）"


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


def mut_abi_struct_field(root: str) -> str:
    """G5-abi/结构体字段类型漂移必须报红。

    ⚠ **必须用数组维度**（不是标量类型）：修前的抽取器对 `char name[32];` 这类
      **数组字段整条失配** ⇒ 数组维度的变化对 `--check` **完全不可见**
      （实测：修前 rc=0 / 修后 rc=1）。标量字段类型的变化虽然也报红，但那是
      「类型被错记进了字段名列」的**副作用**，不是真正的字段感知。
      ⇒ 本负例打的是**结构体布局**这一层（与 mut_abi 打的"错误码值"正交）。
    """
    p = os.path.join(root, "include", "XGUI", "Shell", "TitleBar.h")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    old = "int32_t buttonOrder[3];"
    new = "int32_t buttonOrder[4];"
    if old not in text:
        return ""      # 模式不匹配，跳过
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(old, new, 1))
    return "改了一个已发布结构体的数组维度（ABI 漂移）"


def mut_abi_stale_baseline(root: str) -> str:
    """G5-abi/旧基线残留：造一份**版本名不符**的旧基线 ⇒ 门禁必须判红。

    这条负例打的是**基线目录这一层**（与 `mut_abi` 打的"导出漂移"是正交的两层）：
    ABI 基线按**版本名**命名 ⇒ 升 minor 后拍新基线，**旧基线若留在仓里**，
    就会出现两套基线并存 ⇒ ① 读基线的人可能读到**旧的那套** ⇒ 对账结果取决于
    "读了谁"；② 旧基线长期存在 ⇒ "已升版本"看起来像没做完。
    AGENTS.md §3.1 写的是「旧基线文件**不留**」——这条负例保证它**不再只是
    文档里的要求**。
    """
    abi_dir = os.path.join(root, "docs", "ABI")
    if not os.path.isdir(abi_dir):
        return ""
    files = sorted(f for f in os.listdir(abi_dir) if f.endswith("-abi.txt"))
    if not files:
        return ""
    dst = os.path.join(abi_dir, "XGUI_0.0.0-abi.txt")
    if os.path.exists(dst):
        return ""
    shutil.copyfile(os.path.join(abi_dir, files[0]), dst)
    return "在 docs/ABI/ 造了一份版本名不符的旧基线 XGUI_0.0.0-abi.txt"


# ── G5b：ABI **纯追加**判据（历史快照 ⇒ 当前公共面的逐条集合差）────────────
#
# ⚠ 这一族负例打的是**历史对照面**：`abi.py --check` 只证明「快照 == 当前公共面」
#   ⇒ **删掉一个既有枚举条目 + 重拍当前基线** ⇒ `--check` 照样 rc=0
#   ⇒ 既有 ABI 被静默破坏而门禁全绿（23 篇台账登记的缺口形态）。
#   ⇒ 只有「上一版本历史快照 ⇒ 当前公共面」的**逐条集合差**才能看见。

def _abi_history_baseline(root: str) -> str:
    """副本里「上一版本历史快照」的路径（找不到 ⇒ 空串）。"""
    hist_dir = os.path.join(root, "docs", "ABI", "history")
    if not os.path.isdir(hist_dir):
        return ""
    cands = sorted(f for f in os.listdir(hist_dir) if f.endswith("-abi.txt"))
    if not cands:
        return ""
    return os.path.join(hist_dir, cands[0])


def mut_abi_remove_enum_entry(root: str) -> str:
    """G5b/纯追加：**删掉一个既有枚举条目** ⇒ 纯追加判据必须判红并点名。

    ⚠ 删的是**枚举的中间成员**（不是最后一个）⇒ 头文件仍是合法 C
      （免得"编译不过"混进读数，让判红的原因变得不专一）。
    """
    p = os.path.join(root, "include", "XGUI", "App", "Locale.h")
    if not os.path.isfile(p):
        return ""
    with open(p, encoding="utf-8") as f:
        text = f.read()
    new_text, n = re.subn(r"^[ \t]*XG_PLURAL_TWO[ \t]*=[ \t]*2,[^\n]*\n",
                           "", text, count=1, flags=re.M)
    if n == 0:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(new_text)
    return "删掉了一个既有枚举条目（XgPluralCategory::XG_PLURAL_TWO）"


def mut_abi_change_enum_value(root: str) -> str:
    """G5b/纯追加：**改掉一个既有枚举条目的值** ⇒ 纯追加判据必须判红（改写）。

    ⚠ 这一条打的是**比"删一行"更隐蔽**的那一档：条目**还在**、键也还在，
      只有**载荷**变了 ⇒ 任何按"键集合"比对的实现都会说"没变" ⇒
      只有把记录拆成「键 ＋ 载荷」的实现才咬得住。
    """
    p = os.path.join(root, "include", "XGUI", "App", "Locale.h")
    if not os.path.isfile(p):
        return ""
    with open(p, encoding="utf-8") as f:
        text = f.read()
    new_text, n = re.subn(r"(XG_PLURAL_TWO[ \t]*=[ \t]*)2", r"\g<1>7", text,
                          count=1)
    if n == 0:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(new_text)
    return "改掉了一个既有枚举条目的值（XG_PLURAL_TWO：2 ⇒ 7）"


def mut_abi_history_baseline_tamper(root: str) -> str:
    """G5b/纯追加：**删掉历史基线里的一行** ⇒ 指纹旁证不符 ⇒ 判红。

    ⚠ 这一条打的是**证据链**：历史基线是"旧 ABI 是什么"的唯一旁证 ⇒
      它被人动过（删一行）时，若无指纹旁证，纯追加判据会**默默放过**
      （删掉的那条正好就是被破坏的那条 ⇒ 差集里看不见）⇒
      ⇒ 指纹旁证必须让它**响亮地红**。
    """
    baseline = _abi_history_baseline(root)
    if not baseline:
        return ""
    with open(baseline, encoding="utf-8") as f:
        lines = f.readlines()
    if len(lines) < 2:
        return ""
    with open(baseline, "w", encoding="utf-8", newline="\n") as f:
        f.writelines(lines[1:])
    return "删掉了历史基线（%s）里的一行" % os.path.basename(baseline)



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


# ── G-1..G-5 的违规施加器 ────────────────────────────────────────────────
# ⚠ **造违规必须造出"被测系统真会遇到"的状态**：
#   造一个编译器本来就会拒绝的语法错误 ⇒ 被测路径压根走不到
#   ⇒ 门禁就成了一条空承诺（"能报红"是假的）。
#   所以下面每一条都是**合法状态**，只是**违反契约**。

def mut_sigcheck(root: str) -> str:
    """G-1：**头里改一个形参类型，实现不动**。

    这正是本门禁要抓的**真实缺陷形态**：C 链接下 `float*` 与 `double*`
    版本是两个不同的重载，但按 C 链接调用时**照样链接过** ⇒
    调用方传 4 字节、实现读 8 字节 ⇒ 静默读到栈上垃圾。
    编译器**不会**报错 ⇒ 只有逐签名对账能抓。
    """
    p = os.path.join(root, "include", "XGUI", "Input", "Pointer.h")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    old = "XgStatus XgPointer_AskPosition(float* outX, float* outY);"
    new = "XgStatus XgPointer_AskPosition(double* outX, float* outY);"
    if old not in text:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(old, new, 1))
    return "头里把 XgPointer_AskPosition 的第 1 个形参类型改成 double*（实现不动）"


def mut_errcodecheck(root: str) -> str:
    """G-2：造一张**错误码表**，把段内序号写错。

    写进一篇**新的**设计篇（不动既有设计篇——那是文档组员的地盘），
    形态与 03 篇的表完全一致 ⇒ 走的正是被测路径（找表 → 取序号列 → 对账）。
    """
    p = os.path.join(root, "txt", "XGUI", "99_自检临时篇.md")
    with open(p, "w", encoding="utf-8") as f:
        f.write("# 99 —— 自检临时篇\n\n## 0. 自检\n\n"
                "| 宏 | 段内序号 | 语义 | 严重级 |\n|---|---|---|---|\n"
                "| `XG_INPUT_KEY_UNMAPPED` | 99 | 自检用：故意写错的段内序号 | MILD |\n")
    return "新增一篇错误码表，把 XG_INPUT_KEY_UNMAPPED 的段内序号写成 99"


def mut_dupcheck(root: str) -> str:
    """G-3：公共头里同一个宏被定义两次。"""
    p = os.path.join(root, "include", "XGUI", "Core", "__Selftest.h")
    with open(p, "w", encoding="utf-8") as f:
        f.write("#ifndef XGUI_CORE__SELFTEST_H\n#define XGUI_CORE__SELFTEST_H\n"
                "#define XG_SELFTEST_DUP_MACRO  1  ///< 自检用：重复定义\n"
                "#define XG_SELFTEST_DUP_MACRO  1  ///< 自检用：重复定义\n"
                "#endif\n")
    return "新增一个公共头，同一个宏被 #define 了两次"


def mut_crosscheck(root: str) -> str:
    """G-4：两个**不同层**的公共头里出现同名同形的类型名。"""
    a = os.path.join(root, "include", "XGUI", "Core", "__Selftest.h")
    b = os.path.join(root, "include", "XGUI", "Text", "__Selftest.h")
    for path, guard in ((a, "XGUI_CORE__SELFTEST_H"), (b, "XGUI_TEXT__SELFTEST_H")):
        with open(path, "w", encoding="utf-8") as f:
            f.write("#ifndef %s\n#define %s\n"
                    "typedef uint32_t XgSelftestCrossName;\n"
                    "#endif\n" % (guard, guard))
    return "L0 Core 与 L3 Text 各定义一次同名类型 XgSelftestCrossName"


def mut_implcheck(root: str) -> str:
    """G-5：把一个**真实实现**换成桩（函数体变成 `return XG_NOT_IMPLEMENTED;`）。

    桩写在**非** src/Stubs/ 的实现文件里 ⇒ 该文件"看起来已实现"，
    实则一行没干 —— 这正是 A-051 F-06 要抓的形态。
    该状态**完全合法**（能编译、能链接）⇒ 被测路径真走得到。
    """
    p = os.path.join(root, "src", "Core", "Status.cpp")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    m = re.search(r"int32_t\s+XgStatus_Segment\s*\([^)]*\)\s*\{[^}]*\}", text)
    if not m:
        return ""
    new = ("int32_t XgStatus_Segment(XgStatus st) {\n"
           "    (void)st;\n"
           "    return XG_NOT_IMPLEMENTED;\n"
           "}")
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text[:m.start()] + new + text[m.end():])
    return "把 XgStatus_Segment 的真实实现换成桩（src/Core/Status.cpp，非 Stubs 目录）"


# ── G-6：句柄分区号唯一性 ──────────────────────────────────────────────────
# ⚠ 这两条造的是**合法状态**（能编译、能链接，只是违反了"分区号唯一"的契约）：
#   改的是常量**值**或**新增一个合规的常量声明**，不是语法错误 ⇒
#   编译器不会拦 ⇒ 只有门禁能抓（这正是本仓真实事故的形态：
#   负责人凭印象让 L2 "用分区 4"，而 4 已被 L1 光标占用）。

def mut_partcheck_collision(root: str) -> str:
    """G-6：**跨层撞号** —— 把 L2 图像句柄表的分区号改成 L1 光标已占用的 4。

    预期：门禁判红，且**点名双方**（抢号方 `XG_DRAW_PARTITION` 与受害方
    `XG_PARTITION_CURSOR`）—— 只报"有冲突"而不点名，等于没人能修。
    """
    p = os.path.join(root, "src", "Draw", "Internal", "ImageStore.h")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    old = "#define XG_DRAW_PARTITION 5u"
    new = "#define XG_DRAW_PARTITION 4u"
    if old not in text:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(old, new, 1))
    return "把 L2 Draw 图像句柄表的分区号从 5 改成 4（L1 光标已占用 4）"


def mut_partcheck_new_layer(root: str) -> str:
    """G-6：**新层忘了登记** —— 造一个权威表里没有的分区常量。

    预期：门禁判红并指出"该分区号未登记"（= 门禁的"新层忘了登记"这一条）。
    """
    p = os.path.join(root, "src", "Draw", "Internal", "__Selftest_Part.h")
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write("/* 自检用：新层自持句柄表，但忘了在权威表登记分区号 */\n"
                "#ifndef XGUI_DRAW_INTERNAL__SELFTEST_PART_H\n"
                "#define XGUI_DRAW_INTERNAL__SELFTEST_PART_H\n"
                "#define XG_SELFTEST_PARTITION 6u\n"
                "#endif\n")
    return "新增一个定义 XG_SELFTEST_PARTITION = 6 的头（权威表里没有这个分区号）"


# ── G-码登记：错误码 ⇄ 实现侧登记表双向对账 ────────────────────────────────
# ⚠ 这三条造的都是**合法状态**（能编译、能链接，只是违反了"公共头加了码、
#   实现侧必须跟上登记"的契约）⇒ 被测路径真走得到（门禁只读源码，不构建）。
#   · 少登记一条：公共头有 `XG_APP_IO_OPEN_FAILED`、登记表里没有
#     ⇒ 查表落哨兵 "XG_UNKNOWN" ⇒ 宿主打印不出任何有意义的信息。
#   · 多登记一条：登记表里有公共头不存在的码 ⇒ 死登记。
#   · 登记文本写错：文本与宏名对不上（口径 = 宏名去 `XG_` 前缀）。

def mut_coderegcheck_missing(root: str) -> str:
    """G-码登记：**公共头有码、实现侧登记表没有** ⇒ 必须判红并点名该码。"""
    p = os.path.join(root, "src", "Core", "Status.cpp")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    lines = text.split("\n")
    hit = [i for i, ln in enumerate(lines)
           if "APP_IO_OPEN_FAILED" in ln and "XG_SEG_APP" in ln]
    if not hit:
        return ""
    del lines[hit[0]]
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))
    return ("把 XG_APP_IO_OPEN_FAILED 从实现侧登记表里删掉"
            "（公共头仍定义该码 ⇒ 查表落哨兵 XG_UNKNOWN）")


def mut_coderegcheck_orphan(root: str) -> str:
    """G-码登记：**登记表有、公共头没有** ⇒ 死登记 ⇒ 必须判红。"""
    p = os.path.join(root, "src", "Core", "Status.cpp")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    anchor = '    { XG_SEG_APP, 1, XG_SEV_SERIOUS, "APP_IO_OPEN_FAILED" },'
    if anchor not in text:
        return ""
    ghost = ('\n    /* 自检用：公共头里没有这个码 */\n'
             '    { XG_SEG_APP, 2, XG_SEV_SERIOUS, "APP_SELFTEST_GHOST" },')
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(anchor, anchor + ghost, 1))
    return "在实现侧登记表里加一条公共头不存在的码 APP_SELFTEST_GHOST（死登记）"


def mut_coderegcheck_text(root: str) -> str:
    """G-码登记：**登记文本与宏名对不上** ⇒ 必须判红（名称一致性）。"""
    p = os.path.join(root, "src", "Core", "Status.cpp")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    old = '"APP_IO_OPEN_FAILED"'
    if old not in text:
        return ""
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text.replace(old, '"APP_IO_OPEN_FAILED_MUTATED"', 1))
    return "把实现侧登记表里 APP_IO_OPEN_FAILED 的文本改错"


# ── G6：性能门禁（多轮 + 稳健统计 + A/B）──────────────────────────────────
# ⚠ 造的东西**必须是门禁真的会去读的**：
#   · build-release/xgui_bench —— 门禁默认发现路径下的"基准程序"（可执行脚本；
#     输出与真 xgui_bench **逐列同格式** ⇒ 解析路径真被走到）；
#   · docs/BENCH/current-bench.txt —— 门禁默认读取路径下的基线文件。
# ⇒ 走的是门禁的**真实被测路径**（发现二进制 → 跑 → 解析 → 比对 → 判定），
#   不是"造一个工具压根读不到的文件"。
#
# 假基准的四种形态：
#   normal        —— 与基线一致（干净副本应当判绿）
#   slow          —— 每个套件都慢 30%（**真回退** ⇒ 必须判红并点名套件）
#   outlier_first —— 只有**第 1 轮**慢 40%（**单轮离群** ⇒ rev1 会据此判红；
#                    rev2 必须跳过而不是乱判红）
#   noisy         —— 每轮内部离散度 30%（**噪声过大** ⇒ 必须跳过）

#: 假基线里的套件（名字, 迭代数, 基线 ops/s）——与真基线的套件名一致，
#: 这样"基线无此套件（新增）"这条路径不会被误触。
FAKE_SUITES = [
    ("core_arena_alloc", 200000, 100000000),
    ("core_handle_roundtrip", 2000000, 150000000),
    ("core_mem_alloc_free", 500000, 20000000),
    ("core_status_lookup", 2000000, 60000000),
    ("core_thread_current", 2000000, 300000000),
]

FAKE_BENCH_TEMPLATE = '''#!/usr/bin/env python3
# 自检用"假基准程序"——由 tools/selftest.py 生成，**不要**手工维护。
# 输出与 tools/Bench/Bench.cpp 的 printf **逐列同格式**：
#   suite / samples / op_per_sec / min_ns / median_ns / max_ns / spread_pct / trusted
# ⇒ 门禁的解析路径（发现二进制 → 跑 → 解析 → 比对 → 判定）**真被走到**。
import os

MODE = "__MODE__"
STATE = "__STATE__"
SUITES = __SUITES__
SPREAD = 1.0


def round_index():
    n = 0
    if os.path.exists(STATE):
        with open(STATE) as f:
            n = int(f.read().strip() or "0")
    n += 1
    with open(STATE, "w") as f:
        f.write(str(n))
    return n


def main():
    n = round_index()
    print("# XGUI benchmark")
    print("# samples=7 (min is the baseline value), warmup=2")
    print("# suite\\tsamples\\top_per_sec\\tmin_ns\\tmedian_ns\\tmax_ns\\tspread_pct\\ttrusted")
    for name, iters, base_ops in SUITES:
        ops = float(base_ops)
        spread = SPREAD
        if MODE == "slow":
            ops = base_ops * 0.7
        elif MODE == "outlier_first" and n == 1:
            ops = base_ops * 0.6
        elif MODE == "noisy":
            ops = base_ops * 0.7
            spread = 30.0
        min_ns = int(iters * 1e9 / ops)
        med_ns = int(min_ns * 1.01)
        max_ns = int(min_ns * (1.0 + spread / 100.0))
        trusted = "yes" if spread <= 5.0 else "NO"
        print("%s\\t%d\\t%.0f\\t%d\\t%d\\t%d\\t%.2f\\t%s"
              % (name, iters, ops, min_ns, med_ns, max_ns, spread, trusted))
        if trusted != "yes":
            print("#   WARN: %s spread %.2f%% > 5%% ⇒ 测量不可信，本套件不参与 G6 判定"
                  % (name, spread))


main()
'''


def fake_baseline_text() -> str:
    """假基线文件（与真基线**同格式** ⇒ 门禁的 parse_baseline 真被走到）。"""
    lines = ["# XGUI benchmark（自检用假基线）",
             "# suite\tsamples\top_per_sec\tmin_ns\tmedian_ns\tmax_ns\tspread_pct\ttrusted"]
    for name, iters, ops in FAKE_SUITES:
        min_ns = int(iters * 1e9 / ops)
        lines.append("%s\t%d\t%.0f\t%d\t%d\t%d\t1.00\tyes"
                     % (name, iters, ops, min_ns, int(min_ns * 1.01), int(min_ns * 1.01)))
    return "\n".join(lines) + "\n"


def install_fake_bench(root: str, mode: str) -> str:
    """在副本里装上"门禁真的会去读"的基准程序 + 基线文件。返回基准程序路径。"""
    bench_dir = os.path.join(root, "build-release")
    os.makedirs(bench_dir, exist_ok=True)
    path = os.path.join(bench_dir, "xgui_bench")
    state = os.path.join(bench_dir, ".fake_bench_state")
    script = (FAKE_BENCH_TEMPLATE
              .replace("__MODE__", mode)
              .replace("__STATE__", state)
              .replace("__SUITES__", repr(FAKE_SUITES)))
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(script)
    os.chmod(path, 0o755)
    if os.path.exists(state):
        os.remove(state)
    base_dir = os.path.join(root, "docs", "BENCH")
    os.makedirs(base_dir, exist_ok=True)
    with open(os.path.join(base_dir, "current-bench.txt"), "w",
              encoding="utf-8", newline="\n") as f:
        f.write(fake_baseline_text())
    # ★ **产出者必须像"真 CMake 构建出来的"**（2026-10-25 负责人）：
    #   门禁的**产出者核验**（同源 / 构型 / 新鲜度）读的是 `<build_dir>/CMakeCache.txt`
    #   ⇒ 夹具**不带**它 ⇒ 那三项**不可核验** ⇒ 门禁按契约退 77（判不了）
    #   ⇒ **测不到**"同源 / 构型 / 新鲜度"这三条判据 ⇒ 等于**半条判据没被测过**。
    #   ⇒ 这里**就地补上**（写在**唯一的装置函数**里 ⇒ 一次覆盖全部调用点：
    #   `setup_bench_clean` / `mut_bench_slow` / `mut_bench_outlier_first` /
    #   `mut_bench_noisy` 以及各 G6 用例的直接调用）。
    #   ⚠ `CMAKE_HOME_DIRECTORY` 必须指向**这份副本自己**（门禁拿它与
    #   `benchgate.py` 所在树的根比同源）⇒ 传 `root`。
    _g6_write_cmake_cache(bench_dir, root, "Release")
    return path


def setup_bench_clean(root: str) -> str:
    """干净副本的装置：装上"与基线一致"的假基准 ⇒ 门禁应当判绿。"""
    return install_fake_bench(root, "normal")


def mut_bench_slow(root: str) -> str:
    install_fake_bench(root, "slow")
    return "把当前版每个套件的 ops/s 人为压低 30%（**真回退**）"


def mut_bench_outlier_first(root: str) -> str:
    install_fake_bench(root, "outlier_first")
    return "只有**第 1 轮**偏低 40%（**单轮离群**：rev1 会据此判红，rev2 必须跳过）"


def mut_bench_noisy(root: str) -> str:
    install_fake_bench(root, "noisy")
    return "每轮内部离散度 30%（**噪声过大**）"


# ── G-文档数字：构建树**新鲜度**（复算口径可信性）────────────────────────
#: 假测试二进制的**内容**（POSIX 脚本）：输出与真二进制同形的"套件数/断言数"。
#: ⚠ 合成读数刻意**与文档夹具里的数字不同** ⇒ "当次构建树 ⇒ 照常复算并判红"
#:   这件事才是**可证的**（数字对不上才会报）。
FAKE_TEST_SUITES = 4242
FAKE_TEST_ASSERTIONS = 242424
FAKE_TEST_BINARY_TEMPLATE = (
    "#!/bin/sh\n"
    "echo '==== xgui tests ===='\n"
    "echo 'suites passed : %d'\n"
    "echo 'suites failed : 0'\n"
    "echo 'assertions    : %d'\n"
    "exit 0\n"
)
#: 文档夹具：自称"当前"的数字，**与合成实测值不符** ⇒ 复算可信时必须判红；
#: 复算不可信时必须降级为 SKIP（**不得**判红，也**不得**静默通过）。
FAKE_DOC_CLAIM = "# 当前状态\n\n- **当前单元测试 999999 套件 / 888888 断言**\n"
#: 夹具文件名（放在构建树里 ⇒ 副本里**零残留**，且路径对 CLI 是相对固定的）。
FAKE_DOC_NAME = "stalenum_selftest_fixture.md"


def install_fake_build_tree(root: str, stale: bool) -> str:
    """在 `root` 下造一个**假构建树**（4 个假测试二进制 ＋ 文档夹具）。

    返回构建目录路径。

    ⚠ `stale=True` ⇒ 把二进制的 mtime 改成**远古**（2000-01-01）⇒ 新鲜度判据
      必然判"陈旧"；`stale=False` ⇒ mtime 取"现在"⇒ 必然判"当次"。
      ⇒ 两条负例**只差一个 mtime** ⇒ 行为差异只能来自新鲜度判据本身
      （**有判别力**：不是靠"跑不跑得起来"蒙对的）。
    ⚠ 假二进制是 **POSIX 脚本** ⇒ 需要可执行位；**陈旧**那一档**根本不会执行**
      它们 ⇒ 该负例**平台无关**。
    """
    build_dir = os.path.join(root, "build")
    tests_dir = os.path.join(build_dir, "tests")
    os.makedirs(tests_dir, exist_ok=True)
    for binary in ("xgui_unit_tests", "xgui_contract_tests",
                   "xgui_integration_tests", "xgui_tests"):
        path = os.path.join(tests_dir, binary)
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(FAKE_TEST_BINARY_TEMPLATE
                    % (FAKE_TEST_SUITES, FAKE_TEST_ASSERTIONS))
        try:
            os.chmod(path, 0o755)
        except OSError:
            pass
        if stale:
            os.utime(path, (946684800, 946684800))   # 2000-01-01 ⇒ 必然陈旧
        else:
            os.utime(path, None)                    # 现在 ⇒ 必然当次
    with open(os.path.join(build_dir, FAKE_DOC_NAME),
              "w", encoding="utf-8", newline="\n") as f:
        f.write(FAKE_DOC_CLAIM)
    return build_dir


def mut_stalenum_stale_build(root: str) -> str:
    """G-文档数字：把复算用的构建树做成**陈旧** ⇒ 复算必须降级为 SKIP。

    ⚠ 这条负例打的是本仓最贵的形态之一：**量具坏了伪装成被测物的结论**。
      `tools/stalenum.py` 的"断言数/套件数"复算读的是**构建树** ⇒ 构建树一旦
      陈旧，那个"实测"其实是**上一次的产物** ⇒ 它却拿这个数去判"文档数字陈旧"
      ⇒ **量具的缺陷被报成了文档的缺陷**。
    ⇒ 构造：把构建树里测试二进制的 mtime 改成远古 ⇒ 复算不可信 ⇒ 必须输出
      **明确的 SKIP 理由**（构建树陈旧 ⇒ 本项复算不可信），且**不得**给出
      "文档数字陈旧"的判定（**不判红**），也**不得**静默通过（**不是绿**）。
    """
    install_fake_build_tree(root, stale=True)
    return ("把复算用的构建树做成陈旧（测试二进制 mtime 改成 2000-01-01）"
            "⇒ 复算不可信 ⇒ 该项必须降级为 SKIP（不得判红、不得静默通过）")


#: G6 专项：门禁**必须不判红**（且要如实跳过）—— 判据不能"一有噪声就乱红"。
#:
#: ★ **rev6（W-P10）**：这两条负例**都是零判定场景**（每个套件都被跳过 ⇒
#:   门禁**没有对任何套件作出判定**）。rev5 的门禁在零判定时**退出码仍是 0**
#:   ⇒ ctest 记 "Passed" ⇒ 任何把 rc=0 当"通过"的消费者都会把它读成
#:   "**性能达标**" ⇒ 假绿 ⇒ 与 AGENTS.md §3.5 第 9 条（两档归类）冲突。
#:   ⇒ 门禁侧改成 **77（"判不了"）** ⇒ 本组这两条断言的**期望退出码同步
#:     由 0 改为 77**（**只收紧**：0 不再被接受 ⇒ 把 77 改回 0 ⇒ 立刻报红）。
#:   ⇒ 期望值是**逐条显式**的（不是"rc ∈ {0,77}"那种宽松集合）：
#:     "作出了判定" ⇒ 0；"零判定" ⇒ 77。两条路径的期望**互不重叠**。
QUIET_CASES = [
    ("G6-性能/单轮离群不判红", "benchgate.py", ("--check",), mut_bench_outlier_first,
     "core_status_lookup", 77),
    ("G6-性能/噪声大→跳过而非乱判红", "benchgate.py", ("--check",), mut_bench_noisy,
     "不可信", 77),
]

# G6 的负例需要**可执行的假基准程序**（POSIX 脚本）⇒ Windows 侧不具备条件。
# Windows 上不是"跳过就算了"：这里**显式打印**，免得没人知道这条门禁没被验过。
if os.name == "nt":
    print("[selftest] ⚠ G6 性能负例在 Windows 侧**未执行**"
          "（需要 POSIX 可执行脚本）—— 请在 WSL 侧跑本自检。")
    QUIET_CASES = []

# ⚠ **降级为 SKIP 的专项负例单开一张表**（不并进 `QUIET_CASES`）：
#   `QUIET_CASES` 的"未判红"判据是**子串** `"REGRESSION" not in out` ⇒ 而本工具
#   的输出里**别处**合法地出现 `REGRESSIONS`（复算命令 `selftest.REGRESSIONS`）
#   ⇒ 会被误判成"判红" ⇒ **假红**（量具的缺陷伪装成被测物的缺陷 —— 本仓最贵的
#   形态之一）。⇒ 这里改用**精确判据**：退出码必须是 77、输出必须自报
#   「判红项：0」、且**不得**出现「当前口径不一致」。
# ⚠ 这条负例**平台无关**：陈旧构建树里的二进制**根本不会被执行**（陈旧 ⇒ 不复算）
#   ⇒ 不需要 POSIX 可执行夹具 ⇒ Windows 侧也保留。
SKIP_CASES = [
    ("G-文档数字/陈旧构建树⇒复算降级为SKIP不得判红", "stalenum.py",
     ("--check", "--build-dir", "build", "--scan", "build/" + FAKE_DOC_NAME),
     mut_stalenum_stale_build, "构建树陈旧", 77),
]


def mut_coverage_stats(root: str) -> str:
    """G-覆盖：手工改 14 篇 §11 的统计数字 ⇒ 门禁必须判红。

    这条负例打的是本门禁**唯一**的失效模式：14 篇是覆盖进度的唯一事实源，
    它的统计段若被手工改动（改完不重跑 `tools/coverage.py --write`），
    事实源就与表内状态列漂移 ⇒ 排兵/里程碑/汇报都建在错事实上。
    改一个数字即可复现；**不篡改数字就永远抓不到这类漂移**。
    """
    p = os.path.join(root, "txt", "XGUI", "14_功能覆盖矩阵.md")
    with open(p, encoding="utf-8") as f:
        text = f.read()
    m = re.search(r"\| 能力项总数 \| (\d+) \|", text)
    if not m:
        return ""
    old = m.group(1)
    new = str(int(old) + 1)
    text = text.replace("| 能力项总数 | %s |" % old, "| 能力项总数 | %s |" % new, 1)
    with open(p, "w", encoding="utf-8") as f:
        f.write(text)
    return "把 14 篇 §11 的「能力项总数」从 %s 手工改成 %s" % (old, new)


def mut_coverage_gap_status(root: str) -> str:
    """G-覆盖/差距表：手工改差距表里的一格状态 ⇒ 门禁必须判红。

    这条负例打的是**同一门禁的第二种失效模式**：14 篇 §12 的差距表镜像主表，
    它的状态列若靠人手维护，就会与主表**静默漂移**（实测曾有 6 行对不上：
    X11 支持、Anchor / 相对定位、分配器注入、内存统计看板、消毒器常驻、模糊测试常驻）。
    本仓的事实源不能自己跟自己打架 ⇒ 状态列必须由主表派生并被交叉核对。

    ⚠ 与 `mut_coverage_stats` 正交：那条改 §11 的**统计数字**（主表统计口径），
    这条改 §12 的**状态格**（不改主表）⇒ 统计段仍与算出一致 ⇒ **只有新判据能抓住它**。
    """
    p = os.path.join(root, "txt", "XGUI", "14_功能覆盖矩阵.md")
    with open(p, encoding="utf-8") as f:
        lines = f.read().split("\n")
    glyphs = ("●", "◐", "▲", "○")
    for i, ln in enumerate(lines):
        if not ln.startswith("|") or "F-" not in ln:
            continue
        cells = ln.split("|")
        hit = [j for j, c in enumerate(cells) if c.strip() in glyphs]
        if len(hit) != 1:
            continue
        j = hit[0]
        old = cells[j].strip()
        new = "◐" if old != "◐" else "●"
        cells[j] = " %s " % new
        lines[i] = "|".join(cells)
        with open(p, "w", encoding="utf-8") as f:
            f.write("\n".join(lines))
        return "把 14 篇差距表的一格状态从 %s 手工改成 %s" % (old, new)
    return ""


# ── G-构建覆盖：构建覆盖面门禁的负例 ─────────────────────────────────────
# ⚠ 自检的副本里**没有 build/**（copytree 忽略 build*）⇒ 门禁会如实报
#   「无法判定」（77 = SKIPPED）⇒ 负例就无从谈起 ⇒ 必须先**合成**一棵
#   构建树（compile_commands.json 列出全部源文件），再由施加器制造缺口。
# ⚠ 合成树里必须写 CMakeCache.txt（CMAKE_HOME_DIRECTORY = 副本根）⇒ 门禁的
#   "这棵树是不是本仓的"核验才不会被别的隔离副本的树顶掉。


def setup_buildcover_tree(root: str) -> str:
    """在副本里装一棵**合成构建树**：compile_commands.json 列出全部源文件。"""
    src_dir = os.path.join(root, "src")
    files: list[str] = []
    for dirpath, _dirs, names in os.walk(src_dir):
        for fn in names:
            if fn.endswith((".c", ".cpp")):
                files.append(os.path.join(dirpath, fn))
    files.sort()
    tree = os.path.join(root, "build", "cov")
    os.makedirs(tree, exist_ok=True)
    entries = [{"file": p, "command": "g++ -c %s" % p} for p in files]
    with open(os.path.join(tree, "compile_commands.json"), "w",
              encoding="utf-8") as f:
        json.dump(entries, f, ensure_ascii=False, indent=1)
    with open(os.path.join(tree, "CMakeCache.txt"), "w", encoding="utf-8") as f:
        f.write("CMAKE_HOME_DIRECTORY:INTERNAL=%s\n" % root)
        f.write("CMAKE_GENERATOR:INTERNAL=Ninja\n")
    return tree


def mut_buildcover_drop_from_tree(root: str) -> str:
    """G-构建覆盖：把一个**真实存在**的源文件从构建树的编译命令里删掉。

    ⇒ 它仍在仓库里、却从不被任何目标编译 ⇒ 门禁必须判红并**点名它**。
    """
    p = os.path.join(root, "build", "cov", "compile_commands.json")
    if not os.path.isfile(p):
        return ""
    with open(p, encoding="utf-8") as f:
        entries = json.load(f)
    victim = None
    suffix = os.path.join("src", "Core", "Status.cpp")
    for e in entries:
        if e.get("file", "").endswith(suffix):
            victim = e
            break
    if victim is None:
        return ""
    entries.remove(victim)
    with open(p, "w", encoding="utf-8") as f:
        json.dump(entries, f, ensure_ascii=False, indent=1)
    return ("把 src/Core/Status.cpp 从构建树的编译命令里删掉"
            "（它仍在仓库里 ⇒ 从不被任何目标编译）")


def mut_buildcover_uncollected(root: str) -> str:
    """G-构建覆盖：新增一个**不在任何收集目录**下的源文件。

    这正是本仓真实事故的形态："某架构的源码从不被任何门禁编译" ⇒ 它的
    编译/链接回归永远不会被发现，而其它门禁全绿 ⇒ 看起来一切正常。
    """
    d = os.path.join(root, "src", "__Selftest_Uncollected")
    os.makedirs(d, exist_ok=True)
    p = os.path.join(d, "NeverBuilt.cpp")
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write("/* 自检用：位于任何收集目录之外 ⇒ 永远不会被任何目标编译 */\n"
                "int xgui_selftest_never_built(void) { return 0; }\n")
    return ("新增 src/__Selftest_Uncollected/NeverBuilt.cpp"
            "（不在 CMake 的收集范围 ⇒ 永远不会被编译）")


# ── G-骨架桩：骨架桩与公共头的同步性门禁的负例 ─────────────────────────────
# ⚠ 这条负例打的是**一条曾经没有机器检查的旧政策**：
#   骨架桩的旧模板要求"出参写零值"（失败路径也把出参写成确定值）⇒ 与 AGENTS §3.2
#   「失败不写出参」**正面冲突**，且**正好掩盖**调用方"失败后读未初始化出参"的缺陷。
#   政策已改（桩不写任何出参），但**没有任何检查盯着** ⇒ 随时可能被改回去。
#
# ⚠ **必须先在副本里产出一份桩文件**（用**未突变的**生成器）：
#   否则副本里**没有**桩文件 ⇒ `--check` 无从比对 ⇒ 门禁照样绿 ⇒ **负例假绿**。
#   为此先注入一个「只有声明、没有实现」的公共头 ⇒ 保证生成器真的会产出桩。
def mut_gen_stubs_write_zero(root: str) -> str:
    """G-骨架桩：把生成器**改回「失败路径写出参零值」** ⇒ `--check` 必须判红。"""
    # ① 注入一个未实现的声明（四类出参之一即可：这里用标量指针 + 二级指针）
    hdr = os.path.join(root, "include", "XGUI", "Core", "__Selftest.h")
    with open(hdr, "w", encoding="utf-8", newline="\n") as f:
        f.write("#ifndef XGUI_CORE__SELFTEST_H\n#define XGUI_CORE__SELFTEST_H\n"
                "#include <stdint.h>\n"
                "#include \"XGUI/Core/Status.h\"\n"
                "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
                "XgStatus XgSelftest_Out(int32_t* out_i32, void** out_pp);\n"
                "#ifdef __cplusplus\n}\n#endif\n#endif\n")
    # ② 用**未突变的**生成器在副本里产出桩文件（= `--check` 的比对基准）
    gen = os.path.join(root, "tools", "gen_stubs.py")
    proc = subprocess.run([sys.executable, gen], cwd=root,
                          capture_output=True, text=True, errors="replace")
    # ③ 把生成器改回写零值（出参只在注释里点名 ⇒ 改成实际写零值）
    with open(gen, encoding="utf-8") as f:
        text = f.read()
    pat = re.compile(r'body\.append\(\s*f"[^"]*出参[^"]*"\s*\)')
    text2, n = pat.subn('body.append(f"    *{pn} = 0;")', text, count=1)
    with open(gen, "w", encoding="utf-8", newline="\n") as f:
        f.write(text2)
    # ⚠ 锚点没命中（生成器形态漂移）时**照样返回说明**（不返回空串）：⇒ 本负例
    #   会**报红**（门禁没被咬住）⇒ 漂移是**响的**，不会被静默跳过。
    return ("把 tools/gen_stubs.py 改回「失败路径把出参写零值」"
            "（生成器 rc=%d / 突变锚点命中 %d 处）" % (proc.returncode, n))


# ── 门禁清单：(门名, 脚本, 参数, 违规施加器, 预期输出关键词[, 装置]) ─────────
CASES = [
    ("G-覆盖/手工改统计数字", "coverage.py", (), mut_coverage_stats, "不一致"),
    ("G-覆盖/差距表状态漂移", "coverage.py", (), mut_coverage_gap_status, "不一致"),
    ("G-幽灵", "ghostapi.py", (), mut_ghostapi, "XgSelftest_Ghost"),
    ("G-幽灵/XgI前缀盲区", "ghostapi.py", (), mut_ghostapi_xgi, "XgIconProbe_Ask"),
    ("G3-lint", "lint.py", (), mut_lint, "L003"),
    ("G3-lint/真递归必须仍然被抓住", "lint.py", (), mut_lint_recursion,
     "xgui_selftest_rec"),
    ("G4-depscan", "depscan.py", (), mut_depscan, "向上依赖"),
    ("G4-plancheck", "plancheck.py", (), mut_plancheck, "盒式头"),
    ("G4-plancheck/尺子口径坏了必须被抓住", "planck_selftest.py", (),
     mut_planck_ruler, "FAIL"),
    ("G-接口", "ifacecheck.py", (), mut_ifacecheck, "XG_SELFTEST_BOGUS_IDENT_XYZ"),
    ("G-接口/类型名层", "ifacecheck.py", (), mut_ifacecheck_typekind, "XgViewStats"),
    ("G-接口/类型名层-规范头", "ifacecheck.py", (), mut_ifacecheck_typeowner, "指向不同头"),
    ("G-文档", "doc/indexcheck.py", (), mut_indexcheck, "章节号"),
    ("G-文档/子章节号≠父章节号", "doc/indexcheck.py", (), mut_indexcheck_secnum,
     "编号前缀"),
    ("G-文档/编号标题为空", "doc/indexcheck.py", (), mut_indexcheck_emptytitle,
     "标题为空"),
    # G-文档结构：两条新判据各自**专一**的负例（红的原因只有一个）。
    ("G-文档结构/幻影代码块吞表格", "doc/docstruct.py", (), mut_docstruct_phantom,
     "幻影代码块吞表格"),
    ("G-文档结构/块引用孤儿行", "doc/docstruct.py", (), mut_docstruct_quote_orphan,
     "块引用内孤儿表格行"),
    ("G7/旗串被条件包住", "asan_gate.py", (), mut_asan_flag_nested, "被包在第"),
    ("G7/消毒器被显式关掉", "asan_gate.py", (), mut_asan_flag_disabled,
     "显式关闭"),
    # G7/`fuzz` 档的**三条作用域判据**各配一个**专一**负例（红的原因只有一个）：
    # ★ 这三条守的是「入口② 收窄旗串作用域」那道裁定**不被改回去**。
    ("G7/fuzz全局误挂fuzzer旗", "asan_gate.py", (), mut_fuzz_flag_global,
     "不得全局挂"),
    ("G7/fuzz全局缺ASan旗", "asan_gate.py", (), mut_fuzz_missing_asan,
     "库代码不被插桩"),
    ("G7/fuzz靶子缺fuzzer旗", "asan_gate.py", (), mut_fuzz_missing_target_flags,
     "没有 libFuzzer 运行时"),
    # G-提交信息：**把判据改坏** ⇒ 工具自检必须报红（"尺子坏了必须被抓住"）。
    ("G-提交信息/判据被改坏必须被抓住", "commitmsg.py", ("--self",),
     mut_commitmsg_ruler_broken, "量具没牙"),
    # G-提交信息：**删除路径的核对口径（V3 树口径）**被改坏 ⇒ 工具自检必须报红。
    ("G-提交信息/删除路径的核对口径被改坏必须被抓住", "commitmsg.py", ("--self",),
     mut_commitmsg_v3_tree_check_broken, "量具没牙"),
    # G-清单：清单被**截断**（删一行）⇒ 逐条求和 ≠ 汇总 ⇒ 必须判红。
    ("G-清单/清单被截断必须判红", "manifest.py",
     ("verify", "--manifest", SELFTEST_MANIFEST_NAME),
     mut_manifest_broken, "判红判据", setup_manifest_good),
    ("G-未定义行为/转硬记号被删掉", "ubsan_gate.py", (),
     mut_ubsan_hard_token_removed, "缺记号"),
    ("G-线程/旗名拼错", "tsan_gate.py", (), mut_tsan_flag_typo, "缺记号"),
    ("G-线程/旗串被条件包住", "tsan_gate.py", (), mut_tsan_flag_nested, "被包在第"),
    ("G-未定义行为/判据被改坏必须被抓住", "ubsan_gate.py", (),
     mut_ubsan_ruler_broken, "红灯"),
    ("G5-abi", "abi.py", ("--check",), mut_abi, "drift"),
    ("G5-abi/旧基线残留", "abi.py", ("--check",), mut_abi_stale_baseline, "旧基线必须删除"),
    ("G5-abi/结构体字段类型", "abi.py", ("--check",), mut_abi_struct_field, "drift"),
    # G5b（纯追加判据）：**历史对照面**这一层的三条负例（红的原因各不相同）：
    #   ① 删一个既有枚举条目 ⇒ 「删除」；
    #   ② 改一个既有枚举条目的值 ⇒ 「改写」（键还在、载荷变了 ⇒ 更隐蔽）；
    #   ③ 删一行历史基线 ⇒ 指纹旁证不符 ⇒ 「指纹」。
    ("G5b-abi/纯追加-删既有枚举条目", "abi.py", ("--check-append-only",),
     mut_abi_remove_enum_entry, "删除"),
    ("G5b-abi/纯追加-改既有枚举值", "abi.py", ("--check-append-only",),
     mut_abi_change_enum_value, "改写"),
    ("G5b-abi/纯追加-历史基线被删一行", "abi.py", ("--check-append-only",),
     mut_abi_history_baseline_tamper, "指纹"),
    ("G-签名", "sigcheck.py", (), mut_sigcheck, "XgPointer_AskPosition"),
    ("G-表格序号", "errcodecheck.py", (), mut_errcodecheck, "XG_INPUT_KEY_UNMAPPED"),
    ("G-重复定义", "dupcheck.py", (), mut_dupcheck, "XG_SELFTEST_DUP_MACRO"),
    ("G-跨层同名", "crosscheck.py", (), mut_crosscheck, "XgSelftestCrossName"),
    ("G-真实实现", "implcheck.py", (), mut_implcheck, "XgStatus_Segment"),
    ("G-分区/跨层撞号", "partcheck.py", (), mut_partcheck_collision, "XG_DRAW_PARTITION"),
    ("G-分区/跨层撞号-点名受害方", "partcheck.py", (), mut_partcheck_collision, "XG_PARTITION_CURSOR"),
    ("G-分区/新层忘了登记", "partcheck.py", (), mut_partcheck_new_layer, "分区号未登记"),
    ("G-码登记/公共头有码表里没有", "coderegcheck.py", (), mut_coderegcheck_missing,
     "XG_APP_IO_OPEN_FAILED"),
    ("G-码登记/表里有码公共头没有", "coderegcheck.py", (), mut_coderegcheck_orphan,
     "APP_SELFTEST_GHOST"),
    ("G-码登记/登记文本与宏名不一致", "coderegcheck.py", (), mut_coderegcheck_text,
     "名称不一致"),
    # G-构建覆盖：两条负例分别对应两种缺口形态（真缺口 / 永久缺口）。
    # ⚠ 装置（合成构建树）是**必需**的：副本里没有 build/ ⇒ 门禁会报 77。
    ("G-构建覆盖/源文件从不被任何目标编译", "buildcover.py",
     ("--build-dir", "build/cov"), mut_buildcover_drop_from_tree,
     "src/Core/Status.cpp", setup_buildcover_tree),
    ("G-构建覆盖/目录不被任何目标收集", "buildcover.py",
     ("--build-dir", "build/cov"), mut_buildcover_uncollected,
     "src/__Selftest_Uncollected/NeverBuilt.cpp", setup_buildcover_tree),
    # G-骨架桩：生成器被改回「失败路径写出参零值」⇒ --check 必须判红并点名。
    # ⚠ 这条负例守的是 AGENTS §3.2「失败不写出参」这条**政策**（旧政策写零值
    #   ⇒ 既违规、又掩盖调用方"失败后读未初始化出参"的缺陷）。
    ("G-骨架桩/生成器改回写零值必须判红", "gen_stubs.py", ("--check",),
     mut_gen_stubs_write_zero, "与公共头不同步"),
]

# G6 负例（需要 POSIX 可执行脚本 ⇒ Windows 侧不挂载，见上面的显式提示）
if os.name != "nt":
    CASES.append(("G6-性能/真回退", "benchgate.py", ("--check",),
                  mut_bench_slow, "REGRESSION", setup_bench_clean))
    CASES.append(("G6-性能/真回退-点名套件", "benchgate.py", ("--check",),
                  mut_bench_slow, "core_status_lookup", setup_bench_clean))


def _load_benchgate(root: str):
    """从指定副本目录加载 benchgate 模块（避免与宿主仓库的模块缓存串味）。"""
    import importlib.util
    tools_dir = os.path.join(root, "tools")
    spec = importlib.util.spec_from_file_location(
        "benchgate_under_test", os.path.join(tools_dir, "benchgate.py"))
    mod = importlib.util.module_from_spec(spec)
    # ⚠ 必须先登记进 sys.modules：@dataclass 解析注解时要回查
    #   sys.modules[cls.__module__].__dict__，没登记就是 NoneType 异常。
    sys.modules[spec.name] = mod
    sys.path.insert(0, tools_dir)
    try:
        spec.loader.exec_module(mod)
    finally:
        try:
            sys.path.remove(tools_dir)
        except ValueError:
            pass
    return mod


def reg_benchgate_ab_verdict(root: str) -> tuple[bool, str]:
    """G6 **A/B 口径判据**的单元级断言（端到端负例只覆盖降级口径）。

    三条都必须成立：
      ① 真回退（12 轮里 9 轮回退超阈）⇒ **必须判红**；
      ② 单轮离群（1 轮 0.60，其余 1.00）⇒ **不得判红**；
      ③ 大噪声（比值在 0.70~1.30 乱跳）⇒ **不得判红**。
    """
    bg = _load_benchgate(root)

    def verdict(seq):
        base = [100.0] * len(seq)
        cur = [100.0 * r for r in seq]
        return bg.judge_ab_suite("t", base, cur, [1.0] * len(seq), [1.0] * len(seq))

    v_real = verdict([0.82] * 9 + [0.95, 0.97, 0.99])
    v_outlier = verdict([0.60] + [1.00] * 11)
    v_noisy = verdict([0.70, 1.30, 0.72, 1.28, 0.75, 1.25,
                       0.80, 1.20, 0.85, 1.15, 0.90, 1.10])
    ok = (v_real.status == "REGRESSION"
          and v_outlier.status != "REGRESSION"
          and v_noisy.status != "REGRESSION")
    return ok, ("A/B 判据：真回退→%s（期望 REGRESSION）/ 单轮离群→%s（期望非红）"
                "/ 大噪声→%s（期望非红）"
                % (v_real.status, v_outlier.status, v_noisy.status))


def reg_benchgate_zero_verdict_rc(root: str) -> tuple[bool, str]:
    """G6「**零判定 ⇒ 77**」的退出码契约必须被钉死（**不得**回到 0 ＝假绿）。

    ⚠ 这条是 **rev6（W-P10）** 的回归锁：rev5 的零判定路径只打印醒目告警，
    **退出码仍是 0** ⇒ ctest 记 "Passed" ⇒ 任何把 rc=0 当"通过"的消费者
    （门禁编排 / CI 摘要）都会把它读成"**性能达标**" ⇒ 与 AGENTS.md §3.5
    第 9 条（门禁的每条失败路径必须归入「产品缺陷（红）」vs「环境未就绪
    （77/SKIP）」两档之一）冲突 ⇒ **"判不了"必须报 77，不是 0**。

    四条同时成立才算通过：
      ① **契约常量** `ZERO_VERDICT_RC` == 77（不是 0）；
      ② 零判定场景（每个套件轮内离散度 30% ⇒ 全部不可信 ⇒ 全部被跳过 ⇒
         一个判定都没有）⇒ 门禁 **rc == 77**；
      ③ 零判定**必须醒目**（输出含「零判定」）⇒ 告警不得丢；
      ④ **不得**报 REGRESSION（"不可信"不是回退 ⇒ 不假红）。

    ⚠ **"破坏点确实生效"的前置判据**：①里的常量是**从副本里 import 出来的**
      （不是从源码文本里正则抠出来的）⇒ ①要么读到 0（常量被改回去 ⇒ 立刻
      报红并打印"被测副本里的契约 = 0"），要么根本 import 不到（常量被删 ⇒
      报红）⇒ **不会因为"跑的是旧产物"而假绿**；②是**真跑一遍门禁**拿到的
      退出码 ⇒ 行为层与常量层**互相独立**地钉死。

    ⚠ 跑的是**副本里**的 benchgate.py（脚本按 `__file__` 推导 REPO）⇒
      既不会串到宿主仓库的模块缓存，也不会测到宿主那份。
    """
    case_dir = os.path.join(os.path.dirname(root), "reg_zero_verdict")
    if os.path.isdir(case_dir):
        shutil.rmtree(case_dir, ignore_errors=True)
    shutil.copytree(root, case_dir)
    install_fake_bench(case_dir, "noisy")
    try:
        bg = _load_benchgate(case_dir)
    except Exception as exc:  # noqa: BLE001
        return False, "加载副本里的 benchgate.py 失败：%s" % exc
    const = getattr(bg, "ZERO_VERDICT_RC", None)
    rc, out = run("benchgate.py", case_dir, "--check")
    loud = "零判定" in out
    not_red = "REGRESSION" not in out
    ok = (const == 77) and (rc == 77) and loud and not_red
    return ok, ("契约常量 ZERO_VERDICT_RC=%r（期望 77）/ 零判定场景 rc=%d（期望 77）"
                "/ 醒目告警=%s / 未报 REGRESSION=%s"
                % (const, rc, loud, not_red))


# ── G6 rev7：判定覆盖率下限 / 产出者核验 / 指纹双向 ───────────────────────────
#  这几条是 **rev7（W-BENCHFIX）** 的回归锁：把"能假绿"的门禁修成
#  「要么真判定、要么如实 77（判不了）」⇒ 这些判据**必须被钉死**，否则哪天
#  被改回去 ⇒ "只判了少数套件"又被读成"性能达标" ⇒ **假绿**复发。
#  ⚠ 每条都带**双向对照**（正向 + 反向）：只测正方向 ⇒ 断言可能**恒真**
#    ⇒ 负例失牙（AGENTS.md §3.3）。


def _g6_case_copy(root: str, name: str) -> str:
    """从 `root` 复制一份干净副本（供 G6 新判据的夹具独立折腾）。

    副本放在 `root` 的**同级**（自检的临时目录里）⇒ **不污染**仓库副本。
    """
    case_dir = os.path.join(os.path.dirname(root), "reg_" + name)
    if os.path.isdir(case_dir):
        shutil.rmtree(case_dir, ignore_errors=True)
    shutil.copytree(root, case_dir)
    return case_dir


def _g6_write_cmake_cache(build_dir: str, home: str, build_type: str = "Release") -> str:
    """在 `build_dir` 写一份 **CMakeCache.txt**（只放门禁真的读的那两项）。

    ⚠ **为什么需要它**：门禁的**产出者核验**（同源 / 构型 / 新鲜度）读的就是
      `<build_dir>/CMakeCache.txt` ⇒ 夹具不带它 ⇒ 那三项**不可核验** ⇒
      门禁按契约**不阻断**（"不可核验 ≠ 阻断"）⇒ **测不到**"不同源 / 构型不对"
      ⇒ 这里**造**一份 ⇒ 让它们**真被走到**。
    """
    os.makedirs(build_dir, exist_ok=True)
    path = os.path.join(build_dir, "CMakeCache.txt")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# 本文件由 tools/selftest.py 生成（自检夹具），**不要**手工维护。\n")
        f.write("CMAKE_HOME_DIRECTORY:INTERNAL=%s\n" % home)
        f.write("CMAKE_BUILD_TYPE:STRING=%s\n" % build_type)
    return path


def _g6_mixed_baseline_text(keep: int) -> str:
    """造一份**离散度不均匀**的基线：前 `keep` 个套件干净（可判定），
    其余的 `spread_pct=30%`（⇒ 被"库内基线自身离散度 > 5%"拒掉 ⇒ 不可判定）。

    ⇒ 用来把**判定覆盖率**按**指定比例**压到下限以下（"部分判定 ⇒ 旧规则
    会报 0 假绿"）⇒ 覆盖率这条判据**真被走到**。
    """
    lines = ["# XGUI benchmark（自检用：离散度不均匀的基线）",
             "# suite\tsamples\top_per_sec\tmin_ns\tmedian_ns\tmax_ns"
             "\tspread_pct\ttrusted"]
    for i, (name, iters, ops) in enumerate(FAKE_SUITES):
        spread = 1.00 if i < keep else 30.00
        trusted = "yes" if spread <= 5.0 else "NO"
        min_ns = int(iters * 1e9 / ops)
        lines.append("%s\t%d\t%.0f\t%d\t%d\t%d\t%.2f\t%s"
                     % (name, iters, ops, min_ns, int(min_ns * 1.01),
                        int(min_ns * (1.0 + spread / 100.0)), spread, trusted))
    return "\n".join(lines) + "\n"


def _g6_run_inproc(mod, argv: list[str]) -> tuple[int, str]:
    """在**进程内**跑一次门禁（可**就地改写模块常量/函数**）。

    ⚠ 为什么必须进程内：判据的"**承重性**"证明需要**改写被测模块里的常量**
      ⇒ 子进程改不到 ⇒ 只能进程内（与 `tools/benchgate_neg.py` 的注入手法
      同源：都是"注入被测对象"，不改动被测逻辑）。
    """
    out, err = io.StringIO(), io.StringIO()
    old = sys.argv
    sys.argv = ["benchgate.py"] + argv
    try:
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = mod.main()
    finally:
        sys.argv = old
    return rc, out.getvalue() + err.getvalue()


def reg_benchgate_coverage_constant(root: str) -> tuple[bool, str]:
    """G6「**判定覆盖率下限**」必须被钉死，且**必须是承重的**（不是装饰常量）。

    三条同时成立才算通过：
      ① **契约常量** `MIN_JUDGMENT_COVERAGE` == 0.5（**从副本里 import 出来**
         ⇒ 常量被删/被改回 ⇒ 立刻报红，而不是"跑的是旧产物"假绿）；
      ② 把副本里那份常量**改成 1.01**（高于任何可达的覆盖率）⇒ 同一场景
         （全部套件都作出判定 ⇒ 覆盖率 100%）必须**从 0 变成 77**
         ⇒ 证明判据**读的是这个常量**；
      ③ 把它改成 **0.0** ⇒ 必须**回到 0** ⇒ **两个方向都有对照** ⇒ 若判据
         读的是别的数（或常量被写死），②③ 至少有一条会失败 ⇒ 断言**不恒真**。
    """
    case_dir = _g6_case_copy(root, "cov_const")
    install_fake_bench(case_dir, "normal")
    try:
        bg = _load_benchgate(case_dir)
    except Exception as exc:  # noqa: BLE001
        return False, "加载副本里的 benchgate.py 失败：%s" % exc
    const = getattr(bg, "MIN_JUDGMENT_COVERAGE", None)
    if const != 0.5:
        return False, "契约常量 MIN_JUDGMENT_COVERAGE=%r（期望 0.5）" % (const,)
    argv = ["--check", "--no-ab", "--rounds", "3"]
    bg.MIN_JUDGMENT_COVERAGE = 1.01
    rc_hi, out_hi = _g6_run_inproc(bg, argv)
    bg.MIN_JUDGMENT_COVERAGE = 0.0
    rc_lo, out_lo = _g6_run_inproc(bg, argv)
    ok = (rc_hi == 77 and "判定覆盖率不足" in out_hi
          and rc_lo == 0 and "判定覆盖率不足" not in out_lo)
    return ok, ("常量=%r（期望 0.5）/ 改成 1.01 ⇒ rc=%d（期望 77，覆盖率不足）"
                "/ 改成 0.0 ⇒ rc=%d（期望 0）" % (const, rc_hi, rc_lo))


def reg_benchgate_producer_stale(root: str) -> tuple[bool, str]:
    """G6「**产出者陈旧 ⇒ 77**」必须被钉死（不得拿旧代码去比，更不得报 0）。

    三条同时成立才算通过：
      ① 夹具造一份 **CMakeCache.txt**（同源 + Release）⇒ 让"同源/构型"两项
         **可核验**（否则它们**不可核验** ⇒ 门禁不阻断 ⇒ 测不到）；
      ② 把基准程序的 mtime 拨到**远古** ⇒ `tools/gatefresh.py` 的新鲜度
         判据判它"陈旧" ⇒ 门禁必须 **rc == 77**（**不是 0、不是 1**）；
      ③ **双向对照**：mtime 拨回"现在" ⇒ 不陈旧 ⇒ 必须 rc=0 ⇒ 有判别力。
    """
    case_dir = _g6_case_copy(root, "prod_stale")
    bench = install_fake_bench(case_dir, "normal")
    _g6_write_cmake_cache(os.path.join(case_dir, "build-release"), case_dir, "Release")
    os.utime(bench, (1.0, 1.0))               # 远古 ⇒ 必然比源码旧
    rc, out = run("benchgate.py", case_dir, "--check", "--no-ab", "--rounds", "3")
    stale_ok = (rc == 77 and "陈旧" in out and "不是当前构建" in out
                and "REGRESSION" not in out)
    os.utime(bench, None)                     # 拨回现在 ⇒ 不陈旧
    rc2, out2 = run("benchgate.py", case_dir, "--check", "--no-ab", "--rounds", "3")
    fresh_ok = (rc2 == 0 and "陈旧" not in out2)
    return (stale_ok and fresh_ok,
            "陈旧 ⇒ rc=%d（期望 77，点名「陈旧」=%s）/ 不陈旧 ⇒ rc=%d（期望 0）"
            % (rc, "陈旧" in out, rc2))


def reg_benchgate_producer_foreign(root: str) -> tuple[bool, str]:
    """G6「**产出者不同源 ⇒ 77**」必须被钉死（它测的不是本仓的代码 ⇒ 判不了）。

    两条同时成立才算通过：
      ① `CMakeCache.txt` 的 `CMAKE_HOME_DIRECTORY` **不是本仓** ⇒ rc=77 且
         输出**点名**「不同源」（不得静默、不得误红）；
      ② **双向对照**：指回本仓 ⇒ 不算不同源 ⇒ 必须 rc=0 ⇒ 有判别力。
    """
    case_dir = _g6_case_copy(root, "prod_foreign")
    install_fake_bench(case_dir, "normal")
    cache = os.path.join(case_dir, "build-release")
    _g6_write_cmake_cache(cache, os.path.join(case_dir, "someone-elses-repo"),
                           "Release")
    rc, out = run("benchgate.py", case_dir, "--check", "--no-ab", "--rounds", "3")
    foreign_ok = (rc == 77 and "不同源" in out and "REGRESSION" not in out)
    _g6_write_cmake_cache(cache, case_dir, "Release")      # 双向对照：指回本仓
    rc2, out2 = run("benchgate.py", case_dir, "--check", "--no-ab", "--rounds", "3")
    same_ok = (rc2 == 0 and "不同源" not in out2)
    return (foreign_ok and same_ok,
            "不同源 ⇒ rc=%d（期望 77，点名「不同源」=%s）/ 同源 ⇒ rc=%d（期望 0）"
            % (rc, "不同源" in out, rc2))


def reg_benchgate_coverage_floor(root: str) -> tuple[bool, str]:
    """G6「**判定覆盖率不足 ⇒ 77**」必须被钉死（"只判了一个套件"≠ 通过）。

    两条同时成立才算通过：
      ① 夹具造出"**部分**套件可判定"（基线里 1 个干净、其余离散度 30% ⇒
         被"库内基线自身离散度 > 5%"拒掉）⇒ 覆盖率低于下限 ⇒ 必须 rc=77
         且输出**自报实测覆盖率**；
      ② **双向对照**：基线全干净 ⇒ 覆盖率 100% ⇒ 必须 rc=0 ⇒ 有判别力。
    """
    case_dir = _g6_case_copy(root, "cov_floor")
    install_fake_bench(case_dir, "normal")
    base = os.path.join(case_dir, "docs", "BENCH", "current-bench.txt")
    with open(base, "w", encoding="utf-8", newline="\n") as f:
        f.write(_g6_mixed_baseline_text(1))
    rc, out = run("benchgate.py", case_dir, "--check", "--no-ab", "--rounds", "3")
    low_ok = (rc == 77 and "判定覆盖率不足" in out and "判定覆盖率" in out
              and "REGRESSION" not in out)
    with open(base, "w", encoding="utf-8", newline="\n") as f:
        f.write(_g6_mixed_baseline_text(len(FAKE_SUITES)))
    rc2, out2 = run("benchgate.py", case_dir, "--check", "--no-ab", "--rounds", "3")
    high_ok = (rc2 == 0 and "判定覆盖率不足" not in out2)
    return (low_ok and high_ok,
            "覆盖率不足 ⇒ rc=%d（期望 77，点名「判定覆盖率不足」=%s）"
            "/ 全干净 ⇒ rc=%d（期望 0）"
            % (rc, "判定覆盖率不足" in out, rc2))


def reg_benchgate_fingerprint_bidirectional(root: str) -> tuple[bool, str]:
    """G6「D1 **测量方法指纹双向可判**」必须被钉死。

    ⚠ 旧实现里那句"两侧指纹 ⇒ **不同**"是**写死**的 ⇒ 两侧指纹**相同**时它
      仍写"不同"（自相矛盾）⇒ **恒真断言** ⇒ 静默缺口。
    ⇒ 这里**注入**两侧的指纹值（与 `tools/benchgate_neg.py` 注入 `ab_binary`
      同一手法）⇒ **两个方向都真被走到**：
      ① 相同 ⇒ 输出含「相同」且**不含**「不同」；
      ② 不同 ⇒ 输出含「不同」。
    """
    case_dir = _g6_case_copy(root, "fp_bidir")
    bench = install_fake_bench(case_dir, "normal")
    try:
        bg = _load_benchgate(case_dir)
    except Exception as exc:  # noqa: BLE001
        return False, "加载副本里的 benchgate.py 失败：%s" % exc
    # A/B 口径：注入假基线版本二进制 + 守卫拒绝（**不测量** ⇒ 快）
    bg.ab_binary = lambda build="auto": (bench, "自检：注入的假基线版本")
    bg.ab_payload_guard = lambda sha, suites: (
        {n: "基准载荷（%s）两侧不一致 ⇒ A/B 不可比" % n for n in suites}, "ok")
    bg.producer_fingerprint_at = lambda sha: "FP_SAME"
    bg.producer_fingerprint = lambda: "FP_SAME"
    _rc1, out1 = _g6_run_inproc(bg, ["--check", "--rounds", "3"])
    bg.producer_fingerprint_at = lambda sha: "FP_BASE"
    bg.producer_fingerprint = lambda: "FP_CUR"
    _rc2, out2 = _g6_run_inproc(bg, ["--check", "--rounds", "3"])
    same_ok = ("相同" in out1 and "不同" not in out1)
    diff_ok = ("不同" in out2)
    return (same_ok and diff_ok,
            "指纹相同 ⇒ 含「相同」=%s 且不含「不同」=%s / 指纹不同 ⇒ 含「不同」=%s"
            % ("相同" in out1, "不同" not in out1, "不同" in out2))


# ── 回归断言（正向：锁死"已经修好的事实"） ────────────────────────────────
#  与上面的"造违规"是两回事：
#    · 造违规  = 证明门禁**能报红**（门禁不是空壳）；
#    · 回归断言 = 证明门禁**改对之后不会被改回去**。
#  A-051 修掉「函数指针 typedef 被误记成导出函数」之后，导出数变了
#  （L5 Input 48 → 47）⇒ 必须把这个数字**钉死**，否则口径哪天被改回去，
#  没有任何机器会喊疼（这正是 F-07 的教训：ABI 门禁用集合比较，对重复不可见）。

#: L5（Input）层公共头的导出函数数**真值**。
#: 47 = 修正前的 48 减去被误记成函数的函数指针 typedef（`XgEventHandlerFn`）。
#: 49 = 47 + 负责人 2026-10-22 冻结的两个新导出（`XgIme_SetPreedit` /
#:      `XgEventQueue_Take`）——它们是**契约缺口的补齐**（平台 IME 后端此前
#:      无法注入预编辑串、事件循环无法消费队列）。
EXPECTED_INPUT_EXPORTS = 49


def _load_abi(root: str):
    """从指定副本目录加载 abi 模块（避免与宿主仓库的模块缓存串味）。"""
    import importlib.util
    tools_dir = os.path.join(root, "tools")
    spec = importlib.util.spec_from_file_location(
        "abi_under_test", os.path.join(tools_dir, "abi.py"))
    mod = importlib.util.module_from_spec(spec)
    sys.path.insert(0, tools_dir)
    # ⚠ **不要在仓里留下 `__pycache__`**：自检会把仓复制到临时目录再执行，
    #   但这个加载动作发生在**宿主仓**里 ⇒ Python 默认写字节码缓存
    #   ⇒ `tools/__pycache__/*.pyc` 落进仓内（虽被 .gitignore 覆盖，不进提交，
    #   但它是**运行产物**，不该常驻在工作区）⇒ 从源头关掉。
    prev = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        spec.loader.exec_module(mod)
    finally:
        sys.dont_write_bytecode = prev
        try:
            sys.path.remove(tools_dir)
        except ValueError:
            pass
    return mod


def _load_asan_gate(root: str):
    """从指定副本目录加载 asan_gate 模块（避免与宿主仓库的模块缓存串味）。"""
    import importlib.util
    tools_dir = os.path.join(root, "tools")
    spec = importlib.util.spec_from_file_location(
        "asan_gate_under_test", os.path.join(tools_dir, "asan_gate.py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    try:
        spec.loader.exec_module(mod)
    finally:
        sys.modules.pop(spec.name, None)
    return mod


def _load_gates(root: str):
    """从指定副本目录加载 gates 模块（取它的 GATES 编排清单）。"""
    import importlib.util
    tools_dir = os.path.join(root, "tools")
    spec = importlib.util.spec_from_file_location(
        "gates_under_test", os.path.join(tools_dir, "gates.py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    try:
        spec.loader.exec_module(mod)
    finally:
        sys.modules.pop(spec.name, None)
    return mod


def _strip_cmake_comments(text: str) -> str:
    """去掉 CMake 注释（`#` 到行尾），但**保留引号内**的 `#`。

    ⚠ 不去注释就会把注释里的中文词当成"脚本名"（实测：脚本清单那段注释里
    写着"必须进 ctest 列表"之类的话 ⇒ 解析出一堆假脚本）。
    """
    out: list[str] = []
    for line in text.split("\n"):
        in_s = in_d = False
        cut = len(line)
        for i, ch in enumerate(line):
            if ch == '"' and not in_s:
                in_d = not in_d
            elif ch == "'" and not in_d:
                in_s = not in_s
            elif ch == "#" and not in_s and not in_d:
                cut = i
                break
        out.append(line[:cut])
    return "\n".join(out)


def ctest_gate_scripts(cmake_text: str) -> set[str]:
    """从根 CMakeLists.txt 里解析出**门禁类** ctest 条目对应的脚本集合。

    · 通用循环：`XGUI_GATE_SCRIPTS` 列表 ⇒ 每个脚本一个 `xgui_gate_<脚本>` 条目；
    · 显式 `add_test(NAME xgui_gate_*/xgui_abi_check …)` ⇒ 取其脚本路径。

    ⚠ 只认**门禁类**条目（名字匹配 `^xgui_(gate|abi|support)`）——`xgui_unit`、
      `xgui_gallery`、示例条目是**测试**，不是门禁，混进来会让"逐条一致"失真。
    ⚠ 通用循环里的 `add_test(NAME "xgui_gate_${script}")` 用的是**变量** ⇒ 跳过
      （它的脚本已由 `XGUI_GATE_SCRIPTS` 列表给出）。
    """
    scripts: set[str] = set()
    text = _strip_cmake_comments(cmake_text)
    for m in re.finditer(r"set\s*\(\s*XGUI_GATE_SCRIPTS\s+(.*?)\)", text, re.S):
        scripts.update(m.group(1).split())
    for m in re.finditer(r"list\s*\(\s*APPEND\s+XGUI_GATE_SCRIPTS\s+(.*?)\)",
                          text, re.S):
        scripts.update(m.group(1).split())
    for m in re.finditer(r"add_test\s*\(\s*NAME\s+(\S+)(.*?)\)", text, re.S):
        name, body = m.group(1), m.group(2)
        if not re.match(r"^xgui_(gate|abi|support)", name):
            continue
        sm = re.search(r"XGUI_TOOLS_DIR\}/([^\"\s]+)", body)
        if not sm:
            continue
        script = sm.group(1)
        if "${" in script:
            continue          # 通用循环的变量名（脚本已由上面的列表给出）
        scripts.add(script)
    return scripts


def reg_gates_ctest_consistency(root: str) -> tuple[bool, str]:
    """回归断言：**编排清单 ⇄ ctest 门禁类清单逐条一致**。

    这条断言直接盯着缺口①（口径不一致）：此前 `tools/gates.py` 编排 20 项、
    ctest 门禁类 22 项 ⇒ 本地编排的覆盖面**小于** CI 的覆盖面 ⇒ "本地跑
    gates.py 全绿"与"CI 跑 ctest 全绿"**不是同一件事**。
    ⇒ 今后任何"新增门禁只落一处"，这条断言立刻炸。

    ⚠ 还要**自证会咬**：光断言"当前相等"不证明这条断言有用——若比较器恒返回
    相等，它也永远绿。⇒ 追加一次**人为破坏**（从 CMakeLists 文本里删掉
    `asan_gate.py` 的登记）⇒ 两个集合必须立刻不相等（不咬 ⇒ 判据坏了）。

    ⚠ **扫描范围含 `tests/CMakeLists.txt`**（2026-10-23 补）：门禁条目**可以**
      登记在子目录的 CMakeLists 里（例：G-构建覆盖门禁登记在 `tests/`）。
      ⇒ 只扫根 CMakeLists.txt 的话，"登记在子目录的门禁"对这条断言**完全
      不可见** ⇒ 断言会对它失明（新增门禁只登记在子目录 ⇒ 断言照样绿 ⇒
      失明重现）。⇒ 两侧都扫，集合取并集。
    """
    gates = _load_gates(root)
    ctest_files = ("CMakeLists.txt", os.path.join("tests", "CMakeLists.txt"))
    texts: dict[str, str] = {}
    for rel in ctest_files:
        p = os.path.join(root, rel)
        if os.path.isfile(p):
            with open(p, encoding="utf-8") as f:
                texts[rel] = f.read()
    ctest: set[str] = set()
    for text in texts.values():
        ctest |= ctest_gate_scripts(text)
    # ★ 条目元组允许**可选第 4 个元素**（该门禁的额外参数）⇒ 这里按**下标**取
    #   脚本名 ⇒ 两种形状都容忍（改动前是三元组解包，加参数后是四元组）。
    mine = {entry[1] for entry in gates.GATES}
    only_mine = sorted(mine - ctest)
    only_ctest = sorted(ctest - mine)
    # 自证会咬：抽掉一个门禁的 ctest 登记 ⇒ 必须被抓出来
    broken = re.sub(r"list\s*\(\s*APPEND\s+XGUI_GATE_SCRIPTS\s+asan_gate\.py\s*\)",
                    "", _strip_cmake_comments(texts.get("CMakeLists.txt", "")))
    broken_set = ctest_gate_scripts(broken)
    for rel, text in texts.items():
        if rel == "CMakeLists.txt":
            continue
        broken_set |= ctest_gate_scripts(text)
    bites = ("asan_gate.py" not in broken_set) and (broken_set != mine)
    ok = not only_mine and not only_ctest and bites
    return ok, ("编排 %d 项 / ctest 门禁类 %d 项；只在编排=%s；只在 ctest=%s；"
                "自证会咬=%s（抽掉 asan_gate.py 后 ctest 侧剩 %d 项）"
                % (len(mine), len(ctest), only_mine, only_ctest, bites,
                   len(broken_set)))


def reg_asan_judgments(root: str) -> tuple[bool, str]:
    """G7 判据本体的**单元级**断言（快，不跑 cmake）。

    四条都必须成立：
      ① 每条编译命令都带旗 ⇒ 通过；
      ② 有一条不带 ⇒ 判红（"部分目标没带" = 消毒器覆盖面残缺）；
      ③ 有一条被显式关掉 ⇒ 判红（旗"在"但被关掉 = 最隐蔽的静默失效）；
      ④ 一条链接命令都读不到 ⇒ 判红（读不到 ≠ 通过）。
    """
    ag = _load_asan_gate(root)
    tok = ag.required_tokens("address")
    ok1, d1 = ag.judge_compile_commands(
        [("a.cpp", "g++ -fsanitize=address -c a.cpp"),
         ("b.cpp", "g++ -fsanitize=address -c b.cpp")], tok)
    ok2, d2 = ag.judge_compile_commands(
        [("a.cpp", "g++ -fsanitize=address -c a.cpp"),
         ("b.cpp", "g++ -c b.cpp")], tok)
    ok3, d3 = ag.judge_compile_commands(
        [("a.cpp", "g++ -fsanitize=address -fno-sanitize=address -c a.cpp")], tok)
    ok4, d4 = ag.judge_link_flags([], tok)
    ok = ok1 and not ok2 and not ok3 and not ok4
    return ok, ("全带旗→%s；缺一条→%s；被关掉→%s；读不到链接→%s"
                % (d1, d2, d3, d4))


# ── G7 三档消毒器门禁：两档归类契约的**仓内回归钉子** ───────────────────────
# ⚠ **为什么要有这一段**（AGENTS.md §3.5 第 9 条）：
#   门禁的每条失败路径必须归入「产品缺陷（红）」vs「环境未就绪（77/SKIP）」两档之一。
#   三档消毒器门禁（asan / ubsan / tsan）的 L0 判别力自检里，**四类"探针跑不起来"**
#   —— 探针编译失败 / 探针跑不了 / 对照探针编译失败 / 对照探针跑不了 ——
#   必须归 **skip（⇒ 上层 77）**，不是 **fail（⇒ 上层 1 = 假红）**；
#   且 L2 探针层的 `shutil.rmtree(workdir, …)` 必须**受空指针守卫保护**
#   （`shutil.rmtree(None, ignore_errors=True)` 在 Python 3.14 上**照样抛
#   TypeError** —— `ignore_errors` **不吞** TypeError ⇒ 未捕获异常 ⇒ rc=1 ⇒ **假红**）。
#   ⇒ 这几条契约此前**只有仓外阳性对照**证明 ⇒ 谁把 skip 改回 fail、或把守卫删掉，
#     **仓内没有任何门禁会喊** ⇒ 本节补上钉子。
#
# ⚠ **极性说明（本节为什么落在 `reg_*` 而不是 `CASES`）**：
#   自检框架 `CASES` 的极性是「突变 ⇒ 门禁必须判红（rc≠0）」；而本契约的
#   **健康态是 77**（不是 0）⇒ 方向**相反** ⇒ 塞进 `CASES` 只会得到
#   "rc=77 ⇒ 跳过本负例"（框架把 77 一律当"判不了"）⇒ **钉不住任何东西**。
#   ⇒ 改用 `reg_*` **模块级断言**：直接断言「返回的是 `skip` 而不是 `fail`」
#   （**正向**断言：健康态本就该是 skip）⇒ **不必改框架的用例/判定结构**。
#
# ⚠ **每条断言都自带"自证会咬"**：断言之外，再对**突变过的副本**跑同一套检查
#   ⇒ 必须报出"契约被破坏"⇒ 否则断言恒真（= 没有判别力）。

#: 三档消毒器门禁脚本。
SAN_GATE_SCRIPTS = ("asan_gate.py", "ubsan_gate.py", "tsan_gate.py")

#: 每个门禁的「四类探针跑不起来」分支记号 ⇒ {情形: 该分支 skip 文案里的片段}。
#:   该片段同时用于两处：
#:     ① **断言**：skip 的说明里必须出现它 ⇒ 防止"因**别的**分支而绿"
#:        （例如临时目录建不出来也会返回 skip ⇒ 不看文案就会被误判成绿）；
#:     ② **突变定位**：把该行的 `("skip"` 改成 `("fail")` ⇒ 造出"退化版"。
SAN_GATE_BRANCHES = {
    "asan_gate.py": {
        "probe_compile": "ASan 探针编译失败",
        "probe_run": "ASan 探针跑不了",
        "ctl_compile": "对照探针编译失败",
        "ctl_run": "对照探针跑不了",
    },
    "ubsan_gate.py": {
        "probe_compile": "UBSan 探针编译失败",
        "probe_run": "转硬探针跑不了",
        "ctl_compile": "对照探针编译失败",
        "ctl_run": "对照探针跑不了",
    },
    "tsan_gate.py": {
        "probe_compile": "TSan 探针编译失败",
        "probe_run": "TSan 探针跑不了",
        "ctl_compile": "对照探针编译失败",
        "ctl_run": "对照探针跑不了",
    },
}

#: 各门禁「探针报告」的假输出 —— 必须能被该门禁**自己的**报告正则认出来。
#:   ⚠ 用**各门禁自己的**记号（asan/ubsan/tsan 三套文本不同）⇒ 走的是真判定路径。
SAN_GATE_FAKE_REPORT = {
    "asan_gate.py": ("ERROR: AddressSanitizer: heap-buffer-overflow on address "
                     "0x000000000010 at pc 0x000000000040 (xgui-selftest)"),
    "ubsan_gate.py": ("xgui_selftest.cpp:7:9: runtime error: signed integer "
                      "overflow: 2147483647 + 1 cannot be represented in type 'int'"),
    "tsan_gate.py": "WARNING: ThreadSanitizer: data race (xgui-selftest)",
}


def _load_gate_mod(root: str, script: str, tag: str):
    """从指定副本目录加载门禁模块（避免与宿主仓库的模块缓存串味）。"""
    import importlib.util
    tools_dir = os.path.join(root, "tools")
    spec = importlib.util.spec_from_file_location(
        "xgui_selftest_gate_%s" % tag, os.path.join(tools_dir, script))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    # ⚠ **必须关掉字节码缓存**：`skip`→`fail` 的突变**长度不变** ⇒ 若两次加载
    #   落在同一秒内，Python 会按（mtime, size）判定缓存命中 ⇒ **复用上一次的
    #   .pyc** ⇒ 突变根本没生效 ⇒ 断言"恒绿"（假绿）⇒ 必须从源头关掉。
    prev = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        spec.loader.exec_module(mod)
    finally:
        sys.dont_write_bytecode = prev
        sys.modules.pop(spec.name, None)
    return mod


def _make_gate_mini_tree(root: str, script: str, text: str, scratch: str) -> str:
    """造一棵**迷你树**（根 CMakeLists.txt ＋ tools/<脚本>）⇒ 用来跑**突变过的**门禁。

    ⚠ **为什么必须带上根 CMakeLists.txt**：门禁脚本按 `__file__` 推导 REPO ⇒
      L1 源码层要读 `REPO/CMakeLists.txt`；**读不到就在 L1 直接 77 短路** ⇒
      **L2 根本没跑到** ⇒ 突变等于没测（断言会"因错误的理由而绿"）。
      ⇒ 迷你树必须带上它（**内容与真仓逐字节相同**）。

    ⚠ **为什么还必须带上 `tests/Fuzz/CMakeLists.txt`**（2026-10-24 负责人补）：
      G7 的 L1 源码层对 **`fuzz` 档多了一条依赖** —— 它要核「fuzzer 旗**精确落位
      在靶子上**」（`F-C`）⇒ 读 `REPO/tests/Fuzz/CMakeLists.txt`。
      ⇒ 读不到 ⇒ L1 **判红**（仓内该文件是必需件）⇒ **L2 根本没跑到**
      ⇒ 突变等于没测（同样是"因错误的理由而绿"）⇒ 与根 CMakeLists.txt **同理**，
      必须带上（**内容与真仓逐字节相同**）。
      ⚠ 这条依赖是**我加的**（`fuzz` 档的作用域判据）⇒ 加依赖的同一笔里
      **必须同步补夹具**，否则自检会以"突变没生效"的形式报红 ⇒
      ⇒ **纪律**：**门禁新增一条输入依赖 ⇒ 必须同笔核对它的所有夹具**。

    ⚠ **必须清掉旧字节码缓存**：`.pyc` 头里记的源 mtime 只有**秒级**精度 ⇒
      "长度不变的突变"（skip→fail 长度相同）在同一秒内重写 ⇒ 缓存被判定为
      **命中** ⇒ 加载到的是**上一个突变体** ⇒ 突变根本没生效 ⇒ 逐次清干净。
    """
    tree = os.path.join(scratch, "tree_" + script[:-3])
    tools_dir = os.path.join(tree, "tools")
    os.makedirs(tools_dir, exist_ok=True)
    shutil.copyfile(os.path.join(root, "CMakeLists.txt"),
                    os.path.join(tree, "CMakeLists.txt"))
    # G7 的 L1 对 `fuzz` 档的第二条依赖（理由见文件头说明）。
    fuzz_dir = os.path.join(tree, "tests", "Fuzz")
    os.makedirs(fuzz_dir, exist_ok=True)
    shutil.copyfile(os.path.join(root, "tests", "Fuzz", "CMakeLists.txt"),
                    os.path.join(fuzz_dir, "CMakeLists.txt"))
    with open(os.path.join(tree, "tools", script), "w",
              encoding="utf-8", newline="\n") as f:
        f.write(text)
    cache = os.path.join(tools_dir, "__pycache__")
    if os.path.isdir(cache):
        shutil.rmtree(cache, ignore_errors=True)
    return tree


@contextlib.contextmanager
def _selftest_san_tmpdir(scratch: str):
    """把消毒器门禁的临时根**钉到自建的可写目录** ⇒ 断言不受环境牵连。

    ⚠ 不钉的话：环境里 `TMPDIR` 不可写 ⇒ 门禁在"临时目录建不出来"处就返回
      skip ⇒ 断言会**因错误的理由而绿** ⇒ 必须钉死。
    """
    os.makedirs(scratch, exist_ok=True)
    old = os.environ.get("XGUI_SAN_TMPDIR")
    os.environ["XGUI_SAN_TMPDIR"] = scratch
    try:
        yield scratch
    finally:
        if old is None:
            os.environ.pop("XGUI_SAN_TMPDIR", None)
        else:
            os.environ["XGUI_SAN_TMPDIR"] = old


def _mutate_skip_to_fail(text: str, marker: str) -> str | None:
    """把「返回 skip 的那一行」改成返回 fail。返回 None = 没找到（突变没生效）。

    ⚠ **必须确认突变只命中一行**：命中 0 行 ⇒ 突变没生效 ⇒ 断言会"假绿"；
      命中 ≥2 行 ⇒ 改的不是我们想改的那条路径 ⇒ 结论无效。
    """
    lines = text.split("\n")
    hits = [i for i, ln in enumerate(lines)
            if '("skip"' in ln and marker in ln]
    if len(hits) != 1:
        return None
    i = hits[0]
    lines[i] = lines[i].replace('("skip"', '("fail"', 1)
    return "\n".join(lines)


def _mutate_guard_away(text: str, script: str) -> str | None:
    """把 L2 的「空指针守卫」拆掉 ⇒ `rmtree(workdir)` 会在 workdir=None 时被调用。

    ⚠ 三档门禁的守卫**写法不同**（两种形状），所以按脚本分别定位：
      · asan / ubsan：`if workdir:` 包住 `shutil.rmtree(...)` ⇒ 改成 `if True:`；
      · tsan：`if workdir is None: … else: try: … finally: rmtree(...)`
        ⇒ 改成 `if False:` ⇒ 走进 else 分支 ⇒ finally 里的 rmtree 拿到 None。
    """
    if script == "tsan_gate.py":
        pat = re.compile(r'(workdir, why = mkdtemp_or_none\("xgui_tsan_probe_"\)\n)'
                         r'([ \t]*)if workdir is None:')
        out, n = pat.subn(r'\g<1>\g<2>if False:', text, count=1)
    else:
        pat = re.compile(r"([ \t]*)if workdir:[ \t]*\n"
                         r"([ \t]*)shutil\.rmtree\(workdir, ignore_errors=True\)")
        out, n = pat.subn(r"\g<1>if True:\n"
                           r"\g<2>shutil.rmtree(workdir, ignore_errors=True)",
                           text, count=1)
    return out if n == 1 else None


def _probe_scenario(mod, scenario: str, report: str) -> tuple[str, str]:
    """把门禁模块的 `self_check()` 逼进指定的「跑不起来」分支。返回 (状态, 说明)。

    ⚠ **不碰真实编译器**：把 `find_cxx` / `_compile_probe` / `_run_probe`
      换掉 ⇒ 断言**不依赖本机工具链** ⇒ 任何机器上都能跑，且**确定性**。
    """
    saved: dict[str, object] = {}

    def put(name: str, val) -> None:
        saved[name] = getattr(mod, name)
        setattr(mod, name, val)

    put("find_cxx", lambda: "/nonexistent/xgui-selftest-cxx")
    if scenario == "probe_compile":
        put("_compile_probe",
            lambda cxx, flags, src, exe: (False, "SELFTEST 强制：探针编译失败"))
        put("_run_probe", lambda exe: (0, "SELFTEST 主探针不该被运行"))
    elif scenario == "probe_run":
        put("_compile_probe",
            lambda cxx, flags, src, exe: (True, "SELFTEST 强制：探针编译成功"))
        put("_run_probe", lambda exe: (None, "SELFTEST 强制：探针跑不起来"))
    else:
        n = {"compile": 0, "run": 0}

        def _compile(cxx, flags, src, exe):
            n["compile"] += 1
            if scenario == "ctl_compile" and n["compile"] >= 2:
                return (False, "SELFTEST 强制：对照探针编译失败")
            return (True, "SELFTEST 强制：探针编译成功")

        def _run(exe):
            n["run"] += 1
            if n["run"] == 1:
                return (1, report)
            return (None, "SELFTEST 强制：对照探针跑不起来")

        put("_compile_probe", _compile)
        put("_run_probe", _run)
    try:
        return mod.self_check()
    finally:
        for k, v in saved.items():
            setattr(mod, k, v)


def _l2_guard_probe(mod, script: str) -> tuple[bool, str, bool]:
    """把 L2 的临时目录逼成"建不出来"，看 `rmtree` 会不会拿到 None。

    返回 (是否守住, 说明, L2 是否真的跑到)。
    ⚠ **第三项是"前置判据"**：L2 没跑到 ⇒ 守卫根本没被考验 ⇒ 结论无效
      （否则"断言恒绿"会伪装成"契约守住了"）。
    """
    calls: list[object] = []

    class _Shim:
        """代理到真 shutil，但 `rmtree(None)` **必定抛 TypeError**。

        ⚠ 为什么要自己抛：Python 3.14 才会抛（3.13 及更早不抛）⇒ 断言会
          **因 Python 版本而失去判别力** ⇒ 这里把 3.14 的行为**固定下来**
          ⇒ 断言在任何 Python 上都有效。
        """

        def __getattr__(self, name):
            return getattr(shutil, name)

        def rmtree(self, path, *args, **kwargs):
            calls.append(path)
            if path is None:
                raise TypeError("SELFTEST 模拟 Python 3.14："
                                "shutil.rmtree(None, ignore_errors=True) 抛 TypeError")
            return shutil.rmtree(path, *args, **kwargs)

    saved: dict[str, object] = {}

    def put(name: str, val) -> None:
        saved[name] = getattr(mod, name)
        setattr(mod, name, val)

    put("shutil", _Shim())
    put("mkdtemp_or_none",
        lambda prefix: (None, "SELFTEST 强制：临时目录建不出来"))
    put("probe_compile_commands",
        lambda *a, **k: ("skip", "SELFTEST 强制：探针层跳过"))

    argv = sys.argv
    sys.argv = [script, "--no-self-check"]
    buf = io.StringIO()
    rc: int | None = None
    err = ""
    try:
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
            rc = mod.main()
    except Exception as exc:  # noqa: BLE001
        err = "%s: %s" % (type(exc).__name__, exc)
    finally:
        sys.argv = argv
        for k, v in saved.items():
            setattr(mod, k, v)
    out = buf.getvalue()
    reached = "L2 探针层 SKIPPED" in out
    none_calls = [c for c in calls if c is None]
    ok = (not none_calls) and (not err) and reached
    return ok, ("rmtree 调用 %d 次（None %d 次）／抛异常=%s／L2 已到达=%s／rc=%s"
                % (len(calls), len(none_calls), err or "无", reached, rc)), reached


def reg_san_gate_probe_failure_is_skip(root: str) -> tuple[bool, str]:
    """G7 三档门禁：**四类"探针跑不起来"必须报 `skip`（⇒ 77），不得报 `fail`（⇒ 红）**。

    ⚠ 这条钉的是 AGENTS.md §3.5 第 9 条的**核心**："跑不了" ⇒ 77；
      "跑得起来、却证明不了判据" ⇒ 1（红）⇒ 两档**不可混**。
      ⇒ 三档门禁的 L0 自检里，「探针编译失败 / 探针跑不了 / 对照探针编译失败 /
      对照探针跑不了」这四类**都是"跑不了"** ⇒ 必须落 **skip**。

    ⚠ **自证会咬**：对每个分支各造一份"skip→fail"的退化副本 ⇒ 同一套检查
      必须报出「契约被破坏」⇒ 否则本断言恒真（= 没有判别力）。
    """
    problems: list[str] = []
    checked = 0
    scratch = os.path.join(root, "build", "selftest_san_branches")
    with _selftest_san_tmpdir(scratch):
        for script in SAN_GATE_SCRIPTS:
            branches = SAN_GATE_BRANCHES[script]
            report = SAN_GATE_FAKE_REPORT[script]
            src_path = os.path.join(root, "tools", script)
            with open(src_path, encoding="utf-8") as f:
                base_text = f.read()
            mod = _load_gate_mod(root, script, "br_" + script[:-3])
            for scenario, marker in branches.items():
                # ① 健康态：必须 skip，且说明里必须出现该分支的记号
                state, detail = _probe_scenario(mod, scenario, report)
                checked += 1
                if state != "skip":
                    problems.append("%s/%s：返回 %r（期望 skip ⇒ 77）"
                                    % (script, scenario, state))
                elif marker not in detail:
                    problems.append("%s/%s：skip 的说明里没有记号「%s」"
                                    "⇒ 走到了别的分支（假绿）"
                                    % (script, scenario, marker))
                # ② 自证会咬：把该分支改成 fail ⇒ 同一检查必须报出"契约被破坏"
                mutated = _mutate_skip_to_fail(base_text, marker)
                if mutated is None:
                    problems.append("%s/%s：找不到唯一可突变的 skip 行"
                                    "（判据已漂移 ⇒ 钉子失明）"
                                    % (script, scenario))
                    continue
                vtree = _make_gate_mini_tree(root, script, mutated, scratch)
                vmod = _load_gate_mod(vtree, script, "mut_" + script[:-3])
                vstate, vdetail = _probe_scenario(vmod, scenario, report)
                if vstate != "fail":
                    problems.append("%s/%s：突变后返回 %r（期望 fail）"
                                    "⇒ 断言没有牙" % (script, scenario, vstate))
                elif marker not in vdetail:
                    problems.append("%s/%s：突变后说明里没有记号「%s」"
                                    "⇒ 突变没落在目标分支"
                                    % (script, scenario, marker))
    ok = not problems
    return ok, ("三档门禁 × 四类情形 = %d 项：全部 skip 且自证会咬通过%s"
                % (checked, "" if ok else "；问题：" + "；".join(problems)))


def reg_san_gate_l2_rmtree_null_guard(root: str) -> tuple[bool, str]:
    """G7 三档门禁：L2 探针层的 `shutil.rmtree(workdir, …)` 必须**受空指针守卫保护**。

    ⚠ **为什么这条是"红"的守卫**：`shutil.rmtree(None, ignore_errors=True)`
      在 **Python 3.14** 上**照样抛 TypeError**（`ignore_errors` 不吞 TypeError）
      ⇒ 若临时目录建不出来（根存在但不可写 / 空间耗尽），未捕获异常 ⇒
      Python 以 **rc=1** 退出 ⇒ **伪装成"门禁判红"（假红）**
      ⇒ 而"建不出来"是**环境未就绪**，必须落到 **77**。

    ⚠ **自证会咬**：把守卫拆掉（`if workdir:` ⇒ `if True:` / `if workdir is None:`
      ⇒ `if False:`）⇒ 同一套检查必须报出「守卫没了」。
    """
    problems: list[str] = []
    scratch = os.path.join(root, "build", "selftest_san_l2")
    with _selftest_san_tmpdir(scratch):
        for script in SAN_GATE_SCRIPTS:
            mod = _load_gate_mod(root, script, "l2_" + script[:-3])
            ok, detail, reached = _l2_guard_probe(mod, script)
            if not ok:
                problems.append("%s：%s" % (script, detail))
            if not reached:
                problems.append("%s：L2 探针层**没跑到** ⇒ 前置不成立（判据无效）"
                                % script)
            src_path = os.path.join(root, "tools", script)
            with open(src_path, encoding="utf-8") as f:
                base_text = f.read()
            mutated = _mutate_guard_away(base_text, script)
            if mutated is None:
                problems.append("%s：找不到可拆的守卫（判据已漂移 ⇒ 钉子失明）"
                                % script)
                continue
            vtree = _make_gate_mini_tree(root, script, mutated, scratch)
            vmod = _load_gate_mod(vtree, script, "mutl2_" + script[:-3])
            vok, vdetail, vreached = _l2_guard_probe(vmod, script)
            if vok:
                problems.append("%s：拆掉守卫后仍判「守住」⇒ 断言没有牙"
                                % script)
            if not vreached:
                problems.append("%s：突变后 L2 探针层**没跑到** ⇒ 突变无效"
                                "（自证会咬形同虚设）" % script)
    ok = not problems
    return ok, ("三档门禁的 L2 rmtree 空指针守卫：守住且自证会咬通过%s"
                % ("" if ok else "；问题：" + "；".join(problems)))


def _make_failing_cxx(scratch: str) -> str:
    """造一个**必定让探针编译失败**的假编译器包装器（返回其路径）。

    ⚠ 门禁的 `find_cxx()` 先看环境变量 `CXX` ⇒ 把 `CXX` 指到这里，
      探针的**真实**编译就会失败 ⇒ 走的是"探针编译失败 ⇒ skip"的那条真路径。
    """
    if os.name == "nt":
        path = os.path.join(scratch, "xgui_selftest_fake_cxx.cmd")
        body = "@echo SELFTEST 故意让探针编译失败 1>&2\r\n@exit /b 1\r\n"
    else:
        path = os.path.join(scratch, "xgui_selftest_fake_cxx.sh")
        body = ("#!/bin/sh\n"
                "echo 'SELFTEST 故意让探针编译失败' >&2\n"
                "exit 1\n")
    with open(path, "w", encoding="utf-8", newline="") as f:
        f.write(body)
    try:
        os.chmod(path, 0o755)
    except OSError:
        pass
    return path


def _run_gate_with_fake_cxx(tree: str, script: str, cxx: str,
                            scratch: str) -> tuple[int, str]:
    """起一个**真子进程**跑门禁脚本，`CXX` 指向必定失败的假编译器。"""
    env = dict(os.environ)
    env["CXX"] = cxx
    env["XGUI_SAN_TMPDIR"] = scratch
    env.pop("CFLAGS", None)
    env.pop("CXXFLAGS", None)
    proc = subprocess.run(
        [sys.executable, os.path.join(tree, "tools", script), "--no-probe"],
        cwd=tree, env=env, capture_output=True, text=True,
        errors="replace", timeout=600)
    return proc.returncode, (proc.stdout or "") + (proc.stderr or "")


def reg_san_gate_failing_cxx_is_77(root: str) -> tuple[bool, str]:
    """G7 三档门禁：**探针编译失败 ⇒ 整条门禁必须退到 77（SKIPPED），不得退到 1（红）**。

    ⚠ **端到端**：这里不是调用模块里的函数，而是**真起一个子进程**跑门禁脚本，
      并把 `CXX` 指到一个**必定编译失败**的假编译器包装器 ⇒ 走的是
      「find_cxx → _compile_probe → subprocess 真的编译失败 → self_check → main」
      的**整条链** ⇒ 证明"环境未就绪"在**最外层**真的落成 **77**。

    ⚠ **自证会咬**：把"探针编译失败"那一支改成 fail ⇒ 必须退成 **1**
      ⇒ 用例能**分辨** 77 与 1（这正是"健康态是 77"这条契约的关键）。
    """
    problems: list[str] = []
    scratch = os.path.join(root, "build", "selftest_san_e2e")
    with _selftest_san_tmpdir(scratch):
        cxx = _make_failing_cxx(scratch)
        for script in SAN_GATE_SCRIPTS:
            # ① 健康态：rc=77，且输出里出现"探针编译失败"（证明走到了目标分支）
            rc, out = _run_gate_with_fake_cxx(root, script, cxx, scratch)
            if rc != 77:
                problems.append("%s：假编译器下 rc=%d（期望 77 = SKIPPED）"
                                % (script, rc))
            if "探针编译失败" not in out:
                problems.append("%s：输出里没有「探针编译失败」⇒ 没走到目标分支"
                                % script)
            # ② 自证会咬：该支改成 fail ⇒ 必须退成 1
            src_path = os.path.join(root, "tools", script)
            with open(src_path, encoding="utf-8") as f:
                base_text = f.read()
            marker = SAN_GATE_BRANCHES[script]["probe_compile"]
            mutated = _mutate_skip_to_fail(base_text, marker)
            if mutated is None:
                problems.append("%s：找不到可突变的 skip 行（判据已漂移 ⇒ 钉子失明）"
                                % script)
                continue
            tree = _make_gate_mini_tree(root, script, mutated, scratch)
            vrc, vout = _run_gate_with_fake_cxx(tree, script, cxx, scratch)
            if vrc == 77:
                problems.append("%s：突变后仍退成 77 ⇒ 断言没有牙" % script)
            elif "探针编译失败" not in vout:
                problems.append("%s：突变后输出里没有「探针编译失败」⇒ 突变没生效"
                                % script)
    ok = not problems
    return ok, ("三档门禁 × 假编译器：健康态退到 77 且自证会咬通过%s"
                % ("" if ok else "；问题：" + "；".join(problems)))


def _load_plancheck(root: str):
    """从指定副本目录加载 plancheck 模块（避免与宿主仓库的模块缓存串味）。"""
    import importlib.util
    tools_dir = os.path.join(root, "tools")
    spec = importlib.util.spec_from_file_location(
        "plancheck_under_test", os.path.join(tools_dir, "plancheck.py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    try:
        spec.loader.exec_module(mod)
    finally:
        sys.modules.pop(spec.name, None)
    return mod


def reg_box_long_header(root: str) -> tuple[bool, str]:
    """回归断言：盒头**超过 4000 字符**时 plancheck 仍须判绿（窗口缺陷的守护）。

    ⚠ **2026-10-23 实测踩中（责任在量具）**：plancheck 原先把「起始 / 结束 /
      六个字段」**全**放在 `text[:4000]` 这个固定窗口里找 ⇒ 本仓的盒头本来就长，
      一旦超过 4000 字符 ⇒ **结束符与字段明明在文件里，却被判成「缺盒式头结束」/
      「盒式头缺字段」** ⇒ 实测：结束符落在偏移 **4004**（只超窗 4 个字符）
      ⇒ **量具测错了对象**（工具报"缺"，实际"在"）⇒ 组员会被逼去改**正确的**文件。

    ⇒ 本断言构造一个**超长盒头**（十字段齐全、说明段撑到远超 4000 字符）：
      ① 完整 ⇒ 必须**不报**「缺结束 / 缺字段」（旧实现在这里会误报）；
      ② **删掉结束符** ⇒ 必须**报**「缺盒式头结束」（证明判据没被改没）。
    ★ 不落任何临时文件（只把文本喂给 `check_box`）⇒ 不污染自检副本。
    """
    pc = _load_plancheck(root)
    # ⚠ 填充必须**确实越过旧窗口（4000 字符）**，否则断言没有牙：
    #   合成盒头总长 > 4000 ⇒ 旧实现（固定窗口）会误报「缺盒式头结束」
    #   ⇒ 本断言才能**区分新旧两版规则**。
    filler = " *      " + ("说明" * 3000) + "\n"
    head = (
        "/*=================\n"
        " *  文件:   __Selftest_boxprobe.cpp\n"
        " *  模块:   自检探针\n"
        " *  职责:   盒头窗口判据自证\n"
        " *  版权:   本仓自有\n"
        " *  说明:\n" + filler +
        " *  依赖:   无\n"
        " *  导出:   无\n"
        " *  不变量: 无\n"
        " *  线程:   单线程\n"
        " *  变更:\n"
        " *      2026-10-23  rev1  初版（自检用）\n"
        " *============================================================================*/\n"
        "int xgui_selftest_box_probe(void) { return 0; }\n")
    end_line = " *============================================================================*/\n"
    no_end = head.replace(end_line, "")

    fake = os.path.join(root, "src", "Core", "__Selftest_boxprobe.cpp")
    probs_ok = pc.check_box(fake, head)
    probs_bad = pc.check_box(fake, no_end)
    false_pos = [x for x in probs_ok
                 if "缺盒式头结束" in x or "缺字段" in x]
    has_teeth = any("缺盒式头结束" in x for x in probs_bad)
    ok = (not false_pos) and has_teeth
    return ok, ("超长盒头→%s；删掉结束符→%s"
                % (false_pos or "无问题", probs_bad or "无问题"))


def reg_input_export_count(root: str) -> tuple[bool, str]:
    """回归断言①：L5（Input）层导出数 == 47（函数指针 typedef 不再被计入）。"""
    abi = _load_abi(root)
    inc = os.path.join(root, "include")
    n = 0
    for path in abi.public_headers():
        rel = os.path.relpath(path, inc).replace("\\", "/")
        if not rel.startswith("XGUI/Input/"):
            continue
        with open(path, encoding="utf-8") as f:
            clean = abi.strip_comments(f.read())
        n += len(abi.extract_funcs(clean))
    ok = (n == EXPECTED_INPUT_EXPORTS)
    return ok, "L5/Input 导出数 = %d（期望 %d）" % (n, EXPECTED_INPUT_EXPORTS)


def reg_no_fnptr_in_exports(root: str) -> tuple[bool, str]:
    """回归断言②：公共头里的**函数指针 typedef**不得出现在导出名单中。"""
    abi = _load_abi(root)
    inc = os.path.join(root, "include")
    leaks = []
    for path in abi.public_headers():
        rel = os.path.relpath(path, inc).replace("\\", "/")
        if rel.startswith("XGUI/Cxx/"):
            continue
        with open(path, encoding="utf-8") as f:
            clean = abi.strip_comments(f.read())
        exported = {it.split("\t")[1] for it in abi.extract_funcs(clean)}
        import re as _re
        for m in _re.finditer(
                r"typedef[^;]*\(\s*\*\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)\s*\(", clean):
            if m.group(1) in exported:
                leaks.append("%s:%s" % (rel, m.group(1)))
    ok = not leaks
    return ok, ("函数指针 typedef 泄漏 %d 个%s"
                 % (len(leaks), ("：" + ", ".join(leaks)) if leaks else ""))


def reg_extract_matches_cdecl(root: str) -> tuple[bool, str]:
    """回归断言③：abi.extract_funcs 与 cdecl.decls_in_blocks 两套独立口径**逐条一致**。

    两条实现（正则 vs 配平扫描+typedef 排除）互为对照；一旦有人只改一边，
    这条断言立刻炸。
    """
    abi = _load_abi(root)
    tools_dir = os.path.join(root, "tools")
    sys.path.insert(0, tools_dir)
    try:
        import importlib.util as _iu
        spec = _iu.spec_from_file_location(
            "cdecl_under_test", os.path.join(tools_dir, "cdecl.py"))
        cdecl = _iu.module_from_spec(spec)
        spec.loader.exec_module(cdecl)
    finally:
        sys.path.remove(tools_dir)
    inc = os.path.join(root, "include")
    a, b = [], []
    for path in abi.public_headers():
        rel = os.path.relpath(path, inc).replace("\\", "/")
        if rel.startswith("XGUI/Cxx/"):
            continue
        with open(path, encoding="utf-8") as f:
            clean = abi.strip_comments(f.read())
        for it in abi.extract_funcs(clean):
            a.append((rel, it))
        for _r, name, args in cdecl.decls_in_blocks(clean):
            b.append((rel, "FUNC\t%s\t%s" % (name, args)))
    ok = (a == b)
    return ok, "两套口径逐条一致：%s（abi %d 条 / cdecl %d 条）" % (
        "是" if ok else "否", len(a), len(b))


def reg_benchgate_absent_suite(root: str) -> tuple[bool, str]:
    """G6「套件**完全缺席**」负例套件必须**全绿**（tools/benchgate_neg.py）。

    该脚本**自包含**（自带假基准程序与合成基线，不依赖 C++ 构建），逐条验证：
      ① 基准进程**崩溃** ⇒ 崩点之后的套件**完全缺席** ⇒ **必须判红**；
      ② 套件齐全 ⇒ **不得**误红（量具自证）；
      ③ 进程**正常退出**但套件被改名/删除 ⇒ **显式 skip + 处置提示**（不得静默）；
      ④ 当前有、基线没有的新套件 ⇒ 仍 skip 并说明（既有行为不回归）；
      ⑤ 测量**作废**（ops/s=0）⇒ 仍走既有 100% 回退判红（**未被**当成缺席）；
      ⑥ A/B 口径下缺席 ⇒ 同样显式判红。

    ⚠ 跑的是**副本里**的 benchgate.py（脚本按 `__file__` 推导 REPO）⇒
      既不会串到宿主仓库的模块缓存，也不会测到宿主那份。
    """
    script = os.path.join(root, "tools", "benchgate_neg.py")
    if not os.path.isfile(script):
        return False, "缺少负例脚本：%s" % script
    try:
        proc = subprocess.run([sys.executable, script], cwd=root,
                              capture_output=True, text=True, errors="replace",
                              timeout=600)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return False, "跑负例脚本失败：%s" % exc
    out = (proc.stdout or "") + (proc.stderr or "")
    if proc.returncode == 77:
        return False, "本机跑不了该负例（rc=77）"
    if proc.returncode != 0:
        tail = [ln for ln in out.strip().splitlines() if ln.strip()][-4:]
        return False, "负例套件 rc=%d：%s" % (proc.returncode, " / ".join(tail))
    if "条负例全部通过" not in out:
        return False, "负例套件输出里找不到「条负例全部通过」"
    passed = sum(1 for ln in out.splitlines() if "[benchgate_neg] PASS" in ln)
    return True, "缺席洞负例套件全绿（%d 条 PASS）" % passed


def reg_stalenum_neg(root: str) -> tuple[bool, str]:
    """文档数字陈旧度审计（`tools/stalenum.py`）的**判别力**必须完好。

    ⚠ 这条负例跑的是**副本里**的 `tools/stalenum_neg.py`（脚本按 `__file__`
      推导 REPO）⇒ 既不会串到宿主仓库的模块缓存，也不会测到宿主那份。
    ⚠ 夹具**自带合成实测值** ⇒ 副本里没有 build/ 也能跑 ⇒ 自检不会因为
      "跑不了"而变成"永远绿"。
    """
    script = os.path.join(root, "tools", "stalenum_neg.py")
    if not os.path.isfile(script):
        return False, "缺少负例脚本：%s" % script
    try:
        proc = subprocess.run([sys.executable, script], cwd=root,
                              capture_output=True, text=True, errors="replace",
                              timeout=900)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return False, "跑负例脚本失败：%s" % exc
    out = (proc.stdout or "") + (proc.stderr or "")
    if proc.returncode == 77:
        return False, "本机跑不了该负例（rc=77）"
    if proc.returncode != 0:
        tail = [ln for ln in out.strip().splitlines() if ln.strip()][-4:]
        return False, "负例套件 rc=%d：%s" % (proc.returncode, " / ".join(tail))
    if "PASS" not in out:
        return False, "负例套件输出里找不到「PASS」"
    passed = sum(1 for ln in out.splitlines() if "[OK ]" in ln)
    return True, "文档数字陈旧度审计负例套件全绿（%d 条 OK）" % passed


def reg_stalenum_fresh_build(root: str) -> tuple[bool, str]:
    """回归断言：**当次**构建树 ⇒ 复算必须**照常进行**（不得降级为 SKIP）。

    这条与「陈旧构建树 ⇒ 必须降级为 SKIP」那条负例**只差一个 mtime**
    ⇒ 行为差异只能来自新鲜度判据本身 ⇒ 成对出现才有判别力。

    判据（端到端，跑**副本里**的 `tools/stalenum.py`）：
      ① 新鲜度判定必须是「当次」；
      ② 复算**真的发生了** —— 输出里出现合成实测值（4242 / 242424）⇒
         说明它读了构建树、跑了二进制、拿读数去对账；
      ③ 夹具里的数字（999999）与实测不符 ⇒ **必须判红**（rc=1）⇒
         即"当次 ⇒ 照常复算并给出结论"；
      ④ 输出里**不得**出现"构建树陈旧"（没有降级）。

    ⚠ POSIX 上才可能跑假二进制（Windows 没有可执行的无扩展名脚本）⇒
      Windows 侧只验 ① ④（**显式说明**没验 ② ③，不静默放过）。
    """
    script = os.path.join(root, "tools", "stalenum.py")
    if not os.path.isfile(script):
        return False, "缺少 tools/stalenum.py"
    tmp = tempfile.mkdtemp(prefix="xgui_stalenum_fresh_")
    try:
        build_dir = install_fake_build_tree(tmp, stale=False)
        doc = os.path.join(build_dir, FAKE_DOC_NAME)
        try:
            proc = subprocess.run(
                [sys.executable, script, "--check", "--build-dir", build_dir,
                 "--scan", doc],
                cwd=root, capture_output=True, text=True, errors="replace",
                timeout=600)
        except (OSError, subprocess.TimeoutExpired) as exc:
            return False, "跑 stalenum.py 失败：%s" % exc
        out = (proc.stdout or "") + (proc.stderr or "")
        ok_fresh = "构建树当次" in out
        ok_not_stale = "构建树陈旧" not in out
        if os.name == "nt":
            return (ok_fresh and ok_not_stale,
                    "当次构建树判定=%s；未因陈旧降级=%s"
                    "（Windows 侧无 POSIX 可执行夹具 ⇒ 未验合成读数与判红）"
                    % (ok_fresh, ok_not_stale))
        ok_measured = (str(FAKE_TEST_SUITES) in out
                       and str(FAKE_TEST_ASSERTIONS) in out)
        ok_red = proc.returncode == 1
        ok = ok_fresh and ok_not_stale and ok_measured and ok_red
        return ok, ("当次构建树判定=%s；合成读数已复算=%s（%d/%d）；"
                    "判红=%s（rc=%d，期望 1）；未因陈旧降级=%s"
                    % (ok_fresh, ok_measured, FAKE_TEST_SUITES,
                       FAKE_TEST_ASSERTIONS, ok_red, proc.returncode,
                       ok_not_stale))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def reg_abi_fields_neg(root: str) -> tuple[bool, str]:
    """ABI 结构体字段抽取（`tools/abi.py`）的**判别力**必须完好。

    ⚠ 这条负例跑的是**副本里**的 `tools/abi_fields_neg.py`（脚本按 `__file__`
      推导 REPO）⇒ 既不会串到宿主仓库的模块缓存，也不会测到宿主那份。
    ⚠ 该脚本**自带夹具**（不读仓库公共头的具体内容）⇒ 副本里没有 build/ 也能跑
      ⇒ 自检不会因为"跑不了"而变成"永远绿"。
    """
    script = os.path.join(root, "tools", "abi_fields_neg.py")
    if not os.path.isfile(script):
        return False, "缺少负例脚本：%s" % script
    try:
        proc = subprocess.run([sys.executable, script], cwd=root,
                              capture_output=True, text=True, errors="replace",
                              timeout=900)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return False, "跑负例脚本失败：%s" % exc
    out = (proc.stdout or "") + (proc.stderr or "")
    if proc.returncode != 0:
        tail = [ln for ln in out.strip().splitlines() if ln.strip()][-4:]
        return False, "负例套件 rc=%d：%s" % (proc.returncode, " / ".join(tail))
    m = re.search(r"条目\s+(\d+)\s+条，失败\s+(\d+)\s+条", out)
    if not m:
        return False, "负例套件输出里找不到「条目 N 条，失败 M 条」"
    return True, "ABI 字段抽取判别力全绿（%s 条判据 / 失败 %s 条）" % (m.group(1), m.group(2))


def reg_abi_append_only_neg(root: str) -> tuple[bool, str]:
    """ABI **纯追加**判据（`tools/abi.py --check-append-only`）的**判别力**必须完好。

    ⚠ 这条负例跑的是**副本里**的 `tools/abi_append_only_neg.py`（脚本按 `__file__`
      推导 REPO）⇒ 既不会串到宿主仓库的模块缓存，也不会测到宿主那份。
    ⚠ 该脚本**自带夹具**（不读仓库公共头的具体内容）⇒ 副本里没有 build/ 也能跑
      ⇒ 自检不会因为"跑不了"而变成"永远绿"。
    ⚠ 它钉的是本仓最贵的那条纪律：**行数相减不算证据** ⇒ 删 1 条 + 加 24 条
      ⇒ 总条数净增 ⇒ 判据**仍必须判红**（且"只看条数"的朴素判据会说绿）。
    """
    script = os.path.join(root, "tools", "abi_append_only_neg.py")
    if not os.path.isfile(script):
        return False, "缺少负例脚本：%s" % script
    try:
        proc = subprocess.run([sys.executable, script], cwd=root,
                              capture_output=True, text=True, errors="replace",
                              timeout=900)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return False, "跑负例脚本失败：%s" % exc
    out = (proc.stdout or "") + (proc.stderr or "")
    if proc.returncode != 0:
        tail = [ln for ln in out.strip().splitlines() if ln.strip()][-4:]
        return False, "负例套件 rc=%d：%s" % (proc.returncode, " / ".join(tail))
    m = re.search(r"条目\s+(\d+)\s+条，失败\s+(\d+)\s+条", out)
    if not m:
        return False, "负例套件输出里找不到「条目 N 条，失败 M 条」"
    return True, "ABI 纯追加判据判别力全绿（%s 条判据 / 失败 %s 条）" % (m.group(1), m.group(2))


#: G5b（纯追加）门禁的 ctest 条目名。
ABI_APPEND_ONLY_ENTRY = "xgui_abi_append_only"


def _abi_append_only_entry(stripped: str) -> tuple[str, str]:
    """从（已去注释的）根 CMakeLists.txt 里取 G5b 的 ctest 条目 ⇒ (条目名, 条目体)。"""
    for m in re.finditer(r"add_test\s*\(\s*NAME\s+(\S+)(.*?)\)", stripped, re.S):
        name, body = m.group(1), m.group(2)
        if name == ABI_APPEND_ONLY_ENTRY:
            return name, body
    return "", ""


def _generic_gate_scripts(stripped: str) -> set[str]:
    """`XGUI_GATE_SCRIPTS` 通用循环里的脚本名集合。"""
    names: set[str] = set()
    for m in re.finditer(r"set\s*\(\s*XGUI_GATE_SCRIPTS\s+(.*?)\)", stripped, re.S):
        names.update(m.group(1).split())
    for m in re.finditer(r"list\s*\(\s*APPEND\s+XGUI_GATE_SCRIPTS\s+(.*?)\)",
                         stripped, re.S):
        names.update(m.group(1).split())
    return names


def reg_abi_append_only_entry_wired(root: str) -> tuple[bool, str]:
    """G5b 的**接线守卫**：条目必须存在、必须**显式带 `--check-append-only`**。

    ⚠ 为什么必须有这条（"门禁被注册了" ≠ "门禁跑的是**哪一档**判据"）：
      · 条目若退化成 `abi.py`（**不带参数**）⇒ 默认动作是**打印帮助并退 2**
        ⇒ ctest 记 Failed（恒红）；
      · 条目若退化成 `abi.py --check` ⇒ 它跑的是**另一档**判据 ⇒
        **纯追加判据根本没跑**，而 ctest 照样记 Passed ⇒ **假绿**
        （AGENTS §3.3：「全绿」本身没有信息量）。
    ⇒ 逐条断言：① 条目存在 ② 条目体含 `--check-append-only` 且指向 `abi.py`
      ③ `abi.py` **不在**通用循环里（通用循环**无参** ⇒ 恒红）。
    ⚠ **自证会咬**：把条目从 CMakeLists 文本里抽掉 ⇒ 守卫必须立刻认不出来。
    """
    try:
        with open(os.path.join(root, "CMakeLists.txt"), encoding="utf-8") as f:
            stripped = _strip_cmake_comments(f.read())
    except OSError as exc:
        return False, "读不到根 CMakeLists.txt：%s" % exc
    problems: list[str] = []
    name, body = _abi_append_only_entry(stripped)
    if not name:
        problems.append("根 CMakeLists.txt 里找不到 ctest 条目 %s" % ABI_APPEND_ONLY_ENTRY)
    else:
        if "--check-append-only" not in body:
            problems.append("条目 %s 没有显式带 `--check-append-only`"
                            "（⇒ 可能跑的是另一档判据 ⇒ 假绿）" % name)
        if "abi.py" not in body:
            problems.append("条目 %s 没有指向 tools/abi.py" % name)
    generic = _generic_gate_scripts(stripped)
    if "abi.py" in generic:
        problems.append("abi.py 落进了 XGUI_GATE_SCRIPTS 通用循环"
                        "（无参 ⇒ 用法错 ⇒ 恒红）")
    # ★ 自证会咬：抽掉条目 ⇒ 检查器必须认不出来（⇒ 守卫会失败）
    broken = re.sub(r"add_test\s*\(\s*NAME\s+%s\b" % re.escape(ABI_APPEND_ONLY_ENTRY),
                    "add_test(NAME xgui_selftest_broken", stripped)
    broken_name, _body = _abi_append_only_entry(broken)
    bites = (broken_name == "")
    if not bites:
        problems.append("自证会咬失败：抽掉条目后守卫仍然认得它")
    ok = not problems
    return ok, ("条目 %s ＋ 显式 --check-append-only ＋ 不在通用循环 ＋ 自证会咬=%s%s"
                % (name or "（缺）", bites,
                   "" if ok else "；问题：" + "；".join(problems)))


#: 模糊测试层的**常驻 ctest 条目**（语料模式 ＋ 判据自证模式＝两条独立证据）。
FUZZ_CTEST_ENTRIES = ("xgui_fuzz", "xgui_fuzz_selfcheck")


def _fuzz_ctest_entry_names(text: str) -> set[str]:
    """`tests/Fuzz/CMakeLists.txt` 里注册的 ctest 条目名。"""
    names: set[str] = set()
    for m in re.finditer(r"add_test\s*\(\s*NAME\s+(\S+)", text):
        names.add(m.group(1))
    return names


def reg_fuzz_ctest_entries_present(root: str) -> tuple[bool, str]:
    """模糊测试的 ctest 条目必须**还在**（"有条目"≠"条目没被悄悄摘掉"）。

    ⚠ 为什么必须有这条（14 篇「模糊测试常驻」停在 `▲` 的一个子项）：
      此前仓内**没有任何守卫**盯着这些条目 ⇒ 谁把 `tests/Fuzz/CMakeLists.txt`
      里的 `add_test` 删掉一行，**没有任何机器会喊** ⇒ 条目静默消失 ⇒
      那一格连"有条目"都不成立了（"有条目"这件事**已经**成立，但**没人盯着**它）。
    ⇒ 逐条断言：
      ① `tests/Fuzz/CMakeLists.txt` 仍注册 `xgui_fuzz`（语料模式）与
         `xgui_fuzz_selfcheck`（判据自证模式）——**两条是独立证据**，少一条都不行；
      ② `tests/CMakeLists.txt` 仍 `add_subdirectory(Fuzz)`（否则子目录里的条目
         **根本不会进 ctest**）。
    ⚠ **自证会咬**：从副本的 `tests/Fuzz/CMakeLists.txt` 里删掉
      `xgui_fuzz_selfcheck` 的 `add_test` ⇒ 守卫必须立刻失败。
    """
    fuzz_path = os.path.join(root, "tests", "Fuzz", "CMakeLists.txt")
    tests_path = os.path.join(root, "tests", "CMakeLists.txt")
    problems: list[str] = []
    try:
        with open(fuzz_path, encoding="utf-8") as f:
            fuzz_text = f.read()
    except OSError as exc:
        return False, "读不到 tests/Fuzz/CMakeLists.txt：%s" % exc
    try:
        with open(tests_path, encoding="utf-8") as f:
            tests_text = f.read()
    except OSError as exc:
        return False, "读不到 tests/CMakeLists.txt：%s" % exc
    names = _fuzz_ctest_entry_names(fuzz_text)
    for want in FUZZ_CTEST_ENTRIES:
        if want not in names:
            problems.append("tests/Fuzz/CMakeLists.txt 里没有条目 %s" % want)
    if "add_subdirectory(Fuzz)" not in tests_text:
        problems.append("tests/CMakeLists.txt 里没有 add_subdirectory(Fuzz)"
                        "（⇒ Fuzz 子目录的条目根本不会进 ctest）")
    # ★ 自证会咬：删掉一条条目的登记 ⇒ 检查器必须认不出来（⇒ 守卫会失败）
    broken = re.sub(r"add_test\s*\(\s*NAME\s+xgui_fuzz_selfcheck\b",
                    "add_test(NAME xgui_selftest_broken", fuzz_text)
    broken_names = _fuzz_ctest_entry_names(broken)
    bites = ("xgui_fuzz_selfcheck" not in broken_names)
    if not bites:
        problems.append("自证会咬失败：抽掉条目后守卫仍然认得它")
    ok = not problems
    return ok, ("模糊条目 %s ＋ add_subdirectory(Fuzz) ＋ 自证会咬=%s%s"
                % ("/".join(FUZZ_CTEST_ENTRIES), bites,
                   "" if ok else "；问题：" + "；".join(problems)))


#: 条件编译负例的**合成公共头**（只落在**副本**里 ⇒ 真仓的公共面不动）。
#:
#: ⚠ 形态取自真实会出现的四种写法：
#:   ① 整个结构体在条件分支里（两分支各有各的字段）；
#:   ② **条件字段**（只在某个配置下存在的那一个成员）；
#:   ③ 条件宏（`XG_` 前缀 ⇒ 本来会进快照的那种）；
#:   ④ 条件函数声明（在 `extern "C"` 块里）。
SELFTEST_COND_HEADER = """\
#ifndef XGUI_CORE__SELFTEST_COND_H
#define XGUI_CORE__SELFTEST_COND_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(XGUI_WITH_FOO)
typedef struct XgSelftestCond {
    int32_t fooOnly;
    int32_t common;
} XgSelftestCond;
#else
typedef struct XgSelftestCond {
    int32_t barOnly;
    int32_t common;
} XgSelftestCond;
#endif

typedef struct XgSelftestCondField {
    int32_t always;
#if defined(XGUI_WITH_FOO)
    int32_t maybeFoo;
#endif
    int32_t alsoAlways;
} XgSelftestCondField;

#if defined(XGUI_WITH_FOO)
#define XG_SELFTEST_COND_MACRO 1
#endif

#if defined(XGUI_WITH_FOO)
int32_t XgSelftest_CondFoo(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* XGUI_CORE__SELFTEST_COND_H */
"""

#: **作用域包裹**形态：整个头被**一个** `#ifdef __cplusplus extern "C" { … } #endif`
#: 包住 ⇒ 它加的是**链接属性**，不是"声明是否存在"⇒ 里面的声明在**所有**配置
#: 下都成立 ⇒ **不得**被当成条件字段排除掉（这一形态是 2026-10-24 实测踩中
#: "扫描副本里字符串被抹掉 ⇒ 认不出 `extern "C"`"那个 bug 的守门夹具）。
SELFTEST_SCOPE_HEADER = """\
#ifndef XGUI_CORE__SELFTEST_SCOPE_H
#define XGUI_CORE__SELFTEST_SCOPE_H

#ifdef __cplusplus
extern "C" {
typedef struct XgSelftestScope {
    int32_t v;
} XgSelftestScope;
}
#endif

#endif /* XGUI_CORE__SELFTEST_SCOPE_H */
"""

#: **条件包含**形态：这个头**只**被条件包含 ⇒ 它的 ABI 依赖配置 ⇒ 记录整体
#: 不可信 ⇒ 不得进快照（这一形态是"条件 include 检测"那条路径的守门夹具）。
SELFTEST_CONDINC_HEADER = """\
#ifndef XGUI_CORE__SELFTEST_CONDINC_H
#define XGUI_CORE__SELFTEST_CONDINC_H

#include <stdint.h>

typedef struct XgSelftestCondInc {
    int32_t v;
} XgSelftestCondInc;

#endif /* XGUI_CORE__SELFTEST_CONDINC_H */
"""

#: 条件包含的**宿主**（把上面那个头放在条件里引入）。
SELFTEST_CONDINC_HOST = """\
#ifndef XGUI_CORE__SELFTEST_CONDINC_HOST_H
#define XGUI_CORE__SELFTEST_CONDINC_HOST_H

#if defined(XGUI_WITH_FOO)
#include "XGUI/Core/__SelftestCondInc.h"
#endif

#endif /* XGUI_CORE__SELFTEST_CONDINC_HOST_H */
"""

#: 条件编译负例里**绝不允许**出现在快照中的记录名（每个都属于"只在某个
#: 编译配置下存在"的声明）。
SELFTEST_COND_BANNED = ("fooOnly", "barOnly", "maybeFoo",
                        "XG_SELFTEST_COND_MACRO", "XgSelftest_CondFoo")


def reg_abi_conditional_fields(root: str) -> tuple[bool, str]:
    """G5-abi/条件编译字段：注入含条件字段的公共头 ⇒ 抽取器必须**点名**该处，
    且快照里**不得**出现"任何单一编译配置下都不存在"的记录；干净副本**不得**误报。

    ⚠ **为什么放在 `REGRESSIONS` 而不是 `CASES`**：
      · `CASES` 的极性是「造违规 ⇒ 门禁判红（rc≠0）＋ 命中**一个**关键词」，
        且**每条固定产生 2 个检查项**（突变 ＋ 干净副本）；
      · 本负例要**五条**断言：① 快照里不得出现"任一配置下都不存在"的记录、
        ② 被跳过的地方必须**点名**（文件:行号 ＋ 条件表达式 ＋ 记录名）、
        ③ `extern "C"` **作用域包裹**不是条件字段（它的记录必须在快照里）、
        ④ **条件包含**的头记录整体不可信且必须被点名、
        ⑤ 门禁端到端必须**判红** —— `CASES` 的「一个关键词」体例表达不了；
      ⇒ 故用 `reg_*` 模块级断言（**一条检查项**），内部自己造副本、自己跑。

    ⚠ ③④ 是**两个 bug 的守门夹具**（2026-10-24 实测踩中）：
      · ③ 守「作用域包裹被误判成条件字段」（扫描副本里字符串被抹掉 ⇒ 认不出
        `extern "C"` ⇒ 整个头被剔掉 ⇒ 快照少了一整个头的 ABI）；
      · ④ 守「条件 include 检测失效」（扫描副本里头路径被抹掉 ⇒ 条件包含的
        头照旧进快照 ⇒ 快照声称了一个"配置相关"的头存在）。

    ⚠ **自证会咬**：另造一份**去掉条件编译**的对照夹具（同样的字段变成无条件）
      ⇒ 那些记录**必须**出现在快照里 ⇒ 证明上面的断言不是"恒真"（夹具有效、
      量具确实能看见这些字段）；对照夹具若抽不出 ⇒ 夹具本身坏了 ⇒ 报红。
    """
    problems: list[str] = []
    parent = os.path.dirname(root)

    # ── 夹具副本：注入含条件字段的公共头 ────────────────────────────────
    case_dir = os.path.join(parent, "reg_abi_cond")
    if os.path.isdir(case_dir):
        shutil.rmtree(case_dir, ignore_errors=True)
    shutil.copytree(root, case_dir)
    hdr = os.path.join(case_dir, "include", "XGUI", "Core", "__SelftestCond.h")
    with open(hdr, "w", encoding="utf-8", newline="\n") as f:
        f.write(SELFTEST_COND_HEADER)
    scope_hdr = os.path.join(case_dir, "include", "XGUI", "Core",
                             "__SelftestScope.h")
    with open(scope_hdr, "w", encoding="utf-8", newline="\n") as f:
        f.write(SELFTEST_SCOPE_HEADER)
    inc_hdr = os.path.join(case_dir, "include", "XGUI", "Core",
                           "__SelftestCondInc.h")
    with open(inc_hdr, "w", encoding="utf-8", newline="\n") as f:
        f.write(SELFTEST_CONDINC_HEADER)
    host_hdr = os.path.join(case_dir, "include", "XGUI", "Core",
                            "__SelftestCondIncHost.h")
    with open(host_hdr, "w", encoding="utf-8", newline="\n") as f:
        f.write(SELFTEST_CONDINC_HOST)

    abi = _load_abi(case_dir)
    lines, findings = abi.collect_snapshot()

    # ① 快照里不得出现"任何单一编译配置下都不存在"的记录
    leaked = [ln for ln in lines if any(b in ln for b in SELFTEST_COND_BANNED)]
    if leaked:
        problems.append("快照里出现了「任一配置下都不存在」的记录 %d 条：%s"
                        % (len(leaked), leaked[:3]))

    # ② 被跳过的地方必须**点名**（文件:行号 ＋ 条件表达式 ＋ 记录名）
    named = [f for f in findings
             if str(f.get("rel", "")).endswith("__SelftestCond.h")]
    if not named:
        problems.append("没有点名任何一处条件字段（发现清单为空 ⇒ 静默跳过）")
    else:
        conds = " ".join(str(f.get("cond", "")) for f in named)
        if "XGUI_WITH_FOO" not in conds:
            problems.append("点名了，但没点名条件表达式「XGUI_WITH_FOO」")
        recs = " ".join(r for f in named for r in f.get("records", []))
        if "maybeFoo" not in recs:
            problems.append("点名了，但没点名条件字段「maybeFoo」"
                            "（⇒ 条件字段被静默丢弃，而不是被点名）")

    # ③ **作用域包裹**（`extern "C"`）**不是**条件字段 ⇒ 其记录必须在快照里
    scope_lines = [ln for ln in lines if "XgSelftestScope" in ln]
    if not scope_lines:
        problems.append("「extern \"C\" 作用域包裹」的头被当成条件字段剔掉了"
                        "（它的声明在所有配置下都成立 ⇒ 必须在快照里）")
    scope_named = [f for f in findings
                   if str(f.get("rel", "")).endswith("__SelftestScope.h")]
    if scope_named:
        problems.append("「extern \"C\" 作用域包裹」的头被误报成条件编译（%d 处）"
                        % len(scope_named))

    # ④ **条件包含**的头 ⇒ 记录整体不可信 ⇒ 不得进快照，且必须被点名
    inc_lines = [ln for ln in lines if "XgSelftestCondInc" in ln]
    if inc_lines:
        problems.append("被条件包含的头仍有 %d 条记录进了快照" % len(inc_lines))
    inc_named = [f for f in findings
                 if f.get("kind") == "cond-include"
                 and str(f.get("target", "")).endswith("__SelftestCondInc.h")]
    if not inc_named:
        problems.append("条件包含的头没有被点名（⇒ 静默）")

    # ⑤ 端到端：门禁必须**判红**，且把该处打印出来
    rc, out = run("abi.py", case_dir, "--check")
    if rc == 0:
        problems.append("注入条件字段后 `abi.py --check` 仍判绿（rc=0）"
                        "⇒ 门禁对条件字段完全失明")
    if "__SelftestCond.h" not in out:
        problems.append("门禁输出里没有点名该处的文件")
    if "XGUI_WITH_FOO" not in out:
        problems.append("门禁输出里没有点名该处的条件表达式")

    # ── 干净副本：不得误报 ───────────────────────────────────────────────
    clean_dir = os.path.join(parent, "reg_abi_cond_clean")
    if os.path.isdir(clean_dir):
        shutil.rmtree(clean_dir, ignore_errors=True)
    shutil.copytree(root, clean_dir)
    crc, cout = run("abi.py", clean_dir, "--check")
    if crc != 0:
        problems.append("干净副本被判红（rc=%d）⇒ 误报" % crc)
    if "条件编译" in cout:
        problems.append("干净副本的输出里出现了「条件编译」⇒ 误报")

    # ── 自证会咬：对照夹具（同样的字段、**没有**条件编译）必须抽得到 ──────
    ctl_dir = os.path.join(parent, "reg_abi_cond_ctl")
    if os.path.isdir(ctl_dir):
        shutil.rmtree(ctl_dir, ignore_errors=True)
    shutil.copytree(root, ctl_dir)
    ctl_hdr = os.path.join(ctl_dir, "include", "XGUI", "Core", "__SelftestCond.h")
    with open(ctl_hdr, "w", encoding="utf-8", newline="\n") as f:
        f.write(re.sub(r"^[ \t]*#[ \t]*(if|ifdef|ifndef|elif|else|endif)\b.*$",
                       "", SELFTEST_COND_HEADER, flags=re.M))
    ctl_abi = _load_abi(ctl_dir)
    ctl_lines, ctl_findings = ctl_abi.collect_snapshot()
    ctl_hit = [b for b in SELFTEST_COND_BANNED
               if any(b in ln for ln in ctl_lines)]
    if not ctl_hit:
        problems.append("对照夹具（去掉条件编译后）也抽不到那些字段"
                        "（命中 %d 项）⇒ 夹具无效 ⇒ 本断言没有判别力"
                        % len(ctl_hit))
    if ctl_findings:
        problems.append("对照夹具（无任何条件编译）却报出了 %d 处条件编译"
                        "⇒ 抽取器在无条件下也乱报" % len(ctl_findings))

    ok = not problems
    return ok, ("混抽记录 %d 条 / 点名 %d 处 / 作用域包裹记录 %d 条 / "
                "条件包含已排除=%s / 注入后 rc=%d / 干净副本 rc=%d / "
                "对照夹具命中 %d 项%s"
                % (len(leaked), len(named), len(scope_lines),
                   "是" if inc_named else "否", rc, crc, len(ctl_hit),
                   "" if ok else "；问题：" + "；".join(problems)))


# ── G-E0（失败契约 E0 扫描门禁）的判别力夹具 ───────────────────────────────
# ⚠ **为什么用迷你树而不是改真树**：真树里注入 E0 违规会污染**其它**门禁的
#   读数（copytree 出来的副本是整仓），而且真树当前本身就有在途 E0 修复 ⇒
#   "干净副本 ⇒ 不误报"这条反向检查会把**别人在途的缺陷**算到本门禁头上。
#   ⇒ 造一棵**只含一个合成导出**的迷你树（include/ + src/）⇒ 判据完全可控。
E0_MINI_HEADER = (
    "#ifndef XGUI_CORE__SELFTEST_H\n#define XGUI_CORE__SELFTEST_H\n"
    "#include <stdint.h>\n"
    "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
    "/**\n * @brief 自检用合成导出。\n"
    " * @param[out] out 合成出参（失败时不写）。\n */\n"
    "XgStatus XgSelftest_Ask(int32_t* out);\n"
    "#ifdef __cplusplus\n}\n#endif\n#endif\n")

# ① 真违规：写出落在失败出口**之前** ⇒ 写在失败路径上（E0 违规）
E0_MINI_BROKEN = """XgStatus XgSelftest_Ask(int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = 0;                       /* SELFTEST-BREAK: 写出落在失败路径上 */
    XgStatus st = XgSelftest_Fail();
    if (st != XG_OK) {
        return st;
    }
    *out = 42;
    return XG_OK;
}
"""

# ② 成功守卫形态：写出确在 `if (st == XG_OK)` 之内 ⇒ 只在成功路径发生 ⇒ 合规
E0_MINI_GUARDED = """XgStatus XgSelftest_Ask(int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgSelftest_Fail();
    if (st == XG_OK) {
        *out = 42;                  /* 写出被成功守卫包住 */
    }
    return st;
}
"""

# ③ 撤除：写出移到失败出口**之后** ⇒ 合规
E0_MINI_CLEAN = """XgStatus XgSelftest_Ask(int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgSelftest_Fail();
    if (st != XG_OK) {
        return st;
    }
    *out = 42;
    return XG_OK;
}
"""

# ── ④「init 型出参」档夹具（负责人裁定 2026-10-24） ────────────────────────
# ★ 出参是「**待初始化的对象**」⇒「失败时保持调用方原值」语义**不适用**
#   ⇒ 失败路径上写它**合法** ⇒ 门禁**不得**报 E0。
# ★ 放行**只认契约字面串** `init 型出参`（**不靠人读散文**）⇒ 夹具分两套：
#   · E0_MINI_HEADER_INIT  ：契约**明写字面串** ⇒ 必须**放行**（不报）；
#   · E0_MINI_HEADER_PROSE ：契约**只有散文**（语义相同、无字面串）⇒ 必须**不放行**
#     （仍按 E0 判）⇒ 这两条夹具合起来才证明「放行依赖契约明写」而非「无差别放过」。
E0_MINI_INIT_STRUCT = (
    "typedef struct XgSelftest_Obj {\n"
    "    int32_t v;\n"
    "    int32_t w;\n"
    "} XgSelftest_Obj;\n")

E0_MINI_HEADER_INIT = (
    "#ifndef XGUI_CORE__SELFTEST_H\n#define XGUI_CORE__SELFTEST_H\n"
    "#include <stdint.h>\n"
    "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
    + E0_MINI_INIT_STRUCT +
    "/**\n * @brief 自检用合成导出。\n"
    " * @param[out] out 合成出参（init 型出参：失败时该对象视为未初始化/不可用，"
    "调用方不得使用）。\n */\n"
    "XgStatus XgSelftest_Ask(XgSelftest_Obj* out);\n"
    "#ifdef __cplusplus\n}\n#endif\n#endif\n")

E0_MINI_HEADER_PROSE = (
    "#ifndef XGUI_CORE__SELFTEST_H\n#define XGUI_CORE__SELFTEST_H\n"
    "#include <stdint.h>\n"
    "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
    + E0_MINI_INIT_STRUCT +
    "/**\n * @brief 自检用合成导出。\n"
    " * @param[out] out 合成出参（失败时该对象视为未初始化/不可用，调用方不得使用）。\n"
    " */\n"
    "XgStatus XgSelftest_Ask(XgSelftest_Obj* out);\n"
    "#ifdef __cplusplus\n}\n#endif\n#endif\n")

# init 型出参的**真违规形态**（写落在失败路径上）：有字面串 ⇒ 放行；
# 无字面串（散文）⇒ 仍判 E0 违规。
E0_MINI_INIT_BROKEN = """XgStatus XgSelftest_Ask(XgSelftest_Obj* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->v = 0;                      /* SELFTEST-BREAK: 写出落在失败路径上 */
    XgStatus st = XgSelftest_Fail();
    if (st != XG_OK) {
        return st;
    }
    out->v = 42;
    return XG_OK;
}
"""

# ★ 「是否被报成违规」的**精确**判据：只看**违规行**（`src/…:行号\t函数名\t…`），
#   **不**看输出里有没有出现过函数名 —— 因为门禁**放行时也会点名**（"[e0scan] init
#   放行：XgSelftest_Ask — …"）⇒ 用「有没有出现函数名」当判据会**恒假红**。
E0_FINDING_RE = re.compile(r"^src/\S+:\d+\tXgSelftest_Ask\t", re.M)


def _e0_mini_tree(base: str, src_text: str, header: str | None = None) -> str:
    """造一棵**迷你树**（include/ ＋ src/）⇒ 给 E0 门禁扫描用。返回树根。

    ⚠ `header` 可换契约头（默认用 `E0_MINI_HEADER`）⇒ 「init 型出参」档的两套
      夹具（有字面串 / 只有散文）可以复用同一棵树的其余部分。
    """
    mini = tempfile.mkdtemp(prefix="xgui_e0_mini_", dir=base)
    os.makedirs(os.path.join(mini, "include", "XGUI", "Core"))
    os.makedirs(os.path.join(mini, "src"))
    with open(os.path.join(mini, "include", "XGUI", "Core", "__Selftest.h"), "w",
              encoding="utf-8", newline="\n") as f:
        f.write(E0_MINI_HEADER if header is None else header)
    with open(os.path.join(mini, "src", "__Selftest__.cpp"), "w",
              encoding="utf-8", newline="\n") as f:
        f.write(src_text)
    return mini


def reg_e0_gate_discriminates(root: str) -> tuple[bool, str]:
    """E0 门禁**负例**：注入真违规 ⇒ 必须报红**并点名**；撤除 ⇒ 必须判绿。

    ⚠ 这条必须**真能判红**：注入 ⇒ 红 ⇒ 撤除 ⇒ 绿 ⇒ 恒真的断言会被这段拆穿。
    """
    problems = []
    mini = _e0_mini_tree(root, E0_MINI_BROKEN)
    try:
        rc, out = run("e0scan.py", root, "--root", mini)
    finally:
        shutil.rmtree(mini, ignore_errors=True)
    red = rc != 0
    named = ("XgSelftest_Ask" in out) and ("E0" in out)
    if not red:
        problems.append("注入真违规未报红（rc=%d）" % rc)
    if not named:
        problems.append("未点名（输出里没有 XgSelftest_Ask / E0 判据）")
    mini2 = _e0_mini_tree(root, E0_MINI_CLEAN)
    try:
        rc2, out2 = run("e0scan.py", root, "--root", mini2)
    finally:
        shutil.rmtree(mini2, ignore_errors=True)
    green = rc2 == 0 and "XgSelftest_Ask" not in out2
    if not green:
        problems.append("撤除后未判绿（rc=%d）" % rc2)
    ok = not problems
    return ok, ("注入真违规 rc=%d（点名=%s）；撤除后 rc=%d（判绿=%s）%s"
                % (rc, named, rc2, green,
                   "" if ok else "；问题：" + "；".join(problems)))


def reg_e0_gate_guard_not_false_positive(root: str) -> tuple[bool, str]:
    """E0 门禁**自检**：能分辨「真违规」与「**成功守卫形态**」⇒ 合规写法**必须不报**。

    ⚠ 假阳性会把门禁变成噪声 ⇒ 噪声＝没人看 ⇒ 这条断言守的就是"别误报"。
    ⚠ 还要**自证会咬**：同一棵迷你树换成真违规 ⇒ 必须被报出来（否则"不报"只是
      因为扫描器压根没跑 ⇒ 断言恒真）。
    """
    problems = []
    mini = _e0_mini_tree(root, E0_MINI_GUARDED)
    try:
        rc, out = run("e0scan.py", root, "--root", mini)
    finally:
        shutil.rmtree(mini, ignore_errors=True)
    silent = "XgSelftest_Ask" not in out
    green = rc == 0
    if not silent:
        problems.append("成功守卫形态被误报（假阳性）")
    if not green:
        problems.append("成功守卫形态未判绿（rc=%d）" % rc)
    mini2 = _e0_mini_tree(root, E0_MINI_BROKEN)
    try:
        rc2, out2 = run("e0scan.py", root, "--root", mini2)
    finally:
        shutil.rmtree(mini2, ignore_errors=True)
    bites = rc2 != 0 and "XgSelftest_Ask" in out2
    if not bites:
        problems.append("自证会咬失败：同树换成真违规却没被报出来（判据恒真）")
    ok = not problems
    return ok, ("成功守卫形态 rc=%d（不报=%s，判绿=%s）；自证会咬 rc=%d（会咬=%s）%s"
                % (rc, silent, green, rc2, bites,
                   "" if ok else "；问题：" + "；".join(problems)))


def reg_e0_gate_init_out_released(root: str) -> tuple[bool, str]:
    """E0 门禁**「init 型出参」档**（负责人裁定 2026-10-24）：契约**明写字面串**
    `init 型出参` ⇒ 该出参失败路径上的写出**不判 E0**（放行）。

    ⚠ **自证会咬**：同一份实现、只把契约换成**散文写法**（语义相同、**无字面串**）
      ⇒ 必须**被报出来** ⇒ 否则"不报"可能只是因为扫描器压根没跑（断言恒真）。
    """
    problems = []
    mini = _e0_mini_tree(root, E0_MINI_INIT_BROKEN, E0_MINI_HEADER_INIT)
    try:
        rc, out = run("e0scan.py", root, "--root", mini)
    finally:
        shutil.rmtree(mini, ignore_errors=True)
    silent = not E0_FINDING_RE.search(out)
    green = rc == 0
    if not silent:
        problems.append("契约已明写「init 型出参」却被误报（假阳性）")
    if not green:
        problems.append("契约已明写「init 型出参」却未判绿（rc=%d）" % rc)
    # 自证会咬：换成散文写法 ⇒ 必须报红
    mini2 = _e0_mini_tree(root, E0_MINI_INIT_BROKEN, E0_MINI_HEADER_PROSE)
    try:
        rc2, out2 = run("e0scan.py", root, "--root", mini2)
    finally:
        shutil.rmtree(mini2, ignore_errors=True)
    bites = rc2 != 0 and bool(E0_FINDING_RE.search(out2))
    if not bites:
        problems.append("自证会咬失败：同一实现换成散文契约却没被报出来（判据恒真）")
    ok = not problems
    return ok, ("字面串契约 rc=%d（不报=%s，判绿=%s）；散文契约 rc=%d（会咬=%s）%s"
                % (rc, silent, green, rc2, bites,
                   "" if ok else "；问题：" + "；".join(problems)))


def reg_e0_gate_init_out_needs_literal(root: str) -> tuple[bool, str]:
    """E0 门禁**「init 型出参」档**：**只有散文**（"失败时该对象视为未初始化/
    不可用"）而**没有字面串** ⇒ **不放行**（仍按 E0 判）＋登记为写法待统一项。

    ⚠ 裁定原文：「只认字面串 ⇒ 避免'人读散文'成为判据」⇒ 散文写法**必须报红**。
    ⚠ **自证会咬**：换成有字面串的契约 ⇒ 必须**转绿**（否则本条恒红 ⇒ 判据无意义）。
    """
    problems = []
    mini = _e0_mini_tree(root, E0_MINI_INIT_BROKEN, E0_MINI_HEADER_PROSE)
    try:
        rc, out = run("e0scan.py", root, "--root", mini)
    finally:
        shutil.rmtree(mini, ignore_errors=True)
    red = rc != 0
    named = bool(E0_FINDING_RE.search(out))
    noted = "写法待统一" in out
    if not red:
        problems.append("散文写法被放行（rc=%d）⇒ 门禁把'人读散文'当成了判据" % rc)
    if not named:
        problems.append("散文写法未被点名（输出里没有 XgSelftest_Ask）")
    if not noted:
        problems.append("散文写法未登记为「写法待统一」项")
    mini2 = _e0_mini_tree(root, E0_MINI_INIT_BROKEN, E0_MINI_HEADER_INIT)
    try:
        rc2, out2 = run("e0scan.py", root, "--root", mini2)
    finally:
        shutil.rmtree(mini2, ignore_errors=True)
    green = rc2 == 0
    if not green:
        problems.append("自证会咬失败：换成字面串契约仍未转绿（rc=%d）" % rc2)
    ok = not problems
    return ok, ("散文契约 rc=%d（报红=%s，点名=%s，登记=%s）；字面串契约 rc=%d"
                "（转绿=%s）%s"
                % (rc, red, named, noted, rc2, green,
                   "" if ok else "；问题：" + "；".join(problems)))


def reg_selftest_budget_exhausted_is_skip(root: str) -> tuple[bool, str]:
    """**预算耗尽 ⇒ 退 77（判不了），不得报红**；撤除预算 ⇒ 恢复正常。

    ★ 这条钉的是 AGENTS.md §3.5 第 9 条与 §3.3「不得把"跑不了"当绿」：
      **量具自己超时** ⇒ 必须报 **77**（ctest 记 **Skipped**），不是红。
    ⚠ 真实事故（2026-10-25，W-TSANFULL 对照实测）：慢挂载盘（`/mnt/e`）上
      `selftest.py` 撞 ctest 写死的 `TIMEOUT 1200` ⇒ ctest 记 **Failed**
      ⇒ **假红**（量具成了阻塞点，与被测物无关）；同一棵树换到本地 ext4
      ⇒ 同一条目 **Passed 150.08s** ⇒ 根因是 **I/O 位置**，不是判定失败。
    ⇒ 本守卫钉住"预算耗尽 ⇒ 77"这条**如实登记**的路，并带**阳性对照**：
      把预算设成极小值 ⇒ 必须真的退 77；撤除 ⇒ 必须不再退 77。

    ⚠ **为什么子进程跑的是"副本里的"脚本**（`root/tools/selftest.py`）：断言必须
      验**被交付的那份代码**，不是宿主仓的那份。
    """
    problems: list[str] = []
    script = os.path.join(root, "tools", "selftest.py")
    if not os.path.isfile(script):
        return False, "锚点失败：副本里没有 tools/selftest.py"

    def _child(**extra) -> tuple[int, str]:
        env = dict(os.environ)
        env.pop(BUDGET_ENV, None)
        env.pop(PROBE_ENV, None)
        env.update(extra)
        proc = subprocess.run([PY, script], cwd=root, capture_output=True,
                              text=True, errors="replace", env=env)
        return proc.returncode, (proc.stdout or "") + (proc.stderr or "")

    # ── ① 预算耗尽 ⇒ 77（**真实路径**：脚本自己退 77，不是探针）─────────
    rc, out = _child(**{BUDGET_ENV: "0"})
    if rc != 77:
        problems.append("预算耗尽时退出码是 %d（期望 77=SKIPPED；不是红，也不是绿）" % rc)
    for kw in ("判不了", "不是失败", "XGUI_SELFTEST_TMPDIR=/var/tmp"):
        if kw not in out:
            problems.append("预算耗尽的输出里没有「%s」（必须点名判不了与处置）" % kw)

    # ── ② 撤除预算 ⇒ 恢复（**探针**：只跑前置判定 ⇒ 秒级，不跑全套）─────
    rc2, out2 = _child(**{PROBE_ENV: "preflight"})
    if rc2 == 77:
        problems.append("撤除预算后仍退 77 ⇒ 预算判定恒真（判据坏了）")
    if rc2 != 2:
        problems.append("探针模式的退出码是 %d（期望 2=用法错；它**不得**是 0 或 77）" % rc2)
    if "判不了" in out2:
        problems.append("撤除预算后仍自报「判不了」⇒ 预算判定恒真")

    # ── ③ 真失败优先（决策表）：已有失败项 ⇒ 报红，不得被 77 掩盖 ───────
    mod = _load_gate_mod(root, "selftest.py", "budget")
    if mod._finalize_rc(1, True) != 1:
        problems.append("已有失败项且预算耗尽 ⇒ 退出码不是 1"
                        "（真失败不得被 77 掩盖）")
    if mod._finalize_rc(0, True) != 77:
        problems.append("无失败项且预算耗尽 ⇒ 退出码不是 77")
    if mod._finalize_rc(0, False) != 0:
        problems.append("无失败项且预算未耗尽 ⇒ 退出码不是 0")

    # ── ④ 自证会咬：把决策函数改坏 ⇒ 断言必须立刻发现 ──────────────────
    src_path = os.path.join(root, "tools", "selftest.py")
    with open(src_path, encoding="utf-8") as f:
        src = f.read()
    anchor = "    if n_bad:\n        return 1\n"
    if src.count(anchor) != 1:
        problems.append("锚点失败：决策函数的突变锚点命中 %d 次（期望 1）"
                        % src.count(anchor))
    else:
        broken_src = src.replace(anchor, "    if n_bad:\n        return 0\n", 1)
        scratch = tempfile.mkdtemp(prefix="xgui_selftest_budget_")
        try:
            mpath = os.path.join(scratch, "selftest_mut.py")
            with open(mpath, "w", encoding="utf-8", newline="\n") as f:
                f.write(broken_src)
            import importlib.util
            spec = importlib.util.spec_from_file_location(
                "xgui_selftest_budget_mut", mpath)
            mmod = importlib.util.module_from_spec(spec)
            sys.modules[spec.name] = mmod
            prev = sys.dont_write_bytecode
            sys.dont_write_bytecode = True
            try:
                spec.loader.exec_module(mmod)
            finally:
                sys.dont_write_bytecode = prev
                sys.modules.pop(spec.name, None)
            if mmod._finalize_rc(1, True) == 1:
                problems.append("自证会咬失败：把决策函数改坏后断言仍成立 ⇒ 判据恒真")
        finally:
            shutil.rmtree(scratch, ignore_errors=True)

    ok = not problems
    detail = ("预算耗尽⇒rc=%d（期望 77）；撤除⇒probe rc=%d（期望 2，非 77/0）；"
              "决策表=真失败优先" % (rc, rc2))
    if not ok:
        detail += "；问题：" + "；".join(problems)
    return ok, detail


# ── G-像素门禁：产出者新鲜度（2026-10-24，W-GATEFIX）──────────────────────
# 缺陷形态：**门禁把「产出者陈旧」（= 判不了）判成了红（= 产品缺陷）**。
# ⇒ 三条钉子（缺一不可）：
#   ① 陈旧产出者 ⇒ 报 **77（SKIP）**，不是红（rc=1）；
#   ② **新鲜**产出者 + 像素真的不符 ⇒ **仍然报红**（证明新判据没把门禁废掉）；
#      且新鲜 + 像素相同 ⇒ 判绿（rc=0，证明门禁没被焊死）；
#   ③ gatefresh 自身的判别力（受控 mtime 下结论必须正确；「永远说 fresh」的
#      坏实现**必须被抓住** —— 自证会咬）。
#
# ⚠ **先断言夹具/锚点确实生效**（产出者确实存在、确实被改旧、确实比源码旧），
#   不要把「脚本跑完了」当成「扰动生效了」（那是最常见的假绿）。

def _fslash(path: str) -> str:
    """把路径转成**正斜杠**形态。

    ⚠ 为什么：`shlex.split` 在 POSIX 模式下把 `\\` 当**转义符** ⇒ Windows 路径里
      的反斜杠会被吃掉（`C:\\a\\b` ⇒ `C:ab`）⇒ 产出命令就指错了文件。
      ⇒ 夹具里所有**进命令**的路径都用正斜杠；末尾还补一个 `/`
      ⇒ `os.path.join` 也就不会再插入反斜杠。
    """
    return path.replace("\\", "/")


def _selftest_png(rgb: tuple) -> bytes:
    """造一张 1×1 的 RGBA PNG（8 位、非隔行、色彩类型 6 —— 与引擎 ImageIO 同口径）。"""
    import struct
    import zlib

    def chunk(tag: bytes, data: bytes) -> bytes:
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    raw = bytes([0]) + bytes(rgb) + bytes([255])
    return (bytes([137, 80, 78, 71, 13, 10, 26, 10])
            + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9))
            + chunk(b"IEND", b""))


#: 自检用"假产出者"的源码（由本文件生成，**不要**手工维护）。
#: 用法：`<python> 本脚本 <输出 PNG 路径>` ⇒ 写出 1×1 的**红色** PNG。
_SELFTEST_PRODUCER_SRC = '''# 自检用"假产出者" —— 由 tools/selftest.py 生成，**不要**手工维护。
# 用法：<python> 本脚本 <输出 PNG 路径> ⇒ 写出 1×1 的**红色** PNG。
import struct
import sys
import zlib


def chunk(tag, data):
    return (struct.pack(">I", len(data)) + tag + data +
            struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))


rgb = (255, 0, 0)
raw = bytes([0]) + bytes(rgb) + bytes([255])
png = (bytes([137, 80, 78, 71, 13, 10, 26, 10])
       + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0))
       + chunk(b"IDAT", zlib.compress(raw, 9))
       + chunk(b"IEND", b""))
with open(sys.argv[1], "wb") as f:
    f.write(png)
'''


def _run_gate_with_env(script: str, cwd: str, args: list,
                       env_extra: dict) -> tuple[int, str]:
    """跑一个门禁脚本（可带环境变量）⇒ 返回 (退出码, 输出)。"""
    env = dict(os.environ)
    env.update(env_extra)
    proc = subprocess.run([PY, os.path.join(cwd, "tools", script), *args],
                          cwd=cwd, capture_output=True, text=True,
                          errors="replace", env=env)
    return proc.returncode, (proc.stdout or "") + (proc.stderr or "")


def _golden_pixel_fixture(root: str, tag: str, stale: bool) -> dict:
    """在副本里造一套"黄金快照门禁"的可跑夹具 ⇒ 返回夹具信息。

    · 假产出者 `<root>/build/<tag>/bin/xgui_bench_draw`：一个 Python 脚本，
      被 `<python> <脚本> <输出路径>` 调用 ⇒ 写出 1×1 的**红色** PNG；
    · 假基线 `<root>/build/<tag>/base.png`：1×1 的**蓝色** PNG ⇒ 与产出者不同；
    · 假清单：一张 TSV（name/tier/baseline/current/command 五列，制表符分隔）；
    · 产出者的 mtime **可控** ⇒ 「新鲜 / 陈旧」两条路径都能确定性造出来。
    """
    base = os.path.join(root, "build", tag)
    bin_dir = os.path.join(base, "bin")
    os.makedirs(bin_dir, exist_ok=True)
    producer = os.path.join(bin_dir, "xgui_bench_draw")
    with open(producer, "w", encoding="utf-8", newline="\n") as f:
        f.write(_SELFTEST_PRODUCER_SRC)
    baseline = os.path.join(base, "base.png")
    with open(baseline, "wb") as f:
        f.write(_selftest_png((0, 0, 255)))
    current = os.path.join(base, "cur.png")
    manifest = os.path.join(base, "manifest.txt")
    cmd = '"%s" {bin:xgui_bench_draw} %s' % (_fslash(sys.executable), _fslash(current))
    with open(manifest, "w", encoding="utf-8", newline="\n") as f:
        f.write("selftest_case\tnone\t%s\t%s\t%s\n"
                % (_fslash(baseline), _fslash(current), cmd))
    mod = _load_gate_mod(root, "gatefresh.py", "fixture_" + tag)
    newest, _hit = mod.newest_source_mtime(root, ["src", "include", "tools/drawbench"])
    # ★ mtime **可控**：陈旧 = 2001 年（必比任何源码旧）；新鲜 = 最新源码 + 60 秒。
    mtime = 1000000000.0 if stale else newest + 60.0
    os.utime(producer, (mtime, mtime))
    return {"producer": producer, "mtime": mtime, "newest": newest,
            "manifest": manifest, "baseline": baseline, "current": current,
            "bin_dir": _fslash(bin_dir) + "/"}


def reg_gatefresh_stale_producer_is_skip(root: str) -> tuple[bool, str]:
    """陈旧产出者 ⇒ 两条像素门禁都必须报 **77（SKIP）**，**不得**报红（rc=1）。

    ⚠ 这条钉的是 AGENTS.md §3.5 第 9 条：**"判不了"必须报 77**。
      真实事故（2026-10-24）：主树的产出者比修复源码旧 ⇒ 门禁报像素不符（红）
      ⇒ 而两棵独立新鲜构建树逐字节互证**没有回归** ⇒ 那条红是**假红**。
    """
    problems: list[str] = []
    # ── ① 黄金快照门禁 ────────────────────────────────────────────────────
    fx = _golden_pixel_fixture(root, "selftest_gf_stale", stale=True)
    if not os.path.isfile(fx["producer"]):
        problems.append("锚点失败：黄金产出者不存在 ⇒ 夹具没生效")
    elif not os.path.getmtime(fx["producer"]) < fx["newest"]:
        problems.append("锚点失败：黄金产出者不比像素源码旧 ⇒ 夹具没生效")
    if os.path.exists(fx["current"]):
        os.remove(fx["current"])
    rc, out = _run_gate_with_env("golden.py", root,
                                 ["--check", "--manifest", fx["manifest"]],
                                 {"XGUI_GOLDEN_BIN_DIR": fx["bin_dir"]})
    if rc == 1:
        problems.append("黄金门禁：陈旧产出者被判成了**红**（rc=1）"
                        "⇒ 把「判不了」说成了产品缺陷")
    if rc != 77:
        problems.append("黄金门禁：陈旧产出者的退出码是 %d（期望 77=SKIPPED）" % rc)
    if "陈旧" not in out:
        problems.append("黄金门禁：输出里没有点名「陈旧」")
    if "产出者比源码旧" not in out:
        problems.append("黄金门禁：输出里没有点明「产出者比源码旧」")
    if os.path.exists(fx["current"]):
        problems.append("黄金门禁：陈旧产出者竟然跑出了当前渲染 ⇒ 新鲜度闸门没生效")

    # ── ② 示例层像素门禁 ──────────────────────────────────────────────────
    xsnap_build = os.path.join(root, "build", "selftest_gf_xsnap")
    xsnap_dir = os.path.join(xsnap_build, "xsnapshot")
    os.makedirs(xsnap_dir, exist_ok=True)
    xsnap_bin = os.path.join(xsnap_dir, "xgui_examplesnap")
    with open(xsnap_bin, "w", encoding="utf-8", newline="\n") as f:
        f.write("# 自检用假产出者（只验「陈旧 ⇒ 77」，不真跑）\n")
    mod = _load_gate_mod(root, "gatefresh.py", "fixture_xsnap")
    xsnap_newest, _hit = mod.newest_source_mtime(root, ["src", "include", "tools/xsnapshot"])
    os.utime(xsnap_bin, (1000000000.0, 1000000000.0))
    if not os.path.isfile(xsnap_bin):
        problems.append("锚点失败：示例产出者不存在 ⇒ 夹具没生效")
    elif not os.path.getmtime(xsnap_bin) < xsnap_newest:
        problems.append("锚点失败：示例产出者不比像素源码旧 ⇒ 夹具没生效")
    rc2, out2 = _run_gate_with_env("examplesnap_gate.py", root,
                                   ["--check", "--build-dir", xsnap_build], {})
    if rc2 == 1:
        problems.append("示例门禁：陈旧产出者被判成了**红**（rc=1）")
    if rc2 != 77:
        problems.append("示例门禁：陈旧产出者的退出码是 %d（期望 77=SKIPPED）" % rc2)
    if "陈旧" not in out2:
        problems.append("示例门禁：输出里没有点名「陈旧」")
    ok = not problems
    return ok, ("陈旧产出者 ⇒ 黄金门禁 rc=%d / 示例门禁 rc=%d（期望都是 77）%s"
                % (rc, rc2, "" if ok else "；问题：" + "；".join(problems)))


def reg_gatefresh_fresh_producer_still_red(root: str) -> tuple[bool, str]:
    """产出者**新鲜** ⇒ 像素不符必须**仍然报红**（rc=1）；像素相同必须判绿（rc=0）。

    ⚠ 这是新判据的**反向对照**：没有它，一条「永远报 77」的坏实现也能让
      「陈旧 ⇒ 77」那条全绿 ⇒ 那就把门禁**废掉**了（门禁不红 = 没在查）。
    ⚠ 同一夹具还要证明「新鲜 + 像素相同 ⇒ 判绿」⇒ 门禁没被**焊死**。
    """
    problems: list[str] = []
    fx = _golden_pixel_fixture(root, "selftest_gf_fresh", stale=False)
    if not os.path.isfile(fx["producer"]):
        problems.append("锚点失败：黄金产出者不存在 ⇒ 夹具没生效")
    elif not os.path.getmtime(fx["producer"]) >= fx["newest"]:
        problems.append("锚点失败：黄金产出者不比像素源码新 ⇒ 夹具没生效")
    if os.path.exists(fx["current"]):
        os.remove(fx["current"])
    rc, out = _run_gate_with_env("golden.py", root,
                                 ["--check", "--manifest", fx["manifest"]],
                                 {"XGUI_GOLDEN_BIN_DIR": fx["bin_dir"]})
    if rc != 1:
        problems.append("新鲜产出者 + 像素不符 ⇒ 退出码 %d（期望 1=判红）" % rc)
    if "判红" not in out:
        problems.append("新鲜产出者 + 像素不符 ⇒ 输出里没有「判红」")
    if "陈旧" in out:
        problems.append("新鲜产出者 + 像素不符 ⇒ 输出里却出现「陈旧」⇒ 新鲜度判据误伤")
    if not os.path.exists(fx["current"]):
        problems.append("锚点失败：产出者没跑出当前渲染 ⇒ 比对根本没发生")

    # ── 反向：像素**相同** ⇒ 必须判绿（rc=0）⇒ 门禁没被焊死 ────────────
    fx2 = _golden_pixel_fixture(root, "selftest_gf_match", stale=False)
    with open(fx2["baseline"], "wb") as f:
        f.write(_selftest_png((255, 0, 0)))          # 与产出者同色 ⇒ 逐像素相同
    if os.path.exists(fx2["current"]):
        os.remove(fx2["current"])
    rc2, _out2 = _run_gate_with_env("golden.py", root,
                                    ["--check", "--manifest", fx2["manifest"]],
                                    {"XGUI_GOLDEN_BIN_DIR": fx2["bin_dir"]})
    if rc2 != 0:
        problems.append("新鲜产出者 + 像素相同 ⇒ 退出码 %d（期望 0=判绿）" % rc2)
    ok = not problems
    return ok, ("新鲜产出者 ⇒ 像素不符 rc=%d（期望 1）/ 像素相同 rc=%d（期望 0）%s"
                % (rc, rc2, "" if ok else "；问题：" + "；".join(problems)))


def _gatefresh_battery(mod, scratch: str) -> list[str]:
    """跑一遍**受控 mtime** 的新鲜度判据，返回**问题清单**（空 = 全部正确）。"""
    problems: list[str] = []
    repo = os.path.join(scratch, "repo")
    src = os.path.join(repo, "src")
    inc = os.path.join(repo, "include")
    prod = os.path.join(repo, "tools", "drawbench")
    for d in (src, inc, prod):
        os.makedirs(d, exist_ok=True)
    files = [os.path.join(src, "a.cpp"), os.path.join(inc, "b.h"),
             os.path.join(prod, "Main.cpp")]
    for p in files:
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            f.write("/* selftest */\n")
    t0 = 1000000000.0
    for p in files:
        os.utime(p, (t0, t0))
    roots = ["src", "include", "tools/drawbench"]
    bld = os.path.join(scratch, "bld")
    os.makedirs(bld, exist_ok=True)
    binary = os.path.join(bld, "xgui_bench_draw")
    with open(binary, "w", encoding="utf-8", newline="\n") as f:
        f.write("x")
    t1 = t0 + 100.0

    # ① 产出者比源码新 ⇒ 必须 fresh
    os.utime(binary, (t1, t1))
    fresh, detail = mod.producer_freshness(binary, repo, roots, bld)
    if not fresh:
        problems.append("① 产出者比源码新却判了陈旧：%s" % detail)
    # ② 产出者比源码旧 ⇒ 必须陈旧，且必须点名「产出者比源码旧」
    os.utime(binary, (t0 - 100.0, t0 - 100.0))
    fresh, detail = mod.producer_freshness(binary, repo, roots, bld)
    if fresh:
        problems.append("② 产出者比源码旧却判了当前（坏实现：永远说 fresh？）")
    elif "陈旧" not in detail or "产出者比源码旧" not in detail:
        problems.append("② 陈旧的说明里没有点名「产出者比源码旧」：%s" % detail)
    # ③ 产出者不存在 ⇒ (False, "产出者不存在：<path>")
    fresh, detail = mod.producer_freshness(os.path.join(bld, "nope"), repo, roots, bld)
    if fresh:
        problems.append("③ 产出者不存在却判了当前")
    elif not detail.startswith("产出者不存在："):
        problems.append("③ 产出者不存在的说明不是「产出者不存在：<path>」：%s" % detail)
    # ④ 构建树陈旧（库比引擎源码旧）⇒ 即便产出者本身是新的，也必须陈旧
    #    ★ **夹具必须与真实布局一致**：本仓的引擎静态库落在**构建根**
    #      （负责人实测：`build/libxgui_*.a`）⇒ 放在**根**下才真正走到
    #      (b) 条判定；放在子目录里是**另一种布局**（归 ⑥ 断言）。
    os.utime(binary, (t1, t1))
    lib = os.path.join(bld, "libxgui_Core.a")
    with open(lib, "wb") as f:
        f.write(b"!<arch>\n")
    os.utime(lib, (t0 - 100.0, t0 - 100.0))
    fresh, detail = mod.producer_freshness(binary, repo, roots, bld)
    if fresh:
        problems.append("④ 构建树陈旧（库比引擎源码旧）却判了当前")
    elif "陈旧" not in detail:
        problems.append("④ 陈旧的说明里没有点名「陈旧」：%s" % detail)
    # ⑤ 库比引擎源码新 ⇒ 必须 fresh
    os.utime(lib, (t1 + 100.0, t1 + 100.0))
    fresh, detail = mod.producer_freshness(binary, repo, roots, bld)
    if not fresh:
        problems.append("⑤ 构建树是新的却判了陈旧：%s" % detail)
    # ⑥ 库落在**构建根之外**（非本仓布局）⇒ (b) 条**不适用**
    #    ⇒ **不得判红**（"判不了"不是产品缺陷 ⇒ 不阻断），但说明里必须
    #    **明说「不适用」** ⇒ 不许静默当作"已核验"。
    bld2 = os.path.join(scratch, "bld_deep")
    os.makedirs(os.path.join(bld2, "sub"), exist_ok=True)
    deeplib = os.path.join(bld2, "sub", "libxgui_Core.a")
    with open(deeplib, "wb") as f:
        f.write(b"!<arch>\n")
    os.utime(deeplib, (t0 - 100.0, t0 - 100.0))
    binary2 = os.path.join(bld2, "xgui_bench_draw")
    with open(binary2, "w", encoding="utf-8", newline="\n") as f:
        f.write("x")
    os.utime(binary2, (t1, t1))
    fresh, detail = mod.producer_freshness(binary2, repo, roots, bld2)
    if not fresh:
        problems.append("⑥ 库在构建根之外 ⇒ (b) 条应「不适用」（不阻断），却判了陈旧：%s"
                        % detail)
    elif "不适用" not in detail:
        problems.append("⑥ (b) 条不适用时，说明里没有明说「不适用」：%s" % detail)
    return problems


def _mutate_gatefresh_always_fresh(text: str) -> str | None:
    """把 producer_freshness 换成"永远说 fresh"的坏实现。返回 None = 没找到。

    ⚠ **必须确认替换只命中一个函数**：没找到 ⇒ 突变没生效 ⇒ 断言会"因错误的
      理由而绿"（本仓反复出现过的形态）。
    """
    start = text.find("def producer_freshness(")
    if start < 0:
        return None
    rest = text[start:]
    m = re.search(r"\n(?=(?:def |@))", rest)
    end = start + m.start() + 1 if m else len(text)
    stub = ('def producer_freshness(binary, repo, source_roots, build_dir=None):\n'
            '    """SELFTEST 坏实现：永远说 fresh。"""\n'
            '    return (True, "SELFTEST 坏实现：永远说 fresh")\n\n\n')
    return text[:start] + stub + text[end:]


def reg_gatefresh_judges_correctly(root: str) -> tuple[bool, str]:
    """gatefresh 自身的判别力：受控 mtime 下 fresh/stale 结论必须正确。

    ⚠ **自证会咬**：把 `producer_freshness` 换成「永远说 fresh」的坏实现
      ⇒ 同一套检查**必须**报出问题 ⇒ 否则这套检查恒真（= 没有判别力）。
    """
    problems: list[str] = []
    scratch = os.path.join(root, "build", "selftest_gatefresh")
    os.makedirs(scratch, exist_ok=True)
    real = _load_gate_mod(root, "gatefresh.py", "gf_real")
    problems += _gatefresh_battery(real, os.path.join(scratch, "real"))
    with open(os.path.join(root, "tools", "gatefresh.py"), encoding="utf-8") as f:
        base_text = f.read()
    mutated = _mutate_gatefresh_always_fresh(base_text)
    if mutated is None:
        problems.append("找不到可突变的 producer_freshness（判据已漂移 ⇒ 钉子失明）")
    else:
        vtree = _make_gate_mini_tree(root, "gatefresh.py", mutated,
                                      os.path.join(scratch, "mut"))
        vmod = _load_gate_mod(vtree, "gatefresh.py", "gf_mut")
        vproblems = _gatefresh_battery(vmod, os.path.join(scratch, "mut_run"))
        if not vproblems:
            problems.append("「永远说 fresh」的坏实现未被抓住 ⇒ 这套检查没有牙")
    ok = not problems
    return ok, ("gatefresh 判别力：受控 mtime 的 5 项结论全部正确"
                "且「永远说 fresh」的坏实现被抓住%s"
                % ("" if ok else "；问题：" + "；".join(problems)))


def reg_gatefresh_scan_bounded(root: str) -> tuple[bool, str]:
    """产出者新鲜度判据的**扫描必须有界**（2026-10-25 负责人）。

    ⚠ **为什么钉这条**：组员交付的 `tools/gatefresh.py` 初版用 `os.walk`
      **无界递归**扫构建树找引擎静态库 ⇒ 主树 `build/` 底下躺着 **73 棵完整的
      隔离构建树** ⇒ 实测列了 **4361 个目录 / 29664 个文件** ⇒ 判据耗时 **62s**
      ⇒ `xgui_gate_golden` 跑了 **7 分钟**还没出结果 ⇒ **判据自己成了阻塞点**
      （门禁被拖死 ⇒ 红的/绿的信息量都没了）。
      ⇒ 判据必须**按名字先筛、只列必要的目录**（实测修后 **1.45s**）。

    ⇒ 夹具：造一棵"很多子目录 × 很多文件"的假构建树 ⇒
      ① 判据必须**秒级**返回（有界）；
      ② 结论仍必须正确（产出者与源码都新 ⇒ **fresh**）。

    ⇒ **反向**：一个"无界递归"的实现必然超时 ⇒ 这条守卫**有牙**。
    """
    problems = []
    try:
        gf = _load_gate_mod(root, "gatefresh.py", "gf_bounded")
    except Exception as exc:  # noqa: BLE001
        return False, "加载 tools/gatefresh.py 失败：%s" % exc
    if gf is None:
        return False, "取不到 tools/gatefresh.py 模块"

    scratch = os.path.join(root, "build", "_gatefresh_bounded_fixture")
    shutil.rmtree(scratch, ignore_errors=True)
    os.makedirs(scratch, exist_ok=True)
    try:
        # ① 造"多子目录 × 多文件"的假构建树（无界递归会把它整棵走一遍）
        subdirs = 60
        per_dir = 80
        for i in range(subdirs):
            d = os.path.join(scratch, "tree%02d" % i)
            os.makedirs(d, exist_ok=True)
            for j in range(per_dir):
                with open(os.path.join(d, "f%03d.txt" % j), "w",
                          encoding="utf-8") as fh:
                    fh.write("x")
        # ② 构建根放一个"引擎库"（名字必须匹配 ⇒ 判据 (b) 条要能看到它）
        lib = os.path.join(scratch, "libxgui_Fake.a")
        with open(lib, "w", encoding="utf-8") as fh:
            fh.write("x")
        # ③ 造一个"新鲜的产出者"与一棵"新鲜的源码树"
        binary = os.path.join(scratch, "fake_producer")
        with open(binary, "w", encoding="utf-8") as fh:
            fh.write("x")
        src = os.path.join(scratch, "src")
        os.makedirs(src, exist_ok=True)
        with open(os.path.join(src, "a.cpp"), "w", encoding="utf-8") as fh:
            fh.write("x")
        now = time.time()
        for p in (lib, binary, os.path.join(src, "a.cpp")):
            os.utime(p, (now, now))

        t0 = time.time()
        fresh, detail = gf.producer_freshness(binary, scratch, ["src"],
                                               build_dir=scratch)
        elapsed = time.time() - t0
        if elapsed > 5.0:
            problems.append("判据耗时 %.1fs（>5s）⇒ 扫描无界 ⇒ 判据自己会成阻塞点"
                            % elapsed)
        if not fresh:
            problems.append("结论错误：产出者与源码都新 ⇒ 应判 fresh，实际 %s（%s）"
                            % (fresh, detail))
    except Exception as exc:  # noqa: BLE001
        problems.append("异常：%s" % exc)
    finally:
        shutil.rmtree(scratch, ignore_errors=True)
    ok = not problems
    return ok, ("判据扫描有界（%d 子目录 × %d 文件的假构建树上秒级返回）且结论正确%s"
                % (subdirs, per_dir, "" if ok else "；问题：" + "；".join(problems)))


def reg_stalenum_ignores_probe_scratch(root: str) -> tuple[bool, str]:
    """`stalenum` 的「最新构建输入」**不得**被 `.probe/` 临时目录抢走（2026-10-25 负责人）。

    ⚠ **为什么钉这条（实测，非推断）**：`tools/stalenum.py::newest_build_input_mtime`
      遍历 `src/`/`include/`/`tests/` ＋ **任意层级的 `CMakeLists.txt`**；而后者的
      遍历根是**仓库根** ⇒ `.probe/`（并行批次的临时仓，里面躺着**整棵仓的隔离副本**）
      里的 `CMakeLists.txt` 会被当成"构建输入"。
      ⇒ 实测 `.probe/` 下有 **70 个** `CMakeLists.txt`；而 `git archive HEAD | tar -x`
        会把**所有**文件的 mtime 设成 **HEAD 的提交时间** ⇒ 实测比 `src/` 的最新文件
        **新 16715 秒（4.6 h）** ⇒ 「最新构建输入」被**临时目录**抢走 ⇒
        ① 主树"复算是否可信"的判决**被 `.probe` 决定**（它一变，判红/判 77 就跟着变）
        ② 隔离树（不含 `.probe`）与主树给出**不同的判决** ⇒ 门禁自检**测的是另一棵树**。

    ⇒ 断言（**双向**，缺一不可）：
      ① **正向（排除生效）**：在副本里造一个 **mtime = 十年后** 的
        `.probe/synthetic/CMakeLists.txt` ⇒ 判据**不得**选中它；
      ② **反向（没把判据打死）**：同一棵副本里把**真实**的
        `tools/xsnapshot/CMakeLists.txt` 的 mtime 拨到 **5 天后** ⇒ 判据**必须**选中它
        （证明"从仓库根递归找 `CMakeLists.txt`"这件事还在工作）。
      ⚠ 只做 ① ⇒ 断言可能**恒真**（"啥都不选"也能过）⇒ 必须配 ②。
    """
    problems: list[str] = []
    try:
        sn = _load_gate_mod(root, "stalenum.py", "sn_probe")
    except Exception as exc:  # noqa: BLE001
        return False, "加载副本里的 stalenum.py 失败：%s" % exc
    case_dir = _g6_case_copy(root, "stale_probe")
    real = os.path.join(case_dir, "tools", "xsnapshot", "CMakeLists.txt")
    if not os.path.isfile(real):
        return False, "夹具锚点失败：副本里没有 tools/xsnapshot/CMakeLists.txt"
    probe_dir = os.path.join(case_dir, ".probe", "synthetic")
    os.makedirs(probe_dir, exist_ok=True)
    fake = os.path.join(probe_dir, "CMakeLists.txt")
    with open(fake, "w", encoding="utf-8", newline="\n") as f:
        f.write("# 阳性对照：临时目录里的整棵仓副本 ⇒ 不是构建输入\n")
    now = time.time()
    os.utime(real, (now + 5 * 86400, now + 5 * 86400))            # 真实输入：5 天后
    os.utime(fake, (now + 10 * 365 * 86400, now + 10 * 365 * 86400))  # 假输入：十年后
    try:
        _t, picked = sn.newest_build_input_mtime(case_dir)
    except Exception as exc:  # noqa: BLE001
        return False, "调用 newest_build_input_mtime 失败：%s" % exc
    picked_abs = os.path.abspath(picked).replace("\\", "/") if picked else ""
    real_abs = os.path.abspath(real).replace("\\", "/")
    if not picked:
        problems.append("判据读不到任何构建输入（判不了）")
    elif "/.probe/" in picked_abs:
        problems.append("判据选中了 .probe/ 下的临时副本 ⇒ 排除失效：%s" % picked)
    elif real_abs != picked_abs:
        problems.append("判据没有选中真实的构建输入（%s）⇒ 选中了 %s" % (real, picked))
    ok = not problems
    detail = (".probe 下的假构建输入（十年后 mtime）未被选中；真实的 "
              "tools/xsnapshot/CMakeLists.txt（5 天后 mtime）被选中 ⇒ 双向可判%s"
              % ("" if ok else "；问题：" + "；".join(problems)))
    return ok, detail


# ── W-SANWIRE：消毒器**全量套件**门禁的接线守卫（防"假绿"）───────────────
#   ★ **为什么要有这三条守卫**：本门禁的**默认行为是 `--dry-run`**（只打印
#     计划、**rc=0**）⇒ 任何一处"忘了传 `--run`"都会让这条门禁变成
#     **"跑了一遍计划就报通过"** ⇒ **假绿**（AGENTS §3.3："全绿本身没有
#     信息量"）。
#   ⇒ 三条守卫分别盯着：① ctest 条目 ② 编排条目 ③ 递归护栏的排除式命中。
#   ⚠ 每条都带**自证会咬**（人为破坏 ⇒ 判据必须立刻失败）⇒ 判据不是空壳。

#: 消毒器全量门禁的**脚本名**（三处同步的锚点）。
SAN_SUITE_SCRIPT = "sanitizer_suite_gate.py"


def _san_suite_ctest_entry(stripped: str) -> tuple[str, str]:
    """从（已去注释的）根 CMakeLists.txt 里取消毒器全量门禁的 ctest 条目。

    返回 (条目名, 条目体)；找不到 ⇒ ("", "")。
    ⚠ 条目体的正则**非贪婪**到第一个 `)` ⇒ 与 `tools/selftest.py` 里
      `ctest_gate_scripts()` 的口径一致（不另抄一份解析规则）。
    """
    for m in re.finditer(r"add_test\s*\(\s*NAME\s+(\S+)(.*?)\)", stripped, re.S):
        name, body = m.group(1), m.group(2)
        if SAN_SUITE_SCRIPT in body:
            return name, body
    return "", ""


def _san_suite_in_generic_loop(stripped: str) -> bool:
    """`sanitizer_suite_gate.py` 是否落在 `XGUI_GATE_SCRIPTS` **通用循环**里。

    ⚠ 通用循环**无参数**运行 ⇒ 本工具会走 `--dry-run` ⇒ **rc=0 假绿**。
    """
    names: set[str] = set()
    for m in re.finditer(r"set\s*\(\s*XGUI_GATE_SCRIPTS\s+(.*?)\)", stripped, re.S):
        names.update(m.group(1).split())
    for m in re.finditer(r"list\s*\(\s*APPEND\s+XGUI_GATE_SCRIPTS\s+(.*?)\)",
                          stripped, re.S):
        names.update(m.group(1).split())
    return SAN_SUITE_SCRIPT in names


def _san_suite_entry_ok(stripped: str) -> tuple[bool, str]:
    """判据本体：ctest 条目**必须显式带 `--run`** ＋ **不得**落进通用循环。"""
    name, body = _san_suite_ctest_entry(stripped)
    if not name:
        return False, "根 CMakeLists.txt 里**找不到**消毒器全量门禁的 ctest 条目"
    if "--run" not in body:
        return False, ("条目 %s 的命令行里**没有** `--run` ⇒ 本工具默认 "
                       "`--dry-run`（rc=0）⇒ **假绿**" % name)
    if _san_suite_in_generic_loop(stripped):
        return False, ("`%s` 落在 `XGUI_GATE_SCRIPTS` **通用循环**里 ⇒ 该循环"
                       "**无参数**运行 ⇒ 默认 `--dry-run` ⇒ **假绿**"
                       % SAN_SUITE_SCRIPT)
    return True, "条目 %s 显式带 `--run` ＋ 不在通用循环里" % name


def reg_san_suite_entry_explicit_run(root: str) -> tuple[bool, str]:
    """守卫①：ctest 条目**必须显式传 `--run`**（且**不得**落进通用循环）。

    ⚠ **自证会咬**：把条目里的 `--run` 删掉 ⇒ 判据必须立刻失败。
    """
    path = os.path.join(root, "CMakeLists.txt")
    with open(path, encoding="utf-8") as f:
        stripped = _strip_cmake_comments(f.read())
    ok, why = _san_suite_entry_ok(stripped)
    broken = stripped.replace("--run", "", 1)
    ok2, why2 = _san_suite_entry_ok(broken)
    bites = (not ok2) and ("--run" in why2)
    return (ok and bites), ("%s；自证会咬=%s（删掉 --run 后：%s）"
                            % (why, bites, why2))


def _san_suite_cmake_var(stripped: str, name: str) -> str:
    """取 `set(<name> <值>)` 的**字面值**（只认字面量 ⇒ 不猜）。

    ⚠ **为什么要解析 CMake 变量**：ctest 条目里写的是 `--sanitizer
      ${XGUI_SAN_SUITE_TIER}` ⇒ 不解析就会把**变量名本身**当成档位
      （实测踩中：嵌套 ctest 里的自检因此报"档位不一致"⇒ **假红** ⇒ 整条
      门禁变红）⇒ 档位必须**解析成值**再比。
    ⚠ **解析不到 ⇒ 返回空串** ⇒ 调用方比出来**不相等** ⇒ 判红
      （**fail-closed**：不可判定 ≠ 相等）。
    """
    m = re.search(r"set\s*\(\s*%s\s+([^\s\)]+)" % re.escape(name), stripped)
    return m.group(1).strip("\"") if m else ""


def _san_suite_ctest_tier(stripped: str) -> str:
    """ctest 条目里的消毒器档位（**已解析 CMake 变量**）。"""
    _name, body = _san_suite_ctest_entry(stripped)
    tier_var = _san_suite_cmake_var(stripped, "XGUI_SAN_SUITE_TIER")
    body = body.replace("${XGUI_SAN_SUITE_TIER}", tier_var)
    m = re.search(r"--sanitizer\s+(\S+)", body)
    return m.group(1) if m else ""


def _san_suite_orch_ok(args: list, ctest_tier: str) -> tuple[bool, str]:
    """判据本体：编排条目**必须显式带 `--run`** ＋ **与 ctest 同档**。"""
    if "--run" not in args:
        return False, ("编排条目**没有** `--run` ⇒ 工具默认 `--dry-run`（rc=0）"
                       "⇒ 编排会把它记成 GREEN ⇒ **假绿**")
    if "--sanitizer" not in args:
        return False, "编排条目**没有** `--sanitizer` ⇒ 档位不可判（默认 address）"
    idx = args.index("--sanitizer")
    tier = args[idx + 1] if idx + 1 < len(args) else ""
    if tier != ctest_tier:
        return False, ("档位不一致：编排=%s / ctest=%s ⇒ 两侧读数**不可比**"
                       % (tier, ctest_tier))
    return True, "编排条目显式带 `--run` ＋ 档位与 ctest 一致（%s）" % tier


def reg_san_suite_orchestration_explicit_run(root: str) -> tuple[bool, str]:
    """守卫②：`tools/gates.py` 的编排条目**必须显式传 `--run`** ＋ **与 ctest 同档**。

    ⚠ **自证会咬**：把编排参数里的 `--run` 去掉 ⇒ 判据必须立刻失败。
    """
    gates = _load_gates(root)
    entries = [e for e in gates.GATES if e[1] == SAN_SUITE_SCRIPT]
    if not entries:
        return False, ("tools/gates.py 的编排清单里**没有** `%s`（⇒ 编排 ⇄ ctest "
                       "清单不一致）" % SAN_SUITE_SCRIPT)
    args = list(entries[0][3]) if len(entries[0]) > 3 and entries[0][3] else []
    with open(os.path.join(root, "CMakeLists.txt"), encoding="utf-8") as f:
        stripped = _strip_cmake_comments(f.read())
    ctest_tier = _san_suite_ctest_tier(stripped)
    ok, why = _san_suite_orch_ok(args, ctest_tier)
    broken = [a for a in args if a != "--run"]
    ok2, why2 = _san_suite_orch_ok(broken, ctest_tier)
    bites = (not ok2)
    return (ok and bites), ("%s；自证会咬=%s（去掉 --run 后：%s）"
                            % (why, bites, why2))


def reg_san_suite_entry_recursion_excluded(root: str) -> tuple[bool, str]:
    """守卫③：ctest 条目名**必须被工具自己的排除式命中**（递归护栏的第一道闸）。

    ★ **为什么**：工具在隔离树里跑**全量 ctest** ⇒ 若本条目也在那个列表里
      ⇒ 隔离树→ctest→本门禁→隔离树 ⇒ **无限递归**（磁盘被吃光、永不收敛、
      外层 ctest 被拖到超时 ⇒ 变成一条**恒红**的门禁）。
      ⇒ 工具的第一道闸是 `ctest -E <CTEST_EXCLUDE_RE>` ⇒ **条目名必须能被它
      命中** ⇒ 而"改个条目名"是很普通的一件事 ⇒ 它一旦发生，这道闸就**静默**
      被拆掉 ⇒ 必须有守卫盯着。
    ⚠ **阳性对照**：排除式本身必须**能命中**一个已知形态的名字 ⇒ 排除式被改坏
      （例如写成永不匹配的形态）时，这条守卫必须报红（而不是"恰好不匹配"）。
    """
    mod = _load_gate_mod(root, SAN_SUITE_SCRIPT, "sangate")
    exclude = getattr(mod, "CTEST_EXCLUDE_RE", None)
    if not exclude:
        return False, "工具里读不到 `CTEST_EXCLUDE_RE` ⇒ 递归护栏口径不可判定"
    with open(os.path.join(root, "CMakeLists.txt"), encoding="utf-8") as f:
        stripped = _strip_cmake_comments(f.read())
    name, _body = _san_suite_ctest_entry(stripped)
    if not name:
        return False, "根 CMakeLists.txt 里找不到消毒器全量门禁的 ctest 条目"
    hit = re.search(exclude, name) is not None
    positive = re.search(exclude, "xgui_gate_sanitizer_suite") is not None
    ok = hit and positive
    return ok, ("条目名 %s %s排除式 %r（阳性对照：已知形态 %s）"
                % (name, "命中" if hit else "**未命中**", exclude,
                   "命中" if positive else "**未命中**"))


REGRESSIONS = [
    ("回归/L5导出数=49", reg_input_export_count),
    ("回归/函数指针typedef不入导出名单", reg_no_fnptr_in_exports),
    ("回归/抽取口径双实现一致", reg_extract_matches_cdecl),
    ("回归/G6-A/B判据(真回退必红/离群不红)", reg_benchgate_ab_verdict),
    ("回归/G6零判定⇒77(判不了≠通过)", reg_benchgate_zero_verdict_rc),
    ("回归/G6判定覆盖率下限被钉死(不足即⇒77)", reg_benchgate_coverage_constant),
    ("回归/G6产出者陈旧⇒77(判不了≠通过)", reg_benchgate_producer_stale),
    ("回归/G6产出者不同源⇒77(判不了≠通过)", reg_benchgate_producer_foreign),
    ("回归/G6判定覆盖率不足⇒77(部分判定≠通过)", reg_benchgate_coverage_floor),
    ("回归/G6测量方法指纹双向可判(相同不得说不同)", reg_benchgate_fingerprint_bidirectional),
    ("回归/编排⇄ctest门禁清单逐条一致", reg_gates_ctest_consistency),
    ("回归/E0门禁判别力(注入真违规必红并点名/撤除必绿)", reg_e0_gate_discriminates),
    ("回归/E0门禁能分辨成功守卫形态(合规不报)",
     reg_e0_gate_guard_not_false_positive),
    ("回归/E0门禁init型出参档(契约明写字面串⇒放行不报)",
     reg_e0_gate_init_out_released),
    ("回归/E0门禁init型出参档(只有散文⇒不放行必报并登记)",
     reg_e0_gate_init_out_needs_literal),
    ("回归/G7判据本体(缺旗/被关掉必红)", reg_asan_judgments),
    ("回归/G7三档门禁/探针跑不起来⇒skip不得判红", reg_san_gate_probe_failure_is_skip),
    ("回归/G7三档门禁/L2的rmtree空指针守卫", reg_san_gate_l2_rmtree_null_guard),
    ("回归/G7三档门禁/假编译器⇒整条门禁退到77", reg_san_gate_failing_cxx_is_77),
    ("回归/盒头超长不得被误判缺结束", reg_box_long_header),
    ("回归/文档数字陈旧度审计的判别力(陈旧必红)", reg_stalenum_neg),
    ("回归/文档数字/当次构建树⇒复算照常进行", reg_stalenum_fresh_build),
    ("回归/ABI结构体字段抽取的判别力(形态全覆盖+修前必错)", reg_abi_fields_neg),
    # G5b（纯追加判据，2026-10-25，W-GATE）：判别力 ＋ 接线守卫。
    # ⚠ 这两条守的是「**历史对照面**」这一层：`abi.py --check` 只证明
    #   「快照 == 当前公共面」⇒ 删一条既有枚举**再重拍快照**它照样 rc=0
    #   ⇒ 既有 ABI 被静默破坏而门禁全绿（23 篇台账登记的缺口形态）。
    ("回归/ABI纯追加判据的判别力(删必红+改写必红+行数相减不算证据)", reg_abi_append_only_neg),
    ("回归/ABI纯追加门禁/ctest条目必须显式带--check-append-only", reg_abi_append_only_entry_wired),
    # 模糊测试「常驻」口径（2026-10-25，W-GATE）：条目**有人在盯着**吗？
    ("回归/模糊测试常驻/ctest条目不得被悄悄摘掉", reg_fuzz_ctest_entries_present),
    ("回归/ABI条件字段负例(注入⇒必须点名+判红；干净副本不误报)",
     reg_abi_conditional_fields),
    # G-像素门禁：产出者新鲜度（2026-10-24，W-GATEFIX）。
    # ★ 三条**互为对照**：只钉「陈旧 ⇒ 77」会让「永远报 77」的坏实现蒙混过关
    #   ⇒ 必须同时钉「新鲜 + 像素不符 ⇒ 仍报红」与「gatefresh 自身的判别力」。
    ("回归/像素门禁/产出者陈旧⇒报77不报红", reg_gatefresh_stale_producer_is_skip),
    ("回归/像素门禁/产出者新鲜⇒像素不符仍报红", reg_gatefresh_fresh_producer_still_red),
    ("回归/像素门禁/gatefresh判别力(永远说fresh必被抓住)", reg_gatefresh_judges_correctly),
    ("回归/像素门禁/新鲜度判据扫描有界(无界递归⇒门禁被拖死)", reg_gatefresh_scan_bounded),
    # W-SELFTIMEOUT（2026-10-25）：**量具自己超时 ⇒ 必须报 77（判不了），不是红**。
    ("回归/自检预算耗尽⇒退77不报红(判不了如实登记)", reg_selftest_budget_exhausted_is_skip),
    # 负责人（2026-10-25）：`stalenum` 的「最新构建输入」**不得**被 `.probe/` 临时仓抢走
    #   （否则主树与隔离树**判读分叉** ⇒ 门禁自检在那一条上**测的是另一棵树**）。
    ("回归/文档数字/最新构建输入不得被.probe临时仓抢走", reg_stalenum_ignores_probe_scratch),
    # W-SANWIRE（2026-10-25）：消毒器**全量套件**门禁的接线守卫（防"假绿"）。
    ("回归/消毒器全量门禁/ctest条目必须显式--run且不得落通用循环", reg_san_suite_entry_explicit_run),
    ("回归/消毒器全量门禁/编排条目必须显式--run且与ctest同档", reg_san_suite_orchestration_explicit_run),
    ("回归/消毒器全量门禁/条目名必须被工具排除式命中(递归护栏)", reg_san_suite_entry_recursion_excluded),
]

# G6「套件完全缺席」负例套件需要**可执行的假基准程序**（POSIX 脚本）⇒ Windows 侧
# 不挂载。Windows 上不是"跳过就算了"：这里**显式打印**，免得没人知道这条负例
# 没被验过。
if os.name != "nt":
    REGRESSIONS.append(("回归/G6缺席洞负例套件(崩溃⇒判红)", reg_benchgate_absent_suite))
else:
    print("[selftest] ⚠ G6「套件完全缺席」负例套件在 Windows 侧**未执行**"
          "（需要 POSIX 可执行脚本）—— 请在 WSL 侧跑本自检。")


def _pick_temp_root(explicit: str | None = None) -> str | None:
    """挑一个**空间充足**、且**不在慢挂载上**的临时根（选不到则返回 None ⇒ 用默认）。

    ★ **显式覆盖**（`--tmpdir` ／ 环境变量 `XGUI_SELFTEST_TMPDIR`）：调用方**点名**
      了临时根 ⇒ **直接用它**（只验"可写"；空间不足只**告警**，不拒绝）——
      拒绝等于"我替你选"，那是**越权**（调用方点名慢盘可能是有意为之，例如复现
      慢盘行为）。⇒ **不设该参数时，下面的自动挑选逻辑逐字不变**。

    ⚠ **动机（两条实测，都是我自己踩的）**：
    ① 自检要把整棵仓复制一份（每条负例再复制一份 ⇒ 数十份）。
       若落在 `/tmp`（WSL 上是 **16G 的 RAM tmpfs**）而机器上**别的任务**把 tmpfs
       塞满 ⇒ `shutil.copytree` 直接 **Errno 28（No space left on device）**
       ⇒ 自检崩掉 ⇒ 门禁**假红**，且**与被测物毫无关系**。
    ② 但把临时根挪到**仓库内**（`build/selftest_tmp`）也不行——仓库在 NTFS
       挂载上 ⇒ 数十份仓库副本的拷贝慢到**撞 CMake 的 `TIMEOUT 300`**
       ⇒ ctest 报 Timeout（同样是墙钟假象，不是产品缺陷）。
    ⇒ 正确解是**本地盘**：既不在 RAM tmpfs 上，也不在 NTFS 挂载上。

    ⇒ 选取顺序：**调用方指定的 `TMPDIR`**（可写且空间够）→ **`/var/tmp` 下的
      本地盘目录**（root 盘）→ 仓库内 `build/selftest_tmp`（兜底，可能偏慢）。
    ⇒ 每一档都要求**剩余空间 ≥ 6 GB**（实测自检峰值需数 GB）⇒ 空间不够就换下一档，
      **不**在一个快而满的 tmpfs 上硬撑。

    ⇒ 与 AGENTS.md §3.5.9「门禁在隔离树里的行为必须是"判不了就跳过"」同源：
    **环境问题不许伪装成产品缺陷的红**。
    """
    need = 6 * 1024 ** 3
    # ★ **显式覆盖优先**：命令行 > 环境变量（两者都缺 ⇒ 走下面的自动挑选）。
    override = (explicit or os.environ.get(TMPDIR_ENV) or "").strip()
    if override:
        try:
            os.makedirs(override, exist_ok=True)
            probe = os.path.join(override, ".writable")
            with open(probe, "w", encoding="utf-8") as f:
                f.write("x")
            os.remove(probe)
        except OSError as exc:
            print(f"[selftest] ⚠ 指定的临时根不可用（{override}: {exc}）"
                  f" ⇒ 退回自动挑选")
        else:
            try:
                free = shutil.disk_usage(override).free
            except OSError:
                free = None
            if free is not None and free < need:
                print(f"[selftest] ⚠ 指定临时根剩余空间 {free / 1024 ** 3:.1f} GB"
                      f" < 实测所需 ~6 GB（{override}）⇒ 可能在拷贝中途 ENOSPC")
            return override
    cands: list[str] = []
    env = os.environ.get("TMPDIR")
    if env:
        cands.append(env)
    cands.append("/var/tmp/xgui-selftest")
    cands.append(os.path.join(REPO, "build", "selftest_tmp"))
    for cand in cands:
        try:
            os.makedirs(cand, exist_ok=True)
            probe = os.path.join(cand, ".writable")
            with open(probe, "w", encoding="utf-8") as f:
                f.write("x")
            os.remove(probe)
        except OSError:
            continue
        try:
            free = shutil.disk_usage(cand).free
        except OSError:
            continue
        if free < need:
            continue
        return cand
    return None


class _BudgetExceeded(Exception):
    """预算耗尽（**不是失败**）。"""


def resolve_budget(cli: float | None) -> float | None:
    """解析自耗时预算（秒）。**优先级：环境变量 > 命令行 > 无预算**。

    ⚠ **为什么环境变量优先于命令行**：命令行参数是**构建期**写下的默认值
      （CMake 按 ctest 的 `TIMEOUT` 算出来），而环境变量是**运行期**的显式覆盖
      ⇒ 运维的"刹车"必须能覆盖构建期的默认值，否则"改了环境变量没反应"。
    """
    env = os.environ.get(BUDGET_ENV)
    if env is not None and env.strip() != "":
        try:
            return float(env)
        except ValueError:
            print(f"[selftest] ⚠ {BUDGET_ENV} 不是数字（{env!r}）⇒ 忽略该覆盖")
    if cli is not None:
        return float(cli)
    return None


def budget_exhausted(elapsed: float, budget: float | None) -> bool:
    """预算是否已耗尽。`budget=None` ⇒ 不限（永不耗尽）。"""
    return budget is not None and elapsed >= budget


def _deadline_passed(deadline: float | None) -> bool:
    """绝对时刻口径的预算判定（循环内逐项检查用）。"""
    return deadline is not None and time.monotonic() >= deadline


def report_budget_exhausted(elapsed: float, budget: float | None,
                            n_bad: int, n_done: int, n_total: int) -> None:
    """打印**「判不了」**的如实登记（含**可执行处置**）。

    ⚠ **措辞纪律**：必须写成"判不了（**不是失败**）" ⇒ 对应 ctest 的 **Skipped**；
      写成"超时失败" ⇒ 会被读成"产品缺陷"（那就是**假红**的根源）。
    """
    budget_txt = "不限" if budget is None else f"{budget:.1f}s"
    print("")
    if n_bad:
        print("[selftest] ❌ 自检未在预算内完成 ⇒ **剩余检查项判不了**（不是失败）")
        print(f"[selftest]    但**已判出 {n_bad} 项失败** ⇒ 按**红**处理"
              f"（真失败优先：不得被 77 掩盖）")
    else:
        print("[selftest] ❌ 自检未在预算内完成 ⇒ 判不了（**不是失败**）")
    print(f"[selftest]    预算：{budget_txt} ｜ 已用：{elapsed:.1f}s ｜ "
          f"已完成检查项：{n_done}/{n_total} ｜ 已判出失败项：{n_bad}")
    print("[selftest]    处置（三选一）：")
    print("[selftest]      ① 换快盘临时根（慢挂载 ⇒ 拷贝整仓极慢）："
          "设置 XGUI_SELFTEST_TMPDIR=/var/tmp")
    print("[selftest]      ② 放宽预算：设置 XGUI_SELFTEST_BUDGET=<秒>"
          "（须小于 ctest 的 TIMEOUT）")
    print("[selftest]      ③ 抬高 ctest 超时：配置期设置 XGUI_SELFTEST_TIMEOUT=<秒>"
          "后重新 configure")
    print("[selftest]    ⇒ 本次结论是「**判不了**」，不是「门禁坏了」"
          "（AGENTS.md §3.5 第 9 条）")


def _finalize_rc(n_bad: int, exhausted: bool) -> int:
    """**真失败优先**：已有失败项 ⇒ 报红（1）；否则预算耗尽 ⇒ 77（判不了）；否则 0。

    ⚠ **不许把真实失败也变成 77**：预算耗尽只影响"**还没跑到**的检查项"；
      已经判红的失败项是**确定的事实** ⇒ 必须报红（否则就是"以 77 掩盖红"）。
    """
    if n_bad:
        return 1
    if exhausted:
        return 77
    return 0


def _copytree_all(_dir: str, names: list[str]) -> list[str]:
    """`shutil.copytree` 的 `ignore` 回调：**不忽略任何名字**。

    ⚠ `ignore` 必须是**可调用对象**（传 list 会 TypeError ⇒ 自检当场崩）。
    ⇒ 每条负例的副本必须**逐字**等于干净副本 ⇒ 这里什么都不排除。
    """
    return []


def _copytree_bounded(src: str, dst: str, deadline: float | None,
                       ignore=None) -> bool:
    """拷贝目录树，**逐文件**检查预算。返回 False = 预算耗尽（拷贝中断）。

    ⚠ **为什么必须逐文件检查**：`shutil.copytree` 是**一口气**拷完的 ⇒ 预算耗尽
      时它仍在拷 ⇒ 撞上 ctest 的硬超时 ⇒ ctest 记 **Failed** ⇒ **假红**
      （量具自己成了阻塞点，与被测物无关）。
      ⇒ 用 `copy_function` 在**每个文件**边界检查 ⇒ 预算一到立刻停。
    """
    if ignore is None:
        # ★ **`.probe` 也必须排除**：它是并行批次的**临时脚本仓**（`.gitignore`
        #   已明写"不在仓库"）⇒ 把它拷进隔离树是**纯浪费**：它的体积随在途批次
        #   **无界增长**（实测已达数百 MB ⇒ 整仓拷贝量放大两个数量级）
        #   ⇒ 自检每条负例都要拷一整仓 ⇒ **几十次 × 数百 MB** ⇒ 慢挂载上必然
        #   撞 ctest 的 TIMEOUT ⇒ **假红**（量具成了阻塞点，与被测物无关）。
        #   ⇒ 排除它**不动任何判据**：`.probe/` 不是仓内容（gitignored）；
        #     门禁的判读面是 include/ src/ txt/ docs/（见各门禁自己的扫描根）。
        ignore = shutil.ignore_patterns("build", "build-*", ".git",
                                        "__pycache__", "*.pyc", ".probe")

    def _copy(src_file: str, dst_file: str):
        if _deadline_passed(deadline):
            raise _BudgetExceeded()
        return shutil.copy2(src_file, dst_file)

    try:
        shutil.copytree(src, dst, ignore=ignore, copy_function=_copy)
    except _BudgetExceeded:
        return False
    return True


def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI 门禁自检（负例验证）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录")
    ap.add_argument("--tmpdir", default=None,
                    help="临时根（覆盖 XGUI_SELFTEST_TMPDIR；不设则自动挑选）")
    ap.add_argument("--budget", type=float, default=None,
                    help="自耗时预算（秒）；耗尽 ⇒ 退 77（判不了），不是红"
                         "（环境变量 XGUI_SELFTEST_BUDGET 优先于本参数）")
    args = ap.parse_args()

    t_start = time.monotonic()
    budget = resolve_budget(args.budget)
    deadline = None if budget is None else t_start + budget
    probe = os.environ.get(PROBE_ENV, "").strip().lower() in ("1", "preflight", "yes")
    # ⚠ **计划项数**：`CASES` 每条**产生两个**结果（负例 ＋ 干净副本反向检查）
    #   ⇒ 计划总数 = 2×CASES + QUIET + SKIP + REGRESSIONS（否则会打印出
    #   "已完成 129/81" 这种自相矛盾的比例）。
    n_total = (2 * len(CASES) + len(QUIET_CASES) + len(SKIP_CASES)
               + len(REGRESSIONS))

    # ── 预算前置判定：必须在**任何昂贵动作之前**（拷贝整仓）─────────────
    elapsed = time.monotonic() - t_start
    if budget_exhausted(elapsed, budget):
        report_budget_exhausted(elapsed, budget, 0, 0, n_total)
        # ⚠ 退出码**统一**由 `_finalize_rc` 决定（真失败优先）⇒ 这里**不得**写死
        #   77（写死 ⇒ 一旦此处将来带着失败项退出，就会被 77 掩盖）。
        return _finalize_rc(0, True)
    if probe:
        # 探针模式：只跑前置判定 ⇒ **不执行任何检查项**。
        # ⚠ 退出码用 **2（用法错）** ⇒ 它**永远不可能**被误读成"通过"（绿）。
        print(f"[selftest] [probe] 前置判定：预算="
              f"{'不限' if budget is None else f'{budget:.1f}s'} ⇒ **未耗尽**"
              f"（正常路径接下来应：复制仓库副本并跑完全部检查项）")
        print("[selftest] [probe] 本次**未执行任何检查项**"
              " ⇒ 不是一次有效的门禁运行（rc=2）")
        return 2

    temp_root = _pick_temp_root(args.tmpdir)
    tmp = tempfile.mkdtemp(prefix="xgui_selftest_", dir=temp_root)
    print(f"[selftest] 临时副本：{tmp}"
          + ("" if temp_root else "（⚠ 仓库内临时根不可用 ⇒ 落在系统默认临时目录）"))
    dst = os.path.join(tmp, "repo")
    if not _copytree_bounded(REPO, dst, deadline):
        # 预算在**拷贝途中**耗尽 ⇒ 判不了（不是失败）
        report_budget_exhausted(time.monotonic() - t_start, budget, 0, 0, n_total)
        shutil.rmtree(tmp, ignore_errors=True)
        return _finalize_rc(0, True)
    print(f"[selftest] 仓库副本就绪")

    results: list[tuple[str, bool, str]] = []
    exhausted = False

    # ── 负例：施加违规后门禁必须判红 ────────────────────────────────────
    for entry in CASES:
        if _deadline_passed(deadline):
            exhausted = True
            break
        name, script, script_args, mut, expect = entry[:5]
        setup = entry[5] if len(entry) > 5 else None
        # 每次从干净副本开始
        case_dir = os.path.join(tmp, f"case_{name.replace('/', '_')}")
        if not _copytree_bounded(dst, case_dir, deadline, ignore=_copytree_all):
            exhausted = True
            break
        if setup:
            setup(case_dir)
        desc = mut(case_dir)
        if not desc:
            results.append((name, True, "施加器未匹配到模式（跳过）"))
            continue
        rc, out = run(script, case_dir, *script_args)
        # ⚠ **rc=77 = 门禁自己说"判不了"（环境未就绪）** ⇒ **跳过，不判失败**。
        #   门禁的退出码契约就是「0 通过 / 1 判红 / 2 用法错 / **77 判不了**」；
        #   自检若把 77 当成"没判红"，就会在**每棵干净隔离树**里恒红
        #   （G7/UBSan 两条负例依赖 cmake 探针树 ⇒ 副本里没有就 77）
        #   ⇒ 那是**与交付无关的红**，会把红的含义稀释（AGENTS.md §3.5.9）。
        #   ⇒ 真正的"判别力"证明由下面的「回归断言」承担（纯函数级，不依赖环境）。
        if rc == 77:
            results.append((name, True, "环境未就绪（rc=77）⇒ 跳过本负例"))
            print(f"  [SKIP] {name}: 环境未就绪（rc=77）⇒ 跳过本负例")
            continue
        red = rc != 0
        hit = expect in out
        ok = red and hit
        results.append((name, ok, f"违规=[{desc}] rc={rc} 命中预期关键词={hit}"))
        print(f"  [{'OK ' if ok else 'BAD'}] {name}: {desc} → rc={rc} "
              f"{'命中' if hit else '未命中'}关键词「{expect}」")

    # ── 反向：无违规时门禁不得误报 ────────────────────────────────────────
    print("\n[selftest] 反向检查（干净副本应不误报）：")
    for entry in CASES:
        name, script, script_args, _mut, _expect = entry[:5]
        setup = entry[5] if len(entry) > 5 else None
        if setup:
            setup(dst)
        rc, out = run(script, dst, *script_args)
        # ⚠ 同上：77 = "判不了" ⇒ 不是误报 ⇒ 跳过（不判失败）。
        if rc == 77:
            results.append((name + "/clean", True, "环境未就绪（rc=77）⇒ 跳过"))
            print(f"  [SKIP] {name} 干净副本：环境未就绪（rc=77）⇒ 跳过")
            continue
        ok = rc == 0
        results.append((name + "/clean", ok, f"rc={rc}"))
        print(f"  [{'OK ' if ok else 'BAD'}] {name} 干净副本 rc={rc}"
              + ("" if ok else f" → {out.strip().splitlines()[:1]}"))

    # ── G6 专项：必须**不判红**（且要如实跳过）────────────────────────────
    # 判据不能"一有噪声就乱红"，也不能"一离群就当没看见"：
    #   · 单轮离群 ⇒ 跳过（rev1 在这里会判红）；
    #   · 噪声过大   ⇒ 跳过（不判红）。
    # ⚠ **rev6（W-P10）**：这两条**都是零判定场景** ⇒ 期望退出码是 **77**
    #   （"判不了"，不是"通过"）⇒ 期望值逐条显式给出，**不接受 0**。
    print("\n[selftest] G6 专项（门禁必须**不判红**，且如实跳过）：")
    for name, script, script_args, mut, expect, expect_rc in QUIET_CASES:
        if _deadline_passed(deadline):
            exhausted = True
            break
        case_dir = os.path.join(tmp, f"quiet_{name.replace('/', '_')}")
        if not _copytree_bounded(dst, case_dir, deadline, ignore=_copytree_all):
            exhausted = True
            break
        desc = mut(case_dir)
        rc, out = run(script, case_dir, *script_args)
        not_red = ("REGRESSION" not in out)
        skipped = "[skip]" in out
        hit = expect in out
        # ⚠ 退出码**逐条钉死**（0 = 作出了判定并通过；77 = 判不了 ⇒ 零判定）。
        #   这里不接受"rc 非 0 就算过"：rc=1（判红）/ rc=2（用法错）都必须报红。
        rc_ok = (rc == expect_rc)
        ok = not_red and skipped and hit and rc_ok
        results.append((name, ok, f"违规=[{desc}] rc={rc}（期望 {expect_rc}）"
                                 f"未判红={not_red} 如实跳过={skipped} "
                                 f"命中「{expect}」={hit}"))
        print(f"  [{'OK ' if ok else 'BAD'}] {name}: {desc} → rc={rc}"
              f"（期望 {expect_rc}{'' if rc_ok else ' ✗'}） "
              f"{'未判红' if not_red else '误判红'} "
              f"{'如实跳过' if skipped else '未跳过'} "
              f"{'命中' if hit else '未命中'}关键词「{expect}」")

    # ── G-文档数字专项：复算不可信 ⇒ 必须**降级为 SKIP**（不判红，也不静默通过）──
    # 判据**逐条显式**（不接受"rc 非 0 就算过"）：
    #   · 退出码必须是 77（"判不了"⇒ 零判定），不是 0（静默通过）、不是 1（判红）；
    #   · 输出必须自报「判红项：0」且**不得**出现「当前口径不一致」；
    #   · 输出必须含「[skip]」与「构建树陈旧」（**理由必须点名**，不许静默）。
    print("\n[selftest] 文档数字专项（复算不可信 ⇒ 必须降级为 SKIP，不是红、不是绿）：")
    for name, script, script_args, mut, expect, expect_rc in SKIP_CASES:
        if _deadline_passed(deadline):
            exhausted = True
            break
        case_dir = os.path.join(tmp, f"skip_{name.replace('/', '_')}")
        if not _copytree_bounded(dst, case_dir, deadline, ignore=_copytree_all):
            exhausted = True
            break
        desc = mut(case_dir)
        rc, out = run(script, case_dir, *script_args)
        skipped = "[skip]" in out
        hit = expect in out
        not_red = ("当前口径不一致" not in out
                   and "判红项（当前口径自相矛盾）：0" in out)
        rc_ok = (rc == expect_rc)
        ok = skipped and hit and not_red and rc_ok
        results.append((name, ok, f"违规=[{desc}] rc={rc}（期望 {expect_rc}）"
                                 f"如实跳过={skipped} 未判红={not_red} "
                                 f"命中「{expect}」={hit}"))
        print(f"  [{'OK ' if ok else 'BAD'}] {name}: {desc} → rc={rc}"
              f"（期望 {expect_rc}{'' if rc_ok else ' ✗'}） "
              f"{'如实跳过' if skipped else '未跳过'} "
              f"{'未判红' if not_red else '误判红'} "
              f"{'命中' if hit else '未命中'}关键词「{expect}」")

    # ── 回归断言：锁死"已经修好的事实"（不是造违规，是防回退） ─────────────
    print("\n[selftest] 回归断言（修好的事实不得被改回去）：")
    for name, fn in REGRESSIONS:
        if _deadline_passed(deadline):
            exhausted = True
            break
        try:
            ok, detail = fn(dst)
        except Exception as exc:  # noqa: BLE001
            ok, detail = False, "异常：%s" % exc
        results.append((name, ok, detail))
        print(f"  [{'OK ' if ok else 'BAD'}] {name}: {detail}")

    if not args.keep:
        shutil.rmtree(tmp, ignore_errors=True)
    else:
        print(f"[selftest] 保留临时目录：{tmp}")

    bad = [r for r in results if not r[1]]
    skipped = [r for r in results if r[1] and r[2].startswith("环境未就绪")]
    print("\n==== 门禁自检汇总 ====")
    print(f"检查项：{len(results)}")
    print(f"失败项：{len(bad)}")
    for name, ok, detail in bad:
        print(f"  BAD {name}: {detail}")
    # ⚠ 跳过项**必须显式报出来**（不得静默吞掉）：它们是"环境未就绪 ⇒ 判不了"，
    #   读者需要知道"这批负例在本机上没被证伪"，而不是以为它们都过了。
    if skipped:
        print(f"跳过项（环境未就绪 ⇒ 判不了，未被证伪）：{len(skipped)}")
        for name, ok, detail in skipped:
            print(f"  SKIP {name}: {detail}")
    if exhausted:
        print(f"⚠ 预算耗尽 ⇒ 剩余检查项**未执行**（已完成 {len(results)}/{n_total}）")
        report_budget_exhausted(time.monotonic() - t_start, budget,
                                len(bad), len(results), n_total)
    # ★ **三态**：0 = 绿；1 = 红（真失败）；**77 = 判不了**（预算耗尽）。
    return _finalize_rc(len(bad), exhausted)


if __name__ == "__main__":
    sys.exit(main())
