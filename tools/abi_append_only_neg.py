#!/usr/bin/env python3
# =============================================================================
#  XGUI — abi「纯追加」判据的判别力自检（构造夹具）
#
#  核心命题：**尺子必须能咬**。`tools/abi.py --check-append-only` 是
#  「**历史快照 ⇒ 当前公共面**」的纯追加判据的执行者；它一旦失能，
#  "公共面冻结"的保障能力就只剩幻觉（删掉一个既有枚举条目再重拍快照，
#  `--check` 照样 rc=0 —— 这正是 23 篇台账登记的缺口形态）。
#
#  ⇒ 本脚本用**构造的夹具**（不依赖仓库真实公共头的具体内容）钉死判据语义：
#    ① **删除**既有条目 ⇒ 必须判红**并点名**；
#    ② **改写**既有条目的值（枚举值 / 结构体字段类型 / 函数签名）⇒ 必须判红
#       **并点名**（这是"比删一行更隐蔽"的那一档）；
#    ③ ★ **行数相减不算证据**：删 1 条 + 加 24 条 ⇒ 总条数净增 ⇒ **仍必须判红**
#       ⇒ 同时断言"只看条数的朴素判据"在同一夹具上**会说绿** ⇒ 证明真判据
#       咬的是**逐条集合差**而不是条数（**自证会咬**）；
#    ④ **纯追加**（只加不改）⇒ 必须判绿（不误报）；
#    ⑤ 三态退出码：基线**缺失** ⇒ **77（判不了）**，不是绿、不是红；
#       指纹旁证**缺失** ⇒ 77；指纹**不符**（历史基线被删一行）⇒ **判红**。
#    ⑥ **端到端**：真跑一次 `python3 tools/abi.py --check-append-only`（**CLI
#       形态**＝ctest 条目实际调用的形态）⇒ 退出码与点名必须与单元级一致。
#
#  ⚠ **不依赖 git 历史**：门禁自检跑在**没有 .git 的副本**里 ⇒ 依赖 git 会让
#    阳性对照在副本里退化成"永远跳过" ⇒ 对照失效。
#  ⚠ **夹具建在系统临时目录、用完即删** ⇒ 跑完仓库工作区**零残留**。
#
#  用法：python3 tools/abi_append_only_neg.py     # 退出码 0 = 判别力完好
#
#  ── 盒式头 ────────────────────────────────────────────────────────────────
#  文件:   abi_append_only_neg.py
#  模块:   tools（门禁与度量） / abi-append-only-neg（纯追加判据的判别力自检）
#  职责:   负例验证 —— 证明 `tools/abi.py --check-append-only` 的纯追加判据
#          **能判红**（删除必红 ＋ 改写必红 ＋ 行数相减不算证据 ＋ 三态退出码）
#  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
#  说明:
#      **尺子必须能咬**：一个从不报红的纯追加判据等于没有判据 —— 它只会给人
#      "既有 ABI 没被破坏"的错觉（而本仓的历史教训恰恰是：静默缺口的表现恰恰
#      是全绿）。
#
#      **"行数相减不算证据"是本脚本的核心钉子**：删 1 条旧条目再加 24 条新条目，
#      总条数照样净增 ⇒ 任何按**条数**判定的实现都会说"绿" ⇒ 只有逐条集合差
#      （键 ＋ 载荷）才能咬住 ⇒ 脚本同时断言"朴素判据说绿、真判据说红"。
#
#  依赖:   标准库；构造夹具（系统临时目录）；只读被测脚本与仓库公共头
#  导出:   main（命令行入口，退出码 0 = 判别力完好）
#  不变量: 夹具与仓库真实公共头无关；不得修改仓库任何文件；夹具用完即删
#  线程:   单线程
#  变更:
#      2026-10-25  rev1  初版（组员 W-GATE·量具线）：删除必红 ＋ 改写必红（枚举值 /
#                   结构体字段类型 / 函数签名）＋ 行数相减不算证据 ＋ 三态退出码
#                   ＋ CLI 端到端
# =============================================================================
"""abi 纯追加判据的判别力自检（构造夹具，不依赖仓库真实公共头的具体内容）。"""

