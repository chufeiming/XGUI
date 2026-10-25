#!/usr/bin/env bash
# =============================================================================
#  XGUI — 隔离**快速**构建剧本（组员迭代用）
#
#  为什么要有这个（负责人 2026-10-25）：
#    `tools/iso_build.sh` 走**全量 ctest** ⇒ 其中 `xgui_gate_selftest` 会把整棵仓
#    **复制数十份**跑上百个回归子项（预算默认 1200 s）⇒ **单次迭代 ~30 min**。
#    ⇒ 并行 N 条线时，机器会**被自检门禁压垮**（量具成了阻塞点，与被测物无关）。
#    ⇒ 迭代期改用本脚本：**只编译 + 只跑行为/契约/集成三个测试二进制**，
#      门禁类条目留到**交付前**由 `tools/iso_build.sh test` 跑一次。
#
#  用法:
#    tools/iso_quick.sh <agent> -- <owned-path> [<owned-path> ...]
#
#  与 iso_build.sh 的差别（**只有这三条**）：
#    ① 不跑 ctest ⇒ 直接执行三个测试二进制（行为 / 契约 / 集成）；
#    ② 构建树**默认可放本地盘**（`XGUI_ISO_BUILDDIR`，默认 `/var/tmp/xgui_iso_<agent>`）
#       ⇒ 避开 /mnt/e 慢挂载（慢盘会拖慢编译、并让 ctest 撞硬超时 ⇒ 假红）；
#       ⚠ 但 **pristine 树仍来自仓库内**（`git archive HEAD`）⇒ 隔离语义不变。
#    ③ **不覆盖** iso_build.sh 的任何行为 ⇒ 两个脚本可交替使用。
#
#  ★ 判定成败看脚本自己打印的 `ISO_QUICK_RC=`（**不看**外层退出码）。
#  ★ 测试二进制**从 build 树里直接跑** ⇒ 工作目录必须是可写的独立目录
#    （两个测试二进制会写"固定名临时文件" ⇒ 同目录并发会互相覆盖）。
# =============================================================================
set -uo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${REPO_ROOT}"

AGENT="${1:-}"
shift || true
if [[ "${AGENT}" == "" ]]; then
    echo "用法: tools/iso_quick.sh <agent> -- <owned-path>..." >&2
    exit 2
fi
if [[ "${1:-}" == "--" ]]; then shift; fi
OWNED=("$@")
if [[ "${#OWNED[@]}" -eq 0 ]]; then
    echo "错误：未给出 owned-path ⇒ 拒绝执行（不许在主树上直接构建）" >&2
    exit 2
fi

# ── pristine 树（仍在仓库内 ⇒ 隔离语义与 iso_build.sh 完全一致）───────────
TREE="build/iso_${AGENT}/tree"
rm -rf "${TREE}"
mkdir -p "${TREE}"
git archive HEAD | tar -x -C "${TREE}"
if [[ ! -f "${TREE}/CMakeLists.txt" ]]; then
    echo "错误：pristine 树导出失败（${TREE}/CMakeLists.txt 不存在）" >&2
    exit 2
fi

# ── 叠加本组员的 owned-path ───────────────────────────────────────────────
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

# ── 构建树：默认落本地盘（避开慢挂载）────────────────────────────────────
BINDIR="${XGUI_ISO_BUILDDIR:-/var/tmp/xgui_iso_${AGENT}}"
rm -rf "${BINDIR}"
mkdir -p "${BINDIR}"

LOG="build/iso_${AGENT}/quick.log"
{
    cmake -S "${TREE}" -B "${BINDIR}" -G Ninja \
          -DCMAKE_BUILD_TYPE=Debug -DXGUI_WITH_GTEST=OFF -DXGUI_SANITIZE=
    cmake --build "${BINDIR}"
} > "${LOG}" 2>&1
RC=$?
if [[ ${RC} -ne 0 ]]; then
    echo "ISO_QUICK_RC=${RC}"
    echo "ISO_LOG=${REPO_ROOT}/${LOG}"
    echo "---- 构建失败日志尾部（60 行）----"
    tail -n 60 "${LOG}"
    exit ${RC}
fi

# ── 只跑三个测试二进制（不跑门禁类 ctest 条目）──────────────────────────
# ⚠ 每个二进制**独立工作目录** ⇒ 避免"同目录并发覆盖固定名临时文件"。
for kind in unit contract integration; do
    exe="${BINDIR}/tests/xgui_${kind}_tests"
    if [[ ! -x "${exe}" ]]; then
        echo "ISO_QUICK_RC=2"
        echo "错误：测试二进制不存在（${exe}）⇒ 构建产物与预期不符" >&2
        exit 2
    fi
done

FAIL=0
for kind in unit contract integration; do
    exe="${BINDIR}/tests/xgui_${kind}_tests"
    wd="${BINDIR}/run_${kind}"
    mkdir -p "${wd}"
    ( cd "${wd}" && "${exe}" ) >> "${LOG}" 2>&1
    rc=$?
    echo "ISO_QUICK_${kind}_RC=${rc}"
    if [[ ${rc} -ne 0 ]]; then FAIL=1; fi
done

echo "ISO_QUICK_RC=${FAIL}"
echo "ISO_LOG=${REPO_ROOT}/${LOG}"
if [[ ${FAIL} -ne 0 ]]; then
    echo "---- 测试失败日志尾部（80 行）----"
    tail -n 80 "${LOG}"
fi
exit ${FAIL}
