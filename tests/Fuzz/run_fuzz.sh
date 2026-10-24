#!/usr/bin/env bash
# =============================================================================
#  XGUI — 模糊测试常驻入口（tests/Fuzz/run_fuzz.sh）
#
#  为什么要有它：「模糊测试常驻」这条覆盖矩阵条目（`txt/XGUI/14_功能覆盖矩阵.md`
#  §10 第 232 行）要求的是**可复跑**的常驻能力。本脚本提供**一条命令**：
#
#      · 对**全部靶子**跑一轮（语料模式 ＋ 判据自证模式）；
#      · 产出**可归档的读数**（带 sha256 的报告文件 + latest 快照）；
#      · 退出码即门禁依据（0 = 全绿；1 = 判红；2 = 用法/环境错误）。
#
#  三条纪律（与仓内其它门禁同口径）：
#    ① **能判红**：`--selftest` 用**合成违规日志**验证判定器会红、用干净日志
#       验证它不会"永远红"（量具自身要有负例自检）。
#    ② **不刷屏**：每轮一行摘要；失败时才展开违规行。
#    ③ **可中断 + 有超时**：Ctrl-C 干净退出；单轮有超时上限。
#
#  ⚠ **本脚本不负责构建**：本仓**禁止**从主树 `cmake -S`（主树处于他人在途的
#    半成品态）⇒ 构建请在**隔离副本**里做，然后用 `--bin=` 或 `--build-dir=`
#    指过来。例：
#        git archive HEAD | tar -x -C /var/tmp/xgui/iso
#        cmake -S /var/tmp/xgui/iso -B /var/tmp/xgui/iso/build-wy -G Ninja \
#              -DCMAKE_BUILD_TYPE=Debug
#        ninja -C /var/tmp/xgui/iso/build-wy xgui_fuzz
#        tests/Fuzz/run_fuzz.sh --build-dir=/var/tmp/xgui/iso/build-wy
#
#  用法：
#     tests/Fuzz/run_fuzz.sh --build-dir=<dir>        # 一轮（全部靶子）
#     tests/Fuzz/run_fuzz.sh --rounds=10              # 常驻十轮（每轮换基种子）
#     tests/Fuzz/run_fuzz.sh --iterations=200         # 每轮更多变异
#     tests/Fuzz/run_fuzz.sh --selftest               # 量具自检（判红/判绿）
#
#  退出码：0 = 全绿；1 = 判红；2 = 用法/环境错误；130 = 被中断
# =============================================================================
set -uo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

BIN=""
BUILD_DIR=""
ITERATIONS=48
BASE_SEED=0
ROUNDS=1
DURATION=0
FUZZ_TIMEOUT=900
WORK_DIR=""
OUT_DIR=""
SELFTEST=0

while [ $# -gt 0 ]; do
    case "$1" in
        --bin=*)        BIN="${1#*=}" ;;
        --build-dir=*)  BUILD_DIR="${1#*=}" ;;
        --iterations=*) ITERATIONS="${1#*=}" ;;
        --seed=*)       BASE_SEED="${1#*=}" ;;
        --rounds=*)     ROUNDS="${1#*=}" ;;
        --duration=*)   DURATION="${1#*=}" ;;
        --timeout=*)    FUZZ_TIMEOUT="${1#*=}" ;;
        --work-dir=*)   WORK_DIR="${1#*=}" ;;
        --out-dir=*)    OUT_DIR="${1#*=}" ;;
        --selftest)     SELFTEST=1 ;;
        -h|--help)      sed -n '2,40p' "${BASH_SOURCE[0]}"; exit 0 ;;
        *)              echo "run_fuzz: 未知参数: $1" >&2; exit 2 ;;
    esac
    shift
done

# ── 定位二进制 ──────────────────────────────────────────────────────────────
if [ -z "${BIN}" ]; then
    if [ -n "${BUILD_DIR}" ]; then
        BIN="${BUILD_DIR}/tests/Fuzz/xgui_fuzz"
    else
        # 在仓内常见的隔离/构建目录里找（build/ 与 build-* 前缀是仓内约定）。
        for cand in "${REPO_ROOT}"/build*/tests/Fuzz/xgui_fuzz; do
            if [ -x "${cand}" ]; then BIN="${cand}"; break; fi
        done
    fi
