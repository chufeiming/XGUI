#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁：示例层像素黄金快照（逐像素哈希 + 尺寸 + 关键区域统计）
#
#  职责：把示例界面**离屏渲染**出来的像素数据与入库基线比对，判红/判绿。
#
#  三条纪律（与 tools/golden.py 同源，但基线形态不同）：
#    1. **基线缺失 = SKIPPED（77），不是通过**：
#       > **原出处（2026-10-22 真实事故）**：本机没装 git-lfs ⇒ PNG 基线恒为
#       > 132 字节的 LFS 指针 ⇒ 门禁恒 SKIPPED ⇒ "门禁在跑"是假的。
#       > **现状订正（2026-10-23，负责人处置）**：仓内 `.gitattributes` 已改为
#       > **全仓退出 Git LFS**（二进制扩展名只保留 `-text`，不挂 filter/diff/merge）
#       > ⇒ 上述"PNG 基线恒为指针"的**前提已不成立**（基线以裸文件入库）。
#       > 但纪律本身**不变**：**判不了必须报 77，绝不报 0**。
#       ⇒ 本门禁的基线是**纯文本**（逐像素 sha256 + 尺寸 + 64×64 块的内容
#       像素统计）⇒ **可入库、可 diff、可评审、可进 ctest**，
#       且在本机真能判红。
#    2. **必须报差异**：只报"通过/失败"是不合格的——差异要落到"哪个示例、
#       哪个控件、哪一块、期望值 vs 实测值"。
#    3. **产出者失败 = 判红**：产出器跑不起来 ⇒ 回归网没跑起来 ⇒ ERROR（判红），
#       绝不拿旧产物充数。
#
#  用法：
#      python3 tools/examplesnap_gate.py --help
#      python3 tools/examplesnap_gate.py --record     # 生成/更新基线
#      python3 tools/examplesnap_gate.py --check      # 门禁比对（判红）
#      python3 tools/examplesnap_gate.py --report     # 只报告，不判红
#
#  退出码：0 = 通过；1 = 判红；2 = 用法错误；77 = SKIPPED（ctest 的 SKIP 码）
#
#  依赖：
#    · 产出器 = tools/xsnapshot（XgWidget_PaintTree → CPU 光栅 → 像素哈希）
#    · 产出器需要**引擎的静态库**（构建目录里）⇒ 没有构建树 ⇒ SKIPPED（如实登记）
#    · 产出器缺失时本脚本会用 tools/xsnapshot/build_local.sh 现场构建
#      （过渡期手段：正式做法是并入根 CMakeLists，见 README 的"接线提案"）
# =============================================================================
"""XGUI 示例层像素黄金快照门禁。"""

from __future__ import annotations

import argparse
import difflib
import os
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BASELINE_DIR = os.path.join(REPO, "tests", "Golden", "examples")
DEFAULT_BUILD_DIR = os.environ.get(
    "XGUI_XSNAP_BUILD_DIR", os.path.join(REPO, "build", "w3")
)
# 六个示例（26 篇 §2.3 的 B4 批次）。
APPS = ["textpad", "ribbon", "wordpad", "sheet", "ideshell", "codeview"]
# 产出者的超时（秒）：渲染六个界面不该更慢。
PRODUCE_TIMEOUT = 600
# 产出器构建的超时（秒）：一次全量编译。
BUILD_TIMEOUT = 900


# 产出器二进制的**候选落位**（按优先级）：
#   1) <build>/xsnapshot/xgui_examplesnap
#      —— build_local.sh 的落位；也是 CMake 目标设了 RUNTIME_OUTPUT_DIRECTORY 后的落位。
#   2) <build>/tools/xsnapshot/xgui_examplesnap
#      —— CMake 以 add_subdirectory("<绝对路径>") 引入工具目录时的**默认**落位
#         （根 CMakeLists.txt 里 a11y/ime/layoutlab/theme/stress 就是这样落的）。
# 两种落位都认 ⇒ 根 CMakeLists.txt 用哪种接法都能被门禁找到。
PRODUCER_RELATIVE_PATHS = (
    ("xsnapshot", "xgui_examplesnap"),
    ("tools", "xsnapshot", "xgui_examplesnap"),
)


