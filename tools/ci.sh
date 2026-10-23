#!/usr/bin/env bash
# =============================================================================
#  XGUI — 本地常驻流水线（tools/ci.sh）
#
#  为什么要有它：
#     本仓**无远端、无 CI**（AGENTS.md §6 已登记为空洞）⇒ "每次提交必须全绿"
#     这条硬规则过去只由**散开的两条命令**落实（`python3 tools/gates.py` 与
#     `ctest`）⇒ **没有任何一条命令能跑出完整画面** ⇒ "全绿"不可复核、不可归档、
#     不可审计。
#     ⇒ 本脚本把「多构型 × 门禁 × 消毒器 × 模糊」收成**一条命令**，并产出
#       **机器可读**的摘要（JSON + key=value），供以后接 CI。
#
#  三条纪律：
#     ① **每步独立 rc**：中途失败**不中断**后续步骤 ⇒ 一次跑完能拿到完整画面
#        （"一错全错"会把"到底哪几处坏了"糊掉）。
#     ② **77 不是绿**：rc=77 一律归类为「判不了（SKIPPED）」⇒ 单列、不计绿；
#        整条流水线的退出码也因此不会是 0（除非真的零跳过）。
#     ③ **不新增判定**：本脚本只**编排**既有门禁与既有判据；不新增阈值、
#        不放宽判据、不"改判据求绿"。消毒器报告扫描复用 `tools/watch_san.sh`
#        已有的模式集（零命中为绿），不是新写的标准。
#
#  隔离纪律（AGENTS.md §3.5）：
#     · **绝不在主树上 `cmake -S`** ⇒ 构建一律在 `git archive HEAD` 导出的
#       **隔离树**里做（脚本内 `guard_not_main_tree` 强制）。
#     · 隔离树的构建目录一律 `build/` 或 `build-` 前缀（`guard_build_dir` 强制）。
#     · 临时根用本地盘 `/var/tmp/xgui`（`/tmp` 是 16G tmpfs，别的项目常年占满
#       ⇒ gcc 报 "No space left on device" ⇒ **假失败**）。
#
#  用法：
#     wsl -e bash /mnt/e/MiniMax/XGUI/tools/ci.sh
#     wsl -e bash .../tools/ci.sh --steps=abi_check,coverage_check
#     wsl -e bash .../tools/ci.sh --inject-fail=gates_static   # 阳性对照
#
#  退出码：0 = 全绿（零 SKIPPED）；1 = 有步骤判红；77 = 无红但有步骤判不了；
#          2 = 用法/环境错误。
# =============================================================================
set -uo pipefail

# ── 定位 ─────────────────────────────────────────────────────────────────────
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CI_DIR="${REPO_ROOT}/tools/ci"

# ── 默认值 ───────────────────────────────────────────────────────────────────
ISO_ROOT="/var/tmp/xgui"
LOG_DIR="${REPO_ROOT}/build/logs/w_y2"
SUMMARY_DIR="${REPO_ROOT}/build"
JOBS=8
STEPS_FILTER=""
INJECT_FAIL=""
KEEP_ISO=0

# 单步超时（秒）：超时的语义是"判不了"，不是"判红"，也不是"通过"。
T_BUILD=5400
T_CTEST=10800
T_GATE=3600
T_BENCH=3600

usage() {
    sed -n '2,38p' "${BASH_SOURCE[0]}"
    exit 0
}

while [ $# -gt 0 ]; do
    case "$1" in
        --iso-root=*)    ISO_ROOT="${1#*=}" ;;
        --log-dir=*)     LOG_DIR="${1#*=}" ;;
        --summary-dir=*) SUMMARY_DIR="${1#*=}" ;;
        --jobs=*)        JOBS="${1#*=}" ;;
        --steps=*)       STEPS_FILTER="${1#*=}" ;;
        --inject-fail=*) INJECT_FAIL="${1#*=}" ;;
        --keep-iso)      KEEP_ISO=1 ;;
        -h|--help)       usage ;;
        *) echo "[ci] 未知参数：$1" >&2; exit 2 ;;
    esac
    shift
