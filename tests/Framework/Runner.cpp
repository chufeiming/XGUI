/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Runner.cpp
 *  模块:   tests（测试框架） / runner（用例注册与执行）
 *  职责:   断言实现、用例注册表与执行器
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **失败记录按用例隔离**：每个用例开始时清零失败计数，结束时累加到全局。
 *      这样"失败数"与"失败用例数"是两个不同的量，汇总时都要报——
 *      只报其中一个会掩盖"一个用例挂了 20 条断言"这类严重程度差异。
 *
 *      **分组误置判红**：执行指定分组时，注册表里出现别的分组的用例 ⇒ 报错
 *      并计入失败，**不静默跳过**。这是"漏跑"唯一的自动防线——
 *      本框架"断言失败不中断用例"⇒ 用例没被跑到时**没有任何现象**。
 *
 *      **注册期重名判红**：XG_TEST 展开出的符号是 static ⇒ **跨 TU 的同名用例
 *      链接期不报错**、运行期**静默并存**（逐用例清单出现两条同名项、失去分辨率）
 *      ⇒ 在 Register()（唯一入口）里做唯一性校验：同名重复注册 ⇒ 点名（用例名 ＋
 *      两次注册的 file:line）并计入失败。⚠ 失败走**既有通道**（打印 ＋ 计入失败数
 *      ⇒ 退出码非 0），**不抛异常、不 abort**——框架自身失败不得让整轮测试崩掉。
 *      ⇒ 同一份计数经 **DuplicateCount()** 只读暴露 ⇒ 只读路径（`--list`）与
 *      执行路径对"重名"的结论**同源同口径**（不会"一个模式报红、另一个不报"）。
 *------------------------------------------------------------------------------
 *  依赖:   tests/framework/assert、tests/framework/runner
 *  导出:   namespace xgtest 的实现
 *  不变量: 断言总数单调不减
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *      2026-10-22  rev2  加分组执行/只读枚举/逐用例断言数清单（拆分对账用）
 *      2026-10-24  rev3  **注册期用例名唯一性校验**（唯一入口 Register）：同名重复
 *                       注册 ⇒ 打印「用例重名」并计入失败数 ⇒ 退出码非 0（判红）
 *      2026-10-24  rev4  加 **DuplicateCount()**（只读暴露同一份重名计数 ⇒ 只读
 *                       枚举路径 `--list` 能对"用例重名"判红，结论与执行路径一致）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace xgtest {
namespace {

std::vector<TestCase>& registry() {
    static std::vector<TestCase> r;
    return r;
}

/// 一条"重名"记录：同一"套件.用例名"被注册了两次（**两次的现场都留着** ⇒ 点名可定位）。
struct Duplicate {
    const char* suite;
    const char* name;
    const char* firstFile;
    int         firstLine;
    const char* secondFile;
    int         secondLine;
};

std::vector<Duplicate>& duplicates() {
    static std::vector<Duplicate> d;
    return d;
}

int& currentFailures() {
    static int n = 0;
    return n;
}

long long& totalAssertions() {
    static long long n = 0;
    return n;
}

/// 分组 → 分组名（"unit" / "contract" / "all"）。
const char* groupNameOf(TestGroup g) {
    switch (g) {
        case TestGroup::Unit:
            return XGUI_TEST_GROUP_UNIT;
        case TestGroup::Contract:
            return XGUI_TEST_GROUP_CONTRACT;
        case TestGroup::All:
            break;
    }
    return XGUI_TEST_GROUP_ALL;
}

/// 用例是否属于本次要跑的分组（want == All ⇒ 全选）。
bool inGroup(TestGroup g, TestGroup want) {
    return want == TestGroup::All || g == want;
}

/// 执行器内核：按分组筛选 → 逐用例记录断言数 → 汇总。
///
/// ⚠ **分组误置判红**：want != All 时，别组的用例一律报错并计入失败数，
///   绝不"安静地不跑"——漏跑在本框架里是完全静默的（见文件头说明）。
int runCases(TestGroup want, bool manifest) {
    int failedCases = 0;
    int passedCases = 0;
    int misfiled = 0;
    const char* lastSuite = nullptr;

    for (const TestCase& tc : registry()) {
        if (!inGroup(tc.group, want)) {
            ++misfiled;
            std::printf("[XGUI][ERROR] 分组误置：%s.%s 登记为 %s 分组，"
                        "却被编进了 %s 分组的二进制\n",
                        tc.suite, tc.name, groupNameOf(tc.group), groupNameOf(want));
            continue;
        }
        if (lastSuite == nullptr || std::strcmp(lastSuite, tc.suite) != 0) {
            std::printf("[suite] %s\n", tc.suite);
            lastSuite = tc.suite;
        }
        const long long before = totalAssertions();
        currentFailures() = 0;
        tc.fn();
        const long long used = totalAssertions() - before;
        if (manifest) {
            std::printf("MANIFEST %s %s.%s %lld\n", groupNameOf(tc.group), tc.suite,
                        tc.name, used);
        }
        if (currentFailures() == 0) {
            ++passedCases;
        } else {
            ++failedCases;
            std::printf("  [FAIL] %s.%s (%d assertion failures)\n", tc.suite, tc.name,
                        currentFailures());
        }
    }

    std::printf("\n==== xgui tests ====\n");
    std::printf("suites passed : %d\n", passedCases);
    std::printf("suites failed : %d\n", failedCases);
    std::printf("assertions    : %lld\n", totalAssertions());
    if (misfiled > 0) {
        std::printf("misfiled      : %d  (分组误置 ⇒ 判红)\n", misfiled);
    }
    /* ⚠ **重名计数是全局的**（不随本次要跑的分组过滤）⇒ 注册表本身就是坏的
     *   ⇒ 无论跑哪个分组都必须判红（口径统一：不允许"只在某个分组生效"）。 */
    const int duplicated = static_cast<int>(duplicates().size());
    if (duplicated > 0) {
        std::printf("duplicated    : %d  (用例重名 ⇒ 判红)\n", duplicated);
    }
    return failedCases + misfiled + duplicated;
}

} // namespace

void Fail(const char* file, int line, const char* expr, const std::string& detail) {
    ++currentFailures();
    std::printf("    FAIL %s:%d  %s%s%s\n", file, line, expr,
                detail.empty() ? "" : "  --  ", detail.c_str());
}

void CheckTrue(bool cond, const char* file, int line, const char* expr) {
    ++totalAssertions();
    if (!cond) {
        Fail(file, line, expr, "expected true");
    }
}

void CheckEqLong(long long actual, long long expected, const char* file, int line,
                 const char* expr) {
    ++totalAssertions();
    if (actual != expected) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "actual=%lld expected=%lld", actual, expected);
        Fail(file, line, expr, buf);
    }
}

