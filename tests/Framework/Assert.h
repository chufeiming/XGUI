/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Assert.h
 *  模块:   tests（测试框架） / assert（断言）
 *  职责:   自研断言宏与失败记录
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **断言失败不中断用例**：一个用例内多条断言全部执行，失败计数在末尾
 *      统一上报。理由是"第一条失败就退出"会掩盖同一用例里的多个缺陷，
 *      而缺陷密度恰恰是定位难度的关键。
 *
 *      **空断言必须报错**：lint 的 L008 规则检查 `CHECK(true)` 这类恒真断言——
 *      它是"看起来测了其实没测"的假绿灯，是最危险的一类测试缺陷。
 *------------------------------------------------------------------------------
 *  依赖:   无（测试框架自包含）
 *  导出:   namespace xgtest { Fail, CheckTrue, CheckEq, CheckNe }
 *  不变量: 断言计数只增不减（进度事实源）
 *  线程:   测试框架单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#ifndef XGUI_TESTS_FRAMEWORK_ASSERT_H
#define XGUI_TESTS_FRAMEWORK_ASSERT_H

#include <cstdio>
#include <cstring>
#include <string>

namespace xgtest {

/// 记录一条断言失败（用例不中断）。
void Fail(const char* file, int line, const char* expr, const std::string& detail);

/// 断言布尔条件为真。
void CheckTrue(bool cond, const char* file, int line, const char* expr);

/// 断言两个整数值相等。
void CheckEqLong(long long actual, long long expected, const char* file, int line,
                 const char* expr);

/// 断言两个整数值不等。
void CheckNeLong(long long actual, long long expected, const char* file, int line,
                 const char* expr);

/// 断言两个浮点值在容差内相等。
void CheckNear(double actual, double expected, double tol, const char* file, int line,
               const char* expr);

/// 取当前用例的失败计数。
int CurrentFailures();

/// 取全局断言总数（进度事实源）。
long long TotalAssertions();

} // namespace xgtest

/// 断言宏：条件为假时记录失败并继续执行。
#define CHECK(cond) xgtest::CheckTrue((cond), __FILE__, __LINE__, #cond)

/// 断言宏：整数值相等。
#define CHECK_EQ(actual, expected) \
    xgtest::CheckEqLong(static_cast<long long>(actual), static_cast<long long>(expected), \
                        __FILE__, __LINE__, #actual " == " #expected)

/// 断言宏：整数值不等。
#define CHECK_NE(actual, expected) \
    xgtest::CheckNeLong(static_cast<long long>(actual), static_cast<long long>(expected), \
                        __FILE__, __LINE__, #actual " != " #expected)

/// 断言宏：浮点值在容差内相等。
#define CHECK_NEAR(actual, expected, tol) \
    xgtest::CheckNear(static_cast<double>(actual), static_cast<double>(expected), \
                      static_cast<double>(tol), __FILE__, __LINE__, #actual " ~= " #expected)

#endif /* XGUI_TESTS_FRAMEWORK_ASSERT_H */