def producer_candidates(build_dir: str) -> list[str]:
    """产出器二进制的候选路径（按优先级）。"""
    return [os.path.join(build_dir, *parts) for parts in PRODUCER_RELATIVE_PATHS]


def producer_path(build_dir: str) -> str:
    """产出器二进制的**规范**路径（构建落位 / 报错时指名的那一个）。"""
    return producer_candidates(build_dir)[0]


def source_paths() -> list[str]:
    """产出器的源文件（用于判断是否需要重建）。"""
    root = os.path.join(REPO, "tools", "xsnapshot")
    out: list[str] = []
    for dirpath, _dirs, files in os.walk(root):
        for name in sorted(files):
            if name.endswith((".cpp", ".h", ".sh")):
                out.append(os.path.join(dirpath, name))
    return out


def needs_rebuild(binary: str, sources: list[str]) -> bool:
    """产出器是否缺失或过期。"""
    if not os.path.isfile(binary):
        return True
    binary_mtime = os.path.getmtime(binary)
    for source in sources:
        if os.path.isfile(source) and os.path.getmtime(source) > binary_mtime:
            return True
    return False


def build_producer(build_dir: str) -> tuple[bool, str]:
    """现场构建产出器（过渡期手段）。返回 (是否成功, 说明)。"""
    script = os.path.join(REPO, "tools", "xsnapshot", "build_local.sh")
    if not os.path.isfile(script):
        return (False, "构建脚本不存在：" + script)
    try:
        proc = subprocess.run(
            ["bash", script, build_dir],
            cwd=REPO,
            capture_output=True,
            text=True,
            errors="replace",
            timeout=BUILD_TIMEOUT,
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        return (False, "构建产出器失败：%s" % exc)
    if proc.returncode != 0:
        tail = (proc.stderr or proc.stdout or "").strip().splitlines()[-5:]
        return (False, "构建产出器返回 %d：%s" % (proc.returncode, " / ".join(tail)))
    return (True, "已构建产出器：" + producer_path(build_dir))


def ensure_producer(build_dir: str, allow_build: bool) -> tuple[str | None, str]:
    """确保产出器可用。返回 (二进制路径或 None, 说明)。"""
    candidates = producer_candidates(build_dir)
    for binary in candidates:
        if not needs_rebuild(binary, source_paths()):
            return (binary, "复用已有产出器：" + binary)
    if not allow_build:
        return (None, "产出器缺失或过期，且已指定 --no-build：" + candidates[0])
    ok, message = build_producer(build_dir)
    if not ok:
        return (None, message)
    # ⚠ **必须返回"规范路径"**（`producer_path` = 候选表里的**第一个**，即
    #   `<build>/xsnapshot/xgui_examplesnap`），**不能**返回上面 for 循环残留的
    #   `binary` 变量：那个变量此时是**最后一个候选**（`<build>/tools/xsnapshot/…`），
    #   并不是刚构建出来的那个 ⇒ 门禁会去跑一个**不存在的二进制** ⇒ 误判红。
    #   （候选表为空时更糟：旧写法直接抛 NameError。）
    return (producer_path(build_dir), message)


def produce(binary: str, out_dir: str, case: str | None,
            fault: str | None = None) -> tuple[bool, str]:
    """产出当前渲染。返回 (是否成功, 说明)。"""
    try:
        os.makedirs(out_dir, exist_ok=True)
    except OSError as exc:
        return (False, "当前渲染目录无法创建：%s" % exc)
    # 先清旧产物：产出者失败时不得拿陈旧文件充数。
    for app in APPS:
        path = os.path.join(out_dir, app + ".snap")
        if os.path.exists(path):
            try:
                os.remove(path)
            except OSError as exc:
                return (False, "清理旧当前渲染失败：%s" % exc)
    argv = [binary, "--out-dir=" + out_dir]
    if case:
        argv.append("--app=" + case)
    if fault:
        argv.append("--fault=" + fault)
    try:
        proc = subprocess.run(
            argv, cwd=REPO, capture_output=True, text=True,
            errors="replace", timeout=PRODUCE_TIMEOUT,
        )
    except subprocess.TimeoutExpired:
        return (False, "产出命令超时（>%ds）" % PRODUCE_TIMEOUT)
    except OSError as exc:
        return (False, "产出命令执行失败：%s" % exc)
    if proc.returncode != 0:
        tail = (proc.stderr or proc.stdout or "").strip().splitlines()[-5:]
        return (False, "产出命令返回 %d：%s" % (proc.returncode, " / ".join(tail)))
    return (True, proc.stdout.strip())


def read_text(path: str) -> str:
    with open(path, encoding="utf-8") as handle:
        return handle.read()


def parse_contexts(text: str) -> list[str]:
    """给每一行标上"它属于谁"（哪个控件 / 画布 / 应用）。

    快照文本是分节的（[app] / [canvas] / [widget] / [skipped]）⇒ 差异必须能
    落到**具体的控件**上，否则"哈希变了"等于没说。
    """
    contexts: list[str] = []
    section = ""
    widget: dict[str, str] = {}
    for line in text.splitlines():
        if line.startswith("["):
            section = line.strip()
            if section == "[widget]":
                widget = {}
            # ⚠ **节标题也要占一行上下文**：否则上下文列表与行列表错位
            #   ⇒ 差异会被归到**错的控件**上（判据没错，定位错 ⇒ 更坏）。
            contexts.append(section)
            continue
        if "=" in line:
            key, value = line.split("=", 1)
            widget[key.strip()] = value.strip()
        if section == "[widget]":
            contexts.append(
                "控件 #%s(%s) rect=%s"
                % (widget.get("index", "?"), widget.get("kind", "?"),
                   widget.get("rect", "?"))
            )
        elif section == "[canvas]":
            contexts.append("画布")
        elif section == "[skipped]":
            contexts.append("跳过项")
        else:
            contexts.append("应用")
    return contexts


def diff_blocks(base_text: str, current_text: str) -> list[tuple[str, list[str]]]:
    """按差异块给出 (上下文, [基线行, 当前行…])。"""
    base_lines = base_text.splitlines()
    current_lines = current_text.splitlines()
    base_ctx = parse_contexts(base_text)
    current_ctx = parse_contexts(current_text)
    matcher = difflib.SequenceMatcher(None, base_lines, current_lines)
    blocks: list[tuple[str, list[str]]] = []
    for tag, i1, i2, j1, j2 in matcher.get_opcodes():
        if tag == "equal":
            continue
        context = ""
        if j1 < len(current_ctx):
            context = current_ctx[j1]
        elif i1 < len(base_ctx):
            context = base_ctx[i1]
        lines = ["- " + line for line in base_lines[i1:i2]]
        lines += ["+ " + line for line in current_lines[j1:j2]]
        blocks.append((context, lines))
    return blocks


def summarize_change(line: str) -> str:
    """把一行差异翻译成人能定位的话（哪个控件 / 哪一块）。"""
    stripped = line.strip()
    if stripped.startswith("hash ="):
        return "哈希变化：" + stripped[len("hash ="):].strip()
    if stripped.startswith("content_pixels ="):
        return "内容像素数变化：" + stripped[len("content_pixels ="):].strip()
    if stripped.startswith("commands ="):
        return "绘制命令数变化：" + stripped[len("commands ="):].strip()
    if stripped.startswith("rect ="):
        return "矩形变化：" + stripped[len("rect ="):].strip()
    if stripped.startswith("kind ="):
        return "控件种类变化：" + stripped[len("kind ="):].strip()
    if stripped.startswith("reason ="):
        return "跳过项变化：" + stripped[len("reason ="):].strip()
    if stripped.startswith("block_counts ="):
        return "关键区域统计（64×64 块的内容像素数）变化"
    if stripped.startswith("canvas ="):
        return "画布尺寸变化：" + stripped[len("canvas ="):].strip()
    return stripped


def main() -> int:
    parser = argparse.ArgumentParser(
        prog="examplesnap_gate.py",
        description="XGUI 示例层像素黄金快照门禁（文本基线；仓内已全仓退出 Git LFS）",
    )
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--record", action="store_true", help="把当前渲染记为基线（字节级复制）")
    modes.add_argument("--check", action="store_true", help="与基线比对，判红返回非 0")
    modes.add_argument("--report", action="store_true", help="只报告差异统计，不判红")
    parser.add_argument("--baseline-dir", default=DEFAULT_BASELINE_DIR, help="基线目录")
    parser.add_argument("--build-dir", default=DEFAULT_BUILD_DIR, help="引擎构建目录")
    parser.add_argument("--case", default=None, help="只跑某个示例")
    parser.add_argument("--no-build", action="store_true",
                        help="不现场构建产出器（要求它已存在）")
    parser.add_argument("--fault", default=None, metavar="APP[@WIDGET]:X,Y",
                        help="**负例验证**：让产出者人为改动一个像素"
                             "（形如 textpad:100,10 打画布，textpad@1:100,10 打控件）")
    parser.add_argument("--current-dir", default=None,
                        help="当前渲染落盘目录（默认 <构建目录>/examplesnap）")
    args = parser.parse_args()

    build_dir = os.path.abspath(args.build_dir)
    baseline_dir = os.path.abspath(args.baseline_dir)
    current_dir = os.path.abspath(
        args.current_dir or os.path.join(build_dir, "examplesnap")
    )

    if not os.path.isdir(build_dir):
        print("[examplesnap] SKIPPED: 构建目录不存在：%s" % build_dir)
        print("[examplesnap] ⚠ 这是**已登记的门禁空洞**，不得视为通过。")
        return 77

    binary, message = ensure_producer(build_dir, not args.no_build)
    if binary is None:
        print("[examplesnap] SKIPPED: %s" % message)
        print("[examplesnap] ⚠ 这是**已登记的门禁空洞**，不得视为通过。")
        return 77
    print("[examplesnap] %s" % message)

    ok, detail = produce(binary, current_dir, args.case, args.fault)
    if not ok:
        print("[examplesnap] FAIL: %s" % detail)
        print("[examplesnap] → 判红：产出者没跑起来 ⇒ 回归网没有运行。")
        return 1
    if detail:
        print(detail)

    apps = [args.case] if args.case else APPS
    n_pass = n_fail = n_skip = 0
    for app in apps:
        current_path = os.path.join(current_dir, app + ".snap")
        baseline_path = os.path.join(baseline_dir, app + ".snap")
        if not os.path.isfile(current_path):
            print("[examplesnap] case=%s  FAIL: 当前渲染缺失：%s" % (app, current_path))
            n_fail += 1
            continue
        if args.record:
            try:
                os.makedirs(baseline_dir, exist_ok=True)
                shutil.copyfile(current_path, baseline_path)
            except OSError as exc:
                print("[examplesnap] case=%s  FAIL: 基线写入失败：%s" % (app, exc))
                n_fail += 1
                continue
            print("[examplesnap] case=%s  RECORDED: %s" % (app, baseline_path))
            n_pass += 1
            continue
        if not os.path.isfile(baseline_path):
            print("[examplesnap] case=%s  SKIPPED: 基线尚未生成：%s" % (app, baseline_path))
            n_skip += 1
            continue
        base_text = read_text(baseline_path)
        current_text = read_text(current_path)
        if base_text == current_text:
            print("[examplesnap] case=%s  PASS: 与基线逐字节一致" % app)
            n_pass += 1
            continue
        blocks = diff_blocks(base_text, current_text)
        print("[examplesnap] case=%s  FAIL: 与基线不符（%d 处差异）" % (app, len(blocks)))
        for context, lines in blocks[:20]:
            print("    · %s" % (context if context else "（未定位）"))
            for line in lines[:6]:
                print("        %s" % summarize_change(line))
        if len(blocks) > 20:
            print("    …（其余 %d 处差异略）" % (len(blocks) - 20))
        n_fail += 1

    print("[examplesnap] 汇总: 共 %d 例，通过 %d，判红 %d，跳过 %d"
          % (len(apps), n_pass, n_fail, n_skip))
    if args.report:
        return 0
    if n_fail:
        print("[examplesnap] FAIL: %d 个示例的像素快照与基线不符" % n_fail, file=sys.stderr)
        return 1
    if n_skip:
        print("[examplesnap] ⚠ SKIPPED 项是**已登记的门禁空洞**，不得视为通过。")
        return 77
    return 0


if __name__ == "__main__":
    sys.exit(main())
