#!/usr/bin/env bash
# =============================================================================
#  XGUI — WSL 构建/测试/门禁助手
#
#  为什么需要这个脚本：本机 Windows 侧没有可用的 g++/clang++（MSVC 虽有但
#  与 Linux 侧诊断器生态割裂），而 WSL Ubuntu 提供了 GCC 15 + CMake + Ninja
#  的完整 C++20 工具链。门禁 G7（ASan/UBSan/TSan）**只可能在 WSL 侧跑**——
#  与 XK 同构的现实约束。
#
#  用法：
#     tools/build_wsl.sh build [preset]     # 配置 + 编译
#     tools/build_wsl.sh test  [preset]     # 配置 + 编译 + 跑 ctest
#     tools/build_wsl.sh asan               # ASan 构型全量测试
#     tools/build_wsl.sh clean               # 清构建目录
#
#  约定：所有构建产物收敛到仓库根的 build/ 之下（01 篇 §1.1），
#        隔离构建目录命名为 build/r<NNN><x>。
# =============================================================================
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${REPO_ROOT}"

PRESET="${2:-dev}"
BIN_DIR="build"
case "${PRESET}" in
    release) BIN_DIR="build-release" ;;
    debug)   BIN_DIR="build-debug" ;;
    fuzz)    BIN_DIR="build-fuzz" ;;
    *)       BIN_DIR="build" ;;
esac

cmd="${1:-build}"

# ⚠ **必须显式清空 XGUI_SANITIZE**：CMake 缓存会保留上一次 asan/ubsan/tsan 写入
#   的值，切回普通构型时不清空则编译仍带消毒器旗串、而链接找不到 libasan，
#   表现为 "cannot find -lasan"。这与 XK 的 dev 预设描述同源。
SANITIZE_FLAG="-DXGUI_SANITIZE="

case "${cmd}" in
    build)
        cmake -S . -B "${BIN_DIR}" -G Ninja \
              -DCMAKE_BUILD_TYPE="$( [ "${PRESET}" = release ] && echo Release || echo Debug )" \
              -DXGUI_WITH_GTEST=OFF ${SANITIZE_FLAG}
        cmake --build "${BIN_DIR}"
        ;;
    test)
        cmake -S . -B "${BIN_DIR}" -G Ninja \
              -DCMAKE_BUILD_TYPE="$( [ "${PRESET}" = release ] && echo Release || echo Debug )" \
              -DXGUI_WITH_GTEST=OFF ${SANITIZE_FLAG}
        cmake --build "${BIN_DIR}"
        ctest --test-dir "${BIN_DIR}" --output-on-failure
        ;;
    asan)
        cmake -S . -B "${BIN_DIR}" -G Ninja \
              -DCMAKE_BUILD_TYPE=Debug -DXGUI_SANITIZE=address -DXGUI_WITH_GTEST=OFF
        cmake --build "${BIN_DIR}"
        ctest --test-dir "${BIN_DIR}" --output-on-failure
        ;;
    ubsan)
        cmake -S . -B "${BIN_DIR}" -G Ninja \
              -DCMAKE_BUILD_TYPE=Debug -DXGUI_SANITIZE=undefined -DXGUI_WITH_GTEST=OFF
        cmake --build "${BIN_DIR}"
        ctest --test-dir "${BIN_DIR}" --output-on-failure
        ;;
    tsan)
        # ⚠ TSan 需要 PIE（gcc 默认开；若换工具链不默认 PIE ⇒ 链接失败）。
        #   旗串在根 CMakeLists 的 `XGUI_SANITIZE STREQUAL "thread"` 分支里。
        cmake -S . -B "${BIN_DIR}" -G Ninja \
              -DCMAKE_BUILD_TYPE=Debug -DXGUI_SANITIZE=thread -DXGUI_WITH_GTEST=OFF
        cmake --build "${BIN_DIR}"
        ctest --test-dir "${BIN_DIR}" --output-on-failure
        ;;
    clean)
        rm -rf build build-release build-debug build-fuzz
        ;;
    *)
        echo "unknown command: ${cmd}" >&2
        exit 2
        ;;
esac
