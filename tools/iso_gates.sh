#!/usr/bin/env bash
# =============================================================================
#  XGUI — 隔离**静态门禁**剧本（组员交付前自查用）
#
#  为什么需要它（负责人 2026-10-25）：
#    · 静态门禁**只扫源码树**（不构建）⇒ 几秒到几十秒就能跑完**全集**；
#    · 它抓的正是"新文件**没守住家规**"这一族缺陷：盒式头「说明」超 3 段（D-14）、
#      盒式头「导出」字段写了不存在的符号、跨层依赖、错误码未登记、导出数漂移、
#      ABI 漂移、骨架桩与真实现不一致……
#    · 这些缺陷**在集成窗口一次性爆出来 ⇒ 归因极难**（9 条线的文件混在一起）
#      ⇒ **让每条线在交付前自己跑一遍**才是正解。
#
#  用法:
#    tools/iso_gates.sh <agent> -- <owned-path> [<owned-path> ...]
#
#  行为:
#    ① pristine 树 = `git archive HEAD`（隔离语义与 iso_build.sh / iso_quick.sh 一致）
#    ② 叠加 owned-path（主树里删掉的文件也从 pristine 树删掉）
#    ③ 在**隔离树内**逐条跑静态门禁（CWD = 隔离树 ⇒ 只看得到"HEAD + 我的改动"）
#    ④ 打印每条门禁的 rc ＋ 汇总 `ISO_GATES_RC=`
#
#  ★ **不包含**这些（留给集成窗口由负责人统一跑，避免 9 条线同时压机器）：
#    selftest.py（1200 s 预算）· sanitizer_suite_gate.py · benchgate.py
#    golden.py · examplesnap_gate.py · asan/ubsan/tsan_gate.py
#    ⇒ 它们要么需要构建产物，要么极重。
# =============================================================================
set -uo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${REPO_ROOT}"

AGENT="${1:-}"
shift || true
if [[ "${AGENT}" == "" ]]; then
    echo "用法: tools/iso_gates.sh <agent> -- <owned-path>..." >&2
    exit 2
fi
if [[ "${1:-}" == "--" ]]; then shift; fi
OWNED=("$@")
if [[ "${#OWNED[@]}" -eq 0 ]]; then
    echo "错误：未给出 owned-path ⇒ 拒绝执行" >&2
    exit 2
fi

TREE="build/iso_${AGENT}/tree_gates"
# ⚠ **日志路径必须是绝对路径**：下面会 `cd "${TREE}"` ⇒ 相对路径会写到隔离树里去
#   ⇒ 判红时"日志文件不存在" ⇒ **组员拿不到失败现场**（本脚本第一版就踩了这个坑）。
LOG_ABS="${REPO_ROOT}/build/iso_${AGENT}/gates.log"
mkdir -p "$(dirname "${LOG_ABS}")"
rm -rf "${TREE}"
mkdir -p "${TREE}"
git archive HEAD | tar -x -C "${TREE}"
if [[ ! -f "${TREE}/CMakeLists.txt" ]]; then
    echo "错误：pristine 树导出失败" >&2
    exit 2
fi

overlay() {
    local rel="$1"
    local src="${REPO_ROOT}/${rel}"
    local dst="${TREE}/${rel}"
    if [[ -e "${src}" ]]; then
        mkdir -p "$(dirname "${dst}")"
        rm -rf "${dst}"
        cp -a "${src}" "${dst}"
    else
        rm -rf "${dst}"
    fi
}
for p in "${OWNED[@]}"; do overlay "${p}"; done

LOG="${LOG_ABS}"
: > "${LOG}"

cd "${TREE}" || exit 2

# ── 静态门禁全集（与根 CMakeLists 的 XGUI_GATE_SCRIPTS 同名单）────────────
GATES=(
  "lint.py"
  "depscan.py"
  "plancheck.py"
  "ghostapi.py"
  "deadopts.py"
  "a11y_gate.py"
  "doc/indexcheck.py"
  "sigcheck.py"
  "errcodecheck.py"
  "dupcheck.py"
  "crosscheck.py"
  "implcheck.py"
  "partcheck.py"
  "coderegcheck.py"
  "ifacecheck.py"
  "exportcount.py"
  "e0scan.py"
  "doc/docstruct.py"
  "boxexports.py"
  "coverage.py"
)
# 带参数的条目（与 ctest 注册形态一致）
GATES_ARGS=(
  "boxexports.py|--check --scope src"
  "boxaudit.py|--check"
  "abi.py|--check"
  "gen_stubs.py|--check"
)

FAILED=""
run_gate() {
    local label="$1"; shift
    local out
    out="$(python3 "$@" 2>&1)"
    local rc=$?
    printf '%s\n' "${out}" >> "${LOG}"
    if [[ ${rc} -ne 0 ]]; then
        FAILED="${FAILED} ${label}(rc=${rc})"
        echo "GATE_FAIL ${label} rc=${rc}"
    else
        echo "GATE_OK   ${label}"
    fi
}

for g in "${GATES[@]}"; do
    if [[ ! -f "tools/${g}" ]]; then
        echo "GATE_SKIP ${g} (工具不存在)"
        continue
    fi
    run_gate "${g}" "tools/${g}"
done
for spec in "${GATES_ARGS[@]}"; do
    g="${spec%%|*}"
    args="${spec#*|}"
    if [[ ! -f "tools/${g}" ]]; then
        echo "GATE_SKIP ${g} (工具不存在)"
        continue
    fi
    # shellcheck disable=SC2086
    run_gate "${g} ${args}" "tools/${g}" ${args}
done

if [[ -n "${FAILED}" ]]; then
    echo "ISO_GATES_RC=1"
    echo "ISO_GATES_FAILED:${FAILED}"
    echo "ISO_LOG=${LOG_ABS}"
    echo "---- 失败门禁日志尾部（80 行）----"
    tail -n 80 "${LOG_ABS}"
    exit 1
fi
echo "ISO_GATES_RC=0"
echo "ISO_LOG=${LOG_ABS}"
exit 0