from __future__ import annotations

import atexit
import hashlib
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(REPO, "tools")
ABI = os.path.join(TOOLS, "abi.py")


# ── 合成夹具（**与仓库真实公共头无关**）────────────────────────────────────
#
# ⚠ 四种记录各一条 ⇒ 四种"键/载荷"形态各钉一次：
#   ENUM（载荷＝枚举值）· STRUCT（载荷＝规范化字段类型）· FUNC（载荷＝形参表）。
BASE_RECORDS = [
    "XGUI/Core/Status.h\tENUM\tXgStatus\tXG_OK\t0",
    "XGUI/Core/Status.h\tENUM\tXgStatus\tXG_BAD_PARAM\t1",
    "XGUI/App/Application.h\tSTRUCT\tXgAppConfig\targc\tint32_t",
    "XGUI/App/Application.h\tFUNC\tXgApplication_AskConfig\t"
    "XgApplication app, XgAppConfig* out",
]


def _swap_value(record: str, new_value: str) -> str:
    """把一条记录的**载荷**换掉（键不变）⇒ 造出"改写"形态。"""
    parts = record.split("\t")
    return "\t".join(parts[:-1] + [new_value])


def _added_records(count: int, tag: str) -> list[str]:
    """造 `count` 条**全新**记录（键与基线不重叠）。"""
    return ["XGUI/Selftest/New.h\tFUNC\tXgSelftest_New%s\tint32_t v" % (tag + str(i))
            for i in range(count)]


# ── 被测模块的载入 ────────────────────────────────────────────────────────
def load_module():
    spec = importlib.util.spec_from_file_location("abi_under_test", ABI)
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


