#!/usr/bin/env python3
# =============================================================================
#  XGUI — stalenum（文档数字陈旧度审计）的判别力自检
#
#  核心命题：**尺子必须能咬**。一个从不报红的数字审计器等于没有审计器 ——
#  它只会给人"文档没问题"的错觉（而本仓的历史教训恰恰是：过期数字**从不
#  有人喊疼**）。
#
#  ⇒ 本脚本用**构造的文档片段**（不依赖仓库真实内容）钉死 stalenum 的判定
#    语义，五条语义 ＋ 一条 CLI 端到端都必须成立：
#      ① 陈旧数字（与任何实测口径都不符）⇒ **必须判红并点名该数字**；
#      ② 数字与实测口径一致 ⇒ **必须不报**（不能"一律判红"）；
#      ③ 带日期的历史读数 ⇒ **只报告不判红**（历史读数不是缺陷）；
#      ④ 个例的断言增量（"+9 断言"）⇒ **根本不构成计数声明**（不得报）；
#      ⑤ CLI 端到端（能读到真实构建树时才有意义）：跑真实的
#         `tools/stalenum.py --scan ... --check` ⇒ 必须退出码 1 并点名该数字。
#      ⑥ **ABI 版本号**判据（2026-10-24 rev2 由死代码修活）⇒ **三向可判**：
#         陈旧版本号必红 / 一致版本号不报 / 台账形态的历史版本号只进"疑似"段；
#         且**修前等价实现 ＋ 同一夹具 ⇒ 0 条命中** ⇒ 绿→红的差分才是真判别力。
#      ⑦ **路径分隔符不敏感**（2026-10-24 rev3 修活的平台依赖缺陷）：台账路径的
#         POSIX 形态与 Windows 形态 ⇒ 判定**必须相同**；且未归一化的等价实现
#         ＋ 同一行 ⇒ **两者必须不同**（差分可证）＋ 源码级常量不变量。
#
#  ⚠ **夹具自带合成实测值**（不读构建树）⇒ 本脚本在**没有构建树的仓库副本**
#    里也能跑（门禁自检的副本就没有 build/）⇒ 自检不会因为"跑不了"而失效。
#  ⚠ **夹具建在系统临时目录、用完即删** ⇒ 跑完仓库工作区**零残留**。
#
#  用法：python3 tools/stalenum_neg.py     # 退出码 0 = 判别力完好
#
#  ── 盒式头 ────────────────────────────────────────────────────────────────
#  文件:   stalenum_neg.py
#  模块:   tools（门禁与度量） / stalenum-neg（文档数字审计的判别力自检）
#  职责:   负例验证 —— 证明 `tools/stalenum.py` **能判红**（陈旧必红 / 一致不报 /
#          历史不红 / 个例增量不构成计数声明 ＋ CLI 端到端 ＋ ABI 版本号三向可判）
#  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
#  说明:
#      **尺子必须能咬**：一个从不报红的数字审计器只会给人"文档没问题"的错觉，
#      而本仓的历史教训恰恰是"过期数字**从没有人喊疼**" ⇒ 判别力必须被证明。
#
#      **夹具自带合成实测值**（不读构建树）⇒ 本脚本在**没有构建树的仓库副本**
#      里也能跑 ⇒ 门禁自检的副本（copytree 忽略 build/）不会因为"跑不了"而
#      把自检变成"永远绿"。
#
#      **每条判据都要自己的阳性对照**：ABI 版本号那条（2026-10-24 rev2 修活的
#      死代码）额外构造"修前等价实现"跑**同一夹具** ⇒ 必须 0 条命中 ⇒ 绿→红
#      的差分才是真判别力（否则"一直绿"也可能是"判据根本不会咬"）。
#
#  依赖:   标准库；构造夹具（临时目录）；只读被测脚本
#  导出:   main（命令行入口，退出码 0 = 判别力完好）
#  不变量: 夹具必须与仓库真实文档无关；不得修改仓库任何文件；夹具用完即删
#  线程:   单线程
#  变更:
#      2026-10-23  rev1  初版（组员·门禁与度量组）
#      2026-10-24  rev2  补 ABI 版本号判据的负例（组员 W-P9·门禁与度量组）：
#                   三向可判 ＋ 修前等价实现的绿→红阳性对照 ＋ 夹具用完即删
#      2026-10-24  rev3  补「路径分隔符不敏感」负例（负责人）：历史策略表用
#                   `os.path.join` 构造 ⇒ Windows 上恒不命中 ⇒ 补跨平台源码级
#                   不变量 ＋ 比较点归一化的绿→红差分
#      2026-10-24  rev4  ⑤ CLI 端到端与 stalenum 的**构建树新鲜度闸门**对齐
#                   （负责人）：陈旧树 ⇒ 复算降级为 SKIP(77) ⇒ 该端到端判例
#                   **判不了 ⇒ 显式跳过**，不再把 77 当成"没报红"的失败
# =============================================================================
"""stalenum 的判别力自检（构造夹具，不依赖仓库真实文档）。"""