fi
if [ -z "${BIN}" ] || [ ! -x "${BIN}" ]; then
    echo "[run-fuzz] 找不到模糊测试二进制（--bin= 或 --build-dir= 指定）" >&2
    echo "[run-fuzz] 本脚本**不构建**（主树处于他人在途的半成品态）⇒ 请在隔离副本里构建后指过来。" >&2
    exit 2
fi

if [ -z "${OUT_DIR}" ]; then
    OUT_DIR="${REPO_ROOT}/build/fuzz-reports"
fi
if [ -z "${WORK_DIR}" ]; then
    # ⚠ 资源包靶子要把载荷**落成文件**再按路径打开 ⇒ 工作目录必须可写。
    WORK_DIR="${OUT_DIR}"
fi
mkdir -p "${OUT_DIR}" "${WORK_DIR}" || exit 2

# ── 日志分类器（**能判红**；`--selftest` 用它做负例自检） ──────────────────
# 用法：classify_log <日志> ⇒ 打印 "GREEN" 或 "RED <原因>"；RED 时返回 1。
classify_log() {
    local log="$1"
    # ⚠ `enginePairs=FAIL` 是**判据自证模式**的红（某个靶子的引擎级正负例或
    #   **回归语料钉子**没兑现）⇒ 必须被分类器看见 ⇒ 否则"钉子坏了"会静默绿。
    if grep -qE "VIOLATION|MARK_FALSE_POSITIVE|MUTATION_NOT_APPLIED|ERROR |enginePairs=FAIL" "${log}"; then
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
    grep -nE "VIOLATION|MARK_FALSE_POSITIVE|MUTATION_NOT_APPLIED|ERROR |RESULT FAIL|enginePairs=FAIL" "${log}" \
        | head -n 20 || true
    echo "---- 完整日志: ${log} ----"
}

