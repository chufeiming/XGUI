#!/usr/bin/env bash
# =============================================================================
#  XGUI — 内存看板（memdash）构建助手
#
#  为什么需要它：本工具是**独立工程**（自带 CMakeLists.txt，见该文件头的说明），
#  故不能用仓库根的 `tools/build_wsl.sh` 构建 ⇒ 这里给一条**确定**的构建命令。
#
#  产物一律落在 build/ 之下（01 篇 §1.1：构建产物收敛在 build/）。
#
#  用法:
#     tools/memdash/build.sh                 # Debug 构型 → build/memdash
#     XGUI_MEMDASH_BUILD_TYPE=Release tools/memdash/build.sh
#     XGUI_MEMDASH_BUILD_DIR=/tmp/md tools/memdash/build.sh
# =============================================================================
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD_DIR="${XGUI_MEMDASH_BUILD_DIR:-${REPO_ROOT}/build/memdash}"
BUILD_TYPE="${XGUI_MEMDASH_BUILD_TYPE:-Debug}"
# ⚠ **必须显式给值**（可为空串）：CMake 缓存会保留上次写入的 XGUI_SANITIZE。
SANITIZE="${XGUI_SANITIZE:-}"

cmake -S "${REPO_ROOT}/tools/memdash" -B "${BUILD_DIR}" -G Ninja \
      -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
      -DXGUI_BUILD_TESTS=OFF -DXGUI_BUILD_BENCH=OFF \
      -DXGUI_WITH_GTEST=OFF -DXGUI_SANITIZE="${SANITIZE}"
cmake --build "${BUILD_DIR}"

echo "MEMDASH_BIN=${BUILD_DIR}/xgui_memdash"
