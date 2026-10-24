#!/usr/bin/env bash
# =============================================================================
#  XGUI — 像素快照台（xsnapshot）门禁自验证脚本
#
#  职责：证明**门禁本身可信**——
#    ① 正例：干净树上 `--check` 必须判绿（退出码 0）；
#    ② 负例：人为改动**一个像素**后 `--check` 必须判红（退出码 1）；
#    ③ 确定性：同一输入连跑 3 次，当前渲染必须**逐字节一致**。
#
#  ⚠ **退出码必须在这里取**：外层 shell（PowerShell → WSL）会把 `$?` 吃掉，
#    所以判据全部落在本脚本里（`$?` 在 .sh 内是可靠的）。
#
#  用法：bash tools/xsnapshot/verify_gate.sh [构建目录]
# =============================================================================
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# ⚠ **2026-10-25 负责人订正**：默认构建目录与 `tools/xsnapshot/build_local.sh`、
#   `tools/examplesnap_gate.py` 的默认值**统一**到规范树 `${REPO}/build`
#   （此前是历史草稿树 `${REPO}/build/w3` ⇒ 与规范树分家 ⇒ 查的不是同一棵树）。
BUILD_DIR="${1:-${REPO}/build}"
GATE="${REPO}/tools/examplesnap_gate.py"
WORK="${BUILD_DIR}/examplesnap-verify"

fail() {
    echo "[verify] FAIL: $*" >&2
    exit 1
}

rm -rf "${WORK}"
mkdir -p "${WORK}"

echo "[verify] ── ① 正例：干净树上判绿 ────────────────────────────────"
python3 "${GATE}" --check --build-dir="${BUILD_DIR}" --current-dir="${WORK}/green"
rc=$?
if [ "${rc}" -ne 0 ]; then
    fail "正例应当判绿（期望退出码 0），实际 ${rc}"
fi
echo "[verify] 正例退出码 = 0 ✅"

echo "[verify] ── ② 负例：改动 1 个像素后必须判红 ─────────────────────"
# 故障点 (100,10) 落在**菜单栏**上（该处是被画到的像素 ⇒ 改动是"看得见"的）。
# 用 `textpad@1` ⇒ 故障打在**控件 #1（菜单栏）自己那一块**上 ⇒ 差异必须被
# 门禁**定位到那个控件**（这才是"像素级"的判据强度，而不只是"总数变了"）。
python3 "${GATE}" --check --build-dir="${BUILD_DIR}" --current-dir="${WORK}/red" \
    --fault=textpad@1:100,10
rc=$?
if [ "${rc}" -ne 1 ]; then
    fail "负例应当判红（期望退出码 1），实际 ${rc}"
fi
echo "[verify] 负例退出码 = 1 ✅"

echo "[verify] ── ③ 确定性：连跑 3 次，逐字节一致 ─────────────────────"
for i in 1 2 3; do
    python3 "${GATE}" --report --build-dir="${BUILD_DIR}" \
        --current-dir="${WORK}/det${i}" >/dev/null || fail "第 ${i} 次产出失败"
done
for app in textpad ribbon wordpad sheet ideshell codeview; do
    a="${WORK}/det1/${app}.snap"
    b="${WORK}/det2/${app}.snap"
    c="${WORK}/det3/${app}.snap"
    [ -f "${a}" ] || fail "第 1 次缺少 ${app}.snap"
    cmp -s "${a}" "${b}" || fail "${app}：第 1 次与第 2 次不一致"
    cmp -s "${a}" "${c}" || fail "${app}：第 1 次与第 3 次不一致"
    echo "[verify] ${app}: 三次逐字节一致（$(wc -c < "${a}") 字节，md5 $(md5sum < "${a}" | cut -d' ' -f1)）"
done

echo "[verify] 全部通过 ✅"
