#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁 G7 延伸：消毒器**全量复测**门禁（隔离树 + 插桩证实 + 诊断三分类）
# -----------------------------------------------------------------------------
#  文件:   sanitizer_suite_gate.py
#  模块:   tools（门禁工具）
#  职责:   在**隔离树**上按消毒器构型构建 ⇒ 证实被测二进制**真带插桩** ⇒ 跑全量
#          ctest ⇒ 把消毒器输出**逐条**分成「产品缺陷 / 工具自带故意探针 / 良性
#          输出」三类 ⇒ 三态退出（0 / 1 / 77）
#  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
# -----------------------------------------------------------------------------
#  说明:
#  **为什么要有这个门禁**：仓内已有的 `asan_gate.py` / `ubsan_gate.py` /
#  `tsan_gate.py` 只保证「这套旗子真的开着、且真能把缺陷变成红灯」（旗串落位 +
#  判别力自检），**不含**「全量套件在消毒器下没有产品级报告」这一半 ⇒ 而这一半
#  此前**只能人工**在隔离树上跑 ⇒ 读数无法复现、无法被机器判定 ⇒ 任何一次
#  "只跑 Debug / 只跑一半 / 在没插桩的二进制上看 0 诊断" 都会静默通过。
#
#  **三条防线**（缺一条就退化成"跑完了但什么也没保证"）：
#    ① **隔离树**：从 `git archive HEAD` 抽一份**干净**副本再构建 ⇒ 在途改动
#       进不来、构建产物不污染主树；抽完**断言关键路径齐全**（缺一 ⇒ 判不了）。
#    ② **插桩证实（三证，缺一不可）**：`ldd` 原文命中消毒器运行时 ＋ `nm -D`
#       的 `__asan_*` / `__ubsan_*` / `__tsan_*` 符号计数 ＋ **阳性对照**（用
#       **产品构建用的同一套旗串**编译一个故意触发缺陷的小程序 ⇒ 必须真的报出
#       来；再用**去掉旗串**的对照组证明"报出来"确实由旗串带来）。⇒ **证不了
#       插桩 ⇒ 不得判绿**。
#    ③ **诊断三分类**：消毒器输出**按 ctest 条目归属**后**逐条**点名（文件:行、
#       线程、访问的变量、缺的 happens-before 边），分成「产品代码的真实问题
#       （⇒ 红）」、「**工具自带的故意探针**（`tools/{asan,ubsan,tsan}_gate.py`
#       与 `tools/watch_san.sh` 故意制造的 UB / 竞争 ⇒ 预期被抓住，**不算**产品
#       缺陷）」、「**良性输出**（如 TSan 的高熵 ASLR 布局提示 ⇒ **零信息量**，
#       单独归类，**不得当问题**）」。
#
#  **退出码口径**（三态 + 用法错）：0 = 跑完且无产品级问题；1 = 有产品级问题
#  （逐条点名）；**77 = 环境未就绪 / 判不了**（构建失败 / 插桩未被证实 / 磁盘不足
#  / 工具链缺失 / 计数口径漂移 ⇒ **绝不当绿**）；2 = 用法错（含**不合法消毒器组
#  合**）。**默认不阻断**：默认 `--dry-run` 只打印计划并退出 0 ⇒ 真跑必须显式
#  `--run` ⇒ 接进 ctest 也不会在无人构建窗口里乱动主树。
# -----------------------------------------------------------------------------
#  依赖:   仅 Python 标准库 ＋ 外部工具链（git / cmake / ctest / C++ 编译器）
#  导出:   无（工具脚本）
#  不变量: 只写隔离树与日志目录；**不写仓库任何文件**；退出码 0=绿 / 1=红 /
#           77=判不了（不是绿）/ 2=用法错
#  线程:   无
# -----------------------------------------------------------------------------
#  变更:
#      2026-10-25  rev1  初版（W-SANGATE）：隔离树构建 + 插桩三证 + 全量 ctest
#                     三类计数与自校验 + 消毒器输出**按条目归属**的三分类 +
#                     三态退出 + JSON 摘要
#      2026-10-25  rev2  加 `--inject-fault benign`：**良性输出阳性对照** ——
#                     实测本机 TSan **不打印**高熵 ASLR 布局提示（stdout/stderr
#                     均 0 命中）⇒ 真实运行里良性样本天然为 0 ⇒ "良性单独归类、
#                     不得当问题"这条判据只有合成自检可证 ⇒ 补真实运行的阳性
#                     对照（期望：良性 ≥ 1、产品 = 0、退出码仍为 0）
#                     ⚠ 同时实测踩中并修掉：注入片段**自身**违反仓内 L003
#                     （行宽 125 > 120）⇒ lint 门禁红 + selftest 级联红 ⇒
#                     读数被污染、整体误判红 ⇒ 注入片段必须自身通过 lint
#      2026-10-25  rev3  补**递归护栏**（本门禁接进 ctest 后的生死线）：
#                     本门禁在隔离树里跑全量 ctest ⇒ 若它自己也进 ctest 列表 ⇒
#                     隔离树→ctest→本门禁→隔离树 ⇒ **无限递归** ⇒ 两道闸：
#                     ① 嵌套 ctest 用 `-E` 排除本门禁自己的条目（且 `ctest -N`
#                        用**同一**排除式 ⇒ 计数口径不漂移）② 环境变量标记
#                     `XGUI_SAN_SUITE_NESTED` ⇒ 本进程拒绝再跑（退 77 ⇒ ctest
#                     记 "Skipped"，由仓内统一 SKIP_RETURN_CODE 77 兜住）
#                     另：摘要 JSON 的 `version` 改为**从盒式头自读** rev ⇒
#                     版本号不再与代码漂移
#      2026-10-25  rev4  W-SANWIRE：★ **默认清理**（磁盘单调增长的清偿）——
#                     跑完（绿/红/77 都一样）后清理**自己的工作根**（隔离树 ＋
#                     构建树 ＋ 中间日志）⇒ 每次全量 ctest **不再净漏 ~0.5 GB**
#                     ⇒ 门禁自己不能成为阻塞点（磁盘被占满 ⇒ 别的门禁假红）。
#                     **保留**：JSON 摘要 ＋ 精简日志（`sangate-run.log`）；
#                     `--keep-work-dir` ⇒ **原样保留现场**（排障用；与
#                     `tools/selftest.py --keep` 同族口径；也是「清理不是无条件
#                     删」的阳性对照）。★ 清理**只删带标记文件**的目录（复用
#                     `safe_rmtree` 的既有机制）⇒ **不引入**无保护的 rmtree。
#                     ⚠ **判定语义一字未动**（退出码口径 / 三分类口径 / 计数
#                     自校验全部保持原样；清理只发生在结论落定**之后**）。
# =============================================================================
"""XGUI 消毒器全量复测门禁（隔离树 · 插桩证实 · 诊断三分类 · 三态退出）。"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time

# ── 常量 ──────────────────────────────────────────────────────────────────
#: 本门禁支持的三档（与根 CMakeLists.txt 的 `XGUI_SANITIZE` 取值域对齐，
#: 但**不含** `fuzz`：fuzz 档只编 clang 靶子，不是"全量套件复测"）。
SUPPORTED = ("address", "undefined", "thread")

#: 每档的运行时库名（`ldd` 证据的命中目标）。
RUNTIME_LIB = {
    "address": "libasan.so.8",
    "undefined": "libubsan.so.1",
    "thread": "libtsan.so.2",
}

#: 每档的插桩符号前缀（`nm -D` 证据的计数目标）。
SYMBOL_PREFIX = {
    "address": "__asan_",
    "undefined": "__ubsan_",
    "thread": "__tsan_",
}

#: **探针基名**（工具自带的故意探针）：命中即归「工具自带探针」类。
#:   ⚠ 这几个文件名分别来自 `tools/asan_gate.py`（asan_probe.cpp）、
#:     `tools/ubsan_gate.py`（ubsan_probe.cpp）、`tools/tsan_gate.py`
#:     （tsan_probe.cpp）与 `tools/watch_san.sh`（san_probe.cpp）⇒
#:     它们**故意制造** UB / 竞争 ⇒ 被抓住是**预期行为**，不是产品缺陷。
PROBE_BASENAMES = ("asan_probe.cpp", "ubsan_probe.cpp", "tsan_probe.cpp",
                    "san_probe.cpp")

#: **自带故意探针的 ctest 条目**（门禁脚本自己的 L0 判别力自检会跑探针 ⇒
#:   它们的输出里**必然**出现消毒器报告 ⇒ 那是**预期**产物，不是产品缺陷）。
#:   ⚠ 口径与根 CMakeLists.txt 的 `list(APPEND XGUI_GATE_SCRIPTS …)` 对齐
#:     （条目名 = `xgui_gate_<脚本名>`）。
PROBE_ENTRIES = ("xgui_gate_asan_gate.py", "xgui_gate_ubsan_gate.py",
                 "xgui_gate_tsan_gate.py")

#: 隔离树必须齐全的关键路径（抽完**逐个断言**，缺一 ⇒ 判不了 ⇒ 77）。
REQUIRED_PATHS = ("tools", "tests", "src", "include", "CMakeLists.txt",
                  "docs/ABI")

#: **递归护栏**（本门禁被接进 ctest 后的**生死线**）。
#:
#:   ⚠ **危害机制**：本门禁在隔离树里跑**全量 ctest** ⇒ 若本门禁自己也进了 ctest
#:     条目列表 ⇒ 隔离树里的 ctest 会**再跑本门禁** ⇒ 再建一棵隔离树 ⇒ 再跑
#:     全量 ctest ⇒ **无限递归**（每层都要重建整棵树 ⇒ 永不收敛、磁盘被吃光、
#:     而且外层 ctest 会被拖到超时 ⇒ 变成一条**恒红**的门禁）。
#:   ⇒ 两道闸（缺一道仍可能递归）：
#:     ① 跑嵌套 ctest 时用 `-E` **排除**本门禁自己的条目（连跑都不跑）⇒
#:        ★ 必须**同一个排除式**也用于 `ctest -N` ⇒ 否则"总数口径"会差 1 ⇒
#:          计数自校验会误判"口径漂移"（⇒ 假 77）。
#:     ② 环境变量标记 ⇒ 即使条目名改了、① 失配，本进程也**拒绝再跑**（退 77
#:        ⇒ ctest 记 "Skipped"，由仓内统一的 SKIP_RETURN_CODE 77 声明兜住）。
NEST_ENV = "XGUI_SAN_SUITE_NESTED"
#: 嵌套 ctest 的排除式（只排**本门禁自己**，**不得**放宽到 asan/ubsan/tsan 门禁
#:   —— 那三个条目的输出正是"工具自带故意探针"的来源 ⇒ 排掉它们会让工具失去
#:   "把预期产物与产品缺陷分开"的能力）。
CTEST_EXCLUDE_RE = "sanitizer_suite|san_suite_gate"

#: **良性输出**（零信息量，**不得当问题**）：
#:   · TSan 在高熵 ASLR 宿主上每次启动先打印布局提示，然后**自行 re-exec**
#:     成固定地址空间再正常跑 ⇒ 与"插没插桩"**零信息量**。
#:   ⚠ 口径与 `tools/tsan_gate.py` 的 `BENIGN_RE` 一致（避免两把尺漂移）。
BENIGN_PATTERNS = (
    re.compile(r"memory layout is incompatible, possibly due to high-entropy ASLR"),
    re.compile(r"Re-execing with fixed virtual address space"),
)

#: 消毒器报告的**起始行**模式（用于把大段输出切成"一条条报告"）。
REPORT_STARTS = (
    ("address", re.compile(r"ERROR:\s*AddressSanitizer")),
    ("leak", re.compile(r"ERROR:\s*LeakSanitizer")),
    ("undefined", re.compile(r"runtime error:")),
    ("thread", re.compile(r"WARNING:\s*ThreadSanitizer:\s*data race")),
)

#: 报告正文的**续行**模式（收集点名所需的证据行）。
REPORT_CONT = (
    re.compile(r"^\s*#\d+\s+0x[0-9a-f]+\s+in\s+\S+"),
    re.compile(r"^\s*(?:READ|WRITE) of size \d+"),
    re.compile(r"^\s*Previous (?:read|write) of size \d+"),
    re.compile(r"^\s*Location is "),
    re.compile(r"^\s*\S* is located \d+ bytes"),
    re.compile(r"^\s*(?:allocated|freed) by thread "),
    re.compile(r"^\s*Thread \S+ \(tid="),
    re.compile(r"^\s*Mutex M\d+"),
    re.compile(r"^\s*SUMMARY: \w*Sanitizer"),
)

#: 编译/链接旗里与消毒器**相关**的记号（用于抽"同一套旗串"）。
SAN_COMPILE_RE = re.compile(
    r"^-f(?:sanitize|no-sanitize|no-omit-frame-pointer|PIE)")
SAN_LINK_RE = re.compile(r"^(?:-f(?:sanitize|no-sanitize)|-pie$)")

#: 探针源码（每档一个，**故意**触发该档的缺陷）。
PROBE_SOURCES = {
    "address": """// W-SANGATE 阳性对照探针（故意堆越界）：malloc(8) 后写 p[8]。
