#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁共用的「产出者新鲜度」判据（**唯一事实源**）
#
#  职责：回答一个问题 ——
#    「**这个产出者二进制，是不是按*当前*源码构建出来的？**」
#  谁在用它：`tools/golden.py`（黄金快照门禁）、`tools/examplesnap_gate.py`
#  （示例层像素门禁）。两边的**口径必须一致** ⇒ 判据只写这一份。
#
#  ★ **为什么要有这个判据（2026-10-24，负责人实测）**：
#    真实事故：主树的 `build/xgui_bench_draw` 比修复源码 `tools/drawbench/Main.cpp`
#    **旧** ⇒ 它产出的是修复**前**的渲染 ⇒ 黄金快照门禁判红（26400 像素差），
#    而**两棵独立新鲜构建树**逐字节互证**没有回归** ⇒ 那条红是**假红**。
#    ⇒ 缺陷形态不是"渲染坏了"，而是「**门禁把"判不了"判成了"产品缺陷"**」。
#    ⇒ 处置：产出者陈旧 ⇒ 报 **77/SKIPPED**（"判不了"），**不得**报红。
#    （AGENTS.md §3.5 第 9 条 / §6 空洞登记表：门禁的失败信息必须指向真实原因。）
#
#  ★ **两条判定，缺一即不 fresh**：
#    (a) 产出者二进制的 mtime ≥ 最新「像素影响源码」的 mtime；
#    (b) 若给出了 build_dir、且其中找得到引擎静态库（libxgui_*.a）：
#        **库**的最新 mtime ≥ **引擎源码**的最新 mtime（否则 = 构建树陈旧）。
#    (b) 不可省：`tools/xsnapshot/build_local.sh` 现场重建时**链的是构建目录里
#    那个旧引擎库** ⇒ 只看 (a) 会以为"重建过了就新鲜" ⇒ 重建出来的仍然是旧渲染。
#
#  ⚠ **"像素影响源码集合"不得把门禁脚本自身算进去**：
#    否则「改门禁脚本」⇒ 产出者永远显得陈旧 ⇒ 门禁**永远 77** ⇒ 门禁被焊死。
#    ⇒ 各门禁在调用处声明自己的集合（`src/` + `include/` + 该门禁的产出者源码）。
#
#  退出码语义（由调用方兑现）：fresh ⇒ 门禁照常判红/判绿；
#    不 fresh ⇒ 门禁必须报 **77（SKIPPED）**，并给出**可执行的处置**。
# =============================================================================
"""XGUI 产出者新鲜度判据（供各像素门禁共用）。"""

from __future__ import annotations

import os
import time

#: 引擎源码根 —— (b) 条判定用（"引擎源码"指的就是这两棵）。
ENGINE_SOURCE_ROOTS = ("src", "include")

#: 引擎静态库的文件名形态 —— (b) 条判定用。
ENGINE_LIB_PREFIX = "libxgui_"
ENGINE_LIB_SUFFIX = ".a"

#: **源码**文件的后缀 —— 「像素影响源码」只认这些。
#: ⚠ **为什么只认源码**（2026-10-24，实测踩中）：
#:   产出者源码目录里混着**构建脚本**（`tools/xsnapshot/build_local.sh`、
#:   `verify_gate.sh`）、**构建描述**（`CMakeLists.txt`）与**说明文档**（`README.md`）
#:   ⇒ 它们**改不动一个像素** ⇒ 把它们算进"像素影响源码" ⇒ 改一下构建脚本就会让
#:   产出者显得陈旧 ⇒ 门禁白白触发一次**几分钟**的现场重建 ⇒ 纯噪声。
#:   ⇒ 判据只认**能进翻译单元的文件**；目录**仍然照常出现在 source_roots 里**
#:     （见 tools/golden.py / tools/examplesnap_gate.py 的 PIXEL_SOURCE_ROOTS）。
SOURCE_SUFFIXES = (".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx",
                   ".inl", ".ipp")

#: 陈旧时的**可执行处置**（必须能照着做，不是"请重试"）。
REBUILD_HINT = "重建：tools/build_wsl.sh test"

#: 遍历源码树时**跳过**的目录名（构建产物 / 缓存 / 版本库 ⇒ 不是源码）。
_SKIP_DIRS = frozenset((".git", "build", "__pycache__", ".cache"))


