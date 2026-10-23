#!/usr/bin/env bash
# =============================================================================
#  XGUI — 消毒器常驻运行器（watch_san）
#
#  为什么要有它：本仓**没有 CI**（无远端仓库）⇒ "消毒器常驻"在本仓的现实形态是
#  **本地可执行的持续运行器**：反复跑消毒器构型的全量套件，一旦出现消毒器报告
#  或测试失败，**立刻报红并给出可定位的读数**（哪一条 ctest 条目、报告在哪一行、
#  完整日志在哪）。
#
#  三条纪律（缺一条就退化成"跑完了但什么也没保证"）：
#    ① **能判红**：脚本自带 `--selftest`——它自己造一个**人为注入的失败**
#       （真的 ASan 越界探针 + 合成日志），确认本脚本的判定器**确实会红**。
#       一个不会红的看门狗比没有看门狗更危险。
#    ② **不刷屏**：每轮只打**一行摘要**（轮次/条目数/失败数/耗时/结论）；
#       失败时才展开报告片段（且有行数上限）。
#    ③ **可中断 + 有超时**：Ctrl-C 干净退出（不留半截日志）；单轮 ctest 与整个
#       运行都有超时上限 ⇒ 不会挂死。
#
#  用法:
#     tools/watch_san.sh                          # 默认：ASan 构型，一直跑到 Ctrl-C
#     tools/watch_san.sh --rounds=3               # 跑 3 轮
#     tools/watch_san.sh --sanitizer=undefined    # 换消毒器
#     tools/watch_san.sh --selftest               # 自证（不跑全量套件）
#
#  退出码：0 = 全部轮次绿（或按时退出）；1 = 判红（消毒器报告 / 测试失败）；
#          2 = 用法错误；130 = 被中断
# =============================================================================
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${REPO_ROOT}"

SANITIZER="address"
BUILD_DIR=""
ROUNDS=0
DURATION=0
CTEST_TIMEOUT=1800
SELFTEST=0
EXCERPT_LINES=40

# ── 解析参数 ───────────────────────────────────────────────────────────────
while [ $# -gt 0 ]; do
    case "$1" in
        --sanitizer=*)   SANITIZER="${1#*=}" ;;
        --build-dir=*)   BUILD_DIR="${1#*=}" ;;
        --rounds=*)      ROUNDS="${1#*=}" ;;
        --duration=*)    DURATION="${1#*=}" ;;
        --ctest-timeout=*) CTEST_TIMEOUT="${1#*=}" ;;
        --selftest)      SELFTEST=1 ;;
        -h|--help)
            sed -n '2,32p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *)
            echo "watch_san: 未知参数: $1" >&2
            exit 2
            ;;
    esac
    shift
done

case "${SANITIZER}" in
    address|undefined|thread) ;;
    *) echo "watch_san: 不支持的消毒器: ${SANITIZER}" >&2; exit 2 ;;
esac

if [ -z "${BUILD_DIR}" ]; then
    BUILD_DIR="${REPO_ROOT}/build/watch/san-${SANITIZER}"
fi
LOG_DIR="${REPO_ROOT}/build/watch/logs"
mkdir -p "${LOG_DIR}"

# ── 判定器：把一份日志分类成 GREEN / RED，并抽出可定位的片段 ───────────────
#
# ⚠ **判据必须能判红**（本脚本的命门）：分类器对"含消毒器标记"与"测试失败"都判红，
#   对干净日志判绿；`--selftest` 会用**合成日志**把这三条都验一遍。
sanitizer_pattern() {
    case "$1" in
        address)
            echo "ERROR: AddressSanitizer|ERROR: LeakSanitizer|SUMMARY: AddressSanitizer"
            ;;
        undefined)
            echo "runtime error:|SUMMARY: UndefinedBehaviorSanitizer"
            ;;
        thread)
            echo "WARNING: ThreadSanitizer|SUMMARY: ThreadSanitizer"
            ;;
        *)
            echo "Sanitizer"
            ;;
    esac
}

# synthetic_dirty_line <档位> ⇒ 打印一条**该档**的消毒器报告行
#
# ⚠ **必须按档位生成**：此前这里写死 AddressSanitizer ⇒ 对 undefined / thread
#   档，判定器匹配的是别的模式 ⇒ "判定器不会咬"（假失败）⇒ 每一档都必须
#   拿**自己那档**的标记去验"判定器确实会红"。
synthetic_dirty_line() {
    case "$1" in
        address)
            echo '==1==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x602'
            ;;
        undefined)
            echo 'probe.cpp:5:24: runtime error: signed integer overflow: 2147483647 + 1 cannot be represented in type int'
            ;;
        thread)
            echo '==1==WARNING: ThreadSanitizer: data race (pid=1)'
            ;;
        *)
            echo '==1==ERROR: Sanitizer: synthetic marker'
            ;;
    esac
}