#include <cstdlib>
int main() {
    char* p = static_cast<char*>(std::malloc(8));
    p[8] = 'x';
    std::free(p);
    return 0;
}
""",
    "undefined": """// W-SANGATE 阳性对照探针（故意有符号整数溢出）。
int main() {
    volatile int v = 2147483647;
    v = v + 1;
    return v == 0 ? 1 : 0;
}
""",
    "thread": """// W-SANGATE 阳性对照探针（故意数据竞争）：两线程无同步地改同一全局。
#include <thread>
static volatile int g_counter = 0;
static void bump() {
    for (int i = 0; i < 100000; ++i) { g_counter += 1; }
}
int main() {
    std::thread a(bump), b(bump);
    a.join(); b.join();
    return 0;
}
""",
}

#: 每档的"报告确实出现"的判据（阳性对照的阳性判据）。
PROBE_REPORT_RE = {
    "address": re.compile(r"ERROR:\s*AddressSanitizer|AddressSanitizer:DEADLYSIGNAL"
                          r"|SUMMARY:\s*AddressSanitizer"),
    "undefined": re.compile(r"runtime error:|SUMMARY:\s*UndefinedBehaviorSanitizer"),
    "thread": re.compile(r"WARNING:\s*ThreadSanitizer:\s*data race"
                         r"|SUMMARY:\s*ThreadSanitizer"),
}

#: 运行时**自己起不来**的形态 ⇒ 环境未就绪（77），不是"尺子坏了"（红）。
PROBE_RUNTIME_FATAL_RE = re.compile(
    r"ASan runtime does not come first|Shadow memory range interleaves"
    r"|failed to mmap|CHECK failed|AddressSanitizer failed to allocate"
    r"|unexpected memory mapping|FATAL: ThreadSanitizer")

#: **本工具造过**的目录的标记文件（⇒ 清理时**只删带它的目录**）。
#:   ★ **单一事实源**：`safe_rmtree` 与清理阶段都读它 ⇒ 两处不会漂移。
MARKER = ".xgui_san_suite_marker"

#: 工作根里**必须保留**的判读产物（精简日志的文件名）。
SLIM_LOG_NAME = "sangate-run.log"


# ── 小工具 ────────────────────────────────────────────────────────────────
def tool_rev():
    """从**本文件盒式头**的「变更」字段读出 rev ⇒ 版本号**不会**与代码漂移。

    ⚠ 为什么不写死常量：写死的 `"rev1"` 会与盒头的 `rev2` 长期不一致 ⇒
      摘要 JSON 里会出现"工具自称 rev1、实际是 rev2"的**自相矛盾**（读者无法判断
      读数对应哪一版）⇒ 单一口径（盒头）才是事实源。
    """
    try:
        with open(os.path.abspath(__file__), encoding="utf-8") as f:
            head = f.read(16384)
    except OSError:
        return "unknown"
    cut = head.find('\n"""')
    if cut > 0:
        head = head[:cut]
    revs = re.findall(r"\brev(\d+)\b", head)
    return ("rev" + revs[-1]) if revs else "unknown"


def run(argv, cwd=None, timeout=None, env=None):
    """跑一个命令。返回 (rc, 合并输出)。

    ⚠ rc = None 表示**起不来/超时**（不是 0！）⇒ 调用方必须把它归到"判不了"
      （77）⇒ 绝不能当成"通过"。
    """
    try:
        proc = subprocess.run(argv, cwd=cwd, capture_output=True, text=True,
                              errors="replace", timeout=timeout,
                              env=env)
    except subprocess.TimeoutExpired as exc:
        out = exc.stdout if isinstance(exc.stdout, str) else ""
        return (None, (out or "") + "\n[TIMEOUT] 超过 %ss" % timeout)
    except OSError as exc:
        return (None, "[无法执行] %s" % exc)
    return (proc.returncode, (proc.stdout or "") + (proc.stderr or ""))


def tail(text, lines=40):
    """取末尾若干行（摘要用）。"""
    return "\n".join((text or "").rstrip().splitlines()[-lines:])


def detect_repo(explicit=None):
    """定位仓库根（含 `.git` 且含 `CMakeLists.txt` 的目录）。

    优先级：显式 `--repo` > 环境变量 `XGUI_REPO` > 从 CWD 向上找 > 从脚本位置向上找。
    ⚠ 向上找是必需的：本工具**会被拷进隔离树/临时目录**运行（那棵树**没有**
      `.git`）⇒ 只认 CWD 会误判 ⇒ 那时由 `--repo` / `XGUI_REPO` 兜底。
    """
    # ⚠ **显式指定优先且不静默回退**：`--repo` / `XGUI_REPO` 指向的目录若不是
    #   仓库根 ⇒ **用法错**（rc=2）⇒ 绝不能"悄悄换一个仓库跑"（那会让读数
    #   归到错误的提交上 ⇒ 比"跑不了"更难发现）。
    for src, val in (("--repo", explicit), ("XGUI_REPO",
                                            os.environ.get("XGUI_REPO"))):
        if not val:
            continue
        d = os.path.abspath(val)
        if (os.path.isdir(os.path.join(d, ".git"))
                and os.path.isfile(os.path.join(d, "CMakeLists.txt"))):
            return d
        raise ValueError("%s 指向的不是仓库根（缺 .git 或 CMakeLists.txt）：%s"
                         % (src, val))
    for start in (os.getcwd(), os.path.dirname(os.path.abspath(__file__))):
        d = os.path.abspath(start)
        while True:
            if (os.path.isdir(os.path.join(d, ".git"))
                    and os.path.isfile(os.path.join(d, "CMakeLists.txt"))):
                return d
            parent = os.path.dirname(d)
            if parent == d:
                break
            d = parent
    return None


def work_root(explicit=None):
    """工作根目录（隔离树 + 构建树 + 日志 + JSON 摘要都落在这里）。

    ⚠ 临时根显式取 `XGUI_SAN_SUITE_TMPDIR` > `TMPDIR` > `/var/tmp`，**不交给
      tempfile 静默兜底**（兜底会让"跑在哪儿"不可知 ⇒ 隔离树落在别处比
      "跑不了"更难发现）。
    """
    if explicit:
        return os.path.abspath(explicit)
    root = None
    for name in ("XGUI_SAN_SUITE_TMPDIR", "TMPDIR"):
        v = os.environ.get(name)
        if v:
            root = v
            break
    if root is None:
        root = "/var/tmp"
    try:
        os.makedirs(root, exist_ok=True)
    except OSError:
        root = tempfile.gettempdir()
    return tempfile.mkdtemp(prefix="xgui_san_suite_", dir=root)


def safe_rmtree(path):
    """只删**自己造过**的目录（带标记文件才删 ⇒ 不会误删用户目录）。"""
    if not os.path.isdir(path):
        return
    if not os.path.isfile(os.path.join(path, MARKER)):
        return
    shutil.rmtree(path, ignore_errors=True)


def mark_created(path):
    """给**本工具造过**的目录打标记（⇒ 之后 `safe_rmtree` 才敢删它）。

    ⚠ **只给"确实是本工具造的"目录打** ⇒ 用户自带的目录**不会**被接管
      ⇒ 清理阶段也就**不会**误删它们。
    """
    try:
        os.makedirs(path, exist_ok=True)
        with open(os.path.join(path, MARKER), "w", encoding="utf-8") as f:
            f.write("XGUI sanitizer_suite_gate managed directory\n")
    except OSError:
        pass


def own_dir(path):
    """把目录**接管**为本工具的。返回是否接管。

    ⚠ **"已存在但没有标记"的目录 ⇒ 不接管**（可能是用户/别的进程的东西）
      ⇒ 清理阶段**不会**碰它 ⇒ **宁可漏删，也不得误删**。
    """
    if os.path.isdir(path):
        return os.path.isfile(os.path.join(path, MARKER))
    try:
        os.makedirs(path, exist_ok=True)
    except OSError:
        return False
    mark_created(path)
    return True


