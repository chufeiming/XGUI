#!/usr/bin/env bash
# =============================================================================
#  XGUI — 像素快照台（xsnapshot）本地构建脚本（**过渡期用**）
#
#  职责：在没有 CMake 目标的情况下，用编译器直接产出 xgui_examplesnap。
#
#  ⚠ **为什么需要它**：本台的 CMake 目标需要改根 `CMakeLists.txt`（**负责人的
#    路权**——本仓的规矩是"注册 ctest 条目要改根 CMakeLists ⇒ 只给 diff 提案,
#    不自行提交"）。在负责人把目标并进去之前，门禁脚本用本脚本兜底产出二进制，
#    使门禁**在本机端到端可跑**。
#
#  用法：bash tools/xsnapshot/build_local.sh [构建目录]
#        省略构建目录 ⇒ 用**规范树** `<repo>/build`（= tools/build_wsl.sh 的 dev 预设）
#        （2026-10-24 负责人裁定：此前默认是历史草稿树 `<repo>/build/w3` ⇒ 与规范树分家）
# =============================================================================
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# ⚠ **2026-10-24 负责人裁定**：默认构建目录从 `${REPO}/build/w3` 改成 `${REPO}/build`
#    —— `build/w3` 是**历史草稿树**（2026-10-23 的旧产物躺在那儿；今天主树那两条
#    像素假红正是它造成的）⇒ 默认值与 `tools/build_wsl.sh` 的 dev 预设建的规范树
#    （`BIN_DIR="build"`）**分家** ⇒ 两处漂移 ⇒ 手动执行时也该落在规范树。
#    ⇒ 与 `tools/examplesnap_gate.py` 的 `DEFAULT_BUILD_DIR` 保持**同一口径**。
#    ⇒ `build_producer()` 一直是**显式传参**调用本脚本 ⇒ 既有调用路径不受影响。
BUILD_DIR="${1:-${REPO}/build}"
OUT_DIR="${BUILD_DIR}/xsnapshot"
CXX="${CXX:-g++}"

mkdir -p "${OUT_DIR}"

LIBS=()
for lib in Core Platform Draw Text Render Input Layout Widget Shell App; do
    if [ -f "${BUILD_DIR}/libxgui_${lib}.a" ]; then
        LIBS+=("${BUILD_DIR}/libxgui_${lib}.a")
    fi
done
if [ -f "${BUILD_DIR}/libxgui_component.a" ]; then
    LIBS+=("${BUILD_DIR}/libxgui_component.a")
fi
# 支撑层（examples/Support：文件读写 / 文本存储）——示例的 Main.cpp 会用到。
if [ -f "${BUILD_DIR}/examples/libxgui_support.a" ]; then
    LIBS+=("${BUILD_DIR}/examples/libxgui_support.a")
fi
if [ -f "${BUILD_DIR}/libxgui_stubs.a" ]; then
    LIBS+=("${BUILD_DIR}/libxgui_stubs.a")
fi
if [ ${#LIBS[@]} -eq 0 ]; then
    echo "[xsnapshot] 构建目录里没有引擎静态库：${BUILD_DIR}" >&2
    echo "[xsnapshot] 先跑：cmake -S . -B ${BUILD_DIR} -G Ninja && cmake --build ${BUILD_DIR}" >&2
    exit 2
fi

SOURCES=(
    "${REPO}/tools/xsnapshot/Main.cpp"
    "${REPO}/tools/xsnapshot/Snapshot.cpp"
    "${REPO}/tools/xsnapshot/Sha256.cpp"
    "${REPO}/tools/xsnapshot/apps/AppTextpad.cpp"
    "${REPO}/tools/xsnapshot/apps/AppRibbon.cpp"
    "${REPO}/tools/xsnapshot/apps/AppWordpad.cpp"
    "${REPO}/tools/xsnapshot/apps/AppSheet.cpp"
    "${REPO}/tools/xsnapshot/apps/AppIdeshell.cpp"
    "${REPO}/tools/xsnapshot/apps/AppCodeview.cpp"
)

"${CXX}" -std=c++20 -O2 -g -DNDEBUG \
    -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wsign-conversion \
    -Wcast-qual -Wdouble-promotion -fno-exceptions -fno-rtti \
    -I"${REPO}" -I"${REPO}/include" -I"${REPO}/src" -I"${REPO}/examples/Support" \
    -o "${OUT_DIR}/xgui_examplesnap" \
    "${SOURCES[@]}" \
    -Wl,--start-group "${LIBS[@]}" -Wl,--end-group

echo "[xsnapshot] 已产出：${OUT_DIR}/xgui_examplesnap"