def _fmt(mtime: float) -> str:
    """把 mtime 格式成人能读的时间戳（门禁日志里要看得出"旧了多少"）。"""
    try:
        return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(mtime))
    except (OSError, OverflowError, ValueError):
        return str(mtime)


def _newest_in_root(repo: str, root: str) -> tuple[float, str]:
    """单个源码根里最新的源码文件 (mtime, 路径)；没有 ⇒ (0.0, "")。"""
    newest = 0.0
    hit = ""
    base = os.path.join(repo, root)
    if not os.path.isdir(base):
        return (0.0, "")
    for dirpath, dirs, files in os.walk(base):
        dirs[:] = sorted(d for d in dirs if d not in _SKIP_DIRS)
        for name in sorted(files):
            if not name.endswith(SOURCE_SUFFIXES):
                continue
            path = os.path.join(dirpath, name)
            try:
                mtime = os.path.getmtime(path)
            except OSError:
                continue
            if mtime > newest:
                newest = mtime
                hit = path
    return (newest, hit)


def newest_source_mtime(repo: str, source_roots: list[str]) -> tuple[float, str]:
    """返回 (最新 mtime, 命中的文件路径)；集合为空时返回 (0.0, "")。

    `source_roots` 是**相对仓库根**的目录列表（如 `["src", "include",
    "tools/drawbench"]`）；不存在的目录按"空"处理（不是错误）。

    ⚠ **只认源码文件**（后缀见 `SOURCE_SUFFIXES`）：目录里的构建脚本 / 构建描述 /
      说明文档**改不动像素** ⇒ 不该让产出者因它们而显得陈旧（理由见常量注释）。
    """
    per_root = newest_per_root(repo, source_roots)
    newest = 0.0
    hit = ""
    for mtime, path in per_root.values():
        if mtime > newest:
            newest = mtime
            hit = path
    return (newest, hit)


def newest_per_root(repo: str, source_roots: list[str]) -> dict:
    """**一次**扫描给出每个源码根各自最新的源码文件 (mtime, 路径)。

    ⇒ 为什么要"每根一份"：判据 (b) 要的是「**引擎源码**」的最新 mtime，
      而它就是 `src/` 与 `include/` 两根 ⇒ 若分两次扫描，等于**把同一棵源码树
      stat 两遍**（在 `/mnt/e` 这类 Windows 挂载盘上，每次 stat ≈ 1.6ms ⇒
      实测整体判据被拖到 62s）⇒ ⇒ **一次扫描、每根一份**。
    """
    out = {}
    for root in source_roots:
        out[root] = _newest_in_root(repo, root)
    return out



def _engine_lib_mtime(build_dir: str) -> tuple[float, str]:
    """构建树里最新的引擎静态库 (mtime, 路径)；找不到 ⇒ (0.0, "")。

    ⚠ **只看构建根的一层**（2026-10-25 负责人修正，两次修正）：
      ① 原实现是**无界递归** ⇒ 主树 `build/`（底下躺着 73 棵完整隔离构建树）
         实测把 `xgui_gate_golden` 拖成**分钟级**（跑 7 分钟未出结果）。
      ② 改成"深度 ≤3 + 跳过产物目录"**仍然慢**（49.8s / 4361 个目录 / 29664 个文件）
         ⇒ 实测根因不是深度，而是 **`/mnt/e`（Windows 挂载盘）上每个文件项约
         1.6ms** ⇒ 瓶颈是"**碰了多少条目**"，不是"走了多深"。
      ⇒ **最终口径**：只 `listdir` **构建根本身** ＋ 标准的 `examples/` 子目录，
         **按名字先筛再 stat**（不 stat 不相干的名字）。
         ⇒ 代价 ≈ 2 次 listdir ＋ 十几次 stat ⇒ **亚秒级**（实测 62.3s → 1.45s）。
         ⇒ ★ **本仓的真实布局＝引擎静态库落在构建根**（实测 `build/libxgui_*.a`
           共 12 个）⇒ (b) 条在**真实构型**下**适用**（不是一条永不生效的条款）。
         ⇒ 若某构型把引擎库放在更深处 ⇒ 本条判定**不适用**（"不适用"⇒ 不阻断，
            **不会**造成假红）—— 与 `producer_freshness` 的既有语义一致；
            且该结论**必须出现在说明里**（明说「不适用」）⇒ 不许静默当作"已核验"。
    """
    newest = 0.0
    hit = ""
    for cand_dir in (build_dir, os.path.join(build_dir, "examples")):
        try:
            entries = os.listdir(cand_dir)
        except OSError:
            continue
        for name in entries:
            if not name.startswith(ENGINE_LIB_PREFIX):
                continue
            if not name.endswith(ENGINE_LIB_SUFFIX):
                continue
            path = os.path.join(cand_dir, name)
            try:
                if not os.path.isfile(path):
                    continue
                mtime = os.path.getmtime(path)
            except OSError:
                continue
            if mtime > newest:
                newest = mtime
                hit = path
    return (newest, hit)