from __future__ import annotations

import atexit
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
import types

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(REPO, "tools")
STALENUM = os.path.join(TOOLS, "stalenum.py")

#: 合成实测值（夹具专用；**不读**构建树 ⇒ 副本里也能跑）。
FAKE_SUITES = [("行为组(合成)", 1022)]
FAKE_ASSERTIONS = [("行为组(合成)", 63171)]
FAKE_VALUES = {"suites": FAKE_SUITES, "assertions": FAKE_ASSERTIONS}
FAKE_COMMANDS = {"suites": "（合成夹具）", "assertions": "（合成夹具）"}
FAKE_TRUSTED = {"suites": True, "assertions": True}

#: **合成 ABI 版本实测值**（夹具专用；口径与 `tools/stalenum.py` 的
#: `measure_abi()` 一致：major*10000 + minor*100 + patch）⇒ 此处取 0.10.0。
FAKE_ABI_VERSION = 0 * 10000 + 10 * 100 + 0
#: 实测值的**文本形态**（夹具里写它 ⇒ 命中实测口径 ⇒ 不报）。
FAKE_ABI_TEXT = "0.10.0"
#: 与实测**不同**的历史版本号（夹具里写它 ⇒ 必须判红）。
STALE_ABI_TEXT = "0.9.0"
#: 夹具的实测值集合 **＋ ABI 版本口径**（其余口径沿用上面的合成值）。
FAKE_VALUES_ABI = dict(FAKE_VALUES)
FAKE_VALUES_ABI["abi_version"] = [("ABI 版本", FAKE_ABI_VERSION)]
FAKE_COMMANDS_ABI = dict(FAKE_COMMANDS)
FAKE_COMMANDS_ABI["abi_version"] = "（合成夹具）"
FAKE_TRUSTED_ABI = dict(FAKE_TRUSTED)
FAKE_TRUSTED_ABI["abi_version"] = True

#: 修前（rev1）解析方式的**源码锚点**：`audit()` 里"版本号先于 int() 解析"那段。
PRE_FIX_ANCHOR = 'if kind == "abi_version":'
#: 该锚点必须紧跟的**特征行**（用来把"解析段"与后面的"actual 计算段"分开）。
PRE_FIX_SIGNATURE = 'parts = text.split(".")'
#: 该段的**下界锚点**：键值登记行（它之后的一切逐字不动）。
PRE_FIX_TAIL = "key = (rel, i + 1, kind, claimed)"

