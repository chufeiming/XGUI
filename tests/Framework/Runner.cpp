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
 *------------------------------------------------------------------------------
 *  依赖:   tests/framework/assert、tests/framework/runner
 *  导出:   namespace xgtest 的实现
 *  不变量: 断言总数单调不减
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *      2026-10-22  rev2  加分组执行/只读枚举/逐用例断言数清单（拆分对账用）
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
    return failedCases + misfiled;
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

int Register(TestGroup group, const char* suite, const char* name, TestFn fn) {
    /* ⚠ 注册成 All 的用例会**不属于任何分组** ⇒ 两个分组二进制都会漏掉它。
     *   ⇒ 兜底归入行为分组（不静默丢用例），真要契约请用 XG_CONTRACT_TEST。 */
    if (group == TestGroup::All) {
        group = TestGroup::Unit;
    }
    registry().push_back(TestCase{group, suite, name, fn});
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