# ── 量具自检（负例自检：判定器必须**会红**，且**不会永远红**） ────────────────
run_selftest() {
    local rc=0
    local probe="${OUT_DIR}/selftest"
    mkdir -p "${probe}"
    local clean="${probe}/clean.log"
    local dirty="${probe}/dirty.log"
    printf '[XGUI-FUZZ] target=style TOTAL seeds=3 cases=144 violations=0\n[XGUI-FUZZ] RESULT PASS\n' \
        > "${clean}"
    printf '[XGUI-FUZZ] VIOLATION target=text seed=s1 iter=3 code=TEXT_NO_FONT note=boom\n' \
        > "${dirty}"

    local verdict
    verdict="$(classify_log "${clean}" || true)"
    if [ "${verdict}" != "GREEN" ]; then
        echo "[selftest] FAIL: 干净日志被判成 ${verdict}（判定器只会红 ⇒ 等于没判据）" >&2
        rc=1
    else
        echo "[selftest] OK: 干净日志判绿"
    fi
    verdict="$(classify_log "${dirty}" || true)"
    if [ "${verdict}" != "RED violation" ]; then
        echo "[selftest] FAIL: 违规日志被判成 ${verdict}（判定器不会咬）" >&2
        rc=1
    else
        echo "[selftest] OK: 违规日志判红"
    fi

    # **回归语料钉子坏了**（某个靶子的 enginePairs=FAIL）⇒ 也必须判红。
    # ⚠ 这条负例**故意不含 `RESULT FAIL`** ⇒ 只能被新加的 `enginePairs=FAIL`
    #   模式抓住 ⇒ 否则这条自检恒真（"被别处的模式抓住"也判红）⇒ 是**空断言**。
    local dirty_pin="${probe}/dirty-pin.log"
    printf '[XGUI-FUZZ] selfcheck target=style negative=PASS enginePairs=FAIL report=corpusMismatch=x\n' \
        > "${dirty_pin}"
    verdict="$(classify_log "${dirty_pin}" || true)"
    if [ "${verdict}" != "RED violation" ]; then
        echo "[selftest] FAIL: 语料钉子失效的日志被判成 ${verdict}（钉子坏了却静默绿）" >&2
        rc=1
    else
        echo "[selftest] OK: 语料钉子失效的日志判红"
    fi

    # 驱动自带的判据自证（证明"判据会红"这件事在**真实引擎**上成立）。
    local self_log="${probe}/driver-selfcheck.log"
    timeout "${FUZZ_TIMEOUT}" "${BIN}" --selfcheck --work-dir="${WORK_DIR}" \
        > "${self_log}" 2>&1
    local self_rc=$?
    if [ "${self_rc}" -eq 0 ] && grep -q "\[XGUI-FUZZ\] RESULT PASS" "${self_log}"; then
        echo "[selftest] OK: 驱动 --selfcheck 通过（判据自证活着）"
    else
        echo "[selftest] FAIL: 驱动 --selfcheck 未通过（rc=${self_rc}）" >&2
        tail -n 20 "${self_log}" >&2 || true
        rc=1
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

# ── 常驻主循环 ──────────────────────────────────────────────────────────────
trap 'echo "[run-fuzz] 收到中断 ⇒ 干净退出"; exit 130' INT TERM

START_EPOCH=$(date +%s)
ROUND=0
RC=0
while : ; do
    ROUND=$((ROUND + 1))
    # 每轮换一个基种子 ⇒ 每轮探索**不同的**变异（否则只是在重复同一轮）。
    SEED=$((BASE_SEED + ROUND))
    STAMP="$(date -u +%Y%m%dT%H%M%SZ)"
    LOG="${OUT_DIR}/fuzz-${STAMP}-round${ROUND}.log"

    {
        echo "# XGUI 模糊测试常驻读数"
        echo "# binary=${BIN}"
        echo "# round=${ROUND} seed=${SEED} iterations=${ITERATIONS}"
        echo "# date-utc=${STAMP}"
        echo "# --- 语料模式（全部靶子） ---"
    } > "${LOG}"

    timeout "${FUZZ_TIMEOUT}" "${BIN}" --iterations="${ITERATIONS}" --seed="${SEED}" \
        --work-dir="${WORK_DIR}" >> "${LOG}" 2>&1
    corpus_rc=$?
    echo "# corpus-rc=${corpus_rc}" >> "${LOG}"

    {
        echo "# --- 判据自证模式（全部靶子） ---"
    } >> "${LOG}"
    timeout "${FUZZ_TIMEOUT}" "${BIN}" --selfcheck --work-dir="${WORK_DIR}" >> "${LOG}" 2>&1
    self_rc=$?
    echo "# selfcheck-rc=${self_rc}" >> "${LOG}"

    # 可归档：sha256 + latest 快照。
    sha256sum "${LOG}" | sed 's/^/# sha256: /' >> "${LOG}"
    cp -f "${LOG}" "${OUT_DIR}/latest.log"

    ELAPSED=$(( $(date +%s) - START_EPOCH ))
    CASES="$(grep -oE 'cases=[0-9]+' "${LOG}" | tail -n 1 || echo 'n/a')"
    VIOL="$(grep -oE 'violations=[0-9]+' "${LOG}" | tail -n 1 || echo 'n/a')"
    if classify_log "${LOG}" > /dev/null; then
        VERDICT="GREEN"
    else
        VERDICT="RED"
    fi
    echo "[run-fuzz] round=${ROUND} seed=${SEED} elapsed=${ELAPSED}s rc=${corpus_rc}/${self_rc} ${CASES} ${VIOL} verdict=${VERDICT} report=${LOG}"

    if [ "${VERDICT}" != "GREEN" ]; then
        print_excerpt "${LOG}"
        RC=1
        break
    fi
    if [ "${ROUNDS}" -gt 0 ] && [ "${ROUND}" -ge "${ROUNDS}" ]; then
        break
    fi
    if [ "${DURATION}" -gt 0 ] && [ "${ELAPSED}" -ge "${DURATION}" ]; then
        echo "[run-fuzz] 到达时长上限（${DURATION}s）⇒ 干净退出"
        break
    fi
    sleep 3
done

if [ "${RC}" -eq 0 ]; then
    echo "[run-fuzz] RESULT PASS（归档目录：${OUT_DIR}）"
else
    echo "[run-fuzz] RESULT FAIL（归档目录：${OUT_DIR}）"
fi
exit "${RC}"
