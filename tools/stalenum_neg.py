#!/usr/bin/env python3
# =============================================================================
#  XGUI — stalenum（文档数字陈旧度审计）的判别力自检
#
#  核心命题：**尺子必须能咬**。一个从不报红的数字审计器等于没有审计器 ——
#  它只会给人"文档没问题"的错觉（而本仓的历史教训恰恰是：过期数字**从不
#  有人喊疼**）。
#
#  ⇒ 本脚本用**构造的文档片段**（不依赖仓库真实内容）钉死 stalenum 的判定
#    语义，四条都必须成立：
#      ① 陈旧数字（与任何实测口径都不符）⇒ **必须判红并点名该数字**；
#      ② 数字与实测口径一致 ⇒ **必须不报**（不能"一律判红"）；
#      ③ 带日期的历史读数 ⇒ **只报告不判红**（历史读数不是缺陷）；
#      ④ 个例的断言增量（"+9 断言"）⇒ **根本不构成计数声明**（不得报）。
#
#  ⚠ **夹具自带合成实测值**（不读构建树）⇒ 本脚本在**没有构建树的仓库副本**
#    里也能跑（门禁自检的副本就没有 build/）⇒ 自检不会因为"跑不了"而失效。
#  ⚠ 另加一层 **CLI 端到端**检查（能读到真实构建树时才有意义）：跑真实的
#    `tools/stalenum.py --scan ... --check` ⇒ 必须退出码 1 并点名该数字。
#
#  用法：python3 tools/stalenum_neg.py     # 退出码 0 = 判别力完好
#
#  ── 盒式头 ────────────────────────────────────────────────────────────────
#  文件:   stalenum_neg.py
#  模块:   tools（门禁与度量） / stalenum-neg（文档数字审计的判别力自检）
#  职责:   负例验证 —— 证明 `tools/stalenum.py` **能判红**（陈旧必红 / 一致不报 /
#          历史不红 / 个例增量不构成计数声明 ＋ CLI 端到端）
#  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
#  说明:
#      **尺子必须能咬**：一个从不报红的数字审计器只会给人"文档没问题"的错觉，
#      而本仓的历史教训恰恰是"过期数字**从没有人喊疼**" ⇒ 判别力必须被证明。
#
#      **夹具自带合成实测值**（不读构建树）⇒ 本脚本在**没有构建树的仓库副本**
#      里也能跑 ⇒ 门禁自检的副本（copytree 忽略 build/）不会因为"跑不了"而
#      把自检变成"永远绿"。
#  依赖:   标准库；构造夹具（临时目录）；只读被测脚本
#  导出:   main（命令行入口，退出码 0 = 判别力完好）
#  不变量: 夹具必须与仓库真实文档无关；不得修改仓库任何文件
#  线程:   单线程
#  变更:
#      2026-10-23  rev1  初版（组员·门禁与度量组）
# =============================================================================
"""stalenum 的判别力自检（构造夹具，不依赖仓库真实文档）。"""

from __future__ import annotations

import importlib.util
import os
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(REPO, "tools")
STALENUM = os.path.join(TOOLS, "stalenum.py")

#: 合成实测值（夹具专用；**不读**构建树 ⇒ 副本里也能跑）。
FAKE_SUITES = [("行为组(合成)", 1022)]
FAKE_ASSERTIONS = [("行为组(合成)", 63171)]
FAKE_VALUES = {"suites": FAKE_SUITES, "assertions": FAKE_ASSERTIONS}
FAKE_COMMANDS = {"suites": "（合成夹具）", "assertions": "（合成夹具）"}
FAKE_TRUSTED = {"suites": True, "assertions": True}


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


def write_fixture(tmp: str, name: str, body: str) -> str:
    path = os.path.join(tmp, "%s.md" % name)
    with open(path, "w", encoding="utf-8") as f:
        f.write(body)
    return path


def main() -> int:
    sn = load_module()
    tmp = tempfile.mkdtemp(prefix="xgui_stalenum_neg_")
    fails: list[str] = []

    def check(name: str, ok: bool, detail: str):
        print("  [%s] %s：%s" % ("OK " if ok else "BAD", name, detail))
        if not ok:
            fails.append(name)

    # ① 陈旧数字（自称当前口径）⇒ 必须判红并点名该数字
    p = write_fixture(tmp, "stale",
                      "# 当前状态\n\n- **当前单元测试 999999 套件 / 123456 断言**\n")
    found = sn.audit([p], FAKE_VALUES, FAKE_COMMANDS, FAKE_TRUSTED)
    reds = [f for f in found if sn.is_red(f)]
    hit = any("999999" in str(f["claimed_text"]) for f in reds)
    check("陈旧数字必判红", len(reds) >= 1 and hit,
          "判红 %d 条，点名 999999=%s" % (len(reds), hit))

    # ② 与实测口径一致 ⇒ 必须不报（不能"一律判红"）
    p = write_fixture(tmp, "consistent",
                      "# 当前状态\n\n- **当前单元测试 1022 套件 / 63171 断言**\n")
    found = sn.audit([p], FAKE_VALUES, FAKE_COMMANDS, FAKE_TRUSTED)
    check("一致数字不报", not found, "findings %d 条（期望 0）" % len(found))

    # ③ 带日期的历史读数 ⇒ 只报告不判红
    p = write_fixture(tmp, "historical",
                      "# 当前状态\n\n- **当前单元测试 999999 套件**（2026-10-22 实测）\n")
    found = sn.audit([p], FAKE_VALUES, FAKE_COMMANDS, FAKE_TRUSTED)
    reds = [f for f in found if sn.is_red(f)]
    check("历史读数不判红", found and not reds,
          "报告 %d 条 / 判红 %d 条（期望 只报告不判红）" % (len(found), len(reds)))

    # ④ 个例的断言增量（"+9 断言"）⇒ 不是计数声明 ⇒ 根本不报
    p = write_fixture(tmp, "delta",
                      "# 当前状态\n\n- 回归：新增断言 **+9 断言**（个例增量）\n")
    found = sn.audit([p], FAKE_VALUES, FAKE_COMMANDS, FAKE_TRUSTED)
    check("个例增量不构成计数声明", not found,
          "findings %d 条（期望 0）" % len(found))

    # ⑤ CLI 端到端（能读到真实构建树时才有意义；跑不了 ⇒ 显式跳过，不算失败）
    build_dir = os.path.join(REPO, "build")
    if os.path.isfile(os.path.join(build_dir, "tests", "xgui_unit_tests")):
        p = write_fixture(tmp, "cli_stale",
                          "# 当前状态\n\n- **当前单元测试 999999 套件**\n")
        proc = subprocess.run([sys.executable, STALENUM, "--scan", p, "--check"],
                              cwd=REPO, capture_output=True, text=True,
                              errors="replace", timeout=900)
        out = (proc.stdout or "") + (proc.stderr or "")
        ok = proc.returncode == 1 and "999999" in out
        check("CLI 端到端：陈旧数字必须退出码 1 并点名", ok,
              "rc=%d（期望 1），输出含「999999」=%s"
              % (proc.returncode, "999999" in out))
    else:
        print("  [--] CLI 端到端：本副本没有构建树（build/tests/xgui_unit_tests"
              " 不存在）⇒ 显式跳过（不是失败）")

    print("\n[stalenum_neg] 负例套件：5 条，失败 %d 条" % len(fails))
    if fails:
        print("[stalenum_neg] FAIL：%s" % ", ".join(fails))
        return 1
    print("[stalenum_neg] PASS：判别力完好"
          "（陈旧必红 / 一致不报 / 历史不红 / 增量不报 / CLI 端到端）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