# ── 主流程 ────────────────────────────────────────────────────────────────
def main() -> int:
    mod = load_module()
    tmp = tempfile.mkdtemp(prefix="xgui_abi_append_neg_")
    fails: list[str] = []
    total = 0
    # ⚠ **夹具用完即删**：正常路径在收尾处 rmtree；异常路径由 atexit 兜底
    #   ⇒ 跑完（含中途抛异常）临时目录都不留 ⇒ 仓库工作区**零残留**。
    atexit.register(shutil.rmtree, tmp, True)

    def check(name: str, ok: bool, detail: str):
        print("  [%s] %s：%s" % ("OK " if ok else "BAD", name, detail))
        if not ok:
            fails.append(name)

    def judge(cur: list[str]) -> dict:
        """用**被测实现**判一次（返回 removed / rewritten / added）。"""
        return mod.compare_append_only(list(BASE_RECORDS), list(cur))

    print("  夹具：%d 条合成记录（临时目录，用完即删）" % len(BASE_RECORDS))

    # ① 删除既有枚举条目 ⇒ 必须判红**并点名**
    total += 1
    cur = [r for r in BASE_RECORDS if "\tXG_OK\t" not in r]
    d = judge(cur)
    named = any("XG_OK" in line for _key, line in d["removed"])
    check("删除既有枚举条目 ⇒ 判红并点名",
          len(d["removed"]) == 1 and len(d["rewritten"]) == 0 and named,
          "removed=%d rewritten=%d 点名到 XG_OK=%s"
          % (len(d["removed"]), len(d["rewritten"]), named))

    # ② 改写既有枚举的**值** ⇒ 必须判红（**不是**"删除"）
    total += 1
    cur = [_swap_value(BASE_RECORDS[1], "7") if r == BASE_RECORDS[1] else r
           for r in BASE_RECORDS]
    d = judge(cur)
    check("改写既有枚举值 ⇒ 判红（改写，不是删除）",
          len(d["removed"]) == 0 and len(d["rewritten"]) == 1,
          "removed=%d rewritten=%d（期望 0 / 1）"
          % (len(d["removed"]), len(d["rewritten"])))

    # ③ 改写既有**结构体字段类型** ⇒ 必须判红
    total += 1
    cur = [_swap_value(BASE_RECORDS[2], "int64_t") if r == BASE_RECORDS[2] else r
           for r in BASE_RECORDS]
    d = judge(cur)
    check("改写既有结构体字段类型 ⇒ 判红",
          len(d["removed"]) == 0 and len(d["rewritten"]) == 1,
          "removed=%d rewritten=%d（期望 0 / 1）"
          % (len(d["removed"]), len(d["rewritten"])))

    # ④ 改写既有**函数签名** ⇒ 必须判红
    total += 1
    cur = [_swap_value(BASE_RECORDS[3], "XgApplication app") if r == BASE_RECORDS[3] else r
           for r in BASE_RECORDS]
    d = judge(cur)
    check("改写既有函数签名 ⇒ 判红",
          len(d["removed"]) == 0 and len(d["rewritten"]) == 1,
          "removed=%d rewritten=%d（期望 0 / 1）"
          % (len(d["removed"]), len(d["rewritten"])))

    # ⑤ ★ **行数相减不算证据**：删 1 条 + 加 24 条 ⇒ 总条数净增 ⇒ 仍必须判红
    total += 1
    cur = [r for r in BASE_RECORDS if "\tXG_OK\t" not in r] + _added_records(24, "A")
    d = judge(cur)
    naive_green = len(cur) >= len(BASE_RECORDS)     # 朴素判据：只看条数
    check("★ 行数相减不算证据（删 1 加 24 ⇒ 仍判红）",
          len(d["removed"]) == 1 and len(d["rewritten"]) == 0 and naive_green,
          "removed=%d rewritten=%d；总条数 %d→%d（净增）⇒ 朴素判据会说绿=%s，"
          "真判据仍判红=%s"
          % (len(d["removed"]), len(d["rewritten"]), len(BASE_RECORDS), len(cur),
             naive_green, len(d["removed"]) == 1))

    # ⑥ **纯追加**（只加不改）⇒ 必须判绿（不误报）
    total += 1
    cur = list(BASE_RECORDS) + _added_records(3, "B")
    d = judge(cur)
    check("纯追加（只加不改）⇒ 不误报",
          not d["removed"] and not d["rewritten"] and len(d["added"]) == 3,
          "removed=%d rewritten=%d added=%d（期望 0 / 0 / 3）"
          % (len(d["removed"]), len(d["rewritten"]), len(d["added"])))

    # ⑦ **基线缺失** ⇒ 退 77（判不了），不是绿、不是红
    total += 1
    rc = mod.check_append_only(os.path.join(tmp, "no_such_baseline.txt"))
    check("基线缺失 ⇒ 退 77（判不了 ≠ 通过）", rc == 77, "rc=%d（期望 77）" % rc)

    # ⑧ **指纹旁证缺失** ⇒ 退 77（判不了）
    total += 1
    base_path = os.path.join(tmp, "XGUI_0.0.0-abi.txt")
    with open(base_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(BASE_RECORDS) + "\n")
    rc = mod.check_append_only(base_path)
    check("指纹旁证缺失 ⇒ 退 77（判不了 ≠ 通过）", rc == 77, "rc=%d（期望 77）" % rc)

    # ⑨ ★ **历史基线被删一行** ⇒ 指纹不符 ⇒ 判红（并点名）
    total += 1
    with open(base_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(BASE_RECORDS) + "\n")
    digest = hashlib.sha256(open(base_path, "rb").read()).hexdigest()
    with open(base_path + ".sha256", "w", encoding="utf-8", newline="\n") as f:
        f.write("%s  %s\n" % (digest, os.path.basename(base_path)))
    with open(base_path, "a", encoding="utf-8", newline="\n") as f:
        f.write("XGUI/Selftest/Tampered.h\tFUNC\tXgSelftest_Tampered\tint32_t v\n")
    rc = mod.check_append_only(base_path)
    check("★ 历史基线被删一行 ⇒ 指纹不符 ⇒ 判红", rc == 1, "rc=%d（期望 1）" % rc)

    # ⑩ ★ **端到端（CLI 形态＝ctest 条目实际调用的形态）**：
    #     历史基线里**多出一条**当前公共面已经没有的导出 ⇒ 纯追加被破坏
    #     ⇒ 必须判红**并点名**（这正是"删了一个既有导出"的等价形态：
    #     本脚本**不得修改仓库任何文件** ⇒ 只能在基线侧造这份额外证据）。
    total += 1
    try:
        live = mod.build_snapshot()
    except Exception as exc:  # noqa: BLE001
        live = []
        check("端到端：取当前公共面", False, "实扫失败：%s" % exc)
    if live:
        old_only = "XGUI/Selftest/Old.h\tFUNC\tXgSelftest_OldExport\tint32_t v"
        hist = os.path.join(tmp, "XGUI_0.0.1-abi.txt")
        with open(hist, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(list(live) + [old_only]) + "\n")
        hd = hashlib.sha256(open(hist, "rb").read()).hexdigest()
        with open(hist + ".sha256", "w", encoding="utf-8", newline="\n") as f:
            f.write("%s  %s\n" % (hd, os.path.basename(hist)))
        proc = subprocess.run(
            [sys.executable, os.path.join(TOOLS, "abi.py"),
             "--check-append-only", "--history-baseline", hist],
            cwd=REPO, capture_output=True, text=True, errors="replace")
        out = (proc.stdout or "") + (proc.stderr or "")
        check("端到端：CLI 形态（基线多一条既有导出 ⇒ 判红并点名）",
              proc.returncode == 1 and "XgSelftest_OldExport" in out,
              "rc=%d（期望 1）点名到 XgSelftest_OldExport=%s"
              % (proc.returncode, "XgSelftest_OldExport" in out))

    # ⑩bis ★ **端到端：改写**（基线里同一导出的**签名**与当前不同 ⇒ 判红并点名）
    total += 1
    if live:
        victim = None
        for ln in live:
            parts = ln.split("\t")
            if len(parts) >= 4 and parts[1] == "FUNC":
                victim = ln
                break
        if victim is None:
            check("端到端：造改写夹具", False, "公共面里找不到 FUNC 记录（夹具造不出来）")
        else:
            parts = victim.split("\t")
            rewritten = "\t".join(parts[:-1] + [parts[-1] + ", int32_t extra"])
            hist = os.path.join(tmp, "XGUI_0.0.3-abi.txt")
            with open(hist, "w", encoding="utf-8", newline="\n") as f:
                f.write("\n".join([rewritten if ln == victim else ln
                                   for ln in live]) + "\n")
            hd = hashlib.sha256(open(hist, "rb").read()).hexdigest()
            with open(hist + ".sha256", "w", encoding="utf-8", newline="\n") as f:
                f.write("%s  %s\n" % (hd, os.path.basename(hist)))
            proc = subprocess.run(
                [sys.executable, os.path.join(TOOLS, "abi.py"),
                 "--check-append-only", "--history-baseline", hist],
                cwd=REPO, capture_output=True, text=True, errors="replace")
            out = (proc.stdout or "") + (proc.stderr or "")
            check("端到端：CLI 形态（基线里签名被改 ⇒ 判红并点名）",
                  proc.returncode == 1 and parts[2] in out,
                  "rc=%d（期望 1）点名到 %s=%s"
                  % (proc.returncode, parts[2], parts[2] in out))

    # ⑪ ★ **CLI 形态的正例**：历史基线＝当前公共面 ⇒ 必须绿（退出码 0）
    total += 1
    if live:
        hist = os.path.join(tmp, "XGUI_0.0.2-abi.txt")
        with open(hist, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(live) + "\n")
        hd = hashlib.sha256(open(hist, "rb").read()).hexdigest()
        with open(hist + ".sha256", "w", encoding="utf-8", newline="\n") as f:
            f.write("%s  %s\n" % (hd, os.path.basename(hist)))
        proc = subprocess.run(
            [sys.executable, os.path.join(TOOLS, "abi.py"),
             "--check-append-only", "--history-baseline", hist],
            cwd=REPO, capture_output=True, text=True, errors="replace")
        check("端到端：CLI 形态（历史基线＝当前 ⇒ 绿）",
              proc.returncode == 0,
              "rc=%d（期望 0）" % proc.returncode)

    print("")
    print("  条目 %d 条，失败 %d 条" % (total, len(fails)))
    if fails:
        for name in fails:
            print("    [BAD] %s" % name)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
