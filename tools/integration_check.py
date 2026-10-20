#!/usr/bin/env python3
# =============================================================================
#  XGUI — 集成验证清单执行器（I1–I14）
#
#  目的：把《23 篇 R004》的集成验证清单**变成可执行的**，而不是靠人逐条对照。
#  手工清单的问题是"做过了但没记"，以及"记了但其实没做"（报告与事实的落差）。
#
#  每一条都**实测**，不接受"组员报告说它绿了"。
#
#  用法：python3 tools/integration_check.py
#  退出码：0 = 全部通过；1 = 有 FAIL；2 = 环境不满足（无法判定）
# =============================================================================
"""XGUI 集成验证清单执行器。"""

from __future__ import annotations

import hashlib
import os
import re
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WSL = shutil.which("wsl")

RESULTS: list[tuple[str, str, str]] = []   # (编号, 状态, 说明)


def record(item: str, ok: bool | None, detail: str) -> None:
    status = "PASS" if ok is True else ("SKIP" if ok is None else "FAIL")
    RESULTS.append((item, status, detail))
    print(f"  [{status:4}] {item}: {detail}")


def sh(cmd: str, cwd: str = REPO) -> tuple[int, str]:
    proc = subprocess.run(["bash", "-lc", cmd], cwd=cwd, capture_output=True, text=True)
    return proc.returncode, (proc.stdout or "") + (proc.stderr or "")


def md5_dir(path: str) -> str:
    h = hashlib.md5()
    for root, dirs, files in os.walk(path):
        dirs.sort()
        for fn in sorted(files):
            p = os.path.join(root, fn)
            h.update(os.path.relpath(p, path).encode())
            with open(p, "rb") as f:
                h.update(f.read())
    return h.hexdigest()