# ── 跑完后的清理（磁盘单调增长的清偿）────────────────────────────────────
def _slim_log_text(summary, json_path):
    """精简日志正文（**判读所需的全部结论**）。"""
    verdict = summary.get("verdict") or {}
    config = summary.get("config") or {}
    ctest = summary.get("ctest") or {}
    diag = summary.get("diagnostics") or {}
    lines = ["XGUI sanitizer_suite_gate —— 精简日志"
             "（判读结论；原始隔离树/构建树已清理）"]
    lines.append("工具版本: %s ｜ 档位: %s ｜ 模式: %s ｜ 注入: %s"
                 % (summary.get("version"), config.get("sanitizer"),
                    summary.get("mode"), config.get("inject_fault") or "无"))
    lines.append("判定: %s（退出码 %s）"
                 % (verdict.get("status"), verdict.get("exit_code")))
    for r in verdict.get("reasons") or []:
        lines.append("  理由: %s" % r)
    if verdict.get("note"):
        lines.append("  备注: %s" % verdict["note"])
    counts = ctest.get("counts")
    if counts:
        lines.append("全量 ctest 计数: %s" % json.dumps(counts, ensure_ascii=False))
    sc = ctest.get("selfcheck")
    if sc:
        lines.append("计数自校验: %s（%s）" % ("OK" if sc.get("ok") else "失败",
                                             sc.get("detail")))
    dc = diag.get("counts")
    if dc:
        lines.append("诊断分类（产品/工具探针/良性/未归因）: %s"
                     % json.dumps(dc, ensure_ascii=False))
    for kind in ("product", "unattributed"):
        for it in (diag.get("items") or {}).get(kind) or []:
            lines.append("  · [%s] %s:%s 线程=%s 访问=%s 变量=%s 缺happens-before=%s"
                         % (it.get("entry"), it.get("file") or "?",
                            it.get("line") or "?", it.get("thread") or "-",
                            it.get("access") or "-",
                            it.get("variable") or it.get("location") or "-",
                            it.get("missing_happens_before") or "-"))
    lines.append("完整 JSON 摘要: %s" % json_path)
    lines.append("（本日志是**判读所需的全部产物**；隔离树/构建树/中间日志已按默认"
                 "清理策略删除 ⇒ 需要现场请用 --keep-work-dir）")
    return "\n".join(lines) + "\n"


def cleanup_after_run(summary, json_path):
    """跑完（绿/红/77 都一样）后清理**自己的工作根**。

    ★ **为什么必须清**：隔离树只在下一次运行**开头**被删，**构建树（约 0.5 GB）
      从不清** ⇒ 每次全量 ctest **净漏约 0.5 GB** ⇒ **磁盘单调增长** ⇒ 而磁盘
      被占满会让**别的门禁开始假红**（编译器写不出临时汇编 ⇒ 构建失败 ⇒ 退 77
      ⇒ 别的门禁判不了）⇒ **本门禁自己不能成为阻塞点**（与 AGENTS §3.5 第 9 条
      同族："门禁在隔离树里的行为必须是判不了就跳过"，不能反过来拖累别人）。
    ★ **只删自己造过的东西**：每个要删的目录都**必须带标记文件**（复用
      `safe_rmtree` 的既有机制）⇒ **不引入**无保护的 rmtree ⇒ 用户目录安全。
    ★ **保留判读产物**：① 写到 `--json` 指定路径的那份 JSON 摘要
      ② 一份**精简日志**（`sangate-run.log`）。
    ★ `--keep-work-dir` ⇒ **原样保留现场**（排障用；与 `tools/selftest.py --keep`
      同族口径）⇒ 同时也是"清理不是无条件删"的**阳性对照**。
    ⚠ **判定语义一字未动**：退出码口径（0/1/77/2）、三分类口径、计数自校验
      全部保持原样；本函数只在**结论落定之后**删产物。
    """
    config = summary.get("config") or {}
    work_dir = config.get("work_dir") or ""
    info = {"keep_work_dir": bool(config.get("keep_work_dir")),
            "removed": [], "skipped": [], "kept_files": []}
    if info["keep_work_dir"]:
        info["note"] = ("带 --keep-work-dir ⇒ 工作根**原样保留**（排障用；"
                        "这也是「清理不是无条件删」的阳性对照）")
        summary["cleanup"] = info
        return info
    if not work_dir or not os.path.isdir(work_dir):
        info["note"] = "工作根不存在 ⇒ 无需清理"
        summary["cleanup"] = info
        return info
    # ① 精简日志（**先写**，再删重物）
    slim = os.path.join(work_dir, SLIM_LOG_NAME)
    try:
        with open(slim, "w", encoding="utf-8") as f:
            f.write(_slim_log_text(summary, json_path))
        info["kept_files"].append(slim)
    except OSError:
        pass
    # ② 删重物（**只删带标记的** ⇒ 用户目录不受影响）
    targets = [config.get("iso_dir"), config.get("build_dir"),
               os.path.join(work_dir, "logs"), os.path.join(work_dir, "probe")]
    for d in targets:
        if not d or not os.path.isdir(d):
            continue
        if os.path.isfile(os.path.join(d, MARKER)):
            safe_rmtree(d)
            info["removed"].append(d)
        else:
            info["skipped"].append(d)
    info["note"] = ("隔离树/构建树/中间日志已清理；JSON 摘要与精简日志保留在工作根"
                    "（需要现场请用 --keep-work-dir）")
    summary["cleanup"] = info
    return info


def _finish(summary, json_path):
    """收尾：**先清理**再落 JSON 摘要（⇒ JSON 里能记下清理结果）。"""
    cleanup_after_run(summary, json_path)
    _dump(summary, json_path)


# ── 隔离树 ────────────────────────────────────────────────────────────────
def prepare_isolated_tree(repo, iso_dir):
    """从 `git archive HEAD` 抽一份干净隔离树。返回 (rc, 说明, 清单)。

    ★ 抽完**必须断言关键路径齐全**（`tools` / `tests` / `src` / `include` /
      `CMakeLists.txt` / `docs/ABI`）⇒ 缺一 ⇒ 判不了 ⇒ 调用方报 77。
    """
    if not repo:
        return (2, "定位不到仓库根（请用 --repo 或 XGUI_REPO 指定）", {})
    if not os.path.isdir(os.path.join(repo, ".git")):
        return (2, "指定的仓库根没有 .git：%s" % repo, {})

    safe_rmtree(iso_dir)
    try:
        os.makedirs(iso_dir, exist_ok=True)
    except OSError as exc:
        return (None, "隔离树目录建不出来（%s）⇒ 环境未就绪" % exc, {})

    tar_path = os.path.join(iso_dir, "_xgui_archive.tar")
    rc, out = run(["git", "-C", repo, "archive", "--format=tar", "HEAD",
                   "-o", tar_path])
    if rc != 0:
        return (None, "git archive HEAD 失败（rc=%s）⇒ 环境未就绪：%s"
                % (rc, tail(out, 5)), {})
    try:
        with tarfile.open(tar_path) as tf:
            try:
                tf.extractall(iso_dir, filter="data")
            except TypeError:      # Python < 3.12 没有 filter 参数
                tf.extractall(iso_dir)
    except (tarfile.TarError, OSError) as exc:
        return (None, "隔离树解包失败（%s）⇒ 环境未就绪" % exc, {})
    finally:
        try:
            os.remove(tar_path)
        except OSError:
            pass

    present, missing = {}, []
    for rel in REQUIRED_PATHS:
        ok = os.path.exists(os.path.join(iso_dir, rel))
        present[rel] = ok
        if not ok:
            missing.append(rel)
    try:
        with open(os.path.join(iso_dir, MARKER), "w",
                  encoding="utf-8") as f:
            f.write("XGUI sanitizer_suite_gate isolated tree\n")
    except OSError:
        pass

    sha = ""
    rc, out = run(["git", "-C", repo, "rev-parse", "HEAD"])
    if rc == 0:
        sha = out.strip()

    if missing:
        return (None, "隔离树关键路径缺失：%s ⇒ 判不了（环境未就绪）"
                % ", ".join(missing), present)
    return (0, "隔离树就绪（git archive HEAD @ %s）" % (sha[:12] or "?"),
            present)


# ── 构建 ──────────────────────────────────────────────────────────────────
def configure_and_build(iso_dir, build_dir, sanitizer, cc, cmake, jobs,
                        timeout):
    """配置 + 构建消毒器构型。返回 (rc, 说明, 摘要 dict)。"""
    summary = {"configure_rc": None, "build_rc": None, "configure_log": "",
               "build_log": "", "compile_flags": [], "link_flags": []}
    argv = [cmake, "-S", iso_dir, "-B", build_dir, "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Debug",
            "-DXGUI_SANITIZE=%s" % sanitizer,
            "-DXGUI_WITH_GTEST=OFF",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]
    if cc:
        # ⚠ **只设 C++ 编译器**：把 `CMAKE_C_COMPILER` 也指到 g++ 会让 CMake 的
        #   C 编译器探测直接报 "#error The CMAKE_C_COMPILER is set to a C++
        #   compiler" ⇒ 配置失败（实测踩中过一次）⇒ C 编译器交给 cmake 自选。
        argv += ["-DCMAKE_CXX_COMPILER=%s" % cc]
    rc, out = run(argv, timeout=timeout)
    summary["configure_rc"] = rc
    summary["configure_log"] = tail(out, 60)
    if rc != 0:
        # ⚠ **配置失败要区分"环境未就绪"与"本工具的参数写错了"**：
        #   后者若也记 77 ⇒ **工具自身的缺陷被伪装成"环境问题"** ⇒ 红灯被稀释
        #   ⇒ 与 AGENTS §3.5 第 9 条的"判红/判不了必须分清"同源。
        #   ⇒ 命中"本工具传错了编译器"这一类**已知自伤形态**时，直接判红（rc=1）
        #     并把形态写进理由（让修工具的人一眼看见）。
        if ("is set to a C++ compiler" in out
                or "CMAKE_C_COMPILER" in out and "CMAKE_CXX_COMPILER" in out):
            return (1, "cmake 配置失败（rc=%s）⇒ **本工具把 C 编译器指到了 C++ "
                       "编译器**（工具自身缺陷 ⇒ 判红，不是环境问题）：%s"
                    % (rc, tail(out, 8)), summary)
        return (None, "cmake 配置失败（rc=%s）⇒ 环境未就绪：%s"
                % (rc, tail(out, 12)), summary)

    rc, out = run([cmake, "--build", build_dir, "--parallel", str(jobs)],
                  timeout=timeout)
    summary["build_rc"] = rc
    summary["build_log"] = tail(out, 60)
    if rc != 0:
        return (None, "构建失败（rc=%s）⇒ 环境未就绪：%s"
                % (rc, tail(out, 8)), summary)

    summary["compile_flags"] = read_compile_flags(build_dir)
    summary["link_flags"] = read_link_flags(build_dir)
    return (0, "构建成功（%s 构型）" % sanitizer, summary)