done

# ── 步骤清单（顺序 = 依赖顺序：先构建，后测试，最后静态门禁） ────────────────
STEP_ORDER=(
    iso_export
    debug_build release_build asan_build ubsan_build tsan_build
    debug_ctest release_ctest
    asan_ctest asan_scan ubsan_ctest ubsan_scan tsan_ctest tsan_scan
    fuzz_corpus fuzz_selfcheck
    gates_static gates_selftest abi_check coverage_check benchgate
)

step_selected() {
    local name="$1"
    [ -z "${STEPS_FILTER}" ] && return 0
    case ",${STEPS_FILTER}," in
        *",${name},"*) return 0 ;;
    esac
    return 1
}

# 「本步能不能跑」的**唯一**判据 = 所需产物在不在。
# ⚠ **不用"前置步骤的 rc"做闸**：闸会把"能跑但会红"的步骤也挡掉 ⇒ 违背
#   「中途失败也要继续跑完其余可跑的步骤」。⇒ 产物在 ⇒ 照跑，让它自报结论
#   （例如 benchgate 在没有 Release 产出者时会**自己**返回 77 = 判不了）。
required_artifact_of() {
    case "$1" in
        debug_ctest|fuzz_corpus|fuzz_selfcheck) echo "${ISO_DIR}/build/CTestTestfile.cmake" ;;
        release_ctest)                        echo "${ISO_DIR}/build-release/CTestTestfile.cmake" ;;
        asan_ctest|asan_scan)                 echo "${ISO_DIR}/build/asan/CTestTestfile.cmake" ;;
        ubsan_ctest|ubsan_scan)               echo "${ISO_DIR}/build/ubsan/CTestTestfile.cmake" ;;
        tsan_ctest|tsan_scan)                 echo "${ISO_DIR}/build/tsan/CTestTestfile.cmake" ;;
        benchgate)                            echo "${ISO_DIR}/build-release/CTestTestfile.cmake" ;;
        *)                                    echo "" ;;
    esac
}

# 扫描步另需"被扫日志"存在（前置 ctest 步被阻塞时，扫描步同样阻塞）。
# ⚠ 日志文件名带**运行时间戳** ⇒ 多次跑**不会互相覆盖**（上一轮的证据要留得住）。
required_log_of() {
    case "$1" in
        asan_scan)  echo "${LOG_DIR}/${STAMP}-asan_ctest.log" ;;
        ubsan_scan) echo "${LOG_DIR}/${STAMP}-ubsan_ctest.log" ;;
        tsan_scan)  echo "${LOG_DIR}/${STAMP}-tsan_ctest.log" ;;
        *)          echo "" ;;
    esac
}

verdict_of_rc() {
    case "$1" in
        0)   echo "GREEN" ;;
        77)  echo "SKIPPED" ;;
        124) echo "SKIPPED" ;;
        *)   echo "RED" ;;
    esac
}

# ── 环境自检（不满足 ⇒ 用法/环境错误 2，不是"判红"） ─────────────────────────
for tool in git cmake ninja python3 tar ctest; do
    if ! command -v "${tool}" >/dev/null 2>&1; then
        echo "[ci] 环境未就绪：找不到 ${tool} ⇒ 本流水线**跑不了**（rc=2，不是判红）" >&2
        exit 2
    fi
done

STAMP="$(date -u +%Y%m%dT%H%M%SZ)"
ISO_DIR="${ISO_ROOT}/ci-iso-${STAMP}"
HEAD_SHA="$(git -C "${REPO_ROOT}" rev-parse HEAD 2>/dev/null || echo unknown)"

mkdir -p "${LOG_DIR}" "${SUMMARY_DIR}" "${ISO_ROOT}" || exit 2
LOG_DIR="$(cd "${LOG_DIR}" && pwd)"
SUMMARY_DIR="$(cd "${SUMMARY_DIR}" && pwd)"

