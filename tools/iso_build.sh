#!/usr/bin/env bash
# =============================================================================
#  XGUI — 隔离构建剧本（把 AGENTS.md §3.5.2 变成可执行脚本）
#
#  背景（为什么必须有这个脚本）：
#    并行开发期"主树可能处于半成品态"（组员增量落盘的后果）⇒ 主树的编译失败
#    往往**不是**谁的锅，而是别人的在途改动 ⇒ 真红与假红混在一起 ⇒ 红的意思
#    被稀释。
#    ⚠ **注意**：`cmake -S 主树 -B 隔离目录` 仍然**读主树** ⇒ 那样**不是隔离**。
#    ⇒ 真正的隔离 = **从 HEAD 导出一棵 pristine 树**，再**只**叠加"我自己的改动"。
#
#  用法：
#    tools/iso_build.sh <agent> <cmd> -- <owned-path> [<owned-path> ...]
#
#    <agent>   组员代号（用于隔离目录命名 build/iso_<agent>/）
#    <cmd>     build | test | asan | ubsan | tsan | release
#    --        分隔符；其后全部是**本组员拥有**的路径（相对仓库根）
#
#  行为：
#    ① pristine 树 = `git archive HEAD` 解到 build/iso_<agent>/tree
#    ② 叠加：把 owned-path 从**主树**复制到 pristine 树
#       （主树里已删除的文件 ⇒ 从 pristine 树删除 ⇒ 模拟"已删"语义）
#    ③ 在 pristine 树上 configure + build（+ ctest）
#    ④ 打印 `ISO_<CMD>_RC=`（判定成败看这一行，**不看**外层退出码）
#
#  ★ 判定纪律（AGENTS.md §2.1）：**只认脚本自己打印的 `*_RC=`**。
#    外层 rc 在 PowerShell + WSL 下常是假信号。
#
#  ⚠ 本脚本**不写主树**（除 owned-path 由组员自己编辑）⇒ 多个组员可并行跑，
#    互不踩踏。
# =============================================================================
set -uo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${REPO_ROOT}"

AGENT="${1:-}"
CMD="${2:-}"
shift 2 || true

if [[ "${AGENT}" == "" || "${CMD}" == "" ]]; then
    echo "用法: tools/iso_build.sh <agent> <build|test|asan|ubsan|tsan|release> -- <owned-path>..." >&2
    exit 2
fi

# ── 解析 "--" 之后的 owned-path 列表 ──────────────────────────────────────
if [[ "${1:-}" == "--" ]]; then shift; fi
OWNED=("$@")

if [[ "${#OWNED[@]}" -eq 0 ]]; then
    echo "错误：未给出任何 owned-path ⇒ 无法确定"叠加哪些改动" ⇒ 拒绝执行" >&2
    echo "（这是纪律闸门：**不许**在主树上直接构建 ⇒ 别人的在途改动会污染判读）" >&2
    exit 2
fi

# ── 隔离工作根（落在仓库树内 build/ 之下，已 gitignored）──────────────────
WORK="build/iso_${AGENT}"
TREE="${WORK}/tree"
BINDIR="${WORK}/build"

rm -rf "${TREE}" "${BINDIR}"
mkdir -p "${TREE}" "${BINDIR}"

# ── ① pristine 树 = HEAD ──────────────────────────────────────────────────
git archive HEAD | tar -x -C "${TREE}"
if [[ ! -f "${TREE}/CMakeLists.txt" ]]; then
    echo "错误：pristine 树导出失败（${TREE}/CMakeLists.txt 不存在）" >&2
    exit 2
fi

# ── ② 叠加本组员的 owned-path ─────────────────────────────────────────────
overlay() {
    local rel="$1"
    local src="${REPO_ROOT}/${rel}"
    local dst="${TREE}/${rel}"
    if [[ -e "${src}" ]]; then
        mkdir -p "$(dirname "${dst}")"
        rm -rf "${dst}"
        cp -a "${src}" "${dst}"
    else
        # 主树里已删除 ⇒ pristine 树里也要删（否则**桩与真实现并存** ⇒ 链接期重复符号）
        rm -rf "${dst}"
    fi
}
for p in "${OWNED[@]}"; do
    overlay "${p}"
done

# ── ③ 构建 ────────────────────────────────────────────────────────────────
SANITIZE_FLAG="-DXGUI_SANITIZE="
BUILD_TYPE="Debug"
case "${CMD}" in
    build)   ;;
    test)    ;;
    release) BUILD_TYPE="Release" ;;
    asan)    SANITIZE_FLAG="-DXGUI_SANITIZE=address" ;;
    ubsan)   SANITIZE_FLAG="-DXGUI_SANITIZE=undefined" ;;
    tsan)    SANITIZE_FLAG="-DXGUI_SANITIZE=thread" ;;
    *)       echo "未知 cmd: ${CMD}" >&2; exit 2 ;;
esac

LOG="${WORK}/${CMD}.log"

{
    cmake -S "${TREE}" -B "${BINDIR}" -G Ninja \
          -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
          -DXGUI_WITH_GTEST=OFF ${SANITIZE_FLAG}
    cmake --build "${BINDIR}"
    if [[ "${CMD}" == "test" ]]; then
        ctest --test-dir "${BINDIR}" --output-on-failure
    fi
} > "${LOG}" 2>&1
RC=$?

# ── ④ 报告（★ 只认这一行）────────────────────────────────────────────────
echo "ISO_${CMD}_RC=${RC}"
echo "ISO_LOG=${REPO_ROOT}/${LOG}"
if [[ ${RC} -ne 0 ]]; then
    echo "---- 失败日志尾部（60 行）----"
    tail -n 60 "${LOG}"
fi
exit ${RC}
