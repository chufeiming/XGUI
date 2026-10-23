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
#  用法：
#     python3 tools/gates.py                     # 用默认构建目录
#     python3 tools/gates.py --build-dir DIR     # 指定构建目录（示例快照门禁用）
# =============================================================================
"""XGUI 门禁总入口。"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(REPO, "tools")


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
                              os.path.join(REPO, "build", "w3"))


# (门号, 脚本, 说明)
GATES = [
    ("G3", "lint.py", "静态检查（命名/行宽/裸分配/异常/递归/盒式头/Doxygen/公共头C纯净性/位打包）"),
    ("G4", "depscan.py", "依赖只向下"),
    ("G4", "plancheck.py", "结构（盒式头字段与形状/include 守卫/目录扇出）"),
    ("G5", "abi.py", "ABI 快照冻结（--check）"),
    ("G-幽灵", "ghostapi.py", "公共头有声明、src 无实现"),
    ("G-死选项", "deadopts.py", "选项字段写了从不读"),
    ("G-a11y", "a11y_gate.py", "无障碍角色映射与树接口"),
    ("G6", "benchgate.py", "性能基线比对（同会话 A/B 紧邻配对 12 轮；中位比值 < 0.85 且过半轮次超阈才判红；未测成返回 77=SKIPPED，不是绿）"),
    ("G-快照", "golden.py", "黄金快照逐像素比对（容差分档；基线缺失如实报 SKIPPED）"),
    ("G-接口", "ifacecheck.py", "设计文档标识符可解析 + 同名不同值冲突"),
    ("G-导数", "exportcount.py", "设计篇声明的导出函数数 vs 公共头实际导出数"),
    ("G-签名", "sigcheck.py", "头声明签名 vs 实现定义签名逐项对账（参数个数/类型/返回值）"),
    ("G-表格序号", "errcodecheck.py", "设计篇错误码表的段内序号 vs Status.h 实际宏值"),
    ("G-码登记", "coderegcheck.py", "公共头错误码 ⇄ 实现侧登记表双向对账（每码必有登记文本+严重级）"),
    ("G-重复定义", "dupcheck.py", "公共头内同名符号被定义两次（ABI 用集合比较，对它不可见）"),
    ("G-跨层同名", "crosscheck.py", "不同层公共头同名同形标识符（同时 include 即硬编译错误）"),
    ("G-真实实现", "implcheck.py", "真实实现 vs 骨架桩：每层真实实现覆盖率 + 仍是桩的导出清单"),
    ("G-文档", "doc/indexcheck.py", "设计篇索引一致 + 章节号连续 + 子章节号与父章节号一致"),
    ("G-分区", "partcheck.py", "句柄分区号唯一性（代码 ↔ 11 篇 §6.4 权威分配表双向对账）"),
    ("G-覆盖", "coverage.py", "覆盖矩阵统计与 14 篇 §11 统计段一致（数字由工具生成，不得手工填写）"),
    ("G-构建覆盖", "buildcover.py", "构建覆盖面：仓库里有、但任何构建目标都不编译的源文件（差集非空即红并逐个点名；读不到构建树报 77=SKIPPED，不是绿；豁免清单 tools/buildcover_exempt.txt）"),
    # ↓ 以下三项此前**只在 ctest 里**（编排缺口 ⇒ 本地覆盖面 < CI 覆盖面）
    ("G-示例快照", "examplesnap_gate.py", "示例层像素黄金快照（逐像素哈希 + 尺寸 + 关键区域统计；需要构建目录里的产出器，缺则 77=SKIPPED，不是绿）"),
    ("G7", "asan_gate.py", "消毒器旗串落位核验（断言 ASan 旗真落到**每一条**编译/链接命令；探针只配置不编译；跑不了报 77=SKIPPED，不是绿）"),
    ("G-未定义行为", "ubsan_gate.py", "UBSan 转硬 + 旗串落位 + 运行层扫描；跑不了报 77=SKIPPED，不是绿"),
    ("G-线程", "tsan_gate.py", "TSan 旗串落位 + 判别力自检（故意数据竞争必须被抓住且退出码非 0）+ 运行层扫描；跑不了报 77=SKIPPED，不是绿"),
    ("G-自检", "selftest.py", "门禁自检（负例验证：每个门禁都必须**能判红**；故意制造红灯，自身不调用本编排 ⇒ 不递归）"),
]


def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI 静态门禁总入口")
    ap.add_argument("--build-dir", default=None,
                    help="构建目录（示例快照门禁用；默认与 examplesnap_gate.py 一致）")
    args = ap.parse_args()
    build_dir = os.path.abspath(args.build_dir or _default_build_dir())

    failed = []
    skipped = []
    print("=" * 68)
    print("XGUI 静态门禁")
    print("=" * 68)
    print(f"编排条目：{len(GATES)} 项（口径与 ctest 门禁类条目逐条一致）")
    for code, script, desc in GATES:
        print(f"  · [{code}] {script} —— {desc}")
    print(f"构建目录：{build_dir}")
    for code, script, desc in GATES:
        path = os.path.join(TOOLS, script)
        gate_args = [sys.executable, path]
        if script == "abi.py":
            gate_args.append("--check")
        elif script == "benchgate.py":
            gate_args.append("--check")
        elif script == "golden.py":
            gate_args.append("--check")
        elif script == "coverage.py":
            gate_args.append("--check")
        elif script == "examplesnap_gate.py":
            # ⚠ 必须显式传 --check（三模式互斥）与 --build-dir（产出器在构建树里）；
            #   ⚠ **不得**改成"缺构建目录 = 硬失败"——examplesnap_gate.py 的约定是
            #   **缺构建目录 ⇒ 77 = SKIPPED**（如实登记，不得视为通过）。
            gate_args += ["--check", "--build-dir", build_dir]
        print(f"\n>>> [{code}] {script} — {desc}")
        try:
            proc = subprocess.run(gate_args, cwd=REPO, capture_output=True, text=True)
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
            skipped.append((code, script))
            print("    => SKIPPED（门禁跑不了；已如实登记，不得视为通过）")
        elif proc.returncode != 0:
            if err:
                for ln in err.splitlines():
                    print(f"    {ln}", file=sys.stderr)
            failed.append((code, script))
            print(f"    => RED")
        else:
            if "SKIPPED" in out or "SKIPPED" in err:
                skipped.append((code, script))
                print("    => SKIPPED（已如实登记，不得视为通过）")
            else:
                print("    => GREEN")

    print("\n" + "=" * 68)
    if failed:
        print(f"门禁结果：{len(failed)} 项判红 —— "
              + ", ".join(f"[{c}] {s}" for c, s in failed))
        print("=" * 68)
        return 1
    if skipped:
        print(f"门禁结果：全绿，但 {len(skipped)} 项 SKIPPED —— "
              + ", ".join(f"[{c}] {s}" for c, s in skipped))
        print("⚠ SKIPPED 项是**已登记的门禁空洞**，不得当作通过。")
    else:
        print("门禁结果：全绿")
    print("=" * 68)
    return 0


if __name__ == "__main__":
    sys.exit(main())