void CheckNeLong(long long actual, long long expected, const char* file, int line,
                 const char* expr) {
    ++totalAssertions();
    if (actual == expected) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "actual=%lld expected!=%lld", actual, expected);
        Fail(file, line, expr, buf);
    }
}

void CheckNear(double actual, double expected, double tol, const char* file, int line,
               const char* expr) {
    ++totalAssertions();
    const double diff = std::fabs(actual - expected);
    if (!(diff <= tol)) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "actual=%.10g expected=%.10g diff=%.3g tol=%.3g",
                      actual, expected, diff, tol);
        Fail(file, line, expr, buf);
    }
}

int CurrentFailures() {
    return currentFailures();
}

long long TotalAssertions() {
    return totalAssertions();
}

int Register(TestGroup group, const char* suite, const char* name, TestFn fn,
             const char* file, int line) {
    /* ⚠ 注册成 All 的用例会**不属于任何分组** ⇒ 两个分组二进制都会漏掉它。
     *   ⇒ 兜底归入行为分组（不静默丢用例），真要契约请用 XG_CONTRACT_TEST。 */
    if (group == TestGroup::All) {
        group = TestGroup::Unit;
    }
    /* ⚠ **唯一入口的重名校验**（在 push_back 之前）：XG_TEST 展开出的符号是 static
     *   （内部链接）⇒ **跨 TU 的同名用例链接期不报错**、运行期**静默并存**
     *   ⇒ 逐用例清单里会出现两条同名项（失去分辨率）⇒ 这里点名并判红。
     *   ⚠ **失败走框架既有的通道**（与"分组误置"同款：打印 ＋ 计入失败数 ⇒ 退出码
     *     非 0）——**不抛异常、不 abort**：框架自身失败不得让整轮测试崩掉。
     *   ⚠ 重名用例**仍然登记**（不丢弃）⇒ 断言总数不因本校验而减少（进度事实源）。 */
    for (const TestCase& tc : registry()) {
        if (std::strcmp(tc.suite, suite) == 0 && std::strcmp(tc.name, name) == 0) {
            duplicates().push_back(
                Duplicate{suite, name, tc.file, tc.line, file, line});
            std::printf("[XGUI][ERROR] 用例重名：%s.%s 重复注册"
                        "（先注册：%s:%d；后注册：%s:%d）⇒ 判红\n",
                        suite, name, tc.file, tc.line, file, line);
            break;
        }
    }
    registry().push_back(TestCase{group, suite, name, fn, file, line});
    return 0;
}

int RunAll() {
    return runCases(TestGroup::All, false);
}

int RunAll(TestGroup group) {
    return runCases(group, false);
}

int RunManifest() {
    return runCases(TestGroup::All, true);
}

int RunManifest(TestGroup group) {
    return runCases(group, true);
}

int ListRegistered(const char* groupName) {
    TestGroup want = TestGroup::All;
    if (groupName != nullptr && !ParseGroup(groupName, want)) {
        std::printf("[XGUI] 未知分组：%s\n", groupName);
        return 0;
    }
    int count = 0;
    for (const TestCase& tc : registry()) {
        if (!inGroup(tc.group, want)) {
            continue;
        }
        std::printf("CASE %s %s.%s\n", groupNameOf(tc.group), tc.suite, tc.name);
        ++count;
    }
    return count;
}

int DuplicateCount() {
    return static_cast<int>(duplicates().size());
}

bool ParseGroup(const char* name, TestGroup& out) {
    if (name == nullptr) {
        return false;
    }
    if (std::strcmp(name, XGUI_TEST_GROUP_ALL) == 0) {
        out = TestGroup::All;
        return true;
    }
    if (std::strcmp(name, XGUI_TEST_GROUP_UNIT) == 0) {
        out = TestGroup::Unit;
        return true;
    }
    if (std::strcmp(name, XGUI_TEST_GROUP_CONTRACT) == 0) {
        out = TestGroup::Contract;
        return true;
    }
    return false;
}

const char* GroupName(TestGroup group) {
    return groupNameOf(group);
}

} // namespace xgtest
