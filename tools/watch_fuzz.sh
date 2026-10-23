#!/usr/bin/env bash
# =============================================================================
#  XGUI — 模糊测试常驻运行器（watch_fuzz）
#
#  为什么要有它：同 watch_san——本仓无 CI ⇒ "模糊测试常驻"的现实形态是**本地可
#  执行的持续运行器**：反复跑语料 + 确定性变异，一旦靶子报违规（VIOLATION）或
#  驱动报 FAIL，**立刻报红并指出是哪条靶子、哪颗种子、第几轮变异**。
#
#  三条纪律：
#    ① **能判红**：`--selftest` 用**合成违规日志**验证判定器会红、用干净日志验证
#       它不会"永远红"；若构建树里已有模糊测试二进制，还会跑一遍驱动自带的
#       `--selfcheck`（该模式内含"合成对照 ⇒ 判定必须报红"，是判据活着的证明）。
#    ② **不刷屏**：每轮一行摘要；失败时才展开违规行。
#    ③ **可中断 + 有超时**：Ctrl-C 干净退出；单轮有超时上限。
#
#  用法:
#     tools/watch_fuzz.sh                     # 默认：一直跑到 Ctrl-C
#     tools/watch_fuzz.sh --rounds=5
#     tools/watch_fuzz.sh --iterations=200    # 每轮更多变异
#     tools/watch_fuzz.sh --selftest          # 自证
#
#  退出码：0 = 全绿；1 = 判红；2 = 用法错误；130 = 被中断
# =============================================================================
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${REPO_ROOT}"

BUILD_DIR="${REPO_ROOT}/build/watch/fuzz"
ROUNDS=0
DURATION=0
ITERATIONS=48
BASE_SEED=0
FUZZ_TIMEOUT=900
SELFTEST=0

while [ $# -gt 0 ]; do
    case "$1" in
        --build-dir=*)   BUILD_DIR="${1#*=}" ;;
        --rounds=*)      ROUNDS="${1#*=}" ;;
        --duration=*)    DURATION="${1#*=}" ;;
        --iterations=*)  ITERATIONS="${1#*=}" ;;
        --seed=*)        BASE_SEED="${1#*=}" ;;
        --timeout=*)     FUZZ_TIMEOUT="${1#*=}" ;;
        --selftest)      SELFTEST=1 ;;
        -h|--help)
            sed -n '2,30p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *)
            echo "watch_fuzz: 未知参数: $1" >&2
            exit 2
            ;;
    esac
    shift
done

LOG_DIR="${REPO_ROOT}/build/watch/logs"
mkdir -p "${LOG_DIR}"

# ⚠ 模糊测试目标在 tests/Fuzz/ 子目录里（tests/Fuzz/CMakeLists.txt 自注册）⇒
#   二进制落在 <构建树>/tests/Fuzz/xgui_fuzz（不是 <构建树>/tests/）。
FUZZ_BIN="${BUILD_DIR}/tests/Fuzz/xgui_fuzz"

# classify_log <日志> ⇒ GREEN / RED <原因>
classify_log() {
    local log="$1"
    if grep -qE "VIOLATION|MARK_FALSE_POSITIVE|MUTATION_NOT_APPLIED|ERROR " "${log}"; then
        echo "RED violation"
        return 1
    fi
    if grep -qE "\[XGUI-FUZZ\] RESULT FAIL" "${log}"; then
        echo "RED result"
        return 1
    fi
    if grep -qE "AddressSanitizer|UndefinedBehaviorSanitizer|ThreadSanitizer" "${log}"; then
        echo "RED sanitizer"
        return 1
    fi
    echo "GREEN"
    return 0
}

print_excerpt() {
    local log="$1"
    echo "---- 定位片段（${log}）----"
    grep -nE "VIOLATION|MARK_FALSE_POSITIVE|MUTATION_NOT_APPLIED|ERROR |RESULT FAIL" "${log}" \
        | head -n 20 || true
    echo "---- 完整日志: ${log} ----"
}