#: **台账路径**的两种形态：POSIX 形态（`audit()` 归一化后的 `rel` 形态）与
#: **Windows 形态**（反斜杠）⇒ 二者的判定**必须相同**（否则历史策略在 Windows
#: 上静默失效）。
LEDGER_REL_POSIX = "txt/XGUI/23_审计迭代台账.md"
LEDGER_REL_WIN = "txt\\XGUI\\23_审计迭代台账.md"
#: 触发「当前口径」标记的一行（**不含**作废标记 / 日期 / 基准语境 ⇒ 走到
#:   `HISTORICAL_FILES` 判定 ⇒ 分隔符不敏感才有意义）。
LINE_CURRENCY = "- **当前 ABI 版本 0.9.0**"


def load_module():
    spec = importlib.util.spec_from_file_location("stalenum_under_test", STALENUM)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    sys.path.insert(0, TOOLS)
    try:
        spec.loader.exec_module(mod)
    finally:
        try:
            sys.path.remove(TOOLS)
        except ValueError:
            pass
    return mod


def write_fixture_at(path: str, body: str) -> str:
    """在指定路径写夹具（自动建父目录）。返回该路径。"""
    parent = os.path.dirname(path)
    if parent:
        os.makedirs(parent, exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(body)
    return path


def write_fixture(tmp: str, name: str, body: str) -> str:
    return write_fixture_at(os.path.join(tmp, "%s.md" % name), body)


def build_prefix_source(src: str) -> str | None:
    """把现行 `stalenum.py` 的源码**手术**成"修前等价"的版本。

    修法只有一处（2026-10-24 rev2 修活的那处）：把「版本号先于 int() 单独
    解析」换回修前的「统一走 int()」⇒ `"0.9.0"` 抛 ValueError ⇒ 该声明被
    `continue` 跳过 ⇒ **abi_version 判据彻底不可达**（死代码）。

    ⚠ **不取 git 历史版本**：门禁自检跑在**没有 .git 的副本**里 ⇒ 依赖 git
      会让这条阳性对照在副本里退化成"永远跳过" ⇒ 对照失效。
    ⚠ 手术**只动那一段**（其余语义逐字保留）⇒ 对照打的就是"版本号解析"这
      一处判据，不会牵连别的判据（rev2 的提交只改了这一段 ⇒ "现行减去这一段"
      ≡ rev1）。
    ⚠ 锚点找不到 ⇒ 返回 None（**不许静默放过**：判别力不可证 ⇒ 判红）。
    """
    lines = src.split("\n")
    start = None
    for i, ln in enumerate(lines):
        if PRE_FIX_ANCHOR not in ln:
            continue
        window = "\n".join(lines[i:i + 4])
        if PRE_FIX_SIGNATURE not in window:
            continue        # 这是后面"actual 计算"那一处 ⇒ 不是解析段
        start = i
        break
    if start is None:
        return None
    end = None
    for j in range(start, len(lines)):
        if PRE_FIX_TAIL in lines[j]:
            end = j
            break
    if end is None:
        return None
    anchor = lines[start]
    indent = anchor[:len(anchor) - len(anchor.lstrip())]
    # ⚠ 连同锚点**上方那段注释**一起去掉（否则构造出的源码里会留着"必须先于
    #   int() 解析"的说明 ⇒ 源码在自述一件它已经不做的事）。
    head = start
    while head > 0:
        prev = lines[head - 1].strip()
        if not prev.startswith("#"):
            break
        head -= 1
    body = [
        indent + "try:",
        indent + '    claimed = int(text.replace(",", ""))',
        indent + "except ValueError:",
        indent + "    continue",
        indent + "if claimed < MIN_COUNT:",
        indent + "    continue",
    ]
    return "\n".join(lines[:head] + body + lines[end:])


def load_prefix_module():
    """构造并载入"修前等价"的 `stalenum` 模块（构造不出来 ⇒ 返回 None）。"""
    try:
        with open(STALENUM, encoding="utf-8") as f:
            src = f.read()
    except OSError:
        return None
    mutated = build_prefix_source(src)
    if mutated is None:
        return None
    mod = types.ModuleType("stalenum_prefix_under_test")
    mod.__file__ = STALENUM
    sys.path.insert(0, TOOLS)
    try:
        exec(compile(mutated, STALENUM, "exec"), mod.__dict__)
    finally:
        try:
            sys.path.remove(TOOLS)
        except ValueError:
            pass
    return mod


#: **比较点归一化**那一行的源码锚点（修活后新增）。
NORMALIZE_ANCHOR = 'rel_norm = rel_path.replace("\\\\", "/")'


def build_unnormalized_source(src: str) -> str | None:
    """把现行 `stalenum.py` 的源码**手术**成"未归一化"的等价版本。

    修法只有一处（2026-10-24 rev3）：`classify()` 在**比较点**把传入路径归一化成
    POSIX 形态 ⇒ 把这一行换回 `rel_norm = rel_path`（不归一化）⇒ 传入 Windows
    形态的反斜杠路径时，「台账/冻结计划只进疑似」这条策略**静默失效**（历史读数
    被当成当前口径判红）。

    ⚠ 锚点找不到 ⇒ 返回 None（**不许静默放过**：判别力不可证 ⇒ 判红）。
    """
    if NORMALIZE_ANCHOR not in src:
        return None
    return src.replace(NORMALIZE_ANCHOR, "rel_norm = rel_path", 1)


def load_unnormalized_module():
    """构造并载入"未归一化"的 `stalenum` 模块（构造不出来 ⇒ 返回 None）。"""
    try:
        with open(STALENUM, encoding="utf-8") as f:
            src = f.read()
    except OSError:
        return None
    mutated = build_unnormalized_source(src)
    if mutated is None:
        return None
    mod = types.ModuleType("stalenum_unnormalized_under_test")
    mod.__file__ = STALENUM
    sys.path.insert(0, TOOLS)
    try:
        exec(compile(mutated, STALENUM, "exec"), mod.__dict__)
    finally:
        try:
            sys.path.remove(TOOLS)
        except ValueError:
            pass
    return mod


def historical_block_uses_join(src: str) -> bool | None:
    """`HISTORICAL_FILES` 定义块里是否用了 `os.path.join`（**跨平台源码级**不变量）。

    平台相关常量用 `os.path.join` 构造 ⇒ 在 Windows 上是反斜杠 ⇒ 与 `audit()`
    归一化后的 `rel` 永不相等 ⇒ 历史策略恒不命中。⇒ **不可**用 `os.path.join`
    构造这张表（**任何平台**都必须写成 POSIX 相对路径）。

    返回 None ⇒ 锚点找不到（⇒ 判红，不许静默放过）。
    """
    lines = src.split("\n")
    for i, ln in enumerate(lines):
        if not ln.startswith("HISTORICAL_FILES"):
            continue
        block = []
        for j in range(i, min(i + 10, len(lines))):
            block.append(lines[j])
            if ")" in lines[j]:
                break
        return any("os.path.join" in b for b in block)
    return None


def main() -> int:
    sn = load_module()
    tmp = tempfile.mkdtemp(prefix="xgui_stalenum_neg_")
    fails: list[str] = []
    total = 0
    # ⚠ **夹具用完即删**：正常路径在收尾处 rmtree；异常路径由 atexit 兜底
    #   ⇒ 跑完（含中途抛异常）临时目录都不留 ⇒ 仓库工作区**零残留**。
    atexit.register(shutil.rmtree, tmp, True)

    def check(name: str, ok: bool, detail: str):
        print("  [%s] %s：%s" % ("OK " if ok else "BAD", name, detail))
        if not ok:
            fails.append(name)

    # ① 陈旧数字（自称当前口径）⇒ 必须判红并点名该数字
    total += 1
    p = write_fixture(tmp, "stale",
                      "# 当前状态\n\n- **当前单元测试 999999 套件 / 123456 断言**\n")
    found = sn.audit([p], FAKE_VALUES, FAKE_COMMANDS, FAKE_TRUSTED)
    reds = [f for f in found if sn.is_red(f)]
    hit = any("999999" in str(f["claimed_text"]) for f in reds)
    check("陈旧数字必判红", len(reds) >= 1 and hit,
          "判红 %d 条，点名 999999=%s" % (len(reds), hit))

    # ② 与实测口径一致 ⇒ 必须不报（不能"一律判红"）
    total += 1
    p = write_fixture(tmp, "consistent",
                      "# 当前状态\n\n- **当前单元测试 1022 套件 / 63171 断言**\n")
    found = sn.audit([p], FAKE_VALUES, FAKE_COMMANDS, FAKE_TRUSTED)
    check("一致数字不报", not found, "findings %d 条（期望 0）" % len(found))

    # ③ 带日期的历史读数 ⇒ 只报告不判红
    total += 1
    p = write_fixture(tmp, "historical",
                      "# 当前状态\n\n- **当前单元测试 999999 套件**（2026-10-22 实测）\n")
    found = sn.audit([p], FAKE_VALUES, FAKE_COMMANDS, FAKE_TRUSTED)
    reds = [f for f in found if sn.is_red(f)]
    check("历史读数不判红", found and not reds,
          "报告 %d 条 / 判红 %d 条（期望 只报告不判红）" % (len(found), len(reds)))

    # ④ 个例的断言增量（"+9 断言"）⇒ 不是计数声明 ⇒ 根本不报
    total += 1
    p = write_fixture(tmp, "delta",
                      "# 当前状态\n\n- 回归：新增断言 **+9 断言**（个例增量）\n")
    found = sn.audit([p], FAKE_VALUES, FAKE_COMMANDS, FAKE_TRUSTED)
    check("个例增量不构成计数声明", not found,
          "findings %d 条（期望 0）" % len(found))

    # ⑤ CLI 端到端（能读到真实构建树时才有意义；跑不了 ⇒ 显式跳过，不算失败）
    total += 1
    build_dir = os.path.join(REPO, "build")
    if os.path.isfile(os.path.join(build_dir, "tests", "xgui_unit_tests")):
        p = write_fixture(tmp, "cli_stale",
                          "# 当前状态\n\n- **当前单元测试 999999 套件**\n")
        proc = subprocess.run([sys.executable, STALENUM, "--scan", p, "--check"],
                              cwd=REPO, capture_output=True, text=True,
                              errors="replace", timeout=900)
        out = (proc.stdout or "") + (proc.stderr or "")
        # ⚠ **构建树陈旧 ⇒ 复算降级为 SKIP(77)**（stalenum 2026-10-24 起的新鲜度闸门）：
        #   此时 CLI **判不了**这个数字（拿上一次的产物比出来的读数不可信）⇒ 按
        #   「判不了就跳过」处理（77 = 环境未就绪，不是红）⇒ **不算失败**。
        if proc.returncode == 77:
            print("  [--] CLI 端到端：构建树陈旧 ⇒ 复算已降级为 SKIP(77) ⇒ 显式跳过（不是失败）")
        else:
            ok = proc.returncode == 1 and "999999" in out
            check("CLI 端到端：陈旧数字必须退出码 1 并点名", ok,
                  "rc=%d（期望 1），输出含「999999」=%s"
                  % (proc.returncode, "999999" in out))
    else:
        print("  [--] CLI 端到端：本副本没有构建树（build/tests/xgui_unit_tests"
              " 不存在）⇒ 显式跳过（不是失败）")

    # ⑥ ABI 版本号判据（2026-10-24 rev2 由死代码修活）⇒ 三向可判 ＋ 修前是死的
    total += 1
    detail: list[str] = []
    ok_all = True
    p_stale = write_fixture(tmp, "abi_stale",
                            "# 当前状态\n\n- **当前 ABI 版本 %s**\n" % STALE_ABI_TEXT)
    p_same = write_fixture(tmp, "abi_same",
                           "# 当前状态\n\n- **当前 ABI 版本 %s**\n" % FAKE_ABI_TEXT)
    # ⚠ **台账形态**的夹具：放在 `txt/XGUI/23_审计迭代台账.md` 这个**相对路径**
    #   上 ⇒ 命中工具的 HISTORICAL_FILES 策略（台账里的计数只进"疑似"段）。
    #   办法：把模块的 REPO 临时指向夹具根 ⇒ rel_path 恰为该台账路径
    #   （**不动仓库任何文件** ⇒ 零残留）。
    p_ledger = write_fixture_at(
        os.path.join(tmp, "txt", "XGUI", "23_审计迭代台账.md"),
        "# 台账\n\n- 批次 6 冻结点的 **当前 ABI 版本 %s**\n" % STALE_ABI_TEXT)

    # ⑥-1 现行实现 ＋ 陈旧版本夹具 ⇒ 必须判红并点名（**红的那一端**）
    found = sn.audit([p_stale], FAKE_VALUES_ABI, FAKE_COMMANDS_ABI, FAKE_TRUSTED_ABI)
    reds = [f for f in found if sn.is_red(f)]
    hit = any(str(f["claimed_text"]) == STALE_ABI_TEXT for f in reds)
    ok_red = len(reds) == 1 and hit
    ok_all = ok_all and ok_red
    detail.append("现行实现 ＋ 陈旧版本夹具 ⇒ 判红 %d 条（期望 1），点名 %s=%s%s"
                  % (len(reds), STALE_ABI_TEXT, hit,
                     ("，原文：%s" % reds[0]["matched"]) if reds else ""))

    # ⑥-2 **修前等价实现** ＋ **同一夹具** ⇒ 必须 0 条命中（**绿的那一端**）
    #    ⇒ 绿→红的差分才是真判别力（否则"一直绿"也可能是"判据根本不会咬"）。
    pre = load_prefix_module()
    if pre is None:
        ok_all = False
        detail.append("修前等价实现：**构造失败**（源码形态变了）⇒ 绿→红差分不可证")
    else:
        pre_found = pre.audit([p_stale], FAKE_VALUES_ABI, FAKE_COMMANDS_ABI,
                               FAKE_TRUSTED_ABI)
        ok_pre = not pre_found
        ok_all = ok_all and ok_pre
        detail.append("修前等价实现 ＋ 同一夹具 ⇒ 命中 %d 条（期望 0：该判据修前是死的）"
                      % len(pre_found))

    # ⑥-3 现行实现 ＋ 一致版本夹具 ⇒ 必须 0 条（防"一律判红"）
    same_found = sn.audit([p_same], FAKE_VALUES_ABI, FAKE_COMMANDS_ABI,
                           FAKE_TRUSTED_ABI)
    ok_same = not same_found
    ok_all = ok_all and ok_same
    detail.append("现行实现 ＋ 一致版本夹具 ⇒ 命中 %d 条（期望 0）" % len(same_found))

    # ⑥-4 现行实现 ＋ 台账形态的历史版本号 ⇒ **不得判红**（只进"疑似"段）
    origin_repo = sn.REPO
    sn.REPO = tmp
    try:
        led_found = sn.audit([p_ledger], FAKE_VALUES_ABI, FAKE_COMMANDS_ABI,
                             FAKE_TRUSTED_ABI)
    finally:
        sn.REPO = origin_repo
    led_reds = [f for f in led_found if sn.is_red(f)]
    ok_led = (not led_reds) and bool(led_found)
    ok_all = ok_all and ok_led
    detail.append("现行实现 ＋ 台账形态历史夹具 ⇒ 判红 %d 条 / 疑似 %d 条"
                  "（期望 判红 0 且落进疑似段：%s）"
                  % (len(led_reds), len(led_found) - len(led_reds),
                     led_found[0]["verdict"] if led_found else "（无 finding）"))

    check("ABI 版本号判据三向可判（陈旧必红 / 一致不报 / 台账历史不红 ＋ 修前为死）",
          ok_all, "\n          · ".join(detail))

    # ⑦ **路径分隔符不敏感**（2026-10-24 rev3 修活的平台依赖缺陷）
    #   ⇒ 「台账/冻结计划只进疑似」这条策略**不得**因分隔符形态而失效。
    total += 1
    detail = []
    ok_all = True

    # ⑦-1 现行实现：POSIX 形态与 Windows 形态 ⇒ 判定**必须相同**，
    #      且都必须是"疑似（历史记录…）"（**不得**是"当前口径不一致"）。
    v_posix = sn.classify(LEDGER_REL_POSIX, LINE_CURRENCY, [])
    v_win = sn.classify(LEDGER_REL_WIN, LINE_CURRENCY, [])
    ok_same = (v_posix == v_win) and ("历史记录" in v_win)
    ok_all = ok_all and ok_same
    detail.append("现行实现 ⇒ POSIX 形态「%s」/ Windows 形态「%s」"
                  % (v_posix, v_win))

    # ⑦-2 阳性对照：**未归一化**的等价实现 ＋ 同一行 ⇒ 两种形态**必须不同**
    #      （绿→红差分 ⇒ 这条判据不是恒真的橡皮章）。
    un = load_unnormalized_module()
    if un is None:
        ok_all = False
        detail.append("未归一化等价实现：**构造失败**（源码形态变了）⇒ 绿→红差分不可证")
    else:
        u_posix = un.classify(LEDGER_REL_POSIX, LINE_CURRENCY, [])
        u_win = un.classify(LEDGER_REL_WIN, LINE_CURRENCY, [])
        ok_diff = u_posix != u_win
        ok_all = ok_all and ok_diff
        detail.append("未归一化等价实现 ⇒ POSIX「%s」/ Windows「%s」"
                      "（期望 两者不同 ⇒ 差分可证）" % (u_posix, u_win))

    # ⑦-3 **跨平台源码级**不变量：`HISTORICAL_FILES` 不得用 `os.path.join`
    #      构造（平台相关常量 ⇒ Windows 上是反斜杠 ⇒ 与归一化的 `rel` 永不相等）。
    try:
        with open(STALENUM, encoding="utf-8") as f:
            src_all = f.read()
    except OSError:
        src_all = ""
    uses_join = historical_block_uses_join(src_all)
    ok_const = (uses_join is False) and all(
        "\\" not in p for p in getattr(sn, "HISTORICAL_FILES", ()))
    ok_all = ok_all and ok_const
    detail.append("常量形态 ⇒ 用 os.path.join 构造=%s（期望 False），"
                  "条目含反斜杠=%s（期望 False）"
                  % (uses_join,
                     any("\\" in p for p in getattr(sn, "HISTORICAL_FILES", ()))))

    check("历史策略对路径分隔符不敏感（两种形态同判定 ＋ 未归一化时差分可证）",
          ok_all, "\n          · ".join(detail))

    # ⚠ **自清理**：夹具用完即删（atexit 只是异常路径的兜底）。
    shutil.rmtree(tmp, ignore_errors=True)
    print("\n[stalenum_neg] 负例套件：%d 条，失败 %d 条" % (total, len(fails)))
    print("[stalenum_neg] 夹具已清理：%s 仍存在=%s" % (tmp, os.path.exists(tmp)))
    if fails:
        print("[stalenum_neg] FAIL：%s" % ", ".join(fails))
        return 1
    print("[stalenum_neg] PASS：判别力完好"
          "（陈旧必红 / 一致不报 / 历史不红 / 增量不报 / CLI 端到端 / ABI 版本号三向"
          " / 分隔符不敏感）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