def read_compile_flags(build_dir):
    """从 `compile_commands.json` 抽出**消毒器相关**的编译旗（同一套旗串）。"""
    path = os.path.join(build_dir, "compile_commands.json")
    if not os.path.isfile(path):
        return []
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError):
        return []
    for entry in data:
        cmd = entry.get("command")
        if not cmd:
            cmd = " ".join(entry.get("arguments") or [])
        flags = [t for t in cmd.split() if SAN_COMPILE_RE.match(t)]
        if flags:
            return flags
    return []


def read_link_flags(build_dir):
    """从 `build.ninja` 的可执行文件链接规则里抽消毒器相关链接旗。"""
    path = os.path.join(build_dir, "build.ninja")
    if not os.path.isfile(path):
        return []
    out, owner = [], ""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                m = re.match(r"^build\s+\S+:\s*(\S+)", line)
                if m:
                    owner = m.group(1)
                    continue
                if "EXECUTABLE_LINKER" not in owner:
                    continue
                m2 = re.match(r"^\s*(?:FLAGS|LINK_FLAGS)\s*=\s*(.*)$", line)
                if m2:
                    for t in m2.group(1).split():
                        if SAN_LINK_RE.match(t) and t not in out:
                            out.append(t)
    except OSError:
        return []
    return out


# ── 插桩证实（三证） ──────────────────────────────────────────────────────
def collect_test_binaries(build_dir, limit=8):
    """从 `ctest --show-only=json-v1` 取出被测可执行文件（只收**构建树内**的 ELF）。

    ⚠ 两条过滤都是**必须**的（否则量具自身失真）：
      · 门禁条目的 command 是 `python3 <脚本>` ⇒ 不是 ELF ⇒ 必须滤掉，
        否则会把"门禁脚本"当成"被测二进制"去核插桩；
      · 某些条目的 command 是 `/usr/bin/cmake --build …` ⇒ **cmake 本身是 ELF**
        ⇒ 只按 ELF 过滤**挡不住**它 ⇒ 实测它会混进样本、拉低"插桩命中率"的分母
        ⇒ ⇒ 还必须要求路径**落在构建树内**（被测产物都在构建树里）。
    """
    rc, out = run(["ctest", "--test-dir", build_dir, "--show-only=json-v1"])
    if rc != 0:
        return []
    try:
        data = json.loads(out)
    except ValueError:
        return []
    build_abs = os.path.abspath(build_dir) + os.sep
    found, seen = [], set()
    for t in data.get("tests", []):
        cmd = t.get("command") or []
        if not cmd:
            continue
        exe = cmd[0]
        if exe in seen or not os.path.isfile(exe):
            continue
        if not os.path.abspath(exe).startswith(build_abs):
            continue                       # 非构建树产物（cmake / python3 等）
        try:
            with open(exe, "rb") as f:
                if f.read(4) != b"\x7fELF":
                    continue
        except OSError:
            continue
        seen.add(exe)
        found.append(exe)
        if len(found) >= limit:
            break
    return found


def ldd_evidence(binary):
    """`ldd` 原文（证据一）。"""
    return run(["ldd", binary])


def nm_evidence(binary, prefix):
    """`nm -D` 的消毒器符号计数 + 原文样例（证据二）。"""
    rc, out = run(["nm", "-D", binary])
    if rc != 0:
        return (0, "")
    hits = [ln for ln in out.splitlines() if prefix in ln]
    return (len(hits), tail("\n".join(hits), 12))


def run_probe(cc, flags, src_text, work_dir, name):
    """编译并运行一个探针。返回 (rc, 输出, 是否编译成功)。"""
    src = os.path.join(work_dir, name + ".cpp")
    exe = os.path.join(work_dir, name)
    try:
        with open(src, "w", encoding="utf-8", newline="\n") as f:
            f.write(src_text)
    except OSError as exc:
        return (None, "探针源码写不出来：%s" % exc, False)
    argv = [cc, "-std=c++20", "-g", "-O0"]
    argv += flags
    argv += [src, "-o", exe]
    rc, out = run(argv, timeout=600)
    if rc != 0:
        return (None, "探针编译失败：%s" % tail(out, 6), False)
    rc, out = run([exe], timeout=600)
    return (rc, out, True)


def verify_instrumentation(build_dir, sanitizer, cc, work_dir, build_summary):
    """插桩三证。返回 (ok, 说明, 证据 dict)。

    ① `ldd` 命中消毒器运行时；② `nm -D` 有该档插桩符号；③ **阳性对照**用
       **产品构建用的同一套旗串**编译一个故意触发缺陷的小程序 ⇒ 必须真的报出来
       ⇒ 且**去掉旗串的对照组必须抓不住**（证明"报出来"确实由旗串带来）。
    ⇒ 任一证不成立 ⇒ **不得判绿**（调用方报 77）。
    """
    ev = {"binaries": [], "ldd_raw": [], "nm_counts": [], "nm_samples": [],
          "positive": {}, "negative": {}}
    lib = RUNTIME_LIB[sanitizer]
    prefix = SYMBOL_PREFIX[sanitizer]

    binaries = collect_test_binaries(build_dir)
    if not binaries:
        ev["error"] = "从 ctest 清单里读不到被测可执行文件 ⇒ 判不了"
        return (False, ev["error"], ev)

    ldd_hits, nm_hits = 0, 0
    for b in binaries:
        rc, raw = ldd_evidence(b)
        hit = lib in raw
        ev["ldd_raw"].append({"binary": b, "hit": hit, "raw": raw})
        if hit:
            ldd_hits += 1
        cnt, sample = nm_evidence(b, prefix)
        ev["nm_counts"].append({"binary": b, "count": cnt})
        ev["nm_samples"].append({"binary": b, "sample": sample})
        if cnt > 0:
            nm_hits += 1
        ev["binaries"].append(b)
    ev["ldd_hits"] = ldd_hits
    ev["nm_hits"] = nm_hits
    ev["binaries_total"] = len(binaries)

    if ldd_hits == 0:
        ev["error"] = ("`ldd` 在 %d 个被测二进制里**没一个**命中 %s ⇒ 插桩未被"
                       "证实 ⇒ 不得判绿" % (len(binaries), lib))
        return (False, ev["error"], ev)
    if nm_hits == 0:
        ev["error"] = ("`nm -D` 在 %d 个被测二进制里**没一个**出现 %s* 符号 ⇒ "
                       "插桩未被证实 ⇒ 不得判绿" % (len(binaries), prefix))
        return (False, ev["error"], ev)

    # ③ 阳性对照：**同一套旗串**（从产品构建的编译/链接命令里抽出来的）。
    flags = list(build_summary.get("compile_flags") or [])
    link_flags = list(build_summary.get("link_flags") or [])
    if not any(f.startswith("-fsanitize=") for f in flags):
        ev["error"] = ("产品构建的编译命令里**没有** `-fsanitize=` 旗 ⇒ 插桩未被"
                       "证实 ⇒ 不得判绿")
        return (False, ev["error"], ev)
    probe_flags = flags + [f for f in link_flags if f not in flags]
    ev["probe_flags"] = probe_flags

    probe_dir = os.path.join(work_dir, "probe")
    own_dir(probe_dir)
    rc, out, built = run_probe(cc, probe_flags, PROBE_SOURCES[sanitizer],
                                probe_dir, "probe_san")
    ev["positive"] = {"flags": probe_flags, "rc": rc, "compiled": built,
                      "raw": out[:20000]}
    if not built:
        ev["error"] = ("阳性对照探针**编译失败**（本机工具链做不出 %s 二进制）⇒ "
                       "环境未就绪 ⇒ 不得判绿：%s"
                       % (sanitizer, tail(out, 4)))
        return (False, ev["error"], ev)
    if PROBE_RUNTIME_FATAL_RE.search(out or ""):
        ev["error"] = ("消毒器**运行时自己起不来** ⇒ 环境未就绪 ⇒ 不得判绿：%s"
                       % tail(out, 3))
        return (False, ev["error"], ev)
    if not PROBE_REPORT_RE[sanitizer].search(out or ""):
        ev["error"] = ("阳性对照探针**没有报出** %s 报告 ⇒ 这套旗串**无判别力** ⇒ "
                       "不得判绿" % sanitizer)
        return (False, ev["error"], ev)
    if rc == 0:
        ev["error"] = ("阳性对照探针退出码 = 0 ⇒ 这套旗串**不会**把缺陷变成红灯 ⇒ "
                       "不得判绿")
        return (False, ev["error"], ev)

    # 阴性对照：去掉消毒器旗 ⇒ 必须**抓不住**（证明"报出来"确实由旗串带来）。
    ctl_flags = [f for f in probe_flags
                 if not (f.startswith("-fsanitize")
                         or f.startswith("-fno-sanitize"))]
    rc2, out2, built2 = run_probe(cc, ctl_flags, PROBE_SOURCES[sanitizer],
                                   probe_dir, "probe_control")
    ev["negative"] = {"flags": ctl_flags, "rc": rc2, "compiled": built2,
                      "raw": out2[:8000]}
    if built2 and PROBE_REPORT_RE[sanitizer].search(out2 or ""):
        ev["error"] = ("阴性对照（去掉消毒器旗）**也报出了**报告 ⇒ 环境把消毒器旗"
                       "注入了 ⇒ 本次读数不可信 ⇒ 不得判绿")
        ev["env_polluted"] = True
        return (False, ev["error"], ev)

    ev["ok"] = True
    return (True, "插桩三证齐备（ldd 命中 %d/%d、nm -D 命中 %d/%d、阳性对照真报）"
            % (ldd_hits, len(binaries), nm_hits, len(binaries)), ev)


# ── ctest ─────────────────────────────────────────────────────────────────
def parse_junit(path):
    """读 ctest 的 JUnit XML ⇒ (counts dict, 出错说明)。"""
    import xml.etree.ElementTree as ET
    try:
        tree = ET.parse(path)
    except (OSError, ET.ParseError) as exc:
        return (None, "JUnit XML 读取失败：%s" % exc)
    root = tree.getroot()
    suites = [root] if root.tag == "testsuite" else list(root.iter("testsuite"))
    total = failures = skipped = disabled = 0
    for s in suites:
        total += int(s.get("tests") or 0)
        failures += int(s.get("failures") or 0)
        skipped += int(s.get("skipped") or 0)
        disabled += int(s.get("disabled") or 0)
    passed = total - failures - skipped - disabled
    return ({"total": total, "passed": passed, "failed": failures,
             "skipped": skipped, "disabled": disabled}, "")