MANIFEST="${LOG_DIR}/manifest-${STAMP}.tsv"
SUMMARY_JSON="${SUMMARY_DIR}/ci-summary-${STAMP}.json"
SUMMARY_TXT="${SUMMARY_DIR}/ci-summary-${STAMP}.txt"
RUN_LOG="${LOG_DIR}/ci-run-${STAMP}.log"

: > "${MANIFEST}"

declare -A STEP_RC=()
declare -A STEP_VERDICT=()

# ── 守卫：绝不在主树上配置；构建目录必须 build/ 或 build- 前缀 ───────────────
guard_not_main_tree() {
    local src="$1"
    case "${src}" in
        "${REPO_ROOT}"|"${REPO_ROOT}"/*)
            echo "[ci] 拒绝：在主树上配置（cmake -S ${src}）⇒ 隔离纪律被破了" >&2
            return 1 ;;
    esac
    return 0
}

guard_build_dir() {
    local bdir="$1" rel
    # ⚠ 判定的是**相对隔离树根**的路径前缀，不是 basename：
    #   `build/asan` 的 basename 是 `asan`，但它**在 `build/` 之下** ⇒ 合规。
    rel="${bdir#"${ISO_DIR}"/}"
    case "${rel}" in
        build|build/*|build-*) return 0 ;;
    esac
    echo "[ci] 拒绝：构建目录相对路径 '${rel}' 不在 build/ 或 build- 前缀内" >&2
    return 1
}

# ── 步骤实现 ─────────────────────────────────────────────────────────────────
step_iso_export() {
    local tarball="${ISO_DIR}.tar"
    rm -rf "${ISO_DIR}" "${tarball}"
    mkdir -p "${ISO_DIR}" || return 2
    git -C "${REPO_ROOT}" archive --format=tar HEAD -o "${tarball}" || return $?
    tar -xf "${tarball}" -C "${ISO_DIR}" || return $?
    rm -f "${tarball}"
    if [ ! -f "${ISO_DIR}/CMakeLists.txt" ]; then
        echo "[ci] 隔离树里没有 CMakeLists.txt ⇒ 导出失败" >&2
        return 1
    fi
    local has_git=0
    if [ -e "${ISO_DIR}/.git" ]; then
        has_git=1
        echo "[ci] ⚠ 隔离树里出现了 .git ⇒ 导出不是纯 archive" >&2
    fi
    add_reading "iso_dir" "${ISO_DIR}"
    add_reading "iso_has_git" "${has_git}"
    add_reading "head_sha" "${HEAD_SHA}"
    add_reading "iso_files" "$(find "${ISO_DIR}" -type f | wc -l)"
    echo "[ci] 隔离树：${ISO_DIR}（HEAD=${HEAD_SHA}）"
    return 0
}

# do_cmake_build <构建目录名> <构型> <消毒器>
#
# ⚠ **超时只能套外部命令**：`timeout` 执行的是可执行文件，不是 shell 函数 ⇒
#   超时点放在 `cmake` 这两个外部命令上（函数层不再套 timeout）。
do_cmake_build() {
    local bname="$1" btype="$2" san="$3"
    local bdir="${ISO_DIR}/${bname}"
    guard_build_dir "${bdir}" || return 2
    guard_not_main_tree "${ISO_DIR}" || return 2
    echo "[ci] configure: cmake -S ${ISO_DIR} -B ${bdir} -G Ninja -DCMAKE_BUILD_TYPE=${btype} -DXGUI_SANITIZE=${san}"
    timeout "${T_BUILD}" cmake -S "${ISO_DIR}" -B "${bdir}" -G Ninja \
          -DCMAKE_BUILD_TYPE="${btype}" \
          -DXGUI_WITH_GTEST=OFF \
          -DXGUI_SANITIZE="${san}" \
          -DCMAKE_EXPORT_COMPILE_COMMANDS=ON || return $?
    timeout "${T_BUILD}" cmake --build "${bdir}" -j "${JOBS}" || return $?
    add_reading "cmake_source_dir" "${ISO_DIR}"
    add_reading "cmake_build_dir" "${bdir}"
    add_reading "cmake_build_type" "${btype}"
    add_reading "cmake_sanitize" "${san}"
    echo "[ci] 构建完成：${bdir}"
    return 0
}

step_debug_build()  { do_cmake_build "build"          Debug   ""; }
step_release_build(){ do_cmake_build "build-release" Release ""; }
step_asan_build()   { do_cmake_build "build/asan"    Debug   "address"; }
step_ubsan_build()  { do_cmake_build "build/ubsan"   Debug   "undefined"; }
step_tsan_build()   { do_cmake_build "build/tsan"    Debug   "thread"; }

# 消毒器构型的 ctest：**排除静态门禁条目**。
# ⚠ 理由（实测踩过的坑）：`xgui_gate_ubsan_gate.py` 的 L0 判别力自检会**故意**
#   触发一次 UB 并把探针输出（`runtime error:` 行）**打印到自己的 stdout** ⇒
#   若把它算进"消毒器报告命中数"，每次跑都会得到**假阳性**。
#   ⇒ 扫描只针对**真实测试可执行文件**的输出（与 `tools/ubsan_gate.py` 的
#   L3 层同一口径：它也只扫三个测试可执行文件）。
CTEST_GATE_EXCLUDE='^(xgui_gate_|xgui_abi_check)'

step_debug_ctest() {
    timeout "${T_CTEST}" ctest --test-dir "${ISO_DIR}/build" -V
}
step_release_ctest() {
    timeout "${T_CTEST}" ctest --test-dir "${ISO_DIR}/build-release" -V
}
step_asan_ctest() {
    timeout "${T_CTEST}" ctest --test-dir "${ISO_DIR}/build/asan" -E "${CTEST_GATE_EXCLUDE}" -V
}
step_ubsan_ctest() {
    timeout "${T_CTEST}" ctest --test-dir "${ISO_DIR}/build/ubsan" -E "${CTEST_GATE_EXCLUDE}" -V
}
step_tsan_ctest() {
    timeout "${T_CTEST}" ctest --test-dir "${ISO_DIR}/build/tsan" -E "${CTEST_GATE_EXCLUDE}" -V
}

# 消毒器报告扫描：模式集**照抄** `tools/watch_san.sh` 的 `sanitizer_pattern`
#   （address / undefined / thread 三档）⇒ 不新增阈值、不改判据。
san_pattern() {
    case "$1" in
        address)   echo "ERROR: AddressSanitizer|ERROR: LeakSanitizer|SUMMARY: AddressSanitizer" ;;
        undefined) echo "runtime error:|SUMMARY: UndefinedBehaviorSanitizer" ;;
        thread)    echo "WARNING: ThreadSanitizer|SUMMARY: ThreadSanitizer" ;;
        *)         echo "Sanitizer" ;;
    esac
}

do_scan() {
    local san="$1" src_log="$2"
    local pattern hits
    pattern="$(san_pattern "${san}")"
    if [ ! -f "${src_log}" ]; then
        echo "[ci] 找不到被扫日志：${src_log}" >&2
        add_reading "hits" "-1"
        return 1
    fi
    hits="$(grep -cE "${pattern}" "${src_log}" || true)"
    add_reading "hits" "${hits}"
    add_reading "scanned_log" "${src_log}"
    # 机读行（读数提取器从**日志**里也能读到 ⇒ 日志自足，不依赖读数文件）。
    echo "hits=${hits} scanned_log=${src_log}"
    if [ "${hits}" -gt 0 ]; then
        echo "[ci] ⚠ 消毒器报告命中 ${hits} 处 ⇒ 判红" >&2
        grep -nE "${pattern}" "${src_log}" | head -n 20 >&2 || true
        return 1
    fi
    echo "[ci] 消毒器报告命中 0 处（${san}）⇒ 绿"
    return 0
}

step_asan_scan()  { do_scan "address"   "${LOG_DIR}/${STAMP}-asan_ctest.log"; }
step_ubsan_scan() { do_scan "undefined" "${LOG_DIR}/${STAMP}-ubsan_ctest.log"; }
step_tsan_scan()  { do_scan "thread"    "${LOG_DIR}/${STAMP}-tsan_ctest.log"; }

step_fuzz_corpus() {
    timeout "${T_CTEST}" ctest --test-dir "${ISO_DIR}/build" -R '^xgui_fuzz$' -V
}
step_fuzz_selfcheck() {
    timeout "${T_CTEST}" ctest --test-dir "${ISO_DIR}/build" -R '^xgui_fuzz_selfcheck$' -V
}

step_gates_static() {
    timeout "${T_GATE}" python3 "${ISO_DIR}/tools/gates.py" --build-dir "${ISO_DIR}/build"
}
step_gates_selftest() {
    timeout "${T_GATE}" python3 "${ISO_DIR}/tools/selftest.py"
}
step_abi_check() {
    timeout "${T_GATE}" python3 "${ISO_DIR}/tools/abi.py" --check
}
step_coverage_check() {
    timeout "${T_GATE}" python3 "${ISO_DIR}/tools/coverage.py" --check
}
step_benchgate() {
    # 显式给 **release 构型** 的产出者 ⇒ 免得"Debug 下无产出者"把门禁打成 77。
    timeout "${T_BENCH}" python3 "${ISO_DIR}/tools/benchgate.py" --check \
        --bench-binary "${ISO_DIR}/build-release/xgui_bench"
}

# ── 运行器 ───────────────────────────────────────────────────────────────────
CURRENT_READINGS=""
add_reading() {
    [ -n "${CURRENT_READINGS}" ] || return 0
    printf '%s=%s\n' "$1" "$2" >> "${CURRENT_READINGS}"
}

readings_kind() {
    case "$1" in
        debug_ctest|release_ctest|asan_ctest|ubsan_ctest|tsan_ctest) echo "ctest" ;;
        fuzz_corpus|fuzz_selfcheck) echo "fuzz" ;;
        gates_static) echo "gates" ;;
        benchgate) echo "bench" ;;
        asan_scan|ubsan_scan|tsan_scan) echo "scan" ;;
        *) echo "" ;;
    esac
}

record() {
    # record <name> <status> <rc> <duration> <log> <readings> <caveat>
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$1" "$2" "$3" "$4" "$5" "$6" "$7" >> "${MANIFEST}"
}

run_step() {
    local name="$1"
    local log="${LOG_DIR}/${STAMP}-${name}.log"
    local readings="${LOG_DIR}/${STAMP}-${name}.readings"
    local rc=0 dur=0 verdict="" caveat="" status="RUN"
    local t0 t1 dep dv

    rm -f "${readings}"
    CURRENT_READINGS="${readings}"

    # 所需产物缺失 ⇒ 本步**跑不了**（BLOCKED ⇒ 判不了，不是判红、也不是通过）。
    dep="$(required_artifact_of "${name}")"
    local need_log
    need_log="$(required_log_of "${name}")"
    if { [ -n "${dep}" ] && [ ! -e "${dep}" ]; } || \
       { [ -n "${need_log}" ] && [ ! -e "${need_log}" ]; }; then
        status="BLOCKED"
        rc=77
        verdict="SKIPPED"
        caveat="所需产物缺失（${dep}${need_log}）⇒ 本步跑不了（判不了，不是通过）"
        echo "[ci] ⊘ ${name}：${caveat}" | tee -a "${RUN_LOG}"
        printf '%s\n' "${caveat}" > "${log}"
    else
        t0="$(date +%s)"
        echo "[ci] ▶ ${name}" | tee -a "${RUN_LOG}"
        if [ "${INJECT_FAIL}" = "${name}" ]; then
            echo "[ci] ⚠ 阳性对照：本步被**故意**换成不存在的门禁脚本 ⇒ 必须判红" | tee -a "${RUN_LOG}"
            python3 "${ISO_DIR}/tools/__ci_injected_missing_gate__.py" > "${log}" 2>&1
            rc=$?
        else
            "step_${name}" > "${log}" 2>&1
            rc=$?
        fi
        t1="$(date +%s)"
        dur=$((t1 - t0))
        verdict="$(verdict_of_rc "${rc}")"
        case "${rc}" in
            77)  caveat="门禁自报「判不了」（SKIPPED）⇒ 不得视为通过" ;;
            124) caveat="超时 ⇒ 判不了（不得视为通过）" ;;
        esac
        echo "[ci] ■ ${name} rc=${rc} verdict=${verdict} 用时 ${dur}s" | tee -a "${RUN_LOG}"
    fi

    # 读数提取（辅助，不是判定）。
    local kind
    kind="$(readings_kind "${name}")"
    if [ -n "${kind}" ] && [ "${status}" = "RUN" ]; then
        python3 "${CI_DIR}/readings.py" --kind "${kind}" --log "${log}" --out "${readings}" \
            >> "${RUN_LOG}" 2>&1 || \
            echo "[ci] ⚠ 读数提取失败（${name}）——不影响判定" | tee -a "${RUN_LOG}"
    fi

    STEP_RC["${name}"]="${rc}"
    STEP_VERDICT["${name}"]="${verdict}"
    record "${name}" "${status}" "${rc}" "${dur}" "${log}" "${readings}" "${caveat}"
    return 0
}

# ── 主流程 ───────────────────────────────────────────────────────────────────
echo "[ci] ====================================================================="
echo "[ci] XGUI 本地常驻流水线"
echo "[ci]   仓库      : ${REPO_ROOT}"
echo "[ci]   HEAD      : ${HEAD_SHA}"
echo "[ci]   隔离树    : ${ISO_DIR}"
echo "[ci]   日志目录  : ${LOG_DIR}"
echo "[ci]   摘要      : ${SUMMARY_JSON}"
echo "[ci]   并发度    : -j ${JOBS}"
echo "[ci] ====================================================================="

for name in "${STEP_ORDER[@]}"; do
    if ! step_selected "${name}"; then
        echo "[ci] – ${name}：不在 --steps 列表里 ⇒ 未执行"
        record "${name}" "NOT_RUN" "-" "0" "-" "-" "未在 --steps 列表里"
        continue
    fi
    run_step "${name}"
done

# ── 摘要 ─────────────────────────────────────────────────────────────────────
python3 "${CI_DIR}/summarize.py" \
    --manifest "${MANIFEST}" \
    --json "${SUMMARY_JSON}" \
    --text "${SUMMARY_TXT}" \
    --meta "head_sha=${HEAD_SHA}" \
    --meta "repo_root=${REPO_ROOT}" \
    --meta "iso_dir=${ISO_DIR}" \
    --meta "iso_source=git archive HEAD" \
    --meta "log_dir=${LOG_DIR}" \
    --meta "jobs=${JOBS}" \
    --meta "generated_utc=${STAMP}" \
    > "${LOG_DIR}/summary-${STAMP}.out" 2>&1
SUM_RC=$?
EXIT_RC="$(sed -n 's/^exit_code=//p' "${LOG_DIR}/summary-${STAMP}.out" | tail -n 1)"
[ -n "${EXIT_RC}" ] || EXIT_RC=1

echo ""
echo "[ci] ====================================================================="
sed -n '/^status=/,/^exit_code=/p' "${SUMMARY_TXT}" 2>/dev/null || true
echo "[ci] 摘要(JSON)：${SUMMARY_JSON}"
echo "[ci] 摘要(TXT) ：${SUMMARY_TXT}"
echo "[ci] 整条流水线 rc=${EXIT_RC}（0=全绿 / 1=有判红 / 77=有判不了）"
echo "[ci] ====================================================================="

if [ "${KEEP_ISO}" -eq 1 ]; then
    echo "[ci] 隔离树保留：${ISO_DIR}"
else
    rm -rf "${ISO_DIR}"
    echo "[ci] 隔离树已清理：${ISO_DIR}（--keep-iso 可保留）"
fi

exit "${EXIT_RC}"