# classify_log <日志文件> ⇒ 打印 "GREEN" / "RED <原因>"
#
# ⚠ **"测试失败"的判定必须看数字，不能看子串**：ctest 的摘要行是
#   "100% tests passed, 0 tests failed out of 43" ⇒ 用 `grep "tests failed"`
#   判红会把**全绿**的日志也判成红（本次自证当场抓到这个假阳性：判定器
#   "永远红" ⇒ 等于没有判据）⇒ 这里改成**取失败条数，> 0 才算红**。
classify_log() {
    local log="$1"
    local pattern
    pattern="$(sanitizer_pattern "${SANITIZER}")"
    if grep -qE "${pattern}" "${log}"; then
        echo "RED sanitizer"
        return 1
    fi
    local failed
    failed="$(grep -oE '[0-9]+ tests failed' "${log}" | tail -n 1 | grep -oE '^[0-9]+' || true)"
    if [ -n "${failed}" ] && [ "${failed}" -gt 0 ]; then
        echo "RED test"
        return 1
    fi
    if grep -qE "The following tests FAILED:|Errors while running CTest|\*\*\*Failed" "${log}"; then
        echo "RED test"
        return 1
    fi
    echo "GREEN"
    return 0
}

# print_excerpt <日志文件>：打印失败定位片段（有行数上限 ⇒ 不刷屏）
print_excerpt() {
    local log="$1"
    local pattern
    pattern="$(sanitizer_pattern "${SANITIZER}")"
    echo "---- 定位片段（${log}）----"
    grep -nE "${pattern}|tests failed|The following tests FAILED" "${log}" | head -n 10 || true
    echo "---- 上下文 ----"
    local line
    line="$(grep -nE "${pattern}" "${log}" | head -n 1 | cut -d: -f1 || true)"
    if [ -n "${line}" ]; then
        local start=$((line > 5 ? line - 5 : 1))
        sed -n "${start},$((line + EXCERPT_LINES))p" "${log}"
    else
        tail -n "${EXCERPT_LINES}" "${log}"
    fi
    echo "---- 完整日志: ${log} ----"
}

# ── 自证：确认本脚本**确实能发现**人为注入的失败 ───────────────────────────
run_selftest() {
    local rc=0
    local probe_dir="${REPO_ROOT}/build/watch/selftest"
    mkdir -p "${probe_dir}"
    local probe_src="${probe_dir}/san_probe.cpp"
    local probe_bin="${probe_dir}/san_probe"

    # ① 合成日志：干净 ⇒ 绿；带消毒器标记 ⇒ 红；测试失败 ⇒ 红（判定器不是"永远红"）
    local clean_log="${probe_dir}/clean.log"
    local dirty_log="${probe_dir}/dirty.log"
    local failed_log="${probe_dir}/failed.log"
    printf '100%% tests passed, 0 tests failed out of 43\n' > "${clean_log}"
    synthetic_dirty_line "${SANITIZER}" > "${dirty_log}"
    printf '98%% tests passed, 1 tests failed out of 44\n' > "${failed_log}"
    local verdict
    verdict="$(classify_log "${clean_log}" || true)"
    if [ "${verdict}" != "GREEN" ]; then
        echo "[selftest] FAIL: 干净日志被判成 ${verdict}（判定器只会红 ⇒ 等于没判据）" >&2
        rc=1
    else
        echo "[selftest] OK: 干净日志判绿"
    fi
    verdict="$(classify_log "${dirty_log}" || true)"
    if [ "${verdict}" != "RED sanitizer" ]; then
        echo "[selftest] FAIL: 带消毒器标记的日志被判成 ${verdict}（判定器不会咬）" >&2
        rc=1
    else
        echo "[selftest] OK: 带消毒器标记的日志判红"
    fi
    verdict="$(classify_log "${failed_log}" || true)"
    if [ "${verdict}" != "RED test" ]; then
        echo "[selftest] FAIL: 有失败条目的日志被判成 ${verdict}（漏判失败）" >&2
        rc=1
    else
        echo "[selftest] OK: 有失败条目的日志判红"
    fi

    # ② **真探针**：真的编译一个**该档特有**的缺陷程序并跑它 ⇒ 消毒器必须报
    #    （证明检测路径通）。
    #    ⚠ **探针必须与档位对应**：ASan 的"堆越界"探针在 UBSan / TSan 下**根本
    #      不会**被报出来（UBSan 只管 UB、TSan 只管数据竞争）⇒ 拿同一支探针跑
    #      三档 ⇒ 后两档"真探针没被判红" ⇒ 看门狗对那两档**不会咬**。
    #    ⚠ UBSan 档必须带**转硬**记号 `-fno-sanitize-recover=undefined`（与根
    #      CMakeLists.txt 的 undefined 分支一致）⇒ 遇错即止 ⇒ 退出码非 0；
    #      否则 UBSan 只打印一行就继续跑 ⇒ 退出码 0 ⇒ "判红"形同虚设。
    if command -v g++ >/dev/null 2>&1; then
        local san_flag=""
        local san_extra=""
        case "${SANITIZER}" in
            address)
                # ⚠ **同一份探针**：`tools/asan_gate.py` 的 **L0 判别力自检**用
                #   **逐字相同**的探针正文（"故意堆越界"）⇒ 两处不得各写一套
                #   而漂移（漂移 ⇒ 看门狗与门禁验的不是同一件事）。
                cat > "${probe_src}" <<'PROBE'