def parse_console_summary(text):
    """从 ctest 控制台摘要抽 (pct, failed, total)。"""
    m = re.search(r"(\d+)% tests passed,\s*(\d+) tests? failed out of (\d+)",
                  text)
    if not m:
        return (None, None, None)
    return (int(m.group(1)), int(m.group(2)), int(m.group(3)))


def run_ctest(build_dir, timeout, junit_path):
    """跑全量 ctest。返回 (rc, 输出)。

    ⚠ `--output-junit` 的**相对路径**会落在构建目录里 ⇒ 必须传绝对路径。
    ★ **递归护栏（第一道）**：`-E` 排除本门禁自己的条目 ⇒ 隔离树里的 ctest
      **不会**再跑本门禁 ⇒ 不会"隔离树→ctest→本门禁→隔离树"无限递归。
    ★ 同时给嵌套 ctest 打上 `XGUI_SAN_SUITE_NESTED=1` 标记 ⇒ 第二道闸。
    """
    argv = ["ctest", "--test-dir", build_dir, "--output-on-failure"]
    if junit_path:
        argv += ["--output-junit", junit_path]
    argv += ["-E", CTEST_EXCLUDE_RE]
    env = dict(os.environ)
    env[NEST_ENV] = "1"
    return run(argv, timeout=timeout, env=env)


def read_last_test_log(build_dir):
    """读 `Testing/Temporary/LastTest.log`。

    ⚠ **CTest 4.x 实测：跑完整套件后该文件只剩 3 行（无任何条目内容）**
      ⇒ 它**不是**可用的诊断来源（用它 ⇒ "0 诊断"是**假绿**）。
      ⇒ 保留本函数只作**兜底**：若某版本仍写全量内容，就用它；否则走 JUnit。
    """
    path = os.path.join(build_dir, "Testing", "Temporary", "LastTest.log")
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def split_junit_entries(junit_path):
    """从 JUnit XML 取 [(条目名, 该条目的输出文本)]。

    ★ 这是诊断的**主来源**（实测：CTest 4.2 的 `LastTest.log` 是空的 ⇒ 用它会
      得出"0 诊断"的**假绿**；而 JUnit 的 `system-out` 里**每个条目**都有输出）。
    ⚠ **必须按条目归属**：门禁脚本自己的 L0 探针会在它们的条目输出里留下
      消毒器报告（实测 `xgui_gate_asan_gate.py` 的 system-out 里就有 ASan 报告）
      ⇒ 全局扫文本会把"预期产物"误判成产品缺陷。
    """
    import xml.etree.ElementTree as ET
    try:
        tree = ET.parse(junit_path)
    except (OSError, ET.ParseError):
        return []
    root = tree.getroot()
    out = []
    for case in root.iter("testcase"):
        name = case.get("name") or "?"
        chunks = []
        for tag in ("system-out", "system-err"):
            node = case.find(tag)
            if node is not None and (node.text or "").strip():
                chunks.append(node.text)
        if chunks:
            out.append((name, "\n".join(chunks)))
    return out


def split_last_test_entries(log_text):
    """把 LastTest.log 切成 [(条目名, 该条目的输出文本)]。

    ⚠ **必须按条目归属**：门禁脚本自己的 L0 探针会在它们的条目输出里留下
      消毒器报告 ⇒ 全局扫文本会把"预期产物"误判成产品缺陷。
    """
    blocks = re.split(r"^\s*\d+/\d+\s+Test:\s+(.+?)\s*$", log_text or "",
                      flags=re.M)
    out = []
    for i in range(1, len(blocks) - 1, 2):
        name = blocks[i].strip()
        body = blocks[i + 1]
        m = re.search(r"^Output:\s*$\n-+\n(.*?)\n<end of output>", body,
                      flags=re.M | re.S)
        out.append((name, m.group(1) if m else body))
    return out


def ctest_total(build_dir):
    """`ctest -N` 的总条目数（第三个独立口径）。

    ★ **必须与 `run_ctest` 用同一个排除式** ⇒ 否则"总数"会比实际跑的条目多 1
      ⇒ 计数自校验会误报"口径漂移"（⇒ 假 77）。
    """
    rc, out = run(["ctest", "--test-dir", build_dir, "-N",
                   "-E", CTEST_EXCLUDE_RE])
    if rc != 0:
        return (None, "")
    m = re.search(r"Total Tests:\s*(\d+)", out)
    return (int(m.group(1)) if m else None, out)


# ── 诊断三分类 ────────────────────────────────────────────────────────────
def is_benign(text):
    """这段输出是不是**良性**（零信息量 ⇒ 不得当问题）。"""
    return any(p.search(text) for p in BENIGN_PATTERNS)


def split_reports(text):
    """把大段输出切成"一条条消毒器报告"。返回 [(类别, 报告文本)]。"""
    reports = []
    lines = (text or "").splitlines()
    i = 0
    while i < len(lines):
        if is_benign(lines[i]):
            i += 1                     # 良性行**不是**报告 ⇒ 跳过
            continue
        kind = None
        for name, pat in REPORT_STARTS:
            if pat.search(lines[i]):
                kind = name
                break
        if kind is None:
            i += 1
            continue
        block = [lines[i]]
        j = i + 1
        while j < len(lines) and j - i < 80:
            ln = lines[j]
            if any(p.search(ln) for p in REPORT_CONT):
                block.append(ln)
                j += 1
                continue
            if not ln.strip():
                break
            if any(p.search(ln) for _, p in REPORT_STARTS):
                break
            block.append(ln)
            j += 1
        reports.append((kind, "\n".join(block)))
        i = j if j > i else i + 1
    return reports


def extract_evidence(report):
    """从一条报告里抽出点名所需的字段。"""
    ev = {"file": "", "line": "", "thread": "", "access": "", "variable": "",
          "location": "", "mutex": "", "hb": "", "summary": ""}
    # ⚠ **路径解析必须非贪婪**：`(path):(line)` 里若 path 用 `\S+` 贪婪，会把
    #   `/iso/src/Core/Version.cpp:12` 整个当成**文件名**、把 `:5` 当行号
    #   ⇒ 路径归属判定失效（产品缺陷会掉进"未归因"）⇒ 实测踩中过一次。
    #   ⇒ 路径部分用 `[^:\s]+`（路径里不含冒号/空白）⇒ 文件名与行号各归各位。
    m = re.search(r"#\d+\s+0x[0-9a-f]+\s+in\s+\S+\s+([^:\s]+):(\d+)(?::(\d+))?",
                  report)
    if not m:
        m2 = re.search(r"([^:\s]+):(\d+):(\d+):\s*runtime error:", report)
        if m2:
            ev["file"], ev["line"] = m2.group(1), m2.group(2)
    else:
        ev["file"], ev["line"] = m.group(1), m.group(2)
    th = re.findall(r"thread (T\d+)", report)
    if th:
        ev["thread"] = ",".join(sorted(set(th)))
    acc = re.search(r"(?:Previous )?(READ|WRITE) of size (\d+)", report)
    if acc:
        ev["access"] = "%s of size %s" % (acc.group(1), acc.group(2))
    loc = re.search(r"Location is ([^\n]+)", report)
    if loc:
        ev["location"] = loc.group(1).strip()
    var = re.search(r"Location is (?:global|static) '([^']+)'", report)
    if var:
        ev["variable"] = var.group(1)
    if not ev["variable"]:
        var2 = re.search(r"is located \d+ bytes (?:inside of|after) [^\n]*?"
                         r"([A-Za-z_][A-Za-z0-9_]*)", report)
        if var2:
            ev["variable"] = var2.group(1)
    if not ev["access"] and "runtime error:" in report:
        what = report.split("runtime error:", 1)[1].strip().splitlines()[0]
        ev["access"] = what[:160]
    mx = re.search(r"Mutex (M\d+)", report)
    if mx:
        ev["mutex"] = mx.group(1)
    sm = re.search(r"SUMMARY: \w*Sanitizer: ([^\n]+)", report)
    if sm:
        ev["summary"] = sm.group(1).strip()
    # 缺的 happens-before 边：**从报告里读出来**（不是猜）。
    if "data race" in report:
        who = ev["thread"] or "（线程号未在报告里出现）"
        if ev["mutex"]:
            ev["hb"] = ("缺失 %s 的 release→acquire 配对（报告记录了 %s，但两侧"
                        "访问未被同一把锁的持有区间覆盖）：参与线程 %s"
                        % (ev["mutex"], ev["mutex"], who))
        else:
            ev["hb"] = ("无任何同步原语（报告里既无 mutex 也无 atomic 记号）⇒ "
                        "缺失读写之间的 happens-before 边（release/acquire 配对"
                        "缺失）：参与线程 %s" % who)
    return ev


