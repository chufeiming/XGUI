/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Runner.h
 *  模块:   tests（测试框架） / runner（用例注册与执行）
 *  职责:   测试用例注册表、执行器与统一入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **断言总数是进度事实源**：每条 CHECK 计数一次，执行器在结尾汇总。
 *      "断言数只增不减"是本仓的硬纪律——它让"测试覆盖在增长"成为可核验的事实，
 *      而不是一句口号。
 *
 *      **用例注册用静态初始化**：全局静态对象在注册表中登记自己。代价是
 *      静态初始化顺序问题——但注册表用函数内静态对象规避了它（首次调用时构造），
 *      故不存在顺序依赖。
 *------------------------------------------------------------------------------
 *  依赖:   无（测试框架自包含）
 *  导出:   namespace xgtest { Register, RunAll, TestCase }
 *  不变量: 每个用例至少执行一条断言（由 lint L008 辅助保证）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#ifndef XGUI_TESTS_FRAMEWORK_RUNNER_H
#define XGUI_TESTS_FRAMEWORK_RUNNER_H

namespace xgtest {

/// 用例函数类型。
using TestFn = void (*)();

/// 测试用例描述。
struct TestCase {
    const char* suite;  ///< 套件名
    const char* name;   ///< 用例名
    TestFn      fn;     ///< 用例函数
};

/// 注册一个测试用例（由 XG_TEST 宏在静态初始化期调用）。
int Register(const char* suite, const char* name, TestFn fn);

/// 执行全部已注册用例，返回失败用例数（0 表示全绿）。
int RunAll();

} // namespace xgtest

/// 定义并注册一个测试用例。
/// 用法：`XG_TEST(Core, StatusOk) { CHECK(...); }`
#define XG_TEST(suite, name)                                                       \
    static void xgtest_##suite##_##name##_body();                                  \
    static const int xgtest_##suite##_##name##_reg =                                \
        xgtest::Register(#suite, #name, &xgtest_##suite##_##name##_body);          \
    static void xgtest_##suite##_##name##_body()

#endif /* XGUI_TESTS_FRAMEWORK_RUNNER_H */