#include <cstdlib>
int main() {
    char* p = static_cast<char*>(std::malloc(8));
    p[8] = 'x';   /* 越界 1 字节 ⇒ ASan 必报 */
    std::free(p);
    return 0;
}
PROBE
                san_flag="-fsanitize=address"
                ;;
            undefined)
                cat > "${probe_src}" <<'PROBE'
#include <climits>
int main() {
    volatile int a = INT_MAX;
    volatile int b = a + 1;   /* 有符号整数溢出 ⇒ UBSan 必报 */
    (void)b;
    return 0;
}
PROBE
                san_flag="-fsanitize=undefined"
                san_extra="-fno-sanitize-recover=undefined"
                ;;
            thread)
                cat > "${probe_src}" <<'PROBE'
#include <thread>
static volatile int g_counter = 0;
static void bump() { for (int i = 0; i < 100000; ++i) { g_counter += 1; } }  /* 无同步 ⇒ 数据竞争 */
int main() {
    std::thread a(bump), b(bump);
    a.join(); b.join();
    return 0;
}
PROBE
                san_flag="-fsanitize=thread"
                ;;
        esac
        if g++ -std=c++20 -g -O0 "${san_flag}" ${san_extra} -o "${probe_bin}" "${probe_src}" >/dev/null 2>&1; then
            local probe_log="${probe_dir}/probe.log"
            set +e
            "${probe_bin}" > "${probe_log}" 2>&1
            local probe_rc=$?
            set -e
            verdict="$(classify_log "${probe_log}" || true)"
            if [ "${probe_rc}" -ne 0 ] && [ "${verdict}" = "RED sanitizer" ]; then
                echo "[selftest] OK: 真探针（该档特有缺陷）被判红（rc=${probe_rc}）"
            else
                echo "[selftest] FAIL: 真探针没被判红（rc=${probe_rc} verdict=${verdict}）" >&2
                rc=1
            fi
        else
            echo "[selftest] SKIP: 编译探针失败（无编译器或旗串不支持）"
        fi
    else
        echo "[selftest] SKIP: 没有 g++ ⇒ 跳的真探针"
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

# ── 构建消毒器构型（不存在时） ─────────────────────────────────────────────
if [ ! -f "${BUILD_DIR}/CMakeCache.txt" ]; then
    echo "[watch-san] 首次运行 ⇒ 配置消毒器构型（${SANITIZER}）到 ${BUILD_DIR}"
    cmake -S "${REPO_ROOT}" -B "${BUILD_DIR}" -G Ninja \
          -DCMAKE_BUILD_TYPE=Debug -DXGUI_SANITIZE="${SANITIZER}" \
          -DXGUI_WITH_GTEST=OFF >/dev/null
fi
echo "[watch-san] 增量构建消毒器构型（${SANITIZER}）"
cmake --build "${BUILD_DIR}" >/dev/null

# ── 主循环 ─────────────────────────────────────────────────────────────────
trap 'rm -f "${TMP_LOG:-}"; echo "[watch-san] 收到中断 ⇒ 干净退出"; exit 130' INT TERM

TMP_LOG=""
START_EPOCH=$(date +%s)
ROUND=0
while : ; do
    ROUND=$((ROUND + 1))
    TMP_LOG="${LOG_DIR}/san-${SANITIZER}-round-${ROUND}.log.tmp"
    LOG="${LOG_DIR}/san-${SANITIZER}-round-${ROUND}.log"
    set +e
    timeout "${CTEST_TIMEOUT}" ctest --test-dir "${BUILD_DIR}" --output-on-failure \
        > "${TMP_LOG}" 2>&1
    CTEST_RC=$?
    set -e
    # 原子落盘 ⇒ 中断时不会留下半截日志
    mv -f "${TMP_LOG}" "${LOG}"

    ELAPSED=$(( $(date +%s) - START_EPOCH ))
    TESTS="$(grep -oE '[0-9]+ tests? (passed|failed)' "${LOG}" | head -n 1 || echo 'n/a')"
    if classify_log "${LOG}" > /dev/null; then
        VERDICT="GREEN"
    else
        VERDICT="RED"
    fi
    echo "[watch-san] round=${ROUND} elapsed=${ELAPSED}s ctest_rc=${CTEST_RC} ${TESTS} verdict=${VERDICT}"

    if [ "${VERDICT}" != "GREEN" ]; then
        print_excerpt "${LOG}"
        exit 1
    fi
    if [ "${ROUNDS}" -gt 0 ] && [ "${ROUND}" -ge "${ROUNDS}" ]; then
        break
    fi
    if [ "${DURATION}" -gt 0 ] && [ "${ELAPSED}" -ge "${DURATION}" ]; then
        echo "[watch-san] 到达时长上限（${DURATION}s）⇒ 干净退出"
        break
    fi
    sleep 5
done
exit 0