def classify_reports(entries, iso_dir):
    """把报告分成四类：product / tool_probe / benign / unattributed。

    分类**顺序**是刻意的（先严后宽 ⇒ 不漏判产品缺陷）：
      ① 良性输出 ⇒ 良性（零信息量，**不得当问题**）；
      ② 报告的栈帧落在**隔离树内** ⇒ 产品缺陷（优先级最高：哪怕它出现在门禁
         条目里，只要指向产品代码，仍是产品缺陷）；
      ③ 栈帧是**探针基名** ⇒ 工具自带故意探针；
      ④ 条目本身是**自带探针的门禁条目**且报告里读不出产品代码路径 ⇒ 工具
         自带故意探针（`tools/*_gate.py` 的 L0 判别力自检 ⇒ 预期产物）；
      ⑤ 其余 ⇒ 无法归因（**不自动当绿**）。
    """
    out = {"product": [], "tool_probe": [], "benign": [], "unattributed": []}
    iso_abs = os.path.abspath(iso_dir)
    for entry, text in entries:
        # ⚠ **良性行先摘出来**（它不是"报告"，是零信息量的布局提示）：
        #   若把它当报告 ⇒ 会被归进"未归因" ⇒ 假红；留在原地 ⇒ 又会污染
        #   紧随其后的真报告的上下文。⇒ 单独收集成 benign 类别。
        benign_hits = [ln for ln in (text or "").splitlines() if is_benign(ln)]
        for bl in benign_hits:
            out["benign"].append({"kind": "benign", "entry": entry, "raw": bl[:600],
                                  "why": "良性输出（零信息量）⇒ 不得当问题"})
        for kind, rep in split_reports(text):
            if is_benign(rep):
                out["benign"].append({"kind": kind, "entry": entry,
                                       "raw": rep[:600],
                                       "why": "良性输出（零信息量）⇒ 不得当问题"})
                continue
            ev = extract_evidence(rep)
            path = ev["file"]
            base = os.path.basename(path) if path else ""
            item = {"kind": kind, "entry": entry, "file": path,
                    "line": ev["line"], "thread": ev["thread"],
                    "access": ev["access"], "variable": ev["variable"],
                    "location": ev["location"], "mutex": ev["mutex"],
                    "missing_happens_before": ev["hb"],
                    "summary": ev["summary"], "raw": rep[:1200]}
            if path and os.path.abspath(path).startswith(iso_abs + os.sep):
                item["why"] = ("栈帧落在隔离树内（%s）⇒ 产品代码的真实问题"
                               % os.path.relpath(path, iso_abs))
                out["product"].append(item)
                continue
            if base in PROBE_BASENAMES:
                item["why"] = ("栈帧是工具自带的故意探针（%s）⇒ 被抓住是预期行为"
                               % base)
                out["tool_probe"].append(item)
                continue
            if entry in PROBE_ENTRIES:
                item["why"] = ("来自自带探针的门禁条目（%s ⇒ 它的 L0 判别力自检"
                               "**故意**制造缺陷）⇒ 预期产物，不算产品缺陷"
                               % entry)
                out["tool_probe"].append(item)
                continue
            if not path:
                item["why"] = ("报告里读不出文件路径，且条目 %s 不是自带探针的门禁"
                               "条目 ⇒ **无法归因**（不自动当绿）" % entry)
            else:
                item["why"] = ("栈帧路径在隔离树之外（%s）且不是探针 ⇒ **无法归因**"
                               "（不自动当绿）" % path)
            out["unattributed"].append(item)
    return out


def dedup_reports(items):
    """同一处缺陷常在多条报告里重复出现 ⇒ 按 (条目, 文件, 行, 摘要) 去重。"""
    seen, out = set(), []
    for it in items:
        key = (it.get("entry"), it.get("file"), it.get("line"),
               it.get("summary"), it.get("access"))
        if key in seen:
            continue
        seen.add(key)
        out.append(it)
    return out


# ── 分类器自检（判别力：正例必须被抓住，负例必须不被当问题） ──────────────
#: 自检样本：(条目名, 输出文本, 期望分类)。分类错 ⇒ 判红（工具自身失真）。
#: ⚠ 样本里的路径**必须用真实的隔离树形态**（`{ISO}/src/…`）⇒ 否则"路径落在
#:   隔离树内"这条归属判据在样本上**恒不成立** ⇒ 自检会假红（实测踩中）。
CLASSIFIER_SELFCHECK = (
    # ① 产品代码的真实缺陷（ASan）⇒ 必须判 product，且能读出文件:行/线程/访问。
    ("xgui_unit_tests",
     "==11==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x602 "
     "at pc 0x55 bp 0x55 sp 0x55\n"
     "WRITE of size 1 at 0x602000000010 thread T0\n"
     "    #0 0x55 in XgVersion_Ask {ISO}/src/Core/Version.cpp:39:5\n"
     "SUMMARY: AddressSanitizer: heap-buffer-overflow "
     "{ISO}/src/Core/Version.cpp:39:5 in XgVersion_Ask",
     "product"),
    # ② TSan 数据竞争 ⇒ product，且能读出线程与缺失的 happens-before。
    ("xgui_unit_tests",
     "WARNING: ThreadSanitizer: data race (pid=99)\n"
     "  Write of size 4 at 0x7f by thread T1:\n"
     "    #0 0x55 in bump {ISO}/src/Core/Version.cpp:45:3\n"
     "  Previous read of size 4 at 0x7f by main thread T0:\n"
     "    #0 0x55 in main {ISO}/tests/Unit/Core/TestCore.cpp:256:5\n"
     "  Location is global 'g_race' at 0x7f\n"
     "SUMMARY: ThreadSanitizer: data race {ISO}/src/Core/Version.cpp:45:3",
     "product"),
    # ③ 工具自带的故意探针（栈帧是 asan_probe.cpp）⇒ 必须判 tool_probe。
    ("xgui_gate_asan_gate.py",
     "==22==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x602\n"
     "    #0 0x55 in main /tmp/xgui_asan_selfcheck_x/asan_probe.cpp:5:5",
     "tool_probe"),
    # ④ 自带探针的门禁条目（栈帧读不出产品路径）⇒ 必须判 tool_probe。
    ("xgui_gate_tsan_gate.py",
     "WARNING: ThreadSanitizer: data race (pid=123)\n"
     "  Write of size 4 at 0x7f by thread T1:\n"
     "SUMMARY: ThreadSanitizer: data race",
     "tool_probe"),
    # ⑤ **良性输出**：TSan 高熵 ASLR 布局提示 ⇒ 必须判 benign，**不得当问题**。
    ("xgui_unit_tests",
     "==33==WARNING: ThreadSanitizer: memory layout is incompatible, "
     "possibly due to high-entropy ASLR.\n"
     "  Re-execing with fixed virtual address space.",
     "benign"),
    # ⑥ **阴性对照**：普通输出里没有消毒器记号 ⇒ 不得产出任何报告条目。
    ("xgui_unit_tests",
     "XGUI 控件画廊验收器（gallery）\n输出 PNG: /tmp/x.png\n清单: /tmp/x.txt",
     "none"),
)


def classifier_selfcheck(iso_dir):
    """分类器判别力自检。返回 (ok, 明细 list)。

    ⚠ **必须能判红**：正例（产品缺陷）必须被抓成 product，良性必须被抓成
      benign（**不得当问题**），工具探针必须被抓成 tool_probe，干净输出必须
      **不产出任何报告**（"none"）⇒ 四类都分得开才算量具有效。
    """
    detail = []
    ok_all = True
    iso_abs = os.path.abspath(iso_dir)
    for entry, text, expect in CLASSIFIER_SELFCHECK:
        cls = classify_reports([(entry, text.replace("{ISO}", iso_abs))], iso_dir)
        got = [k for k in ("product", "tool_probe", "benign", "unattributed")
               if cls[k]]
        got = got[0] if got else "none"
        ok = (got == expect)
        ok_all = ok_all and ok
        detail.append({"entry": entry, "expect": expect, "got": got, "ok": ok})
    # 额外断言：① 读出文件:行；② 读出线程；③ 读出缺失的 happens-before。
    #   ⚠ 前两条断言取**第一条**产品样本（ASan），第三条必须取**TSan 那条**
    #     （只有竞争报告里才有 happens-before 边可读）⇒ 否则恒假。
    cls = classify_reports([(e, t.replace("{ISO}", iso_abs))
                            for e, t, _x in CLASSIFIER_SELFCHECK[:2]], iso_dir)
    prod = cls["product"]
    detail.append({"extra": "能读出文件:行",
                   "ok": bool(prod) and bool(prod[0].get("line"))})
    detail.append({"extra": "能读出线程",
                   "ok": bool(prod) and bool(prod[0].get("thread"))})
    detail.append({"extra": "能读出缺失的 happens-before（TSan 样本）",
                   "ok": len(prod) >= 2
                        and bool(prod[1].get("missing_happens_before"))})
    ok_all = ok_all and all(d.get("ok") for d in detail if "extra" in d)
    return (ok_all, detail)