def _engine_roots(source_roots: list[str]) -> list[str]:
    """(b) 条判定用的**引擎源码根**。

    = `source_roots` 里属于引擎的那些（`src/` / `include/`）；
    若一个都没有 ⇒ 退回规范的引擎根（`ENGINE_SOURCE_ROOTS`）——
    (b) 判的是「**构建树**陈不陈旧」，它与门禁选哪些像素源码无关。
    """
    picked = [r for r in source_roots if r in ENGINE_SOURCE_ROOTS]
    return picked if picked else list(ENGINE_SOURCE_ROOTS)


def producer_freshness(binary: str, repo: str, source_roots: list[str],
                        build_dir: str | None = None) -> tuple[bool, str]:
    """产出者是否"当前"。返回 (fresh, detail)。

    判定（两条，缺一即不 fresh）：
      (a) binary 的 mtime ≥ 最新"像素影响源码"的 mtime；
      (b) 若 build_dir 给出、且其中能找到引擎静态库（libxgui_*.a，递归找）：
          库的最新 mtime ≥ 引擎源码的最新 mtime（否则 = 构建树陈旧）。
    产出者不存在 ⇒ (False, "产出者不存在：<path>")。
    detail 必须包含**可执行处置**（例如"重建：tools/build_wsl.sh test"）。
    """
    if not os.path.isfile(binary):
        return (False, "产出者不存在：%s；处置：%s" % (binary, REBUILD_HINT))

    try:
        bin_mtime = os.path.getmtime(binary)
    except OSError as exc:
        return (False, "产出者不可读：%s（%s）；处置：%s" % (binary, exc, REBUILD_HINT))

    per_root = newest_per_root(repo, list(source_roots))
    src_mtime = 0.0
    src_path = ""
    for mtime, path in per_root.values():
        if mtime > src_mtime:
            src_mtime = mtime
            src_path = path
    if src_mtime > 0.0 and bin_mtime < src_mtime:
        return (False,
                "产出者陈旧：产出者比源码旧 —— %s（mtime=%s）比像素影响源码旧："
                "%s（mtime=%s）⇒ 它产出的是**旧代码**的渲染 ⇒ 本门禁**判不了**"
                "（不是产品缺陷）；处置：%s"
                % (binary, _fmt(bin_mtime), src_path, _fmt(src_mtime), REBUILD_HINT))

    lib_note = "未提供构建目录 ⇒ (b) 条判定不适用"
    if build_dir and os.path.isdir(build_dir):
        lib_mtime, lib_path = _engine_lib_mtime(build_dir)
        if lib_path:
            eng_mtime = 0.0
            eng_path = ""
            for root in _engine_roots(list(source_roots)):
                mtime, path = per_root.get(root, (0.0, ""))
                if mtime > eng_mtime:
                    eng_mtime = mtime
                    eng_path = path
            if eng_path and lib_mtime < eng_mtime:
                return (False,
                        "产出者陈旧：产出者比源码旧 —— 更深一层：构建树里的引擎静态库"
                        "%s（mtime=%s）比引擎源码旧：%s（mtime=%s）⇒ 现场重建出来的"
                        "产出者**仍会链到旧引擎** ⇒ 本门禁**判不了**（不是产品缺陷）；"
                        "处置：%s"
                        % (lib_path, _fmt(lib_mtime), eng_path, _fmt(eng_mtime),
                           REBUILD_HINT))
            lib_note = ("引擎静态库最新 %s（mtime=%s）" % (lib_path, _fmt(lib_mtime)))
        else:
            lib_note = "构建目录里没有引擎静态库 ⇒ (b) 条判定不适用"

    return (True,
            "产出者当前：%s（mtime=%s）；像素影响源码最新 %s（mtime=%s）；%s"
            % (binary, _fmt(bin_mtime), src_path or "（无）", _fmt(src_mtime), lib_note))