# ── 自证 ───────────────────────────────────────────────────────────────────
run_selftest() {
    local rc=0
    local probe_dir="${REPO_ROOT}/build/watch/selftest"
    mkdir -p "${probe_dir}"
    local clean_log="${probe_dir}/fuzz-clean.log"
    local dirty_log="${probe_dir}/fuzz-dirty.log"
    printf '[XGUI-FUZZ] target=style TOTAL seeds=3 cases=144 violations=0\n[XGUI-FUZZ] RESULT PASS\n' \
        > "${clean_log}"
    printf '[XGUI-FUZZ] VIOLATION target=text seed=s1 iter=3 code=TEXT_NO_FONT note=boom\n' \
        > "${dirty_log}"

    local verdict
    verdict="$(classify_log "${clean_log}" || true)"
    if [ "${verdict}" != "GREEN" ]; then
        echo "[selftest] FAIL: 干净日志被判成 ${verdict}（判定器只会红 ⇒ 等于没判据）" >&2
        rc=1
    else
        echo "[selftest] OK: 干净日志判绿"
    fi
    verdict="$(classify_log "${dirty_log}" || true)"
    if [ "${verdict}" != "RED violation" ]; then
        echo "[selftest] FAIL: 违规日志被判成 ${verdict}（判定器不会咬）" >&2
        rc=1
    else
        echo "[selftest] OK: 违规日志判红"
    fi

    # 驱动自带的判据自证（证明"判据会红"这件事在真实引擎上成立）
    if [ -x "${FUZZ_BIN}" ]; then
        local self_log="${probe_dir}/fuzz-selfcheck.log"
        set +e
        timeout 600 "${FUZZ_BIN}" --selfcheck > "${self_log}" 2>&1
        local self_rc=$?
        set -e
        if [ "${self_rc}" -eq 0 ] && grep -q "\[XGUI-FUZZ\] RESULT PASS" "${self_log}"; then
            echo "[selftest] OK: 驱动 --selfcheck 通过（判据自证活着）"
        else
            echo "[selftest] FAIL: 驱动 --selfcheck 未通过（rc=${self_rc}）" >&2
            tail -n 20 "${self_log}" >&2 || true
            rc=1
        fi
    else
        echo "[selftest] SKIP: 没有 ${FUZZ_BIN} ⇒ 跳过驱动自证"
    fi

    if [ "${rc}" -eq 0 ]; then
        echo "[selftest] RESULT PASS"
    else
        echo "[selftest] RESULT FAIL"
    fi
    return "${rc}"
}

if [ "${SELFTEST}" -eq 1 ]; then
    run_selftest
    exit $?
fi

# ── 构建（含模糊测试目标） ─────────────────────────────────────────────────
if [ ! -f "${BUILD_DIR}/CMakeCache.txt" ]; then
    echo "[watch-fuzz] 首次运行 ⇒ 配置构建树到 ${BUILD_DIR}"
    cmake -S "${REPO_ROOT}" -B "${BUILD_DIR}" -G Ninja \
          -DCMAKE_BUILD_TYPE=Debug -DXGUI_SANITIZE= -DXGUI_WITH_GTEST=OFF >/dev/null
fi
echo "[watch-fuzz] 增量构建（含模糊测试目标）"
cmake --build "${BUILD_DIR}">/dev/null

if [ ! -x "${FUZZ_BIN}" ]; then
    echo "[watch-fuzz] 找不到模糊测试二进制: ${FUZZ_BIN}" >&2
    exit 2
fi

trap 'rm -f "${TMP_LOG:-}"; echo "[watch-fuzz] 收到中断 ⇒ 干净退出"; exit 130' INT TERM

TMP_LOG=""
START_EPOCH=$(date +%s)
ROUND=0
while : ; do
    ROUND=$((ROUND + 1))
    TMP_LOG="${LOG_DIR}/fuzz-round-${ROUND}.log.tmp"
    LOG="${LOG_DIR}/fuzz-round-${ROUND}.log"
    # 每轮换一个基种子 ⇒ 每轮探索**不同的**变异（否则只是在重复同一轮）
    SEED=$((BASE_SEED + ROUND))
    set +e
    timeout "${FUZZ_TIMEOUT}" "${FUZZ_BIN}" --iterations="${ITERATIONS}" --seed="${SEED}" \
        > "${TMP_LOG}" 2>&1
    FUZZ_RC=$?
    set -e
    mv -f "${TMP_LOG}" "${LOG}"

    ELAPSED=$(( $(date +%s) - START_EPOCH ))
    CASES="$(grep -oE 'cases=[0-9]+' "${LOG}" | tail -n 1 || echo 'n/a')"
    if classify_log "${LOG}" > /dev/null; then
        VERDICT="GREEN"
    else
        VERDICT="RED"
    fi
    echo "[watch-fuzz] round=${ROUND} seed=${SEED} elapsed=${ELAPSED}s rc=${FUZZ_RC} ${CASES} verdict=${VERDICT}"

    if [ "${VERDICT}" != "GREEN" ]; then
        print_excerpt "${LOG}"
        exit 1
    fi
    if [ "${ROUNDS}" -gt 0 ] && [ "${ROUND}" -ge "${ROUNDS}" ]; then
        break
    fi
    if [ "${DURATION}" -gt 0 ] && [ "${ELAPSED}" -ge "${DURATION}" ]; then
        echo "[watch-fuzz] 到达时长上限（${DURATION}s）⇒ 干净退出"
        break
    fi
    sleep 3
done
exit 0