# ── 注入（用于验证"有产品问题时判红"） ───────────────────────────────────
def inject_fault(iso_dir, sanitizer):
    """在**隔离树副本**里注入一个缺陷/良性样本（只动隔离树，**不动仓库**）。

    用途：验证本门禁"有产品问题时判红（rc=1）"这条路径**真能走通**
    ⇒ 一个只会报绿的判据等于没有判据。
    ⚠ 注入点选 `src/Core/Version.cpp`：它被 `tests/Unit/Core/TestCore.cpp`
      的 `XgVersion_Ask` 用例**必然**执行 ⇒ 缺陷必然被触发（不靠概率）。
    ★ 另有 `benign` 一档：**良性输出阳性对照** —— 往测试输出里打一条
      TSan 高熵 ASLR 布局提示 ⇒ 用来证明"良性输出**单独归类、不得当问题**"
      这条判据在**真实运行**里真能走通（不是只在合成自检里成立）。
      ⚠ 本机 TSan **实测不打印**该提示（stdout/stderr 均 0 命中）⇒ 真实运行
        里良性样本天然为 0 ⇒ 不注入就没有任何真实证据 ⇒ 只能靠自检自证 ⇒ 不够。
    ⚠ **注入片段自身必须通过仓内 lint**（L003 行宽 ≤ 120 等）⇒ 否则 ctest 会
      因**注入本身**失败 ⇒ 读数被污染（实测踩中：首版 benign 注入行宽 125
      ⇒ lint 门禁红 + selftest 级联红 ⇒ 整体误判红）。
    """
    target = os.path.join(iso_dir, "src", "Core", "Version.cpp")
    try:
        with open(target, encoding="utf-8") as f:
            text = f.read()
    except OSError as exc:
        return (False, "注入目标读不出来：%s" % exc)
    if "W-SANGATE-INJECT" in text:
        return (True, "已注入（幂等）")

    snippets = {
        "address": ('    {   /* W-SANGATE-INJECT: 故意堆越界（1 字节） */\n'
                    '        char* p = static_cast<char*>(std::malloc(8));\n'
                    '        p[8] = 0x7a;\n'
                    '        std::free(p);\n'
                    '    }\n', '#include <cstdlib>\n'),
        "undefined": ('    {   /* W-SANGATE-INJECT: 故意有符号整数溢出 */\n'
                      '        volatile int v = 2147483647;\n'
                      '        v = v + 1;\n'
                      '        (void)v;\n'
                      '    }\n', ''),
        "thread": ('    {   /* W-SANGATE-INJECT: 故意数据竞争 */\n'
                   '        static volatile int g_race = 0;\n'
                   '        std::thread ra([](){\n'
                   '            for (int i = 0; i < 100000; ++i) { g_race += 1; } });\n'
                   '        std::thread rb([](){\n'
                   '            for (int i = 0; i < 100000; ++i) { g_race += 1; } });\n'
                   '        ra.join(); rb.join();\n'
                   '    }\n', '#include <thread>\n'),
        # ★ 良性输出阳性对照：**故意**打一条零信息量的布局提示。
        #   期望读数：良性 ≥ 1、产品 = 0、退出码 = 0（绿）⇒ 证明良性不被当问题。
        # ⚠ **注入片段必须自身通过仓内 lint**（L003 行宽 ≤ 120 等）⇒ 否则
        #   ctest 会因**注入本身**失败（lint 门禁红 ⇒ selftest 级联红）⇒ 读数
        #   被污染、整体误判红（实测踩中：首版 benign 注入行宽 125 ⇒ 2 条失败）。
        "benign": ('    {   /* W-SANGATE-INJECT: 良性输出阳性对照（布局提示） */\n'
                   '        std::fputs("WARNING: ThreadSanitizer: memory layout is "\n'
                   '                   "incompatible, possibly due to high-entropy '
                   'ASLR\\n", stderr);\n'
                   '        std::fflush(stderr);\n'
                   '    }\n', '#include <cstdio>\n'),
    }
    if sanitizer not in snippets:
        return (False, "该档没有注入配方：%s" % sanitizer)
    inject, inc = snippets[sanitizer]

    marker = "void XgVersion_Ask(int32_t* major, int32_t* minor, int32_t* patch) {"
    if marker not in text:
        return (False, "注入锚点找不到：%s" % marker)
    text = text.replace(marker, marker + "\n" + inject, 1)
    if inc and inc not in text:
        text = text.replace('#include "XGUI/XGUI.h"',
                            '#include "XGUI/XGUI.h"\n' + inc, 1)
    try:
        with open(target, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    except OSError as exc:
        return (False, "注入写不进去：%s" % exc)
    kind_txt = ("良性样本" if sanitizer == "benign" else "缺陷")
    return (True, "已在隔离树注入 %s %s（src/Core/Version.cpp）"
            % (sanitizer, kind_txt))


# ── 主流程 ────────────────────────────────────────────────────────────────
def validate_sanitizers(raw_list):
    """校验消毒器组合。返回 (ok, 说明, 列表)。

    ★ **不合法组合必须显式拒绝并给出理由**（不是"悄悄取第一个"）：
      · ASan + TSan **互斥**（两者都要求独占进程地址空间布局，同时开启必炸）
      · `XGUI_SANITIZE` 是**单值**开关 ⇒ 多档组合在仓内不可表达
      · `fuzz` 不是全量套件复测 ⇒ 不在本门禁范围
    """
    tokens = []
    for raw in raw_list or []:
        tokens += [t.strip() for t in re.split(r"[,\s]+", raw or "") if t.strip()]
    if not tokens:
        return (False, "没给消毒器档位（--sanitizer）", [])
    unknown = [t for t in tokens if t not in SUPPORTED]
    if unknown:
        return (False, "不支持的消毒器档位：%s（本门禁支持 %s；`fuzz` 档只编 "
                       "clang 靶子，不是全量套件复测，不在范围）"
                 % (", ".join(unknown), " / ".join(SUPPORTED)), [])
    if "address" in tokens and "thread" in tokens:
        return (False, "**ASan 与 TSan 互斥**（两者都要求独占进程地址空间布局，"
                       "同时开启必冲突）⇒ 拒绝该组合，请分两次跑", [])
    if len(set(tokens)) > 1:
        return (False, "根 CMakeLists.txt 的 `XGUI_SANITIZE` 是**单值**开关"
                       "（address / undefined / thread 各占一个 STREQUAL 分支）"
                       "⇒ 多档组合在仓内不可表达 ⇒ 拒绝；请分多次跑并各自读数",
                 [])
    return (True, "", list(tokens))


def print_plan(args, sanitizer, iso_dir, build_dir, work_dir):
    print("[sangate] === 计划（dry-run；未执行任何构建/测试） ===")
    print("[sangate] 消毒器档位   : %s" % sanitizer)
    print("[sangate] 仓库根       : %s" % (args.repo or "<自动探测>"))
    print("[sangate] 隔离树       : %s" % iso_dir)
    print("[sangate] 构建树       : %s" % build_dir)
    print("[sangate] 工作根       : %s" % work_dir)
    print("[sangate] 注入样本     : %s" % (args.inject_fault or "无"))
    print("[sangate] 步骤 1       : git archive HEAD → 隔离树（断言关键路径齐全）")
    print("[sangate] 步骤 2       : cmake -DXGUI_SANITIZE=%s + Ninja 构建" % sanitizer)
    print("[sangate] 步骤 3       : 插桩三证（ldd / nm -D / 阳性对照＋阴性对照）")
    print("[sangate] 步骤 4       : ctest 全量（JUnit ＋ LastTest.log）")
    print("[sangate] 步骤 5       : 消毒器输出按条目归属三分类 → 三态退出")
    print("[sangate] 真跑请加 --run（默认 dry-run 不阻断）")


def _dump(summary, path):
    try:
        with open(path, "w", encoding="utf-8") as f:
            json.dump(summary, f, ensure_ascii=False, indent=2)
    except OSError:
        pass


def _verdict(summary, code, status, reasons, json_path):
    summary["verdict"] = {"exit_code": code, "status": status,
                          "reasons": reasons}
    _finish(summary, json_path)
    return code


def main(argv=None):
    ap = argparse.ArgumentParser(
        prog="sanitizer_suite_gate.py",
        description="XGUI 消毒器全量复测门禁（隔离树 · 插桩证实 · 诊断三分类）")
    ap.add_argument("--sanitizer", action="append", default=None,
                    help="消毒器档位：address / undefined / thread（可重复；"
                         "**不合法组合会被显式拒绝**）")
    ap.add_argument("--run", action="store_true",
                    help="真跑（默认只打印计划并退出 0 ⇒ 默认不阻断）")
    ap.add_argument("--repo", default=None, help="仓库根（默认自动探测）")
    ap.add_argument("--work-dir", default=None,
                    help="工作根目录（隔离树/构建树/日志/JSON 摘要的落点）")
    ap.add_argument("--iso-dir", default=None, help="隔离树目录（默认在工作根下）")
    ap.add_argument("--build-dir", default=None, help="构建树目录（默认在工作根下）")
    ap.add_argument("--cc", default=os.environ.get("CXX", "g++"),
                    help="C++ 编译器（默认 $CXX 或 g++）")
    ap.add_argument("--cmake", default=os.environ.get("CMAKE", "cmake"),
                    help="cmake 可执行文件")
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 4) // 2),
                    help="构建并行度")
    ap.add_argument("--build-timeout", type=int, default=5400,
                    help="配置/构建超时（秒）")
    ap.add_argument("--ctest-timeout", type=int, default=7200,
                    help="ctest 超时（秒）")
    ap.add_argument("--json", default=None, help="JSON 摘要输出路径")
    ap.add_argument("--keep-work-dir", action="store_true",
                    help="保留工作根（隔离树＋构建树＋中间日志）供排障"
                         "（**默认跑完即清理** ⇒ 磁盘不单调增长；"
                         "与 tools/selftest.py 的 --keep 同族口径）")
    ap.add_argument("--inject-fault", default=None,
                    choices=("address", "undefined", "thread", "benign"),
                    help="在**隔离树副本**里注入缺陷或良性样本"
                         "（address/undefined/thread＝验证判红路径；"
                         "benign＝良性输出阳性对照，期望良性≥1、产品=0、仍判绿）")
    args = ap.parse_args(argv)

    raw = args.sanitizer if args.sanitizer else ["address"]
    ok, why, sans = validate_sanitizers(raw)
    if not ok:
        print("[sangate] 用法错：%s" % why, file=sys.stderr)
        print("[sangate] 退出码 2（用法错；**不是**绿、**不是** 77）",
              file=sys.stderr)
        return 2
    sanitizer = sans[0]

    repo = None
    try:
        repo = detect_repo(args.repo)
    except ValueError as exc:
        print("[sangate] 用法错：%s" % exc, file=sys.stderr)
        print("[sangate] 退出码 2（用法错；**不是**绿、**不是** 77）",
              file=sys.stderr)
        return 2
    work_dir = work_root(args.work_dir)
    iso_dir = os.path.abspath(args.iso_dir or os.path.join(work_dir, "iso"))
    build_dir = os.path.abspath(args.build_dir or os.path.join(work_dir, "build"))
    json_path = os.path.abspath(args.json or os.path.join(work_dir, "summary.json"))
    log_dir = os.path.join(work_dir, "logs")
    # ★ **接管**这两个目录（打标记 ⇒ 跑完可安全清理；**已经存在且没有标记的
    #   目录不接管** ⇒ 用户目录绝不会被误删）。
    own_dir(build_dir)
    own_dir(log_dir)

    summary = {
        "tool": "sanitizer_suite_gate", "version": tool_rev(),
        "generated_at": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "mode": "run" if args.run else "dry-run",
        "config": {"sanitizer": sanitizer, "repo": repo, "work_dir": work_dir,
                   "iso_dir": iso_dir, "build_dir": build_dir,
                   "build_type": "Debug", "generator": "Ninja",
                   "jobs": args.jobs, "inject_fault": args.inject_fault,
                   "cc": args.cc, "cmake": args.cmake,
                   "keep_work_dir": args.keep_work_dir},
        "isolation": {}, "build": {}, "instrumentation": {}, "ctest": {},
        "diagnostics": {}, "verdict": {},
    }

    # ★ **递归护栏（第二道闸）**：本进程已经在某次消毒器全量复测的**嵌套** ctest
    #   里 ⇒ 再跑一遍就会"隔离树→ctest→本门禁→隔离树"**无限递归** ⇒ 拒绝。
    #   ⇒ 退 77（= 判不了 / 不适用，**不是绿、不是红**）⇒ ctest 记 "Skipped"。
    if os.environ.get(NEST_ENV):
        why = ("**递归护栏触发**：本进程已在消毒器全量复测的**嵌套** ctest 里"
               " ⇒ 拒绝再跑（否则 隔离树→ctest→本门禁→隔离树 ⇒ 无限递归、"
               "永不收敛、磁盘被吃光）")
        print("[sangate] %s ⇒ 退出码 77（不是绿、不是红）" % why, file=sys.stderr)
        return _verdict(summary, 77, "skipped", [why], json_path)

    if not args.run:
        print_plan(args, sanitizer, iso_dir, build_dir, work_dir)
        summary["verdict"] = {"exit_code": 0, "status": "dry-run",
                              "reasons": ["未显式 --run ⇒ 只打印计划（默认不阻断）"]}
        _finish(summary, json_path)
        print("[sangate] 摘要 JSON：%s" % json_path)
        return 0

    if repo is None:
        print("[sangate] 环境未就绪：定位不到仓库根 ⇒ 77（不是绿）", file=sys.stderr)
        return _verdict(summary, 77, "skipped",
                        ["定位不到仓库根（用 --repo / XGUI_REPO 指定）"], json_path)

    # 工具链与磁盘
    for tool, argv0 in (("cmake", args.cmake), ("ctest", "ctest"),
                        ("git", "git"), ("编译器", args.cc)):
        if shutil.which(argv0) is None and not os.path.isfile(argv0):
            print("[sangate] 环境未就绪：找不到 %s（%s）⇒ 77（不是绿）"
                  % (tool, argv0), file=sys.stderr)
            return _verdict(summary, 77, "skipped",
                            ["工具链缺失：%s" % tool], json_path)
    try:
        free = shutil.disk_usage(work_dir).free
    except OSError:
        free = None
    if free is not None and free < 2 * 1024 ** 3:
        print("[sangate] 环境未就绪：磁盘可用 %d MB < 2 GB ⇒ 77（不是绿）"
              % (free // (1024 ** 2)), file=sys.stderr)
        return _verdict(summary, 77, "skipped", ["磁盘不足"], json_path)

    # ① 隔离树
    rc, why, present = prepare_isolated_tree(repo, iso_dir)
    summary["isolation"] = {"rc": rc, "detail": why, "required_paths": present,
                             "source": "git archive HEAD"}
    if rc != 0:
        print("[sangate] %s" % why, file=sys.stderr)
        return _verdict(summary, 77, "skipped", [why], json_path)
    print("[sangate] 隔离树：%s" % why)

    # 注入（只动隔离树）
    if args.inject_fault:
        ok2, why2 = inject_fault(iso_dir, args.inject_fault)
        print("[sangate] 注入：%s" % why2)
        summary["isolation"]["inject"] = {"ok": ok2, "detail": why2}
        if not ok2:
            return _verdict(summary, 77, "skipped",
                            ["注入失败：%s" % why2], json_path)

    # ② 构建
    rc, why, bsum = configure_and_build(iso_dir, build_dir, sanitizer, args.cc,
                                         args.cmake, args.jobs, args.build_timeout)
    summary["build"] = bsum
    if rc == 1:
        # 工具自身缺陷（不是环境问题）⇒ 判红：红灯必须指向**真实**的问题。
        print("[sangate] %s" % why, file=sys.stderr)
        return _verdict(summary, 1, "red", [why], json_path)
    if rc != 0:
        print("[sangate] %s" % why, file=sys.stderr)
        return _verdict(summary, 77, "skipped", [why], json_path)
    print("[sangate] %s" % why)

    # ③ 插桩三证
    ok3, why3, ev = verify_instrumentation(build_dir, sanitizer, args.cc,
                                           work_dir, bsum)
    summary["instrumentation"] = ev
    if not ok3:
        print("[sangate] %s" % why3, file=sys.stderr)
        return _verdict(summary, 77, "skipped", [why3], json_path)
    print("[sangate] %s" % why3)

    # ④ 全量 ctest
    junit = os.path.join(log_dir, "junit.xml")
    rc, out = run_ctest(build_dir, args.ctest_timeout, junit)
    with open(os.path.join(log_dir, "ctest.out"), "w", encoding="utf-8",
              errors="replace") as f:
        f.write(out)
    counts, jerr = parse_junit(junit)
    ctotal, _ = ctest_total(build_dir)
    pct, cfail, ctotal2 = parse_console_summary(out)
    last_log = read_last_test_log(build_dir)
    with open(os.path.join(log_dir, "LastTest.log"), "w", encoding="utf-8",
              errors="replace") as f:
        f.write(last_log)

    selfcheck = {"ok": None, "detail": ""}
    if counts is None:
        selfcheck = {"ok": False, "detail": "读不到 JUnit 计数：%s" % jerr}
    else:
        s = (counts["passed"] + counts["failed"] + counts["skipped"]
             + counts["disabled"])
        problems = []
        if s != counts["total"]:
            problems.append("三类之和 %d != 总条目 %d" % (s, counts["total"]))
        if ctotal is not None and ctotal != counts["total"]:
            problems.append("ctest -N 总数 %d != JUnit 总数 %d"
                            % (ctotal, counts["total"]))
        if ctotal2 is not None and counts["total"] != ctotal2:
            problems.append("控制台摘要总数 %d != JUnit 总数 %d"
                            % (ctotal2, counts["total"]))
        if cfail is not None and cfail != counts["failed"]:
            problems.append("控制台摘要失败数 %d != JUnit 失败数 %d"
                            % (cfail, counts["failed"]))
        selfcheck = {"ok": not problems,
                     "detail": "；".join(problems) if problems else
                     "Passed+Skipped+Failed(+Disabled) == 总条目数，三口径一致"}
    summary["ctest"] = {"rc": rc, "counts": counts, "selfcheck": selfcheck,
                        "console_pct": pct, "console_failed": cfail,
                        "console_total": ctotal2, "ctest_N_total": ctotal,
                        "junit": junit, "log": os.path.join(log_dir, "ctest.out")}
    print("[sangate] ctest rc=%s 计数=%s 自校验=%s"
          % (rc, counts, "OK" if selfcheck["ok"] else "失败：%s" % selfcheck["detail"]))

    # ⑤ 诊断三分类（**按 ctest 条目归属**）
    #    ⚠ 来源优先级：JUnit 的 `system-out`（实测 CTest 4.2 的 LastTest.log
    #      是**空的** ⇒ 用它会得出"0 诊断"的**假绿**）⇒ JUnit 为主，
    #      LastTest.log 仅当 JUnit 无条目时兜底。
    entries = split_junit_entries(junit)
    src_kind = "junit:system-out"
    if not entries:
        last_log = read_last_test_log(build_dir)
        entries = split_last_test_entries(last_log)
        src_kind = "LastTest.log"
    if not entries:
        entries = [("<ctest 控制台输出>", out)]
        src_kind = "ctest 控制台输出"

    # ⚠ **分类器自检**（判别力）：正例必须被抓住、良性必须不被当问题。
    #   ⇒ 分类器自身失真 ⇒ 判红（工具坏了比没有门禁更危险）。
    sc_ok, sc_detail = classifier_selfcheck(iso_dir)
    summary["diagnostics"] = {"classifier_selfcheck": {"ok": sc_ok,
                                                       "detail": sc_detail}}
    if not sc_ok:
        why = ("诊断分类器**自检失败**（分类器自身失真 ⇒ 读数不可信）⇒ 判红：%s"
               % "；".join(str(d) for d in sc_detail if not d.get("ok")))
        print("[sangate] %s" % why, file=sys.stderr)
        return _verdict(summary, 1, "red", [why], json_path)

    cls = classify_reports(entries, iso_dir)
    for k in cls:
        cls[k] = dedup_reports(cls[k])

    # ⚠ **扫描器自证**：分类器本身必须**真的在工作** ⇒ 证明"能看到已知形态"。
    #   判据：扫描到的条目数必须 > 0，且这些条目里**至少有一条**含消毒器记号
    #   （ASan/UBSan/TSan 的报告或良性提示）⇒ 否则"0 诊断"是**假绿**
    #   （分类器失效 / 输出没被采集到）⇒ 不得判绿（⇒ 77）。
    marker_re = re.compile(r"AddressSanitizer|UndefinedBehaviorSanitizer"
                           r"|ThreadSanitizer|LeakSanitizer|runtime error:")
    entries_with_marker = [n for n, t in entries if marker_re.search(t)]
    scanner = {"source": src_kind, "entries_scanned": len(entries),
               "entries_with_sanitizer_marker": len(entries_with_marker),
               "entries_with_marker_names": entries_with_marker[:10],
               "total_reports": sum(len(split_reports(t)) for _n, t in entries),
               "ok": bool(entries) and bool(entries_with_marker)}
    summary["diagnostics"].update({
        "counts": {k: len(v) for k, v in cls.items()},
        "items": {k: v for k, v in cls.items() if v},
        "scanner": scanner,
    })
    if not scanner["ok"]:
        why = ("诊断扫描器**自证失败**：从 %s 只取到 %d 个条目，其中含消毒器记号的"
               "有 %d 个 ⇒ \"0 诊断\"不可信（分类器失效或输出未被采集）⇒ 判不了"
               "（不是绿）" % (src_kind, scanner["entries_scanned"],
                          scanner["entries_with_sanitizer_marker"]))
        print("[sangate] %s" % why, file=sys.stderr)
        return _verdict(summary, 77, "skipped", [why], json_path)

    # ⑥ 判定
    reasons = []
    if not selfcheck["ok"]:
        reasons.append("计数口径漂移：%s ⇒ 读数不可信 ⇒ 判不了" % selfcheck["detail"])
    product = cls["product"]
    unattributed = cls["unattributed"]
    if product:
        reasons.append("产品代码的真实问题 %d 条" % len(product))
    if unattributed:
        reasons.append("无法归因的消毒器报告 %d 条（**不自动当绿**）"
                       % len(unattributed))

    if not selfcheck["ok"] or counts is None:
        status, code = "skipped", 77
    elif product or unattributed:
        status, code = "red", 1
    elif counts["failed"]:
        status, code = "red", 1
        reasons.append("ctest 失败条目 %d 个" % counts["failed"])
    else:
        status, code = "green", 0

    summary["verdict"] = {"exit_code": code, "status": status,
                          "reasons": reasons,
                          "note": "良性输出 %d 条、工具自带故意探针 %d 条 ⇒ 不算产品缺陷"
                                  % (len(cls["benign"]), len(cls["tool_probe"]))}
    _finish(summary, json_path)

    print("[sangate] 诊断分类：产品 %d / 工具探针 %d / 良性 %d / 未归因 %d"
          % (len(product), len(cls["tool_probe"]), len(cls["benign"]),
             len(unattributed)))
    for it in product + unattributed:
        print("[sangate]   · [%s] %s:%s 线程=%s 访问=%s 变量=%s 缺happens-before=%s"
              % (it["entry"], it["file"] or "?", it["line"] or "?",
                 it["thread"] or "-", it["access"] or "-",
                 it["variable"] or it["location"] or "-",
                 it["missing_happens_before"] or "-"))
    print("[sangate] 退出码 %d（%s）" % (code, status))
    print("[sangate] 摘要 JSON：%s" % json_path)
    print("[sangate] 工作根（判读产物：JSON 摘要 ＋ 精简日志）：%s" % work_dir)
    if (summary.get("cleanup") or {}).get("removed"):
        print("[sangate] 已清理：隔离树/构建树/中间日志"
              "（保留现场请用 --keep-work-dir）")
    return code


if __name__ == "__main__":
    sys.exit(main())
