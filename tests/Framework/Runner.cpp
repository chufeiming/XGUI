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
 *------------------------------------------------------------------------------
 *  依赖:   tests/framework/assert、tests/framework/runner
 *  导出:   namespace xgtest 的实现
 *  不变量: 断言总数单调不减
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cmath>
#include <cstdio>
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

int Register(const char* suite, const char* name, TestFn fn) {
    registry().push_back(TestCase{suite, name, fn});
    return 0;
}

int RunAll() {
    int failedCases = 0;
    int passedCases = 0;
    const char* lastSuite = nullptr;

    for (const TestCase& tc : registry()) {
        if (lastSuite == nullptr || std::strcmp(lastSuite, tc.suite) != 0) {
            std::printf("[suite] %s\n", tc.suite);
            lastSuite = tc.suite;
        }
        currentFailures() = 0;
        tc.fn();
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
    return failedCases;
}

} // namespace xgtest