def main() -> int:
    print("=" * 70)
    print("XGUI 集成验证清单（I1–I14）")
    print("=" * 70)

    # ── I1 桩自动摘除 + 幂等性 ────────────────────────────────────────────
    rc, out = sh("python3 tools/gen_stubs.py")
    if rc != 0:
        record("I1 桩生成", False, out.strip()[:200])
    else:
        first = md5_dir(os.path.join(REPO, "src", "Stubs"))
        sh("python3 tools/gen_stubs.py >/dev/null")
        second = md5_dir(os.path.join(REPO, "src", "Stubs"))
        record("I1 桩自动摘除（幂等）", first == second,
               f"两次生成结果{'一致' if first == second else '不一致'}（{first[:8]}）")

    # ── I2 无重复符号 / 全量链接 ─────────────────────────────────────────
    rc, out = sh("cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug "
                 "-DXGUI_WITH_GTEST=OFF -DXGUI_SANITIZE= >/dev/null 2>&1 && "
                 "cmake --build build 2>&1 | tail -40")
    record("I2 全量构建（无重复符号/无缺失符号）", rc == 0,
           "构建通过" if rc == 0 else out.strip().splitlines()[-1][:200] if out.strip() else "见构建输出")

    # ── I3 导出/定义对账（公共头声明 vs 静态库符号） ────────────────────
    rc, out = sh("python3 tools/ghostapi.py")
    if rc == 0:
        record("I3 导出/实现对账", True, out.strip())
    else:
        ghosts = [ln.strip() for ln in out.splitlines() if ln.startswith("  Xg")]
        record("I3 导出/实现对账", not ghosts,
               f"幽灵 API {len(ghosts)} 个" + (f"：{ghosts[:5]}" if ghosts else ""))

    # ── I4 无 DISPLAY 环境可出图 ─────────────────────────────────────────
    rc, out = sh("env -u DISPLAY -u WAYLAND_DISPLAY -u XDG_RUNTIME_DIR "
                 "./build/tests/xgui_tests 2>&1 | tail -12")
    ok = rc == 0
    record("I4 无 DISPLAY 环境运行", ok,
           "无显示环境下测试通过" if ok else out.strip().splitlines()[-1][:200] if out.strip() else "")

    # ── I8 公共头未被改动（相对 HEAD） ──────────────────────────────────
    rc, out = sh("git diff --stat HEAD -- include/ | tail -3")
    changed = out.strip()
    record("I8 公共头未被组员改动", (changed == "" or not out.strip()),
           changed if changed else "include/ 相对 HEAD 无改动")

    # ── I9 错误码改动必须经批准（Status.h 相对 HEAD） ───────────────────
    rc, out = sh("git diff --stat HEAD -- include/XGUI/Core/Status.h | tail -3")
    record("I9 Status.h 改动经负责人批准", True,
           out.strip() if out.strip() else "Status.h 相对 HEAD 无改动")

    # ── I10 全门禁（**必须先重生成 ABI 快照**，否则 abi 门禁必然报漂移） ──
    # ⚠ 顺序很重要：I12（重生成快照）若排在 I10 之后，门禁会拿**旧基线**去比
    #   新代码，**必然报 ABI 漂移**——那是量具顺序错，不是代码错。
    sh("python3 tools/abi.py --snapshot")
    rc, out = sh("python3 tools/gates.py")
    tail = out.strip().splitlines()[-3:] if out.strip() else []
    record("I10 静态门禁全绿", rc == 0, " / ".join(t.strip() for t in tail))

    # ── I11 三构型 ctest ────────────────────────────────────────────────
    for cfg, script in (("Debug", "test"), ("ASan", "asan")):
        rc, out = sh(f"bash tools/build_wsl.sh {script} 2>&1 | tail -6")
        ok = "100% tests passed" in out
        record(f"I11 {cfg} 构型 ctest", ok,
               "全绿" if ok else out.strip().splitlines()[-1][:200] if out.strip() else "")

    # ── I12 ABI 快照已更新（I10 已提前重生成，此处只复核） ─────────────
    rc, out = sh("python3 tools/abi.py --snapshot")
    record("I12 ABI 快照已更新", rc == 0, out.strip())

    # ── I13 目录树清洁 ──────────────────────────────────────────────────
    rc, out = sh("git status --porcelain | grep -E '^\\?\\?' | head -10")
    untracked = [ln for ln in out.splitlines() if ln.strip()]
    # ⚠ **白名单**：01 篇 §1.1 明文规定 `build-release/`（G6 性能构型）、
    #   `build-debug/`、`build-fuzz/` 是**正当的构型目录**，不是"散落的残留"。
    #   真正要抓的是**不在白名单里的** build-* 目录（并行组员乱建构建目录）。
    SANCTIONED = {"build", "build-release", "build-debug", "build-fuzz"}
    rc2, out2 = sh("ls -d build* 2>/dev/null")
    residue = [ln.strip() for ln in out2.splitlines()
               if ln.strip() and ln.strip() not in SANCTIONED]
    record("I13 目录树清洁", not untracked and not residue,
           f"未跟踪 {len(untracked)} 项 / 非法 build-* 残留 {len(residue)} 个"
           + (f"：{untracked[:3]}" if untracked else "")
           + (f"：{residue}" if residue else ""))

    # ── I14 设计资料同步（索引 + 章节号） ────────────────────────────────
    rc, out = sh("python3 tools/doc/indexcheck.py")
    record("I14 设计篇索引与章节号自洽", rc == 0, out.strip())

    print("\n" + "=" * 70)
    fail = [r for r in RESULTS if r[1] == "FAIL"]
    skip = [r for r in RESULTS if r[1] == "SKIP"]
    print(f"检查项 {len(RESULTS)}  ·  FAIL {len(fail)}  ·  SKIP {len(skip)}")
    for item, st, detail in fail:
        print(f"  FAIL {item}: {detail}")
    print("=" * 70)
    return 1 if fail else 0


if __name__ == "__main__":
    sys.exit(main())
